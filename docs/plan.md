# Plan and status

The goal: Robin Hood: The Legend of Sherwood (GOG 1.1) as native code on Windows 11, built
and installed in one step the way Jagged Alliance 2 is; then the Mac.

## State (2026-12-27)

Steps 1 to 4 of `CLAUDE.md` are done on Windows: the first mission runs. The user
played it in a window on 2026-12-27: sound, movies and the mission work. They found old pointers left
in the menu and the letters, a black window at the start and no Esc in the movie. All three were fixed the
same day and the user confirmed the fixed build: no traces, sound and video, scrolling the map.

Checked by script, hidden and silent, on test copies (2026-12-27):

| | |
|---|---|
| Dry run | every import bound: 0 unresolved |
| Start | title picture, logos, intro movie, main menu |
| First mission (Lincoln) | briefing, map, Robin walks where he is sent, the view scrolls, the menu |
| Speed | 25.0 pictures a second in the mission, 13.5% of one core |
| Saves | saved under a name, program started anew, loaded from the main menu |
| Leaving | "Exit to windows" and the window's X both end the program |
| F10 menu | while it is open the game's pointer stays still; its picture was not looked at |
| Polish edition | the same exe: menu, briefing and mission in Polish, with the Polish letters |

Not checked: F10/F11/FSR on screen, a fight, finishing a
mission, any other mission, a long session.

Next:

1. The user plays it in a window: the list above.
2. The function catalog against Ghidra's (REA): one missed function has already stopped a mission.
3. `build.ps1`: check, build, install, restore. Then the Mac.

## Does it exist already?

One web search on 2026-12-27: no open-source engine, reimplementation or decompilation
found. A team ports it to Amiga-compatible Apollo hardware. GitHub was not searched itself.

## The game

- Two installers in `cd/`, English and Polish, both 80557, unpacked with innoextract to
  `extract/en` and `extract/pl` (never run). `Game.exe`, `Fmod.dll`, `binkw32.dll`,
  `SDL.dll` and `ddraw.dll` are the same in both.
- `Game.exe`: 32-bit, linker 6.0, 2003-01-15, 2,899,968 bytes, base 0x00400000, entry
  0x00643885, no relocations, no TLS, not packed (.text entropy 6.55). Static CRT.
- `Robin Hood.exe` (2010, uses `SDL.dll` 1.2 and the VC90 runtime) is GOG's launcher. The
  GOG task starts `Game.exe` itself, so neither it nor SDL is needed.
- `Fmod.dll` 3.6 is packed with UPX. It is loaded natively on Windows; a Mac needs FMOD's
  45 calls written, or the DLL unpacked and lifted.
- `ddraw.dll` + `dxcfg.exe`: GOG's DirectX wrapper. The host should load Windows' own, as
  for Jagged Alliance 2.

What it asks of the system (imports of `Game.exe`):

| DLL | |
|---|---|
| KERNEL32 | 101 |
| USER32 / GDI32 | 35 / 20. No windows hooks, no `ClipCursor`; it sets the pointer (`SetCursorPos`) |
| DDRAW | `DirectDrawCreate`, `DirectDrawEnumerateExA` |
| DINPUT | `DirectInputCreateEx`: mouse and keyboard may both come this way |
| fmod | 45, with 3D sound and streams |
| binkw32 | 10. The movies are Bink (`BIKi`), named `.vid` |
| AVIFIL32 | 7: it can record an AVI |
| ADVAPI32 | 5: `Software\Spellbound Software\Robin Hood 1.0` (0x006A6DB4) |
| ole32, WINMM | 3, 1 |

- No text about a CD or a copy protection was found in the exe, and no run has met one.
- Language: the exe holds a list of folder names, 1028 to 3082 (from 0x006A6D60), among them
  2047 (English) and 1045 (Polish). How it picks one: see the host. One build serves both
  editions.
- The editions differ in more than the language folder: ten fonts, `Interface\Default.res` and four
  files of three levels (`h09_not_vl`, `s05_yrk_ec`, `str02_der_mp`); only the English one has the
  `.tfn` fonts. A mix of the two shows Polish without its own letters.
- Saves: `Data\Savegame`, `Savegame_%03i`.

## Pipeline

1. **rebase** (done): 0x00400000 to 0x006C7000, no patches.
2. **catalog** (done, 155 s): 33,366 functions, 95.9% of the code range. 13,775 C++
   exception stubs and funclets (destructors, mostly: 15 functions catch), where
   Jagged Alliance 2 was C.
3. **lift** (done): 33,367 functions, 0 lift errors, 79 s. 15 functions with a `catch`. Not implemented: `insd` 1, `fnstenv` 2, `fldenv` 2.
4. **build** (done): `build.cmd`, under a minute, no errors.

## The host (`src/runtime/host.c`)

Derived from Jagged Alliance 2's. What the game does, and what is done about it:

- **Window**: class `SBDRAW` (0x006A7300), window procedure 0x004094F0, message pump 0x005E1380
  (one message a pass). It looks for a window of that class first and leaves if there is one:
  a second copy on the same desktop does not start.
- **Picture**: `IDirectDraw7`, 16-bit, a flip chain (0x005E41D0). 800x600 for the splash and the
  menu, 640x480 for the logos and the movie. Kept in the window and shown by the presenter,
  capped at 60 pictures a second (`--fps N`).
- **Input**: DirectInput 7 only (`IDirectInput7A`, `CreateDeviceEx`, buffered, read by a thread
  of the game's own: 0x005F13C0). Movements, not places: no pointer coordinates to convert.
- **Registry**: `HKLM\Software\Spellbound Software\Robin Hood 1.0`, written at every start
  (sub_0040A0D0). Served from `robin.reg` beside the program, so no administrator rights.
- **Language**: `Language` in that key (0x004091D8); without it, the first folder that exists of
  the list 1031, 2047, 1036 ... (sub_004090D0). GOG's folder has one, so it finds it.
- **Movies**: Bink, played by 0x00401130, which asked `BinkWait` without a pause: 100% of a core,
  and the input thread hardly got a turn. The answer now takes a millisecond: 7%.
- **Clock**: a mission's step waits for 40 ms by asking `GetTickCount` in a loop (0x0051011D). That took a
  whole core, and the count moves 15.6 ms at a time, so it made 21.3 pictures a second. It now gets
  a count by the millisecond, and a wait sleeps: 25.0 a second. That is the speed the game asks
  for, and 17% faster than the 47 ms step.
- **The game's own messages**: `sub_005F8030` (fatal, file, line, format ...) formats every error and drops
  all but the fatal ones. The host writes it itself (`HOST_BODIES` in `run_lift.py`) and logs them as
  `[game]`. They named the missing map surface at once. In a mission one is left, of unknown
  effect: `RHengine.cpp:1348 Unimplemented chunk skipped`.
- **Closing the window**: the game notes it (0x006C06AC) but only a mission reads the note, so
  the program ended up running unseen. `WM_CLOSE` now ends it.
- **Screen saver**: it is turned off for all of Windows at 0x0040A2D3. Not passed on.
- When another program is in front the game pauses by itself (`WM_ACTIVATEAPP`, flag 0x006A6D27) and waits in
  its one `GetMessageA` (0x005E1418). Kept. Pictures were sent out in `PeekMessageA` only, so the last one
  before the pause was not shown, and a game started behind another window stayed black (the user saw
  it). `shim_GetMessageA` sends it out, and the title says "paused, click here to go on".
- **Losing the input**: the game takes mouse and keyboard once, as it becomes active (0x005F9EA0). If Windows
  refuses, it runs on without them and a click does not help (the user could not skip the movie; a test
  message of mine had made it active while another window was in front). `input_again` in the host tries
  again twice a second while the game is in front. The retry was
  checked by script (`noinput`); the user confirmed Esc with a real keyboard.

Tests: `--headless` (a desktop nobody sees, no sound) with `--control FILE`, whose lines move the
pointer, click, press keys and take pictures (see the comment in `host.c`). Input goes to the
toolkit's stand-in for DirectInput, so the real mouse is left alone. Always on a copy of the
game. The first hidden runs were not silent: the toolkit undid the host's own mute. The host now
asks the toolkit for it (`PCRECOMP_MUTE`). Jagged Alliance 2's host has the
same code, so probably the same fault (not tested).

### Functions the catalog missed

Starting a mission stopped with `ICALL: unresolved VA 0x00496510`. That function is named only by
a vtable slot (0x00677E88), and this exe has no RTTI for `rtti.py` to find vtables by. All of
the image was then searched for addresses of uncovered code (the search: words anywhere in it
that point to an aligned start or a C++ exception prologue no function covers). Six were real:
0x00496510 and five catch blocks (0x006663D3, 0x0066646B, 0x0066BF23, 0x006716E4, 0x006718E4). They
are in `tools/seeds/game.exe.manual-seeds.json`, which `catalog.py` reads. The others are jump
tables, text, and ten `__except` blocks of the C library (scope tables from 0x0067BE38), left out:
they run only after a fault inside it.

## The toolkit

`pcrecomp/` is Jagged Alliance 2's copy at its `22db2fd`, the newest: compared file by file
with those of Desperados, Dungeon Siege, The Longest Journey, Commandos and Dune 2000, no
file exists only in another copy. Dune 2000's `native32.c` has 114 lines of its own, among them a
wait in `Flip` (60 a second, `DDW_FLIP_HZ`) for a game that paces itself on the screen: look
there first if this one runs too fast. 

Local fixes, to go to the other projects and upstream, all in `runtime/native32`:

1. `DirectInputCreateEx`: the ANSI interfaces it makes (`IDirectInput2A`, `7A`) are wrapped like
   `DirectInputCreate`'s, and `IDirectInput7::CreateDeviceEx` is hooked, so the stand-in for test
   input works there too (`native32.c`, `dinput32.c`).
2. `native32_input_blocked(cb)`: while the host's own menu is open the game's DirectInput
   devices report nothing new; what is let go is still let go (`dinput32.c`).
3. A surface asked for in video memory that Windows refuses (0x88760233) is made in system memory, now
   also for the windowed stand-in (`dd_surf` in `native32.c`). Without it a mission had no map: the
   briefing stayed behind the figures.
4. Flipping the stand-in's chain exchanges the two pictures; it used to copy the back one over the front
   (`ddw_chain_flip`). Robin Hood redraws only what changed (its flip: 0x005E538F) and wiped its pointer where
   it was two pictures ago, so a trail of pointers stayed in the menu and the letters. The test's `wave`
   shows it: thousands of wrong pixels in the menu with the copy, 0 with the exchange. Jagged Alliance 2 uses this same
   path: test it there before taking the change over.

