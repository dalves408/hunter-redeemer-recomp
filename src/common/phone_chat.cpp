// The phone chat, see phone_chat.h. Ported from NHL Hitz Pro's phone_chat.c.
#define _CRT_RAND_S
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "app/lobby.h"
#include "app/netplay.h"
#include "core/log.h"
#include "phone_chat.h"
#include "phone_page.h"

#ifdef _WIN32
#pragma comment(lib, "ws2_32.lib")
#endif

namespace phone {

namespace {

std::atomic<int> g_state{0};
int g_port_want = 0, g_port = 0, g_wait_ms = 0;
std::mutex g_m;
char g_key[16] = {}, g_url[128] = {};
struct Client {
    uint32_t ip, seen;
} g_cl[8];

uint32_t Ms() { return uint32_t(GetTickCount64()); }

// --- the QR code: byte mode, error correction level L, versions 1-6, mask 0 -----------------------------------------
const unsigned char kEc[7] = {0, 7, 10, 15, 20, 26, 18};      // ec codewords per block
const unsigned char kBlocks[7] = {0, 1, 1, 1, 1, 1, 2};
const unsigned char kData[7] = {0, 19, 34, 55, 80, 108, 68};  // data codewords per block
const unsigned char kAlign[7] = {0, 0, 18, 22, 26, 30, 34};   // the second alignment position

unsigned Mul(unsigned x, unsigned y) {
    unsigned z = 0;
    for (int i = 7; i >= 0; i--) {
        z = (z << 1) ^ ((z >> 7) * 0x11D);
        z ^= ((y >> i) & 1) * x;
    }
    return z & 0xFF;
}

// --- the server -----------------------------------------------------------------------------------------------------
void SendAll(SOCKET c, const char* b, size_t n) {
    while (n) {
        int w = send(c, b, int(n > 65536 ? 65536 : n), 0);
        if (w <= 0) return;
        b += w;
        n -= size_t(w);
    }
}

void Reply(SOCKET c, int code, const char* type, const void* body, size_t n) {
    char h[256];
    int hn = std::snprintf(h, sizeof(h),
                           "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %u\r\nCache-Control: no-store\r\n"
                           "Connection: close\r\n\r\n",
                           code, code == 200 ? "OK" : code == 403 ? "Forbidden" : code == 409 ? "Conflict" : "Not Found",
                           type, unsigned(n));
    SendAll(c, h, size_t(hn));
    if (n) SendAll(c, static_cast<const char*>(body), n);
}

// key=value from a query string, into out (up to & or the end)
void QGet(const char* q, const char* key, char* out, size_t n) {
    size_t kl = std::strlen(key), i = 0;
    out[0] = 0;
    while (q && *q) {
        if (!std::strncmp(q, key, kl) && q[kl] == '=') {
            q += kl + 1;
            while (*q && *q != '&' && i + 1 < n) out[i++] = *q++;
            out[i] = 0;
            return;
        }
        q = std::strchr(q, '&');
        if (q) q++;
    }
}

// JSON text: quotes and backslashes escaped (the chat's text is already plain ASCII)
std::string J(const std::string& s) {
    std::string o = "\"";
    for (char ch : s) {
        if (ch == '"' || ch == '\\') o += '\\';
        if (static_cast<unsigned char>(ch) >= 32) o += ch;
    }
    return o + "\"";
}

std::string StateJson(unsigned since) {
    std::vector<lobby::Seat> pcs = lobby::Seats();
    std::string me, seats;
    int ns = 0;
    for (const lobby::Seat& p : pcs)
        for (int j = 0; j < p.players && ns < 4; j++, ns++) {
            std::string name = j ? p.name.substr(0, 28) + " " + std::to_string(j + 1) : p.name;
            if (p.you && me.empty()) me = p.name;
            seats += std::string(ns ? "," : "") + "{\"name\":" + J(name) + ",\"you\":" + (p.you ? "true" : "false") + "}";
        }
    unsigned total = lobby::Total();
    unsigned from = since > total ? 0 : since;
    if (total - from > 32) from = total - 32;
    std::string o = "{\"me\":" + J(me) + ",\"seats\":[" + seats + "],\"status\":" + J(lobby::Status()) +
                    ",\"n\":" + std::to_string(total) + ",\"reset\":" + (since > total ? "true" : "false") +
                    ",\"open\":" + (netplay::Active() ? "false" : "true") + ",\"lines\":[";
    bool first = true;
    for (unsigned i = from; i < total; i++) {
        lobby::Line l;
        if (!lobby::LineAt(i, l)) continue;
        std::string name = l.who == 1 ? me : l.who == 0 ? l.name : "";
        o += std::string(first ? "" : ",") + "{\"who\":" + std::to_string(l.who) + ",\"name\":" + J(name) +
             ",\"text\":" + J(l.text) + "}";
        first = false;
    }
    return o + "]}";
}

void Seen(uint32_t ip) {
    uint32_t now = Ms() | 1u;
    int old = 0;
    for (Client& c : g_cl)
        if (c.ip == ip) {
            c.seen = now;
            return;
        }
    for (int k = 0; k < 8; k++) {  // an empty slot, else the one heard from longest ago
        if (!g_cl[k].seen) {
            old = k;
            break;
        }
        if (now - g_cl[k].seen > now - g_cl[old].seen) old = k;
    }
    g_cl[old] = {ip, now};
}

void Serve(SOCKET c, uint32_t ip) {
    char b[4096], k[24], sv[16];
    int n = 0, need = -1;
    char* e = nullptr;
    for (;;) {  // the head, then the body its Content-Length gives
        int r = recv(c, b + n, int(sizeof(b)) - 1 - n, 0);
        if (r <= 0) break;
        n += r;
        b[n] = 0;
        if (need < 0 && (e = std::strstr(b, "\r\n\r\n"))) {
            const char* cl = std::strstr(b, "Content-Length:");
            if (!cl) cl = std::strstr(b, "content-length:");
            need = int(e + 4 - b) + (cl && cl < e ? std::atoi(cl + 15) : 0);
        }
        if ((need >= 0 && n >= need) || n >= int(sizeof(b)) - 1) break;
    }
    if (need < 0) return;
    e = std::strstr(b, "\r\n\r\n");
    char* body = e + 4;
    if (n > need) b[need] = 0;
    char* path = std::strchr(b, ' ');
    if (!path) return;
    *path++ = 0;
    char* q = std::strchr(path, ' ');
    if (q) *q = 0;
    q = std::strchr(path, '?');
    if (q) *q++ = 0;
    if (!std::strcmp(path, "/") || !std::strcmp(path, "/index.html")) {
        Reply(c, 200, "text/html; charset=utf-8", kPhonePage, kPhonePageLen);
        return;
    }
    if (std::strncmp(path, "/api/", 5)) {
        Reply(c, 404, "text/plain", "not here", 8);
        return;
    }
    QGet(q, "k", k, sizeof(k));
    if (!g_key[0] || std::strcmp(k, g_key)) {
        Reply(c, 403, "text/plain", "old code", 8);
        return;
    }
    Seen(ip);
    if (!std::strcmp(path, "/api/state") && !std::strcmp(b, "GET")) {
        QGet(q, "since", sv, sizeof(sv));
        std::string j = StateJson(unsigned(std::strtoul(sv, nullptr, 10)));
        Reply(c, 200, "application/json", j.data(), j.size());
    } else if (!std::strcmp(path, "/api/say") && !std::strcmp(b, "POST")) {
        char t[61];
        size_t m = 0;
        for (size_t i = 0; body[i] && body[i] != '\r' && body[i] != '\n' && m < 60; i++)
            if (static_cast<unsigned char>(body[i]) >= 32) t[m++] = body[i];
        t[m] = 0;
        if (m && lobby::Say(t)) Reply(c, 200, "text/plain", "ok", 2);
        else Reply(c, 409, "text/plain", "not sent", 8);
    } else {
        Reply(c, 404, "text/plain", "not here", 8);
    }
}

// the address for the link: this PC's home network one (192.168.x, 10.x, 172.16-31.x) before a VPN's
std::string PickAddr() {
    if (const char* v = std::getenv("HR_NETPLAY_BIND"); v && *v) return v;
    std::string all = lobby::LocalAddrs(), best;
    size_t at = 0;
    while (at < all.size()) {
        while (at < all.size() && (all[at] == ',' || all[at] == ' ')) at++;
        size_t e = all.find(',', at);
        std::string p = all.substr(at, e == std::string::npos ? std::string::npos : e - at);
        at = e == std::string::npos ? all.size() : e;
        if (p.empty()) continue;
        int a = 0, b = 0;
        std::sscanf(p.c_str(), "%d.%d", &a, &b);
        if (best.empty()) best = p;
        if (a == 192 && b == 168) return p;
        if (a == 10 || (a == 172 && b >= 16 && b <= 31)) best = p;
    }
    return best.empty() ? "127.0.0.1" : best;
}

void Thread() {
    SOCKET ls = INVALID_SOCKET;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (const char* v = std::getenv("HR_NETPLAY_BIND"); v && *v) inet_pton(AF_INET, v, &a.sin_addr);
    uint32_t t0 = Ms();
    for (int p = 0;;) {  // the port asked for (waiting for it a while), then the next ones
        int port = g_port_want + p;
        ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (ls == INVALID_SOCKET) break;
        a.sin_port = htons(uint16_t(port));
        if (bind(ls, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0 && listen(ls, 8) == 0) {
            g_port = port;
            break;
        }
        closesocket(ls);
        ls = INVALID_SOCKET;
        if (p == 0 && int(Ms() - t0) < g_wait_ms) {
            Sleep(250);
            continue;
        }
        if (++p >= 10) break;
    }
    if (ls == INVALID_SOCKET) {
        std::lock_guard<std::mutex> l(g_m);
        std::snprintf(g_url, sizeof(g_url), "Cannot use TCP ports %d-%d on this PC", g_port_want, g_port_want + 9);
        LOGR("phone: %s", g_url);
        g_state = -1;
        return;
    }
    {
        std::lock_guard<std::mutex> l(g_m);
        std::snprintf(g_url, sizeof(g_url), "http://%s:%d/#k=%s", PickAddr().c_str(), g_port, g_key);
    }
    LOGR("phone: chat page on TCP %d: %s", g_port, g_url);
    g_state = 2;
    for (;;) {
        sockaddr_in from{};
        int fl = sizeof(from);
        SOCKET c = accept(ls, reinterpret_cast<sockaddr*>(&from), &fl);
        if (c == INVALID_SOCKET) {
            Sleep(50);
            continue;
        }
        DWORD to = 2000;
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&to), sizeof(to));
        setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&to), sizeof(to));
        Serve(c, from.sin_addr.s_addr);
        shutdown(c, SD_SEND);
        closesocket(c);
    }
}

void NewKey(char* k, int n) {
    static const char A[] = "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789";
    for (int i = 0; i < n; i++) {
        unsigned r = 0;
        rand_s(&r);
        k[i] = A[r % (sizeof(A) - 1)];
    }
    k[n] = 0;
}

}  // namespace

int Qr(const char* text, unsigned char* mods, int max) {
    unsigned char cw[160], fin[200], div[32], ecc[2][32], fn[41 * 41];
    size_t len = std::strlen(text);
    int ver, cap = 0, bits = 0;
    for (ver = 1; ver <= 6; ver++) {
        cap = kBlocks[ver] * kData[ver];
        if (4 + 8 + 8 * int(len) <= cap * 8) break;
    }
    if (ver > 6) return 0;
    int n = ver * 4 + 17;
    if (n * n > max) return 0;
    int ec = kEc[ver], nb = kBlocks[ver], nd = kData[ver];
    // the data: mode 0100, the length, the bytes, a terminator, then pad bytes
    std::memset(cw, 0, sizeof(cw));
    auto put = [&](unsigned v, int nbits) {
        for (int b = nbits - 1; b >= 0; b--) {
            if ((v >> b) & 1) cw[bits >> 3] |= static_cast<unsigned char>(0x80 >> (bits & 7));
            bits++;
        }
    };
    put(4u, 4);
    put(unsigned(len), 8);
    for (size_t i = 0; i < len; i++) put(static_cast<unsigned char>(text[i]), 8);
    bits += cap * 8 - bits < 4 ? cap * 8 - bits : 4;
    bits = (bits + 7) / 8;
    for (int i = bits, k = 0; i < cap; i++, k++) cw[i] = k & 1 ? 0x11 : 0xEC;
    // Reed-Solomon: the divisor, then each block's remainder
    std::memset(div, 0, sizeof(div));
    div[ec - 1] = 1;
    unsigned root = 1;
    for (int i = 0; i < ec; i++) {
        for (int j = 0; j < ec; j++) {
            div[j] = static_cast<unsigned char>(Mul(div[j], root));
            if (j + 1 < ec) div[j] ^= div[j + 1];
        }
        root = Mul(root, 2);
    }
    for (int k = 0; k < nb; k++) {
        unsigned char* r = ecc[k];
        std::memset(r, 0, 32);
        for (int i = 0; i < nd; i++) {
            unsigned f = cw[k * nd + i] ^ r[0];
            std::memmove(r, r + 1, size_t(ec) - 1);
            r[ec - 1] = 0;
            for (int j = 0; j < ec; j++) r[j] ^= static_cast<unsigned char>(Mul(div[j], f));
        }
    }
    int k = 0;
    for (int i = 0; i < nd; i++)
        for (int j = 0; j < nb; j++) fin[k++] = cw[j * nd + i];
    for (int i = 0; i < ec; i++)
        for (int j = 0; j < nb; j++) fin[k++] = ecc[j][i];
    int total = k;
    // the fixed patterns
    std::memset(mods, 0, size_t(n) * n);
    std::memset(fn, 0, sizeof(fn));
    auto setf = [&](int x, int y, bool v) {
        mods[y * n + x] = v ? 1 : 0;
        fn[y * n + x] = 1;
    };
    for (int i = 0; i < n; i++) {
        setf(6, i, i % 2 == 0);
        setf(i, 6, i % 2 == 0);
    }
    const int cx[3] = {3, n - 4, 3}, cy[3] = {3, 3, n - 4};
    for (int f = 0; f < 3; f++)
        for (int j = -4; j <= 4; j++)
            for (int i = -4; i <= 4; i++) {
                int xx = cx[f] + i, yy = cy[f] + j, d = std::max(std::abs(i), std::abs(j));
                if (xx >= 0 && xx < n && yy >= 0 && yy < n) setf(xx, yy, d != 2 && d != 4);
            }
    if (ver >= 2) {  // versions 2-6: one alignment pattern
        int a = kAlign[ver];
        for (int j = -2; j <= 2; j++)
            for (int i = -2; i <= 2; i++) setf(a + i, a + j, std::max(std::abs(i), std::abs(j)) != 1);
    }
    {  // the format bits: level L (01), mask 0
        unsigned dat = 1u << 3, rem = dat;
        for (int i = 0; i < 10; i++) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
        unsigned fb = ((dat << 10) | rem) ^ 0x5412;
        auto FB = [&](int i) { return ((fb >> i) & 1) != 0; };
        for (int i = 0; i < 6; i++) setf(8, i, FB(i));
        setf(8, 7, FB(6));
        setf(8, 8, FB(7));
        setf(7, 8, FB(8));
        for (int i = 9; i < 15; i++) setf(14 - i, 8, FB(i));
        for (int i = 0; i < 8; i++) setf(n - 1 - i, 8, FB(i));
        for (int i = 8; i < 15; i++) setf(8, n - 15 + i, FB(i));
        setf(8, n - 8, true);
    }
    // the codewords, zigzag from the bottom right, then mask 0
    int i = 0;
    for (int right = n - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int y = 0; y < n; y++)
            for (int j = 0; j < 2; j++) {
                bool up = ((right + 1) & 2) == 0;
                int yy = up ? n - 1 - y : y, x = right - j;
                if (!fn[yy * n + x] && i < total * 8) {
                    mods[yy * n + x] = static_cast<unsigned char>((fin[i >> 3] >> (7 - (i & 7))) & 1);
                    i++;
                }
            }
    }
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++)
            if (!fn[y * n + x] && (x + y) % 2 == 0) mods[y * n + x] ^= 1;
    return n;
}

bool Start(int port, const std::string& key, int wait_ms) {
    if (g_state > 0) return true;
    static bool wsa = [] {
        WSADATA w;
        return WSAStartup(MAKEWORD(2, 2), &w) == 0;
    }();
    (void)wsa;
    {
        std::lock_guard<std::mutex> l(g_m);
        if (!key.empty()) std::snprintf(g_key, sizeof(g_key), "%.10s", key.c_str());
        else if (!g_key[0]) NewKey(g_key, 10);
        g_url[0] = 0;
    }
    g_port_want = port;
    g_wait_ms = wait_ms;
    g_state = 1;
    std::thread(Thread).detach();
    return true;
}

int State() { return g_state; }
std::string Url() {
    std::lock_guard<std::mutex> l(g_m);
    return g_url;
}
std::string Key() {
    std::lock_guard<std::mutex> l(g_m);
    return g_key;
}
int Port() { return g_port; }
int Count() {
    uint32_t now = Ms();
    int n = 0;
    for (const Client& c : g_cl)
        if (c.seen && now - c.seen < 5000) n++;
    return n;
}

}  // namespace phone
