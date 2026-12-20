"""CLI ↔ service ↔ separate SQLite databases, JSON and CSV."""
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from start import server


def check(ok, context):
    if not ok:
        raise AssertionError(context)


def service(binary, db, *, seed=False):
    args = [binary, "--db", str(db), "--port", "0", "--vectors", "vectors"]
    if seed:
        args.append("--seed")
    return server(args)


def cli(port, *args, error=None):
    cmd = [sys.executable, "-X", "utf8", "lab/exchange.py", "--port", port, *args]
    result = subprocess.run(cmd, capture_output=True, timeout=15)
    if error is None:
        check(result.returncode == 0, (args, result.stderr))
    else:
        check(result.returncode != 0 and error in result.stderr, (args, result.stderr))


def exercise(binary, folder):
    with service(binary, folder / "source.db", seed=True) as source:
        cli(source, "export", folder / "bad.txt", error=b".json")
        for fmt in ("json", "csv"):
            archive = folder / ("Протокол 1." + fmt)
            cli(source, "export", archive)
            data = archive.read_bytes()
            check("ВВ-110-027".encode() in data, "seed missing")
            archive.write_bytes(b"keep")
            cli(source, "export", archive, error=b"--force")
            check(archive.read_bytes() == b"keep", "overwrote existing archive")
            cli(source, "export", archive, "--force")
            check(archive.read_bytes() == data, "forced export differs")

            with service(binary, folder / (fmt + ".db")) as target:
                broken = data.replace(b"54524f31", b"54524f32", 1)
                check(broken != data, "fixture missing")
                archive.write_bytes(broken)
                cli(target, "import", archive, error=b"HTTP 400")
                archive.write_bytes(b"\xef\xbb\xbf" + data)
                cli(target, "import", archive)
                cli(target, "import", archive, error=b"HTTP 409")
                other = folder / ("copy." + fmt)
                cli(target, "export", other)
                check(other.read_bytes() == data, fmt + " round trip")
    print("Exchange: JSON, CSV, UTF-8 BOM, rollback, duplicate and overwrite checks OK")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        exercise(sys.argv[1], Path(tmp))
