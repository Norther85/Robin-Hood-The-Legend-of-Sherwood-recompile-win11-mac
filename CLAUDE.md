# Robin Hood: The Legend of Sherwood: static recompilation

Goal: run Robin Hood: The Legend of Sherwood (v1.1, the GOG release) as native code
recompiled from the user's own copy, on Windows 11 and macOS.

**Read `docs/plan.md` first**: findings, current state and next step live there.

## This game

- `robin-recomp/` is the project. `tools/` and `run_lift.py` make the C. `game`, `work`,
  `src/recomp/gen` and `build` are generated. The host is
  `src/runtime/host.c`.
- The exe is `Game.exe`, linked 2003-01-15: its sha256 is in `tools/rebase.py`. It is
  loaded at 0x00400000 and has no relocations. `Robin Hood.exe` is only a launcher.
- Two installers, English and Polish, with the same `Game.exe`: `extract/en`, `extract/pl`.
  The texts, voices and movies are in a folder named by language (`2047` English, `1045`
  Polish). `robin-recomp/game` is a junction to `extract/en`.
- Picture: DirectDraw, DirectInput for input. Sound: `Fmod.dll` 3.6. Movies: Bink, named
  `.vid`. The GOG folder's `ddraw.dll` is a wrapper of theirs (with `dxcfg.exe`).
- Registry: `Software\Spellbound Software\Robin Hood 1.0`. The host must serve it from a
  file beside the program, never the real registry.
- Saves are in `Data\Savegame` in the game's folder. Tests must not write to the user's
  own: give them a copy of the game.

## Pipeline

`.\build.ps1` in the root does it all and installs the result into the game's folder; test it on
a copy (`-GameDir COPY`), or with `-NoInstall`. There is no `build-mac.sh` yet. Step by step, from
`robin-recomp\`:

```powershell
py -3 tools\rebase.py; py -3 tools\catalog.py; py -3 run_lift.py
```

Then `.\build.cmd` (the one in `robin-recomp\`).

Hidden, silent test on a copy of the game: `build\robin.exe --run --headless --game COPY
--control FILE --watchdog SECONDS`. Afterwards look in the log for `=== fault`, `ICALL: unresolved`
and `[game]` (the game's own error messages). One test at a time.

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
