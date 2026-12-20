"""Лаборатория с Modbus TCP и необязательным устройством FreeRTOS в QEMU."""
from contextlib import ExitStack, contextmanager
import argparse
import os
from pathlib import Path
import queue
import socket
import time
import subprocess
import sys
import tempfile
import threading

HERE = Path(__file__).resolve().parent
DEFAULT = Path.home() / "Tripole"


@contextmanager
def server(command):
    with subprocess.Popen(command, stdout=subprocess.PIPE) as process:
        try:
            ready = queue.Queue()
            threading.Thread(target=lambda: ready.put(process.stdout.readline()), daemon=True).start()
            try:
                line = ready.get(timeout=20).decode("ascii").strip().split()
            except queue.Empty as exc:
                raise RuntimeError(f"Истекло время запуска {command[0]}") from exc
            if len(line) != 2 or line[0] != "READY" or not 0 < int(line[1]) <= 65535:
                raise RuntimeError(f"Ошибка запуска {command[0]}")
            yield line[1]
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    process.kill()


@contextmanager
def emulator(image, binary):
    if not image.is_file():
        raise FileNotFoundError(image)
    with socket.socket() as candidate:
        candidate.bind(("127.0.0.1", 0))
        port = candidate.getsockname()[1]
    endpoint = f"socket,id=trp,host=127.0.0.1,port={port},server=on,wait=off"
    command = [binary, "-machine", "lm3s6965evb", "-display", "none", "-monitor", "none",
               "-net", "none", "-chardev", endpoint, "-serial", "chardev:trp",
               "-kernel", image.resolve()]
    print(f"QEMU · LM3S6965EVB / Cortex-M3 · {image.name} · UART0 127.0.0.1:{port}",
          flush=True)
    with subprocess.Popen(command, stdin=subprocess.DEVNULL) as process:
        try:
            # Early boot errors (including a port collision) must not look like a live device.
            time.sleep(0.25)
            if process.poll() is not None:
                raise RuntimeError("QEMU завершился при запуске. Проверьте путь к ELF и модель платы.")
            yield port
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    process.kill()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=HERE.parent / "build")
    parser.add_argument("--db", type=Path, default=DEFAULT / "lab.sqlite")
    parser.add_argument("--out", type=Path, default=DEFAULT / "protocols")
    parser.add_argument("--smoke", type=Path, help="Проверка на отдельной временной базе, каталог снимков и PDF")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--firmware", type=Path, help="Запустить этот ELF или BIN в QEMU")
    mode.add_argument("--uart-port", type=int, help="Подключиться к уже запущенному UART0 QEMU")
    parser.add_argument("--qemu", default="qemu-system-arm", help="Путь к qemu-system-arm")
    parser.add_argument("--film", type=Path, help="Записать дополнительные снимки живого экрана")
    parser.add_argument("--fault", choices=["normal", "drop", "timeout", "once", "fragment"], default="normal")
    args = parser.parse_args()
    if args.uart_port is not None and not 1 <= args.uart_port <= 65535:
        parser.error("порт UART вне диапазона 1..65535")
    if args.film and (args.smoke or not args.firmware):
        parser.error("--film требует --firmware и используется отдельно от --smoke")
    if args.smoke and args.uart_port:
        parser.error("автоматические проверки с внесением сбоев требуют отдельного --firmware")
    if args.film:
        args.smoke = args.film
    ext = ".exe" if os.name == "nt" else ""
    binaries = args.build.resolve() / "lab"
    vectors = HERE.parent / "vectors"
    with ExitStack() as stack:
        capture = []
        if args.smoke:
            args.db = Path(stack.enter_context(tempfile.TemporaryDirectory())) / "demo.sqlite"
            args.out = args.smoke
            # The Windows offscreen plugin can substitute a box font for all glyphs.
            platform = "windows" if os.name == "nt" else "offscreen"
            os.environ.update(QT_QPA_PLATFORM=platform, QT_QUICK_BACKEND="software",
                              QT_SCALE_FACTOR="1", QT_QUICK_CONTROLS_STYLE="Basic")
            capture = ["--story", args.smoke]
            if args.firmware:
                capture.append("--firmware-test")
                if args.film:
                    capture.append("--film")
        uart = args.uart_port or 0
        if args.firmware:
            uart = stack.enter_context(emulator(args.firmware, args.qemu))
        args.db.parent.mkdir(parents=True, exist_ok=True)
        device = stack.enter_context(server([sys.executable, HERE / "device.py", "--port", "0",
                                             "--vectors", vectors, "--fault", args.fault]))
        port = stack.enter_context(server([binaries / ("tripole-labd" + ext), "--db", args.db,
                                           "--port", "0", "--device-port", device,
                                           "--uart-port", str(uart), "--vectors", vectors, "--seed"]))
        print(f"API http://127.0.0.1:{port}/api/v1   PDF {args.out.resolve()}", flush=True)
        return subprocess.call([binaries / ("tripole-lab" + ext), "--port", port, "--out", args.out, *capture])


if __name__ == "__main__":
    sys.exit(main())
