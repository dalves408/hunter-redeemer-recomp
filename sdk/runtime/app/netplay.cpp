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

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#include "app/app.h"
#include "core/log.h"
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

enum Type : uint8_t { kHello = 1, kHelloAck, kJoin, kWelcome, kInput, kBye, kLeft };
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

void Unpack(const uint8_t* b, input::Pad& p) {
    p.connected = b[0] != 0;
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
    uint8_t h[24];
    Header(h, kWelcome);
    h[12] = uint8_t(g->D);
    h[13] = uint8_t(Used());
    h[14] = uint8_t(g->pr[pi].mask);
    h[15] = uint8_t(app::g_online_wide.load());
    float f = app::g_online_factor.load();
    std::memcpy(h + 16, &f, 4);
    SendTo(pi, h, 20);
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

void Thread() {
    uint8_t b[2048];
    uint32_t rtts[8];
    int nrtt = 0;
    uint32_t last_hello = 0, last_input = 0;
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
            for (int i = 0; i < g->npr; i++) {
                Peer& r = g->pr[i];
                if (!r.gone && r.heard && Ms() - r.heard > kGiveUpMs) Drop(i, "went quiet");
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

void Connect() {
    if (!Active() || g->connected) return;
    LOGR("netplay: connecting before the game starts");
    uint32_t t0 = Ms();
    while (!g->connected && Ms() - t0 < kConnectMs) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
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
}

int LocalController(int port) {
    if (!Active() || !(g->local & (1u << port))) return -1;
    int k = 0;
    for (int p = 0; p < port; p++)
        if (g->local & (1u << p)) k++;
    return k;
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
                g->tag[t % kRing][p] = t;
            }
    }
    SendInput();
    uint32_t t0 = Ms(), last_send = t0;
    bool said = false;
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
                break;
            }
            g->wait_port = Ctz(miss);
            g->wake.wait_for(l, std::chrono::milliseconds(4));
        }
        if (Ms() - last_send >= 16) {
            SendInput();
            last_send = Ms();
        }
        if (!said && Ms() - t0 > 500) {
            said = true;
            LOGR("netplay: waiting for port %d at frame %u", Ctz(miss) + 1, f);
        }
    }
    g->wait_port = -1;
    uint32_t waited = Ms() - t0;
    if (said) LOGR("netplay: going again at frame %u after %u ms", f, waited);
    // the time spent waiting is not time the game should make up
    if (waited) kernel::sched::Hold(uint64_t(waited) * 1000000);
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
    if (f % 3600 == 0)
        LOGR("netplay: frame %u: %u hashes compared, %u blips, %s", f, g->compared, g->blips,
             g->desync ? "OUT OF SYNC" : "in sync");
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

const char* Status() {
    if (!Active()) return "";
    if (!g->connected) std::snprintf(g->status, sizeof(g->status), "waiting for the other players");
    else if (g->desync) std::snprintf(g->status, sizeof(g->status), "OUT OF SYNC");
    else if (g->wait_port >= 0) std::snprintf(g->status, sizeof(g->status), "waiting for player %d", g->wait_port + 1);
    else std::snprintf(g->status, sizeof(g->status), "%d ms, delay %d", g->rtt, g->D);
    return g->status;
}

}  // namespace netplay
