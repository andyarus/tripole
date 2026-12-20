"""Package a single-configuration Release build and verify the extracted program."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
WINDOWS = sys.platform == "win32"
EXE = ".exe" if WINDOWS else ""
PLATFORM = "windows" if WINDOWS else "linux"
NAME = f"Tripole-Lab-{PLATFORM}-x64"

WINDOWS_HELP = """Windows x64. Нужны Python 3.11+ и Microsoft Visual C++ Redistributable x64.
Запустите Start.cmd или откройте терминал в этой папке и выполните
    python lab/start.py --build build

Клиент и сервис используют динамические библиотеки Qt 6.8.3.
В каталоге build/lab находятся библиотеки и модули Qt, включая драйвер SQLite.
Сведения о Qt, исходные тексты и лицензии
https://download.qt.io/archive/qt/6.8/6.8.3/single/
https://doc.qt.io/qt-6.8/licenses-used-in-qt.html
"""

LINUX_HELP = """Ubuntu 24.04 x86_64. Установите зависимости
    sudo apt install python3 libqt6sql6-sqlite qt6-qpa-plugins fonts-dejavu-core \\
      qml6-module-qtqml qml6-module-qtqml-models qml6-module-qtqml-workerscript \\
      qml6-module-qtquick qml6-module-qtquick-window qml6-module-qtquick-layouts \\
      qml6-module-qtquick-templates qml6-module-qtquick-controls

Запустите из этой папки
    python3 lab/start.py --build build
"""

HELP = """
Демонстрация использует синтетические измерения и локальный имитатор Modbus TCP.
Для диагностики FreeRTOS установите qemu-system-arm и распакуйте архив
Tripole-0.4-Firmware.zip рядом с папкой приложения. Из папки приложения
выполните (в Linux замените python на python3)
    python lab/start.py --build build --firmware ../Tripole-0.4-Firmware/tripole-fw.elf

Параметры запуска перечислены в lab/start.py --help. Форматы обмена описаны
в lab/EXCHANGE.md, маршруты сервиса в lab/openapi.json.
Исходный код проекта доступен на https://github.com/andyarus/tripole
"""


def deploy_windows(folder):
    binary_dir = folder / "build/lab"
    tool = shutil.which("windeployqt")
    if not tool:
        raise FileNotFoundError("windeployqt")
    sdk = Path(tool).resolve().parents[1]
    for binary in ("tripole-lab.exe", "tripole-labd.exe"):
        args = [tool, "--release", "--no-translations", "--no-compiler-runtime"]
        if binary == "tripole-lab.exe":
            args += ["--qmldir", str(ROOT / "lab/ui")]
        subprocess.run([*args, str(binary_dir / binary)], check=True)
    # These plugins are selected by name at runtime and can escape deployment scans.
    for plugin in ("platforms/qoffscreen.dll", "sqldrivers/qsqlite.dll"):
        target = binary_dir / plugin
        target.parent.mkdir(exist_ok=True)
        shutil.copy2(sdk / "plugins" / plugin, target)
    for required in ("Qt6Quick.dll", "platforms/qwindows.dll", "qml/QtQuick/qmldir"):
        if not (binary_dir / required).is_file():
            raise FileNotFoundError(required)
    if (sdk / "LICENSES").is_dir():
        shutil.copytree(sdk / "LICENSES", folder / "Qt-LICENSES")
    # Resolve QML and plugins against this package, even with a system Qt installation.
    (binary_dir / "qt.conf").write_text("[Paths]\nPrefix=.\nPlugins=.\nQmlImports=qml\n",
                                        encoding="ascii")
    (folder / "Start.cmd").write_text(
        '@echo off\ncd /d "%~dp0"\nset "QT_QUICK_BACKEND=software"\nset "PYTHONUTF8=1"\n'
        'set "QT_QUICK_CONTROLS_STYLE=Basic"\npython lab/start.py --build build %*\n'
        'if errorlevel 1 pause\n', encoding="ascii")


def assemble(build, folder):
    for subdir in ("lab", "vectors", "build/lab/ui"):
        (folder / subdir).mkdir(parents=True)
    for binary in ("tripole", "lab/tripole-lab", "lab/tripole-labd"):
        shutil.copy2(build / (binary + EXE), folder / "build" / (binary + EXE))
    for source in (build / "lab/ui").rglob("*"):
        if source.name != "qmldir" and source.suffix not in {".qml", ".js", ".mjs", ".svg"}:
            continue
        dest = folder / "build" / source.relative_to(build)
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, dest)
    for file in ("device.py", "start.py", "exchange.py", "openapi.json", "EXCHANGE.md", "DEVICE.md"):
        shutil.copy2(ROOT / "lab" / file, folder / "lab")
    for file in ("G01.trp", "G02.trp", "O01.trp", "O02.trp"):
        shutil.copy2(ROOT / "vectors" / file, folder / "vectors")
    (folder / "README.txt").write_text((WINDOWS_HELP if WINDOWS else LINUX_HELP) + HELP,
                                       encoding="utf-8")
    if WINDOWS:
        deploy_windows(folder)


def verify(archive):
    env = dict(os.environ, QT_QPA_PLATFORM="windows" if WINDOWS else "offscreen", QT_QUICK_BACKEND="software",
               QT_QUICK_CONTROLS_STYLE="Basic", PYTHONUTF8="1")
    if WINDOWS:
        env["PATH"] = os.pathsep.join(entry for entry in env["PATH"].split(os.pathsep)
                                     if not (Path(entry) / "Qt6Core.dll").exists())
        for key in ("QT_PLUGIN_PATH", "QML_IMPORT_PATH", "QML2_IMPORT_PATH"):
            env.pop(key, None)
    with tempfile.TemporaryDirectory() as tmp:
        shutil.unpack_archive(archive, tmp)
        smoke = Path(tmp) / "smoke"
        result = subprocess.run([sys.executable, "lab/start.py", "--build", "build",
                                 "--smoke", str(smoke)], stderr=subprocess.PIPE,
                                timeout=120, cwd=Path(tmp) / NAME, env=env)
        if result.stderr:
            sys.stderr.buffer.write(result.stderr)
        result.check_returncode()
        # Uncaught binding errors can leave an empty panel even after a normal exit.
        if any(error in result.stderr for error in (b"TypeError:", b"ReferenceError:", b"SyntaxError:")):
            raise RuntimeError("QML error in extracted package")
        for extension in (".png", ".pdf"):
            if not any(p.stat().st_size > 0 for p in smoke.rglob("*" + extension)):
                raise RuntimeError(f"Missing smoke-test evidence: {extension}")
        shutil.copytree(smoke, archive.parent / "checks")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=Path("build"))
    parser.add_argument("--out", type=Path, default=Path("bundle"))
    args = parser.parse_args()
    folder = args.out.resolve() / NAME
    folder.mkdir(parents=True)
    assemble(args.build.resolve(), folder)
    archive = Path(shutil.make_archive(str(folder), "zip" if WINDOWS else "gztar",
                                       root_dir=folder.parent, base_dir=NAME))
    verify(archive)
    digest = hashlib.sha256()
    with archive.open("rb") as data:
        for chunk in iter(lambda: data.read(1024 * 1024), b""):
            digest.update(chunk)
    (folder.parent / "SHA256SUMS").write_bytes(f"{digest.hexdigest()}  {archive.name}\n".encode())
    print(f"Package OK: {digest.hexdigest()}  {archive.name}")


if __name__ == "__main__":
    main()
