#!/bin/sh
# Local and Jenkins builds share the same entry points and exit codes.
set -eu
CDPATH=
cd "$(dirname "$0")/.."
case ${1:-} in
    release|asan|tsan|arm|load) mode=$1 ;;
    *) echo "Usage: scripts/ci.sh release|asan|tsan|arm|load" >&2; exit 64 ;;
esac
[ "$#" -eq 1 ] || exit 64
run=${TRP_CI_RUN:-local}
case "$run" in *[!A-Za-z0-9_-]*) echo "Invalid TRP_CI_RUN" >&2; exit 64 ;; esac
root="$PWD/build-ci-$run"
out="$root/$mode"
native="$root/release/tripole"
mkdir -p "$out"
rm -f "$out/junit.xml" "$out/arm.json" "$out/load.json" "$out/check.log"

native_check() {
    kind=Release
    viewer=OFF
    flags=
    link=
    extra=
    case "$mode" in
        release) viewer=${TRIPOLE_VIEWER:-OFF} ;;
        asan)
            kind=Debug
            flags="-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -fno-pie"
            link=-no-pie
            export UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1
            ;;
        tsan)
            kind=Debug
            flags="-fsanitize=thread -fno-omit-frame-pointer -fno-pie"
            link=-no-pie
            export TSAN_OPTIONS=halt_on_error=1
            # GCC warns that the fences used by Asio are not instrumented.
            # Keep the warning visible and all other warnings fatal.
            if ! "${CXX:-c++}" --version | grep -qi clang; then
                extra=-Wno-error=tsan
            fi
            ;;
    esac
    cmake -S . -B "$out" -DCMAKE_BUILD_TYPE="$kind" -DBUILD_TESTING=ON \
        -DTRIPOLE_SERVICE=ON -DTRIPOLE_VIEWER="$viewer" -DTRIPOLE_WERROR=ON \
        -DCMAKE_C_FLAGS="$flags" -DCMAKE_CXX_FLAGS="$flags $extra" \
        -DCMAKE_EXE_LINKER_FLAGS="$link"
    cmake --build "$out" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-2}"
    result=0
    ctest --test-dir "$out" --no-tests=error --output-on-failure --timeout 120 \
        --output-junit "$out/junit.xml" || result=$?
    test -s "$out/junit.xml"
    # Distinct identifiers prevent Jenkins from merging the three configurations.
    python3 - "$out/junit.xml" "$mode" <<'PYXML'
import sys
from xml.etree import ElementTree

path, mode = sys.argv[1:]
tree = ElementTree.parse(path)
cases = tree.findall(".//testcase")
if not any(c.find("skipped") is None for c in cases):
    sys.exit("No tests executed")
for node in tree.iter("testsuite"):
    node.set("name", mode + "." + node.get("name", "tripole"))
for case in cases:
    case.set("classname", mode + "." + case.get("classname", "tripole"))
tree.write(path, encoding="utf-8", xml_declaration=True)
PYXML
    return "$result"
}

arm_check() {
    cmake -S . -B "$out" -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF \
        -DTRIPOLE_SERVICE=OFF -DTRIPOLE_VIEWER=OFF -DTRIPOLE_WERROR=ON \
        -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
        -DCMAKE_C_COMPILER="${ARM_CC:-aarch64-linux-gnu-gcc}" \
        -DCMAKE_CXX_COMPILER="${ARM_CXX:-aarch64-linux-gnu-g++}" \
        -DCMAKE_EXE_LINKER_FLAGS="-static -s"
    cmake --build "$out" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-2}"
    python3 scripts/check_arm.py --native "$native" --arm "$out/tripole" \
        --emulator "${ARM_EMULATOR:-qemu-aarch64}" --output "$out/arm.json"
    test -s "$out/arm.json"
}

check() {
    echo "mode=$mode"
    git rev-parse --verify HEAD 2>/dev/null || echo "No Git revision"
    uname -sm
    cmake --version
    python3 --version
    case "$mode" in
        arm|load)
            if [ ! -x "$native" ]; then
                echo 'Run scripts/ci.sh release first' >&2
                exit 1
            fi
            sha256sum "$native"
            ;;
    esac
    case "$mode" in
        arm) arm_check ;;
        load)
            python3 scripts/load_test.py --bin "$native" --output "$out/load.json"
            test -s "$out/load.json"
            ;;
        *) native_check ;;
    esac
}
# Avoid a pipe to tee, which could mask a failing command in POSIX sh.
echo "Running $mode, log: $out/check.log"
trap 'cat "$out/check.log"' EXIT
check > "$out/check.log" 2>&1
