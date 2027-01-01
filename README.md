# Marathon 2 for the Nintendo 64

An unofficial fan port of Bungie's *Marathon 2: Durandal* to the Nintendo 64, made from
[Aleph One](https://github.com/Aleph-One-Marathon/alephone) and [libdragon](https://github.com/DragonMinded/libdragon).
Not made or endorsed by Bungie or Nintendo.

- The whole campaign, alone or in co-op split screen for up to four
- Versus for up to four people, with computer players up to eight in a match; new modes: Infection, Fat Kid, Predator, Gun Game
- Survival: one player against waves of aliens
- Runs with 4 MB; with the Expansion Pak it has sharper textures and high-resolution menus
- Analog stick or D-pad, each player's own; Rumble Pak; saves on the cartridge

The code was written with AI help. There's no AI-generated art.

## Download

The finished ROM is on this repository's **Releases** page: `Marathon.2.Durandal.z64`. It's free; if you paid for it, you were cheated.

- On a console: copy it to a flash cartridge and set its save type to FlashRAM (128 KB) if the cartridge doesn't by itself. No Expansion Pak needed.
- In an emulator: [Ares](https://ares-emu.net) with Homebrew Mode on. Others haven't been tested.

## Building

On Linux, or Windows with WSL (`wsl --install -d Ubuntu`). These aren't in the repository; put them in this folder:

| What | Where from |
|---|---|
| `data-marathon-2-master/` | <https://github.com/Aleph-One-Marathon/data-marathon-2> (Code, Download ZIP, unpack) |
| `data-marathon-infinity-master/` | <https://github.com/Aleph-One-Marathon/data-marathon-infinity>: one Versus map and one gun come from it |
| `boost_1_93_0.zip` | <https://www.boost.org/releases/> (only its headers are used) |
| libdragon | its **preview** branch at commit `f26e1c16145e4d6ad7e391e1306513d684083c02` and its toolchain (GCC 16.2.0), built and installed as its own instructions say |
| `XBLA_Survival_2.1.zip` in `n64-port/src/` | optional, Survival's four maps, by Hopper and Freeverse. Without it SURVIVAL is greyed out in the menu |

Then:

```
export N64_INST=/path/to/libdragon    # where libdragon was installed
bash n64-port/tools/build_wsl.sh release
```

The ROM is `test-roms/marathon2-release.z64`. The first run installs `make python3 ffmpeg rsync unzip` and
Python's Pillow and numpy with apt. It builds in `~/marathon-n64-build` (or `$MARATHON_N64_BUILD`).
`m2` in place of `release` is the same game with BETA RELEASE in the options.

Runs in [Ares](https://ares-emu.net) with Homebrew Mode on, and from a flash cartridge on the console.

## What's where

| | |
|---|---|
| `alephone-master/` | Aleph One, changed in place: every change is in `#ifdef A1_N64` |
| `n64-port/` | the makefile, the parts of SDL2 and OpenAL the game uses written for the N64, the port's own code, and the tools that prepare the game's data |
| `ARCHITECTURE.md` | how it works |

## Licence

The code is under the GNU GPL, version 3, like Aleph One: see `COPYING`. `THIRD-PARTY.md` has what isn't ours.
The Marathon games' content is Bungie's and isn't in this repository's source. The ROM, ours or one you build, contains it: don't sell one.
