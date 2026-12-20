"""Контроль ELF, векторов, образа Flash и двух независимых бюджетов линковки."""
import argparse
import json
from pathlib import Path
import struct
import subprocess

FLASH = 256 * 1024
SRAM = 64 * 1024
BASE = 0x20000000


def require(test, detail):
    if not test:
        raise ValueError(detail)


def check(folder, flash_limit=128 * 1024, ram_limit=48 * 1024):
    elf = folder / "tripole-fw.elf"
    binary = (folder / "tripole-fw.bin").read_bytes()
    link_map = (folder / "tripole-fw.map").read_bytes()
    require(b"__flash_used" in link_map and b"__ram_used" in link_map, "missing linker symbols")
    symbols = {}
    lines = subprocess.check_output(["arm-none-eabi-nm", "--defined-only", elf], text=True)
    for line in lines.splitlines():
        fields = line.split(maxsplit=2)
        if len(fields) == 3:
            symbols[fields[2]] = int(fields[0], 16)
    forbidden = {"malloc", "calloc", "realloc", "_malloc_r", "pvPortMalloc", "_sbrk"}
    require(not forbidden.intersection(symbols), "dynamic allocator linked into static image")
    require("vTaskStartScheduler" in symbols, "missing scheduler")

    # Пересчитываем занятый диапазон по загружаемым сегментам ELF32 LE.
    raw = elf.read_bytes()
    require(raw[:6] == b"\x7fELF\x01\x01", "expected ELF32 LE")
    machine, _, entry, start = struct.unpack_from("<HIII", raw, 18)
    require(machine == 40, "expected EM_ARM")
    stride, count = struct.unpack_from("<HH", raw, 42)
    flash_end, ram_end = 0, BASE
    have_msp = False
    for index in range(count):
        kind, offset, vma, lma, size, memsz, _, _ = struct.unpack_from("<8I", raw, start + index * stride)
        if kind != 1 or not memsz:  # PT_LOAD
            continue
        require(size <= memsz, "invalid ELF segment")
        if size:
            require(lma + size <= FLASH and offset + size <= len(raw), "image outside Flash")
            require(binary[lma:lma + size] == raw[offset:offset + size], "ELF and BIN differ")
            flash_end = max(flash_end, lma + size)
        if vma >= BASE:
            if vma == symbols["__msp_limit"]:
                require(not size and vma + memsz == BASE + SRAM, "invalid MSP reservation")
                have_msp = True
            else:
                require(vma + memsz <= symbols["__msp_limit"], "data overlaps MSP")
                ram_end = max(ram_end, vma + memsz)
        else:
            require(vma + memsz <= FLASH, "code outside Flash")
    require(have_msp and symbols["__msp_bytes"] == 2048, "missing 2 KiB MSP reservation")
    ram = ram_end - BASE + symbols["__msp_bytes"]
    require(ram == symbols["__ram_used"] and ram <= ram_limit, f"RAM budget or layout: {ram}")
    require(flash_end == len(binary) == symbols["__flash_used"] and flash_end <= flash_limit,
            f"Flash budget or layout: {flash_end}")
    vectors = struct.unpack_from("<80I", binary)
    require(vectors[0] == BASE + SRAM and vectors[1] == entry, "invalid reset vector")
    for slot, handler in {1: "Reset_Handler", 11: "SVC_Handler", 14: "PendSV_Handler",
                          15: "SysTick_Handler", 21: "UART0_Handler"}.items():
        require(vectors[slot] == symbols[handler] | 1, f"invalid Thumb vector {handler}")
    return {"flash_used": flash_end, "flash_total": FLASH, "flash_limit": flash_limit,
            "ram_used": ram, "ram_total": SRAM, "ram_limit": ram_limit,
            "msp_reserved": symbols["__msp_bytes"], "data": symbols["__data_end"] - BASE,
            "bss": symbols["__bss_end"] - symbols["__bss_start"]}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("--flash-limit", type=int, default=128 * 1024)
    parser.add_argument("--ram-limit", type=int, default=48 * 1024)
    args = parser.parse_args()
    result = check(args.build, args.flash_limit, args.ram_limit)
    (args.build / "memory.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(result))
