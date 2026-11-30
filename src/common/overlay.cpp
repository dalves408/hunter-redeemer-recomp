// Esc quit and F1 settings menus: GDI layered windows over the game, ported from RedCard 2003's redcard_overlay.c
// (itself from NHL Hitz Pro), drawn in the Redeemer look of hunter_ui.cpp (shared with config.exe). While one is open the game is paused (its thread waits at Swap, OverlayPresent), muted,
// and sees its controllers idle; changes apply at once and are saved to settings.toml.
//
//   Esc            "Do you want to quit?" NO / YES (Left/Right or Tab, Enter, Y/N; Esc closes)
//   F1             SETTINGS, two tabs (VIDEO, CONTROLS): Up/Down choose (up from the first row: the tabs),
//                  Left/Right change, Tab or Page Up/Down switch tabs, Enter confirms; F1 or Esc closes
//   F11, Alt+Enter fullscreen <-> windowed
//   Gamepad        Back + Start opens SETTINGS; D-pad or left stick, A confirms, B or Start closes, the triggers
//                  switch tabs
//
// Threads: the window thread owns the menus (messages and a 16 ms timer); the title's thread only waits in
// OverlayPresent and asks the window thread to open the menu when Back + Start is pressed.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <mutex>
#include <thread>

#include "app/app.h"
#include "audio/audio.h"
#include "core/input.h"
#include "core/log.h"
#include "gpu/backend.h"
#include "hunter_ui.h"

namespace overlay {

namespace {

constexpr UINT kOpenSettings = WM_APP + 40;  // posted by the title's thread: Back + Start
constexpr UINT kShowBuild = WM_APP + 41;     // posted by the title's thread: the shader builder holds the game
constexpr UINT_PTR kTimer = 0x4F56;          // the window thread's tick while a menu is open or input is held

// a row: a setting (hui::Item) or one of the menu's own actions
constexpr int kClose = 100, kQuit = 101;
constexpr int kSlots = 10;  // the panel's height in rows, whichever tab is shown
using hui::kControls;
using hui::kPages;
using hui::kVideo;

struct Entry {
    int item, slot;
};
std::vector<Entry> PageRows(int page) {
    std::vector<Entry> rows;
    int slot = 0;
    for (int item : hui::kPageItems[page]) rows.push_back({item, slot++});
    rows.push_back({kClose, kSlots - 2});  // Close menu and Quit game at the bottom of either tab
    rows.push_back({kQuit, kSlots - 1});
    return rows;
}

// window thread
HWND g_game = nullptr;
HWND g_win = nullptr;
bool g_settings = false;  // the settings menu, else the quit question
int g_q_sel = 0;           // quit: 0 No, 1 Yes
int g_page = kVideo;       // settings tab
int g_sel = 0;             // settings row on the tab, -1 the tabs
bool g_armed = false;      // Quit game pressed once
int g_cw = 0, g_ch = 0, g_ox = 0, g_oy = 0;  // the game window the menu was drawn for
bool g_unblock_wait = false;
DWORD g_unblock_t = 0;
uint16_t g_pad_prev = 0;
bool g_pad_valid = false;
DWORD g_pad_rep = 0;

// shared with the title's thread
std::atomic<bool> g_active{false};
bool g_building = false;  // window thread: the "PREPARING SHADERS" panel is up
std::mutex g_lock;
std::condition_variable g_resume;

bool TexturesInstalled() {
    std::error_code ec;
    return std::filesystem::is_directory(app::ExeDir() / "textures" / "replacement", ec);
}

hui::UiSettings Ui() {
    const app::Settings& s = app::Get();
    hui::UiSettings u;
    u.scale = int(s.render_scale);
    u.fullscreen = s.display_mode != app::DisplayMode::Windowed;
    u.widescreen = s.widescreen;
    u.vsync = s.vsync;
    u.fps_cap = s.fps_cap;
    u.smaa = s.smaa;
    u.aniso = s.aniso;
    u.textures = s.custom_textures;
    u.keyboard = s.keyboard;
    u.rumble = s.rumble;
    return u;
}

int Rows() { return int(PageRows(g_page).size()); }
int ItemAt(int row) { return PageRows(g_page)[row].item; }
bool Disabled(int item) { return item == hui::kTextures && !TexturesInstalled(); }
int Count(int item) { return item < hui::kItems ? hui::Count(item, TexturesInstalled()) : 0; }

// every change applies at once: the renderer, pacing and input read the settings each frame; the display mode is
// applied by the window thread
void Step(int item, int dir) {
    hui::UiSettings u = Ui();
    hui::Step(item, u, dir, TexturesInstalled());
    app::Settings& s = app::Get();
    switch (item) {
        case hui::kScale: s.render_scale = uint32_t(u.scale); break;
        case hui::kMode:
            s.display_mode = u.fullscreen ? app::DisplayMode::Fullscreen : app::DisplayMode::Windowed;
            app::ApplyDisplay();
            break;
        case hui::kWide: s.widescreen = u.widescreen; break;
        case hui::kVsync: s.vsync = u.vsync; break;
        case hui::kFps: s.fps_cap = u.fps_cap; break;
        case hui::kAa: s.smaa = u.smaa; break;
        case hui::kAniso: s.aniso = u.aniso; break;
        case hui::kTextures: s.custom_textures = u.textures; break;
        case hui::kKeyboard: s.keyboard = u.keyboard; break;
        case hui::kRumble:
            s.rumble = u.rumble;
            if (!u.rumble)
                for (int p = 0; p < 4; p++) input::Rumble(p, 0, 0);
            break;
    }
    app::Save();
}

LRESULT CALLBACK MenuProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCHITTEST) return HTTRANSPARENT;
    if (m == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    // the menu never takes the keyboard: if it is activated anyway (Alt+Tab, a tool), keys and focus go back to the game
    if (g_game && (m == WM_KEYDOWN || m == WM_KEYUP || m == WM_SYSKEYDOWN || m == WM_SYSKEYUP)) {
        PostMessageW(g_game, m, w, l);
        return 0;
    }
    if (g_game && m == WM_ACTIVATE && LOWORD(w) != WA_INACTIVE) {
        SetForegroundWindow(g_game);
        SetFocus(g_game);
        return 0;
    }
    return DefWindowProcA(h, m, w, l);
}

// a DIB the size of the game's client area, dimmed, for the layered window
struct Canvas {
    HDC sdc = nullptr, mdc = nullptr;
    HBITMAP bm = nullptr;
    HGDIOBJ old = nullptr;
    uint32_t* px = nullptr;
    int cw = 0, ch = 0;
    POINT o{0, 0};

    bool Begin() {
        if (!g_win || !g_game || IsIconic(g_game)) return false;
        RECT cr;
        GetClientRect(g_game, &cr);
        o = {0, 0};
        ClientToScreen(g_game, &o);
        cw = cr.right;
        ch = cr.bottom;
        if (cw <= 0 || ch <= 0) return false;
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = cw;
        bi.bmiHeader.biHeight = -ch;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        sdc = GetDC(nullptr);
        mdc = CreateCompatibleDC(sdc);
        void* bits = nullptr;
        bm = CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bm || !bits) {
            End(false);
            return false;
        }
        old = SelectObject(mdc, bm);
        px = static_cast<uint32_t*>(bits);
        for (int i = 0; i < cw * ch; i++) px[i] = 0x96000000u;
        SetBkMode(mdc, TRANSPARENT);
        return true;
    }
    void Box(const RECT& r, COLORREF c) {
        HBRUSH b = CreateSolidBrush(c);
        FillRect(mdc, &r, b);
        DeleteObject(b);
    }
    // GDI leaves alpha 0: the panel is made opaque before it goes out
    void Opaque(int x0, int y0, int x1, int y1) {
        GdiFlush();
        for (int y = std::max(y0, 0); y < std::min(y1, ch); y++)
            for (int x = std::max(x0, 0); x < std::min(x1, cw); x++) px[size_t(y) * cw + x] |= 0xFF000000u;
    }
    // XBE_MENU_SHOT=<dir>: each drawn menu also goes to <dir>\menu_<n>.bmp (the menu alone, over black), for
    // checking the menus without a screen capture
    void Snapshot() {
        static const char* dir = std::getenv("XBE_MENU_SHOT");
        static int n = 0;
        if (!dir || !*dir) return;
        char path[MAX_PATH];
        std::snprintf(path, sizeof(path), "%s\\menu_%03d.bmp", dir, n++);
        FILE* f = std::fopen(path, "wb");
        if (!f) return;
        DWORD bytes = DWORD(cw) * ch * 4;
        BITMAPFILEHEADER fh{0x4D42, DWORD(sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER) + bytes), 0, 0,
                            DWORD(sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER))};
        BITMAPINFOHEADER ih{sizeof(ih), cw, -ch, 1, 32, BI_RGB};
        std::fwrite(&fh, sizeof(fh), 1, f);
        std::fwrite(&ih, sizeof(ih), 1, f);
        std::fwrite(px, bytes, 1, f);
        std::fclose(f);
    }
    void End(bool show) {
        if (show) {
            BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
            SIZE sz{cw, ch};
            POINT p0{0, 0};
            UpdateLayeredWindow(g_win, sdc, &o, &sz, mdc, &p0, 0, &bf, ULW_ALPHA);
            g_cw = cw;
            g_ch = ch;
            g_ox = o.x;
            g_oy = o.y;
            Snapshot();
        }
        if (old) SelectObject(mdc, old);
        if (bm) DeleteObject(bm);
        if (mdc) DeleteDC(mdc);
        if (sdc) ReleaseDC(nullptr, sdc);
    }
};

hui::Surface Surf(Canvas& c) { return {c.mdc, c.px, c.cw, c.ch}; }

void DrawSettings() {
    Canvas c;
    if (!c.Begin()) return;
    hui::Panel p;
    hui::UiSettings u = Ui();
    bool tex = TexturesInstalled();
    p.tab = g_page;
    p.tab_focus = g_sel < 0;
    p.slots = kSlots;
    auto rows = PageRows(g_page);
    for (int i = 0; i < int(rows.size()); i++) {
        hui::Row r;
        int item = rows[i].item;
        r.slot = rows[i].slot;
        r.selected = i == g_sel;
        if (item == kClose) {
            r.label = "Close menu";
            r.value = "F1 / Esc";
        } else if (item == kQuit) {
            r.label = "Quit game";
            r.value = g_armed ? "Press again to quit" : "Exit to Windows";
        } else {
            r.label = hui::Label(item);
            r.value = hui::Text(item, u, tex);
            r.arrows = Count(item) > 0;
            r.disabled = Disabled(item);
        }
        p.rows.push_back(r);
    }
    if (g_page == kControls) {
        p.keys_slot = 2;
        p.keys_on = u.keyboard;
        p.hint = "Gamepads work as they are plugged in; Back + Start opens this menu. Tab or the triggers switch tabs. "
                 "F1, Esc or B closes.";
    } else {
        p.hint = "Up/Down choose, Left/Right change, Tab or the triggers switch tabs. Changes apply at once and are "
                 "saved. F1, Esc or B closes.";
    }
    // a row is 6% of the window's height, as long as the panel fits
    int unit = std::max(c.ch * 6 / 100, 20);
    SIZE sz = hui::PanelSize(p, unit);
    if (sz.cx > c.cw * 96 / 100) unit = unit * (c.cw * 96 / 100) / sz.cx;
    sz = hui::PanelSize(p, unit);
    if (sz.cy > c.ch * 96 / 100) unit = unit * (c.ch * 96 / 100) / sz.cy;
    sz = hui::PanelSize(p, unit);
    hui::Surface s = Surf(c);
    int x = (c.cw - sz.cx) / 2, y = (c.ch - sz.cy) / 2;
    hui::DrawPanel(s, p, x, y, unit);
    hui::Opaque(s, p.rect);
    c.End(true);
}

void DrawQuit() {
    if (g_settings) {
        DrawSettings();
        return;
    }
    Canvas c;
    if (!c.Begin()) return;
    int unit = std::max(c.ch * 7 / 100, 20);
    SIZE sz = hui::DialogSize(unit);
    if (sz.cx > c.cw * 9 / 10) unit = unit * (c.cw * 9 / 10) / sz.cx;
    sz = hui::DialogSize(unit);
    hui::Dialog d;
    d.buttons = {{"NO"}, {"YES"}};
    d.buttons[g_q_sel].focused = true;
    d.buttons[g_q_sel].primary = true;
    hui::Surface s = Surf(c);
    hui::DrawDialog(s, d, (c.cw - sz.cx) / 2, (c.ch - sz.cy) / 2, unit);
    hui::Opaque(s, d.rect);
    c.End(true);
}

void Quit() {
    LOGR("overlay: quit from the menu");
    logx::Flush();
    TerminateProcess(GetCurrentProcess(), 0);
}

bool MakeWindow() {
    if (!g_game) return false;
    if (!g_win) {
        WNDCLASSA wc{};
        wc.lpfnWndProc = MenuProc;
        wc.hInstance = GetModuleHandleA(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = "HunterRedeemerMenu";
        RegisterClassA(&wc);
        g_win = CreateWindowExA(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT,
                                wc.lpszClassName, "", WS_POPUP, 0, 0, 1, 1, g_game, nullptr, wc.hInstance, nullptr);
        if (!g_win) return false;
    }
    return true;
}

// "PREPARING SHADERS": the shader builder's progress, while the game waits at its first frame
void DrawBuild() {
    Canvas c;
    if (!c.Begin()) return;
    int done = 0, total = 0;
    gpu::ShaderBuildStatus(&done, &total);
    int unit = std::max(c.ch * 7 / 100, 20);
    SIZE sz = hui::DialogSize(unit);
    if (sz.cx > c.cw * 9 / 10) unit = unit * (c.cw * 9 / 10) / sz.cx;
    sz = hui::DialogSize(unit);
    hui::Dialog d;
    d.title = "PREPARING SHADERS";
    char msg[96];
    std::snprintf(msg, sizeof(msg), "%d of %d built. The game starts after.", done, total);
    d.message = msg;
    hui::Surface s = Surf(c);
    int x = (c.cw - sz.cx) / 2, y = (c.ch - sz.cy) / 2;
    hui::DrawDialog(s, d, x, y, unit);
    // a progress bar where the dialog's buttons go
    RECT bar{x + unit / 2, y + sz.cy - unit / 2 - unit / 3, x + sz.cx - unit / 2, y + sz.cy - unit / 2};
    HBRUSH back = CreateSolidBrush(RGB(30, 44, 84)), fill = CreateSolidBrush(RGB(214, 32, 38));
    FillRect(c.mdc, &bar, back);
    RECT f = bar;
    f.right = bar.left + LONG(int64_t(bar.right - bar.left) * done / std::max(total, 1));
    FillRect(c.mdc, &f, fill);
    DeleteObject(back);
    DeleteObject(fill);
    hui::Opaque(s, d.rect);
    c.End(true);
}

void Open(bool settings) {
    if (!MakeWindow()) return;
    g_settings = settings;
    g_page = kVideo;
    g_sel = 0;
    g_armed = false;
    g_q_sel = 0;
    g_pad_valid = false;
    g_unblock_wait = false;
    input::SetBlocked(true);
    audio::SetMuted(true);
    g_active = true;
    SetTimer(g_game, kTimer, 16, nullptr);
    DrawQuit();
    ShowWindow(g_win, SW_SHOWNOACTIVATE);
}

void Close() {
    if (g_active) {
        audio::SetMuted(false);
        // the game gets its controllers back once the button that closed the menu is let go
        g_unblock_wait = true;
        g_unblock_t = GetTickCount();
        {
            std::lock_guard lock(g_lock);
            g_active = false;
        }
        g_resume.notify_all();
    }
    g_settings = false;
    g_armed = false;
    if (g_win) ShowWindow(g_win, SW_HIDE);
}

void SetPage(int page) {
    g_page = (page + kPages) % kPages;
    if (g_sel >= Rows()) g_sel = Rows() - 1;
    g_armed = false;
    DrawSettings();
}

// row -1 is the tabs
void Change(int row, int dir) {
    if (row < 0) {
        SetPage(g_page + (dir < 0 ? -1 : 1));
        return;
    }
    int i = ItemAt(row);
    if (Count(i)) {
        Step(i, dir ? dir : 1);
        g_armed = false;
    } else if (dir == 0) {
        if (i == kClose) {
            Close();
            return;
        }
        if (i == kQuit) {
            if (g_armed) Quit();
            g_armed = true;
        }
    }
    DrawSettings();
}

void SettingsKey(WPARAM w, bool repeat) {
    if (w == VK_ESCAPE || w == VK_F1) {
        if (!repeat) Close();
    } else if (w == VK_UP || w == VK_DOWN) {
        // the rows, and the tabs above the first (-1)
        int n = Rows() + 1;
        do g_sel = (g_sel + 1 + (w == VK_UP ? n - 1 : 1)) % n - 1;
        while (g_sel >= 0 && Disabled(ItemAt(g_sel)));
        g_armed = false;
        DrawSettings();
    } else if (w == VK_TAB || w == VK_NEXT) {
        if (!repeat) SetPage(g_page + 1);
    } else if (w == VK_PRIOR) {
        if (!repeat) SetPage(g_page - 1);
    } else if (w == VK_LEFT) {
        Change(g_sel, -1);
    } else if (w == VK_RIGHT) {
        Change(g_sel, +1);
    } else if ((w == VK_RETURN || w == VK_SPACE) && !repeat) {
        Change(g_sel, g_sel < 0 ? +1 : 0);
    }
}

// a key while a menu is open (down only)
void MenuKey(WPARAM w, bool repeat) {
    if (g_settings) {
        SettingsKey(w, repeat);
        return;
    }
    if (w == VK_ESCAPE) {
        if (!repeat) Close();
    } else if (w == VK_LEFT || w == VK_RIGHT || w == VK_TAB || w == 'A' || w == 'D') {
        g_q_sel = (w == VK_LEFT || w == 'A') ? 0 : (w == VK_RIGHT || w == 'D') ? 1 : !g_q_sel;
        DrawQuit();
    } else if ((w == VK_RETURN || w == VK_SPACE) && !repeat) {
        if (g_q_sel) Quit();
        Close();
    } else if (w == 'Y' && !repeat) {
        Quit();
    } else if (w == 'N' && !repeat) {
        Close();
    }
}

// the first controller connected, through SDL like the game's
input::Pad AnyPad() {
    for (int port = 0; port < 4; port++) {
        input::Pad p = input::PollRaw(port);
        if (p.connected) return p;
    }
    return {};
}

// buttons as the D-pad bits, start 0x10, back 0x20, left trigger 0x400, right trigger 0x800, A 0x1000, B 0x2000;
// the left stick counts as the D-pad
uint16_t PadBits(const input::Pad& p) {
    uint16_t b = p.buttons & 0x3F;
    if (p.analog[0]) b |= 0x1000;
    if (p.analog[1]) b |= 0x2000;
    if (p.analog[6] > 96) b |= 0x400;
    if (p.analog[7] > 96) b |= 0x800;
    if (p.lx < -16000) b |= 0x4;
    if (p.lx > 16000) b |= 0x8;
    if (p.ly > 16000) b |= 0x1;
    if (p.ly < -16000) b |= 0x2;
    return b;
}

void PadMenuPoll() {
    input::Pad p = AnyPad();
    uint16_t b = p.connected ? PadBits(p) : 0;
    DWORD now = GetTickCount();
    if (!g_pad_valid) {  // what was held when the menu opened does not count
        g_pad_prev = b;
        g_pad_valid = true;
        return;
    }
    uint16_t press = b & ~g_pad_prev;
    g_pad_prev = b;
    if (press & 0x1000) MenuKey(VK_RETURN, false);
    if (press & (0x2000 | 0x10)) MenuKey(VK_ESCAPE, false);
    if (!g_active) return;
    if (g_settings && (press & 0x400)) SetPage(g_page - 1);
    if (g_settings && (press & 0x800)) SetPage(g_page + 1);
    uint16_t fire = 0;
    if (press & 0xF) {
        fire = press & 0xF;
        g_pad_rep = now + 350;
    } else if ((b & 0xF) && now >= g_pad_rep) {
        fire = b & 0xF;
        g_pad_rep = now + 110;
    }
    if (fire & 0x1) MenuKey(VK_UP, false);
    else if (fire & 0x2) MenuKey(VK_DOWN, false);
    else if (fire & 0x4) MenuKey(VK_LEFT, false);
    else if (fire & 0x8) MenuKey(VK_RIGHT, false);
}

void Tick() {
    if (g_building) {
        if (gpu::ShaderBuildStatus(nullptr, nullptr)) {
            DrawBuild();
            return;
        }
        g_building = false;
        if (g_win && !g_active) ShowWindow(g_win, SW_HIDE);
        if (!g_active && !g_unblock_wait) KillTimer(g_game, kTimer);
        return;
    }
    if (g_active) {
        if (!IsIconic(g_game)) {
            if (g_win && !IsWindowVisible(g_win)) {
                ShowWindow(g_win, SW_SHOWNOACTIVATE);
                g_cw = 0;
            }
            RECT cr;
            POINT o{0, 0};
            GetClientRect(g_game, &cr);
            ClientToScreen(g_game, &o);
            if (cr.right != g_cw || cr.bottom != g_ch || o.x != g_ox || o.y != g_oy) DrawQuit();
        }
        PadMenuPoll();
        return;
    }
    if (g_unblock_wait) {
        input::Pad p = AnyPad();
        bool idle = !p.connected || (!PadBits(p) && !(GetAsyncKeyState(VK_RETURN) & 0x8000) &&
                                     !(GetAsyncKeyState(VK_SPACE) & 0x8000));
        if (idle || GetTickCount() - g_unblock_t > 2000) {
            input::SetBlocked(false);
            g_unblock_wait = false;
        }
    }
    if (!g_unblock_wait) KillTimer(g_game, kTimer);
}

}  // namespace

// GameInfo::message, window thread: true takes the message
bool Message(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result) {
    g_game = static_cast<HWND>(hwnd);
    if (msg == WM_TIMER && wp == kTimer) {
        Tick();
        *result = 0;
        return true;
    }
    if (msg == kShowBuild) {
        if (!g_building && MakeWindow() && gpu::ShaderBuildStatus(nullptr, nullptr)) {
            g_building = true;
            SetTimer(g_game, kTimer, 100, nullptr);
            DrawBuild();
            ShowWindow(g_win, SW_SHOWNOACTIVATE);
        }
        *result = 0;
        return true;
    }
    if (msg == kOpenSettings) {
        if (!g_active) Open(true);
        *result = 0;
        return true;
    }
    if (msg != WM_KEYDOWN && msg != WM_SYSKEYDOWN && msg != WM_KEYUP && msg != WM_SYSKEYUP) return false;
    bool down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
    bool repeat = (lp & (1L << 30)) != 0;
    *result = 0;
    // F11 or Alt+Enter: fullscreen <-> windowed, saved (the F1 menu shows it)
    bool alt_enter = wp == VK_RETURN && (lp & (1L << 29));
    if (wp == VK_F11 || alt_enter) {
        if (down && !repeat) {
            app::Settings& s = app::Get();
            s.display_mode =
                s.display_mode == app::DisplayMode::Windowed ? app::DisplayMode::Fullscreen : app::DisplayMode::Windowed;
            app::ApplyDisplay();
            app::Save();
            if (g_active) DrawQuit();
        }
        return true;
    }
    if (wp == VK_F1) {
        if (down && !repeat) {
            if (!g_active) Open(true);
            else if (g_settings) Close();
        }
        return true;
    }
    if (g_active) {
        if (down) MenuKey(wp, repeat);
        return true;
    }
    if (wp == VK_ESCAPE) {
        if (down && !repeat) Open(false);
        return true;
    }
    return false;
}

// GameInfo::present, the title's thread at each Swap: Back + Start opens the menu; the game waits while one is open
void Present() {
    // the shader builder holds the game here while it builds (a first start, or a new key list)
    if (gpu::ShaderBuildStatus(nullptr, nullptr)) {
        PostMessageW(static_cast<HWND>(app::Window()), kShowBuild, 0, 0);
        audio::SetMuted(true);
        while (gpu::ShaderBuildStatus(nullptr, nullptr)) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        audio::SetMuted(false);
    }
    static uint16_t prev = 0;
    if (!g_active) {
        uint16_t b = 0;
        for (int port = 0; port < 4; port++) {
            input::Pad p = input::PollRaw(port);
            if (p.connected) {
                b = p.buttons;
                break;
            }
        }
        if ((b & 0x20) && (b & 0x10) && !(prev & 0x10)) PostMessageW(static_cast<HWND>(app::Window()), kOpenSettings, 0, 0);
        prev = b;
    }
    if (g_active) {
        std::unique_lock lock(g_lock);
        g_resume.wait(lock, [] { return !g_active.load(); });
    }
}

// GameInfo::init: RecompLauncher's Big Picture mode (RECOMPLAUNCHER_MODE=bigpicture or bigscreen) starts full screen
// whatever the setting says; the saved setting is not changed unless the player changes it in the menu
void Init() {
    const char* mode = std::getenv("RECOMPLAUNCHER_MODE");
    if (mode && (!_stricmp(mode, "bigpicture") || !_stricmp(mode, "bigscreen")) &&
        app::Get().display_mode == app::DisplayMode::Windowed) {
        LOGR("RECOMPLAUNCHER_MODE=%s: starting full screen", mode);
        app::Get().display_mode = app::DisplayMode::Fullscreen;
    }
}

}  // namespace overlay
