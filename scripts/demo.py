#!/usr/bin/env python3
"""T11/T14. Replay via TCP, check the real Qt window, optionally record a guided demo."""
import argparse
from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path
import select
import subprocess
import sys
import tempfile
from simulator import transmit

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
CASES = json.loads((ROOT / "tests/cases.json").read_text())["cases"]
FPS = 15


def check(value, message):
    if not value:
        raise RuntimeError(str(message))


@contextmanager
def server(binary, archive):
    with subprocess.Popen([binary, "serve", "--port", "0", "--archive", archive],
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE) as child:
        try:
            check(select.select([child.stderr], [], [], 5)[0], "service startup")
            first = child.stderr.readline().decode().strip()
            check(first.startswith("LISTENING 127.0.0.1:"), first)

            def push(i):
                case = CASES[i-1]
                transmit(int(first.split(":")[-1]), case["id"], 3)
                check(select.select([child.stdout], [], [], 5)[0], "waiting for input")
                data = json.loads(child.stdout.readline())
                check(data["result"] == case["expected"], case)
                return data

            yield push
        finally:
            if child.poll() is None:
                child.terminate()
            try:
                _, errors = child.communicate(timeout=3)
            except subprocess.TimeoutExpired:
                child.kill()
                child.wait()
                raise
            check(child.returncode == 0, errors)


def gui_checks(win, feed, push):
    from PySide6.QtCore import QPoint, Qt
    from PySide6.QtTest import QTest
    QTest.qWait(80)
    check(win.property("selectedId") == 0, "empty archive")
    push(1)
    feed.refresh()
    check(win.property("cursorDelta") == 2340, "G01")
    QTest.qWait(40)
    # Click the journal entry. An incoming record must not move the selection.
    QTest.mouseClick(win, Qt.LeftButton, Qt.NoModifier, QPoint(77, 238))
    check(not win.property("follow"), "selection was not pinned")
    push(2)
    feed.refresh()
    check(win.property("selectedId") == 1, "lost selection")
    win.live()
    check(win.property("cursorDelta") == 7340, "G02")
    win.compare()
    check(win.property("cursorDelta") == 5000, "comparison")
    QTest.mouseClick(win, Qt.LeftButton, Qt.NoModifier, QPoint(816, 658))
    check(win.property("cursorDelta") == 800, "row A click")
    win.live()
    for i in range(3, 9):
        push(i)
        feed.refresh()
        QTest.qWait(30)
        check(win.property("selectedId") == i, i)
        check(win.property("hasAll") == (i in (5, 7, 8)), "availability")
        check(win.property("valid") == (i != 4), "transfer")
        if i == 4:
            check("36 из 42" in win.issue(), "incomplete transfer")
        if i == 5:
            check(win.property("cursorDelta") == 0, "real zero")
    win.resize(1080, 690)
    QTest.qWait(80)
    check(not win.grabWindow().isNull(), "empty render at minimum width")
    win.resize(1440, 810)
    win.selectIndex(1)
    win.compare()
    QTest.qWait(60)
    print("T11: selection, comparison, bounce, missing data, zero and zoom OK")


class Movie:
    def __init__(self, window, path, scratch):
        self.win = window
        self.frames = 0
        self.path = path
        self.scratch = scratch
        self.captions = []
        self.temporary = scratch / "screen.mkv"
        self.encoder = subprocess.Popen([
            "ffmpeg", "-loglevel", "error", "-y", "-f", "rawvideo", "-pixel_format",
            "rgba", "-s", "1440x810", "-framerate", str(FPS), "-i", "pipe:0",
            "-an", "-c:v", "libx264", "-threads", "3", "-preset", "veryfast",
            "-pix_fmt", "yuv420p", "-crf", "11", str(self.temporary)], stdin=subprocess.PIPE)

    def shot(self, seconds, caption, move=None):
        from PySide6.QtGui import QImage
        from PySide6.QtTest import QTest
        self.captions.append((self.frames // FPS, self.frames // FPS + seconds, caption))
        image = None
        total = seconds * FPS
        for j in range(total):
            if move is not None:
                move(j / max(1, total-1))
            if not j or move:
                QTest.qWait(34 if j else 70)
                qimg = self.win.grabWindow().convertToFormat(QImage.Format_RGBA8888)
                check((qimg.width(), qimg.height()) == (1440, 810), "unexpected screen scale")
                image = qimg.constBits().tobytes()
            self.encoder.stdin.write(image)
            self.frames += 1

    def close(self):
        self.encoder.stdin.close()
        check(self.encoder.wait(timeout=40) == 0, "capture failed")
        check(self.frames == 90*FPS, f"duration {self.frames/FPS}")
        def stamp(n):
            return f"00:{n//60:02}:{n%60:02},000"
        (self.scratch / "notes.srt").write_text("".join(
            f"{i}\n{stamp(a)} --> {stamp(b)}\n{t}\n\n"
            for i, (a, b, t) in enumerate(self.captions, 1)), encoding="utf-8")
        style = "FontName=DejaVu Sans,FontSize=8,PrimaryColour=&H00F1F7FF,Outline=0,Shadow=0,MarginV=10"
        filters = ("pad=1440:900:0:0:color=0x192B3A,"
                   "drawbox=y=810:w=iw:h=2:c=0x54D5B0:t=fill,"
                   "subtitles=notes.srt:force_style='" + style + "'")
        subprocess.run(["ffmpeg", "-loglevel", "error", "-n", "-i", "screen.mkv", "-vf", filters,
                        "-c:v", "libx264", "-threads", "4", "-crf", "15", "-preset", "fast",
                        "-movflags", "+faststart", "-pix_fmt", "yuv420p", str(self.path)],
                       cwd=self.scratch, check=True)


def record(w, feed, push, video, tmp, arm):
    from PySide6.QtCore import QObject
    scope = w.findChild(QObject, "scope")
    movie = Movie(w, video, tmp)

    def receive(i):
        push(i)
        feed.refresh()
        check(w.property("selectedId") == i, i)

    receive(1)
    movie.shot(6, "Три полюса   /   Анализируем включение выключателя на синтетических сигналах.")
    w.zoomFull()
    movie.shot(4, "Окно записи длится 320 мс. Увеличим участок замыкания контактов.")
    def zoom(x):
        k = (1-x)**3
        scope.setProperty("lo", 303212 * (1-k))
        scope.setProperty("hi", 306488 + (320000-306488)*k)
    movie.shot(2, "Три линии показывают, в какой момент замкнулся каждый полюс.", zoom)
    w.resetScale()
    movie.shot(6, "Первым замкнулся C, последним A. Между ними 2,34 мс.")
    receive(2)
    movie.shot(6, "Во втором замере разброс вырос до 7,34 мс. Найдём причину.")
    w.compare()
    check(w.property("cursorDelta") == 5000, "wrong cursor separation")
    movie.shot(7, "Пунктиром показан первый замер. Только A сдвинулся на 5,00 мс.")
    w.zoomBounce("A")
    check(w.property("cursorDelta") == 800, "wrong bounce")
    movie.shot(7, "Контакт A разомкнулся и замкнулся вновь. Дребезг занял 0,80 мс.")
    w.live()
    movie.shot(5, "Время включения берём по первому замыканию. Дребезг считаем отдельно.")
    receive(3)
    movie.shot(7, "Короткое окно. Данные B и C получены, замыкания A в записи нет.")
    receive(4)
    movie.shot(7, "Теперь оборвалась передача. Не хватает шести байт, числового отчёта нет.")
    receive(5)
    movie.shot(6, "Связь восстановлена. Все полюса замкнулись одновременно. Ноль достоверен.")
    receive(6)
    movie.shot(6, "Полюс A снова разомкнут в конце записи. Общий результат недоступен.")
    receive(7)
    movie.shot(5, "Замыкание в самом начале окна допустимо. Нулевую отметку сохраняем.")
    receive(8)
    movie.shot(5, "Два отскока A. Последним впервые замкнулся C.")
    w.selectIndex(1)
    w.compare()
    movie.shot(6, "В архиве остались исходные кадры и результаты. Повторяем сравнение.")
    movie.shot(5, ("На 12 входах ответы x86-64 и ARM64 в эмуляции совпали." if arm else
                   "Расчёт выполняет ядро C++14. Qt читает журнал измерений."))
    movie.close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, default=ROOT/"build/tripole")
    parser.add_argument("--arm-report", type=Path)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--test", action="store_true")
    group.add_argument("--video", type=Path)
    group.add_argument("--seed", type=Path, help="send all eight frames to a fresh run, without Qt")
    args = parser.parse_args()
    if args.video or args.test:
        os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
        os.environ.setdefault("QT_QUICK_BACKEND", "software")
        os.environ.setdefault("QT_SCALE_FACTOR", "1")
    arm = False
    if args.arm_report:
        report = json.loads(args.arm_report.read_bytes())
        check(report["native"]["sha256"] == hashlib.sha256(args.bin.read_bytes()).hexdigest()
              and report["arm"]["e_machine"] == 183 and len(report["cases"]) == 12, "ARM report")
        arm = True
    with tempfile.TemporaryDirectory() as temp:
        tmp = Path(temp)
        archive = args.seed or tmp/"archive"
        with server(args.bin.resolve(), archive) as push:
            if args.seed:
                for i in range(1, 9):
                    push(i)
                return
            from PySide6.QtGui import QGuiApplication
            from viewer.start import create_viewer
            app = QGuiApplication([sys.argv[0]])
            viewer = create_viewer(archive)
            if args.test:
                gui_checks(viewer.window, viewer, push)
            elif args.video:
                record(viewer.window, viewer, push, args.video.resolve(), tmp, arm)
            else:
                for i in range(1, 9):
                    push(i)
                viewer.refresh()
                viewer.window.selectIndex(1)
                viewer.window.compare()
                return app.exec()


if __name__ == "__main__":
    sys.exit(main())
