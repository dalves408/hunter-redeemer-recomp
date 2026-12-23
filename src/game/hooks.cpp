// Hooks for Hunter: The Reckoning - Redeemer's default.xbe (title 5655002D, XDK 5558, built 2003-10-08).
// A strong definition replaces the recompiled function at that address, for example:
//
// X86_EXTERN_FUNC(__imp__sub_00012345);
// X86_FUNC(sub_00012345) {
//     __imp__sub_00012345(ctx, base);  // the original
// }
//
// Log from hooks with LOGR or LOGE: release builds drop LOGI and LOGW.
//
// Addresses worth knowing: main 0x9DEF0 (frame loop at 0x9DF60), the intro movie loop 0x71C00 (BinkWait 0x21B3D0,
// frame draw and swap 0x71810), the renderer's swap method 0x1AF6F0.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "app/app.h"
#include "core/log.h"
#include "cpu/det_math.h"
#include "xdk/hle.h"
#ifndef _WIN32
#include <strings.h>
#define _stricmp strcasecmp
#endif

// --- widescreen (settings: widescreen) -------------------------------------------------------------------------------
//
// The game's camera (constructor 0x1513E0) keeps a frustum at the near plane: +0x34 vertical field of view, +0x38
// aspect (width / height), +0x3C left, +0x40 bottom, +0x44 right, +0x48 top, +0x4C near, +0x50 far. Two setters fill
// it, then 0x1512E0 makes the projection and the culling planes from it:
//   0x1512B0  from the field of view: top = near * tan(fov / 2), right = top * aspect (SetPerspective 0x151360 and the
//             constructor call it; their callers pass the device's width / height, 640 / 480)
//   0x151390  from a rectangle (left, bottom, right, top), aspect = its width / height
// The field of view is vertical, so a 4:3 camera widened at the sides by WideFactor sees more at the left and right
// and the same up and down (Hor+), and its culling widens with it. Cameras that are not 4:3 (render to texture,
// shadows) are left alone.

namespace {

bool IsFourByThree(float aspect) { return std::fabs(aspect - 4.0f / 3.0f) < 0.02f; }

std::atomic<uint32_t> g_view_camera{0};

// how often the game sets a camera up, logged every few seconds while testing (XBE_CAMERA_LOG)
void Count(const char* what) {
    static const bool on = std::getenv("XBE_CAMERA_LOG") != nullptr;
    if (!on) return;
    static uint32_t n = 0;
    auto ms = [] {
        return uint32_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()).count());
    };
    static uint32_t last = ms();
    n++;
    uint32_t now = ms();
    if (now - last >= 3000) {
        LOGR("camera: %u set ups in %u ms (last %s), gameplay %d", n, now - last, what, int(app::g_gameplay.load()));
        n = 0;
        last = now;
    }
}

// left and right of the camera at cam, spread by the renderer's factor about their middle (app::g_camera_wide)
void Widen(uint8_t* base, uint32_t cam) {
    float k = app::g_camera_wide_frame;  // deterministic runs (online play): as of a frame every PC has drawn
    if (k <= 0) k = app::g_camera_wide;  // gameplay, or the menus reaching the screen's edges; 1 for anything else
    if (k <= 1.001f) return;
    float& left = *reinterpret_cast<float*>(base + cam + 0x3C);
    float& right = *reinterpret_cast<float*>(base + cam + 0x44);
    float mid = (left + right) * 0.5f;
    left = mid + (left - mid) * k;
    right = mid + (right - mid) * k;
}

}  // namespace

X86_EXTERN_FUNC(__imp__sub_001512B0);
X86_FUNC(sub_001512B0) {
    uint32_t cam = ctx.ecx;
    Count("fov");
    __imp__sub_001512B0(ctx, base);
    if (IsFourByThree(X86_MEMF32(cam + 0x38))) {
        Widen(base, cam);
        g_view_camera = cam;  // the 3D view's camera (0x6F2AA0 in play), for mouse aiming
    }
}

// as the game's: the rectangle's extents and aspect, then the projection (0x1512E0); widened in between
X86_EXTERN_FUNC(sub_001512E0);
X86_FUNC(sub_00151390) {
    uint32_t cam = ctx.ecx;
    Count("rect");
    uint32_t rect = X86_MEM32(ctx.esp + 4);
    for (uint32_t i = 0; i < 4; i++) X86_MEM32(cam + 0x3C + i * 4) = X86_MEM32(rect + i * 4);
    float aspect = (X86_MEMF32(rect + 8) - X86_MEMF32(rect)) / (X86_MEMF32(rect + 12) - X86_MEMF32(rect + 4));
    X86_MEM32(cam + 0x4C) = X86_MEM32(ctx.esp + 8);
    X86_MEM32(cam + 0x50) = X86_MEM32(ctx.esp + 12);
    X86_MEM32(cam + 0x64) = 1;
    X86_MEMF32(cam + 0x38) = aspect;
    if (IsFourByThree(aspect)) Widen(base, cam);
    X86_PUSH32(0x1513D5u);
    sub_001512E0(ctx, base);
    ctx.esp += 16;  // ret 0xC
}

// --- movies -----------------------------------------------------------------------------------------------------------
//
// The game's one Bink player (0x719D0, its loop at 0x71C00 the only caller of BinkWait): the legal screens, the logos, the intros and the
// character select's video. They are 4:3: while one plays, widescreen shows the frame whole with bars at the sides.
//
// Each is framed from its file name (the first argument, "HV_Logo.BIK" for Media/Videos/HV_Logo.bik):
//   Vivendi, WW_Logo  4:3 as they are
//   HV_Logo           the middle 16:9 across the screen, from its first frame
//   AtrctVid          the clips before the menu: their picture inside the borders and fade, (10, 35) to (631, 447)
//   anything else     cut to the picture inside its black borders, as measured while it plays
namespace {

uint64_t PackBox(uint64_t x0, uint64_t y0, uint64_t x1, uint64_t y1) { return x0 | y0 << 16 | x1 << 32 | y1 << 48; }

void FrameMovie(const char* name) {
    using F = app::MovieFraming;
    F f = F::Measured;
    uint64_t box = 0;
    if (!_stricmp(name, "Vivendi") || !_stricmp(name, "WW_Logo")) {
        f = F::Whole;
    } else if (!_stricmp(name, "HV_Logo")) {
        f = F::Fill;
    } else if (!_stricmp(name, "AtrctVid")) {
        f = F::Box;
        box = PackBox(10, 35, 631, 447);  // inside its dark frame and the fade at its edge, a pixel to spare
    }
    app::g_movie_box = box;
    app::g_movie_framing = int(f);
}

}  // namespace

X86_EXTERN_FUNC(__imp__sub_000719D0);
X86_FUNC(sub_000719D0) {
    static int n = 0;
    char name[64] = {};
    uint32_t p = X86_MEM32(ctx.esp + 4);
    for (size_t i = 0; p && i + 1 < sizeof(name); i++) {
        name[i] = char(X86_MEM8(p + i));
        if (!name[i]) break;
    }
    if (n++ < 40) LOGR("movie: start %s", name);
    if (char* dot = std::strrchr(name, '.')) *dot = 0;  // "HV_Logo.BIK"
    FrameMovie(name);
    app::g_movie++;
    __imp__sub_000719D0(ctx, base);
    app::g_movie--;
    if (n < 40) LOGR("movie: end");
}

// --- the renderer's swap (0x1AF6F0) ----------------------------------------------------------------------------------
//
// present(now): now = 0 marks the drawn frame "swap pending" (+0x2E35C), and the next frame's start (0x1AF7E0) swaps
// it; now = 1 swaps at once. After picking a character the fade out swaps each frame at once, then marks it pending
// again with nothing new drawn, so the next frame's start swapped again and every other frame shown was the old one
// (the fade flickered and shook; xemu shows it smooth). A pending mark straight after a swap at once, with no frame
// started between them, is dropped.
namespace {
bool g_swapped_at_once = false;  // the last present swapped at once and no frame has started since
}  // namespace

X86_EXTERN_FUNC(__imp__sub_001AF6F0);
X86_FUNC(sub_001AF6F0) {
    uint32_t self = ctx.ecx;
    uint32_t now = X86_MEM32(ctx.esp + 4);
    bool enabled = X86_MEM32(self + 0x1E80) != 0;
    bool after_swap = g_swapped_at_once;
    __imp__sub_001AF6F0(ctx, base);
    if (!enabled) return;
    if (now) {
        g_swapped_at_once = true;
    } else if (after_swap) {
        static int n = 0;
        if (n++ < 3) LOGR("swap: a frame marked pending right after it was swapped; the second swap is dropped");
        X86_MEM32(self + 0x2E35C) = 0;
    }
}

X86_EXTERN_FUNC(__imp__sub_001AF7E0);
X86_FUNC(sub_001AF7E0) {
    g_swapped_at_once = false;
    __imp__sub_001AF7E0(ctx, base);
}

// --- downloadable content (the costumes from Xbox Live) ---------------------------------------------------------------
//
// A content package (E:\TDATA\5655002d\$c\<offering id>: content.jam, ContentMeta.xbx, contentimage.xbx) is checked
// as it loads: XAPI's XLoadContentSignatures (0xE401E) reads ContentMeta.xbx through 0xE3D14, which, when its third
// argument asks it to, computes the header's keyed signature (0xE3C2F: an HMAC from the console's own signature keys)
// and compares it with the one Xbox Live wrote. This kernel does not have the console's keys (they are not ours to
// ship), so genuine packages failed it and the game said "The costume appears to be damaged. Do you want to download
// it again?". The keyed check is skipped; the rest still runs: the header's size and magic, and the SHA-1 of the
// signature list against the digest in the header, which needs no key.
X86_EXTERN_FUNC(__imp__sub_000E3D14);
X86_FUNC(sub_000E3D14) {
    // stdcall (file, title id, verify, header): the verify flag is the third argument
    if (X86_MEM32(ctx.esp + 12)) {
        static int n = 0;
        if (n++ < 4) LOGR("content: ContentMeta.xbx accepted without the console key signature");
        X86_MEM32(ctx.esp + 12) = 0;
    }
    __imp__sub_000E3D14(ctx, base);
}

// --- DirectSound timing list (a crash after pausing) ----------------------------------------------------------------
//
// 0x2700A9 (DSOUND section, thiscall list, ret 8) adds a 64-bit time to field +0x28 of each object in a list (count
// at +8, array at +0); the library's clock calls it (0x26E8E3 by way of 0x27025B) when the game sets the sound time,
// as it does around a pause (the save menu). The host's DirectSound makes its own sound objects, so the library's list
// can hold empty slots the console's code never had: it wrote through a null pointer and the game crashed
// (C0000005 writing guest 0x28). The same loop, skipping empty slots; the host's own sounds keep their own time.
X86_FUNC(sub_002700A9) {
    uint32_t list = ctx.ecx;
    uint32_t lo = X86_MEM32(ctx.esp + 4), hi = X86_MEM32(ctx.esp + 8);
    uint32_t count = X86_MEM32(list + 8), items = X86_MEM32(list);
    for (uint32_t i = 0; i < count; i++) {
        uint32_t obj = items ? X86_MEM32(items + i * 4) : 0;
        if (!obj) continue;
        uint64_t t = (uint64_t(X86_MEM32(obj + 0x2C)) << 32 | X86_MEM32(obj + 0x28)) + (uint64_t(hi) << 32 | lo);
        X86_MEM32(obj + 0x28) = uint32_t(t);
        X86_MEM32(obj + 0x2C) = uint32_t(t >> 32);
    }
    ctx.esp += 12;  // ret 8
}

// --- the player, for mouse aiming -----------------------------------------------------------------------------------
//
// The player's per-frame update (0xAE7C0, this in ecx; class vtable 0x2BB4EC) runs while it is in play. Mouse aiming
// (src/common/mouse_aim.cpp) reads the newest one's world position (+0x38) to aim from it.
namespace {
std::atomic<uint32_t> g_player{0};
std::atomic<int64_t> g_player_seen{0};  // steady clock, ms
int64_t NowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}
}  // namespace

namespace hunter {
// the camera the 3D view was last set up with: +0x3C left, +0x40 bottom, +0x44 right, +0x48 top at +0x4C near, and at
// +0x80 its view matrix (row vectors, world to camera: x right, y down the screen, z ahead)
uint32_t ViewCamera() { return g_view_camera.load(); }

uint32_t PlayerObject() {
    return NowMs() - g_player_seen.load() < 250 ? g_player.load() : 0;
}
}  // namespace hunter

X86_EXTERN_FUNC(__imp__sub_000AE7C0);
X86_FUNC(sub_000AE7C0) {
    uint32_t obj = ctx.ecx;
    if (obj >= 0x10000 && obj < 0x4000000 && X86_MEM32(obj) == 0x2BB4ECu) {
        g_player = obj;
        g_player_seen = NowMs();
    }
    __imp__sub_000AE7C0(ctx, base);
}

// --- round right-stick deadzone -----------------------------------------------------------------------------------
//
// The pad device's update (0x219430, reached through the thunk at 0x219620 that adjusts this) hands each raw stick axis (int16 at this-0x94, axes 0..3 = left x/y,
// right x/y) to its own axis object, which applies a 30% deadzone and full output from 95% one axis at a time:
// out = (|v|/32767 - 0.3) / 0.65. A square deadzone like that pulls every angle within about 20 degrees of an axis onto
// it, so aiming round with the right stick stuck to eight directions even standing still. For the right stick the raw
// pair is now reshaped first so that, after the per-axis mapping, the result points exactly where the stick does, with
// a round 20% deadzone and full output from 95%. The raw values are put back afterwards for anything else reading them.
X86_EXTERN_FUNC(__imp__sub_00219620);
X86_FUNC(sub_00219620) {
    uint32_t raw = ctx.ecx - X86_MEM32(ctx.ecx - 4) - 0x94 + 2 * 2;  // right stick x, y
    int16_t orig[2];
    std::memcpy(orig, base + raw, 4);
    float x = orig[0] / 32767.0f, y = orig[1] / 32767.0f, m = std::sqrt(x * x + y * y);
    int16_t shaped[2] = {0, 0};
    constexpr float kDead = 0.20f, kFull = 0.95f, kAxisDead = 0.30f, kAxisSpan = 0.65f;
    if (m > kDead) {
        float s = std::min((m - kDead) / (kFull - kDead), 1.0f) / m;
        float o[2] = {x * s, y * s};  // the output wanted from each axis, -1..1
        for (int i = 0; i < 2; i++) {
            float a = std::fabs(o[i]);
            if (a < 1e-3f) continue;
            float v = std::min(kAxisDead + kAxisSpan * a + 0.001f, 1.0f) * 32767.0f;
            shaped[i] = int16_t(o[i] < 0 ? -v : v);
        }
    }
    std::memcpy(base + raw, shaped, 4);
    __imp__sub_00219620(ctx, base);
    std::memcpy(base + raw, orig, 4);
}

// --- smooth aim while running -----------------------------------------------------------------------------------------
//
// The player (class vtable 0x2BB4EC; enemies use 0x2BB04C) keeps the right stick's aim as a world direction at +0xB98
// (it falls back to the run direction when the stick is let go) and its body facing at +0xF08. Standing, the body
// follows the aim at any angle. Running, the per-frame update (0xAE7C0) sets the facing to the run direction, then
// turns it by a stance angle picked from +0x131C (0 run, +-90 degrees strafe, 180 backpedal; the call to 0x14E7B0 that
// returns to 0xAF204) and builds the model's orientation from the result. With eight run directions the aim only
// ever landed on the eight compass points. Right after that turn the facing now becomes the aim when the two are
// within 50 degrees of each other: that covers the snap (at most 45 degrees) and leaves the game's own larger turns
// alone. The legs keep the stance's run, strafe or backpedal animation.
X86_EXTERN_FUNC(__imp__sub_0014E7B0);
X86_FUNC(sub_0014E7B0) {
    uint32_t v = ctx.ecx;
    bool stance = X86_MEM32(ctx.esp) == 0xAF204u;
    __imp__sub_0014E7B0(ctx, base);
    if (!stance || v < 0x10000 + 0xF08 || v >= 0x4000000) return;
    uint32_t obj = v - 0xF08;
    if (X86_MEM32(obj) != 0x2BB4ECu) return;
    float ax, ay, bx, by;
    std::memcpy(&ax, base + obj + 0xB98, 4);
    std::memcpy(&ay, base + obj + 0xB9C, 4);
    std::memcpy(&bx, base + v, 4);
    std::memcpy(&by, base + v + 4, 4);
    float al = std::sqrt(ax * ax + ay * ay), bl = std::sqrt(bx * bx + by * by);
    if (!(al > 0.5f && al < 1.5f && bl > 1e-4f)) return;
    float diff = detm::atan2((bx * ay - by * ax) / (al * bl), (ax * bx + ay * by) / (al * bl));
    if (std::fabs(diff) > 50.0f * 3.14159265f / 180.0f) return;
    float nx = ax / al * bl, ny = ay / al * bl;
    std::memcpy(base + v, &nx, 4);
    std::memcpy(base + v + 4, &ny, 4);
}

// --- ranged shots along the aim ----------------------------------------------------------------------------------------
//
// A spawned shot (weapon types 4, 5 and 9: the Judge's crossbow bolts among them; 0x88280, the loop at 0x883C7) is
// turned to the owner's shot direction (+0xBB0, the aim at any angle or the auto-aim target) only while the right
// stick is pushed or auto-aim has a target, which 0x23D10 (the owner's flag 0x1084 & 0x200) tells at 0x8846B.
// Otherwise it took the pose of the weapon model's "muzzleR" node, which the animations hold to eight directions, so
// shots fired running or with the mouse went out eight ways. For the player that check now says yes, so every shot
// goes where the hunter faces.
#ifdef HR_TESTING
namespace gpu {
extern std::atomic<uint32_t> g_clip_frame;  // sdk/runtime/gpu/d3d11.cpp
}
namespace hitlog {
void Shot(uint8_t* base, uint32_t p);
void Frame(uint8_t* base);
}
#endif

// --- crossbow bolts: start where they are launched, gone when they expire -------------------------------------------
//
// The Judge's crossbow fires from two pooled shots (vtable 0x2B7B58) in turn. A shot flies from its start (+0xCC,
// mirrored at +0x2A0 and +0x3FC) with its drawn place at +0x3F0, for as long as +0x150 counts up to 1 (a second).
// At 1 the shot is not put away: its place goes back to the start and it flies the same path again, drawn, until it
// is fired anew. Standing still that path starts in the hunter's hands, but running it starts where he fired a
// second ago, so a bolt came up from behind him, through him. 0x7BB00 also writes a new start to +0x2F0 only, so
// on its first frame a reused shot was drawn from the last start. A launch now copies the new start over, and a
// spent bolt's start and place go far under the floor until it is fired again.
namespace {
constexpr float kSpentZ = -1000.0f;
uint32_t g_bolts[8] = {};  // pooled shots seen launched with a trail (+0x3F0 back to +0x3FC)
bool IsBolt(uint8_t* base, uint32_t p) { return p >= 0x10000 && p < 0x4000000 && X86_MEM32(p) == 0x2B7B58u; }
void ShotStart(uint8_t* base, uint32_t p) {
    if (!IsBolt(base, p)) return;
    uint32_t at[3] = {X86_MEM32(p + 0x2F0), X86_MEM32(p + 0x2F4), X86_MEM32(p + 0x2F8)};
    if (!at[0] && !at[1] && !at[2]) return;
    bool trail = X86_MEM32(p + 0x3FC) == X86_MEM32(p + 0xCC) && X86_MEM32(p + 0x400) == X86_MEM32(p + 0xD0) &&
                 (X86_MEM32(p + 0x404) == X86_MEM32(p + 0xD4) || X86_MEMF32(p + 0x404) == kSpentZ);
    for (int i = 0; i < 3; i++) {
        X86_MEM32(p + 0xCC + 4 * i) = at[i];
        X86_MEM32(p + 0x2A0 + 4 * i) = at[i];
        if (trail) X86_MEM32(p + 0x3F0 + 4 * i) = X86_MEM32(p + 0x3FC + 4 * i) = at[i];
    }
    if (!trail) return;
    for (uint32_t& b : g_bolts) if (b == p) return;
    for (uint32_t& b : g_bolts) if (!b) { b = p; return; }
}
// each frame (0x23D10, for the player): a bolt near the end of its second has its start put under the floor, so the
// replay starts there; once spent its place goes there too
void SpentBolts(uint8_t* base) {
    for (uint32_t& p : g_bolts) {
        if (!p) continue;
        if (!IsBolt(base, p)) { p = 0; continue; }
        float life = X86_MEMF32(p + 0x150);
        if (life < 0.9f) continue;
        X86_MEMF32(p + 0xD4) = X86_MEMF32(p + 0x2A8) = X86_MEMF32(p + 0x404) = kSpentZ;
        if (life >= 1.0f) X86_MEMF32(p + 0x3F8) = kSpentZ;
    }
}
}  // namespace

X86_EXTERN_FUNC(__imp__sub_0007BB00);
X86_FUNC(sub_0007BB00) {
    uint32_t p = ctx.ecx;
    __imp__sub_0007BB00(ctx, base);
    ShotStart(base, p);
#ifdef HR_TESTING
    hitlog::Shot(base, p);
#endif
}

X86_EXTERN_FUNC(__imp__sub_00023D10);
X86_FUNC(sub_00023D10) {
    uint32_t ret = X86_MEM32(ctx.esp), self = ctx.ecx;
    __imp__sub_00023D10(ctx, base);
    if (ret == 0x88470u && self >= 0x10000 && self < 0x4000000 && X86_MEM32(self) == 0x2BB4ECu) {
#ifdef HR_TESTING
        uint32_t tg = X86_MEM32(self + 0x108C);
        LOGR("hit aim f%u hunter %08X was %u shot dir %.3f %.3f %.3f aim %.3f %.3f %.3f at %.2f %.2f %.2f target %08X%s",
             gpu::g_clip_frame.load(), self, ctx.eax, X86_MEMF32(self + 0xBB0), X86_MEMF32(self + 0xBB4),
             X86_MEMF32(self + 0xBB8), X86_MEMF32(self + 0xB98), X86_MEMF32(self + 0xB9C), X86_MEMF32(self + 0xBA0),
             X86_MEMF32(self + 0xFF8), X86_MEMF32(self + 0xFFC), X86_MEMF32(self + 0x1000), tg,
             tg >= 0x10000 && tg < 0x4000000 ? "" : " none");
#endif
        ctx.eax = 1;
    }
    SpentBolts(base);
#ifdef HR_TESTING
    hitlog::Frame(base);
#endif
}

// --- aim assist (settings: aim_assist, a share of the game's own) ------------------------------------------------------
//
// Each frame a hunter's aim (0xAF17C, 0xAC91D) points +0xBB0 along the aim and calls 0xA8D50, which picks an enemy
// inside a cone around it into +0x108C; the shot direction then turns onto that enemy (0xA8F40), so the bullets go there
// rather than where the stick or mouse points. The cone is built by 0x19B30 (this, position, direction, range, its two
// half widths as slopes, 0): the weapon's +0x708/+0x70C times the difficulty's +0x14, 0.5 each way (about 27 degrees)
// for the Avenger weapons. With aim_assist below 1 the two slopes are scaled by it while 0xA8D50 builds the cone; at 0
// the pick is also cleared, and 0xA8F40 takes the aim itself, as it does when no enemy is in the cone.
namespace hunter {
extern float g_aim_assist;  // src/common/game_info.cpp
}
namespace {
bool g_aa_cone = false;  // in 0xA8D50 for a hunter, aim assist narrowed
}

X86_EXTERN_FUNC(__imp__sub_00019B30);
X86_FUNC(sub_00019B30) {
    if (g_aa_cone) {
        g_aa_cone = false;  // the aim's own cone only, the first built in the call
        X86_MEMF32(ctx.esp + 0x10) *= hunter::g_aim_assist;
        X86_MEMF32(ctx.esp + 0x14) *= hunter::g_aim_assist;
    }
    __imp__sub_00019B30(ctx, base);
}

X86_EXTERN_FUNC(__imp__sub_000A8D50);
X86_FUNC(sub_000A8D50) {
    uint32_t self = ctx.ecx;
    bool hunter = self >= 0x10000 && self < 0x4000000 && X86_MEM32(self) == 0x2BB4ECu;
    g_aa_cone = hunter && hunter::g_aim_assist < 1;
    __imp__sub_000A8D50(ctx, base);
    g_aa_cone = false;
    if (hunter && hunter::g_aim_assist <= 0) X86_MEM32(self + 0x108C) = 0;
}

// A pick is kept between picks (0xAF173 calls 0xA8D50 only now and then), so a narrowed cone alone still leaves the
// shots on an enemy well away from the aim. Before 0xA8F40 turns the shot onto the pick, a pick further than the
// narrowed cone's half width from the aim, across the ground, is dropped: the aim is +0xB98 reversed (x, y across the
// ground, which +0xBB0 takes times -1 each frame before 0xA8D50), the places the cached ones 0x278A0 gives (+0xFF8, while +0xFF4).
X86_EXTERN_FUNC(__imp__sub_000A8F40);
X86_FUNC(sub_000A8F40) {
    uint32_t self = ctx.ecx;
    float assist = hunter::g_aim_assist;
    if (assist < 1 && self >= 0x10000 && self < 0x4000000 && X86_MEM32(self) == 0x2BB4ECu) {
        uint32_t target = X86_MEM32(self + 0x108C);
        if (target >= 0x10000 && target < 0x4000000 && X86_MEM32(self + 0xFF4) && X86_MEM32(target + 0xFF4)) {
            float ax = -X86_MEMF32(self + 0xB98), ay = -X86_MEMF32(self + 0xB9C);  // +0xBB0 takes it times -1 (0xAF13D)
            float tx = X86_MEMF32(target + 0xFF8) - X86_MEMF32(self + 0xFF8);
            float ty = X86_MEMF32(target + 0xFFC) - X86_MEMF32(self + 0xFFC);
            float al = std::sqrt(ax * ax + ay * ay), tl = std::sqrt(tx * tx + ty * ty);
            float limit = detm::atan(0.5f * assist);  // the game's half width, a slope of 0.5 (about 27 degrees)
            if (al > 1e-4f && tl > 1e-4f && (ax * tx + ay * ty) / (al * tl) < detm::cos(limit))
                X86_MEM32(self + 0x108C) = 0;
        }
    }
    __imp__sub_000A8F40(ctx, base);
#ifdef HR_TESTING
    {
        static uint32_t last_f = 0;
        uint32_t tg = self >= 0x10000 && self < 0x4000000 ? X86_MEM32(self + 0x108C) : 0;
        uint32_t f = gpu::g_clip_frame.load();
        if (tg >= 0x10000 && tg < 0x4000000 && f / 30 != last_f / 30) {
            last_f = f;
            uint32_t nd = X86_MEM32(tg + 0x24);
            bool ok = nd >= 0x10000 && nd < 0x4000000;
            LOGR("hit target f%u hunter %08X target %08X at %.2f %.2f %.2f node %08X flags %08X size %.3f gun %.2f %.2f %.2f "
                 "dir %.3f %.3f %.3f",
                 f, self, tg, X86_MEMF32(tg + 0xFF8), X86_MEMF32(tg + 0xFFC), X86_MEMF32(tg + 0x1000), nd,
                 ok ? X86_MEM32(nd + 4) : 0, ok ? X86_MEMF32(nd + 0x24) : 0.f, X86_MEMF32(self + 0xBBC),
                 X86_MEMF32(self + 0xBC0), X86_MEMF32(self + 0xBC4), X86_MEMF32(self + 0xBB0), X86_MEMF32(self + 0xBB4),
                 X86_MEMF32(self + 0xBB8));
        }
    }
#endif
}

#ifdef HR_TESTING  // scripts\build.ps1 -Testing only: never in a build players get
// --- one hit kills (settings: one_hit_kills, for testing) -------------------------------------------------------------
//
// A character's health is set as it appears (0x6AE60, the character its second argument): its base health times the
// difficulty table's MonsterHealthMult at 0x6AECF, the first float of the current difficulty's entry (table [0x312440],
// 36 bytes a difficulty, the floats from +4; the current difficulty from 0x4BA30, which every reader of the table asks
// first). With the switch on, for a character hostile to the hunters only, that multiplier reads as a thousandth during
// the call and is put back after it, so any hit kills monsters while allies (Lucien, the Genefex guards) keep theirs.
// Hostile: the hunters' category, 0, is in the character's enemy list (its definition [+0x1A8]: the list at +0x844,
// items then count, the one 0x241F0 and auto-aim's 0x434D0 use; its own category at +0x3DC is 0 hunters, 1 monsters,
// 2 allies).
namespace hunter {
extern bool g_one_hit_kills;  // src/common/game_info.cpp
}
namespace {
bool g_ohk_spawn = false;     // in 0x6AE60 for a hostile character
uint32_t g_ohk_addr = 0;      // the multiplier changed for it, put back after
float g_ohk_saved = 0;

bool HostileToHunters(uint8_t* base, uint32_t actor) {
    if (actor < 0x10000 || actor >= 0x4000000) return false;
    uint32_t def = X86_MEM32(actor + 0x1A8);
    if (def < 0x10000 || def >= 0x4000000) return false;
    uint32_t items = X86_MEM32(def + 0x844), count = X86_MEM32(def + 0x848);
    if (items < 0x10000 || items >= 0x4000000 || count > 64) return false;
    for (uint32_t k = 0; k < count; k++)
        if (X86_MEM32(items + 4 * k) == 0) return true;
    return false;
}
}  // namespace

X86_EXTERN_FUNC(__imp__sub_0004BA30);
X86_FUNC(sub_0004BA30) {
    __imp__sub_0004BA30(ctx, base);
    if (!g_ohk_spawn || g_ohk_addr) return;
    uint32_t table = X86_MEM32(0x312440u), level = ctx.eax;
    if (table < 0x10000 || table >= 0x4000000 || level >= 8) return;
    g_ohk_addr = table + level * 36 + 4;
    g_ohk_saved = X86_MEMF32(g_ohk_addr);
    X86_MEMF32(g_ohk_addr) = 0.001f;
}

X86_EXTERN_FUNC(__imp__sub_0006AE60);
namespace hitlog {
uint32_t g_spawn = 0;  // the character 0x6AE60 is setting up
}
X86_FUNC(sub_0006AE60) {
    hitlog::g_spawn = X86_MEM32(ctx.esp + 8);
    g_ohk_spawn = hunter::g_one_hit_kills && HostileToHunters(base, X86_MEM32(ctx.esp + 8));
    __imp__sub_0006AE60(ctx, base);
    if (g_ohk_addr) X86_MEMF32(g_ohk_addr) = g_ohk_saved;
    g_ohk_spawn = false;
    g_ohk_addr = 0;
    hitlog::g_spawn = 0;
}

// --- hit log (testing): every hostile character's health drops, and how close each shot's path comes to them ---------
//
// A character's health sits in a component (its maximum at +0x10, its current health at +0x18) that 0x6AE60 fills
// through 0x17ED0 (returning to 0x6AEEF) as the character appears. Shots are those 0x7BB00 launches: their path each
// frame runs from its last place to the new one: +0x520 for bullets, +0x3F0 for the crossbow bolts. Logged: "hp" when a character's health falls, "near" when a shot's path passes
// within 1.5 units of a living hostile character (sideways and height apart), with the frame number of the
// debug clip (logs\clipN, Delete).
namespace gpu {
extern std::atomic<uint32_t> g_clip_frame;  // sdk/runtime/gpu/d3d11.cpp
}
namespace hitlog {
namespace {
struct Foe { uint32_t actor = 0, vt = 0, comp = 0; float hp = 0; };
Foe g_foes[96];
struct Track { uint32_t p = 0, vt = 0, f0 = 0, owner = 0; bool bolt = false; float last[3] = {}; };
Track g_shots[16];
uint32_t g_shot_n = 0, g_frame = ~0u;
bool Ptr(uint32_t a) { return a >= 0x10000 && a < 0x4000000; }
// the closest points of segment a-b to the vertical line through c: sideways distance, the segment's height there
void Near(const float* a, const float* b, const float* c, float& side, float& z, float& t) {
    float dx = b[0] - a[0], dy = b[1] - a[1];
    float l = dx * dx + dy * dy;
    t = l > 1e-8f ? std::clamp(((c[0] - a[0]) * dx + (c[1] - a[1]) * dy) / l, 0.0f, 1.0f) : 0.0f;
    float px = a[0] + dx * t - c[0], py = a[1] + dy * t - c[1];
    side = std::sqrt(px * px + py * py);
    z = a[2] + (b[2] - a[2]) * t;
}
}  // namespace
void Shot(uint8_t* base, uint32_t p) {
    if (!Ptr(p)) return;
    Track& s = g_shots[g_shot_n++ % 16];
    s = {};
    s.p = p;
    s.vt = X86_MEM32(p);
    s.f0 = gpu::g_clip_frame.load();
    s.bolt = s.vt == 0x2B7B58u && X86_MEM32(p + 0x3F0) == X86_MEM32(p + 0x2F0);
    uint32_t w = X86_MEM32(p + 0x5AC);
    s.owner = Ptr(w) ? X86_MEM32(w + 0x50) : 0;
    for (int i = 0; i < 3; i++) s.last[i] = X86_MEMF32(p + 0x2F0 + 4 * i);
    LOGR("hit shot %08X vt %08X f%u owner %08X from %.2f %.2f %.2f%s", p, s.vt, s.f0, s.owner, s.last[0], s.last[1],
         s.last[2], s.bolt ? " bolt" : "");
}
void Frame(uint8_t* base) {
    uint32_t f = gpu::g_clip_frame.load();
    if (f == g_frame) return;
    g_frame = f;
    for (Foe& e : g_foes) {
        if (!e.actor) continue;
        if (!Ptr(e.actor) || X86_MEM32(e.actor) != e.vt || !Ptr(e.comp)) { e.actor = 0; continue; }
        float hp = X86_MEMF32(e.comp + 0x18);
        if (hp < e.hp)
            LOGR("hit hp f%u foe %08X %.1f>%.1f at %.2f %.2f %.2f", f, e.actor, e.hp, hp, X86_MEMF32(e.actor + 0xFF8),
                 X86_MEMF32(e.actor + 0xFFC), X86_MEMF32(e.actor + 0x1000));
        e.hp = hp;
    }
    for (Track& s : g_shots) {
        if (!s.p) continue;
        if (f - s.f0 > 120 || !Ptr(s.p) || X86_MEM32(s.p) != s.vt) { s.p = 0; continue; }
        float a[3], b[3];
        if (s.bolt) {
            for (int i = 0; i < 3; i++) { a[i] = s.last[i]; b[i] = X86_MEMF32(s.p + 0x3F0 + 4 * i); }
            if (b[2] < -100) { s.p = 0; continue; }  // spent (SpentBolts)
        } else {
            for (int i = 0; i < 3; i++) { a[i] = s.last[i]; b[i] = X86_MEMF32(s.p + 0x520 + 4 * i); }
            if (!b[0] && !b[1] && !b[2]) continue;
        }
        for (int i = 0; i < 3; i++) s.last[i] = b[i];
        for (Foe& e : g_foes) {
            if (!e.actor || e.hp <= 0 || !X86_MEM32(e.actor + 0xFF4)) continue;
            float c[3] = {X86_MEMF32(e.actor + 0xFF8), X86_MEMF32(e.actor + 0xFFC), X86_MEMF32(e.actor + 0x1000)};
            float side, z, t;
            Near(a, b, c, side, z, t);
            if (side < 1.5f)
                LOGR("hit near f%u shot %08X +%u foe %08X side %.2f shot z %.2f foe z %.2f hp %.1f seg %.2f %.2f>%.2f %.2f",
                     f, s.p, f - s.f0, e.actor, side, z, c[2], e.hp, a[0], a[1], b[0], b[1]);
        }
    }
}
}  // namespace hitlog

// the shot's frame as 0x88280 builds it (0x114D0 from 0x8851B): the muzzle's place and the owner's +0xBB0 direction
X86_EXTERN_FUNC(__imp__sub_000114D0);
X86_FUNC(sub_000114D0) {
    if (X86_MEM32(ctx.esp) == 0x88520u) {
        uint32_t a = ctx.esp + 8;
        float dl = std::sqrt(X86_MEMF32(a + 12) * X86_MEMF32(a + 12) + X86_MEMF32(a + 16) * X86_MEMF32(a + 16) +
                             X86_MEMF32(a + 20) * X86_MEMF32(a + 20));
        uint32_t w = X86_MEM32(ctx.esi + 0x5AC), o = w >= 0x10000 && w < 0x4000000 ? X86_MEM32(w + 0x50) : 0;
        bool ok = o >= 0x10000 && o < 0x4000000;
        uint32_t tg = ok ? X86_MEM32(o + 0x108C) : 0;
        uint32_t nd = tg >= 0x10000 && tg < 0x4000000 ? X86_MEM32(tg + 0x24) : 0;
        bool nok = nd >= 0x10000 && nd < 0x4000000;
        LOGR("hit muzzle f%u dir %.3f %.3f %.3f (down %.1f deg) owner %08X vt %08X ctl %08X at %.2f %.2f %.2f gun %.2f %.2f "
             "%.2f target %08X at %.2f %.2f %.2f node %08X size %.3f",
             gpu::g_clip_frame.load(), X86_MEMF32(a + 12), X86_MEMF32(a + 16), X86_MEMF32(a + 20),
             dl > 1e-6f ? -std::asin(X86_MEMF32(a + 20) / dl) * 57.29578f : 0.f, o, ok ? X86_MEM32(o) : 0,
             ok ? X86_MEM32(o + 0x1028) : 0, ok ? X86_MEMF32(o + 0xFF8) : 0.f, ok ? X86_MEMF32(o + 0xFFC) : 0.f,
             ok ? X86_MEMF32(o + 0x1000) : 0.f, ok ? X86_MEMF32(o + 0xBBC) : 0.f, ok ? X86_MEMF32(o + 0xBC0) : 0.f,
             ok ? X86_MEMF32(o + 0xBC4) : 0.f, tg, nd ? X86_MEMF32(tg + 0xFF8) : 0.f, nd ? X86_MEMF32(tg + 0xFFC) : 0.f,
             nd ? X86_MEMF32(tg + 0x1000) : 0.f, nd, nok ? X86_MEMF32(nd + 0x24) : 0.f);
    }
    __imp__sub_000114D0(ctx, base);
}

X86_EXTERN_FUNC(__imp__sub_00017ED0);
X86_FUNC(sub_00017ED0) {
    uint32_t ret = X86_MEM32(ctx.esp), comp = ctx.ecx;
    __imp__sub_00017ED0(ctx, base);
    if (ret != 0x6AEEFu || !hitlog::g_spawn || !HostileToHunters(base, hitlog::g_spawn)) return;
    for (auto& e : hitlog::g_foes)
        if (!e.actor || e.actor == hitlog::g_spawn) {
            e.actor = hitlog::g_spawn;
            e.vt = X86_MEM32(e.actor);
            e.comp = comp;
            e.hp = X86_MEMF32(comp + 0x18);
            LOGR("hit foe %08X vt %08X hp %.1f at %.2f %.2f %.2f", e.actor, e.vt, e.hp, X86_MEMF32(e.actor + 0xFF8),
                 X86_MEMF32(e.actor + 0xFFC), X86_MEMF32(e.actor + 0x1000));
            return;
        }
}
#endif  // HR_TESTING
