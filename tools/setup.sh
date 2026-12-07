#!/usr/bin/env bash
# One-step build from a fresh clone (Linux x86-64).
#   tools/setup.sh            fetch the engine, apply our engine patch, set up the build tools,
#                             find or build SDL2, and build the game into build/dev
# Before running: put your own ROM at rom/dizzy.bin (Fantastic Dizzy, USA/Europe, 512 KB,
# CRC32 46447E7A). The build translates the ROM's program, so it cannot run without it.
# Afterwards: ./play.sh starts the game; tools/package_linux.sh makes the packages.
# System packages needed (Debian/Ubuntu names):
#   sudo apt install build-essential git curl pkg-config python3-venv zlib1g-dev libsdl2-dev
# Without libsdl2-dev the script builds SDL2 2.28.5 from source into deps/sdl2; that needs the
# usual desktop development headers (X11, Wayland, ALSA, PulseAudio/PipeWire) to be useful.
# SDL2_PREFIX=/path uses an SDL2 installed there instead.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
say() { printf '\n== %s\n' "$*"; }
die() { printf 'setup: %s\n' "$*" >&2; exit 1; }

for t in git cc c++ python3 curl; do command -v $t > /dev/null || die "'$t' not found. See the package list at the top of tools/setup.sh."; done

ROM=$ROOT/rom/dizzy.bin
[ -f "$ROM" ] || die "put your ROM at rom/dizzy.bin first (Fantastic Dizzy, USA/Europe, 512 KB)."
[ "$(stat -c %s "$ROM")" = 524288 ] || die "rom/dizzy.bin is not 512 KB: wrong dump (zipped or a different release?)."
crc=$(python3 -c 'import sys,zlib; print("%08X" % (zlib.crc32(open(sys.argv[1],"rb").read()) & 0xFFFFFFFF))' "$ROM")
[ "$crc" = 46447E7A ] || die "rom/dizzy.bin has CRC32 $crc; the supported dump is 46447E7A."

say "Engine (git submodules)"
git submodule update --init --recursive
E=$ROOT/external/segagenesisrecomp
for p in "$ROOT"/patches/engine/*.patch; do
    if git -C "$E" apply --reverse --check "$p" 2> /dev/null; then echo "engine patch already applied: $(basename "$p")"
    elif git -C "$E" apply --check "$p" 2> /dev/null; then git -C "$E" apply "$p"; echo "engine patch applied: $(basename "$p")"
    else die "the engine patch does not apply: $(basename "$p"). Is external/segagenesisrecomp at the pinned commit, without other changes?"
    fi
done

say "Build tools (.venv: cmake, ninja)"
[ -x "$ROOT/.venv/bin/python" ] || python3 -m venv "$ROOT/.venv" || die "python3 -m venv failed (install python3-venv)."
[ -x "$ROOT/.venv/bin/cmake" ] && [ -x "$ROOT/.venv/bin/ninja" ] || "$ROOT/.venv/bin/pip" install -q cmake ninja
export PATH=$ROOT/.venv/bin:$PATH

say "SDL2"
PREFIX_ARG=()
if [ -n "${SDL2_PREFIX:-}" ]; then
    [ -d "$SDL2_PREFIX" ] || die "SDL2_PREFIX=$SDL2_PREFIX does not exist."
    echo "using SDL2 from $SDL2_PREFIX"; PREFIX_ARG=(-DCMAKE_PREFIX_PATH="$SDL2_PREFIX")
elif [ -f "$ROOT/deps/sdl2/lib/libSDL2.a" ]; then
    echo "using deps/sdl2"; PREFIX_ARG=(-DCMAKE_PREFIX_PATH="$ROOT/deps/sdl2")
elif command -v pkg-config > /dev/null && pkg-config --exists sdl2; then
    echo "using the system's SDL2 ($(pkg-config --modversion sdl2))"
else
    echo "no SDL2 development files found: building SDL2 2.28.5 into deps/sdl2"
    if command -v pkg-config > /dev/null; then
        pkg-config --exists x11 || pkg-config --exists wayland-client || echo "WARNING: no X11 or Wayland development headers: this SDL2 will have no window support."
        pkg-config --exists alsa || pkg-config --exists libpulse || pkg-config --exists libpipewire-0.3 || echo "WARNING: no ALSA, PulseAudio or PipeWire development headers: this SDL2 will have no sound."
    fi
    mkdir -p "$ROOT/deps/src"
    [ -d "$ROOT/deps/src/SDL2-2.28.5" ] || { curl -sL -o "$ROOT/deps/src/SDL2-2.28.5.tar.gz" https://github.com/libsdl-org/SDL/releases/download/release-2.28.5/SDL2-2.28.5.tar.gz
                                           tar -C "$ROOT/deps/src" -xzf "$ROOT/deps/src/SDL2-2.28.5.tar.gz"; }
    cmake -S "$ROOT/deps/src/SDL2-2.28.5" -B "$ROOT/deps/build-sdl2" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$ROOT/deps/sdl2" -DSDL_STATIC=ON -DSDL_SHARED=ON -DSDL_TEST=OFF > /dev/null
    ninja -C "$ROOT/deps/build-sdl2" install > "$ROOT/deps/sdl-build.log" 2>&1 || die "SDL2 build failed: see deps/sdl-build.log"
    PREFIX_ARG=(-DCMAKE_PREFIX_PATH="$ROOT/deps/sdl2")
fi

say "Game (build/dev)"
cmake -S "$ROOT" -B "$ROOT/build/dev" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo "${PREFIX_ARG[@]}" > /dev/null
ninja -C "$ROOT/build/dev" DizzyRecomp
say "Done. Start the game with ./play.sh"
