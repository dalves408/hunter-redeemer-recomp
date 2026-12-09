// Mouse aiming: with the keyboard and mouse playing as controller 1, the player aims at the mouse cursor. The cursor is
// taken down onto the ground at the player's height through the game's 3D camera, and the right stick is pushed all
// the way toward that point, as seen from the camera (the game's right stick is camera relative). The game then aims
// as it does for a pad, and the left mouse button (the right trigger) fires.
//
// The mouse aims while it is in use: moved in the last two seconds, or a mouse button held. A pad's right stick or
// the arrow keys pushed take over, and leaving the mouse alone gives the facing back to the run direction. Gameplay
// shows a crosshair cursor over the game window.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "app/app.h"
#include "core/input.h"
#include "kernel/kernel.h"

namespace hunter {  // src/game/hooks.cpp
uint32_t PlayerObject();  // the player updated in the last moment, else 0; its world position at +0x38
uint32_t ViewCamera();    // the 3D view's camera: frustum at +0x3C, view matrix at +0x80
}  // namespace hunter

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

// the cursor in clip space of the game's 4:3 frame, shown centred in the window with bars; false when off it
bool Cursor(HWND hwnd, float& x, float& y, bool& moved, bool& test) {
    static POINT last{};
    moved = test = false;
    if (NowMs() - g_test_at.load() < 200) {
        uint64_t q = g_test.load();
        x = float(q & 0xFFFF) / 65535.0f * 2 - 1;
        y = 1 - float((q >> 16) & 0xFFFF) / 65535.0f * 2;
        moved = test = true;
        return true;
    }
    POINT p;
    RECT rc;
    if (!GetCursorPos(&p) || !ScreenToClient(hwnd, &p) || !GetClientRect(hwnd, &rc)) return false;
    if (p.x != last.x || p.y != last.y) moved = true;
    last = p;
    float w = float(rc.right), h = float(rc.bottom);
    if (w < 1 || h < 1) return false;
    float vw = std::min(w, h * 4 / 3), vh = vw * 3 / 4;
    float fx = (float(p.x) - (w - vw) / 2) / vw, fy = (float(p.y) - (h - vh) / 2) / vh;
    if (fx < 0 || fx > 1 || fy < 0 || fy > 1) return false;
    x = fx * 2 - 1;
    y = 1 - fy * 2;
    return true;
}

// a crosshair over the game in gameplay, the arrow elsewhere
void SetCrosshair(HWND hwnd, bool on) {
    static int shown = -1;
    if (shown == int(on)) return;
    shown = int(on);
    HCURSOR c = LoadCursorW(nullptr, on ? IDC_CROSS : IDC_ARROW);
    SetClassLongPtrW(hwnd, GCLP_HCURSOR, LONG_PTR(c));
    POINT p;
    RECT rc;
    if (GetCursorPos(&p) && ScreenToClient(hwnd, &p) && GetClientRect(hwnd, &rc) && PtInRect(&rc, p)) SetCursor(c);
}

}  // namespace

void SetTestCursor(float fx, float fy) {
    auto q = [](float v) { return uint64_t(std::clamp(v, 0.0f, 1.0f) * 65535.0f + 0.5f); };
    g_test = q(fx) | (q(fy) << 16);
    g_test_at = NowMs();
}

void Apply(int port, input::Pad& p) {
    if (port != 0 || !app::Get().keyboard) return;
    HWND hwnd = static_cast<HWND>(app::Window());
    if (!hwnd) return;
    bool gameplay = app::g_gameplay.load();
    bool focused = GetForegroundWindow() == hwnd;
    SetCrosshair(hwnd, gameplay);
    if (!gameplay) return;
    float cx, cy;
    bool moved, test;
    if (!Cursor(hwnd, cx, cy, moved, test) || (!focused && !test)) return;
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

}  // namespace mouseaim
