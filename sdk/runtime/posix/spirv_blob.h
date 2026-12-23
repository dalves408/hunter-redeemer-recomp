#pragma once
// What "compiled shader code" is on Linux and Android: SPIR-V with what D3D11 reads out of DXBC in front of it
#include <cstdint>

namespace d3dvk {

constexpr uint32_t kBlobMagic = 0x56535248;  // "HRSV"
constexpr uint32_t kBlobVersion = 1;

// the one descriptor set every pipeline shares: constant buffers b0 and b1 per stage, then the pixel shader's textures
// and samplers
constexpr uint32_t kTextureSlots = 4;
constexpr uint32_t kUbosPerStage = 2;
enum Stage : uint32_t { kStagePixel, kStageVertex, kStageGeometry, kStages };
constexpr uint32_t kUboSlots = kUbosPerStage * kStages;
constexpr uint32_t kBindTexture = kUboSlots;
constexpr uint32_t kBindSampler = kBindTexture + kTextureSlots;

enum TexDim : uint8_t { kDimNone, kDim2D, kDim3D, kDimCube };

struct BlobInput {
    char name[16];  // upper case, without its index
    uint32_t index, location;
};
struct BlobHeader {
    uint32_t magic, version, stage, words;  // words of SPIR-V follow the header
    uint32_t ninputs;
    BlobInput inputs[16];
    uint8_t dims[kTextureSlots];  // TexDim of each texture the code declares
};

}  // namespace d3dvk
