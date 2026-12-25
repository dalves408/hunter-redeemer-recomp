// controllers through SDL: Xbox, PlayStation and Switch pads read into the console controller's report; the keyboard
// and mouse play as controller 1 beside a pad there (Settings::keyboard)
#include "core/input.h"

#include <algorithm>
#include <atomic>
#include <iterator>
#include <mutex>
#include <utility>

#include <SDL3/SDL.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

#include "app/app.h"
#include "core/log.h"

namespace input {

namespace {

// a controller takes the lowest free port when it is plugged in and keeps it until it is unplugged
std::mutex g_lock;
bool g_sdl = false;
SDL_Gamepad* g_pads[4] = {};
uint64_t g_added[4] = {};  // SDL_GetTicks when the pad came
std::atomic<int> g_device{-1};

// by the letters SDL knows to be on the pad
Device DeviceOf(SDL_Gamepad* pad) {
    // a steering wheel has no letters to show: the keys
    if (SDL_GetJoystickType(SDL_GetGamepadJoystick(pad)) == SDL_JOYSTICK_TYPE_WHEEL) return Device::Keyboard;
#ifdef __ANDROID__
    // MANGMI's handhelds: their quick setting "button layout" makes the built-in pad an Xbox or a Switch one. Android
    // gives the same buttons either way, by the letter
    if (SDL_GetGamepadVendor(pad) == 0x045E && SDL_GetGamepadProduct(pad) == 0x028E) {
        char v[PROP_VALUE_MAX] = {};
        if (__system_property_get("persist.vendor.mangmi.isxbox", v) > 0 && (v[0] == 'f' || v[0] == '0'))
            return Device::NintendoLetters;
    }
    // Retroid's: "controller style" Retro is a pad of its own ("Retroid Pocket Controller"), XBox another
    const char* name = SDL_GetGamepadName(pad);
    if (name && SDL_strncasecmp(name, "Retroid", 7) == 0) return Device::NintendoLetters;
#endif
    SDL_GamepadButtonLabel south = SDL_GetGamepadButtonLabel(pad, SDL_GAMEPAD_BUTTON_SOUTH);
    if (south == SDL_GAMEPAD_BUTTON_LABEL_CROSS) return Device::PlayStation;
    if (south == SDL_GAMEPAD_BUTTON_LABEL_B) return Device::Nintendo;
    switch (SDL_GetGamepadType(pad)) {
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return Device::NintendoLetters;
        default: return Device::Xbox;
    }
}

bool InUse(const Pad& p) {
    if (p.buttons) return true;
    for (uint8_t a : p.analog)
        if (a > 60) return true;
    for (int v : {p.lx, p.ly, p.rx, p.ry})
        if (v > 14000 || v < -14000) return true;
    return false;
}

void AddPad(SDL_JoystickID id) {
    for (SDL_Gamepad* pad : g_pads)
        if (pad && SDL_GetGamepadID(pad) == id) return;
    SDL_Gamepad** slot = std::find(std::begin(g_pads), std::end(g_pads), nullptr);
    if (slot == std::end(g_pads)) return;
    *slot = SDL_OpenGamepad(id);
    g_added[slot - g_pads] = SDL_GetTicks();
    const char* name = *slot ? SDL_GetGamepadName(*slot) : SDL_GetError();
    LOGI("input: controller %d %s: %s", int(slot - g_pads) + 1, *slot ? "plugged in" : "failed to open", name ? name : "");
}

void RemovePad(SDL_JoystickID id) {
    for (int i = 0; i < 4; i++) {
        if (!g_pads[i] || SDL_GetGamepadID(g_pads[i]) != id) continue;
        const uint16_t vendor = SDL_GetGamepadVendor(g_pads[i]);
        SDL_CloseGamepad(g_pads[i]);
        g_pads[i] = nullptr;
        // a handheld whose button layout was switched comes back as another pad: look again
        if (g_device != int(Device::Keyboard) && g_device != int(Device::Touch)) g_device = -1;
        LOGI("input: controller %d unplugged", i + 1);
        // a pad of the same maker that came just before this one went is this one under another name (Retroid's
        // controller style; Android tells of the new one first): it stays the same player's
        for (int j = 0; j < 4; j++) {
            if (!g_pads[j] || !vendor || SDL_GetGamepadVendor(g_pads[j]) != vendor || SDL_GetTicks() - g_added[j] > 1000) continue;
            std::swap(g_pads[i], g_pads[j]);
            std::swap(g_added[i], g_added[j]);
            LOGI("input: controller %d is now %d", j + 1, i + 1);
            break;
        }
    }
}

// once a millisecond at most, however many ports and threads read
void UpdatePads() {
    static uint64_t last = 0;
    uint64_t now = SDL_GetTicks();
    if (!g_sdl || now == last) return;
    last = now;
#ifndef _WIN32
    // the window's thread takes the events (GamepadEvent)
    SDL_UpdateGamepads();
    return;
#endif
    SDL_PumpEvents();
    SDL_Event e;
    while (SDL_PeepEvents(&e, 1, SDL_GETEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST) == 1) {
        if (e.type == SDL_EVENT_GAMEPAD_ADDED) AddPad(e.gdevice.which);
        else if (e.type == SDL_EVENT_GAMEPAD_REMOVED) RemovePad(e.gdevice.which);
    }
}


// Keyboard and mouse as a controller, read while the game window has the focus:
//   left stick WASD            right stick arrow keys
//   A Space   B Q / Backspace   X E   Y R   black C   white F   (Esc and F1 belong to the pause menus)
//   left trigger right mouse / Left Shift   right trigger left mouse / Left Ctrl
//   d-pad I K J L (up down left right)   Start Enter   Back Tab
//   left stick click Z   right stick click X / middle mouse
// a tap shorter than a game frame still counts: a key seen down (or pressed since the last read) stays down 60 ms
bool Down(int vk) {
    static uint64_t until[256] = {};
    uint64_t now = GetTickCount64();
    if (GetAsyncKeyState(vk) & 0x8001) until[vk & 0xFF] = now + 60;
    return now < until[vk & 0xFF];
}

bool KeyboardPad(Pad& p) {
    HWND hwnd = static_cast<HWND>(app::Window());
    if (!app::Get().keyboard || !hwnd || GetForegroundWindow() != hwnd) return false;
    // XINPUT_GAMEPAD order: dpad up down left right, start, back, left thumb, right thumb
    const bool buttons[8] = {Down('I'), Down('K'), Down('J'), Down('L'), Down(VK_RETURN) && !(GetAsyncKeyState(VK_MENU) & 0x8000),
                             Down(VK_TAB), Down('Z'), Down('X') || Down(VK_MBUTTON)};
    // A B X Y black white left trigger right trigger
    const bool analog[8] = {Down(VK_SPACE), Down('Q') || Down(VK_BACK), Down('E'), Down('R'), Down('C'), Down('F'),
                            Down(VK_RBUTTON) || Down(VK_LSHIFT), Down(VK_LBUTTON) || Down(VK_LCONTROL)};
    bool any = false;
    for (int i = 0; i < 8; i++) {
        if (buttons[i]) p.buttons |= uint16_t(1 << i);
        if (analog[i]) p.analog[i] = 0xFF;
        any |= buttons[i] || analog[i];
    }
    auto axis = [&](int neg, int pos) { return int16_t((Down(pos) ? 32767 : 0) - (Down(neg) ? 32767 : 0)); };
    // a key overrides the pad's stick on that axis, y up as the console has it
    auto take = [&](int16_t& v, int16_t k) {
        if (k) v = k, any = true;
    };
    take(p.lx, axis('A', 'D'));
    take(p.ly, axis('S', 'W'));
    take(p.rx, axis(VK_LEFT, VK_RIGHT));
    take(p.ry, axis(VK_DOWN, VK_UP));
    return any;
}

}  // namespace

#ifndef _WIN32
void GamepadEvent(const SDL_Event& e) {
    std::lock_guard lock(g_lock);
    if (e.type == SDL_EVENT_GAMEPAD_ADDED) AddPad(e.gdevice.which);
    else RemovePad(e.gdevice.which);
}
#endif

void Init() {
    if (g_sdl) return;  // started already for the game code window
    // WGI reads the triggers apart and HIDAPI takes PlayStation and Switch pads. Reads come from the guest's threads,
    // so SDL's own thread takes the device notices.
    SDL_SetHint(SDL_HINT_JOYSTICK_THREAD, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_WGI, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT, "0");
    SDL_SetHint(SDL_HINT_XINPUT_ENABLED, "0");
    SDL_SetHint(SDL_HINT_JOYSTICK_DIRECTINPUT, "0");
    if (!SDL_Init(SDL_INIT_GAMEPAD)) {
        LOGE("input: SDL failed to start, no controllers: %s", SDL_GetError());
        return;
    }
    int v = SDL_GetVersion();
    LOGI("input: SDL %d.%d.%d", SDL_VERSIONNUM_MAJOR(v), SDL_VERSIONNUM_MINOR(v), SDL_VERSIONNUM_MICRO(v));
    std::lock_guard lock(g_lock);
    g_sdl = true;
    int count = 0;
    if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
        for (int i = 0; i < count; i++) AddPad(ids[i]);
        SDL_free(ids);
    }
}

namespace {
std::atomic<bool> g_blocked{false};
}  // namespace

void SetBlocked(bool blocked) { g_blocked = blocked; }

void Used(Device d) {
    if (g_device.exchange(int(d)) != int(d)) LOGI("input: playing with device %d", int(d));
}

Device LastDevice() {
    if (int d = g_device; d >= 0) return Device(d);
    std::lock_guard lock(g_lock);
    for (SDL_Gamepad* pad : g_pads)
        if (pad) return DeviceOf(pad);
#ifdef __ANDROID__
    return Device::Touch;
#else
    return app::Get().keyboard ? Device::Keyboard : Device::Xbox;
#endif
}

Pad PollRaw(int port) {
    Pad p;
    {
        std::lock_guard lock(g_lock);
        UpdatePads();
        if (SDL_Gamepad* pad = port >= 0 && port < 4 ? g_pads[port] : nullptr) {
            p.connected = true;
            constexpr SDL_GamepadButton kButtons[] = {
                SDL_GAMEPAD_BUTTON_DPAD_UP,   SDL_GAMEPAD_BUTTON_DPAD_DOWN,  SDL_GAMEPAD_BUTTON_DPAD_LEFT,
                SDL_GAMEPAD_BUTTON_DPAD_RIGHT, SDL_GAMEPAD_BUTTON_START,     SDL_GAMEPAD_BUTTON_BACK,
                SDL_GAMEPAD_BUTTON_LEFT_STICK, SDL_GAMEPAD_BUTTON_RIGHT_STICK};
            for (int i = 0; i < 8; i++) p.buttons |= uint16_t(SDL_GetGamepadButton(pad, kButtons[i]) << i);
            // A B X Y black white
            constexpr SDL_GamepadButton kAnalog[] = {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST,
                                                     SDL_GAMEPAD_BUTTON_WEST,  SDL_GAMEPAD_BUTTON_NORTH,
                                                     SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER};
            for (int i = 0; i < 6; i++) p.analog[i] = SDL_GetGamepadButton(pad, kAnalog[i]) ? 0xFF : 0;
            auto axis = [&](SDL_GamepadAxis a) { return int(SDL_GetGamepadAxis(pad, a)); };
            // 0 to 32767 into 0 to 255
            p.analog[6] = uint8_t(std::max(axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER), 0) >> 7);
            p.analog[7] = uint8_t(std::max(axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER), 0) >> 7);
            // SDL's sticks have y down
            // not plain negation: -32768 has no positive
            p.lx = int16_t(axis(SDL_GAMEPAD_AXIS_LEFTX));
            p.ly = int16_t(-1 - axis(SDL_GAMEPAD_AXIS_LEFTY));
            p.rx = int16_t(axis(SDL_GAMEPAD_AXIS_RIGHTX));
            p.ry = int16_t(-1 - axis(SDL_GAMEPAD_AXIS_RIGHTY));
            if (InUse(p)) Used(DeviceOf(pad));
        }
    }
    return p;
}

Pad Poll(int port) {
    Pad p = PollRaw(port);
    // the keyboard is controller 1 even without a pad plugged in there
    if (port == 0 && app::Get().keyboard) {
        if (KeyboardPad(p)) Used(Device::Keyboard);
        p.connected = true;
    }
    if (app::kGame.pad) app::kGame.pad(port, p);
    if (g_blocked) {
        bool connected = p.connected;
        p = Pad{};
        p.connected = connected;
    }
    return p;
}

uint16_t HeldOnAnyController() {
    constexpr std::pair<SDL_GamepadButton, uint16_t> kFaceButtons[] = {
        {SDL_GAMEPAD_BUTTON_SOUTH, 0x1000}, {SDL_GAMEPAD_BUTTON_EAST, 0x2000},
        {SDL_GAMEPAD_BUTTON_WEST, 0x4000},  {SDL_GAMEPAD_BUTTON_NORTH, 0x8000}};
    std::lock_guard lock(g_lock);
    UpdatePads();
    uint16_t held = 0;
    for (SDL_Gamepad* pad : g_pads)
        for (auto [button, mask] : kFaceButtons)
            if (pad && SDL_GetGamepadButton(pad, button)) held |= mask;
    return held;
}

// the motors run until set again
void Rumble(int port, uint16_t left, uint16_t right) {
    if (app::kGame.rumble) app::kGame.rumble(port, left, right);
    if (!app::Get().rumble) left = right = 0;
    std::lock_guard lock(g_lock);
    if (port >= 0 && port < 4 && g_pads[port]) SDL_RumbleGamepad(g_pads[port], left, right, 0);
}

}  // namespace input
