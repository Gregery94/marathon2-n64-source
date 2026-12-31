#!/bin/sh
# Copies one game's data into filesystem/<game>/ for mkdfs (the ROM filesystem).
#   sh tools/make_filesystem.sh m2 ../data-marathon-2-master
#
# Left out for now:
#   Plugins/   HUD and theme plugins need PNG and TrueType loading, which the N64 build doesn't have
#   Demos/     optional; add back if you want the attract-mode demos
set -e
GAME="$1"; SRC="$2"
[ -n "$GAME" ] && [ -d "$SRC" ] || { echo "usage: $0 <m1|m2|inf> <data dir>"; exit 1; }
OUT="filesystem/$GAME"
rm -rf "$OUT"; mkdir -p "$OUT"

case "$GAME" in
  m1)  FILES="Map.scen Shapes.shps Sounds.sndz Physics.phys Marathon.appl" ;;
  *)   FILES="Map.sceA Shapes.shpA Sounds.sndA Images.imgA" ;;
esac
for f in $FILES; do cp "$SRC/$f" "$OUT/"; done

# Marathon 2: Infinity's SMG, for New Game + (tools/bake_smg.py), before the shapes and sounds are prepared
INF=../data-marathon-infinity-master
if [ "$GAME" = m2 ]; then
  python3 tools/bake_smg.py "$OUT/Shapes.shpA" "$OUT/Sounds.sndA" "$INF/Shapes.shpA" "$INF/Sounds.sndA"
  # ...and one of its multiplayer levels, after Marathon 2's own (tools/bake_maps.py)
  python3 tools/bake_maps.py "$OUT/Map.sceA" "$INF/Map.sceA"
fi

# Marathon 1's shapes and sounds, in Marathon 2's format from here on (tools/m1_shapes.py, m1_sounds.py)
MAP="$OUT/Map.sceA"; [ "$GAME" = m1 ] && MAP="$OUT/Map.scen"
if [ "$GAME" = m1 ]; then python3 tools/m1_shapes.py "$OUT/Shapes.shps" "$OUT/Shapes.shpA"; python3 tools/m1_sounds.py "$OUT/Sounds.sndz" "$OUT/Sounds.sndA"; fi

# Shapes (Marathon 2 / Infinity format): sprites and walls halved now rather than
# on every level load, the walls' RDP textures made into Walls.n64w, and the
# unused 16-bit copies dropped (tools/prehalve_shapes.py; the game is built
# with N64_PREHALVED_SPRITES to match)
# the sounds at half rate already: a load in the middle of play is then one
# short read (tools/prehalve_sounds.py)
if [ -f "$OUT/Sounds.sndA" ]; then python3 tools/prehalve_sounds.py "$OUT/Sounds.sndA" $([ "$GAME" = m1 ] && echo m1); fi

if [ -f "$OUT/Shapes.shpA" ]; then
  # first, every sprite that's about to be halved at full size too, to be
  # streamed from the cartridge while it's on screen (tools/bake_sprites.py)
  python3 tools/bake_sprites.py "$OUT/Shapes.shpA" "$OUT/Sprites.n64s" $([ "$GAME" = m1 ] && echo m1)
  python3 tools/prehalve_shapes.py "$OUT/Shapes.shpA" "$OUT/Shapes.shpA.new" "$OUT/Walls.n64w" "$MAP"
  mv "$OUT/Shapes.shpA.new" "$OUT/Shapes.shpA"
  # each level's fog colour, from its sky (tools/bake_fog.py)
  [ -f "$OUT/Map.sceA" ] && python3 tools/bake_fog.py "$OUT/Shapes.shpA" "$OUT/Map.sceA" "$OUT/Fog.n64"
  # Survival's maps (the versus lobby's SURVIVAL; src/survival_n64.cpp): the
  # Xbox Live Arcade port's four, from XBLA Survival 2.1 (Freeverse, Hopper)
  if [ "$GAME" != m1 ] && [ -f src/XBLA_Survival_2.1.zip ]; then
    python3 -c "import zipfile,sys; z=zipfile.ZipFile('src/XBLA_Survival_2.1.zip'); open(sys.argv[1],'wb').write(z.read('XBLA Survival 2.1/XBLA Survival.sceA'))" "$OUT/Survival.sceA"
    python3 tools/bake_fog.py "$OUT/Shapes.shpA" "$OUT/Survival.sceA" "$OUT/FogS.n64"
  fi
fi
# chapter screens: pictures at half size and their sounds as WAVs, from the
# map file's resource fork (tools/bake_chapters.py): the game shows them
# without the ~300 KB a full-size picture needs while a level is loaded
if [ -f "$OUT/Map.sceA" ]; then
  python3 tools/bake_chapters.py "$OUT/Map.sceA" "$OUT/Chapters.n64"
  # the chapter pictures and sounds are in Chapters.n64 now: drop them from the map's resource fork
  python3 tools/map_resources.py strip "$OUT/Map.sceA"
  # terminal pictures: shrunk to the sizes the N64's terminals draw them at
  # (bicubic, tools/bake_terminals.py), so the game copies them 1:1; the PICTs
  # they come from are dropped from the map's resource fork
  python3 tools/bake_terminals.py "$OUT/Map.sceA" "$OUT/Terminals.n64" "$OUT/terminal-picts.txt"
  if [ -s "$OUT/terminal-picts.txt" ]; then
    python3 tools/map_resources.py drop "$OUT/Map.sceA" $(cat "$OUT/terminal-picts.txt")
  fi
  rm -f "$OUT/terminal-picts.txt"
fi
cp -R "$SRC/Scripts" "$OUT/"
[ -d "$SRC/Physics Models" ] && cp -R "$SRC/Physics Models" "$OUT/"

# Music: Ogg Vorbis is too heavy to decode on the N64, so convert it to PCM WAV
# (16-bit mono, 22 kHz: about 2.6 MB per minute)
# (read by src/sndfile_n64.c) and point the game's file list at it.
if [ -f "$SRC/Music.ogg" ] && command -v ffmpeg >/dev/null 2>&1; then
  ffmpeg -loglevel error -y -i "$SRC/Music.ogg" -ac 1 -ar 22050 -c:a pcm_s16le "$OUT/Music.wav"
  if [ -f "$OUT/Scripts/Filenames.mml" ]; then
    sed -i 's|>Music\.ogg<|>Music.wav<|' "$OUT/Scripts/Filenames.mml"
  fi
  echo "Music.ogg converted to Music.wav ($(du -k "$OUT/Music.wav" | cut -f1) KB)"
elif [ -f "$SRC/Music.ogg" ]; then
  echo "NOTE: ffmpeg not found, so the music is left out."
fi

# Marathon 1: a song for each level (the level's song number, Music.cpp). 40 minutes:
# IMA ADPCM, a quarter the size (27 MB in all), which src/sndfile_n64.c unpacks as it plays
if [ -d "$SRC/Music" ] && command -v ffmpeg >/dev/null 2>&1; then
  mkdir -p "$OUT/Music"
  for f in "$SRC"/Music/*.ogg; do echo "$f"; done | xargs -d '\n' -P 8 -I{} sh -c \
    'ffmpeg -nostdin -loglevel error -y -i "$1" -ac 1 -ar 22050 -c:a adpcm_ima_wav -block_size 1024 -trellis 3 "$2/$(basename "$1" .ogg).wav"' _ {} "$OUT/Music"
  echo "Music/: $(ls "$OUT/Music" | wc -l) songs ($(du -sk "$OUT/Music" | cut -f1) KB)"
fi

# The N64's own title screen and main menu (src/menu_n64.cpp), where the game has them
if [ -d "src/images/$GAME/menu" ] && [ -f src/models/marathon.obj ]; then
  python3 tools/bake_menu.py "src/images/$GAME/menu" src/models/marathon.obj "$OUT/Menu.n64" \
    src/text/bungiecredits.txt ../alephone-master/AUTHORS src/text/n64portcredits.txt "$OUT/$(basename "$(ls "$OUT"/Map.sce* | head -1)")"   # (Marathon 1's: Map.scen)
  # ...which replace these pictures: the title (1000), the menu (1100, 1101) and the
  # credits (1400), in their 8-, 16- and 32-bit versions, and their colour tables
  # (unused: the N64's screens are 16-bit). The status bar panel (1700) stays.
  if [ -f "$OUT/Images.imgA" ] && [ -f "$OUT/Menu.n64" ]; then
    python3 tools/map_resources.py drop "$OUT/Images.imgA" \
      PICT:1000 PICT:1100 PICT:1101 PICT:1400 PICT:2000 PICT:2100 PICT:2101 PICT:2400 \
      PICT:3000 PICT:3100 PICT:3101 PICT:3400 clut:1000 clut:1100 clut:1101 clut:1400
  fi
fi

# The HUD's shield / oxygen bar (sdl2-n64), from its pieces (Infinity: the
# same HUD as Marathon 2, whose art has its SMG too)
HUD="$GAME"; [ "$GAME" = inf ] && HUD=m2
if [ -d "src/images/$HUD/health" ]; then
  python3 tools/bake_hud.py "src/images/$HUD/health" "$OUT/Hud.n64" "src/images/$HUD/hud"
fi

# Fonts: Aleph One's built-in TrueType fonts, baked to bitmaps (read by
# sdl2-n64/src/ttf_n64.c; the N64 has no FreeType)
python3 tools/bake_fonts.py ../alephone-master "$OUT/fonts"

SIZE=$(du -sk "$OUT" | cut -f1)
echo "filesystem/$GAME: $((SIZE / 1024)) MB of game data"
if [ "$SIZE" -gt 62000 ]; then
  echo "WARNING: this is close to the 64 MB cartridge limit once the code is added."
  echo "         Downsampling Sounds is the easiest way to win space back."
fi
touch "$OUT/.stamp"
