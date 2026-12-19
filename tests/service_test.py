"""T05–T08, T10. Linux TCP, separate server process, no external network."""
import argparse
import json
import os
import re
import select
import socket
import struct
import subprocess
import tempfile
import time
import zlib
from contextlib import contextmanager
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CASES = {c["id"]: c for c in json.loads((ROOT / "tests/cases.json").read_text())["cases"]}
FRAMES = {p.stem: p.read_bytes() for p in (ROOT / "vectors").glob("*.trp")}


def check(condition, detail):
    if not condition:
        raise AssertionError(detail)


class Server:
    def __init__(self, process):
        self.proc = process
        self.pending = {process.stdout: b"", process.stderr: b""}
        message = self.line(process.stderr)
        match = re.fullmatch(rb"LISTENING 127\.0\.0\.1:(\d+)", message)
        check(match, message)
        self.address = ("127.0.0.1", int(match[1]))
        self.count = 0

    def connect(self):
        return socket.create_connection(self.address, timeout=3)

    def line(self, stream):
        deadline = time.monotonic() + 5
        while b"\n" not in self.pending[stream]:
            remaining = deadline - time.monotonic()
            check(remaining > 0 and select.select([stream], [], [], remaining)[0],
                  f"server stalled on {stream.name}")
            block = os.read(stream.fileno(), 65536)
            check(block, f"unexpected EOF, child status {self.proc.poll()}")
            self.pending[stream] += block
        text, _, self.pending[stream] = self.pending[stream].partition(b"\n")
        return text

    def receive(self, case=None):
        report = json.loads(self.line(self.proc.stdout))
        self.count += 1
        if case:
            check(report["session_id"] == int(case[1:]), report)
            check(report["result"] == CASES[case]["expected"], report)
            check(report["transfer"] == CASES[case]["transfer"], report)
            expected = CASES[case]["edges"] if case != "G04" else None
            check(report["edges"] == expected, report)
        return report

    def finish(self, *, peak=None, blocked_peer=None):
        start = time.monotonic()
        self.proc.terminate()
        if blocked_peer is not None:
            # Wait until the I/O thread processes SIGTERM before unblocking
            # the consumer. Otherwise communicate() could drain the queue first.
            blocked_peer.settimeout(1)
            check(blocked_peer.recv(1) == b"", "socket open while draining")
        out, err = self.proc.communicate(timeout=3)
        elapsed = time.monotonic() - start
        out = self.pending[self.proc.stdout] + out
        err = self.pending[self.proc.stderr] + err
        check(elapsed <= 3 and self.proc.returncode == 0, (elapsed, self.proc.returncode, err))
        check(blocked_peer is not None or not out, f"unexpected reports: {out[:500]}")
        tail = [json.loads(line) for line in out.splitlines()]
        values = dict(re.findall(r"(\w+)=(\d+)", err.decode()))
        for name in ("received", "processed"):
            check(int(values[name]) == self.count + len(tail), err)
        check(0 <= int(values["peak_queue"]) <= 8, err)
        if peak is not None:
            check(int(values["peak_queue"]) == peak, err)
        return tail


@contextmanager
def server(binary, directory=None):
    args = [binary, "serve", "--port", "0", "--timeout-ms", "500"]
    if directory:
        args += ["--archive", directory]
    with subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          bufsize=0, pipesize=4096) as process:
        try:
            yield Server(process)
            check(process.returncode == 0, "test did not shut down the service")
        finally:
            if process.poll() is None:
                process.kill()
                process.wait(timeout=3)


def archive_and_framing(binary, root):
    sequence = ["G01", "G02", "G01", "G03", "G04"]
    with server(binary, root) as s:
        with s.connect() as peer:
            peer.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            for b in FRAMES["G01"]:
                peer.sendall(bytes([b]))
            peer.sendall(b"".join(FRAMES[k] for k in sequence[1:]))
            peer.shutdown(socket.SHUT_WR)
            reports = [s.receive(k) for k in sequence]
            check(peer.recv(1) == b"", "server did not close after partial EOF")
        check(reports[-1]["error"] == dict(code="TRUNCATED", stage="body",
              received_bytes=36, expected_bytes=42), reports[-1])
        s.finish()

    first, = root.glob("run-*")
    with server(binary, root) as s:
        with s.connect() as peer:
            peer.sendall(FRAMES["G01"])
            check(s.receive("G01") == reports[0], "restart changed report")
        s.finish()
    check(len(list(root.glob("run-*"))) == 2, "restart reused a run")
    records = sorted(first.iterdir())
    check(len(records) == len(sequence), records)
    for path, case, report in zip(records, sequence, reports):
        check(json.loads((path / "report.json").read_bytes()) == report, path)
        data = path / "frame.trp"
        check((not data.exists()) if case == "G04" else data.read_bytes() == FRAMES[case], path)


def recovery(binary):
    with server(binary) as s:
        for cut in (7, 25):
            with s.connect() as peer:
                peer.sendall(FRAMES["G01"][:cut])
                error = s.receive()["error"]
                check(error["code"] == "TIMEOUT" and error["received_bytes"] == cut, error)
                check(peer.recv(1) == b"", "timeout left socket open")
        # Each new client has to recover from an interrupted header or body.
        for i in range(100):
            case = "G05" if i % 2 else "G01"
            cut = 1 + i % (len(FRAMES["G01"]) - 1)
            with s.connect() as peer:
                peer.sendall(FRAMES[case] + FRAMES["G01"][:cut])
            s.receive(case)
            error = s.receive()["error"]
            check(error == dict(code="TRUNCATED", stage="header" if cut < 24 else "body",
                                received_bytes=cut, expected_bytes=24 if cut < 24 else 42), error)
        for name, code in (("E01", "BAD_CRC"), ("E02", "LIMIT"),
                           ("E03", "VERSION"), ("E04", "BAD_TRANSITION")):
            with s.connect() as peer:
                data = FRAMES[name]
                peer.sendall(data[:24] if name in ("E02", "E03") else data)
                bad = s.receive()
                check(bad["error"]["code"] == code and bad["result"] is None, bad)
        with s.connect():
            pass  # EOF between records produces no report.
        with s.connect() as peer:
            peer.sendall(FRAMES["G02"] + b"TRP")
            s.receive("G02")
            s.finish()  # SIGTERM while a read is pending.


def large_frame():
    # The report cannot fit in the child stdout pipe. The worker must wait
    # for a reader, while the network thread can still fill its queue.
    count = 8193  # Exceed one pipe page even on 64 KiB Linux systems.
    body = b"".join(struct.pack(">IBB", i, 0, 1 - i % 2) for i in range(count))
    prefix = struct.pack(">4sIIII", b"TRP1", 50, 320000, count, len(body))
    return prefix + struct.pack(">I", zlib.crc32(prefix + body)) + body


def saturation(binary, stop_full):
    with server(binary) as s, s.connect() as peer:
        peer.sendall(large_frame())
        check(select.select([s.proc.stdout], [], [], 3)[0], "worker did not start writing")
        cases = ["G01", "G02", "G03", "G05", "G06", "G07", "G08", "G02"]
        if not stop_full:
            cases.append("G01")
        peer.sendall(b"".join(FRAMES[k] for k in cases))
        check(s.line(s.proc.stderr) == b"QUEUE_FULL", "missing saturation event")
        if stop_full:
            reports = s.finish(peak=8, blocked_peer=peer)
            check([r["session_id"] for r in reports] == [50] + [int(k[1:]) for k in cases],
                  "SIGTERM lost or reordered queued records")
        else:
            peer.shutdown(socket.SHUT_WR)
            check(s.receive()["session_id"] == 50, "first frame missing")
            for k in cases:
                s.receive(k)
            check(peer.recv(1) == b"", "read did not resume")
            s.finish(peak=8)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    executable = parser.parse_args().bin.resolve()
    with tempfile.TemporaryDirectory() as temp:
        archive_and_framing(executable, Path(temp))
    print("T05/T10: fragmented/coalesced frames, repeated IDs, incomplete transfer, restart OK")
    recovery(executable)
    print("T06/T08: deadlines, 100 reconnects, rejection, EOF and SIGTERM during read OK")
    saturation(executable, False)
    saturation(executable, True)
    print("T07/T08: saturation at 8, ordered resume and SIGTERM with full queue OK")
