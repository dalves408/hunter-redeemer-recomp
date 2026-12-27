#include "app/app.h"

#include <algorithm>
#include <cmath>
#include <toml++/toml.hpp>

// src/common/overlay.cpp: the Esc and F1 menus
namespace overlay {
bool Message(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result);
void Present();
int Typing();
void Init();
}  // namespace overlay

// src/common/test_pad.cpp: XBE_PAD_SCRIPT, controller 1 from a script for testing
#include "core/input.h"
#include "core/log.h"
#include "dlc.h"
#include "prompts.h"
#include "touch_pad.h"
namespace testpad {
void Pad(int port, input::Pad& p);
}  // namespace testpad

// src/common/mouse_aim.cpp: the right stick toward the mouse cursor while the mouse is in use
namespace mouseaim {
void Apply(int port, input::Pad& p);
void Window(void* hwnd);
bool Message(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result);
}  // namespace mouseaim

static bool MessageHook(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result) {
    return mouseaim::Message(hwnd, msg, wp, lp, result) || overlay::Message(hwnd, msg, wp, lp, result);
}


static void PadHook(int port, input::Pad& p) {
    touchpad::Apply(port, p);
    testpad::Pad(port, p);
    mouseaim::Apply(port, p);
}

//   aim_assist = 0.7      how far from the aim a shot is pulled onto an enemy, as a share of the game's own: 1 the game's,
//                         0 none, shots go exactly where the hunter aims (src/game/hooks.cpp); F1 CONTROLS, in tenths
// kept in the settings file only while set (no menu shows it):
//   one_hit_kills = true  for testing, only in builds made with scripts\build.ps1 -Testing: every monster that appears
//                         after it is set dies in one hit (src/game/hooks.cpp)
namespace hunter {
#ifdef HR_TESTING
bool g_one_hit_kills = false;
#endif
float g_aim_assist = 0.7f;
}

static void LoadMore(const void* table) {
    const auto& t = *static_cast<const toml::table*>(table);
#ifdef HR_TESTING
    hunter::g_one_hit_kills = t["one_hit_kills"].value_or(false);
#endif
    touchpad::g_on = t["touch_controls"].value_or(true);  // Android only
    hunter::g_aim_assist = std::clamp(t["aim_assist"].value_or(0.7f), 0.0f, 1.0f);
}

static void SaveMore(void* table) {
    auto& t = *static_cast<toml::table*>(table);
#ifdef HR_TESTING
    if (hunter::g_one_hit_kills) t.insert_or_assign("one_hit_kills", true);
#endif
#ifdef __ANDROID__
    t.insert_or_assign("touch_controls", touchpad::g_on);
#endif
    t.insert_or_assign("aim_assist", double(std::lround(hunter::g_aim_assist * 10)) / 10);
}

static void Init() {
    if (app::Instance() <= 1) {
        std::vector<std::string> notes;
        dlc::Organize(app::ExeDir(), notes);
        for (const std::string& n : notes) LOGR("%s", n.c_str());
    }
    overlay::Init();
}

// what the runtime asks of the game; strings must be set, hooks may stay null
const app::GameInfo app::kGame = {
    .title = L"Hunter: The Reckoning - Redeemer",  // window and splash
    .short_title = L"Hunter: Redeemer",             // message boxes
    .name = L"HunterRedeemer",                      // window classes, crash dumps, handover event
    .log = "hunter_redeemer",                       // log file prefix
    .settings = "settings.toml",                    // settings file beside the exe
    .splash = L"splash",                            // optional splash.png or splash.bmp beside the exe
    .missing = L"The game files were not found.",
    .images = {{"default.xbe", "HunterRedeemer"}},  // each recompiled xbe and its exe, for title launches
    .options = {},                                  // game settings kept in the settings file
    .load = LoadMore,                               // reads more from the settings file's toml::table
    .save = SaveMore,                               // writes more into it
    .init = Init,                                   // after the settings load, before the window and boot
    .loaded = nullptr,                              // image in memory, before its entry point runs
    .window = mouseaim::Window,                     // the game window is up: the game's own cursor
    .message = MessageHook,                         // window messages first; true takes one (the cursor, Esc, F1)
    .ui = nullptr,                                  // ImGui drawing each frame
    .pad = PadHook,                                 // changes a polled pad: XBE_PAD_SCRIPT, mouse aiming
    .rumble = nullptr,                              // changes a rumble before it is set
    .present = overlay::Present,                    // each Swap on the title's thread: the menus pause here
    .four_by_three = true,                          // Redeemer draws 4:3 only: shown 4:3 with bars, never stretched
    .typing = overlay::Typing,                      // text is being typed: Android shows its keyboard
    .art_size = prompts::ArtSize,                   // the button prompts, as the device in use has them
    .art = prompts::Art,
    .art_now = prompts::ArtNow,
    .art_image = prompts::ArtImage,
};
