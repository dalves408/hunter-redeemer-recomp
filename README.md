<div align="center">

<img src="docs/images/hero.jpg" alt="Hunter: The Reckoning - Redeemer Recomp" width="100%">

# Hunter: The Reckoning - Redeemer Recomp

**The 2003 Xbox monster hunt, running natively on Windows, Linux, Steam Deck and Android.**

[![Latest release](https://img.shields.io/github/v/release/dalves408/hunter-redeemer-recomp?label=release&color=c1121f)](../../releases/latest)
[![Downloads](https://img.shields.io/github/downloads/dalves408/hunter-redeemer-recomp/total?color=0e1834)](../../releases)
![Windows 10 and 11](https://img.shields.io/badge/Windows-10%20%7C%2011-0e1834)
![Linux and Steam Deck](https://img.shields.io/badge/Linux-Steam%20Deck-0e1834?logo=linux&logoColor=white)
![Android 11 or newer](https://img.shields.io/badge/Android-11%2B-0e1834?logo=android&logoColor=white)
[![Join the Discord](https://img.shields.io/badge/Discord-Join%20the%20community-5865F2?logo=discord&logoColor=white)](https://discord.gg/3PEbG27wYU)

[**Download**](../../releases/latest) · [Features](#features) · [Installing](#installing) · [Online play](#online-play) · [Controls](#controls) · [Help](#help) · [Development](docs/DEVELOPMENT.md)

</div>

> [!IMPORTANT]
> **You need your own copy of the game**: the USA Xbox disc, as a disc image (`.iso`, `.xiso`) or a folder of its files.
> No game files are included. This is an unofficial fan project, not affiliated with or endorsed by the game's publishers.

This is not an emulator. The game's own Xbox program was recompiled into C++ with the
[Xbox XBE Recomp](https://github.com/TGP482/XboxXBE-Recomp) SDK, then given a modern renderer, widescreen, online play
and new controls.

| | |
|:---:|:---:|
| <img src="docs/images/streets.jpg" alt="Fighting a crowd of monsters in the street"> | <img src="docs/images/warehouse.jpg" alt="The warehouse"> |
| <img src="docs/images/forest.jpg" alt="The forest"> | <img src="docs/images/boss.jpg" alt="A boss fight"> |

<div align="center"><sub>Captured on a PC: 1920x1080, 3x render scale, SMAA, widescreen, hi-res textures.</sub></div>

## Features

### Sharper picture, same game

<img src="docs/images/compare.jpg" alt="The Xbox's picture beside the recomp with hi-res textures" width="100%">

- **Render scale** from the Xbox's own 480 lines (1x) up to 5x, or matched to your screen.
- **SMAA Ultra** anti-aliasing and anisotropic filtering.
- **30, 60, your screen's refresh rate, or uncapped**, with VSync on or off.
- **Shaders built ahead**: more than 8,000 are prepared before play, so levels don't stutter while they compile.

### Hi-res texture pack

An optional pack of 1,829 textures. Everything is upscaled 4x with its transparency, gradients and lettering kept, and the
hunters, monsters and props are repainted at 8x. It is about a 1.7 GB download, and one switch in the settings turns it off.

### True widescreen

<img src="docs/images/widescreen.jpg" alt="The same scene in 4:3 and in 16:9" width="100%">

Gameplay is drawn as wide as your screen (16:9, 16:10, 21:9) by widening the game's own cameras, so you see more at the
sides. Nothing is stretched: the health and ammo display keeps its shape, and movies and menus keep theirs.

### Online play for four, across every system

| | |
|:---:|:---:|
| <img src="docs/images/lobby.jpg" alt="The online lobby with chat"> | <img src="docs/images/online.jpg" alt="Three hunters in one online game"> |

- Up to **4 players on up to 4 devices**. Friends sitting beside you can join on the same PC.
- **Windows, Linux and Android play together.**
- A **lobby with chat**: type on a keyboard, use a controller's letter wheel, or scan a code and chat from your phone.
- Everyone plays on the host's save, and nobody's own saves are touched.

[How to host and join](#online-play)

### Linux and Steam Deck

<img src="docs/images/linux-setup.jpg" alt="Setup on Linux" width="70%">

A native Vulkan version, with no Proton needed. One AppImage is both Setup and the game: choose a folder and your disc
image, then play.

### Android, with touch controls you can arrange

<img src="docs/images/android.jpg" alt="Playing on an Android tablet with touch controls" width="70%">

Play on a phone, tablet or handheld, with a controller or on the screen. Move, resize or hide each touch control. They
disappear by themselves when a controller is connected.

### Buttons that match what you play with

<img src="docs/images/prompts.jpg" alt="Xbox, PlayStation, Nintendo and keyboard prompts" width="100%">

The game's own button pictures change to Xbox, PlayStation or Nintendo buttons, or to keyboard keys, as soon as you
switch. You can also pick one set and keep it. Controllers can be plugged in at any time, and rumble works.

### Keyboard and mouse

Move with WASD and **aim at the mouse cursor**, with a red crosshair in play. The menus take the mouse too.
**Aim assist** can be turned down or off.

### Costume packs

| | |
|:---:|:---:|
| <img src="docs/images/costumes.jpg" alt="Choosing a costume at character select"> | <img src="docs/images/extras.jpg" alt="Installing a costume pack from a zip"> |

The game's two **Xbox Live costume packs** work again. Open the settings, go to **EXTRAS** and choose
**Install DLC from a zip file**; its name doesn't matter and nothing needs signing. Then press Up or Down on a hunter at
character select. You can [make your own costumes](docs/COSTUME_GUIDE.md) too, in Blender if you like.

### Settings in the game

<img src="docs/images/settings.jpg" alt="The settings menu" width="70%">

Press **F1** (or Back + Start) at any time. The game pauses (not online), changes apply at once, and everything is saved. On Windows,
**Config.exe** has the same settings outside the game.

## Installing

| Your device | Download from the [latest release](../../releases/latest) |
|---|---|
| **Windows** 10 or 11, 64-bit | `HunterRedeemer-Setup-<version>.exe` |
| **Linux** or **Steam Deck** | `HunterRedeemer-Recomp-<version>-x86_64.AppImage` |
| **Android** 11 or newer, 64-bit ARM | `HunterRedeemer-<version>-Android-arm64.apk` |

[Recomp Launcher](https://recomplauncher.com) can also install the game and picks the right file by itself.

### Windows

1. Run `HunterRedeemer-Setup-<version>.exe`.
2. Pick a folder you can write to. The default is `C:\Games\Hunter Redeemer`; don't use Program Files, because saves and
   settings are kept beside the game.
3. Choose your disc image or game folder. Setup checks every file, then copies them.
4. Optional: tick **Install the hi-res texture pack** (about a 1.7 GB download). Run Setup again to add it later.

To update, run the newer Setup over it. Saves and settings stay.

> [!NOTE]
> Setup isn't digitally signed, so Windows or an antivirus program may warn about it. Download it only from this page's
> releases; each file has a `.sha256` checksum beside it. The zip below has the same game without an installer.

<details>
<summary><b>Without Setup (zip)</b></summary>

Unzip `HunterRedeemer-v<version>-Windows-x64.zip` into a folder you can write to, put your disc image (any name) beside
`HunterRedeemer.exe`, and start it. If it finds no copy, the game asks for your disc image or game folder and remembers
it. To add the hi-res textures, see [by hand](#hi-res-textures-by-hand) below.

</details>

### Linux and Steam Deck

One file is both Setup and the game.

1. Download `HunterRedeemer-Recomp-<version>-x86_64.AppImage`, make it executable (file properties, or `chmod +x`)
   and open it.
2. Setup suggests `~/Games/Hunter Redeemer`; choose another folder if you like. Choose your disc image (`.iso`, `.xiso`)
   or the folder with its files.
3. Optional: turn on **Hi-res textures** (about 1.7 GB download). **Menu entries** adds the game and its settings to your
   applications menu.
4. Press **INSTALL**, then **PLAY**.

On a Steam Deck, install in Desktop Mode, then add the installed `HunterRedeemer.AppImage` to Steam as a non-Steam game.
A real Steam Deck hasn't been tested yet, only a laptop at its screen size, so [tell us how it goes](../../issues).

<details>
<summary><b>Updating, options and requirements</b></summary>

That folder then holds everything: the AppImage, the game files, saves, settings and logs. Open the AppImage in it, or
the menu entry, to play. To update, open the newer AppImage and press **UPDATE**: saves, settings and game files stay. To
remove the game, delete the folder. Options: `--setup` opens Setup again, `--settings` the settings, and
`--install=<folder> --game=<disc image> [--textures] [--no-menu]` installs without a window.

It needs a graphics driver with Vulkan 1.1 and a distribution from 2022 or newer (glibc 2.35).
`HunterRedeemer-Recomp-v<version>-Linux-x64.tar.gz` is the same without an AppImage: unpack it into a folder of its own
and run `AppRun`; it has no Setup, put your disc image beside it or choose it when the game asks. The Windows version
still runs under Proton as well.

</details>

### Android

Needs Android 11 or newer, a 64-bit ARM processor, Vulkan 1.1, and up to 8 GB of free space for your disc image.

1. Copy your disc image (`.iso` or `.xiso`) to the device.
2. Open `HunterRedeemer-<version>-Android-arm64.apk` on it and let Android install it (it asks once to allow apps from
   that source).
3. Start the game and choose the disc image. It is copied into the app's folder; you can delete the first one after.

Play with a controller or the on-screen controls. The menu button, Back, or Back + Start on a controller opens the
settings. To update, install the new APK over the old one: saves and settings stay. Removing the app deletes them.

### Hi-res textures by hand

Setup on Windows and Linux adds the pack for you. For Android, or the Windows zip:

1. Download `texture-01.bin` from [textures-1](../../releases/tag/textures-1) (1.7 GB; it is a 7z archive).
2. On a PC, extract it with 7-Zip or p7zip beside the game. That gives a `textures/replacement` folder there.
3. For Android, copy the `textures` folder over USB to `Android/data/org.hunterredeemer.recomp/files`. The graphics chip
   must support BC textures, as most Snapdragon devices do.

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

## Controls

Controllers work as on the Xbox. The keyboard and mouse play as controller 1:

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

| Shortcut | |
|---|---|
| **F1**, or Back + Start | Settings |
| **F11** or **Alt+Enter** | Fullscreen or window |
| **Esc** | Quit |

## Help

<details>
<summary><b>The first start takes a while</b></summary>

The game is preparing its shaders behind a panel, which can take up to a minute. Later starts are quick.

</details>

<details>
<summary><b>What does "Share new shaders" send?</b></summary>

After the first shader build the game asks once (A yes, B no). With yes it sends the shaders
your PC builds that the game does not ship yet to the project, and downloads the project's newest shader list at each
start, so fewer players stutter; only shader data goes either way, no names, saves or PC details. With no, nothing is
sent and nothing is downloaded. Change it at any time with **Share new shaders** in F1 > CONTROLS or in Config.exe.
On Linux and Android the shader data includes which shaders are drawn together and with what drawing settings, because
a phone's graphics driver has to prepare each such pair.

</details>

<details>
<summary><b>Where are my saves?</b></summary>

On Windows and Linux they are in `hdd/E/UDATA/5655002d` in the game's folder. Uninstalling on Windows keeps them.
On Android they are inside the app, and removing the app deletes them.

</details>

<details>
<summary><b>Something went wrong</b></summary>

[Open an issue](../../issues) with the newest file from the `logs` folder in the game's folder, or ask on
[Discord](https://discord.gg/3PEbG27wYU). Say which system and version you use, and what you were doing.

</details>

## For developers

[docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) covers building, packaging, the source layout and debugging. More:
[Linux and Android](docs/LINUX_ANDROID.md) · [costume packs](docs/COSTUME_GUIDE.md) ·
[character models](docs/MODELS.md) · [status notes](docs/STATUS.md)

## Credits

- [Xbox XBE Recomp](https://github.com/TGP482/XboxXBE-Recomp), the SDK this port is built on.
- SDL3, SMAA, CORE-MATH, toml++, Dear ImGui and others; their licenses are in [sdk/THIRD_PARTY.txt](sdk/THIRD_PARTY.txt).
- *Hunter: The Reckoning - Redeemer* was made by High Voltage Software and published by Vivendi Universal Games. The
  game, its name and its art belong to their owners.
