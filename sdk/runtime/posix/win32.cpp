// Linux and Android: the calls posix/include/windows.h and winsock2.h declare, but for the window's (window.cpp)
#include <pthread.h>
#include <sys/resource.h>
#include <sys/syscall.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <thread>

#include "app/app.h"
#include "posix/include/winsock2.h"
#include "posix/include/windows.h"

ULONGLONG GetTickCount64() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return ULONGLONG(t.tv_sec) * 1000 + ULONGLONG(t.tv_nsec) / 1000000;
}
void Sleep(DWORD ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
void GetLocalTime(SYSTEMTIME* t) {
    timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    tm l{};
    localtime_r(&now.tv_sec, &l);
    *t = {WORD(l.tm_year + 1900), WORD(l.tm_mon + 1), WORD(l.tm_wday), WORD(l.tm_mday),
          WORD(l.tm_hour),        WORD(l.tm_min),     WORD(l.tm_sec),  WORD(now.tv_nsec / 1000000)};
}
BOOL QueryPerformanceCounter(LARGE_INTEGER* v) {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    v->QuadPart = LONGLONG(t.tv_sec) * 1000000000 + t.tv_nsec;
    return TRUE;
}
BOOL QueryPerformanceFrequency(LARGE_INTEGER* v) {
    v->QuadPart = 1000000000;
    return TRUE;
}
DWORD GetCurrentProcessId() { return DWORD(getpid()); }
DWORD GetCurrentThreadId() { return DWORD(syscall(SYS_gettid)); }
BOOL SetThreadPriority(HANDLE, int priority) {
    int nice = priority >= THREAD_PRIORITY_TIME_CRITICAL ? -15 : priority <= THREAD_PRIORITY_IDLE ? 19 : -5 * priority;
    return setpriority(PRIO_PROCESS, id_t(GetCurrentThreadId()), nice) == 0;
}

BOOL SetEnvironmentVariableA(const char* name, const char* value) {
    return (value ? setenv(name, value, 1) : unsetenv(name)) == 0;
}
DWORD GetEnvironmentVariableW(const wchar_t* name, wchar_t* out, DWORD size) {
    const char* v = std::getenv(Narrow(name).c_str());
    if (!v) return 0;
    std::wstring w = Widen(v);
    if (w.size() >= size) return DWORD(w.size() + 1);
    std::wmemcpy(out, w.c_str(), w.size() + 1);
    return DWORD(w.size());
}
void OutputDebugStringA(const char* s) { std::fputs(s, stderr); }

// UTF-32 there, UTF-8 here; a byte that is not UTF-8 stays itself
std::string Narrow(const wchar_t* s) {
    std::string out;
    for (; *s; s++) {
        uint32_t c = uint32_t(*s);
        if (c < 0x80) {
            out += char(c);
        } else if (c < 0x800) {
            out += char(0xC0 | c >> 6);
            out += char(0x80 | (c & 63));
        } else if (c < 0x10000) {
            out += char(0xE0 | c >> 12);
            out += char(0x80 | (c >> 6 & 63));
            out += char(0x80 | (c & 63));
        } else {
            out += char(0xF0 | c >> 18);
            out += char(0x80 | (c >> 12 & 63));
            out += char(0x80 | (c >> 6 & 63));
            out += char(0x80 | (c & 63));
        }
    }
    return out;
}
std::wstring Widen(const char* s) {
    std::wstring out;
    for (const uint8_t* p = reinterpret_cast<const uint8_t*>(s); *p;) {
        int n = *p >= 0xF0 ? 3 : *p >= 0xE0 ? 2 : *p >= 0xC0 ? 1 : 0;
        uint32_t c = n == 3 ? *p & 7 : n == 2 ? *p & 15 : n == 1 ? *p & 31 : *p;
        int i = 1;
        for (; i <= n && (p[i] & 0xC0) == 0x80; i++) c = c << 6 | (p[i] & 63);
        if (i <= n) c = *p, i = 1;
        out += wchar_t(c);
        p += n ? i : 1;
    }
    return out;
}
FILE* _wfopen(const char* path, const wchar_t* mode) { return std::fopen(path, (Narrow(mode) + "e").c_str()); }
FILE* _wfopen(const wchar_t* path, const wchar_t* mode) { return _wfopen(Narrow(path).c_str(), mode); }

int MessageBoxW(HWND owner, const wchar_t* text, const wchar_t* title, UINT flags) {
    std::string body = Narrow(text), head = Narrow(title);
    std::fprintf(stderr, "%s: %s\n", head.c_str(), body.c_str());
    if (!SDL_WasInit(SDL_INIT_VIDEO)) SDL_InitSubSystem(SDL_INIT_VIDEO);
    bool ask = (flags & 15) == MB_YESNO || (flags & 15) == MB_YESNOCANCEL;
    std::vector<SDL_MessageBoxButtonData> b;
    bool second = flags & MB_DEFBUTTON2;
    if (ask) {
        b.push_back({second ? 0u : SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, IDYES, "Yes"});
        b.push_back({second ? SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT : 0u, IDNO, "No"});
        if ((flags & 15) == MB_YESNOCANCEL) b.push_back({SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, IDCANCEL, "Cancel"});
    } else {
        b.push_back({SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, IDOK, "OK"});
    }
    SDL_MessageBoxData d{};
    d.flags = (flags & 0x70) == MB_ICONERROR ? SDL_MESSAGEBOX_ERROR : (flags & 0x70) == MB_ICONWARNING ? SDL_MESSAGEBOX_WARNING
                                                                                                    : SDL_MESSAGEBOX_INFORMATION;
    d.window = owner;
    d.title = head.c_str();
    d.message = body.c_str();
    d.numbuttons = int(b.size());
    d.buttons = b.data();
    int hit = -1;
    if (!SDL_ShowMessageBox(&d, &hit) || hit < 0) return ask ? ((flags & 15) == MB_YESNO ? IDNO : IDCANCEL) : IDOK;
    return hit;
}

// ---- sockets -------------------------------------------------------------------------------------------------------

int WSAGetLastError() {
    switch (errno) {
        case 0: return 0;
        case EINTR: return WSAEINTR;
        case EBADF:
        case ENOTSOCK: return WSAENOTSOCK;
        case EACCES:
        case EPERM: return WSAEACCES;
        case EFAULT: return WSAEFAULT;
        case EINVAL: return WSAEINVAL;
        case EMFILE: return WSAEMFILE;
        case EAGAIN:
        case EINPROGRESS: return WSAEWOULDBLOCK;  // Winsock's connect says so too
        case EALREADY: return WSAEALREADY;
        case EDESTADDRREQ: return WSAEDESTADDRREQ;
        case EMSGSIZE: return WSAEMSGSIZE;
        case EPROTOTYPE: return WSAEPROTOTYPE;
        case ENOPROTOOPT: return WSAENOPROTOOPT;
        case EPROTONOSUPPORT: return WSAEPROTONOSUPPORT;
        case EOPNOTSUPP: return WSAEOPNOTSUPP;
        case EAFNOSUPPORT: return WSAEAFNOSUPPORT;
        case EADDRINUSE: return WSAEADDRINUSE;
        case EADDRNOTAVAIL: return WSAEADDRNOTAVAIL;
        case ENETDOWN: return WSAENETDOWN;
        case ENETUNREACH: return WSAENETUNREACH;
        case ECONNABORTED: return WSAECONNABORTED;
        case EPIPE:
        case ECONNRESET: return WSAECONNRESET;
        case ENOBUFS: return WSAENOBUFS;
        case EISCONN: return WSAEISCONN;
        case ENOTCONN: return WSAENOTCONN;
        case ETIMEDOUT: return WSAETIMEDOUT;
        case ECONNREFUSED: return WSAECONNREFUSED;
        case EHOSTUNREACH: return WSAEHOSTUNREACH;
        default: return WSAEINVAL;
    }
}

static bool HostOption(int& level, int& option) {
    if (level != 0xFFFF) return true;
    level = SOL_SOCKET;
    switch (option) {
        case 0x0004: option = SO_REUSEADDR; return true;
        case 0x0008: option = SO_KEEPALIVE; return true;
        case 0x0020: option = SO_BROADCAST; return true;
        case 0x0080: option = SO_LINGER; return true;
        case 0x1001: option = SO_SNDBUF; return true;
        case 0x1002: option = SO_RCVBUF; return true;
        case 0x1005: option = SO_SNDTIMEO; return true;
        case 0x1006: option = SO_RCVTIMEO; return true;
        case 0x1007: option = SO_ERROR; return true;
        case 0x1008: option = SO_TYPE; return true;
        default: errno = ENOPROTOOPT; return false;
    }
}
int setsockopt(SOCKET s, int level, int option, const char* v, int len) {
    if (!HostOption(level, option)) return SOCKET_ERROR;
    if (level == SOL_SOCKET && (option == SO_RCVTIMEO || option == SO_SNDTIMEO) && len == 4) {  // milliseconds there
        DWORD ms;
        std::memcpy(&ms, v, 4);
        timeval t{time_t(ms / 1000), suseconds_t(ms % 1000 * 1000)};
        return ::setsockopt(s, level, option, static_cast<const void*>(&t), socklen_t(sizeof(t)));
    }
    if (level == SOL_SOCKET && option == SO_LINGER && len == 4) {  // two shorts there
        uint16_t w[2];
        std::memcpy(w, v, 4);
        linger l{w[0], w[1]};
        return ::setsockopt(s, level, option, static_cast<const void*>(&l), socklen_t(sizeof(l)));
    }
    return ::setsockopt(s, level, option, static_cast<const void*>(v), socklen_t(len));
}
int getsockopt(SOCKET s, int level, int option, char* v, int* len) {
    if (!HostOption(level, option)) return SOCKET_ERROR;
    socklen_t l = socklen_t(*len);
    int r = ::getsockopt(s, level, option, static_cast<void*>(v), &l);
    *len = int(l);
    if (r == 0 && level == SOL_SOCKET && option == SO_ERROR && l == 4) {
        int e;
        std::memcpy(&e, v, 4);
        errno = e;
        e = e ? WSAGetLastError() : 0;
        std::memcpy(v, &e, 4);
    }
    return r;
}

int WSAIoctl(SOCKET, DWORD code, const void*, DWORD, void* out, DWORD out_len, DWORD* got, void*, void*) {
    if (got) *got = 0;
    if (code != SIO_GET_INTERFACE_LIST) return 0;
    ifaddrs* list = nullptr;
    if (getifaddrs(&list)) return SOCKET_ERROR;
    auto* ii = static_cast<INTERFACE_INFO*>(out);
    DWORD n = 0;
    for (ifaddrs* i = list; i && (n + 1) * sizeof(*ii) <= out_len; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !i->ifa_netmask) continue;
        ii[n] = {};
        ii[n].iiFlags = i->ifa_flags;  // IFF_UP and IFF_LOOPBACK are net/if.h's on both sides
        std::memcpy(&ii[n].iiAddress, i->ifa_addr, sizeof(sockaddr_in));
        std::memcpy(&ii[n].iiNetmask, i->ifa_netmask, sizeof(sockaddr_in));
        n++;
    }
    freeifaddrs(list);
    if (got) *got = n * DWORD(sizeof(*ii));
    return 0;
}
