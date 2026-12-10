#include "app/app.h"

// src/common/overlay.cpp: the Esc and F1 menus
namespace overlay {
bool Message(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result);
void Present();
void Init();
}  // namespace overlay

// src/common/test_pad.cpp: XBE_PAD_SCRIPT, controller 1 from a script for testing
#include "core/input.h"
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
    testpad::Pad(port, p);
    mouseaim::Apply(port, p);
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
    .load = nullptr,                                // reads more from the settings file's toml::table
    .save = nullptr,                                // writes more into it
    .init = overlay::Init,                          // after the settings load, before the window and boot
    .loaded = nullptr,                              // image in memory, before its entry point runs
    .window = mouseaim::Window,                     // the game window is up: the game's own cursor
    .message = MessageHook,                         // window messages first; true takes one (the cursor, Esc, F1)
    .ui = nullptr,                                  // ImGui drawing each frame
    .pad = PadHook,                                 // changes a polled pad: XBE_PAD_SCRIPT, mouse aiming
    .rumble = nullptr,                              // changes a rumble before it is set
    .present = overlay::Present,                    // each Swap on the title's thread: the menus pause here
    .four_by_three = true,                          // Redeemer draws 4:3 only: shown 4:3 with bars, never stretched
};
