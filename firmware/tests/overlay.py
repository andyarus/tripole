"""Сверка банков GNU ld OVERLAY в ELF и фактических адресов выполнения в QEMU."""
import argparse
import json
from pathlib import Path
from queue import Empty, Queue
import struct
import subprocess
import threading

SLOT = 0x20000000
ROW = struct.Struct("<5I")  # точка входа, PC внутри функции, LMA, размер, результат


def require(test, reason):
    if not test:
        raise AssertionError(reason)


def inspect(image):
    data = image.read_bytes()
    require(data[:6] == b"\x7fELF\x01\x01", "expected ELF32 LE")
    offset, = struct.unpack_from("<I", data, 28)
    stride, count = struct.unpack_from("<HH", data, 42)
    segments = []
    for i in range(count):
        kind, _, vma, lma, size, _, flags, _ = struct.unpack_from("<8I", data, offset + i * stride)
        if kind == 1 and vma == SLOT and flags & 1:
            require(0 < size <= 1024 and lma + size <= 256 * 1024, "bank outside region")
            segments.append((lma, size))
    require(len(segments) == 2, "expected two executable banks at one VMA")
    a, b = sorted(segments)
    require(a[0] + a[1] == b[0], "expected consecutive LMA ranges")
    return a, b


def receive(image):
    cmd = ["qemu-system-arm", "-machine", "lm3s6965evb", "-display", "none", "-net", "none",
           "-monitor", "none", "-serial", "stdio", "-kernel", image]
    with subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE) as proc:
        result = Queue()
        reader = threading.Thread(target=lambda: result.put(proc.stdout.read(4 + 3 * ROW.size)),
                                  daemon=True)
        reader.start()
        try:
            return result.get(timeout=10)
        except Empty as exc:
            raise AssertionError("UART0 timeout in QEMU") from exc
        finally:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(2)
                except subprocess.TimeoutExpired:
                    proc.kill()
            reader.join(2)


def verify(image):
    segments = inspect(image)
    payload = receive(image)
    require(len(payload) == 64 and payload[:4] == b"OVL4", "invalid overlay UART report")
    rows = []
    for i, expected in enumerate([6400, 700, 6400]):
        entry, pc, load, length, value = ROW.unpack_from(payload, 4 + i * ROW.size)
        require((load, length) == segments[i % 2], "UART disagrees with ELF")
        require(entry == SLOT and SLOT <= pc < SLOT + length, "execution outside active bank")
        require(value == expected, "bank returned wrong value")
        rows.append(dict(vma=hex(entry), pc=hex(pc), lma=hex(load), size=length, result_us=value))
    return rows


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    args = parser.parse_args()
    print(json.dumps(verify(args.elf)))
