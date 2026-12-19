#!/usr/bin/env python3
"""Send known TRP1 inputs to a local test service."""
import argparse
import socket
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SAMPLES = {p.stem: p for p in (ROOT / "vectors").glob("*.trp")}


def transmit(port, name, fragment=0):
    data = SAMPLES[name].read_bytes()
    # Each connection ends after one record. In G04 this EOF occurs mid-frame.
    with socket.create_connection(("127.0.0.1", port), timeout=5) as sock:
        for start in range(0, len(data), fragment or len(data)):
            sock.sendall(data[start:start + (fragment or len(data))])
        sock.shutdown(socket.SHUT_WR)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cases", choices=sorted(SAMPLES), nargs="+")
    parser.add_argument("--port", type=int, default=45454)
    parser.add_argument("--fragment", type=int, default=0)
    parser.add_argument("--interval", type=float, default=1.5)
    opts = parser.parse_args()
    if opts.fragment < 0 or opts.interval < 0 or not 1 <= opts.port <= 65535:
        parser.error("invalid interval, fragment size, or port")
    for i, name in enumerate(opts.cases):
        if i:
            time.sleep(opts.interval)
        transmit(opts.port, name, opts.fragment)
        print(name, flush=True)
