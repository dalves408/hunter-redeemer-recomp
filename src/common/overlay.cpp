// Esc quit and F1 settings menus: GDI layered windows over the game, ported from RedCard 2003's redcard_overlay.c
// (itself from NHL Hitz Pro), drawn in the Redeemer look of hunter_ui.cpp (shared with config.exe). While one is open the game is paused (its thread waits at Swap, OverlayPresent), muted,
// and sees its controllers idle; changes apply at once and are saved to settings.toml.
//
//   Esc            "Do you want to quit?" NO / YES (Left/Right or Tab, Enter, Y/N; Esc closes)
//   F1             SETTINGS, its tabs (VIDEO, CONTROLS, ONLINE, EXTRAS): Up/Down choose (up from the first row: the tabs),
//                  Left/Right change, Tab or Page Up/Down switch tabs, Enter confirms; F1 or Esc closes
//   F11, Alt+Enter fullscreen <-> windowed
//   Gamepad        Back + Start opens SETTINGS; D-pad or left stick, A confirms, B or Start closes, the triggers
//                  switch tabs
//   Mouse          pointing chooses a row, a click changes it (on the < > arrows: that way) or presses it, the tabs
//                  and buttons click, the wheel moves up and down, the right button closes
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
#include <windowsx.h>
#ifdef _WIN32
#include <netfw.h>
#include <shellapi.h>
#include <shobjidl.h>
#else
#include <SDL3/SDL.h>
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <chrono>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <thread>

#include "app/app.h"
#include "app/lobby.h"
#include "app/netplay.h"
#include "audio/audio.h"
#include "core/input.h"
#include "core/log.h"
#include "dlc.h"
#include "gpu/backend.h"
#include "hunter_ui.h"
#include "phone_chat.h"
#include "prompts.h"
#include "touch_pad.h"

#ifdef _WIN32
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#endif

#ifdef _WIN32
#define EXIT_TO "Exit to Windows"
#elif defined(__ANDROID__)
#define EXIT_TO "Exit to the home screen"
#else
#define EXIT_TO "Exit to the desktop"
#endif

namespace testpad {
void Pad(int port, input::Pad& p);  // src/common/test_pad.cpp
}  // namespace testpad

namespace mouseaim {  // src/common/mouse_aim.cpp
void RefreshCursor(void* hwnd);
}  // namespace mouseaim

namespace shareshaders {  // src/common/shader_share.cpp
bool ShouldAsk();
void Start();
}  // namespace shareshaders

namespace hunter {
extern float g_aim_assist;  // src/common/game_info.cpp
}  // namespace hunter

#ifdef __ANDROID__
#define MENU_KEYS "Back"
#define THIS_DEVICE "device"
#define MENU_CLOSES "Back or "
#else
#define MENU_KEYS "F1 / Esc"
#define THIS_DEVICE "PC"
#define MENU_CLOSES "F1, Esc or "
#endif

namespace overlay {

namespace {

constexpr UINT kOpenSettings = WM_APP + 40;  // posted by the title's thread: Back + Start
constexpr UINT kShowBuild = WM_APP + 41;     // posted by the title's thread: the shader builder holds the game
constexpr UINT kShowConsent = WM_APP + 42;   // posted by the title's thread: ask to share new shaders
constexpr UINT_PTR kTimer = 0x4F56;          // the window thread's tick while a menu is open or input is held
constexpr UINT_PTR kNetTimer = 0x4E54;       // online play: the lobby, the screens over the game, the chat pop-ups

// a row: a setting (hui::Item) or one of the menu's own actions
constexpr int kClose = 100, kQuit = 101;
constexpr int kTouch = 102, kTouchEdit = 103;  // Android, CONTROLS: the on-screen controls
constexpr int kDlc = 104, kDlcRestart = 105, kDlcPack = 110;  // EXTRAS: install, restart, the packs in place
constexpr int kSlots = 10;  // the panel's height in rows, whichever tab is shown
using hui::kControls;
using hui::kPages;
using hui::kVideo;

struct Entry {
    int item, slot;
};
// the ONLINE tab is the menu's own (config.exe shows the first two)
constexpr int kOnline = 2, kExtras = 3, kTabs = 4;
enum : int {
    kORole = 200, kOName, kOPlayers, kOAddr, kOPort, kOMine, kOFirewall, kOSearch, kOOpen, kOMessage, kOStart,
    kOLeaveLobby, kOBack, kOLeaveGame, kOPhone, kOSeat = 220, kOLine = 230
};
std::vector<Entry> OnlineRows();

// EXTRAS: costume packs from a .zip the player chooses. The file picker and the work are on other threads; the menu
// steps aside for the picker and draws again when g_dlc_rev moves
enum { kDlcIdle, kDlcPicking, kDlcWorking };
std::atomic<int> g_dlc{kDlcIdle}, g_dlc_rev{0};
std::atomic<bool> g_dlc_new{false};  // packs were added since the start: the game lists them at its next one
std::mutex g_dlc_lock;
std::string g_dlc_note;               // under g_dlc_lock
std::vector<std::string> g_dlc_packs;  // window thread
int g_dlc_seen = 0;                    // window thread: g_dlc_rev as drawn

std::vector<Entry> PageRows(int page) {
    if (page == kOnline) return OnlineRows();
    std::vector<Entry> rows;
    int slot = 0;
    if (page == kExtras) {
        rows.push_back({kDlc, slot++});
        if (g_dlc_new) rows.push_back({kDlcRestart, slot++});
        for (int i = 0; i < std::max(1, int(g_dlc_packs.size())) && slot < kSlots - 2; i++) rows.push_back({kDlcPack + i, slot++});
    } else {
        for (int item : hui::kPageItems[page]) rows.push_back({item, slot++});
    }
#ifdef __ANDROID__
    if (page == kControls) {
        rows.push_back({kTouch, slot++});
        rows.push_back({kTouchEdit, slot++});
    }
#endif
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

// where the menu shown now was drawn (client pixels of the game window), for the mouse
struct Hits {
    bool dialog = false;
    std::vector<std::pair<int, hui::Row>> rows;  // the row's index in PageRows, and where it went
    std::vector<std::pair<int, RECT>> buttons;   // chat buttons: the row each stands for
    RECT tabs[kTabs]{};
    RECT answers[2]{};                           // the quit question's NO and YES
} g_hits;
POINT g_mouse_last{-1, -1};

// shared with the title's thread
std::atomic<bool> g_active{false};
bool g_building = false;  // window thread: the "PREPARING SHADERS" panel is up
bool g_consent = false;   // window thread: "SHARE NEW SHADERS?" is up
int g_c_hover = -1;       // its card under the mouse: 0 YES, 1 NO; nothing is focused
std::atomic<bool> g_asking{false};  // the title's thread waits for the answer
std::mutex g_lock;
std::condition_variable g_resume;

bool TexturesInstalled() {
    std::error_code ec;
    return std::filesystem::is_directory(app::ExeDir() / "textures" / "replacement", ec);
}

}  // namespace
hui::UiSettings Ui() {  // Linux: also the settings outside the game (setup_linux.cpp)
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
    u.prompts = int(s.button_prompts);
    u.share = s.share_shaders;
    u.aim = int(std::lround(hunter::g_aim_assist * 10));
    return u;
}

namespace {
int Rows() { return int(PageRows(g_page).size()); }
int ItemAt(int row) { return PageRows(g_page)[row].item; }
bool Disabled(int item) { return item == hui::kTextures && !TexturesInstalled(); }
int Count(int item) { return item < hui::kItems ? hui::Count(item, TexturesInstalled()) : 0; }

// every change applies at once: the renderer, pacing and input read the settings each frame; the display mode is
// applied by the window thread
}  // namespace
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
        case hui::kPrompts: s.button_prompts = uint32_t(u.prompts); break;
        case hui::kRumble:
            s.rumble = u.rumble;
            if (!u.rumble)
                for (int p = 0; p < 4; p++) input::Rumble(p, 0, 0);
            break;
        case hui::kAim:
            hunter::g_aim_assist = float(u.aim) / 10;
            LOGR("overlay: aim assist %d%%", u.aim * 10);
            break;
        case hui::kShare:
            s.share_shaders = u.share;
            LOGR("overlay: share new shaders %s", u.share == 1 ? "on" : "off");
            break;
    }
    app::Save();
}
namespace {

#ifdef _WIN32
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
#endif

void DlcDone(int state, const std::string& note) {
    {
        std::lock_guard lock(g_dlc_lock);
        g_dlc_note = note;
    }
    if (!note.empty()) LOGR("costume packs: %s", note.c_str());
    g_dlc = state;
    g_dlc_rev++;
}

constexpr size_t kZipMost = 512u << 20;
const char* const kZipBig = "That file is too big to be a costume pack.";
const char* const kZipUnread = "That file could not be read.";

void DlcInstall(const std::vector<uint8_t>& zip) {
    dlc::Result r = dlc::InstallZip(zip, app::ExeDir());
    if (r.added) g_dlc_new = true;
    DlcDone(kDlcIdle, r.message);
}

// window thread
void DlcPick() {
    if (g_dlc != kDlcIdle) return;
    DlcDone(kDlcPicking, "");
#ifdef _WIN32
    std::thread([game = g_game] {
        HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        std::filesystem::path path;
        IFileOpenDialog* dlg = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
            DWORD opts = 0;
            dlg->GetOptions(&opts);
            dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_FILEMUSTEXIST | FOS_NOCHANGEDIR);
            COMDLG_FILTERSPEC types[] = {{L"Zip files (*.zip)", L"*.zip"}, {L"All files", L"*.*"}};
            dlg->SetFileTypes(2, types);
            dlg->SetTitle(L"The zip with the costume packs");
            IShellItem* item = nullptr;
            if (SUCCEEDED(dlg->Show(game)) && SUCCEEDED(dlg->GetResult(&item))) {
                PWSTR name = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &name))) {
                    path = name;
                    CoTaskMemFree(name);
                }
                item->Release();
            }
            dlg->Release();
        }
        if (SUCCEEDED(co)) CoUninitialize();
        if (path.empty()) return DlcDone(kDlcIdle, "");
        DlcDone(kDlcWorking, "");
        std::error_code ec;
        uintmax_t size = std::filesystem::file_size(path, ec);
        if (ec) return DlcDone(kDlcIdle, kZipUnread);
        if (size > kZipMost) return DlcDone(kDlcIdle, kZipBig);
        std::vector<uint8_t> zip(size_t(size), 0);
        std::ifstream f(path, std::ios::binary);
        if (!f.read(reinterpret_cast<char*>(zip.data()), std::streamsize(size))) return DlcDone(kDlcIdle, kZipUnread);
        DlcInstall(zip);
    }).detach();
#else
    static const SDL_DialogFileFilter kinds[] = {{"Zip files", "zip"}, {"All files", "*"}};
    SDL_ShowOpenFileDialog([](void*, const char* const* files, int) {
        if (!files)
            return DlcDone(kDlcIdle, "This " THIS_DEVICE " has no file picker. Unpack the zip into the game's hdd/E/TDATA folder "
                                     "instead and start the game again.");
        if (!*files) return DlcDone(kDlcIdle, "");
        DlcDone(kDlcWorking, "");
        std::thread([path = std::string(*files)] {
            SDL_IOStream* f = SDL_IOFromFile(path.c_str(), "rb");  // Android: a content:// address
            if (!f) return DlcDone(kDlcIdle, kZipUnread);
            std::vector<uint8_t> zip;
            size_t have = 0;
            while (have <= kZipMost) {
                zip.resize(have + (4 << 20));
                size_t got = SDL_ReadIO(f, zip.data() + have, zip.size() - have);
                if (!got) break;
                have += got;
            }
            bool bad = SDL_GetIOStatus(f) == SDL_IO_STATUS_ERROR;
            SDL_CloseIO(f);
            zip.resize(have);
            if (bad) return DlcDone(kDlcIdle, kZipUnread);
            if (have > kZipMost) return DlcDone(kDlcIdle, kZipBig);
            DlcInstall(zip);
        }).detach();
    }, nullptr, nullptr, kinds, 2, nullptr, false);
#endif
}

void DlcRow(int item, hui::Row& r) {
    if (item == kDlc) {
        r.label = "Install DLC from a zip file";
        r.value = g_dlc == kDlcWorking ? "Installing ..." : "Choose a file";
    } else if (item == kDlcRestart) {
        r.label = "Restart the game to use it";
        r.value = g_armed && r.selected ? "Unsaved progress is lost: press again" : "Restart";
    } else if (g_dlc_packs.empty()) {
        r.label = "Costume packs";
        r.value = "None installed";
        r.disabled = true;
    } else {
        r.label = g_dlc_packs[item - kDlcPack];
        r.value = "Installed";
    }
}

// a DIB the size of the game's client area, dimmed, for the layered window
struct Canvas {
    HDC sdc = nullptr, mdc = nullptr;
    HBITMAP bm = nullptr;
    HGDIOBJ old = nullptr;
    uint32_t* px = nullptr;
    int cw = 0, ch = 0;
    POINT o{0, 0};

    bool Begin(bool dim = true) {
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
        std::fill(px, px + size_t(cw) * ch, dim ? 0x96000000u : 0u);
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
        std::snprintf(path, sizeof(path), "%s/menu_%03d.bmp", dir, n++);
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

void DrawSettings();
void Open(bool settings);
void SetPage(int page);
bool MakeWindow();

// --- the ONLINE tab (lobby.h, netplay.h) ----------------------------------------------------------------------------
// Not in a lobby:  Play as (Host / Join), Your name, Players on this PC, Host's address (Join) or Port and Your
//                  address (Host), Windows Firewall, SEARCH FOR HOST (Join), OPEN / JOIN LOBBY, Close, Quit
// In the lobby:    who is in (4 rows), the newest chat lines, Message, START GAME (host), LEAVE LOBBY
// In the game:     the players, the chat, Message, Close, LEAVE ONLINE GAME (restarts offline)
// Text rows (name, address, port, message) take Enter, then typing (or Up/Down through the letters, Right for one
// more, Left to take one back on a pad), Enter again to keep it, Esc to drop it.

int g_edit = 0;               // the row being typed in, 0 none
std::string g_edit_text;
std::string g_online_note;    // a line for the hint: the search's result, why a lobby did not open
bool g_searching = false;
bool g_leave_armed = false;
unsigned g_drawn_rev = 0;
DWORD g_drawn_t = 0;
bool g_net_timer = false;
std::string g_net_drawn;      // what the net screen shows now ("" hidden)
unsigned g_toast_seen = 0;
DWORD g_toast_until = 0;
lobby::Line g_toast;
bool g_gone_opened = false;

// Windows Firewall: an unanswered "allow access?" prompt leaves rules that block the game, even the answers to
// its own packets
enum Fw { kFwChecking, kFwNone, kFwAllowed, kFwBlocked, kFwOff, kFwFixing };
std::atomic<int> g_fw{kFwChecking};
#ifdef _WIN32
std::wstring ExePath() {
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    return p;
}
void FwCheck() {
    std::thread([] {
        HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        int st = kFwNone;
        std::wstring exe = ExePath();
        INetFwPolicy2* pol = nullptr;
        if (SUCCEEDED(CoCreateInstance(__uuidof(NetFwPolicy2), nullptr, CLSCTX_INPROC_SERVER, __uuidof(INetFwPolicy2),
                                       reinterpret_cast<void**>(&pol)))) {
            long profiles = 0;
            bool on = false;
            pol->get_CurrentProfileTypes(&profiles);
            for (long b : {NET_FW_PROFILE2_DOMAIN, NET_FW_PROFILE2_PRIVATE, NET_FW_PROFILE2_PUBLIC})
                if (profiles & b) {
                    VARIANT_BOOL e = VARIANT_FALSE;
                    pol->get_FirewallEnabled(NET_FW_PROFILE_TYPE2(b), &e);
                    if (e) on = true;
                }
            INetFwRules* rules = nullptr;
            if (!on) {
                st = kFwOff;
            } else if (SUCCEEDED(pol->get_Rules(&rules))) {
                IUnknown* unk = nullptr;
                IEnumVARIANT* en = nullptr;
                if (SUCCEEDED(rules->get__NewEnum(&unk)) && unk &&
                    SUCCEEDED(unk->QueryInterface(__uuidof(IEnumVARIANT), reinterpret_cast<void**>(&en)))) {
                    VARIANT v;
                    VariantInit(&v);
                    ULONG got = 0;
                    while (en->Next(1, &v, &got) == S_OK) {
                        INetFwRule* r = nullptr;
                        if (v.vt == VT_DISPATCH && v.pdispVal &&
                            SUCCEEDED(v.pdispVal->QueryInterface(__uuidof(INetFwRule), reinterpret_cast<void**>(&r)))) {
                            BSTR app_name = nullptr;
                            r->get_ApplicationName(&app_name);
                            if (app_name && !_wcsicmp(app_name, exe.c_str())) {
                                VARIANT_BOOL enabled = VARIANT_FALSE;
                                NET_FW_RULE_DIRECTION dir = NET_FW_RULE_DIR_OUT;
                                NET_FW_ACTION act = NET_FW_ACTION_ALLOW;
                                r->get_Enabled(&enabled);
                                r->get_Direction(&dir);
                                r->get_Action(&act);
                                if (enabled && dir == NET_FW_RULE_DIR_IN) {
                                    if (act == NET_FW_ACTION_BLOCK) st = kFwBlocked;
                                    else if (st == kFwNone) st = kFwAllowed;
                                }
                            }
                            if (app_name) SysFreeString(app_name);
                            r->Release();
                        }
                        VariantClear(&v);
                    }
                    en->Release();
                }
                if (unk) unk->Release();
                rules->Release();
            }
            pol->Release();
        }
        if (SUCCEEDED(co)) CoUninitialize();
        g_fw = st;
        LOGR("online: Windows Firewall %s", st == kFwBlocked ? "blocks the game" : st == kFwAllowed ? "allows the game"
                                            : st == kFwOff ? "is off" : "has no rule for the game yet");
    }).detach();
}
// one elevated prompt: the game's rules go, an allow rule comes
void FwFix() {
    g_fw = kFwFixing;
    std::thread([] {
        std::wstring exe = ExePath();
        std::wstring args = L"/c \"netsh advfirewall firewall delete rule name=all program=\"" + exe +
                            L"\" & netsh advfirewall firewall add rule name=\"Hunter Redeemer (online play)\" dir=in "
                            L"action=allow program=\"" + exe + L"\" enable=yes profile=any\"";
        SHELLEXECUTEINFOW sei{sizeof(sei)};
        sei.fMask = SEE_MASK_NOCLOSEPROCESS;
        sei.lpVerb = L"runas";
        sei.lpFile = L"cmd.exe";
        sei.lpParameters = args.c_str();
        sei.nShow = SW_HIDE;
        if (ShellExecuteExW(&sei) && sei.hProcess) {
            WaitForSingleObject(sei.hProcess, 30000);
            CloseHandle(sei.hProcess);
            LOGR("online: Windows Firewall rule for the game made");
        } else {
            LOGR("online: Windows Firewall: the prompt was declined (%lu)", GetLastError());
        }
        FwCheck();
    }).detach();
}
#else
void FwCheck() { g_fw = kFwOff; }  // no row for it: each system has its own
void FwFix() {}
#endif
const char* FwText() {
    switch (g_fw.load()) {
    case kFwChecking: return "Checking ...";
    case kFwAllowed: return "Allows the game";
    case kFwBlocked: return "BLOCKS the game: Enter to allow";
    case kFwOff: return "Off";
    case kFwFixing: return "Asking Windows ...";
    default: return "Asks the first time: Enter to allow now";
    }
}

void StartNetTimer() {
    if (!g_net_timer && g_game) {
        SetTimer(g_game, kNetTimer, 100, nullptr);
        g_net_timer = true;
    }
}

std::string DefaultName() {
    const char* u = std::getenv("USERNAME");
    if (!u || !*u) u = std::getenv("USER");
    return u && *u ? u : "Player";
}

// the chat page's state (the pad's letter dial, the phone's QR card): see MakeChat
bool g_dial = false, g_dial_fresh = false, g_dial_caps = false, g_dial_lt = false, g_dial_flick = false;
int g_dial_slice = -1;
unsigned g_dial_prev = 0;
DWORD g_dial_rep = 0;
bool g_from_pad = false;     // the key being handled came from a pad
bool g_phone_card = false;
unsigned char g_qr[41 * 41];
int g_qr_n = 0;
std::string g_qr_for;
bool g_phone_env = false;
void DialOpen();
void PhoneToggle();

std::vector<Entry> OnlineRows() {
    std::vector<Entry> r;
    lobby::State st = lobby::GetState();
    if (netplay::Active() || st != lobby::kOff) {
        // the chat: the message box, then the buttons under the panel (slot -1)
        if (st == lobby::kClosed && !netplay::Active()) {
            r.push_back({kOBack, -1});
            return r;
        }
        r.push_back({kOMessage, 0});
        if (netplay::Active()) {
            r.push_back({kOPhone, -1});
            r.push_back({kOLeaveGame, -1});
        } else {
            if (lobby::IsHost()) r.push_back({kOStart, -1});
            r.push_back({kOPhone, -1});
            r.push_back({kOLeaveLobby, -1});
        }
        return r;
    }
    bool join = app::Get().online_role == 1;
    r.push_back({kORole, 0});
    r.push_back({kOName, 1});
    r.push_back({kOPlayers, 2});
    if (join) {
        r.push_back({kOAddr, 3});
        r.push_back({kOPort, 4});
    } else {
        r.push_back({kOPort, 3});
        r.push_back({kOMine, 4});
    }
#ifdef _WIN32
    r.push_back({kOFirewall, 5});
#endif
    if (join) {
        r.push_back({kOSearch, 6});
        r.push_back({kOOpen, 7});
    } else {
        r.push_back({kOOpen, 6});
    }
    r.push_back({kClose, 8});
    r.push_back({kQuit, 9});
    return r;
}

bool ChatMode() { return g_page == kOnline && (netplay::Active() || lobby::GetState() != lobby::kOff); }

// rows only shown: the cursor skips them
bool Shown(int item) {
    return item == kOMine || (item >= kDlcPack && item < kORole) || (item >= kOSeat && item < kOSeat + 4) || (item >= kOLine && item < kOLine + 3);
}

void OnlineRow(int item, hui::Row& r) {
    const app::Settings& s = app::Get();
    auto text = [&](int it, const std::string& v, const char* empty) {
        r.value = g_edit == it ? g_edit_text + "_" : v.empty() ? empty : v;
    };
    switch (item) {
    case kORole:
        r.label = "Play as";
        r.value = s.online_role ? "Join a friend" : "Host";
        r.arrows = true;
        return;
    case kOName: r.label = "Your name"; text(kOName, s.online_name, DefaultName().c_str()); return;
    case kOPlayers:
        r.label = "Players on this " THIS_DEVICE;
        r.value = s.online_players == 1 ? "1" : std::to_string(s.online_players) + "  (controllers 1 to " +
                                                    std::to_string(s.online_players) + ")";
        r.arrows = true;
        return;
    case kOAddr: r.label = "Host's address"; text(kOAddr, s.online_address, "Enter to type, or search"); return;
    case kOPort:
        r.label = "Port (all players the same)";
        text(kOPort, std::to_string(s.online_port), "");
        r.arrows = g_edit != kOPort;
        return;
    case kOMine: {
        std::string a = lobby::LocalAddrs();
        r.label = "Your address (for your friends)";
        r.value = a.empty() ? "No network" : a;
        return;
    }
    case kOFirewall: r.label = "Windows Firewall"; r.value = FwText(); return;
    case kOSearch: r.label = g_searching ? "Searching ..." : "Search for host"; r.value = "Enter"; return;
    case kOOpen:
        r.label = s.online_role ? "JOIN LOBBY" : "OPEN LOBBY";
        r.value = "Enter";
        return;
    case kOMessage: r.label = "Message"; text(kOMessage, "", "Enter to type"); return;
    case kOStart:
        r.label = lobby::Starting() ? "STARTING ..." : "START GAME";
        r.value = lobby::Starting() ? "Starting ..." : "With everyone in the lobby";
        return;
    case kOLeaveLobby: r.label = lobby::IsHost() ? "CLOSE LOBBY" : "LEAVE LOBBY"; r.value = "Enter"; return;
    case kOBack: r.label = "BACK"; r.value = "Enter"; return;
    case kOPhone: r.label = g_phone_card ? "HIDE PHONE" : "PHONE"; return;
    case kOLeaveGame:
        r.label = g_leave_armed ? "PRESS AGAIN" : "LEAVE ONLINE";
        r.value = "Restarts the game offline";
        return;
    }
    if (item >= kOSeat && item < kOSeat + 4) {
        std::vector<lobby::Seat> seats = lobby::Seats();
        int i = item - kOSeat;
        if (i >= int(seats.size())) {
            r.label = netplay::Active() ? "" : "Open";
            r.disabled = true;
            return;
        }
        if (netplay::Active()) {
            netplay::Info ni = netplay::GetInfo();
            bool gone = i < int(ni.players.size()) && ni.players[i].gone;
            r.label = "P" + std::to_string(i + 1) + "   " + seats[i].name;
            r.value = seats[i].you ? "this " THIS_DEVICE : gone ? "left" : std::to_string(seats[i].rtt) + " ms";
            r.disabled = gone;
            return;
        }
        int first = 1;
        for (int k = 0; k < i; k++) first += seats[k].players;
        std::string ports = seats[i].players > 1 ? "P" + std::to_string(first) + "-" + std::to_string(first + seats[i].players - 1)
                                                 : "P" + std::to_string(first);
        r.label = ports + "   " + seats[i].name + (i == 0 ? "  (host)" : "");
        r.value = seats[i].you ? "you" : std::to_string(seats[i].rtt) + " ms";
        if (seats[i].players > 1) r.value = std::to_string(seats[i].players) + " players  -  " + r.value;
        return;
    }
    if (item >= kOLine && item < kOLine + 3) {
        unsigned total = lobby::Total();
        int back = 2 - (item - kOLine);
        lobby::Line l;
        if (unsigned(back) < total && lobby::LineAt(total - 1 - back, l)) {
            r.label = l.who == 2 ? l.text : (l.who == 1 ? "You" : l.name) + ":  " + l.text;
            r.disabled = l.who == 2;
        }
    }
}

void StartEdit(int item, const std::string& v) {
    g_edit = item;
    g_edit_text = v;
}

// what a text row takes, and the letters a pad steps through
const char* Charset(int item) {
    switch (item) {
    case kOName: return "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 -_.";
    case kOAddr: return "0123456789.abcdefghijklmnopqrstuvwxyz-:";
    case kOPort: return "0123456789";
    default: return " abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.,!?'-:)(";
    }
}
size_t MaxLen(int item) { return item == kOName ? 24 : item == kOAddr ? 63 : item == kOPort ? 5 : 60; }

void CommitEdit() {
    g_dial = false;
    app::Settings& s = app::Get();
    std::string t = g_edit_text;
    while (!t.empty() && t.back() == ' ') t.pop_back();
    int item = g_edit;
    g_edit = 0;
    switch (item) {
    case kOName: s.online_name = t; app::Save(); break;
    case kOAddr: s.online_address = t; app::Save(); break;
    case kOPort:
        if (int v = std::atoi(t.c_str()); v >= 1024 && v <= 65534) s.online_port = uint32_t(v);
        app::Save();
        break;
    case kOMessage:
        if (!t.empty() && !lobby::Say(t)) g_online_note = "Nobody to send it to yet";
        break;
    }
}

void EditChar(wchar_t c) {
    if (c < 32 || c > 126) return;
    char ch = char(c);
    if (g_edit == kOAddr) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    if (!std::strchr(Charset(g_edit), ch) || g_edit_text.size() >= MaxLen(g_edit)) return;
    g_edit_text += ch;
}

// a key while typing; true when taken
bool EditKey(WPARAM w) {
    const char* cs = Charset(g_edit);
    size_t n = std::strlen(cs);
    switch (w) {
    case VK_RETURN: CommitEdit(); return true;
    case VK_ESCAPE:
        g_edit = 0;
        g_dial = false;
        return true;
    case VK_BACK:
    case VK_LEFT:
        if (!g_edit_text.empty()) g_edit_text.pop_back();
        return true;
    case VK_RIGHT:
        if (g_edit_text.size() < MaxLen(g_edit)) g_edit_text += g_edit_text.empty() ? cs[0] : g_edit_text.back();
        return true;
    case VK_UP:
    case VK_DOWN: {
        if (g_edit_text.empty()) g_edit_text += cs[0];
        const char* at = std::strchr(cs, g_edit_text.back());
        size_t i = at ? size_t(at - cs) : 0;
        g_edit_text.back() = cs[(i + (w == VK_UP ? n - 1 : 1)) % n];
        return true;
    }
    default: return true;  // the letters come as WM_CHAR
    }
}

void OnlineAct(int item, int dir) {
    app::Settings& s = app::Get();
    switch (item) {
    case kORole:
        s.online_role ^= 1;
        app::Save();
        g_online_note.clear();
        break;
    case kOPlayers:
        s.online_players = (s.online_players - 1 + (dir < 0 ? 2 : 1)) % 3 + 1;
        app::Save();
        break;
    case kOPort:
        if (dir) {
            s.online_port = uint32_t(std::clamp(int(s.online_port) + dir, 1024, 65534));
            app::Save();
        } else {
            StartEdit(kOPort, std::to_string(s.online_port));
        }
        break;
    case kOName:
        if (!dir) StartEdit(kOName, s.online_name);
        break;
    case kOAddr:
        if (!dir) StartEdit(kOAddr, s.online_address);
        break;
    case kOMessage:
        if (!dir) {
            StartEdit(kOMessage, "");
            if (g_from_pad) DialOpen();
        }
        break;
    case kOPhone:
        if (!dir) PhoneToggle();
        break;
    case kOFirewall:
        if (!dir && g_fw != kFwAllowed && g_fw != kFwOff && g_fw != kFwFixing && g_fw != kFwChecking) FwFix();
        break;
    case kOSearch:
        if (!dir && !g_searching) {
            lobby::FindStart(int(s.online_port));
            g_searching = true;
            g_online_note = "Searching your networks for a host ...";
        }
        break;
    case kOOpen:
        if (!dir) {
            if (lobby::Open(s.online_role == 0, s.online_address, int(s.online_port), s.online_name, int(s.online_players))) {
                g_online_note.clear();
                g_sel = 0;  // the message box
            } else {
                g_online_note = lobby::Status();
            }
        }
        break;
    case kOStart:
        if (!dir && !lobby::Go()) g_online_note = "Nobody is in the lobby yet";
        break;
    case kOLeaveLobby:
    case kOBack:
        if (!dir) {
            lobby::Close(true);
            g_sel = 0;
            g_phone_card = false;
        }
        break;
    case kOLeaveGame:
        if (!dir) {
            if (g_leave_armed) lobby::RestartOffline();
            g_leave_armed = true;
        }
        break;
    }
    StartNetTimer();
}

std::string OnlineHint() {
    if (g_edit == kOMessage) {
        if (g_dial) return "Point the left stick at the letters, then press the button under the one you want. "
                           "START sends, BACK puts the letters away.";
        return "Type your message: Enter sends it, Esc stops.";
    }
    if (g_edit) return "Type, then Enter to keep it (Esc drops it). On a pad: Up/Down change the letter, Right adds one, "
                       "Left takes one back, " + std::string(prompts::Name(prompts::kA)) + " keeps it.";
    if (netplay::Active() || lobby::GetState() != lobby::kOff) {
        if (!g_online_note.empty()) return g_online_note;
        if (lobby::GetState() == lobby::kClosed && !netplay::Active()) return lobby::Status();
        return "Enter (or " + std::string(prompts::Name(prompts::kA)) + ") on the message box to write; a pad types with "
               "the letter wheel. PHONE (or " + prompts::Name(prompts::kY) + ") shows a code "
               "for chatting on your phone.";
    }
    if (!g_online_note.empty()) return g_online_note;
    if (g_fw == kFwBlocked) return "Windows Firewall blocks the game: choose it and press Enter (Windows asks once).";
    return app::Get().online_role ? "Join plays on the host's saves (yours are kept). Search finds a host on your "
                                    "network or Tailscale; or type its address."
                                  : "Up to 4 players on up to 4 PCs. Give your friends your address; they need the same "
                                    "port and version of the game.";
}

// --- the chat page (hui::Chat): the bubbles, the pad's letter dial, the phone --------------------------------------
// Typing with a pad (A on the message box): the left stick (or the d-pad) points at one of 8 slices of 4 letters
// (hui::kDial); the face buttons type the letter drawn where they sit. LB deletes (held: again and again), RB adds a
// space, LT switches capitals, Start sends, Back puts the dial away. Up to 3 words that start with what is being typed
// show above the message box; a flick of the right stick left, up or right takes one. Y shows the phone's QR code.


const char* const kWords[] = {  // the more common first
    "the", "you", "good", "game", "nice", "ready", "help", "here", "wait", "what", "that", "this", "with", "was",
    "are", "have", "how", "hey", "hello", "haha", "lol", "yes", "yeah", "no", "not", "now", "next", "going", "gonna",
    "great", "behind", "boss", "left", "right", "up", "down", "door", "key", "health", "heal", "edge", "ammo",
    "shoot", "run", "stay", "come", "follow", "back", "brb", "bye", "later", "luck", "well", "win", "dead", "died",
    "revive", "zombie", "zombies", "hunter", "level", "save", "start", "again", "more", "one", "close", "almost",
    "fast", "fun", "funny", "really", "okay", "ok", "let's", "time", "today", "tonight", "friend", "everyone",
    "after", "before", "just", "want", "will", "would", "could", "should", "think", "know", "need", "can", "can't",
    "don't", "it's", "i'm", "that's", "your", "you're", "we", "our", "my", "me", "and", "but", "for", "from", "of",
    "to", "in", "is", "it", "be", "so", "too", "very", "why", "when", "where", "who", "all", "any", "some", "sure",
    "cool", "awesome", "thanks", "sorry", "gg", "good game", "watch out", "over here", "go go go"};

std::vector<std::string> Words() {
    static const char* const kFirst[] = {"hi", "gg", "ready"};
    static const char* const kNext[] = {"you", "the", "here"};
    std::vector<std::string> out;
    size_t sp = g_edit_text.rfind(' ');
    std::string w = sp == std::string::npos ? g_edit_text : g_edit_text.substr(sp + 1);
    if (w.empty()) {
        for (int i = 0; i < 3; i++) out.push_back(g_edit_text.empty() ? kFirst[i] : kNext[i]);
        return out;
    }
    for (const char* cand : kWords) {
        if (out.size() >= 3) break;
        size_t n = std::strlen(cand);
        if (n <= w.size()) continue;
        bool ok = true;
        for (size_t k = 0; k < w.size() && ok; k++) ok = std::tolower(static_cast<unsigned char>(w[k])) == cand[k];
        if (ok && std::find(out.begin(), out.end(), cand) == out.end()) out.push_back(cand);
    }
    return out;
}

// the word being typed becomes suggestion i, then a space
void WordTake(int i) {
    std::vector<std::string> ws = Words();
    if (i < 0 || i >= int(ws.size())) return;
    size_t sp = g_edit_text.rfind(' ');
    size_t at = sp == std::string::npos ? 0 : sp + 1;
    bool cap = (at < g_edit_text.size() && std::isupper(static_cast<unsigned char>(g_edit_text[at]))) ||
               (at >= g_edit_text.size() && g_dial_caps);
    std::string t = ws[size_t(i)];
    if (cap) t[0] = char(std::toupper(static_cast<unsigned char>(t[0])));
    g_edit_text = (g_edit_text.substr(0, at) + t + " ").substr(0, 60);
}

void ChatPut(char ch) {
    if (g_edit_text.size() < 60) g_edit_text += ch;
}

void DialOpen() {
    g_dial = true;
    g_dial_fresh = true;
    g_dial_slice = -1;
}

void PhoneToggle() {
    g_phone_card = !g_phone_card;
    if (g_phone_card && phone::State() <= 0) {
        int port = int(app::Get().online_port) + 1;
        phone::Start(port, "", 0);
        LOGR("online: phone chat: starting on TCP %d", port);
    }
}

// the pad while the dial is up (as NHL Hitz Pro's om_pad); true when something changed
bool DialPad(const input::Pad& pad) {
    unsigned b = pad.connected ? pad.buttons & 0x3F : 0;
    if (pad.connected) {
        if (pad.analog[0]) b |= 0x1000;
        if (pad.analog[1]) b |= 0x2000;
        if (pad.analog[2]) b |= 0x4000;
        if (pad.analog[3]) b |= 0x8000;
        if (pad.analog[5]) b |= 0x0100;  // LB (white)
        if (pad.analog[4]) b |= 0x0200;  // RB (black)
    }
    int lt = pad.connected ? pad.analog[6] : 0;
    DWORD now = GetTickCount();
    if (g_dial_fresh) {  // what is held as it opens (the A that opened it) is not a press
        g_dial_fresh = false;
        g_dial_prev = b;
        g_dial_lt = lt > 60;
        g_dial_flick = true;
        return true;
    }
    unsigned press = b & ~g_dial_prev;
    g_dial_prev = b;
    bool r = false;
    int slice = -1;
    double lx = pad.lx, ly = pad.ly, rx = pad.rx, ry = pad.ry;
    if (lx * lx + ly * ly > 18000.0 * 18000.0) {
        double a = std::atan2(lx, ly) * 57.29577951308232;  // clockwise from the top
        if (a < 0) a += 360;
        slice = int((a + 22.5) / 45) % 8;
    } else if (b & 0xF) {
        bool u = b & 1, d = b & 2, l = b & 4, ri = b & 8;
        slice = u ? (ri ? 1 : l ? 7 : 0) : d ? (ri ? 3 : l ? 5 : 4) : ri ? 2 : 6;
    }
    if (slice != g_dial_slice) {
        g_dial_slice = slice;
        r = true;
    }
    if ((press & 0xF000) && slice >= 0) {
        int k = press & 0x1000 ? 0 : press & 0x2000 ? 1 : press & 0x4000 ? 2 : 3;
        char ch = hui::kDial[slice][k];
        if (g_dial_caps && ch >= 'a' && ch <= 'z') ch = char(ch - 32);
        ChatPut(ch);
        r = true;
    }
    if (press & 0x0100) {
        if (!g_edit_text.empty()) g_edit_text.pop_back();
        g_dial_rep = now + 400;
        r = true;
    } else if ((b & 0x0100) && int32_t(now - g_dial_rep) >= 0) {
        if (!g_edit_text.empty()) g_edit_text.pop_back();
        g_dial_rep = now + 70;
        r = true;
    }
    if (press & 0x0200) {
        ChatPut(' ');
        r = true;
    }
    if (!g_dial_lt && lt > 160) {
        g_dial_lt = true;
        g_dial_caps = !g_dial_caps;
        r = true;
    } else if (g_dial_lt && lt < 60) {
        g_dial_lt = false;
    }
    double rm = std::sqrt(rx * rx + ry * ry);
    if (!g_dial_flick && rm > 24000) {
        g_dial_flick = true;
        if (ry > std::fabs(rx)) WordTake(1);
        else if (rx < -16000 && ry > -std::fabs(rx)) WordTake(0);
        else if (rx > 16000 && ry > -rx) WordTake(2);
        r = true;
    } else if (g_dial_flick && rm < 9000) {
        g_dial_flick = false;
    }
    if (press & 0x0010) {  // Start: send, the dial stays for the next one
        CommitEdit();
        StartEdit(kOMessage, "");
        g_dial = true;
        r = true;
    }
    if (press & 0x0020) {  // Back: the dial goes away
        g_dial = false;
        if (g_edit_text.empty()) g_edit = 0;
        r = true;
    }
    return r;
}

constexpr uint32_t kSeatCol[4] = {0x1F5FBF, 0xC8282E, 0x2A9244, 0xD9801A};

// the chat page's picture of the lobby or the online game
hui::Chat MakeChat(bool message_sel) {
    hui::Chat ch;
    std::vector<lobby::Seat> pcs = lobby::Seats();
    std::vector<std::pair<std::string, uint32_t>> colors;  // a PC's name and its first card's colour
    if (netplay::Active()) {
        netplay::Info ni = netplay::GetInfo();
        for (size_t i = 0; i < ni.players.size() && i < 4; i++) {
            const auto& pl = ni.players[i];
            ch.seats.push_back({pl.name, pl.here ? "you" : pl.gone ? "left" : std::to_string(pl.rtt) + " ms",
                                kSeatCol[i], pl.here});
            colors.push_back({pl.name, kSeatCol[i]});
        }
        ch.no_open = true;
    } else {
        int seat = 0;
        for (size_t k = 0; k < pcs.size(); k++) {
            colors.push_back({pcs[k].name, kSeatCol[seat & 3]});
            for (int j = 0; j < pcs[k].players && seat < 4; j++, seat++) {
                std::string name = j ? pcs[k].name.substr(0, 28) + " " + std::to_string(j + 1) : pcs[k].name;
                std::string sub = k == 0 ? (pcs[k].you ? "host - you" : "host") : pcs[k].you ? "you" : std::to_string(pcs[k].rtt) + " ms";
                ch.seats.push_back({name, sub, kSeatCol[seat], pcs[k].you});
            }
        }
        if (ch.seats.empty()) ch.title = lobby::IsHost() ? "Your lobby" : "Lobby";
    }
    std::string st = lobby::Status();
    ch.status = g_online_note.empty() ? st : g_online_note + "  -  " + st;
    int others = 0;
    for (const auto& c : ch.seats)
        if (!c.you) others++;
    unsigned total = lobby::Total();
    for (unsigned i = total > 32 ? total - 32 : 0; i < total; i++) {
        lobby::Line l;
        if (!lobby::LineAt(i, l)) continue;
        hui::ChatLine cl;
        cl.who = l.who;
        cl.text = l.text;
        if (l.who == 0 && others > 1) {
            cl.name = l.name;
            for (const auto& c : colors)
                if (l.name.rfind(c.first, 0) == 0) cl.color = c.second;
        }
        ch.lines.push_back(cl);
    }
    ch.typing = g_edit == kOMessage;
    ch.input = ch.typing ? g_edit_text : "";
    ch.input_sel = message_sel;
    ch.dial = g_dial && g_edit == kOMessage;
    ch.dial_slice = g_dial_slice;
    ch.dial_caps = g_dial_caps;
    if (ch.dial) ch.words = Words();
    ch.phone = g_phone_card ? 2 : 1;
    int ps = phone::State();
    if (ps == 2) {
        std::string url = phone::Url();
        if (url != g_qr_for) {
            g_qr_for = url;
            g_qr_n = phone::Qr(url.c_str(), g_qr, int(sizeof(g_qr)));
        }
        ch.qr = g_qr;
        ch.qr_n = g_qr_n;
        ch.phone_url = url;
        int n = phone::Count();
        ch.phone_note = n ? std::to_string(n) + (n > 1 ? " phones connected" : " phone connected") : "No phone yet";
        ch.phone_ok = n > 0;
    } else {
        ch.phone_note = ps == 1 ? "Starting ..." : phone::Url();
    }
    return ch;
}

// the dialog over the game while it waits (connecting, the saves, a player)
void DrawNetDialog(const std::string& title, const std::string& msg, int done, int total) {
    Canvas c;
    if (!c.Begin()) return;
    int unit = std::max(c.ch * 7 / 100, 20);
    SIZE sz = hui::DialogSize(unit);
    if (sz.cx > c.cw * 9 / 10) unit = unit * (c.cw * 9 / 10) / sz.cx;
    sz = hui::DialogSize(unit);
    hui::Dialog d;
    d.title = title;
    d.message = msg;
    hui::Surface s = Surf(c);
    int x = (c.cw - sz.cx) / 2, y = (c.ch - sz.cy) / 2;
    hui::DrawDialog(s, d, x, y, unit);
    if (total > 0) {
        RECT bar{x + unit / 2, y + sz.cy - unit / 2 - unit / 3, x + sz.cx - unit / 2, y + sz.cy - unit / 2};
        c.Box(bar, RGB(30, 44, 84));
        RECT f = bar;
        f.right = bar.left + LONG(int64_t(bar.right - bar.left) * done / total);
        c.Box(f, RGB(214, 32, 38));
    }
    hui::Opaque(s, d.rect);
    c.End(true);
}

// the pop-up at the top of the screen: a chat message, the game out of sync
void DrawToast(const std::string& who, const std::string& text, bool alert) {
    Canvas c;
    if (!c.Begin(false)) return;
    hui::Surface s = Surf(c);
    hui::DrawToast(s, c.cw, c.ch, who.empty() ? "Online game" : who, text, alert, nullptr);
    c.End(true);
}

void NetTick() {
    if (!g_phone_env) {
        g_phone_env = true;
        // HR_PHONE=<port>:<code>: the lobby had the phone chat on; the online game takes it over (the same link)
        if (const char* v = std::getenv("HR_PHONE"); v && netplay::Active()) {
            const char* k = std::strchr(v, ':');
            if (std::atoi(v) > 0 && k) phone::Start(std::atoi(v), k + 1, 10000);
        }
    }
    if (phone::State() == 2 && lobby::GetState() == lobby::kGo) {
        std::string v = std::to_string(phone::Port()) + ":" + phone::Key();
        SetEnvironmentVariableA("HR_PHONE", v.c_str());
        _putenv_s("HR_PHONE", v.c_str());
    }
    lobby::Poll();  // after START GAME: restarts into the online game
    if (g_searching) {
        std::string addr, msg;
        if (lobby::FindResult(addr, msg) == 2) {
            g_searching = false;
            bool in = lobby::GetState() != lobby::kOff;  // joined meanwhile: the lobby's own lines stand
            if (!in) g_online_note = msg;
            if (!in && !addr.empty()) {
                app::Get().online_address = addr;
                app::Save();
            }
            if (g_active && g_settings) DrawSettings();
        }
    }
    lobby::Line l;
    if (unsigned n = lobby::Heard(l); n != g_toast_seen) {
        g_toast_seen = n;
        g_toast = l;
        g_toast_until = GetTickCount() + 6000;
    }
    if (g_active) {
        if (g_settings && g_page == kOnline && !g_dial && (lobby::Rev() != g_drawn_rev || GetTickCount() - g_drawn_t > 500))
            DrawSettings();
        return;
    }
    if (g_building || !MakeWindow()) return;
    netplay::Info i = netplay::GetInfo();
    if (i.active && i.gone && !g_gone_opened) {
        // everyone else left: the ONLINE tab says so; Close keeps playing alone, Leave restarts offline
        g_gone_opened = true;
        Open(true);
        SetPage(kOnline);
        return;
    }
    std::string title, msg, key;
    int done = 0, total = 0;
    char b[200];
    if (i.active && !i.connected) {
        title = "ONLINE GAME";
        msg = i.host ? "Waiting for your friends to connect ..." : "Connecting to the host ...";
    } else if (i.active && i.receiving) {
        title = "ONLINE GAME";
        if (i.host) {
            msg = "Sending your saves to your friends ...";
        } else {
            std::snprintf(b, sizeof(b), "Getting the host's saves: %d of %d", i.save_done, i.save_total);
            msg = b;
            done = i.save_done;
            total = i.save_total;
        }
    } else if (i.active && i.waiting_ms > 1500) {
        title = "WAITING";
        std::snprintf(b, sizeof(b), "Waiting for %s ...  (%u s)", i.waiting_for.c_str(), i.waiting_ms / 1000);
        msg = b;
        if (i.gives_up_ms && i.gives_up_ms < 25000) {
            std::snprintf(b, sizeof(b), "   dropped in %u s", (i.gives_up_ms + 999) / 1000);
            msg += b;
        }
    }
    RECT cr{};
    GetClientRect(g_game, &cr);
    std::snprintf(b, sizeof(b), "|%ldx%ld|%d", cr.right, cr.bottom, done);
    if (!title.empty()) {
        key = title + msg + b;
        if (key != g_net_drawn) DrawNetDialog(title, msg, done, total);
    } else if (i.active && i.desync) {
        key = std::string("desync") + b;
        if (key != g_net_drawn) DrawToast("OUT OF SYNC", "The games parted ways. Leave the online game and start again.", true);
    } else if (GetTickCount() < g_toast_until) {
        key = g_toast.name + g_toast.text + b;
        if (key != g_net_drawn) DrawToast(g_toast.name, g_toast.text, false);
    }
    if (key != g_net_drawn) {
        if (key.empty()) ShowWindow(g_win, SW_HIDE);
        else if (!IsWindowVisible(g_win)) ShowWindow(g_win, SW_SHOWNOACTIVATE);
        g_net_drawn = key;
    }
}


void DrawSettings() {
    Canvas c;
    if (!c.Begin()) return;
    hui::Panel p;
    hui::UiSettings u = Ui();
    bool tex = TexturesInstalled();
    p.tab = g_page;
    p.tabs = {"VIDEO", "CONTROLS", "ONLINE", "EXTRAS"};
    p.tab_focus = g_sel < 0;
    p.slots = kSlots;
    auto rows = PageRows(g_page);
    if (g_sel >= int(rows.size())) g_sel = int(rows.size()) - 1;
    g_drawn_rev = lobby::Rev();
    g_drawn_t = GetTickCount();
    for (int i = 0; i < int(rows.size()); i++) {
        hui::Row r;
        int item = rows[i].item;
        r.slot = rows[i].slot;
        r.selected = i == g_sel;
        if (item == kClose) {
            r.label = "Close menu";
            r.value = MENU_KEYS;
        } else if (item == kQuit) {
            r.label = "Quit game";
            r.value = g_armed && r.selected ? "Press again to quit" : EXIT_TO;
        } else if (item == kTouch) {
            r.label = "On-screen controls";
            r.value = touchpad::g_on ? "On" : "Off";
            r.arrows = true;
        } else if (item == kTouchEdit) {
            r.label = "Customize on-screen controls";
            r.value = "Move, size and choose";
        } else if (item >= kDlc && item < kORole) {
            DlcRow(item, r);
        } else if (item >= kORole) {
            OnlineRow(item, r);
        } else {
            r.label = hui::Label(item);
            r.value = hui::Text(item, u, tex);
            r.arrows = Count(item) > 0;
            r.disabled = Disabled(item);
        }
        p.rows.push_back(r);
    }
    hui::Chat chat;
    if (ChatMode()) {
        p.rows.clear();
        for (int i = 0; i < int(rows.size()); i++) {
            if (rows[i].slot >= 0) continue;
            hui::Row r;
            OnlineRow(rows[i].item, r);
            hui::Button b;
            b.label = r.label;
            b.focused = i == g_sel;
            b.primary = rows[i].item == kOStart || (b.focused && rows[i].item != kOLeaveGame);
            p.buttons.push_back(b);
        }
        chat = MakeChat(g_sel >= 0 && g_sel < int(rows.size()) && rows[g_sel].item == kOMessage);
        p.chat = &chat;
    }
    if (g_page == kOnline) {
        p.hint = OnlineHint();
        p.hint_alert = g_edit || !g_online_note.empty() || g_fw == kFwBlocked;
    } else if (g_page == kExtras) {
        std::lock_guard lock(g_dlc_lock);
        p.hint = !g_dlc_note.empty() ? g_dlc_note
                                     : "Choose a zip with the game's Xbox Live costume packs, whatever it is called. At character "
                                       "select, Up/Down on a hunter changes costume.";
        p.hint_alert = !g_dlc_note.empty();
    } else if (g_page == kControls) {
        p.keys_slot = int(rows.size()) - 2;  // under the settings rows, Close and Quit apart
        p.keys_on = u.keyboard;
        p.hint = "Gamepads work as they are plugged in; Back + Start opens this menu. Tab or the triggers switch tabs. "
                 "" MENU_CLOSES + std::string(prompts::Name(prompts::kB)) + " closes.";
    } else {
        p.hint = "Up/Down choose, Left/Right change, Tab or the triggers switch tabs. Changes apply at once and are "
                 "saved. " MENU_CLOSES + std::string(prompts::Name(prompts::kB)) + " closes.";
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
    g_hits = {};
    for (int t = 0; t < kTabs; t++) g_hits.tabs[t] = p.tab_rect[t];
    if (ChatMode()) {
        int b = 0;
        for (int i = 0; i < int(rows.size()) && b < int(p.buttons.size()); i++)
            if (rows[i].slot < 0) g_hits.buttons.push_back({i, p.buttons[b++].rect});
        for (int i = 0; i < int(rows.size()); i++) {
            if (rows[i].item != kOMessage) continue;
            hui::Row r;
            r.rect = p.chat_input;
            g_hits.rows.push_back({i, r});
        }
    } else {
        for (int i = 0; i < int(p.rows.size()) && i < int(rows.size()); i++) g_hits.rows.push_back({i, p.rows[i]});
    }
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
    g_hits = {};
    g_hits.dialog = true;
    g_hits.answers[0] = d.buttons[0].rect;
    g_hits.answers[1] = d.buttons[1].rect;
    c.End(true);
}

void Quit() {
    LOGR("overlay: quit from the menu");
    netplay::Leave();
    logx::Flush();
    TerminateProcess(GetCurrentProcess(), 0);
}

bool MakeWindow() {
    if (!g_game) return false;
    if (!g_win) {
#ifndef _WIN32
        g_win = CreateMenuWindow();
#else
        WNDCLASSA wc{};
        wc.lpfnWndProc = MenuProc;
        wc.hInstance = GetModuleHandleA(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = "HunterRedeemerMenu";
        RegisterClassA(&wc);
        g_win = CreateWindowExA(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT,
                                wc.lpszClassName, "", WS_POPUP, 0, 0, 1, 1, g_game, nullptr, wc.hInstance, nullptr);
#endif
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

// "SHARE NEW SHADERS?": asked once, after the shaders are built and before the game starts. Nothing is focused: A, Y
// or Space answers yes, B, N, Esc or Backspace no, or a click on a card.
input::Device g_c_device = input::Device::Xbox;  // whose buttons it shows

void DrawConsent() {
    Canvas c;
    if (!c.Begin()) return;
    hui::Consent d;
    d.hover = g_c_hover;
    g_c_device = prompts::Shown();
    d.icon[0] = prompts::Icon(prompts::kA);
    d.icon[1] = prompts::Icon(prompts::kB);
    int unit = std::max(c.ch * 7 / 100, 20);
    SIZE sz = hui::ConsentSize(unit);
    if (sz.cx > c.cw * 9 / 10) unit = unit * (c.cw * 9 / 10) / sz.cx;
    sz = hui::ConsentSize(unit);
    if (sz.cy > c.ch * 9 / 10) unit = unit * (c.ch * 9 / 10) / sz.cy;
    sz = hui::ConsentSize(unit);
    hui::Surface s = Surf(c);
    hui::DrawConsent(s, d, (c.cw - sz.cx) / 2, (c.ch - sz.cy) / 2, unit);
    hui::Opaque(s, d.rect);
    g_hits = {};
    g_hits.answers[0] = d.card[1];  // NO
    g_hits.answers[1] = d.card[0];  // YES
    c.End(true);
}

void Answer(bool yes) {
    app::Settings& s = app::Get();
    s.share_shaders = yes ? 1 : 0;
    app::Save();
    LOGR("overlay: share new shaders: %s", yes ? "yes" : "no");
    g_consent = false;
    g_hits = {};
    if (g_win && !g_active) ShowWindow(g_win, SW_HIDE);
    // the game gets its controllers back once the answer's button is let go
    g_unblock_wait = true;
    g_unblock_t = GetTickCount();
    {
        std::lock_guard lock(g_lock);
        g_asking = false;
    }
    g_resume.notify_all();
    mouseaim::RefreshCursor(g_game);
}

void ConsentKey(WPARAM k) {
    switch (k) {
        case VK_SPACE: case 'Y': Answer(true); return;
        case VK_ESCAPE: case VK_BACK: case 'Q': case 'N': Answer(false); return;
    }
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
    g_edit = 0;
    g_leave_armed = false;
    g_net_drawn.clear();
    input::SetBlocked(true);
    if (!netplay::Active()) audio::SetMuted(true);  // online the game goes on (the others play)
    g_active = true;
    FwCheck();
    SetTimer(g_game, kTimer, 16, nullptr);
    GetCursorPos(&g_mouse_last);
    DrawQuit();
    ShowWindow(g_win, SW_SHOWNOACTIVATE);
    mouseaim::RefreshCursor(g_game);  // the pointer over the menu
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
    g_edit = 0;
    g_net_drawn.clear();
    if (g_win) ShowWindow(g_win, SW_HIDE);
    g_hits = {};
    mouseaim::RefreshCursor(g_game);
}

void SetPage(int page) {
    g_page = (page + kTabs) % kTabs;
    if (g_sel >= Rows()) g_sel = Rows() - 1;
    while (g_sel >= 0 && g_sel < Rows() - 1 && Shown(ItemAt(g_sel))) g_sel++;
    g_armed = false;
    g_edit = 0;
    g_leave_armed = false;
    if (g_page == kOnline) StartNetTimer();
    if (g_page == kExtras) g_dlc_packs = dlc::Installed(app::ExeDir());
    DrawSettings();
}

// row -1 is the tabs
void Change(int row, int dir) {
    if (row < 0) {
        SetPage(g_page + (dir < 0 ? -1 : 1));
        return;
    }
    int i = ItemAt(row);
    if (ChatMode() && dir && PageRows(g_page)[row].slot < 0) {  // the buttons: Left/Right move along them
        int n = Rows(), to = row + dir;
        if (to >= 0 && to < n && PageRows(g_page)[to].slot < 0) g_sel = to;
        g_leave_armed = false;
        DrawSettings();
        return;
    }
    if (i >= kORole) {
        g_armed = false;
        OnlineAct(i, dir);
        if (!g_active) return;
    } else if (i == kTouch) {
        touchpad::g_on = !touchpad::g_on;
        app::Save();
        g_armed = false;
    } else if (i == kTouchEdit) {
        g_armed = false;
        if (!dir) {  // the game stays held, the menu gives its place to the editor until kTouchDone
            touchpad::StartEdit();
            ShowWindow(g_win, SW_HIDE);
            return;
        }
    } else if (i == kDlc) {
        g_armed = false;
        if (!dir) DlcPick();
    } else if (i == kDlcRestart) {
        if (!dir && g_armed) lobby::RestartOffline();
        if (!dir) g_armed = true;
    } else if (Count(i)) {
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
    if (g_edit && w != VK_F1) {
        EditKey(w);
        DrawSettings();
        return;
    }
    if (w == VK_ESCAPE || w == VK_F1) {
        if (!repeat) Close();
    } else if ((w == VK_UP || w == VK_DOWN) && ChatMode()) {
        // the chat: the tabs, the message box, the buttons
        auto rows = PageRows(g_page);
        int first_button = 0;
        while (first_button < int(rows.size()) && rows[first_button].slot >= 0) first_button++;
        bool on_button = g_sel >= 0 && g_sel < int(rows.size()) && rows[g_sel].slot < 0;
        if (w == VK_DOWN) g_sel = g_sel < 0 ? 0 : on_button ? g_sel : std::min(first_button, int(rows.size()) - 1);
        else g_sel = on_button && first_button > 0 ? 0 : -1;
        g_leave_armed = false;
        DrawSettings();
    } else if (w == VK_UP || w == VK_DOWN) {
        // the rows, and the tabs above the first (-1)
        int n = Rows() + 1;
        do g_sel = (g_sel + 1 + (w == VK_UP ? n - 1 : 1)) % n - 1;
        while (g_sel >= 0 && (Disabled(ItemAt(g_sel)) || Shown(ItemAt(g_sel))));
        g_leave_armed = false;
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
void EndTouchEdit() {
    touchpad::StopEdit();
    if (!g_active) return;
    g_cw = 0;  // Tick shows and draws the menu again
}

void MenuKey(WPARAM w, bool repeat) {
    if (g_dlc == kDlcPicking) return;  // the keys are the file picker's
    if (touchpad::Editing()) {
        if (w == VK_ESCAPE && !repeat) EndTouchEdit();
        return;
    }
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
        if (port == 0) testpad::Pad(0, p);  // XBE_PAD_SCRIPT (testing) drives the menus too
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
    if (g_dial && g_edit == kOMessage && g_settings && ChatMode()) {
        if (DialPad(p)) DrawSettings();
        g_pad_prev = p.connected ? PadBits(p) : 0;
        return;
    }
    g_dial = false;
    static bool y_prev = false;
    bool y = p.connected && p.analog[3];
    if (y && !y_prev && g_settings && ChatMode() && !g_edit) {
        PhoneToggle();
        DrawSettings();
    }
    y_prev = y;
    uint16_t b = p.connected ? PadBits(p) : 0;
    DWORD now = GetTickCount();
    if (!g_pad_valid) {  // what was held when the menu opened does not count
        g_pad_prev = b;
        g_pad_valid = true;
        return;
    }
    uint16_t press = b & ~g_pad_prev;
    g_pad_prev = b;
    if (press & 0x1000) {
        g_from_pad = true;
        MenuKey(VK_RETURN, false);
        g_from_pad = false;
    }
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

// --- the mouse ------------------------------------------------------------------------------------------------------

bool In(const RECT& r, POINT p) { return PtInRect(&r, p) != 0; }

bool Pickable(int row) {
    int item = ItemAt(row);
    return !Disabled(item) && !Shown(item);
}

// pointing: the row or button under the mouse is chosen (not while typing in a row)
void MouseMove(POINT p) {
    if (g_hits.dialog) {
        for (int i = 0; i < 2; i++)
            if (In(g_hits.answers[i], p) && g_q_sel != i) {
                g_q_sel = i;
                DrawQuit();
            }
        return;
    }
    if (!g_settings || g_edit) return;
    int sel = g_sel;
    for (auto& [row, r] : g_hits.rows)
        if (In(r.rect, p) && Pickable(row)) sel = row;
    for (auto& [row, rect] : g_hits.buttons)
        if (In(rect, p)) sel = row;
    if (sel != g_sel) {
        g_sel = sel;
        g_armed = false;
        g_leave_armed = false;
        DrawSettings();
    }
}

void MouseClick(POINT p) {
    if (g_hits.dialog) {
        if (In(g_hits.answers[1], p)) Quit();
        if (In(g_hits.answers[0], p)) Close();
        return;
    }
    if (!g_settings) return;
    for (int t = 0; t < kTabs; t++)
        if (In(g_hits.tabs[t], p)) {
            if (g_edit) EditKey(VK_RETURN);
            g_sel = -1;
            if (t != g_page) SetPage(t);
            else DrawSettings();
            return;
        }
    for (auto& [row, rect] : g_hits.buttons)
        if (In(rect, p)) {
            if (g_edit) EditKey(VK_RETURN);
            if (!g_active) return;
            g_sel = row;
            Change(row, 0);
            return;
        }
    for (auto& [row, r] : g_hits.rows) {
        if (!In(r.rect, p) || !Pickable(row)) continue;
        // in the chat's box, not on its send button: still typing
        if (ChatMode() && g_edit == kOMessage && p.x < r.rect.right - (r.rect.bottom - r.rect.top)) return;
        if (g_edit) {
            int editing = g_edit;
            EditKey(VK_RETURN);  // a click keeps what was typed
            if (!g_active) return;
            if (ItemAt(row) == editing) {
                DrawSettings();
                return;
            }
        }
        if (row != g_sel) g_armed = g_leave_armed = false;
        g_sel = row;
        Change(row, In(r.prev, p) ? -1 : In(r.next, p) ? +1 : 0);
        return;
    }
}

uint16_t PadBits(const input::Pad& p);
input::Pad AnyPad();

void ConsentPoll() {
    input::Pad p = AnyPad();
    uint16_t b = p.connected ? PadBits(p) : 0;
    if (!g_pad_valid) {  // what was held when it came up does not count
        g_pad_prev = b;
        g_pad_valid = true;
        return;
    }
    uint16_t press = b & ~g_pad_prev;
    g_pad_prev = b;
    if (press & 0x1000) Answer(true);
    else if (press & 0x2000) Answer(false);
    else {
        RECT cr;
        GetClientRect(g_game, &cr);
        if (cr.right != g_cw || cr.bottom != g_ch || prompts::Shown() != g_c_device) {  // changed: draw it again
            g_cw = cr.right;
            g_ch = cr.bottom;
            DrawConsent();
        }
    }
}

void Tick() {
    if (g_consent) {
        ConsentPoll();
        return;
    }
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
        if (g_dlc == kDlcPicking) {
            if (g_win && IsWindowVisible(g_win)) ShowWindow(g_win, SW_HIDE);
            g_pad_valid = false;
            return;
        }
        if (int rev = g_dlc_rev; rev != g_dlc_seen) {
            g_dlc_seen = rev;
            if (g_page == kExtras) g_dlc_packs = dlc::Installed(app::ExeDir());
            g_cw = 0;  // drawn again below
        }
        if (!IsIconic(g_game) && !touchpad::Editing()) {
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
        bool idle = (!p.connected || !PadBits(p)) && !(GetAsyncKeyState(VK_RETURN) & 0x8000) &&
                    !(GetAsyncKeyState(VK_SPACE) & 0x8000) && !(GetAsyncKeyState(VK_LBUTTON) & 0x8000) &&
                    !(GetAsyncKeyState(VK_RBUTTON) & 0x8000);
        if (idle || GetTickCount() - g_unblock_t > 2000) {
            input::SetBlocked(false);
            g_unblock_wait = false;
        }
    }
    if (!g_unblock_wait) KillTimer(g_game, kTimer);
}

}  // namespace

// a menu is up (any thread)
bool MenuOpen() { return g_active.load(); }
bool Busy() { return g_active || g_asking || gpu::ShaderBuildStatus(nullptr, nullptr); }

// GameInfo::message, window thread: true takes the message
bool Message(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result) {
    g_game = static_cast<HWND>(hwnd);
    if (msg == WM_TIMER && wp == kTimer) {
        Tick();
        *result = 0;
        return true;
    }
    if (msg == WM_TIMER && wp == kNetTimer) {
        NetTick();
        *result = 0;
        return true;
    }
    if (!g_net_timer && netplay::Active()) StartNetTimer();
    if ((msg == WM_KEYDOWN || msg == WM_LBUTTONDOWN) && (g_active || g_consent)) {  // the game itself is not reading
#ifndef __ANDROID__
        input::Used(input::Device::Keyboard);
#endif
    }
    if (msg == kShowConsent) {
        if (!g_consent && MakeWindow()) {
            g_consent = true;
            g_c_hover = -1;
            g_pad_valid = false;
            input::SetBlocked(true);
            SetTimer(g_game, kTimer, 16, nullptr);
            DrawConsent();
            ShowWindow(g_win, SW_SHOWNOACTIVATE);
            mouseaim::RefreshCursor(g_game);
        } else if (!g_consent) {
            Answer(false);  // no window to ask in: asked again at the next start
            app::Get().share_shaders = -1;
            app::Save();
        }
        *result = 0;
        return true;
    }
    if (g_consent) {
        if (msg == WM_MOUSEMOVE || msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK) {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            int at = -1;  // the answer under the mouse: 0 no, 1 yes
            for (int i = 0; i < 2; i++)
                if (PtInRect(&g_hits.answers[i], pt)) at = i;
            if (msg != WM_MOUSEMOVE) {
                if (at >= 0) Answer(at == 1);
            } else if (int hover = at < 0 ? -1 : 1 - at; hover != g_c_hover) {
                g_c_hover = hover;
                DrawConsent();
            }
            *result = 0;
            return true;
        }
        if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
            if (!(lp & (1L << 30))) ConsentKey(wp);
            *result = 0;
            return true;
        }
        if (msg == WM_KEYUP || msg == WM_SYSKEYUP || msg == WM_CHAR) {
            *result = 0;
            return true;
        }
    }
    if (g_active && !g_building && (msg == WM_MOUSEMOVE || msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK ||
                                    msg == WM_RBUTTONDOWN || msg == WM_MOUSEWHEEL)) {
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (msg == WM_MOUSEMOVE) {
            POINT sp = pt;
            ClientToScreen(g_game, &sp);
            if (sp.x != g_mouse_last.x || sp.y != g_mouse_last.y) MouseMove(pt);  // a real move, not a redraw's
            g_mouse_last = sp;
        } else if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK) {
            MouseClick(pt);
        } else if (msg == WM_RBUTTONDOWN) {
            MenuKey(VK_ESCAPE, false);
        } else if (GET_WHEEL_DELTA_WPARAM(wp)) {
            MenuKey(GET_WHEEL_DELTA_WPARAM(wp) > 0 ? VK_UP : VK_DOWN, false);
        }
        *result = 0;
        return true;
    }
    if (msg == WM_CHAR && g_active && g_edit) {
        EditChar(wchar_t(wp));
        DrawSettings();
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
    if (msg == kTouchDone) {
        EndTouchEdit();
        *result = 0;
        return true;
    }
    if (msg == kOpenSettings || msg == kTouchMenu) {
        if (!g_active) Open(true);
        *result = 0;
        return true;
    }
    if (msg != WM_KEYDOWN && msg != WM_SYSKEYDOWN && msg != WM_KEYUP && msg != WM_SYSKEYUP) return false;
    bool down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
    bool repeat = (lp & (1L << 30)) != 0;
    *result = 0;
#ifndef __ANDROID__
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
#endif
    if (wp == VK_F1) {
        if (down && !repeat) {
            if (!g_active) Open(true);
            else if (touchpad::Editing()) EndTouchEdit();
            else if (g_settings) Close();
        }
        return true;
    }
    if (g_active) {
        if (down) MenuKey(wp, repeat);
        return true;
    }
    if (wp == VK_ESCAPE) {
#ifdef __ANDROID__
        if (down && !repeat) Open(true);  // the system's Back: a phone has no F1, and Quit is in the menu
#else
        if (down && !repeat) Open(false);
#endif
        return true;
    }
    return false;
}

// a menu row or the chat takes letters (not from the pad's letter dial): where it ends, above a phone's keyboard
int Typing() {
    if (!g_active || !g_edit || g_dial) return 0;
    for (auto& [row, r] : g_hits.rows)
        if (ItemAt(row) == g_edit) return std::max(1, int(r.rect.bottom));
    return 1;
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
    // then, once, whether to share the new shaders this PC builds (not while playing online: asked next time)
    static bool asked = false;
    if (!asked) {
        asked = true;
        if (shareshaders::ShouldAsk() && !netplay::Active()) {
            g_asking = true;
            PostMessageW(static_cast<HWND>(app::Window()), kShowConsent, 0, 0);
            audio::SetMuted(true);
            std::unique_lock lock(g_lock);
            g_resume.wait(lock, [] { return !g_asking.load(); });
            lock.unlock();
            audio::SetMuted(false);
        }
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
    if (g_active && !netplay::Active()) {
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
    shareshaders::Start();
}

}  // namespace overlay
