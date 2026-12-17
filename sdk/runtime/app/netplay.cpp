// Online play, see netplay.h
#include "app/netplay.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "app/app.h"
#include "app/memcard.h"
#include "app/chatq.h"
#include "app/lobby.h"
#include "core/log.h"
#include "gpu/backend.h"
#include "kernel/kernel.h"

#pragma comment(lib, "ws2_32.lib")

namespace netplay {
namespace {

constexpr uint32_t kMagic = 0x504E5248;  // "HRNP"
constexpr uint8_t kVersion = 1;
constexpr int kRing = 1024;
constexpr int kPorts = 4;
constexpr int kPad = 19;       // connected, buttons, 8 analog buttons, 4 stick axes
constexpr int kMaxSend = 32;   // frames of a port per packet
constexpr int kMaxPeers = 3;   // the host and up to 3 guests
constexpr uint32_t kGiveUpMs = 30000;
constexpr uint32_t kConnectMs = 120000;

enum Type : uint8_t { kHello = 1, kHelloAck, kJoin, kWelcome, kInput, kBye, kLeft, kSaveReq, kSaveData, kSaveDone, kChat, kChatAck };
constexpr int kChunk = 1024;     // bytes of a save file per packet
constexpr int kWindow = 64;      // save chunks asked for at once
constexpr uint32_t kManifest = 0xFFFFFFFFu;
constexpr uint32_t kCardBase = 0xFFFFFF00u;  // + port: that player's memory unit (memcard::Pack), asked like a save file
bool IsCard(uint32_t file) { return file >= kCardBase && file < kCardBase + 4; }
enum class Mode { Off, Host, Join };

struct Peer {
    sockaddr_in addr{};
    bool have = false;      // address known
    bool joined = false;    // host: kJoin came
    int slot = 0;           // 1..3, the guest's number (the host is 0)
    int players = 1;        // its controllers that play
    unsigned mask = 0;      // the game ports whose input comes from it
    int rtt = 0;
    bool gone = false;
    uint32_t contig = 0;    // we have its ports' input up to here
    uint32_t ack = 0;       // it has all we send it up to here
    uint32_t latest = 0;    // its newest frame of its own input
    uint32_t heard = 0;     // when it last sent anything (ms)
    uint64_t rhash[256] = {};
    uint32_t rhf[256] = {};
    char name[33] = {};
    bool saves_done = false;  // host: it has our saves
    chatq::Chan ch;           // the chat to it
};

// the host's save folder, file by file (the hdd folder: E:, the Z: cache, ...)
struct SaveFile {
    std::string path;  // relative, with /
    uint64_t size = 0, hash = 0;
    bool dir = false;
};

struct State {
    Mode mode = Mode::Off;
    int D = 2;
    int players = 1;          // this PC's
    int guests = 1;           // host: how many to wait for
    unsigned local = 0, remote = 0;
    uint32_t session = 0;
    uint64_t build = 0;
    int slot = 0;
    std::atomic<bool> connected{false}, gone{false}, desync{false};
    uint32_t frame = 0;
    std::mutex m;
    std::condition_variable wake;
    uint8_t in[kRing][kPorts][kPad] = {};
    uint32_t tag[kRing][kPorts] = {};
    uint64_t lhash[256] = {};
    uint32_t lhf[256] = {};
    uint32_t last_hframe = 0;
    uint64_t last_hash = 0;
    Peer pr[kMaxPeers];
    int npr = 0;
    SOCKET sock = INVALID_SOCKET;
    int rtt = 0;
    uint32_t bad_since = 0, blips = 0, compared = 0;
    char name[33] = {};
    char status[160] = {};
    std::atomic<int> wait_port{-1};
    sockaddr_in poke[kMaxPeers]{};  // host: HR_NETPLAY_PEER, sent to until the guests come (opens the firewall)
    int npoke = 0;
    char pname[kPorts][33] = {};    // each game port's player
    uint32_t wait_since = 0;        // the game thread has waited for a player since (ms), 0 not waiting
    // the minute's summary, logged with the hash count every 3600 frames (game thread): the time waited for each
    // port's player and the waits over 100 ms, and this PC's slow frames (over 50 ms of its own work)
    uint32_t min_wait_ms[kPorts] = {}, min_waits[kPorts] = {};
    uint32_t min_slow = 0, min_slow_ms = 0;
    uint32_t work_from = 0;  // the last frame's wait ended (ms), 0 none yet
    // the saves: the host's are everyone's (each PC's own saves would part the games at once)
    std::filesystem::path data_dir, online_dir;
    std::vector<SaveFile> files;    // host
    std::vector<uint8_t> manifest;  // host: the list as sent
    std::atomic<bool> manifest_ready{false};  // host: manifest is complete (until then no list is served)
    FILE* srv_f = nullptr;          // host, network thread: the file being sent
    uint32_t srv_file = kManifest;
    uint32_t dl_file = kManifest - 1;  // guest: the file coming in
    bool dl_sized = false;
    std::vector<uint8_t> dl, dl_got;
    uint32_t dl_left = 0;
    std::atomic<bool> receiving{false}, saves_in{false}, got_input{false};
    std::atomic<int> save_done{0}, save_total{0};
    // the memory units: each player's own, the others' copied into cards_dir (<hdd>_cards\<port + 1>)
    std::filesystem::path cards_dir;
    std::vector<uint8_t> card[kPorts];       // as sent; a guest has only its own
    bool card_ok[kPorts] = {};               // a card in that port's controller
    std::atomic<bool> cards_ready{false};    // card[] may be served (host: all in; guest: its own packed)
    std::atomic<bool> cards_done{false};     // the cards were passed round: CardFolder answers from card_ok
};

State* g = nullptr;

uint32_t Ms() {
    using namespace std::chrono;
    static const auto t0 = steady_clock::now();
    return uint32_t(duration_cast<milliseconds>(steady_clock::now() - t0).count()) + 1;
}

void Put32(uint8_t* p, uint32_t v) { std::memcpy(p, &v, 4); }
void Put64(uint8_t* p, uint64_t v) { std::memcpy(p, &v, 8); }
uint32_t Get32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}
uint64_t Get64(const uint8_t* p) {
    uint64_t v;
    std::memcpy(&v, p, 8);
    return v;
}
int Popc(unsigned m) {
    int n = 0;
    for (; m; m &= m - 1) n++;
    return n;
}
int Ctz(unsigned m) {
    for (int i = 0; i < 32; i++)
        if (m & (1u << i)) return i;
    return 0;
}

void Pack(const input::Pad& p, uint8_t* b) {
    b[0] = p.connected;
    std::memcpy(b + 1, &p.buttons, 2);
    std::memcpy(b + 3, p.analog, 8);
    int16_t s[4] = {p.lx, p.ly, p.rx, p.ry};
    std::memcpy(b + 11, s, 8);
}

// byte 0: bit 0 connected; on the host's first port (0) bits 1-2 also carry its camera frame class (CameraWideClass)
void Unpack(const uint8_t* b, input::Pad& p) {
    p.connected = (b[0] & 1) != 0;
    std::memcpy(&p.buttons, b + 1, 2);
    std::memcpy(p.analog, b + 3, 8);
    int16_t s[4];
    std::memcpy(s, b + 11, 8);
    p.lx = s[0], p.ly = s[1], p.rx = s[2], p.ry = s[3];
}

// a player who stands still: still there (the game keeps their character), nothing pressed
void Idle(uint8_t* b) {
    std::memset(b, 0, kPad);
    b[0] = 1;
}

// the executable: two PCs play together only on the same build
uint64_t BuildId() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    uint64_t h = 0xCBF29CE484222325ull;
    if (FILE* f = _wfopen(path, L"rb")) {
        static uint8_t buf[1 << 16];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
            for (size_t i = 0; i < n; i++) h = (h ^ buf[i]) * 0x100000001B3ull;
        std::fclose(f);
    }
    return h;
}

void SendTo(int pi, const uint8_t* b, int n) {
    if (g->sock == INVALID_SOCKET || pi < 0 || pi >= g->npr || !g->pr[pi].have) return;
    sendto(g->sock, reinterpret_cast<const char*>(b), n, 0, reinterpret_cast<const sockaddr*>(&g->pr[pi].addr),
           sizeof(g->pr[pi].addr));
}

void SendAll(const uint8_t* b, int n) {
    for (int i = 0; i < g->npr; i++)
        if (!g->pr[i].gone) SendTo(i, b, n);
}

void Header(uint8_t* b, Type t) {
    Put32(b, kMagic);
    b[4] = t;
    b[5] = kVersion;
    b[6] = uint8_t(g->slot);
    b[7] = 0;
    Put32(b + 8, g->session);
}

unsigned Used() { return g->local | g->remote; }

// the peer a packet came from: a guest by its slot (host), the host (guest)
int PeerOf(const uint8_t* b) {
    if (g->mode == Mode::Join) return g->npr ? 0 : -1;
    for (int i = 0; i < g->npr; i++)
        if (g->pr[i].slot == b[6]) return i;
    return -1;
}

// the newest frame from `from` on that has every port of mask, under g->m
uint32_t Contig(uint32_t from, unsigned mask) {
    for (;;) {
        uint32_t nf = from + 1;
        for (int p = 0; p < kPorts; p++)
            if ((mask & (1u << p)) && g->tag[nf % kRing][p] != nf) return from;
        from = nf;
    }
}

// kInput: [12] newest frame of our own input, [16] we have this peer's up to here, [20] hash frame, [24] hash,
// [32] blocks, then each: port, first frame, count, count x kPad bytes. The host sends a guest every port but its
// own; a guest sends its own.
void SendInputTo(int pi) {
    uint8_t b[64 + kPorts * (6 + kMaxSend * kPad)];
    Peer& r = g->pr[pi];
    if (r.gone || !r.have) return;
    uint32_t latest = g->frame + uint32_t(g->D);
    unsigned send = g->mode == Mode::Host ? Used() & ~r.mask : g->local;
    int len = 33, nb = 0;
    Header(b, kInput);
    {
        std::lock_guard<std::mutex> l(g->m);
        Put32(b + 12, latest);
        Put32(b + 16, r.contig);
        Put32(b + 20, g->last_hframe);
        Put64(b + 24, g->last_hash);
        for (int p = 0; p < kPorts; p++) {
            if (!(send & (1u << p))) continue;
            uint32_t first = r.ack + 1;
            uint32_t last = (g->local & (1u << p)) ? latest : Contig(r.ack, 1u << p);
            if (first < 1) first = 1;
            if (last + 1 > first + kMaxSend) first = last + 1 - kMaxSend;
            uint32_t n = last >= first ? last - first + 1 : 0;
            b[len] = uint8_t(p);
            Put32(b + len + 1, first);
            b[len + 5] = uint8_t(n);
            len += 6;
            for (uint32_t f = first; f < first + n; f++) {
                std::memcpy(b + len, g->in[f % kRing][p], kPad);
                len += kPad;
            }
            nb++;
        }
    }
    b[32] = uint8_t(nb);
    SendTo(pi, b, len);
}

void SendInput() {
    for (int i = 0; i < g->npr; i++) SendInputTo(i);
}

// A mismatch that clears within half a second is a blip; one that lasts is the games parting ways. Under g->m.
void CheckHash(int pi, uint32_t f) {
    int i = f & 255;
    Peer& r = g->pr[pi];
    if (g->desync || g->lhf[i] != f || r.rhf[i] != f) return;
    r.rhf[i] = 0;
    g->compared++;
    if (g->lhash[i] == r.rhash[i]) {
        if (g->bad_since) {
            g->blips++;
            LOGR("netplay: hash blip at frame %u, back in step at %u (%u so far)", g->bad_since, f, g->blips);
        }
        g->bad_since = 0;
        return;
    }
    if (!g->bad_since) g->bad_since = f;
    else if (f - g->bad_since >= 30) {
        g->desync = true;
        LOGR("netplay: OUT OF SYNC with %s since frame %u (frame %u: here %016llX, there %016llX)",
             g->mode == Mode::Host ? "a guest" : "the host", g->bad_since, f, (unsigned long long)g->lhash[i],
             (unsigned long long)r.rhash[i]);
    }
}

void GotInput(int pi, const uint8_t* b, int n) {
    if (n < 33) return;
    Peer& r = g->pr[pi];
    uint32_t latest = Get32(b + 12), ack = Get32(b + 16), hf = Get32(b + 20);
    uint64_t h = Get64(b + 24);
    int nb = b[32], off = 33;
    bool fresh = false;
    {
        std::lock_guard<std::mutex> l(g->m);
        for (int k = 0; k < nb; k++) {
            if (off + 6 > n) break;
            int p = b[off];
            uint32_t first = Get32(b + off + 1), cnt = b[off + 5];
            off += 6;
            if (off + int(cnt) * kPad > n || p >= kPorts) break;
            if (r.mask & (1u << p))  // only what this peer may send: a guest its own ports, the host the others
                for (uint32_t f = first; f < first + cnt; f++)
                    if (f + kRing / 2 > g->frame && g->tag[f % kRing][p] != f) {
                        std::memcpy(g->in[f % kRing][p], b + off + (f - first) * kPad, kPad);
                        g->tag[f % kRing][p] = f;
                        fresh = true;
                    }
            off += int(cnt) * kPad;
        }
        r.contig = Contig(r.contig, r.mask);
        if (latest > r.latest) r.latest = latest;
        if (ack > r.ack) r.ack = ack;
        if (hf) {
            r.rhf[hf & 255] = hf;
            r.rhash[hf & 255] = h;
            CheckHash(pi, hf);
        }
    }
    g->wake.notify_all();
    // The host passes a guest's new input straight on to the other guests. Left to the host's next frame (or its
    // 16 ms resend), it reached them up to a frame late, and with 3 or 4 PCs everyone kept waiting on everyone.
    if (fresh && g->mode == Mode::Host)
        for (int i = 0; i < g->npr; i++)
            if (i != pi) SendInputTo(i);
}

// frames 1..D: everyone in the game, nothing pressed
void Prefill() {
    std::lock_guard<std::mutex> l(g->m);
    for (uint32_t f = 1; f <= uint32_t(g->D); f++)
        for (int p = 0; p < kPorts; p++) {
            if (Used() & (1u << p)) Idle(g->in[f][p]);
            else std::memset(g->in[f][p], 0, kPad);
            g->tag[f][p] = f;
        }
    for (int i = 0; i < g->npr; i++) g->pr[i].contig = uint32_t(g->D);
}

void Welcome(int pi) {
    uint8_t h[20];
    Header(h, kWelcome);
    h[12] = uint8_t(g->D);
    h[13] = uint8_t(Used());
    h[14] = uint8_t(g->pr[pi].mask);
    h[15] = uint8_t(app::g_online_wide.load());
    float f = app::g_online_factor.load();
    std::memcpy(h + 16, &f, 4);
    uint8_t w[20 + kPorts * 32] = {};
    std::memcpy(w, h, 20);
    for (int p = 0; p < kPorts; p++) std::memcpy(w + 20 + p * 32, g->pname[p], std::strlen(g->pname[p]));
    SendTo(pi, w, sizeof(w));
}

// the host, once every guest has come (or the wait is over): the ports, the input delay, the session
void HostStart() {
    int worst = 0, n = 0;
    unsigned next = g->local;
    for (int i = 0; i < g->npr; i++) {
        Peer& r = g->pr[i];
        if (!r.joined) {
            r.gone = true;
            continue;
        }
        n++;
        if (r.rtt > worst) worst = r.rtt;
        r.mask = 0;
        for (int k = 0; k < r.players; k++) {
            int p = Ctz(~next & 0xF);
            if (next & (1u << p) || p >= kPorts) break;
            next |= 1u << p;
            r.mask |= 1u << p;
        }
        g->remote |= r.mask;
    }
    // one guest: half its round trip; more: a guest's input reaches another through the host, two one-way trips
    int need = ((n > 1 ? worst : worst / 2) + 16) / 17 + 1;
    if (need > g->D) g->D = need;
    if (g->D > 30) g->D = 30;
    g->rtt = worst;
    g->session = uint32_t(GetTickCount64()) * 2654435761u | 1u;
    // the players' names, one per port: "sam", "sam 2", ...
    auto name_ports = [](unsigned mask, const char* who) {
        for (int p = 0, k = 0; p < kPorts; p++)
            if (mask & (1u << p)) {
                k++;
                if (k == 1) std::snprintf(g->pname[p], 33, "%.32s", who);
                else std::snprintf(g->pname[p], 33, "%.28s %d", who, k);
            }
    };
    name_ports(g->local, g->name);
    for (int i = 0; i < g->npr; i++) name_ports(g->pr[i].mask, g->pr[i].name);
    Prefill();
    LOGR("netplay: %d guest%s in: slowest round trip %d ms, input delay %d frames, ports %X (ours %X), session %08X", n,
         n == 1 ? "" : "s", worst, g->D, Used(), g->local, g->session);
    g->connected = true;
    for (int i = 0; i < g->npr; i++)
        if (g->pr[i].joined) Welcome(i);
    g->wake.notify_all();
}

void Drop(int pi, const char* why) {
    Peer& r = g->pr[pi];
    if (r.gone) return;
    r.gone = true;
    LOGR("netplay: %s %s (%s)", g->mode == Mode::Host ? "a guest" : "the host", why, r.name);
    lobby::AddLine(2, "", std::string(r.name) + (g->mode == Mode::Host ? " " : " (the host) ") + why, true);
    uint8_t h[16];
    if (g->mode == Mode::Host) {
        Header(h, kBye);
        for (int i = 0; i < 3; i++) SendTo(pi, h, 12);
        Header(h, kLeft);
        h[12] = uint8_t(r.mask);
        for (int i = 0; i < 3; i++) SendAll(h, 13);
    }
    int left = 0;
    for (int i = 0; i < g->npr; i++)
        if (!g->pr[i].gone) left++;
    if (!left) g->gone = true;
    g->wake.notify_all();
}

// --- the saves -------------------------------------------------------------------------------------------------------
// The host's save folder is everyone's: a guest plays on a copy of it (<hdd>_online, made fresh each time; its own
// saves are never touched) and the game boots once every guest has it. A guest takes the files it has already (the
// same size and hash) from its own folder and asks the host for the rest, kChunk bytes a packet, kWindow at once.

uint64_t HashFile(const std::filesystem::path& p) {
    uint64_t h = 0xCBF29CE484222325ull;
    if (FILE* f = _wfopen(p.c_str(), L"rb")) {
        static thread_local std::vector<uint8_t> buf(1 << 16);
        size_t n;
        while ((n = std::fread(buf.data(), 1, buf.size(), f)) > 0)
            for (size_t i = 0; i < n; i++) h = (h ^ buf[i]) * 0x100000001B3ull;
        std::fclose(f);
    }
    return h;
}

// host: the list of its save folder, sorted, as sent: [count 4] then each [len 2][path][size 8][hash 8] (size ~0: a folder)
void MakeManifest() {
    namespace fs = std::filesystem;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(g->data_dir, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        SaveFile f;
        f.path = fs::relative(it->path(), g->data_dir, ec).generic_string();
        if (ec || f.path.empty() || f.path.size() > 400) continue;
        if (f.path == "MU" || f.path.rfind("MU/", 0) == 0) continue;  // the memory units travel apart (memcard.h)
        f.dir = it->is_directory(ec);
        if (!f.dir) {
            f.size = it->file_size(ec);
            f.hash = HashFile(it->path());
        }
        g->files.push_back(f);
    }
    std::sort(g->files.begin(), g->files.end(), [](const SaveFile& a, const SaveFile& b) { return a.path < b.path; });
    auto& m = g->manifest;
    m.resize(4);
    Put32(m.data(), uint32_t(g->files.size()));
    uint64_t bytes = 0;
    for (const SaveFile& f : g->files) {
        size_t at = m.size();
        m.resize(at + 2 + f.path.size() + 16);
        uint16_t len = uint16_t(f.path.size());
        std::memcpy(&m[at], &len, 2);
        std::memcpy(&m[at + 2], f.path.data(), len);
        Put64(&m[at + 2 + len], f.dir ? ~0ull : f.size);
        Put64(&m[at + 10 + len], f.hash);
        bytes += f.size;
    }
    LOGR("netplay: our saves for the guests: %zu files and folders, %llu KB", g->files.size(),
         (unsigned long long)(bytes / 1024));
    g->manifest_ready.store(true, std::memory_order_release);
}

// host, network thread: chunk c of file (kManifest: the list)
void ServeSave(int pi, uint32_t file, uint32_t c) {
    uint8_t b[28 + kChunk];
    uint64_t total = 0, off = uint64_t(c) * kChunk;
    int len = 0;
    if (IsCard(file)) {
        // ours (a guest's, to the host) or anyone's once the host has them all; an empty one: no card
        int p = int(file - kCardBase);
        if (!g->cards_ready.load(std::memory_order_acquire)) return;
        if (g->mode == Mode::Join && !(g->local & (1u << p))) return;
        total = g->card[p].size();
        if (off < total) {
            len = int(std::min<uint64_t>(kChunk, total - off));
            std::memcpy(b + 28, g->card[p].data() + off, size_t(len));
        }
    } else if (file == kManifest) {
        // not built yet: no answer, the guest asks again (an empty list would send it off on its own saves)
        if (!g->manifest_ready.load(std::memory_order_acquire)) return;
        total = g->manifest.size();
        if (off < total) {
            len = int(std::min<uint64_t>(kChunk, total - off));
            std::memcpy(b + 28, g->manifest.data() + off, size_t(len));
        }
    } else if (file < g->files.size() && !g->files[file].dir) {
        total = g->files[file].size;
        if (off < total) {
            if (g->srv_file != file) {
                if (g->srv_f) std::fclose(g->srv_f);
                g->srv_f = _wfopen((g->data_dir / std::filesystem::u8path(g->files[file].path)).c_str(), L"rb");
                g->srv_file = file;
            }
            if (!g->srv_f || _fseeki64(g->srv_f, int64_t(off), SEEK_SET) != 0) return;
            len = int(std::fread(b + 28, 1, size_t(std::min<uint64_t>(kChunk, total - off)), g->srv_f));
        }
    } else {
        return;
    }
    if (off >= total && total) return;
    Header(b, kSaveData);
    Put32(b + 12, file);
    Put32(b + 16, c);
    Put64(b + 20, total);
    SendTo(pi, b, 28 + len);
}

// guest, network thread: a chunk came
void GotSave(uint32_t file, uint32_t c, uint64_t total, const uint8_t* d, int len) {
    std::lock_guard<std::mutex> l(g->m);
    if (file != g->dl_file) return;
    if (!g->dl_sized) {
        if (total > (1ull << 31)) return;
        size_t chunks = size_t((total + kChunk - 1) / kChunk);
        g->dl.assign(size_t(total), 0);
        g->dl_got.assign(chunks, 0);
        g->dl_left = uint32_t(chunks);
        g->dl_sized = true;
    }
    if (c >= g->dl_got.size() || g->dl_got[c]) return;
    uint64_t off = uint64_t(c) * kChunk;
    if (len != int(std::min<uint64_t>(kChunk, g->dl.size() - off))) return;
    std::memcpy(g->dl.data() + off, d, size_t(len));
    g->dl_got[c] = 1;
    g->dl_left--;
    if (!g->dl_left) g->wake.notify_all();
}

void Pump() {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

// main thread: one file from a peer (a guest: the host); false if it is gone
bool Download(uint32_t file, uint64_t size, std::vector<uint8_t>& out, int from = 0) {
    {
        std::lock_guard<std::mutex> l(g->m);
        g->dl_file = file;
        g->dl_sized = false;
        if (size != ~0ull) {
            size_t chunks = size_t((size + kChunk - 1) / kChunk);
            g->dl.assign(size_t(size), 0);
            g->dl_got.assign(chunks, 0);
            g->dl_left = uint32_t(chunks);
            g->dl_sized = true;
        }
    }
    std::vector<uint32_t> sent;
    size_t lo = 0;
    for (;;) {
        uint32_t now = Ms();
        {
            std::unique_lock<std::mutex> l(g->m);
            if (g->dl_sized && !g->dl_left) {
                out.swap(g->dl);
                g->dl_file = kManifest - 1;
                return true;
            }
            size_t chunks = g->dl_sized ? g->dl_got.size() : 1;
            sent.resize(chunks, 0);
            while (lo < chunks && g->dl_sized && g->dl_got[lo]) lo++;
            int flying = 0;
            for (size_t c = lo; c < chunks && flying < kWindow; c++) {
                if (g->dl_sized && g->dl_got[c]) continue;
                if (sent[c] && now - sent[c] < 300) {
                    flying++;
                    continue;
                }
                uint8_t h[20];
                Header(h, kSaveReq);
                Put32(h + 12, file);
                Put32(h + 16, uint32_t(c));
                SendTo(from, h, 20);
                sent[c] = now;
                flying++;
            }
            g->wake.wait_for(l, std::chrono::milliseconds(3));
        }
        Pump();
        if (g->pr[from].gone || int32_t(Ms() - g->pr[from].heard) > int32_t(kGiveUpMs)) return false;
    }
}

bool SafePath(const std::string& p) {
    if (p.empty() || p[0] == '/' || p.find(':') != std::string::npos || p.find('\\') != std::string::npos) return false;
    size_t at = 0;
    while (at <= p.size()) {
        size_t e = p.find('/', at);
        std::string part = p.substr(at, e == std::string::npos ? std::string::npos : e - at);
        if (part.empty() || part == "." || part == "..") return false;
        if (e == std::string::npos) break;
        at = e + 1;
    }
    return true;
}

// guest, main thread, once in: the host's saves into the online folder
void ReceiveSaves() {
    namespace fs = std::filesystem;
    g->receiving = true;
    uint32_t t0 = Ms();
    std::vector<uint8_t> m;
    if (!Download(kManifest, ~0ull, m) || m.size() < 4) {
        LOGR("netplay: the host's saves did not come: playing on our own (the games may part ways)");
        g->receiving = false;
        return;
    }
    uint32_t count = Get32(m.data());
    std::vector<SaveFile> list;
    size_t at = 4;
    for (uint32_t i = 0; i < count && at + 2 <= m.size(); i++) {
        uint16_t len;
        std::memcpy(&len, &m[at], 2);
        if (at + 2 + len + 16 > m.size()) break;
        SaveFile f;
        f.path.assign(reinterpret_cast<const char*>(&m[at + 2]), len);
        uint64_t size = Get64(&m[at + 2 + len]);
        f.dir = size == ~0ull;
        f.size = f.dir ? 0 : size;
        f.hash = Get64(&m[at + 10 + len]);
        at += 2 + len + 16;
        list.push_back(f);
    }
    std::error_code ec;
    fs::remove_all(g->online_dir, ec);
    fs::create_directories(g->online_dir, ec);
    g->save_total = int(list.size());
    uint64_t fetched = 0, kept = 0;
    int nfetched = 0;
    for (uint32_t i = 0; i < list.size(); i++) {
        const SaveFile& f = list[i];
        g->save_done = int(i);
        Pump();
        if (!SafePath(f.path)) continue;
        fs::path to = g->online_dir / fs::u8path(f.path);
        if (f.dir) {
            fs::create_directories(to, ec);
            continue;
        }
        fs::create_directories(to.parent_path(), ec);
        fs::path mine = g->data_dir / fs::u8path(f.path);
        if (fs::is_regular_file(mine, ec) && fs::file_size(mine, ec) == f.size && HashFile(mine) == f.hash &&
            fs::copy_file(mine, to, fs::copy_options::overwrite_existing, ec)) {
            kept += f.size;
            continue;
        }
        std::vector<uint8_t> data;
        if (f.size && !Download(i, f.size, data)) {
            LOGR("netplay: the host left while sending its saves");
            g->receiving = false;
            return;
        }
        if (FILE* o = _wfopen(to.c_str(), L"wb")) {
            if (!data.empty()) std::fwrite(data.data(), 1, data.size(), o);
            std::fclose(o);
        }
        fetched += f.size;
        nfetched++;
    }
    g->save_done = g->save_total.load();
    LOGR("netplay: the host's saves are in (%u ms): %d files, %llu KB from the host, %llu KB we had", Ms() - t0,
         nfetched, (unsigned long long)(fetched / 1024), (unsigned long long)(kept / 1024));
    g->saves_in = true;
    g->receiving = false;
}

// --- the chat in the online game ------------------------------------------------------------------------------------
// The lobby's lines, on the game's socket: each line goes one at a time per PC, resent every 250 ms until
// acknowledged. Guests send to the host, which passes each line on to the other guests. The lockstep never sees it.

void ChatTick() {
    std::lock_guard<std::mutex> l(g->m);
    for (int i = 0; i < g->npr; i++) {
        Peer& r = g->pr[i];
        if (r.gone || !r.ch.n || Ms() - r.ch.last < 250) continue;
        uint8_t b[12 + 40 + chatq::kMax];
        Header(b, kChat);
        int len = r.ch.Pack(b + 12);
        SendTo(i, b, 12 + len);
        r.ch.last = Ms();
    }
}

void GotChat(int pi, const uint8_t* d, int n) {
    char name[33], text[chatq::kMax + 1];
    uint32_t seq;
    std::memcpy(&seq, d, 4);
    bool fresh;
    {
        std::lock_guard<std::mutex> l(g->m);
        Peer& r = g->pr[pi];
        fresh = r.ch.Take(d, n, name, text);
        if (fresh && g->mode == Mode::Host) {
            std::snprintf(name, sizeof(name), "%s", r.name);  // a guest speaks for itself only
            for (int i = 0; i < g->npr; i++)
                if (i != pi && !g->pr[i].gone) g->pr[i].ch.Push(name, text);
        }
        if (seq <= r.ch.in_seq) {
            uint8_t a[16];
            Header(a, kChatAck);
            Put32(a + 12, seq);
            SendTo(pi, a, 16);
        }
    }
    if (fresh) lobby::AddLine(0, name, text);
}

void Thread() {
    uint8_t b[2048];
    uint32_t rtts[8];
    int nrtt = 0;
    uint32_t last_hello = 0, last_input = 0, last_done = 0;
    for (;;) {
        if (g->mode == Mode::Host && g->npoke && !g->connected && Ms() - last_hello >= 100) {
            uint8_t h[12];
            last_hello = Ms();
            Header(h, Type(0));  // ignored by the guest: only opens the way for its packets
            for (int i = 0; i < g->npoke; i++)
                sendto(g->sock, reinterpret_cast<const char*>(h), 12, 0,
                       reinterpret_cast<const sockaddr*>(&g->poke[i]), sizeof(g->poke[i]));
        }
        if (g->mode == Mode::Join && !g->connected && Ms() - last_hello >= 50) {
            uint8_t h[64];
            last_hello = Ms();
            if (nrtt < 8) {
                Header(h, kHello);
                Put64(h + 12, g->build);
                Put32(h + 20, last_hello);
                SendAll(h, 24);
            } else {
                for (int i = 0; i < 8; i++)
                    for (int j = i + 1; j < 8; j++)
                        if (rtts[j] < rtts[i]) std::swap(rtts[i], rtts[j]);
                g->rtt = int(rtts[4]);
                Header(h, kJoin);
                Put32(h + 12, rtts[4]);
                h[16] = uint8_t(g->players);
                std::memcpy(h + 17, g->name, 32);
                SendAll(h, 49);
            }
        }
        // keep the input flowing while the game thread is busy (loading) so the others' acks move on
        if (g->connected && Ms() - last_input >= 30) {
            last_input = Ms();
            SendInput();
        }
        if (g->connected && !g->gone) {
            ChatTick();
            if (g->mode == Mode::Join && g->saves_in && g->pr[0].latest <= uint32_t(g->D) && Ms() - last_done >= 200) {
                last_done = Ms();
                uint8_t h[12];
                Header(h, kSaveDone);
                SendAll(h, 12);
            }
            for (int i = 0; i < g->npr; i++) {
                Peer& r = g->pr[i];
                if (!r.gone && r.heard && int32_t(Ms() - r.heard) > int32_t(kGiveUpMs)) Drop(i, "went quiet");
            }
        }
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(g->sock, &rd);
        timeval tv{0, 20000};
        if (select(0, &rd, nullptr, nullptr, &tv) <= 0) continue;
        for (;;) {
            sockaddr_in from{};
            int fl = sizeof(from);
            int n = recvfrom(g->sock, reinterpret_cast<char*>(b), sizeof(b), 0, reinterpret_cast<sockaddr*>(&from), &fl);
            if (n < 0 && WSAGetLastError() == WSAECONNRESET) continue;  // an ICMP port unreachable from a send
            if (n < 12) break;
            if (Get32(b) != kMagic || b[5] != kVersion) continue;
            int pi = PeerOf(b);
            if (g->mode == Mode::Host && pi < 0 && b[4] == kHello) {
                // a guest without its slot yet (it learns it from our answer): by its address, else a new one
                for (int i = 0; i < g->npr; i++)
                    if (g->pr[i].have && g->pr[i].addr.sin_addr.s_addr == from.sin_addr.s_addr &&
                        g->pr[i].addr.sin_port == from.sin_port)
                        pi = i;
                if (pi < 0 && !g->connected && g->npr < g->guests) {
                    pi = g->npr++;
                    g->pr[pi] = Peer{};
                    g->pr[pi].slot = pi + 1;
                }
            }
            if (pi >= 0) g->pr[pi].heard = Ms();
            switch (b[4]) {
            case kHello: {
                if (g->mode != Mode::Host || n < 24 || pi < 0) break;
                if (!g->pr[pi].joined) {
                    g->pr[pi].addr = from;
                    g->pr[pi].have = true;
                }
                if (Get64(b + 12) != g->build) {
                    static int said = 0;
                    if (!said++) LOGR("netplay: a guest runs a different build: refused");
                    break;
                }
                uint8_t h[24];
                Header(h, kHelloAck);
                h[6] = uint8_t(g->pr[pi].slot);  // tells the guest its slot
                Put64(h + 12, g->build);
                Put32(h + 20, Get32(b + 20));
                SendTo(pi, h, 24);
                break;
            }
            case kHelloAck:
                if (g->mode != Mode::Join || n < 24 || g->connected) break;
                if (Get64(b + 12) != g->build) {
                    static int said = 0;
                    if (!said++) LOGR("netplay: the host runs a different build");
                    break;
                }
                g->slot = b[6];
                if (nrtt < 8) rtts[nrtt++] = Ms() - Get32(b + 20);
                break;
            case kJoin:
                if (g->mode != Mode::Host || n < 49 || pi < 0) break;
                if (!g->pr[pi].joined && !g->connected) {
                    Peer& r = g->pr[pi];
                    r.addr = from;
                    r.have = true;
                    r.rtt = int(Get32(b + 12));
                    r.players = b[16] < 1 ? 1 : b[16] > 3 ? 3 : b[16];
                    std::memcpy(r.name, b + 17, 32);
                    r.name[32] = 0;
                    r.joined = true;
                    LOGR("netplay: guest %d (%s, %d player%s) is here: round trip %d ms", r.slot, r.name, r.players,
                         r.players == 1 ? "" : "s", r.rtt);
                    int joined = 0;
                    for (int i = 0; i < g->npr; i++)
                        if (g->pr[i].joined) joined++;
                    if (joined >= g->guests) HostStart();
                } else if (g->connected && g->pr[pi].joined && !g->pr[pi].gone) {
                    Welcome(pi);
                }
                break;
            case kWelcome:
                if (g->mode != Mode::Join || n < 20 || g->connected) break;
                {
                    float f;
                    std::memcpy(&f, b + 16, 4);
                    app::g_online_wide = b[15] ? 1 : 0;
                    app::g_online_factor = f >= 1.0f && f <= 8.0f / 3.0f ? f : 1.0f;
                    LOGR("netplay: the host's picture: %s, factor %.3f", b[15] ? "widescreen" : "4:3",
                         app::g_online_factor.load());
                }
                if (n >= 20 + kPorts * 32)
                    for (int p = 0; p < kPorts; p++) {
                        std::memcpy(g->pname[p], b + 20 + p * 32, 32);
                        g->pname[p][32] = 0;
                        chatq::Clean(g->pname[p]);
                    }
                std::snprintf(g->pr[0].name, sizeof(g->pr[0].name), "%s", g->pname[0][0] ? g->pname[0] : "the host");
                g->session = Get32(b + 8);
                g->D = b[12];
                g->local = b[14];
                g->remote = b[13] & ~g->local;
                g->pr[0].mask = g->remote;
                Prefill();
                LOGR("netplay: joined: round trip %d ms, input delay %d frames, ports %X (ours %X), session %08X", g->rtt,
                     g->D, Used(), g->local, g->session);
                g->connected = true;
                g->wake.notify_all();
                break;
            case kInput:
                if (!g->connected || Get32(b + 8) != g->session || pi < 0 || g->pr[pi].gone) break;
                if (from.sin_addr.s_addr != g->pr[pi].addr.sin_addr.s_addr || from.sin_port != g->pr[pi].addr.sin_port) {
                    LOGR("netplay: %s is back from a new address", g->mode == Mode::Host ? "a guest" : "the host");
                    g->pr[pi].addr = from;
                }
                GotInput(pi, b, n);
                g->got_input = true;
                break;
            case kSaveReq:
                if (n < 20 || Get32(b + 8) != g->session || pi < 0) break;
                if (g->mode == Mode::Host || IsCard(Get32(b + 12))) ServeSave(pi, Get32(b + 12), Get32(b + 16));
                break;
            case kSaveData:  // the host's saves to a guest; a guest's memory unit to the host
                if (n < 28 || Get32(b + 8) != g->session || pi < 0) break;
                GotSave(Get32(b + 12), Get32(b + 16), Get64(b + 20), b + 28, n - 28);
                break;
            case kSaveDone:
                if (g->mode != Mode::Host || Get32(b + 8) != g->session || pi < 0) break;
                if (!g->pr[pi].saves_done) {
                    LOGR("netplay: %s has the saves", g->pr[pi].name);
                    std::lock_guard<std::mutex> l(g->m);
                    g->pr[pi].saves_done = true;
                    g->wake.notify_all();
                }
                break;
            case kChat:
                if (!g->connected || Get32(b + 8) != g->session || pi < 0 || n < 12 + 37) break;
                GotChat(pi, b + 12, n - 12);
                break;
            case kChatAck:
                if (!g->connected || Get32(b + 8) != g->session || pi < 0 || n < 16) break;
                {
                    std::lock_guard<std::mutex> l(g->m);
                    g->pr[pi].ch.Acked(Get32(b + 12));
                }
                break;
            case kLeft:
                if (g->mode != Mode::Join || n < 13 || Get32(b + 8) != g->session) break;
                LOGR("netplay: the host says ports %X left", b[12]);
                break;
            case kBye:
                if (!g->connected || Get32(b + 8) != g->session || pi < 0 || g->pr[pi].gone) break;
                Drop(pi, "left");
                break;
            }
        }
    }
}

bool Start() {
    const char* v = std::getenv("HR_NETPLAY");
    if (!v || !*v) return false;
    g = new State;
    std::string s = v;
    int port = 47620;
    std::string host;
    if (s.rfind("host", 0) == 0) {
        g->mode = Mode::Host;
        unsigned a = 0, b = 0;
        int k = std::sscanf(s.c_str(), "host:%u:%u", &a, &b);
        if (k >= 1 && a) port = int(a);
        if (k >= 2) g->guests = b < 1 ? 1 : b > 3 ? 3 : int(b);
    } else if (s.rfind("join:", 0) == 0) {
        g->mode = Mode::Join;
        host = s.substr(5);
        if (size_t c = host.rfind(':'); c != std::string::npos) {
            port = std::atoi(host.c_str() + c + 1);
            host.resize(c);
        }
    } else {
        LOGE("netplay: HR_NETPLAY=%s: host[:port[:guests]] or join:address[:port]", v);
        delete g;
        g = nullptr;
        return false;
    }
    if (const char* p = std::getenv("HR_NETPLAY_PLAYERS"); p && *p) g->players = std::atoi(p) < 1 ? 1 : std::atoi(p) > 3 ? 3 : std::atoi(p);
    if (const char* d = std::getenv("HR_NETPLAY_DELAY"); d && *d) g->D = std::atoi(d) < 1 ? 1 : std::atoi(d) > 30 ? 30 : std::atoi(d);
    const char* nm = std::getenv("HR_NETPLAY_NAME");
    if (!nm || !*nm) nm = std::getenv("USERNAME");
    std::snprintf(g->name, sizeof(g->name), "%s", nm ? nm : "player");
    g->build = BuildId();

    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    g->sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    // a send to a closed port must not make the next receive fail (Windows reports the ICMP answer there)
    BOOL off = FALSE;
    DWORD ret = 0;
    WSAIoctl(g->sock, _WSAIOW(IOC_VENDOR, 12), &off, sizeof(off), nullptr, 0, &ret, nullptr, nullptr);
    u_long nonblocking = 1;  // the network thread reads until the socket is empty
    ioctlsocket(g->sock, FIONBIO, &nonblocking);
    sockaddr_in me{};
    me.sin_family = AF_INET;
    me.sin_addr.s_addr = htonl(INADDR_ANY);
    int local_port = 0;
    if (const char* lp = std::getenv("HR_NETPLAY_LOCALPORT"); lp && *lp) local_port = std::atoi(lp);
    me.sin_port = htons(uint16_t(g->mode == Mode::Host ? port : local_port));
    if (bind(g->sock, reinterpret_cast<sockaddr*>(&me), sizeof(me)) != 0) {
        LOGE("netplay: cannot use UDP port %d (%d)", port, WSAGetLastError());
        return false;
    }
    if (g->mode == Mode::Host) {
        // the host's picture is everyone's for the session (it changes the game's cameras), and stays put
        app::g_online_wide = app::Widescreen() ? 1 : 0;
        app::g_online_factor = app::WideFactor();
        for (int p = 0; p < g->players; p++) g->local |= 1u << p;
        if (const char* peer = std::getenv("HR_NETPLAY_PEER"); peer && *peer) {
            // address:port[,address:port...]
            std::string list = peer;
            size_t at = 0;
            while (at <= list.size() && g->npoke < kMaxPeers) {
                size_t end = list.find(',', at);
                std::string a = list.substr(at, end == std::string::npos ? std::string::npos : end - at);
                at = end == std::string::npos ? list.size() + 1 : end + 1;
                int pp = 47621;
                if (size_t c = a.rfind(':'); c != std::string::npos) {
                    pp = std::atoi(a.c_str() + c + 1);
                    a.resize(c);
                }
                sockaddr_in& sa = g->poke[g->npoke];
                sa.sin_family = AF_INET;
                sa.sin_port = htons(uint16_t(pp));
                if (inet_pton(AF_INET, a.c_str(), &sa.sin_addr) == 1) g->npoke++;
            }
        }
    } else {
        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res) {
            LOGE("netplay: cannot find %s", host.c_str());
            return false;
        }
        g->npr = 1;
        g->pr[0].addr = *reinterpret_cast<sockaddr_in*>(res->ai_addr);
        g->pr[0].addr.sin_port = htons(uint16_t(port));
        g->pr[0].have = true;
        std::snprintf(g->pr[0].name, sizeof(g->pr[0].name), "the host");
        freeaddrinfo(res);
        LOGR("netplay: joining %s:%d, %d player%s here", host.c_str(), port, g->players, g->players == 1 ? "" : "s");
    }
    std::thread(Thread).detach();
    return true;
}

}  // namespace

bool Active() {
    static const bool on = Start();
    return on;
}

void HostWaitForSaves();
void HostCards();
void GuestCards();

std::string DataDir(const std::string& normal) {
    if (!Active()) return normal;
    g->data_dir = std::filesystem::path(normal);
    if (g->mode == Mode::Host) {
        g->cards_dir = std::filesystem::path(normal + "_cards");
        if (!std::getenv("HR_NETPLAY_OWN_SAVES") && !g->manifest_ready) {
            MakeManifest();
            // the guests came in before the list was ready: boot once they have the saves
            if (g->connected) HostWaitForSaves();
        }
        return normal;
    }
    g->online_dir = std::filesystem::path(normal + "_online");
    g->cards_dir = std::filesystem::path(normal + "_cards");
    return std::getenv("HR_NETPLAY_OWN_SAVES") ? normal : normal + "_online";
}

void Connect() {
    if (!Active() || g->connected) return;
    LOGR("netplay: connecting before the game starts");
    // restarted from the lobby: this window shows now (the overlay says what it waits for) and the old one goes
    if (app::HandingOver()) std::thread(app::FinishHandover).detach();
    uint32_t t0 = Ms();
    while (!g->connected && Ms() - t0 < kConnectMs) {
        Pump();
        std::unique_lock<std::mutex> l(g->m);
        g->wake.wait_for(l, std::chrono::milliseconds(15));
        if (g->mode == Mode::Host && !g->connected && Ms() - t0 > 60000) {
            bool some = false;
            for (int i = 0; i < g->npr; i++)
                if (g->pr[i].joined) some = true;
            if (some) {
                l.unlock();
                HostStart();
            }
        }
    }
    // not connected yet: the first frame waits on (and gives up there)
    if (!g->connected || std::getenv("HR_NETPLAY_OWN_SAVES")) return;
    if (g->mode == Mode::Join) {
        // our memory units, for the host to ask for while we take its saves
        for (int p = 0; p < kPorts; p++)
            if (g->local & (1u << p)) {
                g->card[p] = app::memcard::Pack(app::memcard::Saves());
                g->card_ok[p] = true;
            }
        g->cards_ready.store(true, std::memory_order_release);
        ReceiveSaves();
        if (g->saves_in) GuestCards();
        return;
    }
    // the host boots once every guest has its saves (the files are read as they are now); not listed yet: DataDir
    // lists them and waits
    if (!g->manifest_ready) return;
    HostWaitForSaves();
}

void HostWaitForSaves() {
    g->receiving = true;
    for (;;) {
        Pump();
        std::unique_lock<std::mutex> l(g->m);
        bool all = true;
        for (int i = 0; i < g->npr; i++)
            if (g->pr[i].joined && !g->pr[i].gone && !g->pr[i].saves_done) all = false;
        if (all) break;
        g->wake.wait_for(l, std::chrono::milliseconds(15));
    }
    HostCards();
    g->receiving = false;
    if (g->srv_f) std::fclose(g->srv_f);
    g->srv_f = nullptr;
}

// host, main thread, every guest has the saves: each guest's own saves in as its card, then served to all
void HostCards() {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::remove_all(g->cards_dir, ec);
    for (int p = 0; p < kPorts; p++) {
        if (!(Used() & (1u << p))) continue;
        std::vector<uint8_t> blob;
        if (!(g->local & (1u << p))) {  // ours: none, our saves are the hard disk
            int from = -1;
            for (int i = 0; i < g->npr; i++)
                if (g->pr[i].mask & (1u << p)) from = i;
            if (from < 0 || g->pr[from].gone || !Download(kCardBase + uint32_t(p), ~0ull, blob, from) ||
                !app::memcard::Unpack(blob, g->cards_dir / std::to_string(p + 1)))
                blob.clear();
        }
        g->card_ok[p] = !blob.empty();
        LOGR("netplay: port %d's memory unit: %s", p + 1,
             blob.empty() ? "none" : (std::to_string(blob.size() / 1024) + " KB").c_str());
        g->card[p].swap(blob);
    }
    g->cards_done = true;
    g->cards_ready.store(true, std::memory_order_release);
}

// guest, main thread, the saves in: the others' memory units from the host (it answers once it has them all)
void GuestCards() {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::remove_all(g->cards_dir, ec);
    for (int p = 0; p < kPorts; p++) {
        if (!(Used() & (1u << p)) || (g->local & (1u << p))) continue;
        std::vector<uint8_t> blob;
        if (!Download(kCardBase + uint32_t(p), ~0ull, blob)) {
            LOGR("netplay: the host left while sending the memory units");
            return;
        }
        g->card_ok[p] = !blob.empty() && app::memcard::Unpack(blob, g->cards_dir / std::to_string(p + 1));
        LOGR("netplay: port %d's memory unit: %s", p + 1,
             g->card_ok[p] ? (std::to_string(blob.size() / 1024) + " KB").c_str() : "none");
    }
    g->cards_done = true;
}

int CardFolder(int port, std::filesystem::path& dir) {
    if (!Active() || !g->connected) return 0;
    if (!g->cards_done || port < 0 || port >= kPorts || !(Used() & (1u << port))) return -1;
    if (g->local & (1u << port)) {
        if (g->mode == Mode::Host) return -1;  // the host's players: their saves are the hard disk
        dir = app::memcard::Saves();
        return 1;
    }
    if (!g->card_ok[port]) return -1;
    dir = g->cards_dir / std::to_string(port + 1);
    return 1;
}

int LocalController(int port) {
    if (!Active() || !(g->local & (1u << port))) return -1;
    int k = 0;
    for (int p = 0; p < port; p++)
        if (g->local & (1u << p)) k++;
    return k;
}

// where the last minute's time went: waits for each player, this PC's slow frames, its new shaders (a stutter report
// shows on whose PC it began: each PC logs its own)
void LogMinute() {
    std::string line;
    char b[160];
    for (int p = 0; p < kPorts; p++) {
        if (!g->min_wait_ms[p]) continue;
        std::snprintf(b, sizeof(b), "%swaited %.1f s for %s (%u waits over 100 ms)", line.empty() ? "" : ", ",
                      g->min_wait_ms[p] / 1000.0, g->pname[p][0] ? g->pname[p] : "a player", g->min_waits[p]);
        line += b;
        g->min_wait_ms[p] = g->min_waits[p] = 0;
    }
    if (g->min_slow) {
        std::snprintf(b, sizeof(b), "%s%u slow frames here (%.1f s)", line.empty() ? "" : ", ", g->min_slow,
                      g->min_slow_ms / 1000.0);
        line += b;
        g->min_slow = g->min_slow_ms = 0;
    }
    gpu::ShaderStats st = gpu::TakeShaderStats();
    if (st.waited || st.built || st.skipped) {
        std::snprintf(b, sizeof(b), "%sshaders: %u built while the game waited (%.1f s), %u in the background (%u draws "
                      "skipped meanwhile)", line.empty() ? "" : ", ", st.waited, st.wait_ms / 1000.0, st.built,
                      st.skipped);
        line += b;
    }
    LOGR("netplay: the last minute: %s", line.empty() ? "no waits or slow frames" : line.c_str());
}

void Pads(uint32_t f, input::Pad out[4]) {
    // the first frame waits for everyone (connecting); then the game plays alone if nobody came
    if (!g->connected) {
        LOGR("netplay: frame %u: waiting for the other players", f);
        uint32_t t0 = Ms();
        std::unique_lock<std::mutex> l(g->m);
        while (!g->connected) {
            g->wake.wait_for(l, std::chrono::milliseconds(100));
            if (g->connected) break;
            if (g->mode == Mode::Host && Ms() - t0 > 60000) {
                bool some = false;
                for (int i = 0; i < g->npr; i++)
                    if (g->pr[i].joined) some = true;
                if (some) {
                    l.unlock();
                    HostStart();
                    l.lock();
                    continue;
                }
            }
            if (Ms() - t0 > kConnectMs) {
                LOGR("netplay: nobody came in 2 minutes: playing alone");
                g->D = 0;
                g->remote = 0;
                if (!g->local) g->local = 1;
                g->gone = true;
                g->connected = true;
            }
        }
        kernel::sched::Hold(uint64_t(Ms() - t0) * 1000000);
    }
    // this PC's controllers for frame f + D
    {
        std::lock_guard<std::mutex> l(g->m);
        g->frame = f;
        uint32_t t = f + uint32_t(g->D);
        for (int p = 0; p < kPorts; p++)
            if (g->local & (1u << p)) {
                input::Pad pad = input::Poll(LocalController(p));
                pad.connected = true;
                Pack(pad, g->in[t % kRing][p]);
                if (p == 0 && g->mode == Mode::Host)
                    g->in[t % kRing][p][0] |= uint8_t(app::CameraWideClass(app::g_camera_wide_local) << 1);
                g->tag[t % kRing][p] = t;
            }
    }
    SendInput();
    uint32_t t0 = Ms(), last_send = t0;
    if (g->work_from) {
        uint32_t work = t0 - g->work_from;
        if (work > 50) {
            g->min_slow++;
            g->min_slow_ms += work;
        }
    }
    bool said = false;
    int first_miss = -1;
    for (;;) {
        unsigned miss = 0;
        {
            std::unique_lock<std::mutex> l(g->m);
            // players whose PC left stand still
            for (int p = 0; p < kPorts; p++) {
                bool gone = g->gone;
                for (int i = 0; i < g->npr; i++)
                    if (g->pr[i].gone && (g->pr[i].mask & (1u << p))) gone = true;
                if ((g->remote & (1u << p)) && gone && g->tag[f % kRing][p] != f) {
                    Idle(g->in[f % kRing][p]);
                    g->tag[f % kRing][p] = f;
                }
                if ((g->remote & (1u << p)) && g->tag[f % kRing][p] != f) miss |= 1u << p;
            }
            if (!miss) {
                for (int p = 0; p < kPorts; p++) {
                    out[p] = input::Pad{};
                    if (Used() & (1u << p)) Unpack(g->in[f % kRing][p], out[p]);
                }
                // the cameras this frame widen by the host's class, on every PC alike
                int cls = (g->in[f % kRing][0][0] >> 1) & 3;
                app::g_camera_wide_frame = app::CameraWide(cls);
                static int last_cls = -1;
                if (cls != last_cls) {
                    static const char* const kClass[4] = {"not widened", "gameplay", "a menu", "?"};
                    LOGR("netplay: frame %u: the host's screen is %s, cameras x%.3f", f, kClass[cls],
                         app::g_camera_wide_frame.load());
                    last_cls = cls;
                }
                break;
            }
            g->wait_port = Ctz(miss);
            if (first_miss < 0) first_miss = Ctz(miss);
            if (!g->wait_since) g->wait_since = t0;
            g->wake.wait_for(l, std::chrono::milliseconds(4));
        }
        if (Ms() - last_send >= 16) {
            SendInput();
            last_send = Ms();
        }
        if (!said && Ms() - t0 > 200) {
            said = true;
            LOGR("netplay: waiting for port %d at frame %u", Ctz(miss) + 1, f);
        }
    }
    g->wait_port = -1;
    g->wait_since = 0;
    uint32_t waited = Ms() - t0;
    if (said) LOGR("netplay: going again at frame %u after %u ms", f, waited);
    if (first_miss >= 0) {
        g->min_wait_ms[first_miss] += waited;
        if (waited > 100) g->min_waits[first_miss]++;
    }
    // A short wait is made up: the game runs its next frames back to back until it is on time again. Held instead,
    // every wait was lost for good, and with 3 or 4 PCs someone waits a little nearly every frame, so they all
    // slowed each other down (intros at half speed, the sound breaking up). A long stall (a player dropping, a
    // save transfer) is still not made up, past its first 100 ms, so the game does not race afterwards.
    if (waited > 100) kernel::sched::Hold(uint64_t(waited - 100) * 1000000);
    // the slowest of the others sets the pace: further ahead than the one-way trip explains, give it a millisecond
    if (!g->gone) {
        int k = -1;
        for (int i = 0; i < g->npr; i++)
            if (!g->pr[i].gone && (k < 0 || g->pr[i].latest < g->pr[k].latest)) k = i;
        if (k >= 0 && g->pr[k].latest >= uint32_t(g->D)) {
            int32_t ahead = int32_t(f - (g->pr[k].latest - uint32_t(g->D)));
            int32_t lag = ((g->mode == Mode::Host ? g->pr[k].rtt : g->rtt) / 2 + 16) / 17;
            if (ahead > lag + 1) kernel::sched::Hold(1000000);
        }
    }
    if (f % 3600 == 0) {
        LOGR("netplay: frame %u: %u hashes compared, %u blips, %s", f, g->compared, g->blips,
             g->desync ? "OUT OF SYNC" : "in sync");
        LogMinute();
    }
    g->work_from = Ms();
}

void NoteHash(uint32_t f, uint64_t h) {
    if (!Active()) return;
    std::lock_guard<std::mutex> l(g->m);
    int i = f & 255;
    g->lhf[i] = f;
    g->lhash[i] = h;
    g->last_hframe = f;
    g->last_hash = h;
    for (int k = 0; k < g->npr; k++)
        if (!g->pr[k].gone) CheckHash(k, f);
}

Info GetInfo() {
    Info i;
    if (!Active()) return i;
    i.active = true;
    i.host = g->mode == Mode::Host;
    i.connected = g->connected;
    i.gone = g->gone;
    i.desync = g->desync;
    i.receiving = g->receiving;
    i.save_done = g->save_done;
    i.save_total = g->save_total;
    i.rtt = g->rtt;
    i.delay = g->D;
    std::lock_guard<std::mutex> l(g->m);
    if (g->wait_port >= 0 && g->wait_since) {
        i.waiting_ms = Ms() - g->wait_since;
        i.waiting_for = g->pname[g->wait_port][0] ? g->pname[g->wait_port] : "a player";
        for (int k = 0; k < g->npr; k++)
            if (g->pr[k].mask & (1u << g->wait_port)) {
                uint32_t q = Ms() - g->pr[k].heard;
                i.gives_up_ms = q < kGiveUpMs ? kGiveUpMs - q : 0;
            }
    }
    for (int p = 0; p < kPorts; p++)
        if (Used() & (1u << p)) {
            Info::Player pl;
            pl.name = g->pname[p];
            pl.here = (g->local & (1u << p)) != 0;
            pl.gone = g->gone && !pl.here;
            for (int k = 0; k < g->npr; k++)
                if (g->pr[k].mask & (1u << p)) {
                    pl.gone = g->pr[k].gone;
                    pl.rtt = g->mode == Mode::Host ? g->pr[k].rtt : g->rtt;
                }
            i.players.push_back(pl);
        }
    return i;
}

bool Say(const std::string& text) {
    if (!Active() || !g->connected || g->gone) return false;
    std::lock_guard<std::mutex> l(g->m);
    bool any = false;
    for (int k = 0; k < g->npr; k++)
        if (!g->pr[k].gone) {
            if (g->pr[k].ch.n >= chatq::kQueue) return false;
            any = true;
        }
    if (!any) return false;
    for (int k = 0; k < g->npr; k++)
        if (!g->pr[k].gone) g->pr[k].ch.Push(g->name, text.c_str());
    return true;
}

const char* MyName() { return Active() ? g->name : ""; }

void Leave() {
    if (!Active() || g->sock == INVALID_SOCKET) return;
    uint8_t h[12];
    Header(h, kBye);
    for (int i = 0; i < 3; i++) SendAll(h, 12);
    LOGR("netplay: leaving the online game");
}

const char* Status() {
    if (!Active()) return "";
    if (!g->connected) std::snprintf(g->status, sizeof(g->status), "waiting for the other players");
    else if (g->desync) std::snprintf(g->status, sizeof(g->status), "OUT OF SYNC");
    else if (g->wait_port >= 0) std::snprintf(g->status, sizeof(g->status), "waiting for player %d", g->wait_port + 1);
    else std::snprintf(g->status, sizeof(g->status), "%d ms, delay %d", g->rtt, g->D);
    return g->status;
}

}  // namespace netplay
