Fantastic Dizzy: native PC build (unofficial, non-commercial)
================================================================

A static recompilation of the Mega Drive / Genesis game "Fantastic Dizzy"
(Codemasters, 1993) to native code, with optional extras: wide screen, co-op
for up to four players, an item randomizer, CRT picture modes and save pages.

YOU MUST SUPPLY YOUR OWN ROM. No game data is included.
  Required dump: Fantastic Dizzy (USA, Europe), 512 KB, not zipped
  CRC32 46447E7A   SHA-1 B320174D3B43F30B477818A27B4DA30462A52003

Linux (x86-64, glibc 2.38 or newer: Ubuntu 24.04, Fedora 39, SteamOS 3.6 ...)
  1. Extract the archive anywhere.
  2. Copy your ROM into the FantasticDizzy folder (any name ending .bin/.md/.gen).
  3. Run FantasticDizzy.sh   (or FantasticDizzy.sh /path/to/rom.bin)

Windows (x86-64, Windows 10 or newer)
  1. Extract the zip into a folder.
  2. Copy your ROM into that folder.
  3. Double-click FantasticDizzy.bat (or drop the ROM on it).

Batocera (x86-64, version 40 or newer)
  1. Extract the Batocera zip into /userdata/roms/ports (the "ports" folder of the
     share). You get "Fantastic Dizzy.sh" and a "fantasticdizzy" folder.
  2. Copy your ROM into the fantasticdizzy folder. If the ROM is already in
     roms/megadrive with "dizzy" in its name, it is found there and this step
     can be skipped.
  3. Update the game list (Game settings > Update gamelists) and start
     "Fantastic Dizzy" from Ports.
  Without a ROM the game says so on screen. If it does not start at all,
  fantasticdizzy/last_run.log says why.

Playing
  The game starts fullscreen. Everything works from a game controller:
    D-pad or left stick   move
    Left button           A: item screen
    Bottom button         B: talk, pick up, use
    Right button          C: jump
    Top button or R1      run (or double-tap left / right)
    Start                 pause menu: diary (save and load), options, video
                          settings, quit game
  Keyboard: arrows, Z = A, X = B, C = C, Enter = Start, D = run.
  Player 2 keyboard: I/J/K/L, N/M/comma = A/B/C, right Shift = Start.
  Co-op: players 2 to 4 press Start on their own controller to join at any
  time; the screen splits. Each controller is one player, in the order they
  were connected.
  F7 = save-state browser, F10 = more options, F11 = fullscreen.

Files
  settings.ini and enhancements.ini (created on first run, in the game folder)
  hold the settings. Saves and the diary are kept in the same folder.

License
  PolyForm Noncommercial License 1.0.0 (see LICENSE). Third-party components
  are listed in THIRD-PARTY-LICENSES.md. Not affiliated with or endorsed by
  Codemasters or Sega. Built with the segagenesisrecomp framework:
  https://github.com/mstan/segagenesisrecomp
