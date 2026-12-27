# Plan and status

The goal: Robin Hood: The Legend of Sherwood (GOG 1.1) as native code on Windows 11 and on Macs, built
in one step the way Jagged Alliance 2 is.

## State (2026-12-28)

The first mission runs on Windows and on the Mac. The Mac has all the Windows version has; so far only scripts have
seen it: `docs/mac-port.md` has the checks, and what came out differently.

Windows: steps 1 to 4 of `CLAUDE.md` are done. The user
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
| Installer | from a clean copy of the repository with only the installers in `cd\`: 5 min 5 s. Polish installed: menu and briefing, with GOG's flags on. English installed: movie and menu. Installing again: 2 s, all stages skipped. An install cut short is repaired; it refuses while the game runs; after `-Restore` every file is as before but the game's `release.log` and the new save |
| Polish edition | the same exe: menu, briefing and mission in Polish, with the Polish letters |

Not checked: F10/F11/FSR on screen, a fight, finishing a
mission, any other mission, a long session.

Next:

1. The user plays it, on Windows and on the Mac: the list above, and whether the sound is right on the Mac. A sword fight
   works on the Mac, by script.
2. Windows: build once with the Mac's changes. `recomp_types.h` changed (only its part for other processors), so the PC compiles
   the whole game again.
3. The commit of the Mac version: `build-mac.sh` has to be executable in Git, which a checkout on Windows does not keep by itself:
   `git add --chmod=+x build-mac.sh`.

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
- `Fmod.dll` 3.6 is packed with UPX. It is loaded natively on Windows; on a Mac its 45 calls are
  `win32hle/fmod.c` (`docs/mac-port.md`).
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

1. **rebase** (done): 0x00400000 to 0x006C7000, one patch (0x0050B57F, "Wide pictures" below).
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

### Compared with Ghidra (12.2, 2026-12-27)

No function has to be added. What was compared:

- **Starts**: Ghidra has 18,678, and 6 are no entry of ours: 0x00621D80, 0x00621DB8, 0x00621E5C, 0x00621EF0,
  0x00621F94 (0x00621E5C draws sprites) and 0x00647359 (C library).
  Nothing refers to them: no reference in Ghidra, and their addresses occur nowhere in the file.
- **Instructions**: of Ghidra's 747,484 all are in the lifted C but these six and `sub_005F8030`, which the host
  writes. This is the comparison that counts: Ghidra had not listed 0x00496510, the one that crashed, as
  a function either, but had its instructions.
- **Jump tables**: 482 with 4,768 targets, all lifted.
- **Pointers**: every code address in the data or in an instruction has an entry, but for text that looks like
  one and the C library's `__except` blocks (above).
- **What neither has**: 252 pieces, 18.5 KB: index tables of switches, and some 20 bits of code that nothing
  points at or jumps to.
- Not implemented by the lifter: `insd` (0x00498DC3, not a real instruction: a `ret` and padding read as an address) and
  `fnstenv`/`fldenv` in 0x0064D0D6 and 0x0064D38E (C library), called only by way of 0x0064D649, one of the pieces
  nothing reaches.

This rules out a missing function as far as the file shows it. It says nothing about a wrongly
translated instruction: only playing does. The scripts are in `work/` (`ghcov.py`, `ghrest.py`).

### Wide pictures (2026-12-27)

`picture=` in `robin_recomp.ini` `[display]`, or F10, "Picture size", from the next start. The default is `1280x720`;
`1152x648` and `1408x792` are offered as experimental; `640x480`, `800x600`, `1024x768` are the game's normal ones, and
`game` leaves the choice to the game's Options (the user's decision, 2026-12-27). `--picture WxH` takes any size, for tests.

- **Where the size is**: two floats in the player's profile, +0x54 and +0x58 of what 0x0055DBB0 returns, at 0x104 of
  `Data\Savegame\Profiles`. The host writes 0x0055DBB0 itself (`HOST_BODIES` in `run_lift.py`) and puts the size in
  there. With the setting off, a wide size left in a profile goes back to 1024x768.
- **The strip of leaves** along the bottom: only 1024 had the full one (0x0050B57F, `jne`, patched to `jb` in
  `rebase.py`), and it left a black gap on anything wider: `draw_button` in `host.c` repeats it to the corner.
- **The limit is the maps**, whose first two words in `Levels\Day\*.map` are width and height: Croisement01 and 03
  1408x960, Croisement02 1792x1152, Sherwood 1920x1088, Derby 1920x2752, Nottingham 2304x3520, Lincoln 2944x2176,
  Leicester 3136x1984, York 3136x2318. The view is the picture less 80 rows. So 1408 is the widest for all;
  1920x1080 runs the first mission, but is wider than the two smallest maps, and is not offered.
- **Zooming out** needs a map of twice the view (0x004C7CF0). At 1280 and 1408 only Lincoln, Leicester and York have
  that; at 1152 Nottingham too, as at 1024.
- **Checked by script** at 1408x792: menu, new player, Load, Options, Graphics; the first mission, scrolling with keys and
  mouse, zooming out; loading a save made at 1024x768; the smallest map (Croisement01 with the files of its mission
  Emb01 put in the first mission's place, in a test copy); choosing 1024x768 in the game's Graphics menu during a
  mission, which changes nothing. That menu marks none of its three sizes then and logs "unknown screen resolution":
  harmless. 1152x648: menu and first mission. 800x600 and 1024x768 with the setting off: as before.
- **Speed**: 24.6 pictures a second of the 25 the game asks for at 1920x1080, 30% of one core (13.5% at 800x600).
- **Not checked**: the window's new shape on screen (tests are hidden), and later missions.
- The user has seen the F10 item and picked 1280x720 with it.
- Menus keep their size in the middle of a wide picture, and movies are 640x480.

### The mouse was held (2026-12-27)

The user could not take the mouse out of the window, close it, or easily leave with Alt+Tab. The game sets its DirectInput
mouse `EXCLUSIVE | FOREGROUND` and its keyboard with `NOWINKEY`: Windows' pointer stands still while it is in front,
and the Windows key is dead. In `host.c`, with `native32_input_shared` in the toolkit:

- Both devices are made `NONEXCLUSIVE | FOREGROUND`, so Windows' pointer is free.
- The game's pointer (0x006C1300, floats, picture pixels; its thread 0x005F09E0) follows Windows' one. Each movement event
  gets the distance between the two instead of the mouse's own. Setting the place alone is not enough: the missions
  add the movements up themselves.
- The map scrolls with the pointer on the last pixel. Up to 40 pixels outside the window counts as that; further out the
  pointer is parked 8 pixels inside, so the map stands still.
- A button pressed outside the picture's window is not passed on. Keys held when the game loses the devices (Alt) are let go.
- `ShowCursor` is only counted, and the presenter hides Windows' pointer over the picture only (`draws_pointer`).
- `ShowWindow(SW_RESTORE)` at each return is left out unless the window is minimized: it would undo a maximized one.

- `SetCursorPos` does nothing. A mission calls it at every step (0x0050F98E, 25 a second) with the middle of the window: with
  the game's pointer following Windows', both stuck there. The user found it; the pretended pointer had hidden it.
- The input thread's events are made without their names, "Mouse Event" and "Keyboard Event": named ones are shared by all
  programs. With two copies open one of them stayed in the loading picture (seen once); without the names two copies
  loaded the first mission side by side (one run).

Checked by script with a pretended pointer (control lines `point X Y`, `press`): places, the edge, scrolling, a click on
Play. Checked by the user by hand (2026-12-27), after the last fix: the mouse works, in a mission too. Not
reported on: sword fights (drawn with the mouse).

### The language switch (2026-12-27)

F10, "Language", when the game's folder has more than one; `language=1045` in `robin_recomp.ini` `[game]`; `--language 1045`
for tests. It starts the game again, after asking.

- The game goes into the folder its registry value `Language` names (sub_004090D0). `language_start` picks it, and
  `registry_language` writes it into `robin.reg` before each start.
- The files both editions keep in `DATA` but that differ (fonts, `Default.res`, four level files) come with the added
  language in `<folder>\Edition`, and `edition_file` opens those (`CreateFileA` for reading, `FindFirstFileA`,
  `AddFontResourceA`). `Edition\Interface\Fonts` stands for the whole folder: the Polish edition has no `.tfn`, and the English ones
  would be used. The language without an `Edition` folder is the one the game was installed with, and the default.
- `build.ps1` adds the other edition when `extract\` or `cd\` has it (some 250 MB); `-OneLanguage` does not; `-Restore` takes out
  what has an `Edition` folder.
- Checked by script: the Polish edition alone (menus, films list, the first mission's letters, with the Polish letters); one
  copy with both, in Polish and in English; an English save loaded in Polish;
  `build.ps1` on a copy of the Polish edition (English added, both start), and `-Restore` (every file as before). By hand (the user, 2026-12-27): F10,
  Language, English to Polish, and the game came back in Polish.

- The first try closed the game and did not bring it back: native32_hold_image keeps the game's process in a job that ends
  everything in it with the first process, the new one too. The job now allows CREATE_BREAKAWAY_FROM_JOB and `start_again` uses
  it (**toolkit fix**, native32.c, for the other projects). Checked by script in a real window, Polish to English, with the
  control command `language 2047`.

### Processor and graphics card (2026-12-27)

On a Ryzen 5 7500F and an RTX 5070, 1280x720 with FSR on a 3440x1440 screen:

- The user's own game: 16 to 20% of one core (1.6% of the processor), 1.5% of the graphics card, some 200 MB of memory.
- A hidden test: a mission in front 16 to 19% of one core at 24.9 of the 25 pictures a second it asks for; behind another
  program 1 to 4%.
- 85% of the samples are in 0x0050F710, the game's main loop, which also does the waiting. No need to optimize.

### Greenwood

https://github.com/sergio-asenjo/Greenwood is a matching decompilation of this same `Game.exe` (same sha256). It has no
licence: read it to understand the game, copy nothing. Its function list has 12 that ours lacks, all in the
pieces nothing reaches (above), which confirms the comparison with Ghidra. It was used here for the zoom rule and the map size.

## The installer (`build.ps1`)

From Jagged Alliance 2's, with these differences, which its own could use too:

- A stage's key holds the exe's contents, not its path. With the path the same game in another
  folder was recompiled from the start, and `Substring($Root.Length)` fails on a path shorter than the
  repository's (`C:\GOG Games\...`). Desperados and Dungeon Siege have the same line.
- The installer is unpacked into `extract\<language>.part` and renamed when complete.
- `-Installer` counts even when a game was already found; `-Language en|pl` picks the edition.

## The toolkit

`pcrecomp/` started as Jagged Alliance 2's copy at its `22db2fd`, then the newest: compared file by file
with those of Desperados, Dungeon Siege, The Longest Journey, Commandos and Dune 2000, no
file exists only in another copy. Dune 2000's `native32.c` has 114 lines of its own, among them a
wait in `Flip` (60 a second, `DDW_FLIP_HZ`) for a game that paces itself on the screen: look
there first if this one runs too fast. 

Local fixes, to go to the other projects and upstream. For Windows, all in `runtime/native32`:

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
5. Windows' compatibility flag `DWM8And16BitMitigation` no longer blackens the picture (`dd_shimmed` in
   `native32.c`). With it `apphelp.dll` hooks DirectDraw's method tables again for each new object, over the
   host's hooks, and turns `SetDisplayMode(800, 600, 16)` into 32 bits. GOG's installer asks for that flag
   for `game.exe` (`goggame-1207659008.info`), and Windows may set it by itself, so an installed copy was black where
   `build\robin.exe` was not: test the installed exe, with
   `__COMPAT_LAYER="DWM8And16BitMitigation 8And16BitAggregateBlts"` in the environment.
   The other projects have not shown this: the user saw no black picture in any of them, though Windows has set the
   same flag on this PC for Commandos' and Dune 2000's exe. Why they are spared was not looked into. They do not
   need the change; if one ever turns black once installed, look here first.
6. `native32_input_shared(follow, press)` in `dinput32.c`: a game that takes the mouse for itself shares it ("The mouse was
   held" above). Off unless the host asks. `present_hooks.draws_pointer` goes with it.

For the Mac, in `runtime/win32hle` where nothing else is said. Of these files the Windows build reads only that of 1:

1. `recomp32/recomp_types.h`: `CPUID` on a processor that is no x86 answers as a Pentium III. It answered nothing, and the
   registers kept what they had: the Options showed a processor without a name, at 0 MHz.
2. `fmod.c`, new: FMOD 3's samples, streams and channels. Its music modules, DSP units and 3D sound are not there.
3. `ddraw.c`, `ddraw_int.h`: `IDirectDraw7` and its surfaces, `DirectDrawEnumerateExA`, from Dungeon Siege (without Direct3D 7). The
   second value of a colour key counts only with `DDCKEY_COLORSPACE`.
4. `dinput.c`: DirectInput 7 (`DirectInputCreateEx`, `CreateDeviceEx`). `hle_dinput_follow_hook`: the game's pointer follows the
   Mac's, and no mouse is exclusive.
5. `eh_hle.c` in place of `eh.c`, with its hooks in `host_lite.c` and `kernel32_crt.c`: C++ exceptions, from Dungeon Siege.
6. `gdidc.c`: `TextOutW`, `GetTextExtentPoint32W`, `DrawTextW`, `SetMapMode`. `user32.c`: `MapVirtualKeyExA`, `GetKeyboardLayout`, `DestroyIcon`;
   `ToAscii` knows the letters Alt gives in the Polish programmers' layout, when the code page is 1250. `avifil32.c`, new: refuses.
7. `kernel32_crt.c`, `host_lite.c`, `guest_mem.c`: `TerminateThread` (the thread ends where it next takes the machine) and
   `ReadProcessMemory`.
8. `bink.c`: `BinkWait` rests for a millisecond when it answers "not yet". This game asks without a pause: a core was busy, and
   Esc hardly got through.
9. `hle_path.c`: `hle_path_hook`, another file read in place of one of the game's.
10. `screen.c`, `win32hle.h`: `hle_screen_pointer`, the desktop's pointer counted from the window's corner, also outside it. A button
    pressed beside the picture is not passed on when the mouse is free.
11. `apphost.c`, `apphost.h`, `screen.c`, `wsock32.c`: Commandos' work of the same day, a port's own lines in the settings menu and
    the top bar (`.menu`, `apphost_set`). New for tests: `drag X Y X Y ...`, `hold X Y`, `drop X Y`,
    `down KEY`, `up KEY`, `point X Y`, `tap`.
12. `tools/macport/macport.py`: `app --skip`, `--add`; the icon and the question about the network come from the exe the app
    really has; the smoke test's report names `[game] FATAL` too.
