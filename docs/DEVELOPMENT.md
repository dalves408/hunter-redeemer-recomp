# Development

How the port is put together, built, packaged and debugged. To install and play it, see the [README](../README.md).

## Technical details

| | |
|---|---|
| Title | `Hunter: Redeemer`, title ID `5655002D`, region USA, built 2003-10-08 (`Hunter_2_XBox.exe`) |
| XBE | `default.xbe`, SHA-1 `2a63ac32ed2343d4e33219b27131685f55dbd92d`, entry `0xE4260` |
| XDK | 5558 (all nine libraries), Bink linked into `.text` |
| Program | **One executable**, `HunterRedeemer.exe`: the recompiled code and the C runtime are linked in |
| Renderer | **Direct3D 11** (feature level 11.0); on Linux and Android the same renderer on **Vulkan 1.1** (`sdk/runtime/posix`). SMAA Ultra anti-aliasing, widescreen or the game's own 4:3, never stretched |
| Input | **SDL3** gamepads (Xbox, PlayStation, Switch; hot plug, rumble), plus keyboard as controller 1 |
| Audio | The SDK's DirectSound implementation: XAudio2 on Windows, SDL3 on Linux and Android |
| Menus | **Esc** quit and **F1** settings, as in RedCard 2003 |

## Building

Requires Visual Studio 2022 (or its Build Tools) with **C++ Clang tools for Windows** and **C++ CMake tools**, Python
3, and Inno Setup 6 for the installer.

1. Put the extracted disc in `assets/`: `python -I tools/xiso.py "<image>.iso" extract assets`.
2. `.\scripts\build.ps1` builds `out\build\release\HunterRedeemer.exe` and `Config.exe`. The first build
   recompiles the XBE (`generated/game`) and compiles it into the exe.
3. `.\scripts\build_installer.ps1 -AppVersion 1.0.0` makes both packages in `installer\Output`.

The exe finds `assets/` beside it or in any folder above it. Settings are in `settings.toml`, logs in `logs\`, saves
in `hdd\E\UDATA\5655002d`, all beside the exe.

## Shipping

The Windows packages are built by `scripts\build_installer.ps1` (the texture ones once a pack is built), following RedCard 2003's
release:

| Package | What it holds |
|---|---|
| `HunterRedeemer-Setup-<version>.exe` (Inno Setup) | Installs `HunterRedeemer.exe`, `Config.exe` (the settings outside the game, with its own Start menu shortcut), the icon and `recomplauncher.json`, then copies the game files from the player's disc image or folder into `assets\` with the game's own `--prepare`. An update keeps the game files and saves. |
| `HunterRedeemer-v<version>-Windows-x64.zip` (Recomp Launcher) | `HunterRedeemer.exe`, its shader compiler and keys, the icon and `recomplauncher.json`. The launcher runs `HunterRedeemer.exe --prepare --game=<disc> --out={install}/assets` once (`src/common/prepare.cpp`), then the game. |
| `HunterRedeemer-Recomp-<version>-x86_64.AppImage`, `HunterRedeemer-Recomp-v<version>-Linux-x64.tar.gz` | The Linux version, both the same folder (`scripts/linux/package.sh`). Under Recomp Launcher they set up with the same `--prepare`, and keep everything they write in its data folder for the game (`RECOMPLAUNCHER_DATA`). |
| `HunterRedeemer-<version>-Android-arm64.apk` | The Android version (`scripts/build_android.sh`, without `HR_DEBUGGABLE`), signed with the project's own key: a phone updates the app only from the same one. |
| `HunterRedeemer-HiRes-Textures-<n>-Setup.exe` | The hi-res texture pack on its own, for a game already installed (finds it beside itself, where the game Setup installed it, or asks). |
| `texture-01.bin` ... (the `textures-<n>` release) | The hi-res texture pack, as Auto Modellista Recomp ships its own: 7z parts under 2 GB, on a prerelease of [dalves408/hunter-redeemer-recomp](https://github.com/dalves408/hunter-redeemer-recomp) so the update check never sees it. |

The texture pack is an optional task in the game Setup (unticked, ticked when the parts are beside Setup) and the
whole job of the texture Setup. Both use the parts beside them or download them with `hunter_texture_download.exe`
(`installer/texture_download.c`: WinHTTP, resumable into `downloads\` beside the game, each part checked against the
size and SHA-256 pinned in `installer/texture_payload.iss`), extract them into a staging folder, check every file
against the pack's `manifest.txt` and only then swap it in as `textures\replacement` (`installer/texture_download_code.iss`;
`/HIRES=yes`, `/REPAIRTEXTURES=1` and `/KEEPTEXTUREBIN=1` for silent installs). `python -I installer/build_texture_pack.py
--revision <n>` packs `texturepack/hires/pack` into `out/texture-release/revision-<n>/` and writes the pins; later
revisions can ship as a small update (`--patch-from`). The launcher's manifest has the Hi-res textures setting, an
action that opens the texture folder and one that deletes kept downloads.

The game's own `--prepare` (`src/common/prepare.cpp`; run by Setup and Recomp Launcher) checks `default.xbe` against this build's SHA-1 and every file's size (`installer/manifest.h`,
from `installer/gen_manifest.py`), writes to a staging folder and swaps it in, so a failed copy never leaves half a
game. The exit codes: 2 not found, 3 not an Xbox disc image, 4 wrong game or version, 5 missing or damaged files,
6 cannot write. Nothing is ever compiled on the player's PC.

## Settings and menus in detail

**F11** or **Alt+Enter** switches between fullscreen and windowed (saved). Windowed is a movable, resizable window
that fits the screen's work area, at the screen's shape, unless `width` and `height` in `settings.toml` set a size that
fits.

**Esc** asks "Do you want to quit?". **F1** (or Back + Start on a gamepad) opens the settings, in two tabs (Tab,
Page Up/Down or the triggers switch them):

- **VIDEO**: render scale (1x, the Xbox's 480 lines, to 5x, or Match the screen), display mode (Windowed or Fullscreen; not on Android, which is always full screen), widescreen (on by
  default, always on Android: gameplay is drawn as wide as the screen, at full sharpness, the game's own cameras widened so more shows at
  the sides and the HUD kept 4:3 in the middle; in-engine cutscenes, drawn 16:9 in the console's 4:3 frame, are cut
  to that band to fill the screen; movies, the legal screens, menus and the character select stay 4:3, cut only to
  the picture inside any black borders; `src/game/hooks.cpp`, `HudSqueeze` and `MeasurePicture` in
  `sdk/runtime/gpu/d3d11.cpp`), VSync, frame rate
  (30, 60, Screen refresh, Uncapped), anti-aliasing (Off or SMAA Ultra), anisotropic filtering, hi-res textures (when a
  pack is installed).
- **CONTROLS**: keyboard and mouse on or off, button prompts (matching the device used last, or always Xbox,
  PlayStation, Nintendo or keyboard), vibration, and the key list.

The menus also take the mouse: point to choose, click a row or its < > arrows, click the tabs, the wheel moves up
and down and the right button closes. The game pauses and goes quiet while a menu is open; changes apply at once and are saved. **Config.exe** shows the
same settings outside the game (keyboard or mouse) and starts the game with PLAY. `XBE_MENU_SHOT=<dir>` saves
each drawn menu as a BMP there, for checking the menus without a screen capture.

## Layout

- `config/game.toml`: the recompiler's input for this XBE: sections, XDK symbols (from `xbe_symbols` with the 5849
  signatures, plus hand-found entries at the end of `[symbols]`) and data.
- `sdk/`: the SDK, with this project's changes (listed in docs/STATUS.md): the D3D11 renderer and SMAA
  (`runtime/gpu/d3d11.cpp`, `smaa.cpp`, `external/smaa`), the code linked into the exe, keyboard input, the menus'
  hooks, and the XDK 5558 data in `xdk/5558/`.
- `src/common/`: the game's info, the Esc / F1 menus (`overlay.cpp`) and their look, shared with Config.exe
  (`hunter_ui.cpp`). `src/config/`: Config.exe. `src/game/`: hooks into the game's code.
- `installer/`: the Inno Setup script and the manifest of the game files. `scripts/`: the build and packaging.
- `resources/`: the icon and the menus' art, made by `art/make_icons.py` and `art/make_ui.py` from the USA Xbox
  cover and Prima's strategy guide (scans in `art/source/`, not in the repository; the scripts write the 20 icon
  choices to `art/icons/`, number 19 is the one in use). `installer/art/`: Setup's side, corner and background images.
- Not in the repository: the game files (`assets/`), the recompiled code (`generated/`), the extracted and upscaled
  textures (`texturepack/`), `installer/shader_keys.bin` (it can hold the game's shader programs), `installer/pipelines.bin` and builds.
  `python -I tools/audit_repo.py` checks what git would publish.
- `tools/`: disc and XBE tools (`xiso.py`, `xbeinfo.py`, `xbedis.py`, `oovpa_scan.py`, `crashsite.py`) and
  `tools/win/env.cmd`. Textures: `jam.py` reads the game's .jam archives; `extract_textures.py` writes every texture
  in the game files to `texturepack/` (as stored, PNG previews, and `index.csv` with each one's replacement key and
  pack name); `match_dumps.py` adds what a dump of the running game shows (keys of converted BMP/TGA images, and
  the textures the game builds itself). See `texturepack/README.md`. Hi-res pack: `prepare_upscale.py` gathers one
  PNG per texture, `hr_upscale.py` (a CUDA graphics card) makes them 4x, `hr_make_dds.ps1` makes BC7 DDS. The colour
  under zero alpha is kept exactly as stored: in many of the game's textures alpha is a mask (shine, reflection) and
  that colour is drawn opaque. Character skins, held weapons and one-off environment pictures (signs, crates, reliefs,
  doors, vehicles) are recreated at 8x rather than upscaled: `hr_recreate.py --scale 8` repaints each with SDXL
  (RealVisXL V5.0 and a tile ControlNet, on a rented 24 GB GPU) in two passes, a free 4x repaint (strength 0.8) and an
  8x detail pass (0.35), holding every 2 x 2 texel block to the original's colour and keeping the layout and alpha.
  What each texture shows is in `hr_char_prompts.json` and `hr_env_prompts.json`; signs and lettering get a gentler
  repaint, and skies, water and plain glass stay 4x.
- Texture keys until the pack is complete: while a pack is installed, the game records every texture it uses that
  the pack has no image for in `textures\seen_keys.txt` beside it, with a fingerprint of the converted (BMP/TGA)
  ones, and writes the list into each start's log as `[TEX-KEY] HRT1` lines. `python -I tools/merge_texture_keys.py
  <logs or seen_keys.txt>` matches them to the extracted images still without a key, fills in `texturepack/index.csv`,
  and moves their upscaled DDS from `texturepack/hires/pending/` into `texturepack/hires/pack/` under the name the game
  looks for; it lists the keys no extracted image matches (those need a dump).

## Debugging

- Shaders, as in Halo 2 Insignia's builder: every shader the game needs is recorded as a key (what it is generated
  from) in `shader_keys_local.bin` beside the exe, and compiled shaders are kept in `shaders.cache`. At each start the
  game builds every key in the shipped `shader_keys.bin` and its own list that the cache lacks, on up to 8 threads;
  with 20 or more to build it waits behind a "PREPARING SHADERS" panel (about a second for 235). Without this, a
  level's first seconds froze compiling (an in-engine cutscene's picture then trailed its sound). The log lists this
  PC's keys the shipped list lacks as `[SHADER-KEY] HRK1` lines, and players who said yes to sharing post them to the
  project's Google Form (`src/common/shader_share.cpp`); `python -I scripts/merge_shader_keys.py <logs,
  shader_keys_local.bin, the form's responses .csv or published CSV link>` adds them to `installer/shader_keys.bin`
  for the next release. `python -I scripts/publish_shader_keys.py <the same>` also uploads the grown list to the
  `shader-keys` release, which the game fetches at each start into `shader_keys_online.bin` when the player said yes
  to sharing (players get the new shaders without a new release; anyone can also download it there by hand).
- Pipelines (Linux and Android): a phone's driver takes up to 30 ms to build one, so each the game draws with is kept in
  `pipelines_local.bin` and built in the background at the next start, with those in the shipped `pipelines.bin`.
  They are shared, merged (`scripts/merge_pipelines.py`) and published with the shader keys.
- `XBE_CAPTURE_DIR=<dir>`: F3 saves the next frame's draws and targets there (`final.bmp` is what the game drew). F3
  also writes every guest thread's registers and stack to the log.
- `Config.exe --shot <file.bmp> [controls]` draws its window to a BMP without showing it.
- `XBE_D3D11_DEBUG=1`: the D3D11 debug layer (needs the Graphics Tools optional feature).
- `XBE_PERF=1`: per-second frame statistics, debug builds only (release builds drop info lines; hooks should log with
  `LOGR`).
- `python -I tools/crashsite.py out/build/release/CrashDumps/<dump>.dmp` with the exe names the guest function a crash
  happened in.
- `python -I sdk/tools/symbols/xbe2pe.py config/game.toml redeemer.exe` writes a flat PE with the symbols as exports,
  for Ghidra or `llvm-objdump`.
