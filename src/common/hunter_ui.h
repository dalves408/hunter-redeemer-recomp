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
    int scale = 1;          // render_scale, 1 to 5 times the Xbox's 480 lines, 0 the screen's own
    bool fullscreen = true;  // display_mode fullscreen (at the desktop size), else windowed
    bool widescreen = true;  // drawn as wide as the screen (Hor+), else 4:3 with bars
    bool vsync = true;
    uint32_t fps_cap = 60;   // 30, 60, 1 (the screen's refresh), 0 (uncapped)
    bool smaa = false;       // anti_aliasing = "smaa_ultra"
    uint32_t aniso = 0;      // 0 as the game asks, 2, 4, 8, 16
    bool textures = true;    // custom_textures
    bool keyboard = true;
    int prompts = 0;         // button_prompts: 0 the device in use, 1 Xbox, 2 PlayStation, 3 Nintendo, 4 the keys
    bool rumble = true;      // vibration
    int share = -1;          // share_shaders: -1 not asked yet (the game asks at its next start), 0 off, 1 on
    int aim = 7;             // aim_assist in tenths of the game's own: 0 off to 10 the original game's
};

enum Item { kScale, kMode, kWide, kVsync, kFps, kAa, kAniso, kTextures, kKeyboard, kPrompts, kRumble, kAim, kShare, kItems };
enum Page { kVideo, kControls, kPages };
extern const char* const kPageName[kPages];
extern const std::vector<int> kPageItems[kPages];

const char* Label(int item);
int Count(int item, bool textures_installed);  // 0: nothing to choose (hi-res textures without a pack)
int Index(int item, const UiSettings& s);
std::string Text(int item, const UiSettings& s, bool textures_installed);
void Set(int item, UiSettings& s, int index);
void Step(int item, UiSettings& s, int dir, bool textures_installed);  // wraps around, but Aim assist stops at its ends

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

// The ONLINE tab's lobby and the online game's chat (from NHL Hitz Pro's): message bubbles on a light card, the
// players' cards over them, the message box under them; the pad's letter dial beside them while typing with a pad;
// the PHONE chip and its QR card. Drawn in place of the panel's rows.
struct ChatLine {
    int who = 2;        // 0 another player (left), 1 this PC (right), 2 the lobby / the game (a note)
    std::string name;   // who 0: shown over the bubble when not empty
    uint32_t color = 0; // the name's colour, 0xRRGGBB
    std::string text;
};
struct ChatSeat {
    std::string name, sub;  // name empty: an open place
    uint32_t color = 0x1F5FBF;
    bool you = false;
};
struct Chat {
    std::vector<ChatSeat> seats;  // the cards (P1..P4); none: the title instead
    bool no_open = false;         // only the cards given (the online game: no "Open" places)
    std::string title, status;
    std::vector<ChatLine> lines;  // oldest first; the newest that fit are shown
    std::string input;            // the message being typed
    bool input_sel = false;       // the message box has the cursor
    bool typing = false;          // a caret after the text
    bool dial = false;            // the pad's letter dial is up
    int dial_slice = -1;          // the slice the left stick points at, 0..7 clockwise from the top
    bool dial_caps = false;
    std::vector<std::string> words;  // up to 3: the right stick left / up / right takes one
    int phone = 0;                // the PHONE chip: 0 none, 1 shown, 2 shown with the QR card over the chat
    const unsigned char* qr = nullptr;  // qr_n * qr_n modules, 1 dark
    int qr_n = 0;
    std::string phone_url, phone_note;
    bool phone_ok = false;        // the note is good news: a green dot
};
// the dial's 8 slices, clockwise from the top: in each, the letters of the A, B, X and Y buttons
extern const char* const kDial[8];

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
    const Chat* chat = nullptr;  // set: the chat in place of the rows
    bool light = false;          // light colours (Setup's window, unless the desktop is in dark mode)
    bool strip = true;           // Kaylie and the logo at the left
    std::vector<std::string> tabs;  // the tabs' names; empty: kPageName
    RECT rect{};                 // drawn here
    RECT tab_rect[4]{};
    RECT chat_input{};           // the chat's message box and its send button, a disc as wide as the box is high
};

SIZE PanelSize(const Panel& p, int u);
void DrawPanel(Surface& s, Panel& p, int x, int y, int u);

struct Dialog {
    std::string title = "QUIT GAME";
    std::string message = "Do you want to quit?";
    std::vector<Button> buttons;  // NO, YES
    int width = 11;               // in units
    int lines = 1;                // the message's lines (more than 1: wrapped, the dialog taller)
    RECT rect{};
};

SIZE DialogSize(int u);  // the default dialog's
SIZE DialogSize(const Dialog& d, int u);
void DrawDialog(Surface& s, Dialog& d, int x, int y, int u);

// "SHARE NEW SHADERS?", asked once after the first shader build: the title, a short reason, then YES (A) on the left
// and NO (B) on the right, each a card with its button and one line, the small print under them. Nothing is focused:
// a press of A or B, or a click on a card, answers.
struct Consent {
    int hover = -1;  // the card under the mouse: 0 YES, 1 NO
    RECT rect{}, card[2]{};  // drawn here: the whole, YES, NO
    const uint32_t* icon[2] = {};  // the buttons for them, 128 x 128 BGRA; null: an Xbox pad's A and B
};
SIZE ConsentSize(int u);
void DrawConsent(Surface& s, Consent& c, int x, int y, int u);

// the chat pop-up over the game: the sender and the message on a card at the top of a w x h screen
void DrawToast(Surface& s, int w, int h, const std::string& name, const std::string& text, bool alert, RECT* drawn);

// the pixels in r made opaque (GDI leaves alpha 0), for a layered window
void Opaque(Surface& s, const RECT& r);

}  // namespace hui
