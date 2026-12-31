#!/bin/bash
# Builds the Marathon N64 ROM inside WSL (started by build.bat in the Marathon N64 folder).
#   bash n64-port/tools/build_wsl.sh [m2|inf|m1|plus|release] [clean]
# (plus: Marathon 2 with New Game+ in its menu, as marathon2-newgameplus.z64, next to the one without;
#  release: Marathon 2 to give out, without BETA RELEASE, as marathon2-release.z64)
# The first run installs the build tools, unpacks the toolchain and boost into ~/marathon-n64-build.
# Every run copies the sources there (only changed files), builds, and copies the ROM to test-roms.
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
GAME="${1:-m2}"
PLUS=0
RELEASE=0
if [ "$GAME" = plus ]; then GAME=m2; PLUS=1; fi
if [ "$GAME" = release ]; then GAME=m2; RELEASE=1; fi
case "$GAME" in
  m2)  DATA=data-marathon-2-master;        ROM=marathon2.z64 ;;
  inf) DATA=data-marathon-infinity-master; ROM=marathon-infinity.z64 ;;
  m1)  DATA=data-marathon-master;          ROM=marathon.z64 ;;
  *)   echo "Unknown game '$GAME' (use m2, inf, m1, plus or release)"; exit 1 ;;
esac
W="${MARATHON_N64_BUILD:-$HOME/marathon-n64-build}"
mkdir -p "$W"

# 1. Build tools (once)
need=""
[ -d "$ROOT/$DATA" ] || { echo "No $DATA in $ROOT: see README.md"; exit 1; }
for c in make python3 ffmpeg rsync unzip; do command -v $c >/dev/null 2>&1 || need=1; done
python3 -c "import PIL, numpy" >/dev/null 2>&1 || need=1
if [ -n "$need" ]; then
  echo "== Installing build tools (asks for your WSL password) =="
  sudo apt-get update
  sudo apt-get install -y make python3 python3-pil python3-numpy ffmpeg rsync unzip
fi

# 2. Toolchain and boost (once)
# (N64_INST: a libdragon already installed)
TOOLS="${N64_INST:-$W/toolchain}"
if [ ! -x "$TOOLS/bin/mips64-elf-g++" ]; then
  if [ -n "$N64_INST" ]; then echo "No compiler in $N64_INST/bin (N64_INST)"; exit 1; fi
  echo "== Unpacking the N64 toolchain =="
  tar xzf "$ROOT/n64-toolchain-linux-with-libdragon.tar.gz" -C "$W"
fi
if [ ! -d "$W/boost_1_93_0/boost" ]; then
  echo "== Unpacking boost =="
  unzip -q "$ROOT/boost_1_93_0.zip" -d "$W"
fi

# 3. Sources (only what changed; build output stays between runs)
echo "== Copying sources =="
rsync -a --delete --exclude .git "$ROOT/alephone-master/" "$W/alephone-master/"
rsync -a --delete --exclude build/ --exclude filesystem/ --exclude '*.z64' "$ROOT/n64-port/" "$W/n64-port/"
rsync -a --delete "$ROOT/$DATA/" "$W/$DATA/"
if [ "$GAME" = m2 ]; then   # (New Game +'s SMG is Infinity's: tools/bake_smg.py)
  mkdir -p "$W/data-marathon-infinity-master"
  rsync -a "$ROOT"/data-marathon-infinity-master/{Shapes.shpA,Sounds.sndA,Map.sceA} "$W/data-marathon-infinity-master/"
fi

# 4. Build
export N64_INST="$TOOLS"
export PATH="$N64_INST/bin:$PATH"
cd "$W/n64-port"
if [ "$2" = "clean" ]; then
  echo "== Clean =="
  rm -rf "build/$GAME" "filesystem/$GAME" "$ROM"
fi
echo "== Building $ROM =="
make -j"$(nproc)" -f Makefile.n64 GAME="$GAME" NEW_GAME_PLUS=$PLUS RELEASE=$RELEASE
python3 tools/check_vis_layout.py "$N64_INST/bin/mips64-elf-nm" "build/$GAME/${ROM%.z64}.elf"
python3 tools/code_layout.py check "build/$GAME/${ROM%.z64}.map"

mkdir -p "$ROOT/test-roms"
OUT="$ROM"
if [ $PLUS = 1 ]; then OUT=marathon2-newgameplus.z64; fi
if [ $RELEASE = 1 ]; then OUT=marathon2-release.z64; fi
cp "$ROM" "$ROOT/test-roms/$OUT"
cp "build/$GAME/${ROM%.z64}.elf" "$ROOT/test-roms/${OUT%.z64}.elf" 2>/dev/null || true   # (for addr2line on crash screens)
echo "== Done: test-roms/$OUT =="
