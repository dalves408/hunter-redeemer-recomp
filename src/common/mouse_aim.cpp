// Mouse aiming: with the keyboard and mouse playing as controller 1, the player aims at the mouse cursor. The cursor is
// taken down onto the ground at the player's height through the game's 3D camera, and the right stick is pushed all
// the way toward that point, as seen from the camera (the game's right stick is camera relative). The game then aims
// as it does for a pad, and the left mouse button (the right trigger) fires.
//
// The mouse aims while it is in use: moved in the last two seconds, or a mouse button held. A pad's right stick or
// the arrow keys pushed take over, and leaving the mouse alone gives the facing back to the run direction.
//
// The cursor is the game's own: a red reticle over gameplay, a red pointer elsewhere (made here at the window's
// DPI). It hides once the mouse has been left alone for 3 seconds (playing with a pad), and comes back when it moves
// or a mouse button is pressed.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

#include "app/app.h"
#include "core/input.h"
#include "core/log.h"
#include "kernel/kernel.h"
#include "imgui.h"

namespace hunter {  // src/game/hooks.cpp
uint32_t PlayerObject();  // the player updated in the last moment, else 0; its world position at +0x38
uint32_t ViewCamera();    // the 3D view's camera: frustum at +0x3C, view matrix at +0x80
}  // namespace hunter

namespace overlay {  // src/common/overlay.cpp
bool MenuOpen();
}  // namespace overlay

namespace mouseaim {

namespace {

// XBE_PAD_SCRIPT's mouse<x>_<y> step: a cursor in the 4:3 frame (0..1 each way) instead of the real one
std::atomic<uint64_t> g_test{0};  // x, y as 16-bit fractions
std::atomic<int64_t> g_test_at{0};

int64_t NowMs() { return int64_t(GetTickCount64()); }

// the game's camera: world to camera c = w * R + t (row vectors; x right, y down the screen, z ahead), and the frustum
// at the near plane
struct Camera {
    float r[3][3], t[3];
    float left, bottom, right, top, near_;

    bool Read(uint32_t cam) {
        float m[16];
        std::memcpy(m, kernel::HostPtr(cam + 0x80), 64);
        for (int i = 0; i < 3; i++) {
            for (int j = 0; j < 3; j++) r[i][j] = m[i * 4 + j];
            t[i] = m[12 + i];
        }
        float f[5];
        std::memcpy(f, kernel::HostPtr(cam + 0x3C), 20);
        left = f[0], bottom = f[1], right = f[2], top = f[3], near_ = f[4];
        return near_ > 0 && right > left && top > bottom && std::isfinite(t[0]) && std::isfinite(t[1]) && std::isfinite(t[2]);
    }
    // a world point to clip space (-1..1, y up)
    bool Project(const float w[3], float& x, float& y) const {
        float c[3];
        for (int j = 0; j < 3; j++) c[j] = w[0] * r[0][j] + w[1] * r[1][j] + w[2] * r[2][j] + t[j];
        if (c[2] < 1e-4f) return false;
        float u = c[0] / c[2] * near_, v = -c[1] / c[2] * near_;
        x = (u - (left + right) / 2) / ((right - left) / 2);
        y = (v - (bottom + top) / 2) / ((top - bottom) / 2);
        return true;
    }
    // the point on the ground (world z = height) under a clip space point
    bool Ground(float x, float y, float height, float g[2]) const {
        float c[3] = {((left + right) / 2 + x * (right - left) / 2) / near_, -((bottom + top) / 2 + y * (top - bottom) / 2) / near_, 1};
        // camera to world: w = (c - t) * R^T
        float o[3], d[3];
        for (int i = 0; i < 3; i++) {
            o[i] = -(t[0] * r[i][0] + t[1] * r[i][1] + t[2] * r[i][2]);
            d[i] = c[0] * r[i][0] + c[1] * r[i][1] + c[2] * r[i][2];
        }
        if (std::fabs(d[2]) < 1e-6f) return false;
        float k = (height - o[2]) / d[2];
        if (k < 0) return false;
        g[0] = o[0] + d[0] * k;
        g[1] = o[1] + d[1] * k;
        return true;
    }
};

// the game's 4:3 frame in the window's client area, centred with bars
bool Frame(HWND hwnd, float& ox, float& oy, float& vw, float& vh) {
    RECT rc;
    if (!GetClientRect(hwnd, &rc)) return false;
    float w = float(rc.right), h = float(rc.bottom);
    if (w < 1 || h < 1) return false;
    vw = std::min(w, h * 4 / 3), vh = vw * 3 / 4;
    ox = (w - vw) / 2, oy = (h - vh) / 2;
    return true;
}

// the cursor in clip space of the game's 4:3 frame; false when off it
bool CursorClip(HWND hwnd, float& x, float& y, bool& test) {
    test = false;
    if (NowMs() - g_test_at.load() < 200) {
        uint64_t q = g_test.load();
        x = float(q & 0xFFFF) / 65535.0f * 2 - 1;
        y = 1 - float((q >> 16) & 0xFFFF) / 65535.0f * 2;
        test = true;
        return true;
    }
    POINT p;
    float ox, oy, vw, vh;
    if (!GetCursorPos(&p) || !ScreenToClient(hwnd, &p) || !Frame(hwnd, ox, oy, vw, vh)) return false;
    float fx = (float(p.x) - ox) / vw, fy = (float(p.y) - oy) / vh;
    if (fx < 0 || fx > 1 || fy < 0 || fy > 1) return false;
    x = fx * 2 - 1;
    y = 1 - fy * 2;
    return true;
}

// the same, and whether the mouse moved since the last call (the pad poll's own)
bool Cursor(HWND hwnd, float& x, float& y, bool& moved, bool& test) {
    static POINT last{};
    POINT p{};
    GetCursorPos(&p);
    moved = p.x != last.x || p.y != last.y;
    last = p;
    bool ok = CursorClip(hwnd, x, y, test);
    if (test) moved = true;
    return ok;
}

// --- the cursors ----------------------------------------------------------------------------------------------------

struct Rgba {
    float r, g, b, a;
};

// a cursor drawn from a signed-distance shape: each pixel's colour from 4x4 samples; hot spot in pixels
template <typename F>
HCURSOR MakeCursor(int size, int hx, int hy, F&& shade) {
    std::vector<uint32_t> px(size_t(size) * size);
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            float r = 0, g = 0, b = 0, a = 0;
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++) {
                    Rgba c = shade((x + (sx + 0.5f) / 4) / size, (y + (sy + 0.5f) / 4) / size);
                    r += c.r * c.a, g += c.g * c.a, b += c.b * c.a, a += c.a;
                }
            if (a <= 0) continue;
            auto ch = [&](float v) { return uint32_t(std::clamp(v / a * 255.0f + 0.5f, 0.0f, 255.0f)); };
            px[size_t(y) * size + x] = (ch(a / 16 * a) << 24) | (ch(r) << 16) | (ch(g) << 8) | ch(b);
        }
#ifndef _WIN32
    return CreateColorCursor(px.data(), size, hx, hy);
#else
    BITMAPV5HEADER bh{};
    bh.bV5Size = sizeof(bh);
    bh.bV5Width = size;
    bh.bV5Height = -size;
    bh.bV5Planes = 1;
    bh.bV5BitCount = 32;
    bh.bV5Compression = BI_BITFIELDS;
    bh.bV5RedMask = 0x00FF0000, bh.bV5GreenMask = 0x0000FF00, bh.bV5BlueMask = 0x000000FF, bh.bV5AlphaMask = 0xFF000000;
    void* bits = nullptr;
    HDC dc = GetDC(nullptr);
    HBITMAP color = CreateDIBSection(dc, reinterpret_cast<BITMAPINFO*>(&bh), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, dc);
    if (!color || !bits) return nullptr;
    std::memcpy(bits, px.data(), px.size() * 4);
    std::vector<uint8_t> zeros(size_t((size + 15) / 16 * 2) * size, 0);
    HBITMAP mask = CreateBitmap(size, size, 1, 1, zeros.data());
    ICONINFO ii{FALSE, DWORD(hx), DWORD(hy), mask, color};
    HCURSOR c = HCURSOR(CreateIconIndirect(&ii));
    DeleteObject(mask);
    DeleteObject(color);
    return c;
#endif
}

float Seg(float px, float py, float ax, float ay, float bx, float by) {  // distance to a segment
    float vx = bx - ax, vy = by - ay, wx = px - ax, wy = py - ay;
    float t = std::clamp((wx * vx + wy * vy) / (vx * vx + vy * vy), 0.0f, 1.0f);
    return std::hypot(wx - vx * t, wy - vy * t);
}

// signed distance to a polygon, negative inside
float Poly(float px, float py, const float (*v)[2], int n) {
    float d = 1e9f;
    bool in = false;
    for (int i = 0, j = n - 1; i < n; j = i++) {
        d = std::min(d, Seg(px, py, v[j][0], v[j][1], v[i][0], v[i][1]));
        if ((v[i][1] > py) != (v[j][1] > py) && px < (v[j][0] - v[i][0]) * (py - v[i][1]) / (v[j][1] - v[i][1]) + v[i][0])
            in = !in;
    }
    return in ? -d : d;
}

constexpr Rgba kNone{0, 0, 0, 0}, kInk{0.03f, 0.02f, 0.04f, 0.9f};
constexpr Rgba kRed{0.86f, 0.10f, 0.12f, 1}, kRedHi{1.0f, 0.36f, 0.30f, 1};

// the reticle: the Hunter mark's ring and cross in the Hunter red, a bright heart, a dark rim to read on any ground
HCURSOR MakeReticle(int size) {
    float rim = 1.6f / size;
    return MakeCursor(size, size / 2, size / 2, [&](float x, float y) {
        float dx = x - 0.5f, dy = y - 0.5f, l = std::hypot(dx, dy);
        float ring = std::fabs(l - 0.33f) - 0.035f;
        float cross = std::min(std::min(Seg(x, y, 0.5f, 0.04f, 0.5f, 0.30f), Seg(x, y, 0.5f, 0.70f, 0.5f, 0.96f)),
                               std::min(Seg(x, y, 0.04f, 0.5f, 0.30f, 0.5f), Seg(x, y, 0.70f, 0.5f, 0.96f, 0.5f))) - 0.03f;
        float dot = l - 0.07f;
        float mark = std::min(ring, cross);
        if (dot < 0) return kRedHi;
        if (mark < 0) return kRed;
        if (std::min(mark, dot) < rim) return kInk;
        return kNone;
    });
}

// the pointer: an arrow in the Hunter red, edged in a brighter red, with a dark rim
HCURSOR MakePointer(int size) {
    static const float kArrow[][2] = {{0.06f, 0.04f}, {0.06f, 0.80f}, {0.25f, 0.63f}, {0.40f, 0.94f}, {0.53f, 0.88f},
                                      {0.38f, 0.58f}, {0.62f, 0.58f}};
    float edge = 1.4f / size, rim = 2.6f / size;
    return MakeCursor(size, int(0.06f * size), int(0.04f * size), [&](float x, float y) {
        float d = Poly(x, y, kArrow, 7);
        if (d < -edge) {
            float t = std::clamp(y / 0.9f, 0.0f, 1.0f);  // red at the tip, darker below
            return Rgba{0.84f - 0.35f * t, 0.13f - 0.06f * t, 0.15f - 0.06f * t, 1};
        }
        if (d < 0) return kRedHi;
        if (d < rim - edge) return kInk;
        return kNone;
    });
}

HCURSOR g_reticle = nullptr, g_pointer = nullptr;

// the mouse last moved or had a button pressed; the cursor hides kHideMs after
constexpr int64_t kHideMs = 3000;
std::atomic<int64_t> g_mouse_at{NowMs()};
bool Idle() { return NowMs() - g_mouse_at.load() > kHideMs; }

HCURSOR Want() {
    if (Idle()) return nullptr;
    if (!g_pointer) {
        HWND hwnd = static_cast<HWND>(app::Window());
        UINT dpi = hwnd ? GetDpiForWindow(hwnd) : 96;
        RECT rc{};
        if (hwnd) GetClientRect(hwnd, &rc);
        // as the system's at the window's DPI, and at least a 40th of the window's height (a big screen at 100%)
        int size = std::max({32, MulDiv(32, int(dpi ? dpi : 96), 96), int(rc.bottom) / 40});
        g_reticle = MakeReticle(size);
        g_pointer = MakePointer(size);
        if (!g_reticle) g_reticle = LoadCursorW(nullptr, IDC_CROSS);
        if (!g_pointer) g_pointer = LoadCursorW(nullptr, IDC_ARROW);
    }
    return app::g_gameplay.load() && !overlay::MenuOpen() ? g_reticle : g_pointer;
}

constexpr UINT kCursorChanged = WM_APP + 60;  // the pad poll saw gameplay start or end: the window thread sets it

}  // namespace

void SetTestCursor(float fx, float fy) {
    auto q = [](float v) { return uint64_t(std::clamp(v, 0.0f, 1.0f) * 65535.0f + 0.5f); };
    g_test = q(fx) | (q(fy) << 16);
    g_test_at = NowMs();
}

void Apply(int port, input::Pad& p) {
    if (port != 0) return;
    HWND hwnd = static_cast<HWND>(app::Window());
    if (!hwnd) return;
    if (!app::Get().keyboard) return;
    bool gameplay = app::g_gameplay.load();
    bool focused = GetForegroundWindow() == hwnd;
    static int cursor_for = -1;
    if (cursor_for != int(gameplay)) {
        cursor_for = int(gameplay);
        PostMessageW(hwnd, kCursorChanged, 0, 0);
    }
    float cx, cy;
    bool moved, test;
    bool on_frame = Cursor(hwnd, cx, cy, moved, test);
    if (!gameplay) return;
    if (!on_frame || (!focused && !test)) return;
    static int64_t last_move = 0;
    int64_t now = NowMs();
    if (moved) last_move = now;
    bool button = focused && ((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON)) & 0x8000);
    if (!button && now - last_move > 2000) return;
    // a pad's stick or the arrow keys pushed take over
    if (std::abs(int(p.rx)) > 8000 || std::abs(int(p.ry)) > 8000) return;

    uint32_t obj = hunter::PlayerObject(), camobj = hunter::ViewCamera();
    Camera cam;
    if (!obj || !camobj || !cam.Read(camobj)) return;
    float pos[3];
    std::memcpy(pos, kernel::HostPtr(obj + 0x38), 12);
    // where the player is on screen, and the ground directions that go right and up the screen from there
    float sx, sy, g0[2], gr[2], gu[2], gc[2];
    if (!cam.Project(pos, sx, sy) || !cam.Ground(sx, sy, pos[2], g0) || !cam.Ground(sx + 0.05f, sy, pos[2], gr) ||
        !cam.Ground(sx, sy + 0.05f, pos[2], gu) || !cam.Ground(cx, cy, pos[2], gc))
        return;
    float rx = gr[0] - g0[0], ry = gr[1] - g0[1], ux = gu[0] - g0[0], uy = gu[1] - g0[1];
    float rl = std::hypot(rx, ry), ul = std::hypot(ux, uy);
    if (rl < 1e-6f || ul < 1e-6f) return;
    rx /= rl, ry /= rl, ux /= ul, uy /= ul;
    float dx = gc[0] - g0[0], dy = gc[1] - g0[1];
    if (std::hypot(dx, dy) < 0.05f) return;  // on the player: no direction
    // the direction as amounts of screen right and screen up on the ground (they cross near square)
    float det = rx * uy - ry * ux;
    if (std::fabs(det) < 1e-6f) return;
    float a = (dx * uy - dy * ux) / det, b = (rx * dy - ry * dx) / det;
    float l = std::hypot(a, b);
    p.rx = int16_t(std::lround(a / l * 32767.0f));
    p.ry = int16_t(std::lround(b / l * 32767.0f));
}

void RefreshCursor(void* hwnd);

// GameInfo::window: the game sets the cursor, not ImGui; a watch on the mouse hides the cursor when it is left alone
// (its own thread: the game's pad polls stop while it waits, at the shader build or the consent question)
void Window(void*) {
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    static bool started = false;
    if (started) return;
    started = true;
    std::thread([] {
        POINT last{};
        GetCursorPos(&last);
        bool hidden = false;
        for (;;) {
            Sleep(100);
            POINT at{};
            if (!GetCursorPos(&at)) at = last;  // none while the desktop changes (a mode switch): not a move
            bool buttons = (GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON) | GetAsyncKeyState(VK_MBUTTON)) & 0x8000;
            if (at.x != last.x || at.y != last.y || buttons || NowMs() - g_test_at.load() < 200) g_mouse_at = NowMs();
            last = at;
            HWND hwnd = static_cast<HWND>(app::Window());
            if (hwnd && Idle() != hidden) {
                hidden = !hidden;
                PostMessageW(hwnd, kCursorChanged, 0, 0);
            }
        }
    }).detach();
}

// window messages before the menus: the cursor
bool Message(void* hwnd, uint32_t msg, uintptr_t, intptr_t lp, intptr_t* result) {
    HWND h = static_cast<HWND>(hwnd);
    if (msg == WM_SETCURSOR && LOWORD(lp) == HTCLIENT) {
        SetCursor(Want());
        *result = TRUE;
        return true;
    }
    if (msg == WM_MOUSEMOVE) {  // shown again at once (not a move: Windows sends one when a window comes or goes)
        static intptr_t last = -1;
        if (lp != last) {
            last = lp;
            bool was_idle = Idle();
            g_mouse_at = NowMs();
            if (was_idle) SetCursor(Want());
        }
        return false;
    }
    if (msg == kCursorChanged) {
        RefreshCursor(h);
        *result = 0;
        return true;
    }
    return false;
}

// the cursor for now, if it is over the window (window thread: after a menu opens or closes)
void RefreshCursor(void* hwnd) {
    HWND h = static_cast<HWND>(hwnd);
    POINT p;
    RECT rc;
    if (h && GetCursorPos(&p) && WindowFromPoint(p) == h && ScreenToClient(h, &p) && GetClientRect(h, &rc) && PtInRect(&rc, p))
        SetCursor(Want());
}

}  // namespace mouseaim
