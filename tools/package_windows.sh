#!/usr/bin/env bash
# Cross-build the Windows x86-64 package from Linux (zig as the compiler: pip install ziglang
# into .venv; the SDL2 MinGW development files and zlib are fetched into deps/win once).
#   tools/package_windows.sh [version] [--with-rom]   -> dist/FantasticDizzy-<ver>-windows-x64.zip
# Needs build/release/GenesisRecomp (the host recompiler): run tools/package_linux.sh first.
# --with-rom also makes a "-personal" zip with rom/dizzy.bin inside: never to be shared.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
VER=1.0.1; WITH_ROM=0
for a in "$@"; do case "$a" in --with-rom) WITH_ROM=1 ;; *) VER=$a ;; esac; done
export PATH=$ROOT/.venv/bin:$PATH
python3 -c 'import sys' && "$ROOT/.venv/bin/python" -m ziglang version > /dev/null || { echo "zig missing: .venv/bin/pip install ziglang" >&2; exit 1; }
[ -x "$ROOT/build/release/GenesisRecomp" ] || { echo "run tools/package_linux.sh first (host recompiler)" >&2; exit 1; }
D=$ROOT/deps/win; mkdir -p "$D"
SDLV=2.28.5; W=$D/x/SDL2-$SDLV/x86_64-w64-mingw32; Z=$D/zlib
if [ ! -d "$W" ]; then
    curl -sL -o "$D/sdl.tgz" "https://github.com/libsdl-org/SDL/releases/download/release-$SDLV/SDL2-devel-$SDLV-mingw.tar.gz"
    mkdir -p "$D/x" && tar -C "$D/x" -xzf "$D/sdl.tgz"
fi
if [ ! -f "$Z/lib/libz.a" ]; then
    curl -sL -o "$D/zlib.tgz" https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz
    mkdir -p "$D/zsrc" "$Z/lib" "$Z/include" && tar -C "$D/zsrc" -xzf "$D/zlib.tgz"
    (cd "$D/zsrc/zlib-1.3.1" && for f in adler32 compress crc32 deflate gzclose gzlib gzread gzwrite infback inffast inflate inftrees trees uncompr zutil; do
        "$ROOT/tools/cross/zig-cc" -O2 -c $f.c -o $f.o; done && "$ROOT/tools/cross/zig-ar" rcs "$Z/lib/libz.a" *.o && cp zlib.h zconf.h "$Z/include/")
fi
B=$ROOT/build/win
# the icon: a compiled resource handed to the linker
mkdir -p "$B-res" && cp "$ROOT/release/FantasticDizzy.ico" "$B-res/" && printf '1 ICON "FantasticDizzy.ico"\n' > "$B-res/icon.rc"
(cd "$B-res" && "$ROOT/tools/cross/zig-rc" /fo icon.res icon.rc > /dev/null)
cmake -S "$ROOT" -B "$B" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$ROOT/tools/cross/windows-x64.cmake" -DCMAKE_BUILD_TYPE=Release \
    "-DCMAKE_FIND_ROOT_PATH=$W;$Z" -DSDL2_DIR="$W/lib/cmake/SDL2" -DZLIB_LIBRARY="$Z/lib/libz.a" -DZLIB_INCLUDE_DIR="$Z/include" \
    "-DCMAKE_C_FLAGS=-I$W/include -Wno-date-time" "-DCMAKE_CXX_FLAGS=-I$W/include -Wno-date-time" \
    "-DCMAKE_EXE_LINKER_FLAGS=-L$Z/lib -Wl,--subsystem,windows -s $B-res/icon.res" -DDIZZY_STATIC_SDL2=ON \
    -DGEN_ENABLE_TRACE=OFF -DDIZZY_REVERSE_DEBUG=OFF -DGENESIS_RECOMPILER_EXE="$ROOT/build/release/GenesisRecomp" > /dev/null
ninja -C "$B" DizzyRecomp
P=$ROOT/build/package-win; rm -rf "$P"; mkdir -p "$P/stage" "$ROOT/dist"
cp "$B/DizzyRecomp.exe" "$P/stage/FantasticDizzy.exe"
NAME=FantasticDizzy-$VER-windows-x64
python3 -I "$ROOT/external/segagenesisrecomp/tools/package_release.py" \
    --exe "$P/stage/FantasticDizzy.exe" --extra "$ROOT/release/FantasticDizzy.bat" \
    --license "$ROOT/LICENSE" --notices "$ROOT/external/segagenesisrecomp/THIRD-PARTY-LICENSES.md" \
    --readme "$ROOT/release/README.txt" --out "$ROOT/dist/$NAME.zip"
if [ "$WITH_ROM" = 1 ]; then
    X=$P/FantasticDizzy; mkdir -p "$X"
    python3 -I -m zipfile -e "$ROOT/dist/$NAME.zip" "$X"
    cp "$ROOT/rom/dizzy.bin" "$X/dizzy.bin"
    (cd "$P" && rm -f "$ROOT/dist/$NAME-personal.zip" && zip -q -r "$ROOT/dist/$NAME-personal.zip" FantasticDizzy)
    echo "NOTE: the -personal zip contains your ROM. Keep it to yourself."
fi
echo "packages:"; ls -la "$ROOT/dist/" | grep "$VER-windows"
