#!/bin/sh
# Build both headless Linux binaries, including TCP and disk archive.
set -eu

if [ "$#" -gt 1 ]; then
    echo 'usage: scripts/build_static.sh [output-directory]' >&2
    exit 64
fi
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
out=${1:-"$root/build-static"}
mkdir -p -- "$out"
out=$(CDPATH= cd -- "$out" && pwd)
zig=${ZIG:-zig}
if ! zig=$(command -v "$zig"); then
    echo 'Set ZIG to the zig executable.' >&2
    exit 1
fi
case "$zig" in
    /*) ;;
    *) zig="$PWD/$zig" ;;
esac
: "${TRP_BOOST:?Set TRP_BOOST to the directory containing boost/asio.hpp.}"
boost=$(CDPATH= cd -- "$TRP_BOOST" && pwd)
if [ ! -r "$boost/boost/asio.hpp" ]; then
    echo "Missing header $boost/boost/asio.hpp" >&2
    exit 1
fi
printf 'Zig %s\n' "$("$zig" version)"
for cpu in x86_64 aarch64; do
    build="$out/build-$cpu-static"
    target="$cpu-linux-musl"
    mkdir -p -- "$build"
    # Keep compiler probes (including Zig's preprocessor output) out of source.
    cd "$build"
    cmake -S "$root" -B "$build" -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR="$cpu" \
        "-DCMAKE_C_COMPILER=$zig;cc;-target;$target;-static" \
        "-DCMAKE_CXX_COMPILER=$zig;c++;-target;$target;-static" \
        -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
        -DTRIPOLE_SERVICE=ON -DTRIPOLE_VIEWER=OFF -DBUILD_TESTING=OFF \
        -DASIO_DIR="$boost"
    cmake --build "$build" --target tripole --parallel "${JOBS:-3}"
    "$zig" objcopy --strip-all "$build/tripole" "$build/tripole.stripped"
    mv -f "$build/tripole.stripped" "$out/$cpu-static"
    printf '%s\n' "$out/$cpu-static"
done
