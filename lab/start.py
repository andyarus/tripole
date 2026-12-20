"""Запуск лаборатории. Один процесс симулятора и один процесс API на окно."""
from contextlib import ExitStack, contextmanager
import argparse
import os
from pathlib import Path
import queue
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=HERE.parent / "build")
    parser.add_argument("--db", type=Path, default=DEFAULT / "lab.sqlite")
    parser.add_argument("--out", type=Path, default=DEFAULT / "protocols")
    parser.add_argument("--smoke", type=Path, help="Проверка на отдельной временной базе, каталог снимков и PDF")
    parser.add_argument("--fault", choices=["normal", "drop", "timeout", "once", "fragment"], default="normal")
    args = parser.parse_args()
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
        args.db.parent.mkdir(parents=True, exist_ok=True)
        device = stack.enter_context(server([sys.executable, HERE / "device.py", "--port", "0",
                                             "--vectors", vectors, "--fault", args.fault]))
        port = stack.enter_context(server([binaries / ("tripole-labd" + ext), "--db", args.db,
                                           "--port", "0", "--device-port", device,
                                           "--vectors", vectors, "--seed"]))
        print(f"API http://127.0.0.1:{port}/api/v1   PDF {args.out.resolve()}", flush=True)
        return subprocess.call([binaries / ("tripole-lab" + ext), "--port", port, "--out", args.out, *capture])


if __name__ == "__main__":
    sys.exit(main())
