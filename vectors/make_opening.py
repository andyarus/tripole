"""Создание и побайтовая сверка двух синтетических записей отключения."""
import argparse
import sys

sys.dont_write_bytecode = True
from make_vectors import ROOT, frame

COMMON = [(31200, "A", 0), (32100, "B", 0)]
OPENINGS = {
    "O01": (9, COMMON + [(33600, "C", 0)]),
    "O02": (10, COMMON + [(37600, "C", 0), (37950, "C", 1), (38300, "C", 0)]),
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="проверить без перезаписи")
    args = parser.parse_args()
    for name, (session, edges) in OPENINGS.items():
        path = ROOT / f"{name}.trp"
        expected = frame(session, 80_000, edges, magic=b"TRO1")
        if args.check:
            if not path.is_file() or path.read_bytes() != expected:
                raise SystemExit(f"Отсутствует или отличается файл {path.name}")
        else:
            path.write_bytes(expected)
        print(f"{path.name}  {len(expected)} байт  OK")


if __name__ == "__main__":
    main()
