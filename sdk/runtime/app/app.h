#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace gpu::texturedumper {
struct Image;
}

namespace input {
struct Pad;
}

// the host side: window, settings
namespace app {

enum class DisplayMode : uint32_t { Fullscreen, Borderless, Windowed };
inline constexpr uint32_t kFpsCapRefresh = 1;  // fps_cap: the monitor's refresh rate

struct Settings {
    DisplayMode display_mode = DisplayMode::Fullscreen;  // at the desktop size unless width and height are set
    uint32_t width = 0, height = 0;  // 0 is the desktop mode
    uint32_t render_scale = 1;       // 1 to 5 times the Xbox's 480 lines, 0 the screen's own
    uint32_t fps_cap = 60;           // 0 unlimited, kFpsCapRefresh the monitor's refresh rate
    bool vsync = true;
    uint32_t aniso = 0;              // 0 as the game asks
    bool custom_textures = true;     // images in textures\replacement\ beside the exe replace the game's
    bool dump_textures = false;      // each texture once into textures\dumps\ beside the exe
    uint32_t texture_dump_format = 0;  // 0 PNG, 1 DDS
    bool smaa = false;               // SMAA 1x, Ultra preset, on the presented frame (anti_aliasing = "smaa_ultra")
    bool rumble = true;              // controller vibration
    bool widescreen = true;          // a 4:3 game drawn wider to fill the screen (its hooks widen the cameras)
    bool keyboard = true;            // keyboard and mouse play as controller 1, beside a pad there
    uint32_t button_prompts = 0;     // the buttons shown: 0 the device in use, 1 Xbox, 2 PlayStation, 3 Nintendo, 4 keys
    bool memory_cards = false;       // offline: a memory unit in each controller (memcard.h; online: the guests' saves)
    std::string join_ip;                   // co-op: a host past the LAN the system link search also asks
    // online play (F1's ONLINE tab, lobby.h)
    uint32_t online_role = 0;              // 0 host, 1 join
    std::string online_name;               // empty: the PC's user name
    uint32_t online_players = 1;           // players on this PC, 1 to 3
    std::string online_address;            // join: the host's address
    uint32_t online_port = 47620;
    // send the new shaders this PC builds to the project (src/common/shader_share.cpp): -1 not asked yet, 0 no, 1 yes
    int share_shaders = -1;
    // a draw whose shader is not built yet waits for it (the old way) rather than skipping that draw while the shader
    // builds in the background; kept in the file only while on
    bool wait_for_shaders = false;
    bool audio_log = false;  // testing: voices logged as they play, as XBE_AUDIO_LOG does; kept only while on
};

Settings& Get();
void Load();
void Save();
void LogSettings();  // every setting, as the settings file has them
void LogSystem();    // the machine and the settings, at a run's start
void ApplyDisplay();  // any thread
struct Mode {
    uint32_t width, height;
};
Mode Desktop();
Mode Output();
float RenderScale(uint32_t guest_height);
// the output is 3:2 or wider: the console reports a widescreen TV and the frame is shown 16:9, else 4:3 as on a 4:3 TV;
// always false for a GameInfo::four_by_three game
bool Widescreen();
// widescreen on: how much wider than 4:3 the screen is (1 at 4:3, 1.333 at 16:9, up to 32:9), else 1; the game's
// cameras widen their view by it and the frame is shown at 4:3 times it
float WideFactor();
// online play (netplay.cpp): the host's widescreen and factor for every PC in the game, which they change the game's
// cameras and display flags with (-1 and 0: each PC's own)
inline std::atomic<int> g_online_wide{-1};
inline std::atomic<float> g_online_factor{0.0f};
// widescreen: what is on screen, shared by the game's hooks and the renderer
inline std::atomic<int> g_movie{0};          // > 0 while the game plays a movie (its hooks): shown 4:3, whole
inline std::atomic<bool> g_gameplay{false};  // the renderer saw gameplay last frame
// how much wider than the game drew them its 4:3 cameras are set up: WideFactor in gameplay, the menus' own factor on
// the menus (so they reach the screen's edges), 1 otherwise; set by the renderer each frame, read by the game's hooks
inline std::atomic<float> g_camera_wide{1.0f};
// The renderer sets g_camera_wide as it draws a frame, on its own thread, so when the game's next camera reads it
// depends on the PC's speed. Deterministic runs (online play) read g_camera_wide_frame instead: the value of the frame
// before the last one, which is always drawn by the time Swap returns. g_wide_drawn[i & 7] holds frame i's value.
inline float g_wide_drawn[8] = {1, 1, 1, 1, 1, 1, 1, 1};
inline std::atomic<uint32_t> g_frames_drawn{0};
inline std::atomic<float> g_camera_wide_frame{0.0f};  // 0: not deterministic, use g_camera_wide
// This PC's own value for g_camera_wide_frame. Online it is only the host's to give: what the renderer counts as
// gameplay or a menu can differ between PCs (a draw skipped while its shader builds), and the cameras it widens are
// the game's memory, so the host sends its frame class with its input and every PC widens the same (netplay.cpp).
inline std::atomic<float> g_camera_wide_local{0.0f};
// the factor for a frame class: 0 none, 1 gameplay, 2 a menu drawn wider; from the picture every PC shares online
float CameraWide(int frame_class);
int CameraWideClass(float k);
// how a movie is framed when widescreen is on, set by the game's hooks as it starts (from its file name), so it is
// right from the first frame: measured (cut to the picture inside its black borders), whole (4:3 with bars), fill
// (the middle 16:9 of the frame across the screen) or box (a fixed rectangle of the 640 x 480 frame)
enum class MovieFraming : int { Measured, Whole, Fill, Box };
inline std::atomic<int> g_movie_framing{int(MovieFraming::Measured)};
inline std::atomic<uint64_t> g_movie_box{0};  // Box: x0, y0, x1, y1 in console pixels, 16 bits each

std::filesystem::path ExeDir();
std::filesystem::path CacheDir();  // what the game can make again: beside the rest, or cache/ in Recomp Launcher's {data}
int Prepare(const std::vector<std::filesystem::path>& args);  // --prepare's (src/common/prepare.cpp); the exit code
// the game in assets (game_files.cpp): its folder and this executable's xbe, from the extracted files or a disc
// image (.iso), which it mounts as D:; false after telling the player what is missing
struct GameFiles {
    std::filesystem::path dir;
    std::vector<uint8_t> xbe;
};
bool FindGame(GameFiles& game);
std::string Sha1(const std::vector<uint8_t>& data);  // lower case hex
// the recompiled code, <exe>.dll, built from the game in assets when missing or out of date (game_code.cpp) and
// loaded; false after telling the player why the game cannot start, or when they chose not to start it yet
bool PrepareGameCode(const GameFiles& game);
int Instance();  // --instance N on the command line, 0 without: a second copy on this PC for system link tests
void* Window();  // HWND
// boot splash: GameInfo::splash .bmp or .png beside the exe, up before the game window
bool OpenSplash();        // window thread, at launch; false without one, and the game window opens at once
void SplashFirstFrame();  // the game's first Swap: waits out the splash's minimum, then opens the game window
void CloseSplash();       // window thread
void OpenGameWindow(bool apply = true);  // any thread but the window thread's; returns once the window is up
// relaunched: the previous instance keeps its window up until this one has shown its first frames (handover.cpp)
bool StartHandover();   // window thread, at launch; true: the game window starts hidden
bool HandingOver();
void FinishHandover();  // any thread but the window thread's: opens the game window, lets the old instance go

// held around ImGui: the window thread's messages and the renderer's frame
std::recursive_mutex& UiLock();

// what the game repo defines once
struct Option {  // a setting in the settings file, flag or value
    const char* key;
    bool* flag;
    uint32_t* value;
};
struct GameInfo {
    const wchar_t* title;        // window and splash
    const wchar_t* short_title;  // message boxes
    const wchar_t* name;         // window classes, crash dumps, handover event
    const char* log;             // log prefix
    const char* settings;        // settings file beside the exe
    const wchar_t* splash;       // .bmp or .png beside the exe
    const wchar_t* missing;      // message when neither the game files nor a disc image are found
    std::vector<std::pair<const char*, const char*>> images;  // xbe file name, executable name
    std::vector<Option> options;
    // the settings file's toml::table, for what options cannot hold
    void (*load)(const void* table);
    void (*save)(void* table);
    void (*init)();                // after the settings load, before the window and boot
    void (*loaded)();              // image in memory, before its entry runs
    void (*window)(void* hwnd);    // the game window is up, before boot
    // window thread, each message after ImGui's; true returns result instead of the host's handling
    bool (*message)(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result);
    void (*ui)(double fps);        // each frame inside the ImGui frame, UiLock held
    void (*pad)(int port, input::Pad& pad);  // a polled pad before the game gets it
    void (*rumble)(int port, uint16_t& left, uint16_t& right);
    void (*present)();             // the title's thread, at each Swap before the frame goes out: may block (pause)
    // a game that only draws 4:3: the console reports a 4:3 TV and the frame is shown 4:3 with bars on a wide screen,
    // never stretched
    bool four_by_three = false;
    int (*typing)() = nullptr;     // window thread: the lower edge of the text being typed, in the window; 0: none
    // pictures drawn in place of textures of the game, changing as it runs (button prompts); render thread
    bool (*art_size)(uint32_t w, uint32_t h) = nullptr;  // a texture this large may be one
    int (*art)(uint64_t key) = nullptr;                  // which one it is, by texturedumper::Key; -1 none
    uint32_t (*art_now)(int which) = nullptr;            // the picture to draw for it now, 0 the texture as it is
    bool (*art_image)(uint32_t picture, gpu::texturedumper::Image& out) = nullptr;
};
extern const GameInfo kGame;

#ifndef _WIN32
#ifdef __ANDROID__
// opens the app again once this process has ended; without arguments at its set-up screen
void Restart(const std::vector<std::string>& args);
#endif
void PumpWindow();  // window thread: keeps the system's hold on the window while it waits for something else
#endif

// sleeps out the rest of the frame for the fps cap
void Pace();

}  // namespace app
