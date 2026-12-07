#!/usr/bin/env bash
# Fantastic Dizzy (native PC build): start script.
#   ./FantasticDizzy.sh [path/to/rom]
# Works from the game's own folder, or one level above it (Batocera: this script sits in
# roms/ports and the game in roms/ports/fantasticdizzy). Without an argument it uses the
# 512 KB ROM file (*.bin, *.md, *.gen) in the game folder; on Batocera it also looks in
# roms/megadrive and roms/genesis. The game checks the ROM and refuses a wrong dump.
HERE=$(cd "$(dirname "$(realpath "$0")")" && pwd)
DATA=$HERE
[ -f "$DATA/FantasticDizzy" ] || DATA=$HERE/fantasticdizzy
[ -t 1 ] || exec > "$DATA/last_run.log" 2>&1
if [ ! -f "$DATA/FantasticDizzy" ]; then echo "FantasticDizzy not found in $HERE or $HERE/fantasticdizzy" >&2; exit 1; fi

is_rom() { [ -f "$1" ] && [ "$(stat -c %s "$1" 2>/dev/null)" = 524288 ]; }
ROM=${1:-}
if [ -n "$ROM" ]; then shift
else
    for f in "$DATA"/*.bin "$DATA"/*.md "$DATA"/*.gen "$DATA"/*.BIN "$DATA"/*.MD "$DATA"/*.GEN; do
        case "$f" in *native_save_*|*ramdump*) continue ;; esac
        is_rom "$f" && { ROM=$f; break; }
    done
    if [ -z "$ROM" ]; then
        for d in /userdata/roms/megadrive /userdata/roms/genesis; do
            [ -d "$d" ] || continue
            while IFS= read -r f; do is_rom "$f" && { ROM=$f; break 2; }; done < <(find "$d" -maxdepth 2 -type f -iname '*dizzy*' 2>/dev/null)
        done
    fi
fi
# No ROM: the program offers a file picker where the desktop has one, else says so on screen.
[ -n "$ROM" ] && [ -f "$ROM" ] || { echo "no ROM found in $DATA" >&2; ROM=; }

# First run: fullscreen.
[ -f "$DATA/settings.ini" ] || printf '[video]\nfullscreen = 1\nwindow_size = 1920x1080\n' > "$DATA/settings.ini"
[ -f "$DATA/enhancements.ini" ] || printf '[enhancements]\nstart_menu = 1\ncoop = 1\nlives = 2\nrun_button = 1\nrandomizer = 0\nseed = 0\n' > "$DATA/enhancements.ini"

BIN=$DATA/FantasticDizzy
[ -x "$BIN" ] || chmod +x "$BIN" 2>/dev/null
if [ ! -x "$BIN" ]; then
    # The folder cannot run programs (a FAT/exFAT/NTFS drive): run a copy from a place that can.
    for t in "${XDG_RUNTIME_DIR:-}" /tmp /userdata/system; do
        [ -n "$t" ] && [ -d "$t" ] || continue
        mkdir -p "$t/fantasticdizzy" && cp "$BIN" "$t/fantasticdizzy/FantasticDizzy" && chmod +x "$t/fantasticdizzy/FantasticDizzy" || continue
        [ -x "$t/fantasticdizzy/FantasticDizzy" ] && { BIN=$t/fantasticdizzy/FantasticDizzy; break; }
    done
fi
export GENESIS_USER_DIR=$DATA      # settings, saves and the diary stay in the game folder
cd "$DATA" || exit 1
if [ -n "$ROM" ]; then exec "$BIN" "$ROM" "$@"; else exec "$BIN"; fi
