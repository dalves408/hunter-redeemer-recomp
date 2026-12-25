#include "prompts.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>

#include "app/app.h"
#include "gpu/texturedumper.h"
#include "ui_resources.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include "posix/include/windows.h"
#endif

namespace prompts {

namespace {

constexpr uint32_t kIconSize = 128;
constexpr int kDiagramS = 6, kDiagramFirst = 7;  // slots: the two orders the game's captions come in

struct Known {
    uint64_t key;
    int slot;
};
constexpr Known kKnown[] = {
    {0xD5708359FA48B547, kA},  {0x66E997C4374E9302, kB},  {0x869F845FCB6469E9, kB},
    {0x6142C9AE4375EDE1, kX},  {0xF46BF26DF9E6EE31, kY},  {0xC451BD8B15996388, kLt},
    {0x7A93E6AD886BBA20, kRt}, {0xF54E94632417ADAB, kDiagramS}, {0xB8906E0B7D977B9E, kDiagramFirst},
    {0x281E8AC1B0E2DA5B, kDiagramFirst}, {0x6471E34D02F60FAA, kDiagramS},
};

const unsigned char* File(size_t* size) {
#ifdef _WIN32
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_PROMPTS), MAKEINTRESOURCEW(10));  // RT_RCDATA
    HGLOBAL g = r ? LoadResource(nullptr, r) : nullptr;
    *size = g ? SizeofResource(nullptr, r) : 0;
    return g ? static_cast<const unsigned char*>(LockResource(g)) : nullptr;
#else
    return HostResource(IDR_PROMPTS, size);
#endif
}

uint32_t U32(const unsigned char* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

// the picture's pixels, BGRA; empty when the file has none for that style and slot
std::vector<uint32_t> Pixels(int style, int slot, uint32_t& w, uint32_t& h) {
    size_t size = 0;
    const unsigned char* f = File(&size);
    std::vector<uint32_t> px;
    if (!f || size < 8 || std::memcmp(f, "HRPR", 4)) return px;
    for (uint32_t i = 0; i < U32(f + 4) && 8 + 16 * size_t(i + 1) <= size; i++) {
        const unsigned char* e = f + 8 + 16 * size_t(i);
        if (e[0] != style || e[1] != slot) continue;
        w = e[2] | e[3] << 8;
        h = e[4] | e[5] << 8;
        size_t at = U32(e + 8), n = U32(e + 12);
        if (at + n > size || n < 1024) return px;
        const unsigned char* colours = f + at;
        px.reserve(size_t(w) * h);
        for (size_t k = 1024; k + 1 < n; k += 2) px.insert(px.end(), size_t(f[at + k]) + 1, U32(colours + 4 * f[at + k + 1]));
        px.resize(size_t(w) * h);
        return px;
    }
    return px;
}

// the file's styles
int Style(input::Device d) {
    switch (d) {
        case input::Device::PlayStation: return 1;
        case input::Device::Nintendo: return 2;
        case input::Device::NintendoLetters: return 3;
        case input::Device::Keyboard: return 4;
        default: return 0;
    }
}

// half the size, weighted by how solid each pixel is
std::vector<uint32_t> Half(const std::vector<uint32_t>& in, uint32_t w, uint32_t h) {
    uint32_t hw = std::max(w / 2, 1u), hh = std::max(h / 2, 1u);
    std::vector<uint32_t> out(size_t(hw) * hh);
    for (uint32_t y = 0; y < hh; y++)
        for (uint32_t x = 0; x < hw; x++) {
            uint32_t p[4];
            for (uint32_t i = 0; i < 4; i++)
                p[i] = in[size_t(std::min(y * 2 + i / 2, h - 1)) * w + std::min(x * 2 + i % 2, w - 1)];
            uint32_t a = 0, c[3] = {};
            for (uint32_t v : p) {
                a += v >> 24;
                for (int k = 0; k < 3; k++) c[k] += (v >> (8 * k) & 255) * (v >> 24);
            }
            uint32_t v = a / 4 << 24;
            for (int k = 0; k < 3; k++) v |= (a ? c[k] / a : p[0] >> (8 * k) & 255) << (8 * k);
            out[size_t(y) * hw + x] = v;
        }
    return out;
}

}  // namespace

input::Device Shown() {
    // testing: XBE_PROMPTS=0..5, an input::Device
    static const int forced = [] {
        const char* v = std::getenv("XBE_PROMPTS");
        return v && *v ? std::atoi(v) : -1;
    }();
    if (forced >= 0) return input::Device(forced);
    switch (app::Get().button_prompts) {
        case 1: return input::Device::Xbox;
        case 2: return input::Device::PlayStation;
        case 3: return input::Device::Nintendo;
        case 4: return input::Device::Keyboard;
        default: return input::LastDevice();
    }
}

bool ArtSize(uint32_t w, uint32_t h) { return w == h && (w == 32 || w == 512); }

int Art(uint64_t key) {
    for (const Known& k : kKnown)
        if (k.key == key) return k.slot;
    return -1;
}

uint32_t ArtNow(int which) {
    input::Device d = Shown();
    // the on-screen controls are marked as the game's own; its A, B, X, Y, L and R are an Xbox pad's too
    if (d == input::Device::Touch || (d == input::Device::Xbox && which < kDiagramS)) return 0;
    return 1 + uint32_t(Style(d)) * 8 + uint32_t(which);
}

bool ArtImage(uint32_t picture, gpu::texturedumper::Image& out) {
    uint32_t w = 0, h = 0;
    std::vector<uint32_t> px = Pixels(int(picture - 1) / 8, int(picture - 1) % 8, w, h);
    if (px.empty()) return false;
    out.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    out.width = w;
    out.height = h;
    out.levels.clear();
    for (;;) {
        gpu::texturedumper::Level l;
        l.pitch = w * 4;
        l.px.resize(px.size() * 4);
        std::memcpy(l.px.data(), px.data(), l.px.size());
        out.levels.push_back(std::move(l));
        if (w == 1 && h == 1) return true;
        px = Half(px, w, h);
        w = std::max(w / 2, 1u);
        h = std::max(h / 2, 1u);
    }
}

const uint32_t* Icon(Button b) {
    int style = Style(Shown());
    if (!style) return nullptr;
    static std::mutex lock;
    static std::map<int, std::vector<uint32_t>> icons;
    std::lock_guard guard(lock);
    auto [it, fresh] = icons.try_emplace(style * 8 + b);
    uint32_t w = 0, h = 0;
    if (fresh) it->second = Pixels(style, b, w, h);
    return it->second.size() == size_t(kIconSize) * kIconSize ? it->second.data() : nullptr;
}

const char* Name(Button b) {
    static const char* const kNames[4][6] = {{"A", "B", "X", "Y", "LT", "RT"},
                                             {"Cross", "Circle", "Square", "Triangle", "L2", "R2"},
                                             {"B", "A", "Y", "X", "ZL", "ZR"},
                                             {"A", "B", "X", "Y", "ZL", "ZR"}};
    return kNames[Style(Shown()) % 4][b];  // the keys have their own words in every sentence
}

}  // namespace prompts
