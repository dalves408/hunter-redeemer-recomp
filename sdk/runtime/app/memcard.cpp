#include "app/memcard.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

#ifndef _WIN32
#include <windows.h>  // _wfopen
#endif

#include "app/app.h"
#include "app/netplay.h"
#include "core/log.h"

namespace fs = std::filesystem;

namespace app::memcard {

namespace {

fs::path g_home;

std::string U8(const std::u8string& s) { return std::string(s.begin(), s.end()); }

void Put(std::vector<uint8_t>& b, const void* p, size_t n) {
    const uint8_t* s = static_cast<const uint8_t*>(p);
    b.insert(b.end(), s, s + n);
}

template <class T>
bool Take(const std::vector<uint8_t>& b, size_t& at, T& v) {
    if (at + sizeof(T) > b.size()) return false;
    std::memcpy(&v, &b[at], sizeof(T));
    at += sizeof(T);
    return true;
}

// a file's time in a packed card: 100 ns since 1601, what the Windows build's own clock counts
#ifdef _WIN32
int64_t FromHost(fs::file_time_type t) { return t.time_since_epoch().count(); }
fs::file_time_type ToHost(int64_t t) { return fs::file_time_type(fs::file_time_type::duration(t)); }
#else
constexpr int64_t kUnixEpoch = 116444736000000000ll;
int64_t FromHost(fs::file_time_type t) {
    auto sys = std::chrono::file_clock::to_sys(t).time_since_epoch();
    return std::chrono::duration_cast<std::chrono::nanoseconds>(sys).count() / 100 + kUnixEpoch;
}
fs::file_time_type ToHost(int64_t t) {
    return std::chrono::file_clock::from_sys(std::chrono::sys_time<std::chrono::nanoseconds>(std::chrono::nanoseconds((t - kUnixEpoch) * 100)));
}
#endif

}  // namespace

void SetHome(const fs::path& hdd) { g_home = hdd; }

fs::path Saves() { return g_home / "E" / "UDATA"; }

fs::path Own(int n) { return g_home / "MU" / std::to_string(n + 1); }

uint64_t Capacity(const std::string& dir) {
    uint64_t used = 0;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(fs::u8path(dir), ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        used += it->is_directory(ec) ? 16384 : (it->file_size(ec) + 16383) / 16384 * 16384;
    return std::max<uint64_t>(kCapacity, (used + (4ull << 20) + 16383) / 16384 * 16384);
}

bool Inserted(int port) { return !Folder(port).empty(); }

std::string Folder(int port) {
    if (port < 0 || port > 3 || g_home.empty()) return {};
    fs::path dir;
    switch (netplay::CardFolder(port, dir)) {
        case 1:
            return U8(dir.u8string());
        case -1:
            return {};
        default:  // not online: this PC's own card for each controller, if the settings want them
            return Get().memory_cards ? U8(Own(port).u8string()) : std::string();
    }
}

std::vector<uint8_t> Pack(const fs::path& dir) {
    struct Item {
        std::string path;
        fs::path host;
        bool dir;
    };
    std::vector<Item> items;
    std::error_code ec;
    fs::create_directories(dir, ec);
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        std::string rel = U8(fs::relative(it->path(), dir, ec).generic_u8string());
        if (ec || rel.empty() || rel.size() > 400) continue;
        items.push_back({rel, it->path(), it->is_directory(ec)});
    }
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.path < b.path; });
    std::vector<uint8_t> b;
    uint32_t count = uint32_t(items.size());
    Put(b, &count, 4);
    for (const Item& i : items) {
        uint16_t len = uint16_t(i.path.size());
        Put(b, &len, 2);
        Put(b, i.path.data(), len);
        uint8_t d = i.dir ? 1 : 0;
        Put(b, &d, 1);
        int64_t t = FromHost(fs::last_write_time(i.host, ec));
        Put(b, &t, 8);
        uint64_t size = i.dir ? 0 : fs::file_size(i.host, ec);
        size_t at = b.size();
        Put(b, &size, 8);
        if (!size) continue;
        b.resize(at + 8 + size);
        FILE* f = _wfopen(i.host.c_str(), L"rb");
        size_t got = f ? std::fread(&b[at + 8], 1, size_t(size), f) : 0;
        if (f) std::fclose(f);
        if (got != size) {
            LOGR("memcard: %s did not read whole", U8(i.host.u8string()).c_str());
            std::memset(&b[at + 8 + got], 0, size_t(size - got));
        }
    }
    return b;
}

bool Unpack(const std::vector<uint8_t>& b, const fs::path& dir) {
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    size_t at = 0;
    uint32_t count = 0;
    if (!Take(b, at, count)) return false;
    std::vector<std::pair<fs::path, int64_t>> dirs;
    for (uint32_t n = 0; n < count; n++) {
        uint16_t len;
        if (!Take(b, at, len) || at + len > b.size()) return false;
        std::string rel(reinterpret_cast<const char*>(&b[at]), len);
        at += len;
        uint8_t d;
        int64_t t;
        uint64_t size;
        if (!Take(b, at, d) || !Take(b, at, t) || !Take(b, at, size) || at + size > b.size()) return false;
        // a path inside the card only
        if (rel.empty() || rel[0] == '/' || rel.find(':') != std::string::npos || rel.find('\\') != std::string::npos ||
            rel == ".." || rel.rfind("../", 0) == 0 || rel.find("/../") != std::string::npos ||
            (rel.size() >= 3 && rel.compare(rel.size() - 3, 3, "/..") == 0)) {
            at += size;
            continue;
        }
        fs::path to = dir / fs::u8path(rel);
        if (d) {
            fs::create_directories(to, ec);
            dirs.push_back({to, t});
        } else {
            fs::create_directories(to.parent_path(), ec);
            if (FILE* f = _wfopen(to.c_str(), L"wb")) {
                if (size) std::fwrite(&b[at], 1, size_t(size), f);
                std::fclose(f);
            }
            fs::last_write_time(to, ToHost(t), ec);
        }
        at += size;
    }
    // the folders' times last (their files changed them), the deepest first
    for (auto it = dirs.rbegin(); it != dirs.rend(); ++it)
        fs::last_write_time(it->first, ToHost(it->second), ec);
    return true;
}

}  // namespace app::memcard
