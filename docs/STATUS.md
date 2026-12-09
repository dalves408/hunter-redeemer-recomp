# Status and handoff

Last updated 2026-11-29.

## Where it stands

**Playable into the first level on Direct3D 11**, as one exe, with an Inno Setup installer and a Recomp Launcher
ZIP (README, Shipping), RedCard-style Esc / F1 menus and SMAA Ultra. It boots, plays the intro movies (Bink), shows the main menu,
reaches character select with New Game, loads the warehouse level, and plays with the keyboard: combat, HUD, blood,
lighting, fire and light shafts all render. Tested on an AMD Radeon 680M (D3D feature level 11.0). It ran for minutes
without errors, but only the first level has been tried.

The quickest way to see what the renderer drew: set `XBE_CAPTURE_DIR`, press F3, and look at `final.bmp` and
`frame.txt` in the capture folder. Screen-capture tools may show only the desktop, because the window is a flip-model
swap chain.

## The given project (`../redeemer-xbe-recomp`)

| Part | Works for Redeemer? |
|---|---|
| `sdk/` (Xbox XBE Recomp) | **Yes.** It's the base of this project and the newest copy on this machine. The differences are this project's changes, listed below. |
| `config/game.toml`, `config/xdk/4361/` | **No.** They belong to the first game (title `56550007`, XDK 4361). None of its 156 addresses matches Redeemer, and its D3D and DirectSound addresses land in Redeemer's own game code. |
| `tools/*.py` | **Yes.** Copied into `tools/`. |
| `src/` | Template placeholders, rewritten. |

The other recomp projects under `C:\Recomp` use their own frameworks and have nothing for XDK 5558 or this SDK's
renderer.

## Changes to the SDK

- One executable: `cpu/x86_ops.h` and `cpu/dispatch.cpp` gain `XBE_STATIC_GAME_CODE`, and `cmake/XbeRecomp.cmake`
  compiles the recompiled code (freestanding, as the DLL was) into `HunterRedeemer.exe`. There is no game code DLL,
  no compiler copied beside the build, and `app/game_code.cpp` never builds anything on the player's PC. The C runtime
  is linked in (`CMakeLists.txt`), so the exe needs only DLLs that come with Windows 10/11.
- `runtime/gpu/d3d11.cpp`, `runtime/gpu/ext.h`: the Direct3D 11 renderer, a port of the D3D12 one (removed).
- `runtime/gpu/smaa.cpp` and `external/smaa`: SMAA 1x, Ultra preset, on the presented frame (ported from
  AutoModellista's `am_smaa.c`; the reference SMAA, MIT). `anti_aliasing = "smaa_ultra"` in `settings.toml`.
- `GameInfo::four_by_three`: the console reports a 4:3 TV and the frame is always shown 4:3 with bars, never stretched
  (Redeemer draws 4:3 only).
- `GameInfo::present` (called at each Swap on the game's thread), `audio::SetMuted`, `input::SetBlocked` and
  `input::PollRaw`: what the Esc / F1 menus (`src/common/overlay.cpp`) need to pause, mute and navigate.
- `runtime/core/input.cpp`: keyboard as controller 1 beside SDL3 gamepads; a key held at least 60 ms counts, so short
  taps register. Esc and F1 belong to the menus (B is Q or Backspace, Back is Tab). `runtime/app/settings.cpp`: the
  `keyboard` and `anti_aliasing` settings.
- `runtime/app/main.cpp`: F3's thread dump logs 512 stack words, enough to reach the frame loop.
- `xdk/5558/`: the XDK 5558 layout (checked against Redeemer, see its header) and signatures seeded from 5849.

## Config (`config/game.toml`)

`xbe_symbols` with the 5849 signatures found 155 of 243 functions and 12 of 12 data. Added by hand, each with its
evidence in the file:

- 20 DirectSound entries, by interface order: AddRef, SetPitch, SetLFO, the cone, mode and notification setters,
  CreateSoundStream, SetAllParameters, the stream thunks and GetSampleTime.
- `D3DDevice_SetPalette` (menu font palettes), `D3DDevice_RunPushBuffer` (level geometry), `D3DDevice_Reset`,
  `D3D_KickOffAndWaitForIdle`, `D3D_BlockOnResource`.

## Fixed on the way

1. Divide by zero at `0x1BA80D`: added `CDevice_MultiSampleType = 0x196C` to the 5558 layout.
2. Bad-disc exit to the dashboard: `assets/` needs the whole extracted disc.
3. Crash in `IDirectSoundBuffer_AddRef`: it and 19 other DirectSound entries are now mapped.
4. Menu text on black boxes: `D3DDevice_SetPalette` is now mapped, so P8 textures get their palette.
5. Crash entering the level: `D3DDevice_RunPushBuffer` ran library code against device state the host doesn't
   keep; now mapped along with Reset and the wait helpers.

A false lead to avoid: release builds drop `LOGI` and `LOGW` lines, including the `XBE_PERF` statistics. Log from hooks
with `LOGR` or `LOGE`.

## Next

- Play further: other levels, co-op (controllers 2 to 4), save and load (`hdd/`), the options and special-features
  menus. Map any crash with `tools/crashsite.py` and the D3D listing method below.
- The remaining unmapped D3D entries the game calls directly were triaged as safe library code on guest memory (lock
  wrappers, allocation, getters, `D3DERR` stubs). Watch for these if anything misbehaves: `0x2538F0` (resource
  helper, 13 callers) and `0x250BC0` (reads `device + 0x980`).
- Remappable keys. (Mouse aiming at the cursor is in: src/common/mouse_aim.cpp.)
- XDK 5558 DSOUND, XPP and vblank layout keys are still 5849's.
- Real icon art for `resources/hunter_redeemer.ico` (a placeholder monogram now), and the Redump dump entry
  (`dumps`) and GitHub `repo` for `recomplauncher.json` once the release repository exists.
- Test the Recomp Launcher ZIP in the launcher itself (Settings > Developers > Add a build). The installer was tested
  end to end (silent install from the ISO, run, uninstall); the ZIP's manifest validates against the schema.

## Finding unmapped XDK calls

Find the direct calls from game code into the D3D section (`0x24E080` to `0x2623F0`) that `config/game.toml` doesn't
name: disassemble with `xbe2pe.py` and `llvm-objdump`, then compare the targets with `[symbols]`. Then check each
target's code against the XDK function it should be.
