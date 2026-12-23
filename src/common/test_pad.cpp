// Developer testing: XBE_PAD_SCRIPT plays controller 1 from a script, so a test can reach gameplay without anyone at
// the keyboard. Unset (players), it does nothing.
//
//   XBE_PAD_SCRIPT="20000:start 24000:a 30000-32000:ls_up 40000:capture"
//
// Each token is <ms>[-<ms>]:<what>, milliseconds after the game first polls a pad; a single time holds for 150 ms.
// <what>: a b x y black white lt rt start back up down left right (the D-pad), ls_up ls_down ls_left ls_right,
// rs_up rs_down rs_left rs_right, rs_spin / ls_spin (the stick turned in a full circle once every 2 s,
// counterclockwise from right), rs_deg<N> / ls_deg<N> (held at N degrees, counterclockwise from right), capture
// (as F3 with XBE_CAPTURE_DIR set), or dump (the console's 64 MB of memory into mem_<ms>.bin there).
#include <chrono>
#include <cmath>
#include <fstream>
#include <map>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "core/diag.h"
#include "core/input.h"
#include "kernel/kernel.h"
#include "core/log.h"
#include "gpu/backend.h"

namespace mouseaim {
void SetTestCursor(float fx, float fy);  // src/common/mouse_aim.cpp
}  // namespace mouseaim

namespace testpad {

namespace {

struct Step {
    uint32_t from, to;
    std::string what;
    bool done = false;  // capture: once
};

// watch<hex>: while the step runs, a guard page catches writes to the 16 bytes at that guest address and the host code
// addresses that made them are logged when it ends (llvm-symbolizer turns them into the recompiled sub_ functions)
namespace watch {
#ifndef _WIN32
void Start(uint32_t) { LOGR("pad script: watch works on Windows only"); }
void Stop() {}
#else
uint8_t* g_page = nullptr;
uintptr_t g_lo = 0, g_hi = 0;
volatile bool g_on = false;
volatile long g_guards = 0, g_steps = 0;
thread_local bool t_rearm = false;
thread_local uint64_t t_rip = 0;  // a write to the watched bytes is in flight from here
struct Seq { uint64_t rip; float x, y; };
Seq g_seq[256];
long g_seq_n = 0;
std::map<uint64_t, uint32_t> g_hits;  // host rip -> count
SRWLOCK g_lock = SRWLOCK_INIT;
void Arm() {
    DWORD old;
    if (!VirtualProtect(g_page, 4096, PAGE_READWRITE | PAGE_GUARD, &old)) {
        static int n = 0;
        if (n++ < 3) LOGR("pad script: watch VirtualProtect failed %lu", GetLastError());
    }
}
LONG CALLBACK Handler(EXCEPTION_POINTERS* e) {
    DWORD code = e->ExceptionRecord->ExceptionCode;
    if (code == STATUS_GUARD_PAGE_VIOLATION && g_on) {
        uintptr_t a = e->ExceptionRecord->ExceptionInformation[1];
        if ((a & ~uintptr_t(4095)) != uintptr_t(g_page)) return EXCEPTION_CONTINUE_SEARCH;
        InterlockedIncrement(&g_guards);
        if (e->ExceptionRecord->ExceptionInformation[0] == 1 && a + 8 > g_lo && a < g_hi) {
            AcquireSRWLockExclusive(&g_lock);
            g_hits[e->ContextRecord->Rip]++;
            ReleaseSRWLockExclusive(&g_lock);
            t_rip = e->ContextRecord->Rip;
        }
        t_rearm = true;
        e->ContextRecord->EFlags |= 0x100;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (code == STATUS_SINGLE_STEP && t_rearm) {
        t_rearm = false;
        InterlockedIncrement(&g_steps);
        if (t_rip) {  // the write has landed: keep the order of writers and what each left behind
            float v[2];
            std::memcpy(v, reinterpret_cast<void*>(g_lo), 8);
            long i = InterlockedIncrement(&g_seq_n) - 1;
            g_seq[i & 255] = {t_rip, v[0], v[1]};
            t_rip = 0;
        }
        if (g_on) Arm();
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
void Start(uint32_t guest) {
    static void* veh = AddVectoredExceptionHandler(1, Handler);
    (void)veh;
    uint8_t* p = static_cast<uint8_t*>(kernel::HostPtr(guest));
    g_page = reinterpret_cast<uint8_t*>(uintptr_t(p) & ~uintptr_t(4095));
    g_lo = uintptr_t(p);
    g_hi = g_lo + 16;
    g_on = true;
    MEMORY_BASIC_INFORMATION mi{};
    VirtualQuery(g_page, &mi, sizeof(mi));
    LOGR("pad script: watching guest %08X (host %p, type %lx protect %lx)", guest, (void*)p, mi.Type, mi.Protect);
    Arm();
}
void Stop() {
    g_on = false;
    DWORD old;
    VirtualProtect(g_page, 4096, PAGE_READWRITE, &old);
    uintptr_t exe = uintptr_t(GetModuleHandleW(nullptr));
    LOGR("pad script: watch stopped: %ld guard hits, %ld rearms, %zu writers", g_guards, g_steps, g_hits.size());
    AcquireSRWLockExclusive(&g_lock);
    for (auto& [rip, n] : g_hits) LOGR("pad script: watch write from exe+0x%llX x%u", (unsigned long long)(rip - exe), n);
    g_hits.clear();
    ReleaseSRWLockExclusive(&g_lock);
    long n = g_seq_n, from = n > 120 ? n - 120 : 0;
    for (long i = from; i < n; i++) {
        const Seq& q = g_seq[i & 255];
        LOGR("pad script: watch seq exe+0x%llX -> %.1f %.3f %.3f", (unsigned long long)(q.rip - exe), std::atan2(q.y, q.x) * 57.29578f, q.x, q.y);
    }
    g_seq_n = 0;
}
#endif
}  // namespace watch

std::vector<Step> Parse(const char* text) {
    std::vector<Step> steps;
    std::istringstream in(text);
    std::string tok;
    while (in >> tok) {
        size_t colon = tok.find(':');
        if (colon == std::string::npos) continue;
        std::string t = tok.substr(0, colon);
        Step s;
        s.what = tok.substr(colon + 1);
        size_t dash = t.find('-');
        s.from = uint32_t(std::strtoul(t.c_str(), nullptr, 10));
        s.to = dash == std::string::npos ? s.from + 150 : uint32_t(std::strtoul(t.c_str() + dash + 1, nullptr, 10));
        steps.push_back(s);
    }
    return steps;
}

void Apply(input::Pad& p, const std::string& w) {
    static const struct {
        const char* name;
        int analog;     // index into analog[], or -1
        uint16_t bits;  // buttons
    } kButtons[] = {{"a", 0, 0},   {"b", 1, 0},    {"x", 2, 0},     {"y", 3, 0},    {"black", 4, 0},
                    {"white", 5, 0}, {"lt", 6, 0},  {"rt", 7, 0},    {"up", -1, 1},  {"down", -1, 2},
                    {"left", -1, 4}, {"right", -1, 8}, {"start", -1, 0x10}, {"back", -1, 0x20}};
    for (const auto& b : kButtons)
        if (w == b.name) {
            if (b.analog >= 0) p.analog[b.analog] = 255;
            p.buttons |= b.bits;
            return;
        }
    if (w == "ls_up") p.ly = 32767;
    else if (w == "ls_down") p.ly = -32767;
    else if (w == "ls_left") p.lx = -32767;
    else if (w == "ls_right") p.lx = 32767;
    else if (w == "rs_up") p.ry = 32767;
    else if (w == "rs_down") p.ry = -32767;
    else if (w == "rs_left") p.rx = -32767;
    else if (w == "rs_right") p.rx = 32767;
}

}  // namespace

// GameInfo::pad
void Pad(int port, input::Pad& p) {
    static const char* script = std::getenv("XBE_PAD_SCRIPT");
    if (!script || port != 0) return;
    static std::vector<Step> steps = Parse(script);
    static const auto start = std::chrono::steady_clock::now();
    uint32_t now = uint32_t(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
    p.connected = true;
    for (Step& s : steps) {
        if (s.what.compare(0, 5, "watch") == 0) {
            if (now >= s.from && now < s.to && !s.done) {
                s.done = true;
                watch::Start(uint32_t(std::strtoul(s.what.c_str() + 5, nullptr, 16)));
            } else if (now >= s.to && s.done && s.what.back() != '!') {
                s.what += '!';
                watch::Stop();
            }
            continue;
        }
        if (now < s.from || now >= s.to) continue;
        if (s.what == "capture") {
            if (!s.done) {
                s.done = true;
                LOGR("pad script: capture at %u ms", now);
                gpu::g_capture = true;
            }
            continue;
        }
        if (s.what == "dump") {
            if (!s.done && !diag::CaptureDir().empty()) {
                s.done = true;
                auto path = diag::CaptureDir() / ("mem_" + std::to_string(now) + ".bin");
                std::ofstream out(path, std::ios::binary);
                // mapped pages as they are, the rest as zeros
                static std::vector<char> zero(1 << 16);
                const char* base = static_cast<const char*>(kernel::HostPtr(0));
#ifndef _WIN32
                std::ifstream mem("/proc/self/mem", std::ios::binary);  // a read of what is not mapped fails
                std::vector<char> page(zero.size());
#endif
                for (size_t off = 0; off < (64u << 20); off += zero.size()) {
#ifndef _WIN32
                    mem.clear();
                    mem.seekg(std::streamoff(reinterpret_cast<uintptr_t>(base + off)));
                    bool read = bool(mem.read(page.data(), std::streamsize(page.size())));
                    out.write(read ? page.data() : zero.data(), std::streamsize(zero.size()));
#else
                    MEMORY_BASIC_INFORMATION mi{};
                    bool mapped = VirtualQuery(base + off, &mi, sizeof(mi)) && mi.State == MEM_COMMIT &&
                                  !(mi.Protect & (PAGE_NOACCESS | PAGE_GUARD));
                    out.write(mapped ? base + off : zero.data(), std::streamsize(zero.size()));
#endif
                }
                LOGR("pad script: memory at %u ms -> %s", now, path.string().c_str());
            }
            continue;
        }
        if (s.what.compare(0, 6, "rs_deg") == 0 || s.what.compare(0, 6, "ls_deg") == 0) {
            double a = std::atof(s.what.c_str() + 6) * 3.141592653589793 / 180.0;
            int16_t x = int16_t(std::lround(std::cos(a) * 32767)), y = int16_t(std::lround(std::sin(a) * 32767));
            if (s.what[0] == 'r') p.rx = x, p.ry = y;
            else p.lx = x, p.ly = y;
            continue;
        }
        if (s.what.compare(0, 5, "mouse") == 0) {  // mouse<x>_<y>: the cursor at that spot of the 4:3 frame, 0..1
            const char* q = s.what.c_str() + 5;
            char* end = nullptr;
            float x = std::strtof(q, &end);
            float y = end && *end == '_' ? std::strtof(end + 1, nullptr) : 0.5f;
            mouseaim::SetTestCursor(x, y);
            continue;
        }
        if (s.what == "rs_spin" || s.what == "ls_spin") {
            double a = double(now - s.from) / 2000.0 * 6.283185307179586;
            int16_t x = int16_t(std::lround(std::cos(a) * 32767)), y = int16_t(std::lround(std::sin(a) * 32767));
            if (s.what[0] == 'r') p.rx = x, p.ry = y;
            else p.lx = x, p.ly = y;
            continue;
        }
        Apply(p, s.what);
    }
}

}  // namespace testpad
