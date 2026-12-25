// Config.exe: the game's settings outside the game, in the same look and with the same choices as the in-game F1
// menu (src/common/hunter_ui.cpp). Reads and writes settings.toml beside it, the file HunterRedeemer.exe uses; PLAY
// saves and starts the game.
//
//   Keyboard  Up/Down choose (the tabs above the first row, the buttons below the last), Left/Right change, Tab or
//             Page Up/Down switch tabs, Enter confirms, Esc closes
//   Mouse     point to choose, click a setting (or its < >) to change it, right-click steps back, the wheel moves
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>

#include <toml++/toml.hpp>

#include "../common/hunter_ui.h"

namespace {

namespace fs = std::filesystem;
using hui::kControls;
using hui::kPages;
using hui::kVideo;

constexpr wchar_t kGameExe[] = L"HunterRedeemer.exe";
constexpr int kSlots = 8;
enum Btn { kPlay, kSave, kDefaults, kClose, kButtons };
const char* const kButtonText[kButtons] = {"PLAY", "SAVE", "DEFAULTS", "CLOSE"};

HWND g_wnd = nullptr;
hui::UiSettings g_set, g_saved;
int g_page = kVideo;
int g_sel = 0;   // -1 the tabs, 0.. a row, Rows() the buttons
int g_btn = kPlay;
int g_hover_btn = -1;
std::string g_status;
bool g_status_alert = false;
hui::Panel g_panel;  // as last drawn, for the mouse
int g_unit = 36;

fs::path ExeDir() {
    wchar_t buf[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return fs::path(std::wstring(buf, n)).parent_path();
}
fs::path SettingsFile() { return ExeDir() / "settings.toml"; }

bool TexturesInstalled() {
    std::error_code ec;
    return fs::is_directory(ExeDir() / "textures" / "replacement", ec);
}

// settings.toml as the game reads it (sdk/runtime/app/settings.cpp); keys this program does not show are kept
toml::table ReadTable() {
    try {
        return toml::parse_file(SettingsFile().string());
    } catch (...) {
        return {};
    }
}

hui::UiSettings Load() {
    toml::table t = ReadTable();
    hui::UiSettings s;
    s.fullscreen = t["display_mode"].value_or(std::string("fullscreen")) != "windowed";
    s.scale = std::clamp(int(t["render_scale"].value_or(int64_t(1))), 0, 5);
    s.widescreen = t["widescreen"].value_or(true);
    s.vsync = t["vsync"].value_or(true);
    s.fps_cap = uint32_t(t["fps_cap"].value_or(int64_t(60)));
    s.smaa = t["anti_aliasing"].value_or(std::string("off")) == "smaa_ultra";
    s.aniso = uint32_t(t["anisotropic_filtering"].value_or(int64_t(0)));
    s.textures = t["custom_textures"].value_or(true);
    s.keyboard = t["keyboard"].value_or(true);
    s.rumble = t["vibration"].value_or(true);
    s.prompts = std::clamp(int(t["button_prompts"].value_or(int64_t(0))), 0, 4);
    if (auto share = t["share_shaders"].value<bool>()) s.share = *share ? 1 : 0;
    s.aim = int(std::lround(std::clamp(t["aim_assist"].value_or(0.7), 0.0, 1.0) * 10));
    return s;
}

bool Save(const hui::UiSettings& s) {
    toml::table t = ReadTable();
    t.insert_or_assign("display_mode", s.fullscreen ? "fullscreen" : "windowed");
    t.insert_or_assign("render_scale", int64_t(s.scale));
    t.insert_or_assign("widescreen", s.widescreen);
    t.insert_or_assign("vsync", s.vsync);
    t.insert_or_assign("fps_cap", int64_t(s.fps_cap));
    t.insert_or_assign("anti_aliasing", s.smaa ? "smaa_ultra" : "off");
    t.insert_or_assign("anisotropic_filtering", int64_t(s.aniso));
    t.insert_or_assign("custom_textures", s.textures);
    t.insert_or_assign("keyboard", s.keyboard);
    t.insert_or_assign("vibration", s.rumble);
    t.insert_or_assign("button_prompts", int64_t(s.prompts));
    t.insert_or_assign("aim_assist", double(s.aim) / 10);
    if (s.share >= 0) t.insert_or_assign("share_shaders", s.share == 1);
    else t.erase("share_shaders");  // not asked yet: the game asks at its next start
    fs::path tmp = SettingsFile();
    tmp += L".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out << t << "\n";
        if (!out) return false;
    }
    return MoveFileExW(tmp.c_str(), SettingsFile().c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

bool Dirty() {
    const hui::UiSettings &a = g_set, &b = g_saved;
    return a.scale != b.scale || a.fullscreen != b.fullscreen || a.widescreen != b.widescreen || a.vsync != b.vsync ||
           a.fps_cap != b.fps_cap ||
           a.smaa != b.smaa || a.aniso != b.aniso || a.textures != b.textures || a.keyboard != b.keyboard ||
           a.prompts != b.prompts || a.rumble != b.rumble || a.aim != b.aim || a.share != b.share;
}

const std::vector<int>& Items() { return hui::kPageItems[g_page]; }
int Rows() { return int(Items().size()); }
bool Disabled(int item) { return item == hui::kTextures && !TexturesInstalled(); }

void Status(std::string text, bool alert = false) {
    g_status = std::move(text);
    g_status_alert = alert;
}

void Redraw() { InvalidateRect(g_wnd, nullptr, FALSE); }

void SetPage(int page) {
    g_page = (page + kPages) % kPages;
    if (g_sel >= 0 && g_sel < Rows() + 1) g_sel = std::min(g_sel, Rows());  // the buttons stay the buttons
    if (g_sel > Rows()) g_sel = Rows();
    Redraw();
}

void Step(int row, int dir) {
    int item = Items()[row];
    if (Disabled(item)) return;
    hui::Step(item, g_set, dir, TexturesInstalled());
    Status("");
    Redraw();
}

void Play() {
    if (!Save(g_set)) {
        Status("Could not write settings.toml beside Config.exe.", true);
        Redraw();
        return;
    }
    fs::path exe = ExeDir() / kGameExe;
    std::wstring cmd = L"\"" + exe.wstring() + L"\"";
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, ExeDir().c_str(), &si, &pi)) {
        Status("HunterRedeemer.exe was not found beside Config.exe.", true);
        g_saved = g_set;
        Redraw();
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    DestroyWindow(g_wnd);
}

void Press(int b) {
    switch (b) {
        case kPlay: Play(); return;
        case kSave:
            if (Save(g_set)) {
                g_saved = g_set;
                Status("Saved.");
            } else {
                Status("Could not write settings.toml beside Config.exe.", true);
            }
            break;
        case kDefaults:
            g_set = hui::UiSettings{};
            Status("Defaults set. SAVE or PLAY keeps them.", true);
            break;
        case kClose: DestroyWindow(g_wnd); return;
    }
    Redraw();
}

void Move(int dir) {
    int n = Rows() + 2;  // the tabs, the rows, the buttons
    int i = g_sel + 1;
    do i = (i + dir + n) % n;
    while (i >= 1 && i <= Rows() && Disabled(Items()[i - 1]));
    g_sel = i - 1;
    Redraw();
}

void Key(WPARAM w) {
    bool on_buttons = g_sel == Rows();
    switch (w) {
        case VK_ESCAPE: DestroyWindow(g_wnd); return;
        case VK_UP: Move(-1); return;
        case VK_DOWN: Move(+1); return;
        case VK_TAB: SetPage(g_page + (GetKeyState(VK_SHIFT) < 0 ? -1 : 1)); return;
        case VK_NEXT: SetPage(g_page + 1); return;
        case VK_PRIOR: SetPage(g_page - 1); return;
        case VK_LEFT:
        case VK_RIGHT: {
            int dir = w == VK_LEFT ? -1 : 1;
            if (g_sel < 0) SetPage(g_page + dir);
            else if (on_buttons) g_btn = (g_btn + dir + kButtons) % kButtons, Redraw();
            else Step(g_sel, dir);
            return;
        }
        case VK_RETURN:
        case VK_SPACE:
            if (g_sel < 0) SetPage(g_page + 1);
            else if (on_buttons) Press(g_btn);
            else Step(g_sel, 1);
            return;
    }
}

void BuildPanel(hui::Panel& p) {
    p = {};
    p.tab = g_page;
    p.tab_focus = g_sel < 0;
    p.slots = kSlots;
    bool tex = TexturesInstalled();
    int slot = 0;
    for (int item : Items()) {
        hui::Row r;
        r.label = hui::Label(item);
        r.value = hui::Text(item, g_set, tex);
        r.arrows = hui::Count(item, tex) > 0;
        r.disabled = Disabled(item);
        r.slot = slot;
        r.selected = slot == g_sel;
        p.rows.push_back(r);
        slot++;
    }
    if (g_page == kControls) {
        p.keys_slot = int(hui::kPageItems[hui::kControls].size());  // under the settings rows
        p.keys_on = g_set.keyboard;
    }
    for (int b = 0; b < kButtons; b++) {
        hui::Button bt;
        bt.label = kButtonText[b];
        bt.primary = b == kPlay;
        bt.focused = g_sel == Rows() && b == g_btn;
        bt.hover = b == g_hover_btn;
        p.buttons.push_back(bt);
    }
    if (!g_status.empty()) {
        p.hint = g_status;
        p.hint_alert = g_status_alert;
    } else if (Dirty()) {
        p.hint = "Changed: SAVE keeps the changes, PLAY saves them and starts the game.";
        p.hint_alert = true;
    } else {
        p.hint = "The same settings as the F1 menu in the game. Arrows or the mouse change them; Tab switches tabs.";
    }
}

void Paint(HDC dc) {
    RECT cr;
    GetClientRect(g_wnd, &cr);
    int w = cr.right, h = cr.bottom;
    if (w <= 0 || h <= 0) return;
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(bi.bmiHeader), w, -h, 1, 32, BI_RGB};
    void* bits = nullptr;
    HDC mdc = CreateCompatibleDC(dc);
    HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bm || !bits) {
        if (bm) DeleteObject(bm);
        DeleteDC(mdc);
        return;
    }
    HGDIOBJ old = SelectObject(mdc, bm);
    hui::Surface s{mdc, static_cast<uint32_t*>(bits), w, h};
    BuildPanel(g_panel);
    hui::DrawPanel(s, g_panel, 0, 0, g_unit);
    BitBlt(dc, 0, 0, w, h, mdc, 0, 0, SRCCOPY);
    SelectObject(mdc, old);
    DeleteObject(bm);
    DeleteDC(mdc);
}

bool In(const RECT& r, POINT p) { return PtInRect(&r, p) != 0; }

void MouseMove(POINT p) {
    int hover = -1;
    for (int b = 0; b < int(g_panel.buttons.size()); b++)
        if (In(g_panel.buttons[b].rect, p)) hover = b;
    int sel = g_sel;
    for (int r = 0; r < int(g_panel.rows.size()); r++)
        if (In(g_panel.rows[r].rect, p) && !g_panel.rows[r].disabled) sel = r;
    if (hover >= 0) {
        sel = Rows();
        g_btn = hover;
    }
    if (hover != g_hover_btn || sel != g_sel) {
        g_hover_btn = hover;
        g_sel = sel;
        Redraw();
    }
    TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, g_wnd, 0};
    TrackMouseEvent(&tme);
}

void Click(POINT p, bool right) {
    for (int t = 0; t < kPages; t++)
        if (In(g_panel.tab_rect[t], p)) {
            g_sel = -1;
            SetPage(t);
            return;
        }
    for (int b = 0; b < int(g_panel.buttons.size()); b++)
        if (In(g_panel.buttons[b].rect, p)) {
            if (!right) Press(b);
            return;
        }
    for (int r = 0; r < int(g_panel.rows.size()); r++) {
        const hui::Row& row = g_panel.rows[r];
        if (!In(row.rect, p) || row.disabled) continue;
        g_sel = r;
        Step(r, right || In(row.prev, p) ? -1 : 1);
        return;
    }
}

int Unit(UINT dpi) { return MulDiv(36, int(dpi), 96); }

void Fit(UINT dpi) {
    g_unit = Unit(dpi);
    hui::Panel p;
    BuildPanel(p);
    SIZE sz = hui::PanelSize(p, g_unit);
    RECT r{0, 0, sz.cx, sz.cy};
    DWORD style = DWORD(GetWindowLongPtrW(g_wnd, GWL_STYLE));
    AdjustWindowRectExForDpi(&r, style, FALSE, 0, dpi);
    SetWindowPos(g_wnd, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            Paint(dc);
            EndPaint(h, &ps);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            if (w == VK_F4 && m == WM_SYSKEYDOWN) break;
            Key(w);
            return 0;
        case WM_GETDLGCODE: return DLGC_WANTALLKEYS;
        case WM_MOUSEMOVE: MouseMove({GET_X_LPARAM(l), GET_Y_LPARAM(l)}); return 0;
        case WM_MOUSELEAVE:
            if (g_hover_btn >= 0) g_hover_btn = -1, Redraw();
            return 0;
        case WM_LBUTTONDOWN: Click({GET_X_LPARAM(l), GET_Y_LPARAM(l)}, false); return 0;
        case WM_RBUTTONDOWN: Click({GET_X_LPARAM(l), GET_Y_LPARAM(l)}, true); return 0;
        case WM_MOUSEWHEEL: Move(GET_WHEEL_DELTA_WPARAM(w) > 0 ? -1 : 1); return 0;
        case WM_DPICHANGED: {
            const RECT* r = reinterpret_cast<const RECT*>(l);
            SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER);
            Fit(HIWORD(w));
            return 0;
        }
        case WM_CLOSE: DestroyWindow(h); return 0;
        case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    g_set = g_saved = Load();

    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, L"IDI_ICON1");
    wc.hIconSm = wc.hIcon;
    wc.lpszClassName = L"HunterRedeemerConfig";
    RegisterClassExW(&wc);

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    g_wnd = CreateWindowExW(0, wc.lpszClassName, L"Hunter: The Reckoning - Redeemer - Settings", style, CW_USEDEFAULT,
                            CW_USEDEFAULT, 800, 600, nullptr, nullptr, inst, nullptr);
    if (!g_wnd) return 1;
    // the title bar dark, in the panel's blue
    BOOL dark = TRUE;
    DwmSetWindowAttribute(g_wnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
    COLORREF caption = RGB(20, 32, 68);
    DwmSetWindowAttribute(g_wnd, 35 /* DWMWA_CAPTION_COLOR */, &caption, sizeof(caption));
    Fit(GetDpiForWindow(g_wnd));
    // centred on the screen it opened on
    RECT wr;
    GetWindowRect(g_wnd, &wr);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(g_wnd, MONITOR_DEFAULTTONEAREST), &mi);
    SetWindowPos(g_wnd, nullptr, (mi.rcWork.left + mi.rcWork.right - (wr.right - wr.left)) / 2,
                 (mi.rcWork.top + mi.rcWork.bottom - (wr.bottom - wr.top)) / 2, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    // Config.exe --shot <file.bmp> [controls]: the panel drawn to a BMP, no window shown (for checking the look)
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc >= 3 && !wcscmp(argv[1], L"--shot")) {
        if (argc >= 4 && !wcscmp(argv[3], L"controls")) g_page = kControls;
        hui::Panel p;
        BuildPanel(p);
        SIZE sz = hui::PanelSize(p, g_unit);
        BITMAPINFO bi{};
        bi.bmiHeader = {sizeof(bi.bmiHeader), sz.cx, -sz.cy, 1, 32, BI_RGB};
        void* bits = nullptr;
        HDC sdc = GetDC(nullptr);
        HDC mdc = CreateCompatibleDC(sdc);
        HBITMAP bm = CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        HGDIOBJ old = SelectObject(mdc, bm);
        hui::Surface s{mdc, static_cast<uint32_t*>(bits), sz.cx, sz.cy};
        hui::DrawPanel(s, p, 0, 0, g_unit);
        GdiFlush();
        DWORD bytes = DWORD(sz.cx) * sz.cy * 4;
        BITMAPFILEHEADER fh{0x4D42, DWORD(sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER) + bytes), 0, 0,
                            DWORD(sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER))};
        std::ofstream out(fs::path(argv[2]), std::ios::binary);
        out.write(reinterpret_cast<const char*>(&fh), sizeof(fh));
        out.write(reinterpret_cast<const char*>(&bi.bmiHeader), sizeof(bi.bmiHeader));
        out.write(static_cast<const char*>(bits), bytes);
        SelectObject(mdc, old);
        DeleteObject(bm);
        DeleteDC(mdc);
        ReleaseDC(nullptr, sdc);
        return 0;
    }
    if (argv) LocalFree(argv);
    ShowWindow(g_wnd, show);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
