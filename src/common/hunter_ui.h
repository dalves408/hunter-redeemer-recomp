// The look shared by the in-game Esc / F1 menus (overlay.cpp) and config.exe (src/config/config.cpp): the Xbox cover's
// night blue, the HUNTER logo's fire on the titles, the Hunter glyphs from Prima's guide, and Kaylie with the logo on
// the side (resources/ui_strip.bmp, from art/make_ui.py). GDI on a 32-bit DIB: no other library.
//
// The settings both of them show are here too (Item, Text, Set), on a plain UiSettings the caller fills from its own
// copy of settings.toml.
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace hui {

// --- the settings ---------------------------------------------------------------------------------------------------

struct UiSettings {
    int scale = 1;          // render_scale, 1 to 5 times the Xbox's 480 lines
    bool fullscreen = true;  // display_mode fullscreen (at the desktop size), else windowed
    bool widescreen = true;  // drawn as wide as the screen (Hor+), else 4:3 with bars
    bool vsync = true;
    uint32_t fps_cap = 60;   // 30, 60, 1 (the screen's refresh), 0 (uncapped)
    bool smaa = false;       // anti_aliasing = "smaa_ultra"
    uint32_t aniso = 0;      // 0 as the game asks, 2, 4, 8, 16
    bool textures = true;    // custom_textures
    bool keyboard = true;
    bool rumble = true;      // vibration
};

enum Item { kScale, kMode, kWide, kVsync, kFps, kAa, kAniso, kTextures, kKeyboard, kRumble, kItems };
enum Page { kVideo, kControls, kPages };
extern const char* const kPageName[kPages];
extern const std::vector<int> kPageItems[kPages];

const char* Label(int item);
int Count(int item, bool textures_installed);  // 0: nothing to choose (hi-res textures without a pack)
int Index(int item, const UiSettings& s);
std::string Text(int item, const UiSettings& s, bool textures_installed);
void Set(int item, UiSettings& s, int index);
void Step(int item, UiSettings& s, int dir, bool textures_installed);  // wraps around

// the keyboard as controller 1 (core/input.cpp KeyboardPad): the Xbox control, then its keys
struct KeyRow {
    const char* control;
    const char* keys;
};
extern const KeyRow kKeys[];
extern const int kKeyCount;

// --- drawing --------------------------------------------------------------------------------------------------------

struct Surface {
    HDC dc;         // a memory DC with the DIB selected
    uint32_t* px;   // its BGRA pixels, top-down
    int w, h;
};

struct Row {
    std::string label, value;
    bool arrows = false;    // a setting: < value >
    bool disabled = false;
    bool selected = false;
    int slot = 0;           // row position on the panel (rows may skip slots)
    RECT rect{}, prev{}, next{};  // where it was drawn, for the mouse
};

struct Button {
    std::string label;
    bool primary = false;  // red
    bool focused = false;
    bool hover = false;
    RECT rect{};
};

struct Panel {
    std::string title = "SETTINGS";
    int tab = 0;
    bool tab_focus = false;      // the selection is on the tabs
    int slots = 10;              // the row area's height in rows, whichever tab
    std::vector<Row> rows;
    int keys_slot = -1;          // >= 0: the key list from this slot down
    bool keys_on = true;         // dimmed when keyboard play is off
    std::string hint;
    bool hint_alert = false;     // in the accent colour (unsaved changes, a question)
    std::vector<Button> buttons; // config.exe: PLAY, SAVE, ...
    bool strip = true;           // Kaylie and the logo at the left
    std::vector<std::string> tabs;  // the tabs' names; empty: kPageName
    RECT rect{};                 // drawn here
    RECT tab_rect[4]{};
};

SIZE PanelSize(const Panel& p, int u);
void DrawPanel(Surface& s, Panel& p, int x, int y, int u);

struct Dialog {
    std::string title = "QUIT GAME";
    std::string message = "Do you want to quit?";
    std::vector<Button> buttons;  // NO, YES
    RECT rect{};
};

SIZE DialogSize(int u);
void DrawDialog(Surface& s, Dialog& d, int x, int y, int u);

// the pixels in r made opaque (GDI leaves alpha 0), for a layered window
void Opaque(Surface& s, const RECT& r);

}  // namespace hui
