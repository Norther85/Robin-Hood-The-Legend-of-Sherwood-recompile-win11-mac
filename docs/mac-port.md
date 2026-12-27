# The Mac version (Apple silicon)

`./build-mac.sh` makes "Robin Hood - The Legend of Sherwood.app" from the user's own GOG installers: a native arm64 program, no
Wine, no Rosetta, with everything the Windows version has. Made on a Mac on 2026-12-27, from a plan written on Windows the same
day; the plan is in Git at `015949c`. This file says how it works, what was different from what was expected, and what was checked.

Read first: `CLAUDE.md` (the rules), `docs/plan.md` (addresses and reasons), `pcrecomp/docs/MACOS.md` (the tools).

## What is where

| Feature | On Windows | On the Mac |
|---|---|---|
| The game: menus, missions, saves | `native32` + `host.c` | `pcrecomp/runtime/win32hle` + `robin-recomp/mac/port.c` |
| Sound, music, speech | the game's `Fmod.dll` | `win32hle/fmod.c`, new |
| Movies | the game's `binkw32.dll` | `win32hle/bink.c`, on ffmpeg |
| Picture size, 1280x720 by default | F10, `picture=` in `robin_recomp.ini` | Cmd+comma, `picture=` in `robin.window` |
| English and Polish in one game | F10, `language=` | Cmd+comma, `language=` in `robin.window` |
| Mouse free to leave the window | `input_follow` | `follow` and `poll` |
| Scaling with FSR, vivid color, full screen | the presenter | `apphost.c`, `screen_fsr.m`, `menubar.m` |
| Pause while another program is in front | Windows tells the game | `in_front` |
| 25 pictures a second without a busy core | `shim_GetTickCount`, `shim_BinkWait` | `p_GetTickCount`; `not_yet` in `bink.c` |
| One-step build, both installers, second language | `build.ps1` | `build-mac.sh` |
| Undoing the install | `-Restore` | not needed: the app is separate, the game's folder is only read |

The app holds the game's files. What the game writes goes to `~/Library/Application Support/Robin Hood - The Legend of Sherwood`:
`DATA/Savegame`, `robin.window` (settings), `robin.registry`, `robin.log` (the last run), and what the game writes itself
(`Campaign.bck`, `DATA/Configuration/release.log`). **The app is not to be passed on**, and never committed.

## What was missing, and where it came from

`macport.py census` on the original exe found 18 functions that `win32hle` lacked, and FMOD's 45.

| Missing | Called from | Now |
|---|---|---|
| FMOD, 45 functions | thunks 0x005E39D0 to 0x005E3AD8 | `fmod.c`, below |
| `IDirectDraw7`, `DirectDrawEnumerateExA` | 0x005E1733, 0x005E42A9, 0x005E4448 | `ddraw.c`, from Dungeon Siege, without its Direct3D |
| `DirectInputCreateEx`, `IDirectInput7A`, `IDirectInputDevice7A` | 0x005F9C36 | `dinput.c` |
| `TextOutW`, `GetTextExtentPoint32W`, `DrawTextW`, `SetMapMode` | 0x00616870, 0x00616960 | `gdidc.c`: the texts of the `.tfn` fonts |
| `GetKeyboardLayout`, `MapVirtualKeyExA`, `DestroyIcon` | 0x005FB030, 0x005FB0F0, 0x005FB1D0, 0x0040B8A3 | `user32.c` |
| `TerminateThread`, `ReadProcessMemory` | 0x005F4850, 0x005F97F0 | `kernel32_crt.c`, `host_lite.c`, `guest_mem.c` |
| AVIFIL32, 7 functions: the game can record a movie of itself | thunks 0x005E3ADE to 0x005E3B02 | `avifil32.c`: says that the file cannot be made |
| C++ exceptions | 15 functions catch them | `eh_hle.c`, from Dungeon Siege, in place of `eh.c` |

`census.py` says FMOD is "lifted" because the DLL lies in the game's folder. It is not.

## What came out differently

- **Transparent pictures**: pixels from 0x8000 up vanished, the leaves had holes. The game leaves rubbish in the second value of
  `DDCOLORKEY`; it counts only with `DDCKEY_COLORSPACE` (`ddraw.c`).
- **DirectX**: the game takes DirectMusic for the sign of DirectX 6.1 (0x005E1440) and without it says that it wants a newer one.
  `music_create` gives it an object that can do nothing; it never asks for more.
- **The processor's name** in the Options: `CPUID` was not answered on arm64, and the registers kept what they had. It is a
  Pentium III now, in `recomp_types.h`. That file is shared with Windows, but only the part for other processors changed.
- **The pause** in the background: `win32hle` never sends `WM_ACTIVATEAPP` (0x0040959F), so `in_front` does, 0.7 seconds after the
  window has lost the focus. The title says "paused, click here to go on".
- **The mouse** needed `hle_dinput_follow_hook` (each movement is the way from the game's pointer at 0x006C1300 to the
  Mac's), and the pointer outside the window too, up to 40 points, for the map to scroll: `hle_screen_pointer`. A button
  pressed beside the picture is not passed on.
- **Polish letters** in a save's name: `ToAscii` knows the Polish programmers' layout when the code page is 1250 (`vk_polish`).
- **The other files of a second language**: one hook in `hle_path.c` instead of three functions, so all of `win32hle` sees them.
- **The switch of the language** is `execv` of the program itself. The process keeps its number, its place in the Dock and the
  command line it was started with. Under `--control` nobody is asked.
- **A first click on Save, or on the seal of a new player's page, does nothing** while the name still has the cursor. It is the
  game's own way: the PC's program does the same with Save.
- "Invalid arguments on command line" at the end of a log is the game's own as well: it takes an empty command line for one empty
  word (0x00409D10), on every system.

Expected, but no problem: the window's shape, the modes 1152x648 and 1408x792, `ShowWindow` in full screen.

## Sound (`fmod.c`)

What the game's files are (counted):

| Files | Format | Played as |
|---|---|---|
| `Data/Sounds`, `<language>/Data/Sounds` | WAV, PCM 16 bit, mono, 22,050 Hz, a few at 44,100, one 11,025 Hz 8 bit | samples |
| `Data/Musics` (20 files), `<language>/Data/Text/Dialogues` (166), 10 in `Data/Sounds` | **Ogg Vorbis, though named `.wav`** | streams |

- Files are read by what is in them, not by their name: ffmpeg.
- No 3D sound: `FSOUND_GetDriverCaps` answers 0, as FMOD's own does since Windows Vista, and the game pans its sounds itself.
- The pan is FMOD's: the square root of the share on each side, so that a sound in the middle keeps its loudness.
- `FSOUND_GetCurrentLevels` moves the mouths of the speakers (0x005A9B30 adds both sides, at most 1).
- A stream's end callback runs on a thread of its own.
- `HLE_FMODTRACE=1` prints what is loaded and played.

## The app and its script

- `macport.py app` got `--skip PATH` and `--add SRC=DST`. With them the second language goes into the app, the original exe where
  the PC's build is installed (`Game.original.exe`), and none of the PC's own files (`game.recomp.*`, `robin.pdb`, its settings).
  Nothing is written into the game's folder.
- The second language is put in as `Add-Language` in `build.ps1` does it: `<language>/Edition` holds its own of the files both
  editions share a place for. **The Polish edition has no `.tfn` fonts and must not find the English ones**, or it loses its letters.
- Saves in the game's folder are copied to the Mac's once, if there are none yet.
- Measured on an M4 with 16 GB, from the two installers to the app: 11 minutes, with the test run. The C takes 3 of them, compiling
  6 to 7. It needs 4 GB beside the installers. A second run: 3 seconds.

## Checked

By script, on an M4 with macOS 26.5, 2026-12-27 and 28. **Nobody has played it by hand yet.**

| Check | Result |
|---|---|
| The C; imports | 33,367 functions, 0 lift errors; 230 imports, none unanswered |
| Against the PC's program (in CrossOver on the same Mac) | logos, movie, menus, options, the first mission's letters and map: the same but for what moves; English and Polish |
| The first mission | 25.0 pictures a second, none late; about 7% of one core at 1280x720, 240 MB |
| The menus | drawn as often as the screen can; about 10% of one core at 60 a second |
| 1280x720, 1152x648, 1408x792, 640x480, 800x600, 1024x768, the game's own | menu, mission, the strip of leaves; the map's corners |
| Scrolling | mouse at the edge and up to 40 points outside, arrow keys |
| A sword fight | the knight at the first gate: the strokes drawn with the button held follow the mouse, they hit (5 and 50 points), he falls |
| Past the first mission, with the game's own cheat | the end of the first two missions, their letters and tallies, Nottingham and Sherwood Forest load and draw; nothing was played there. In a mission: pointer on the crouching figure (17,695 at 1280x720), `key F11`, `type winner`, `key enter` (the manual's last page but one) |
| An hour in the first mission, left alone | no error, and it still ran |
| A new player; a name with Polish letters | typed, saved, shown again |
| Saves | Mac to Mac, PC to Mac, Mac to PC, English to Polish |
| In a window | pointer and clicks, settings menu and top bar, full screen (3440x1440) and back, closing; hidden it pauses, and goes on when it is back |
| The language | Polish and back from the top bar, in the app |
| Movies, credits, leaving a mission, "Exit to windows" | right; the program ends by itself |
| Sound | movie, menu music, mission music and effects are there, no clipping; **not listened to** |
| `build-mac.sh` | both installers; one language; Polish alone; a folder with the PC's build and saves in it; a second run |
| Toolkit self-tests | all 18 |

Not checked: play in any mission after the first; a long session with somebody playing; the sound by ear.

If numbers differ from Windows in play (paths, distances, hits): compare the x87 rounding. Dungeon Siege needed `0aefe4d`
in `recomp_types.h` and `lift32.py`. It changes the C for Windows too, so take it only with a reason and test both.

## Tests

`./build-mac.sh --smoke`, or `macport.py smoke .` in `robin-recomp`, runs 70 seconds hidden and silent, with pictures and `sound.wav`
(`mac/macport.json` has the times and why). A test of your own: `--control FILE`, see `pcrecomp/docs/MACOS.md`. Never on the
user's own saves: use `--data` with a folder of its own. For the app itself: `open -n -a APP --env HOME=DIR --args --control FILE`.

At 1280x720 the menu's *Play* is at 875,331, *Load* at 875,372, *Options* at 875,455, the films at 875,490, the credits at 875,531, *Exit* at
875,572; the seal that says yes to a question is at 609,408. The menu is in the middle of the picture, so other sizes move it.
A new folder has no player: the game asks for a name first (the field is at 640,276, the seal at 609,518, clicked twice), and Esc
there takes "Robin". Look before you click: a test that clicked where *Play* would be missed it on that page.
