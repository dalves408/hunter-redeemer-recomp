// the settings file beside the exe
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <atomic>
#include <fstream>
#include <mutex>
#include <sstream>

#include <toml++/toml.hpp>

#include "app/app.h"
#include "core/log.h"

namespace app {

namespace {

const char* kModes[] = {"fullscreen", "borderless", "windowed"};

std::filesystem::path File() { return ExeDir() / kGame.settings; }

}  // namespace

Settings& Get() {
    static Settings s;
    return s;
}

void Load() {
    Settings& s = Get();
    toml::table t;
    try {
        t = toml::parse_file(File().string());
    } catch (...) {
        return;
    }
    std::string mode = t["display_mode"].value_or(std::string(kModes[uint32_t(s.display_mode)]));
    for (uint32_t i = 0; i < 3; i++)
        if (mode == kModes[i]) s.display_mode = DisplayMode(i);
    // fullscreen at the desktop size is the borderless window; the menu offers Fullscreen and Windowed
    if (s.display_mode == DisplayMode::Borderless) s.display_mode = DisplayMode::Fullscreen;
#ifdef __ANDROID__
    s.display_mode = DisplayMode::Fullscreen;  // no windows there, whatever an older version saved
#endif
    s.width = t["width"].value_or(s.width);
    s.height = t["height"].value_or(s.height);
    s.render_scale = std::clamp(t["render_scale"].value_or(s.render_scale), 0u, 5u);
    s.fps_cap = t["fps_cap"].value_or(s.fps_cap);
    s.vsync = t["vsync"].value_or(s.vsync);
    s.aniso = t["anisotropic_filtering"].value_or(s.aniso);
    s.custom_textures = t["custom_textures"].value_or(s.custom_textures);
    s.dump_textures = t["dump_textures"].value_or(s.dump_textures);
    s.texture_dump_format = std::min(t["texture_dump_format"].value_or(s.texture_dump_format), 1u);
    s.smaa = t["anti_aliasing"].value_or(std::string(s.smaa ? "smaa_ultra" : "off")) == "smaa_ultra";
    s.rumble = t["vibration"].value_or(s.rumble);
    s.button_prompts = std::clamp(t["button_prompts"].value_or(s.button_prompts), 0u, 4u);
#ifndef __ANDROID__  // always on there
    s.widescreen = t["widescreen"].value_or(s.widescreen);
#endif
    s.keyboard = t["keyboard"].value_or(s.keyboard);
    s.memory_cards = t["memory_cards"].value_or(s.memory_cards);
    s.join_ip = t["join_ip"].value_or(s.join_ip);
    s.online_role = std::min(t["online_role"].value_or(s.online_role), 1u);
    s.online_name = t["online_name"].value_or(s.online_name);
    s.online_players = std::clamp(t["online_players"].value_or(s.online_players), 1u, 3u);
    s.online_address = t["online_address"].value_or(s.online_address);
    s.online_port = std::clamp(t["online_port"].value_or(s.online_port), 1u, 65534u);
    if (auto share = t["share_shaders"].value<bool>()) s.share_shaders = *share ? 1 : 0;
    s.wait_for_shaders = t["wait_for_shaders"].value_or(false);
    s.audio_log = t["audio_log"].value_or(false);
    for (const Option& o : kGame.options) {
        if (o.flag) *o.flag = t[o.key].value_or(*o.flag);
        else *o.value = t[o.key].value_or(*o.value);
    }
    if (kGame.load) kGame.load(&t);
}

namespace {

toml::table Table() {
    const Settings& s = Get();
    toml::table t{{"display_mode", kModes[uint32_t(s.display_mode)]},
                  {"width", int64_t(s.width)},
                  {"height", int64_t(s.height)},
                  {"render_scale", int64_t(s.render_scale)},
                  {"fps_cap", int64_t(s.fps_cap)},
                  {"vsync", s.vsync},
                  {"anisotropic_filtering", int64_t(s.aniso)},
                  {"custom_textures", s.custom_textures},
                  {"dump_textures", s.dump_textures},
                  {"texture_dump_format", int64_t(s.texture_dump_format)},
                  {"anti_aliasing", s.smaa ? "smaa_ultra" : "off"},
                  {"vibration", s.rumble},
                  {"widescreen", s.widescreen},
                  {"keyboard", s.keyboard},
                  {"button_prompts", int64_t(s.button_prompts)},
                  {"memory_cards", s.memory_cards},
                  {"join_ip", s.join_ip},
                  {"online_role", int64_t(s.online_role)},
                  {"online_name", s.online_name},
                  {"online_players", int64_t(s.online_players)},
                  {"online_address", s.online_address},
                  {"online_port", int64_t(s.online_port)}};
    if (s.share_shaders >= 0) t.insert("share_shaders", s.share_shaders == 1);  // absent: not asked yet
    if (s.wait_for_shaders) t.insert("wait_for_shaders", true);
    if (s.audio_log) t.insert("audio_log", true);
    for (const Option& o : kGame.options) {
        if (o.flag) t.insert(o.key, *o.flag);
        else t.insert(o.key, int64_t(*o.value));
    }
    if (kGame.save) kGame.save(&t);
    return t;
}

}  // namespace

void Save() {
    std::ofstream f(File());
    f << Table() << "\n";
}

void LogSettings() {
    std::ostringstream text;
    text << Table();
    std::istringstream lines(text.str());
    LOGR("Settings:");
    for (std::string line; std::getline(lines, line);)
        if (!line.empty()) LOGR("  %s", line.c_str());
}

#ifdef _WIN32  // elsewhere in posix/window.cpp
Mode Desktop() {
    HMONITOR mon = MonitorFromWindow(static_cast<HWND>(Window()), MONITOR_DEFAULTTOPRIMARY);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (GetMonitorInfoW(mon, &mi) && EnumDisplaySettingsW(mi.szDevice, ENUM_REGISTRY_SETTINGS, &dm))
        return {dm.dmPelsWidth, dm.dmPelsHeight};
    return {uint32_t(GetSystemMetrics(SM_CXSCREEN)), uint32_t(GetSystemMetrics(SM_CYSCREEN))};
}
#endif

Mode Output() {
    const Settings& s = Get();
    if (s.width && s.height) return {s.width, s.height};
    return Desktop();
}

bool Widescreen() {
    if (kGame.four_by_three) return false;
    if (int w = g_online_wide.load(); w >= 0) return w != 0;
    // asked per frame and per HUD quad: the desktop mode lookup only runs when the resolution setting changes
    static std::atomic<uint64_t> key{~0ull};
    static std::atomic<bool> wide{true};
    const Settings& s = Get();
    uint64_t k = uint64_t(s.width) << 32 | s.height;
    if (key.exchange(k) != k) {
        Mode m = Output();
        wide = m.width * 2 >= m.height * 3;  // 3:2 or wider
    }
    return wide;
}

// Output for every frame: the desktop mode lookup reads the registry, so it runs again only when the resolution
// setting or the window's monitor changes
Mode CachedOutput() {
#ifndef _WIN32
    return Output();  // the window's thread keeps the desktop's mode at hand
#else
    struct Key {
        uint32_t width;
        uint32_t height;
        HMONITOR monitor;
        bool operator==(const Key&) const = default;
    };
    static std::mutex lock;
    static Key key{};
    static Mode mode{};
    const Settings& s = Get();
    Key now{s.width, s.height, MonitorFromWindow(static_cast<HWND>(Window()), MONITOR_DEFAULTTOPRIMARY)};
    std::lock_guard<std::mutex> guard(lock);
    if (!(now == key) || !mode.height) {
        key = now;
        mode = Output();
    }
    return mode;
#endif
}

float RenderScale(uint32_t guest_height) {
    // whole multiples of the Xbox picture, 1x is its own 480 lines; or as many lines as the screen has, each drawn once
    uint32_t n = Get().render_scale;
    if (!n && guest_height) return std::clamp(float(CachedOutput().height) / float(guest_height), 1.0f, 5.0f);
    return float(std::clamp(n, 1u, 5u));
}

// as the renderer's (DrawFrame): gameplay widened by the picture's factor, the menus by their own to reach the edges
float CameraWide(int frame_class) {
    float k = Widescreen() ? 1.0f : WideFactor();
    if (frame_class == 1) return k;
    if (frame_class == 2 && k > 1.001f) return std::clamp(4.0f / 3.0f * k / (640.0f / 384.0f), 1.0f, 3.0f);
    return 1.0f;
}

int CameraWideClass(float k) {
    if (std::fabs(k - 1.0f) < 1e-4f) return 0;
    return std::fabs(k - CameraWide(1)) < 1e-4f ? 1 : 2;
}

float WideFactor() {
    if (float f = g_online_factor.load(); f > 0) return f;
    if (!Get().widescreen) return 1.0f;
    Mode m = CachedOutput();
    if (!m.width || !m.height) return 1.0f;
    return std::clamp(float(m.width) / float(m.height) / (4.0f / 3.0f), 1.0f, 8.0f / 3.0f);
}

}  // namespace app
