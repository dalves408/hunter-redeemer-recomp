// Costume packs (the game's Xbox Live content) put where the game looks for them. A pack is content.jam,
// contentimage.xbx and ContentMeta.xbx in one folder; ContentMeta.xbx's header names the game and the pack's offering
// number, so its folder can be found whatever the player called it. Runs at each start, and from Setup
// (HunterRedeemer --prepare --dlc). InstallZip is the menu's EXTRAS tab (overlay.cpp).
#include "dlc.h"

#include "app/app.h"
#include "zip.h"

#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <set>

namespace dlc {

namespace {

namespace fs = std::filesystem;

constexpr uint32_t kTitle = 0x5655002D;
const char* const kFiles[] = {"content.jam", "contentimage.xbx", "ContentMeta.xbx"};  // the header last

std::string Utf8(const fs::path& p) {
    auto u = p.generic_u8string();
    return std::string(u.begin(), u.end());
}

std::string Lower(std::string s) {
    for (char& c : s) c = char(std::tolower(uint8_t(c)));
    return s;
}

// dir's entry of that name in any case (Linux and Android tell cases apart, the game doesn't), or empty
fs::path Find(const fs::path& dir, const char* name) {
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (Lower(Utf8(it->path().filename())) == Lower(name)) return it->path();
    return {};
}

fs::path Child(const fs::path& dir, const char* name) {
    fs::path p = Find(dir, name);
    return p.empty() ? dir / name : p;
}

using Bytes = std::vector<uint8_t>;

uint32_t U32(const Bytes& d, size_t at) {
    return at + 4 > d.size() ? 0 : d[at] | d[at + 1] << 8 | d[at + 2] << 16 | uint32_t(d[at + 3]) << 24;
}

Bytes ReadFile(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// the offering number, or 0: not a content header of this game
uint32_t Offering(const Bytes& meta) {
    if (meta.size() < 0x88 || std::memcmp(&meta[0x14], "XCSF", 4)) return 0;
    return U32(meta, 0x24) == kTitle ? U32(meta, 0x28) : 0;
}

std::string Id(uint32_t offering) {
    char id[17];
    std::snprintf(id, sizeof(id), "%08x%08X", kTitle, offering);
    return id;
}

fs::path Packs(const fs::path& hdd) { return Child(Child(Child(Child(hdd, "E"), "TDATA"), "5655002d"), "$c"); }

// the pack's name in its header (UTF-16, the first Name="..."), or "Costume pack <n>"
std::string Name(const Bytes& meta) {
    std::string text, plain = "Costume pack " + std::to_string(Offering(meta));
    uint32_t at = U32(meta, 0x34), len = U32(meta, 0x38);
    if (at > meta.size() || len > meta.size() - at) return plain;
    for (uint32_t i = 0; i + 1 < len; i += 2) {
        char c = char(meta[at + i]);
        text += meta[at + i + 1] || c < ' ' || c > '~' ? '\n' : c;
    }
    size_t a = text.find("Name=\""), b = a == text.npos ? a : text.find_first_of("\"\n", a + 6);
    return b == text.npos || b == a + 6 || b - a > 46 ? plain : text.substr(a + 6, b - a - 6);
}

// Undamaged: the header's checksum of its list of files, and that list's checksums of the files. These are plain SHA-1s,
// the same on every console. The first 20 bytes, signed with the console's own key, are not looked at.
bool Whole(const Bytes& meta, const Bytes& jam, const Bytes& image) {
    uint32_t at = U32(meta, 0x50), len = U32(meta, 0x54);
    if (at > meta.size() || len > meta.size() - at) return false;
    Bytes list(meta.begin() + at, meta.begin() + at + len);
    auto hex = [](const uint8_t* p, size_t n) {
        std::string s;
        char b[3];
        for (size_t i = 0; i < n; i++) std::snprintf(b, 3, "%02x", p[i]), s += b;
        return s;
    };
    if (app::Sha1(list) != hex(&meta[0x58], 20)) return false;
    std::string all = hex(list.data(), list.size());
    return all.find(app::Sha1(jam)) != all.npos && all.find(app::Sha1(image)) != all.npos;
}

// the folders under root that hold a ContentMeta.xbx
void Scan(const fs::path& root, int depth, std::set<fs::path>& found) {
    std::error_code ec;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e;
        fs::file_status s = it->symlink_status(e);
        if (fs::is_directory(s)) {
            if (depth < 10) Scan(it->path(), depth + 1, found);
        } else if (fs::is_regular_file(s) && Lower(Utf8(it->path().filename())) == "contentmeta.xbx") {
            found.insert(root);
        }
    }
}

// the first of the pack's files that isn't in dir, or null
const char* Missing(const fs::path& dir) {
    for (const char* name : kFiles) {
        std::error_code ec;
        fs::path p = Find(dir, name);
        if (p.empty() || !fs::file_size(p, ec) || ec) return name;
    }
    return nullptr;
}

bool Move(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    fs::create_directories(to, ec);
    std::map<fs::path, fs::path> moved;
    for (const char* name : kFiles) {
        fs::path a = Find(from, name), b = to / name;
        // whatever is there already stays: nothing is replaced
        if (Find(to, name).empty()) fs::rename(a, b, ec);
        else ec = std::make_error_code(std::errc::file_exists);
        if (ec) {
            for (auto& [was, now] : moved) fs::rename(now, was, ec);
            return false;
        }
        moved[a] = b;
    }
    return true;
}

}  // namespace

int Organize(const fs::path& home, std::vector<std::string>& notes) {
    std::error_code ec;
    fs::path hdd = home / "hdd";
    std::set<fs::path> found;
    for (fs::directory_iterator it(hdd, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e;
        std::string name = Lower(Utf8(it->path().filename()));
        if (name != "z" && fs::is_directory(it->symlink_status(e))) Scan(it->path(), 0, found);  // z: the game's cache
    }
    if (fs::path loose = Find(home, "TDATA"); !loose.empty()) Scan(loose, 0, found);
    if (found.empty()) return 0;

    fs::path packs = Packs(hdd);
    std::set<uint32_t> ready;
    std::map<fs::path, uint32_t> stray;
    for (const fs::path& dir : found) {
        uint32_t n = Offering(ReadFile(Find(dir, "ContentMeta.xbx")));
        if (!n) continue;  // another game's
        if (const char* missing = Missing(dir)) {
            notes.push_back("costume pack in " + Utf8(dir) + " can't be used: " + missing + " is missing");
            continue;
        }
        if (dir.parent_path() == packs && Lower(Utf8(dir.filename())) == Lower(Id(n))) ready.insert(n);
        else stray[dir] = n;
    }
    for (auto& [dir, n] : stray) {
        if (ready.count(n)) {
            notes.push_back("costume pack in " + Utf8(dir) + " left alone: pack " + std::to_string(n) + " is installed already");
            continue;
        }
        fs::path to = Child(packs, Id(n).c_str());
        if (!Move(dir, to)) {
            notes.push_back("costume pack in " + Utf8(dir) + " could not be moved to " + Utf8(to));
            continue;
        }
        ready.insert(n);
        notes.push_back("costume pack " + std::to_string(n) + " moved from " + Utf8(dir) + " to " + Utf8(to));
        // the folders this left empty (remove() takes no others)
        for (fs::path d = dir; d != hdd && d != home && d != packs && d != d.parent_path(); d = d.parent_path())
            if (!fs::remove(d, ec) || ec) break;
    }
    return int(ready.size());
}

std::vector<std::string> Installed(const fs::path& home) {
    std::map<uint32_t, std::string> all;
    std::error_code ec;
    for (fs::directory_iterator it(Packs(home / "hdd"), ec), end; !ec && it != end; it.increment(ec)) {
        if (Missing(it->path())) continue;
        Bytes meta = ReadFile(Find(it->path(), "ContentMeta.xbx"));
        if (uint32_t n = Offering(meta); n && Lower(Utf8(it->path().filename())) == Lower(Id(n))) all[n] = Name(meta);
    }
    std::vector<std::string> out;
    for (auto& [n, name] : all) out.push_back(name);
    return out;
}

Result InstallZip(const Bytes& file, const fs::path& home) {
    std::vector<zip::Entry> list;
    if (!zip::List(file, list)) return {0, 0, "That is not a .zip file, or it is damaged."};
    std::map<std::string, const zip::Entry*> by_name;
    for (const zip::Entry& e : list) by_name[Lower(e.name)] = &e;

    Result r;
    std::string added, problem;
    bool other = false;
    for (auto& [name, e] : by_name) {
        const std::string leaf = "contentmeta.xbx";
        if (name.size() < leaf.size() || name.compare(name.size() - leaf.size(), leaf.size(), leaf)) continue;
        std::string folder = name.substr(0, name.size() - leaf.size());
        if (!folder.empty() && folder.back() != '/') continue;
        Bytes meta, jam, image;
        if (e->size > 1 << 20 || !zip::Read(file, *e, meta)) {
            problem = "A costume pack in the zip is damaged.";
            continue;
        }
        uint32_t n = Offering(meta);
        if (!n) {
            other = true;
            continue;
        }
        auto j = by_name.find(folder + "content.jam"), i = by_name.find(folder + "contentimage.xbx");
        if (j == by_name.end() || i == by_name.end()) {
            problem = Name(meta) + " is not complete: " + (j == by_name.end() ? kFiles[0] : kFiles[1]) + " is missing.";
            continue;
        }
        if (j->second->size > 256u << 20 || i->second->size > 1 << 20 || !zip::Read(file, *j->second, jam) ||
            !zip::Read(file, *i->second, image) || jam.size() < 4 || std::memcmp(jam.data(), "JAM2", 4) ||
            !Whole(meta, jam, image)) {
            problem = Name(meta) + " in the zip is damaged.";
            continue;
        }
        fs::path to = Child(Packs(home / "hdd"), Id(n).c_str());
        if (!Missing(to) && Whole(ReadFile(Find(to, "ContentMeta.xbx")), ReadFile(Find(to, "content.jam")),
                                  ReadFile(Find(to, "contentimage.xbx")))) {
            r.present++;
            continue;
        }
        // written whole beside their names first, the header last: a pack is there, or it isn't
        std::error_code ec;
        fs::create_directories(to, ec);
        const Bytes* data[] = {&jam, &image, &meta};
        bool ok = !ec;
        for (int k = 0; k < 3 && ok; k++) {
            fs::path part = to / (std::string(kFiles[k]) + ".part");
            std::ofstream out(part, std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char*>(data[k]->data()), std::streamsize(data[k]->size()));
            out.close();
            ok = !out.fail();
        }
        for (int k = 0; k < 3 && ok; k++) {
            fs::rename(to / (std::string(kFiles[k]) + ".part"), Child(to, kFiles[k]), ec);
            ok = !ec;
        }
        if (!ok) {
            for (const char* f : kFiles) fs::remove(to / (std::string(f) + ".part"), ec);
            fs::remove(to, ec);  // only when it is empty
            problem = Name(meta) + " could not be written. Check the free space.";
            continue;
        }
        r.added++;
        added += (added.empty() ? "" : ", ") + Name(meta);
    }
    if (r.added) r.message = "Installed: " + added + "." + (problem.empty() ? "" : " " + problem);
    else if (!problem.empty()) r.message = problem;
    else if (r.present) r.message = r.present > 1 ? "These costume packs are installed already." : "This costume pack is installed already.";
    else if (other) r.message = "The content in that zip is for another game.";
    else r.message = "There is no Hunter: Redeemer costume pack in that zip.";
    return r;
}

}  // namespace dlc
