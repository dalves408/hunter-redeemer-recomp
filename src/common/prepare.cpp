// HunterRedeemer --prepare --game=<disc image or folder> --out=<dest folder>, Recomp Launcher's setup step on Windows
// and Linux (also: --prepare <disc image or folder> <dest folder>): copies the files listed in installer/manifest.h
// without a window, and swaps a complete, checked copy in at the end. A complete copy there already is kept, so the step
// runs again after an update without the disc (keeps_copy: --game is left out then).
// Prints "progress <0..1> <text>" lines, "wrong-input game <why>" for a copy that cannot be used, and why it failed last.
// HunterRedeemer --prepare --dlc, for Setup: puts costume packs where the game looks for them (dlc.cpp), as each start
// does; the exit code is how many are in place.
// Exit codes otherwise: 0 ok, 2 not found, 3 not an Xbox disc image, 4 wrong game or version, 5 missing or damaged files,
// 6 cannot write.
#ifndef __ANDROID__
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "../../installer/manifest.h"
#include "app/app.h"
#include "dlc.h"
#include "kernel/disc.h"

extern const char kImageSha1[];

namespace app {

namespace {

namespace fs = std::filesystem;

int Fail(int code, const char* why) {
    if (code != 6) std::printf("wrong-input game %s\n", why);
    std::printf("%s\n", why);
    std::fflush(stdout);
    return code;
}

std::string Utf8(const fs::path& p) {
    auto u = p.generic_u8string();
    return std::string(u.begin(), u.end());
}

std::string Lower(std::string s) {
    for (char& c : s) c = char(std::tolower(uint8_t(c)));
    return s;
}

using Reader = std::function<size_t(uint64_t at, void* out, size_t len)>;

// 0, or the exit code
int CopyOut(const fs::path& to, uint64_t size, const Reader& read, uint64_t& done) {
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    std::ofstream out(to, std::ios::binary | std::ios::trunc);
    if (!out) return 6;
    static std::vector<char> buf(4 << 20);
    for (uint64_t at = 0; at < size;) {
        size_t want = size_t(std::min<uint64_t>(buf.size(), size - at)), got = read(at, buf.data(), want);
        if (!got) return 5;
        if (!out.write(buf.data(), std::streamsize(got))) return 6;
        at += got;
        done += got;
        std::printf("progress %.4f Copying game files\n", 0.05 + 0.9 * double(done) / double(MANIFEST_BYTES));
        std::fflush(stdout);
    }
    out.close();
    return out ? 0 : 6;
}

int Fill(const fs::path& source, const fs::path& stage) {
    std::error_code ec;
    std::map<std::string, std::pair<uint64_t, Reader>> files;  // by lower case path
    kernel::Disc disc;
    if (fs::is_directory(source, ec)) {
        fs::path root = source;
        auto holds = [](const fs::path& dir) {
            std::error_code e;
            for (auto& f : fs::directory_iterator(dir, e))
                if (Lower(Utf8(f.path().filename())) == "default.xbe") return true;
            return false;
        };
        if (!holds(root))
            for (auto& d : fs::directory_iterator(source, ec))
                if (d.is_directory(ec) && holds(d.path())) {
                    root = d.path();
                    break;
                }
        for (auto it = fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec);
             !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            std::error_code e;
            if (!it->is_regular_file(e)) continue;
            fs::path p = it->path();
            files[Lower(Utf8(p.lexically_relative(root)))] = {
                it->file_size(e), [p](uint64_t at, void* out, size_t len) {
                    std::ifstream f(p, std::ios::binary);
                    f.seekg(std::streamoff(at));
                    f.read(static_cast<char*>(out), std::streamsize(len));
                    return size_t(f.gcount());
                }};
        }
    } else if (fs::is_regular_file(source, ec)) {
        std::string error;
        if (!disc.Open(source, error)) return Fail(3, "This is not an Xbox disc image.");
        std::function<void(const kernel::Disc::Entry&, const std::string&)> walk = [&](const kernel::Disc::Entry& dir,
                                                                                      const std::string& at) {
            for (const auto& e : dir.children) {
                if (e.dir) walk(e, at + e.name + "/");
                else
                    files[Lower(at + e.name)] = {e.size, [&disc, &e](uint64_t pos, void* out, size_t len) {
                                                     return size_t(disc.Read(e, pos, out, uint32_t(len)));
                                                 }};
            }
        };
        walk(*disc.Find(""), "");
    } else {
        return Fail(2, "The disc image or folder was not found.");
    }

    auto xbe = files.find("default.xbe");
    if (xbe == files.end()) return Fail(4, "default.xbe was not found there.");
    std::vector<uint8_t> data(xbe->second.first);
    for (size_t at = 0; at < data.size();) {
        size_t got = xbe->second.second(at, data.data() + at, data.size() - at);
        if (!got) return Fail(5, "The disc image is damaged or incomplete.");
        at += got;
    }
    if (Sha1(data) != kImageSha1)
        return Fail(4, "This is not the supported version of Hunter: The Reckoning - Redeemer (Xbox, USA) (default.xbe differs).");

    uint64_t done = 0;
    int missing = 0;
    for (const auto& want : MANIFEST) {
        auto have = files.find(Lower(want.path));
        if (have == files.end() || have->second.first != want.size) {
            if (missing++ < 5) std::printf("MISSING %s\n", want.path);
            continue;
        }
        if (int r = CopyOut(stage / want.path, want.size, have->second.second, done))
            return Fail(r, r == 6 ? "Could not write to the game's folder. Check free space." : "The disc image is damaged or incomplete.");
    }
    if (missing) return Fail(5, "Some game files are missing or the wrong size (bad or incomplete dump).");
    std::printf("OK %d files\n", MANIFEST_COUNT);
    return 0;
}

// every file is there with its size, and the xbe is this build's
bool Complete(const fs::path& to) {
    std::error_code ec;
    for (const auto& want : MANIFEST)
        if (fs::file_size(to / want.path, ec) != want.size || ec) return false;
    std::ifstream f(to / "default.xbe", std::ios::binary);
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return Sha1(data) == kImageSha1;
}

}  // namespace

int Prepare(const std::vector<fs::path>& args) {
    if (args.size() == 1 && args[0] == "--dlc") {
        std::vector<std::string> notes;
        int n = dlc::Organize(ExeDir(), notes);
        for (const std::string& note : notes) std::printf("%s\n", note.c_str());
        std::fflush(stdout);
        return n;
    }
    if (args.size() == 2 && args[0] == "--dlc") {  // the menu's install, for tests: --prepare --dlc <zip>
        std::ifstream f(args[1], std::ios::binary);
        dlc::Result r = dlc::InstallZip({(std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>()}, ExeDir());
        std::printf("%s\n", r.message.c_str());
        for (const std::string& name : dlc::Installed(ExeDir())) std::printf("in place: %s\n", name.c_str());
        std::fflush(stdout);
        return r.added || r.present ? 0 : 5;
    }
    fs::path source, to;
    int plain = 0;
    for (const fs::path& a : args) {
        const fs::path::string_type& s = a.native();
        auto value = [&](const char* name) {
            size_t n = std::char_traits<char>::length(name);
            return s.size() > n && std::equal(name, name + n, s.begin()) ? fs::path(s.substr(n)) : fs::path();
        };
        if (fs::path v = value("--game="); !v.empty()) source = v;
        else if (v = value("--out="); !v.empty()) to = v;
        else (plain++ ? to : source) = a;
    }
    std::error_code ec;
    if (!to.empty()) to = fs::absolute(to, ec).lexically_normal();
    if (!to.empty() && !to.has_filename()) to = to.parent_path();  // a trailing slash
    if (to.empty() || !to.has_filename()) {
        std::printf("usage: --prepare [--game=<disc image or folder>] --out=<folder>\n");
        return 2;
    }
    if (Complete(to)) {
        std::printf("progress 1 Already built\n");
        std::fflush(stdout);
        return 0;
    }
    if (source.empty()) return Fail(2, "The game files are incomplete: choose your disc image or game folder again.");
    fs::path stage = to, old = to;
    stage += ".stage";
    old += ".old";
    std::printf("progress 0.0200 Checking your copy of the game\n");
    std::fflush(stdout);
    fs::remove_all(stage, ec);  // an interrupted run's
    fs::create_directories(stage, ec);
    if (ec) return Fail(6, "Could not write to the game's folder. Check free space.");
    int r = Fill(source, stage);
    if (!r && fs::exists(fs::symlink_status(to, ec))) {
        fs::remove_all(old, ec);
        fs::rename(to, old, ec);
        if (ec) r = Fail(6, "Could not replace the old game files.");
    }
    if (!r) {
        fs::rename(stage, to, ec);
        if (ec) {
            std::error_code back;
            fs::rename(old, to, back);
            r = Fail(6, "Could not put the game files in place.");
        }
    }
    fs::remove_all(stage, ec);
    if (r) return r;
    fs::remove_all(old, ec);
    std::printf("progress 1 Game files are ready\n");
    std::fflush(stdout);
    return 0;
}

}  // namespace app
#endif
