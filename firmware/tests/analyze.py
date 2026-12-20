"""GCC -fanalyzer on our C code with real Cortex-M3 flags and kernel headers."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("build", type=Path, help="firmware CMake build directory")
args = parser.parse_args()
root = Path(__file__).resolve().parents[2]
items = (list((root / "firmware/app").glob("*.c")) +
         list((root / "firmware/platform").glob("*.c")) +
         list((root / "firmware/overlay").glob("*.c")) + [root / "src/codec.c"])
cache = (args.build/"CMakeCache.txt").read_text(encoding="utf-8")
kernel = Path(next(line.split("=",1)[1] for line in cache.splitlines()
                   if line.startswith("FREERTOS_KERNEL_DIR:")) or args.build / "_deps/kernel-src")
if not (kernel/"include/FreeRTOS.h").exists():
    raise FileNotFoundError(kernel)
compiler = "arm-none-eabi-gcc"
common = [compiler, "-mcpu=cortex-m3", "-mthumb", "-std=c11", "-ffreestanding",
          "-fanalyzer", "-O0", "-Werror", "-Wall", "-Wextra", "-Wpedantic",
          "-Iinclude", "-Ifirmware/app", "-Ifirmware/platform",
          "-isystem", str(kernel.resolve() / "include"),
          "-isystem", str(kernel.resolve() / "portable/GCC/ARM_CM3")]
checked = []
with tempfile.TemporaryDirectory() as tmp:
    for item in sorted(items):
        file = str(item.relative_to(root))
        subprocess.run([*common,"-c",file,"-o",str(Path(tmp)/"check.o")], check=True, cwd=root)
        checked.append(file)
print(json.dumps({"analyzer":subprocess.check_output([compiler,"-dumpfullversion"],text=True).strip(),
                  "flags":"-fanalyzer -O0 -Werror", "checked":checked}, indent=2))
