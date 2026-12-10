#pragma once
// The HLSL compiler, loaded at run time. The game ships Microsoft's d3dcompiler_47.dll beside it as
// hr_d3dcompiler_47.dll and loads that first: under Wine/Proton the name d3dcompiler_47 resolves to Wine's own
// compiler, which cannot build the game's shaders (a black screen with sound), and a name of our own is never
// overridden. Without the private copy the system's d3dcompiler_47.dll is used.

#include <d3dcommon.h>
#include <windows.h>

#include <cstddef>

namespace gpu::hlsl {

HRESULT Compile(const void* src, size_t size, const char* name, const char* entry, const char* target, UINT flags,
                ID3DBlob** code, ID3DBlob** err);
HRESULT CreateBlob(size_t size, ID3DBlob** blob);

// running under Wine (Proton on Linux and the Steam Deck)
bool UnderWine();

}  // namespace gpu::hlsl
