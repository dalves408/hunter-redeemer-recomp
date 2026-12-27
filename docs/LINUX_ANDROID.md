# Linux and Android versions: what it takes

Goal: native Linux (x86-64) and Android (arm64) builds with the same features as Windows, using SDL3 for the window, input and audio, and Vulkan for graphics. Windows keeps Direct3D 11.

## Status (2026-12-22)

**Linux runs, with the menus, and plays online with Windows.** Tested on one laptop (Nobara 44, KDE Wayland, Radeon HD 8600M with RADV). Not released.

- How it is built: `sdk/runtime/posix/` holds a small Direct3D 11 layer on Vulkan and small Win32, GDI and GDI+ layers, so the renderer, the menus and the lobby are the same source files as on Windows. HLSL goes through glslang to SPIR-V. SDL3 does the window, input and sound.
- Checked: intros, menus, first level, F1 menu, quit question, lobby, chat and phone page, keyboard, a virtual gamepad, windowed and full screen, quitting. No Vulkan validation messages.
- Speed there with the cap off, on battery: about 145 to 250 fps in the first level at 1x.
- Cross-play, both ways round, menus and combat in the first level: every compared hash equal. The version check is a hash of the sources (`sdk/cmake/build_id.cmake`), the same on each system.
- Not checked: how it sounds, a real gamepad and vibration, mouse aim, saving and continuing, the texture pack, X11, other GPUs, SteamOS, later levels, more than two PCs.
- Packages (1.0.4): `scripts/linux/package.sh <version> <build folder>` makes the AppImage and a .tar.gz of the same folder. Build on Ubuntu 22.04 (clang-15, SDL3 from source), so that it needs no glibc newer than 2.35. `scripts/linux/AppRun` picks where the saves go (`HR_HOME`: beside the AppImage); `--prepare <image> <folder>` is Recomp Launcher's setup step (`src/common/prepare.cpp`).
- Tested with the 1.0.4 packages (2026-12-26, the same laptop): the AppImage and the .tar.gz start, play the first level and keep their files beside them, `--prepare` copies all 1,008 files; a Windows host, a Windows guest and the AppImage stayed equal for 7,500 frames (combat in the first level). Leaving an online game restarts the program: `kernel::Relaunch` must keep the files open at the start, because an AppImage is unmounted when the pipe it gave its program closes.
- The 1.0.4 APK on the onn 100110027 (2026-12-26): menus, first level, settings and going away and back by touch; the same source as a debug build stayed equal with a Windows host for 4,985 frames. SDL turned the game to portrait on a tablet held upright, over the manifest's `sensorLandscape`, until `SDL_HINT_ORIENTATIONS` was set.
- All 23 levels (2026-12-26): each was started on Windows, Linux (the laptop) and Android (the onn tablet) by putting its name in the level list of a copy of the disc image, and played for about 40 s from one recording. The game's data was the same on all three frame for frame (Android against a 16:10 Windows run). The exception, also between two Windows runs: a few frames while a menu fades in, where the menus' widening factor (1.067) comes a little earlier or later, because a frame counts as a menu by what was drawn. Online the host sends that factor, so it can't differ there.
- `installer/pipelines.bin` now has the pipelines of every level (2,767). From empty caches GENLAB2 on the onn went from dips to 15 fps to almost steady 60.
- Online games started from the lobby page (search, join, START GAME, LEAVE ONLINE) between the onn (touch only) and the AppImage, each hosting once: in step, 0 differences.
- Steam Deck conditions: the AppImage in gamescope at 1280x800 with an Xbox pad on the laptop fills the screen, shows the pad's buttons and holds 60 in play. Not tested on a real Deck.
- Recomp Launcher's SDK (recomplauncher.com/sdk, checked 2026-12-26): `HunterRedeemer --prepare` (`src/common/prepare.cpp`) is the setup step on Windows and Linux. Under the launcher the Linux version keeps everything it writes in `RECOMPLAUNCHER_DATA`, caches in its `cache/`. Windows stays beside the game: moving it would leave the saves of players from 1.0.0 to 1.0.3 behind. Tested unpacked, without `APPIMAGE`, with the launcher's variables; not in the launcher itself. The APK has Android TV's launcher entry and banner. Cloud saves on Android go through the launcher's save door (`android/java/com/recomplauncher/savedoor/`, its file unchanged; `hdd/E/UDATA/5655002d` only), shared with the PC's (`android_saves_shared`). Tested on the onn: the door refuses adb; in a test build that let adb in, a Windows PC's saves went in and out unchanged and one was played.
- Setup in the AppImage (2026-12-26, `src/common/setup_linux.cpp`, after NHL Hitz Pro's but native, in the menus' look): folder, disc, texture pack, menu entries, update, `--settings`. `AppRun` sets `HR_APPIMAGE` for it; the .tar.gz and Recomp Launcher never see it. The pack is unpacked with the LZMA SDK's decoder (`src/lzma`, public domain); its address and hashes come from `installer/texture_payload.iss`. SDL needs `SDL_RENDER` for a plain window on Wayland.
- The AppImage follows the AppImage catalog's test (appimage.github.io, `code/worker.sh`): no "Linux" in its name, the same name as the repository and README, built on Ubuntu 22.04, AppStream file, update information and `.zsync`, a window without network or a graphics driver, light colours unless the desktop is dark (`Panel::light`). Recomp Launcher takes any `.AppImage` as the Linux file; the .tar.gz keeps `Linux-x64`.
- Not made: bundled fonts (it uses the system's Noto or Open Sans).

**Android: runs on a tablet (2026-12-23).** Tested on an onn 100110027 (Android 14, Mali-G57, no BC textures): set-up screen with the system's file picker, intro movies, menus, cutscene and first level at about 55 fps, going away and back, the settings menu and lobby by touch, chat with the system's keyboard, leaving an online game (the app reopens itself), and online play in sync with a Windows PC (10,800 and 7,200 frames; Windows hosting).

- Build: `scripts/build_android.sh` on Linux or WSL (NDK, SDK build tools, a JDK; no Gradle). The recompiled game code is taken from a desktop build.
- On-screen touch controls (`TouchPad.java`, `src/common/touch_pad.cpp`) act as controller 1. SETTINGS, CONTROLS turns them on or off and opens the editor: drag to move, size 50-200%, show or hide each one, opacity, "Aim stick also attacks", Reset all. The layout is kept in the app's `touch` preferences, on/off in settings.toml (`touch_controls`). They hide in the settings menu and when a controller, keyboard or mouse is used, until the screen is touched. Checked with injected touches and at 20:9, not yet with real thumbs or a camera cut-out.
- Back, the on-screen menu button, or Back + Start on a pad opens the settings menu.
- Widescreen fills the screen as on Windows, up to 32:9; checked at 16:10, 20:9 and 21:9. Movies stay 4:3, as on Windows.
- Battery and speed (2026-12-23, first level on the tablet, 60 fps cap): 2.76 to 1.55 G instructions/s and 2.34 to 2.09 G cycles/s, about 59.5 fps. What did it:
  - The swap chain is made the way the panel is mounted and one pass draws back buffer and menus to it (`kDrawsScreen` in `d3d11_vk.cpp`), so the display hardware shows it directly. Check with `dumpsys SurfaceFlinger`: the layer must say `DEVICE`, not `CLIENT`/`ROT_270`.
  - The frame's drawing is submitted before waiting for the screen's image.
  - Vertices with unreadable layouts are repacked compactly and drawn with the game's own indices; unchanged ones stay in a GPU ring (`Vertices()`; not on Windows). Uploads went from about 3 MB to 0.3 MB a frame.
  - The mixer works on runs of frames per voice. Play positions must stay exactly those of adding the rate frame by frame: the game sees them.
  - No accelerometer listener (`MainActivity.Surface`): each reading cost a camera service look-up and a log line on this tablet.
  - Tried and left out: Android's normal audio path instead of the low latency one saves about 6% of a core but adds about 75 ms of sound delay.
  - The 30 fps cap in the menu saves about another third of the cycles. The default stays 60.
- Second tablet (2026-12-23): ECOPAD A30Pro_A, Android 16, Unisoc UMS9230S, Mali-G57, 1280x800 at **55 Hz**. Alone it plays at the screen's 55 fps. Online, waiting for that screen held every player at 55, so there the game runs at 60 and the screen shows the newest frame (`ScreenTooSlow()` in `posix/window.cpp`); in sync with Windows for 7,200 frames.
- More speed (2026-12-23, first level on the ECOPAD at 55 fps): 2.57 to 2.31 G cycles/s, 1.51 to 1.31 G instructions/s. More than half the time went on waiting for memory, a fifth on waiting for code.
  - Textures and vertices that held still for 60 looks are read by an eighth each frame and whole every eighth (`Watch` in `d3d11.cpp`; not on Windows). A small write could show up to seven frames late.
  - The app is compiled with a recorded profile, `android/game.profdata`: what runs is kept together. Results do not change, so online play still matches other builds. To record it again after large changes: build with `HR_PROFILE=record`, play (the app writes `files/game.profraw` every 20 s), then `llvm-profdata merge -sparse -o android/game.profdata *.profraw` with the NDK's own tool. The current one covers the menus and the first level, alone and online; code it did not reach keeps its normal optimization.
- Phone (2026-12-23): moto g stylus 5G 2024, Android 15, Adreno 710, 2400x1080 at 60 Hz, BC textures. First level with the hi-res texture pack at render scale 2 (2134x960): 59.6 to 59.9 fps, about 630 MB of memory; 3 also holds 60 but draws more than the screen shows.
- Handheld (2026-12-24): MANGMI AIR X Pro, Android 13, Snapdragon 865 (Adreno 650), 1920x1080 at 60 Hz. First level with the hi-res pack at render scale "Match the screen" (1920x1080): 59.9 fps in all of its modes, the GPU about 35% busy at its lowest clock, about 690 MB. Battery drain while on USB (which adds about 2.4 W): Power saving with the fan off 1.0 to 1.3 W, Balanced 1.5 W, Performance 2.2 W; at 1x Balanced 1.1 W, Power saving 0.85 W. So Power saving costs no frames here. Moving the game, render and audio threads to other cores saved nothing (3.48 W as it is, 3.50 and 3.58 W otherwise; six rounds each), so nothing was changed there.
- The handheld's performance and fan switches (`mangmi.opration.mode`, `fan_mode` in the system settings) only act through the maker's own quick settings tiles; an app cannot set them. Its button layout switch is readable (`persist.vendor.mangmi.isxbox`): the button prompts follow it, also while the game runs. In Xbox mode Android's input reader swaps A/B and X/Y, so the letters the game gets are right in both.
- Handheld (2026-12-24): Retroid Pocket 5, Android 13, Snapdragon 865 (Adreno 650), 1920x1080 at 60 Hz. First level with the hi-res pack at "Match the screen": 60 fps in all of its performance modes, the GPU about 45% busy at its lowest clock in Standard, about 670 MB. Whole device, on USB with the battery full: home screen 1.0 W, Standard (fan off) 2.3 W, Performance 2.5 W, High Performance (fan on Sport) 3.3 W; 1x in Standard 2.0 W. Other cores for the game, render and audio threads: 2.09 and 2.14 W against 2.15 W, within the spread of the runs, so nothing was changed.
- Its "Controller style" is two pads: XBox is "Xbox Wireless Controller" (2022:3002), Retro "Retroid Pocket Controller" (2022:3001). The prompts go by the name. Its own input library swaps A/B and X/Y in XBox style only, so the letters the game gets are right in both. Android tells of the new pad before the old one is gone, which made it player 2: `RemovePad` now gives it the old one's place. Performance and fan (`performance_mode`, `fan_mode`) are its own quick settings tiles.
- Handheld (2026-12-25): Retroid Pocket 6, Android 13, Snapdragon 8 Gen 2 (QCS8550, Adreno 740), 1920x1080 at **120 Hz**. First level with the hi-res pack at "Match the screen": 60 fps in all eight pairs of performance and fan mode, no second below 57 in 15 minutes, the GPU 10 to 20% busy, about 715 MB. Whole device on USB, screen at 60 Hz: Standard 2.9 W (fan Off) or 3.0 W (Quiet), Performance 3.1 W (Quiet, Smart) or 3.5 W (Sport), High Performance 3.5 W (Quiet, Smart) or 3.9 W (Sport); 1x in Standard 2.9 W against 3.1 W. The modes raise the lowest clocks (GPU 401, 550, 615 MHz), and the fan at Sport costs 0.4 W. Fan off: about 60 C at the hottest sensor, no slowdown. The controller style works as on the Pocket 5.
- A game held to 60 or 30 frames asks Android for a 60 Hz screen (`MainActivity.slowScreen`): 3.14 W against 3.41 W on the Pocket 6 set to 120 Hz. With the limit at the screen's refresh rate it stays at 120 Hz and runs at 119.7 fps, 4.6 W.
- With a gamepad there at the start (a handheld's own buttons too), the touch controls stay hidden until the screen is touched.
- **Button prompts** (all systems): `src/common/prompts.cpp` replaces the game's A, B, X, Y, L and R pictures and its controller diagrams, found by texture hash, with `resources/prompts.bin` (drawn by `art/make_prompts.py`), through `GameInfo::art` in the renderer. `input::LastDevice` picks the set from the labels SDL knows for the pad used last. `XBE_PROMPTS=0..5` forces a device for testing. Not checked: with a real PlayStation or Nintendo controller.
  - Its driver takes 20 to 50 ms to build a pipeline, on the drawing thread: those were the dips (58 fps mean, lowest second 28). Pipelines are now recorded and made ahead at the next start on two idle threads (0.3 s from the driver's cache, 9 s without it), with the shipped `pipelines.bin` (682: menus and level 1) and, with sharing on, the published `pipelines_online.bin`. One in no list still costs its 20 to 50 ms the first time. `VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT` did not make them quicker.
  - Lists come from players, so each record is checked before the driver sees it (`Plausible()`); 3,000 deliberately damaged ones did no harm on the Adreno.
  - Draws without a depth buffer stay in the open render pass (`InPass()`), which saves two stores and reloads of the picture a frame.
  - Online with Windows: in sync for 7,200 frames.
- No geometry shaders on Android: Mali's compiler crashes on one. Points and the wide menus' edges are done in the vertex shader (`PointCornersHlsl`, `EdgeVertexHlsl`).
- Not checked: controllers and vibration, how the sound sounds, HTTPS through Java, starting a game from the lobby, the tablet as host, saves and Continue, later levels, camera cutouts, other GPUs (Adreno), phones. Texture packs need BC textures, which phones lack.

The rest of this file is the plan as first written.

## What already ports cleanly

- **The game code.** The recompiled game (136 MB of generated C++) is plain portable C++: guest registers in a struct, guest memory through a base pointer, x87 maths done in software with `double`. It has no x86 intrinsics or inline assembly, so it compiles for arm64 as well as x86-64. The game's own Bink video player is part of it, so videos need no extra work.
- **The renderer sits behind an interface.** `sdk/runtime/gpu/backend.h` defines `gpu::Backend` (Init, Clear, Draw, Copy, Present, Sync, Flush, SetGamma…). D3D11 is one implementation; Vulkan becomes a second one. The Xbox state tracking, texture decoding, vertex conversion and shader generation (`shaders.cpp`, `texture.cpp`, `vertex.cpp`) are shared.
- **Input** already uses SDL3 gamepads. Settings use toml++. ImGui is already in the build.
- **Memory** already has a POSIX `mmap` branch next to the Windows one.

## What has to be rewritten or replaced

Counted by Windows-specific references per file:

| Area | Files | Work |
|---|---|---|
| **Vulkan renderer** | `gpu/d3d11.cpp` (4,500 lines), `gpu/smaa.cpp`, `gpu/hlsl.cpp`, `gpu/ext.h` | The biggest job: a `gpu::Backend` in Vulkan with the same render targets, copies, readbacks, gamma, render scale, SMAA, texture replacement and background shader builds. |
| **Shader compiling** | `gpu/hlsl.cpp`, `gpu/shaders.cpp` | Today the generated HLSL goes through Microsoft's d3dcompiler. Vulkan needs SPIR-V: compile the same HLSL with glslang's HLSL front end (builds everywhere, including Android) or DXC (`-spirv`). The shader-key system (HRK1 keys, the shared list, the consent screen, the Google Form upload) carries over; only the cache holds SPIR-V and a Vulkan pipeline cache instead of DXBC. |
| **Main window and message loop** | `app/main.cpp` | A Win32 window today (ImGui's Win32 backend). Becomes an SDL3 window with ImGui's SDL3 + Vulkan backends. |
| **Overlay, splash, phone chat, menus' look** | `src/common/overlay.cpp` (1,900 lines), `hunter_ui.cpp`, `phone_chat.cpp`, `app/splash.cpp` | Drawn with GDI into layered windows today. Has to be drawn inside the game window instead (ImGui or textured quads in the renderer), keeping the same look. |
| **Config.exe** | `src/config/config.cpp` | A Win32 program. On Linux: the same settings as an SDL3 + ImGui window (or the in-game F1 menu only). On Android: an in-app settings screen. |
| **Networking** | `xdk/xnet.cpp`, `app/lobby.cpp`, `app/netplay.cpp` | Winsock to BSD sockets: mostly mechanical. |
| **Shader-key upload** | `src/common/shader_share.cpp` | WinHTTP to libcurl (Linux) or SDL/Java HTTPS (Android). |
| **Game-code loading** | `app/game_code.cpp`, `cpu/dispatch.cpp` | The prebuilt game code is a `.dll` today; becomes a `.so` (bundled in the APK on Android). |
| **Kernel layer** | `kernel/memory.cpp`, `threads.cpp`, `boot.cpp`, `disc.cpp`, `host_file.cpp`, `xboxkrnl.cpp` | Guest memory: `memfd_create`/`ASharedMemory` + `mmap` for the aliased RAM windows. Threads: pthreads with big stacks. Files: case-insensitive lookup on Linux's case-sensitive file systems. |
| **Audio** | `audio/xaudio2.cpp` (79 lines) | SDL3 audio stream. The DirectSound emulation above it is portable. |
| **Mouse aim, test pad, memory card, system info** | `src/common/mouse_aim.cpp` and others | Small Win32 calls each (cursor capture, paths, CPU and GPU name). |
| **Packaging** | `installer/`, `scripts/build_installer.ps1` | Linux: AppImage or tarball. Android: APK via Gradle + NDK with SDL3's Android activity. |

## The decisions that matter

1. **Cross-play between Windows and Linux/Android: decided yes (2026-12-22).** Online play is lockstep: every PC must compute bit-for-bit the same game. The game's maths calls (`sin`, `cos`, `atan`, `pow`, `sqrt`… in `xdk/crt_math.cpp` and the x87 emulation) go to each platform's C library, and Microsoft's, glibc's and Android's give slightly different answers. ARM compilers also fuse multiply-adds unless told not to. For cross-play, all builds (Windows too) must use one bundled maths library and `-ffp-contract=off`. Without it, Linux plays Linux and Android plays Android, but mixing would desync.
2. **Android controls.** "Same features" on a phone means a Bluetooth or USB controller works out of the box via SDL3. On-screen touch controls are extra work. Keyboard and mouse aim also work on Android when connected.
3. **Android settings and game files.** There is no Config.exe or installer: settings move into an in-app screen, and the player copies their extracted disc into the app's folder (or picks it with the system file picker).
4. **Windows renderer.** Keep D3D11 on Windows. The Vulkan backend can also be switched on in Windows builds, which lets most of it be built and tested on this PC before any Linux or Android hardware is involved.

## Suggested order

1. **Portable platform layer** (memory, threads, files, sockets, HTTP, `.so` loading, SDL3 window and audio), behind the existing interfaces. Windows keeps working the whole time.
2. **Vulkan backend**, developed and tested on Windows first, compared screen-for-screen against D3D11 with the same saves, captures and the online determinism checks.
3. **Overlay and menus redrawn inside the game window** (the GDI layered windows go), which Windows can use too.
4. **Linux build**: CMake preset, case-insensitive files, AppImage, then a test on real Linux and SteamOS (the tester from GitHub issues #1–#4 offered to help).
5. **Android build**: Gradle + NDK project around the same CMake, SDL3's Android activity, the game code built for arm64, in-app settings, app lifecycle (pause and resume), then tests on real phones and handhelds with Vulkan drivers from Adreno, Mali and others.
6. **Cross-play**: a Windows ↔ Linux ↔ Android lobby test. The shared maths itself comes earlier (below), so every build is deterministic from its first day.

## Cross-play: how

**Status (2026-12-22): done on Windows, not committed.** CORE-MATH (commit 441f0ee, MIT) is in `sdk/external/core-math`
and built as `xbe_core_math`; the game code's `std::sin`/`cos`/`tan`/`atan2`/`log2`/`exp2` (`cpu/freestanding/cmath`),
the CRT maths hooks (`xdk/crt_math.cpp`) and the aim-assist hooks (`src/game/hooks.cpp`) call it through
`cpu/det_math.h`; everything builds with `-ffp-contract=off`. On x86-64 without FMA, `__builtin_fma` goes to
`cpu/det_fma.c` (the CPU's FMA when present, else an exact software one: 180 million random and edge cases matched
the CPU's FMA bit for bit). The library gave bit-identical results through the software FMA, the run-time CPU FMA and
a native FMA build; Windows' own library differs from it in about 3% of sin results. Online test, this PC hosting and
champ joining, both on the new build: 15,660 hashes compared, 0 blips, in sync through menus and combat.


- **One maths library in every build.** Bundle a correctly rounded maths library (for example CORE-MATH, whose `sin`, `cos`, `atan`, `pow`, `exp`, `log` return the one correctly rounded answer, so they agree everywhere by definition) and route `xdk/crt_math.cpp` and the x87 emulation's transcendental instructions (`fsin`, `fcos`, `fpatan`, `fyl2x`, `f2xm1`…) through it. `sqrt`, `+ − × ÷` and conversions are already exact IEEE everywhere.
- **No fused multiply-add**: build the game code and runtime with `-ffp-contract=off` on every platform (arm64 compilers fuse by default; x86-64 without `-mfma` doesn't).
- **Do it first, on Windows.** It changes Windows results slightly, so Windows players on the old and new versions can't play together; the lobby's version check already keeps them apart. Then the existing determinism tools (`det.cpp`, the per-frame checks, `tools/det_compare.py`) prove Windows ↔ Windows still stays in sync before any port exists.
- **Check other sources of difference** while porting: anything the runtime computes for the game from host state (time, file listings order, thread timing) must already be lockstepped; Linux and Android just get the same checks.

## Rough size

| Part | Size |
|---|---|
| Platform layer | medium |
| Vulkan backend + SPIR-V shaders | large (the D3D11 backend alone is 4,500 lines) |
| Overlay and menus inside the game window | medium |
| Linux packaging and testing | small–medium |
| Android project, lifecycle, settings, testing | large |
| Cross-play maths | medium, and it touches the Windows build |

## What's needed to test

- A Linux PC or a Steam Deck (or a Linux install on one of the existing PCs).
- At least one arm64 Android device with Vulkan 1.1+, ideally a Snapdragon (Adreno) one and one Mali one, plus a controller.
