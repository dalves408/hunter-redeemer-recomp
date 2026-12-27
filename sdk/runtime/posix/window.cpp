// Linux and Android: the host side of app/main.cpp, app/splash.cpp, app/handover.cpp and app/system_info.cpp on SDL3.
// The main thread owns the window and SDL's events; what other threads ask about it is kept in atomics here. The
// game's own menus take Windows' messages (GameInfo::message), so events are given to them as those.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#ifdef __ANDROID__
#include <dlfcn.h>
#include <jni.h>
#include <sys/system_properties.h>
#include <unwind.h>
#else
#include <execinfo.h>
#endif
#include <imgui.h>
#include <backends/imgui_impl_win32.h>
#include <signal.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <fcntl.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <fstream>
#include <thread>

#include "app/app.h"
#include "app/memcard.h"
#include "app/netplay.h"
#include "core/input.h"
#include "core/log.h"
#include "gpu/backend.h"
#include "image_symbols.h"
#include "kernel/kernel.h"
#include "posix/include/windows.h"

namespace input {
void GamepadEvent(const SDL_Event& e);  // core/input.cpp
}

namespace d3dvk {
bool MenuTick();  // d3d11_vk.cpp
void ShowEarly(SDL_Window*);
void Background(bool on);
}

namespace app {

namespace {

SDL_Window* g_window = nullptr;
SDL_Window* g_splash = nullptr;
std::vector<std::string> g_args;
uint32_t g_event = 0;  // PostMessageW's

// asked from any thread
std::atomic<uint64_t> g_desktop{0}, g_client{0}, g_cursor{0};  // two 32-bit halves each
std::atomic<uint32_t> g_refresh{0};
std::atomic<bool> g_focus{false};
std::atomic<bool> g_down[256], g_hit[256];

constexpr UINT kApplyDisplay = WM_APP + 1, kOpenWindow = WM_APP + 2;
std::mutex g_open_lock;
std::condition_variable g_open_cv;
bool g_opened = false;

uint64_t Pair(int a, int b) { return uint64_t(uint32_t(a)) << 32 | uint32_t(b); }

bool HasArg(const char* a) { return std::find(g_args.begin(), g_args.end(), a) != g_args.end(); }

// ---- crashes --------------------------------------------------------------------------------------------------------

void OnCrash(int sig, siginfo_t* si, void*) {
    static std::atomic<bool> once{false};
    if (!once.exchange(true)) {
        kernel::Thread* t = kernel::Current();
        uint64_t va = reinterpret_cast<uintptr_t>(si->si_addr), base = reinterpret_cast<uintptr_t>(kernel::g_base);
        LOGE("crash: signal %d (%s) at %llX, guest %08llX, guest thread %X", sig, strsignal(sig), (unsigned long long)va,
             (unsigned long long)(va - base), t ? t->id : 0);
#ifdef __ANDROID__
        int left = 64;
        _Unwind_Backtrace(
            [](_Unwind_Context* c, void* n) {
                uintptr_t pc = _Unwind_GetIP(c);
                Dl_info d{};
                dladdr(reinterpret_cast<void*>(pc), &d);
                LOGE("  %s+%zX %s", d.dli_fname ? d.dli_fname : "?", size_t(pc - reinterpret_cast<uintptr_t>(d.dli_fbase)),
                     d.dli_sname ? d.dli_sname : "");
                return --*static_cast<int*>(n) > 0 ? _URC_NO_REASON : _URC_END_OF_STACK;
            },
            &left);
#else
        void* at[64];
        int n = backtrace(at, 64);
        if (char** names = backtrace_symbols(at, n))
            for (int i = 0; i < n; i++) LOGE("  %s", names[i]);
#endif
        if (t && t->ctx) kernel::LogGuestStack(*t->ctx, 256);
        logx::Flush();
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

void DumpThreads() {
    gpu::g_capture = true;
    for (auto& t : kernel::Threads())
        if (t->ctx) {
            LOGI("thread %X", t->id);
            kernel::LogGuestStack(*t->ctx, 512);
        }
}

// ---- the window -----------------------------------------------------------------------------------------------------

void ReadDisplay() {
    SDL_DisplayID d = g_window ? SDL_GetDisplayForWindow(g_window) : SDL_GetPrimaryDisplay();
    if (!d) d = SDL_GetPrimaryDisplay();
    if (const SDL_DisplayMode* m = SDL_GetDesktopDisplayMode(d)) {
        float k = m->pixel_density > 0 ? m->pixel_density : 1;
        g_desktop = Pair(int(std::lround(m->w * k)), int(std::lround(m->h * k)));
    }
    if (const SDL_DisplayMode* m = SDL_GetCurrentDisplayMode(d)) g_refresh = m->refresh_rate > 1 ? uint32_t(std::lround(m->refresh_rate)) : 0;
}

void ReadSize() {
    int w = 0, h = 0;
    if (SDL_GetWindowSizeInPixels(g_window, &w, &h)) g_client = Pair(w, h);
}

void ApplyNow() {
    const Settings& s = Get();
    ReadDisplay();
    if (s.display_mode == DisplayMode::Windowed) {
        SDL_SetWindowFullscreen(g_window, false);
        SDL_SyncWindow(g_window);
        SDL_SetWindowBordered(g_window, true);
        SDL_Rect area{0, 0, 1280, 720};
        SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(g_window), &area);
        float density = std::max(SDL_GetWindowPixelDensity(g_window), 0.1f);
        Mode out = Output();
        // the size set in the settings when it fits with a title bar, else 85% of the height at the screen's shape
        int aw = area.w - 16, ah = area.h - 40;
        int cw = int(out.width / density), ch = int(out.height / density);
        if (!(s.width && s.height) || cw > aw || ch > ah) {
            float shape = float(out.width) / float(std::max<uint32_t>(out.height, 1));
            ch = int(ah * 0.85f);
            cw = int(ch * shape);
            if (cw > aw) {
                cw = int(aw * 0.85f);
                ch = int(cw / shape);
            }
        }
        SDL_SetWindowSize(g_window, cw, ch);
        SDL_SetWindowPosition(g_window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    } else {
        // the desktop's own size is no mode change
        SDL_DisplayMode mode{};
        uint64_t desk = g_desktop;
        bool change = s.width && s.height && Pair(int(s.width), int(s.height)) != desk &&
                      SDL_GetClosestFullscreenDisplayMode(SDL_GetDisplayForWindow(g_window), int(s.width), int(s.height), 0,
                                                          true, &mode);
        SDL_SetWindowFullscreenMode(g_window, change ? &mode : nullptr);
        SDL_SetWindowFullscreen(g_window, true);
    }
    SDL_SyncWindow(g_window);
    ReadSize();
}

int VirtualKey(const SDL_KeyboardEvent& k) {
    if (k.key >= 'a' && k.key <= 'z') return int(k.key) - 'a' + 'A';
    if (k.key >= '0' && k.key <= '9') return int(k.key);
    if (k.scancode >= SDL_SCANCODE_F1 && k.scancode <= SDL_SCANCODE_F12) return VK_F1 + (k.scancode - SDL_SCANCODE_F1);
    if (k.scancode >= SDL_SCANCODE_1 && k.scancode <= SDL_SCANCODE_9) return '1' + (k.scancode - SDL_SCANCODE_1);
    if (k.scancode >= SDL_SCANCODE_KP_1 && k.scancode <= SDL_SCANCODE_KP_9) return VK_NUMPAD0 + 1 + (k.scancode - SDL_SCANCODE_KP_1);
    switch (k.scancode) {
        case SDL_SCANCODE_0: return '0';
        case SDL_SCANCODE_KP_0: return VK_NUMPAD0;
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER: return VK_RETURN;
        case SDL_SCANCODE_ESCAPE:
        case SDL_SCANCODE_AC_BACK: return VK_ESCAPE;
        case SDL_SCANCODE_BACKSPACE: return VK_BACK;
        case SDL_SCANCODE_TAB: return VK_TAB;
        case SDL_SCANCODE_SPACE: return VK_SPACE;
        case SDL_SCANCODE_LEFT: return VK_LEFT;
        case SDL_SCANCODE_RIGHT: return VK_RIGHT;
        case SDL_SCANCODE_UP: return VK_UP;
        case SDL_SCANCODE_DOWN: return VK_DOWN;
        case SDL_SCANCODE_HOME: return VK_HOME;
        case SDL_SCANCODE_END: return VK_END;
        case SDL_SCANCODE_PAGEUP: return VK_PRIOR;
        case SDL_SCANCODE_PAGEDOWN: return VK_NEXT;
        case SDL_SCANCODE_INSERT: return VK_INSERT;
        case SDL_SCANCODE_DELETE: return VK_DELETE;
        case SDL_SCANCODE_LSHIFT: return VK_LSHIFT;
        case SDL_SCANCODE_RSHIFT: return VK_RSHIFT;
        case SDL_SCANCODE_LCTRL: return VK_LCONTROL;
        case SDL_SCANCODE_RCTRL: return VK_RCONTROL;
        case SDL_SCANCODE_LALT: return VK_LMENU;
        case SDL_SCANCODE_RALT: return VK_RMENU;
        case SDL_SCANCODE_MINUS: return VK_OEM_MINUS;
        case SDL_SCANCODE_EQUALS: return VK_OEM_PLUS;
        case SDL_SCANCODE_COMMA: return VK_OEM_COMMA;
        case SDL_SCANCODE_PERIOD: return VK_OEM_PERIOD;
        default: return 0;
    }
}
// the messages name both Shift keys VK_SHIFT, and so on
int EitherKey(int vk) {
    return vk == VK_LSHIFT || vk == VK_RSHIFT       ? VK_SHIFT
           : vk == VK_LCONTROL || vk == VK_RCONTROL ? VK_CONTROL
           : vk == VK_LMENU || vk == VK_RMENU       ? VK_MENU
                                                    : vk;
}
void Key(int vk, bool down) {
    if (!vk) return;
    for (int k : {vk, EitherKey(vk)}) {
        if (down && !g_down[k]) g_hit[k] = true;
        g_down[k] = down;
    }
}
void KeysUp() {
    for (auto& d : g_down) d = false;
}

// true when the game took it
bool Message(UINT msg, WPARAM wp, LPARAM lp) {
    intptr_t result = 0;
    return kGame.message && kGame.message(g_window, msg, wp, lp, &result);
}

LPARAM MousePoint(float x, float y) {
    float k = SDL_GetWindowPixelDensity(g_window);
    if (k <= 0) k = 1;
    int px = int(x * k), py = int(y * k);
    g_cursor = Pair(px, py);
    return MAKELPARAM(px, py);
}

bool g_quit = false;

struct Timer {
    UINT_PTR id;
    UINT ms;
    uint64_t due;
};
std::vector<Timer> g_timers;  // window thread

// sends what is due; the milliseconds until the next one
int RunTimers() {
    uint64_t now = SDL_GetTicks();
    for (size_t i = 0; i < g_timers.size(); i++) {
        Timer& t = g_timers[i];
        if (t.due > now) continue;
        t.due = now + t.ms;
        Message(WM_TIMER, t.id, 0);  // may add or end timers
    }
    now = SDL_GetTicks();
    uint64_t wait = 500;
    for (const Timer& t : g_timers) wait = std::min(wait, t.due > now ? t.due - now : 0);
    if (d3dvk::MenuTick()) wait = std::min<uint64_t>(wait, 30);
    return int(wait);
}

void Own(UINT msg, WPARAM wp, LPARAM lp) {
    if (Message(msg, wp, lp)) return;
    if (msg == kApplyDisplay) {
        ApplyNow();
    } else if (msg == kOpenWindow) {
        CloseSplash();
        SDL_ShowWindow(g_window);
        if (wp) ApplyNow();
        SDL_RaiseWindow(g_window);
        ReadSize();
        std::lock_guard lock(g_open_lock);
        g_opened = true;
        g_open_cv.notify_all();
    } else if (msg == WM_CLOSE) {
        g_quit = true;
    }
}

void Handle(const SDL_Event& e) {
    if (e.type == g_event) return Own(UINT(e.user.code), WPARAM(e.user.data1), LPARAM(e.user.data2));
    switch (e.type) {
        case SDL_EVENT_QUIT: g_quit = true; break;
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            if (e.window.windowID == SDL_GetWindowID(g_window)) Own(WM_CLOSE, 0, 0);
            break;
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
            ReadSize();
            Message(WM_SIZE, 0, LPARAM(g_client.load()));
            break;
        case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
        case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED:
        case SDL_EVENT_DISPLAY_DESKTOP_MODE_CHANGED: ReadDisplay(); break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            if (e.window.windowID != SDL_GetWindowID(g_window)) break;
            g_focus = true;
            Message(WM_ACTIVATE, 1, 0);
            break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            if (e.window.windowID != SDL_GetWindowID(g_window)) break;
            g_focus = false;
            KeysUp();
            Message(WM_ACTIVATE, WA_INACTIVE, 0);
            Message(WM_KILLFOCUS, 0, 0);
            break;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            int vk = VirtualKey(e.key);
            if (!vk) break;
            bool down = e.type == SDL_EVENT_KEY_DOWN, alt = (e.key.mod & SDL_KMOD_ALT) != 0;
            Key(vk, down);
            UINT msg = down ? (alt ? WM_SYSKEYDOWN : WM_KEYDOWN) : alt ? WM_SYSKEYUP : WM_KEYUP;
            LPARAM lp = 1 | (alt ? LPARAM(1) << 29 : 0) | (down && !e.key.repeat ? 0 : LPARAM(1) << 30) | (down ? 0 : LPARAM(1) << 31);
            bool taken = Message(msg, WPARAM(EitherKey(vk)), lp);
            // the keys Windows also gives a character for, that no text event has
            if (down && !alt && (vk == VK_BACK || vk == VK_RETURN || vk == VK_ESCAPE || vk == VK_TAB)) Message(WM_CHAR, WPARAM(vk), lp);
            if (down && alt && vk == VK_F4) Own(WM_CLOSE, 0, 0);
            if (down && !taken && vk == VK_F3) DumpThreads();
            break;
        }
        case SDL_EVENT_TEXT_INPUT:
            for (wchar_t c : Widen(e.text.text)) Message(WM_CHAR, WPARAM(c), 1);
            break;
        case SDL_EVENT_MOUSE_MOTION: {
            LPARAM at = MousePoint(e.motion.x, e.motion.y);
            Message(WM_SETCURSOR, 0, MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
            Message(WM_MOUSEMOVE, 0, at);
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            LPARAM at = MousePoint(e.button.x, e.button.y);
            bool down = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            int b = e.button.button;
            if (b == SDL_BUTTON_LEFT) Key(VK_LBUTTON, down), Message(down ? WM_LBUTTONDOWN : WM_LBUTTONUP, 0, at);
            if (b == SDL_BUTTON_RIGHT) Key(VK_RBUTTON, down), Message(down ? WM_RBUTTONDOWN : WM_RBUTTONUP, 0, at);
            if (b == SDL_BUTTON_MIDDLE) Key(VK_MBUTTON, down), Message(down ? WM_MBUTTONDOWN : WM_MBUTTONUP, 0, at);
            break;
        }
        case SDL_EVENT_MOUSE_WHEEL:
            Message(WM_MOUSEWHEEL, WPARAM(uint32_t(uint16_t(int16_t(e.wheel.y * float(WHEEL_DELTA)))) << 16),
                    MousePoint(e.wheel.mouse_x, e.wheel.mouse_y));
            break;
        case SDL_EVENT_GAMEPAD_ADDED:
        case SDL_EVENT_GAMEPAD_REMOVED: input::GamepadEvent(e); break;
        default: break;
    }
}

}  // namespace

std::filesystem::path ExeDir() {
    static const std::filesystem::path dir = [] {
#ifdef __ANDROID__
        // Android/data/org.hunterredeemer.recomp/files: a PC reaches it over USB
        const char* files = SDL_GetAndroidExternalStoragePath();
        return std::filesystem::path(files ? files : SDL_GetAndroidInternalStoragePath());
#endif
        if (const char* home = std::getenv("HR_HOME"); home && *home) return std::filesystem::path(home);  // AppRun's choice
        if (const char* data = std::getenv("RECOMPLAUNCHER_DATA"); data && *data) return std::filesystem::path(data);
        // an AppImage's own files are read only: the game and its saves are beside the image
        if (const char* image = std::getenv("APPIMAGE"); image && *image) return std::filesystem::path(image).parent_path();
        std::error_code ec;
        return std::filesystem::read_symlink("/proc/self/exe", ec).parent_path();
    }();
    return dir;
}

std::filesystem::path CacheDir() {
#ifndef __ANDROID__
    static const std::filesystem::path dir = [] {
        std::filesystem::path d = ExeDir();
        const char* data = std::getenv("RECOMPLAUNCHER_DATA");
        if (!data || !*data || d != std::filesystem::path(data)) return d;
        std::error_code ec;  // the launcher leaves {data}/cache out of its backups
        std::filesystem::create_directories(d / "cache", ec);
        return d / "cache";
    }();
    return dir;
#else
    return ExeDir();
#endif
}

std::vector<int> g_started_with;  // the files open before main, set there
bool StartedWith(int fd) { return std::find(g_started_with.begin(), g_started_with.end(), fd) != g_started_with.end(); }

// the files that come with the game (shader_keys.bin, pipelines.bin): an AppImage has them inside, by the program
std::filesystem::path ShippedDir() {
#ifdef __ANDROID__
    return ExeDir();  // MainActivity puts them there at each start
#else
    std::error_code ec;
    return std::filesystem::read_symlink("/proc/self/exe", ec).parent_path();
#endif
}

int Instance() {
    static const int n = [] {
        for (size_t i = 0; i < g_args.size(); i++) {
            if (g_args[i].rfind("--instance", 0)) continue;
            const char* v = g_args[i].size() > 10 ? g_args[i].c_str() + 11 : i + 1 < g_args.size() ? g_args[i + 1].c_str() : "0";
            return std::clamp(std::atoi(v), 0, 8);
        }
        return 0;
    }();
    return n;
}

void* Window() { return g_window; }

void PumpWindow() {
    SDL_Event e;
    while (SDL_PollEvent(&e)) Handle(e);
    RunTimers();
    if (g_quit) {  // closed while the game was not started yet
        logx::Flush();
        std::_Exit(0);
    }
}

std::recursive_mutex& UiLock() {
    static std::recursive_mutex m;
    return m;
}

Mode Desktop() {
    uint64_t d = g_desktop;
    return d ? Mode{uint32_t(d >> 32), uint32_t(d)} : Mode{1920, 1080};
}

void ApplyDisplay() { PostMessageW(g_window, kApplyDisplay, 0, 0); }
void OpenGameWindow(bool apply) {
    PostMessageW(g_window, kOpenWindow, apply, 0);
    std::unique_lock lock(g_open_lock);
    g_open_cv.wait(lock, [] { return g_opened; });
}

// An online game runs at 60 on every device at once. A screen slower than that (a 55 Hz tablet) must not hold it, and
// with it everyone else, at its own pace: it then shows the newest frame when it can.
bool ScreenTooSlow() { return g_refresh && g_refresh < 60 && kernel::sched::On(); }

void Pace() {
    using clock = std::chrono::steady_clock;
    static clock::time_point next = clock::now();
    uint32_t cap = Get().fps_cap;
    if (cap == kFpsCapRefresh) cap = ScreenTooSlow() ? 60 : g_refresh.load();
    auto now = clock::now();
    if (!cap) {
        next = now;
        return;
    }
    auto period = std::chrono::nanoseconds(1000000000ull / cap);
    next += period;
    if (next < now - period) next = now;
#ifdef __ANDROID__
    std::this_thread::sleep_until(next);  // no waiting awake on a battery
#else
    if (auto until = next - std::chrono::microseconds(300); clock::now() < until) std::this_thread::sleep_until(until);
    while (clock::now() < next) std::this_thread::yield();
#endif
}

// ---- a relaunch replaces this process (kernel::Relaunch), so nothing is handed over ----------------------------------

bool StartHandover() { return false; }
bool HandingOver() { return false; }
void FinishHandover() {}

// ---- the game's files (FindGame) ------------------------------------------------------------------------------------

#ifdef __ANDROID__
void Restart(const std::vector<std::string>& args) {
    auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    auto activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (!env || !activity) return;
    std::vector<std::string> all = args;
    if (!args.empty())
        for (char** e = environ; e && *e; e++)  // the lobby leaves its choices for the next start there
            if (!std::strncmp(*e, "HR_", 3) || !std::strncmp(*e, "XBE_", 4)) all.push_back(std::string("--env=") + *e);
    jobjectArray list = env->NewObjectArray(jsize(all.size()), env->FindClass("java/lang/String"), nullptr);
    for (size_t i = 0; i < all.size(); i++) env->SetObjectArrayElement(list, jsize(i), env->NewStringUTF(all[i].c_str()));
    jclass cls = env->GetObjectClass(activity);
    env->CallStaticVoidMethod(cls, env->GetStaticMethodID(cls, "restart", "([Ljava/lang/String;)V"), list);
    if (env->ExceptionCheck()) env->ExceptionClear();
    logx::Flush();
    SDL_Delay(300);  // the request leaves before this process does
}
#endif

std::filesystem::path PickPath(bool folder) {
    struct Pick {
        std::atomic<bool> done{false};
        std::string path;
    };
    auto* pick = new Pick;  // leaked when the dialog never answers
    auto answer = [](void* p, const char* const* files, int) {
        auto* k = static_cast<Pick*>(p);
        if (files && *files) k->path = *files;
        k->done = true;
    };
    static const SDL_DialogFileFilter kinds[] = {{"Xbox disc image", "iso;xiso"}, {"All files", "*"}};
    if (folder) SDL_ShowOpenFolderDialog(answer, pick, nullptr, nullptr, false);
    else SDL_ShowOpenFileDialog(answer, pick, nullptr, kinds, 2, nullptr, false);
    while (!pick->done) {
        SDL_PumpEvents();
        SDL_Delay(10);
    }
    return pick->path;
}

// ---- the splash -----------------------------------------------------------------------------------------------------

namespace {
std::atomic<bool> g_waiting{false};
std::chrono::steady_clock::time_point g_until;
}  // namespace

bool OpenSplash() {
    if (HasArg("--relaunched")) return false;
    std::string base = (ExeDir() / Narrow(kGame.splash)).string();
    SDL_Surface* pic = SDL_LoadPNG((base + ".png").c_str());
    if (!pic) pic = SDL_LoadBMP((base + ".bmp").c_str());
    if (!pic) return false;
    g_splash = SDL_CreateWindow(Narrow(kGame.title).c_str(), pic->w, pic->h, SDL_WINDOW_BORDERLESS | SDL_WINDOW_TRANSPARENT);
    SDL_Surface* to = g_splash ? SDL_GetWindowSurface(g_splash) : nullptr;
    if (to) {
        SDL_ClearSurface(to, 0, 0, 0, 0);
        SDL_PremultiplySurfaceAlpha(pic, false);
        SDL_SetSurfaceBlendMode(pic, SDL_BLENDMODE_NONE);
        SDL_BlitSurface(pic, nullptr, to, nullptr);
        SDL_UpdateWindowSurface(g_splash);
    }
    SDL_DestroySurface(pic);
    if (!to) {
        LOGR("splash: not shown: %s", SDL_GetError());
        CloseSplash();
        return false;
    }
    g_until = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    g_waiting = true;
    return true;
}

void SplashFirstFrame() {
    if (!g_waiting.exchange(false)) return;
    std::this_thread::sleep_until(g_until);
    OpenGameWindow();
}

void CloseSplash() {
    if (g_splash) SDL_DestroyWindow(g_splash);
    g_splash = nullptr;
}

// ---- the log's opening lines -----------------------------------------------------------------------------------------

namespace {
std::string FileValue(const char* path, const char* key) {
    std::ifstream f(path);
    for (std::string line; std::getline(f, line);) {
        if (line.rfind(key, 0)) continue;
        line.erase(0, std::strlen(key));
        line.erase(0, line.find_first_not_of(" \t:=\""));
        while (!line.empty() && (line.back() == '"' || line.back() == ' ')) line.pop_back();
        return line;
    }
    return "unknown";
}
}  // namespace

void LogSystem() {
    std::time_t now = std::time(nullptr);
    char date[32] = {};
    std::strftime(date, sizeof(date), "%Y-%m-%d %H:%M:%S", std::localtime(&now));
    LOGR("%s (%s), %s", Narrow(kGame.title).c_str(), IMAGE_XBE, date);
    LOGR("Path: %s", ExeDir().c_str());
    utsname u{};
    uname(&u);
#ifdef __ANDROID__
    auto prop = [](const char* name) {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get(name, v);
        return std::string(v);
    };
    LOGR("OS: Android %s (%s %s), Linux %s", prop("ro.build.version.release").c_str(), prop("ro.product.manufacturer").c_str(),
         prop("ro.product.model").c_str(), u.release);
    LOGR("CPU: %s %s (%u threads)", prop("ro.soc.manufacturer").c_str(), prop("ro.soc.model").c_str(),
         std::thread::hardware_concurrency());
#else
    LOGR("OS: %s, Linux %s, %s", FileValue("/etc/os-release", "PRETTY_NAME").c_str(), u.release, SDL_GetCurrentVideoDriver());
    LOGR("CPU: %s (%u threads)", FileValue("/proc/cpuinfo", "model name").c_str(), std::thread::hardware_concurrency());
#endif
    struct sysinfo si{};
    sysinfo(&si);
    LOGR("RAM: %.1f GB", double(si.totalram) * si.mem_unit / 1073741824.0);
    Mode desk = Desktop();
    LOGR("Desktop: %ux%u", desk.width, desk.height);
    LogSettings();
}

// the recompiled code is linked into this executable
bool PrepareGameCode(const GameFiles&) { return true; }

namespace {

#ifdef __ANDROID__
// the window's surface goes with the app into the background, and the drawing with it
bool OnLifecycle(void*, SDL_Event* e) {
    if (e->type == SDL_EVENT_WILL_ENTER_BACKGROUND) d3dvk::Background(true);
    else if (e->type == SDL_EVENT_DID_ENTER_FOREGROUND) d3dvk::Background(false);
    return true;
}
#endif

int Run() {
    struct sigaction sa{};
    sa.sa_sigaction = OnCrash;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) sigaction(s, &sa, nullptr);
    signal(SIGPIPE, SIG_IGN);

    bool relaunched = HasArg("--relaunched");
    std::string log = kGame.log;
    if (Instance() > 1) log += "-" + std::to_string(Instance());
    logx::Init((ExeDir() / "logs").string(), log, relaunched);
    SDL_SetHint(SDL_HINT_APP_NAME, Narrow(kGame.title).c_str());
    SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, "0");
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
#ifdef __ANDROID__
    // SDL lets a resizable window turn to portrait, over the manifest's sensorLandscape
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
#endif
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
        LOGE("window: SDL's video did not start: %s", SDL_GetError());
        logx::Flush();
        std::fprintf(stderr, "%s\n", SDL_GetError());
        return 1;
    }
    g_event = SDL_RegisterEvents(1);
#ifdef __ANDROID__
    SDL_AddEventWatch(OnLifecycle, nullptr);
#endif
    ReadDisplay();
    Load();
    if (kGame.init) kGame.init();
    if (relaunched && !logx::kVerbose) LOGR("Relaunched: %s", IMAGE_XBE);
    else LogSystem();

    GameFiles game;
    if (!FindGame(game) || !PrepareGameCode(game)) {
#ifdef __ANDROID__
        // back to SetupActivity, which asks for another disc image
        std::error_code ec;
        std::filesystem::rename(ExeDir() / "assets/game.iso", ExeDir() / "assets/game.iso.unusable", ec);
        Restart({});
        std::_Exit(1);
#endif
        return 1;
    }

    bool splash = OpenSplash();
    std::string title = Narrow(kGame.title);
    if (Instance()) title += " [" + std::to_string(Instance()) + "]";
    g_window = SDL_CreateWindow(title.c_str(), 1280, 720,
                                SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN);
    if (!g_window) {
        LOGE("window: %s", SDL_GetError());
        MessageBoxW(nullptr, L"The game's window could not be opened: no Vulkan driver was found.", kGame.short_title, MB_ICONERROR);
        return 1;
    }
    ReadSize();
    if (!splash) Own(kOpenWindow, TRUE, 0);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    ImGui_ImplWin32_Init(g_window);
#ifndef __ANDROID__
    SDL_StartTextInput(g_window);
#endif

    input::Init();
    if (kGame.window) kGame.window(g_window);
    std::string hdd = Instance() > 1 ? "hdd" + std::to_string(Instance()) : "hdd";
    memcard::SetHome(ExeDir() / hdd);
    std::string data_dir = netplay::DataDir((ExeDir() / hdd).string());
    if (netplay::Active()) d3dvk::ShowEarly(g_window);
    netplay::Connect();
    if (!kernel::Boot(std::move(game.xbe), IMAGE_XBE, game.dir.string(), data_dir)) {
        MessageBoxW(g_window, L"The game failed to start, see the log in the logs folder.", kGame.short_title, MB_ICONERROR);
        return 1;
    }
    while (!g_quit) {
        SDL_Event e;
#ifdef __ANDROID__
        // SDL's wait spins there; its poll sleeps while the app is in the background
        int wait = RunTimers();
        bool any = false;
        bool tapped = false;
        for (; SDL_PollEvent(&e) && !g_quit; any = true) {
            tapped |= e.type == SDL_EVENT_MOUSE_BUTTON_UP;
            Handle(e);
        }
        if (!any) SDL_Delay(Uint32(std::clamp(wait, 1, 4)));
        static int typing = 0;  // the system's keyboard, only for something that takes letters
        int now = kGame.typing ? kGame.typing() : 0;
        if (now != typing || (now && tapped && !SDL_ScreenKeyboardShown(g_window))) {
            auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
            auto activity = static_cast<jobject>(SDL_GetAndroidActivity());
            jclass cls = env->GetObjectClass(activity);
            env->CallStaticVoidMethod(cls, env->GetStaticMethodID(cls, "typing", "(I)V"), jint(now));
            env->DeleteLocalRef(cls);
            env->DeleteLocalRef(activity);
            if (now) SDL_StartTextInput(g_window);
            else SDL_StopTextInput(g_window);
            typing = now;
        }
        // a 120 Hz screen at 60 saves about 8% of the power, for a game held to 60 frames
        static int slow = -1;
        if (int want = Get().fps_cap == 60 || Get().fps_cap == 30; want != slow) {
            auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
            auto activity = static_cast<jobject>(SDL_GetAndroidActivity());
            jclass cls = env->GetObjectClass(activity);
            env->CallStaticVoidMethod(cls, env->GetStaticMethodID(cls, "slowScreen", "(Z)V"), jboolean(want));
            env->DeleteLocalRef(cls);
            env->DeleteLocalRef(activity);
            slow = want;
        }
#else
        for (bool got = SDL_WaitEventTimeout(&e, RunTimers()); got && !g_quit; got = SDL_PollEvent(&e)) Handle(e);
#endif
    }
    logx::Flush();
    kernel::Shutdown(0);
    return 0;
}

}  // namespace
}  // namespace app

// ---- what windows.h asks about the window ----------------------------------------------------------------------------

BOOL GetClientRect(HWND, RECT* r) {
    uint64_t c = app::g_client;
    *r = {0, 0, LONG(c >> 32), LONG(uint32_t(c))};
    return TRUE;
}
SHORT GetAsyncKeyState(int vk) {
    if (vk < 0 || vk > 255) return 0;
    return SHORT((app::g_down[vk] ? 0x8000 : 0) | (app::g_hit[vk].exchange(false) ? 1 : 0));
}
UINT_PTR SetTimer(HWND, UINT_PTR id, UINT ms, void*) {
    KillTimer(nullptr, id);
    app::g_timers.push_back({id, ms, SDL_GetTicks() + ms});
    return id;
}
BOOL KillTimer(HWND, UINT_PTR id) {
    return std::erase_if(app::g_timers, [&](const app::Timer& t) { return t.id == id; }) != 0;
}
BOOL IsIconic(HWND) { return app::g_window && (SDL_GetWindowFlags(app::g_window) & SDL_WINDOW_MINIMIZED) != 0; }
HWND GetForegroundWindow() { return app::g_focus ? app::g_window : nullptr; }
BOOL GetCursorPos(POINT* p) {
    uint64_t c = app::g_cursor;
    *p = {LONG(c >> 32), LONG(uint32_t(c))};
    return TRUE;
}
BOOL PostMessageW(HWND, UINT msg, WPARAM wp, LPARAM lp) {
    SDL_Event e{};
    e.type = app::g_event;
    e.user.code = int(msg);
    e.user.data1 = reinterpret_cast<void*>(wp);
    e.user.data2 = reinterpret_cast<void*>(lp);
    return SDL_PushEvent(&e);
}

// the mouse cursor (window thread)
HCURSOR CreateColorCursor(const uint32_t* bgra, int size, int hot_x, int hot_y) {
    SDL_Surface* s = SDL_CreateSurfaceFrom(size, size, SDL_PIXELFORMAT_BGRA32, const_cast<uint32_t*>(bgra), size * 4);
    SDL_Cursor* c = s ? SDL_CreateColorCursor(s, hot_x, hot_y) : nullptr;
    SDL_DestroySurface(s);
    return c;
}
HCURSOR LoadCursorW(HINSTANCE, int id) {
    return SDL_CreateSystemCursor(id == IDC_CROSS ? SDL_SYSTEM_CURSOR_CROSSHAIR : SDL_SYSTEM_CURSOR_DEFAULT);
}
void SetCursor(HCURSOR c) {
    if (!c) {
        SDL_HideCursor();
        return;
    }
    SDL_SetCursor(static_cast<SDL_Cursor*>(c));
    SDL_ShowCursor();
}
HWND WindowFromPoint(POINT) { return SDL_GetMouseFocus(); }

// ImGui draws here, it takes no input: only the size and the time are needed of its platform side
static uint64_t g_imgui_time = 0;
bool ImGui_ImplWin32_Init(void*) { return true; }
void ImGui_ImplWin32_Shutdown() {}
void ImGui_ImplWin32_NewFrame() {
    ImGuiIO& io = ImGui::GetIO();
    uint64_t c = app::g_client;
    io.DisplaySize = ImVec2(float(c >> 32), float(uint32_t(c)));
    uint64_t now = SDL_GetTicksNS();
    io.DeltaTime = g_imgui_time ? std::clamp(float(now - g_imgui_time) / 1e9f, 1e-4f, 1.0f) : 1.0f / 60;
    g_imgui_time = now;
}

namespace setup {  // src/common/setup_linux.cpp: Setup inside the AppImage; -1 starts the game
int Main(const std::vector<std::string>& args);
}

#ifdef XBE_PROFILE_RECORD
extern "C" int __llvm_profile_write_file(void);
extern "C" void __llvm_profile_set_filename(const char*);
#endif

int main(int argc, char** argv) {
#ifdef XBE_PROFILE_RECORD
    // Android ends apps without a word: what ran is written while it runs
    static std::string profile = (app::ExeDir() / "game.profraw").string();
    __llvm_profile_set_filename(profile.c_str());
    std::thread([] {
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(20));
            __llvm_profile_write_file();
        }
    }).detach();
#endif
#ifndef __ANDROID__
    if (argc > 1 && !std::strcmp(argv[1], "--prepare")) return app::Prepare({argv + 2, argv + argc});
    if (int r = setup::Main({argv + 1, argv + argc}); r >= 0) return r;
#endif
    for (int fd = 3; fd < 4096; fd++)
        if (fcntl(fd, F_GETFD) >= 0) app::g_started_with.push_back(fd);
    app::g_args.assign(argv + 1, argv + argc);
#ifdef __ANDROID__
    std::erase_if(app::g_args, [](const std::string& a) {  // app::Restart's
        size_t eq = a.rfind("--env=", 0) ? std::string::npos : a.find('=', 6);
        if (eq != std::string::npos) setenv(a.substr(6, eq - 6).c_str(), a.c_str() + eq + 1, 1);
        return eq != std::string::npos;
    });
#endif
    return app::Run();
}
