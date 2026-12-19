"""Открывает тот же Main.qml, что и нативный просмотрщик Qt 6."""

import argparse
import json
import os
from pathlib import Path
import sys

from PySide6.QtCore import QTimer, QUrl, QObject, Signal, Slot
from PySide6.QtGui import QGuiApplication
from PySide6.QtQml import QQmlApplicationEngine
from PySide6.QtQuick import QQuickWindow

LIMIT = 128
MAX_BYTES = 1024 * 1024


def _directories(path):
    try:
        with os.scandir(path) as entries:
            return [e.name for e in entries if e.is_dir(follow_symlinks=False)]
    except OSError:
        return []


def _reports(root):
    """Newest first. A staging directory is never a measurement."""
    runs = (s for s in _directories(root) if s.startswith("run-"))
    for run in sorted(runs, reverse=True):
        numbers = (s for s in _directories(root / run) if s.isascii() and s.isdigit())
        for number in sorted(numbers, key=lambda s: (len(s), s), reverse=True):
            key = run + "/" + number
            path = root / key / "report.json"
            try:
                if path.is_symlink() or not path.is_file():
                    continue
                with path.open("rb") as f:
                    raw = f.read(MAX_BYTES + 1)
                if len(raw) <= MAX_BYTES:
                    yield key, raw
            except OSError:
                # The archive may have been rotated between listing and reading.
                continue


class ProtocolExporter(QObject):
    finished = Signal(str)

    @Slot(str, int, int)
    def save(self, payload, spread, bounce):
        if __package__:
            from .protocol import export_pdf
        else:
            from protocol import export_pdf
        try:
            record = json.loads(payload)
            folder = Path("protocols")
            folder.mkdir(exist_ok=True)
            stem = f"tripole-{record['session_id']:03d}"
            for n in range(1, 10001):
                path = folder / (stem + ("" if n == 1 else f"-{n}") + ".pdf")
                if path.exists():
                    continue
                try:
                    export_pdf(record, path, {"spread_us": spread, "bounce_us": bounce})
                except FileExistsError:
                    continue
                self.finished.emit(f"Сохранён {path}")
                return
            raise OSError("Too many reports")
        except (KeyError, TypeError, ValueError, OSError, RuntimeError) as error:
            print(f"PDF: {error}", file=sys.stderr)
            self.finished.emit("Ошибка PDF. Проверьте исходную запись и права на запись.")


class Viewer:
    def __init__(self, root):
        self.root = Path(root).absolute()
        self.engine = QQmlApplicationEngine()
        self.exporter = ProtocolExporter(self.engine)
        self.engine.rootContext().setContextProperty("protocolExporter", self.exporter)
        self.engine.load(QUrl.fromLocalFile(str(Path(__file__).with_name("Main.qml").resolve())))
        windows = self.engine.rootObjects()
        if not windows or not isinstance(windows[0], QQuickWindow):
            raise RuntimeError("Не удалось загрузить окно Main.qml")
        self.window = windows[0]
        self._object = self.engine.newQObject(self.window)
        self._update = self._object.property("updateArchive")
        if not self._update.isCallable():
            raise RuntimeError("В Main.qml отсутствует функция updateArchive")
        self._parse = self.engine.globalObject().property("JSON").property("parse")
        self._previous = {}
        self._loaded = False
        self.refresh()
        self.timer = QTimer(self.window)
        self.timer.timeout.connect(self.refresh)
        self.timer.start(600)

    def refresh(self):
        """Return True if a new snapshot was delivered to the QML window."""
        current = {}
        changed = not self._loaded
        for key, raw in _reports(self.root):
            cached = self._previous.get(key)
            if cached is not None and cached[0] == raw:
                current[key] = cached
            else:
                # Qt's automatic QVariant conversion can turn JSON null into
                # undefined. Keep both null and native JS arrays intact.
                try:
                    value = self._parse.call([raw.decode("utf-8")])
                except UnicodeError:
                    continue
                if value.isError() or not value.isObject() or value.isArray():
                    continue
                value.setProperty("key", key)
                current[key] = raw, value
                changed = True
            if len(current) == LIMIT:
                break
        if not changed and len(current) == len(self._previous):
            return False
        items = self.engine.newArray(len(current))
        for index, key in enumerate(reversed(current)):
            items.setProperty(index, current[key][1])
        result = self._update.callWithInstance(self._object, [items])
        if result.isError():
            raise RuntimeError(result.toString())
        self._previous = current
        self._loaded = True
        return True


def create_viewer(root):
    """Call after creating QGuiApplication. Keep the returned object alive."""
    return Viewer(root)


def main():
    parser = argparse.ArgumentParser(description="Три полюса. Просмотр архива измерений")
    parser.add_argument("archive", type=Path, help="корневой каталог архива")
    args = parser.parse_args()
    app = QGuiApplication([sys.argv[0]])
    viewer = create_viewer(args.archive)
    viewer.window.show()
    return app.exec()


if __name__ == "__main__":
    sys.exit(main())
