"""Проверка виртуальной последовательной линии и TCP-приёмника."""
import argparse
import json
import os
from pathlib import Path
import select
import socket
import subprocess
import sys
import tempfile
import termios

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import serial_sim as serial
from service_test import check, server


def line_tests():
    master, slave = os.openpty()
    try:
        serial._configure(slave)
        flags = termios.tcgetattr(slave)
        check(flags[4] == flags[5] == termios.B115200, "baud")
        check(flags[2] & termios.CSIZE == termios.CS8, "data bits")
        check(not flags[2] & (termios.CSTOPB | termios.PARENB | termios.CRTSCTS), "8N1")
        check(not flags[3] & (termios.ECHO | termios.ICANON), "raw mode")
    finally:
        os.close(master)
        os.close(slave)

    check(serial._seal(b"123456789")[-2:] == b"\x29\xb1", "CRC-16 check value")
    try:
        serial._instrument(b"\x01RG01\x00\x00")
    except ValueError as error:
        check("CRC" in str(error), error)
    else:
        raise AssertionError("serial peer accepted corrupt request")

    # Ни одна ошибка внешнего протокола не должна выйти за границу PTY.
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        probe.listen()
        for fault, exception in (("silent", TimeoutError), ("disconnect", EOFError),
                                 ("crc", ValueError)):
            try:
                serial.transmit_serial(probe.getsockname()[1], "G01", fault=fault,
                                       timeout=0.05 if fault == "silent" else 2.0)
            except exception as error:
                if fault == "crc":
                    check("CRC" in str(error), error)
            else:
                raise AssertionError(f"unreported line fault: {fault}")
            check(not select.select([probe], [], [], 0)[0], "line fault forwarded to TCP")


def end_to_end(binary, archive):
    errors = {"G04": "TRUNCATED", "E01": "BAD_CRC", "E02": "LIMIT",
              "E03": "VERSION", "E04": "BAD_TRANSITION"}
    with server(binary, archive) as service:
        for i, name in enumerate(serial.CASES, 1):
            path = serial.VECTORS / (name + ".trp")
            raw = serial.transmit_serial(service.address[1], name,
                                         fragment=4096 if name == "E02" else 1)
            check(raw == path.read_bytes(), f"PTY changed {name}")
            actual = service.receive()
            reference = subprocess.run([binary, "replay", path], capture_output=True, timeout=5)
            check(actual == json.loads(reference.stdout), f"replay differs for {name}")
            expected_code = 2 if name == "G04" else 3 if name in errors else 0
            check(reference.returncode == expected_code, (name, actual))
            check((actual["error"] or {}).get("code") == errors.get(name), (name, actual))
            run, = archive.glob("run-*")
            saved = run / f"{i:08}" / "frame.trp"
            if expected_code:
                check(not saved.exists(), f"bad frame archived: {name}")
            else:
                check(saved.read_bytes() == raw, f"archived bytes changed: {name}")
        service.finish()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    args = parser.parse_args()
    line_tests()
    print("PTY 115200 8N1: request/reply CRC, timeout and disconnect OK")
    with tempfile.TemporaryDirectory() as root:
        end_to_end(args.binary.resolve(), Path(root))
    print(f"PTY → TCP → archive: {len(serial.CASES)} cases match replay")
