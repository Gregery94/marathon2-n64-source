# Architecture (read the section you need)

## 1. Build pipeline
- `build.bat` → WSL → `n64-port/tools/build_wsl.sh [m2|inf|m1] [clean]`: rsyncs
  `alephone-master/`, `n64-port/`, the game's data to `~/marathon-n64-build`, runs
  `make -f Makefile.n64 GAME=m2`, copies ROM + ELF to `test-roms/`.
- `n64-port/tools/make_filesystem.sh` builds `filesystem/<game>/` (the ROM's `rom:/`):
  game data plus baked files. Bakers: `bake_sprites.py` (Sprites.n64s: full/quarter/half
  frames to stream), `prehalve_shapes.py` (Walls.n64w CI4 walls, Walls.rgb/.ci8 control
  panels), `bake_hud.py` (Hud.n64: bars MIDDLES/HEIGHT, motion-sensor disc, ammo strips),
  `bake_menu.py` (Menu.n64: background, title, logo faces, credits/labels as coverage masks,
  versus maps + previews; Spin.n64: turning background CI8 416x416 + title RGBA),
  `bake_fonts.py` (Bank Gothic etc.), `bake_chapters.py`, `bake_terminals.py`,
  `bake_fog.py`, `map_max.py` (MapMax.n64: biggest level's counts, 4 MB reservations).
  `tools/bake_sounds.cpp` exists but is **not wired in** (ADPCM experiment).
- Diagnostics: `mips64-elf-addr2line -f -C -i -e test-roms/marathon2.elf 0x80xxxxxx`;
  `build/m2/marathon2.map` (count only sections after "Memory Configuration").

## 2. Memory modes
`n64_low_ram` (sdl_n64.c) = 4 MB. 4 MB differences, roughly by area:
- Display: 1 display buffer; `world_pixels` aliases `main_surface`.
- Graphics: walls 32x32 CI4 (control panels 64x64 CI4); sprites streamed from ROM
  (quarter size for monsters/effects/scenery/players, half for items and weapons in hand,
  closest 3 monsters at half); sky half size; 2 shading tables; no player sprites in SP;
  interface bitmaps blank (no HUD pictures).
- HUD: picture bars as on 8 MB (~1 KB, the only HUD pictures read), ammo as numbers; motion sensor drawn in code (own blip colours).
- Sound: 64 KB pool with stealing, 8 AL slots / 8 RSP channels, long sounds at 1/4 rate,
  no environment sounds, no preload.
- Menus: the turning background at 320x240 (Spin.n64), in one block at the end of the biggest free piece
  (`sdl_n64_alloc_high`; reloaded first thing after a game: `n64_menu_reload`); no preloaded versus previews.
- Saves: built in lent buffers (main_surface + term buffer), sparse 4 KB blocks.

## 3. Memory systems (src/memtrack_n64.c, soundpool_n64.c, Rasterizer_N64.cpp)
- `memtrack` wraps malloc; on failure (≥4 KB on 4 MB) calls `n64_low_memory` (sound eviction)
  and retries. Crash screen shows last failed alloc, gfx set, heap, top sites.
- **Level area**: small (≤1 KB) blocks packed into 16 KB pieces while
  `n64_level_arena_set(1)`; freed all at once (`n64_level_arena_reset`) between levels.
- **Texture arena** `n64_tex_alloc` (32 KB chunks halving to 4 KB). `N64Tex` records in a
  pool; id kept in `bitmap_definition->unused[0..1]`.
- **Sprite cache ring** `g_sp_arena` 112 KB (160 KB versus): synchronous DMA, placement never
  overwrites a frame drawn this frame or the previous one (else waits for the RDP).
- **Map**: vectors reserved to the biggest level's counts (MapMax.n64) on 4 MB.
- **Lending**: terminal buffer borrows the sprite cache; saves borrow main_surface/term buffer.
- Level change / game end on 4 MB: `n64_release_level_buffers` (collections, textures, level
  area). Revert after death also calls it.

## 4. Rendering (RenderMain/Rasterizer_N64.cpp — RDP)
- Walls CI4 + TLUT, sprites CI8, TLUT cache keyed by palette signature.
- Fades: the palette (`current_gamma_*`) drives TLUTs for cinematic fades and underwater
  tints. **Flash fades** (tint, dodge, burn, negative, static) are drawn as an RDP overlay
  at the end of each view and over the map: `post_fade_draw` (fades.cpp sets
  `n64_post_fade`, `n64_post_rgba`, `n64_post_static`; static = 32x32 noise tile, moved
  each frame). In split screen only the flash owner's view (`n64_post_here`).
- Overhead map drawn by the RDP (`n64_map_polygon`/`n64_map_line`), clipped to the view
  before triangulating (RDP coordinate range).
- Split screen: `n64_render_split` (screen.cpp); a player with the map open still runs the
  visibility pass (`n64_update_automap`) so the automap fills in.

## 5. Sound (Sound/*, al-n64/src/al_n64.c, src/soundpool_n64.c)
- 8-bit mono sounds over 16 kHz halved at load (`SoundHeader::N64HalveRate`).
- OpenAL shim mixes on the RSP (libdragon mixer), one channel per playing source.
- `N64_SOUND_ADPCM` (SoundFile.cpp) = 0: the BRR-style 4-bit codec (`Sound/n64_adpcm.h`)
  is off; runtime encoding stuttered. Revisit only with build-time baking.

## 6. HUD and input (sdl2-n64/src/sdl_n64.c)
- `draw_status_at`: picture bars (Hud.n64) shield on top, oxygen under, both modes; plain bars
  only if Hud.n64 can't be read. 8 MB ammo strips (shotgun pictures use pellet counts
  `raw_l1/raw_l2`, numbers use shells); 4 MB ammo numbers.
- Motion sensor `draw_motion_sensor`/`draw_player_sensor`.
- Pad mapping (`push_button`/`push_axis` block): stick turn/move, C look/strafe, Z/R fire,
  A action, B tap next / hold previous weapon (B in terminals: exit; in credits: leave),
  D-pad opens map (`dpad_map` latch), Start pause. Pause → L, only built with -DN64_DEBUG_MENU: debug menu (cheats, level
  select, wireframe, profiler overlay, fps + free memory).

## 7. Menus (src/menu_n64.cpp + Misc/interface.cpp + RenderOther/screen.cpp)
- Screens composed from Menu.n64; text drawn as coverage masks / RDP layers
  (`sdl_n64_present_layers`, `sdl_n64_present_spin` in sdl_n64.c).
- Turning background (8 MB at 640x480, 4 MB at 320x240): `spin_load`, `spin_present`, `n64_menu_spin_frame[_black]`;
  idle tick every 33 ms (interface.cpp idle_game_state); the screen.cpp hook draws spin
  frames when bright and no fade; fades draw spin frames with black over them; leaving
  the menu sets `n64_menu_spin_leaving`. Options (`n64_options_draw`), Versus lobby and
  credits draw over it too (text recorded via `rec_begin/rec_text` into layers).
- Credits: cut in/out (`n64_cut` in display_screen), B leaves, ending puts title + logo in
  the menu's places, items fade in during a 2 s hold (`g_end_hold_ms`), then the menu.
- Survival item: `n64_versus_lobby` with `n64_lobby_survival` picks a random survival map.
- Options screen input lives in `sdl_n64_preferences` (C), drawing in menu_n64.cpp.

## 7b. Terminals
- Two layouts (`n64_set_terminal_layout`, screen_drawing.cpp): 304x224 with ProFont, or on
  8 MB 576x432 (5% in from the edges, for CRTs) with Courier 20, chosen as a terminal opens (`sdl_n64_terminal_fits`).
- 640x480: one framebuffer, put up by `sdl_n64_terminal_screen` and taken down by
  `menu_hires` as soon as anything else draws (`lores_get`). `sdl_n64_present_terminal` draws
  the 8-bit page and its picture (own palette, in `n64_terminal_scratch`) with the RDP.
- Its 600 KB is the same memory as the game's two 320x240 buffers (`n64_screen_block`, made by
  `video_init`; memtrack's memalign/free wrappers hand it to libdragon's display). Opening or
  closing a terminal allocates nothing big. The part past the 320x240 buffers is given back
  (`sdl_n64_terminal_unreserve`, shrunk in place) if an allocation fails with no sounds left to
  unload (memtrack), if the sprite cache would be cut short, if the map has no terminals, or
  when the game ends; `sdl_n64_terminal_reserve` gets it again at a level load or as a terminal
  opens. The 640x480 menus free the block and use the display's own two buffers.
- Pictures: Terminals.n64 has each at both sizes (`bake_terminals.py`).

## 8. Game modes
Co-op split screen (2 players), Versus (2-4, quarters), Survival (XBLA maps,
src/survival_n64.cpp). Saves: one FlashRAM slot (src/save_n64.c).
