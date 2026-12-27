// see hunter_ui.h
#include "hunter_ui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

// GDI+ wants min and max, which NOMINMAX takes away
namespace Gdiplus {
using std::max;
using std::min;
}  // namespace Gdiplus
#include <objidl.h>
#include <gdiplus.h>
#ifdef _WIN32
#pragma comment(lib, "gdiplus.lib")
#endif

#include "ui_resources.h"

#ifdef _WIN32
#define CONFIG_TOO " or Config.exe"
#else
#define CONFIG_TOO ""  // there is no config program
#endif

namespace hui {

// --- the settings ---------------------------------------------------------------------------------------------------

const char* const kPageName[kPages] = {"VIDEO", "CONTROLS"};
const std::vector<int> kPageItems[kPages] = {{kScale,
#ifndef __ANDROID__  // always the whole screen there
                                              kMode, kWide,
#endif
                                              kVsync, kFps, kAa, kAniso, kTextures},
                                             {kKeyboard, kPrompts, kRumble, kAim, kShare}};

namespace {

const char* const kLabels[kItems] = {"Render scale", "Display mode",    "Widescreen",      "VSync",
                                     "Frame rate",   "Anti-aliasing",   "Anisotropic filter",
                                     "Hi-res textures", "Keyboard and mouse", "Button prompts", "Vibration",
                                     "Aim assist",      "Share new shaders"};
const char* const kScaleText[6] = {"1x  (Xbox, 480 lines)", "2x  (960)", "3x  (1440)", "4x  (1920)", "5x  (2400)",
                                   "Match the screen"};
const char* const kModeText[2] = {"Windowed", "Fullscreen"};
const char* const kWideText[2] = {"Off  (4:3)", "On  (fills the screen)"};
const uint32_t kFpsCap[4] = {30, 60, 1, 0};
const char* const kFpsText[4] = {"30", "60", "Screen refresh", "Uncapped"};
const char* const kAaText[2] = {"Off", "SMAA Ultra"};
const uint32_t kAnisoLevel[5] = {0, 2, 4, 8, 16};
const char* const kAnisoText[5] = {"Off", "2x", "4x", "8x", "16x"};
const char* const kOffOn[2] = {"Off", "On"};
const char* const kPromptText[5] = {"Match what you play with", "Xbox", "PlayStation", "Nintendo", "Keyboard and mouse"};

}  // namespace

const KeyRow kKeys[] = {
    {"Left stick", "W A S D"},
    {"Right stick", "Mouse aim / arrow keys"},
    {"A", "Space"},
    {"B", "Q / Backspace"},
    {"X", "E"},
    {"Y", "R"},
    {"Black", "C"},
    {"White", "F"},
    {"Left trigger", "Right mouse / L Shift"},
    {"Right trigger", "Left mouse / L Ctrl"},
    {"D-pad", "I J K L"},
    {"Start / Back", "Enter / Tab"},
    {"Stick clicks", "Z / X, middle mouse"},
};
const int kKeyCount = int(std::size(kKeys));

const char* Label(int item) { return item >= 0 && item < kItems ? kLabels[item] : ""; }

int Count(int item, bool textures_installed) {
    switch (item) {
        case kScale: return 6;
        case kAniso: case kPrompts: return 5;
        case kFps: return 4;
        case kAim: return 11;
        case kTextures: return textures_installed ? 2 : 0;
        case kMode: case kWide: case kVsync: case kAa: case kKeyboard: case kRumble: case kShare: return 2;
    }
    return 0;
}

int Index(int item, const UiSettings& s) {
    switch (item) {
        case kScale: return s.scale ? std::clamp(s.scale, 1, 5) - 1 : 5;
        case kMode: return s.fullscreen;
        case kWide: return s.widescreen;
        case kVsync: return s.vsync;
        case kFps: return s.fps_cap == 1 ? 2 : s.fps_cap == 0 ? 3 : s.fps_cap <= 30 ? 0 : 1;
        case kAa: return s.smaa;
        case kAniso: {
            int best = 0;
            for (int i = 0; i < 5; i++)
                if (kAnisoLevel[i] <= s.aniso) best = i;
            return best;
        }
        case kTextures: return s.textures;
        case kKeyboard: return s.keyboard;
        case kRumble: return s.rumble;
        case kPrompts: return std::clamp(s.prompts, 0, 4);
        case kAim: return std::clamp(s.aim, 0, 10);
        case kShare: return s.share == 1;
    }
    return 0;
}

std::string Text(int item, const UiSettings& s, bool textures_installed) {
    int v = Index(item, s);
    switch (item) {
        case kScale: return kScaleText[v];
        case kMode: return kModeText[v];
        case kWide: return kWideText[v];
        case kFps: return kFpsText[v];
        case kAa: return kAaText[v];
        case kAniso: return kAnisoText[v];
        case kPrompts: return kPromptText[v];
        case kTextures: return textures_installed ? kOffOn[v] : "Not installed";
        case kVsync: case kKeyboard: case kRumble: return kOffOn[v];
        case kShare: return kOffOn[v];  // not asked yet shows Off: nothing is shared until a yes
        case kAim: return v == 0 ? "Off  (shots go where you aim)" : v == 10 ? "100%  (the original game)"
                                                                           : std::to_string(v * 10) + "%";
    }
    return "";
}

void Set(int item, UiSettings& s, int v) {
    switch (item) {
        case kScale: s.scale = v == 5 ? 0 : v + 1; break;
        case kMode: s.fullscreen = v; break;
        case kWide: s.widescreen = v; break;
        case kVsync: s.vsync = v; break;
        case kFps: s.fps_cap = kFpsCap[v]; break;
        case kAa: s.smaa = v; break;
        case kAniso: s.aniso = kAnisoLevel[v]; break;
        case kTextures: s.textures = v; break;
        case kKeyboard: s.keyboard = v; break;
        case kRumble: s.rumble = v; break;
        case kPrompts: s.prompts = v; break;
        case kAim: s.aim = v; break;
        case kShare: s.share = v; break;
    }
}

void Step(int item, UiSettings& s, int dir, bool textures_installed) {
    int n = Count(item, textures_installed);
    if (item == kAim) Set(item, s, std::clamp(Index(item, s) + dir, 0, n - 1));  // a slider: stops at Off and 100%
    else if (n) Set(item, s, (Index(item, s) + dir + n) % n);
}

// --- drawing --------------------------------------------------------------------------------------------------------

namespace {

struct Rgb {
    int r, g, b;
};
constexpr Rgb kTop{20, 32, 68}, kBottom{6, 10, 24};  // the panel, top to bottom
constexpr COLORREF kSteel = RGB(150, 168, 196);
constexpr COLORREF kSteelDim = RGB(112, 128, 156);
constexpr COLORREF kText = RGB(214, 222, 236);
constexpr COLORREF kTextHi = RGB(255, 255, 255);
constexpr COLORREF kTextDis = RGB(84, 96, 122);
constexpr COLORREF kRed = RGB(214, 32, 38);
constexpr COLORREF kEmber = RGB(255, 178, 92);

// the panel's colours: the game's night blue, or light for Setup's window on a desktop that is not in dark mode
struct Theme {
    Rgb top, bottom, tab_top, tab_bottom, button_top, button_bottom;
    COLORREF frame, line, tab, row, row_line, text, value, info, disabled, arrow, hint, alert, focus;
};
constexpr Theme kNight{kTop, kBottom, {44, 62, 112}, {22, 32, 66}, {34, 52, 98}, {18, 28, 58},
                       kSteelDim, RGB(58, 78, 122), RGB(30, 44, 84), RGB(36, 54, 100), RGB(46, 64, 108), kText,
                       RGB(236, 240, 248), kSteel, kTextDis, kSteelDim, RGB(132, 148, 178), kEmber, kTextHi};
constexpr Theme kDay{{246, 248, 252}, {222, 228, 238}, {255, 255, 255}, {232, 237, 246}, {250, 251, 254}, {214, 221, 234},
                     RGB(120, 134, 160), RGB(168, 180, 202), RGB(206, 214, 228), RGB(255, 255, 255), RGB(196, 205, 221),
                     RGB(28, 38, 60), RGB(16, 24, 42), RGB(70, 84, 112), RGB(150, 160, 178), RGB(96, 110, 138),
                     RGB(78, 90, 116), RGB(176, 40, 20), RGB(190, 24, 32)};
const Theme* theme = &kNight;  // kDay only while DrawPanel draws a light panel

uint32_t Px(int r, int g, int b) { return 0xFF000000u | uint32_t(r) << 16 | uint32_t(g) << 8 | uint32_t(b); }
uint32_t Px(COLORREF c) { return Px(GetRValue(c), GetGValue(c), GetBValue(c)); }
int Lerp(int a, int b, float t) { return int(a + (b - a) * t); }
uint32_t Mix(uint32_t p, int r, int g, int b, float t) {
    int pr = (p >> 16) & 255, pg = (p >> 8) & 255, pb = p & 255;
    return Px(Lerp(pr, r, t), Lerp(pg, g, t), Lerp(pb, b, t));
}

RECT Clip(const Surface& s, RECT r) {
    r.left = std::max<LONG>(r.left, 0);
    r.top = std::max<LONG>(r.top, 0);
    r.right = std::min<LONG>(r.right, s.w);
    r.bottom = std::min<LONG>(r.bottom, s.h);
    return r;
}

void Fill(Surface& s, RECT r, COLORREF c) {
    GdiFlush();
    r = Clip(s, r);
    uint32_t v = Px(c);
    for (int y = r.top; y < r.bottom; y++)
        for (int x = r.left; x < r.right; x++) s.px[size_t(y) * s.w + x] = v;
}

// a see-through fill: t of c over what is there
void Tint(Surface& s, RECT r, COLORREF c, float t) {
    GdiFlush();
    r = Clip(s, r);
    for (int y = r.top; y < r.bottom; y++)
        for (int x = r.left; x < r.right; x++) {
            uint32_t& p = s.px[size_t(y) * s.w + x];
            p = Mix(p, GetRValue(c), GetGValue(c), GetBValue(c), t);
        }
}

void VGradient(Surface& s, RECT r, Rgb a, Rgb b) {
    GdiFlush();
    RECT c = Clip(s, r);
    int h = std::max<int>(r.bottom - r.top - 1, 1);
    for (int y = c.top; y < c.bottom; y++) {
        float t = float(y - r.top) / h;
        uint32_t v = Px(Lerp(a.r, b.r, t), Lerp(a.g, b.g, t), Lerp(a.b, b.b, t));
        for (int x = c.left; x < c.right; x++) s.px[size_t(y) * s.w + x] = v;
    }
}

void HGradient(Surface& s, RECT r, Rgb a, Rgb b) {
    GdiFlush();
    RECT c = Clip(s, r);
    int w = std::max<int>(r.right - r.left - 1, 1);
    for (int y = c.top; y < c.bottom; y++)
        for (int x = c.left; x < c.right; x++) {
            float t = float(x - r.left) / w;
            s.px[size_t(y) * s.w + x] = Px(Lerp(a.r, b.r, t), Lerp(a.g, b.g, t), Lerp(a.b, b.b, t));
        }
}

void Frame(Surface& s, RECT r, COLORREF c, int width) {
    Fill(s, {r.left, r.top, r.right, r.top + width}, c);
    Fill(s, {r.left, r.bottom - width, r.right, r.bottom}, c);
    Fill(s, {r.left, r.top, r.left + width, r.bottom}, c);
    Fill(s, {r.right - width, r.top, r.right, r.bottom}, c);
}

HFONT Font(int height, int weight, const char* face) {
    return CreateFontA(-std::max(height, 6), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0,
                       face);
}
HFONT Title(int h) { return Font(h, FW_NORMAL, "Impact"); }
HFONT Body(int h) { return Font(h, FW_NORMAL, "Bahnschrift SemiCondensed"); }
HFONT BodyBold(int h) { return Font(h, FW_SEMIBOLD, "Bahnschrift SemiCondensed"); }

void Text(Surface& s, RECT r, const std::string& t, HFONT f, COLORREF c, UINT fmt) {
    HGDIOBJ old = SelectObject(s.dc, f);
    SetBkMode(s.dc, TRANSPARENT);
    SetTextColor(s.dc, c);
    DrawTextA(s.dc, t.c_str(), -1, &r, fmt | DT_NOPREFIX);
    SelectObject(s.dc, old);
}

// the HUNTER logo's fire: a black edge, then pale yellow at the top through orange to red, by coverage
void FireText(Surface& s, RECT r, const std::string& t, HFONT f, UINT fmt) {
    int w = r.right - r.left, h = r.bottom - r.top;
    if (w <= 0 || h <= 0) return;
    LOGFONTA lf{};
    GetObjectA(f, sizeof(lf), &lf);
    int edge = std::max(1, int(-lf.lfHeight) / 16);
    HGDIOBJ old = SelectObject(s.dc, f);
    SetBkMode(s.dc, TRANSPARENT);
    SetTextColor(s.dc, RGB(6, 2, 2));
    for (int dy = -edge; dy <= edge; dy++)
        for (int dx = -edge; dx <= edge; dx++) {
            if (!dx && !dy) continue;
            RECT o{r.left + dx, r.top + dy, r.right + dx, r.bottom + dy};
            DrawTextA(s.dc, t.c_str(), -1, &o, fmt | DT_NOPREFIX);
        }
    SelectObject(s.dc, old);
    // the letters' coverage, white on black, in a DIB of their own
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(bi.bmiHeader), w, -h, 1, 32, BI_RGB};
    void* bits = nullptr;
    HDC mdc = CreateCompatibleDC(s.dc);
    HBITMAP bm = CreateDIBSection(s.dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!mdc || !bm || !bits) {
        if (bm) DeleteObject(bm);
        if (mdc) DeleteDC(mdc);
        return;
    }
    HGDIOBJ oldb = SelectObject(mdc, bm);
    old = SelectObject(mdc, f);
    SetBkMode(mdc, TRANSPARENT);
    SetTextColor(mdc, RGB(255, 255, 255));
    RECT local{0, 0, w, h};
    DrawTextA(mdc, t.c_str(), -1, &local, fmt | DT_NOPREFIX);
    GdiFlush();
    auto* m = static_cast<uint32_t*>(bits);
    // the gradient spans the letters' own height
    int top = h, bottom = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (m[size_t(y) * w + x] & 0xFF) {
                top = std::min(top, y);
                bottom = std::max(bottom, y);
                break;
            }
    if (bottom <= top) bottom = top + 1;
    for (int y = 0; y < h; y++) {
        int sy = r.top + y;
        if (sy < 0 || sy >= s.h) continue;
        float t = std::clamp(float(y - top) / (bottom - top), 0.0f, 1.0f);
        int cr, cg, cb;
        if (t < 0.35f) {
            float k = t / 0.35f;
            cr = 255, cg = Lerp(238, 170, k), cb = Lerp(160, 60, k);
        } else if (t < 0.7f) {
            float k = (t - 0.35f) / 0.35f;
            cr = Lerp(255, 236, k), cg = Lerp(170, 76, k), cb = Lerp(60, 24, k);
        } else {
            float k = (t - 0.7f) / 0.3f;
            cr = Lerp(236, 160, k), cg = Lerp(76, 16, k), cb = Lerp(24, 12, k);
        }
        for (int x = 0; x < w; x++) {
            int sx = r.left + x;
            if (sx < 0 || sx >= s.w) continue;
            int cov = m[size_t(y) * w + x] & 0xFF;
            if (cov) {
                uint32_t& p = s.px[size_t(sy) * s.w + sx];
                p = Mix(p, cr, cg, cb, cov / 255.0f);
            }
        }
    }
    SelectObject(mdc, old);
    SelectObject(mdc, oldb);
    DeleteObject(bm);
    DeleteDC(mdc);
}

HBITMAP Art(int id) {
    static HBITMAP cache[2] = {};
    int slot = id == IDB_UI_STRIP ? 0 : 1;
    if (!cache[slot])
        cache[slot] = static_cast<HBITMAP>(
            LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(id), IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION));
    return cache[slot];
}

// the side art, scaled to r, blended at its right edge into the panel's gradient
void Strip(Surface& s, RECT r, RECT panel) {
    HBITMAP bm = Art(IDB_UI_STRIP);
    if (!bm) return;
    BITMAP info{};
    GetObject(bm, sizeof(info), &info);
    HDC src = CreateCompatibleDC(s.dc);
    HGDIOBJ old = SelectObject(src, bm);
    SetStretchBltMode(s.dc, HALFTONE);
    SetBrushOrgEx(s.dc, 0, 0, nullptr);
    // keep the art's shape: fit its width, crop the bottom
    int w = r.right - r.left, h = r.bottom - r.top;
    int sh = std::min<int>(info.bmHeight, int(int64_t(h) * info.bmWidth / std::max(w, 1)));
    StretchBlt(s.dc, r.left, r.top, w, h, src, 0, 0, info.bmWidth, sh, SRCCOPY);
    SelectObject(src, old);
    DeleteDC(src);
    GdiFlush();
    RECT c = Clip(s, r);
    int ph = std::max<int>(panel.bottom - panel.top - 1, 1);
    for (int y = c.top; y < c.bottom; y++) {
        float ty = float(y - panel.top) / ph;
        int br = Lerp(theme->top.r, theme->bottom.r, ty), bg = Lerp(theme->top.g, theme->bottom.g, ty), bb = Lerp(theme->top.b, theme->bottom.b, ty);
        for (int x = c.left; x < c.right; x++) {
            float tx = std::clamp((float(x - r.left) / w - 0.6f) / 0.4f, 0.0f, 1.0f);
            uint32_t& p = s.px[size_t(y) * s.w + x];
            p = Mix(p | 0xFF000000u, br, bg, bb, tx * tx);
        }
    }
}

// the glyph with its glow (premultiplied), size x size at (x, y), alpha 0..255
void Glyph(Surface& s, int x, int y, int size, int alpha = 255) {
    HBITMAP bm = Art(IDB_UI_GLYPH);
    if (!bm || size <= 0) return;
    BITMAP info{};
    GetObject(bm, sizeof(info), &info);
    HDC src = CreateCompatibleDC(s.dc);
    HGDIOBJ old = SelectObject(src, bm);
    BLENDFUNCTION bf{AC_SRC_OVER, 0, BYTE(alpha), AC_SRC_ALPHA};
    GdiAlphaBlend(s.dc, x, y, size, size, src, 0, 0, info.bmWidth, info.bmHeight, bf);
    SelectObject(src, old);
    DeleteDC(src);
}

// the panel's frame: steel outside, a red line inside
void Chrome(Surface& s, RECT r, int u) {
    int w = std::max(2, u / 22);
    Frame(s, r, theme->frame, w);
    RECT in = r;
    InflateRect(&in, -w * 3, -w * 3);
    Frame(s, in, RGB(150, 22, 28), std::max(1, w / 2));
}

// a 128 x 128 BGRA picture shrunk to size, each pixel the mean of those it covers
void Icon(Surface& s, int x, int y, int size, const uint32_t* px) {
    GdiFlush();
    constexpr int n = 128;
    for (int dy = std::max(0, -y); dy < size && y + dy < s.h; dy++)
        for (int dx = std::max(0, -x); dx < size && x + dx < s.w; dx++) {
            int x0 = dx * n / size, x1 = std::max((dx + 1) * n / size, x0 + 1);
            int y0 = dy * n / size, y1 = std::max((dy + 1) * n / size, y0 + 1);
            uint32_t a = 0, r = 0, g = 0, b = 0;
            for (int j = y0; j < y1; j++)
                for (int i = x0; i < x1; i++) {
                    uint32_t v = px[j * n + i], w = v >> 24;
                    a += w, r += (v >> 16 & 255) * w, g += (v >> 8 & 255) * w, b += (v & 255) * w;
                }
            if (!a) continue;
            uint32_t& p = s.px[size_t(y + dy) * s.w + x + dx];
            p = Mix(p, int(r / a), int(g / a), int(b / a), float(a) / float((x1 - x0) * (y1 - y0) * 255));
        }
}

void DrawButton(Surface& s, Button& b, int u) {
    RECT r = b.rect;
    if (b.primary) HGradient(s, r, {214, 34, 40}, {120, 12, 18});
    else VGradient(s, r, theme->button_top, theme->button_bottom);
    if (b.hover) Tint(s, r, RGB(255, 255, 255), 0.12f);
    Frame(s, r, b.focused ? b.primary && theme == &kDay ? RGB(60, 4, 8) : theme->focus : b.primary ? RGB(255, 140, 90) : theme->frame, b.focused ? std::max(2, u / 16) : 1);
    HFONT f = Title(u * 52 / 100);
    SIZE ext{};
    HGDIOBJ old = SelectObject(s.dc, f);
    GetTextExtentPoint32A(s.dc, b.label.c_str(), int(b.label.size()), &ext);
    SelectObject(s.dc, old);
    if (int room = r.right - r.left - u / 3; ext.cx > room && ext.cx > 0) {  // a wider font than Windows': smaller
        DeleteObject(f);
        f = Title(u * 52 / 100 * room / ext.cx);
    }
    Text(s, r, b.label, f, b.primary ? kTextHi : b.focused ? theme->focus : theme->text, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    DeleteObject(f);
}

// layout, in units of u (a row's pitch)
struct Layout {
    int strip_w, body_w, pad, header, buttons, footer;
};
Layout Measure(const Panel& p, int u) {
    Layout l;
    l.strip_w = p.strip ? u * 6 : 0;
    l.body_w = u * 16;
    l.pad = u / 2;
    l.header = u * 27 / 10;
    l.buttons = p.buttons.empty() ? 0 : u * 14 / 10;
    l.footer = u * 11 / 10;
    return l;
}

}  // namespace

// --- the chat (from NHL Hitz Pro's nhl_ui.c page_chat): GDI+ for the round shapes and smooth text -------------------
// Laid out in Hitz Pro's units: the card is 624 wide; k turns them into pixels.

const char* const kDial[8] = {"abcd", "efgh", "ijkl", "mnop", "qrst", "uvwx", "yz.,", "?!'-"};

namespace {

namespace gp = Gdiplus;

void GdipStart() {
    static ULONG_PTR token = [] {
        gp::GdiplusStartupInput in;
        ULONG_PTR t = 0;
        gp::GdiplusStartup(&t, &in, nullptr);
        return t;
    }();
    (void)token;
}

gp::Color Col(uint32_t rgb, int a = 255) { return gp::Color(BYTE(a), BYTE(rgb >> 16), BYTE(rgb >> 8), BYTE(rgb)); }
std::wstring Wide(const std::string& s) { return std::wstring(s.begin(), s.end()); }

enum Align { kLeft, kCenter, kRight };
enum Weight { kReg, kSemi, kBold };

// a card's drawing: Hitz Pro's units from (ox, oy), k pixels each
struct Pen2 {
    gp::Graphics& g;
    float ox, oy, k;
    float X(float x) const { return ox + x * k; }
    float Y(float y) const { return oy + y * k; }

    void RRectPath(gp::GraphicsPath& p, float x0, float y0, float x1, float y1, float r) const {
        r = std::min({r, (x1 - x0) / 2, (y1 - y0) / 2}) * k;
        float a = X(x0), b = Y(y0), c = X(x1), d = Y(y1), dd = std::max(r * 2, 0.5f);
        p.AddArc(a, b, dd, dd, 180, 90);
        p.AddArc(c - dd, b, dd, dd, 270, 90);
        p.AddArc(c - dd, d - dd, dd, dd, 0, 90);
        p.AddArc(a, d - dd, dd, dd, 90, 90);
        p.CloseFigure();
    }
    void RRect(float x0, float y0, float x1, float y1, float r, uint32_t rgb, int a = 255) const {
        gp::GraphicsPath p;
        RRectPath(p, x0, y0, x1, y1, r);
        gp::SolidBrush b(Col(rgb, a));
        g.FillPath(&b, &p);
    }
    void RRectLine(float x0, float y0, float x1, float y1, float r, float w, uint32_t rgb) const {
        gp::GraphicsPath p;
        RRectPath(p, x0, y0, x1, y1, r);
        gp::Pen pen(Col(rgb), w * k);
        g.DrawPath(&pen, &p);
    }
    void Rect(float x0, float y0, float x1, float y1, uint32_t rgb) const {
        gp::SolidBrush b(Col(rgb));
        g.FillRectangle(&b, X(x0), Y(y0), (x1 - x0) * k, (y1 - y0) * k);
    }
    void Line(float x0, float y0, float x1, float y1, float w, uint32_t rgb) const {
        gp::Pen pen(Col(rgb), w * k);
        g.DrawLine(&pen, X(x0), Y(y0), X(x1), Y(y1));
    }
    void Circle(float cx, float cy, float r, uint32_t rgb) const {
        gp::SolidBrush b(Col(rgb));
        g.FillEllipse(&b, X(cx - r), Y(cy - r), 2 * r * k, 2 * r * k);
    }
    void Tri(float x0, float y0, float x1, float y1, float x2, float y2, uint32_t rgb) const {
        gp::PointF p[3] = {{X(x0), Y(y0)}, {X(x1), Y(y1)}, {X(x2), Y(y2)}};
        gp::SolidBrush b(Col(rgb));
        g.FillPolygon(&b, p, 3);
    }
    void Poly(const std::vector<gp::PointF>& p, uint32_t rgb, uint32_t edge = 0, float w = 0) const {
        gp::SolidBrush b(Col(rgb));
        g.FillPolygon(&b, p.data(), int(p.size()));
        if (w > 0) {
            gp::Pen pen(Col(edge), w * k);
            g.DrawPolygon(&pen, p.data(), int(p.size()));
        }
    }
    gp::Font Font(float size, Weight w) const {
        return gp::Font(w == kReg ? L"Segoe UI" : w == kSemi ? L"Segoe UI Semibold" : L"Segoe UI", size * k,
                        w == kBold ? gp::FontStyleBold : gp::FontStyleRegular, gp::UnitPixel);
    }
    float Width(const std::string& s, float size, Weight w) const {
        if (s.empty()) return 0;
        gp::Font f = Font(size, w);
        gp::RectF out;
        std::wstring ws = Wide(s);
        gp::StringFormat fmt(gp::StringFormat::GenericTypographic());
        fmt.SetFormatFlags(fmt.GetFormatFlags() | gp::StringFormatFlagsMeasureTrailingSpaces);
        g.MeasureString(ws.c_str(), int(ws.size()), &f, gp::PointF(0, 0), &fmt, &out);
        return out.Width / k;
    }
    // text centred on y; maxw > 0 ends it with dots past that width
    void Text(float x, float y, const std::string& s, float size, uint32_t rgb, Weight w, Align al, float maxw = 0) const {
        if (s.empty()) return;
        gp::Font f = Font(size, w);
        gp::SolidBrush b(Col(rgb));
        gp::StringFormat fmt(gp::StringFormat::GenericTypographic());
        fmt.SetFormatFlags(fmt.GetFormatFlags() | gp::StringFormatFlagsNoWrap | gp::StringFormatFlagsMeasureTrailingSpaces);
        fmt.SetTrimming(gp::StringTrimmingEllipsisCharacter);
        fmt.SetLineAlignment(gp::StringAlignmentCenter);
        fmt.SetAlignment(al == kLeft ? gp::StringAlignmentNear : al == kCenter ? gp::StringAlignmentCenter : gp::StringAlignmentFar);
        float wpx = (maxw > 0 ? maxw : 2000) * k, hpx = size * 2 * k;
        float left = al == kLeft ? X(x) : al == kCenter ? X(x) - wpx / 2 : X(x) - wpx;
        std::wstring ws = Wide(s);
        g.DrawString(ws.c_str(), int(ws.size()), &f, gp::RectF(left, Y(y) - hpx / 2, wpx, hpx), &fmt, &b);
    }
};

// word wrap into at most maxn lines of maxw; a word longer than a line is cut; more than fits ends with dots
std::vector<std::string> Wrap(const Pen2& c, const std::string& text, float size, Weight w, float maxw, int maxn,
                              float* widest) {
    std::vector<std::string> out;
    std::string cur;
    size_t at = 0;
    bool more = false;
    while (at < text.size()) {
        while (at < text.size() && text[at] == ' ') at++;
        if (at >= text.size()) break;
        size_t e = text.find(' ', at);
        std::string word = text.substr(at, e == std::string::npos ? std::string::npos : e - at);
        std::string t = cur.empty() ? word : cur + " " + word;
        if (c.Width(t, size, w) <= maxw) {
            cur = t;
            at += word.size();
            continue;
        }
        if (!cur.empty()) {
            if (int(out.size()) == maxn) { more = true; break; }
            out.push_back(cur);
            cur.clear();
            continue;
        }
        size_t n = 1;
        while (n < word.size() && c.Width(word.substr(0, n + 1), size, w) <= maxw) n++;
        if (int(out.size()) == maxn) { more = true; break; }
        out.push_back(word.substr(0, n));
        at += n;
    }
    if (!cur.empty()) {
        if (int(out.size()) < maxn) out.push_back(cur);
        else more = true;
    }
    if (more && !out.empty() && out.back().size() > 3) out.back().replace(out.back().size() - 3, 3, "...");
    *widest = 0;
    for (const std::string& l : out) *widest = std::max(*widest, c.Width(l, size, w));
    return out;
}

// a message bubble with its tail at the bottom corner; its height, -1 when it does not fit under top_limit
float Bubble(const Pen2& c, float bottom, float xl, float xr, float top_limit, bool mine, const std::string& s, float size,
             float maxw) {
    const float padx = 13, pady = 6, lh = size * 1.3f;
    float widest;
    std::vector<std::string> ln = Wrap(c, s, size, kReg, maxw, 4, &widest);
    if (ln.empty()) return 0;
    float bw = widest + 2 * padx, bh = ln.size() * lh + 2 * pady;
    if (bottom - bh < top_limit) return -1;
    uint32_t fill = mine ? 0x0A84FF : 0xE5E5EA, ink = mine ? 0xFFFFFF : 0x111114;
    float y0 = bottom - bh, x0, x1;
    if (mine) {
        x1 = xr;
        x0 = x1 - bw;
    } else {
        x0 = xl;
        x1 = x0 + bw;
    }
    c.RRect(x0, y0, x1, bottom, 18, fill);
    if (mine) c.Tri(x1 - 10, bottom - 14, x1 + 7, bottom + 1, x1 - 18, bottom - 2, fill);
    else c.Tri(x0 + 10, bottom - 14, x0 - 7, bottom + 1, x0 + 18, bottom - 2, fill);
    for (size_t i = 0; i < ln.size(); i++) c.Text(x0 + padx, y0 + pady + lh * i + lh / 2, ln[i], size, ink, kReg, kLeft);
    return bh;
}

// a dark key cap with a button's name, then what it does
void Keycap(const Pen2& c, float x, float y, const char* key, const char* what) {
    float w = c.Width(key, 12, kBold) + 12;
    c.RRect(x, y - 10, x + w, y + 10, 6, 0x282E3A);
    c.Text(x + 6, y, key, 12, 0xFFFFFF, kBold, kLeft);
    c.Text(x + w + 6, y, what, 13.5f, 0x464E5A, kReg, kLeft);
}

uint32_t PadCol(int k) {  // A B X Y
    static const uint32_t col[4] = {0x5DB043, 0xE0443C, 0x2F7FD8, 0xF2B824};
    return col[k];
}

uint32_t Mix(uint32_t a, uint32_t b, float t) {
    auto ch = [&](int s) { return uint32_t(((a >> s) & 255) + (int(((b >> s) & 255)) - int((a >> s) & 255)) * t) & 255; };
    return ch(16) << 16 | ch(8) << 8 | ch(0);
}

// the pad's letter dial: 8 slices around a puck, the slice the left stick points at in gold with its letters on the
// face buttons; the key caps beside it; the words to take above the message box
void Dial(const Pen2& c, const Chat& ch, float dy, float words_y) {
    static const float DX[4] = {0, 1, -1, 0}, DY[4] = {1, 0, 0, -1};  // A bottom, B right, X left, Y top
    const float cx = 232, cy = 154 + dy, R = 92, r0 = 28, pi = 3.14159265f;
    for (int i = 0; i < 8; i++) {
        float a0 = (-90 + i * 45 - 22.5f) * pi / 180, a1 = a0 + 45 * pi / 180;
        std::vector<gp::PointF> p;
        for (int k = 0; k <= 16; k++) {
            float a = a0 + (a1 - a0) * k / 16;
            p.push_back({c.X(cx + R * std::cos(a)), c.Y(cy + R * std::sin(a))});
        }
        for (int k = 0; k <= 2; k++) {
            float a = a1 - (a1 - a0) * k / 2;
            p.push_back({c.X(cx + r0 * std::cos(a)), c.Y(cy + r0 * std::sin(a))});
        }
        c.Poly(p, i == ch.dial_slice ? 0xFFD65A : i % 2 ? 0xE2E7EF : 0xEAEEF4, 0xC8CFDA, 1);
    }
    c.Circle(cx, cy, r0 - 3, 0x181C24);
    float px = 0, py = 0;
    if (ch.dial_slice >= 0) {
        float a = (-90 + ch.dial_slice * 45) * pi / 180;
        px = 13 * std::cos(a);
        py = 13 * std::sin(a);
    }
    c.Circle(cx + px, cy + py, 7, 0xFFC428);
    for (int i = 0; i < 8; i++) {
        float a = (-90 + i * 45) * pi / 180;
        float mx = cx + 62 * std::cos(a), my = cy + 62 * std::sin(a);
        bool big = i == ch.dial_slice;
        float off = big ? 17.f : 13.f;
        for (int k = 0; k < 4 && kDial[i][k]; k++) {
            char l = kDial[i][k];
            if (ch.dial_caps && l >= 'a' && l <= 'z') l = char(l - 32);
            std::string s(1, l);
            float x = mx + DX[k] * off, y = my + DY[k] * off;
            if (big) {
                c.Circle(x, y, 11, PadCol(k));
                c.Text(x, y + 0.5f, s, 15, k == 0 || k == 3 ? 0x0C1E08 : 0xFFFFFF, kBold, kCenter);
            } else {
                c.Text(x, y, s, 13.5f, Mix(PadCol(k), 0, 0.25f), kSemi, kCenter);
            }
        }
    }
    float ky = 78 + dy;
    Keycap(c, 12, ky, "L-STICK", "letters");
    Keycap(c, 12, ky + 26, "LB", "delete");
    Keycap(c, 12, ky + 52, "RB", "space");
    Keycap(c, 12, ky + 78, "LT", ch.dial_caps ? "small" : "capitals");
    Keycap(c, 12, ky + 104, "START", "send");
    Keycap(c, 12, ky + 130, "BACK", "done");
    Keycap(c, 12, ky + 156, "R-STICK", "a word");
    // the words: flick the right stick left, up or right
    const float cw = 100, gap = 8, x = 178 - (3 * cw + 2 * gap) / 2;
    for (size_t i = 0; i < ch.words.size() && i < 3; i++) {
        float x0 = x + i * (cw + gap), x1 = x0 + cw, ax = x0 + 16, ay = words_y;
        c.RRect(x0, ay - 11, x1, ay + 11, 11, 0xFFFFFF);
        c.RRectLine(x0, ay - 11, x1, ay + 11, 11, 1.4f, 0x0A84FF);
        if (i == 0) c.Tri(ax - 5, ay, ax + 4, ay - 5, ax + 4, ay + 5, 0x0A84FF);
        else if (i == 1) c.Tri(ax, ay - 5, ax + 5, ay + 4, ax - 5, ay + 4, 0x0A84FF);
        else c.Tri(ax + 5, ay, ax - 4, ay - 5, ax - 4, ay + 5, 0x0A84FF);
        c.Text((x0 + x1) / 2 + 6, ay, ch.words[i], 14, 0x141820, kSemi, kCenter, cw - 30);
    }
}

// the messages, newest at the bottom (y), up to top
void Lines(const Pen2& c, const Chat& ch, float xl, float xr, float y, float top, float size, float maxw) {
    for (int i = int(ch.lines.size()) - 1; i >= 0; i--) {
        const ChatLine& l = ch.lines[size_t(i)];
        if (l.who == 2) {
            if (y - 20 < top) break;
            c.Text((xl + xr) / 2, y - 10, l.text, size - 3, 0x78808C, kReg, kCenter, xr - xl);
            y -= 27;
            continue;
        }
        bool named = l.who == 0 && !l.name.empty();
        float h = Bubble(c, y, xl, xr, top + (named ? 17 : 0), l.who == 1, l.text, size, maxw);
        if (h < 0) break;
        if (named) {
            c.Text(xl + 6, y - h - 9, l.name, size - 3.5f, l.color ? l.color : 0x5A626E, kSemi, kLeft, xr - xl);
            h += 17;
        }
        y -= h + 7;
    }
}

void PhoneChip(const Pen2& c, const Chat& ch, float y) {
    const float x0 = 544, x1 = 612;
    bool on = ch.phone == 2;
    c.RRect(x0, y - 8, x1, y + 8, 8, on ? 0x0A84FF : 0xFFFFFF);
    c.RRectLine(x0, y - 8, x1, y + 8, 8, 1.4f, 0x0A84FF);
    c.RRect(x0 + 9, y - 5.5f, x0 + 16, y + 5.5f, 1.5f, on ? 0xFFFFFF : 0x0A84FF);
    c.RRect(x0 + 10.4f, y - 4, x0 + 14.6f, y + 3, 0.5f, on ? 0x0A84FF : 0xFFFFFF);
    c.Text(x0 + 21, y, "PHONE", 11, on ? 0xFFFFFF : 0x0A84FF, kBold, kLeft);
}

void PhoneCard(const Pen2& c, const Chat& ch, float top, float bottom) {
    const float x0 = 18, x1 = 606, y0 = top + 4, y1 = bottom, qs = y1 - y0 - 20;
    float tx = x0 + 12, y;
    c.RRect(x0, y0, x1, y1, 12, 0xD6DBE3);
    c.RRect(x0 + 1, y0 + 1, x1 - 1, y1 - 1, 11, 0xFFFFFF);
    if (ch.qr && ch.qr_n > 0) {
        const int n = ch.qr_n;
        const float m = qs / float(n + 4), qx = x0 + 10 + 2 * m, qy = y0 + 10 + 2 * m;
        gp::SolidBrush b(Col(0));
        c.g.SetSmoothingMode(gp::SmoothingModeNone);
        for (int j = 0; j < n; j++)
            for (int i = 0; i < n; i++)
                if (ch.qr[j * n + i])
                    c.g.FillRectangle(&b, c.X(qx + i * m), c.Y(qy + j * m), m * c.k + 0.5f, m * c.k + 0.5f);
        c.g.SetSmoothingMode(gp::SmoothingModeAntiAlias);
        tx = x0 + 20 + qs + 6;
    }
    float w = x1 - tx - 12;
    y = y0 + 26;
    c.Text(tx, y, "Chat on your phone", 19, 0x141820, kBold, kLeft, w);
    y += 26;
    for (const char* l : {"Point your phone's camera at the code and", "open the link. The phone must be on this",
                          "PC's Wi-Fi, or the same VPN (Tailscale ...).", "Nothing to install."}) {
        c.Text(tx, y, l, 13.5f, 0x464E5A, kReg, kLeft, w);
        y += 18;
    }
    y += 8;
    if (!ch.phone_url.empty()) {
        c.Text(tx, y, "Or type:", 12.5f, 0x6E7682, kReg, kLeft);
        y += 18;
        c.RRect(tx, y - 11, x1 - 12, y + 11, 5, 0xECEFF4);
        c.Text(tx + 8, y, ch.phone_url, 13, 0x141820, kSemi, kLeft, x1 - 12 - tx - 16);
        y += 28;
    }
    if (!ch.phone_note.empty()) {
        if (ch.phone_ok) c.Circle(tx + 5, y, 5, 0x3DDC84);
        c.Text(tx + (ch.phone_ok ? 16 : 0), y, ch.phone_note, 13, 0x464E5A, kReg, kLeft, x1 - tx - 30);
    }
}

// the chat card in r (pixels)
void DrawChatCard(Surface& s, const Chat& ch, RECT r) {
    GdipStart();
    GdiFlush();
    gp::Bitmap bmp(s.w, s.h, s.w * 4, PixelFormat32bppPARGB, reinterpret_cast<BYTE*>(s.px));
    gp::Graphics g(&bmp);
    g.SetSmoothingMode(gp::SmoothingModeAntiAlias);
    g.SetTextRenderingHint(gp::TextRenderingHintAntiAliasGridFit);
    g.SetPixelOffsetMode(gp::PixelOffsetModeHalf);
    float k = float(r.right - r.left) / 624.f;
    Pen2 c{g, float(r.left), float(r.top), k};
    float H = float(r.bottom - r.top) / k;  // the card's height in its units
    c.RRect(0, 0, 624, H, 16, 0xF4F6FA);
    float top = 64;
    if (!ch.seats.empty()) {  // the players: P1..P4 cards, then the status line
        const float cw = 143, gap = 8, cx0 = 312 - (4 * cw + 3 * gap) / 2;
        int n = ch.no_open ? int(ch.seats.size()) : 4;
        for (int i = 0; i < n && i < 4; i++) {
            const ChatSeat* t = i < int(ch.seats.size()) ? &ch.seats[size_t(i)] : nullptr;
            bool open = !t || t->name.empty();
            float a = cx0 + i * (cw + gap), b = a + cw;
            c.RRect(a, 8, b, 44, 8, open ? 0xE8EBF0 : 0xFFFFFF);
            bool you = t && t->you && !open;
            c.RRectLine(a, 8, b, 44, 8, you ? 2.f : 1.f, you ? 0xFFC428 : 0xD0D5DD);
            c.RRect(a + 6, 14, a + 34, 38, 6, open ? 0xA0A6B0 : t->color);
            c.Text(a + 20, 26, "P" + std::to_string(i + 1), 13, 0xFFFFFF, kBold, kCenter);
            c.Text(a + 42, 19, open ? "Open" : t->name, 15, open ? 0x8A929E : 0x141820, open ? kReg : kBold, kLeft, cw - 48);
            c.Text(a + 42, 35, open ? "waiting..." : t->sub, 12, 0x6E7682, kReg, kLeft, cw - 48);
        }
        c.Text(312, 58, ch.status, 14, 0x6E7682, kReg, kCenter, ch.phone ? 400 : 584);
        c.Line(10, 72, 614, 72, 1.2f, 0xD6DBE3);
        top = 78;
        if (ch.phone) PhoneChip(c, ch, 58);
    } else {
        c.Text(312, 20, ch.title, 21, 0x141820, kBold, kCenter, 584);
        c.Text(312, 42, ch.status, 14, 0x6E7682, kReg, kCenter, 584);
        c.Line(10, 58, 614, 58, 1.2f, 0xD6DBE3);
        if (ch.phone) PhoneChip(c, ch, 31);
    }
    float bottom = H - 54, iy = H - 26;
    if (ch.phone == 2) {
        PhoneCard(c, ch, top, bottom);
    } else if (ch.dial) {  // the dial on the left, the chat beside it
        float dy = (H - 340) / 2 + (top - 78) / 2;
        Dial(c, ch, dy, H - 63);
        c.Line(344, top + 4, 344, bottom - 4, 1.2f, 0xD6DBE3);
        Lines(c, ch, 362, 606, bottom, top, 14.5f, 196);
    } else {
        Lines(c, ch, 18, 606, bottom, top, 17, 360);
    }
    // the input: a pill (gold edge when it has the cursor) and the round send button
    c.RRect(18, iy - 18, 560, iy + 18, 18, 0xFFFFFF);
    c.RRectLine(18, iy - 18, 560, iy + 18, 18, ch.input_sel ? 2.4f : 1.2f, ch.input_sel ? 0xFFC428 : 0xC8CED8);
    if (!ch.input.empty()) {
        c.Text(36, iy, ch.input + (ch.typing ? "_" : ""), 18, 0x141820, kReg, kLeft, 560 - 36 - 18);
    } else {
        c.Text(36, iy, ch.typing ? "_" : "Type a message", 18, ch.typing ? 0x141820 : 0x9AA2AE, kReg, kLeft);
    }
    c.Circle(588, iy, 18, 0x0A84FF);
    c.Tri(582, iy - 9, 597, iy, 582, iy + 9, 0xFFFFFF);
}

}  // namespace

void DrawToast(Surface& s, int w, int h, const std::string& name, const std::string& text, bool alert, RECT* drawn) {
    GdipStart();
    GdiFlush();
    gp::Bitmap bmp(s.w, s.h, s.w * 4, PixelFormat32bppPARGB, reinterpret_cast<BYTE*>(s.px));
    gp::Graphics g(&bmp);
    g.SetSmoothingMode(gp::SmoothingModeAntiAlias);
    g.SetTextRenderingHint(gp::TextRenderingHintAntiAliasGridFit);
    float k = std::max(0.6f, std::min(float(h) / 720.f, float(w) / 1100.f));
    const float TW = 460, TH = 96;
    float ox = (w - TW * k) / 2, oy = 18 * k;
    Pen2 c{g, ox, oy, k};
    {
        gp::GraphicsPath p;
        c.RRectPath(p, 2, 2, TW - 2, TH - 2, 18);
        gp::LinearGradientBrush b(gp::PointF(0, c.Y(2)), gp::PointF(0, c.Y(TH - 2)), Col(alert ? 0x6E1218 : 0x16305C, 238),
                                  Col(alert ? 0x34080C : 0x0A1834, 238));
        g.FillPath(&b, &p);
        gp::Pen pen(Col(0xFFC428), 2 * k);
        g.DrawPath(&pen, &p);
    }
    c.Circle(40, TH / 2, 22, alert ? 0xD62026 : 0x0A84FF);
    if (alert) {
        c.Text(40, TH / 2, "!", 26, 0xFFFFFF, kBold, kCenter);
    } else {
        c.RRect(28, TH / 2 - 11, 52, TH / 2 + 6, 6, 0xFFFFFF);  // a speech bubble
        c.Tri(32, TH / 2 + 4, 32, TH / 2 + 12, 40, TH / 2 + 4, 0xFFFFFF);
    }
    c.Text(76, 24, name, 17, 0xFFC428, kBold, kLeft, TW - 96);
    float widest;
    std::vector<std::string> ln = Wrap(c, text, 17, kReg, TW - 96, 2, &widest);
    for (size_t i = 0; i < ln.size(); i++) c.Text(76, 50.f + i * 22, ln[i], 17, 0xFFFFFF, kReg, kLeft);
    if (drawn) *drawn = {LONG(ox), LONG(oy), LONG(ox + TW * k) + 1, LONG(oy + TH * k) + 1};
}

SIZE PanelSize(const Panel& p, int u) {
    Layout l = Measure(p, u);
    return {l.strip_w + l.body_w + l.pad * 2, l.header + p.slots * u + l.buttons + l.footer + l.pad};
}

void DrawPanel(Surface& s, Panel& p, int x, int y, int u) {
    theme = p.light ? &kDay : &kNight;
    Layout l = Measure(p, u);
    SIZE size = PanelSize(p, u);
    p.rect = {x, y, x + size.cx, y + size.cy};
    VGradient(s, p.rect, theme->top, theme->bottom);
    if (p.strip) Strip(s, {x, y, x + l.strip_w, y + size.cy}, p.rect);
    int bx = x + l.strip_w + l.pad, br = bx + l.body_w;

    // the glyph and the title in the logo's fire
    int gy = y + u * 3 / 10, gs = u * 12 / 10;
    Glyph(s, bx - u / 10, gy, gs);
    HFONT ft = Title(u * 102 / 100);
    FireText(s, {bx + gs + u / 6, gy - u / 10, br, gy + gs + u / 10}, p.title, ft, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    DeleteObject(ft);

    // the tabs, an underline in the accent under the shown one, a white outline while the selection is on them
    int ty = y + u * 165 / 100, th = u * 78 / 100, tw = u * 36 / 10;
    HFONT fb = Title(u * 56 / 100);
    int ntabs = p.tabs.empty() ? int(kPages) : std::min(int(p.tabs.size()), 4);
    for (int t = 0; t < ntabs; t++) {
        const char* tab_name = p.tabs.empty() ? kPageName[t] : p.tabs[t].c_str();
        RECT r{bx + t * (tw + u / 4), ty, bx + t * (tw + u / 4) + tw, ty + th};
        p.tab_rect[t] = r;
        bool shown = t == p.tab;
        if (shown) {
            VGradient(s, r, theme->tab_top, theme->tab_bottom);
            Fill(s, {r.left, r.bottom - std::max(3, u / 12), r.right, r.bottom}, kRed);
            if (p.tab_focus) Frame(s, r, theme->focus, std::max(2, u / 16));
            FireText(s, r, tab_name, fb, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else {
            Tint(s, r, theme->tab, 0.6f);
            Text(s, r, tab_name, fb, theme->arrow, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    }
    DeleteObject(fb);
    Fill(s, {bx, ty + th, br, ty + th + 1}, theme->line);

    // the rows (the chat in their place)
    int y0 = y + l.header;
    if (p.chat) {
        RECT cr{bx, y0, br, y0 + p.slots * u - u / 6};
        DrawChatCard(s, *p.chat, cr);
        float k = float(cr.right - cr.left) / 624.f;
        p.chat_input = {cr.left + LONG(18 * k), cr.bottom - LONG(44 * k), cr.left + LONG(606 * k), cr.bottom - LONG(8 * k)};
    }
    // over the key list (the CONTROLS tab) the settings rows are smaller, to leave the list room
    const int cu = u * 68 / 100;
    auto compact = [&](const Row& row) { return p.keys_slot >= 0 && row.slot < p.keys_slot; };
    HFONT fr = Body(u * 54 / 100), fr_s = Body(u * 42 / 100);
    HFONT fv = BodyBold(u * 54 / 100), fv_s = BodyBold(u * 42 / 100);
    for (Row& row : p.rows) {
        bool sm = compact(row);
        int ry = sm ? y0 + row.slot * cu : y0 + row.slot * u;
        RECT r{bx, ry, br, ry + (sm ? cu * 86 / 100 : u * 84 / 100)};
        row.rect = r;
        row.prev = row.next = {};
        if (row.selected) {
            HGradient(s, r, {198, 30, 36}, {70, 10, 18});
            Fill(s, {r.left, r.top, r.left + std::max(4, u / 9), r.bottom}, kEmber);
        } else {
            Tint(s, r, theme->row, 0.45f);
            Fill(s, {r.left, r.bottom - 1, r.right, r.bottom}, theme->row_line);
        }
        COLORREF lc = row.disabled ? theme->disabled : row.selected ? kTextHi : theme->text;
        RECT lr = r;
        lr.left += u * 4 / 10;
        Text(s, lr, row.label, sm ? fr_s : fr, lc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        RECT vr = r;
        vr.right -= u * 35 / 100;
        if (row.arrows) {
            // > at the right edge, the value, < before it
            HFONT fa = Title(sm ? u * 40 / 100 : u * 50 / 100);
            COLORREF ac = row.selected ? RGB(255, 214, 170) : theme->arrow;
            int aw = sm ? u * 36 / 100 : u * 45 / 100;
            row.next = {vr.right - aw, r.top, vr.right, r.bottom};
            Text(s, row.next, ">", fa, ac, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            RECT tv = vr;
            tv.right -= aw + u / 6;
            HGDIOBJ old = SelectObject(s.dc, sm ? fv_s : fv);
            SIZE ext{};
            GetTextExtentPoint32A(s.dc, row.value.c_str(), int(row.value.size()), &ext);
            SelectObject(s.dc, old);
            Text(s, tv, row.value, sm ? fv_s : fv, row.disabled ? theme->disabled : row.selected ? kTextHi : theme->value,
                 DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            row.prev = {tv.right - ext.cx - u / 6 - aw, r.top, tv.right - ext.cx - u / 6, r.bottom};
            Text(s, row.prev, "<", fa, ac, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            DeleteObject(fa);
        } else if (!row.value.empty()) {
            Text(s, vr, row.value, sm ? fv_s : fv, row.disabled ? theme->disabled : row.selected ? RGB(255, 214, 170) : theme->info,
                 DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        }
    }
    DeleteObject(fv);
    DeleteObject(fv_s);
    DeleteObject(fr_s);

    // the key list
    if (p.keys_slot >= 0) {
        int ky = y0 + p.keys_slot * cu + u / 8;
        HFONT fk = Title(u * 44 / 100);
        Text(s, {bx + u * 4 / 10, ky, br, ky + u * 6 / 10}, "KEYBOARD AND MOUSE  -  CONTROLLER 1", fk,
             p.keys_on ? theme->info : theme->disabled, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DeleteObject(fk);
        int half = (kKeyCount + 1) / 2, colw = l.body_w / 2;
        int lh = std::min(u * 64 / 100, (8 * u - p.keys_slot * cu - u / 8 - u * 7 / 10) / half);  // above slot 8
        HFONT fn = Body(std::min(u * 46 / 100, lh * 92 / 100));  // smaller when the lines are
        HFONT fk2 = BodyBold(std::min(u * 46 / 100, lh * 92 / 100));
        for (int k = 0; k < kKeyCount; k++) {
            int col = k / half, line = k % half;
            int kx = bx + col * colw, yy = ky + u * 7 / 10 + line * lh;
            if (line % 2 == 0) Tint(s, {kx, yy, kx + colw - u / 6, yy + lh}, theme->row, 0.25f);
            Text(s, {kx + u * 4 / 10, yy, kx + colw * 2 / 5, yy + lh}, kKeys[k].control, fn,
                 p.keys_on ? theme->arrow : theme->disabled, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            Text(s, {kx + colw * 2 / 5, yy, kx + colw - u / 4, yy + lh}, kKeys[k].keys, fk2,
                 p.keys_on ? theme->value : theme->disabled, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
        DeleteObject(fn);
        DeleteObject(fk2);
    }
    DeleteObject(fr);

    // the buttons, right-aligned
    if (!p.buttons.empty()) {
        int bw = u * 31 / 10, bh = u * 9 / 10, gap = u / 4;
        int by = y0 + p.slots * u + u * 25 / 100;
        int bxx = br - int(p.buttons.size()) * (bw + gap) + gap;
        for (Button& b : p.buttons) {
            b.rect = {bxx, by, bxx + bw, by + bh};
            DrawButton(s, b, u);
            bxx += bw + gap;
        }
    }

    // the hint
    HFONT fh = Body(u * 40 / 100);
    int hy = y0 + p.slots * u + l.buttons;
    Text(s, {bx, hy, br, hy + l.footer}, p.hint, fh, p.hint_alert ? theme->alert : theme->hint,
         DT_LEFT | DT_VCENTER | DT_WORDBREAK);
    DeleteObject(fh);
    Chrome(s, p.rect, u);
    theme = &kNight;
}

SIZE DialogSize(int u) { return {u * 11, u * 5}; }
SIZE DialogSize(const Dialog& d, int u) { return {u * d.width, u * 5 + (d.lines - 1) * u * 64 / 100}; }

void DrawDialog(Surface& s, Dialog& d, int x, int y, int u) {
    SIZE size = DialogSize(d, u);
    d.rect = {x, y, x + size.cx, y + size.cy};
    VGradient(s, d.rect, kTop, kBottom);
    // the glyph large and faint behind, the title in fire
    Glyph(s, x + size.cx - u * 5, y, u * 5, 50);
    int gs = u;
    Glyph(s, x + u / 2, y + u * 4 / 10, gs);
    HFONT ft = Title(u * 90 / 100);
    FireText(s, {x + u / 2 + gs + u / 6, y + u * 3 / 10, x + size.cx - u / 2, y + u * 3 / 10 + u * 12 / 10}, d.title,
             ft, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    DeleteObject(ft);
    HFONT fm = Body(u * 56 / 100);
    if (d.lines > 1)
        Text(s, {x + u / 2, y + u * 16 / 10, x + size.cx - u / 2, y + u * 16 / 10 + d.lines * u * 64 / 100 + u / 4},
             d.message, fm, kText, DT_LEFT | DT_TOP | DT_WORDBREAK);
    else
        Text(s, {x + u / 2, y + u * 17 / 10, x + size.cx - u / 2, y + u * 27 / 10}, d.message, fm, kText,
             DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    DeleteObject(fm);
    int bw = u * 3, bh = u * 9 / 10, gap = u / 3;
    int n = int(d.buttons.size());
    int bx = x + size.cx - u / 2 - n * bw - (n - 1) * gap, by = y + size.cy - u / 2 - bh;
    for (Button& b : d.buttons) {
        b.rect = {bx, by, bx + bw, by + bh};
        DrawButton(s, b, u);
        bx += bw + gap;
    }
    Chrome(s, d.rect, u);
}

SIZE ConsentSize(int u) { return {u * 16, u * 76 / 10}; }

#ifdef __ANDROID__
#define DEVICE "device"
#define MENU_WAY "Back"
constexpr int kConsentText = 39;  // hundredths of a unit; the system's font there is wider
#else
#define DEVICE "PC"
#define MENU_WAY "F1"
constexpr int kConsentText = 44;
#endif

void DrawConsent(Surface& s, Consent& c, int x, int y, int u) {
    SIZE size = ConsentSize(u);
    c.rect = {x, y, x + size.cx, y + size.cy};
    VGradient(s, c.rect, kTop, kBottom);
    Glyph(s, x + size.cx - u * 5, y, u * 5, 50);
    int pad = u * 6 / 10, l = x + pad, r = x + size.cx - pad;
    HFONT ft = Title(u * 90 / 100);
    FireText(s, {l, y + u * 3 / 10, r, y + u * 15 / 10}, "SHARE NEW SHADERS?", ft, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    DeleteObject(ft);
    HFONT fi = Body(u * kConsentText / 100);
    Text(s, {l + u / 2, y + u * 17 / 10, r - u / 2, y + u * 30 / 10},
         "This project is new, and every " DEVICE " builds shaders we haven't collected yet. Share yours to cut stutters for "
         "other players and help the project grow.",
         fi, kText, DT_CENTER | DT_TOP | DT_WORDBREAK);
    DeleteObject(fi);

    // the two cards: YES (A) on the left, NO (B) on the right
    static const char* const kWord[2] = {"YES", "NO"};
    static const char* const kLine[2] = {"Share my new shaders and get the latest list.", "Don't share or download anything."};
    static const char* const kKey[2] = {"A", "B"};
    static const uint32_t kKeyCol[2] = {0x5DB043, 0xE0443C};  // the Xbox pad's A and B
    int gap = u * 4 / 10, cw = (r - l - gap) / 2, ct = y + u * 31 / 10, cb = ct + u * 26 / 10;
    int dot = u * 8 / 10;
    for (int i = 0; i < 2; i++) {
        int a = l + i * (cw + gap);
        c.card[i] = {a, ct, a + cw, cb};
        VGradient(s, c.card[i], {30, 46, 90}, {14, 22, 48});
        if (c.hover == i) Tint(s, c.card[i], RGB(255, 255, 255), 0.10f);
        Frame(s, c.card[i], c.hover == i ? kEmber : kSteelDim, c.hover == i ? std::max(2, u / 16) : 1);
    }
    {  // the round buttons, smooth
        GdipStart();
        GdiFlush();
        gp::Bitmap bmp(s.w, s.h, s.w * 4, PixelFormat32bppPARGB, reinterpret_cast<BYTE*>(s.px));
        gp::Graphics g(&bmp);
        g.SetSmoothingMode(gp::SmoothingModeAntiAlias);
        Pen2 p{g, 0, 0, 1};
        for (int i = 0; i < 2; i++) {
            if (c.icon[i]) continue;
            float cx = float(c.card[i].left + u / 3 + dot / 2), cy = float(ct + u / 3 + dot / 2);
            p.Circle(cx, cy, dot / 2.f + std::max(1, u / 24), 0x0A0E18);
            p.Circle(cx, cy, dot / 2.f, kKeyCol[i]);
        }
    }
    HFONT fk = BodyBold(u * 60 / 100), fw = Title(u * 70 / 100), fl = Body(u * kConsentText / 100);
    for (int i = 0; i < 2; i++) {
        int a = c.card[i].left + u / 3;
        if (c.icon[i]) Icon(s, a - dot / 16, ct + u / 3 - dot / 16, dot * 9 / 8, c.icon[i]);
        else Text(s, {a, ct + u / 3, a + dot, ct + u / 3 + dot}, kKey[i], fk, kTextHi, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        Text(s, {a + dot + u / 4, ct + u / 3, c.card[i].right - u / 3, ct + u / 3 + dot}, kWord[i], fw,
             i == 0 ? RGB(178, 230, 150) : RGB(255, 170, 160), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        Text(s, {a, ct + u * 13 / 10, c.card[i].right - u / 3, cb - u / 8}, kLine[i], fl,
             c.hover == i ? kTextHi : kText, DT_LEFT | DT_TOP | DT_WORDBREAK);
    }
    DeleteObject(fk);
    DeleteObject(fw);
    DeleteObject(fl);

    HFONT fs = Body(u * 38 / 100);
    Text(s, {l, cb + u * 3 / 10, r, y + size.cy - u / 4},
         "Only shader data is shared: no names, saves or " DEVICE " details.\nChange this any time in " MENU_WAY " > CONTROLS" CONFIG_TOO ".",
         fs, kSteel, DT_CENTER | DT_TOP);
    DeleteObject(fs);
    Chrome(s, c.rect, u);
}

void Opaque(Surface& s, const RECT& r) {
    GdiFlush();
    RECT c = Clip(s, r);
    for (int y = c.top; y < c.bottom; y++)
        for (int x = c.left; x < c.right; x++) s.px[size_t(y) * s.w + x] |= 0xFF000000u;
}

}  // namespace hui
