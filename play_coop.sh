#!/usr/bin/env bash
# Co-op with partners joined from the start (drop-in co-op).
#   ./play_coop.sh        player 2 joins as soon as player 1 is in the game
#   ./play_coop.sh 4      players 2, 3 and 4 join (3-4 play on the third and fourth gamepad)
# Same as ./play.sh with CO-OP DROP-IN on, plus the autojoin. Without this script: turn CO-OP DROP-IN on in the start menu or F10, then
# player 2 presses Start (second pad, or right Shift) at any time to join.
# Player 1: arrows, Z/X/C, Enter, or the first gamepad.
# Player 2: I/J/K/L, N/M/comma (A/B/C), right Shift (Start), or the second gamepad.
# Players 3-4: the third and fourth gamepad. Anyone else can still join later with Start.
# Partners leave through F10 (PLAYER n: OUT); carried items are dropped where they last stood.
# Saves, loads and rewind on player 1's window cover every player. The split screen follows
# the window's shape: side by side, stacked or 2x2.
ROOT=$(cd "$(dirname "$0")" && pwd)
PLAYERS=2
case "${1:-}" in 2|3|4) PLAYERS=$1; shift ;; esac
exec env DIZZY_COOP=dropin DIZZY_COOP_AUTOJOIN=$PLAYERS "$ROOT/play.sh" "$@"
