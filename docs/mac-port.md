# The Mac version (Apple silicon): what to do

A work plan for whoever makes the Mac app, on the Mac. **Nothing here has been built or run on a Mac yet.**
Written on Windows on 2026-12-27 from this project's code, the import census (below) and the finished Mac
ports of the user's other games. What is only expected is marked so.

Read first: `CLAUDE.md` (the rules), `docs/plan.md` (addresses and reasons), `pcrecomp/docs/MACOS.md` (the tools).

## The goal

`./build-mac.sh` makes "Robin Hood.app" from the user's own GOG installer: a native arm64 program, no Wine, no
Rosetta. Everything the Windows version has:

| Feature | On Windows | On the Mac |
|---|---|---|
| The game: menus, missions, saves | `native32` + `host.c` | `win32hle` + `mac/port.c` |
| Sound, music, speech | the game's `Fmod.dll` | **to write**: `fmod.c`, step 4 |
| Movies | the game's `binkw32.dll` | there: `win32hle/bink.c` on ffmpeg |
| Wide picture, 1280x720 by default | F10, `picture=` | to port: step 6 |
| English and Polish in one game, switched in the menu | F10, `language=` | to port: step 7 |
| Mouse free to leave the window | `input_follow` | to port: step 5 |
| Scaling with FSR, vivid color, full screen, remembered | the presenter | there: `apphost.c`, `screen_fsr.m`, `menubar.m` |
| Settings menu | F10 | there: Cmd+comma and the top bar; two entries to add |
| 25 pictures a second without a busy core | `shim_GetTickCount`, `shim_BinkWait` | to port: step 5 |
| One-step build, both installers, second language | `build.ps1` | to write: `build-mac.sh`, step 8 |
| Undoing the install | `-Restore` | not needed: the app is separate, the game's folder is only read |

## Which project to copy what from

| From | What |
|---|---|
| **Dungeon Siege** (github.com/Norther85/Dungeon-Siege-recompile-win11-mac, branch `main` at `c74c137`) | `IDirectDraw7` and `DirectDrawEnumerateExA` in `win32hle/ddraw.c`; C++ exceptions, `win32hle/eh_hle.c`; `mss6.c` as the model of a sound library; x87 rounding (`0aefe4d`) |
| **Jagged Alliance 2** | `build-mac.sh`, `mac/port.c`, `mac/macport.json`: the shape of this port. Our `pcrecomp/runtime/win32hle` is the same as its copy |
| **The Longest Journey** | the language switch: `src/posix/host.c` (`switch_language`), `macmenu.m`; `docs/mac-port.md`, what went wrong there |

The Dungeon Siege folder on the Windows PC is an older copy without the Mac part. Take it from GitHub, or from the
Mac if it is there.

**Do not copy Dungeon Siege's `win32hle` over ours.** It split off earlier: ours has `apphost.c`, `menubar.m`, `screen_fsr.m`,
the exact sleeps and Commandos' fixes, its own has not. More than 30 files differ. Merge the named parts by hand.

## What is missing (measured)

`macport.py census` on the original exe, 2026-12-27: 11 DLLs. `win32hle` lacks 18 of the exe's functions, and FMOD's 45:

| Missing | Called from | What to do |
|---|---|---|
| FMOD, 45 functions | thunks 0x005E39D0 to 0x005E3AD8 | write `fmod.c` (step 4) |
| `IDirectDraw7` | 0x005E1733, 0x005E42A9, 0x005E4448 | from Dungeon Siege |
| `DirectDrawEnumerateExA` | thunk 0x0064FC46 | from Dungeon Siege |
| `DirectInputCreateEx` | thunk 0x0064FC52, asked for `IDirectInput7A` (0x005F9C36) | write (step 3) |
| `GetTextExtentPoint32W`, `DrawTextW` | 0x00616870 | write: text of the `.tfn` fonts |
| `TextOutW`, `SetMapMode` | 0x00616960 | the same |
| `GetKeyboardLayout`, `MapVirtualKeyExA` | 0x005FB030, 0x005FB0F0, 0x005FB1D0 | write: the A version exists |
| `DestroyIcon` | 0x0040B8A3 | answer 1 |
| `TerminateThread` | 0x005F4850 | look at the function first, then decide |
| `ReadProcessMemory` | 0x005F97F0 | copy within the game's memory |
| AVIFIL32, 7 functions | thunks 0x005E3ADE to 0x005E3B02 | a recorder of movies: refuse in `AVIFileOpenA` |

`census.py` says FMOD is "lifted" because the DLL lies in the game's folder. It is not: see step 4.

## Before starting

1. Commit and push on Windows, then `git clone` or pull on the Mac.
2. Bring the two GOG installers (`.exe` and `-1.bin` each) into `cd/`. They are not in Git.
   **Do not bring `extract/en` from the PC**: `build.ps1` has installed the recompiled `Game.exe` there. The original is
   beside it as `Game.original.exe`; `tools/rebase.py` knows that, the census does not.
3. `src/recomp/gen` and `work` are not in Git either: the Mac makes its own. The addresses are the same on both.
4. Some 10 GB free. With 16 GB of memory let the build choose its own number of jobs (`pcrecomp_hle.cmake`).

## Steps

Do them in this order. Each ends with something that can be checked.

### 1. The C, on the Mac

```sh
python3 -I pcrecomp/tools/macport/macport.py doctor --fix        # tools, libraries, pcrecomp/.venv
innoextract --gog --output-dir extract/en "cd/setup_robin_hood_-_the_legend_of_sherwood_1.1_gog_v3_(80557).exe"
cd robin-recomp && ln -s ../extract/en game
../pcrecomp/.venv/bin/python -I tools/rebase.py
../pcrecomp/.venv/bin/python -I tools/catalog.py
../pcrecomp/.venv/bin/python -I run_lift.py
```

Done when it says 33,367 functions, 0 lift errors, as on Windows. On the PC catalog took 155 s and lift 80 s.

### 2. The port's skeleton

`macport.py init . --title "Robin Hood: The Legend of Sherwood" --exe Game.exe --id robin`. It writes `mac/port.c` and
`mac/macport.json`. `CMakeLists.txt` has its Mac branch already, with the target `robin`, and `init` leaves it alone. Then, in `port.c`:

- `.id = "robin"`, `.scale = "fsr"`.
- Registry: `APPHOST_HKLM`, `Software\\Spellbound Software\\Robin Hood 1.0`, value `Language` (step 7).
- The two bodies `run_lift.py` leaves out (`HOST_BODIES`), without which it does not link: `sub_005F8030`, the game's messages
  (log them as `[game]`: they name what is wrong at once), and `sub_0055DBB0`, the profile (step 6).
- `recomp_lookup_manual` for 0x0044FD20 (step 6). The toolkit's own is weak, so ours replaces it.

**In all code taken from `host.c`**: on Windows a game's address is a real pointer, on the Mac it is not.
`*(float*)(uintptr_t)p` becomes `MEMF(p)` or `hle_ptr(p)`; `ARG(n)` becomes `A32(n)`, `APTR(n)`, `ASTR(n)`; and
`g_eax = x; g_esp += 4 + 4 * n` becomes `RET(x, n)`. `sub_0055DBB0`, `draw_button` and the shims all need this.

### 3. Bind everything

- **DirectDraw 7**: from Dungeon Siege's `ddraw.c`, the parts with `dd7`, `v7`, `caps2`, `g_vt_dd7`, and the two `Ex` functions. The game
  uses no Direct3D, so leave `d3d7.c` out, and its `hle_d3d7_query` call. Keep our `WaitForVerticalBlank`.
- **DirectInput 7**: `DirectInputCreateEx(hinst, version, iid, &out, outer)`, five arguments. `IDirectInput7A` is `IDirectInput2A` with
  `CreateDeviceEx(guid, iid, &out, outer)` added at the end. The game asks it for `IDirectInputDevice7A` (0x0067A768), which is
  `IDirectInputDevice2A` with `EnumEffectsInFile` and `WriteEffectToFile` at the end: answer both with an error.
  `QueryInterface` of both has to know the new names.
- **Exceptions**: `RaiseException` ends the run here. 15 functions of the game catch C++ exceptions; whether it throws in
  play is not known. Take `eh_hle.c` in place of `eh.c`, and the hooks Dungeon Siege's `host_lite.c` and `kernel32_crt.c` have for it.
- The small ones in the table above.

Done when `build-mac/robin --dry` lists nothing unanswered.

### 4. Sound: `fmod.c`

The only big piece. `Fmod.dll` cannot run on a Mac; it is packed with UPX, and lifting it would bring MSVCRT and DirectSound's
or waveOut's timing with it. Writing its 45 functions is the better way: `mss6.c` does the same for Miles. Put it in
`pcrecomp/runtime/win32hle/fmod.c`, names as in the import table (`_FSOUND_Init@12`), mixed into one `hle_audio_stream`.

What the game's files are (counted):

| Files | Format | Played as |
|---|---|---|
| `Data/Sounds`, `<language>/Data/Sounds` | WAV, PCM 16 bit, mono, 22,050 Hz, a few at 44,100, one 11,025 Hz 8 bit | samples, 3D |
| `Data/Musics` (20 files), `<language>/Data/Text/Dialogues` (166), 10 in `Data/Sounds` | **Ogg Vorbis, though named `.wav`** | probably streams |

So look at the first four bytes, not at the name. ffmpeg, which is there for the movies, reads Ogg.

The functions, by how much they matter:

1. `Init`, `Close`, `GetVersion` (**a float, on the x87 stack**: see what the game compares it with), `SetOutput`, `SetDriver`, `SetMixer`,
   `SetHWND`, `SetBufferSize`, `GetNumDrivers`, `GetDriverName`, `GetDriverCaps`, `GetMaxChannels`,
   `GetNumHardwareChannels`, `SetMinHardwareChannels`, `SetMaxHardwareChannels`, `GetOutputHandle`: one driver, software channels only.
2. `Sample_Load`, `Sample_Free`, `Sample_GetLength`, `Sample_GetDefaults`, `Sample_GetMode`, `PlaySound`, `PlaySoundEx`, `StopSound`, `IsPlaying`,
   `SetPaused`, `SetVolume`, `SetPan`, `SetPriority`, `SetCurrentPosition`.
3. `Stream_OpenFile`, `Stream_Play`, `Stream_Stop`, `Stream_Close`, `Stream_GetTime`, `Stream_SetTime`, `Stream_GetLengthMs`,
   `Stream_SetEndCallback`: the callback is game code. It must be called with the machine lock held (`hle_call_guest`),
   as `winmm.c` does for its timers. Music that does not go on to the next piece, or speech after which a scene waits, means this.
4. `Sample_SetMinMaxDistance`, `3D_SetAttributes`, `3D_Listener_SetAttributes`, `3D_Listener_SetDistanceFactor`,
   `3D_Listener_SetRolloffFactor`, `3D_Update`: volume and side by distance.
5. `GetCurrentLevels`: perhaps for lips or a meter; look who asks.

Files are opened through `hle_path.c`, so that the language's own files are found (step 7). `macport.py smoke` writes what
was played to `sound.wav`; the Windows test cannot, so the comparison with Windows is by ear.

To see the picture first, start with stubs: every load succeeds, nothing plays, `IsPlaying` answers 0.

### 5. What the Windows host found: the same traps

Each cost time on Windows. The reasons are in `docs/plan.md`; the function named is the one in `host.c`.

| Trap | In `host.c` | On the Mac |
|---|---|---|
| A mission waits 40 ms by asking `GetTickCount` in a loop (0x0051011D) | `shim_GetTickCount` | needed: a core is busy otherwise. After 8 equal answers rest 1 ms (`hle_block_begin`, `hle_sleep_us`, `hle_block_end`). The count is exact already |
| A movie asks `BinkWait` without rest (0x004012FD), and Esc does not get through | `shim_BinkWait` | needed: `k_Wait` in `bink.c` does not rest either |
| Flipping must exchange the two pictures, or pointers leave a trail | toolkit fix 4 | `sf_Flip` does exchange: only check it |
| A mission puts the pointer in the middle at every step (0x0050F98E) | `shim_SetCursorPos` | needed: do nothing |
| The mouse was held in the window | `input_follow`, `input_press` | below |
| `WM_CLOSE` leaves the game running unseen | `shim_DefWindowProcA` | check it: end the program |
| It takes the input once and never again | `input_again` | expected to be no problem: `Acquire` does not fail here |
| The last picture before a pause is not shown | `shim_GetMessageA` | check it: start it behind another window |
| Two copies share events by name | `shim_CreateEventA` | no problem: names are per program here |
| `ShowWindow(SW_RESTORE)` at each return | `shim_ShowWindow` | check it with a full-screen window |
| The screen saver is turned off (0x0040A2D3) | `shim_SystemParametersInfoA` | answer 1, do nothing |

**The mouse.** The toolkit holds it for a game with an exclusive DirectInput mouse (`want_relative` in `screen.c`), which this game
has; Ctrl+Cmd lets go. The user did not want that on Windows, so do the same here:

- Make the devices not exclusive (`SetCooperativeLevel` with 6, whatever the game asks), and call `hle_screen_confine(0)`.
- Give each movement event the way from the game's own pointer (0x006C1300, two floats, in the picture's pixels) to the
  real one, as `input_follow` does. **Setting the game's pointer alone is not enough**: missions add the movements up themselves.
  `dinput.c` needs a hook for it, like `native32_input_shared(follow, press)` in `native32/dinput32.c`.
- Keep the rules: outside the window up to 40 pixels counts as the edge, so that the map scrolls; further out the pointer is
  parked 8 pixels inside; presses outside the picture are not passed on; the Mac's pointer is hidden over the picture only.
- In full screen the pointer has to reach the last pixel on all four sides, or the map does not scroll. The Mac's top bar and
  Dock must stay away.

### 6. The wide picture

`picture=1280x720` is the default; `1152x648` and `1408x792` are experimental; `640x480`, `800x600`, `1024x768` and `game` are normal.
No wider than 1408: the smallest maps end there. The user decided these names and this order.

- `sub_0055DBB0`: puts the size at +0x54 and +0x58 of the profile, and takes a wide size out again when the setting is off.
- `draw_button` (0x0044FD20): repeats the strip of leaves along the bottom.
- The patch at 0x0050B57F is in `tools/rebase.py`: done with the lift.
- `g_modes` in `ddraw.c` lacks 1152x648 and 1408x792. The game does not choose from that list, so it may not matter: check that
  `SetDisplayMode` takes them.
- The window's shape follows the picture's: 16:9, not 4:3. `hle_screen` scales by the picture's own size; look at it.
- The menu entry "Picture size (from the next start)". `apphost.c`'s menu is fixed (`g_picture`): **add
  `.menu` and `.menu_chosen` to `apphost_game`**, for the popup and the top bar both. That is a toolkit change: list it in `docs/plan.md`.

### 7. English and Polish

- The game goes into the folder that the registry value `Language` names: `2047` English, `1045` Polish. `apphost`'s registry is
  written out and read again (`hle_reg_load`), and what was read wins over `.registry`. `.setup` runs after that: set the value there
  (`hle_reg_set_string`), at every start.
- The files both editions share a place for, but differ in, lie in `<folder>/Edition`: `Interface/Fonts` (the whole folder), `Interface/Default.res`,
  and four level files (`Add-Language` in `build.ps1` has the list). `edition_file` in `host.c` swaps the path in three functions:
  `CreateFileA` (reading only), `FindFirstFileA`, `AddFontResourceA`. On the Mac `fmod.c` and `bink.c` open files as well, but none of the
  swapped ones is a sound or a movie.
- **The Polish edition has no `.tfn` fonts and must not find the English ones**, or it loses its letters.
- The English `.tfn` fonts name SimSun, and `simsun.ttc` is a collection of fonts: see that `gdidc.c` can open it, and `TextOutW` draws
  with it. This is probably how all English texts are drawn, so the pictures of both languages have to be compared with Windows.
- The switch: ask, save the choice, start again. On a Mac that is `execv` of the program itself, simpler than on Windows
  (The Longest Journey's `switch_language`). Saves are shared by both languages.
- Menu entry "Language", only when both folders are there.

### 8. `build-mac.sh` and the app

From Jagged Alliance 2's, with these changes:

- Names: `Game.exe`, `robin-recomp`, `setup_robin_hood_*.exe`; the known sha256 is in `tools/rebase.py`.
- Two installers. The Polish one has `(polish)` in its name. Unpack to `extract/en` and `extract/pl`, not `robin-recomp/game`, which is a link.
- It stops when it finds `*.original.exe`. Here use that file instead, as `rebase.py` does.
- The second language as `Add-Language` does it, but into the app, never into the user's own folder; `--one-language` leaves it out.
- `macport.py app` makes the app. Its data goes to `~/Library/Application Support/Robin Hood...`: saves, `robin.window`, the registry, the log.
  The game's folder inside the app is not written to. Copy saves the user has into it the first time.
- The app holds the whole game: **it is not to be passed on**, and never committed.

`build-mac/` is ignored by Git already, `mac/` is not: right so. Then the README ("Build and play" and "Add a language" for the Mac, the
status table), `.recomp.json`, `docs/plan.md` and `CLAUDE.md` ("There is no `build-mac.sh` yet"), in one commit.

## Tests

`macport.py smoke .` runs hidden, with pictures and `sound.wav`. Never on the user's own saves: use `--data` with a folder of its own.

Timing from Windows at 1280x720, to start `macport.json` with: Esc four times leaves the logos and the movie; the menu's *Play* is at 875,331,
*Load* at 875,372, *Options* at 875,455, the films at 875,490; after *Play* some 10 s to the first mission, and Esc closes each letter. The menu is in the middle of the
picture, so other sizes move it. Without a player the first start asks for a name.

| Check | As on Windows |
|---|---|
| All imports bound | 0 unanswered |
| Menu, first mission's letters, English and Polish | the same pictures, Polish letters right |
| The mission | 25 pictures a second, 16 to 19% of one core on the PC |
| Map | scrolls at all four edges, by mouse and keys; the strip of leaves reaches the corner |
| Save, start again, load; a save from Windows; a save made in the other language | loads |
| The log | no `ICALL: unresolved`, no `FATAL`; `[game]` only `Unimplemented chunk skipped` |
| Speech, music, effects, movies with sound | by script that there is sound; that it is right only by ear |
| 1280x720, 1152x648, 1408x792, 1024x768 | menu and first mission |

By hand, by the user: the mouse in the window, in a mission and in full screen; sword fights, which are drawn with the mouse (not checked on
Windows either); F10, Cmd+comma and the top bar; the language switch there and back; sound.

If numbers differ from Windows in play (paths, distances, hits): compare the x87 rounding. Dungeon Siege needed `0aefe4d`
in `recomp_types.h` and `lift32.py`. It changes the C for Windows too, so take it only with a reason and test both.

## Order of the commits, and what the user decides

1. Toolkit: DirectDraw 7, DirectInput 7, exceptions, the small functions. 2. `fmod.c`. 3. `mac/port.c`. 4. The menu hook, wide picture,
language. 5. `build-mac.sh` and the documents. After each, build Windows once more if a shared file changed (`recomp_types.h`, `lift32.py`,
`CMakeLists.txt`): `pcrecomp/runtime/win32hle` alone does not touch it.

The user decides: pushing, the status in `.recomp.json`, and whether the mouse is to be free on the Mac as well (assumed here: yes).
