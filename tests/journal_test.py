"""Check threshold decisions and archive filtering through the real QML loader."""

import argparse
import copy
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
os.environ.setdefault("QT_QUICK_BACKEND", "software")
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from PySide6.QtGui import QGuiApplication
from viewer.start import create_viewer


def check(ok, detail):
    if not ok:
        raise AssertionError(detail)


def replay(binary, name):
    run = subprocess.run([binary, "replay", ROOT / "vectors" / (name + ".trp")],
                         capture_output=True, timeout=10)
    expected = 3 if name.startswith("E") else 2 if name == "G04" else 0
    check(run.returncode == expected, (name, run.stderr))
    return json.loads(run.stdout)


def exercise(binary, root):
    path = root / "run-test" / "00000001" / "report.json"
    path.parent.mkdir(parents=True)
    viewer = create_viewer(root)
    win = viewer.window

    def load(report, accepted=True):
        path.write_text(json.dumps(report), encoding="utf-8")
        viewer.refresh()
        check(win.property("shown").toVariant() == ([0] if accepted else []), report)
        check(win.property("hasAll") == (accepted and
              (report["result"] or {}).get("observation") == "complete"), report)

    for name in ("G03", "G06", "G04", "E01", "E02", "E03", "E04", "G01", "O02"):
        report = replay(binary, name)
        load(report)
        if name in ("E03", "G01", "O02"):
            direction = {"E03": "Приём", "G01": "Включение", "O02": "Отключение"}[name]
            check(win.direction(win.property("current")) == direction, name)
            for mode, belongs in enumerate(("G01", "O02", "E03"), start=1):
                win.setProperty("filterChoice", mode)
                check(win.property("shown").toVariant() == ([0] if name == belongs else []),
                      (name, mode))
            win.setProperty("filterChoice", 0)
    check(win.property("exceeded"), "O02 must exceed the default spread threshold")

    opening = replay(binary, "O02")
    for keys, value in ((("result", "spread_us"), 1), (("result", "own_us"), 1),
                        (("result", "pairs_us", "AB"), 1),
                        (("result", "poles", "A", "first_us"), 1),
                        (("result", "poles", "A", "bounce_us"), 1),
                        (("edges", 0, 2), 1), (("edges", 0, 0), opening["window_us"])):
        bad = copy.deepcopy(opening)
        obj = bad
        for key in keys[:-1]:
            obj = obj[key]
        obj[keys[-1]] = value
        load(bad, accepted=False)

    bad = replay(binary, "G01")
    bad["result"]["poles"]["D"] = {"bounce_us": 123400}
    load(bad, accepted=False)
    bad = replay(binary, "G04")
    bad["result"]["observation"] = "complete"
    load(bad, accepted=False)
    load(opening)
    check(win.property("exceeded"), "restoring O02 must restore the alert")
    win.close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("binary", type=Path)
    binary = parser.parse_args().binary.resolve()
    app = QGuiApplication([sys.argv[0]])
    with tempfile.TemporaryDirectory() as tmp:
        exercise(binary, Path(tmp))
        app.processEvents()
    print("QML: directions, rejected frames, inconsistent reports and alert recovery OK")


if __name__ == "__main__":
    main()
