#!/usr/bin/env bash
# Launch Fantastic Dizzy (native recompiled build). First run: fullscreen (Options > Video settings changes it).
#   ./play.sh            native recompiled code
#   ./play.sh --interp   whole game on the interpreter (reference; no save states)
# Keyboard: arrows = D-pad, Z = A, X = B, C = C, Enter = Start;
# enhancements: D = run, A/S = item highlight next/previous.
# Gamepads work through SDL_GameController. F7 save-state browser,
# A start menu (widescreen, co-op, randomizer, run button, item select, lives)
# opens first; F10 (pad Back+X) opens the same options in game.
ROOT=$(cd "$(dirname "$0")" && pwd)
if [ "${1:-}" = "--interp" ]; then export GENESIS_FORCE_INTERP=1; shift; fi
# First run: fullscreen (the runner rewrites settings.ini on exit and keeps what is changed in
# the menus).
if [ ! -f "$ROOT/build/dev/settings.ini" ]; then
    printf '[video]\nfullscreen = 1\nwindow_size = 1920x1080\n' > "$ROOT/build/dev/settings.ini"
fi
# First run: optional enhancements; edit to turn off.
if [ ! -f "$ROOT/build/dev"/enhancements.ini ]; then
    printf '[enhancements]\n; Also editable in the start menu and in game: F10 (pad Back+X).\n; Show the start menu when the game starts.\nstart_menu = 1\n; Drop-in co-op: players 2-4 join with Start on their pad (player 2: right Shift too), leave in F10.\ncoop = 0\n; Spare lives (HUD eggs) at a new game, 0..6. The original game gives 2.\nlives = 2\n; Double-tap Left/Right, or hold the top button or R1 (keyboard D): walk 1.5x faster. Jumps are unchanged.\nrun_button = 1\n; X / Y (keyboard A / S, pad Y / LB): move the highlight over the 3 item slots.\n; B uses (drops) the highlighted item; on an empty slot B talks or picks up.\nitem_select = 1\n; Item randomizer (new games only). seed = 0 picks a new seed each new game;\n; the placement is written to rando_spoiler.txt.\nrandomizer = 0\nseed = 0\n' > "$ROOT/build/dev"/enhancements.ini
fi
cd "$ROOT/build/dev" && exec ./DizzyRecomp "$ROOT/rom/dizzy.bin" "$@"
