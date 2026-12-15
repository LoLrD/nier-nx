# nier-nx

An unofficial native port of **NieR** (Xbox 360, 2010) to the Nintendo Switch. The game's PowerPC code is translated to
C++ ahead of time and built into a homebrew application; its graphics are drawn by Renut, a Direct3D-level renderer on
the Switch's own GPU API (deko3d), from [renut_nx_ultimate_base](https://github.com/ChanseyIsTheBest/renut_nx_ultimate_base).

No game data and no code made from the game are in this repository. You need your own copy of the game: the installer
makes the game's part of the Switch package (its files, its shaders) from it on your computer.

## Status

- The whole game starts, plays, saves and loads; the "15 Nightmares" DLC is supported.
- **30 frames per second at stock clocks** in handheld mode, 1280x720 with 4x edge smoothing (MSAA). With the frame cap
  off, the village runs at 50-56 fps.
- Four CPU cores when started from a forwarder on the HOME menu (below); three from the homebrew menu.
- Shaders are prepared by the installer, so the game does not stutter the first time it meets one.
- A Russian translation (the hero is the father, as in the Xbox 360 version) is an option of the installer.
- Achievements, with the game's pictures and descriptions: hold **L+R and press (−)** to open or close their window.
- Frame rate cap and anti-aliasing set apart for handheld and docked, in the game's own Options.
- Tested on a Switch OLED in handheld and docked mode. Not tested yet: the later parts of the story, the DLC in play.

## Install

1. Open the installer page, **https://lolrd.github.io/nier-nx-installer/**, in Chrome, Edge or Firefox on a computer.
2. Give it your disc of NieR (`Nier (USA, Europe) (En,Ja,Fr,De)`) as an `.iso`, or the folder it was extracted to, and,
   if you have it, the "15 Nightmares" DLC package. Tick "Russian" for the translation.
3. It writes a zip. Unpack it to the root of the SD card: everything goes to `switch/nier-nx/`.
4. Start `nier-nx.nro` from the homebrew menu in application mode (hold R while starting any game).

**Four cores (recommended):** in [Sphaira](https://github.com/ITotalJustice/sphaira), hold on `nier-nx.nro` and install a
forwarder. Start the game from its icon on the HOME menu once (it prepares the four-core mode), close it, and start it
again: from then on it runs on four cores.

**Coming from the older nier-nx:** your saves in `switch/nier-nx/nier/` are used as they are. Its `nier.toml` is replaced
by the new one at the first start (your language is kept). The old `game_root/`, `marketplace/`, `lang/`, `pgo/`,
`shaders.bin` and `pipelines.bin` in `switch/nier-nx/` are no longer used and can be deleted.

## Settings

The game's own Options menu has two more rows: **Graphics** (frame rate cap 30 / Off, edge smoothing Off / 2x / 4x) and
**Language**. The same settings are in `switch/nier-nx/nier.toml`, which the game writes at its first start:

| Setting | Meaning |
|---|---|
| `msaa_level` | Edge smoothing: 1 (off), 2 or 4 (the default) |
| `frame_cap` | `"30"` (the default) or `"Off"` |
| `language` | `"System"`, `"Russian"`, `"English"`, `"French"` or `"German"`; applied at the next start |

## Build

For developers; players use the installer. Tested on macOS on Apple silicon with Docker (OrbStack), CMake, Ninja and
Python 3. Your own copy of the game is needed for the code generation and the shaders.

```bash
tools/mac/build_host.sh                       # the recompiler
tools/mac/codegen.sh                          # default.xex -> app/generated
out/venv/bin/python tools/post_codegen.py     # once after each code generation
tools/mac/build_app.sh                        # the macOS build: the shader translator and a game to test on the Mac
tools/mac/switch_shaders.sh                   # the shader package of a test NRO
tools/mac/build_switch.sh                     # the test NRO, out/switch/renut.nro
```

The release NRO carries no game shader: `BUILD_DIR=app/out/switch-release CONFIGURE_ARGS="-DBANJO_RENUT_RELEASE_SHADERS=ON
-DBANJO_PGO=use -DBANJO_SWITCH_LTO=ON" tools/mac/build_switch.sh`, after `tools/renut_release_shaders.py --keep
out/nier_nro_shaders.json`. `tools/nier_shader_records.py` tells the installer where each shader is in the player's files.
The profile in `pgo-inplace/` was recorded on the console; record it again after changing the game's code.

**One NSP with the game inside, for your own console only** (it holds the game: never share it). Unpack the installer's
zip into `out/nsp_src/`, then `NRO_PATH=romfs:/nier-nx.nro NRO_ARGV=sdmc:/switch/nier-nx/nier-nx-nsp.txt
PACKER=tools/switch/build_nsp.py tools/mac/build_forwarder.sh` writes `out/nsp/nier-nx.nsp` (about 3.8 GB with the
installer's H.265 movies and Opus sound, about 7 GB without them; needs your console's `prod.keys` in `~/.switch/`). It
installs over the older nier-nx's NSP (the same title ID), runs on four cores, and keeps saves, settings and the shader
cache in `switch/nier-nx/`. A card formatted FAT32 takes no file over 4 GB: install a bigger NSP over USB (DBI).
With `DEV_NRO_PATH=sdmc:/switch/nier-nx/nier-nx-dev.nro` the NSP's loader starts that NRO instead of its own while the
file is on the card (still with the NSP's data): for tests, put only a new NRO there by FTP; delete it to go back.
A test NRO whose shader package differs from the NSP's takes it from `switch/nier-nx/deko3d_glsl_dev.bin`.
[docs/nier-ultimate-notes.md](docs/nier-ultimate-notes.md) has the port's journal, [docs/](docs/README.md) the base's.

## Credits

- **ChanseyIsTheBest**: renut_nx_ultimate_base, its installer and the ports behind it.
- **[Tom Clay](https://github.com/rexglue/rexglue-sdk)**: the ReXGlue SDK, built on the work of the
  **[Xenia](https://xenia.jp)** team.
- **reNut and [masterspike52](https://github.com/masterspike52/reNut)**: the Direct3D-level renderer.
- **[StevensND](https://github.com/StevensND/nfsmw-nx)**: the Switch layer of the SDK.
- **[hedge-dev](https://github.com/hedge-dev/XenosRecomp)**: XenosRecomp, the Xenos shader translator.
- **[plume](https://github.com/renderbag/plume)**, **[deko3d](https://github.com/devkitPro/deko3d)** and
  **[uam](https://github.com/devkitPro/uam)** by fincs; **[devkitPro](https://devkitpro.org)** and
  **[switchbrew](https://github.com/switchbrew/libnx)**.
- The other libraries in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Legal

No affiliation with Square Enix, Cavia, Microsoft or Nintendo. "NieR" is a trademark of Square Enix. You must provide
your own legally obtained copy of the game. Running homebrew requires custom firmware, which is against Nintendo's terms
of service and can get a console banned.

Source code is under the GPL-3.0 License ([LICENSE](LICENSE)); the SDK keeps its BSD-3-Clause license
([THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)).
