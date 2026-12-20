"""QEMU → UART0 → REST → SQLite. Четыре сценария, перезапуск и обмен JSON/CSV."""

import argparse
from contextlib import closing
from http.client import HTTPConnection
import json
from pathlib import Path
import sqlite3
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "lab"))
from start import emulator, server


def check(ok, reason):
    if not ok:
        raise AssertionError(reason)


def request(port, path, body=None, expected=None):
    method = "GET" if body is None else "POST"
    payload = None if body is None else json.dumps(body).encode()
    with closing(HTTPConnection("127.0.0.1", int(port), timeout=5)) as conn:
        conn.request(method, "/api/v1" + path, payload, {"Content-Type": "application/json"})
        response = conn.getresponse()
        data = response.read()
        status = expected or (200 if body is None else 201)
        check(response.status == status, (path, status, response.status, data[:300]))
        return data if path.startswith("/export?") else json.loads(data)


def wait_ready(port, scenario):
    deadline = time.monotonic() + 10
    while True:
        state = request(port, "/firmware")
        if state["live"] and state["can_save"] and state["latest"] == state["scenario"] == scenario:
            return
        if time.monotonic() >= deadline:
            raise TimeoutError((scenario, state))
        time.sleep(0.05)


def exports(port):
    return {fmt: request(port, "/export?format=" + fmt) for fmt in ("json", "csv")}


def test(binary, image, db):
    vectors = ROOT / "vectors"
    base = [binary.resolve(), "--port", "0", "--vectors", vectors, "--db"]
    saved, frames = [], []
    with emulator(image, "qemu-system-arm") as uart, \
            server(base + [db, "--seed", "--uart-port", str(uart)]) as port:
        check(request(port, "/health")["version"] == "0.4.0", "unexpected service version")
        for key, scenario, plan, spread in (("1", "O01", 1, 2400), ("2", "O02", 1, 6400),
                                            ("3", "G01", 2, 2340), ("4", "G02", 2, 7340)):
            request(port, "/firmware/command", {"command": key})
            wait_ready(port, scenario)
            row = request(port, "/firmware/save", {"asset_id": 1, "plan_id": plan})
            check(row["source"] == "firmware" and row["scenario"] == scenario
                  and row["asset_id"] == 1 and row["plan_id"] == plan
                  and row["report"]["result"]["spread_us"] == spread, row)
            saved.append(row)
            frames.append((row["id"], scenario, (vectors / f"{scenario}.trp").read_bytes()))
        archive = exports(port)

    with closing(sqlite3.connect(db)) as con:
        records = con.execute("SELECT id,scenario,frame FROM runs JOIN firmware_runs ON id=run_id ORDER BY id")
        check(records.fetchall() == frames, "UART frames in SQLite differ from the 0.3 vectors")
        check(not con.execute("PRAGMA foreign_key_check").fetchall(), "broken archive references")

    with server(base + [db]) as port:
        check(not request(port, "/firmware")["enabled"], "UART enabled after offline restart")
        request(port, "/firmware/save", {"asset_id": 1, "plan_id": 1}, expected=503)
        check(request(port, "/runs")["total"] == 12, "expected 8 demo and 4 UART measurements")
        for row in saved:
            check(request(port, f"/runs/{row['id']}") == row, ("changed on restart", row["id"]))
        check(exports(port) == archive, "exports changed on restart")

    for fmt, data in archive.items():
        with server(base + [":memory:"]) as port:
            result = request(port, "/import", {"format": fmt, "data": data.decode("utf-8")})
            check(result["imported"] == 12 and exports(port) == archive, ("round trip", fmt))
    print("PASS: QEMU UART0, REST, O01/O02/G01/G02, SQLite restart, JSON and CSV round trips")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("service", type=Path)
    parser.add_argument("image", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        test(args.service, args.image, Path(tmp) / "archive.sqlite")
