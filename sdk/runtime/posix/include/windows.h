// Linux and Android: the Win32 calls the runtime's shared sources make, over POSIX and SDL3 (posix/win32.cpp). Only
// what they use; a file that is all Windows has its own version under posix/ instead.
#pragma once
#include <strings.h>
#include <sys/types.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <ctime>
#include <string>

#include "win_types.h"

#define LOWORD(v) uint16_t(uintptr_t(v) & 0xFFFF)
#define HIWORD(v) uint16_t(uintptr_t(v) >> 16 & 0xFFFF)
#define _TRUNCATE size_t(-1)

struct SYSTEMTIME {
    WORD wYear, wMonth, wDayOfWeek, wDay, wHour, wMinute, wSecond, wMilliseconds;
};

ULONGLONG GetTickCount64();
inline DWORD GetTickCount() { return DWORD(GetTickCount64()); }
void Sleep(DWORD ms);
void GetLocalTime(SYSTEMTIME* t);
BOOL QueryPerformanceCounter(LARGE_INTEGER* v);
BOOL QueryPerformanceFrequency(LARGE_INTEGER* v);

DWORD GetCurrentProcessId();
DWORD GetCurrentThreadId();
inline HANDLE GetCurrentThread() { return nullptr; }
enum {
    THREAD_PRIORITY_IDLE = -15,
    THREAD_PRIORITY_LOWEST = -2,
    THREAD_PRIORITY_BELOW_NORMAL = -1,
    THREAD_PRIORITY_NORMAL = 0,
    THREAD_PRIORITY_ABOVE_NORMAL = 1,
    THREAD_PRIORITY_HIGHEST = 2,
    THREAD_PRIORITY_TIME_CRITICAL = 15,
};
BOOL SetThreadPriority(HANDLE current, int priority);  // the calling thread's; a rise needs a privilege, else nothing

// a variable's length with its end, 0 when unset
BOOL SetEnvironmentVariableA(const char* name, const char* value);  // null takes it away
inline int _putenv_s(const char* name, const char* value) { return setenv(name, value, 1); }
DWORD GetEnvironmentVariableW(const wchar_t* name, wchar_t* out, DWORD size);
void OutputDebugStringA(const char* s);

// ---- the window (posix/window.cpp), whose events reach GameInfo::message as Windows' messages, at the drawable's size

enum {
    WM_ACTIVATE = 0x06, WM_KILLFOCUS = 0x08, WM_SETCURSOR = 0x20, WM_KEYDOWN = 0x100, WM_KEYUP = 0x101, WM_CHAR = 0x102,
    WM_SYSKEYDOWN = 0x104, WM_SYSKEYUP = 0x105, WM_SYSCHAR = 0x106, WM_MOUSEMOVE = 0x200, WM_LBUTTONDOWN = 0x201, WM_LBUTTONUP = 0x202,
    WM_RBUTTONDOWN = 0x204, WM_RBUTTONUP = 0x205, WM_MBUTTONDOWN = 0x207, WM_MBUTTONUP = 0x208, WM_MOUSEWHEEL = 0x20A,
    WM_CLOSE = 0x10, WM_SIZE = 0x05, WM_APP = 0x8000, WM_TIMER = 0x113, WM_LBUTTONDBLCLK = 0x203,
};
enum { HTCLIENT = 1, WHEEL_DELTA = 120, WA_INACTIVE = 0 };
#define GET_WHEEL_DELTA_WPARAM(wp) SHORT(HIWORD(wp))
#define GET_X_LPARAM(lp) int(SHORT(LOWORD(lp)))
#define GET_Y_LPARAM(lp) int(SHORT(HIWORD(lp)))
#define MAKELPARAM(a, b) LPARAM(uint32_t(uint16_t(a)) | uint32_t(uint16_t(b)) << 16)
BOOL PostMessageW(HWND w, UINT msg, WPARAM wp, LPARAM lp);  // handled on the window thread, like its events
BOOL GetCursorPos(POINT* p);                                // in the window already
inline BOOL ScreenToClient(HWND, POINT*) { return TRUE; }
inline BOOL PtInRect(const RECT* r, POINT p) { return p.x >= r->left && p.x < r->right && p.y >= r->top && p.y < r->bottom; }
inline int MulDiv(int a, int b, int c) { return c ? int((int64_t(a) * b + c / 2) / c) : -1; }
inline UINT GetDpiForWindow(HWND) { return 96; }  // sizes follow the drawable, whose pixels are the screen's

BOOL GetClientRect(HWND w, RECT* r);
SHORT GetAsyncKeyState(int vk);
HWND GetForegroundWindow();  // the game's window while it has the keyboard

enum {
    MB_OK = 0, MB_YESNOCANCEL = 3, MB_YESNO = 4, MB_ICONERROR = 0x10, MB_ICONWARNING = 0x30, MB_ICONINFORMATION = 0x40,
    MB_DEFBUTTON2 = 0x100, MB_TOPMOST = 0x40000,
};
enum { IDOK = 1, IDCANCEL = 2, IDYES = 6, IDNO = 7 };
int MessageBoxW(HWND owner, const wchar_t* text, const wchar_t* title, UINT flags);

// virtual keys, by Windows' numbers
enum {
    VK_LBUTTON = 1, VK_RBUTTON = 2, VK_MBUTTON = 4, VK_XBUTTON1 = 5, VK_XBUTTON2 = 6, VK_BACK = 8, VK_TAB = 9,
    VK_RETURN = 13, VK_SHIFT = 16, VK_CONTROL = 17, VK_MENU = 18, VK_PAUSE = 19, VK_CAPITAL = 20, VK_ESCAPE = 27,
    VK_SPACE = 32, VK_PRIOR = 33, VK_NEXT = 34, VK_END = 35, VK_HOME = 36, VK_LEFT = 37, VK_UP = 38, VK_RIGHT = 39,
    VK_DOWN = 40, VK_INSERT = 45, VK_DELETE = 46, VK_NUMPAD0 = 96, VK_MULTIPLY = 106, VK_ADD = 107, VK_SUBTRACT = 109,
    VK_DECIMAL = 110, VK_DIVIDE = 111, VK_F1 = 112, VK_F2, VK_F3, VK_F4, VK_F5, VK_F6, VK_F7, VK_F8, VK_F9, VK_F10,
    VK_F11, VK_F12, VK_LSHIFT = 160, VK_RSHIFT, VK_LCONTROL, VK_RCONTROL, VK_LMENU, VK_RMENU,
    VK_OEM_1 = 186, VK_OEM_PLUS, VK_OEM_COMMA, VK_OEM_MINUS, VK_OEM_PERIOD, VK_OEM_2, VK_OEM_3, VK_OEM_4 = 219, VK_OEM_5,
    VK_OEM_6, VK_OEM_7,
};

// ---- the C runtime's own names --------------------------------------------------------------------------------------

std::string Narrow(const wchar_t* s);  // UTF-8
std::wstring Widen(const char* s);

FILE* _wfopen(const char* path, const wchar_t* mode);  // std::filesystem::path::c_str()
FILE* _wfopen(const wchar_t* path, const wchar_t* mode);
inline int _stricmp(const char* a, const char* b) { return strcasecmp(a, b); }
inline int _strnicmp(const char* a, const char* b, size_t n) { return strncasecmp(a, b, n); }
inline int _wcsicmp(const wchar_t* a, const wchar_t* b) { return wcscasecmp(a, b); }
inline int _wcsnicmp(const wchar_t* a, const wchar_t* b, size_t n) { return wcsncasecmp(a, b, n); }
inline int _wtoi(const wchar_t* s) { return int(std::wcstol(s, nullptr, 10)); }
inline int _fseeki64(FILE* f, int64_t at, int from) { return fseeko(f, off_t(at), from); }
inline int64_t _ftelli64(FILE* f) { return ftello(f); }

// uncompressed .bmp headers (captures)
#pragma pack(push, 2)
struct BITMAPFILEHEADER {
    WORD bfType;
    DWORD bfSize;
    WORD bfReserved1, bfReserved2;
    DWORD bfOffBits;
};
#pragma pack(pop)
struct BITMAPINFOHEADER {
    DWORD biSize;
    LONG biWidth, biHeight;
    WORD biPlanes, biBitCount;
    DWORD biCompression, biSizeImage;
    LONG biXPelsPerMeter, biYPelsPerMeter;
    DWORD biClrUsed, biClrImportant;
};
enum { BI_RGB = 0 };

// the mouse cursor (posix/window.cpp), on the window's thread
using HCURSOR = void*;
enum { IDC_ARROW = 32512, IDC_CROSS = 32515 };
HCURSOR CreateColorCursor(const uint32_t* bgra, int size, int hot_x, int hot_y);
HCURSOR LoadCursorW(HINSTANCE, int id);
void SetCursor(HCURSOR c);  // null: hidden
HWND WindowFromPoint(POINT p);

// timers send WM_TIMER from the window's loop (window thread); none has a procedure
UINT_PTR SetTimer(HWND, UINT_PTR id, UINT ms, void*);
BOOL KillTimer(HWND, UINT_PTR id);
inline BOOL ClientToScreen(HWND, POINT*) { return TRUE; }  // the screen's coordinates are the window's here
BOOL IsIconic(HWND);
inline HANDLE GetCurrentProcess() { return nullptr; }
inline BOOL TerminateProcess(HANDLE, UINT code) { _exit(int(code)); }

inline int rand_s(unsigned* v) { return getentropy(v, sizeof(*v)); }
enum { MOVEFILE_REPLACE_EXISTING = 1 };
inline BOOL MoveFileExW(const char* from, const char* to, DWORD) { return std::rename(from, to) == 0; }
inline int _wremove(const char* path) { return std::remove(path); }

#include "gdi.h"
