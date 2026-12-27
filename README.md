# Robin Hood: The Legend of Sherwood — static recompilation

A project to **statically recompile to C** Robin Hood: The Legend of Sherwood
(Spellbound Studios, 2002; v1.1, the one GOG sells), so it runs as native code on
Windows 11 and on Macs.

**Early: it starts and the first mission runs on Windows, with sound
and movies.** Nobody has played further than that. There is no installer and no Mac
version yet.

> **No game files are included, and none are downloaded for you.** You need your own copy.
> The recompiled C is generated on your machine from your copy and stays there: it is
> gitignored, like the game itself.

## Status

| | Status |
|---|---|
| Game exe identified | `Game.exe`, GOG 80557 (game id 1207659008), v1.1, linked 2003-01-15, MSVC 6 with a static CRT, DirectDraw. The same file in the English and the Polish release |
| Recompiled to C | 33,367 functions, **0 lift errors**, 95.9% of the code range |
| Windows: works, played by hand | sound, movies, menus, the first mission with map scrolling |
| Windows: works, checked by script | intro, menus, the first mission (briefing, walking, scrolling) at the 25 pictures a second the game asks for, saving and loading, leaving. English and Polish |
| Windows: not checked | full screen and scaling, fights, every mission after the first |
| Mac | not yet |

## Which version of the game

The **GOG release**, `setup_robin_hood_-_the_legend_of_sherwood_1.1_gog_v3_(80557).exe` or
its Polish edition, with the `-1.bin` file beside it. `Game.exe` is 2,899,968 bytes, sha256
`b0963242470d96cdd8021e2cb81ccbc5e26b4fb2cb122febdec50ad30774f08e`.

## Build it

On Windows, with Python 3, Visual Studio 2022 (C++ x86 tools), CMake, the packages in `pcrecomp/requirements.txt`, and
[innoextract](https://constexpr.org/innoextract/). Put the installer in `cd\`, then in
PowerShell:

```powershell
innoextract -s -g -d extract\en "cd\setup_robin_hood_-_the_legend_of_sherwood_1.1_gog_v3_(80557).exe"
New-Item -ItemType Junction -Path robin-recomp\game -Target (Resolve-Path extract\en).Path
cd robin-recomp
py -3 tools\rebase.py; py -3 tools\catalog.py; py -3 run_lift.py
.\build.cmd
build\robin.exe --run --game game
```

## What is where

```
robin-recomp/tools/    rebase.py, catalog.py, resources.py: the exe, its functions, its icon
robin-recomp/src/runtime/   the host: window, input, registry, clock
robin-recomp/run_lift.py   the functions to C, in src/recomp/gen (gitignored)
pcrecomp/              the shared toolkit
docs/plan.md           findings, state and next steps
cd/, extract/          your installer, and the game unpacked (gitignored)
```

## Credits

- The game: **Spellbound Studios**. This project is not affiliated with them or with the
  rights holders.
- Recompilation toolkit: **sp00nz** ([pcrecomp](https://github.com/sp00nznet/pcrecomp)),
  MIT. See `pcrecomp/NOTICE` and `pcrecomp/LICENSES/`.
- Licence of this project's own code: MIT, see `LICENSE`.
