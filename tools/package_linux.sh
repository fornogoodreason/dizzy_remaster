#!/usr/bin/env bash
# Build the Linux x86-64 packages of the native build.
#   tools/package_linux.sh [version] [--with-rom]
# Makes, in dist/:
#   FantasticDizzy-<ver>-linux-x64.tar.gz   extract anywhere, run FantasticDizzy/FantasticDizzy.sh
#   FantasticDizzy-<ver>-linux-x64.zip      the same files (through the framework's allowlist packager)
#   FantasticDizzy-<ver>-batocera.zip       extract into /userdata/roms/ports on Batocera
# None of them contains the ROM. --with-rom also makes "-personal" copies of the tar.gz and the
# Batocera zip with rom/dizzy.bin inside: for your own machines only, never to be shared.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
VER=1.0.0; WITH_ROM=0
for a in "$@"; do case "$a" in --with-rom) WITH_ROM=1 ;; *) VER=$a ;; esac; done
export PATH=$ROOT/.venv/bin:$PATH
B=$ROOT/build/release
SDLP=${SDL2_PREFIX:-$ROOT/deps/sdl2}; PREFIX_ARG=()      # no deps/sdl2: the system's SDL2 (needs its static library)
[ -d "$SDLP" ] && PREFIX_ARG=(-DCMAKE_PREFIX_PATH="$SDLP")
cmake -S "$ROOT" -B "$B" -G Ninja -DCMAKE_BUILD_TYPE=Release "${PREFIX_ARG[@]}" \
    -DGEN_ENABLE_TRACE=OFF -DDIZZY_REVERSE_DEBUG=OFF -DDIZZY_STATIC_SDL2=ON > /dev/null
ninja -C "$B" DizzyRecomp
P=$ROOT/build/package; STAGE=$P/stage; rm -rf "$P"; mkdir -p "$STAGE" "$ROOT/dist"
cp "$B/DizzyRecomp" "$STAGE/FantasticDizzy"
strip "$STAGE/FantasticDizzy"
NAME=FantasticDizzy-$VER-linux-x64
python3 -I "$ROOT/external/segagenesisrecomp/tools/package_release.py" \
    --exe "$STAGE/FantasticDizzy" --extra "$ROOT/release/FantasticDizzy.sh" \
    --license "$ROOT/LICENSE" \
    --notices "$ROOT/external/segagenesisrecomp/THIRD-PARTY-LICENSES.md" \
    --readme "$ROOT/release/README.txt" --out "$ROOT/dist/$NAME.zip"

# plain Linux: one folder
X=$P/linux/FantasticDizzy; mkdir -p "$X"
python3 -I -m zipfile -e "$ROOT/dist/$NAME.zip" "$X"
chmod +x "$X/FantasticDizzy" "$X/FantasticDizzy.sh"
tar -C "$P/linux" -czf "$ROOT/dist/$NAME.tar.gz" FantasticDizzy

# Batocera: the start script in roms/ports, the game in a folder beside it (no .sh inside,
# so the menu lists one entry)
BN=FantasticDizzy-$VER-batocera
Y=$P/batocera; mkdir -p "$Y/fantasticdizzy"
cp -a "$X"/. "$Y/fantasticdizzy/"
mv "$Y/fantasticdizzy/FantasticDizzy.sh" "$Y/Fantastic Dizzy.sh"
(cd "$Y" && rm -f "$ROOT/dist/$BN.zip" && zip -q -r "$ROOT/dist/$BN.zip" "Fantastic Dizzy.sh" fantasticdizzy)

if [ "$WITH_ROM" = 1 ]; then
    [ -f "$ROOT/rom/dizzy.bin" ] || { echo "rom/dizzy.bin not found" >&2; exit 1; }
    cp "$ROOT/rom/dizzy.bin" "$X/dizzy.bin"; cp "$ROOT/rom/dizzy.bin" "$Y/fantasticdizzy/dizzy.bin"
    tar -C "$P/linux" -czf "$ROOT/dist/$NAME-personal.tar.gz" FantasticDizzy
    (cd "$Y" && rm -f "$ROOT/dist/$BN-personal.zip" && zip -q -r "$ROOT/dist/$BN-personal.zip" "Fantastic Dizzy.sh" fantasticdizzy)
    echo "NOTE: the -personal archives contain your ROM. Keep them to yourself."
fi
echo "packages:"; ls -la "$ROOT/dist/" | grep "$VER"
