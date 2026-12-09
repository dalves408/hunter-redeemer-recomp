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

namespace testpad {

namespace {

struct Step {
    uint32_t from, to;
    std::string what;
    bool done = false;  // capture: once
};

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
                for (size_t off = 0; off < (64u << 20); off += zero.size()) {
                    MEMORY_BASIC_INFORMATION mi{};
                    bool mapped = VirtualQuery(base + off, &mi, sizeof(mi)) && mi.State == MEM_COMMIT &&
                                  !(mi.Protect & (PAGE_NOACCESS | PAGE_GUARD));
                    out.write(mapped ? base + off : zero.data(), std::streamsize(zero.size()));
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
