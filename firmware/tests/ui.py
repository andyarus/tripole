"""Проверка Qt, UART и протокола PDF из распакованной сборки лаборатории."""
import argparse
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

from pypdf import PdfReader


def check_images(folder):
    # 00–03: обычная работа, CRC, watchdog, восстановление. 04–06: журнал и два масштаба.
    seen = set()
    for step in range(7):
        path = folder / f"{step:02d}.png"
        image = path.read_bytes()
        if (len(image) < 10000 or not image.startswith(b"\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR")
                or not image.endswith(b"IEND\xae\x42\x60\x82")):
            raise AssertionError(f"Неполный снимок {path.name}")
        width, height = struct.unpack_from(">II", image, 16)
        if width < 1120 or height < 750 or image in seen:
            raise AssertionError(f"Повторный или слишком маленький снимок {path.name}")
        seen.add(image)


def check_pdf(folder):
    pdf, = folder.glob("*.pdf")
    pages = PdfReader(pdf).pages
    if len(pages) != 2:
        raise AssertionError("Ожидается двухстраничный протокол")
    labels = [
        ("O02", "FreeRTOS", "UART", "ВВ-110-027", "Разновременность", "6,400", "0,700"),
        ("Осциллограммы", "Состояние контактов", "Ток катушки"),
    ]
    for number, (page, fields) in enumerate(zip(pages, labels), 1):
        text = " ".join(page.extract_text().split())
        for field in fields:
            if field not in text:
                raise AssertionError(f"В PDF на странице {number} отсутствует {field!r}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("package", type=Path, help="Корень распакованной сборки")
    parser.add_argument("firmware", type=Path, help="Прошивка ELF")
    parser.add_argument("output", type=Path, help="Каталог для PNG и PDF")
    args = parser.parse_args()
    # Пустой каталог на каждый запуск исключает проверку старых снимков.
    with tempfile.TemporaryDirectory() as temp:
        work = Path(temp).resolve()
        command = [sys.executable, "lab/start.py", "--build", "build",
                   "--firmware", args.firmware.resolve(strict=True), "--smoke", work]
        result = subprocess.run(command, cwd=args.package.resolve(strict=True), timeout=90,
                                env=dict(os.environ, PYTHONUTF8="1"), stderr=subprocess.PIPE)
        sys.stderr.buffer.write(result.stderr)
        result.check_returncode()
        warnings = (b".qml:", b"TypeError:", b"ReferenceError:", b"SyntaxError:", b"QQmlApplicationEngine")
        if any(item in result.stderr for item in warnings):
            raise AssertionError("Ошибка QML в распакованной сборке")
        check_images(work)
        check_pdf(work)
        shutil.copytree(work, args.output, dirs_exist_ok=True)
    print("Qt + QEMU OK. 7 снимков, O02 из FreeRTOS, PDF 6,400 мс и 0,700 мс.")


if __name__ == "__main__":
    main()
