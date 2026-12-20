"""Проверка потока реального UART0 QEMU независимым декодером. Только stdlib."""

import argparse
from contextlib import contextmanager
import hashlib
import json
from pathlib import Path
import socket
import struct
import subprocess
import time
import zlib

ROOT = Path(__file__).resolve().parents[2]
HOST = "127.0.0.1"
NAMES = ("O01", "O02", "G01", "G02")
VECTORS = {name: (ROOT / "vectors" / (name + ".trp")).read_bytes() for name in NAMES}
TASKS = ("acquire", "filter", "encode", "uart", "diagnostics")
QUEUES = ("raw", "filtered", "tx", "commands", "diagnostic")
FIELDS = ("firmware uptime_ms tick_hz flash_used ram_used flash_total ram_total dropped "
          "watchdogs faults noise rx_irqs bad_commands scenario generated transmitted "
          "commands min_stack").split()
HEADER = struct.Struct(">4sBBHII")


def check(ok, reason):
    if not ok:
        raise AssertionError(reason)


def free_port():
    with socket.socket() as s:
        s.bind((HOST, 0))
        return s.getsockname()[1]


@contextmanager
def qemu(image, uart, gdb=None):
    args = ["qemu-system-arm", "-machine", "lm3s6965evb", "-display", "none", "-net", "none",
            "-monitor", "none", "-kernel", str(image), "-chardev",
            f"socket,id=uart,host={HOST},port={uart},server=on,wait=off", "-serial", "chardev:uart"]
    if gdb:
        args.extend(["-S", "-gdb", f"tcp:{HOST}:{gdb}"])
    with subprocess.Popen(args, stdin=subprocess.DEVNULL) as proc:
        try:
            yield proc
        finally:
            proc.terminate()
            try:
                proc.wait(3)
            except subprocess.TimeoutExpired:
                proc.kill()


def connect(port, proc):
    deadline = time.monotonic() + 5
    while True:
        check(proc.poll() is None, f"QEMU terminated: {proc.returncode}")
        try:
            return socket.create_connection((HOST, port), timeout=1)
        except OSError:
            if time.monotonic() >= deadline:
                raise
            time.sleep(0.05)


def telemetry(data):
    v = struct.unpack(">58I", data)
    d = dict(zip(FIELDS, v))
    d["tasks"] = {}
    d["queues"] = {}
    check(v[0] == 0x400 and v[2] == 1000 and 1 <= v[13] <= 4, ("firmware", d))
    check(v[5:7] == (262144, 65536), ("board", v[5:7]))
    check(0 < v[3] <= 131072 and 0 < v[4] <= 49152, ("budget", v[3:5]))
    for i, name in enumerate(TASKS):
        priority, stack, free, runs, age = v[18 + 5*i:23 + 5*i]
        check(priority > 0 and 128 <= free <= stack, ("stack", name, free, stack))
        d["tasks"][name] = dict(priority=priority, stack=stack, free=free, runs=runs, age_ms=age)
    check(v[17] == min(t["free"] for t in d["tasks"].values()), "stack minimum")
    for i, name in enumerate(QUEUES):
        depth, capacity, peak = v[43 + 3*i:46 + 3*i]
        check(capacity > 0 and max(depth, peak) <= capacity, ("queue", name, depth, capacity, peak))
        d["queues"][name] = dict(depth=depth, capacity=capacity, peak=peak)
    return d


class Stream:
    """Оба счётчика принадлежат прошивке. Пропуски определяются по принятым номерам."""

    def __init__(self, sock):
        self.sock = sock
        self.buffer = bytearray()
        self.seq = {}
        self.good = self.reports = self.gaps = self.crc = self.short = 0
        self.diag = None

    def fill(self, count):
        while len(self.buffer) < count:
            self.sock.settimeout(3)
            data = self.sock.recv(4096)
            check(data, "UART disconnected")
            self.buffer.extend(data)

    def next(self):
        # При подключении посередине кадра отбрасываем только начальный хвост.
        if not self.seq:
            for _ in range(248):  # максимальная длина одного сообщения
                self.fill(4)
                if self.buffer.startswith(b"TP04"):
                    break
                del self.buffer[:1]
            else:
                raise AssertionError("UART framing not found")
        self.fill(HEADER.size)
        tag, kind, version, size, seq, crc = HEADER.unpack_from(self.buffer)
        check(tag == b"TP04" and version == 1 and seq and kind in (1, 2), ("header", self.buffer[:16]))
        check(size in ((42, 54) if kind == 1 else (232,)), ("length", kind, size))
        if kind in self.seq:
            delta = (seq - self.seq[kind]) % 0xffffffff
            check(0 < delta < 0x80000000, ("duplicate/reversed", kind, self.seq[kind], seq))
            if kind == 1:
                self.gaps += delta - 1
            else:
                check(delta == 1, ("lost diagnostic", self.seq[kind], seq))
        self.seq[kind] = seq
        end = HEADER.size + size
        self.fill(end)
        body = bytes(self.buffer[16:end])
        actual = zlib.crc32(self.buffer[:12] + body)
        if kind == 1 and actual != crc and self.buffer[22:26] == b"TP04":
            check(any(x[:6] == body[:6] for x in VECTORS.values()), "unexpected fragment")
            del self.buffer[:22]
            self.short += 1
            return "short"
        del self.buffer[:end]
        if kind == 2:
            check(actual == crc, "bad diagnostic CRC")
            d = telemetry(body)
            if self.diag:
                check(d["uptime_ms"] > self.diag["uptime_ms"], "stopped clock or reboot")
                for key in ("dropped", "watchdogs", "noise", "rx_irqs", "generated", "transmitted"):
                    check(d[key] >= self.diag[key], ("counter regression", key, d))
            self.diag = d
            self.reports += 1
            return "report"
        check(body in VECTORS.values(), ("not a v0.3 frame", seq, body.hex()))
        check(zlib.crc32(body[:20] + body[24:]) == struct.unpack_from(">I", body, 20)[0],
              ("inner CRC", seq))
        if actual != crc:
            self.crc += 1
            return "crc"
        self.good += 1
        return next(k for k, v in VECTORS.items() if v == body)

    def until(self, target, condition=lambda d: True, timeout=5):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if self.next() == target and condition(self.diag):
                return self.diag
        raise AssertionError(("deadline", target, self.seq, self.diag))

    def counts(self):
        return dict(measurements=self.good, diagnostics=self.reports, sequence_gaps=self.gaps,
                    crc_errors=self.crc, truncated=self.short)


def progress(first, last, elapsed):
    seconds = (last["uptime_ms"] - first["uptime_ms"]) / 1000
    check(seconds > 0, "no firmware time elapsed")
    ratio = elapsed / seconds
    warning = abs(1.0 - ratio) > 0.10
    print(f"Clock host={elapsed:.3f}s MCU={seconds:.3f}s host/MCU={ratio:.4f}"
          + (" WARNING: host and virtual clock differ by more than 10%" if warning else ""),
          flush=True)
    check(abs(1.0 - ratio) <= 0.25, ("host/MCU clock ratio", ratio))
    for name in TASKS:
        check(last["tasks"][name]["runs"] > first["tasks"][name]["runs"], ("no progress", name))
    check(last["noise"] > first["noise"], "no noise filtered")
    check(last["transmitted"] > first["transmitted"], "no transmission")
    return dict(host_per_mcu=round(ratio, 5), clock_warning=warning)


def write(path, result):
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + ".part")
    tmp.write_text(json.dumps(result, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    tmp.replace(path)


def soak(stream, seconds, result, path):
    first = stream.until("report")
    start = time.monotonic()
    first_good, first_reports = stream.good, stream.reports
    result.update(requested_s=seconds, first=first, checkpoints=[])
    milestone = 60
    while True:
        packet = stream.next()
        check(packet in ("report", "O02"), ("unexpected packet", packet))
        check(not (stream.gaps or stream.crc or stream.short), stream.counts())
        if packet != "report":
            continue
        d = stream.diag
        check(not (d["faults"] or d["watchdogs"] or d["dropped"] or d["bad_commands"]), d)
        check(all(t["age_ms"] < 1300 for t in d["tasks"].values()), "heartbeat timeout")
        elapsed = time.monotonic() - start
        age = (d["uptime_ms"] - first["uptime_ms"]) / 1000
        complete = min(elapsed, age) >= seconds
        if elapsed < milestone and not complete:
            continue
        clock = progress(first, d, elapsed)
        count = stream.good - first_good
        reports = stream.reports - first_reports
        check(abs(count - 4*age) <= 2, ("measurement rate", age, count))
        check(abs(reports - 2*age) <= 1, ("diagnostic rate", age, reports))
        entry = dict(elapsed_s=round(elapsed, 3), firmware_s=age, measurements=count,
                     diagnostics=reports, rate_hz=round(count/elapsed, 4), min_stack=d["min_stack"], **clock)
        result["checkpoints"].append(entry)
        result.update(entry, last=d, sequence_gaps=stream.gaps, crc_errors=stream.crc,
                      truncated=stream.short)
        print("UART", entry, flush=True)
        if complete:
            return
        write(path, result)
        milestone += 60


def exercise(stream, result):
    stream.until("O02")
    first = stream.until("report")
    start = time.monotonic()
    nominal = stream.until("report", lambda d: d["uptime_ms"] - first["uptime_ms"] >= 2000)
    duration = time.monotonic() - start
    result.update(progress(first, nominal, duration))
    result.update(first=first, nominal=nominal, clock_window_s=round(duration, 3))
    uptime = nominal["uptime_ms"] - first["uptime_ms"]
    check(abs((nominal["generated"] - first["generated"]) * 250 - uptime) <= 260,
          "unexpected acquisition period")
    check(not (nominal["dropped"] or nominal["watchdogs"] or nominal["faults"]), nominal)
    scenarios = {}
    for number, name in enumerate(NAMES, 1):
        old = stream.diag
        stream.sock.sendall(str(number).encode("ascii"))
        stream.until("report", lambda d: d["scenario"] == number and d["commands"] > old["commands"])
        stream.until(name)
        scenarios[name] = dict(seq=stream.seq[1], bytes=len(VECTORS[name]))
    result["matches_v03"] = scenarios
    check(not (stream.crc or stream.short or stream.gaps), stream.counts())

    # Отдельно контролируем, что после повреждённого пакета пришёл следующий,
    # а не просто любая телеметрия.
    for command, expected in [(b"c", "crc"), (b"t", "short")]:
        stream.sock.sendall(command)
        stream.until(expected)
        bad = stream.seq[1]
        stream.until("G02")
        check(stream.seq[1] == bad + 1, ("no immediate recovery", bad, stream.seq[1]))
        result[expected + "_recovered"] = [bad, stream.seq[1]]
    check((stream.crc, stream.short) == (1, 1), stream.counts())

    baseline = stream.until("report")
    stream.sock.sendall(b"b")
    burst = stream.until("report", lambda d: d["dropped"] > baseline["dropped"])
    stream.until("G02")
    raw = burst["queues"]["raw"]
    check(raw["peak"] == raw["capacity"] and stream.gaps > 0, ("burst", raw, stream.counts()))
    result["burst"] = dict(dropped=burst["dropped"] - baseline["dropped"], raw=raw, gaps=stream.gaps)
    check(not burst["faults"], "burst caused unexpected watchdog")

    stream.sock.sendall(b"h")
    fault = stream.until("report", lambda d: d["faults"] == 2, timeout=4)
    check(1300 <= fault["tasks"]["filter"]["age_ms"] < 2300, ("watchdog latency", fault))
    check(fault["watchdogs"] == baseline["watchdogs"] + 1, "watchdog counter")
    paused = stream.until("report")
    check(paused["faults"] == 2 and paused["watchdogs"] == fault["watchdogs"], paused)
    check(paused["tasks"]["filter"]["runs"] == fault["tasks"]["filter"]["runs"], "filter running")
    check(paused["generated"] > fault["generated"], "sampling stopped together with filter")
    stream.sock.sendall(b"r")
    restored = stream.until("report", lambda d: d["faults"] == 0)
    check(restored["tasks"]["filter"]["runs"] > paused["tasks"]["filter"]["runs"], "filter still stuck")
    stream.until("G02")
    result.update(stalled=fault, restored=restored)
    stream.sock.sendall(b"?")
    bad = stream.until("report", lambda d: d["bad_commands"] == baseline["bad_commands"] + 1)
    check(bad["rx_irqs"] > first["rx_irqs"] and bad["commands"] - first["commands"] == 9, bad)
    check((stream.crc, stream.short) == (1, 1), stream.counts())
    result.update(stream.counts(), before_disconnect=bad, last_seq=stream.seq[1])


def test(image, seconds, out):
    uart = free_port()
    version = subprocess.check_output(["qemu-system-arm", "--version"], text=True).splitlines()[0]
    result = dict(status="running", qemu=version, machine="lm3s6965evb", file=image.name,
                  sha256=hashlib.sha256(image.read_bytes()).hexdigest(),
                  mode="soak" if seconds else "faults")
    write(out, result)
    try:
        with qemu(image, uart) as proc:
            with connect(uart, proc) as sock:
                stream = Stream(sock)
                if seconds:
                    soak(stream, seconds, result, out)
                else:
                    exercise(stream, result)
            if not seconds:
                # QEMU продолжает выполнять тот же ELF без подключённого клиента.
                time.sleep(1.1)
                with connect(uart, proc) as sock:
                    stream = Stream(sock)
                    stream.until("G02")
                    after = stream.until("report")
                    check(after["uptime_ms"] > result["before_disconnect"]["uptime_ms"], "unexpected reboot")
                    check(stream.seq[1] > result["last_seq"] + 1, "no samples in disconnected interval")
                    check(after["watchdogs"] == result["stalled"]["watchdogs"] and not after["faults"], after)
                    check(not (stream.crc or stream.short or stream.gaps), stream.counts())
                    result.update(after_reconnect=after, resumed_seq=stream.seq[1])
    except BaseException as exc:
        result.update(status="failed", error=str(exc))
        write(out, result)
        raise
    result["status"] = "passed"
    write(out, result)
    print(f"{result['mode']} passed: {out}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--soak", type=int, metavar="SECONDS")
    args = parser.parse_args()
    if args.soak is not None and args.soak < 3:
        parser.error("minimum soak is 3 seconds")
    test(args.image.resolve(), args.soak, args.out)
