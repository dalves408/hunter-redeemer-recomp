// Linux and Android: Winsock as the network code calls it, over BSD sockets
#pragma once
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cerrno>

#include "win_types.h"

using SOCKET = int;
constexpr SOCKET INVALID_SOCKET = -1;
constexpr int SOCKET_ERROR = -1;
enum { SD_RECEIVE = SHUT_RD, SD_SEND = SHUT_WR, SD_BOTH = SHUT_RDWR };

struct WSADATA {};
#define MAKEWORD(a, b) WORD((a) | (b) << 8)
inline int WSAStartup(WORD, WSADATA*) { return 0; }

// Windows' numbers: the console's software reads them
enum {
    WSA_OPERATION_ABORTED = 995, WSA_IO_INCOMPLETE = 996, WSA_IO_PENDING = 997,
    WSAEINTR = 10004, WSAEBADF = 10009, WSAEACCES = 10013, WSAEFAULT = 10014, WSAEINVAL = 10022, WSAEMFILE = 10024,
    WSAEWOULDBLOCK = 10035, WSAEINPROGRESS = 10036, WSAEALREADY = 10037, WSAENOTSOCK = 10038, WSAEDESTADDRREQ = 10039,
    WSAEMSGSIZE = 10040, WSAEPROTOTYPE = 10041, WSAENOPROTOOPT = 10042, WSAEPROTONOSUPPORT = 10043,
    WSAESOCKTNOSUPPORT = 10044, WSAEOPNOTSUPP = 10045, WSAEAFNOSUPPORT = 10047, WSAEADDRINUSE = 10048,
    WSAEADDRNOTAVAIL = 10049, WSAENETDOWN = 10050, WSAENETUNREACH = 10051, WSAECONNABORTED = 10053,
    WSAECONNRESET = 10054, WSAENOBUFS = 10055, WSAEISCONN = 10056, WSAENOTCONN = 10057, WSAESHUTDOWN = 10058,
    WSAETIMEDOUT = 10060, WSAECONNREFUSED = 10061, WSAEHOSTUNREACH = 10065, WSANOTINITIALISED = 10093,
    WSAHOST_NOT_FOUND = 11001,
};
int WSAGetLastError();

inline int closesocket(SOCKET s) { return ::close(s); }
inline int ioctlsocket(SOCKET s, long cmd, u_long* v) {
    int i = int(*v);
    int r = ::ioctl(s, (unsigned long)(cmd), &i);
    *v = u_long(i);
    return r;
}

// sockets do not outlive a relaunch (exec)
inline SOCKET WinSocket(int af, int type, int proto) { return ::socket(af, type | SOCK_CLOEXEC, proto); }
#define socket WinSocket
// Winsock ignores the first argument
inline int WinSelect(int, fd_set* r, fd_set* w, fd_set* e, timeval* t) { return ::select(FD_SETSIZE, r, w, e, t); }
#define select WinSelect

// lengths are int there, and options may come from the console's software in Windows' numbers
inline int recvfrom(SOCKET s, char* b, int n, int flags, sockaddr* from, int* len) {
    socklen_t l = len ? socklen_t(*len) : 0;
    int r = int(::recvfrom(s, b, size_t(n), flags, from, len ? &l : nullptr));
    if (len) *len = int(l);
    return r;
}
inline SOCKET accept(SOCKET s, sockaddr* from, int* len) {
    socklen_t l = len ? socklen_t(*len) : 0;
    int r = ::accept4(s, from, len ? &l : nullptr, SOCK_CLOEXEC);
    if (len) *len = int(l);
    return r;
}
inline int getsockname(SOCKET s, sockaddr* a, int* len) {
    socklen_t l = socklen_t(*len);
    int r = ::getsockname(s, a, &l);
    *len = int(l);
    return r;
}
inline int getpeername(SOCKET s, sockaddr* a, int* len) {
    socklen_t l = socklen_t(*len);
    int r = ::getpeername(s, a, &l);
    *len = int(l);
    return r;
}
int setsockopt(SOCKET s, int level, int option, const char* v, int len);
int getsockopt(SOCKET s, int level, int option, char* v, int* len);

// the two WSAIoctl calls the code makes: SIO_UDP_CONNRESET, which Linux behaves like already, and the networks
#define IOC_VENDOR 0x18000000u
#define _WSAIOW(x, y) (0x80000000u | (x) | (y))
#define SIO_GET_INTERFACE_LIST 0x4004747Fu
union sockaddr_gen {
    sockaddr Address;
    sockaddr_in AddressIn;
};
struct INTERFACE_INFO {
    u_long iiFlags;
    sockaddr_gen iiAddress, iiBroadcastAddress, iiNetmask;
};
int WSAIoctl(SOCKET s, DWORD code, const void* in, DWORD in_len, void* out, DWORD out_len, DWORD* got, void*, void*);
