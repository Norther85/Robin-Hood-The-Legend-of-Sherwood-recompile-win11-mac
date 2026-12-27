# Robin Hood: The Legend of Sherwood: static recompilation

Goal: run Robin Hood: The Legend of Sherwood (v1.1, the GOG release) as native code
recompiled from the user's own copy, on Windows 11 and macOS.

**Read `docs/plan.md` first**: findings, current state and next step live there.

## This game

- `robin-recomp/` is the project. `tools/` and `run_lift.py` make the C. `game`, `work`,
  `src/recomp/gen`, `build` and `build-mac` are generated. The host is
  `src/runtime/host.c` on Windows, `mac/port.c` on a Mac.
- The exe is `Game.exe`, linked 2003-01-15: its sha256 is in `tools/rebase.py`. It is
  loaded at 0x00400000 and has no relocations. `Robin Hood.exe` is only a launcher.
- Two installers, English and Polish, with the same `Game.exe`: `extract/en`, `extract/pl`.
  The texts, voices and movies are in a folder named by language (`2047` English, `1045`
  Polish). `robin-recomp/game` is a junction to `extract/en`.
- Picture: DirectDraw, DirectInput for input. Sound: `Fmod.dll` 3.6. Movies: Bink, named
  `.vid`. The GOG folder's `ddraw.dll` is a wrapper of theirs (with `dxcfg.exe`).
- Registry: `Software\Spellbound Software\Robin Hood 1.0`. The host must serve it from a
  file beside the program, never the real registry.
- Saves are in `Data\Savegame` in the game's folder; on a Mac that is
  `DATA/Savegame` in `~/Library/Application Support/Robin Hood - The Legend of Sherwood`. Tests must
  not write to the user's own: give them a copy of the game, on a Mac `--data DIR`.

## Pipeline

`.\build.ps1` in the root does it all and installs the result into the game's folder; test it on
a copy (`-GameDir COPY`), or with `-NoInstall`. On a Mac `./build-mac.sh` does it all and makes an app
(`--smoke`: with a test run); read `docs/mac-port.md` before any Mac work. Step by step, from
`robin-recomp\`:

```powershell
py -3 tools\rebase.py; py -3 tools\catalog.py; py -3 run_lift.py
```

Then `.\build.cmd` (the one in `robin-recomp\`).

Hidden, silent test on a copy of the game: `build\robin.exe --run --headless --game COPY
--control FILE --watchdog SECONDS`. Afterwards look in the log for `=== fault`, `ICALL: unresolved`
and `[game]` (the game's own error messages). One test at a time.

On a Mac: `build-mac/robin --game GAME --data DIR --headless --control FILE`, with
`SDL_AUDIODRIVER=dummy SDL_AUDIO_DRIVER=dummy` or it is heard, and `--quit SECONDS`, or it runs on when the script that
drives it is cut off. Several may run at once, each with its own DIR. A new DIR has
no player: the game asks for a name first, and Esc there takes "Robin".

# Rules for every recompilation project

This part is not about this game. Copy it to the next project as it is.

## Game files

- Never commit or publish game files or anything generated from them: exe, dll,
  data, videos, installers, rebased images, catalogs, lifted C, saves. No links
  to where to get them either.
- Keep the installer in `cd\` untouched. Unpack it with innoextract into
  `extract\`; do not run it.
- Before a push, read `git ls-files` and check that nothing above is in it.

## Working

- Commit, push, open issues or reply to people only when the user asks.
- Say when a test window will open and for how long.
- Measure before guessing: logs, `--profile`, screenshots, a tracing build.
- Mark something as working only with evidence, and say who checked it: a
  script, or the user playing by hand.
- Write findings in `docs/plan.md` as you go, with addresses, including what
  failed and why.
- Explain in code comments why a host shim or patch exists.
- `pcrecomp/` is a copy of the shared toolkit. Start a new project from the
  newest copy (compare them, do not assume). List every local fix in
  `docs/plan.md`, so it can go to the other projects and upstream
  (https://github.com/sp00nznet/pcrecomp).

## Steps for a new game

1. Check what already exists: source ports, ScummVM, other recompilations.
2. Unpack, hash and analyse the exe and its DLLs: 32-bit PE, packed or not,
   linker, bases, relocations, imports, copy protection.
3. Rebase, catalog, lift. Aim for 0 lift errors, then compare the function
   catalog with Ghidra's (REA): lift errors do not show functions never found.
4. Host: bind every import, dry run, then first boot.
5. Menu, gameplay, sound, video, saves; then windowed mode and scaling.
6. `build.ps1` with check, build, install and restore.
7. Mac port.

## Already made: look here before writing something new

All at https://github.com/Norther85. Take a feature from the project named, from GitHub: a folder on
the disk can be older. When a project gets a new one, add a line here and copy this section to the
other projects. Collected 2026-12-27.

| Short | Repository | What it is |
|---|---|---|
| RH | `Robin-Hood-The-Legend-of-Sherwood-recompile-win11-mac` | DirectDraw 7, DirectInput 7, FMOD, Bink |
| JA2 | `Jagged-Alliance-2-recompile-win11-mac` | DirectDraw, Miles, Smacker; Windows and Mac |
| CMD | `Commandos-Ammo-Pack-recompilation-win11-mac` | two games, Cinepak, TCP; Windows and Mac |
| TLJ | `The-Longest-Journey-recompile-win11-mac` | six modules, MFC, Direct3D, Bink; Windows and Mac |
| DS | `Dungeon-Siege-recompile-win11-mac` | Direct3D 7, Miles 6, DirectPlay 8; Windows and Mac |
| DESP | `Desperados-WDoA-recompile-win11-mac` | SDL2, OpenGL, Visual C++ 2013; Windows and Mac |
| D2K | `Dune2000-recompile` | DirectDraw flip chain, VQA movies; Windows |
| XF | `X-Files-1998-recompile` | QuickTime, seven CDs; Windows |
| DWN | `discworld-noir-recompilation` | Borland, processes on small stacks; Windows |
| SHOGO | `shogo-mad-recompile` | LithTech; Windows, server on Linux |

`n32/`, `hle/`, `present/`, `recomp32/` are folders in `pcrecomp/runtime/`: `n32` is `native32` (Windows), `hle` is
`win32hle` (Mac, Linux).

**Movies**

| Feature | Where |
|---|---|
| Bink on a Mac (ffmpeg) | JA2 `hle/bink.c`; older Bink 0.8 and half-height movies: TLJ `hle/bink.c` |
| Smacker on a Mac (ffmpeg) | JA2 `hle/smack.c`; another one: TLJ `tlj-recomp/src/posix/smack.c` |
| Cinepak `.avi` through ActiveMovie, Mac | CMD `hle/amstream.c` |
| QuickTime 3 lifted with the game (Cinepak, IMA, QDesign), Windows | XF `xfiles-recomp/run_lift.py`, `xfiles-recomp/src/runtime/host.c` |
| VQA in the right colours (555) | D2K `dune2000-recomp/src/runtime/host.c` |
| Movies that take a whole core or ignore Esc (`BinkWait`) | RH `robin-recomp/src/runtime/host.c`, `shim_BinkWait` |
| Bink on a Mac without a busy core, Esc works (`BinkWait` rests) | RH `hle/bink.c` |
| **Indeo: not made by us, no game needed it.** On a Mac ffmpeg can decode it, not tried | the DLL names are in JA2 `pcrecomp/tools/macport/census.py` |

**Sound**

| Feature | Where |
|---|---|
| Miles on a Mac | JA2 `hle/mss.c`; Miles 6 with 3D sound: DS `hle/mss6.c` |
| DirectSound on a Mac | JA2 `hle/dsound.c` |
| CD audio from a disc image | CMD `pcrecomp/runtime/cdda/cdda.c`, `hle/cdrom.c` |
| FMOD 3 on a Mac (samples, streams, Ogg and WAV, pan, level meter) | RH `hle/fmod.c` |
| `waveOut` in place of DirectSound that crackles; a volume setting | XF `xfiles-recomp/src/runtime/host.c` |
| A program that Windows keeps silent is repaired | RH `n32/native32.c`, `session_mute` (first made for SHOGO) |
| Measuring what really plays | SHOGO `shogo-recomp/tools/audio_meter.c`, `shogo-recomp/tools/audio_where.c` |

**Picture and window**

| Feature | Where |
|---|---|
| Presenter: F9 vivid, F10 menu, F11 full screen, F12 scaling, FSR | RH `present/present_d3d.c`, `present/present_win.c` (JA2's plus our menu and pointer) |
| The same on a Mac: FSR in Metal, top bar, Cmd+comma | RH `hle/screen_fsr.m`, `hle/menubar.m`, `hle/apphost.c` (JA2's and CMD's, the newest) |
| A game's own lines in that menu on a Mac, kept for the next start | RH `hle/apphost.h` (`.menu`, `apphost_set`), used in `robin-recomp/mac/port.c` |
| Wide picture in a game that only knows 4:3 | RH `robin-recomp/src/runtime/host.c`, `sub_0055DBB0`, `draw_button`; Mac: `robin-recomp/mac/port.c` |
| Wide picture by making the game's files and code wider; a server that tells its players the size | CMD `commandos-recomp/src/runtime/wide.c`; Mac: `mac.c` there, `commandos-recomp/server/mac/port.c` |
| Full-screen DirectDraw in a window, flip chain | RH `n32/native32.c`; flips held to 60 a second: D2K `n32/native32.c` |
| DirectDraw 7 on a Mac | RH `hle/ddraw.c` (from DS, without Direct3D) |
| Direct3D 7 on a Mac | DS `hle/ddraw.c`, `hle/d3d7.c`, `hle/d3d_metal.m` |
| Direct3D of DirectX 5 on a Mac | TLJ `hle/d3d.c` |
| OpenGL and SDL2 games: Windows / Mac | DESP `desperados-recomp/src/runtime/glpresent.c` / `desperados-recomp/mac/glpresent.c`, `hle/opengl.c`, `hle/sdl2.c` |
| Scaling on top of GOG's `ddraw.dll` | DS `ds-recomp/src/runtime/d3dhook.c` |
| Black picture once installed (a compatibility flag) | RH `n32/native32.c`, `dd_shimmed` |

**Mouse, keyboard, language, CD, registry**

| Feature | Where |
|---|---|
| Mouse free to leave the window though the game takes it | RH `n32/dinput32.c`, `native32_input_shared`; Mac: `hle/dinput.c`, `hle_dinput_follow_hook`, and `poll` in `robin-recomp/mac/port.c` |
| Input for hidden tests without touching the real mouse | RH `n32/dinput32.c`; a test's commands: `robin-recomp/src/runtime/host.c`, `--control`; Mac: `hle/apphost.c`, with the button held (`drag`) and the pointer outside the window too (`point`, `tap`) |
| The game stops while another program is in front, Mac | RH `robin-recomp/mac/port.c`, `in_front` |
| Language switch in the menu, one exe for both | RH `robin-recomp/src/runtime/host.c`, `language_start`; added by `build.ps1`, `Add-Language`; Mac: `robin-recomp/mac/port.c`, added by `build-mac.sh` |
| One file read in place of another, Mac | RH `hle/hle_path.c`, `hle_path_hook` |
| Polish letters typed with Option on a Mac | RH `hle/user32.c`, `vk_polish` |
| Language switch with a program for each | TLJ `tlj-recomp/src/runtime/host.c`; Mac: `tlj-recomp/src/posix/host.c`, `tlj-recomp/src/posix/macmenu.m` |
| A folder as the CD | D2K `dune2000-recomp/src/runtime/host.c`; seven at once: XF `xfiles-recomp/src/runtime/host.c`; Mac: CMD `hle/cdrom.c` |
| Copy protection files of the user's own CD made again | CMD `commandos-recomp/tools/make_afp.py` |
| Registry in a file, no administrator | every Windows host, `registry_setup` in RH |

**Network**

| Feature | Where |
|---|---|
| TCP games, Windows with Mac; the game's own server on a Mac | CMD `hle/wsock32.c`, `commandos-recomp/server/mac/port.c` |
| DirectPlay 8, a Mac with the original Windows game | DS `hle/dpnet/dplay8.cpp`, `docs/directplay.md` |
| Dedicated server on Linux and in Docker | SHOGO `shogo-recomp/linux/shogosrv_linux.c`, `shogo-recomp/linux/Dockerfile` |

**Running old code**

| Feature | Where |
|---|---|
| C++ exceptions: Windows / Mac | RH `n32/eh32.c` / RH `hle/eh_hle.c` (DS's), TLJ `tlj-recomp/src/posix/eh.c` |
| C runtimes on a Mac: MSVCRT and MSVCP60 / Visual C++ 2013 | TLJ `tlj-recomp/src/posix/crt.c`, `tlj-recomp/src/posix/cxxrt.c` / DESP `hle/msvcrt.c`, `hle/msvcp.c` |
| MFC42 lifted, for a Mac | TLJ `tlj-recomp/src/posix/winmore.c`, `tlj-recomp/tools/rebase.py` |
| x87 rounding as the game sets it (needed for equal results over a network) | DS `recomp32/recomp_types.h`, `fp_set_cw` |
| SSE4.1 and SSSE3 in the lifter | DESP `pcrecomp/tools/lift/lift32_sse.py` |
| Cooperative processes with their own stacks | DWN `discworld-recomp/src/runtime/sched.c` |
| Borland `switch` tables | DWN `discworld-recomp/run_lift.py`, `register_jump_tables` |
| Files read in only when touched (faults) | DS `ds-recomp/src/runtime/host.c`; Mac: `ds-recomp/src/mac/vm_mac.c` |
| Old threads that race on many cores kept on one | SHOGO `shogo-recomp/src/runtime/host.c` |
| Busy waiting: a core at 100%, or a wrong speed | RH `shim_GetTickCount` in `robin-recomp/src/runtime/host.c`; Mac: CMD `hle/kernel32.c`, `HLE_PACETRACE` |

**Building and checking**

| Feature | Where |
|---|---|
| One-step build, install and restore on Windows | RH `build.ps1` (JA2's, improved) |
| One-step build and app on a Mac | RH `build-mac.sh` (JA2's, with two languages in one app); another way: TLJ `build.command`, `tlj-recomp/tools/mac_app.py` |
| Files left out of the app, or put into it from elsewhere | RH `pcrecomp/tools/macport/macport.py`, `app --skip`, `--add` |
| A Mac port from one small file; census of what is missing; smoke test | JA2 `pcrecomp/tools/macport/macport.py`, `ja2-recomp/mac/port.c` |
| Function list compared with Ghidra's | TLJ `tlj-recomp/tools/score_ghidra.py` |
| Finding one wrongly lifted function | DESP `desperados-recomp/tools/bisect_lift.py` |

The toolkit copies differ. The newest whole one is RH's, for Windows and for the Mac (`win32hle`: JA2's, with CMD's and DS's
parts). DS and TLJ split off earlier and hold parts nobody else has: merge those by hand, never copy the folder over.
Each project's `docs/plan.md` lists its toolkit fixes.

## Public repository

People read these repositories and https://recomp.fyi lists them, so what they
say has to be true today.

- `README.md` says what works, what does not, which release is needed, how to
  build, and that no game files are included. Credit pcrecomp.
- `.recomp.json` in the root describes the project
  (spec: https://recomp.fyi/spec). Update it in the same commit that changes the
  status, and keep it in step with the README.
- `status`: `exploring` (feasibility), `in-progress` (actively worked on),
  `playable` (start to finish, rough edges), `released` (public build),
  `complete`, `paused`. The user decides it; propose a change, do not make it
  alone. Reaching the menu or one mission is not `playable`.
- Leave out any field that is not known. Never invent one.
