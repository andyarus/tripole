"""Нагрузка на локальный сервис и симулятор. Все БД временные.

Запуск из корня проекта: python lab/tests/benchmark.py ПУТЬ_К_tripole-labd
Один последовательный клиент, новое HTTP-соединение на запрос. Время от начала
запроса до чтения последнего байта ответа, без разбора JSON в клиенте.
Перцентили по ближайшему рангу, запросы в секунду по сумме этих интервалов.
"""
import argparse
from collections import Counter
from contextlib import closing, contextmanager
from http.client import HTTPConnection
import json
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import threading
from time import perf_counter_ns

ROOT = Path(__file__).resolve().parents[2]
# Сценарий, план, разновременность (мкс), собственное время (мкс), индекс пика.
CASES = (
    ("O01", 1, 2400, 33600, 420050),
    ("O02", 1, 6400, 37600, 470050),
    ("G01", 2, 2340, 306020, 956325),
    ("G02", 2, 7340, 311020, 971950),
)
WRITES = 1024


def check(condition, details):
    if not condition:
        raise AssertionError(details)


@contextmanager
def launch(*command):
    with subprocess.Popen(command, cwd=ROOT, stdout=subprocess.PIPE) as process:
        timer = threading.Timer(20, process.kill)
        timer.start()
        try:
            ready = process.stdout.readline().split()
            timer.cancel()
            check(len(ready) == 2 and ready[0] == b"READY", (command[0], ready))
            yield int(ready[1])
            check(process.poll() is None, ("unexpected exit", command[0]))
        finally:
            timer.cancel()
            if process.poll() is None:
                process.kill()


def request(port, route, payload=None):
    headers, body = {}, None
    if payload is not None:
        body = json.dumps(payload, ensure_ascii=False).encode()
        headers["Content-Type"] = "application/json"
    with closing(HTTPConnection("127.0.0.1", port, timeout=30)) as conn:
        start = perf_counter_ns()
        conn.request("GET" if body is None else "POST", "/api/v1/" + route, body, headers)
        response = conn.getresponse()
        data = response.read()
        elapsed = perf_counter_ns() - start
    check(response.status == (200 if body is None else 201), (route, response.status, data[:256]))
    return data, elapsed


def stats(times):
    ordered = sorted(times)
    n = len(times)
    return {
        "requests": n,
        "p50_ms": round(ordered[(n * 50 - 1) // 100] / 1e6, 3),
        "p95_ms": round(ordered[(n * 95 - 1) // 100] / 1e6, 3),
        "requests_per_s": round(n * 1e9 / sum(times), 1),
    }


def archive(port, expected):
    rows = []
    for offset in range(0, expected, 200):
        page = json.loads(request(port, f"runs?limit=200&offset={offset}")[0])
        check(page["total"] == expected, ("total", page["total"], expected))
        rows.extend(page["items"])
    check(len(rows) == len({row["id"] for row in rows}) == expected, "missing or duplicate ids")
    order = [(row["measured_at"], row["id"]) for row in rows]
    check(order == sorted(order, reverse=True), "archive order")
    return rows


def fill(port, results):
    seed = json.loads(request(port, "runs")[0])
    check(0 < seed["total"] == len(seed["items"]), "seed")
    rows = list(seed["items"])
    created = []
    timings = []
    for i in range(WRITES):
        scenario, plan, spread, own, _ = CASES[i % len(CASES)]
        payload = {"asset_id": 1 + i % 3, "plan_id": plan, "scenario": scenario}
        data, elapsed = request(port, "runs", payload)
        timings.append(elapsed)
        row = json.loads(data)
        result = row["report"]["result"]
        check(row["source"] == "modbus" and payload.items() <= row.items(), (i, "run"))
        check(result["observation"] == "complete" and result["spread_us"] == spread
              and result["own_us"] == own and row["exceeded"] is scenario.endswith("2"),
              (i, "analysis"))
        created.append(row)
    rows.extend(created)
    rows.sort(key=lambda r: (r["measured_at"], r["id"]), reverse=True)
    check(archive(port, len(rows)) == rows, "archive differs from POST responses")
    results["post_runs"] = stats(timings)
    results["summary"] = {
        "seed": seed["total"], "total": len(rows), "created": len(created),
        "created_by_scenario": dict(Counter(row["scenario"] for row in created)),
        "exceeded_created": sum(row["exceeded"] for row in created),
    }
    return rows, created


def waves(port, created):
    output = {}
    for label, width, bins, repetitions in (
        ("cold", 1_000_000, 1000, 4),
        ("overview", 1_000_000, 1000, 100),
        ("wide", 1_000_000, 4096, 100),
        ("zoom", 32_000, 1000, 100),
        ("samples", 1000, 1000, 100),
    ):
        timings = []
        for i in range(repetitions):
            scenario, _, _, _, peak = CASES[i % len(CASES)]
            start = 0 if width == 1_000_000 else peak - width // 2
            end = start + width
            route = f"runs/{created[i]['id']}/wave?start={start}&end={end}&bins={bins}"
            data, elapsed = request(port, route)
            timings.append(elapsed)
            wave = json.loads(data)
            check(wave["scenario"] == scenario and wave["unit"] == "A"
                  and wave["count"] == 1_000_000 and wave["start"] == start
                  and wave["end"] == end and wave["bins"] == bins, route)
            low, high = wave["min"], wave["max"]
            check(len(low) == len(high) == bins and all(0 <= a <= b <= 14
                  for a, b in zip(low, high)), route)
            check(high[((peak - start + 1) * bins - 1) // width] == 13.8, ("peak", route))
            if bins == width:
                check(low == high, ("raw samples", route))
        output[label] = {"window_samples": width, "bins": bins, **stats(timings)}
    return output


def integrity(path, expected):
    with closing(sqlite3.connect(path)) as db:
        check(db.execute("PRAGMA integrity_check").fetchall() == [("ok",)], "SQLite integrity")
        check(not db.execute("PRAGMA foreign_key_check").fetchall(), "foreign keys")
        check(db.execute("SELECT count(*) FROM runs").fetchone() == (expected,), "SQLite count")


def benchmark(binary, directory):
    results = {}
    database = directory / "source.sqlite"
    with launch(sys.executable, "lab/device.py", "--port", "0") as device, \
            launch(binary, "--port", "0", "--db", database, "--device-port", str(device),
                   "--seed") as port:
        results["service"] = json.loads(request(port, "health")[0])
        rows, created = fill(port, results)
        results["waves"] = waves(port, created)
        exports = {fmt: request(port, "export?format=" + fmt) for fmt in ("json", "csv")}
    integrity(database, len(rows))

    # После перезапуска проверяем сохранность и повторную инициализацию с --seed.
    with launch(binary, "--port", "0", "--db", database, "--seed") as port:
        check(archive(port, len(rows)) == rows, "persistence after restart")
    results["exchange"] = {}
    for fmt, (data, export_time) in exports.items():
        target = directory / (fmt + ".sqlite")
        with launch(binary, "--port", "0", "--db", target) as port:
            reply, import_time = request(port, "import", {"format": fmt, "data": data.decode()})
            check(json.loads(reply) == {"imported": len(rows)}, ("import", fmt))
            check(archive(port, len(rows)) == rows, ("restored records", fmt))
            check(request(port, "export?format=" + fmt)[0] == data, ("re-export", fmt))
        integrity(target, len(rows))
        results["exchange"][fmt] = {
            "bytes": len(data), "export_ms": round(export_time / 1e6, 3),
            "import_ms": round(import_time / 1e6, 3), "identical": True,
        }
    results["sqlite_integrity"] = "ok"
    results["restart"] = "ok"
    return results


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("labd", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as folder:
        print(json.dumps(benchmark(args.labd.resolve(), Path(folder)), indent=2))
