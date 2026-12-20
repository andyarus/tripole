"""CI only. Read the text produced by the extracted package, including Cyrillic."""
from pathlib import Path
import sys

from pypdf import PdfReader

report, = Path(sys.argv[1]).glob("*.pdf")
reader = PdfReader(report)
if len(reader.pages) != 2:
    raise AssertionError("Expected two pages")
for index, labels in enumerate([
    ("ВВ-110-027", "Разновременность", "6,400", "0,700", "Отключение"),
    ("Осциллограммы", "Состояние контактов", "Ток катушки", "13,800"),
]):
    text = " ".join(reader.pages[index].extract_text().split())
    for label in labels:
        if label not in text:
            raise AssertionError(f"Missing {label!r} on page {index+1}")
print("PDF OK: both pages have Cyrillic text, correct identifiers and measurements")
