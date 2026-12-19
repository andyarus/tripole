#!/usr/bin/env python3
"""T09: compare real x86-64 and emulated AArch64 CLI results on the same files."""
import argparse
import hashlib
import io
import json
import subprocess
import sys
import tempfile
from importlib.metadata import version
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ERRORS = {"G04": "TRUNCATED", "E01": "BAD_CRC", "E02": "LIMIT",
          "E03": "VERSION", "E04": "BAD_TRANSITION"}


def elf(path, machine):
    with path.open("rb") as stream:
        header = stream.read(20)
    # ELF64, little endian, version 1, e_machine = EM_X86_64 or EM_AARCH64.
    if header[:7] != b"\x7fELF\x02\x01\x01" or int.from_bytes(header[18:20], "little") != machine:
        raise ValueError(f"{path}: expected 64-bit little-endian ELF, e_machine={machine}")
    return {"e_machine": machine, "sha256": hashlib.sha256(path.read_bytes()).hexdigest()}


def run(command):
    p = subprocess.run(command, capture_output=True, timeout=30, check=False)
    if p.returncode not in (0, 2, 3) or not p.stdout:
        raise RuntimeError(f"{command[0]}: exit {p.returncode}: {p.stderr.decode(errors='replace')}")
    return p.returncode, p.stdout


def readv_regular_file(ql, fd, vec, vlen):
    # Qiling 1.4.6 reports the requested count even on EOF. For the regular
    # file used by replay, count bytes actually read, stopping at a short read.
    total = 0
    for i in range(vlen):
        base = ql.mem.read_ptr(vec + 16 * i)
        size = ql.mem.read_ptr(vec + 16 * i + 8)
        data = ql.os.fd[fd].read(size)
        if data:
            ql.mem.write(base, data)
        total += len(data)
        if len(data) < size:
            break
    return total


def qiling_run(binary, vector):
    # The emulator sees the current input in a fresh rootfs. The CLI is static.
    from qiling import Qiling
    from qiling.const import QL_VERBOSE

    with tempfile.TemporaryDirectory() as root:
        (Path(root) / "input.trp").write_bytes(vector.read_bytes())
        vm = Qiling([str(binary), "replay", "/input.trp"], root, verbose=QL_VERBOSE.OFF)
        stdout, stderr = io.BytesIO(), io.BytesIO()
        vm.os.stdout, vm.os.stderr = stdout, stderr
        vm.os.exit_code = -1  # A timeout without an exit syscall must not count as success.
        vm.os.set_syscall("readv", readv_regular_file)
        vm.run(timeout=30_000_000)
        if not stdout.getvalue():
            raise RuntimeError(f"Qiling: {stderr.getvalue()!r}")
        return vm.os.exit_code, stdout.getvalue()


def opening_expected(name, answer):
    # Independent reference values in microseconds for the two opening records.
    if name == "O01":
        session, c, bounce = 9, 33600, 0
        edges = [[31200, "A", 0], [32100, "B", 0], [33600, "C", 0]]
    else:
        session, c, bounce = 10, 37600, 700
        edges = [[31200, "A", 0], [32100, "B", 0], [37600, "C", 0],
                 [37950, "C", 1], [38300, "C", 0]]
    if (answer.get("operation") != "open" or answer["session_id"] != session
            or answer["window_us"] != 80000 or answer["transfer"] != "complete"
            or answer["edges"] != edges):
        raise ValueError(f"{name}: opening metadata or transitions differ")
    return {
        "observation": "complete",
        "poles": {
            "A": {"status": "open", "first_us": 31200, "bounce_us": 0},
            "B": {"status": "open", "first_us": 32100, "bounce_us": 0},
            "C": {"status": "open", "first_us": c, "bounce_us": bounce},
        },
        "pairs_us": {"AB": 900, "BC": c - 32100, "AC": c - 31200},
        "spread_us": c - 31200,
        "own_us": c,
    }


def check(name, native, arm, cases):
    if native != arm:
        raise ValueError(f"{name}: x86-64 and AArch64 differ: {native!r} vs {arm!r}")
    code, data = native
    answer = json.loads(data)
    expected_code = 3 if name.startswith("E") else 2 if name == "G04" else 0
    error = answer["error"]["code"] if answer["error"] else None
    if code != expected_code or error != ERRORS.get(name):
        raise ValueError(f"{name}: unexpected exit status or error: {code}, {error}")
    if name.startswith("O"):
        expected = opening_expected(name, answer)
    else:
        if "operation" in answer:
            raise ValueError(f"{name}: unexpected operation in TRP1 output")
        expected = cases.get(name, {}).get("expected")
    # JSON comparison must distinguish zero, false and null.
    if json.dumps(answer["result"], sort_keys=True) != json.dumps(expected, sort_keys=True):
        raise ValueError(f"{name}: result differs from control values")
    return {"case": name, "exit": code, "error": error,
            "spread_us": expected["spread_us"] if expected else None,
            "stdout_sha256": hashlib.sha256(data).hexdigest()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--native", type=Path, required=True)
    parser.add_argument("--arm", type=Path, required=True)
    parser.add_argument("--emulator", default="qemu-aarch64",
                        help="QEMU user mode executable, or 'qiling' for static ELF")
    parser.add_argument("--sysroot", type=Path, help="QEMU -L for dynamic executables")
    parser.add_argument("--output", type=Path, help="write JSON after all checks pass")
    args = parser.parse_args()
    native, arm = args.native.resolve(), args.arm.resolve()
    report = {"native": elf(native, 62), "arm": elf(arm, 183), "cases": []}
    if args.emulator == "qiling":
        if args.sysroot:
            parser.error("--sysroot is only valid for QEMU")
        report["readv_adapter"] = "regular file, count bytes actually returned"
        report["emulator"] = f"Qiling {version('qiling')} / Unicorn {version('unicorn')}"
    else:
        report["emulator"] = subprocess.check_output(
            [args.emulator, "--version"], text=True, timeout=10).splitlines()[0]
        prefix = [args.emulator] + (["-L", args.sysroot] if args.sysroot else [])

    print(report["emulator"])
    cases = {c["id"]: c for c in json.loads((ROOT / "tests" / "cases.json").read_text(
        encoding="utf-8"))["cases"]}
    names = [f"G{i:02}" for i in range(1, 9)]
    if sorted(cases) != names:
        raise ValueError("Expected G01 through G08")
    # Preserve the original twelve rows for older report readers.
    names.extend(f"E{i:02}" for i in range(1, 5))
    names.extend(("O01", "O02"))
    for name in names:
        vector = ROOT / "vectors" / f"{name}.trp"
        host_result = run([native, "replay", vector])
        arm_result = (qiling_run(arm, vector) if args.emulator == "qiling" else
                      run([*prefix, arm, "replay", vector]))
        row = check(name, host_result, arm_result, cases)
        report["cases"].append(row)
        print(f"{name}  exit={row['exit']}  {row['error'] or 'OK'}  identical")
    if args.output:
        args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"{len(names)}/{len(names)} identical CLI outputs and exit codes")


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, subprocess.SubprocessError, RuntimeError) as exc:
        sys.exit(str(exc))
