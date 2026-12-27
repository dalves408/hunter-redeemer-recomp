# Hunter: The Reckoning - Redeemer - XBE Recomp

[![Join the Discord](https://img.shields.io/badge/Discord-Join%20the%20community-5865F2?logo=discord&logoColor=white)](https://discord.gg/3PEbG27wYU)

An unofficial native Windows, Linux and Android port of the original Xbox game *Hunter: The Reckoning - Redeemer* (Vivendi / High Voltage,
2003), made by statically recompiling its `default.xbe` to C++ with the
[Xbox XBE Recomp](https://github.com/TGP482/XboxXBE-Recomp) SDK (copied into `sdk/` and changed here).

> [!NOTE]
> No game assets are included. Players use their own copy of the game: the Xbox disc (USA), as a disc image (.iso,
> .xiso) or a folder of its files. This project is not affiliated with or endorsed by the game's publishers.

## Features

- Runs natively on Windows 10 and 11 (64-bit): one executable and its shader compiler, nothing to install, nothing
  compiled on your PC. Also on 64-bit Linux and Steam Deck, and on Android phones, tablets and handhelds (Vulkan)
- **Touch controls** on Android: move, size, show or hide each one
- **Render scale** 1x (the Xbox's 480 lines) to 5x, or the screen's own resolution, SMAA Ultra anti-aliasing, anisotropic filtering
- **True widescreen** (16:9, 16:10, 21:9): gameplay drawn wide with the game's own cameras widened, the HUD kept in
  shape; the main menu filled edge to edge; movies and menus framed without stretching
- **Frame rate** 30, 60, screen refresh or uncapped; VSync; fullscreen or a movable window (F11 or Alt+Enter)
- Gamepads through SDL3 (Xbox, PlayStation, Switch; hot plug, rumble), or keyboard and mouse (aim at the cursor; a red crosshair in play)
- **Button prompts** follow what you play with: Xbox, PlayStation or Nintendo buttons, or the keys
- **Online play** for up to 4 players on up to 4 PCs (lockstep, as on one Xbox): a lobby with chat (keyboard, a
  pad's letter wheel, or your phone), couch players on each PC, everyone plays on the host's saves; Windows, Linux and
  Android play together
- The game's **Xbox Live costume packs** load, and new ones can be made (`docs/DLC.md`, `docs/MODELS.md`: Blender import
  and export of the hunters). In the game, F1 (Back on Android) > **EXTRAS** > **Install DLC from a zip file** takes
  any zip with the packs in it. Or put a pack's folder in `hdd\E\TDATA`: the game, and Setup, move it to where it
  belongs. Nothing needs signing, and packs from any console work. Up/Down on a hunter at character select changes costume
- In-game **F1** settings and **Config.exe** outside the game, in the look of the game's own menus
- Shaders built ahead of play, so no scene stutters compiling them
- An optional **hi-res texture pack** (BC7): the game's textures upscaled 4x with their alpha, gradients and colours
  kept and text kept crisp; the hunters, monsters and props repainted at 8x

## Installing

1. Download `HunterRedeemer-Setup-<version>.exe` from [Releases](../../releases) and run it.
2. Pick a folder you can write to (the default is `C:\Games\Hunter Redeemer`; not Program Files: the game keeps its
   saves and settings beside itself).
3. Point Setup at your disc image or game folder. It checks `default.xbe` and every file, then copies them.
4. Optional: tick **Install the hi-res texture pack** (about 1.7 GB download). Later, the
   `HunterRedeemer-HiRes-Textures-<n>-Setup.exe` adds it to an installed game. Either one uses `texture-01.bin`
   from beside it instead of downloading, when it is there.

Or install it from [Recomp Launcher](https://recomplauncher.com), which uses `HunterRedeemer-v<version>-Windows-x64.zip`.

Without Setup: unzip `HunterRedeemer-v<version>-Windows-x64.zip` into a folder you can write to, put your disc image
(`.iso` or `.xiso`, any name) beside `HunterRedeemer.exe`, and start it. With no copy found, the game asks for your
disc image or game folder and remembers it (`game_path.txt`). The hi-res textures need the texture Setup.

### Linux and Steam Deck

One file is both Setup and the game.

1. Download `HunterRedeemer-Recomp-<version>-x86_64.AppImage`, make it executable (file properties, or `chmod +x`)
   and open it.
2. Setup suggests `~/Games/Hunter Redeemer`; choose another folder if you like. Choose your disc image (`.iso`, `.xiso`)
   or the folder with its files.
3. Optional: turn on **Hi-res textures** (about 1.7 GB download). **Menu entries** adds the game and its settings to your
   applications menu.
4. Press **INSTALL**, then **PLAY**.

That folder then holds everything: the AppImage, the game files, saves, settings and logs. Open the AppImage in it, or
the menu entry, to play. To update, open the newer AppImage and press **UPDATE**: saves, settings and game files stay. To
remove the game, delete the folder. Options: `--setup` opens Setup again, `--settings` the settings, and
`--install=<folder> --game=<disc image> [--textures] [--no-menu]` installs without a window.

On a Steam Deck, install in Desktop Mode, then add the installed `HunterRedeemer.AppImage` to Steam as a non-Steam game.

It needs a graphics driver with Vulkan 1.1 and a distribution from 2022 or newer (glibc 2.35).
`HunterRedeemer-Recomp-v<version>-Linux-x64.tar.gz` is the same without an AppImage: unpack it into a folder of its own
and run `AppRun`; it has no Setup, put your disc image beside it or choose it when the game asks. The Windows version
still runs under Proton as well.

### Android

Needs Android 11 or newer, a 64-bit ARM processor, Vulkan 1.1, and up to 8 GB of free space for your disc image.

1. Copy your disc image (`.iso` or `.xiso`) to the device.
2. Open `HunterRedeemer-<version>-Android-arm64.apk` on it and let Android install it (it asks once to allow apps from
   that source).
3. Start the game and choose the disc image. It is copied into the app's folder; you can delete the first one after.

Play with a controller or the on-screen controls. The menu button, Back, or Back + Start on a controller opens the
settings. To update, install the new APK over the old one: saves and settings stay. Removing the app deletes them.

### Hi-res textures on Linux and Android

On Linux, Setup installs the pack (open the AppImage with `--setup` to add it later). By hand, or on Android: download `texture-01.bin` from [textures-1](../../releases/tag/textures-1)
(1.7 GB; it is a 7z archive) and extract it with 7-Zip or p7zip beside the game, which gives `textures/replacement`
there. On Android do that on a PC and copy the `textures` folder over USB to
`Android/data/org.hunterredeemer.recomp/files`; the graphics chip must support BC textures, as most Snapdragon devices do.

Sharing new shaders: after the first shader build the game asks once (A yes, B no). With yes it sends the shaders
your PC builds that the game does not ship yet to the project, and downloads the project's newest shader list at each
start, so fewer players stutter; only shader data goes either way, no names, saves or PC details. With no, nothing is
sent and nothing is downloaded. Change it at any time with **Share new shaders** in F1 > CONTROLS or in Config.exe.
On Linux and Android the shader data includes which shaders are drawn together and with what drawing settings, because
a phone's graphics driver has to prepare each such pair.

## Online play

Press **F1** and open the **ONLINE** tab.

- **Host:** set your name and how many players sit at this PC (controllers 1 to 4), then **OPEN LOBBY**. Give your
  friends the address shown under *Your address*. When everyone is in, **START GAME**.
- **Join:** choose *Join a friend*, type the host's address (or **Search for host** on your network or
  Tailscale), then **JOIN LOBBY**.
- Everyone needs the same version of the game and the same port (UDP 47620 by default). If the *Windows Firewall*
  row says the game is blocked, choose it and press Enter. Over the internet the host forwards the port on their
  router, or everyone joins one [Tailscale](https://tailscale.com) network.
- Chat with Enter on the message box, a pad's letter wheel (A), or your phone (**PHONE** shows a QR code). The chat
  stays open in the game from the ONLINE tab, and the online game does not pause.
- Guests play on a copy of the host's saves; their own saves are never touched.

Tested with four PCs (two on a home network, two over Tailscale): every frame matched on all four.

## Technical details

| | |
|---|---|
| Title | `Hunter: Redeemer`, title ID `5655002D`, region USA, built 2003-10-08 (`Hunter_2_XBox.exe`) |
| XBE | `default.xbe`, SHA-1 `2a63ac32ed2343d4e33219b27131685f55dbd92d`, entry `0xE4260` |
| XDK | 5558 (all nine libraries), Bink linked into `.text` |
| Program | **One executable**, `HunterRedeemer.exe`: the recompiled code and the C runtime are linked in |
| Renderer | **Direct3D 11** (feature level 11.0), SMAA Ultra anti-aliasing, the game's own 4:3 shape (never stretched) |
| Input | **SDL3** gamepads (Xbox, PlayStation, Switch; hot plug, rumble), plus keyboard as controller 1 |
| Audio | XAudio2 (the SDK's DirectSound implementation) |
| Menus | **Esc** quit and **F1** settings, as in RedCard 2003 |

## Status

**1.0**: intro movies, menus, character select and play with keyboard, mouse or gamepad, online play
for 4 and the costume packs. See [docs/STATUS.md](docs/STATUS.md) for what was verified, what was fixed and what is next.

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

## Building

Requires Visual Studio 2022 (or its Build Tools) with **C++ Clang tools for Windows** and **C++ CMake tools**, Python
3, and Inno Setup 6 for the installer.

1. Put the extracted disc in `assets/`: `python -I tools/xiso.py "<image>.iso" extract assets`.
2. `.\scripts\build.ps1` builds `out\build\release\HunterRedeemer.exe` and `Config.exe`. The first build
   recompiles the XBE (`generated/game`) and compiles it into the exe.
3. `.\scripts\build_installer.ps1 -AppVersion 1.0.0` makes both packages in `installer\Output`.

The exe finds `assets/` beside it or in any folder above it. Settings are in `settings.toml`, logs in `logs\`, saves
in `hdd\E\UDATA\5655002d`, all beside the exe.

## Controls

Gamepads go through SDL3. With **Keyboard controls** on (the default), the keyboard is controller 1 while the window
has focus:

| Xbox | Keyboard / mouse |
|---|---|
| Left stick | W A S D |
| Right stick | Mouse (aims at the cursor) or arrow keys |
| A / B / X / Y | Space / Q or Backspace / E / R |
| Black / White | C / F |
| Left / right trigger | Right mouse or Left Shift / left mouse or Left Ctrl |
| D-pad | I K J L |
| Start / Back | Enter / Tab |
| Left / right stick click | Z / X or middle mouse |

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
