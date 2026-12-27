# Robin Hood: The Legend of Sherwood — static recompilation

A project to **statically recompile to C** Robin Hood: The Legend of Sherwood
(Spellbound Studios, 2002; v1.1, the one GOG sells), so it runs as native code on
Windows 11 and on Macs.

**Early: it starts and the first mission runs on Windows, with sound
and movies.** Nobody has played further than that. There is no Mac version yet.

> **No game files are included, and none are downloaded for you.** You need your own copy.
> The recompiled C is generated on your machine from your copy and stays there: it is
> gitignored, like the game itself.

## Status

| | Status |
|---|---|
| Game exe identified | `Game.exe`, GOG 80557 (game id 1207659008), v1.1, linked 2003-01-15, MSVC 6 with a static CRT, DirectDraw. The same file in the English and the Polish release |
| Recompiled to C | 33,367 functions, **0 lift errors**, 95.9% of the code range |
| Windows: works, played by hand | sound, movies, menus, the first mission with map scrolling, the wide picture (1280x720), the mouse free to leave the window, switching from English to Polish with F10 |
| Windows: works, checked by script | intro, menus, the first mission (briefing, walking, scrolling) at the 25 pictures a second the game asks for, saving and loading, leaving. English and Polish, also both in one game, with a save from the other language |
| Windows: wide pictures, checked by script | 1152x648, 1280x720 and 1408x792: the first mission; at 1408x792 also the smallest map and a save from 1024x768 |
| Windows: installer, checked by script | from the installer in `cd\` to an installed game in 5 minutes; both editions; undoing it leaves the game's files as they were |
| Windows: not checked | full screen and scaling, fights, every mission after the first |
| Mac | not yet |

## Which version of the game

The **GOG release**, `setup_robin_hood_-_the_legend_of_sherwood_1.1_gog_v3_(80557).exe` or
its Polish edition, with the `-1.bin` file beside it. `Game.exe` is 2,899,968 bytes, sha256
`b0963242470d96cdd8021e2cb81ccbc5e26b4fb2cb122febdec50ad30774f08e`.

## Build and play

You need Windows 10 or 11 and your own GOG copy of the game. One script does the rest.

1. **Get this project**: *Code*, *Download ZIP* on GitHub, and unpack it; or `git clone`.
2. **Give it the game.** If the game is installed from GOG, there is nothing to do. If not, make a folder
   named `cd` in this folder and put your GOG installer there, the `.exe` and its `-1.bin` file.
   For a second language, see [Add a language](#add-a-language).
3. **Build.** Open a terminal in this folder and run:

   ```powershell
   .\build.cmd -InstallMissing
   ```

   This also installs the tools that are missing (Python, the Visual Studio Build Tools, innoextract), several GB
   the first time. If you have them, or want to install them yourself, double-click `build.cmd`:
   it says what is missing. If it still misses a tool it has just installed, open a new terminal and run it again.
   The build takes about 5 minutes. For a game in `Program Files`, open the terminal as administrator.
4. **Play.** Start the game as always, from GOG Galaxy or its shortcut. Without a GOG install, it is
   `extract\en\Game.exe` (`extract\pl\Game.exe` if you have only the Polish installer).
5. **In the game**: **F10** opens the settings (language, picture size, scaling), **F11** is full screen.

To put the original game back: `.\build.cmd -Restore`.

## Add a language

The game can have English and Polish at once, if you have both GOG installers (the Polish one has
`(polish)` in its name).

1. Put the installer of the language you are missing in `cd\`, the `.exe` and its `-1.bin` file.
2. Run `.\build.cmd` again. If the game is built already, this takes a minute or two. It prints
   `language added: Polish` (or `English`). It needs innoextract; without it, it says so and leaves the language out.
3. In the game: **F10**, *Language*, choose one, answer *Yes*. The game starts again in that language.

Save first: a switch loses what is not saved. Both languages use the same saves, and the game
remembers the choice. The second language takes some 250 MB; `-OneLanguage` leaves it out, and `-Restore` removes it.
The other GOG languages are not tried.

## What the build does

It goes through these steps:

1. **Checks the requirements** and says how to get anything missing: 4 GB free, Python 3.10+
   with `pefile` and `capstone`, Visual Studio 2022 or its Build Tools with *Desktop development
   with C++*, and [innoextract](https://constexpr.org/innoextract/) if there is an installer to unpack.
   `-InstallMissing` installs these with winget and pip.
2. **Finds the game**: `-GameDir` if given, else the GOG install, else the installer in `cd\`,
   unpacked into `extract\en` or `extract\pl` (the installer itself is never run). With both
   editions there, `-Language pl` takes the Polish one.
3. **Recompiles** `Game.exe` to C and builds it: about 5 minutes the first time. What has not changed since
   is skipped the next time.
4. **Checks** that the new program maps the game and finds every Windows function it needs.
5. **Installs** it as `Game.exe` in the game's folder. The original stays beside it as
   `Game.original.exe`, and GOG's `ddraw.dll` as `ddraw.gog.dll`. Start the game as before.

| | |
|---|---|
| `.\build.cmd -CheckOnly` | the requirements, nothing else |
| `.\build.cmd -NoInstall` | build, leave the game's folder alone |
| `.\build.cmd -OneLanguage` | do not add the other edition's language (some 250 MB) |
| `.\build.cmd -Restore` | the original game back; saves stay, the recompiled game's own settings go |
| `.\build.cmd -Force` | redo every step |

If the game is in another folder: `.\build.cmd -GameDir "D:\Games\Robin Hood"`. In PowerShell, `.\build.ps1` takes the same options.

## Settings

**Picture size**: the game starts in widescreen, 1280x720, which shows more of the map to the sides. To
change it: F10, *Picture size*, then start the game again. The same setting is `picture=1280x720` under
`[display]` in `robin_recomp.ini`, beside the game.

| | |
|---|---|
| `1280x720` | wide, the default; zooming out only in Lincoln, Leicester and York |
| `1152x648` | wide, experimental; zooming out in Nottingham too |
| `1408x792` | wide, experimental; the widest that fits every map, zooming out as at 1280x720 |
| `640x480`, `800x600`, `1024x768` | normal, as in 2002 |
| `game` | normal, the size chosen in the game's own Options |

Wider is not offered: the smallest maps are 1408 pixels wide. The picture is scaled up to the window or the screen.

## What is where

```
build.ps1, build.cmd   the one-step build: requirements, recompile, install, restore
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
- [Greenwood](https://github.com/sergio-asenjo/Greenwood), a decompilation of the same exe, read to
  understand the game; none of its code is used here.
- Licence of this project's own code: MIT, see `LICENSE`.
