"""Проверка TRO1 через replay, TCP и повторную обработку из архива."""
import argparse
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import zlib

sys.dont_write_bytecode = True
from replay_test import VECTORS, replay, require, same


def opening(events, window=80_000, session=11, magic=b"TRO1"):
    body = b"".join(struct.pack(">IBB", t, "ABC".index(channel), state)
                    for t, channel, state in events)
    header = struct.pack(">4sIIII", magic, session, window, len(events), len(body))
    return header + struct.pack(">I", zlib.crc32(header + body)) + body


def fixtures(binary):
    expected = {}
    for name, session, first_c, bounce, bc, spread in (
            ("O01", 9, 33_600, 0, 1500, 2400),
            ("O02", 10, 37_600, 700, 5500, 6400)):
        path = VECTORS / f"{name}.trp"
        edges = [[31_200, "A", 0], [32_100, "B", 0], [first_c, "C", 0]]
        if name == "O02":
            edges += [[37_950, "C", 1], [38_300, "C", 0]]
        require(path.read_bytes() == opening(edges, session=session), name)
        result = dict(observation="complete", poles={
            "A": dict(status="open", first_us=31_200, bounce_us=0),
            "B": dict(status="open", first_us=32_100, bounce_us=0),
            "C": dict(status="open", first_us=first_c, bounce_us=bounce),
        }, pairs_us=dict(AB=900, BC=bc, AC=spread), spread_us=spread, own_us=first_c)
        data = replay(binary, path, 0)
        same(data, dict(schema_version=1, algorithm_version=1, session_id=session,
                        window_us=80_000, operation="open", transfer="complete",
                        edges=edges, result=result, error=None), name)
        expected[name] = data

    # Для включения сохраняем побайтовый формат 0.1, в том числе порядок полей.
    g01 = json.loads((VECTORS.parent / "tests/cases.json").read_text(encoding="utf-8"))["cases"][0]
    old = dict(schema_version=1, algorithm_version=1, session_id=1, window_us=g01["window_us"],
               transfer="complete", edges=g01["edges"], result=g01["expected"], error=None)
    raw = subprocess.check_output([binary, "replay", VECTORS / "G01.trp"], timeout=15)
    require(raw == (json.dumps(old, separators=(",", ":")) + "\n").encode(), "G01 0.1")
    expected["G01"] = old
    return expected


def boundaries(binary, path):
    def run(blob, rc=0, code=None):
        path.write_bytes(blob)
        data = replay(binary, path, rc, code)
        require((data.get("operation") == "open") == blob.startswith(b"TRO1"), data)
        return data

    for t in (0, 80_000):
        result = run(opening([(t, name, 0) for name in "ABC"]))["result"]
        same([result["spread_us"], result["own_us"]], [0, t], "границы окна")
        for pole in result["poles"].values():
            same(pole, dict(status="open", first_us=t, bounce_us=0), "ноль и правая граница")

    for events, status in [([], "not_observed"), ([(1, "A", 0), (2, "A", 1)], "unstable")]:
        data = run(opening(events + [(3, "B", 0)]))
        result = data["result"]
        same(result["poles"]["A"], dict(status=status, first_us=None, bounce_us=None), status)
        same(result["poles"]["B"], dict(status="open", first_us=3, bounce_us=0), "полюс B")
        same(result["poles"]["C"]["status"], "not_observed", "полюс C")
        same(result["observation"], status, "приоритет статуса")
        same([result["pairs_us"], result["spread_us"], result["own_us"]], [None] * 3, status)

    events = [(0, "A", 0), (1, "B", 0), (2, "C", 0), (3, "A", 1),
              (5, "A", 0), (6, "A", 1), (8, "A", 0)]
    result = run(opening(events))["result"]
    same(result["poles"]["A"], dict(status="open", first_us=0, bounce_us=8), "два отскока")
    same([result["spread_us"], result["own_us"]], [2, 2], "первое размыкание")

    for bad in [[(1, "A", 1)], [(1, "B", 2)], [(80_001, "C", 0)],
                [(1, "B", 0), (1, "B", 1)], [(1, "C", 0), (2, "C", 0)]]:
        run(opening(bad), 3, "BAD_TRANSITION")
    run(opening([], magic=b"TR01"), 3, "VERSION")  # Цифра 0 вместо буквы O.
    original = (VECTORS / "O02.trp").read_bytes()
    run(b"TRP1" + original[4:], 3, "BAD_CRC")
    run(original[:-1] + b"\x01", 3, "BAD_CRC")
    run(original + b"\x00", 3, "TRAILING")
    for cut in (0, 3, 4, 23, 24, 48):
        data = run(original[:cut], 2, "TRUNCATED")
        same(data["result"]["observation"], "unavailable", "обрыв")
        same(data["error"]["expected_bytes"], 24 if cut < 24 else len(original), "длина")
    return data


def network(binary, root, expected, truncated):
    from service_test import server

    sequence = ["O02", "G01", "O01", "cut"]
    frames = {name: (VECTORS / f"{name}.trp").read_bytes() for name in expected}
    frames["cut"] = frames["O02"][:48]
    expected["cut"] = truncated
    with server(binary, root) as service:
        with service.connect() as peer:
            peer.sendall(frames["O02"][:2])
            peer.sendall(frames["O02"][2:] + b"".join(frames[k] for k in sequence[1:]))
        for name in sequence:
            same(service.receive(), expected[name], f"TCP {name}")
        with service.connect() as peer:
            peer.sendall(frames["O02"])
        same(service.receive(), expected["O02"], "восстановление TRO1")
        service.finish()

    run, = root.glob("run-*")
    records = sorted(run.iterdir())
    require(len(records) == len(sequence) + 1, records)
    for directory, name in zip(records, sequence + ["O02"]):
        same(json.loads((directory / "report.json").read_bytes()), expected[name], name)
        frame = directory / "frame.trp"
        if name == "cut":
            require(not frame.exists(), "обрыв опубликован как замер")
        else:
            require(frame.read_bytes() == frames[name], name)
            same(replay(binary, frame, 0), expected[name], f"повтор {name}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--core-only", action="store_true", help="проверить только replay")
    args = parser.parse_args()
    binary = args.binary.resolve(strict=True)
    expected = fixtures(binary)
    with tempfile.TemporaryDirectory() as folder:
        root = Path(folder)
        truncated = boundaries(binary, root / "edges.trp")
        print("TRO1 OK — отключение, дребезг, границы, ошибки и совместимость с TRP1")
        if not args.core_only:
            network(binary, root / "archive", expected, truncated)
            print("TRO1 OK — смешанный поток TCP, обрыв, восстановление и архив")


if __name__ == "__main__":
    main()
