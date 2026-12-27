#!/bin/bash
# build-mac.sh: Robin Hood: The Legend of Sherwood as a Mac app, built on this Mac
# from your own copy of the game. It checks what the Mac needs and says how to get
# anything missing, then recompiles the game's exe to C, builds that and makes the app.
#
#   ./build-mac.sh        the game it finds: unpacked before in extract/, or GOG's
#                         offline installer (the Windows one: setup_robin_hood_*.exe
#                         and the .bin file beside it) in cd/
#   ./build-mac.sh GAME   your game: GOG's installer, or a folder with Game.exe
#
# With both editions there, English and Polish, the app has both languages: choose in
# its settings (Cmd+comma).
#
#   --language en|pl   the edition to start from, when both are there (English)
#   --one-language     only that one in the app
#   --check            check the Mac and the game; build nothing
#   --install          install what is missing with Homebrew, without asking
#   --relift           recompile the exe to C even if the C is up to date
#   --quick            compile without optimising: quicker to build, slower to run
#   --smoke            then a short test run, with no window
#   -h, --help         this help
#
# Your game, the C made from it and the app stay on this Mac (git ignores them
# all). The app is for you, not for sharing.

set -u
set -o pipefail

ROOT=$(cd "$(dirname "$0")" && pwd) || exit 1
PROJ=$ROOT/robin-recomp
REL=robin-recomp
VENV=$ROOT/pcrecomp/.venv
VPY=$VENV/bin/python
MACPORT=$ROOT/pcrecomp/tools/macport/macport.py
NAME='Robin Hood - The Legend of Sherwood'
KNOWN_SHA=b0963242470d96cdd8021e2cb81ccbc5e26b4fb2cb122febdec50ad30774f08e   # v1.1, GOG 80557, English and Polish
APP="$PROJ/build-mac/$NAME.app"
DATA="$HOME/Library/Application Support/$NAME"

if [ -t 1 ]; then
  B=$'\033[1m' GRN=$'\033[32m' YEL=$'\033[33m' RED=$'\033[31m' N=$'\033[0m'
else
  B='' GRN='' YEL='' RED='' N=''
fi
step() { printf '\n%s%s%s\n' "$B" "$1" "$N"; }
ok()   { printf '  %sok%s    %s\n' "$GRN" "$N" "$1"; }
no()   { printf '  %sNO%s    %s\n' "$RED" "$N" "$1"; }
note() { printf '  %snote%s  %s\n' "$YEL" "$N" "$1"; }
# What you have to do, line by line; then the script stops.
todo() {
  printf '\n%sTo do:%s\n' "$B" "$N"
  for line in "$@"; do printf '  %s\n' "$line"; done
  printf '\nThen run %s again.\n' "$0"
  exit 1
}
fail() { printf '\n%s%s%s\n' "$RED" "$*" "$N" >&2; exit 1; }
ask() {
  [ -t 0 ] || return 1
  printf '%s [y/N] ' "$1"
  read -r answer || return 1
  case $answer in [yY]*) return 0 ;; esac
  return 1
}
have() { command -v "$1" >/dev/null 2>&1; }
lower() { printf '%s' "$1" | tr '[:upper:]' '[:lower:]'; }
# The file in folder $1 named $2, in any case.
find_in() {
  local f
  for f in "$1"/*; do
    if [ -e "$f" ] && [ "$(lower "$(basename "$f")")" = "$2" ]; then printf '%s\n' "$f"; return 0; fi
  done
  return 1
}
py_ok() { "$1" -c 'import sys; sys.exit(sys.version_info < (3, 10))' 2>/dev/null; }
py_version() { "$1" -c 'import platform; print(platform.python_version())'; }
venv_ok() {
  [ -x "$VPY" ] && "$VPY" -c 'import sys, pefile, capstone
sys.exit(sys.version_info < (3, 10) or capstone.cs_version()[0] != 5)' 2>/dev/null
}

# The two editions, en and pl: the folder the game keeps the language in, and its name.
lang_dir()  { if [ "$1" = pl ]; then echo 1045; else echo 2047; fi; }
lang_name() { if [ "$1" = pl ]; then echo Polish; else echo English; fi; }
installer_lang() { case $(lower "$(basename "$1")") in *'(polish)'*) echo pl ;; *) echo en ;; esac; }
# The game's own exe in folder $1: where build.ps1 has put the recompiled one, the original beside it.
game_exe() { find_in "$1" game.original.exe || find_in "$1" game.exe; }
is_game() { [ -d "$1" ] && find_in "$1" data >/dev/null && game_exe "$1" >/dev/null; }
# The installer of edition $1 in cd/.
find_installer() {
  local f
  for f in "$ROOT/cd/"setup_robin_hood_*.exe; do
    if [ -e "$f" ] && [ "$(installer_lang "$f")" = "$1" ]; then printf '%s\n' "$f"; return 0; fi
  done
  return 1
}
# The files both editions have, and have differently, besides Interface/Fonts: the same
# list as in build.ps1 (docs/plan.md has the reasons).
EDITION_FILES='Interface/Default.res Levels/H09_Not_VL.rhm Levels/H09_Not_VL.scb Levels/S05_Yrk_EC.scb Levels/Str02_Der_MP.scb'

ARGS=("$@")
CHECK=0 INSTALL=0 RELIFT=0 SMOKE=0 QUICK=0 ONE=0 EDITION='' GIVEN=''
while [ $# -gt 0 ]; do
  case $1 in
    --check) CHECK=1 ;;
    --install) INSTALL=1 ;;
    --relift) RELIFT=1 ;;
    --quick) QUICK=1 ;;
    --smoke) SMOKE=1 ;;
    --one-language) ONE=1 ;;
    --language)
      case ${2:-} in en|pl) EDITION=$2; shift ;; *) fail "--language en or --language pl" ;; esac ;;
    -h|--help) sed -n '2,/^$/{s/^# \{0,1\}//;p;}' "$0"; exit 0 ;;
    -*) fail "$1: no such option (--help lists them)" ;;
    *) [ -z "$GIVEN" ] || fail "one game only (--help says what to give)"; GIVEN=$1 ;;
  esac
  shift
done

# What was given: GOG's installer, or the game's folder (or its exe).
KIND=''
ASKED=$GIVEN
if [ -n "$GIVEN" ]; then
  [ -e "$GIVEN" ] || fail "$GIVEN: no such file or folder"
  GIVEN=$(cd "$(dirname "$GIVEN")" && pwd)/$(basename "$GIVEN")
  if [ -d "$GIVEN" ]; then
    KIND=folder
  else
    case $(lower "$(basename "$GIVEN")") in
      game.exe|game.original.exe) GIVEN=$(dirname "$GIVEN") KIND=folder ;;
      setup_robin_hood*.exe) KIND=installer EDITION=$(installer_lang "$GIVEN") ;;
      *) fail "$GIVEN: give GOG's installer (setup_robin_hood_*.exe) or the folder with Game.exe" ;;
    esac
  fi
else                                             # unpacked before, or an installer in cd/
  for l in ${EDITION:-en pl}; do
    if is_game "$ROOT/extract/$l"; then GIVEN=$ROOT/extract/$l KIND=unpacked EDITION=$l; break; fi
  done
  if [ -z "$KIND" ]; then
    for l in ${EDITION:-en pl}; do
      if f=$(find_installer "$l"); then GIVEN=$f KIND=installer EDITION=$l; break; fi
    done
  fi
fi
step "Robin Hood: The Legend of Sherwood"

# ---------------------------------------------------------------- the Mac
step "This Mac"
[ "$(uname -s)" = Darwin ] || fail "This script is for macOS. On Windows, README.md has the steps."
if [ "$(sysctl -n sysctl.proc_translated 2>/dev/null)" = 1 ]; then
  no "this Terminal runs under Rosetta, as an Intel program"
  todo "Quit Terminal. In Finder, Applications, Utilities, choose Terminal, Get Info," \
       "and untick \"Open using Rosetta\"."
fi
if [ "$(uname -m)" = arm64 ]; then
  ok "macOS $(sw_vers -productVersion) on Apple silicon"
else
  note "macOS $(sw_vers -productVersion) on an Intel Mac: it should build, but it was tested only on Apple silicon"
fi
NEED=5
FREE=$(df -Pk "$ROOT" | awk 'NR == 2 {print int($4 / 1048576)}')
if [ "$FREE" -lt "$NEED" ]; then
  no "free space: $FREE GB, where about $NEED GB is needed (the game, the app, the C, the build)"
  todo "Make room on this disk, or move this folder to a disk with more"
fi
ok "free space: $FREE GB (about $NEED GB is needed)"
# Compiling takes gigabytes of memory, and macOS lends itself more from its own
# disk: with that nearly full, fewer files at a time, or it fills up.
SYSFREE=$(df -Pk "$HOME" | awk 'NR == 2 {print int($4 / 1048576)}')
if [ "$SYSFREE" -lt 4 ]; then
  export CMAKE_BUILD_PARALLEL_LEVEL=2
  note "this Mac's own disk has only $SYSFREE GB free: building two files at a time, which takes longer"
fi

if xcode-select -p >/dev/null 2>&1 && xcrun --find clang >/dev/null 2>&1; then
  ok "Xcode command line tools: $(xcrun clang --version 2>/dev/null | head -1)"
else
  no "Xcode command line tools: the C compiler"
  todo "xcode-select --install" "(a window asks to install them; it takes a few minutes)"
fi

BREW=$(command -v brew 2>/dev/null)
ON_PATH=$BREW
if [ -z "$BREW" ]; then
  for b in /opt/homebrew/bin/brew /usr/local/bin/brew; do
    if [ -x "$b" ]; then BREW=$b; break; fi
  done
fi
if [ -z "$BREW" ]; then
  no "Homebrew: it installs the tools and libraries the build uses"
  todo "Install Homebrew, as https://brew.sh shows:" \
       '  /bin/bash -c "$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)"' \
       'and run the "Next steps" commands it prints at its end.'
fi
BREW_PREFIX=$("$BREW" --prefix)
if [ "$(uname -m)" = arm64 ] && [ "$BREW_PREFIX" != /opt/homebrew ]; then
  no "Homebrew in $BREW_PREFIX: that is the Intel one, and this Mac needs the Apple silicon one"
  todo "Install Homebrew again (https://brew.sh) in a Terminal that is not under Rosetta: it goes to /opt/homebrew"
fi
PATH=$BREW_PREFIX/bin:$BREW_PREFIX/sbin:$PATH
ok "Homebrew, in $BREW_PREFIX"
[ -n "$ON_PATH" ] || note "brew is not on your PATH: run the \"Next steps\" Homebrew printed when it installed"

# The other edition, for the second language: unpacked, or its installer in cd/.
OTHER='' OTHER_FROM=''
if [ "$ONE" = 0 ] && [ -n "$KIND" ]; then
  l=$EDITION
  if [ -z "$l" ]; then if [ -d "$GIVEN/2047" ] && [ ! -d "$GIVEN/2047/Edition" ]; then l=en; else l=pl; fi; fi
  if [ "$l" = en ]; then OTHER=pl; else OTHER=en; fi
  if [ "$KIND" != installer ] && [ -d "$GIVEN/$(lang_dir "$OTHER")" ]; then OTHER_FROM=there
  elif is_game "$ROOT/extract/$OTHER"; then OTHER_FROM=$ROOT/extract/$OTHER
  elif f=$(find_installer "$OTHER"); then OTHER_FROM=$f
  else OTHER=''; fi
fi

# ---------------------------------------------------------------- tools and libraries
step "Tools and libraries"
MISSING=''
need_cmd() {   # the command, its Homebrew formula, what it is for
  if have "$1"; then ok "$1: $3"; else no "$1: $3"; MISSING="$MISSING $2"; fi
}
need_lib() {   # the pkg-config module, its Homebrew formula, what it is for
  if have pkg-config && pkg-config --exists "$1"; then
    ok "$1 $(pkg-config --modversion "$1"): $3"
  else
    no "$1: $3"; MISSING="$MISSING $2"
  fi
}
need_cmd cmake cmake "runs the build"
need_cmd ninja ninja "runs the build"
need_cmd pkg-config pkgconf "finds the libraries"
need_lib sdl2 sdl2 "the window, the sound, the mouse and the keys"
need_lib SDL2_ttf sdl2_ttf "text drawn with fonts"
need_lib libavformat ffmpeg "the movies, the music and the voices"
UNPACKS=0
if [ "$KIND" = installer ] && ! is_game "$ROOT/extract/$EDITION"; then UNPACKS=1; fi
case $OTHER_FROM in *.exe) UNPACKS=1 ;; esac
if [ "$UNPACKS" = 1 ]; then need_cmd innoextract innoextract "unpacks GOG's installers"; fi

PY=''
if venv_ok; then
  ok "Python $(py_version "$VPY"), with pefile and capstone (pcrecomp/.venv): runs the recompiler"
elif [ -x "$VPY" ] && py_ok "$VPY"; then
  ok "Python $(py_version "$VPY") (pcrecomp/.venv): pefile and capstone go into it when building"
else
  for p in python3.13 python3.12 python3.14 python3.11 python3.10 python3; do
    c=$(command -v "$p" 2>/dev/null) || continue
    if py_ok "$c"; then PY=$c; break; fi
  done
  if [ -n "$PY" ]; then
    ok "Python $(py_version "$PY"): runs the recompiler (pcrecomp/.venv is made from it when building)"
  else
    no "Python 3.10 or newer: runs the recompiler"; MISSING="$MISSING python"
  fi
fi

if [ -n "$MISSING" ]; then
  echo
  if [ "$INSTALL" = 1 ] || { [ "$CHECK" = 0 ] && ask "Install them now with Homebrew (brew install$MISSING)?"; }; then
    # shellcheck disable=SC2086  # MISSING is a list of formulas
    "$BREW" install $MISSING || fail "brew install failed: see above"
    exec /bin/bash "$0" ${ARGS[@]+"${ARGS[@]}"}
  fi
  todo "brew install$MISSING"
fi

# ---------------------------------------------------------------- the game
step "Your game"
mkdir -p "$PROJ/work" || fail "cannot write in $PROJ"
# GOG's installer $1 into extract/$2, renamed when complete: an unpacking cut short is
# not taken for the game.
unpack() {
  local out=$ROOT/extract/$2 part=$ROOT/extract/$2.part log=$ROOT/extract/innoextract-mac.log
  if [ -e "$out" ]; then
    no "extract/$2 is there, but it is not the game"
    todo "Move that folder away"
  fi
  if ! ls "${1%.exe}"-*.bin >/dev/null 2>&1; then
    no "no .bin file beside $(basename "$1"): the game itself is in it"
    todo "Put the .bin file GOG gives with that installer beside it"
  fi
  rm -rf "$part"
  mkdir -p "$part" || fail "cannot make $part"
  echo "  unpacking $(basename "$1")"
  if ! innoextract --gog --silent --output-dir "$part" "$1" > "$log" 2>&1; then
    tail -5 "$log"
    fail "innoextract could not unpack $(basename "$1") (its whole output: $log)"
  fi
  is_game "$part" || fail "the installer had no Game.exe and DATA: is it GOG's Robin Hood?"
  mv "$part" "$out" || fail "cannot rename $part"
  ok "unpacked into extract/$2"
}
GAMEDIR=''
if [ "$KIND" = installer ]; then
  ok "GOG's installer, $(lang_name "$EDITION"): $(basename "$GIVEN")"
  if is_game "$ROOT/extract/$EDITION"; then
    ok "unpacked before, into extract/$EDITION"
    GAMEDIR=$ROOT/extract/$EDITION
  elif [ "$CHECK" = 1 ]; then
    note "it is unpacked into extract/$EDITION when building, and Game.exe checked then"
  else
    unpack "$GIVEN" "$EDITION"
    GAMEDIR=$ROOT/extract/$EDITION
  fi
elif [ -n "$KIND" ]; then
  GAMEDIR=$GIVEN
  is_game "$GAMEDIR" || {
    no "no Game.exe and DATA folder in $GAMEDIR"
    todo "Give the folder the game is installed in: the one with Game.exe and the DATA folder"
  }
  ok "$GAMEDIR"
else
  no "no game given yet"
  todo "Put GOG's offline installer (the Windows one, setup_robin_hood_*.exe and the .bin file" \
       "beside it) in cd/, or give this script your copy of the game, one of:" \
       "  $0 \"\$HOME/Downloads/setup_robin_hood_....exe\"" \
       "  $0 /path/to/the/game" \
       "      the folder with Game.exe, from a PC the game is installed on"
fi

SHA=''
if [ -n "$GAMEDIR" ]; then
  EXE=$(game_exe "$GAMEDIR")
  SHA=$(shasum -a 256 "$EXE" | awk '{print $1}')
  if [ "$SHA" = "$KNOWN_SHA" ]; then
    ok "$(basename "$EXE"): GOG's release, version 1.1 (the tested one)"
  elif find_in "$GAMEDIR" game.recomp.json >/dev/null && ! find_in "$GAMEDIR" game.original.exe >/dev/null; then
    no "Game.exe in $GAMEDIR is the recompiled one, and the original is not beside it"
    todo "Give this script GOG's installer instead, or a folder with the original Game.exe"
  else
    note "$(basename "$EXE") is not a version this was tested with (sha256 ${SHA:0:16}...):"
    note "it is built anyway, but may crash where it differs. GOG's release is the tested one."
  fi
fi

# The second language.
if [ -z "$OTHER" ]; then
  [ "$ONE" = 1 ] || note "one language: with the other edition's installer in cd/ too, the app gets both"
elif [ "$OTHER_FROM" = there ]; then
  ok "both languages are in it"
  OTHER=''
else
  case $OTHER_FROM in
    *.exe)
      if [ "$CHECK" = 1 ]; then
        note "the second language, $(lang_name "$OTHER"): $(basename "$OTHER_FROM") is unpacked when building"
      else
        unpack "$OTHER_FROM" "$OTHER"
        OTHER_FROM=$ROOT/extract/$OTHER
      fi ;;
  esac
  if [ "$CHECK" = 0 ] && [ ! -d "$OTHER_FROM/$(lang_dir "$OTHER")" ]; then
    note "no folder $(lang_dir "$OTHER") in $OTHER_FROM: $(lang_name "$OTHER") is left out"
    OTHER=''
  elif [ "$CHECK" = 0 ]; then
    ok "the second language, $(lang_name "$OTHER"), from $OTHER_FROM"
  fi
fi

if [ "$CHECK" = 1 ]; then
  step "Ready"
  echo "  To build the app: $0${ASKED:+ \"$ASKED\"}"
  exit 0
fi

# ---------------------------------------------------------------- Python packages
if ! venv_ok; then
  step "Python packages, in pcrecomp/.venv"
  if [ -e "$VENV" ] && ! py_ok "$VPY"; then
    no "pcrecomp/.venv is there, but not with Python 3.10 or newer"
    todo "rm -rf pcrecomp/.venv"
  fi
  if [ ! -x "$VPY" ]; then "$PY" -m venv "$VENV" || fail "could not make pcrecomp/.venv with $PY"; fi
  "$VPY" -m pip install --disable-pip-version-check --quiet -r "$ROOT/pcrecomp/requirements.txt" ||
    fail "pip could not install pefile and capstone: see above"
  venv_ok || fail "pcrecomp/.venv still has no pefile, or no capstone 5"
  ok "pefile and capstone, in pcrecomp/.venv"
fi

# ---------------------------------------------------------------- the C
# What the C is made with, besides the exe: these tools and the toolkit's. The
# record is this script's own (lift-mac.stamp): build.ps1 keeps its stamps, and a
# Mac and a PC can work in one shared folder.
lifter_sum() {
  {
    cat "$PROJ/run_lift.py" "$PROJ"/tools/{rebase,catalog}.py
    find "$PROJ/tools/seeds" -type f 2>/dev/null | LC_ALL=C sort | while IFS= read -r f; do cat "$f"; done
    find "$ROOT/pcrecomp/tools" -name '*.py' ! -path '*/macport/*' ! -path '*/__pycache__/*' |
      LC_ALL=C sort | while IFS= read -r f; do cat "$f"; done
  } | shasum -a 256 | awk '{print $1}'
}
step "Recompiling Game.exe to C"
STAMP=$PROJ/work/lift-mac.stamp
want="$SHA $(lifter_sum)"
if [ "$RELIFT" = 0 ] && [ -d "$PROJ/src/recomp/gen/game" ] && [ "$(cat "$STAMP" 2>/dev/null)" = "$want" ]; then
  ok "the C is up to date with this Game.exe (--relift makes it again)"
else
  echo "  a few minutes"
  t0=$SECONDS
  rm -f "$STAMP"
  (cd "$PROJ" && ROBIN_GAME="$GAMEDIR" "$VPY" -I tools/rebase.py && "$VPY" -I tools/catalog.py --force && "$VPY" -I run_lift.py) ||
    fail "recompiling failed: see above"
  printf '%s\n' "$want" > "$STAMP"
  ok "the C, in $REL/src/recomp/gen ($((SECONDS - t0)) s)"
fi

# ---------------------------------------------------------------- the build and the app
if [ "$QUICK" = 1 ]; then OPT=OFF T='a minute or two'; else OPT=ON T='five to twenty minutes'; fi
step "Building ($T the first time)"
if [ -f "$PROJ/build-mac/CMakeCache.txt" ]; then       # built before, perhaps the other way
  grep -q "^PCRECOMP_GEN_OPT:BOOL=$OPT\$" "$PROJ/build-mac/CMakeCache.txt" ||
    cmake -DPCRECOMP_GEN_OPT=$OPT "$PROJ/build-mac" >/dev/null || fail "cmake failed in $PROJ/build-mac"
else
  cmake -S "$PROJ" -B "$PROJ/build-mac" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DPCRECOMP_GEN_OPT=$OPT >/dev/null ||
    fail "cmake failed: see above"
fi
"$VPY" -I "$MACPORT" build "$PROJ" || fail "the build failed: see above"

# What goes into the app: the game's folder, with the original exe and without what
# build.ps1 put there for Windows, and the second language with its own edition's
# files, as build.ps1 does it.
WITH=()
for f in game.recomp.img game.recomp.json robin.pdb robin_recomp.ini robin.reg robin_crash.log ddraw.gog.dll; do
  if find_in "$GAMEDIR" "$f" >/dev/null; then WITH+=(--skip "$f"); fi
done
if find_in "$GAMEDIR" game.original.exe >/dev/null; then
  WITH+=(--skip Game.exe --skip Game.original.exe --add "$EXE=Game.exe")
fi
if [ "$ONE" = 1 ]; then                                # a second language put there before stays out
  for l in en pl; do
    d=$(lang_dir "$l")
    if [ -d "$GAMEDIR/$d/Edition" ]; then WITH+=(--skip "$d"); fi
  done
fi
if [ -n "$OTHER" ]; then
  d=$(lang_dir "$OTHER")
  WITH+=(--add "$OTHER_FROM/$d=$d" --add "$OTHER_FROM/DATA/Interface/Fonts=$d/Edition/Interface/Fonts")
  for f in $EDITION_FILES; do WITH+=(--add "$OTHER_FROM/DATA/$f=$d/Edition/$f"); done
fi
# Your saves from that folder: to the app's own place, once. The app keeps them there,
# and never writes into its copy of the game.
SAVES=''
if D=$(find_in "$GAMEDIR" data) && SAVES=$(find_in "$D" savegame); then WITH+=(--skip DATA/Savegame); fi

# The app holds a copy of the game, and copying and signing it takes minutes on a
# network folder: it is made again only for another program, exe or game folder.
step "Making the app"
MADE=$PROJ/build-mac/app.stamp
want="$(cat "$STAMP") $(shasum -a 256 < "$PROJ/build-mac/robin") $(shasum -a 256 "$MACPORT" | awk '{print $1}') $GAMEDIR ${WITH[*]-}"
if [ "$RELIFT" = 0 ] && [ -x "$APP/Contents/MacOS/robin" ] && [ "$(cat "$MADE" 2>/dev/null)" = "$want" ]; then
  ok "the app is up to date (delete it to have it made again)"
else
  rm -f "$MADE"
  "$VPY" -I "$MACPORT" app "$PROJ" --game "$GAMEDIR" ${WITH[@]+"${WITH[@]}"} || fail "making the app failed: see above"
  printf '%s\n' "$want" > "$MADE"
fi
if [ -n "$SAVES" ]; then
  if [ -e "$DATA/DATA/Savegame" ]; then
    note "the saves in $SAVES stay where they are: the app has saves of its own"
  elif mkdir -p "$DATA/DATA" && cp -R "$SAVES" "$DATA/DATA/Savegame.part" && mv "$DATA/DATA/Savegame.part" "$DATA/DATA/Savegame"; then
    ok "your saves were copied from $SAVES"
  else
    note "the saves in $SAVES could not be copied to $DATA/DATA"
  fi
fi

if [ "$SMOKE" = 1 ]; then
  step "A short test run, no window"
  "$VPY" -I "$MACPORT" smoke "$PROJ" --game "$GAMEDIR" || fail "the test run failed: see above"
fi

step "Done"
cat <<EOF
  The app:  $REL/build-mac/$NAME.app
  Play:     open "$APP"
            or drag it to Applications first: the game is inside it.
            It uses Homebrew's SDL2 and ffmpeg, so keep those installed.
  Settings: Cmd+comma, or the top bar: the picture's size, its scaling, the language;
            Ctrl+Cmd+F for full screen
  Saves:    $DATA
EOF
