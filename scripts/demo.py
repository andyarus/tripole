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
from serial_sim import transmit_serial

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
                if i in (9, 10):
                    name = "O01" if i == 9 else "O02"
                    transmit_serial(int(first.split(":")[-1]), name)
                    check(select.select([child.stdout], [], [], 5)[0], "waiting for PTY")
                    report = json.loads(child.stdout.readline())
                    check(report["session_id"] == i and report["operation"] == "open" and
                          report["result"]["spread_us"] == (2400 if i == 9 else 6400), name)
                    return report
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
    QTest.mouseClick(win, Qt.LeftButton, Qt.NoModifier, QPoint(77, 314))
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
    win.live()
    for i in (9, 10):
        push(i)
        feed.refresh()
        check(win.property("opening") and win.property("selectedId") == i, "TRO1")
        if i == 9:
            win.compare()
            check(win.property("cursorDelta") == 2400, "compared opposite operations")
            win.live()
    win.compare()
    check(win.property("cursorDelta") == 4000 and win.property("exceeded"), "open comparison")
    win.zoomBounce("C")
    check(win.property("cursorDelta") == 700, "open bounce")
    win.resetScale()
    win.setProperty("filterChoice", 2)
    check(win.property("shown").toVariant() == [9, 8], "opening filter")
    from PySide6.QtCore import QObject
    search = win.findChild(QObject, "searchBox")
    search.setProperty("text", "010")
    check(win.property("shown").toVariant() == [9], "number search")
    search.setProperty("text", "")
    win.setProperty("analogView", True)
    QTest.qWait(90)
    check(not win.grabWindow().isNull(), "analog render")
    win.showLimits()
    edit = win.findChild(QObject, "spreadEdit")
    edit.setProperty("text", "-2")
    win.applyLimits()
    check(win.property("settingsOpen"), "invalid threshold accepted")
    edit.setProperty("text", "6,400")
    win.applyLimits()
    check(not win.property("exceeded"), "threshold equality")
    win.savePdf()
    check("010.pdf" in win.property("notice"), "QML PDF export")
    check(Path("protocols/tripole-010.pdf").read_bytes().startswith(b"%PDF-"), "PDF absent")
    print("T11: archive, comparison, bounce, missing data, PTY, filter, analog, limits and PDF OK")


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
    from PySide6.QtCore import QObject, QPoint
    from PySide6.QtGui import QImage, QPainter, QColor
    from PySide6.QtTest import QTest
    movie = Movie(w, video, tmp)
    def receive(i):
        push(i)
        feed.refresh()
        check(w.property("selectedId") == i, i)
    receive(1)
    movie.shot(5, "Включение. Первым замкнулся C, последним A. Разница 2,34 мс.")
    receive(2)
    movie.shot(5, "Во второй записи разброс вырос до 7,34 мс. Что изменилось?")
    w.compare()
    check(w.property("cursorDelta") == 5000, "close comparison")
    movie.shot(6, "Пунктир показывает первый замер. Полюс A опоздал на 5,00 мс.")
    w.zoomBounce("A")
    check(w.property("cursorDelta") == 800, "bounce")
    movie.shot(5, "Переходы после первого замыкания дают 0,80 мс дребезга.")
    w.live()
    receive(3)
    movie.shot(5, "Окно слишком короткое. Есть B и C, а замыкания A нет.")
    receive(4)
    movie.shot(5, "Обрыв передачи. Не хватает шести байт, числового итога нет.")
    receive(5)
    movie.shot(5, "Здесь ноль достоверен. Все три полюса замкнулись одновременно.")
    for i in (6, 7, 8):
        receive(i)
    w.setProperty("filterChoice", 3)
    w.selectIndex(5)
    movie.shot(5, "Фильтр выделяет сбои и неполные замеры. Здесь A снова разомкнут.")
    w.live()
    w.setProperty("filterChoice", 2)
    receive(9)
    movie.shot(6, "Отключение. Кадр прошёл через имитатор линии RS-485 и TCP.")
    receive(10)
    movie.shot(6, "Во втором отключении разброс вырос с 2,40 до 6,40 мс.")
    w.compare()
    check(w.property("cursorDelta") == 4000, "open comparison")
    movie.shot(6, "Размыкания A и B совпали с первым опытом. C задержался на 4,00 мс.")
    w.zoomBounce("C")
    check(w.property("cursorDelta") == 700, "opening bounce")
    movie.shot(5, "Полюс C замкнулся вновь. Между размыканиями прошло 0,70 мс.")
    w.resetScale()
    w.setProperty("analogView", True)
    def sweep(t):
        QTest.mouseMove(w, QPoint(round(405+889*t),405))
    movie.shot(6, "Ток катушки и ход привода показаны на синтетических кривых.", sweep)
    w.setProperty("analogView", False)
    w.showLimits()
    QTest.qWait(70)
    w.findChild(QObject, "bounceEdit").setProperty("text","0,6")
    movie.shot(5, "Задаём учебный порог дребезга 0,60 мс. Это настройка примера.")
    w.applyLimits()
    check(w.property("bounceLimit")==600, "limits")
    w.findChild(QObject,"searchBox").setProperty("text","010")
    original = Path.cwd()
    try:
        os.chdir(tmp)
        w.savePdf()
    finally:
        os.chdir(original)
    pdf = tmp/"protocols/tripole-010.pdf"
    check(pdf.is_file(), "viewer did not create the report")
    movie.shot(6, "Оба превышения видны в журнале. Сохраняем протокол № 010 в PDF.")
    # Show the very PDF produced by the running viewer, at readable scale.
    subprocess.run(["pdftoppm", "-png", "-scale-to-x", "1040", "-scale-to-y", "-1",
                    "-singlefile", str(pdf), str(tmp/"report")], check=True)
    page = QImage(str(tmp/"report.png"))
    check(not page.isNull() and page.height() >= 810, "could not render A4")
    movie.captions.append((81,86,"В протоколе есть исходные фронты и пороги этого измерения."))
    tail = ("На 14 примерах ответы x86-64 и ARM64 в эмуляции совпали." if arm else
            "В таблице видны первые размыкания и дребезг каждого полюса.")
    movie.captions.append((86,90,tail))
    for j in range(9*FPS):
        t = min(1, max(0, (j/FPS-2)/5))
        y = round((page.height()-810) * t*t*(3-2*t))
        frame = QImage(1440, 810, QImage.Format_RGBA8888)
        frame.fill(QColor("#0D1620"))
        painter = QPainter(frame)
        painter.drawImage((frame.width()-page.width())//2, -y, page)
        painter.end()
        movie.encoder.stdin.write(frame.constBits().tobytes())
        movie.frames += 1
    movie.close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", type=Path, default=ROOT/"build/tripole")
    parser.add_argument("--arm-report", type=Path)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--test", action="store_true")
    group.add_argument("--video", type=Path)
    group.add_argument("--seed", type=Path, help="send all eight frames to a fresh run, without Qt")
    parser.add_argument("--with-opening", action="store_true",
                        help="also send O01 and O02 in --seed mode")
    args = parser.parse_args()
    if args.video or args.test:
        os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
        os.environ.setdefault("QT_QUICK_BACKEND", "software")
        os.environ.setdefault("QT_SCALE_FACTOR", "1")
    arm = False
    if args.arm_report:
        report = json.loads(args.arm_report.read_bytes())
        check(report["native"]["sha256"] == hashlib.sha256(args.bin.read_bytes()).hexdigest()
              and report["arm"]["e_machine"] == 183 and len(report["cases"]) == 14, "ARM report")
        arm = True
    with tempfile.TemporaryDirectory() as temp:
        tmp = Path(temp)
        archive = args.seed or tmp/"archive"
        with server(args.bin.resolve(), archive) as push:
            if args.seed:
                for i in range(1, 11 if args.with_opening else 9):
                    push(i)
                return
            from PySide6.QtGui import QGuiApplication
            from viewer.start import create_viewer
            app = QGuiApplication([sys.argv[0]])
            viewer = create_viewer(archive)
            if args.test:
                previous = Path.cwd()
                try:
                    os.chdir(tmp)
                    gui_checks(viewer.window, viewer, push)
                finally:
                    os.chdir(previous)
            elif args.video:
                record(viewer.window, viewer, push, args.video.resolve(), tmp, arm)
            else:
                for i in range(1, 11):
                    push(i)
                viewer.refresh()
                viewer.window.selectIndex(1)
                viewer.window.compare()
                return app.exec()


if __name__ == "__main__":
    sys.exit(main())
