"""Экспорт полного синтетического измерения в одностраничный протокол A4."""

import argparse
import json
import os
from pathlib import Path
import sys
import tempfile

from PySide6.QtCore import QBuffer, QIODevice, QMarginsF, QPointF, QRectF
from PySide6.QtGui import (
    QColor, QFont, QGuiApplication, QPageSize, QPainter, QPainterPath, QPdfWriter, QPen,
)

INK = "#142D42"
TEXT = "#26445B"
MUTED = "#49677B"
RULE = "#CBDCE4"
TEAL = "#006D62"
MINT = "#80E8CD"
AMBER = "#FFBB71"
COLORS = {"A": "#007A67", "B": "#2463AA", "C": "#AD4E15"}
LIMIT_US = 10_000_000


def _integer(value, maximum, minimum=0):
    return type(value) is int and minimum <= value <= maximum


def _validate(report, limits):
    """Check that the displayed values really correspond to the supplied edges."""
    if not isinstance(limits, dict) or not all(
        _integer(limits.get(k), LIMIT_US) for k in ("spread_us", "bounce_us")
    ):
        raise ValueError("Пороги должны быть целыми числами от 0 до 10 000 000 мкс")
    if not isinstance(report, dict) or report.get("transfer") != "complete" or (
        report.get("error", True) is not None
    ):
        raise ValueError("Для протокола нужен полностью принятый кадр без ошибок")
    if (not _integer(report.get("schema_version"), 1, 1)
            or not _integer(report.get("algorithm_version"), 1, 1)
            or not _integer(report.get("session_id"), 0xffffffff, 1)
            or not _integer(report.get("window_us"), LIMIT_US, 1)
            or report.get("operation", "close") not in ("close", "open")):
        raise ValueError("Ошибка в заголовке измерения")
    result = report.get("result")
    if (not isinstance(result, dict) or result.get("observation") != "complete"
            or not isinstance(result.get("poles"), dict) or set(result["poles"]) != set("ABC")
            or not isinstance(result.get("pairs_us"), dict)):
        raise ValueError("Для выпуска протокола нужны полные данные трёх полюсов")

    edges = report.get("edges")
    if not isinstance(edges, list) or not 3 <= len(edges) <= 16384:
        raise ValueError("Некорректное число переходов")
    opening = report.get("operation") == "open"
    traces = {k: [] for k in "ABC"}
    previous = -1
    for edge in edges:
        if not isinstance(edge, list) or len(edge) != 3:
            raise ValueError("Некорректный формат перехода")
        t, pole, state = edge
        if (pole not in ("A", "B", "C") or not _integer(t, report["window_us"])
                or t < previous or not _integer(state, 1)):
            raise ValueError("Ошибка канала, времени или состояния контакта")
        row = traces[pole]
        before = row[-1][1] if row else int(opening)
        if state == before or (row and t <= row[-1][0]):
            raise ValueError("Нарушена последовательность переходов")
        row.append((t, state))
        previous = t

    def matches(obj, name, expected):
        return type(obj.get(name)) is int and obj[name] == expected

    first = {}
    for k, row in traces.items():
        p = result["poles"].get(k)
        if (not row or row[-1][1] == int(opening) or not isinstance(p, dict)
                or p.get("status") != ("open" if opening else "closed")
                or not matches(p, "first_us", row[0][0])
                or not matches(p, "bounce_us", row[-1][0] - row[0][0])):
            raise ValueError(f"Значения полюса {k} расходятся с записью")
        first[k] = row[0][0]
    last = max(first.values())
    if (not matches(result, "own_us", last)
            or not matches(result, "spread_us", last - min(first.values()))
            or not all(matches(result["pairs_us"], a+b, abs(first[a] - first[b]))
                       for a, b in ("AB", "BC", "AC"))):
        raise ValueError("Сводные значения расходятся с записью")
    return traces


def _ms(t):
    return f"{t // 1000},{t % 1000:03d}"


class _Page:
    """Vector drawing in A4 coordinates at 144 dpi, 1190 × 1684 units."""

    def __init__(self, painter):
        self.p = painter
        self.p.setRenderHint(QPainter.RenderHint.Antialiasing)

    def text(self, x, y, value, size=21, ink=TEXT, bold=False, align="left"):
        font = QFont("DejaVu Sans")
        font.setPixelSize(size)
        font.setBold(bold)
        self.p.setFont(font)
        self.p.setPen(QColor(ink))
        width = self.p.fontMetrics().horizontalAdvance(value)
        offset = {"left": 0, "center": width / 2, "right": width}[align]
        self.p.drawText(QPointF(x - offset, y), value)
        return x + width - offset

    def rect(self, x, y, w, h, color):
        self.p.fillRect(QRectF(x, y, w, h), QColor(color))

    def line(self, x, y, x2, y2, color=RULE, width=1.5):
        self.p.setPen(QPen(QColor(color), width))
        self.p.drawLine(QPointF(x, y), QPointF(x2, y2))

    def chart(self, traces, opening, window):
        self.text(72, 483, "Состояние контактов", 29, INK, True)
        self.text(1118, 482, "1   замкнут     /     0   разомкнут", 19, MUTED, align="right")
        self.rect(72, 508, 1046, 402, "#F1F6F9")
        # Focus on the recorded edges without extending beyond the capture.
        start = min(row[0][0] for row in traces.values())
        end = max(row[-1][0] for row in traces.values())
        margin = max(1, (end - start) // 7 if end > start else window // 100)
        lo, hi = max(0, start - margin), min(window, end + margin)

        def x(t):
            return 182 + (t - lo) * 842 / (hi - lo)

        intervals = min(4, hi - lo)
        for i in range(intervals + 1):
            t = lo + (hi - lo) * i // intervals
            self.line(x(t), 528, x(t), 828, "#CFDFE7", 1.2)
            self.text(x(t), 857, _ms(t), 18, MUTED, align="center")
        self.text(603, 892, "Время от начала записи, мс", 18, MUTED, align="center")

        for i, (k, row) in enumerate(traces.items()):
            top = 550 + 100 * i
            color = COLORS[k]
            self.text(94, top + 35, k, 28, color, True)
            self.text(144, top + 6, "1", 16, MUTED)
            self.text(144, top + 57, "0", 16, MUTED)
            for y in (top, top + 51):
                self.line(x(lo), y, x(hi), y, "#DEE9EF", 1)
            current = top if opening else top + 51
            path = QPainterPath(QPointF(x(lo), current))
            for t, state in row:
                path.lineTo(x(t), current)
                current = top if state else top + 51
                path.lineTo(x(t), current)
            path.lineTo(x(hi), current)
            self.p.strokePath(path, QPen(QColor(color), 4))
            # Marker on the first transition, also visible at either window boundary.
            self.p.setPen(QPen(QColor(color), 4))
            self.p.drawEllipse(QPointF(x(row[0][0]), top + (51 if opening else 0)), 5, 5)

    def draw(self, report, limits, traces):
        result = report["result"]
        poles = result["poles"]
        opening = report.get("operation") == "open"
        operation = "Отключение" if opening else "Включение"
        for i, h in enumerate((18, 27, 36)):
            self.rect(72 + i*14, 95-h, 8, h, TEAL)
        self.text(130, 90, "ТРИ ПОЛЮСА", 22, TEAL, True)
        self.text(1118, 89, "СИНТЕТИЧЕСКИЕ ДАННЫЕ", 18, MUTED, True, "right")
        self.line(72, 116, 1118, 116)
        self.text(72, 179, f"Протокол измерения № {report['session_id']:03d}", 44, INK, True)
        self.text(72, 225, operation, 25, TEAL, True)
        self.text(1118, 225, f"Окно записи  {_ms(report['window_us'])} мс", 22, MUTED, align="right")

        self.rect(72, 259, 1046, 163, INK)
        metrics = (
            ("Разновременность", result["spread_us"], limits["spread_us"]),
            ("Собственное время", result["own_us"], None),
            ("Макс. дребезг", max(p["bounce_us"] for p in poles.values()), limits["bounce_us"]),
        )
        for i, (title, value, limit) in enumerate(metrics):
            x = 97 + 350 * i
            if i:
                self.line(x-25, 287, x-25, 394, "#395366")
            over = limit is not None and value > limit
            self.text(x, 304, title, 22, "#DCEAF0")
            end = self.text(x, 357, _ms(value), 39, AMBER if over else "#FFFFFF", True)
            self.text(end + 12, 356, "мс", 21, "#DCEAF0")
            if limit is None:
                detail = "До последнего полюса"
            else:
                detail = ("Выше порога " if over else "Порог ") + _ms(limit) + " мс"
            self.text(x, 396, detail, 18, AMBER if over else MINT)

        self.chart(traces, opening, report["window_us"])

        self.text(72, 975, "Значения по полюсам", 29, INK, True)
        self.rect(72, 1001, 1046, 60, "#E5EFF2")
        first = "Первое размыкание" if opening else "Первое замыкание"
        self.text(96, 1040, "Полюс", 19, MUTED, True)
        self.text(540, 1040, first + ", мс", 19, MUTED, True, "right")
        self.text(788, 1040, "Дребезг, мс", 19, MUTED, True, "right")
        self.text(1094, 1040, "Конец окна", 19, MUTED, True, "right")
        for i, k in enumerate("ABC"):
            y = 1109 + i * 72
            pole = poles[k]
            self.text(111, y, k, 24, COLORS[k], True)
            self.text(540, y, _ms(pole["first_us"]), 23, INK, True, "right")
            high = pole["bounce_us"] > limits["bounce_us"]
            self.text(788, y, _ms(pole["bounce_us"]), 23, "#A44611" if high else INK, high, "right")
            self.text(1094, y, "Разомкнут" if opening else "Замкнут", 22, TEXT, align="right")
            self.line(72, y+24, 1118, y+24)

        self.text(72, 1333, "Разности по парам", 22, INK, True)
        for i, pair in enumerate(("AB", "BC", "AC")):
            x = 388 + 252 * i
            self.text(x, 1333, pair, 20, TEAL, True)
            self.text(x+49, 1333, _ms(result["pairs_us"][pair]) + " мс", 21, TEXT)

        self.rect(72, 1390, 1046, 133, "#EAF6F3")
        self.rect(72, 1390, 6, 133, TEAL)
        self.text(99, 1430, "Учебное измерение", 22, TEAL, True)
        self.text(99, 1467, "Пользовательские пороги служат для сравнения и не являются нормативами.", 20)
        self.text(99, 1498, "По синтетической записи нельзя судить об исправности оборудования.", 20)
        self.line(72, 1570, 1118, 1570)
        encoding = "TRO1" if opening else "TRP1"
        self.text(72, 1612, f"{encoding}     /     Алгоритм {report['algorithm_version']}     /     Шаг времени 1 мкс", 18, MUTED)
        self.text(1118, 1612, "1   /   1", 19, TEAL, True, "right")


def _document(report, limits, traces):
    buffer = QBuffer()
    if not buffer.open(QIODevice.OpenModeFlag.WriteOnly):
        raise OSError("Не удалось создать буфер PDF")
    pdf = QPdfWriter(buffer)
    pdf.setPageSize(QPageSize(QPageSize.PageSizeId.A4))
    pdf.setPageMargins(QMarginsF())
    pdf.setResolution(144)
    pdf.setTitle(f"Три полюса. Измерение № {report['session_id']:03d}")
    pdf.setCreator("Три полюса")
    painter = QPainter()
    if not painter.begin(pdf):
        raise OSError("Не удалось подготовить страницу PDF")
    try:
        _Page(painter).draw(report, limits, traces)
    finally:
        completed = painter.end()
    buffer.close()
    data = bytes(buffer.data())
    if not completed or not data.startswith(b"%PDF-") or not data.rstrip().endswith(b"%%EOF"):
        raise OSError("Не удалось завершить документ PDF")
    return data


def export_pdf(report, path, limits):
    """Publish a complete report atomically. Never overwrite an existing path."""
    traces = _validate(report, limits)
    if not isinstance(QGuiApplication.instance(), QGuiApplication):
        raise RuntimeError("Для экспорта нужен QGuiApplication")
    destination = Path(path)
    data = _document(report, limits, traces)
    # A hard link atomically publishes only a complete file and fails on collision.
    with tempfile.NamedTemporaryFile(dir=destination.parent, prefix=".protocol-") as temp:
        temp.write(data)
        temp.flush()
        os.fsync(temp.fileno())
        os.link(temp.name, destination)
    return destination


def main():
    parser = argparse.ArgumentParser(description="Протокол синтетического измерения, A4")
    parser.add_argument("report", type=Path)
    parser.add_argument("pdf", type=Path)
    parser.add_argument("--spread-us", type=int, default=5000)
    parser.add_argument("--bounce-us", type=int, default=1000)
    args = parser.parse_args()
    os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
    app = QGuiApplication.instance() or QGuiApplication([sys.argv[0]])
    try:
        report = json.loads(args.report.read_bytes())
        export_pdf(report, args.pdf, {"spread_us": args.spread_us, "bounce_us": args.bounce_us})
    except (ValueError, OSError, RuntimeError) as exc:
        parser.error(str(exc))
    return 0


if __name__ == "__main__":
    sys.exit(main())
