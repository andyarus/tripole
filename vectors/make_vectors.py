"""Создание и побайтовая сверка учебных входных файлов TRP1."""
import argparse
import json
from pathlib import Path
import struct
import zlib


ROOT = Path(__file__).resolve().parent
CASES = ROOT.parent / "tests" / "cases.json"
PREFIX = struct.Struct(">4sIIII")
EDGE = struct.Struct(">IBB")
MAX_EDGES = 16384


def frame(session_id, window_us, edges, *, magic=b"TRP1"):
    payload = b"".join(EDGE.pack(t, "ABC".index(pole), state) for t, pole, state in edges)
    prefix = PREFIX.pack(magic, session_id, window_us, len(edges), len(payload))
    return prefix + struct.pack(">I", zlib.crc32(prefix + payload)) + payload


def vectors():
    data = json.loads(CASES.read_text(encoding="utf-8"))
    cases = data["cases"]
    if data["schema_version"] != 1 or [c["id"] for c in cases] != [f"G{i:02}" for i in range(1, 9)]:
        raise ValueError("Нужны примеры G01–G08 версии 1 в порядке возрастания номера")
    window, edges = cases[0]["window_us"], cases[0]["edges"]
    for session_id, case in enumerate(cases, 1):
        if case["id"] == "G04":
            if (case["transfer"] != "interrupted" or case["window_us"] != window
                    or case["edges"] != edges[:-1]):
                raise ValueError("G04 должен содержать G01 без последнего перехода")
            # Сначала вычисляем CRC всего кадра G04 и только потом имитируем обрыв.
            yield "G04", frame(session_id, window, edges)[:-EDGE.size]
        else:
            if case["transfer"] != "complete":
                raise ValueError(f'Неожиданный обрыв в {case["id"]}')
            yield case["id"], frame(session_id, case["window_us"], case["edges"])

    # E01 отличается от корректного кадра с тем же номером одним битом поля CRC.
    damaged = bytearray(frame(101, window, edges))
    damaged[23] ^= 1
    yield "E01", bytes(damaged)
    # E02 превышает предел на один переход. Тело передано целиком.
    oversized = [(t, "A", 1 - t % 2) for t in range(MAX_EDGES + 1)]
    yield "E02", frame(102, window, oversized)
    yield "E03", frame(103, window, edges, magic=b"TRP2")
    yield "E04", frame(104, window, edges + [[306320, "A", 1]])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="только сверить файлы без записи")
    args = parser.parse_args()
    failed = []
    for name, data in vectors():
        path = ROOT / f"{name}.trp"
        if args.check:
            if not path.is_file() or path.read_bytes() != data:
                failed.append(path.name)
                continue
            action = "OK"
        else:
            path.write_bytes(data)
            action = "Записан"
        print(f"{action}  {path.name}  {len(data)} байт")
    if failed:
        raise SystemExit("Отсутствуют или отличаются файлы " + ", ".join(failed))


if __name__ == "__main__":
    main()
