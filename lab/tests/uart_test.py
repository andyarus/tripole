"""Проверка приёмника с управляемым потоком байтов. Не является запуском FreeRTOS."""
from concurrent.futures import ThreadPoolExecutor
from contextlib import closing
from http.client import HTTPConnection
import json
from pathlib import Path
import socket
import struct
import sys
import time
import zlib

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from start import server


def check(ok, message):
    if not ok:
        raise AssertionError(message)


def packet(seq, payload, kind=1, version=1):
    header = struct.pack(">4sBBHI", b"TP04", kind, version, len(payload), seq)
    return header + struct.pack(">I", zlib.crc32(header + payload)) + payload


def report(seq, scenario=2, mask=0, depth=0, uptime=None):
    # Фикстура теста протокола. Не загружается рабочим приложением.
    tick = seq * 500 if uptime is None else uptime
    fields = [0x400, tick, 1000, 18000, 19000, 262144, 65536, 0, 0, mask, 9, 0, 0, scenario,
              seq, seq, 1, 512]
    for priority in (3, 2, 2, 1, 4):
        fields.extend((priority, 1024, 512, seq, 15))
    fields.extend((depth, 4, 3) * 5)
    return packet(seq, struct.pack(">58I", *fields), 2)


class Client:
    def __init__(self, port):
        self.port = int(port)

    def request(self, path="firmware", post=None, expect=200):
        with closing(HTTPConnection("127.0.0.1", self.port, timeout=5)) as conn:
            if post is None:
                conn.request("GET", "/api/v1/" + path)
            else:
                conn.request("POST", "/api/v1/" + path, json.dumps(post),
                             {"Content-Type": "application/json"})
            res = conn.getresponse()
            obj = json.loads(res.read())
            check(res.status == expect, (path, res.status, obj))
            return obj

    def wait(self, **fields):
        end = time.monotonic() + 4
        while True:
            obj = self.request()
            if all(obj[k] == v for k, v in fields.items()):
                return obj
            check(time.monotonic() < end, (fields, obj))
            time.sleep(0.02)

    def save(self, expect=201, plan=1):
        return self.request("firmware/save", {"asset_id": 1, "plan_id": plan}, expect)

    def command(self, value, expect=201):
        return self.request("firmware/command", {"command": value}, expect)


def exercise(api, peer, frame):
    api.wait(enabled=True, connected=True, live=False, can_save=False)
    api.save(503)
    for bad in ("", "12", "x", "\n", 1, None):
        api.command(bad, 400)
    api.request("firmware/save", {"asset_id": 1}, 400)
    peer.settimeout(3)
    api.command("2")
    check(peer.recv(8) == b"2", "command must consist of a single byte")
    blob = report(1) + packet(1, frame)
    peer.sendall(blob[:2])
    time.sleep(0.02)
    peer.sendall(blob[2:-3])
    api.wait(live=True, latest="", can_save=False)
    peer.sendall(blob[-3:])
    result = api.wait(seq=1, can_save=True, latest="O02", uptime_ms=500)
    check(len(result["tasks"]) == len(result["queues"]) == 5, result)
    api.save(400, plan=2)
    run = api.save()
    check(run["source"] == "firmware" and run["report"]["result"]["spread_us"] == 6400, run)
    api.save(409)

    damaged = bytearray(frame)
    damaged[-1] ^= 1
    peer.sendall(packet(2, frame)[:-1] + bytes([frame[-1] ^ 1]))
    api.wait(crc_errors=1, latest="", can_save=False)
    peer.sendall(packet(3, damaged))  # Внешняя CRC верна, внутренняя нет.
    api.wait(crc_errors=2)
    api.save(503)
    altered = bytearray(frame)
    altered[27] ^= 1
    altered[20:24] = struct.pack(">I", zlib.crc32(altered[:20] + altered[24:]))
    peer.sendall(packet(4, altered))  # Обе CRC верны, данные не соответствуют сценарию.
    api.wait(invalid=1, seq=1)
    peer.sendall(packet(5, frame, version=9) + packet(6, b"bad") + packet(0, frame))
    api.wait(invalid=4, received=1)
    peer.sendall(packet(7, frame)[:22] + report(2) + packet(8, frame))
    api.wait(invalid=5, seq=8, lost=6, received=2, can_save=True)
    peer.sendall(packet(8, frame) + packet(6, frame))
    api.wait(duplicates=2, seq=8, received=2, can_save=False)
    api.save(503)
    # Обрыв телеметрии перед коротким измерением не должен скрыть это измерение.
    peer.sendall(report(3)[:33] + packet(9, frame))
    api.wait(seq=9, received=3, invalid=6)
    peer.sendall(report(4, depth=5))
    api.wait(live=False, tasks=[], invalid=7, can_save=False)
    peer.sendall(report(5) + packet(10, frame))
    api.wait(live=True, diag_lost=2, lost=6, seq=10, can_save=True)
    api.command("h")
    check(peer.recv(1) == b"h", "hold command")
    peer.sendall(report(6, mask=2) + packet(11, frame))
    api.wait(seq=11, faults=2, can_save=False)
    api.save(503)
    api.command("r")
    check(peer.recv(1) == b"r", "resume command")
    peer.sendall(report(7) + packet(12, frame))
    api.wait(seq=12, faults=0, can_save=True)
    api.command("3")
    check(peer.recv(1) == b"3", "change scenario")
    peer.sendall(packet(13, frame))
    api.wait(seq=13, can_save=False)
    peer.sendall(report(8, scenario=3) + packet(14, Path("vectors/G01.trp").read_bytes()))
    api.wait(seq=14, can_save=True, latest="G01")
    check(api.save(plan=2)["report"]["result"]["spread_us"] == 2340, "closing")
    peer.sendall(report(9) + packet(15, frame))
    api.wait(seq=15, can_save=True)
    api.wait(latest="", can_save=False)
    api.save(503)
    api.wait(live=False, version="", uptime_ms=None, tasks=[], rate_hz=0)
    peer.sendall(packet(16, frame)[:21])
    api.wait(invalid=8, can_save=False)
    peer.sendall(report(10) + packet(17, frame))
    api.wait(live=True, can_save=True, seq=17, lost=7)
    peer.sendall(report(11, uptime=5000))
    api.wait(live=False, can_save=False, diag_seq=10, invalid=9)
    api.save(503)
    peer.sendall(report(12) + packet(18, frame))
    api.wait(live=True, can_save=True, seq=18, diag_lost=3)
    # Два обрыва, ложный заголовок и кандидат с неверной CRC перед целым кадром.
    partial = report(13)[:36] + report(14)[:32]
    peer.sendall(partial + packet(20, b"", kind=9) + packet(20, frame)[:-1] +
                 bytes([frame[-1] ^ 1]) + packet(19, frame))
    api.wait(seq=19, invalid=10, can_save=True)


def reset_without_disconnect(api, peer, frame):
    # Сброс CPU без перезапуска chardev. Один повтор не должен сбрасывать историю.
    peer.sendall(report(20) + packet(40, frame))
    before = api.wait(diag_seq=20, seq=40, can_save=True)
    peer.sendall(report(1) + report(2))
    api.wait(duplicates=before["duplicates"] + 2, live=True, reconnects=1)
    api.wait(live=False, can_save=False, reconnects=1)
    peer.sendall(report(3))
    api.wait(duplicates=before["duplicates"] + 3, diag_seq=20, reconnects=1)
    api.save(503)
    # Даже два старых отчёта с застывшим временем не доказывают прогресс.
    peer.sendall(report(4, uptime=1500))
    api.wait(duplicates=before["duplicates"] + 4, diag_seq=20, reconnects=1)
    peer.sendall(packet(9, frame) + report(5, uptime=2000))
    api.wait(reconnects=2, live=False, diag_seq=0, seq=0, can_save=False)
    api.save(503)


def delayed_modbus(binary):
    # Два тайм-аута по 600 мс блокируют обработку событий дольше предела
    # свежести. Задержавшийся в сокете пакет нельзя предлагать к записи.
    frame = Path("vectors/O02.trp").read_bytes()
    with socket.socket() as uart, socket.socket() as modbus, ThreadPoolExecutor(1) as client:
        for listener in (uart, modbus):
            listener.bind(("127.0.0.1", 0))
            listener.listen()
            listener.settimeout(5)
        with server([binary, "--port", "0", "--db", ":memory:", "--seed", "--vectors", "vectors",
                     "--uart-port", str(uart.getsockname()[1]),
                     "--device-port", str(modbus.getsockname()[1])]) as port:
            api = Client(port)
            with closing(uart.accept()[0]) as peer:
                peer.sendall(report(1) + packet(1, frame))
                api.wait(can_save=True)
                pending = client.submit(api.request, "runs",
                                        {"asset_id": 1, "plan_id": 1, "scenario": "O01"}, 503)
                with closing(modbus.accept()[0]):
                    peer.sendall(report(2) + packet(2, frame))
                    with closing(modbus.accept()[0]):
                        pending.result(timeout=5)
                api.wait(reconnects=1, connected=True, live=False, seq=0)
                api.save(503)
            with closing(uart.accept()[0]) as peer:
                peer.sendall(report(3) + packet(3, frame))
                api.wait(seq=3, received=2, live=True, can_save=True)
                api.save()


def main(binary):
    base = [binary, "--port", "0", "--db", ":memory:", "--seed", "--vectors", "vectors"]
    with server(base) as port:
        api = Client(port)
        api.wait(enabled=False, connected=False, live=False, seq=0, tasks=[])
        api.save(503)
        api.command("c", 503)
    with closing(socket.socket()) as listener:
        listener.bind(("127.0.0.1", 0))
        listener.settimeout(5)
        listener.listen()
        with server(base + ["--uart-port", str(listener.getsockname()[1])]) as port:
            api = Client(port)
            frame = Path("vectors/O02.trp").read_bytes()
            initial = api.request("runs")["total"]
            with closing(listener.accept()[0]) as peer:
                exercise(api, peer, frame)
            with closing(listener.accept()[0]) as peer:
                api.wait(reconnects=1, connected=True, live=False, seq=0)
                api.save(503)
                peer.sendall(report(1, uptime=0xfffffff0) + packet(0xffffffff, frame))
                api.wait(seq=0xffffffff, live=True)
                peer.sendall(report(2, uptime=484) + packet(1, frame))
                state = api.wait(seq=1, diag_seq=2, lost=7, can_save=True, uptime_ms=484)
                check(0 < len(state["events"]) <= 24 and state["crc_errors"] == 2, state)
                api.save()
                check(api.request("runs")["total"] == initial + 3, "unexpected insertions")
                reset_without_disconnect(api, peer, frame)
            with closing(listener.accept()[0]) as peer:
                peer.sendall(report(6) + packet(12, frame))
                api.wait(seq=12, diag_seq=6, reconnects=2, live=True, can_save=True)
                api.save()
    delayed_modbus(binary)
    print("UART receiver: framing, both CRCs, rollover, stale data, reconnect, CPU reset, SQLite OK")


if __name__ == "__main__":
    main(sys.argv[1])
