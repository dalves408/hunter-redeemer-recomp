// Linux and Android: the Windows types and result codes the runtime's sources name
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

using BYTE = uint8_t;
using UINT8 = uint8_t;
using WORD = uint16_t;
using SHORT = int16_t;
using USHORT = uint16_t;
using INT = int;
using UINT = unsigned;
using BOOL = int;
using LONG = int32_t;
using ULONG = uint32_t;
using DWORD = uint32_t;
using UINT32 = uint32_t;
using UINT64 = uint64_t;
using LONGLONG = long long;
using ULONGLONG = unsigned long long;
using DWORD64 = uint64_t;
using SIZE_T = size_t;
using FLOAT = float;
using HRESULT = int32_t;
using WCHAR = wchar_t;
using CHAR = char;
using LPCSTR = const char*;
using LPCWSTR = const wchar_t*;
using LPCVOID = const void*;
using HANDLE = void*;
using HMODULE = void*;
using HINSTANCE = void*;
using HWND = struct SDL_Window*;  // app::Window()
using WPARAM = uintptr_t;
using LPARAM = intptr_t;
using LRESULT = intptr_t;
using UINT_PTR = uintptr_t;
using ULONG_PTR = uintptr_t;
struct SIZE {
    LONG cx, cy;
};

#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
#define WINAPI
#define ZeroMemory(p, n) std::memset((p), 0, (n))
#define CALLBACK
#define MAX_PATH 260

struct RECT {
    LONG left, top, right, bottom;
};
struct POINT {
    LONG x, y;
};
union LARGE_INTEGER {
    struct {
        DWORD LowPart;
        LONG HighPart;
    };
    LONGLONG QuadPart;
};
struct LUID {
    DWORD LowPart;
    LONG HighPart;
};

constexpr HRESULT S_OK = 0;
constexpr HRESULT S_FALSE = 1;
constexpr HRESULT E_FAIL = HRESULT(0x80004005);
constexpr HRESULT E_NOTIMPL = HRESULT(0x80004001);
constexpr HRESULT E_NOINTERFACE = HRESULT(0x80004002);
constexpr HRESULT E_INVALIDARG = HRESULT(0x80070057);
constexpr HRESULT E_OUTOFMEMORY = HRESULT(0x8007000E);
#define SUCCEEDED(hr) (HRESULT(hr) >= 0)
#define FAILED(hr) (HRESULT(hr) < 0)

// an interface's identity: the address of a tag of its own (one executable, nothing crosses a library)
struct IID {
    const void* tag;
    bool operator==(const IID&) const = default;
};
using GUID = IID;
using REFIID = const IID&;
template <class T>
inline char g_iid_tag;
template <class T>
const IID& IidOf() {
    static const IID id{&g_iid_tag<T>};
    return id;
}
#define __uuidof(T) IidOf<T>()
template <class T>
const IID& IidOfPointer(T**) {
    return IidOf<T>();
}
#define IID_PPV_ARGS(pp) IidOfPointer(pp), reinterpret_cast<void**>(pp)

struct IUnknown {
    virtual HRESULT QueryInterface(REFIID iid, void** out) = 0;
    virtual ULONG AddRef() = 0;
    virtual ULONG Release() = 0;

protected:
    virtual ~IUnknown() = default;
};
