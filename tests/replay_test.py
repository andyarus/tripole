"""Проверка публичной команды replay через реальные файлы и JSON."""
import argparse
import json
import os
from pathlib import Path
import random
import struct
import subprocess
import sys
import tempfile
import zlib

sys.dont_write_bytecode = True
from check_cases import verify

TESTS = Path(__file__).resolve().parent
VECTORS = TESTS.parent / "vectors"


def require(ok, message):
    if not ok:
        raise AssertionError(message)


def same(actual, expected, name):
    """Сравнение без неявного равенства false, 0 и 0.0 в Python."""
    require(json.dumps(actual, sort_keys=True) == json.dumps(expected, sort_keys=True),
            f"{name} — расхождение, получено {str(actual)[:300]}")


def replay(binary, path, exit_code, error_code=None):
    proc = subprocess.run([binary, "replay", path], capture_output=True, timeout=15)
    require(proc.returncode == exit_code,
            f"{path.name} — код {proc.returncode} вместо {exit_code}, {proc.stderr[:300]!r}")
    require(len(proc.stdout.splitlines()) == 1, f"{path.name} — ожидалась одна строка JSON")
    data = json.loads(proc.stdout)
    same([data["schema_version"], data["algorithm_version"]], [1, 1], path.name)
    if exit_code == 0:
        require(data["transfer"] == "complete" and data["error"] is None, path.name)
    else:
        transfer = "interrupted" if exit_code == 2 else "rejected"
        require(data["transfer"] == transfer and data["edges"] is None, path.name)
        require(data["error"]["code"] == error_code, f"{path.name} — {data['error']}")
        require(data["error"]["stage"] and proc.stderr, f"{path.name} — нет диагностики")
        if exit_code != 2:
            require(data["result"] is None, f"{path.name} — расчёт ошибочного кадра")
    return data


def vectors(binary):
    cases = json.loads((TESTS / "cases.json").read_text(encoding="utf-8"))["cases"]
    same([case["id"] for case in cases], [f"G{i:02}" for i in range(1, 9)], "cases.json")
    for number, case in enumerate(cases, start=1):
        path = VECTORS / f"{case['id']}.trp"
        cut = case["transfer"] == "interrupted"
        data = replay(binary, path, 2 if cut else 0, "TRUNCATED" if cut else None)
        same(data["result"], case["expected"], path.name)
        same(data["edges"], None if cut else case["edges"], path.name)
        same([data["session_id"], data["window_us"]], [number, case["window_us"]], path.name)
        if cut:
            same(data["error"], dict(code="TRUNCATED", stage="body", received_bytes=36,
                                     expected_bytes=42), path.name)
        if number == 1:
            same(replay(binary, path, 0), data, "повтор G01")
    for i, code in enumerate(["BAD_CRC", "LIMIT", "VERSION", "BAD_TRANSITION"], start=1):
        path = VECTORS / f"E{i:02}.trp"
        data = replay(binary, path, 3, code)
        if i in (2, 3):
            same([data["session_id"], data["window_us"]], [None, None], path.name)
            same(data["error"]["received_bytes"], 24, path.name)


def encode(events, window=10_000_000, session=1):
    body = b"".join(struct.pack(">IBB", *e) for e in events)
    header = struct.pack(">4sIIII", b"TRP1", session, window, len(events), len(body))
    return header + struct.pack(">I", zlib.crc32(header + body)) + body


def boundaries(binary, path):
    replay(binary, path, 4, "IO")  # Файла ещё нет.
    sample = (VECTORS / "G01.trp").read_bytes()
    for size in (0, 1, 23, 24, 25, len(sample) - 1):
        path.write_bytes(sample[:size])
        data = replay(binary, path, 2, "TRUNCATED")
        same(data["error"]["received_bytes"], size, f"префикс {size}")
        same(data["error"]["expected_bytes"], 24 if size < 24 else len(sample),
             f"префикс {size}")
        require(data["result"]["observation"] == "unavailable", f"префикс {size}")
    for extra in (b"\0", sample):
        path.write_bytes(sample + extra)
        replay(binary, path, 3, "TRAILING")
    for field, value, code in [(4, 0, "SESSION"), (8, 0, "WINDOW"), (8, 10_000_001, "WINDOW"),
                               (12, 0xffffffff, "LIMIT"), (16, 0xffffffff, "LENGTH")]:
        raw = bytearray(sample[:24])
        struct.pack_into(">I", raw, field, value)
        path.write_bytes(raw)
        replay(binary, path, 3, code)
    for events in [[(0, 3, 1)], [(0, 1, 2)], [(0, 1, 0)], [(10_000_001, 1, 1)],
                   [(1, 0, 1), (1, 0, 0)], [(2, 1, 1), (1, 0, 1)]]:
        path.write_bytes(encode(events))
        replay(binary, path, 3, "BAD_TRANSITION")


def check_record(binary, path, events, window, session):
    path.write_bytes(encode(events, window, session))
    data = replay(binary, path, 0)
    same([data["session_id"], data["window_us"]], [session, window], path.name)
    edges = [[t, "ABC"[pole], state] for t, pole, state in events]
    same(data["edges"], edges, f"переходы {session}")
    # Независимый расчёт Python использует все метки каждого канала.
    verify(dict(window_us=window, transfer="complete", edges=edges, expected=data["result"]))


def generated(binary, path):
    check_record(binary, path, [], 1, 1)
    maximum = [(i, 0, 1 - i % 2) for i in range(16_384)]
    check_record(binary, path, maximum, 10_000_000, 0xffffffff)
    rng = random.Random(5714)
    for session in range(100, 150):
        events = []
        for pole in range(3):
            # В одном канале метки уникальны, между каналами допускаются совпадения.
            times = sorted(rng.sample(range(101), rng.randrange(32)))
            events.extend((t, pole, 1 - i % 2) for i, t in enumerate(times))
        check_record(binary, path, sorted(events), 100, session)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    binary = parser.parse_args().binary.resolve(strict=True)
    vectors(binary)
    reader, writer = os.pipe()
    os.close(reader)
    with os.fdopen(writer, "wb") as sink:
        broken = subprocess.run([binary, "replay", VECTORS/"G01.trp"], stdout=sink, timeout=5)
    same(broken.returncode, 4, "ошибка записи при закрытом читателе")
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory).resolve() / "проверка записи.trp"
        boundaries(binary, path)
        generated(binary, path)
    print("replay OK — 12 примеров, границы формата и 50 записей с фиксированным зерном")


if __name__ == "__main__":
    main()
