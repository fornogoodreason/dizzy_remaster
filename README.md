# Fantastic Dizzy: native PC port

An unofficial, non-commercial native port of the Mega Drive / Genesis game *Fantastic Dizzy*
(Codemasters, 1993). The game's original 68000 program is translated to C and compiled, and runs
on a clean-room runtime for the console's video and sound hardware. It plays like the cartridge,
with optional extras on top.

**You need your own ROM.** The game itself is not in this repository or in the downloads.

| | |
|---|---|
| Required dump | Fantastic Dizzy (USA, Europe), 512 KB, not zipped |
| CRC32 | `46447E7A` |
| SHA-1 | `B320174D3B43F30B477818A27B4DA30462A52003` |

![Wide screen](docs/images/widescreen.png)

## Features

### Wide screen
The game draws more of the world to fill a 16:9 screen. Nothing is stretched: the extra columns
are real level, drawn by the game itself. The original 4:3 picture is one setting away.

### Co-op for up to four players
Anyone can drop in at any time by pressing Start on their own controller, and drop out again.

![Four players, each somewhere else](docs/images/coop-four-players.png)

- The screen splits to fit the players: side by side, or two by two.
- Everyone explores on their own. There is no shared camera and nobody is pulled along.
- The world is shared: items, doors, characters helped, stars and score count for all.
- Lives are each player's own. Players who start together each get the full count; a player
  who joins later takes one life from whoever has the most (and cannot join while nobody has
  one to spare). The diary keeps each player's lives.
- Each player has their own colour (white, blue, yellow, green) and sees the others in the world.
- Each player has their own rope, aqualung, flippers and trampet, so nobody is left waiting.
- The mini-games (mine cart, bubbles, castle siege) are played by each player on their own; the
  stars collected there still count for everyone.
- A short notice shows when a player joins, leaves or runs out of lives.
- For fun: press the action button while standing on another player to shove them. They fly off
  and land dazed for a moment.

### Item randomizer
A new game with the items shuffled between their places. Every seed can be finished.

- **Seed**: random each game, or a number you set, to replay or share a game.
- **Progression**: quick (fewer items needed, nearer), deep (most of them, far away), or random.
- **Random start**: begin somewhere else in the world.
- **Stars**: none, or 50 to 250 of them spread over the stars' own places, mini-games included.
  Collecting them all opens the way to the end, as in the original.
- **Share code**: seven letters that carry the whole set-up, to play the same game as a friend.
- **Warp home**: from the item screen, to get back after a one-way drop.
- Characters give hints about where needed items are, in the game's language; a spoiler file is
  written for each game.

### Picture
![CRT look](docs/images/crt-look.jpg)

- **Five looks**: pixel perfect, sharp, CRT monitor, old TV and CRT Lottes (above).
- **Colour**: original, rich or vivid.
- **Curved screen**, optional, for the CRT looks.
- **TV pixel shape**: the CRT looks show the 4:3 picture with the proportions a TV gave it.
- Fullscreen or windowed, at the screen's own resolution.

![Video settings](docs/images/video-settings.jpg)

### Saving
![The diary](docs/images/diary.png)

**Dizzy's diary**, in the pause menu, has three pages to save a game on and read it back. Each
page shows the play time and the items found.

### Also
- **Run**: double-tap a direction, or hold the top button or R1. Dizzy leans into the run.
- **Items found**: a list of every item, filled in as you find them, with the stars still to find.
- **Controllers** work without setup, in the Mega Drive layout.
- **Five languages**: the port's own menus and the randomizer's texts follow the language chosen
  at the start (English, French, German, Spanish, Italian).
- **Difficulty**: easy (half the damage), normal or hard (half as much again).
- **Starting lives**: 0 to 6, or unlimited.
- **Button layout**: as on the Mega Drive pad, or modern with jump on the bottom button.
- A run timer, and a result page at the end.

## Play

Download the package for your system from the
[Releases page](https://github.com/fornogoodreason/dizzy_remaster/releases).

**Linux** (x86-64, glibc 2.38 or newer, such as Ubuntu 24.04 or Fedora 39)
1. Extract the `linux-x64` archive.
2. Copy your ROM into the `FantasticDizzy` folder (any name ending `.bin`, `.md` or `.gen`).
3. Run `FantasticDizzy.sh`.

**Batocera** (x86-64, version 40 or newer)
1. Extract the `batocera` zip into `/userdata/roms/ports`.
2. Copy your ROM into the `fantasticdizzy` folder. A ROM already in `roms/megadrive` with "dizzy"
   in its name is found without copying.
3. Update the game list and start "Fantastic Dizzy" from Ports.

**Windows** (x86-64, Windows 10 or newer)
1. Extract the `windows-x64` zip into a folder.
2. Copy your ROM into that folder.
3. Double-click `FantasticDizzy.bat`.

The Windows build has only been tested under Wine so far. There is no macOS build yet.

## Controls

| Controller | Keyboard | Action |
|---|---|---|
| D-pad or left stick | Arrows | Move |
| Left button | Z | A: item screen |
| Bottom button | X | B: talk, pick up, use |
| Right button | C | C: jump |
| Top button or R1 | D | Run (or double-tap left / right) |
| Start | Enter | Pause menu: diary, options, video settings, quit |

Co-op: players 2 to 4 press Start on their own controller to join. Player 2 can also use the
keyboard: I/J/K/L, N/M/comma for A/B/C, right Shift for Start.
F7 opens the save-state browser, F10 opens more options, F11 toggles fullscreen.

## Build from source (Linux)

```
git clone https://github.com/fornogoodreason/dizzy_remaster
cd dizzy_remaster
sudo apt install build-essential git curl pkg-config python3-venv zlib1g-dev libsdl2-dev
mkdir -p rom && cp /path/to/your/rom.bin rom/dizzy.bin
tools/setup.sh
./play.sh
```

`tools/setup.sh` fetches the engine ([segagenesisrecomp](https://github.com/mstan/segagenesisrecomp),
a git submodule), applies this project's engine changes (`patches/engine/`), sets up cmake and
ninja in `.venv`, and builds the game. The ROM is needed at build time because the build translates
its program.

Packages: `tools/package_linux.sh` (Linux and Batocera) and `tools/package_windows.sh` (a Windows
cross-build with zig).

## License

[PolyForm Noncommercial License 1.0.0](LICENSE). Not affiliated with or endorsed by Codemasters or
Sega. Fantastic Dizzy is the property of its owners. This project does not include the game; the
screenshots above show it running from a player's own ROM.
