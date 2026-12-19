"""T12. Pace real loopback TCP input, validate stdout and all archived pairs."""
import argparse
import hashlib
import json
import platform
import re
import resource
import select
import socket
import struct
import subprocess
import tempfile
import time
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
G02 = (ROOT / "vectors/G02.trp").read_bytes()
EXPECTED = json.loads((ROOT / "tests/cases.json").read_text())["cases"][1]["expected"]


def frame(index):
    prefix = G02[:4] + struct.pack(">I", index) + G02[8:20]
    crc = zlib.crc32(prefix + G02[24:])
    return prefix + struct.pack(">I", crc) + G02[24:]


def require(cond, message):
    if not cond:
        raise RuntimeError(message)


def run(binary, directory, count, rate):
    with subprocess.Popen([binary, "serve", "--port", "0", "--archive", directory],
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE) as child:
        try:
            require(select.select([child.stderr], [], [], 10)[0], "startup timed out")
            first = child.stderr.readline().decode().strip()
            require(first.startswith("LISTENING 127.0.0.1:"), first)
            port = int(first.split(":")[-1])
            with socket.create_connection(("127.0.0.1", port), timeout=5) as sock:
                start = time.monotonic()
                for index in range(1, count + 1):
                    time.sleep(max(0, start + (index-1) / rate - time.monotonic()))
                    sock.sendall(frame(index))
                    require(select.select([child.stdout], [], [], 5)[0], "output timed out")
                    row = json.loads(child.stdout.readline())
                    require(row["session_id"] == index and row["result"] == EXPECTED, index)
                    if index % 600 == 0:
                        print("records", index, "elapsed", round(time.monotonic()-start, 2), flush=True)
            time.sleep(max(0, start + count/rate - time.monotonic()))
            seconds = time.monotonic()-start
            child.terminate()
            tail, err = child.communicate(timeout=3)
            require(child.returncode == 0 and not tail, err)
        finally:
            if child.poll() is None:
                child.kill()
                child.wait()
    metrics = {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", err.decode())}
    require(metrics["received"] == metrics["processed"] == count, metrics)
    require(metrics["peak_queue"] <= 8 and metrics["samples"] == min(count, 6000), metrics)
    records = sorted(Path(directory).glob("run-*/[0-9]*"))
    require(len(records) == count, len(records))
    for index, record in enumerate(records, 1):
        data = json.loads((record / "report.json").read_text())
        require(data["session_id"] == index and data["result"] == EXPECTED, index)
        require((record / "frame.trp").read_bytes() == frame(index), index)
    return dict(metrics, archive_verified=count, wall_seconds=round(seconds, 3),
                target_hz=rate, architecture=platform.machine(), kernel=platform.release(),
                rss_kib=resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss,
                binary_sha256=hashlib.sha256(binary.read_bytes()).hexdigest())


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, default=ROOT/"build/tripole")
    parser.add_argument("--count", type=int, default=6000)
    parser.add_argument("--hz", type=int, default=10)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    if not 0 < args.count <= 1_000_000 or not 0 < args.hz <= 10000:
        parser.error("count or frequency outside supported range")
    with tempfile.TemporaryDirectory() as temp:
        result = run(args.bin.resolve(), temp, args.count, args.hz)
    text = json.dumps(result, indent=2)
    if args.output:
        args.output.write_text(text + "\n")
    print(text)
