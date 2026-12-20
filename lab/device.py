"""Локальный имитатор. Только чтение синтетических кадров из vectors/."""
import argparse
import os
import socketserver
import struct
import threading
import time
from pathlib import Path

BLOCKS = {0: ("O01", 21), 32: ("O02", 27), 64: ("G01", 21), 96: ("G02", 27)}
FAULTS = ("normal", "drop", "timeout", "fragment", "once")
MBAP = struct.Struct(">HHHB")


def receive(sock, size):
    data = bytearray()
    while len(data) < size:
        part = sock.recv(size - len(data))
        if not part:
            raise EOFError
        data.extend(part)
    return bytes(data)


class Handler(socketserver.BaseRequestHandler):
    def handle(self):
        sock = self.request
        sock.settimeout(2)
        try:
            while True:
                tid, protocol, length, unit = MBAP.unpack(receive(sock, MBAP.size))
                if protocol != 0 or unit != 1 or not 2 <= length <= 254:
                    return
                pdu = receive(sock, length - 1)
                reply = self.server.response(tid, pdu)
                fault = self.server.next_fault()
                if fault == "timeout":
                    time.sleep(1.5)
                    return
                if fault == "drop":
                    sock.sendall(reply[:5])
                    return
                if fault == "fragment":
                    for part in (reply[:3], reply[3:8], reply[8:12], reply[12:]):
                        sock.sendall(part)
                        time.sleep(0.01)
                else:
                    sock.sendall(reply)
        except (EOFError, OSError):
            return


class Device(socketserver.ThreadingTCPServer):
    daemon_threads = True
    allow_reuse_address = os.name == "posix"  # быстрый перезапуск после обрыва

    def __init__(self, port, vectors, fault="normal"):
        self.blocks = {}
        for address, (name, words) in BLOCKS.items():
            path = vectors / (name + ".trp")
            frame = path.read_bytes()
            if len(frame) != 2 * words:
                raise ValueError(f"{path}: ожидалось {2 * words} байт")
            self.blocks[address] = frame
        self.fault = fault
        self.lock = threading.Lock()
        super().__init__(("127.0.0.1", port), Handler)

    def next_fault(self):
        with self.lock:
            if self.fault == "once":
                self.fault = "normal"
                return "drop"
            return self.fault

    def response(self, tid, request):
        pdu = self.read_registers(request)
        return MBAP.pack(tid, 0, len(pdu) + 1, 1) + pdu

    def read_registers(self, request):
        if request[0] != 3:
            return bytes((request[0] | 0x80, 1))
        if len(request) != 5:
            return bytes((0x83, 3))
        _, start, count = struct.unpack(">BHH", request)
        if not 1 <= count <= 125:
            return bytes((0x83, 3))
        for address, data in self.blocks.items():
            offset = (start - address) * 2
            end = offset + count * 2
            if 0 <= offset and end <= len(data):
                return bytes((3, count * 2)) + data[offset:end]
        return bytes((0x83, 2))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=0)
    parser.add_argument("--vectors", type=Path,
                        default=Path(__file__).resolve().parents[1] / "vectors")
    parser.add_argument("--fault", choices=FAULTS, default="normal")
    args = parser.parse_args()
    if not 0 <= args.port <= 65535:
        parser.error("--port должен быть в диапазоне 0..65535")
    try:
        with Device(args.port, args.vectors, args.fault) as device:
            print("READY", device.server_address[1], flush=True)
            device.serve_forever()
    except KeyboardInterrupt:
        pass
    except (OSError, ValueError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
