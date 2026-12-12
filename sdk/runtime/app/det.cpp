// Deterministic frames, see det.h
#include "app/det.h"

#include "app/netplay.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "core/log.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"

namespace det {
namespace {

enum class Mode { Off, On, Record, Replay };

struct State {
    Mode mode = Mode::Off;
    FILE* pads = nullptr;
    FILE* hash = nullptr;
    bool replay_ended = false;
};

State& S() {
    static State s = [] {
        State s;
        const char* v = std::getenv("HR_DET");
        if ((!v || !*v) && netplay::Active()) v = "1";  // online play is deterministic
        if (!v || !*v) return s;
        std::string m = v;
        if (m.rfind("record:", 0) == 0) {
            s.mode = Mode::Record;
            s.pads = std::fopen(m.c_str() + 7, "wb");
        } else if (m.rfind("replay:", 0) == 0) {
            s.mode = Mode::Replay;
            s.pads = std::fopen(m.c_str() + 7, "rb");
        } else {
            s.mode = Mode::On;
        }
        if ((s.mode == Mode::Record || s.mode == Mode::Replay) && !s.pads) LOGE("det: cannot open %s", m.c_str());
        if (const char* h = std::getenv("HR_DET_HASH"); h && *h) s.hash = std::fopen(h, "w");
        LOGR("det: deterministic frames on (%s)", v);
        return s;
    }();
    return s;
}

std::atomic<bool> g_started{false};
std::atomic<std::thread::id> g_game_thread{};
std::atomic<uint32_t> g_frame{0};

std::mutex g_pad_lock;
bool g_latched = false;
input::Pad g_pads[4];

// a controller record: connected, buttons, 8 analog buttons, 4 stick axes
constexpr size_t kPadBytes = 1 + 2 + 8 + 8;

void Pack(const input::Pad& p, uint8_t* b) {
    b[0] = p.connected;
    std::memcpy(b + 1, &p.buttons, 2);
    std::memcpy(b + 3, p.analog, 8);
    int16_t s[4] = {p.lx, p.ly, p.rx, p.ry};
    std::memcpy(b + 11, s, 8);
}

void Unpack(const uint8_t* b, input::Pad& p) {
    p.connected = b[0] != 0;
    std::memcpy(&p.buttons, b + 1, 2);
    std::memcpy(p.analog, b + 3, 8);
    int16_t s[4];
    std::memcpy(s, b + 11, 8);
    p.lx = s[0], p.ly = s[1], p.rx = s[2], p.ry = s[3];
}

// this frame's controllers, under g_pad_lock
void Latch() {
    State& s = S();
    if (s.mode == Mode::Replay) {
        // the devices are still read (and what they hold dropped): test scripts and the pad hooks run on as before
        for (int p = 0; p < 4; p++) input::Poll(p);
        uint8_t b[4 * kPadBytes];
        if (!s.replay_ended && s.pads && std::fread(b, sizeof(b), 1, s.pads) == 1) {
            for (int p = 0; p < 4; p++) Unpack(b + p * kPadBytes, g_pads[p]);
        } else {
            if (!s.replay_ended) LOGR("det: replay ends at frame %u", g_frame.load());
            s.replay_ended = true;
            for (auto& p : g_pads) {
                bool c = p.connected;
                p = input::Pad{};
                p.connected = c;
            }
        }
    } else if (netplay::Active()) {
        netplay::Pads(g_frame.load() + 1, g_pads);
    } else {
        for (int p = 0; p < 4; p++) g_pads[p] = input::Poll(p);
        if (s.mode == Mode::Record && s.pads) {
            uint8_t b[4 * kPadBytes];
            for (int p = 0; p < 4; p++) Pack(g_pads[p], b + p * kPadBytes);
            std::fwrite(b, sizeof(b), 1, s.pads);
            std::fflush(s.pads);
        }
    }
    g_latched = true;
}

// 64-bit words, multiply and rotate
uint64_t HashBytes(const uint8_t* p, size_t n, uint64_t h = 0x9E3779B97F4A7C15ull) {
    size_t words = n / 8;
    for (size_t i = 0; i < words; i++) {
        uint64_t w;
        std::memcpy(&w, p + i * 8, 8);
        h ^= w * 0x87C37B91114253D5ull;
        h = (h << 31 | h >> 33) * 0x4CF5AD432745937Full;
    }
    for (size_t i = words * 8; i < n; i++) h = (h ^ p[i]) * 0x100000001B3ull;
    return h ^ h >> 29;
}

struct Range {
    uint32_t va, size;
};

// the image's writable sections, from the xbe header the loader left at 0x10000
const std::vector<Range>& Writable() {
    static std::vector<Range> r = [] {
        std::vector<Range> out;
        constexpr uint32_t kHeader = 0x10000;
        if (kernel::R32(kHeader) != 0x48454258) return out;  // "XBEH"
        uint32_t count = kernel::R32(kHeader + 0x11C), headers = kernel::R32(kHeader + 0x120);
        for (uint32_t i = 0; i < count; i++) {
            uint32_t h = headers + i * 0x38;
            uint32_t flags = kernel::R32(h), va = kernel::R32(h + 4), size = kernel::R32(h + 8);
            if (flags & 1) out.push_back({va, size});
        }
        for (auto& x : out) LOGR("det: hashing %08X, %X bytes", x.va, x.size);
        return out;
    }();
    return r;
}

void Hash(uint32_t frame) {
    State& s = S();
    if (!s.hash && !netplay::Active()) return;
    uint64_t h = 0x9E3779B97F4A7C15ull;
    for (auto& r : Writable()) h = HashBytes(static_cast<const uint8_t*>(kernel::HostPtr(r.va)), r.size, h);
    netplay::NoteHash(frame + 1, h);  // the frame it closes, as netplay counts them (from 1)
    if (!s.hash) return;
    std::fprintf(s.hash, "F %u %016llX %llu\n", frame, (unsigned long long)h,
                 (unsigned long long)(kernel::sched::Now() / 1000));
    if (frame % 60 == 0) {
        // where a difference is: each 4 KB of the image's data, each 64 KB of the heap
        for (auto& r : Writable())
            for (uint32_t a = r.va & ~0xFFFu; a < r.va + r.size; a += 0x1000) {
                uint32_t lo = std::max(a, r.va), hi = std::min(a + 0x1000, r.va + r.size);
                std::fprintf(s.hash, "D %u %08X %016llX\n", frame, a,
                             (unsigned long long)HashBytes(static_cast<const uint8_t*>(kernel::HostPtr(lo)), hi - lo));
            }
        for (uint32_t a = 0x00400000; a < 0x10000000; a += 0x10000) {
            bool any = false;
            uint64_t bh = 0x9E3779B97F4A7C15ull;
            for (uint32_t p = a; p < a + 0x10000; p += 0x1000)
                if (mem::IsCommitted(p)) {
                    any = true;
                    bh = HashBytes(static_cast<const uint8_t*>(kernel::HostPtr(p)), 0x1000, bh);
                }
            if (any) std::fprintf(s.hash, "H %u %08X %016llX\n", frame, a, (unsigned long long)bh);
        }
    }
    std::fflush(s.hash);
    // HR_DET_DUMP=<folder>: the writable sections themselves every 600 frames, for tools/det_compare.py --dump.
    // HR_DET_DUMP_DATA=<n>: only the image's writable sections (1.5 MB), every n frames, to catch a short difference
    static const char* dump = std::getenv("HR_DET_DUMP");
    static const uint32_t data_every = [] {
        const char* v = std::getenv("HR_DET_DUMP_DATA");
        return v && *v ? uint32_t(std::strtoul(v, nullptr, 10)) : 0u;
    }();
    if (dump && *dump && data_every && frame % data_every == 0) {
        char path[512];
        std::snprintf(path, sizeof(path), "%s/data_%06u.bin", dump, frame);
        if (FILE* f = std::fopen(path, "wb")) {
            for (auto& r : Writable()) {
                std::fwrite(&r.va, 4, 1, f);
                std::fwrite(&r.size, 4, 1, f);
                std::fwrite(kernel::HostPtr(r.va), r.size, 1, f);
            }
            std::fclose(f);
        }
    } else if (dump && *dump && frame % 600 == 0) {
        char path[512];
        std::snprintf(path, sizeof(path), "%s/data_%06u.bin", dump, frame);
        if (FILE* f = std::fopen(path, "wb")) {
            for (auto& r : Writable()) {
                std::fwrite(&r.va, 4, 1, f);
                std::fwrite(&r.size, 4, 1, f);
                std::fwrite(kernel::HostPtr(r.va), r.size, 1, f);
            }
            // and the heap's committed pages
            for (uint32_t a = 0x00400000; a < 0x10000000; a += 0x1000)
                if (mem::IsCommitted(a)) {
                    uint32_t size = 0x1000;
                    std::fwrite(&a, 4, 1, f);
                    std::fwrite(&size, 4, 1, f);
                    std::fwrite(kernel::HostPtr(a), size, 1, f);
                }
            std::fclose(f);
        }
    }
}

}  // namespace

bool Enabled() { return S().mode != Mode::Off; }

bool GameThread() { return g_started.load(std::memory_order_relaxed) && g_game_thread.load() == std::this_thread::get_id(); }

uint32_t Frame() { return g_frame.load(); }

uint64_t Ns() { return kernel::sched::ReadClock(); }

void EndFrame() {
    if (!Enabled()) return;
    if (!g_started) {
        g_game_thread = std::this_thread::get_id();
        g_started = true;
        LOGR("det: the title's thread presents its first frame");
    }
    uint32_t done = g_frame.load();
    Hash(done);
    {
        std::lock_guard<std::mutex> lock(g_pad_lock);
        if (!g_latched) Latch();  // frame 0's, if nobody asked for them
        g_frame = done + 1;
        Latch();
    }
}

bool PadFor(int port, input::Pad& out) {
    if (!Enabled() || port < 0 || port > 3) return false;
    std::lock_guard<std::mutex> lock(g_pad_lock);
    if (!g_latched) Latch();
    out = g_pads[port];
    return true;
}

}  // namespace det
