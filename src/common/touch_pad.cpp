// The on-screen controls' native side, see touch_pad.h
#include "touch_pad.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>

#ifdef __ANDROID__
#include <jni.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "app/app.h"
#endif

namespace touchpad {

bool g_on = true;

#ifdef __ANDROID__

namespace {
// written by Android's UI thread
std::atomic<uint32_t> g_buttons{0};              // the pad's buttons, the analog ones from bit 16
std::atomic<uint32_t> g_left{0}, g_right{0};     // the sticks, x in the low half
std::atomic<uint32_t> g_pressed{0};              // pressed since the game last looked
std::atomic<bool> g_shown{false};
// written here
std::atomic<bool> g_edit{false};
std::atomic<int> g_used{0};

uint32_t Pack(int x, int y) { return uint32_t(uint16_t(int16_t(x))) | uint32_t(uint16_t(int16_t(y))) << 16; }

bool InUse(const input::Pad& p) {
    if (p.buttons) return true;
    for (uint8_t a : p.analog)
        if (a > 60) return true;
    for (int v : {p.lx, p.ly, p.rx, p.ry})
        if (std::abs(v) > 12000) return true;
    return false;
}
}  // namespace

void Apply(int port, input::Pad& p) {
    if (!g_on) return;
    if (InUse(p) && g_shown) g_used++;
    if (port != 0) return;
    p.connected = true;
    // a tap that came and went between two looks still counts, and lasts a few frames
    static uint64_t until[24] = {};
    uint32_t now_down = g_buttons | g_pressed.exchange(0);
    uint64_t now = GetTickCount64();
    uint32_t held = 0;
    for (int i = 0; i < 24; i++) {
        if (now_down >> i & 1) until[i] = now + 80;
        if (now < until[i]) held |= 1u << i;
    }
    p.buttons |= uint16_t(held & 0xFF);
    for (int i = 0; i < 8; i++)
        if (held >> (16 + i) & 1) p.analog[i] = 0xFF;
    auto stick = [](uint32_t v, int16_t& x, int16_t& y) {
        if (!v) return;
        x = int16_t(v);
        y = int16_t(v >> 16);
    };
    stick(g_left, p.lx, p.ly);
    stick(g_right, p.rx, p.ry);
}

void StartEdit() { g_edit = true; }
void StopEdit() { g_edit = false; }
bool Editing() { return g_edit; }

#else

void Apply(int, input::Pad&) {}
void StartEdit() {}
void StopEdit() {}
bool Editing() { return false; }

#endif

}  // namespace touchpad

#ifdef __ANDROID__
using namespace touchpad;

extern "C" {

JNIEXPORT void JNICALL Java_org_hunterredeemer_recomp_TouchPad_nativeTouch(JNIEnv*, jclass, jint buttons, jint analog,
                                                                         jint lx, jint ly, jint rx, jint ry) {
    g_left = Pack(lx, ly);
    g_right = Pack(rx, ry);
    uint32_t down = uint32_t(buttons & 0xFF) | uint32_t(analog & 0xFF) << 16;
    g_pressed |= down & ~g_buttons.exchange(down);
    if (down || lx || ly || rx || ry) input::Used(input::Device::Touch);
}

JNIEXPORT jint JNICALL Java_org_hunterredeemer_recomp_TouchPad_nativeState(JNIEnv*, jclass, jboolean shown) {
    g_shown = shown;
    return (g_on ? 1 : 0) | (overlay::Busy() ? 2 : 0) | (g_edit ? 4 : 0) | (g_used & 0xFFFFFF) * 8;
}

JNIEXPORT void JNICALL Java_org_hunterredeemer_recomp_TouchPad_nativeMenu(JNIEnv*, jclass) {
    if (app::Window()) PostMessageW(static_cast<HWND>(app::Window()), overlay::kTouchMenu, 0, 0);
}

JNIEXPORT void JNICALL Java_org_hunterredeemer_recomp_TouchPad_nativeEditDone(JNIEnv*, jclass) {
    if (app::Window()) PostMessageW(static_cast<HWND>(app::Window()), overlay::kTouchDone, 0, 0);
}

}  // extern "C"
#endif
