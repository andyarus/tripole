"""Test PDF export from real CLI reports, including failed captures and collisions."""

import argparse
import copy
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from PySide6.QtGui import QGuiApplication, QImage
from viewer.protocol import export_pdf

LIMITS = {"spread_us": 5000, "bounce_us": 1000}


def check(ok, detail):
    if not ok:
        raise AssertionError(detail)


def replay(binary, sample):
    run = subprocess.run([binary, "replay", ROOT / "vectors" / (sample + ".trp")],
                         capture_output=True, timeout=10)
    expected = {"G04": 2, "E01": 3}.get(sample, 0)
    check(run.returncode == expected, (sample, run.stderr))
    return json.loads(run.stdout)


def refuse(data, dest, limits=LIMITS):
    try:
        export_pdf(data, dest, limits)
    except ValueError:
        check(not dest.exists(), "a rejected measurement left a file")
        return
    raise AssertionError("invalid report or limit accepted")


def inspect_page(path, opening):
    text = subprocess.check_output(["pdftotext", "-layout", path, "-"], timeout=15).decode()
    check(text.count("\f") == 1, "one page expected")
    words = (["TRO1", "Отключение", "Первое размыкание", "6,400", "37,600", "0,700"]
             if opening else
             ["TRP1", "Включение", "Первое замыкание", "7,340", "311,020", "0,800"])
    for word in words + ["СИНТЕТИЧЕСКИЕ ДАННЫЕ", "не являются нормативами", "Выше порога"]:
        check(word in text, word)
    check(str(path.parent) not in text and "PRIVATE-KEY" not in text, "private context")
    ppm = subprocess.check_output(["pdftoppm", "-singlefile", "-r", "144", path], timeout=15)
    page = QImage.fromData(ppm)
    check(abs(page.width() - 1190) <= 2 and abs(page.height() - 1684) <= 2, "A4 page")
    # Verify the initial and final state of every curve in the rasterised PDF.
    for i, ink in enumerate(("#007a67", "#2463aa", "#ad4e15")):
        top = 550 + 100 * i
        for x, high in ((208, opening), (998, not opening)):
            y = top + (0 if high else 51)
            check(any(page.pixelColor(x, y + d).name() == ink for d in (-1, 0, 1)),
                  f"channel {i} at {x}, {y}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("binary", nargs="?", type=Path)
    parser.add_argument("--bin", type=Path)
    args = parser.parse_args()
    binary = (args.bin or args.binary or ROOT / "build" / "tripole").resolve()
    app = QGuiApplication.instance() or QGuiApplication([sys.argv[0]])
    check(isinstance(app, QGuiApplication), "GUI application required")
    with tempfile.TemporaryDirectory() as scratch:
        folder = Path(scratch)
        for sample in ("G03", "G04", "G06", "E01"):
            refuse(replay(binary, sample), folder / "invalid.pdf")
        g01 = replay(binary, "G01")
        for k, bad in (("edges", []), ("operation", "open"), ("error", {}),
                       ("window_us", 1), ("session_id", True)):
            refuse({**g01, k: bad}, folder / "bad.pdf")
        for k, v in (("spread_us", -1), ("bounce_us", True), ("spread_us", 10_000_001)):
            refuse(g01, folder / "bad.pdf", {**LIMITS, k: v})
        for k in ("spread_us", "own_us"):
            bad = copy.deepcopy(g01)
            bad["result"][k] += 1
            refuse(bad, folder / "bad.pdf")
        bad = copy.deepcopy(g01)
        bad["result"]["poles"]["D"] = {"bounce_us": 123400}
        refuse(bad, folder / "extra-pole.pdf")
        bad = replay(binary, "O02")
        bad["result"]["spread_us"] = 1
        refuse(bad, folder / "false-normal.pdf")
        check(not list(folder.iterdir()), "rejected reports left files")

        for sample in ("G01", "G02", "G05", "G07", "G08", "O01", "O02"):
            report = replay(binary, sample)
            report["key"] = "PRIVATE-KEY"
            path = folder / (sample + ".pdf")
            check(export_pdf(report, path, LIMITS) == path, "result path")
            data = path.read_bytes()
            check(data.startswith(b"%PDF-") and data.rstrip().endswith(b"%%EOF"), sample)

        saved = folder / "G01.pdf"
        original = saved.read_bytes()
        try:
            export_pdf(replay(binary, "G02"), saved, LIMITS)
        except FileExistsError:
            check(saved.read_bytes() == original, "existing PDF changed")
        else:
            raise AssertionError("expected FileExistsError")
        check(len(list(folder.iterdir())) == 7, "temporary files left behind")

        source = folder / "report.json"
        source.write_text(json.dumps(g01), encoding="utf-8")
        target = folder / "out.pdf"
        cli = [sys.executable, ROOT / "viewer/protocol.py", source, target,
               "--spread-us", "2340", "--bounce-us", "0"]
        subprocess.run(cli, check=True, timeout=20)
        expected = target.read_bytes()
        check(expected.startswith(b"%PDF-"), "CLI export")
        check(subprocess.run(cli, capture_output=True, timeout=20).returncode != 0,
              "CLI must refuse overwrite")
        check(target.read_bytes() == expected, "CLI changed existing PDF")
        if shutil.which("pdftotext") and shutil.which("pdftoppm"):
            inspect_page(folder / "G02.pdf", False)
            inspect_page(folder / "O02.pdf", True)
            text = subprocess.check_output(["pdftotext", target, "-"], timeout=15).decode()
            check("Выше порога" not in text, "threshold equality is not an overrun")
            print("Poppler: A4, Russian text, both waveform directions and threshold equality OK")
        else:
            print("Poppler unavailable, skipping PDF text and raster checks")
    print("PDF: CLI, seven complete records, invalid data, collisions and cleanup OK")


if __name__ == "__main__":
    main()
