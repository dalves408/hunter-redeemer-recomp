// The HLSL compiler, loaded at run time (gpu/hlsl.h)

#include "gpu/hlsl.h"

#include <mutex>

#include "app/app.h"
#include "core/log.h"

namespace gpu::hlsl {

namespace {

using CompileFn = HRESULT(WINAPI*)(const void*, SIZE_T, const char*, const D3D_SHADER_MACRO*, ID3DInclude*,
                                   const char*, const char*, UINT, UINT, ID3DBlob**, ID3DBlob**);
using CreateBlobFn = HRESULT(WINAPI*)(SIZE_T, ID3DBlob**);

CompileFn g_compile = nullptr;
CreateBlobFn g_create_blob = nullptr;
std::once_flag g_once;

void Load() {
    std::call_once(g_once, [] {
        std::filesystem::path own = app::ExeDir() / L"hr_d3dcompiler_47.dll";
        HMODULE m = LoadLibraryExW(own.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        const char* from = "hr_d3dcompiler_47.dll";
        if (!m) {
            m = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            from = "the system's d3dcompiler_47.dll";
        }
        if (m) {
            g_compile = reinterpret_cast<CompileFn>(GetProcAddress(m, "D3DCompile"));
            g_create_blob = reinterpret_cast<CreateBlobFn>(GetProcAddress(m, "D3DCreateBlob"));
        }
        if (g_compile && g_create_blob)
            LOGR("hlsl: compiler from %s%s", from, UnderWine() ? " (under Wine)" : "");
        else
            LOGE("hlsl: no HLSL compiler (hr_d3dcompiler_47.dll or d3dcompiler_47.dll); nothing can be drawn");
    });
}

}  // namespace

HRESULT Compile(const void* src, size_t size, const char* name, const char* entry, const char* target, UINT flags,
                ID3DBlob** code, ID3DBlob** err) {
    Load();
    if (!g_compile) return E_NOTIMPL;
    return g_compile(src, size, name, nullptr, nullptr, entry, target, flags, 0, code, err);
}

HRESULT CreateBlob(size_t size, ID3DBlob** blob) {
    Load();
    if (!g_create_blob) return E_NOTIMPL;
    return g_create_blob(size, blob);
}

bool UnderWine() {
    static const bool wine = [] {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        return ntdll && GetProcAddress(ntdll, "wine_get_version");
    }();
    return wine;
}

}  // namespace gpu::hlsl
