// The online lobby, see lobby.h. Ported from NHL Hitz Pro's netplay.c (its lobby, its host search).
//
// Packets: the netplay header ("HRNP", type, version, 2 spare, [8] the lobby session of that guest), then:
//   kKnock   guest -> host  [12] build 8, name 32, players 1      (every 300 ms until let in)
//   kWelcome host -> guest  [12] host's name 32
//   kNo      host -> guest  [12] 1 another build, 2 full or starting
//   kPing    both           [12] time 4, [16] 0 asks / 1 answers   (every 500 ms; 6 s quiet: gone)
//   kChat    both           [12] chatq line, kAck [12] its seq
//   kRoster  host -> guest  [12] count, then each: name 32, players, rtt 2, you
//   kStartNow host -> guest (START GAME, every 100 ms until kStartAck)
//   kBye     both           leaving
//   kFind    anyone -> host [12] build 8 (SEARCH FOR HOST); kHere host -> it: [12] build 8, [20] full, [21] name 32
#include "app/lobby.h"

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
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <thread>

#include "app/chatq.h"
#include "build_id.h"
#include "app/netplay.h"
#include "core/log.h"
#include "kernel/kernel.h"

#ifdef _WIN32
#pragma comment(lib, "ws2_32.lib")
#endif

namespace lobby {

namespace {

constexpr uint32_t kMagic = 0x504E5248;  // "HRNP", as netplay.cpp
constexpr uint8_t kVersion = 1;
enum Type : uint8_t { kFind = 0x40, kHere, kKnock = 0x50, kWelcome, kNo, kPing, kChat, kAck, kStartNow, kStartAck, kBye, kRoster };
constexpr int kPcs = 4;     // the host and up to 3 guests
constexpr int kPorts = 4;   // players in all
constexpr int kLines = 32;

struct Pc {
    sockaddr_in addr{};
    uint32_t id = 0;  // this guest's lobby session
    char name[33] = {};
    int players = 1;
    uint32_t heard = 0, rtt = 0;
    bool goack = false;
    chatq::Chan ch;
};

std::mutex g_m;
SOCKET g_sock = INVALID_SOCKET;
std::atomic<int> g_state{kOff};
std::atomic<bool> g_stop{false}, g_done{true};
std::atomic<unsigned> g_rev{0};
bool g_host = false;
int g_port = kDefaultPort, g_bound = 0, g_players = 1;
Pc g_pc[kPcs];  // the host: its guests; a guest: [0] the host
int g_npc = 0;
Seat g_seat[kPcs];
int g_nseat = 0;
char g_me[33] = {}, g_target[64] = {};
uint32_t g_since = 0, g_go_at = 0;
bool g_going = false;
std::string g_note;
// the chat
Line g_lines[kLines];
unsigned g_nlines = 0, g_heard_n = 0;
Line g_heard;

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

void Wsa() {
    static bool once = [] {
        WSADATA w;
        return WSAStartup(MAKEWORD(2, 2), &w) == 0;
    }();
    (void)once;
}

// two PCs play together only on the same version of the game (as netplay.cpp's)
uint64_t BuildId() { return kOnlineBuildId; }

void AddLocked(int who, const char* name, const char* text, bool toast) {
    Line& l = g_lines[g_nlines % kLines];
    l.who = who;
    l.name = name ? name : "";
    l.text = text;
    if (l.text.size() > size_t(chatq::kMax) + 40) l.text.resize(chatq::kMax + 40);
    if (who == 0 || toast) {
        g_heard = l;
        if (who != 0) g_heard.name = netplay::Active() ? "Online game" : "Lobby";
        g_heard_n++;
    }
    g_nlines++;
    g_rev++;
}

void Header(uint8_t* b, Type t, uint32_t id) {
    std::memset(b, 0, 12);
    Put32(b, kMagic);
    b[4] = t;
    b[5] = kVersion;
    Put32(b + 8, id);
}

void SendAddr(const sockaddr_in& to, uint32_t id, Type t, const uint8_t* body, int n) {
    uint8_t b[512];
    if (n > int(sizeof(b)) - 12) return;
    Header(b, t, id);
    if (n) std::memcpy(b + 12, body, size_t(n));
    sendto(g_sock, reinterpret_cast<const char*>(b), 12 + n, 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to));
}
void SendTo(int k, Type t, const uint8_t* body, int n) {
    if (k >= 0 && k < g_npc) SendAddr(g_pc[k].addr, g_pc[k].id, t, body, n);
}

int Find(const sockaddr_in& f) {
    for (int k = 0; k < g_npc; k++)
        if (f.sin_addr.s_addr == g_pc[k].addr.sin_addr.s_addr && f.sin_port == g_pc[k].addr.sin_port) return k;
    return -1;
}

int PlayersIn() {
    int n = g_players;
    for (int k = 0; k < g_npc; k++) n += g_pc[k].players;
    return n;
}

// the host's list of who is in, for its own page and the guests'
void SeatsHost() {
    g_seat[0] = Seat{g_me, g_players, 0, true};
    g_nseat = 1;
    for (int k = 0; k < g_npc && g_nseat < kPcs; k++) g_seat[g_nseat++] = Seat{g_pc[k].name, g_pc[k].players, int(g_pc[k].rtt), false};
    g_rev++;
}

void SendRoster() {
    for (int k = 0; k < g_npc; k++) {
        uint8_t r[1 + kPcs * 36] = {};
        r[0] = uint8_t(g_nseat);
        for (int i = 0; i < g_nseat; i++) {
            uint8_t* e = r + 1 + i * 36;
            std::memcpy(e, g_seat[i].name.c_str(), std::min<size_t>(32, g_seat[i].name.size()));
            e[32] = uint8_t(g_seat[i].players);
            e[33] = uint8_t(g_seat[i].rtt & 255);
            e[34] = uint8_t(std::min(g_seat[i].rtt, 65535) >> 8);
            e[35] = uint8_t(i == k + 1);
        }
        SendTo(k, kRoster, r, 1 + g_nseat * 36);
    }
}

void Add(const sockaddr_in& from, const char* name, int players, uint32_t id) {
    Pc& p = g_pc[g_npc++];
    p = Pc{};
    p.addr = from;
    p.id = id;
    p.players = std::clamp(players, 1, 3);
    std::snprintf(p.name, sizeof(p.name), "%s", name[0] ? name : "Player");
    chatq::Clean(p.name);
    p.heard = Ms();
    g_note.clear();
    g_going = false;
    g_state = kTogether;
    char ip[64] = {};
    inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
    if (g_host) {
        AddLocked(2, "", (std::string(p.name) + " joined the lobby").c_str(), false);
        SeatsHost();
    } else {
        AddLocked(2, "", (std::string("You are in ") + p.name + "'s lobby").c_str(), false);
    }
    LOGR("lobby: with %s (%s:%d)", p.name, ip, ntohs(from.sin_port));
}

void Lost(int k, const char* why) {
    if (k < 0 || k >= g_npc) return;
    std::string name = g_pc[k].name;
    AddLocked(2, "", (name + " " + why).c_str(), false);
    LOGR("lobby: %s %s", name.c_str(), why);
    g_going = false;
    if (g_host) {
        for (int i = k; i + 1 < g_npc; i++) g_pc[i] = g_pc[i + 1];
        g_npc--;
        SeatsHost();
        if (!g_npc) g_state = kWaiting;
    } else {
        g_note = name + " " + why;
        g_npc = 0;
        g_nseat = 0;
        g_state = kClosed;
    }
    g_rev++;
}

void Thread() {
    uint8_t b[600];
    uint32_t last_knock = 0, last_ping = 0, last_go = 0, last_roster = 0;
    while (!g_stop) {
        uint32_t now = Ms();
        {
            std::lock_guard<std::mutex> l(g_m);
            if (!g_host && g_state == kWaiting && now - last_knock >= 300) {
                uint8_t kn[41] = {};
                Put64(kn, BuildId());
                std::memcpy(kn + 8, g_me, std::strlen(g_me));
                kn[40] = uint8_t(g_players);
                SendAddr(g_pc[0].addr, 0, kKnock, kn, 41);
                last_knock = now;
            }
            if (g_state == kTogether) {
                bool ping = now - last_ping >= 500;
                if (ping) last_ping = now;
                for (int k = 0; k < g_npc; k++) {
                    Pc& p = g_pc[k];
                    if (ping) {
                        uint8_t q[5];
                        Put32(q, now);
                        q[4] = 0;
                        SendTo(k, kPing, q, 5);
                    }
                    if (p.ch.n && now - p.ch.last >= 250) {
                        uint8_t c[40 + chatq::kMax];
                        SendTo(k, kChat, c, p.ch.Pack(c));
                        p.ch.last = now;
                    }
                }
                if (g_host && now - last_roster >= 500) {
                    SendRoster();
                    last_roster = now;
                }
                if (g_host && g_going && now - last_go >= 100) {
                    bool all = true;
                    for (int k = 0; k < g_npc; k++)
                        if (!g_pc[k].goack) {
                            SendTo(k, kStartNow, nullptr, 0);
                            all = false;
                        }
                    last_go = now;
                    if (all) {
                        g_going = false;
                        LOGR("lobby: every guest is starting too");
                        g_state = kGo;
                        g_rev++;
                    } else if (now - g_go_at > 3000) {
                        g_going = false;
                        for (int k = 0; k < g_npc; k++)
                            if (!g_pc[k].goack)
                                AddLocked(2, "", (std::string(g_pc[k].name) + " did not answer: try START GAME again").c_str(), false);
                    }
                }
                for (int k = g_npc - 1; k >= 0; k--)
                    if (now - g_pc[k].heard > 6000) Lost(k, "went quiet (left, or the network dropped)");
            }
        }
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(g_sock, &rd);
        timeval tv{0, 30000};
        if (select(0, &rd, nullptr, nullptr, &tv) <= 0) continue;
        for (;;) {
            sockaddr_in from{};
            int fl = sizeof(from);
            int n = recvfrom(g_sock, reinterpret_cast<char*>(b), sizeof(b), 0, reinterpret_cast<sockaddr*>(&from), &fl);
            if (n < 0 && WSAGetLastError() == WSAECONNRESET) continue;
            if (n < 12) break;
            if (Get32(b) != kMagic || b[5] != kVersion) continue;
            now = Ms();
            std::lock_guard<std::mutex> l(g_m);
            int k = Find(from);
            if (k >= 0 && Get32(b + 8) != g_pc[k].id) k = -1;  // an old session
            if (k >= 0) g_pc[k].heard = now;
            switch (b[4]) {
            case kFind:
                if (g_host && n >= 20) {
                    uint8_t h[53] = {};
                    Put64(h, BuildId());
                    h[8] = PlayersIn() >= kPorts || g_going ? 1 : 0;
                    std::memcpy(h + 9, g_me, std::strlen(g_me));
                    SendAddr(from, 0, kHere, h, 41);
                }
                break;
            case kKnock: {
                if (!g_host || n < 52) break;
                char name[33];
                std::memcpy(name, b + 20, 32);
                name[32] = 0;
                int players = n >= 53 && b[52] >= 1 && b[52] <= 3 ? b[52] : 1;
                if (k < 0) k = Find(from);  // knocking again: already in
                if (k < 0) {
                    uint8_t no = Get64(b + 12) != BuildId() ? 1
                                 : g_npc >= kPcs - 1 || PlayersIn() + players > kPorts || g_going ? 2
                                                                                                 : 0;
                    if (no) {
                        SendAddr(from, 0, kNo, &no, 1);
                        break;
                    }
                    Add(from, name, players, uint32_t(GetTickCount64() * 2654435761u) | 1u);
                    k = g_npc - 1;
                }
                uint8_t r[33] = {};
                std::memcpy(r, g_me, std::strlen(g_me));
                SendTo(k, kWelcome, r, 33);
                break;
            }
            case kWelcome:
                if (g_host || n < 44 || g_state != kWaiting) break;
                if (from.sin_addr.s_addr != g_pc[0].addr.sin_addr.s_addr) break;
                {
                    char name[33];
                    std::memcpy(name, b + 12, 32);
                    name[32] = 0;
                    g_npc = 0;
                    Add(from, name, 1, Get32(b + 8));
                }
                break;
            case kNo:
                if (g_host || n < 13 || g_state != kWaiting) break;
                g_note = b[12] == 1 ? "The host runs another version of the game"
                                    : "The host's lobby is full (4 players at most) or starting";
                LOGR("lobby: refused (%s)", g_note.c_str());
                g_state = kClosed;
                g_rev++;
                break;
            case kPing:
                if (k < 0 || n < 17) break;
                if (b[16] == 0) {
                    uint8_t q[5];
                    std::memcpy(q, b + 12, 4);
                    q[4] = 1;
                    SendTo(k, kPing, q, 5);
                } else {
                    uint32_t r = now - Get32(b + 12);
                    if (r != g_pc[k].rtt) {
                        g_pc[k].rtt = r;
                        if (g_host) SeatsHost();
                        else g_rev++;
                    }
                }
                break;
            case kRoster:
                if (g_host || k < 0 || n < 13) break;
                {
                    int cnt = std::min<int>(b[12], kPcs);
                    if (13 + cnt * 36 > n) break;
                    for (int i = 0; i < cnt; i++) {
                        const uint8_t* e = b + 13 + i * 36;
                        char nm[33];
                        std::memcpy(nm, e, 32);
                        nm[32] = 0;
                        chatq::Clean(nm);
                        g_seat[i] = Seat{nm, e[32], e[33] | e[34] << 8, e[35] != 0};
                        if (i == 0) g_seat[i].rtt = int(g_pc[0].rtt);  // the host: our own ping to it
                    }
                    g_nseat = cnt;
                    g_rev++;
                }
                break;
            case kChat:
                if (k < 0 || n < 49 || g_state != kTogether) break;
                {
                    char name[33], text[chatq::kMax + 1];
                    uint32_t seq = Get32(b + 12);
                    if (g_pc[k].ch.Take(b + 12, n - 12, name, text)) {
                        if (g_host) std::snprintf(name, sizeof(name), "%s", g_pc[k].name);  // a guest speaks for itself
                        AddLocked(0, name, text, false);
                        if (g_host)
                            for (int j = 0; j < g_npc; j++)
                                if (j != k) g_pc[j].ch.Push(name, text);
                    }
                    if (seq <= g_pc[k].ch.in_seq) {
                        uint8_t a[4];
                        Put32(a, seq);
                        SendTo(k, kAck, a, 4);
                    }
                }
                break;
            case kAck:
                if (k >= 0 && n >= 16) g_pc[k].ch.Acked(Get32(b + 12));
                break;
            case kStartNow:
                if (g_host || k < 0) break;
                for (int i = 0; i < 3; i++) SendTo(k, kStartAck, nullptr, 0);
                if (g_state != kGo) {
                    LOGR("lobby: the host started the game");
                    g_state = kGo;
                    g_rev++;
                }
                break;
            case kStartAck:
                if (!g_host || !g_going || k < 0) break;
                if (!g_pc[k].goack) {
                    g_pc[k].goack = true;
                    LOGR("lobby: %s is starting too", g_pc[k].name);
                }
                break;
            case kBye:
                if (k >= 0) Lost(k, g_host ? "left the lobby" : "closed the lobby");
                break;
            }
            u_long avail = 0;
            if (ioctlsocket(g_sock, FIONREAD, &avail) != 0 || !avail) break;
        }
    }
    g_done = true;
}

// --- SEARCH FOR HOST ------------------------------------------------------------------------------------------------

struct Found {
    uint32_t ip;
    std::string name;
    bool other_build, busy;
};
std::atomic<int> g_find{0};  // 0 idle, 1 searching, 2 done (until read)
int g_find_port = kDefaultPort;
std::vector<Found> g_found;
std::vector<uint32_t> g_targets;

bool IsTailscale(uint32_t ip) { return (ip >> 22) == (100u << 2 | 1u); }  // 100.64.0.0/10
bool IsHome(uint32_t ip) {
    return (ip >> 16) == (192u << 8 | 168u) || (ip >> 24) == 10u || (ip >> 20) == (172u << 4 | 1u);
}
int Rank(uint32_t a) {
    if (IsTailscale(a)) return 0;
    if ((a >> 16) == (192u << 8 | 168u)) return 1;
    if ((a >> 24) == 10u) return 2;
    if ((a >> 20) == (172u << 4 | 1u)) return 4;
    return 3;
}

void Target(uint32_t ip) {
    if (g_targets.size() < 4096 && std::find(g_targets.begin(), g_targets.end(), ip) == g_targets.end())
        g_targets.push_back(ip);
}

// a command's output, line by line (tailscale status): hidden, two seconds at most
#ifdef _WIN32
std::vector<std::string> RunLines(const std::wstring& exe, const std::wstring& args) {
    std::vector<std::string> lines;
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return lines;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::wstring line = L"\"" + exe + L"\" " + args;
    BOOL ok = CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(wr);
    if (!ok) {
        CloseHandle(rd);
        return lines;
    }
    std::string out;
    uint32_t t0 = Ms();
    for (;;) {
        DWORD avail = 0, got = 0;
        char buf[4096];
        if (PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) && avail) {
            if (!ReadFile(rd, buf, std::min<DWORD>(avail, sizeof(buf)), &got, nullptr) || !got) break;
            out.append(buf, got);
            continue;
        }
        if (WaitForSingleObject(pi.hProcess, 20) == WAIT_OBJECT_0) {
            while (PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) && avail &&
                   ReadFile(rd, buf, std::min<DWORD>(avail, sizeof(buf)), &got, nullptr) && got)
                out.append(buf, got);
            break;
        }
        if (Ms() - t0 > 2000) {
            TerminateProcess(pi.hProcess, 1);
            break;
        }
    }
    CloseHandle(rd);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    size_t at = 0;
    while (at < out.size()) {
        size_t e = out.find('\n', at);
        lines.push_back(out.substr(at, e == std::string::npos ? std::string::npos : e - at));
        at = e == std::string::npos ? out.size() : e + 1;
    }
    return lines;
}
#else
std::vector<std::string> RunLines(const std::wstring& exe, const std::wstring& args) {
    std::vector<std::string> lines;
    std::string command = "timeout 2 " + Narrow((exe + L" " + args).c_str()) + " 2>/dev/null";
    if (FILE* p = popen(command.c_str(), "re")) {
        char line[1024];
        while (std::fgets(line, sizeof(line), p)) lines.push_back(line);
        pclose(p);
    }
    return lines;
}
#endif

void TailscalePeers() {
#ifdef _WIN32
    std::wstring exe = L"C:\\Program Files\\Tailscale\\tailscale.exe";
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) exe = L"tailscale.exe";
#else
    std::wstring exe = L"tailscale";
#endif
    for (const std::string& l : RunLines(exe, L"status")) {
        unsigned a, b, c, d;
        if (std::sscanf(l.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d) != 4 || a > 255 || b > 255 || c > 255 || d > 255) continue;
        if (l.find("offline") != std::string::npos) continue;
        uint32_t ip = a << 24 | b << 16 | c << 8 | d;
        if (IsTailscale(ip)) Target(ip);
    }
}

void FindThread() {
    Wsa();
    g_found.clear();
    g_targets.clear();
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        g_find = 2;
        return;
    }
    sockaddr_in a{};
    a.sin_family = AF_INET;
    bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a));
    BOOL on = TRUE;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&on), sizeof(on));
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
    BOOL off = FALSE;
    DWORD ret = 0;
    WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12), &off, sizeof(off), nullptr, 0, &ret, nullptr, nullptr);
    // the likely places first: everyone on the networks (broadcast), the PCs met there, Tailscale, then each address
    Target(0xFFFFFFFFu);
    struct Net {
        uint32_t net, mask, self;
    };
    std::vector<Net> nets;
    INTERFACE_INFO ii[32];
    DWORD bytes = 0;
    if (WSAIoctl(s, SIO_GET_INTERFACE_LIST, nullptr, 0, ii, sizeof(ii), &bytes, nullptr, nullptr) == 0)
        for (int i = 0; i < int(bytes / sizeof(ii[0])); i++) {
            if (!(ii[i].iiFlags & IFF_UP) || (ii[i].iiFlags & IFF_LOOPBACK)) continue;
            uint32_t ad = ntohl(ii[i].iiAddress.AddressIn.sin_addr.s_addr);
            uint32_t mk = ntohl(ii[i].iiNetmask.AddressIn.sin_addr.s_addr);
            if (!ad || (ad >> 24) == 127u || (ad >> 16) == (169u << 8 | 254u) || mk == 0xFFFFFFFFu) continue;
            Target((ad & mk) | ~mk);
            nets.push_back({ad & mk, mk, ad});
        }
    TailscalePeers();
    if (const char* x = std::getenv("HR_NETPLAY_FIND_ALSO")) {
        in_addr ia;
        if (inet_pton(AF_INET, x, &ia) == 1) Target(ntohl(ia.s_addr));
    }
    for (const Net& n : nets)
        if (~n.mask < 1024u)
            for (uint32_t h = n.net + 1; h < (n.net | ~n.mask); h++)
                if (h != n.self) Target(h);
    uint8_t pk[20];
    std::memset(pk, 0, 12);
    Put32(pk, kMagic);
    pk[4] = kFind;
    pk[5] = kVersion;
    Put64(pk + 12, BuildId());
    auto drain = [&] {
        uint8_t b[256];
        for (;;) {
            sockaddr_in from{};
            int fl = sizeof(from);
            int n = recvfrom(s, reinterpret_cast<char*>(b), sizeof(b), 0, reinterpret_cast<sockaddr*>(&from), &fl);
            if (n < 0) {
                if (WSAGetLastError() == WSAECONNRESET) continue;
                return;
            }
            if (n < 53 || Get32(b) != kMagic || b[5] != kVersion || b[4] != kHere) continue;
            uint32_t ip = ntohl(from.sin_addr.s_addr);
            char name[33];
            std::memcpy(name, b + 21, 32);
            name[32] = 0;
            chatq::Clean(name);
            bool dup = false;
            for (Found& f : g_found)
                if (f.ip == ip || (name[0] && f.name == name)) {
                    if (f.ip != ip && !IsHome(f.ip) && IsHome(ip)) f.ip = ip;  // the same PC on two networks: the LAN
                    dup = true;
                }
            if (!dup) g_found.push_back({ip, name, Get64(b + 12) != BuildId(), b[20] != 0});
        }
    };
    auto wait = [&](int ms) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(s, &rd);
        timeval tv{0, ms * 1000};
        if (select(0, &rd, nullptr, nullptr, &tv) > 0) drain();
    };
    int sent = 0;
    for (int round = 0; round < 3; round++) {
        uint32_t t0 = Ms();
        for (size_t i = 0; i < g_targets.size(); i++) {
            sockaddr_in to{};
            to.sin_family = AF_INET;
            to.sin_port = htons(uint16_t(g_find_port));
            to.sin_addr.s_addr = htonl(g_targets[i]);
            int r = sendto(s, reinterpret_cast<const char*>(pk), 20, 0, reinterpret_cast<sockaddr*>(&to), sizeof(to));
            if (r < 0) {
                if (Ms() - t0 > 1500) break;
                wait(20);
                r = sendto(s, reinterpret_cast<const char*>(pk), 20, 0, reinterpret_cast<sockaddr*>(&to), sizeof(to));
            }
            if (r >= 0 && round == 0) sent++;
            if ((i & 63) == 63) drain();
        }
        t0 = Ms();
        while (Ms() - t0 < 650) wait(50);
    }
    closesocket(s);
    LOGR("search: asked %zu addresses (%d sent), %zu host(s) answered", g_targets.size(), sent, g_found.size());
    g_find = 2;
}

std::string Dotted(uint32_t ip) {
    char b[24];
    std::snprintf(b, sizeof(b), "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255u, (ip >> 8) & 255u, ip & 255u);
    return b;
}

void SetEnv(const char* name, const std::string& v) {
    SetEnvironmentVariableA(name, v.empty() ? nullptr : v.c_str());
    _putenv_s(name, v.c_str());
}

[[noreturn]] void Restart() {
#ifdef _WIN32
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::string exe = std::filesystem::path(self).stem().string();
#else
    std::error_code ec;
    std::string exe = std::filesystem::read_symlink("/proc/self/exe", ec).filename().string();
#endif
    logx::Flush();
    kernel::Relaunch(exe.c_str());
}

}  // namespace

bool Open(bool host, const std::string& addr, int port, const std::string& name, int players) {
    Wsa();
    if (g_state != kOff && g_state != kClosed) return true;
    if (g_state == kClosed) Close(false);
    std::lock_guard<std::mutex> l(g_m);
    g_note.clear();
    g_host = host;
    g_port = port;
    g_npc = 0;
    g_nseat = 0;
    g_players = std::clamp(players, 1, 3);
    g_going = false;
    std::memset(g_me, 0, sizeof(g_me));
    if (!name.empty()) std::snprintf(g_me, sizeof(g_me), "%s", name.c_str());
    else if (const char* u = std::getenv("USERNAME"); u && *u) std::snprintf(g_me, sizeof(g_me), "%s", u);
    else if (const char* n = std::getenv("USER"); n && *n) std::snprintf(g_me, sizeof(g_me), "%s", n);
    else std::snprintf(g_me, sizeof(g_me), "Player");
    chatq::Clean(g_me);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    if (!host) {
        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        char ps[16];
        std::snprintf(ps, sizeof(ps), "%d", port);
        if (addr.empty() || getaddrinfo(addr.c_str(), ps, &hints, &res) != 0 || !res) {
            g_note = addr.empty() ? "Type the host's address first, or SEARCH FOR HOST" : "Cannot find the address " + addr;
            g_rev++;
            return false;
        }
        g_pc[0] = Pc{};
        std::memcpy(&g_pc[0].addr, res->ai_addr, sizeof(g_pc[0].addr));
        freeaddrinfo(res);
        std::snprintf(g_target, sizeof(g_target), "%s", addr.c_str());
    } else {
        SeatsHost();
    }
    g_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (g_sock == INVALID_SOCKET) {
        g_note = "No network (error " + std::to_string(WSAGetLastError()) + ")";
        return false;
    }
    BOOL off = FALSE;
    DWORD ret = 0;
    WSAIoctl(g_sock, _WSAIOW(IOC_VENDOR, 12), &off, sizeof(off), nullptr, 0, &ret, nullptr, nullptr);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (const char* v = std::getenv("HR_NETPLAY_BIND"); v && *v) inet_pton(AF_INET, v, &a.sin_addr);  // tests on one PC
    // a guest too, when it can: the online game uses it next (the way through its router stays open)
    a.sin_port = htons(uint16_t(host ? port : port + 1));
    g_bound = host ? port : port + 1;
    if (bind(g_sock, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
        if (host) {
            LOGR("lobby: cannot use UDP port %d (%d)", port, WSAGetLastError());
            g_note = "Port " + std::to_string(port) + " is in use on this PC: pick another (all players)";
            closesocket(g_sock);
            g_sock = INVALID_SOCKET;
            g_rev++;
            return false;
        }
        a.sin_port = 0;
        bind(g_sock, reinterpret_cast<sockaddr*>(&a), sizeof(a));
        sockaddr_in got{};
        int gl = sizeof(got);
        getsockname(g_sock, reinterpret_cast<sockaddr*>(&got), &gl);
        g_bound = ntohs(got.sin_port);
    }
    ResetChat();
    g_since = Ms();
    g_stop = false;
    g_done = false;
    g_state = kWaiting;
    g_rev++;
    std::thread(Thread).detach();
    if (host) LOGR("lobby: open on UDP %d (%d player%s here)", port, g_players, g_players > 1 ? "s" : "");
    else LOGR("lobby: knocking on %s:%d (%d player%s here)", addr.c_str(), port, g_players, g_players > 1 ? "s" : "");
    return true;
}

void Close(bool tell) {
    if (g_state == kOff) return;
    if (tell) {
        std::lock_guard<std::mutex> l(g_m);
        for (int k = 0; k < g_npc; k++)
            for (int i = 0; i < 3; i++) SendTo(k, kBye, nullptr, 0);
    }
    g_stop = true;
    for (int i = 0; i < 100 && !g_done; i++) Sleep(5);
    if (g_sock != INVALID_SOCKET) closesocket(g_sock);
    g_sock = INVALID_SOCKET;
    g_state = kOff;
    g_rev++;
    LOGR("lobby: closed");
}

State GetState() { return State(g_state.load()); }
bool IsHost() { return netplay::Active() ? netplay::GetInfo().host : g_host; }
bool Starting() { return g_going; }
unsigned Rev() { return g_rev; }

bool Go() {
    std::lock_guard<std::mutex> l(g_m);
    if (!g_host || g_state != kTogether || g_going || !g_npc) return false;
    for (int k = 0; k < g_npc; k++) g_pc[k].goack = false;
    g_going = true;
    g_go_at = Ms();
    LOGR("lobby: starting the game with %d guest%s, %d players", g_npc, g_npc == 1 ? "" : "s", PlayersIn());
    g_rev++;
    return true;
}

std::vector<Seat> Seats() {
    std::vector<Seat> out;
    if (netplay::Active()) {
        for (const auto& p : netplay::GetInfo().players) out.push_back(Seat{p.name, 1, p.rtt, p.here});
        return out;
    }
    std::lock_guard<std::mutex> l(g_m);
    for (int i = 0; i < g_nseat; i++) out.push_back(g_seat[i]);
    return out;
}

std::string Status() {
    char b[160];
    if (netplay::Active()) {
        netplay::Info i = netplay::GetInfo();
        if (i.gone) return i.host ? "Everyone else left the game" : "The host left the game";
        if (!i.connected) return "Waiting for the others ...";
        if (i.desync) return "OUT OF SYNC: the games parted ways (leave and start again)";
        std::snprintf(b, sizeof(b), "Online game, %zu players  -  ping %d ms, delay %d", i.players.size(), i.rtt, i.delay);
        return b;
    }
    std::lock_guard<std::mutex> l(g_m);
    switch (g_state.load()) {
    case kWaiting:
        if (g_host) std::snprintf(b, sizeof(b), "Lobby open on port %d - waiting for your friends", g_port);
        else if (Ms() - g_since < 5000) std::snprintf(b, sizeof(b), "Knocking on %s ...", g_target);
        else std::snprintf(b, sizeof(b), "No answer from %s yet - has the host opened the lobby?", g_target);
        return b;
    case kTogether: {
        if (g_going) return "Starting the game ...";
        int total = 0;
        if (g_host) total = PlayersIn();
        else
            for (int k = 0; k < g_nseat; k++) total += g_seat[k].players;
        if (total >= kPorts) std::snprintf(b, sizeof(b), "%d of 4 players  -  the lobby is full", total);
        else if (g_host) std::snprintf(b, sizeof(b), "%d of 4 players  -  you can start now, or wait for more", total);
        else std::snprintf(b, sizeof(b), "%d of 4 players  -  the host starts the game", total);
        return b;
    }
    case kGo: return "Starting the game ...";
    default: return g_note.empty() ? "Not in a lobby" : g_note;
    }
}

unsigned Total() {
    std::lock_guard<std::mutex> l(g_m);
    return g_nlines;
}

bool LineAt(unsigned i, Line& out) {
    std::lock_guard<std::mutex> l(g_m);
    if (i >= g_nlines || g_nlines - i > kLines) return false;
    out = g_lines[i % kLines];
    return true;
}

bool Say(const std::string& text) {
    char t[chatq::kMax + 1];
    std::snprintf(t, sizeof(t), "%s", text.c_str());
    chatq::Clean(t);
    if (!t[0]) return false;
    if (netplay::Active()) {
        if (!netplay::Say(t)) return false;
        std::lock_guard<std::mutex> l(g_m);
        AddLocked(1, netplay::MyName(), t, false);
        return true;
    }
    std::lock_guard<std::mutex> l(g_m);
    if (g_state != kTogether || !g_npc) return false;
    for (int k = 0; k < g_npc; k++)
        if (g_pc[k].ch.n >= chatq::kQueue) return false;
    for (int k = 0; k < g_npc; k++) g_pc[k].ch.Push(g_me, t);
    AddLocked(1, g_me, t, false);
    return true;
}

unsigned Heard(Line& newest) {
    std::lock_guard<std::mutex> l(g_m);
    newest = g_heard;
    return g_heard_n;
}

void AddLine(int who, const std::string& name, const std::string& text, bool toast) {
    std::lock_guard<std::mutex> l(g_m);
    AddLocked(who, name.c_str(), text.c_str(), toast);
}

void ResetChat() {
    g_nlines = 0;
    g_rev++;
}

void FindStart(int port) {
    int idle = 0;
    if (!g_find.compare_exchange_strong(idle, 1)) return;
    g_find_port = port;
    std::thread(FindThread).detach();
}

int FindResult(std::string& addr, std::string& msg) {
    if (g_find != 2) return g_find;
    g_find = 0;
    addr.clear();
    const Found* pick = nullptr;
    int usable = 0;
    for (const Found& f : g_found)
        if (!f.other_build && !f.busy) {
            usable++;
            if (!pick) pick = &f;
        }
    if (pick) {
        addr = Dotted(pick->ip);
        std::string who = pick->name.empty() ? addr : pick->name;
        msg = usable > 1 ? "Found " + std::to_string(usable) + " hosts - picked " + who + ". Search again or type another"
                         : "Found " + who + " - press JOIN LOBBY";
    } else if (!g_found.empty() && g_found[0].other_build) {
        msg = "Found " + (g_found[0].name.empty() ? std::string("a host") : g_found[0].name) +
              ", but it runs another version of the game";
    } else if (!g_found.empty()) {
        msg = "Found " + (g_found[0].name.empty() ? std::string("a host") : g_found[0].name) + ", but its lobby is full";
    } else {
        msg = "No host found. Is your friend hosting? You can type the address";
    }
    return 2;
}

std::string LocalAddrs() {
    Wsa();
    static std::string cached;
    static uint32_t at = 0;
    if (at && Ms() - at < 5000) return cached;
    at = Ms();
    std::vector<uint32_t> a;
    char name[256];
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    if (gethostname(name, sizeof(name)) == 0 && getaddrinfo(name, nullptr, &hints, &res) == 0) {
        for (addrinfo* r = res; r; r = r->ai_next) {
            uint32_t ip = ntohl(reinterpret_cast<const sockaddr_in*>(r->ai_addr)->sin_addr.s_addr);
            if ((ip >> 24) == 127u || (ip >> 16) == (169u << 8 | 254u)) continue;
            if (std::find(a.begin(), a.end(), ip) == a.end()) a.push_back(ip);
        }
        freeaddrinfo(res);
    }
#ifndef _WIN32
    INTERFACE_INFO ii[32];  // the host's name often leads to no address of the PC's own there
    DWORD bytes = 0;
    if (WSAIoctl(INVALID_SOCKET, SIO_GET_INTERFACE_LIST, nullptr, 0, ii, sizeof(ii), &bytes, nullptr, nullptr) == 0)
        for (size_t i = 0; i < bytes / sizeof(ii[0]); i++) {
            uint32_t ip = ntohl(ii[i].iiAddress.AddressIn.sin_addr.s_addr);
            if (!(ii[i].iiFlags & IFF_UP) || (ip >> 24) == 127u || (ip >> 16) == (169u << 8 | 254u)) continue;
            if (std::find(a.begin(), a.end(), ip) == a.end()) a.push_back(ip);
        }
#endif
    std::stable_sort(a.begin(), a.end(), [](uint32_t x, uint32_t y) { return Rank(x) < Rank(y); });
    cached.clear();
    for (size_t i = 0; i < a.size() && i < 2; i++) cached += (i ? ",  " : "") + Dotted(a[i]);
    return cached;
}

void Poll() {
    if (g_state != kGo) return;
    // the plan, then the restart: the host waits for its guests on the lobby's port and sends to their lobby
    // addresses first; a guest joins from its lobby's port
    std::string net, peers, players, me;
    {
        std::lock_guard<std::mutex> l(g_m);
        players = std::to_string(g_players);
        me = g_me;
        if (g_host) {
            net = "host:" + std::to_string(g_port) + ":" + std::to_string(g_npc);
            for (int k = 0; k < g_npc; k++) {
                char ip[64] = {};
                inet_ntop(AF_INET, &g_pc[k].addr.sin_addr, ip, sizeof(ip));
                peers += (k ? "," : "") + std::string(ip) + ":" + std::to_string(ntohs(g_pc[k].addr.sin_port));
            }
        } else {
            char ip[64] = {};
            inet_ntop(AF_INET, &g_pc[0].addr.sin_addr, ip, sizeof(ip));
            net = "join:" + std::string(ip) + ":" + std::to_string(ntohs(g_pc[0].addr.sin_port));
        }
    }
    int bound = g_bound;
    Close(false);
    SetEnv("HR_NETPLAY", net);
    SetEnv("HR_NETPLAY_PEER", peers);
    SetEnv("HR_NETPLAY_PLAYERS", players);
    SetEnv("HR_NETPLAY_NAME", me);
    SetEnv("HR_NETPLAY_LOCALPORT", g_host ? "" : std::to_string(bound));
    LOGR("lobby: restarting into the online game (%s)", net.c_str());
    Restart();
}

void RestartOffline() {
    netplay::Leave();
    Close(true);
    for (const char* v : {"HR_NETPLAY", "HR_NETPLAY_PEER", "HR_NETPLAY_PLAYERS", "HR_NETPLAY_NAME", "HR_NETPLAY_LOCALPORT",
                          "HR_NETPLAY_DELAY"})
        SetEnv(v, "");
    LOGR("lobby: leaving online play: restarting offline");
    Restart();
}

}  // namespace lobby
