// HostOpen (host_file.h): fopen with FILE_SHARE_DELETE. Kept apart from files.cpp so <windows.h> stays out of the
// kernel's own names.
#include "kernel/host_file.h"

#include <fcntl.h>
#include <io.h>

#include <cstring>
#include <filesystem>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace kernel {

FILE* HostOpen(const std::string& path, const char* mode) {
    bool write = std::strchr(mode, '+') || std::strchr(mode, 'w');
    bool create = std::strchr(mode, 'w') != nullptr;
    DWORD access = GENERIC_READ | (write ? GENERIC_WRITE : 0);
    DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    std::wstring wide = std::filesystem::path(path).wstring();
    HANDLE h = CreateFileW(wide.c_str(), access, share, nullptr, create ? CREATE_ALWAYS : OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return nullptr;
    int fd = _open_osfhandle(reinterpret_cast<intptr_t>(h), _O_BINARY | (write ? _O_RDWR : _O_RDONLY));
    if (fd < 0) {
        CloseHandle(h);
        return nullptr;
    }
    FILE* fp = _fdopen(fd, mode);
    if (!fp) _close(fd);  // closes the handle too
    return fp;
}

}  // namespace kernel
