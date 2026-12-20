"""Проверка рабочего места вместе с API, базой, устройством и PDF."""
from pathlib import Path
import subprocess
import sys
import tempfile

with tempfile.TemporaryDirectory() as root:
    work = Path(root) / "Демо лаборатории"
    proc = subprocess.run([sys.executable, "lab/start.py", "--build", Path(sys.argv[1]).resolve().parents[1],
                    "--smoke", work, "--fault", "once"], timeout=80, stderr=subprocess.PIPE)
    if proc.returncode or b".qml:" in proc.stderr:
        raise AssertionError(proc.stderr)
    for step in range(18):
        shot = work / f"{step:02d}.png"
        if not shot.read_bytes().startswith(b"\x89PNG") or shot.stat().st_size < 10000:
            raise AssertionError(shot)
    pdf, = work.glob("*.pdf")
    data = pdf.read_bytes()
    if not data.startswith(b"%PDF-") or b"/ToUnicode" not in data or len(data) < 5000:
        raise AssertionError(pdf)
