"""Modbus TCP ↔ Qt service ↔ SQLite. Only isolated loopback and a temporary DB."""
import http.client
import json
import socket
import struct
import sys
import tempfile
import threading
import time
import zlib
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from device import Device, MBAP, receive
from start import server

VECTORS = Path("vectors")


def check(ok, context):
    if not ok:
        raise AssertionError(context)


class TestDevice(Device):
    damage = None
    connections = 0

    def get_request(self):
        client = super().get_request()
        self.connections += 1
        return client

    def response(self, tid, request):
        self.requests.append((tid, request))
        reply = bytearray(super().response(tid, request))
        if self.damage is not None:
            reply[self.damage] ^= 1
        return reply


def check_registers(device):
    def exchange(pdu, expected):
        request = MBAP.pack(0xA123, 0, len(pdu) + 1, 1) + pdu
        sock.sendall(request[:2])
        sock.sendall(request[2:])
        header = MBAP.unpack(receive(sock, 7))
        check(header == (0xA123, 0, len(expected) + 1, 1), header)
        check(receive(sock, len(expected)) == expected, pdu)

    with socket.create_connection(device.server_address, timeout=2) as sock:
        exchange(bytes.fromhex("06 0000 0001"), b"\x86\x01")  # no writes
        exchange(bytes.fromhex("03 0014 0002"), b"\x83\x02")  # crosses O01
        exchange(bytes.fromhex("03 0000 0000"), b"\x83\x03")
        exchange(bytes.fromhex("03 0000 007e"), b"\x83\x03")
        exchange(bytes.fromhex("03 0000"), b"\x83\x03")
        exchange(bytes.fromhex("03 0000 0002"), b"\x03\x04TRO1")


def check_service(device, port):
    def runs(scenario=None, expected=200):
        conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
        try:
            path = "/api/v1/runs"
            if scenario:
                params = {"asset_id": 1, "plan_id": 1 if scenario[0] == "O" else 2,
                          "scenario": scenario}
                conn.request("POST", path, json.dumps(params), {"Content-Type": "application/json"})
            else:
                conn.request("GET", path)
            reply = conn.getresponse()
            obj = json.loads(reply.read())
            check(reply.status == expected, (reply.status, obj))
            return obj
        finally:
            conn.close()

    initial = runs()["total"]
    for case, address, count, session, spread in [
            ("O01", 0, 21, 9, 2400), ("O02", 32, 27, 10, 6400),
            ("G01", 64, 21, 1, 2340), ("G02", 96, 27, 2, 7340)]:
        device.fault = "fragment" if case == "O02" else "normal"
        run = runs(case, 201)
        check(device.requests[-1][1] == struct.pack(">BHH", 3, address, count), case)
        check(run["source"] == "modbus" and run["scenario"] == case, run)
        check(run["report"]["session_id"] == session, run)
        check(run["report"]["result"]["spread_us"] == spread, run)
    snapshot = runs()
    check(snapshot["total"] == initial + 4, snapshot["total"])

    # Never substitute the last known good frame. Retry only transport failures.
    def expect_failure(fault, offset=None):
        device.fault = fault
        device.damage = offset
        before = device.connections
        started = time.monotonic()
        check(runs("O01", 503)["error"], (fault, offset))
        check(time.monotonic() - started < 4, "unbounded retry")
        check(device.connections - before == (1 if fault == "normal" else 2), (fault, offset))
        check(runs() == snapshot, "saved stale data")

    expect_failure("drop")
    expect_failure("timeout")
    # Corrupt transaction, protocol, length, unit, function, byte count or payload.
    for offset in (1, 3, 5, 6, 7, 8, -1):
        expect_failure("normal", offset)

    # A different session and a shifted edge both have a valid frame CRC.
    original = device.blocks[0]
    device.blocks[0] = device.blocks[64]
    expect_failure("normal")
    altered = bytearray(original)
    altered[27] ^= 1
    altered[20:24] = struct.pack(">I", zlib.crc32(altered[:20] + altered[24:]))
    device.blocks[0] = bytes(altered)
    expect_failure("normal")
    device.blocks[0] = original

    device.fault = "once"
    before = device.connections
    recovered = runs("O02", 201)
    check(device.connections == before + 2, "fresh retry connection")
    check(device.requests[-1][0] != device.requests[-2][0], "transaction ID reused")
    check(recovered["report"]["session_id"] == 10, recovered)
    check(runs()["total"] == initial + 5, "duplicate retry")
    check(runs("G01", 201)["report"]["session_id"] == 1, "new reading after outage")
    check(runs()["total"] == initial + 6, "lost final run")


def main(binary):
    with tempfile.TemporaryDirectory() as folder, TestDevice(0, VECTORS) as device:
        device.requests = []
        worker = threading.Thread(target=device.serve_forever, daemon=True)
        worker.start()
        try:
            check_registers(device)
            cmd = [binary, "--port", "0", "--device-port", str(device.server_address[1]),
                   "--db", str(Path(folder) / "device.sqlite"), "--vectors", "vectors", "--seed"]
            with server(cmd) as port:
                check_service(device, int(port))
        finally:
            device.shutdown()
            worker.join()
    print("Modbus TCP: four scenarios, protocol validation, timeout and recovery OK")


if __name__ == "__main__":
    main(sys.argv[1])
