// Setup inside the Linux AppImage, after NHL Hitz Pro's: one file is both. Opened from a folder with an installed game it
// starts the game; opened anywhere else it asks for a folder (~/Games/Hunter Redeemer), the player's disc, the hi-res
// textures and menu entries, and puts a copy of the AppImage there. That folder holds everything, saves too. Opened for a
// folder that has the game already, it updates it: the game files, saves and settings stay.
//
//   --setup             opens Setup from an installed folder as well
//   --play              never opens Setup          --settings        the settings, outside the game
//   --data-dir=<dir>    the game's folder, instead of the AppImage's own
//   --install=<dir> [--game=<disc image or folder>] [--textures] [--no-menu]   the same without a window
//
// AppRun sets HR_APPIMAGE only for the AppImage itself: not unpacked, not under Recomp Launcher (it has its own set-up).
#if defined(__linux__) && !defined(__ANDROID__)
#include "setup_linux.h"

#include <SDL3/SDL.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <thread>

#include "../../installer/manifest.h"
#include "app/app.h"
#include "hunter_ui.h"
#include "posix/http.h"

extern "C" {
#include "../lzma/7z.h"
#include "../lzma/7zAlloc.h"
#include "../lzma/7zCrc.h"
}

namespace overlay {  // overlay.cpp
hui::UiSettings Ui();
void Step(int item, int dir);
}  // namespace overlay

namespace setup {

namespace {

namespace fs = std::filesystem;

const char* const kImage = "HunterRedeemer.AppImage";
const char* const kId = "hunter-redeemer-recomp";

std::string Env(const char* name) {
    const char* v = std::getenv(name);
    return v ? v : "";
}

fs::path Home() {
    std::string h = Env("HOME");
    return h.empty() ? fs::path("/") : fs::path(h);
}

fs::path Expand(const std::string& s) {
    fs::path p = s == "~" ? Home() : !s.rfind("~/", 0) ? Home() / s.substr(2) : fs::path(s);
    std::error_code ec;
    p = fs::absolute(p, ec).lexically_normal();
    return p.has_filename() ? p : p.parent_path();
}

std::string Short(const fs::path& p, size_t most) {
    std::string s = p.string(), h = Home().string();
    if (h.size() > 1 && (s == h || !s.rfind(h + "/", 0))) s = "~" + s.substr(h.size());
    if (s.size() <= most) return s;
    size_t cut = s.size() - most + 3;  // the end says more
    while (cut < s.size() && (uint8_t(s[cut]) & 0xC0) == 0x80) cut++;
    return "..." + s.substr(cut);
}

bool HasImage(const fs::path& dir) {
    std::error_code ec;
    for (auto& e : fs::directory_iterator(dir, ec)) {
        std::string x = e.path().extension().string();
        std::transform(x.begin(), x.end(), x.begin(), [](char c) { return char(std::tolower(uint8_t(c))); });
        if (x == ".iso" || x == ".xiso") return true;
    }
    return false;
}

bool GameFiles(const fs::path& dir) {
    std::error_code ec;
    return fs::is_regular_file(dir / "assets/default.xbe", ec);
}

// Setup's folder, or one played from before with the disc image beside the game or chosen in it
bool Installed(const fs::path& dir) {
    std::error_code ec;
    return GameFiles(dir) ||
           (fs::is_regular_file(dir / "settings.toml", ec) && (fs::exists(dir / "game_path.txt", ec) || HasImage(dir)));
}

// ---- SHA-256 ---------------------------------------------------------------------------------------------------------

struct Sha256 {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    uint8_t buf[64];
    uint64_t n = 0;

    void Block(const uint8_t* p) {
        static const uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98,
            0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
            0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8,
            0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
            0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
            0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
            0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
            0xc67178f2};
        auto r = [](uint32_t x, int s) { return x >> s | x << (32 - s); };
        uint32_t w[64], v[8];
        for (int i = 0; i < 16; i++)
            w[i] = uint32_t(p[i * 4]) << 24 | uint32_t(p[i * 4 + 1]) << 16 | uint32_t(p[i * 4 + 2]) << 8 | p[i * 4 + 3];
        for (int i = 16; i < 64; i++)
            w[i] = w[i - 16] + (r(w[i - 15], 7) ^ r(w[i - 15], 18) ^ w[i - 15] >> 3) + w[i - 7] +
                   (r(w[i - 2], 17) ^ r(w[i - 2], 19) ^ w[i - 2] >> 10);
        std::copy(h, h + 8, v);
        for (int i = 0; i < 64; i++) {
            uint32_t a = v[7] + (r(v[4], 6) ^ r(v[4], 11) ^ r(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + k[i] + w[i];
            uint32_t b = (r(v[0], 2) ^ r(v[0], 13) ^ r(v[0], 22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
            for (int j = 7; j > 0; j--) v[j] = v[j - 1];
            v[4] += a;
            v[0] = a + b;
        }
        for (int i = 0; i < 8; i++) h[i] += v[i];
    }
    void Add(const uint8_t* p, size_t len) {
        size_t have = n % 64;
        n += len;
        if (have) {
            size_t take = std::min(len, 64 - have);
            std::memcpy(buf + have, p, take);
            p += take;
            len -= take;
            if (have + take < 64) return;
            Block(buf);
        }
        for (; len >= 64; p += 64, len -= 64) Block(p);
        std::memcpy(buf, p, len);
    }
    std::string Hex() {
        uint64_t bits = n * 8;
        uint8_t pad[72] = {0x80};
        size_t len = (n % 64 < 56 ? 56 : 120) - n % 64;
        for (int i = 0; i < 8; i++) pad[len + i] = uint8_t(bits >> (56 - 8 * i));
        Add(pad, len + 8);
        std::string s;
        for (uint32_t x : h) {
            char t[9];
            std::snprintf(t, sizeof(t), "%08x", x);
            s += t;
        }
        return s;
    }
};

// ---- the work --------------------------------------------------------------------------------------------------------

struct Job {
    // what was chosen
    fs::path dest, disc, image;  // image: the AppImage this runs from
    bool textures = false, menu = true;
    // how it goes, under lock
    std::mutex lock;
    double part = 0;
    std::string text, error;
    std::vector<std::string> notes;
    std::atomic<bool> cancel{false}, done{false};

    void Say(double p, const std::string& t) {
        std::lock_guard l(lock);
        part = p;
        text = t;
    }
    void Note(const std::string& t) {
        std::lock_guard l(lock);
        notes.push_back(t);
    }
    bool Fail(const std::string& why) {
        std::lock_guard l(lock);
        error = why;
        return false;
    }
};

const char* const kCancelled = "Setup was cancelled. What was copied so far is kept for the next try.";

std::string FileSha(const fs::path& p, Job& job, const std::function<void(uint64_t)>& at = {}) {
    std::ifstream f(p, std::ios::binary);
    std::vector<char> buf(4 << 20);
    Sha256 h;
    for (uint64_t n = 0; f && !job.cancel;) {
        f.read(buf.data(), std::streamsize(buf.size()));
        h.Add(reinterpret_cast<uint8_t*>(buf.data()), size_t(f.gcount()));
        n += uint64_t(f.gcount());
        if (at) at(n);
    }
    return job.cancel || f.bad() ? "" : h.Hex();
}

// a program without a window, its lines as they come; -1 when it could not run
int RunLines(const std::vector<std::string>& cmd, std::atomic<bool>* cancel, const std::function<void(const std::string&)>& line) {
    int p[2];
    if (pipe2(p, O_CLOEXEC)) return -1;
    std::vector<char*> argv;
    for (const std::string& a : cmd) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    pid_t pid = fork();
    if (!pid) {
        dup2(p[1], 1);
        if (!line) dup2(p[1], 2);
        execvp(argv[0], argv.data());
        _exit(127);
    }
    close(p[1]);
    if (pid < 0) {
        close(p[0]);
        return -1;
    }
    std::string text;
    char buf[4096];
    fcntl(p[0], F_SETFL, O_NONBLOCK);
    for (bool open = true; open;) {
        ssize_t n = read(p[0], buf, sizeof(buf));
        if (n > 0) {
            text.append(buf, size_t(n));
            for (size_t e; (e = text.find('\n')) != std::string::npos; text.erase(0, e + 1))
                if (line) line(text.substr(0, e));
        } else if (n == 0) {
            open = false;
        } else if (errno != EAGAIN && errno != EINTR) {
            open = false;
        } else {
            if (cancel && *cancel) kill(pid, SIGTERM);
            usleep(20000);
        }
    }
    close(p[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

bool CopyDisc(Job& job, double from, double to) {
    std::vector<std::string> cmd = {"/proc/self/exe", "--prepare", "--out=" + (job.dest / "assets").string()};
    if (!job.disc.empty()) cmd.push_back("--game=" + job.disc.string());
    std::string last;
    int r = RunLines(cmd, &job.cancel, [&](const std::string& s) {
        double p = 0;
        int n = 0;
        if (std::sscanf(s.c_str(), "progress %lf %n", &p, &n) == 1 && n) job.Say(from + (to - from) * p, s.substr(size_t(n)));
        else if (!s.empty()) last = s;
    });
    if (!r) return true;
    std::error_code ec;
    fs::remove_all(job.dest / "assets.stage", ec);  // --prepare's own, left when it is stopped
    if (job.cancel) return job.Fail(kCancelled);
    return job.Fail(last.empty() ? "The game files could not be copied." : last);
}

// ---- the hi-res texture pack: the values are installer/texture_payload.iss's (CMakeLists.txt)

#ifdef HR_TEX_URL
constexpr bool kHasTextures = true;
#else
constexpr bool kHasTextures = false;
#define HR_TEX_URL ""
#define HR_TEX_SHA ""
#define HR_TEX_BYTES 0
#define HR_TEX_MANIFEST ""
#define HR_TEX_COUNT 0
#define HR_TEX_EXTRACTED 0
#endif

// the pinned list of files, and each there with its size
bool PackComplete(const fs::path& dir, Job& job) {
    if (FileSha(dir / "manifest.txt", job) != HR_TEX_MANIFEST) return false;
    std::ifstream f(dir / "manifest.txt");
    int n = 0;
    for (std::string sha, name; f >> sha;) {
        uint64_t size = 0;
        f >> size;
        f.ignore(1);
        std::getline(f, name);
        while (!name.empty() && name.back() == '\r') name.pop_back();
        std::error_code ec;
        fs::path rel = fs::path(name).lexically_normal();
        if (!rel.string().rfind("textures/replacement/", 0)) rel = rel.lexically_relative("textures/replacement");
        if (fs::file_size(dir / rel, ec) != size || ec) return false;
        n++;
    }
    return n > 0;
}

struct Archive {
    ISeekInStream vt;
    std::ifstream f;
};

bool Extract(const fs::path& from, const fs::path& to, Job& job, double at, double end) {
    Archive in;
    in.f.open(from, std::ios::binary);
    if (!in.f) return job.Fail("The texture download could not be read.");
    in.vt.Read = [](ISeekInStreamPtr p, void* buf, size_t* size) -> SRes {
        auto& f = reinterpret_cast<Archive*>(const_cast<ISeekInStream*>(p))->f;
        f.clear();
        f.read(static_cast<char*>(buf), std::streamsize(*size));
        *size = size_t(f.gcount());
        return f.bad() ? SZ_ERROR_READ : SZ_OK;
    };
    in.vt.Seek = [](ISeekInStreamPtr p, Int64* pos, ESzSeek origin) -> SRes {
        auto& f = reinterpret_cast<Archive*>(const_cast<ISeekInStream*>(p))->f;
        f.clear();
        f.seekg(std::streamoff(*pos), origin == SZ_SEEK_SET ? std::ios::beg : origin == SZ_SEEK_CUR ? std::ios::cur : std::ios::end);
        *pos = Int64(f.tellg());
        return f ? SZ_OK : SZ_ERROR_READ;
    };
    const ISzAlloc mem = {SzAlloc, SzFree};
    std::vector<Byte> look_buf(1 << 18);
    CLookToRead2 look;
    LookToRead2_CreateVTable(&look, False);
    look.buf = look_buf.data();
    look.bufSize = look_buf.size();
    look.realStream = &in.vt;
    LookToRead2_INIT(&look);
    CrcGenerateTable();
    CSzArEx db;
    SzArEx_Init(&db);
    SRes r = SzArEx_Open(&db, &look.vt, &mem, &mem);
    UInt32 block = 0xFFFFFFFF;
    Byte* out = nullptr;
    size_t out_size = 0;
    uint64_t done = 0;
    std::string why;
    for (UInt32 i = 0; r == SZ_OK && why.empty() && i < db.NumFiles; i++) {
        if (job.cancel) why = kCancelled;
        std::u16string name(SzArEx_GetFileNameUtf16(&db, i, nullptr), 0);
        SzArEx_GetFileNameUtf16(&db, i, reinterpret_cast<UInt16*>(name.data()));
        while (!name.empty() && !name.back()) name.pop_back();
        fs::path rel = fs::path(name).lexically_normal();
        if (rel.is_absolute() || rel.empty() || *rel.begin() == "..") {
            why = "The texture download is damaged.";
            break;
        }
        std::error_code ec;
        if (SzArEx_IsDir(&db, i)) {
            fs::create_directories(to / rel, ec);
            continue;
        }
        size_t offset = 0, size = 0;
        r = SzArEx_Extract(&db, &look.vt, i, &block, &out, &out_size, &offset, &size, &mem, &mem);
        if (r != SZ_OK) break;
        fs::create_directories((to / rel).parent_path(), ec);
        std::ofstream f(to / rel, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<char*>(out) + offset, std::streamsize(size));
        f.close();
        if (!f) why = "Could not write the textures. Check free space.";
        done += size;
        job.Say(at + (end - at) * std::min(1.0, double(done) / double(HR_TEX_EXTRACTED)), "Unpacking the hi-res textures");
    }
    ISzAlloc_Free(&mem, out);
    SzArEx_Free(&db, &mem);
    if (r != SZ_OK && why.empty())
        why = r == SZ_ERROR_MEM ? "There was not enough memory to unpack the textures." : "The texture download is damaged.";
    return why.empty() || job.Fail(why);
}

bool Textures(Job& job, double from, double to) {
    fs::path place = job.dest / "textures/replacement", stage = job.dest / "textures/replacement.stage";
    if (PackComplete(place, job)) return true;
    std::error_code ec;
    double got = from + (to - from) * 0.6, checked = from + (to - from) * 0.7;
    auto good = [&](const fs::path& p) {
        if (fs::file_size(p, ec) != uint64_t(HR_TEX_BYTES) || ec) return false;
        return FileSha(p, job, [&](uint64_t n) {
                   job.Say(got + (checked - got) * double(n) / double(HR_TEX_BYTES), "Checking the hi-res textures");
               }) == HR_TEX_SHA;
    };
    fs::path pack, down = job.dest / "downloads/texture-01.bin", half = job.dest / "downloads/texture-01.bin.part";
    for (const fs::path& p : {job.image.parent_path() / "texture-01.bin", job.dest / "texture-01.bin", down})
        if (pack.empty() && good(p)) pack = p;
    if (job.cancel) return job.Fail(kCancelled);
    if (pack.empty()) {
        fs::create_directories(half.parent_path(), ec);
        std::string url = Env("HR_TEXTURE_URL").empty() ? HR_TEX_URL : Env("HR_TEXTURE_URL");
        long status = 0;
        for (int tries = 0; tries < 4 && !job.cancel; tries++) {
            if (uint64_t have = fs::file_size(half, ec); !ec && have >= uint64_t(HR_TEX_BYTES)) break;
            status = HttpDownload(url, half.string(), [&](uint64_t n) {
                char t[96];
                std::snprintf(t, sizeof(t), "Downloading the hi-res textures: %.0f of %.0f MB", double(n) / 1e6, HR_TEX_BYTES / 1e6);
                job.Say(from + (got - from) * std::min(1.0, double(n) / double(HR_TEX_BYTES)), t);
                return !job.cancel && n <= uint64_t(HR_TEX_BYTES);
            });
            if (status == 200 || status == 206) break;
            for (int i = 0; i < 20 && !job.cancel; i++) usleep(100000);
        }
        if (job.cancel) return job.Fail(kCancelled);
        if (!good(half)) {
            if (job.cancel) return job.Fail(kCancelled);
            if (fs::file_size(half, ec) >= uint64_t(HR_TEX_BYTES) && !ec) fs::remove(half, ec);  // whole, but not the pack
            return job.Fail("The hi-res textures could not be downloaded.");
        }
        fs::rename(half, down, ec);
        pack = down;
    }
    fs::remove_all(stage, ec);
    fs::path packed = stage / "textures/replacement";
    bool ok = Extract(pack, stage, job, checked, to) && (PackComplete(packed, job) || job.Fail("The texture download is damaged."));
    if (ok) {
        if (fs::exists(place, ec)) {  // not the current pack: kept, it may be the player's own
            fs::path keep = job.dest / "textures/replacement.old";
            for (int n = 2; fs::exists(keep, ec); n++) keep = job.dest / ("textures/replacement.old" + std::to_string(n));
            fs::rename(place, keep, ec);
            job.Note("The textures that were there are in " + keep.filename().string() + ".");
        }
        fs::rename(packed, place, ec);
        if (ec) ok = job.Fail("Could not put the textures in place.");
    }
    std::error_code e2;
    fs::remove_all(stage, e2);
    if (ok && pack == down) {
        fs::remove(down, e2);
        fs::remove(down.parent_path(), e2);  // when empty
    }
    return ok;
}

// ---- menu entries

fs::path DataHome() {
    std::string x = Env("XDG_DATA_HOME");
    return !x.empty() && x[0] == '/' ? fs::path(x) : Home() / ".local/share";
}

std::string Escape(const std::string& s) {  // a desktop file's string value
    std::string o;
    for (char c : s) {
        if (c == '\\') o += "\\\\";
        else if (c == '\n') o += "\\n";
        else if (c == '\t') o += "\\t";
        else if (c == '\r') o += "\\r";
        else o += c;
    }
    return o;
}

std::string ExecArg(const std::string& s) {
    std::string o = "\"";
    for (char c : s) {
        if (std::strchr("\\\"`$", c)) o += '\\';
        if (c == '%') o += '%';
        o += c;
    }
    return Escape(o + "\"");
}

bool WriteWhole(const fs::path& to, const std::string& text, mode_t mode) {
    std::error_code ec;
    if (fs::is_symlink(fs::symlink_status(to, ec))) return false;
    fs::path tmp = to;
    tmp += ".new";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f << text;
        f.close();
        if (!f) return false;
    }
    chmod(tmp.c_str(), mode);
    fs::rename(tmp, to, ec);
    return !ec;
}

bool MenuEntries(const fs::path& dest, const fs::path& program) {
    fs::path apps = DataHome() / "applications", icon = DataHome() / "icons" / (std::string(kId) + ".png");
    std::error_code ec;
    fs::create_directories(apps, ec);
    fs::create_directories(icon.parent_path(), ec);
    fs::path exe = fs::read_symlink("/proc/self/exe", ec);
    fs::copy_file(exe.parent_path() / "../.." / (std::string(kId) + ".png"), icon, fs::copy_options::overwrite_existing, ec);
    auto entry = [&](const char* file, const char* name, const char* comment, const char* option) {
        return WriteWhole(apps / file,
                          std::string("[Desktop Entry]\nVersion=1.0\nType=Application\nName=") + name + "\nComment=" + comment +
                              "\nExec=" + ExecArg(program.string()) + " " + option + " " + ExecArg("--data-dir=" + dest.string()) +
                              "\nPath=" + Escape(dest.string()) + "\nIcon=" + Escape(icon.string()) + "\nStartupWMClass=" + kId +
                              "\nTerminal=false\nStartupNotify=false\nCategories=Game;\n",
                          0755);
    };
    bool ok = entry("hunter-redeemer-recomp.desktop", "Hunter: The Reckoning - Redeemer", "Play Hunter: The Reckoning - Redeemer", "--play") &&
              entry("hunter-redeemer-recomp-settings.desktop", "Hunter: Redeemer Settings",
                    "The settings of Hunter: The Reckoning - Redeemer", "--settings");
    RunLines({"update-desktop-database", apps.string()}, nullptr, {});
    if (RunLines({"kbuildsycoca6"}, nullptr, {}) == 127) RunLines({"kbuildsycoca5"}, nullptr, {});
    return ok;
}

// ---- all of it

fs::path Program(const Job& job) { return job.image.parent_path() == job.dest ? job.image : job.dest / kImage; }

bool Install(Job& job) {
    std::error_code ec;
    job.Say(0, "Preparing the folder");
    fs::create_directories(job.dest, ec);
    int lock = open((job.dest / ".setup.lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0644);
    if (lock < 0) return job.Fail("That folder can't be written to. Choose another one.");
    struct Unlock {
        int fd;
        fs::path file;
        ~Unlock() {
            unlink(file.c_str());
            close(fd);
        }
    };
    if (flock(lock, LOCK_EX | LOCK_NB)) {
        close(lock);
        return job.Fail("Setup is already running for that folder.");
    }
    Unlock unlock{lock, job.dest / ".setup.lock"};
    uint64_t need = 100u << 20;
    if (!GameFiles(job.dest)) need += MANIFEST_BYTES;
    bool pack = job.textures && !PackComplete(job.dest / "textures/replacement", job);
    if (pack) need += uint64_t(HR_TEX_BYTES) + uint64_t(HR_TEX_EXTRACTED);
    if (auto space = fs::space(job.dest, ec); !ec && space.available < need) {
        char t[96];
        std::snprintf(t, sizeof(t), "Not enough free space: %.1f GB are needed there.", double(need) / 1e9);
        return job.Fail(t);
    }
    double game_end = pack ? 0.35 : 0.95;
    if (!CopyDisc(job, 0, game_end)) return false;
    if (pack && !Textures(job, game_end, 0.95)) {
        if (job.cancel) return false;
        std::lock_guard l(job.lock);  // the game plays without them
        job.notes.push_back(job.error + " Open Setup again to retry them.");
        job.error.clear();
    }
    if (job.cancel) return job.Fail(kCancelled);
    job.Say(0.96, "Copying the program");
    if (fs::path to = Program(job); to != job.image) {
        fs::path tmp = to;
        tmp += ".new";
        fs::copy_file(job.image, tmp, fs::copy_options::overwrite_existing, ec);
        if (!ec) {
            chmod(tmp.c_str(), 0755);
            fs::rename(tmp, to, ec);  // a running one keeps its own copy
        }
        if (ec) return job.Fail("Could not copy the AppImage to that folder.");
    }
    if (job.menu) {
        job.Say(0.98, "Adding the menu entries");
        if (!MenuEntries(job.dest, Program(job))) job.Note("The menu entries could not be written.");
    }
    job.Say(1, "Done");
    return true;
}

// another start of the AppImage, on its own: this one's mount goes away with it
void Launch(const fs::path& program, const fs::path& dest, const char* option) {
    pid_t pid = fork();
    if (pid) {
        if (pid > 0) waitpid(pid, nullptr, 0);
        return;
    }
    setsid();
    if (fork()) _exit(0);
    for (const char* name : {"APPIMAGE", "APPDIR", "ARGV0", "OWD", "HR_HOME", "HR_APPIMAGE"}) unsetenv(name);
    for (int fd = 3; fd < 1024; fd++) close(fd);
    if (chdir(dest.c_str())) {}
    std::string dir = "--data-dir=" + dest.string();
    execl(program.c_str(), program.c_str(), option, dir.c_str(), nullptr);
    _exit(127);
}

// ---- the window ------------------------------------------------------------------------------------------------------

enum Page { kChoose, kWork, kDone, kSettings };
enum Item { kFolder, kHere, kDisc, kDiscFolder, kTextures, kMenu, kPlay, kConfigure, kOpenFolder };

class Window {
public:
    Job job;
    Page page = kChoose;

    bool Open() {
        SDL_SetHint(SDL_HINT_APP_ID, kId);
        SDL_SetHint(SDL_HINT_APP_NAME, "Hunter: The Reckoning - Redeemer");
        if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
            std::fprintf(stderr, "%s\n", SDL_GetError());
            return false;
        }
        SDL_Rect screen{0, 0, 1280, 720};
        SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &screen);
        int unit = std::clamp(std::min(screen.h * 6 / 100 * 7 / 10, screen.w / 26), 24, 72);
        hui::Panel p = Draw();
        SIZE s = hui::PanelSize(p, unit);
        win_ = SDL_CreateWindow(page == kSettings ? "Hunter: Redeemer Settings" : "Hunter: Redeemer Setup", s.cx, s.cy,
                                SDL_WINDOW_HIGH_PIXEL_DENSITY);
        if (!win_) {
            std::fprintf(stderr, "%s\n", SDL_GetError());
            return false;
        }
        density_ = std::max(0.5f, SDL_GetWindowPixelDensity(win_));
        u_ = std::max(16, int(float(unit) * density_));
        return true;
    }

    // true: PLAY
    bool Loop() {
        Focus();
        for (;;) {
            Paint();
            SDL_Event e;
            bool any = SDL_WaitEventTimeout(&e, page == kWork ? 60 : 200);
            for (; any && !quit_; any = SDL_PollEvent(&e)) Handle(e);
            TakePick();
            if (page == kWork && job.done) Finished();
            if (quit_) {
                if (worker_.joinable()) {
                    job.cancel = true;
                    worker_.join();
                }
                return play_;
            }
        }
    }

private:
    SDL_Window* win_ = nullptr;
    float density_ = 1;
    int u_ = 36;
    int sel_ = 0, btn_ = 0;  // sel_: a row, Rows().size() the buttons, -1 the tabs (settings)
    int tab_ = 0;
    int hover_ = -1;
    bool quit_ = false, play_ = false;
    std::string alert_;
    std::thread worker_;
    hui::Panel drawn_;
    std::vector<uint32_t> px_;
    int stick_ = 0;
    // the desktop's file dialog answers on a thread of its own
    std::mutex pick_lock_;
    bool picking_ = false, picked_ = false;
    int pick_for_ = 0;
    std::string pick_;

    bool Update() const { return GameFiles(job.dest); }

    std::vector<int> Rows() const {
        switch (page) {
            case kChoose: {
                std::vector<int> r = {kFolder};
                if (job.image.parent_path() != job.dest) r.push_back(kHere);
                r.push_back(kDisc);
                r.push_back(kDiscFolder);
                if (kHasTextures) r.push_back(kTextures);
                r.push_back(kMenu);
                return r;
            }
            case kDone: return {kConfigure, kOpenFolder};
            case kSettings: return hui::kPageItems[tab_];
            default: return {};
        }
    }
    std::vector<std::string> Buttons() const {
        switch (page) {
            case kChoose: return {Update() ? "UPDATE" : "INSTALL", "CLOSE"};
            case kWork: return {"CANCEL"};
            case kDone: return {"PLAY", "CLOSE"};
            default: return {"PLAY", "CLOSE"};
        }
    }
    static bool PackIn(const fs::path& dir) {
        std::error_code ec;
        return fs::is_directory(dir / "textures/replacement", ec);
    }
    bool Disabled(int item) const { return page == kSettings && item == hui::kTextures && !PackIn(app::ExeDir()); }

    void Focus() {  // the first thing to do
        btn_ = 0;
        sel_ = page == kSettings ? 0 : page == kChoose && !Update() && job.disc.empty() ? RowOf(kDisc) : int(Rows().size());
    }
    int RowOf(int item) const {
        auto r = Rows();
        return int(std::find(r.begin(), r.end(), item) - r.begin());
    }

    hui::Row MakeRow(int item) const {
        hui::Row r;
        if (page == kSettings) {
            bool tex = PackIn(app::ExeDir());
            r.label = hui::Label(item);
            r.value = hui::Text(item, overlay::Ui(), tex);
            r.arrows = hui::Count(item, tex) > 0;
            r.disabled = Disabled(item);
            return r;
        }
        switch (item) {
            case kFolder: r.label = "Install in"; r.value = Short(job.dest, 34); break;
            case kHere: r.label = "Or in this AppImage's folder"; r.value = Short(job.image.parent_path(), 22); break;
            case kDisc:
            case kDiscFolder: {
                std::error_code ec;
                bool folder = !job.disc.empty() && fs::is_directory(job.disc, ec), mine = !job.disc.empty() && folder == (item == kDiscFolder);
                r.label = item == kDisc ? "Your disc image" : "Or a folder with the disc's files";
                r.value = mine ? Short(job.disc.filename(), item == kDisc ? 32 : 18)
                               : item == kDisc && Update() && job.disc.empty() ? "Already installed" : "Choose";
                break;
            }
            case kTextures:
                r.label = "Hi-res textures";
                r.value = PackIn(job.dest) && !job.textures ? "Installed" : job.textures ? "On" : "Off";
                r.arrows = true;
                break;
            case kMenu: r.label = "Menu entries"; r.value = job.menu ? "On" : "Off"; r.arrows = true; break;
            case kConfigure: r.label = "Settings"; r.value = "Open"; break;
            case kOpenFolder: r.label = "Game folder"; r.value = Short(job.dest, 34); break;
        }
        return r;
    }

    std::string Hint() {
        if (!alert_.empty()) return alert_;
        if (page == kSettings) return "Up/Down choose, Left/Right change, Tab switches tabs. Changes are saved at once.";
        if (page == kWork) return "Your saves and settings are not touched.";
        if (page == kDone) {
            std::string s = "Everything is in that folder: the game, its saves and settings. To remove the game, delete it.";
            std::lock_guard l(job.lock);
            if (!job.notes.empty()) {
                s.clear();
                for (const std::string& n : job.notes) s += (s.empty() ? "" : " ") + n;
            }
            return s;
        }
        auto r = Rows();
        switch (sel_ >= 0 && sel_ < int(r.size()) ? r[size_t(sel_)] : -1) {
            case kFolder: return "The game, its saves and its settings all go in this folder.";
            case kHere: return "Keeps everything where this AppImage is now.";
            case kDisc: return "Your own Xbox disc (USA) as an .iso or .xiso. About 1.9 GB of it is copied.";
            case kDiscFolder: return "A folder that holds default.xbe and the disc's other files.";
            case kTextures: {
                char t[160];
                std::snprintf(t, sizeof(t), "4x textures: a %.1f GB download, %.1f GB on disk. They can be switched off in the game.",
                              HR_TEX_BYTES / 1e9, HR_TEX_EXTRACTED / 1e9);
                return t;
            }
            case kMenu: return "Adds the game and its settings to your applications menu.";
            default:
                return Update() ? "This folder has the game: it gets this version. Saves, settings and game files stay."
                                : "Copies the game files from your disc, and this AppImage beside them.";
        }
    }

    hui::Panel Draw() {
        hui::Panel p;
        p.title = page == kSettings ? "SETTINGS" : "SETUP";
        p.light = SDL_GetSystemTheme() != SDL_SYSTEM_THEME_DARK;  // light unless the desktop says dark
        if (page != kSettings) p.tabs = {page == kChoose ? "INSTALL" : page == kWork ? "INSTALLING" : "READY"};
        p.tab = page == kSettings ? tab_ : 0;
        p.tab_focus = page == kSettings && sel_ < 0;
        p.slots = page == kSettings ? 8 : 7;
        auto rows = Rows();
        for (size_t i = 0; i < rows.size(); i++) {
            hui::Row r = MakeRow(rows[i]);
            r.slot = int(i);
            r.selected = int(i) == sel_;
            p.rows.push_back(r);
        }
        auto names = Buttons();
        for (size_t i = 0; i < names.size(); i++) {
            hui::Button b;
            b.label = names[i];
            b.primary = !i && page != kWork;
            b.focused = sel_ == int(rows.size()) && btn_ == int(i);
            b.hover = hover_ == int(i);
            p.buttons.push_back(b);
        }
        p.hint = Hint();
        p.hint_alert = !alert_.empty();
        if (page == kWork) {
            std::lock_guard l(job.lock);
            hui::Row r;
            r.label = job.cancel ? "Stopping" : job.text;
            char t[16];
            std::snprintf(t, sizeof(t), "%d%%", int(job.part * 100));
            r.value = t;
            r.slot = 2;
            p.rows.push_back(r);
        }
        return p;
    }

    void Paint() {
        hui::Panel p = Draw();
        SIZE s = hui::PanelSize(p, u_);
        int w = int(std::ceil(float(s.cx) / density_)), h = int(std::ceil(float(s.cy) / density_)), ww = 0, wh = 0;
        SDL_GetWindowSize(win_, &ww, &wh);
        if (ww != w || wh != h) SDL_SetWindowSize(win_, w, h);
        SDL_Surface* to = SDL_GetWindowSurface(win_);
        if (!to) {
            static bool told = false;
            if (!told) std::fprintf(stderr, "Setup can't draw its window: %s\n", SDL_GetError());
            told = true;
            return;
        }
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = s.cx;
        bi.bmiHeader.biHeight = -s.cy;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        HDC dc = CreateCompatibleDC(nullptr);
        void* bits = nullptr;
        HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (bm && bits) {
            HGDIOBJ old = SelectObject(dc, bm);
            SetBkMode(dc, TRANSPARENT);
            hui::Surface surface{dc, static_cast<uint32_t*>(bits), int(s.cx), int(s.cy)};
            hui::DrawPanel(surface, p, 0, 0, u_);
            if (page == kWork && !p.rows.empty()) Bar(surface, p.rows[0].rect);
            hui::Opaque(surface, p.rect);
            GdiFlush();
            SDL_Surface* pic = SDL_CreateSurfaceFrom(s.cx, s.cy, SDL_PIXELFORMAT_BGRX32, bits, s.cx * 4);
            SDL_FillSurfaceRect(to, nullptr, 0);
            SDL_Rect at{(to->w - int(s.cx)) / 2, (to->h - int(s.cy)) / 2, s.cx, s.cy};  // a desktop may give it more room
            SDL_BlitSurface(pic, nullptr, to, &at);
            origin_ = {at.x, at.y};
            SDL_DestroySurface(pic);
            SelectObject(dc, old);
            SDL_UpdateWindowSurface(win_);
        }
        if (bm) DeleteObject(bm);
        DeleteDC(dc);
        drawn_ = p;
    }
    POINT origin_{0, 0};
    SDL_FPoint mouse_{-1, -1};
    uint64_t calm_ = 0;  // until then the pointer is only noted

    void Bar(hui::Surface& s, RECT row) {
        double part;
        {
            std::lock_guard l(job.lock);
            part = std::clamp(job.part, 0.0, 1.0);
        }
        int top = row.bottom + u_ / 4, end = row.left + int(double(row.right - row.left) * part);
        for (int y = top; y < std::min(top + u_ / 3, s.h); y++)
            for (int x = row.left; x < std::min(int(row.right), s.w); x++) {
                double t = double(x - row.left) / std::max(1, int(row.right - row.left));
                uint32_t red = 0xFF000000u | uint32_t(110 + 108 * t) << 16 | uint32_t(14 + 46 * t) << 8 | 26;
                s.px[size_t(y) * size_t(s.w) + size_t(x)] = x < end ? red : 0xFF0A1022u;
            }
    }

    // ---- input

    void Move(int dir) {
        int n = int(Rows().size()), lo = page == kSettings ? -1 : 0;
        for (int i = 0; i <= n + 1; i++) {
            sel_ = sel_ + dir;
            if (sel_ > n) sel_ = lo;
            if (sel_ < lo) sel_ = n;
            if (sel_ < 0 || sel_ == n || !Disabled(Rows()[size_t(sel_)])) break;
        }
        alert_.clear();
    }
    void Side(int dir) {
        auto r = Rows();
        if (sel_ < 0) {
            Tab(dir);
        } else if (sel_ == int(r.size())) {
            int n = int(Buttons().size());
            btn_ = (btn_ + dir + n) % n;
        } else if (page == kSettings) {
            if (!Disabled(r[size_t(sel_)])) overlay::Step(r[size_t(sel_)], dir);
        } else if (r[size_t(sel_)] == kTextures || r[size_t(sel_)] == kMenu) {
            Press(r[size_t(sel_)]);
        }
    }
    void Tab(int dir) {
        if (page != kSettings) return;
        tab_ = (tab_ + dir + hui::kPages) % hui::kPages;
        sel_ = std::min(sel_, int(Rows().size()) - 1);
    }
    void Ok() {
        auto r = Rows();
        if (sel_ == int(r.size())) return Button(btn_);
        if (sel_ < 0) return Tab(1);
        if (page == kSettings) return Side(1);
        Press(r[size_t(sel_)]);
    }
    void Back() {
        if (page == kWork) job.cancel = true;
        else quit_ = true;
    }

    void Press(int item) {
        alert_.clear();
        switch (item) {
            case kFolder:
            case kDiscFolder: return Pick(item, true);
            case kDisc: return Pick(item, false);
            case kHere:
                job.dest = job.image.parent_path();
                sel_ = 0;
                break;
            case kTextures: job.textures = !job.textures; break;
            case kMenu: job.menu = !job.menu; break;
            case kConfigure: Launch(Program(job), job.dest, "--settings"); break;
            case kOpenFolder: {
                std::string url = "file://";  // xdg-open's own quoting
                for (char c : job.dest.string()) {
                    char t[8];
                    std::snprintf(t, sizeof(t), std::isalnum(uint8_t(c)) || std::strchr("/-_.~", c) ? "%c" : "%%%02X", uint8_t(c));
                    url += t;
                }
                SDL_OpenURL(url.c_str());
                break;
            }
        }
    }
    void Button(int b) {
        if (page == kWork) {
            job.cancel = true;
        } else if (page == kChoose && b == 0) {
            if (!Update() && job.disc.empty()) {
                alert_ = "Choose your disc image, or the folder with its files, first.";
                sel_ = RowOf(kDisc);
                return;
            }
            alert_.clear();
            page = kWork;
            sel_ = btn_ = 0;
            job.cancel = job.done = false;
            job.error.clear();
            job.notes.clear();
            job.Say(0, "Starting");
            worker_ = std::thread([this] {
                Install(job);
                job.done = true;
            });
        } else {
            play_ = b == 0;
            quit_ = true;
        }
    }
    void Finished() {
        worker_.join();
        job.done = false;
        page = job.error.empty() ? kDone : kChoose;
        alert_ = job.error;
        Focus();
    }

    void Pick(int item, bool folder) {
        {
            std::lock_guard l(pick_lock_);
            if (picking_) return;
            picking_ = true;
            picked_ = false;
            pick_for_ = item;
            pick_.clear();
        }
        static const SDL_DialogFileFilter kinds[] = {{"Xbox disc image", "iso;xiso"}, {"All files", "*"}};
        auto answer = [](void* me, const char* const* files, int) {
            auto* w = static_cast<Window*>(me);
            std::lock_guard l(w->pick_lock_);
            w->pick_ = !files ? "!" : *files ? *files : "";
            w->picked_ = true;
        };
        std::error_code ec;
        fs::path start = item == kFolder ? job.dest : job.image.parent_path();
        while (!fs::is_directory(start, ec) && start.has_relative_path()) start = start.parent_path();
        if (folder) SDL_ShowOpenFolderDialog(answer, this, win_, start.c_str(), false);
        else SDL_ShowOpenFileDialog(answer, this, win_, kinds, 2, start.c_str(), false);
    }
    void TakePick() {
        std::string p;
        int item;
        {
            std::lock_guard l(pick_lock_);
            if (!picked_) return;
            picking_ = picked_ = false;
            p = pick_;
            item = pick_for_;
        }
        if (p == "!") {
            alert_ = "This desktop has no file dialog. Put the disc image beside the AppImage and open it again.";
        } else if (!p.empty() && item == kFolder) {
            fs::path dir = Expand(p);
            std::error_code ec;
            // a folder with other things in it (Games, a drive) gets one for the game
            if (!Installed(dir) && dir != job.image.parent_path() && fs::exists(dir, ec) && !fs::is_empty(dir, ec))
                dir /= "Hunter Redeemer";
            job.dest = dir;
        } else if (!p.empty()) {
            job.disc = p;
        }
        if (!p.empty() && p != "!") Focus();
    }

    void Handle(const SDL_Event& e) {
        if (e.type == SDL_EVENT_QUIT) quit_ = true;
        if (e.type == SDL_EVENT_GAMEPAD_ADDED) SDL_OpenGamepad(e.gdevice.which);
        {
            std::lock_guard l(pick_lock_);
            if (picking_) return;
        }
        switch (e.type) {
            case SDL_EVENT_WINDOW_RESIZED:
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
            case SDL_EVENT_WINDOW_SHOWN:
            case SDL_EVENT_WINDOW_MOUSE_ENTER: calm_ = SDL_GetTicks() + 400; break;
            case SDL_EVENT_KEY_DOWN:
                switch (e.key.key) {
                    case SDLK_UP: Move(-1); break;
                    case SDLK_DOWN: Move(1); break;
                    case SDLK_LEFT: Side(-1); break;
                    case SDLK_RIGHT: Side(1); break;
                    case SDLK_TAB:
                        if (page == kSettings) Tab(e.key.mod & SDL_KMOD_SHIFT ? -1 : 1);
                        else Move(e.key.mod & SDL_KMOD_SHIFT ? -1 : 1);
                        break;
                    case SDLK_RETURN:
                    case SDLK_KP_ENTER:
                    case SDLK_SPACE:
                        if (!e.key.repeat) Ok();
                        break;
                    case SDLK_ESCAPE:
                        if (!e.key.repeat) Back();
                        break;
                    default: break;
                }
                break;
            case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
                switch (e.gbutton.button) {
                    case SDL_GAMEPAD_BUTTON_DPAD_UP: Move(-1); break;
                    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: Move(1); break;
                    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: Side(-1); break;
                    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: Side(1); break;
                    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: Tab(-1); break;
                    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: Tab(1); break;
                    case SDL_GAMEPAD_BUTTON_START:
                    case SDL_GAMEPAD_BUTTON_SOUTH: Ok(); break;
                    case SDL_GAMEPAD_BUTTON_EAST: Back(); break;
                    default: break;
                }
                break;
            case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
                bool x = e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX, y = e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY;
                if (!x && !y) break;
                int v = e.gaxis.value, way = std::abs(v) < 14000 ? 0 : v > 0 ? 1 : -1, id = way ? way + (x ? 10 : 20) : 0;
                if (!id) {
                    if (std::abs(v) < 8000 && (stick_ > 15) == y) stick_ = 0;
                } else if (!stick_) {
                    stick_ = id;
                    x ? Side(way) : Move(way);
                }
                break;
            }
            case SDL_EVENT_MOUSE_MOTION:
            case SDL_EVENT_MOUSE_BUTTON_DOWN: {
                bool click = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
                if (click && e.button.button != SDL_BUTTON_LEFT) break;
                POINT at{LONG((click ? e.button.x : e.motion.x) * density_) - origin_.x,
                         LONG((click ? e.button.y : e.motion.y) * density_) - origin_.y};
                if (!click) {  // a pointer that only rests where the window opened or was resized does not choose
                    float x = e.motion.x, y = e.motion.y;
                    bool still = SDL_GetTicks() < calm_ || mouse_.x < 0 || std::hypot(x - mouse_.x, y - mouse_.y) < 3;
                    if (still && mouse_.x >= 0 && SDL_GetTicks() >= calm_) break;
                    mouse_ = {x, y};
                    if (still) break;
                }
                auto in = [&](const RECT& r) { return at.x >= r.left && at.x < r.right && at.y >= r.top && at.y < r.bottom; };
                hover_ = -1;
                for (size_t i = 0; i < drawn_.buttons.size(); i++)
                    if (in(drawn_.buttons[i].rect)) {
                        hover_ = int(i);
                        if (click) return Button(int(i));
                    }
                if (click && page == kSettings)
                    for (int t = 0; t < hui::kPages; t++)
                        if (in(drawn_.tab_rect[t])) return Tab(t - tab_);
                if (page == kWork) break;
                for (size_t i = 0; i < drawn_.rows.size(); i++)
                    if (in(drawn_.rows[i].rect) && !drawn_.rows[i].disabled) {
                        if (sel_ != int(i)) alert_.clear();
                        sel_ = int(i);
                        if (click) return in(drawn_.rows[i].prev) ? Side(-1) : Ok();
                    }
                break;
            }
            default: break;
        }
    }
};

}  // namespace

int Main(const std::vector<std::string>& args) {
    bool setup = false, play = false, settings = false, textures = false, menu = true;
    std::string dir, install, game;
    for (size_t i = 0; i < args.size(); i++) {
        const std::string& a = args[i];
        auto value = [&](const char* name, std::string& to) {
            size_t n = std::strlen(name);
            if (a.compare(0, n, name)) return;
            if (a.size() > n && a[n] == '=') to = a.substr(n + 1);
            else if (a.size() == n && i + 1 < args.size()) to = args[++i];
        };
        if (a == "--relaunched") return -1;  // HR_HOME came with it
        setup |= a == "--setup";
        play |= a == "--play";
        settings |= a == "--settings";
        textures |= a == "--textures";
        menu &= a != "--no-menu";
        value("--data-dir", dir);
        value("--install", install);
        value("--game", game);
    }
    if (!dir.empty()) setenv("HR_HOME", Expand(dir).c_str(), 1);
    if (settings) {
        app::Load();
        Window w;
        w.page = kSettings;
        w.job.dest = app::ExeDir();
        if (!w.Open()) return 1;
        bool go = w.Loop();
        SDL_Quit();
        return go ? -1 : 0;
    }
    if (play) return -1;
    std::string image = Env("HR_APPIMAGE");
    if (image.empty()) {
        if (!setup && install.empty()) return -1;
        std::fprintf(stderr, "Setup is part of the AppImage: open that file itself.\n");
        return 1;
    }
    std::error_code ec;
    fs::path self = fs::canonical(image, ec);
    if (ec) self = image;
    if (!install.empty()) {
        Job job;
        job.image = self;
        job.dest = Expand(install);
        if (!game.empty()) job.disc = Expand(game);
        job.textures = textures && kHasTextures;
        job.menu = menu;
        std::thread work([&] {
            Install(job);
            job.done = true;
        });
        std::string last;
        for (bool end = false; !end;) {
            end = job.done;
            {
                std::lock_guard l(job.lock);
                char t[256];
                std::snprintf(t, sizeof(t), "progress %.2f %s", job.part, job.text.c_str());
                if (last != t) std::printf("%s\n", t);
                last = t;
            }
            std::fflush(stdout);
            if (!end) usleep(100000);
        }
        work.join();
        for (const std::string& n : job.notes) std::printf("note: %s\n", n.c_str());
        std::printf("%s\n", job.error.empty() ? "installed" : job.error.c_str());
        return job.error.empty() ? 0 : 1;
    }
    fs::path own = dir.empty() ? self.parent_path() : Expand(dir);
    if (!setup && Installed(own)) return -1;

    Window w;
    w.job.image = self;
    w.job.dest = setup && (Installed(own) || !dir.empty()) ? own : Home() / "Games/Hunter Redeemer";
    for (auto& e : fs::directory_iterator(self.parent_path(), ec)) {  // the only disc image beside it is the likely one
        std::string x = e.path().extension().string();
        std::transform(x.begin(), x.end(), x.begin(), [](char c) { return char(std::tolower(uint8_t(c))); });
        if ((x == ".iso" || x == ".xiso") && !GameFiles(w.job.dest)) {
            if (!w.job.disc.empty()) {
                w.job.disc.clear();
                break;
            }
            w.job.disc = e.path();
        }
    }
    if (!w.Open()) return 1;
    bool go = w.Loop();
    SDL_Quit();
    if (go) Launch(Program(w.job), w.job.dest, "--play");
    return 0;
}

}  // namespace setup
#endif
