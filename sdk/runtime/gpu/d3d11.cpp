// Direct3D 11 renderer: draws what the title handed the XDK's Direct3D 8 with the HLSL that shaders.cpp writes.
// A port of the SDK's Direct3D 12 renderer: the console path (targets in guest memory, readbacks, the texture cache,
// reversed depth, the shader keys) is the same, only the API layer differs. D3D11 tracks hazards and lifetimes itself,
// so there are no barriers, descriptor heaps or per frame garbage lists here.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#ifdef __aarch64__
#include <arm_neon.h>
#endif

#include <algorithm>
#include <bit>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include <imgui.h>
#include <backends/imgui_impl_dx11.h>
#include <backends/imgui_impl_win32.h>

#include "app/app.h"
#include "core/diag.h"
#include "core/log.h"
#include "gpu/backend.h"
#include "gpu/ext.h"
#include "gpu/shaders.h"
#include "gpu/smaa.h"
#include "gpu/hlsl.h"
#include "gpu/texture.h"
#include "gpu/texturedumper.h"
#include "gpu/vertex.h"
#include "kernel/kernel.h"

using Microsoft::WRL::ComPtr;

#ifndef _WIN32
namespace d3dvk {
bool HasGeometryShaders();  // posix/d3d11_vk.cpp
// the immediate context kept to this thread for as long as it lives, its calls then not locking one by one
struct HoldContext {
    HoldContext();
    ~HoldContext();
};
uint64_t ShaderContent(const void* code, size_t n);
std::vector<uint64_t> PipelineShaders();
void MakePipelinesAhead(std::unordered_map<uint64_t, std::vector<uint8_t>> codes);
}
#endif

namespace gpu {

#ifdef HR_TESTING
std::atomic<uint32_t> g_clip_frame{0};  // the debug clip's frame number, for logs that name frames
#endif

namespace {

constexpr int kFrames = 3;
constexpr uint64_t kStaleFrames = 8;          // frames a target may go unused and still be read back
constexpr uint32_t kVertexRing = 64u << 20;   // dynamic vertex ring
constexpr uint32_t kIndexRing = 16u << 20;    // dynamic index ring
constexpr DXGI_FORMAT kBgra = DXGI_FORMAT_B8G8R8A8_UNORM;

// perf diagnostic: where a frame's time goes, logged once a second with diag::Perf
using PerfClock = std::chrono::steady_clock;
double PerfMs(PerfClock::time_point t) { return std::chrono::duration<double, std::milli>(PerfClock::now() - t).count(); }
struct Perf {
    double draw = 0, assemble = 0, bind = 0, sig = 0, texup = 0, compile = 0, clear = 0, copy = 0, present = 0,
           swap = 0, sync = 0;
    uint64_t draws = 0, verts = 0, upload = 0, overflow = 0, sigs = 0, sig_bytes = 0, texups = 0, texup_bytes = 0,
             newtex = 0, targets = 0, rtups = 0, shrinks = 0, syncs = 0, psos = 0, shaders = 0, raw = 0, lates = 0;
};
Perf g_perf;
// for the online summary (gpu::TakeShaderStats): shaders a draw waited for, how long, ones built in the background,
// draws skipped while theirs built
struct ShaderStatsAtomic {
    std::atomic<uint32_t> waited{0}, built{0}, skipped{0};
    std::atomic<uint64_t> wait_us{0};
};
ShaderStatsAtomic g_shader_stats;
struct PerfScope {
    double& acc;
    bool on = diag::Perf();
    PerfClock::time_point t = on ? PerfClock::now() : PerfClock::time_point{};
    ~PerfScope() {
        if (on) acc += PerfMs(t);
    }
};

// F3 captures only with diag::CaptureDir set
bool CaptureOn() {
    if (diag::CaptureDir().empty()) LOG_FIRST(1, "capture: set XBE_CAPTURE_DIR");
    return !diag::CaptureDir().empty();
}

const char* kBlitHlsl = R"(
cbuffer B : register(b1) { float4 uvrect; float4 opts; };
Texture2D img : register(t0);
Texture2D lut : register(t1);
SamplerState ls : register(s0);
SamplerState ps : register(s1);
struct O { float4 p : SV_Position; float2 uv : TEXCOORD0; };
O vs(uint id : SV_VertexID) {
    O o;
    float2 t = float2((id << 1) & 2, id & 2);
    o.p = float4(t * float2(2, -2) + float2(-1, 1), 0, 1);
    o.uv = uvrect.xy + t * uvrect.zw;
    return o;
}
float4 psmain(O i) : SV_Target {
    float4 c = 0;
    int n = max((int)opts.z, 1);
    float2 px = fwidth(i.uv);
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++) c += img.SampleLevel(ls, i.uv + px * ((float2(x, y) + 0.5) / n - 0.5), 0);
    c /= n * n;
    c.rgb *= opts.w;
    if (opts.x > 0) c.rgb = float3(lut.Sample(ps, float2(c.r, 0.5)).r, lut.Sample(ps, float2(c.g, 0.5)).g, lut.Sample(ps, float2(c.b, 0.5)).b);
    return float4(c.rgb, opts.y > 0 ? c.a : 1);
}
)";

// Depth is reversed in a 32 bit float buffer: 1 at the near clip, 0 at the far one, where a float keeps its finest
// steps; a 24 bit buffer storing z / w lost the steps that told distant surfaces apart
constexpr DXGI_FORMAT kDepthTypeless = DXGI_FORMAT_R32G8X24_TYPELESS;
constexpr DXGI_FORMAT kDepthFormat = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
constexpr DXGI_FORMAT kDepthRead = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
constexpr float kDepthFar = 0;

const char* kDepthHlsl = R"(
Texture2D<float> img : register(t0);
SamplerState ps : register(s1);
struct O { float4 p : SV_Position; float2 uv : TEXCOORD0; };
O vs(uint id : SV_VertexID) {
    O o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.p = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float psmain(O i) : SV_Depth { return img.SampleLevel(ps, i.uv, 0); }
)";

const char* kClearHlsl = R"(
cbuffer B : register(b1) { float4 colour; };
float4 vs(uint id : SV_VertexID) : SV_Position {
    float2 t = float2((id << 1) & 2, id & 2);
    return float4(t * float2(2, -2) + float2(-1, 1), colour.x, 1);
}
float4 psmain() : SV_Target { return colour; }
)";

float Bits(uint32_t v) {
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}

void Color(uint32_t argb, float* o) {
    o[0] = ((argb >> 16) & 255) / 255.0f;
    o[1] = ((argb >> 8) & 255) / 255.0f;
    o[2] = (argb & 255) / 255.0f;
    o[3] = (argb >> 24) / 255.0f;
}

// D3DBLEND, the console uses GL values
constexpr uint32_t kBlendDestColor = 0x306;  // D3DBLEND_DESTCOLOR

D3D11_BLEND Blend(uint32_t v, bool alpha) {
    switch (v) {
        case 0: return D3D11_BLEND_ZERO;
        case 1: return D3D11_BLEND_ONE;
        case 0x300: return alpha ? D3D11_BLEND_SRC_ALPHA : D3D11_BLEND_SRC_COLOR;
        case 0x301: return alpha ? D3D11_BLEND_INV_SRC_ALPHA : D3D11_BLEND_INV_SRC_COLOR;
        case 0x302: return D3D11_BLEND_SRC_ALPHA;
        case 0x303: return D3D11_BLEND_INV_SRC_ALPHA;
        case 0x304: return D3D11_BLEND_DEST_ALPHA;
        case 0x305: return D3D11_BLEND_INV_DEST_ALPHA;
        case kBlendDestColor: return alpha ? D3D11_BLEND_DEST_ALPHA : D3D11_BLEND_DEST_COLOR;
        case 0x307: return alpha ? D3D11_BLEND_INV_DEST_ALPHA : D3D11_BLEND_INV_DEST_COLOR;
        case 0x308: return D3D11_BLEND_SRC_ALPHA_SAT;
        case 0x8001: case 0x8003: return D3D11_BLEND_BLEND_FACTOR;
        case 0x8002: case 0x8004: return D3D11_BLEND_INV_BLEND_FACTOR;
        default: return D3D11_BLEND_ONE;
    }
}

// D3DBLENDOP, GL values
D3D11_BLEND_OP BlendOp(uint32_t v) {
    switch (v) {
        case 0x800A: return D3D11_BLEND_OP_SUBTRACT;
        case 0x800B: return D3D11_BLEND_OP_REV_SUBTRACT;
        case 0x8007: return D3D11_BLEND_OP_MIN;
        case 0x8008: return D3D11_BLEND_OP_MAX;
        default: return D3D11_BLEND_OP_ADD;
    }
}

// D3DCMP_NEVER 0x200 to D3DCMP_ALWAYS 0x207, D3D11's order from 1
D3D11_COMPARISON_FUNC Cmp(uint32_t v) {
    uint32_t n = v >= 0x200 && v <= 0x207 ? v - 0x200 : 7;
    return D3D11_COMPARISON_FUNC(n + 1);
}

// D3DSTENCILOP, GL values
D3D11_STENCIL_OP StencilOp(uint32_t v) {
    switch (v) {
        case 0: return D3D11_STENCIL_OP_ZERO;
        case 0x1E01: return D3D11_STENCIL_OP_REPLACE;
        case 0x1E02: return D3D11_STENCIL_OP_INCR_SAT;
        case 0x1E03: return D3D11_STENCIL_OP_DECR_SAT;
        case 0x150A: return D3D11_STENCIL_OP_INVERT;
        case 0x8507: return D3D11_STENCIL_OP_INCR;
        case 0x8508: return D3D11_STENCIL_OP_DECR;
        default: return D3D11_STENCIL_OP_KEEP;
    }
}

// D3DTADDRESS: 1 wrap, 2 mirror, 3 clamp, 4 border, 5 clamp to edge
D3D11_TEXTURE_ADDRESS_MODE Address(uint32_t v) {
    switch (v) {
        case 2: return D3D11_TEXTURE_ADDRESS_MIRROR;
        case 3: case 5: return D3D11_TEXTURE_ADDRESS_CLAMP;
        case 4: return D3D11_TEXTURE_ADDRESS_BORDER;
        default: return D3D11_TEXTURE_ADDRESS_WRAP;
    }
}

DXGI_FORMAT HostFormat(Host h) {
    switch (h) {
        case Host::BC1: return DXGI_FORMAT_BC1_UNORM;
        case Host::BC2: return DXGI_FORMAT_BC2_UNORM;
        case Host::BC3: return DXGI_FORMAT_BC3_UNORM;
        case Host::R32F: return DXGI_FORMAT_R32_FLOAT;
        default: return DXGI_FORMAT_B8G8R8A8_UNORM;
    }
}

// bytes per 4x4 block of a block compressed format, 0 for the others
uint32_t BlockBytes(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_BC1_UNORM: case DXGI_FORMAT_BC1_UNORM_SRGB: case DXGI_FORMAT_BC4_UNORM: case DXGI_FORMAT_BC4_SNORM:
            return 8;
        case DXGI_FORMAT_BC2_UNORM: case DXGI_FORMAT_BC2_UNORM_SRGB: case DXGI_FORMAT_BC3_UNORM:
        case DXGI_FORMAT_BC3_UNORM_SRGB: case DXGI_FORMAT_BC5_UNORM: case DXGI_FORMAT_BC5_SNORM:
        case DXGI_FORMAT_BC6H_UF16: case DXGI_FORMAT_BC6H_SF16: case DXGI_FORMAT_BC7_UNORM:
        case DXGI_FORMAT_BC7_UNORM_SRGB:
            return 16;
        default: return 0;
    }
}

uint32_t PixelBytes(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R16G16B16A16_FLOAT: case DXGI_FORMAT_R16G16B16A16_UNORM: return 8;
        case DXGI_FORMAT_R32G32B32A32_FLOAT: return 16;
        case DXGI_FORMAT_R16_UNORM: case DXGI_FORMAT_R16_FLOAT: return 2;
        case DXGI_FORMAT_R8_UNORM: return 1;
        default: return 4;
    }
}

constexpr uint32_t kFmtD16 = 0x2C;     // D3DFMT_D16
constexpr uint32_t kFmtLinD16 = 0x30;  // D3DFMT_LIN_D16

// TexInfo::shadow of a depth texture
uint8_t ShadowDepthKind(uint32_t format) { return format == kFmtD16 || format == kFmtLinD16 ? 2 : 1; }

// bytes per row of a 32 bit surface in guest memory, rounded to 64
uint32_t GuestPitch(uint32_t width) { return (width * 4 + 63) & ~63u; }

D3D11_TEXTURE2D_DESC Texture2DDesc(DXGI_FORMAT fmt, uint32_t w, uint32_t h, UINT bind) {
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = fmt;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = bind;
    return td;
}

// MemSig hashes a surface up to kSigWholeMax bytes whole, a bigger one as evenly spaced samples
constexpr uint32_t kSigWholeMax = 65536;
constexpr uint32_t kSigSamples = 64;
constexpr uint32_t kSigSampleBytes = 64;

// Change checks only, never kept or compared between runs: of every texture drawn, every frame
uint64_t SigHash(const uint8_t* p, size_t n, uint64_t h) {
#ifdef __aarch64__
    // 64 bytes a step: the 128 bit multiply Hash is made of takes these cores several cycles for 16
    if (n >= 64) {
        const uint32x4_t kStep = vdupq_n_u32(0x9E3779B1u);
        uint64x2_t acc[4] = {vdupq_n_u64(h), vdupq_n_u64(h ^ 0x9E3779B97F4A7C15ull), vdupq_n_u64(~h),
                             vdupq_n_u64(h ^ 0xE7037ED1A0B428DBull)};
        uint32x4_t key = {0xB8FE6C39u, 0x23A44BBEu, 0x7C01812Cu, 0xF721AD1Cu};
        size_t i = 0;
        for (; i + 64 <= n; i += 64) {
            for (int k = 0; k < 4; k++) {
                uint32x4_t v = vreinterpretq_u32_u8(vld1q_u8(p + i + k * 16));
                uint32x4_t x = veorq_u32(v, key);
                acc[k] = vaddq_u64(acc[k], vreinterpretq_u64_u32(vextq_u32(v, v, 2)));
                acc[k] = vmlal_u32(acc[k], vmovn_u64(vreinterpretq_u64_u32(x)), vshrn_n_u64(vreinterpretq_u64_u32(x), 32));
            }
            key = vaddq_u32(key, kStep);  // the same bytes elsewhere count differently
        }
        h = Hash(acc, sizeof(acc), h);
        p += i;
        n -= i;
        if (!n) return h;
    }
#endif
    return Hash(p, n, h);
}

uint64_t MemSig(uint32_t data, uint32_t total) {
    const uint8_t* p = static_cast<const uint8_t*>(kernel::HostPtr(data));
    uint64_t sig = Hash(&total, sizeof(total));
    g_perf.sigs++;
    g_perf.sig_bytes += total <= kSigWholeMax ? total : kSigSamples * kSigSampleBytes;
    if (total <= kSigWholeMax) return SigHash(p, total, sig);
    for (uint32_t i = 0; i < kSigSamples; i++) {
        const uint8_t* sample = p + uint64_t(total - kSigSampleBytes) * i / (kSigSamples - 1);
        sig = SigHash(sample, kSigSampleBytes, sig);
    }
    return sig;
}

// Bytes looked at every frame that hold still for a long time: from then on an eighth of them is read each time and all
// of them each eighth. Reading them all, megabytes a frame, is most of what a phone's memory would do. A write that
// misses the eighth shows at most seven frames late. Not on Windows, where it costs nothing that counts.
struct Watch {
    uint64_t few = 0;
    uint32_t still = 0;  // whole looks in a row without a change

    static constexpr uint32_t kLeast = 1024;  // fewer bytes are read whole
    static constexpr uint32_t kSettled = 60;
    static constexpr uint32_t kWhole = 8;

    static uint64_t Few(const uint8_t* p, uint32_t n, uint64_t h) {
        if (n < 64) return SigHash(p, n, h);
        for (uint32_t i = 0; i + 64 <= n; i += 512) h = Line(p + i, h);
        return Line(p + n - 64, h);
    }
    static uint64_t Line(const uint8_t* p, uint64_t h) {
        uint64_t w[8];
        std::memcpy(w, p, sizeof(w));
        uint64_t a = h, b = std::rotl(h, 32);
        for (int k = 0; k < 8; k += 2) {
            a = (std::rotl(a, 23) ^ w[k]) * 0x9E3779B97F4A7C15ull;
            b = (std::rotl(b, 23) ^ w[k + 1]) * 0xE7037ED1A0B428DBull;
        }
        return a ^ std::rotl(b, 29);
    }
    // no need to read it whole now; h is Few of everything watched
    bool Skip(uint64_t h, uint64_t turn) {
        bool same = h == few;
        few = h;
        if (!same) still = 0;
        return still >= kSettled && turn % kWhole != 0;
    }
    void Whole(bool same) { still = same ? still + 1 : 0; }
};

// MemSig samples a big surface and misses small writes (XFONT text): after a Sync every byte is compared
bool Changed(const Target& t) {
    if (t.drawn || t.read.empty()) return false;
    uint32_t row = t.gw * 4;
    uint32_t pitch = GuestPitch(t.gw);
    const uint8_t* p = static_cast<const uint8_t*>(kernel::HostPtr(t.data));
    for (uint32_t y = 0; y < t.gh; y++) {
        if (std::memcmp(p + size_t(y) * pitch, &t.read[size_t(y) * row], row)) return true;
    }
    return false;
}

// a lock alone proves nothing, reads lock too: only changed bytes mean the CPU wrote it
bool LatchCpuWrite(Target& t) {
    uint64_t e = DirtyEpoch(t.data);
    if (e <= t.epoch) return false;
    t.epoch = e;
    uint64_t sig = MemSig(t.data, t.bytes);
    if (sig == t.sig && !Changed(t)) return false;
    t.sig = sig;
    return true;
}

constexpr uint64_t kArtKeys = 0xA47A47A400000000;  // pack_textures_: GameInfo::art_image's pictures

struct Tex {
    ComPtr<ID3D11Resource> res;
    ComPtr<ID3D11ShaderResourceView> srv;
    TextureDesc d;
    DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
    uint32_t w = 0, h = 0;      // level 0 as created (block compressed sizes rounded to 4)
    uint32_t levels = 1;
    uint64_t sig = 0;
    uint64_t frame = 0;
    uint64_t palette = 0;       // hash of the colours a P8 texture was decoded with
    uint64_t epoch = 0;         // DirtyEpoch at the last look
    Watch watch;
    uint8_t flags = 0;          // Extension::Decoded's
    const Tex* swap = nullptr;  // the texture pack's image drawn in its place
    uint64_t pack_key = 0;      // its pack image is still loading
    int art = -1;               // GameInfo::art: the picture drawn in its place changes as the game runs
    uint32_t pack_gen = 0;      // texturedumper::Generation the key was taken at, 0 after new bytes
};

struct PsoKey {
    uint64_t vs;
    uint64_t ps;
    uint32_t regs;
    uint32_t topo;
    uint32_t has_rt;
    uint32_t has_ds;
    uint32_t elements[16];  // per register: DXGI format, buffer << 8, offset << 16
    uint32_t blend;
    uint32_t src;
    uint32_t dst;
    uint32_t op;
    uint32_t wmask;
    uint32_t zen;
    uint32_t zwrite;
    uint32_t zfunc;
    uint32_t sten;
    uint32_t sfunc;
    uint32_t smask;
    uint32_t swmask;
    uint32_t sfail;
    uint32_t szfail;
    uint32_t spass;
    uint32_t cull;
    uint32_t ccw;
    uint32_t fill;
    int32_t zbias;
    float zslope;
    uint32_t rtfmt;
    uint32_t sprite;  // DrawShaders::sprite
    uint32_t edge;    // a widened menu's triangles: EdgeHlsl
};

// a draw's whole pipeline as D3D11 objects
struct Pipeline {
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11GeometryShader> gs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11InputLayout> il;
    ComPtr<ID3D11BlendState> bs;
    ComPtr<ID3D11DepthStencilState> dss;
    ComPtr<ID3D11RasterizerState> rs;
};

// a full screen pass: shaders and output state
struct FsPipe {
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    ID3D11BlendState* bs = nullptr;
    ID3D11DepthStencilState* dss = nullptr;
};

// Blit's settings past the source and its rectangle
struct BlitOptions {
    bool gamma = false;  // through the gamma lookup
    bool alpha = false;  // the source's alpha, else 1
    uint32_t taps = 1;   // n x n box filter per pixel
    float mul = 1;       // colour scale
    bool over = false;   // premultiplied over the target, which keeps its alpha
};

// Shrink's settings past the source and the size
struct ShrinkOptions {
    uint32_t taps = 1;
    ID3D11Texture2D* into = nullptr;  // a copy from an earlier call to draw over again
    float mul = 1;
};

// a draw's four texture stages: BindStageTexturesAndTargets fills them, the constants, views and samplers read them
struct DrawTextures {
    TexInfo info[4];
    ID3D11ShaderResourceView* srv[4] = {};
    ID3D11Resource* res[4] = {};
    DXGI_FORMAT fmt[4] = {};
    uint32_t levels[4] = {1, 1, 1, 1};
    uint32_t guest_w[4] = {};   // the game's own texture width (a hi-res pack image is wider), 0 for a target
    bool art[4] = {};           // GameInfo::art_image's picture: larger than it is drawn, always filtered across its levels
    bool rt[4] = {};            // stage samples a render target
    float k[4] = {1, 1, 1, 1};  // Extension::Sample's k
    float wide[4] = {};         // host texels per console texel of a target read into a smaller one, 0 otherwise
};

// what the last draw set on the context, so the next one sets only what differs; anything else clears it
struct DrawBinds {
    const Pipeline* pso = nullptr;
    D3D_PRIMITIVE_TOPOLOGY topology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    bool rasterizer = false;  // viewport and scissor hold
    D3D11_VIEWPORT viewport{};
    D3D11_RECT scissor{};
    bool output = false;  // blend factor and stencil reference hold
    float blend[4] = {};
    uint32_t stencil = 0;
    bool cbs = false;  // the draw constant buffers are bound
    ID3D11ShaderResourceView* srv[4] = {};
    ID3D11SamplerState* smp[4] = {};
    bool views = false;
};

// the last targets EnsureTarget and FindTarget marked used, so target_used_ is written once a frame each
struct UsedTarget {
    uint32_t data = 0;
    uint64_t frame = UINT64_MAX;
};

// a draw's shaders: what they are made from, their cache keys, the hashes Compile returned and the compiled blobs
struct DrawShaders {
    bool prog = false;  // a vertex program, else the fixed function pipeline
    bool quad = false;
    bool fixed_transform = false;  // fixed function on untransformed vertices: the shader reads matrices and lights
    bool sprite = false;           // a program's points drawn as point sprites (SpriteHlsl)
    bool corners = false;          // points on a GPU without geometry shaders (PointCornersHlsl)
    bool edge = false;             // a widened menu's triangles there (EdgeVertexHlsl)
    FixedKey fk;
    uint64_t vkey = 0;
    uint64_t vh = 0;
    uint64_t pkey = 0;
    uint64_t ph = 0;
    ID3DBlob* vs_code = nullptr;
    ID3DBlob* ps_code = nullptr;
};

// the render target's console size in pixels, or the depth buffer's without one
struct GuestExtent {
    uint32_t w;
    uint32_t h;
};

// a dynamic buffer written front to back, started over with a discard when full
struct Ring {
    ComPtr<ID3D11Buffer> buf;
    uint32_t size = 0;
    uint32_t used = 0;
};

class D3D11Backend final : public Backend, public Context {
public:
    bool Init(uint32_t width, uint32_t height) override;
    // the keys in shader_keys_online.bin this run has not met, built on an idle thread (the list was just fetched)
    int BuildOnlineKeys();
    void Clear(const State& s, uint32_t count, const uint8_t* rects, uint32_t flags, uint32_t color, float z,
               uint32_t stencil) override;
    void Draw(const State& s, uint32_t prim, uint32_t start, uint32_t count, const uint8_t* indices) override;
    void Copy(const Surface& src, const Surface& dst, uint32_t count, uint32_t src_rects, uint32_t dst_points) override;
    void Present(const Surface& front) override;
    void WaitGpuFrame(uint64_t n) override;
    void Sync(uint32_t data, uint32_t size) override;
    void SyncLate(uint32_t data) override;
    bool DeliverLate(uint32_t data) override;
    void RecordLate(uint32_t data) override;
    void Flush() override { ctx_->Flush(); }
    void SetGamma(const uint8_t* ramp) override;
    void ClearReport() override { counted_.clear(); }
    void GetReport(uint32_t report) override { reports_.push_back({report, std::move(counted_)}); counted_.clear(); }

    // Context
    ID3D11Device* Device() override { return dev_.Get(); }
    ID3D11DeviceContext* Ctx() override { return ctx_.Get(); }
    ID3D11RenderTargetView* View(const Target& t) override { return t.rtv.Get(); }
    void Unbind() override {
        bound_rt_ = bound_ds_ = nullptr;
        binds_ = {};
    }
    ID3D11Texture2D* Feedback(Target& t) override;
    void Blit(ID3D11Texture2D* src, DXGI_FORMAT fmt, const float uvrect[4], bool gamma, bool alpha, uint32_t taps,
              float mul, DXGI_FORMAT) override {
        Blit(src, fmt, uvrect, BlitOptions{.gamma = gamma, .alpha = alpha, .taps = taps, .mul = mul});
    }
    void Pass(const char* hlsl, const char* entry, ID3D11RenderTargetView* rt, uint32_t w, uint32_t h,
              ID3D11Texture2D* const src[3], const DXGI_FORMAT fmt[3], const float p[8], float blend) override;
    void Capture(Target& t, const char* tag, float mul) override;
    float Scale() const override { return scale_; }
    void GuestSize(uint32_t& w, uint32_t& h) const override {
        w = guest_w_;
        h = guest_h_;
    }
    uint64_t Presents() const override { return presents_; }

private:
    // Init, in order
    bool CreateDevice();
    bool CreateSwapChain(HWND hwnd);
    void CreateBackBufferView();
    void CreateFixedObjects();
    void LoadSettings();

    // uploads
    ID3D11Buffer* RingWrite(Ring& r, const void* src, uint32_t bytes, uint32_t align, uint32_t& offset);
    void WriteBuffer(ID3D11Buffer* b, const void* src, size_t bytes);
    ComPtr<ID3D11ShaderResourceView> MakeSrv(ID3D11Resource* res, DXGI_FORMAT fmt);

    // state objects, cached by their descriptions
    ID3D11BlendState* BlendState(const D3D11_BLEND_DESC& d);
    ID3D11DepthStencilState* DepthState(const D3D11_DEPTH_STENCIL_DESC& d);
    ID3D11RasterizerState* RasterState(const D3D11_RASTERIZER_DESC& d);
    ID3D11SamplerState* Sampler(const D3D11_SAMPLER_DESC& d);

    // shaders by source hash: Compile returns the bytecode and sets hash
    ID3DBlob* Compile(const std::string& src, const char* entry, const char* profile, uint64_t& hash);
    ID3D11VertexShader* VertexShader(uint64_t hash, ID3DBlob* b);
    ID3D11PixelShader* PixelShader(uint64_t hash, ID3DBlob* b);
    ID3D11GeometryShader* GeometryShader(uint64_t hash, ID3DBlob* b);
    bool FsShaders(const char* hlsl, const char* entry, FsPipe& p);

    // full screen passes
    void SetFullViewport(uint32_t w, uint32_t h);
    void SetBlitTarget(ID3D11RenderTargetView* rtv, uint32_t w, uint32_t h);
    void DrawFullScreen(const FsPipe& p, const float* cb, size_t floats, ID3D11ShaderResourceView* const* srv,
                        uint32_t nsrv, const float factor[4] = nullptr, uint32_t stencil_ref = 0);
    void Blit(ID3D11Texture2D* src, DXGI_FORMAT fmt, const float uvrect[4], const BlitOptions& o);
    void BlitView(ID3D11ShaderResourceView* view, const float uvrect[4], const BlitOptions& o);
    void Resolve(Target& t) {
        if (t.range != 1 && ext_) ext_->Resolve(*this, t);
    }

    // Draw, in call order
    bool DepthCopy(const State& s);
    void DrawDepthCopy(Target& src, Target& dst);
    bool AssembleDraw(const State& s, uint32_t prim, uint32_t start, uint32_t count, const uint8_t* indices,
                      Assembled& a);
    bool BindTargets(const State& s);
    void EnsureVertexShader(const State& s, const Assembled& a, DrawShaders& sh, bool wait);
    bool BindStageTexturesAndTargets(const State& s, DrawTextures& stages);
    ID3D11ShaderResourceView* BindTexture(const State& s, int stage, DrawTextures& stages);
    ID3D11ShaderResourceView* BindTargetTexture(const State& s, int stage, const TextureDesc& d, Target& t, bool box,
                                                DrawTextures& stages);
    ID3D11ShaderResourceView* BindGuestTexture(const State& s, int stage, const TextureDesc& d, const FormatInfo& fi,
                                               DrawTextures& stages);
    bool CreateTexture(Tex& tx, const TextureDesc& d, const FormatInfo& fi, uint64_t key);
    void UploadTexture(Tex& tx, const TextureDesc& d, const FormatInfo& fi, const uint8_t* p, const uint32_t* colours);
    void UploadTextureLevel(Tex& tx, uint32_t f, uint32_t l, const std::vector<uint8_t>& px, uint32_t pitch);
    void LatchPackKey(Tex& tx, const TextureDesc& d, const FormatInfo& fi, const uint32_t* colours);
    void LatchPackImage(Tex& tx);
    void CreatePackTexture(Tex& r, const texturedumper::Image& img);
    const Tex* ArtTexture(int which);
    void EnsurePixelShader(const PixelKey& pk, DrawShaders& sh, bool wait);
    void BuildPipelineKey(const State& s, const Assembled& a, uint64_t vh, uint64_t ph, PsoKey& k);
    void KeyDepthStencil(const State& s, const Assembled& a, PsoKey& k);
    const Pipeline* EnsurePipeline(const PsoKey& k, const DrawShaders& sh);
    float TargetScale() const;
    // widescreen: targets the console's screen size are this much wider on the host than the render scale (the
    // gameplay frame is drawn as wide as the screen at full sharpness); 1 otherwise
    float wide_ = 1.0f;
    bool cap_shown_ = false;  // a capture: save the window's picture after the next DrawFrame, as shown.bmp
    // widescreen: the picture inside a movie's or still's black borders (MeasurePicture), in 0..1 of the frame
    struct PicBox {
        float x0 = 0, y0 = 0, x1 = 1, y1 = 1;
    };
    void MeasurePicture(Target& t);
    void ResetPicture();
    ComPtr<ID3D11Texture2D> pic_small_;
    ComPtr<ID3D11Texture2D> pic_stage_[3];
    uint32_t pic_head_ = 0, pic_count_ = 0, pic_tick_ = 0, pic_samples_ = 0;
    bool pic_have_ = false, pic_prev_have_ = false, pic_active_ = false;
    PicBox pic_cur_, pic_prev_, pic_shown_;
    bool ScreenSized(const Target& t) const { return t.gw == guest_w_ && t.gh == guest_h_; }
    void HudSqueeze(const State& s, const Assembled& a, const DrawShaders& sh, GuestExtent size, DrawConstants& c);
    static bool SpansWidth(const Assembled& a, uint32_t w);
    bool frame_3d_ = false;       // this frame drew 3D to a screen sized target (HudSqueeze)
    bool last_frame_3d_ = false;  // the last one did
    uint32_t frame_3d_draws_ = 0;  // how many: gameplay draws hundreds, the main menu's rings a few
    bool last_gameplay_ = false;
    bool movies_seen_ = false;  // a movie has played: the legal screens before are whole, the screens after take the menus' box
    // the menus drawn this much wider than the game draws them, so their 640 x 384 picture reaches the screen's edges
    // (the cameras through app::g_camera_wide, the 2D squeezed back by HudSqueeze, the frame shown that much wider);
    // on a screen narrower than the menu (16:10) it stays 1 and the menu fills the height, its sides cut a little
    float menu_wide_ = 1.0f;
    bool edge_draw_ = false;  // this draw is a widened menu's 3D: EdgeHlsl, its textures mirrored across
    // the frame's 3D went to a 16:9 band of the screen (a letterboxed scene): its rows, 0 when not
    uint32_t band_y_ = 0, band_h_ = 0, last_band_y_ = 0, last_band_h_ = 0;
    float RenderTargetShift(const State& s, const DrawShaders& sh) const;
    void FillDepthConstants(const State& s, const DrawShaders& sh, const PsoKey& k, DrawConstants& c) const;
    void UploadConstants(const State& s, const DrawShaders& sh, const PsoKey& k, const DrawTextures& stages,
                         GuestExtent size, DrawConstants& c);
    void FillTextureConstants(const State& s, const DrawShaders& sh, const DrawTextures& stages, DrawConstants& c);
    void FillTexelConstants(int i, const TextureDesc& d, const DrawTextures& stages, DrawConstants& c);
    void CaptureDraw(const State& s, uint32_t prim, uint32_t count, const PsoKey& k, const DrawConstants& c,
                     const DrawTextures& stages);
    void CaptureTextures(const State& s, const DrawTextures& stages);
    void CaptureInputs(const State& s, const Assembled& a, const DrawConstants& c);
    void CaptureShaders(const State& s, const Assembled& a, const DrawShaders& sh, const PixelKey& pk);
    void CaptureShader(const char* kind, uint64_t key, const std::string& src);
    void SetTextureViewsAndSamplers(const State& s, const Assembled& a, DrawTextures& stages);
    void SetViewportScissor(const State& s, uint32_t gw);
    void ApplyPipeline(const State& s, const Pipeline* p);
    void UpdateTargetUsed(uint32_t data);
    void DrawGeometry(const Assembled& a);
    uint8_t* RingSpace(Ring& r, uint32_t bytes, uint32_t& offset, bool& wrapped);
    ID3D11Buffer* Vertices(const Assembled& a, uint32_t i, uint32_t& offset);
    void DrawEdgeGeometry(const Assembled& a);
    // visibility tests
    ID3D11Query* BeginCountedDraw(const State& s);
    void EndCountedDraw(ID3D11Query* q);
    float SamplesPerPixel() const;
    void DeliverReports();

    // Present, in call order
    void FinishCapture(const Surface& front);
    void StartCapture();
    void ResizeSwap();
    void UploadGammaRamp();
    void DrawFrame(Target* t);
    void BlitFrame(Target& t, ID3D11ShaderResourceView* aa);
    void RenderUi();
    void ReleaseOldTextures();
    void CountFps();
    void ApplySettings();

    // readbacks
    ComPtr<ID3D11Texture2D> Shrink(ID3D11Texture2D* src, DXGI_FORMAT fmt, uint32_t w, uint32_t h,
                                   const ShrinkOptions& o = {});
    bool ReadBack(ID3D11Texture2D* res, uint32_t w, uint32_t h, std::vector<uint8_t>& out);
    struct CopySource {
        ID3D11Texture2D* res;
        ComPtr<ID3D11Texture2D> down;
    };
    CopySource PrepareCopySource(Target& t, const ShrinkOptions& o);
    bool TargetStale(uint32_t data) const;

    // F3 captures
    void CapStep(const Surface& rt);
    struct CapImage {
        ID3D11Texture2D* res;
        DXGI_FORMAT fmt;
        uint32_t w;
        uint32_t h;
        float mul = 1;
    };
    void CapSave(const CapImage& img, const char* name);
#ifdef HR_TESTING
    void ClipStep(Target* t);
#endif
    void CapSave(Target& t, const char* name);

    // targets
    struct TargetSlot {
        uint32_t data;
        uint64_t key;
        uint32_t gw;
        uint32_t gh;
        std::unordered_map<uint64_t, Target>::iterator it;
        bool sized;
    };
    Target* FindTarget(const Surface& s, bool depth);
    Target* EnsureTarget(const Surface& s, bool depth);
    TargetSlot FindTargetSlot(const Surface& s, bool depth, uint64_t alt);
    uint64_t SizedTargetKey(uint32_t data, bool depth, uint32_t gw, uint32_t gh) const;
    void ReleaseTarget(std::unordered_map<uint64_t, Target>::iterator it);
    bool CreateTargetResource(Target& t, const Surface& s);
    void UploadTarget(Target& t, const Surface& s);
    ComPtr<ID3D11Texture2D> CreatePixelTexture(const std::vector<uint8_t>& px, uint32_t pitch, uint32_t w, uint32_t h);
    struct ClearArgs {
        uint32_t count;
        const uint8_t* rects;
        uint32_t flags;
        uint32_t color;
        float z;
        uint32_t stencil;
    };
    void ClearTarget(Target& t, const State& s, const ClearArgs& c, std::vector<D3D11_RECT>& rs);
    void ClearChannels(Target& t, const float col[4], uint8_t mask, const std::vector<D3D11_RECT>& rs);
    void ClearDepthRects(Target& t, const ClearArgs& c, const std::vector<D3D11_RECT>& rs);
    struct CopyList {
        uint32_t count;
        uint32_t src_rects;
        uint32_t dst_points;
    };
    void CopyByDraw(const Target& src_t, Target& dst_t, const CopyList& l);
    void CopyByRegion(const Target& src_t, Target& dst_t, const CopyList& l);

    ComPtr<ID3D11Device> dev_;
    ComPtr<ID3D11DeviceContext> ctx_;
    ComPtr<ID3D11DeviceContext1> ctx1_;
    ComPtr<IDXGIFactory2> factory_;
    ComPtr<IDXGISwapChain1> swap_;
    ComPtr<ID3D11RenderTargetView> bb_rtv_;
    Ring vring_;
    // vertices drawn again unchanged (Vertices): their bytes' hash and where in the kept ring they are
    struct KeptVertices {
        Watch watch;
        uint64_t sig = 0;
        uint32_t ring = 0;  // kept_ring_ when they were written, 0: not kept
        uint32_t offset = 0;
        int changes = 0;    // times in a row they were not the same
        int skipped = 0;
    };
    static constexpr int kChanging = 4, kLookAgain = 30;
    std::unordered_map<uint64_t, KeptVertices> kept_;
    Ring kept_vertices_;
    uint32_t kept_ring_ = 1;  // counts up each time the ring starts over
    Ring iring_;
    std::vector<ComPtr<ID3D11Buffer>> overflow_;  // draws too big for a ring, this frame
    ComPtr<ID3D11Buffer> cb_vsc_;
    ComPtr<ID3D11Buffer> cb_dc_;
    ComPtr<ID3D11Buffer> cb_pass_;
    ComPtr<ID3D11RasterizerState> rs_fs_;      // full screen passes: solid, no cull, scissored
    ComPtr<ID3D11DepthStencilState> dss_off_;  // no depth or stencil
    ComPtr<ID3D11BlendState> bs_none_;         // writes all channels
    ComPtr<ID3D11SamplerState> smp_blit_[4];   // linear clamp at 0, point clamp at 1 to 3
    std::unordered_map<uint64_t, ComPtr<ID3DBlob>> blobs_;
    // compiled shaders kept on disk (shaders.cache beside the exe): a level's first frames would otherwise stall for
    // seconds compiling (the cutscene's picture froze while its sound went on, and stayed behind it)
    std::unordered_map<uint64_t, std::vector<uint8_t>> disk_;
    FILE* cache_out_ = nullptr;
    void LoadShaderCache();
    void SaveShader(uint64_t hash, ID3DBlob* code);
    std::mutex cache_mu_;  // disk_ and cache_out_, shared with the shader builder's threads
    // shader keys: what each generated shader is made from (ShaderKeySource), listed in shader_keys.bin (shipped)
    // and shader_keys_local.bin (this PC's, added to as the game draws); built at startup by StartShaderBuild
    std::unordered_set<uint64_t> known_keys_;
    FILE* keys_out_ = nullptr;
    void RecordKey(uint8_t kind, const void* data, size_t size);
    void StartShaderBuild();
    // under Wine every shader in shaders.cache is created once at startup, on an idle thread: DXVK turns a shader into
    // Vulkan code when it is created, which otherwise stalls the frame that first draws with it (Proton players saw
    // cutscenes fall behind their sound and fights hitch on each new effect)
    std::vector<ComPtr<ID3D11DeviceChild>> warm_;
    std::atomic<bool> device_ready_{false};  // StartShaderBuild runs before CreateDevice
    void WarmShaders();
#ifndef _WIN32
    void WarmPipelines();  // those of earlier runs, made before the game draws with them
#endif
    std::unordered_map<uint64_t, uint64_t> shader_src_;  // vertex and pixel program keys to source hash
    // A draw whose vertex or pixel shader is not built yet hands the build to a background thread and is skipped until
    // the shader is ready, a frame or a few later: built on the spot, each new shader held the frame 35 to 80 ms, and
    // online every PC waits for the slowest, so one player's new effect stuttered the game for everyone. A draw whose
    // result the game reads back (a visibility count, a target the CPU reads) still waits, as does every draw with
    // wait_for_shaders = true in settings.toml. blobs_ stays the render thread's: the builders leave their results in
    // built_, which Ready moves over
    struct ShaderJob {
        std::string src;
        const char* entry;
        const char* profile;
        uint64_t hash;
    };
    std::mutex job_mu_;  // jobs_ and built_
    std::condition_variable job_cv_;
    std::deque<ShaderJob> jobs_;
    std::unordered_map<uint64_t, ComPtr<ID3DBlob>> built_;  // null: the compile failed
    std::unordered_set<uint64_t> queued_;                    // render thread: sent to the builders, not taken yet
    bool builders_ = false;
    bool wait_all_ = false;  // wait_for_shaders
    ID3DBlob* Ready(uint64_t hash, bool& found);
    ID3DBlob* Shader(const std::string& src, const char* entry, const char* profile, uint64_t& hash, bool wait);
    void BuildInBackground(ShaderJob job);
    std::unordered_map<uint64_t, ComPtr<ID3D11VertexShader>> vs_;
    std::unordered_map<uint64_t, ComPtr<ID3D11PixelShader>> ps_;
    std::unordered_map<uint64_t, ComPtr<ID3D11GeometryShader>> gs_;
    std::unordered_map<uint64_t, Pipeline> psos_;
    std::unordered_map<uint64_t, ComPtr<ID3D11BlendState>> blend_states_;
    std::unordered_map<uint64_t, ComPtr<ID3D11DepthStencilState>> depth_states_;
    std::unordered_map<uint64_t, ComPtr<ID3D11RasterizerState>> raster_states_;
    std::unordered_map<uint64_t, ComPtr<ID3D11SamplerState>> samplers_;
    std::unordered_map<uint64_t, Target> targets_;
    std::unordered_map<uint32_t, uint64_t> target_used_;  // target address to the frame it was last used
    std::array<UsedTarget, 4> recent_used_{};
    uint32_t recent_used_next_ = 0;
    DrawBinds binds_;
    std::unordered_map<uint64_t, Tex> textures_;       // by data address, a P8 texture's with its palette's above
    std::unordered_map<uint64_t, Tex> pack_textures_;  // texture pack images by key, kept for the run
    Extension* ext_ = nullptr;
    // the constants last uploaded, reused while a draw's are the same
    decltype(State::vsc) last_vsc_{};
    bool vsc_valid_ = false;
    DrawConstants last_dc_{};
    bool dc_valid_ = false;
    // one frame capture: every draw in a text file, each target as the frame leaves it, the textures it read
    FILE* cap_ = nullptr;
    std::filesystem::path cap_dir_;
    uint32_t cap_i_ = 0;
    uint32_t cap_rt_ = 0;
    std::unordered_set<uint32_t> cap_seen_;
    std::unordered_set<uint64_t> cap_sh_;
    struct CapTex {
        ComPtr<ID3D11Texture2D> res;
        DXGI_FORMAT fmt;
        uint32_t data;
        uint32_t w;
        uint32_t h;
    };
    std::vector<CapTex> cap_tex_;
    ComPtr<ID3D11Texture2D> lut_;
    ComPtr<ID3D11ShaderResourceView> lut_srv_;
    uint8_t ramp_[768] = {};
    bool ramp_dirty_ = false;
    bool gamma_ = false;
    Target* bound_rt_ = nullptr;
    Target* bound_ds_ = nullptr;
    Target* draw_rt_ = nullptr;  // the draw's targets, the bound ones go when a texture's copy is drawn
    Target* draw_ds_ = nullptr;
    uint32_t guest_w_ = 640;
    uint32_t guest_h_ = 480;
    uint32_t bb_w_ = 0;
    uint32_t bb_h_ = 0;
    float scale_ = 1.0f;
    // surfaces locked without a wait: copies in flight, the newest finished one goes to guest memory
    struct Late {
        ComPtr<ID3D11Texture2D> rb[kFrames];  // staging copies
        ComPtr<ID3D11Texture2D> down;
        uint64_t seq[kFrames] = {};    // order the copies were made, 0 for none
        uint64_t frame[kFrames] = {};  // presents_ when made
        uint64_t delivered = 0;
        uint32_t gw = 0;
        uint32_t gh = 0;
        uint32_t next = 0;
    };
    std::unordered_map<uint32_t, Late> late_;
    uint64_t late_seq_ = 0;
    std::mutex late_lock_;                    // DeliverLate runs on the title's thread
    std::atomic<uint64_t> presents_seen_{0};  // presents_ for DeliverLate
    // an event query per present for WaitGpuFrame
    ComPtr<ID3D11Query> present_query_[kFrames + 1];
    std::mutex present_lock_;
    Assembled asm_;  // kept between draws for its buffers
    // visibility tests: an occlusion query per counted draw, summed into report memory once the GPU is done
    struct Query {
        ComPtr<ID3D11Query> q;
        float samples_per_pixel;  // host samples one console pixel covers
    };
    struct Report {
        uint32_t va;
        std::vector<Query> queries;
    };
    std::vector<Query> counted_;  // since the last ClearReport
    std::deque<Report> reports_;
    std::vector<ComPtr<ID3D11Query>> free_queries_;
    bool tearing_ = false;
    uint64_t presents_ = 0;
    uint64_t frame_ = 0;
    double fps_ = 0;
    std::chrono::steady_clock::time_point fps_t_ = std::chrono::steady_clock::now();
    uint64_t fps_n_ = 0;
};

// the backend that read the key lists at startup, for BuildOnlineKeys (set once Init has started the build)
std::atomic<D3D11Backend*> g_live{nullptr};

bool D3D11Backend::Init(uint32_t width, uint32_t height) {
    LoadShaderCache();
    StartShaderBuild();
    g_live = this;
    g_reversed_depth = true;
    guest_w_ = width;
    guest_h_ = height;
    HWND hwnd = static_cast<HWND>(app::Window());
    if (!CreateDevice()) return false;
    device_ready_ = true;
    if (!CreateSwapChain(hwnd)) return false;
    CreateBackBufferView();
    CreateFixedObjects();
    ImGui_ImplDX11_Init(dev_.Get(), ctx_.Get());
    LoadSettings();
    LOGI("d3d11: %ux%u guest, %ux%u window, render scale %.3f", width, height, bb_w_, bb_h_, scale_);
    return true;
}

bool D3D11Backend::CreateDevice() {
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    if (GetEnvironmentVariableW(L"XBE_D3D11_DEBUG", nullptr, 0)) flags |= D3D11_CREATE_DEVICE_DEBUG;
    // dedicated GPU first on hybrid laptops
    ComPtr<IDXGIFactory6> f6;
    ComPtr<IDXGIAdapter1> adapter;
    if (SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&f6)))) {
        f6->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter));
    }
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    auto create = [&](IDXGIAdapter* a, UINT fl) {
        return D3D11CreateDevice(a, a ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, fl, levels,
                                 UINT(std::size(levels)), D3D11_SDK_VERSION, &dev_, nullptr, &ctx_);
    };
    HRESULT hr = create(adapter.Get(), flags);
    if (FAILED(hr) && (flags & D3D11_CREATE_DEVICE_DEBUG)) hr = create(adapter.Get(), flags &= ~D3D11_CREATE_DEVICE_DEBUG);
    if (FAILED(hr)) hr = create(nullptr, flags);
    if (FAILED(hr)) {
        LOGE("d3d11: no feature level 11 device (%08X)", unsigned(hr));
        return false;
    }
    ctx_.As(&ctx1_);
    // the title's threads read surfaces back (DeliverLate) and wait for frames while the render thread draws
    ComPtr<ID3D11Multithread> mt;
    if (SUCCEEDED(ctx_.As(&mt))) mt->SetMultithreadProtected(TRUE);
    // the factory that made the device's adapter makes the swap chain
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> used;
    dev_.As(&dxgi);
    dxgi->GetAdapter(&used);
    used->GetParent(IID_PPV_ARGS(&factory_));
    DXGI_ADAPTER_DESC ad{};
    used->GetDesc(&ad);
    LOGR("D3D11 adapter: %ls, feature level %X", ad.Description, unsigned(dev_->GetFeatureLevel()));
    ComPtr<IDXGIFactory5> f5;
    BOOL tear = FALSE;
    if (SUCCEEDED(factory_.As(&f5))) f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tear, sizeof(tear));
    tearing_ = tear;
    return true;
}

bool D3D11Backend::CreateSwapChain(HWND hwnd) {
    RECT rc;
    GetClientRect(hwnd, &rc);
    bb_w_ = std::max<LONG>(rc.right - rc.left, 1);
    bb_h_ = std::max<LONG>(rc.bottom - rc.top, 1);
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = bb_w_;
    sd.Height = bb_h_;
    sd.Format = kBgra;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = kFrames;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.Flags = tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    if (FAILED(factory_->CreateSwapChainForHwnd(dev_.Get(), hwnd, &sd, nullptr, nullptr, &swap_))) {
        LOGE("d3d11: no swap chain");
        return false;
    }
    factory_->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    return true;
}

void D3D11Backend::CreateBackBufferView() {
    ComPtr<ID3D11Texture2D> bb;
    swap_->GetBuffer(0, IID_PPV_ARGS(&bb));
    dev_->CreateRenderTargetView(bb.Get(), nullptr, &bb_rtv_);
}

void D3D11Backend::CreateFixedObjects() {
    auto ring = [&](Ring& r, uint32_t size, UINT bind) {
        D3D11_BUFFER_DESC bd{size, D3D11_USAGE_DYNAMIC, bind, D3D11_CPU_ACCESS_WRITE, 0, 0};
        dev_->CreateBuffer(&bd, nullptr, &r.buf);
        r.size = size;
        r.used = size;  // the first write discards
    };
    ring(vring_, kVertexRing, D3D11_BIND_VERTEX_BUFFER);
#ifndef _WIN32
    ring(kept_vertices_, kVertexRing / 2, D3D11_BIND_VERTEX_BUFFER);
#endif
    ring(iring_, kIndexRing, D3D11_BIND_INDEX_BUFFER);
    auto cb = [&](ComPtr<ID3D11Buffer>& b, size_t bytes) {
        D3D11_BUFFER_DESC bd{UINT((bytes + 15) & ~size_t(15)), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER,
                             D3D11_CPU_ACCESS_WRITE, 0, 0};
        dev_->CreateBuffer(&bd, nullptr, &b);
    };
    cb(cb_vsc_, sizeof(State::vsc));
    cb(cb_dc_, sizeof(DrawConstants));
    cb(cb_pass_, 256);
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    rd.ScissorEnable = TRUE;
    dev_->CreateRasterizerState(&rd, &rs_fs_);
    D3D11_DEPTH_STENCIL_DESC dd{};
    dev_->CreateDepthStencilState(&dd, &dss_off_);
    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    bd.RenderTarget[0].SrcBlend = bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlend = bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].BlendOp = bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    dev_->CreateBlendState(&bd, &bs_none_);
    for (int i = 0; i < 4; i++) {
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = i == 0 ? D3D11_FILTER_MIN_MAG_MIP_LINEAR : D3D11_FILTER_MIN_MAG_MIP_POINT;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxAnisotropy = 1;
        sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        dev_->CreateSamplerState(&sd, &smp_blit_[i]);
    }
    // gamma ramp as a 256 x 1 lookup
    D3D11_TEXTURE2D_DESC td = Texture2DDesc(kBgra, 256, 1, D3D11_BIND_SHADER_RESOURCE);
    dev_->CreateTexture2D(&td, nullptr, &lut_);
    lut_srv_ = MakeSrv(lut_.Get(), kBgra);
}

void D3D11Backend::LoadSettings() {
    scale_ = app::RenderScale(guest_h_);
    wide_ = app::WideFactor();
    texturedumper::Update();
    wait_all_ = app::Get().wait_for_shaders;
    ext_ = g_extension.get();
    if (ext_) {
        ext_->Settings();
        ext_->Reset(*this);
    }
}

// bytes into the ring, NOOVERWRITE while they fit and a discard when they don't; a draw too big for the ring gets a
// buffer of its own, which D3D11 keeps alive while the GPU reads it
ID3D11Buffer* D3D11Backend::RingWrite(Ring& r, const void* src, uint32_t bytes, uint32_t align, uint32_t& offset) {
    g_perf.upload += bytes;
    if (bytes > r.size) {
        g_perf.overflow++;
        D3D11_BUFFER_DESC bd{};
        r.buf->GetDesc(&bd);
        bd.ByteWidth = (bytes + 15) & ~15u;
        bd.Usage = D3D11_USAGE_IMMUTABLE;
        bd.CPUAccessFlags = 0;
        std::vector<uint8_t> padded(bd.ByteWidth);
        std::memcpy(padded.data(), src, bytes);
        D3D11_SUBRESOURCE_DATA init{padded.data(), 0, 0};
        // kept until the present; the context holds its own reference once bound
        ComPtr<ID3D11Buffer>& own = overflow_.emplace_back();
        dev_->CreateBuffer(&bd, &init, &own);
        offset = 0;
        return own.Get();
    }
    uint32_t o = (r.used + align - 1) & ~(align - 1);
    D3D11_MAP mode = D3D11_MAP_WRITE_NO_OVERWRITE;
    if (o + bytes > r.size) {
        o = 0;
        mode = D3D11_MAP_WRITE_DISCARD;
    }
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx_->Map(r.buf.Get(), 0, mode, 0, &m))) {
        offset = 0;
        return nullptr;
    }
    std::memcpy(static_cast<uint8_t*>(m.pData) + o, src, bytes);
    ctx_->Unmap(r.buf.Get(), 0);
    r.used = o + bytes;
    offset = o;
    return r.buf.Get();
}

void D3D11Backend::WriteBuffer(ID3D11Buffer* b, const void* src, size_t bytes) {
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx_->Map(b, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    std::memcpy(m.pData, src, bytes);
    ctx_->Unmap(b, 0);
}

ComPtr<ID3D11ShaderResourceView> D3D11Backend::MakeSrv(ID3D11Resource* res, DXGI_FORMAT fmt) {
    ComPtr<ID3D11ShaderResourceView> v;
    if (!res) return v;
    D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = fmt;
    sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sv.Texture2D.MipLevels = UINT(-1);
    dev_->CreateShaderResourceView(res, &sv, &v);
    return v;
}

ID3D11BlendState* D3D11Backend::BlendState(const D3D11_BLEND_DESC& d) {
    auto& e = blend_states_[Hash(&d, sizeof(d))];
    if (!e) dev_->CreateBlendState(&d, &e);
    return e.Get();
}

ID3D11DepthStencilState* D3D11Backend::DepthState(const D3D11_DEPTH_STENCIL_DESC& d) {
    auto& e = depth_states_[Hash(&d, sizeof(d))];
    if (!e) dev_->CreateDepthStencilState(&d, &e);
    return e.Get();
}

ID3D11RasterizerState* D3D11Backend::RasterState(const D3D11_RASTERIZER_DESC& d) {
    auto& e = raster_states_[Hash(&d, sizeof(d))];
    if (!e) dev_->CreateRasterizerState(&d, &e);
    return e.Get();
}

ID3D11SamplerState* D3D11Backend::Sampler(const D3D11_SAMPLER_DESC& d) {
    uint64_t key = Hash(&d, sizeof(d));
    auto it = samplers_.find(key);
    if (it != samplers_.end()) return it->second.Get();
    // D3D11 keeps at most 4096 unique sampler objects
    if (samplers_.size() >= 3500) {
        ctx_->PSSetSamplers(0, 4, std::array<ID3D11SamplerState*, 4>{}.data());
        binds_.views = false;
        samplers_.clear();
    }
    ComPtr<ID3D11SamplerState> s;
    if (FAILED(dev_->CreateSamplerState(&d, &s))) LOG_FIRST(4, "d3d11: sampler creation failed");
    return (samplers_[key] = s).Get();
}

// ---- shader keys ----------------------------------------------------------------------------------------------------
//
// A key is what one generated shader is made from, not the shader: a pixel shader's PixelKey, or a vertex shader's
// inputs (the game's vertex program or the fixed function setup). The game's shaders come from a few hundred keys; a
// key regenerates its shader with this build's generator, so a list stays good when the generator changes, where
// compiled code would not. The shipped shader_keys.bin and this PC's shader_keys_local.bin (added to as the game
// draws something new) are built at startup on every core, into shaders.cache, before the game needs them; the
// panel in the menus' style (src/common/overlay.cpp) holds the game at its first frame while 20 or more build.
// Every start also logs this PC's keys the shipped list lacks as "[SHADER-KEY] HRK1 <base64>" lines, and RecordKey
// logs each new key the moment the game first draws with it, which scripts/merge_shader_keys.py folds into
// installer/shader_keys.bin from players' logs.
std::string SpriteSizeHlsl(std::string s);

namespace {

constexpr char kKeysMagic[8] = {'H', 'R', 'S', 'H', 'K', 'E', 'Y', '1'};
enum : uint8_t { kKeyPixel = 1, kKeyFixedVertex = 2, kKeyProgramVertex = 3 };

struct KeysHeader {
    char magic[8];
    uint32_t pixel_key, fixed_key;  // sizeof(PixelKey), sizeof(FixedKey): another build's layout is not read
};

constexpr uint32_t kKeyPad = 0x3F800000;
struct FixedVertexKey {
    uint16_t regs;
    uint8_t pretransformed, quad;
    uint32_t reserved;
    uint64_t decode;
    FixedKey fk;
    // Once padding, with whatever was there: on Windows nearly always this, which the lists therefore have; on ARM
    // something else every run, and the same key looked new each time. No shader is made from it.
    uint32_t pad = kKeyPad;
};
static_assert(sizeof(FixedVertexKey) == 48);

struct ProgramVertexKey {
    uint16_t regs;
    uint8_t sprite, quad;
    uint32_t words;  // the program's dwords follow
    uint64_t decode;
};

// a key's shader source and profile, as EnsureVertexShader and EnsurePixelShader make it; empty when damaged
std::string ShaderKeySource(uint8_t kind, const std::vector<uint8_t>& d, const char*& profile) {
    if (kind == kKeyPixel && d.size() == sizeof(PixelKey)) {
        PixelKey pk;
        std::memcpy(&pk, d.data(), sizeof(pk));
        profile = "ps_5_0";
        return PixelHlsl(pk);
    }
    profile = "vs_5_0";
    std::string src;
    bool quad = false;
    if (kind == kKeyFixedVertex && d.size() == sizeof(FixedVertexKey)) {
        FixedVertexKey k;
        std::memcpy(&k, d.data(), sizeof(k));
        src = ReversedDepthHlsl(FixedVertexHlsl(k.regs, k.pretransformed != 0, k.decode, k.fk));
        quad = k.quad != 0;
    } else if (kind == kKeyProgramVertex && d.size() >= sizeof(ProgramVertexKey)) {
        ProgramVertexKey k;
        std::memcpy(&k, d.data(), sizeof(k));
        if (d.size() != sizeof(k) + size_t(k.words) * 4 || !k.words) return {};
        std::vector<uint32_t> program(k.words);
        std::memcpy(program.data(), d.data() + sizeof(k), size_t(k.words) * 4);
        src = VertexProgramHlsl(program, k.regs, k.decode);
        if (k.sprite) src = SpriteSizeHlsl(std::move(src));
        src = ReversedDepthHlsl(std::move(src));
        quad = k.quad != 0;
    } else {
        return {};
    }
    return quad ? QuadHlsl(std::move(src)) : src;
}

uint64_t KeyHash(uint8_t kind, const void* data, size_t size) { return Hash(data, size, kind); }

struct KeyRecord {
    uint8_t kind;
    std::vector<uint8_t> data;
};

// a list's keys; false when missing or another build's
bool ReadKeys(const std::filesystem::path& path, std::vector<KeyRecord>& out) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;
    KeysHeader h{};
    bool ok = std::fread(&h, sizeof(h), 1, f) == 1 && !std::memcmp(h.magic, kKeysMagic, 8) &&
              h.pixel_key == sizeof(PixelKey) && h.fixed_key == sizeof(FixedKey);
    while (ok) {
        uint8_t kind = 0;
        uint32_t size = 0;
        if (std::fread(&kind, 1, 1, f) != 1 || std::fread(&size, 4, 1, f) != 1 || size > (1u << 20)) break;
        KeyRecord r{kind, std::vector<uint8_t>(size)};
        if (std::fread(r.data.data(), 1, size, f) != size) break;
        if (kind == kKeyFixedVertex && size == sizeof(FixedVertexKey))
            std::memcpy(r.data.data() + offsetof(FixedVertexKey, pad), &kKeyPad, 4);
        out.push_back(std::move(r));
    }
    std::fclose(f);
    return ok;
}

std::string Base64(const uint8_t* p, size_t n) {
    static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string o;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = uint32_t(p[i]) << 16 | (i + 1 < n ? uint32_t(p[i + 1]) << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        o += b64[v >> 18 & 63];
        o += b64[v >> 12 & 63];
        o += i + 1 < n ? b64[v >> 6 & 63] : '=';
        o += i + 2 < n ? b64[v & 63] : '=';
    }
    return o;
}

// what the builder is doing, for the overlay's panel
std::atomic<int> g_build_total{0}, g_build_done{0};
std::atomic<bool> g_build_running{false}, g_build_wait{false};
constexpr int kBuildWait = 20;  // this many or more to build: the game waits behind the panel

// this PC's keys the shipped list lacks, as "HRK1 <base64>", for SharedShaderKeys
std::mutex g_share_mu;
std::vector<std::string> g_share;

std::string KeyLine(uint8_t kind, const void* data, size_t size) {
    std::vector<uint8_t> b(1 + size);
    b[0] = kind;
    std::memcpy(b.data() + 1, data, size);
    return "HRK1 " + Base64(b.data(), b.size());
}

// compile flags and hash as D3D11Backend::Compile has them
uint64_t SourceHash(const std::string& src, const char* entry, const char* profile) {
    uint64_t profile_seed = Hash(profile, std::strlen(profile));
    uint64_t entry_seed = Hash(entry, std::strlen(entry), profile_seed);
    return Hash(src.data(), src.size(), entry_seed);
}

}  // namespace

bool BuildStatusNow(int* done, int* total) {
    int n = g_build_total, d = g_build_done;
    if (done) *done = std::min(d, n);
    if (total) *total = n;
    return g_build_running && g_build_wait;
}

void D3D11Backend::RecordKey(uint8_t kind, const void* data, size_t size) {
    uint64_t h = KeyHash(kind, data, size);
    std::lock_guard lock(cache_mu_);
    if (!known_keys_.insert(h).second || !keys_out_) return;
    uint32_t n = uint32_t(size);
    std::fwrite(&kind, 1, 1, keys_out_);
    std::fwrite(&n, 4, 1, keys_out_);
    std::fwrite(data, 1, size, keys_out_);
    std::fflush(keys_out_);
    // into this run's log as well, so a report sent right after a stutter carries the shader that caused it
    std::string line = KeyLine(kind, data, size);
    static int live = 0;
    if (live++ < 3000) LOGR("[SHADER-KEY] %s", line.c_str());
    std::lock_guard share(g_share_mu);
    g_share.push_back(std::move(line));
}

void D3D11Backend::StartShaderBuild() {
    std::filesystem::path dir = app::CacheDir();
    std::vector<KeyRecord> shipped, local;
#ifdef _WIN32
    ReadKeys(dir / "shader_keys.bin", shipped);
#else
    ReadKeys(app::ShippedDir() / "shader_keys.bin", shipped);
#endif
    // the newest list the project published since this release, fetched by the game (src/common/shader_share.cpp)
    // or put here by the player; counted as shipped
    size_t from_release = shipped.size();
    std::unordered_set<uint64_t> shipped_hashes;
    for (const KeyRecord& r : shipped) shipped_hashes.insert(KeyHash(r.kind, r.data.data(), r.data.size()));
    std::vector<KeyRecord> online;
    ReadKeys(dir / "shader_keys_online.bin", online);
    for (KeyRecord& r : online)
        if (shipped_hashes.insert(KeyHash(r.kind, r.data.data(), r.data.size())).second) shipped.push_back(std::move(r));
    bool have_local = ReadKeys(dir / "shader_keys_local.bin", local);
    // this PC's keys the shipped list lacks, into the log for reports
    int extra = 0, logged = 0;
    for (const KeyRecord& r : local) {
        if (!shipped_hashes.insert(KeyHash(r.kind, r.data.data(), r.data.size())).second) continue;
        extra++;
        std::string line = KeyLine(r.kind, r.data.data(), r.data.size());
        if (logged < 3000) {
            LOGR("[SHADER-KEY] %s", line.c_str());
            logged++;
        }
        std::lock_guard share(g_share_mu);
        g_share.push_back(std::move(line));
    }
    std::vector<KeyRecord> all;
    {
        std::lock_guard lock(cache_mu_);
        for (auto* list : {&shipped, &local})
            for (KeyRecord& r : *list)
                if (known_keys_.insert(KeyHash(r.kind, r.data.data(), r.data.size())).second) all.push_back(std::move(r));
        keys_out_ = _wfopen((dir / "shader_keys_local.bin").c_str(), have_local ? L"ab" : L"wb");
        if (keys_out_ && !have_local) {
            KeysHeader h{};
            std::memcpy(h.magic, kKeysMagic, 8);
            h.pixel_key = sizeof(PixelKey);
            h.fixed_key = sizeof(FixedKey);
            std::fwrite(&h, sizeof(h), 1, keys_out_);
            std::fflush(keys_out_);
        }
    }
    LOGR("shaders: %zu keys (%zu shipped, %zu published since, %d more from this PC)", all.size(), from_release,
         shipped.size() - from_release, extra);
    if (all.empty()) {
        WarmShaders();
        return;
    }
    g_build_running = true;
    std::thread([this, all = std::move(all)]() mutable {
        auto t0 = std::chrono::steady_clock::now();
        // the keys whose shaders shaders.cache lacks
        struct Job {
            std::string src;
            const char* profile;
            uint64_t hash;
        };
        auto jobs = std::make_shared<std::vector<Job>>();
        for (const KeyRecord& r : all) {
            const char* profile = nullptr;
            std::string src = ShaderKeySource(r.kind, r.data, profile);
            if (src.empty()) continue;
            uint64_t h = SourceHash(src, "main", profile);
            std::lock_guard lock(cache_mu_);
            if (!disk_.count(h)) jobs->push_back({std::move(src), profile, h});
        }
        int n = int(jobs->size());
        g_build_total = n;
        g_build_done = 0;
        g_build_wait = n >= kBuildWait;
        int threads = n >= kBuildWait ? int(std::clamp(std::thread::hardware_concurrency(), 1u, 8u)) : 1;
        LOGR("shaders: %d to build of %zu, %d thread%s%s", n, all.size(), threads, threads == 1 ? "" : "s",
             g_build_wait ? ", the game waits" : "");
        if (!n) {
            g_build_running = false;
            WarmShaders();
            return;
        }
        auto next = std::make_shared<std::atomic<int>>(0);
        auto left = std::make_shared<std::atomic<int>>(threads);
        for (int t = 0; t < threads; t++) {
            std::thread([this, jobs, next, left, n, t0, idle = !g_build_wait] {
                if (idle) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_IDLE);
                for (int i; (i = (*next)++) < n;) {
                    const Job& j = (*jobs)[size_t(i)];
                    bool have;
                    {
                        std::lock_guard lock(cache_mu_);
                        have = disk_.count(j.hash) || blobs_.count(j.hash);  // the game got there first
                    }
                    ComPtr<ID3DBlob> code, err;
                    if (!have && SUCCEEDED(hlsl::Compile(j.src.data(), j.src.size(), nullptr, "main",
                                                      j.profile, D3DCOMPILE_OPTIMIZATION_LEVEL1, &code, &err))) {
                        std::lock_guard lock(cache_mu_);
                        auto* p = static_cast<const uint8_t*>(code->GetBufferPointer());
                        disk_[j.hash].assign(p, p + code->GetBufferSize());
                        SaveShader(j.hash, code.Get());
                    }
                    g_build_done++;
                }
                if (--*left == 0) {
                    g_build_running = false;
                    double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                    LOGR("shaders: built %d in %.1f s", n, s);
                    WarmShaders();
                }
            }).detach();
        }
    }).detach();
}

int D3D11Backend::BuildOnlineKeys() {
    std::vector<KeyRecord> online, fresh;
    ReadKeys(app::CacheDir() / "shader_keys_online.bin", online);
    {
        std::lock_guard lock(cache_mu_);
        for (KeyRecord& r : online)
            if (known_keys_.insert(KeyHash(r.kind, r.data.data(), r.data.size())).second) fresh.push_back(std::move(r));
    }
    int keys = int(fresh.size());
    if (!keys) return 0;
    // one idle thread, the game never waits for it and the startup panel's count is left alone; a shader the game
    // draws with before it is built is compiled by the game as before
    std::thread([this, fresh = std::move(fresh)] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_IDLE);
        auto t0 = std::chrono::steady_clock::now();
        int built = 0;
        for (const KeyRecord& r : fresh) {
            const char* profile = nullptr;
            std::string src = ShaderKeySource(r.kind, r.data, profile);
            if (src.empty()) continue;
            uint64_t h = SourceHash(src, "main", profile);
            {
                std::lock_guard lock(cache_mu_);
                if (disk_.count(h) || blobs_.count(h)) continue;
            }
            ComPtr<ID3DBlob> code, err;
            if (FAILED(hlsl::Compile(src.data(), src.size(), nullptr, "main", profile, D3DCOMPILE_OPTIMIZATION_LEVEL1,
                                     &code, &err)))
                continue;
            std::lock_guard lock(cache_mu_);
            if (disk_.count(h)) continue;
            auto* p = static_cast<const uint8_t*>(code->GetBufferPointer());
            disk_[h].assign(p, p + code->GetBufferSize());
            SaveShader(h, code.Get());
            built++;
        }
        double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        LOGR("shaders: built %d from the fetched list in %.1f s", built, s);
    }).detach();
    return keys;
}

// the program type of compiled code: 0 pixel, 1 vertex, 2 geometry (the version token that starts its SHEX or SHDR
// chunk), -1 when it is not DXBC
static int ShaderType(const std::vector<uint8_t>& c) {
    auto u32 = [&](size_t at) {
        uint32_t v;
        std::memcpy(&v, c.data() + at, 4);
        return v;
    };
    if (c.size() < 32 || std::memcmp(c.data(), "DXBC", 4)) return -1;
    uint32_t chunks = u32(28);
    for (uint32_t i = 0; i < chunks && 32 + 4 * size_t(i) + 4 <= c.size(); i++) {
        size_t at = u32(32 + 4 * size_t(i));
        if (at + 12 > c.size()) continue;
        if (!std::memcmp(c.data() + at, "SHEX", 4) || !std::memcmp(c.data() + at, "SHDR", 4))
            return int(u32(at + 8) >> 16);
    }
    return -1;
}

#ifndef _WIN32
void D3D11Backend::WarmPipelines() {
    static std::atomic<bool> once{false};
    if (once.exchange(true)) return;
    std::thread([this] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_IDLE);
        while (!device_ready_) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        std::unordered_map<uint64_t, std::vector<uint8_t>> codes;
        for (uint64_t h : d3dvk::PipelineShaders()) codes[h];
        if (codes.empty()) return;
        std::vector<uint64_t> all;
        {
            std::lock_guard lock(cache_mu_);
            for (auto& e : disk_) all.push_back(e.first);
        }
        // one at a time: the game needs the lock for its own shaders, and takes those out of disk_
        for (uint64_t k : all) {
            std::lock_guard lock(cache_mu_);
            const uint8_t* p = nullptr;
            size_t n = 0;
            if (auto d = disk_.find(k); d != disk_.end()) {
                p = d->second.data();
                n = d->second.size();
            } else if (auto b = blobs_.find(k); b != blobs_.end() && b->second) {
                p = static_cast<const uint8_t*>(b->second->GetBufferPointer());
                n = b->second->GetBufferSize();
            }
            if (!p) continue;
            if (auto c = codes.find(d3dvk::ShaderContent(p, n)); c != codes.end()) c->second.assign(p, p + n);
        }
        d3dvk::MakePipelinesAhead(std::move(codes));
    }).detach();
}
#endif

void D3D11Backend::WarmShaders() {
#ifndef _WIN32
    WarmPipelines();
#endif
    // XBE_WARM_SHADERS=1 does it on Windows too, to test it
    if (!hlsl::UnderWine() && !GetEnvironmentVariableW(L"XBE_WARM_SHADERS", nullptr, 0)) return;
    std::vector<std::vector<uint8_t>> codes;
    {
        std::lock_guard lock(cache_mu_);
        codes.reserve(disk_.size());
        for (auto& [hash, code] : disk_) codes.push_back(code);
    }
    std::thread([this, codes = std::move(codes)] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_IDLE);
        while (!device_ready_) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        auto t0 = std::chrono::steady_clock::now();
        std::vector<ComPtr<ID3D11DeviceChild>> made;
        made.reserve(codes.size());
        for (const auto& c : codes) {
            ComPtr<ID3D11DeviceChild> obj;
            switch (ShaderType(c)) {
            case 0: {
                ComPtr<ID3D11PixelShader> ps;
                if (SUCCEEDED(dev_->CreatePixelShader(c.data(), c.size(), nullptr, &ps))) obj = ps;
                break;
            }
            case 1: {
                ComPtr<ID3D11VertexShader> vs;
                if (SUCCEEDED(dev_->CreateVertexShader(c.data(), c.size(), nullptr, &vs))) obj = vs;
                break;
            }
            case 2: {
                ComPtr<ID3D11GeometryShader> gs;
                if (SUCCEEDED(dev_->CreateGeometryShader(c.data(), c.size(), nullptr, &gs))) obj = gs;
                break;
            }
            default:
                break;
            }
            if (obj) made.push_back(std::move(obj));
        }
        double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        LOGR("shaders: %zu of %zu created ahead in %.1f s", made.size(), codes.size(), s);
        std::lock_guard lock(cache_mu_);
        warm_ = std::move(made);
    }).detach();
}

// shaders.cache: "HRSHADER" and a version, then records of hash (8 bytes), size (4 bytes) and the compiled code; a new
// shader is added at the end. A damaged or foreign file is ignored and started again.
constexpr char kCacheMagic[8] = {'H', 'R', 'S', 'H', 'A', 'D', 'E', 'R'};
#ifdef _WIN32
constexpr uint32_t kCacheVersion = 1;
#else
constexpr uint32_t kCacheVersion = 101;  // SPIR-V (posix/spirv_blob.h)
#endif

void D3D11Backend::LoadShaderCache() {
    std::filesystem::path path = app::CacheDir() / "shaders.cache";
    bool fresh = true;
    if (FILE* in = _wfopen(path.c_str(), L"rb")) {
        char magic[8] = {};
        uint32_t version = 0;
        if (std::fread(magic, 1, 8, in) == 8 && std::fread(&version, 4, 1, in) == 1 &&
            !std::memcmp(magic, kCacheMagic, 8) && version == kCacheVersion) {
            fresh = false;
            for (;;) {
                uint64_t hash = 0;
                uint32_t size = 0;
                if (std::fread(&hash, 8, 1, in) != 1 || std::fread(&size, 4, 1, in) != 1 || size > (16u << 20)) break;
                std::vector<uint8_t> code(size);
                if (std::fread(code.data(), 1, size, in) != size) break;
                disk_[hash] = std::move(code);
            }
        }
        std::fclose(in);
    }
    cache_out_ = _wfopen(path.c_str(), fresh ? L"wb" : L"ab");
    if (cache_out_ && fresh) {
        std::fwrite(kCacheMagic, 1, 8, cache_out_);
        std::fwrite(&kCacheVersion, 4, 1, cache_out_);
        std::fflush(cache_out_);
    }
    LOGR("d3d11: %zu shaders from %s%s", disk_.size(), path.filename().string().c_str(), cache_out_ ? "" : " (cannot write it)");
}

void D3D11Backend::SaveShader(uint64_t hash, ID3DBlob* code) {
    if (!cache_out_ || !code) return;
    uint32_t size = uint32_t(code->GetBufferSize());
    std::fwrite(&hash, 8, 1, cache_out_);
    std::fwrite(&size, 4, 1, cache_out_);
    std::fwrite(code->GetBufferPointer(), 1, size, cache_out_);
    std::fflush(cache_out_);
}

ID3DBlob* D3D11Backend::Compile(const std::string& src, const char* entry, const char* profile, uint64_t& hash) {
    // one source can hold several entry points
    uint64_t profile_seed = Hash(profile, std::strlen(profile));
    uint64_t entry_seed = Hash(entry, std::strlen(entry), profile_seed);
    hash = Hash(src.data(), src.size(), entry_seed);
    {
        std::lock_guard lock(cache_mu_);
        auto it = blobs_.find(hash);
        if (it != blobs_.end()) return it->second.Get();
    }
    {
        std::lock_guard lock(cache_mu_);
        if (auto d = disk_.find(hash); d != disk_.end()) {
            ComPtr<ID3DBlob> cached;
            if (SUCCEEDED(hlsl::CreateBlob(d->second.size(), &cached))) {
                std::memcpy(cached->GetBufferPointer(), d->second.data(), d->second.size());
                disk_.erase(d);
                blobs_[hash] = cached;
                return cached.Get();
            }
        }
    }
    ComPtr<ID3DBlob> code;
    ComPtr<ID3DBlob> err;
    PerfScope perf_compile{g_perf.compile};
    g_perf.shaders++;
    auto t0 = std::chrono::steady_clock::now();
    HRESULT hr = hlsl::Compile(src.data(), src.size(), nullptr, entry, profile,
                            D3DCOMPILE_OPTIMIZATION_LEVEL1, &code, &err);
    g_shader_stats.waited++;
    g_shader_stats.wait_us += uint64_t(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
    if (FAILED(hr)) {
        LOGE("d3d11: %s compile failed: %s", profile, err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
        LOGE("%s", src.c_str());
        std::lock_guard lock(cache_mu_);
        blobs_[hash] = nullptr;
        return nullptr;
    }
    std::lock_guard lock(cache_mu_);
    blobs_[hash] = code;
    SaveShader(hash, code.Get());
    return code.Get();
}

// a shader already built: compiled this run, in shaders.cache, or just finished by a builder thread
ID3DBlob* D3D11Backend::Ready(uint64_t hash, bool& found) {
    found = true;
    {
        std::lock_guard lock(cache_mu_);
        if (auto it = blobs_.find(hash); it != blobs_.end()) return it->second.Get();
        if (auto d = disk_.find(hash); d != disk_.end()) {
            ComPtr<ID3DBlob> cached;
            if (SUCCEEDED(hlsl::CreateBlob(d->second.size(), &cached))) {
                std::memcpy(cached->GetBufferPointer(), d->second.data(), d->second.size());
                disk_.erase(d);
                blobs_[hash] = cached;
                return cached.Get();
            }
        }
    }
    if (queued_.count(hash)) {
        ComPtr<ID3DBlob> code;
        {
            std::lock_guard lock(job_mu_);
            auto it = built_.find(hash);
            if (it != built_.end()) {
                code = std::move(it->second);
                built_.erase(it);
                queued_.erase(hash);
                std::lock_guard cache(cache_mu_);
                blobs_[hash] = code;  // null when it failed: the draw stays skipped, as on the spot
                return code.Get();
            }
        }
    }
    found = false;
    return nullptr;
}

// the shader for a draw: ready, built now (wait), or queued for the builders and null until they finish
ID3DBlob* D3D11Backend::Shader(const std::string& src, const char* entry, const char* profile, uint64_t& hash,
                               bool wait) {
    hash = SourceHash(src, entry, profile);
    bool found;
    if (ID3DBlob* b = Ready(hash, found); found) return b;
    if (wait || wait_all_) return Compile(src, entry, profile, hash);
    if (queued_.insert(hash).second) BuildInBackground({src, entry, profile, hash});
    return nullptr;
}

void D3D11Backend::BuildInBackground(ShaderJob job) {
    {
        std::lock_guard lock(job_mu_);
        jobs_.push_back(std::move(job));
    }
    job_cv_.notify_one();
    if (builders_) return;
    builders_ = true;
    // a few threads below the game's: a new area can bring dozens of shaders at once
    unsigned n = std::clamp(std::thread::hardware_concurrency() / 4, 1u, 3u);
    for (unsigned i = 0; i < n; i++) {
        std::thread([this] {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            for (;;) {
                ShaderJob j;
                {
                    std::unique_lock lock(job_mu_);
                    job_cv_.wait(lock, [this] { return !jobs_.empty(); });
                    j = std::move(jobs_.front());
                    jobs_.pop_front();
                }
                ComPtr<ID3DBlob> code, err;
                if (FAILED(hlsl::Compile(j.src.data(), j.src.size(), nullptr, j.entry, j.profile,
                                         D3DCOMPILE_OPTIMIZATION_LEVEL1, &code, &err))) {
                    LOGE("d3d11: %s compile failed: %s", j.profile,
                         err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
                    LOGE("%s", j.src.c_str());
                    code.Reset();
                } else {
                    std::lock_guard lock(cache_mu_);
                    SaveShader(j.hash, code.Get());
                }
                g_shader_stats.built++;
                std::lock_guard lock(job_mu_);
                built_[j.hash] = std::move(code);
            }
        }).detach();
    }
}

ID3D11VertexShader* D3D11Backend::VertexShader(uint64_t hash, ID3DBlob* b) {
    if (!b) return nullptr;
    auto& e = vs_[hash];
    if (!e) dev_->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &e);
    return e.Get();
}

ID3D11PixelShader* D3D11Backend::PixelShader(uint64_t hash, ID3DBlob* b) {
    if (!b) return nullptr;
    auto& e = ps_[hash];
    if (!e) dev_->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &e);
    return e.Get();
}

ID3D11GeometryShader* D3D11Backend::GeometryShader(uint64_t hash, ID3DBlob* b) {
    if (!b) return nullptr;
    auto& e = gs_[hash];
    if (!e) dev_->CreateGeometryShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &e);
    return e.Get();
}

// vs and entry of a full screen pass source; false when either fails to compile
bool D3D11Backend::FsShaders(const char* hlsl, const char* entry, FsPipe& p) {
    uint64_t vh;
    uint64_t ph;
    ID3DBlob* vs = Compile(hlsl, "vs", "vs_5_0", vh);
    ID3DBlob* ps = entry ? Compile(hlsl, entry, "ps_5_0", ph) : nullptr;
    p.vs = VertexShader(vh, vs);
    p.ps = entry ? PixelShader(ph, ps) : nullptr;
    return p.vs && (!entry || p.ps);
}

void D3D11Backend::SetFullViewport(uint32_t w, uint32_t h) {
    D3D11_VIEWPORT vp{0, 0, float(w), float(h), 0, 1};
    D3D11_RECT scissor{0, 0, LONG(w), LONG(h)};
    ctx_->RSSetViewports(1, &vp);
    ctx_->RSSetScissorRects(1, &scissor);
    binds_.rasterizer = false;
}

// one w x h colour target for a Blit, the draw's bound targets forgotten
void D3D11Backend::SetBlitTarget(ID3D11RenderTargetView* rtv, uint32_t w, uint32_t h) {
    ctx_->OMSetRenderTargets(1, &rtv, nullptr);
    bound_rt_ = bound_ds_ = nullptr;
    SetFullViewport(w, h);
}

// the full screen triangle: cb at b0 and b1, views from t0, the blit samplers
void D3D11Backend::DrawFullScreen(const FsPipe& p, const float* cb, size_t floats, ID3D11ShaderResourceView* const* srv,
                                  uint32_t nsrv, const float factor[4], uint32_t stencil_ref) {
    binds_.pso = nullptr;
    binds_.topology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    binds_.cbs = false;
    binds_.output = false;
    binds_.views = false;
    float data[64] = {};
    std::memcpy(data, cb, std::min<size_t>(floats, 64) * sizeof(float));
    WriteBuffer(cb_pass_.Get(), data, sizeof(data));
    ID3D11Buffer* cbs[2] = {cb_pass_.Get(), cb_pass_.Get()};
    ctx_->IASetInputLayout(nullptr);
    ctx_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx_->VSSetShader(p.vs, nullptr, 0);
    ctx_->GSSetShader(nullptr, nullptr, 0);
    ctx_->PSSetShader(p.ps, nullptr, 0);
    ctx_->VSSetConstantBuffers(0, 2, cbs);
    ctx_->PSSetConstantBuffers(0, 2, cbs);
    ID3D11ShaderResourceView* views[4] = {};
    for (uint32_t i = 0; i < nsrv && i < 4; i++) views[i] = srv[i];
    ctx_->PSSetShaderResources(0, 4, views);
    ID3D11SamplerState* smp[4] = {smp_blit_[0].Get(), smp_blit_[1].Get(), smp_blit_[2].Get(), smp_blit_[3].Get()};
    ctx_->PSSetSamplers(0, 4, smp);
    ctx_->RSSetState(rs_fs_.Get());
    const float ones[4] = {1, 1, 1, 1};
    ctx_->OMSetBlendState(p.bs ? p.bs : bs_none_.Get(), factor ? factor : ones, 0xFFFFFFFF);
    ctx_->OMSetDepthStencilState(p.dss ? p.dss : dss_off_.Get(), stencil_ref);
    ctx_->Draw(3, 0);
    // a source left bound as a view would be unbound with a warning when next drawn to
    ID3D11ShaderResourceView* none[4] = {};
    ctx_->PSSetShaderResources(0, 4, none);
}

void D3D11Backend::Blit(ID3D11Texture2D* src, DXGI_FORMAT fmt, const float uvrect[4], const BlitOptions& o) {
    ComPtr<ID3D11ShaderResourceView> view = MakeSrv(src, fmt);
    BlitView(view.Get(), uvrect, o);
}

void D3D11Backend::BlitView(ID3D11ShaderResourceView* view, const float uvrect[4], const BlitOptions& o) {
    static FsPipe base;
    if (!base.vs && !FsShaders(kBlitHlsl, "psmain", base)) return;
    FsPipe p = base;
    if (o.over) {
        // premultiplied colour, the target keeps its alpha
        D3D11_BLEND_DESC bd{};
        auto& b = bd.RenderTarget[0];
        b.BlendEnable = TRUE;
        b.SrcBlend = D3D11_BLEND_ONE;
        b.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        b.SrcBlendAlpha = D3D11_BLEND_ZERO;
        b.DestBlendAlpha = D3D11_BLEND_ONE;
        b.BlendOp = b.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        b.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        p.bs = BlendState(bd);
    }
    ID3D11ShaderResourceView* views[2] = {view, lut_srv_.Get()};
    float c[8] = {uvrect[0], uvrect[1], uvrect[2], uvrect[3],
                  o.gamma ? 1.0f : 0.0f, o.alpha ? 1.0f : 0.0f, float(o.taps), o.mul};
    DrawFullScreen(p, c, 8, views, 2);
}

void D3D11Backend::Pass(const char* hlsl, const char* entry, ID3D11RenderTargetView* rt, uint32_t w, uint32_t h,
                        ID3D11Texture2D* const src[3], const DXGI_FORMAT fmt[3], const float p[8], float blend) {
    FsPipe pipe;
    if (!FsShaders(hlsl, entry, pipe)) return;
    if (blend >= 0) {
        D3D11_BLEND_DESC bd{};
        auto& b = bd.RenderTarget[0];
        b.BlendEnable = TRUE;
        b.SrcBlend = b.SrcBlendAlpha = D3D11_BLEND_BLEND_FACTOR;
        b.DestBlend = b.DestBlendAlpha = D3D11_BLEND_INV_BLEND_FACTOR;
        b.BlendOp = b.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        b.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        pipe.bs = BlendState(bd);
    }
    ComPtr<ID3D11ShaderResourceView> views[3];
    ID3D11ShaderResourceView* raw[3] = {};
    for (int i = 0; i < 3; i++) {
        if (src[i]) views[i] = MakeSrv(src[i], fmt[i]);
        raw[i] = views[i].Get();
    }
    SetBlitTarget(rt, w, h);
    float f[4] = {blend, blend, blend, blend};
    DrawFullScreen(pipe, p, 8, raw, 3, blend >= 0 ? f : nullptr);
    bound_rt_ = bound_ds_ = nullptr;
}

// a copy of the target to read while drawing to it
ID3D11Texture2D* D3D11Backend::Feedback(Target& t) {
    if (!t.fb) {
        D3D11_TEXTURE2D_DESC td;
        t.res->GetDesc(&td);
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(dev_->CreateTexture2D(&td, nullptr, &t.fb))) return nullptr;
        t.fb_srv = MakeSrv(t.fb.Get(), t.depth ? kDepthRead : t.fmt);
    }
    ctx_->CopyResource(t.fb.Get(), t.res.Get());
    return t.fb.Get();
}

// a resized target gives back its resources
void D3D11Backend::ReleaseTarget(std::unordered_map<uint64_t, Target>::iterator it) {
    if (bound_rt_ == &it->second || bound_ds_ == &it->second) {
        bound_rt_ = bound_ds_ = nullptr;
        ctx_->OMSetRenderTargets(0, nullptr, nullptr);
    }
    targets_.erase(it);
}

// the host texture of a new target with its views, cleared; at render scale or the extension's
bool D3D11Backend::CreateTargetResource(Target& t, const Surface& s) {
    float sc = scale_;
    if (ext_) ext_->MakeTarget(s, t.depth, t.gw, t.gh, sc, t.fmt);
    float sx = ScreenSized(t) ? sc * wide_ : sc;
    t.w = std::max(1u, uint32_t(std::lround(t.gw * sx)));
    t.h = std::max(1u, uint32_t(std::lround(t.gh * sc)));
    if (t.depth) {
        D3D11_TEXTURE2D_DESC td =
            Texture2DDesc(kDepthTypeless, t.w, t.h, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE);
        if (FAILED(dev_->CreateTexture2D(&td, nullptr, &t.res))) return false;
        D3D11_DEPTH_STENCIL_VIEW_DESC dv{};
        dv.Format = kDepthFormat;
        dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        if (FAILED(dev_->CreateDepthStencilView(t.res.Get(), &dv, &t.dsv))) return false;
        t.srv = MakeSrv(t.res.Get(), kDepthRead);
        ctx_->ClearDepthStencilView(t.dsv.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, kDepthFar, 0);
    } else {
        D3D11_TEXTURE2D_DESC td = Texture2DDesc(t.fmt, t.w, t.h, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
        if (FAILED(dev_->CreateTexture2D(&td, nullptr, &t.res))) return false;
        if (FAILED(dev_->CreateRenderTargetView(t.res.Get(), nullptr, &t.rtv))) return false;
        t.srv = MakeSrv(t.res.Get(), t.fmt);
        float black[4] = {0, 0, 0, 0};
        ctx_->ClearRenderTargetView(t.rtv.Get(), black);
    }
    return true;
}

// targets_ key of a surface's colour or depth target
uint64_t TargetMapKey(uint32_t data, bool depth) { return uint64_t(data) << 1 | (depth ? 1 : 0); }

// a smaller depth surface's console size, above the address bits
constexpr int kKeyWidthShift = 34;
constexpr int kKeyHeightShift = 48;

// a smaller depth surface laid on the depth buffer's memory is a target of its own
uint64_t D3D11Backend::SizedTargetKey(uint32_t data, bool depth, uint32_t gw, uint32_t gh) const {
    uint64_t key = TargetMapKey(data, depth);
    bool small_depth = depth && (gw != guest_w_ || gh != guest_h_);
    if (!small_depth) return key;
    return key | uint64_t(gw) << kKeyWidthShift | uint64_t(gh) << kKeyHeightShift;
}

// alt: the extension's bits of the key
D3D11Backend::TargetSlot D3D11Backend::FindTargetSlot(const Surface& s, bool depth, uint64_t alt) {
    TargetSlot slot;
    slot.data = mem::VirtualFromPhysical(s.data);
    SurfaceSize(s, slot.gw, slot.gh);
    slot.key = SizedTargetKey(slot.data, depth, slot.gw, slot.gh) | alt;
    slot.it = targets_.find(slot.key);
    slot.sized = slot.it != targets_.end() && slot.it->second.gw == slot.gw && slot.it->second.gh == slot.gh;
    return slot;
}

// the surface's target at its size, null when there is none
Target* D3D11Backend::FindTarget(const Surface& s, bool depth) {
    if (!s.header) return nullptr;
    uint64_t alt = 0;
    if (ext_ && !ext_->TargetKey(s, depth, alt)) return nullptr;
    TargetSlot slot = FindTargetSlot(s, depth, alt);
    if (!slot.sized) return nullptr;
    UpdateTargetUsed(slot.data);
    return &slot.it->second;
}

// the surface's target, made again at its size when that changed
Target* D3D11Backend::EnsureTarget(const Surface& s, bool depth) {
    if (!s.header) return nullptr;
    uint64_t alt = 0;
    if (ext_ && !ext_->TargetKey(s, depth, alt)) return nullptr;
    TargetSlot slot = FindTargetSlot(s, depth, alt);
    UpdateTargetUsed(slot.data);
    if (slot.sized) return &slot.it->second;
    if (slot.it != targets_.end()) ReleaseTarget(slot.it);
    Target t;
    t.depth = depth;
    t.gw = slot.gw;
    t.gh = slot.gh;
    if (!CreateTargetResource(t, s)) {
        LOG_FIRST(8, "d3d11: target %ux%u could not be made", t.gw, t.gh);
        return nullptr;
    }
    g_perf.targets++;
    t.data = slot.data;
    t.bytes = GuestPitch(slot.gw) * slot.gh;
    if (depth) t.bytes = slot.gw * slot.gh * 4;
    t.epoch = DirtyEpoch(slot.data);
    t.sig = MemSig(slot.data, t.bytes);
    auto& ref = targets_[slot.key] = std::move(t);
    return &ref;
}

void D3D11Backend::UpdateTargetUsed(uint32_t data) {
    for (const UsedTarget& u : recent_used_) {
        if (u.data == data && u.frame == frame_) return;
    }
    target_used_[data] = frame_;
    recent_used_[recent_used_next_++ % recent_used_.size()] = {data, frame_};
}

bool D3D11Backend::BindTargets(const State& s) {
    Target* rt = EnsureTarget(s.rt, false);
    Target* ds = s.rs[kRsZEnable] || s.rs[kRsStencilEnable] ? EnsureTarget(s.zs, true) : nullptr;
    if (rt && ds && (rt->w != ds->w || rt->h != ds->h)) ds = nullptr;
    if (!rt && !ds) return false;
    if (rt) {
        if (LatchCpuWrite(*rt)) UploadTarget(*rt, s.rt);
        rt->drawn = true;
    }
    if (ds) ds->drawn = true;
    if (rt != bound_rt_ || ds != bound_ds_) {
        ID3D11RenderTargetView* rv = rt ? rt->rtv.Get() : nullptr;
        // views of these targets still bound for reading are dropped by D3D11 here
        ctx_->OMSetRenderTargets(rt ? 1 : 0, rt ? &rv : nullptr, ds ? ds->dsv.Get() : nullptr);
        bound_rt_ = rt;
        bound_ds_ = ds;
        binds_.views = false;
    }
    return true;
}

// src's depth drawn into dst's depth buffer
void D3D11Backend::DrawDepthCopy(Target& src, Target& dst) {
    static FsPipe base;
    if (!base.vs && !FsShaders(kDepthHlsl, "psmain", base)) return;
    if (cap_) fprintf(cap_, "%04u depth copy %08X to %08X\n", cap_i_++, src.data, dst.data);
    FsPipe p = base;
    D3D11_DEPTH_STENCIL_DESC dd{};
    dd.DepthEnable = TRUE;
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dd.DepthFunc = D3D11_COMPARISON_ALWAYS;
    p.dss = DepthState(dd);
    ctx_->OMSetRenderTargets(0, nullptr, dst.dsv.Get());
    SetFullViewport(dst.w, dst.h);
    ID3D11ShaderResourceView* v = src.srv.Get();
    float cb[4] = {};
    DrawFullScreen(p, cb, 4, &v, 1);
    dst.drawn = true;
    bound_rt_ = bound_ds_ = nullptr;
}

// a depth buffer drawn as colour into another depth buffer's memory: copied as depth
bool D3D11Backend::DepthCopy(const State& s) {
    TextureDesc d;
    if (!s.rt.header || !s.textures[0] || !Describe(s.textures[0], d) || Format(d.format).depth || d.cube ||
        d.depth != 1) {
        return false;
    }
    uint32_t gw;
    uint32_t gh;
    SurfaceSize(s.rt, gw, gh);
    auto di = targets_.find(SizedTargetKey(mem::VirtualFromPhysical(s.rt.data), true, gw, gh));
    auto si = targets_.find(SizedTargetKey(d.data, true, d.width, d.height));
    if (di == targets_.end() || si == targets_.end() || di == si) return false;
    DrawDepthCopy(si->second, di->second);
    return true;
}

// the pixels the CPU changed since the last Sync, opaque, the rest 0; t.read takes them
std::vector<uint8_t> LatchCpuChanges(Target& t) {
    std::vector<uint8_t> px(t.read.size(), 0);
    uint32_t guest_pitch = GuestPitch(t.gw);
    const uint8_t* guest = static_cast<const uint8_t*>(kernel::HostPtr(t.data));
    for (uint32_t y = 0; y < t.gh; y++) {
        for (uint32_t x = 0; x < t.gw; x++) {
            const uint8_t* c = guest + size_t(y) * guest_pitch + x * 4;
            size_t i = (size_t(y) * t.gw + x) * 4;
            if (!std::memcmp(c, &t.read[i], 4)) continue;
            std::memcpy(&t.read[i], c, 4);
            std::memcpy(&px[i], c, 3);
            px[i + 3] = 255;
        }
    }
    return px;
}

// BGRA pixels into a new w x h texture
ComPtr<ID3D11Texture2D> D3D11Backend::CreatePixelTexture(const std::vector<uint8_t>& px, uint32_t pitch, uint32_t w,
                                                         uint32_t h) {
    ComPtr<ID3D11Texture2D> tex;
    D3D11_TEXTURE2D_DESC td = Texture2DDesc(kBgra, w, h, D3D11_BIND_SHADER_RESOURCE);
    td.Usage = D3D11_USAGE_IMMUTABLE;
    if (px.size() < size_t(pitch) * h) return tex;
    D3D11_SUBRESOURCE_DATA init{px.data(), pitch, 0};
    dev_->CreateTexture2D(&td, &init, &tex);
    return tex;
}

// CPU pixels of a color surface into its host target, scaled
void D3D11Backend::UploadTarget(Target& t, const Surface& s) {
    g_perf.rtups++;
    TextureDesc d;
    if (!Describe(s.header, d) || Format(d.format).depth) return;
    std::vector<uint8_t> px;
    uint32_t pitch;
    // after a Sync only the pixels the CPU changed go over the picture, which stays at render scale
    bool over = !t.drawn && d.width == t.gw && d.height == t.gh && t.read.size() == size_t(t.gw) * t.gh * 4;
    if (over) {
        LOG_FIRST(4, "d3d11: CPU pixels drawn over target %08X", t.data);
        pitch = t.gw * 4;
        px = LatchCpuChanges(t);
    } else {
        DecodeLevel(d, 0, 0, static_cast<const uint8_t*>(kernel::HostPtr(d.data)), nullptr, px, pitch);
    }
    ComPtr<ID3D11Texture2D> tex = CreatePixelTexture(px, pitch, d.width, d.height);
    if (!tex) return;
    SetBlitTarget(t.rtv.Get(), t.w, t.h);
    float uv[4] = {0, 0, 1, 1};
    Blit(tex.Get(), kBgra, uv, {.alpha = true, .mul = 1 / t.range, .over = over});
    t.epoch = DirtyEpoch(t.data);
    t.sig = MemSig(t.data, t.bytes);
}

// the key's vertex attributes, ATTR0 to ATTR15 in register order; returns how many
// geometry shaders are there; not on phones, whose drivers have none, slow ones or ones that crash
bool GeometryShaders() {
#ifdef _WIN32
    return true;
#else
    return d3dvk::HasGeometryShaders();
#endif
}

constexpr uint32_t kEdgeBuffers = 5;  // EdgeVertexHlsl: a corner's buffers, the next corners' this many slots up each

uint32_t FillInputLayout(const PsoKey& k, D3D11_INPUT_ELEMENT_DESC el[16]) {
    uint32_t n = 0;
    uint32_t corners = k.edge && !GeometryShaders() ? 3 : 1;
    for (uint32_t c = 0; c < corners; c++) {
        for (uint32_t r = 0; r < 16 && n < 16; r++) {
            if (!((k.regs >> r) & 1)) continue;
            uint32_t e = k.elements[r];
            el[n++] = {"ATTR", r + 16 * c, DXGI_FORMAT(e & 0xFF), ((e >> 8) & 0xFF) + kEdgeBuffers * c, e >> 16,
                       D3D11_INPUT_PER_VERTEX_DATA, 0};
        }
    }
    return n;
}

constexpr uint32_t kFillWireframe = 0x1B01;  // D3DFILL_WIREFRAME
constexpr uint32_t kCullCw = 0x900;          // D3DCULL_CW

// a D3DCMP test on reversed depth: less and greater trade places
D3D11_COMPARISON_FUNC ReversedCmp(uint32_t v) {
    static const uint8_t mirror[8] = {0, 4, 2, 6, 1, 5, 3, 7};
    return D3D11_COMPARISON_FUNC(mirror[Cmp(v) - 1] + 1);
}

void FillDepthStencilDesc(const PsoKey& k, D3D11_DEPTH_STENCIL_DESC& ds) {
    ds.DepthEnable = k.zen;
    ds.DepthWriteMask = k.zwrite ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
    ds.DepthFunc = k.zen ? ReversedCmp(k.zfunc) : D3D11_COMPARISON_ALWAYS;
    ds.StencilEnable = k.sten;
    ds.StencilReadMask = UINT8(k.smask);
    ds.StencilWriteMask = UINT8(k.swmask);
    D3D11_DEPTH_STENCILOP_DESC so{StencilOp(k.sfail), StencilOp(k.szfail), StencilOp(k.spass),
                                  k.sten ? Cmp(k.sfunc) : D3D11_COMPARISON_ALWAYS};
    ds.FrontFace = ds.BackFace = so;
}

// A point sprite is a square of the program's point size in console pixels (oPts, which SpriteSizeHlsl passes in
// tc3.x) with the sprite's coordinates across it, 0 to 1 from the top left, as the console makes them for stage 3.
std::string SpriteHlsl() {
    std::string s = PointHlsl();
    s.erase(s.find("[maxvertexcount"));
    return s + R"([maxvertexcount(4)]
void main(point VOut v[1], inout TriangleStream<VOut> strip) {
    float2 half_size = v[0].tc3.x * v[0].pos.w / surf.xy;  // in clip units, the target spans 2 across surf.xy pixels
    for (int i = 0; i < 4; i++) {
        VOut o = v[0];
        float2 corner = float2(i & 1, i >> 1);
        o.pos.x += (corner.x * 2 - 1) * half_size.x;
        o.pos.y -= (corner.y * 2 - 1) * half_size.y;
        o.tc0 = float4(corner, 0, 1);  // stage 3 drawn as stage 0 (SpriteStageZero)
        o.tc3 = o.tc0;
        strip.Append(o);
    }
}
)";
}

// PointHlsl's and SpriteHlsl's work in the vertex shader itself, which runs once for each corner of a point's square
std::string PointCornersHlsl(std::string s, bool sprite) {
    const char* entry = "VOut main(";
    size_t at = s.find(entry);
    size_t open = at == std::string::npos ? at : at + std::strlen(entry);
    size_t space = open == std::string::npos ? open : s.find(' ', open);
    if (space == std::string::npos) {
        LOGE("d3d11: a vertex shader no longer fits PointCornersHlsl");
        return s;
    }
    std::string input = s.substr(open, space - open);
    s.replace(at, std::strlen(entry), "VOut Point(");
    s += "VOut main(" + input + " vertex, uint corner_id : SV_VertexID) {\n    VOut o = Point(vertex);\n";
    s += sprite ? R"(    float2 half_size = o.tc3.x * o.pos.w / surf.xy;
    float2 corner = float2(corner_id & 1, corner_id >> 1);
    o.pos.x += (corner.x * 2 - 1) * half_size.x;
    o.pos.y -= (corner.y * 2 - 1) * half_size.y;
    o.tc0 = float4(corner, 0, 1);
    o.tc3 = o.tc0;
)"
                : R"(    float2 half_pixel = o.pos.w / surf.xy;
    float2 back = (0.5 - 1e-3) * 2 * half_pixel / surf.w;
    o.pos.x += (corner_id & 1) ? half_pixel.x : -half_pixel.x - back.x;
    o.pos.y += (corner_id & 2) ? -half_pixel.y : half_pixel.y + back.y;
)";
    return s + "    return o;\n}\n";
}

float D3D11Backend::TargetScale() const {
    const Target* t = bound_rt_ ? bound_rt_ : bound_ds_;
    if (!t || !t->gw) return 1;
    return float(t->w) / float(t->gw);
}

// the XDK's screen space offset puts the console's positions half a pixel right and down of the host's, unless a
// program writes them without c-37; render target reads move back that far (TexUv)
float D3D11Backend::RenderTargetShift(const State& s, const DrawShaders& sh) const {
    bool offset = !sh.prog || ReadsViewportOffset(s.vs->program);
    return offset ? -0.5f * TargetScale() : 0.0f;
}

const Pipeline* D3D11Backend::EnsurePipeline(const PsoKey& k, const DrawShaders& sh) {
    uint64_t h = Hash(&k, sizeof(k));
    auto it = psos_.find(h);
    if (it != psos_.end()) return it->second.vs ? &it->second : nullptr;
    g_perf.psos++;
    Pipeline& p = psos_[h];
    p.vs = VertexShader(sh.vh, sh.vs_code);
    p.ps = PixelShader(sh.ph, sh.ps_code);
    D3D11_INPUT_ELEMENT_DESC el[16];
    uint32_t n = FillInputLayout(k, el);
    if (n && FAILED(dev_->CreateInputLayout(el, n, sh.vs_code->GetBufferPointer(), sh.vs_code->GetBufferSize(),
                                            &p.il))) {
        LOGE("d3d11: input layout creation failed");
        p.vs.Reset();
        return nullptr;
    }
    D3D11_BLEND_DESC bd{};
    auto& b = bd.RenderTarget[0];
    b.BlendEnable = k.blend;
    b.SrcBlend = k.blend ? Blend(k.src, false) : D3D11_BLEND_ONE;
    b.DestBlend = k.blend ? Blend(k.dst, false) : D3D11_BLEND_ZERO;
    b.BlendOp = BlendOp(k.op);
    b.SrcBlendAlpha = k.blend ? Blend(k.src, true) : D3D11_BLEND_ONE;
    b.DestBlendAlpha = k.blend ? Blend(k.dst, true) : D3D11_BLEND_ZERO;
    b.BlendOpAlpha = BlendOp(k.op);
    b.RenderTargetWriteMask = UINT8(k.wmask);
    p.bs = BlendState(bd);
    D3D11_DEPTH_STENCIL_DESC dd{};
    FillDepthStencilDesc(k, dd);
    p.dss = DepthState(dd);
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = k.fill == kFillWireframe ? D3D11_FILL_WIREFRAME : D3D11_FILL_SOLID;
    rd.CullMode = k.cull ? D3D11_CULL_BACK : D3D11_CULL_NONE;
    rd.FrontCounterClockwise = k.ccw;
    rd.DepthBias = k.zbias;
    rd.SlopeScaledDepthBias = k.zslope;
    rd.DepthClipEnable = TRUE;
    rd.ScissorEnable = TRUE;
    // a point is drawn as its whole console pixel, or a sprite as its square, by a geometry shader, solid, front
    // facing and never culled
    if (k.edge && k.topo == uint32_t(Topology::Triangles) && GeometryShaders()) {
        uint64_t gh;
        ID3DBlob* gs = Compile(EdgeHlsl(), "main", "gs_5_0", gh);
        p.gs = GeometryShader(gh, gs);
    }
    if (k.topo == uint32_t(Topology::Points)) {
        uint64_t gh;
        ID3DBlob* gs = Compile(k.sprite ? SpriteHlsl() : PointHlsl(), "main", "gs_5_0", gh);
        p.gs = GeometryShader(gh, gs);
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.FrontCounterClockwise = FALSE;
    }
    p.rs = RasterState(rd);
    if (!p.vs || !p.ps || !p.bs || !p.dss || !p.rs) {
        LOGE("d3d11: pipeline creation failed");
        p.vs.Reset();
        return nullptr;
    }
    return &p;
}

TexKind TextureKind(const TextureDesc& d) {
    if (d.cube) return kTexCube;
    if (d.depth > 1) return kTex3D;
    return kTex2D;
}

constexpr float kUpscaledMin = 1.01f;  // host texels per console texel past rounding: the target is upscaled

ID3D11ShaderResourceView* D3D11Backend::BindTargetTexture(const State& s, int stage, const TextureDesc& d, Target& t,
                                                          bool box, DrawTextures& stages) {
    TexInfo& info = stages.info[stage];
    if (&t == draw_ds_) return nullptr;
    bool feedback = &t == draw_rt_;
    stages.rt[stage] = true;
    info.flags |= kTexTarget;
    if (!t.depth && LatchCpuWrite(t)) {
        Surface su;
        su.header = s.textures[size_t(stage)];
        UploadTarget(t, su);
    }
    info.kind = kTex2D;
    // a pass shrinking it averages each tap over a console texel, else upscaled taps skip texels and ghost
    Target* rt = FindTarget(s.rt, false);
    float k = float(t.w) / (t.gw * stages.k[stage]);
    if (!t.depth && box && k > kUpscaledMin && rt && rt != &t && (t.gw > rt->gw || t.gh > rt->gh)) {
        stages.wide[stage] = k;
        info.flags |= kTexWide;
    }
    if (ext_) ext_->Sampled(d, &t, 0, info);
    stages.fmt[stage] = t.depth ? kDepthRead : t.fmt;
    stages.res[stage] = t.res.Get();
    // the console reads the pixels it is about to overwrite: give the draw a copy
    if (feedback) return Feedback(t) ? t.fb_srv.Get() : nullptr;
    if (t.depth) info.shadow = ShadowDepthKind(d.format);
    return t.srv.Get();
}

bool SameTexture(const Tex& tx, const TextureDesc& d) {
    return tx.res && tx.d.format == d.format && tx.d.width == d.width && tx.d.height == d.height &&
           tx.d.depth == d.depth && tx.d.levels == d.levels && tx.d.cube == d.cube && tx.d.pitch == d.pitch;
}

// false when the texture could not be made, its entry dropped
bool D3D11Backend::CreateTexture(Tex& tx, const TextureDesc& d, const FormatInfo& fi, uint64_t key) {
    g_perf.newtex++;
    tx = Tex{};
    tx.d = d;
    tx.fmt = HostFormat(fi.host);
    uint32_t w = d.width;
    uint32_t h = d.height;
    tx.levels = std::max(1u, d.levels);
    if (fi.compressed && ((w & 3) || (h & 3))) {
        w = (w + 3) & ~3u;
        h = (h + 3) & ~3u;
        tx.levels = 1;
    }
    tx.w = w;
    tx.h = h;
    D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = tx.fmt;
    HRESULT hr;
    if (d.depth > 1) {
        D3D11_TEXTURE3D_DESC td{w, h, d.depth, tx.levels, tx.fmt, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        ComPtr<ID3D11Texture3D> t3;
        hr = dev_->CreateTexture3D(&td, nullptr, &t3);
        tx.res = t3;
        sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D;
        sv.Texture3D.MipLevels = tx.levels;
    } else {
        D3D11_TEXTURE2D_DESC td = Texture2DDesc(tx.fmt, w, h, D3D11_BIND_SHADER_RESOURCE);
        td.MipLevels = tx.levels;
        if (d.cube) {
            td.ArraySize = 6;
            td.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
            sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
            sv.TextureCube.MipLevels = tx.levels;
        } else {
            sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            sv.Texture2D.MipLevels = tx.levels;
        }
        ComPtr<ID3D11Texture2D> t2;
        hr = dev_->CreateTexture2D(&td, nullptr, &t2);
        tx.res = t2;
    }
    if (FAILED(hr) || FAILED(dev_->CreateShaderResourceView(tx.res.Get(), &sv, &tx.srv))) {
        LOG_FIRST(8, "d3d11: texture %ux%ux%u format %X could not be made", d.width, d.height, d.depth, d.format);
        textures_.erase(key);
        return false;
    }
    return true;
}

// one level of one face: rows copied into what the level needs, missing rows zero (block compressed textures rounded
// up to whole blocks keep fewer source rows than the level has)
void D3D11Backend::UploadTextureLevel(Tex& tx, uint32_t f, uint32_t l, const std::vector<uint8_t>& px, uint32_t pitch) {
    uint32_t w = std::max(1u, tx.w >> l);
    uint32_t h = std::max(1u, tx.h >> l);
    uint32_t slices = std::max(1u, tx.d.depth > 1 ? tx.d.depth >> l : 1u);
    uint32_t bb = BlockBytes(tx.fmt);
    uint32_t rows = bb ? (h + 3) / 4 : h;
    uint32_t row_size = bb ? ((w + 3) / 4) * bb : w * PixelBytes(tx.fmt);
    size_t src_rows = pitch ? px.size() / pitch / slices : 0;
    std::vector<uint8_t> packed(size_t(row_size) * rows * slices, 0);
    for (uint32_t z = 0; z < slices; z++) {
        for (uint32_t y = 0; y < rows && y < src_rows; y++) {
            std::memcpy(&packed[(size_t(z) * rows + y) * row_size], &px[(size_t(z) * src_rows + y) * pitch],
                        std::min<size_t>(pitch, row_size));
        }
    }
    UINT sub = D3D11CalcSubresource(l, f, tx.levels);
    ctx_->UpdateSubresource(tx.res.Get(), sub, nullptr, packed.data(), row_size, row_size * rows);
}

void D3D11Backend::UploadTexture(Tex& tx, const TextureDesc& d, const FormatInfo& fi, const uint8_t* p,
                                 const uint32_t* colours) {
    uint32_t faces = d.cube ? 6 : 1;
    std::vector<uint8_t> px;
    for (uint32_t f = 0; f < faces; f++) {
        for (uint32_t l = 0; l < tx.levels; l++) {
            uint32_t pitch;
            DecodeLevel(d, l, f, p, colours, px, pitch);
            if (ext_) ext_->Decoded(d, fi, f, l, px, pitch, tx.flags);
            UploadTextureLevel(tx, f, l, px, pitch);
        }
    }
}

// a P8 texture's palette: its colours, their address (part of the texture's key) and their hash, all 0 without one
struct StagePalette {
    uint32_t colours[256] = {};
    uint32_t va = 0;
    uint64_t hash = 0;
};

// a P8 texture is decoded with the stage's palette: 256 colours, fewer by the size code in the top two bits
void ReadStagePalette(const State& s, int stage, const TextureDesc& d, StagePalette& palette) {
    constexpr uint32_t kFmtP8 = 0x0B;       // D3DFMT_P8
    constexpr uint32_t kPaletteCommon = 0;  // D3DPalette: Common, its top two bits the size code
    constexpr uint32_t kPaletteData = 4;    // D3DPalette: Data, physical address of the colours
    constexpr uint32_t kPaletteSizeShift = 30;
    if (d.format != kFmtP8 || !s.palettes[size_t(stage)]) return;
    uint32_t header = s.palettes[size_t(stage)];
    palette.va = mem::VirtualFromPhysical(kernel::R32(header + kPaletteData));
    uint32_t size_code = kernel::R32(header + kPaletteCommon) >> kPaletteSizeShift;
    size_t bytes = (std::size(palette.colours) >> size_code) * sizeof(uint32_t);
    std::memcpy(palette.colours, kernel::HostPtr(palette.va), bytes);
    palette.hash = Hash(palette.colours, sizeof(palette.colours));
}

// a texture in guest memory: made again when its layout changed, uploaded again when its bytes did
ID3D11ShaderResourceView* D3D11Backend::BindGuestTexture(const State& s, int stage, const TextureDesc& d,
                                                         const FormatInfo& fi, DrawTextures& stages) {
    TexInfo& info = stages.info[stage];
    StagePalette palette;
    ReadStagePalette(s, stage, d, palette);
    const uint64_t key = uint64_t(palette.va) << 32 | d.data;
    const uint32_t* colours = palette.va ? palette.colours : nullptr;
    Tex& tx = textures_[key];
    uint32_t total = TotalSize(d);
    bool same = SameTexture(tx, d);
    if (!same && !CreateTexture(tx, d, fi, key)) return nullptr;
    // cheap change check once per frame: lock epochs plus a sample of the bytes
    if (tx.frame != presents_ + 1 || !same || tx.palette != palette.hash) {
        tx.frame = presents_ + 1;
        tx.palette = palette.hash;
        const uint8_t* p = static_cast<const uint8_t*>(kernel::HostPtr(d.data));
        uint64_t sig = tx.sig;
        {
            PerfScope perf_sig{g_perf.sig};
            uint64_t epoch = DirtyEpoch(d.data);
            bool skip = false;
#ifndef _WIN32
            if (total >= Watch::kLeast && total <= kSigWholeMax)
                skip = tx.watch.Skip(Watch::Few(p, total, palette.hash), presents_ + (d.data >> 12)) && same && epoch == tx.epoch;
#endif
            tx.epoch = epoch;
            if (!skip) {
                sig = MemSig(d.data, total) ^ epoch ^ palette.hash;
                tx.watch.Whole(sig == tx.sig);
            }
        }
        if (sig != tx.sig || !same) {
            PerfScope perf_up{g_perf.texup};
            g_perf.texups++;
            g_perf.texup_bytes += total;
            tx.sig = sig;
            UploadTexture(tx, d, fi, p, colours);
            tx.pack_gen = 0;
        }
    }
    if (tx.pack_gen != texturedumper::Generation()) LatchPackKey(tx, d, fi, colours);
    if (tx.pack_key) LatchPackImage(tx);
    const Tex* art = tx.art >= 0 ? ArtTexture(tx.art) : nullptr;
    stages.art[stage] = art != nullptr;
    const Tex& drawn = art ? *art : tx.swap ? *tx.swap : tx;
    stages.fmt[stage] = drawn.fmt;
    stages.levels[stage] = drawn.levels;
    stages.res[stage] = drawn.res.Get();
    stages.guest_w[stage] = d.width;
    if (fi.depth) info.shadow = ShadowDepthKind(d.format);
    if (ext_) ext_->Sampled(d, nullptr, tx.flags, info);
    return drawn.srv.Get();
}

// after new bytes or a texture setting change: the name the pack and the dumps know the bytes by
void D3D11Backend::LatchPackKey(Tex& tx, const TextureDesc& d, const FormatInfo& fi, const uint32_t* colours) {
    const uint8_t* p = static_cast<const uint8_t*>(kernel::HostPtr(d.data));
    tx.pack_gen = texturedumper::Generation();
    tx.swap = nullptr;
    const app::GameInfo& game = app::kGame;
    bool art = game.art && game.art_size(d.width, d.height);
    uint64_t key = texturedumper::Key(d, fi, p, colours, art);
    tx.art = art && key ? game.art(key) : -1;
    texturedumper::Dump(key, d, p, colours);
    if (texturedumper::Replacing()) texturedumper::Seen(key, d, p, colours);
    // dumping alone keys the bytes too: the pack image is not drawn then
    tx.pack_key = texturedumper::Replacing() ? key : 0;
}

// the pack image for tx's bytes once it has loaded; textures with the same bytes share its GPU copy
void D3D11Backend::LatchPackImage(Tex& tx) {
    auto it = pack_textures_.find(tx.pack_key);
    if (it == pack_textures_.end()) {
        texturedumper::Image img;
        texturedumper::Lookup got = texturedumper::Take(tx.pack_key, img);
        if (got == texturedumper::Lookup::Loading) return;
        if (got == texturedumper::Lookup::None) {
            tx.pack_key = 0;
            return;
        }
        it = pack_textures_.emplace(tx.pack_key, Tex{}).first;
        CreatePackTexture(it->second, img);
    }
    if (it->second.res) tx.swap = &it->second;
    tx.pack_key = 0;
}

// the picture the game's own code has for a texture now, null: the texture as it is
const Tex* D3D11Backend::ArtTexture(int which) {
    uint32_t picture = app::kGame.art_now(which);
    if (!picture) return nullptr;
    auto [it, fresh] = pack_textures_.try_emplace(kArtKeys | picture);
    if (fresh) {
        texturedumper::Image img;
        if (app::kGame.art_image(picture, img)) CreatePackTexture(it->second, img);
    }
    return it->second.res ? &it->second : nullptr;
}

void D3D11Backend::CreatePackTexture(Tex& r, const texturedumper::Image& img) {
    r.fmt = img.format;
    r.levels = uint32_t(img.levels.size());
    r.w = img.width;
    r.h = img.height;
    D3D11_TEXTURE2D_DESC td = Texture2DDesc(r.fmt, img.width, img.height, D3D11_BIND_SHADER_RESOURCE);
    td.MipLevels = r.levels;
    ComPtr<ID3D11Texture2D> t;
    if (FAILED(dev_->CreateTexture2D(&td, nullptr, &t))) {
        LOGE("texture pack: a %ux%u image could not be made", img.width, img.height);
        return;
    }
    r.res = t;
    D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = r.fmt;
    sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sv.Texture2D.MipLevels = r.levels;
    dev_->CreateShaderResourceView(r.res.Get(), &sv, &r.srv);
    for (uint32_t l = 0; l < r.levels; l++) UploadTextureLevel(r, 0, l, img.levels[l].px, img.levels[l].pitch);
}

ID3D11ShaderResourceView* D3D11Backend::BindTexture(const State& s, int stage, DrawTextures& stages) {
    TexInfo& info = stages.info[stage];
    info = {};
    stages.rt[stage] = false;
    stages.k[stage] = 1;
    stages.wide[stage] = 0;
    stages.fmt[stage] = kBgra;
    stages.levels[stage] = 1;
    stages.res[stage] = nullptr;
    stages.guest_w[stage] = 0;
    stages.art[stage] = false;
    TextureDesc d;
    if (!s.textures[size_t(stage)] || !Describe(s.textures[size_t(stage)], d)) return nullptr;
    const FormatInfo& fi = Format(d.format);
    info.kind = TextureKind(d);
    info.rect = d.linear;

    // rendered by the GPU: sample the target itself; DXT data loaded over a target's memory is not it
    uint64_t alt = 0;
    bool box = true;
    if (ext_) ext_->Sample(d.data, fi.depth, stage, alt, stages.k[stage], box);
    auto tit = targets_.find(SizedTargetKey(d.data, fi.depth, d.width, d.height) | alt);
    if (tit != targets_.end() && !d.cube && d.depth == 1 && !fi.compressed) {
        return BindTargetTexture(s, stage, d, tit->second, box, stages);
    }
    return BindGuestTexture(s, stage, d, fi, stages);
}

// D3DTEXF: 1 point, 2 linear, 3 anisotropic
constexpr uint32_t kTexfLinear = 2;
constexpr uint32_t kTexfAnisotropic = 3;
// D3DTADDRESS values the samplers test
constexpr uint32_t kTaddressWrap = 1;
constexpr uint32_t kTaddressClamp = 3;

D3D11_SAMPLER_DESC StageSampler(const State& s, int i, const DrawTextures& stages, bool clamp, uint32_t aniso) {
    D3D11_SAMPLER_DESC sd = {};
    const auto& t = s.tss[size_t(i)];
    uint32_t mag = t[kTssMagFilter];
    uint32_t min = t[kTssMinFilter];
    uint32_t mip = t[kTssMipFilter];
    auto lin = [](uint32_t f) { return f >= kTexfLinear; };
    uint32_t fmin = lin(min) ? 1 : 0;
    uint32_t fmag = lin(mag) ? 1 : 0;
    uint32_t fmip = mip == kTexfLinear ? 1 : 0;
    sd.Filter = D3D11_FILTER(fmin << 4 | fmag << 2 | fmip);
    bool anisotropic = min == kTexfAnisotropic || mag == kTexfAnisotropic;
    uint32_t an = anisotropic ? std::max<uint32_t>(t[kTssMaxAnisotropy], 1) : 1;
    // forced only where the title filters across mip levels and the texture has them
    if (aniso && lin(min) && mip && stages.levels[i] > 1 && !stages.info[i].shadow) an = aniso;
    sd.MaxAnisotropy = 1;
    if (an > 1) {
        sd.Filter = D3D11_FILTER_ANISOTROPIC;
        sd.MaxAnisotropy = std::min<uint32_t>(an, 16);
    }
    // clamp: the draw's coordinates all lie in 0..1 (UnitTexcoords), so wrap is read as clamp
    sd.AddressU = Address(clamp && t[kTssAddressU] == kTaddressWrap ? kTaddressClamp : t[kTssAddressU]);
    sd.AddressV = Address(clamp && t[kTssAddressV] == kTaddressWrap ? kTaddressClamp : t[kTssAddressV]);
    sd.AddressW = Address(t[kTssAddressW]);
    sd.MipLODBias = std::clamp(Bits(t[kTssMipLodBias]), -16.0f, 15.99f);
    if (!std::isfinite(sd.MipLODBias)) sd.MipLODBias = 0;
    sd.MinLOD = float(t[kTssMaxMipLevel]);
    sd.MaxLOD = mip ? D3D11_FLOAT32_MAX : sd.MinLOD;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    Color(t[kTssBorderColor], sd.BorderColor);
    if (stages.art[i]) {
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.MaxAnisotropy = 1;
        sd.MipLODBias = sd.MinLOD = 0;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
    }
    if (stages.info[i].shadow) {
        // the console tests texel OP r, D3D11 tests r OP texel; with both reversed (g_reversed_depth) it is the same OP
        sd.Filter = lin(min) || lin(mag) ? D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT
                                         : D3D11_FILTER_COMPARISON_MIN_MAG_MIP_POINT;
        sd.ComparisonFunc = Cmp(s.rs[kRsShadowFunc]);
        sd.MaxAnisotropy = 1;
    }
    return sd;
}

uint32_t SimpleState(const State& s, uint32_t method) { return s.simple[method >> 2]; }

constexpr uint32_t kQuadVertices = 6;  // a quad drawn as two triangles

DrawShaders ClassifyShaders(const State& s, const Assembled& a, uint32_t count) {
    DrawShaders sh;
    // a shader made from a declaration alone (no program) is the fixed function pipeline on those inputs
    sh.prog = (s.vs_handle & 1) && s.vs && !s.vs->program.empty();
    // up to a quad with no depth test: it may be a pass over the whole target, see QuadHlsl; points never are
    bool points = a.topology == Topology::Points;
    sh.quad = count <= kQuadVertices && !s.rs[kRsZEnable] && !points;
    sh.fixed_transform = !sh.prog && !a.pretransformed;
    sh.sprite = points && sh.prog && s.rs[kRsPointSpriteEnable];
    if (!sh.prog) sh.fk = MakeFixedKey(s);
#ifndef _WIN32
    sh.corners = points && !d3dvk::HasGeometryShaders();
#endif
    return sh;
}

// the program's hash is cached in the guest shader object
void EnsureProgramHash(const State& s) {
    if (!s.vs->hash) s.vs->hash = Hash(s.vs->program.data(), s.vs->program.size() * 4) | 1;
}

// vertex shader cache key salts
constexpr uint64_t kDeclarationSalt = 0x10000;    // fixed function seed, above the 16 bit register mask
constexpr uint64_t kPretransformedSalt = 0x5A5A;  // screen space fixed function vertices, apart from untransformed
constexpr uint64_t kQuadSalt = 0xC3C30000;        // the QuadHlsl variant, apart from the plain shader
constexpr uint64_t kSpriteSalt = 0x3C3C0000;      // the SpriteSizeHlsl variant
constexpr uint64_t kCornersSalt = 0x66660000;     // the PointCornersHlsl variant
constexpr uint64_t kEdgeSalt = 0x99990000;        // the EdgeVertexHlsl variant

uint64_t VertexKey(const State& s, const Assembled& a, const DrawShaders& sh) {
    uint64_t seed = sh.prog ? s.vs->hash ^ a.regs : Hash(&s.vs_handle, 4, a.regs | kDeclarationSalt);
    uint64_t vkey = Hash(&a.decode, 8, seed);
    if (!sh.prog && a.pretransformed) vkey ^= kPretransformedSalt;
    if (sh.quad) vkey ^= kQuadSalt;
    if (sh.sprite) vkey ^= kSpriteSalt;
    if (sh.corners) vkey ^= kCornersSalt;
    if (sh.edge) vkey ^= kEdgeSalt;
    if (!sh.prog) vkey = Hash(&sh.fk, sizeof(sh.fk), vkey);
    return vkey;
}

// a point sprite's program hands its point size to SpriteHlsl in tc3, whose coordinates the sprite makes
std::string SpriteSizeHlsl(std::string s) {
    const char* tc3 = "    o.tc3 = oT3;\n";
    size_t at = s.find(tc3);
    if (at == std::string::npos) {
        LOGE("d3d11: a vertex shader no longer fits SpriteSizeHlsl");
        return s;
    }
    s.replace(at, std::strlen(tc3), "    o.tc3 = oPts;\n");
    return s;
}

std::string VertexHlsl(const State& s, const Assembled& a, const DrawShaders& sh) {
    if (sh.prog) {
        std::string src = VertexProgramHlsl(s.vs->program, a.regs, a.decode);
        return sh.sprite ? SpriteSizeHlsl(std::move(src)) : src;
    }
    return FixedVertexHlsl(a.regs, a.pretransformed, a.decode, sh.fk);
}

// sets sh.vh and sh.vs_code (null while it builds in the background, see Shader)
void D3D11Backend::EnsureVertexShader(const State& s, const Assembled& a, DrawShaders& sh, bool wait) {
    auto vit = shader_src_.find(sh.vkey);
    bool known = vit != shader_src_.end();
    if (known) {
        sh.vh = vit->second;
        bool found;
        sh.vs_code = Ready(sh.vh, found);
        if (found || (!wait && !wait_all_ && queued_.count(sh.vh))) return;
    }
    std::string src = ReversedDepthHlsl(VertexHlsl(s, a, sh));
    if (sh.corners) src = PointCornersHlsl(std::move(src), sh.sprite);
    if (sh.edge) {
        std::string e = EdgeVertexHlsl(src, a.regs);
        if (e.empty()) LOGE("d3d11: a vertex shader no longer fits EdgeVertexHlsl");
        else src = std::move(e);
    }
    sh.vs_code = Shader(sh.quad ? QuadHlsl(std::move(src)) : src, "main", "vs_5_0", sh.vh, wait);
    if (known) return;
    shader_src_[sh.vkey] = sh.vh;
    if (sh.prog) {
        const std::vector<uint32_t>& program = s.vs->program;
        ProgramVertexKey k{a.regs, uint8_t(sh.sprite), uint8_t(sh.quad), uint32_t(program.size()), a.decode};
        std::vector<uint8_t> d(sizeof(k) + program.size() * 4);
        std::memcpy(d.data(), &k, sizeof(k));
        std::memcpy(d.data() + sizeof(k), program.data(), program.size() * 4);
        RecordKey(kKeyProgramVertex, d.data(), d.size());
    } else {
        FixedVertexKey k{};
        k.regs = a.regs;
        k.pretransformed = a.pretransformed;
        k.quad = sh.quad;
        k.decode = a.decode;
        k.fk = sh.fk;
        RecordKey(kKeyFixedVertex, &k, sizeof(k));
    }
}

bool D3D11Backend::BindStageTexturesAndTargets(const State& s, DrawTextures& stages) {
    draw_rt_ = bound_rt_;
    draw_ds_ = bound_ds_;
    {
        PerfScope perf_bind{g_perf.bind};
        for (int i = 0; i < 4; i++) stages.srv[i] = BindTexture(s, i, stages);
    }
    // textures may have drawn copies that unbound the targets
    if (bound_rt_ != draw_rt_ || bound_ds_ != draw_ds_) return BindTargets(s);
    return true;
}

constexpr uint64_t kPixelKeySalt = 0x9E3779B97F4A7C15ull;

// sets sh.ph and sh.ps_code (null while it builds in the background, see Shader)
void D3D11Backend::EnsurePixelShader(const PixelKey& pk, DrawShaders& sh, bool wait) {
    // pixel shaders share the map with vertex shaders, the salt keeps their keys apart
    auto pit = shader_src_.find(sh.pkey ^ kPixelKeySalt);
    bool known = pit != shader_src_.end();
    if (known) {
        sh.ph = pit->second;
        bool found;
        sh.ps_code = Ready(sh.ph, found);
        if (found || (!wait && !wait_all_ && queued_.count(sh.ph))) return;
    }
    sh.ps_code = Shader(PixelHlsl(pk), "main", "ps_5_0", sh.ph, wait);
    if (known) return;
    shader_src_[sh.pkey ^ kPixelKeySalt] = sh.ph;
    RecordKey(kKeyPixel, &pk, sizeof(pk));
}

void KeyBlend(const State& s, PsoKey& k) {
    k.blend = SimpleState(s, kMBlendEnable) != 0;
    if (k.blend) {
        k.src = SimpleState(s, kMSrcBlend);
        k.dst = SimpleState(s, kMDestBlend);
        k.op = SimpleState(s, kMBlendOp);
    }
    uint32_t cw = SimpleState(s, kMColorWriteEnable);
    // console ARGB bytes to D3D11 RGBA bits
    k.wmask = ((cw >> 16) & 1) | ((cw >> 8) & 1) << 1 | (cw & 1) << 2 | ((cw >> 24) & 1) << 3;
}

constexpr uint32_t kZUseW = 2;  // D3DZB_USEW

bool OffsetsPolygons(const State& s, Topology topology) {
    return topology == Topology::Triangles && SimpleState(s, kMSolidOffsetEnable);
}

// polygon offset slopes are per console pixel, an upscaled target's pixels are smaller
float HostSlopeScale(const State& s, const Target* ds) {
    return Bits(SimpleState(s, kMSlopeScale)) * (ds ? float(ds->h) / ds->gh : 1.0f);
}

void D3D11Backend::KeyDepthStencil(const State& s, const Assembled& a, PsoKey& k) {
    k.zen = s.rs[kRsZEnable] != 0;
    if (k.zen) {
        k.zwrite = SimpleState(s, kMZWriteEnable) != 0;
        k.zfunc = SimpleState(s, kMZFunc);
    }
    k.sten = s.rs[kRsStencilEnable] != 0;
    if (k.sten) {
        k.sfunc = SimpleState(s, kMStencilFunc);
        k.smask = SimpleState(s, kMStencilMask) & 0xFF;
        k.swmask = SimpleState(s, kMStencilWriteMask) & 0xFF;
        k.sfail = s.rs[kRsStencilFail];
        k.szfail = SimpleState(s, kMStencilZFail);
        k.spass = SimpleState(s, kMStencilPass);
    }
    // polygon offset: the slope here, toward the camera is up on reversed depth; the units are in ReversedDepthHlsl
    if (OffsetsPolygons(s, a.topology)) k.zslope = -HostSlopeScale(s, bound_ds_);
}

void KeyRasterizer(const State& s, const Assembled& a, PsoKey& k) {
    uint32_t cull = s.rs[kRsCullMode];
    k.cull = cull != 0 && a.topology == Topology::Triangles;
    k.ccw = cull == kCullCw;  // culling clockwise leaves counter clockwise as the front
    k.fill = s.rs[kRsFillMode];
}

void D3D11Backend::BuildPipelineKey(const State& s, const Assembled& a, uint64_t vh, uint64_t ph, PsoKey& k) {
    std::memset(&k, 0, sizeof(k));
    k.vs = vh;
    k.ps = ph;
    k.regs = a.regs;
    for (int r = 0; r < 16; r++) {
        if ((a.regs >> r) & 1) {
            const VertexElement& e = a.elements[size_t(r)];
            k.elements[r] = e.format | uint32_t(e.buffer) << 8 | uint32_t(e.offset) << 16;
        }
    }
    k.topo = uint32_t(a.topology);
    k.has_rt = bound_rt_ != nullptr;
    k.has_ds = bound_ds_ != nullptr;
    k.rtfmt = bound_rt_ ? bound_rt_->fmt : 0;
    KeyBlend(s, k);
    if (k.has_ds) KeyDepthStencil(s, a, k);
    KeyRasterizer(s, a, k);
}

// alpha test off: compare always, in Cmp() minus 1 terms like the enabled test
constexpr float kAlphaTestAlways = float(D3D11_COMPARISON_ALWAYS - 1);

// D3DRS_FOGTABLEMODE values
constexpr uint32_t kFogTableNone = 0;
constexpr float kFogTableLinear = 3.0f;

// table mode none under a vertex program: oFog is the blend factor, passed on as linear fog from 1 to 0
void FillFogConstants(const State& s, bool vertex_program, DrawConstants& c) {
    if (!s.rs[kRsFogEnable]) return;
    if (vertex_program && s.rs[kRsFogTableMode] == kFogTableNone) {
        c.fog[0] = 1.0f;
        c.fog[1] = 0.0f;
        c.fog[2] = 0.0f;
        c.fog[3] = kFogTableLinear;
        return;
    }
    c.fog[0] = Bits(s.rs[kRsFogStart]);
    c.fog[1] = Bits(s.rs[kRsFogEnd]);
    c.fog[2] = Bits(s.rs[kRsFogDensity]);
    c.fog[3] = float(s.rs[kRsFogTableMode]);
}

void FillSurfaceConstants(const State& s, GuestExtent size, DrawConstants& c) {
    c.surf[0] = float(size.w);
    c.surf[1] = float(size.h);
    c.surf[2] = 1.0f / s.zscale;
    Color(s.rs[kRsFogColor], c.fog_color);
    c.misc[0] = float(SimpleState(s, kMAlphaRef) & 0xFF);
    c.misc[1] = SimpleState(s, kMAlphaTestEnable) ? float(Cmp(SimpleState(s, kMAlphaFunc)) - 1) : kAlphaTestAlways;
    c.misc[2] = float(Cmp(s.rs[kRsShadowFunc]) - 1);
    c.misc[3] = s.rs[kRsSpecularEnable] ? 1.0f : 0.0f;
}

void FillCombinerConstants(const State& s, DrawConstants& c) {
    for (int i = 0; i < 8; i++) {
        Color(SimpleState(s, kMPsConstant0 + i * 4), c.pc[i * 2]);
        Color(SimpleState(s, kMPsConstant1 + i * 4), c.pc[i * 2 + 1]);
    }
    Color(SimpleState(s, kMPsFinalConstant0), c.pc[16]);
    Color(SimpleState(s, kMPsFinalConstant1), c.pc[17]);
    Color(s.rs[kRsTextureFactor], c.tfactor);
}

constexpr float kGlowBoxTexels = 3.0f;  // console texels across the box each wide tap averages

void D3D11Backend::FillTexelConstants(int i, const TextureDesc& d, const DrawTextures& stages, DrawConstants& c) {
    c.texsize[i][0] = float(d.width);
    c.texsize[i][1] = float(d.height);
    if (!stages.rt[i]) return;
    float k = stages.k[i];
    // a 3 console texel box per tap keeps the console chain's glow width and brightness
    if (stages.wide[i] > 0) {
        float n = std::ceil(kGlowBoxTexels * stages.wide[i] * 0.5f);
        c.spread[i][0] = kGlowBoxTexels / (n * float(d.width) * k);
        c.spread[i][1] = kGlowBoxTexels / (n * float(d.height) * k);
        c.spread[i][2] = n;
    }
}

void D3D11Backend::FillTextureConstants(const State& s, const DrawShaders& sh, const DrawTextures& stages,
                                        DrawConstants& c) {
    for (int i = 0; i < 4; i++) {
        TextureDesc d;
        if (s.textures[size_t(i)] && Describe(s.textures[size_t(i)], d)) FillTexelConstants(i, d, stages, c);
        if (stages.rt[i]) c.rtshift[i] = RenderTargetShift(s, sh);
        const auto& t = s.tss[size_t(i)];
        c.bump[i][0] = Bits(t[kTssBumpEnvMat00]);
        c.bump[i][1] = Bits(t[kTssBumpEnvMat01]);
        c.bump[i][2] = Bits(t[kTssBumpEnvMat10]);
        c.bump[i][3] = Bits(t[kTssBumpEnvMat11]);
        c.bumpl[i][0] = Bits(t[kTssBumpEnvLScale]);
        c.bumpl[i][1] = Bits(t[kTssBumpEnvLOffset]);
    }
}

void MatMul(const float* __restrict x, const float* __restrict y, float* __restrict o) {
    for (int r = 0; r < 4; r++, x += 4, o += 4) {
        for (int col = 0; col < 4; col++) o[col] = x[0] * y[col] + x[1] * y[4 + col] + x[2] * y[8 + col] + x[3] * y[12 + col];
    }
}

// HLSL mul(row vector, matrix) with column major packing wants the transpose
void Transpose(const float* m, float* o) {
    for (int r = 0; r < 4; r++) {
        for (int col = 0; col < 4; col++) o[col * 4 + r] = m[r * 4 + col];
    }
}

void InverseTranspose3x3(const float* wv, float* n) {
    float det = wv[0] * (wv[5] * wv[10] - wv[6] * wv[9]) - wv[1] * (wv[4] * wv[10] - wv[6] * wv[8]) +
                wv[2] * (wv[4] * wv[9] - wv[5] * wv[8]);
    float id = det != 0 ? 1.0f / det : 0.0f;
    for (int r = 0; r < 3; r++) {
        for (int col = 0; col < 3; col++) {
            int r1 = (r + 1) % 3;
            int r2 = (r + 2) % 3;
            int c1 = (col + 1) % 3;
            int c2 = (col + 2) % 3;
            n[r * 4 + col] = (wv[r1 * 4 + c1] * wv[r2 * 4 + c2] - wv[r1 * 4 + c2] * wv[r2 * 4 + c1]) * id;
        }
    }
}

// D3DTRANSFORMSTATETYPE indices into s.transforms
constexpr size_t kTsView = 2;
constexpr size_t kTsProjection = 3;
constexpr size_t kTsTexture0 = 16;
constexpr size_t kTsWorld = 256;

void FillTransformConstants(const State& s, GuestExtent size, DrawConstants& c) {
    uint32_t gw = size.w;
    uint32_t gh = size.h;
    // world, view, projection, then the viewport inside the target
    float wv[16];
    float wvp[16];
    MatMul(s.transforms[kTsWorld].data(), s.transforms[kTsView].data(), wv);
    MatMul(wv, s.transforms[kTsProjection].data(), wvp);
    const auto& v = s.viewport;
    float sx = float(v.w) / gw;
    float sy = float(v.h) / gh;
    float ox = (2.0f * v.x + v.w) / gw - 1;
    float oy = 1 - (2.0f * v.y + v.h) / gh;
    float vpm[16] = {sx, 0, 0, 0, 0, sy, 0, 0, 0, 0, v.max_z - v.min_z, 0, ox, oy, v.min_z, 1};
    float full[16];
    MatMul(wvp, vpm, full);
    Transpose(full, c.wvp);
    Transpose(wv, c.wv);
    // normals take the inverse transpose of the upper 3x3
    float n[16] = {};
    InverseTranspose3x3(wv, n);
    Transpose(n, c.wvn);
    for (int t = 0; t < 4; t++) Transpose(s.transforms[kTsTexture0 + size_t(t)].data(), c.tm[t]);
    // vertex blending: worlds 1 to 3 into view space, then the projection and viewport on the blended position
    if (s.rs[kRsVertexBlend]) {
        for (int k = 0; k < 3; k++) {
            float m[16];
            MatMul(s.transforms[kTsWorld + 1 + size_t(k)].data(), s.transforms[kTsView].data(), m);
            Transpose(m, c.wvb[k]);
            float mn[16] = {};
            InverseTranspose3x3(m, mn);
            Transpose(mn, c.wvnb[k]);
        }
        float pv[16];
        MatMul(s.transforms[kTsProjection].data(), vpm, pv);
        Transpose(pv, c.projvp);
    }
}

// D3DLIGHT8 as floats: Type, Diffuse[4], Specular[4], Ambient[4], Position[3], Direction[3], Range, Falloff,
// Attenuation0 to 2, Theta, Phi
constexpr int kLightFloats = 26;
constexpr int kLightDiffuse = 1;
constexpr int kLightSpecular = 5;
constexpr int kLightAmbient = 9;
constexpr int kLightPosition = 13;
constexpr int kLightDirection = 16;
constexpr int kLightRange = 19;
constexpr int kLightFalloff = 20;
constexpr int kLightAttenuation0 = 21;
constexpr int kLightAttenuation1 = 22;
constexpr int kLightAttenuation2 = 23;
constexpr int kLightTheta = 24;
constexpr int kLightPhi = 25;

void LightToView(const std::array<uint32_t, kLightFloats>& l, const float* vm, float (&o)[7][4]) {
    float f[kLightFloats];
    std::memcpy(f, l.data(), sizeof(f));
    for (int j = 0; j < 4; j++) {
        o[0][j] = f[kLightDiffuse + j];
        o[1][j] = f[kLightSpecular + j];
        o[2][j] = f[kLightAmbient + j];
    }
    const float* pos = f + kLightPosition;
    const float* dir = f + kLightDirection;
    for (int j = 0; j < 3; j++) {
        o[3][j] = pos[0] * vm[j] + pos[1] * vm[4 + j] + pos[2] * vm[8 + j] + vm[12 + j];
        o[4][j] = dir[0] * vm[j] + dir[1] * vm[4 + j] + dir[2] * vm[8 + j];
    }
    o[3][3] = f[kLightRange];
    o[4][3] = f[kLightFalloff];
    o[5][0] = f[kLightAttenuation0];
    o[5][1] = f[kLightAttenuation1];
    o[5][2] = f[kLightAttenuation2];
    o[6][0] = std::cos(f[kLightTheta] * 0.5f);
    o[6][1] = std::cos(f[kLightPhi] * 0.5f);
}

void FillLightConstants(const State& s, const FixedKey& fk, DrawConstants& c) {
    std::memcpy(c.mat, s.material.data(), sizeof(float) * 16);
    c.mat[4][0] = s.material[16];
    Color(s.rs[kRsAmbient], c.amb);
    // lights to view space
    const float* vm = s.transforms[kTsView].data();
    for (int i = 0; i < 8; i++) {
        if (!((fk.types >> (i * 2)) & 3)) continue;
        LightToView(s.lights[size_t(i)], vm, c.lt[i]);
    }
}

// a w buffer's clip range in the units of a draw's clip w
struct WRange {
    float near_w;
    float far_w;
};

// the projection's near and far clip w as D3DDevice_SetTransform finds them
WRange ProjectionWRange(const float* m) {
    float m33 = m[10];
    float m34 = m[11];
    float m43 = m[14];
    float m44 = m[15];
    if (m33 == m34 || m33 == 0) return {0, 1};
    return {m44 - m43 / m33 * m34, (m44 - m43) / (m33 - m34) * m34 + m44};
}

// NV097_SET_CLIP_MIN and MAX in buffer units, sent by D3DDevice_SetDepthClipPlanes
constexpr uint32_t kMClipMin = 0x394;
constexpr uint32_t kMClipMax = 0x398;
constexpr float kFallbackNear = 1.0f / 65536;  // of the far w, when no range is known

// Fixed function clip w is the host's view depth over the projection's range; a program's is in buffer units up to
// zscale, its near end the clip minimum the title sent
WRange DrawWRange(const State& s, bool program) {
    WRange r{0, s.zscale};
    if (!program) {
        r = ProjectionWRange(s.transforms[kTsProjection].data());
    } else if (SimpleState(s, kMClipMax)) {
        r.near_w = Bits(SimpleState(s, kMClipMin));
    }
    if (r.near_w <= 0 || r.near_w >= r.far_w) r.near_w = r.far_w * kFallbackNear;
    return r;
}

// ReversedDepthHlsl's zparams: x the w buffer's scale (0 for a z buffer), y its far w, z the polygon offset in units of
// the clip w for a w buffer, of depth for a z buffer
void D3D11Backend::FillDepthConstants(const State& s, const DrawShaders& sh, const PsoKey& k, DrawConstants& c) const {
    bool offset = OffsetsPolygons(s, Topology(k.topo));
    float units = offset ? Bits(SimpleState(s, kMDepthOffset)) : 0;
    if (s.rs[kRsZEnable] != kZUseW) {
        c.zparams[2] = units / s.zscale;
        return;
    }
    WRange r = DrawWRange(s, sh.prog);
    c.zparams[0] = r.near_w / (r.far_w - r.near_w);
    c.zparams[1] = r.far_w;
    c.zparams[2] = sh.prog ? units : units * r.far_w / s.zscale;
}

void D3D11Backend::UploadConstants(const State& s, const DrawShaders& sh, const PsoKey& k, const DrawTextures& stages,
                                   GuestExtent size, DrawConstants& c) {
    FillSurfaceConstants(s, size, c);
    // points: host pixels per console pixel, also keeps them off the far edge pull out of screen passes
    if (k.topo == uint32_t(Topology::Points)) c.surf[3] = TargetScale();
    FillFogConstants(s, sh.prog, c);
    FillCombinerConstants(s, c);
    // the extension edits the uploaded copy, so its draws always get their own
    bool same = !ext_ && vsc_valid_ && !std::memcmp(last_vsc_.data(), s.vsc.data(), sizeof(s.vsc));
    if (!same) {
        if (ext_) {
            decltype(State::vsc) copy = s.vsc;
            ext_->Constants(reinterpret_cast<float(*)[4]>(copy.data()), c.ext, bound_rt_, k.blend ? k.src : 1);
            WriteBuffer(cb_vsc_.Get(), copy.data(), sizeof(copy));
            vsc_valid_ = false;
        } else {
            WriteBuffer(cb_vsc_.Get(), s.vsc.data(), sizeof(s.vsc));
            last_vsc_ = s.vsc;
            vsc_valid_ = true;
        }
    }
    FillDepthConstants(s, sh, k, c);
    FillTextureConstants(s, sh, stages, c);
    if (sh.fixed_transform) {
        FillTransformConstants(s, size, c);
        FillLightConstants(s, sh.fk, c);
    }
    if (!dc_valid_ || std::memcmp(&last_dc_, &c, sizeof(c))) {
        WriteBuffer(cb_dc_.Get(), &c, sizeof(c));
        last_dc_ = c;
        dc_valid_ = true;
    }
    if (!binds_.cbs) {
        ID3D11Buffer* cbs[2] = {cb_vsc_.Get(), cb_dc_.Get()};
        ctx_->VSSetConstantBuffers(0, 2, cbs);
        ctx_->GSSetConstantBuffers(0, 2, cbs);
        ctx_->PSSetConstantBuffers(0, 2, cbs);
        binds_.cbs = true;
    }
}

void D3D11Backend::CaptureTextures(const State& s, const DrawTextures& stages) {
    for (int i = 0; i < 4; i++) {
        TextureDesc d;
        if (!s.textures[size_t(i)] || !Describe(s.textures[size_t(i)], d)) continue;
        bool tg = targets_.count(SizedTargetKey(d.data, Format(d.format).depth, d.width, d.height));
        fprintf(cap_, " | t%d %08X fmt %X %ux%u%s%s", i, d.data, d.format, d.width, d.height, tg ? " target" : "",
                stages.srv[i] ? "" : " unbound");
        if (stages.res[i] && !tg && stages.info[i].kind == kTex2D && cap_seen_.insert(d.data).second) {
            ComPtr<ID3D11Texture2D> t2;
            if (SUCCEEDED(stages.res[i]->QueryInterface(IID_PPV_ARGS(&t2)))) {
                cap_tex_.push_back({t2, stages.fmt[i], d.data, d.width, d.height});
            }
        }
    }
}

// s.vsc holds the 192 vertex shader constants in hardware order: D3D register + 96
constexpr int kVsConstants = 192;
constexpr int kVsConstantBias = 96;

void D3D11Backend::CaptureInputs(const State& s, const Assembled& a, const DrawConstants& c) {
    fprintf(cap_, "\n     verts");
    uint32_t n = a.vertices.empty() ? 0 : a.buffers[0].stride / 4;  // dwords of a repacked vertex, shown as floats
    for (size_t v = 0; v < std::min<size_t>(4, n ? a.vertices.size() / n : 0); v++) {
        fprintf(cap_, " [");
        for (uint32_t k = 0; k < n; k++) fprintf(cap_, " %g", a.vertices[v * n + k]);
        fprintf(cap_, " ]");
    }
    for (int r = 0; r < kVsConstants; r++) {
        const auto& v = s.vsc[r];
        if (v[0] || v[1] || v[2] || v[3]) {
            fprintf(cap_, "\n     c%d %g %g %g %g", r - kVsConstantBias, v[0], v[1], v[2], v[3]);
        }
    }
    fprintf(cap_, "\n     pc");
    for (size_t r = 0; r < std::size(c.pc); r++) {
        fprintf(cap_, " (%.3f %.3f %.3f %.3f)", c.pc[r][0], c.pc[r][1], c.pc[r][2], c.pc[r][3]);
    }
}

// the draw's line: its state, then its textures
void D3D11Backend::CaptureDraw(const State& s, uint32_t prim, uint32_t count, const PsoKey& k, const DrawConstants& c,
                               const DrawTextures& stages) {
    fprintf(cap_,
            "%04u draw rt %08X ds %08X prim %u count %u vs %08X ps %08X blend %u %X %X zen %u %X zwrite %u "
            "zbias %d %.2f cull %u cw %X c0 %.3f %.3f %.3f %.3f",
            cap_i_++, s.rt.data, bound_ds_ ? s.zs.data : 0, prim, count, s.vs_handle, s.ps ? s.ps->handle : 0, k.blend,
            k.src, k.dst, k.zen, k.zfunc, k.zwrite, k.zbias, k.zslope, k.cull, k.wmask, c.pc[0][0], c.pc[0][1],
            c.pc[0][2], c.pc[0][3]);
    fprintf(cap_, " vblend %u", s.rs[kRsVertexBlend]);
    {
        const auto& m = s.transforms[kTsProjection];  // the projection: x and y scale, and whether it is a perspective one
        fprintf(cap_, " proj %.4f %.4f %.4f %.2f", m[0], m[5], m[11], m[15]);
    }
    for (size_t w = 0; w < 4; w++) {
        const auto& m = s.transforms[256 + w];
        fprintf(cap_, " w%zu (%.2f %.2f %.2f)", w, m[12], m[13], m[14]);
    }
    if (!s.ps) {
        // the fixed function colour setup: lighting, material sources, ambient, texture factor, stages 0 and 1
        const auto& m = s.material;
        fprintf(cap_, " ff light %u cv %u src %u %u %u amb %08X tf %08X mat d(%.2f %.2f %.2f %.2f) a(%.2f %.2f %.2f) "
                      "e(%.2f %.2f %.2f)",
                s.rs[kRsLighting], s.rs[kRsColorVertex], s.rs[kRsDiffuseMaterialSource],
                s.rs[kRsAmbientMaterialSource], s.rs[kRsEmissiveMaterialSource], s.rs[kRsAmbient],
                s.rs[kRsTextureFactor], m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[12], m[13], m[14]);
        for (int t = 0; t < 2; t++)
            fprintf(cap_, " s%d c %u %X %X a %u %X %X", t, s.tss[t][kTssColorOp], s.tss[t][kTssColorArg1],
                    s.tss[t][kTssColorArg2], s.tss[t][kTssAlphaOp], s.tss[t][kTssAlphaArg1], s.tss[t][kTssAlphaArg2]);
    }
    CaptureTextures(s, stages);
}

// each shader once, as translated
void D3D11Backend::CaptureShader(const char* kind, uint64_t key, const std::string& src) {
    if (!cap_sh_.insert(key).second) return;
    char name[48];
    snprintf(name, sizeof(name), "%s_%016llX.hlsl", kind, (unsigned long long)key);
    if (FILE* f = _wfopen((cap_dir_ / name).c_str(), L"w")) {
        fwrite(src.data(), 1, src.size(), f);
        fclose(f);
    }
    fprintf(cap_, "     %s\n", name);
}

void D3D11Backend::CaptureShaders(const State& s, const Assembled& a, const DrawShaders& sh, const PixelKey& pk) {
    std::string src = ReversedDepthHlsl(VertexHlsl(s, a, sh));
    CaptureShader("vs", sh.vkey, sh.quad ? QuadHlsl(std::move(src)) : src);
    CaptureShader("ps", sh.pkey, PixelHlsl(pk));
}

// A small draw whose every float2 input lies in 0..1: sprites, HUD pieces, text, full screen passes. The console's
// pixel centres sample such a quad from its first texel to half a texel short of its far edge; upscaled, the far
// edge's last half texel is drawn too, and wrapped it blends in the opposite edge (thin dark lines on HUD sprites).
// Clamped, it takes the edge texel instead, which a wrapped texture used once over 0..1 has there anyway.
bool UnitTexcoords(const Assembled& a) {
    constexpr float kLo = -1e-4f;
    constexpr float kHi = 1.0001f;
    constexpr uint32_t kSmallDrawVertices = 4096;  // most vertices a small draw has
    if (a.repacked || !a.vertex_count || a.vertex_count > kSmallDrawVertices) return false;
    bool any = false;
    for (int r = 0; r < 16; r++) {
        const VertexElement& e = a.elements[size_t(r)];
        if (!(a.regs >> r & 1) || e.format != DXGI_FORMAT_R32G32_FLOAT) continue;
        const VertexBuffer& vb = a.buffers[e.buffer];
        if (!vb.src || !vb.stride || uint64_t(a.vertex_count) * vb.stride > vb.bytes) return false;
        for (uint32_t v = 0; v < a.vertex_count; v++) {
            float uv[2];
            std::memcpy(uv, vb.src + size_t(v) * vb.stride + e.offset, sizeof(uv));
            if (!(uv[0] >= kLo && uv[0] <= kHi && uv[1] >= kLo && uv[1] <= kHi)) return false;
        }
        any = true;
    }
    return any;
}

// UnitTexcoords only changes stages that wrap
bool AnyStageWraps(const State& s) {
    for (const auto& t : s.tss) {
        if (t[kTssAddressU] == kTaddressWrap || t[kTssAddressV] == kTaddressWrap) return true;
    }
    return false;
}

void D3D11Backend::SetTextureViewsAndSamplers(const State& s, const Assembled& a, DrawTextures& stages) {
    bool clamp = AnyStageWraps(s) && UnitTexcoords(a);
    uint32_t aniso = app::Get().aniso;
    ID3D11SamplerState* smp[4];
    for (int i = 0; i < 4; i++) {
        D3D11_SAMPLER_DESC sd = StageSampler(s, i, stages, clamp, aniso);
        if (edge_draw_) sd.AddressU = D3D11_TEXTURE_ADDRESS_MIRROR;  // the art carried past its edge (EdgeHlsl)
        smp[i] = Sampler(sd);
    }
    if (!binds_.views || std::memcmp(binds_.srv, stages.srv, sizeof(binds_.srv))) {
        ctx_->PSSetShaderResources(0, 4, stages.srv);
        std::memcpy(binds_.srv, stages.srv, sizeof(binds_.srv));
    }
    if (!binds_.views || std::memcmp(binds_.smp, smp, sizeof(smp))) {
        ctx_->PSSetSamplers(0, 4, smp);
        std::memcpy(binds_.smp, smp, sizeof(smp));
    }
    binds_.views = true;
}

// viewport covers the target, the guest viewport is in the shader; scissor clips to it
void D3D11Backend::SetViewportScissor(const State& s, uint32_t gw) {
    const Target* bt = bound_rt_ ? bound_rt_ : bound_ds_;
    float W = float(bt->w);
    float H = float(bt->h);
    D3D11_VIEWPORT vp{0, 0, W, H, 0, 1};
    float sx = W / gw;  // a screen sized target is wider on the host in widescreen
    float sy = bt->gh ? H / bt->gh : sx;
    LONG x0 = LONG(s.viewport.x * sx);
    LONG y0 = LONG(s.viewport.y * sy);
    LONG x1 = LONG((s.viewport.x + s.viewport.w) * sx);
    LONG y1 = LONG((s.viewport.y + s.viewport.h) * sy);
    if (s.scissor_count) {
        x0 = std::max(x0, LONG(s.scissors[0] * sx));
        y0 = std::max(y0, LONG(s.scissors[1] * sy));
        x1 = std::min(x1, LONG(s.scissors[2] * sx));
        y1 = std::min(y1, LONG(s.scissors[3] * sy));
    }
    D3D11_RECT rect{std::clamp<LONG>(x0, 0, LONG(W)), std::clamp<LONG>(y0, 0, LONG(H)),
                    std::clamp<LONG>(x1, 0, LONG(W)), std::clamp<LONG>(y1, 0, LONG(H))};
    bool same = binds_.rasterizer && !std::memcmp(&vp, &binds_.viewport, sizeof(vp)) &&
                !std::memcmp(&rect, &binds_.scissor, sizeof(rect));
    if (same) return;
    ctx_->RSSetViewports(1, &vp);
    ctx_->RSSetScissorRects(1, &rect);
    binds_.rasterizer = true;
    binds_.viewport = vp;
    binds_.scissor = rect;
}

// shaders, input layout and the fixed function state objects, with the blend factor and stencil reference they take
void D3D11Backend::ApplyPipeline(const State& s, const Pipeline* p) {
    float bf[4];
    Color(SimpleState(s, kMBlendColor), bf);
    uint32_t ref = SimpleState(s, kMStencilRef) & 0xFF;
    bool output_same = binds_.output && !std::memcmp(bf, binds_.blend, sizeof(bf)) && ref == binds_.stencil;
    if (p == binds_.pso && output_same) return;
    if (p != binds_.pso) {
        ctx_->IASetInputLayout(p->il.Get());
        ctx_->VSSetShader(p->vs.Get(), nullptr, 0);
        ctx_->GSSetShader(p->gs.Get(), nullptr, 0);
        ctx_->PSSetShader(p->ps.Get(), nullptr, 0);
        ctx_->RSSetState(p->rs.Get());
    }
    ctx_->OMSetBlendState(p->bs.Get(), bf, 0xFFFFFFFF);
    ctx_->OMSetDepthStencilState(p->dss.Get(), ref);
    binds_.pso = p;
    binds_.output = true;
    std::memcpy(binds_.blend, bf, sizeof(bf));
    binds_.stencil = ref;
}

D3D_PRIMITIVE_TOPOLOGY PrimitiveTopology(const Assembled& a) {
    if (a.topology == Topology::Points) return D3D_PRIMITIVE_TOPOLOGY_POINTLIST;
    if (a.topology == Topology::Lines) return a.strip ? D3D_PRIMITIVE_TOPOLOGY_LINESTRIP : D3D_PRIMITIVE_TOPOLOGY_LINELIST;
    return a.strip ? D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP : D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
}

// each triangle's corners in turn, every one with the two after it in the slots kEdgeBuffers up (EdgeVertexHlsl)
void D3D11Backend::DrawEdgeGeometry(const Assembled& a) {
    std::vector<uint32_t> order;
    uint32_t n = a.index_count ? a.index_count : a.draw_count;
    auto vertex = [&](uint32_t i) {
        if (!a.index_count) return i;
        uint32_t v = 0;
        std::memcpy(&v, static_cast<const uint8_t*>(a.index_src) + size_t(i) * (a.index16 ? 2 : 4), a.index16 ? 2 : 4);
        return v + uint32_t(a.base_vertex);
    };
    for (uint32_t i = 0; i + 2 < n; i += a.strip ? 1 : 3) {
        bool odd = a.strip && (i & 1);
        order.push_back(vertex(odd ? i + 1 : i));
        order.push_back(vertex(odd ? i : i + 1));
        order.push_back(vertex(i + 2));
    }
    if (order.empty()) return;
    ID3D11Buffer* bufs[16] = {};
    UINT strides[16] = {};
    UINT offsets[16] = {};
    std::vector<uint8_t> out;
    for (uint32_t i = 0; i < a.buffer_count; i++) {
        const VertexBuffer& b = a.buffers[i];
        if (!b.src || !b.bytes || !b.stride) continue;
        for (uint32_t c = 0; c < 3; c++) {
            out.assign(order.size() * b.stride, 0);
            for (size_t v = 0; v < order.size(); v++) {
                size_t at = size_t(order[v - v % 3 + (v + c) % 3]) * b.stride;
                if (at >= b.bytes) continue;
                std::memcpy(out.data() + v * b.stride, b.src + at, std::min<size_t>(b.stride, b.bytes - at));
            }
            uint32_t slot = i + kEdgeBuffers * c, off;
            bufs[slot] = RingWrite(vring_, out.data(), uint32_t(out.size()), 16, off);
            strides[slot] = b.stride;
            offsets[slot] = off;
        }
    }
    ctx_->IASetVertexBuffers(0, kEdgeBuffers * 3, bufs, strides, offsets);
    if (binds_.topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST)
        ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    binds_.topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    ctx_->Draw(UINT(order.size()), 0);
}

// bytes in the dynamic vertex ring to write to, null when the draw is larger than the ring
uint8_t* D3D11Backend::RingSpace(Ring& r, uint32_t bytes, uint32_t& offset, bool& wrapped) {
    wrapped = false;
    uint32_t o = (r.used + 15) & ~15u;
    if (bytes > r.size) return nullptr;
    if (o + bytes > r.size) {
        o = 0;
        wrapped = true;
    }
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx_->Map(r.buf.Get(), 0, wrapped ? D3D11_MAP_WRITE_DISCARD : D3D11_MAP_WRITE_NO_OVERWRITE, 0, &m)))
        return nullptr;
    ctx_->Unmap(r.buf.Get(), 0);  // stays mapped: only used where the GPU's memory is the CPU's
    g_perf.upload += bytes;
    r.used = o + bytes;
    offset = o;
    return static_cast<uint8_t*>(m.pData) + o;
}

// buffer i's vertices where the GPU reads them. Away from Windows, where the GPU mostly shares the CPU's memory and
// battery counts, vertices the title draws again unchanged stay where they are: a hash of their bytes, a fraction of
// the work of repacking and copying them, tells.
ID3D11Buffer* D3D11Backend::Vertices(const Assembled& a, uint32_t i, uint32_t& offset) {
    const VertexBuffer& b = a.buffers[i];
#ifndef _WIN32
    auto write = [&](Ring& r, bool& wrapped) -> bool {
        uint8_t* to = RingSpace(r, b.bytes, offset, wrapped);
        if (!to) return false;
        if (b.src) {
            std::memcpy(to, b.src, b.bytes);
            return true;
        }
        // a piece at a time through the cache: the GPU's memory is slow to write in small steps
        alignas(16) uint8_t piece[4096];
        uint32_t step = std::max<uint32_t>(sizeof(piece) / b.stride, 1);
        if (b.stride > sizeof(piece)) return false;
        for (uint32_t v = 0; v < a.vertex_count; v += step) {
            uint32_t n = std::min(step, a.vertex_count - v);
            PackVertices(a, v, n, piece);
            std::memcpy(to + size_t(v) * b.stride, piece, size_t(n) * b.stride);
        }
        return true;
    };
    bool wrapped;
    constexpr uint32_t kSmall = 256;  // bytes: copied sooner than looked up
    bool guest = !b.src || (!a.repacked && a.gathered[i].data() != b.src);
    if (guest && b.bytes >= kSmall) {
        uint64_t key = uint64_t(b.bytes) << 32 | b.stride;
        if (!b.src) {
            for (uint32_t k = 0; k < a.packing_count; k++) {
                const PackedInput& in = a.packing[k];
                const uint64_t part[3] = {uint64_t(uintptr_t(in.src)), uint64_t(in.stride) << 32 | in.type, in.offset};
                key = Hash(part, sizeof(part), key);
            }
        } else {
            uint64_t part = uint64_t(uintptr_t(b.src));
            key = Hash(&part, sizeof(part), key);
        }
        if (kept_.size() > 32768) kept_.clear();  // places the title no longer draws from
        KeptVertices& kept = kept_[key];
        // vertices that change every time (skinned on the CPU) are looked at only now and then
        if (kept.changes < kChanging || ++kept.skipped >= kLookAgain) {
            kept.skipped = 0;
            uint32_t bytes = b.src ? b.bytes : 0;
            for (uint32_t k = 0; !b.src && k < a.packed_from_count; k++) bytes += a.packed_from[k].bytes;
            if (bytes >= Watch::kLeast) {
                uint64_t few = key;
                if (b.src) few = Watch::Few(b.src, b.bytes, few);
                for (uint32_t k = 0; !b.src && k < a.packed_from_count; k++)
                    few = Watch::Few(a.packed_from[k].src, a.packed_from[k].bytes, few);
                if (kept.watch.Skip(few, presents_ + (key >> 20)) && kept.ring == kept_ring_) {
                    offset = kept.offset;
                    return kept_vertices_.buf.Get();
                }
            }
            uint64_t sig = key;
            if (b.src) sig = SigHash(b.src, b.bytes, sig);
            for (uint32_t k = 0; !b.src && k < a.packed_from_count; k++)
                sig = SigHash(a.packed_from[k].src, a.packed_from[k].bytes, sig);
            bool same = kept.sig == sig;
            kept.watch.Whole(same);
            if (same && kept.ring == kept_ring_) {
                offset = kept.offset;
                return kept_vertices_.buf.Get();
            }
            kept.sig = sig;
            kept.ring = 0;
            kept.changes = same ? 0 : std::min(kept.changes + 1, kChanging);
            if (same && write(kept_vertices_, wrapped)) {  // the second time: kept from here on
                if (wrapped) kept_ring_++;  // everything kept before is gone
                kept.ring = kept_ring_;
                kept.offset = offset;
                return kept_vertices_.buf.Get();
            }
        }
    }
    if (write(vring_, wrapped)) return vring_.buf.Get();
#endif
    if (!b.src) MakeVertices(const_cast<Assembled&>(a));
    return RingWrite(vring_, b.src, b.bytes, 16, offset);
}

void D3D11Backend::DrawGeometry(const Assembled& a) {
    ID3D11Buffer* bufs[16] = {};
    UINT strides[16] = {};
    UINT offsets[16] = {};
    for (uint32_t i = 0; i < a.buffer_count; i++) {
        const VertexBuffer& b = a.buffers[i];
        if (!b.bytes || (!b.src && !a.repacked)) continue;
        uint32_t off;
        bufs[i] = Vertices(a, i, off);
        strides[i] = b.stride;
        offsets[i] = off;
    }
    ctx_->IASetVertexBuffers(0, a.buffer_count, bufs, strides, offsets);
    D3D_PRIMITIVE_TOPOLOGY topology = PrimitiveTopology(a);
    if (topology != binds_.topology) ctx_->IASetPrimitiveTopology(topology);
    binds_.topology = topology;
#ifndef _WIN32
    if (a.index_count && a.topology == Topology::Points && !d3dvk::HasGeometryShaders()) {
        // the corners are what such a point's vertex numbers count (PointCornersHlsl)
        for (uint32_t i = 0; i < a.index_count; i++) {
            const uint8_t* at = static_cast<const uint8_t*>(static_cast<const void*>(a.index_src));
            uint32_t v = 0;
            std::memcpy(&v, at + size_t(i) * (a.index16 ? 2 : 4), a.index16 ? 2 : 4);
            ctx_->Draw(1, v + uint32_t(a.base_vertex));
        }
        return;
    }
#endif
    if (a.index_count) {
        uint32_t ibytes = a.index_count * (a.index16 ? 2 : 4);
        uint32_t off;
        ID3D11Buffer* ib = RingWrite(iring_, a.index_src, ibytes, 4, off);
        if (!ib) return;
        ctx_->IASetIndexBuffer(ib, a.index16 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT, off);
        ctx_->DrawIndexed(a.index_count, 0, a.base_vertex);
    } else {
        ctx_->Draw(a.draw_count, 0);
    }
}

// calls the extension's EndDraw on every return from Draw once made
struct DrawEnd {
    Extension* e;
    ~DrawEnd() {
        if (e) e->EndDraw();
    }
};

// Assemble, timed and counted
bool D3D11Backend::AssembleDraw(const State& s, uint32_t prim, uint32_t start, uint32_t count, const uint8_t* indices,
                                Assembled& a) {
    bool assembled;
    {
        PerfScope perf_assemble{g_perf.assemble};
        assembled = Assemble(s, prim, start, count, indices, a);
    }
    g_perf.verts += a.vertex_count;
    g_perf.raw += !a.repacked;
    return assembled;
}

// a draw while the title counts visible pixels gets an occlusion query of its own, null otherwise
ID3D11Query* D3D11Backend::BeginCountedDraw(const State& s) {
    if (!s.simple[kMCountEnable >> 2]) return nullptr;
    ComPtr<ID3D11Query> q;
    if (!free_queries_.empty()) {
        q = std::move(free_queries_.back());
        free_queries_.pop_back();
    } else {
        D3D11_QUERY_DESC qd{D3D11_QUERY_OCCLUSION, 0};
        if (FAILED(dev_->CreateQuery(&qd, &q))) {
            LOG_FIRST(1, "d3d11: no occlusion queries, visibility tests stay pending");
            return nullptr;
        }
    }
    ctx_->Begin(q.Get());
    counted_.push_back({q, 0});
    return q.Get();
}

void D3D11Backend::EndCountedDraw(ID3D11Query* q) {
    if (!q) return;
    ctx_->End(q);
    counted_.back().samples_per_pixel = SamplesPerPixel();
}

// the console counts its own pixels: the bound target's scale comes out
float D3D11Backend::SamplesPerPixel() const {
    const Target* t = bound_rt_ ? bound_rt_ : bound_ds_;
    if (!t || !t->gw || !t->gh) return 1;
    return float(t->w) * float(t->h) / (float(t->gw) * float(t->gh));
}

// reports whose draws the GPU has finished, written as the console's GPU writes them: time, count, then 0 for done
void D3D11Backend::DeliverReports() {
    constexpr uint32_t kTime = 0;
    constexpr uint32_t kTimeHigh = 4;
    constexpr uint32_t kCount = 8;
    constexpr uint32_t kStatus = 12;
    while (!reports_.empty()) {
        Report& r = reports_.front();
        double pixels = 0;
        bool ready = true;
        for (const Query& q : r.queries) {
            UINT64 n = 0;
            if (ctx_->GetData(q.q.Get(), &n, sizeof(n), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) {
                ready = false;
                break;
            }
            pixels += double(n) / q.samples_per_pixel;
        }
        if (!ready) break;
        kernel::W32(r.va + kTime, uint32_t(presents_));
        kernel::W32(r.va + kTimeHigh, 0);
        kernel::W32(r.va + kCount, uint32_t(std::lround(pixels)));
        std::atomic_thread_fence(std::memory_order_release);
        kernel::W32(r.va + kStatus, 0);
        for (Query& q : r.queries) free_queries_.push_back(std::move(q.q));
        reports_.pop_front();
    }
}

constexpr uint32_t kPointList = 1;   // D3DPT_POINTLIST
constexpr uint32_t kTopDisable = 1;  // the XDK's D3DTOP_DISABLE
constexpr int kSpriteStage = 3;

// a program's point sprites under the fixed function stages: the XDK builds their combiners from stage 3 alone,
// the stage with the sprite's coordinates; a pixel shader reads t3 itself. SpriteStageZero disables stage 3.
bool SpriteOnStage3(const State& s, uint32_t prim) {
    bool prog = (s.vs_handle & 1) && s.vs && !s.vs->program.empty();
    bool stage3 = s.tss[kSpriteStage][kTssColorOp] != kTopDisable;
    return prim == kPointList && prog && !s.ps && s.rs[kRsPointSpriteEnable] && stage3;
}

// stage 3 drawn as stage 0, the only stage
State SpriteStageZero(const State& s) {
    State moved = s;
    moved.tss[0] = s.tss[kSpriteStage];
    moved.textures[0] = s.textures[kSpriteStage];
    moved.palettes[0] = s.palettes[kSpriteStage];
    for (int i = 1; i < 4; i++) {
        moved.tss[i][kTssColorOp] = kTopDisable;
        moved.tss[i][kTssAlphaOp] = kTopDisable;
        moved.textures[i] = 0;
    }
    return moved;
}

void D3D11Backend::Draw(const State& s, uint32_t prim, uint32_t start, uint32_t count, const uint8_t* indices) {
    if (SpriteOnStage3(s, prim)) {
        Draw(SpriteStageZero(s), prim, start, count, indices);
        return;
    }
    PerfScope perf_draw{g_perf.draw};
    g_perf.draws++;
    if (cap_) CapStep(s.rt);
    if (DepthCopy(s)) return;
    DrawEnd draw_end{ext_};
    if (ext_) ext_->BeginDraw(s);
    Assembled& a = asm_;
    if (!AssembleDraw(s, prim, start, count, indices, a)) return;
    if (!BindTargets(s)) return;
    if (ext_ && ext_->Bound(*this, s, bound_rt_, bound_ds_, a.pretransformed) && !BindTargets(s)) return;

    // vertex shader
    DrawShaders sh = ClassifyShaders(s, a, count);
    if (sh.prog) EnsureProgramHash(s);
    sh.vkey = VertexKey(s, a, sh);
    // the game reads this draw's result back (pixels counted, a target the CPU reads): its shaders are built now
    bool wait = s.simple[kMCountEnable >> 2] || (bound_rt_ && !bound_rt_->read.empty());
    EnsureVertexShader(s, a, sh, wait);

    // stage textures, then the pixel shader made for them
    DrawTextures stages;
    if (!BindStageTexturesAndTargets(s, stages)) return;
    PixelKey pk = MakePixelKey(s, stages.info);
    pk.quad = sh.quad;
    sh.pkey = Hash(&pk, sizeof(pk));
    EnsurePixelShader(pk, sh, wait);
    if (!sh.vs_code || !sh.ps_code) {
        if (queued_.count(sh.vh) || queued_.count(sh.ph)) g_shader_stats.skipped++;
        return;
    }

    // a widened menu's 3D: its background art carried out to the screen's edges, mirrored (EdgeHlsl)
    {
        const Target* bt = bound_rt_ ? bound_rt_ : bound_ds_;
        // the background is the mesh drawn with the menus' 512 x 512 art (the title menu and the character select);
        // the rings, glyph columns and logo use 256 x 256 and smaller, and their corners may cross the edge as they
        // move, so they are never extended. The game's own size, not the host texture's: with the hi-res pack the
        // 256 x 256 rings are 1024 wide on the GPU and were extended (their edges flickered again)
        bool art = stages.res[0] && !stages.rt[0] && stages.guest_w[0] >= 512;
        edge_draw_ = menu_wide_ > 1.001f && bt && ScreenSized(*bt) && !a.pretransformed &&
                     a.topology == Topology::Triangles && art;
    }
    if (edge_draw_ && !GeometryShaders()) {
        // three corners' registers are read at once, 16 at most
        edge_draw_ = sh.edge = a.regs && std::popcount(a.regs) <= 5 && a.buffer_count <= kEdgeBuffers;
        if (sh.edge) {
            sh.vkey = VertexKey(s, a, sh);
            EnsureVertexShader(s, a, sh, wait);
            if (!sh.vs_code) {
                g_shader_stats.skipped++;
                return;
            }
        }
    }

    // pipeline
    PsoKey k;
    BuildPipelineKey(s, a, sh.vh, sh.ph, k);
    k.sprite = sh.sprite;
    k.edge = edge_draw_;
    const Pipeline* pso = EnsurePipeline(k, sh);
    if (!pso) return;
#ifndef _WIN32
    d3dvk::HoldContext hold;  // nothing from here on waits for another thread
#endif
    if (ext_) binds_ = {};  // the extension may set anything
    ApplyPipeline(s, pso);

    // constants
    GuestExtent size;
    SurfaceSize(bound_rt_ ? s.rt : s.zs, size.w, size.h);
    DrawConstants c{};
    HudSqueeze(s, a, sh, size, c);
    if (edge_draw_) {
        c.hud[2] = 1 / menu_wide_;     // the original frame's edges, in clip units
        c.hud[3] = 0.1f / size.w;      // within a twentieth of a console pixel: the background's edge is on it
                                       // exactly, the rings' corners only ever near it
    }
    UploadConstants(s, sh, k, stages, size, c);
    if (ext_) binds_ = {};

    if (cap_ || sh.edge) MakeVertices(a);
    if (cap_) {
        CaptureDraw(s, prim, count, k, c, stages);
        if (count <= kQuadVertices) CaptureInputs(s, a, c);
        fputc('\n', cap_);
        CaptureShaders(s, a, sh, pk);
    }

    // texture views and samplers, viewport and scissor
    SetTextureViewsAndSamplers(s, a, stages);
    SetViewportScissor(s, size.w);

    // geometry, counted while the title runs a visibility test
    ID3D11Query* query = BeginCountedDraw(s);
    if (sh.edge) DrawEdgeGeometry(a);
    else DrawGeometry(a);
    EndCountedDraw(query);

    // developer: XBE_CAPTURE_DRAWS=<first>-<last> saves the target after each of those draws of a captured frame
    if (cap_ && bound_rt_) {
        static const auto range = [] {
            std::pair<uint32_t, uint32_t> r{1, 0};
            if (const char* e = std::getenv("XBE_CAPTURE_DRAWS")) std::sscanf(e, "%u-%u", &r.first, &r.second);
            return r;
        }();
        uint32_t i = cap_i_ - 1;
        if (i >= range.first && i <= range.second) {
            char name[24];
            snprintf(name, sizeof(name), "after_%04u", i);
            CapSave(*bound_rt_, name);
        }
    }
}

// a frame with at least this many 3D draws to the screen is gameplay (the warehouse draws about 280, the main menu 21)
constexpr uint32_t kGameplayDraws = 80;

// widescreen: over gameplay, the screen space 2D draws (pretransformed, on a target the console's screen size: the
// HUD) keep their 4:3 shape in the middle of the wider frame; one that spans the width (a fade, a flash) stays full
// width. The menus and the character select (frames without 3D) are drawn widescreen already, in the middle 16:9 band
// of the console's 4:3 frame: they are left as they are and BlitFrame cuts the frame to that band
//
// A scene the game letterboxes itself (its cutscenes: 3D in a 640 x 360 viewport at y 60) is already 16:9: with
// widescreen on the frame is cut to that band and fills the screen (BlitFrame), and the 2D (subtitles in the bottom
// bar) is scaled by 3/4 about the middle into the band
void D3D11Backend::HudSqueeze(const State& s, const Assembled& a, const DrawShaders& sh, GuestExtent size,
                              DrawConstants& c) {
    bool screen = size.w == guest_w_ && size.h == guest_h_;
    if (!screen) return;
    if (!a.pretransformed || sh.prog) {
        frame_3d_ = true;
        frame_3d_draws_++;
        // the picture's rows: the viewport, cut by the scissor (the cutscenes' film bars are a scissor)
        const Viewport& v = s.viewport;
        uint32_t y0 = v.y, y1 = v.y + v.h, x0 = v.x, x1 = v.x + v.w;
        if (s.scissor_count) {
            x0 = std::max<uint32_t>(x0, uint32_t(std::max(0.0f, float(s.scissors[0]))));
            y0 = std::max<uint32_t>(y0, uint32_t(std::max(0.0f, float(s.scissors[1]))));
            x1 = std::min<uint32_t>(x1, uint32_t(std::max(0.0f, float(s.scissors[2]))));
            y1 = std::min<uint32_t>(y1, uint32_t(std::max(0.0f, float(s.scissors[3]))));
        }
        static const bool log_vp = std::getenv("XBE_CAMERA_LOG") != nullptr;
        static uint32_t last_log[4] = {};
        if (log_vp && (x0 != last_log[0] || y0 != last_log[1] || x1 != last_log[2] || y1 != last_log[3])) {
            LOGR("3D to the screen in %u %u %u %u (viewport %u %u %u %u, %u scissors)", x0, y0, x1, y1, v.x, v.y, v.w,
                 v.h, s.scissor_count);
            last_log[0] = x0, last_log[1] = y0, last_log[2] = x1, last_log[3] = y1;
        }
        uint32_t h = y1 > y0 ? y1 - y0 : 0;
        // centred within a row or two (the warehouse cutscene's is 640 x 359 at y 60)
        if (x0 == 0 && x1 >= size.w && h && h < size.h && std::abs(int(y0 * 2 + h) - int(size.h)) <= 2 &&
            std::fabs(float(size.w) / h - 16.0f / 9) < 0.03f) {
            band_y_ = y0;
            band_h_ = h;
        }
        // the HUD's 3D pieces (the health orb at the top left) are drawn through a 640 x 480 orthographic camera that
        // is never widened: squeezed like the 2D HUD, so they keep their shape and stay with the rest of it
        const auto& m = s.transforms[kTsProjection];
        float k = app::WideFactor();
        bool ortho_4x3 =
            m[15] == 1.0f && m[11] == 0.0f && m[5] != 0.0f && std::fabs(std::fabs(m[0] / m[5]) - 0.75f) < 0.01f;
        if (ortho_4x3 && k > 1.001f && menu_wide_ <= 1.001f && last_gameplay_ && !last_band_h_)
            c.hud[0] = 1 - 1 / k;
        return;
    }
    float k = app::WideFactor();
    if (k <= 1.001f) return;
    if (menu_wide_ > 1.001f) {  // a menu drawn wider: its 2D squeezed back to its shape, but a fade across the whole
        if (!SpansWidth(a, size.w)) c.hud[0] = 1 - 1 / menu_wide_;  // frame stays full width, the sides fading too
        return;
    }
    if (!last_gameplay_ && !last_band_h_) return;  // a movie or a still: left as the game draws it
    if (last_band_h_) {
        // a letterboxed scene's 2D (subtitles) is fitted into its band; a fade across the whole frame stays whole
        if (SpansWidth(a, size.w)) return;
        float f = float(last_band_h_) / size.h;
        c.hud[0] = c.hud[1] = 1 - f;
        return;
    }
    if (last_frame_3d_ && SpansWidth(a, size.w)) return;
    c.hud[0] = 1 - 1 / k;
}

// the draw's screen positions (register 0) reach both edges of a target w wide
bool D3D11Backend::SpansWidth(const Assembled& a, uint32_t w) {
    const VertexElement& e = a.elements[0];
    const VertexBuffer& b = a.buffers[e.buffer];
    if (!b.src || !b.stride) return false;
    uint32_t n = std::min<uint32_t>(b.bytes / b.stride, 8192);
    float lo = 1e30f, hi = -1e30f;
    for (uint32_t i = 0; i < n; i++) {
        float x;
        std::memcpy(&x, b.src + size_t(i) * b.stride + e.offset, sizeof(x));
        lo = std::min(lo, x);
        hi = std::max(hi, x);
    }
    return lo <= 1.0f && hi >= float(w) - 1.0f;
}

// a guest rect scaled to the target and clamped to it
D3D11_RECT ScaledRect(const Target& t, int x0, int y0, int x1, int y1) {
    float sx = float(t.w) / t.gw, sy = float(t.h) / t.gh;
    return {std::clamp<LONG>(LONG(x0 * sx), 0, t.w), std::clamp<LONG>(LONG(y0 * sy), 0, t.h),
            std::clamp<LONG>(LONG(x1 * sx), 0, t.w), std::clamp<LONG>(LONG(y1 * sy), 0, t.h)};
}

bool CoversTarget(const Target& t, const std::vector<D3D11_RECT>& rs) {
    for (const D3D11_RECT& r : rs) {
        if (r.left <= 0 && r.top <= 0 && r.right >= LONG(t.w) && r.bottom >= LONG(t.h)) return true;
    }
    return false;
}

// a depth or stencil clear of some rects: drawn over each writing the value
void D3D11Backend::ClearDepthRects(Target& t, const ClearArgs& c, const std::vector<D3D11_RECT>& rs) {
    static FsPipe base;
    if (!base.vs && !FsShaders(kClearHlsl, nullptr, base)) return;
    FsPipe p = base;
    D3D11_DEPTH_STENCIL_DESC dd{};
    dd.DepthEnable = (c.flags & kClearZ) != 0;
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dd.DepthFunc = D3D11_COMPARISON_ALWAYS;
    dd.StencilEnable = (c.flags & kClearStencil) != 0;
    dd.StencilReadMask = dd.StencilWriteMask = 0xFF;
    D3D11_DEPTH_STENCILOP_DESC so{D3D11_STENCIL_OP_REPLACE, D3D11_STENCIL_OP_REPLACE, D3D11_STENCIL_OP_REPLACE,
                                  D3D11_COMPARISON_ALWAYS};
    dd.FrontFace = dd.BackFace = so;
    p.dss = DepthState(dd);
    ctx_->OMSetRenderTargets(0, nullptr, t.dsv.Get());
    bound_rt_ = bound_ds_ = nullptr;
    SetFullViewport(t.w, t.h);
    float cb[4] = {1 - std::clamp(c.z, 0.0f, 1.0f), 0, 0, 0};
    for (const D3D11_RECT& r : rs) {
        ctx_->RSSetScissorRects(1, &r);
        DrawFullScreen(p, cb, 4, nullptr, 0, nullptr, c.stencil & 0xFF);
    }
}

// rs: the rects buffer, reused across targets
void D3D11Backend::ClearTarget(Target& t, const State& s, const ClearArgs& c, std::vector<D3D11_RECT>& rs) {
    rs.clear();
    if (c.count && c.rects) {
        for (uint32_t i = 0; i < c.count; i++) {
            int32_t r[4];
            std::memcpy(r, c.rects + size_t(i) * sizeof(r), sizeof(r));
            rs.push_back(ScaledRect(t, r[0], r[1], r[2], r[3]));
        }
    } else {
        const auto& v = s.viewport;
        rs.push_back(ScaledRect(t, int(v.x), int(v.y), int(v.x + v.w), int(v.y + v.h)));
    }
    if (t.depth) {
        if (CoversTarget(t, rs)) {
            UINT cf = ((c.flags & kClearZ) ? D3D11_CLEAR_DEPTH : 0) | ((c.flags & kClearStencil) ? D3D11_CLEAR_STENCIL : 0);
            float reversed = 1 - std::clamp(c.z, 0.0f, 1.0f);
            ctx_->ClearDepthStencilView(t.dsv.Get(), cf, reversed, UINT8(c.stencil));
        } else {
            ClearDepthRects(t, c, rs);
        }
    } else {
        // pixels the CPU wrote before this clear go in first, a later upload would paint over the clear
        if (LatchCpuWrite(t)) UploadTarget(t, s.rt);
        float col[4];
        Color(c.color, col);
        for (int i = 0; t.range != 1 && i < 3; i++) col[i] /= t.range;
        // D3DCLEAR_TARGET_R/G/B/A are bits 4 to 7, D3D11's write mask has the same order
        uint8_t mask = uint8_t((c.flags & kClearTarget) >> 4);
        if (mask == D3D11_COLOR_WRITE_ENABLE_ALL) {
            if (CoversTarget(t, rs) || !ctx1_) {
                ctx_->ClearRenderTargetView(t.rtv.Get(), col);
            } else {
                ctx1_->ClearView(t.rtv.Get(), col, rs.data(), UINT(rs.size()));
            }
        } else {
            ClearChannels(t, col, mask, rs);
        }
    }
    t.drawn = true;
}

// a clear of some colour channels: drawn over each rect writing only those
void D3D11Backend::ClearChannels(Target& t, const float col[4], uint8_t mask, const std::vector<D3D11_RECT>& rs) {
    static FsPipe base;
    if (!base.vs && !FsShaders(kClearHlsl, "psmain", base)) return;
    FsPipe p = base;
    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].SrcBlend = bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlend = bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].BlendOp = bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = mask;
    p.bs = BlendState(bd);
    SetBlitTarget(t.rtv.Get(), t.w, t.h);
    // colour.x is the depth too: kClearHlsl puts it in z, which no depth buffer reads here
    for (const D3D11_RECT& r : rs) {
        ctx_->RSSetScissorRects(1, &r);
        DrawFullScreen(p, col, 4, nullptr, 0);
    }
}

void D3D11Backend::Clear(const State& s, uint32_t count, const uint8_t* rects, uint32_t flags, uint32_t color, float z,
                         uint32_t stencil) {
    PerfScope perf_clear{g_perf.clear};
    if (cap_) {
        CapStep(s.rt);
        fprintf(cap_, "%04u clear rt %08X ds %08X flags %X color %08X z %.3f\n", cap_i_++, s.rt.data, s.zs.data, flags,
                color, z);
    }
    Target* rt = (flags & kClearTarget) ? EnsureTarget(s.rt, false) : nullptr;
    Target* ds = (flags & (kClearZ | kClearStencil)) ? EnsureTarget(s.zs, true) : nullptr;
    std::vector<D3D11_RECT> rs;
    ClearArgs c{.count = count, .rects = rects, .flags = flags, .color = color, .z = z, .stencil = stencil};
    for (Target* t : {rt, ds}) {
        if (t) ClearTarget(*t, s, c, rs);
    }
}

// CopyRects' guest lists: src_rects RECTs, dst_points POINTs, all int32
constexpr uint32_t kGuestRectBytes = 16;
constexpr uint32_t kGuestPointBytes = 8;

struct GuestRect {
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
};

struct GuestPoint {
    int32_t x;
    int32_t y;
};

GuestRect ReadGuestRect(uint32_t rects, uint32_t i) {
    uint32_t r = rects + i * kGuestRectBytes;
    return {int32_t(kernel::R32(r)), int32_t(kernel::R32(r + 4)), int32_t(kernel::R32(r + 8)),
            int32_t(kernel::R32(r + 12))};
}

GuestPoint ReadGuestPoint(uint32_t points, uint32_t i) {
    uint32_t p = points + i * kGuestPointBytes;
    return {int32_t(kernel::R32(p)), int32_t(kernel::R32(p + 4))};
}

// a drawn copy's rect in guest pixels: the source corners and where it lands
struct DrawnRect {
    float x0 = 0;
    float y0 = 0;
    float x1 = 0;
    float y1 = 0;
    float dx = 0;
    float dy = 0;
};

// without dst_points the rect lands where it is
DrawnRect ReadDrawnRect(uint32_t src_rects, uint32_t dst_points, uint32_t i) {
    GuestRect g = ReadGuestRect(src_rects, i);
    DrawnRect r;
    r.x0 = float(g.left);
    r.y0 = float(g.top);
    r.x1 = float(g.right);
    r.y1 = float(g.bottom);
    r.dx = r.x0;
    r.dy = r.y0;
    if (dst_points) {
        GuestPoint p = ReadGuestPoint(dst_points, i);
        r.dx = float(p.x);
        r.dy = float(p.y);
    }
    return r;
}

// a guest coordinate read as unsigned, times the host scale
UINT ScaleUnsigned(int32_t v, float sc) { return UINT(uint32_t(v) * sc); }

// a drawn copy's taps round down a ratio a hair over a whole number
constexpr float kTapsSlack = 1e-3f;

// one Blit per rect: for formats that differ
void D3D11Backend::CopyByDraw(const Target& src_t, Target& dst_t, const CopyList& l) {
    ID3D11RenderTargetView* rv = dst_t.rtv.Get();
    ctx_->OMSetRenderTargets(1, &rv, nullptr);
    bound_rt_ = bound_ds_ = nullptr;
    float src_scale = float(src_t.w) / src_t.gw;
    float dst_scale = float(dst_t.w) / dst_t.gw;
    float dst_scale_y = float(dst_t.h) / dst_t.gh;  // the axes differ for a screen sized target in widescreen
    bool listed = l.count && l.src_rects;
    uint32_t n = listed ? l.count : 1;
    for (uint32_t i = 0; i < n; i++) {
        float whole_w = float(std::min(src_t.gw, dst_t.gw));
        float whole_h = float(std::min(src_t.gh, dst_t.gh));
        DrawnRect r{.x0 = 0, .y0 = 0, .x1 = whole_w, .y1 = whole_h};
        if (listed) r = ReadDrawnRect(l.src_rects, l.dst_points, i);
        if (r.x1 <= r.x0 || r.y1 <= r.y0) continue;
        D3D11_VIEWPORT vp{r.dx * dst_scale, r.dy * dst_scale_y, (r.x1 - r.x0) * dst_scale, (r.y1 - r.y0) * dst_scale_y,
                          0, 1};
        LONG right = std::min(LONG(vp.TopLeftX + vp.Width), LONG(dst_t.w));
        LONG bottom = std::min(LONG(vp.TopLeftY + vp.Height), LONG(dst_t.h));
        D3D11_RECT scissor{LONG(vp.TopLeftX), LONG(vp.TopLeftY), right, bottom};
        if (scissor.right <= scissor.left || scissor.bottom <= scissor.top) continue;
        ctx_->RSSetViewports(1, &vp);
        ctx_->RSSetScissorRects(1, &scissor);
        binds_.rasterizer = false;
        float uv[4] = {r.x0 / src_t.gw, r.y0 / src_t.gh, (r.x1 - r.x0) / src_t.gw, (r.y1 - r.y0) / src_t.gh};
        uint32_t taps = uint32_t(std::ceil(std::max(src_scale / dst_scale, 1.0f) - kTapsSlack));
        Blit(src_t.res.Get(), src_t.fmt, uv, {.alpha = true, .taps = taps, .mul = 1 / dst_t.range});
    }
    dst_t.drawn = true;
}

// one CopySubresourceRegion per rect, clamped to both targets
void D3D11Backend::CopyByRegion(const Target& src_t, Target& dst_t, const CopyList& l) {
    float dst_scale = float(dst_t.w) / dst_t.gw;
    float dst_scale_y = float(dst_t.h) / dst_t.gh;
    bool listed = l.count && l.src_rects;
    uint32_t n = listed ? l.count : 1;
    for (uint32_t i = 0; i < n; i++) {
        D3D11_BOX b{0, 0, 0, std::min(src_t.w, dst_t.w), std::min(src_t.h, dst_t.h), 1};
        uint32_t dx = 0;
        uint32_t dy = 0;
        if (listed) {
            GuestRect r = ReadGuestRect(l.src_rects, i);
            b.left = ScaleUnsigned(r.left, dst_scale);
            b.top = ScaleUnsigned(r.top, dst_scale_y);
            b.right = std::min(ScaleUnsigned(r.right, dst_scale), src_t.w);
            b.bottom = std::min(ScaleUnsigned(r.bottom, dst_scale_y), src_t.h);
            dx = b.left;
            dy = b.top;
            if (l.dst_points) {
                GuestPoint p = ReadGuestPoint(l.dst_points, i);
                dx = ScaleUnsigned(p.x, dst_scale);
                dy = ScaleUnsigned(p.y, dst_scale_y);
            }
        }
        if (b.right <= b.left || b.bottom <= b.top || dx >= dst_t.w || dy >= dst_t.h) continue;
        b.right = std::min<UINT>(b.right, b.left + dst_t.w - dx);
        b.bottom = std::min<UINT>(b.bottom, b.top + dst_t.h - dy);
        ctx_->CopySubresourceRegion(dst_t.res.Get(), 0, dx, dy, 0, src_t.res.Get(), 0, &b);
    }
    dst_t.drawn = true;
}

void D3D11Backend::Copy(const Surface& src, const Surface& dst, uint32_t count, uint32_t src_rects,
                        uint32_t dst_points) {
    PerfScope perf_copy{g_perf.copy};
    Target* src_t = FindTarget(src, false);
    if (cap_) {
        const char* from = "memory";
        if (src_t) from = src_t->drawn ? "target" : "idle target";
        fprintf(cap_, "%04u copy %08X %s to %08X\n", cap_i_++, src.data, from, dst.data);
    }
    // pixels the CPU made: the copy happens in memory, textures and targets pick it up from there
    if (!src_t || !src_t->drawn) {
        if (!CopySurfaceMemory(src, dst, count, src_rects, dst_points)) {
            LOG_FIRST(8, "d3d11: CopyRects %08X to %08X skipped", src.data, dst.data);
        } else if (Target* dst_t = FindTarget(dst, false)) {
            UploadTarget(*dst_t, dst);
        }
        return;
    }
    Resolve(*src_t);
    Target* dst_t = EnsureTarget(dst, false);
    if (!dst_t || src_t == dst_t) return;
    CopyList l{.count = count, .src_rects = src_rects, .dst_points = dst_points};
    if (src_t->fmt != dst_t->fmt || src_t->w * dst_t->gw != dst_t->w * src_t->gw ||
        src_t->h * dst_t->gh != dst_t->h * src_t->gh) {
        // formats or scales differ: drawn across
        CopyByDraw(*src_t, *dst_t, l);
        return;
    }
    CopyByRegion(*src_t, *dst_t, l);
    if (cap_) {
        char name[32];
        snprintf(name, sizeof(name), "%04u_copy_%08X", cap_i_, dst_t->data);
        CapSave(*dst_t, name);
    }
}

void D3D11Backend::ResizeSwap() {
    HWND hwnd = static_cast<HWND>(app::Window());
    RECT rc;
    GetClientRect(hwnd, &rc);
    uint32_t w = std::max<LONG>(rc.right - rc.left, 1);
    uint32_t h = std::max<LONG>(rc.bottom - rc.top, 1);
    if (w == bb_w_ && h == bb_h_) return;
    ctx_->OMSetRenderTargets(0, nullptr, nullptr);
    bound_rt_ = bound_ds_ = nullptr;
    bb_rtv_.Reset();
    ctx_->Flush();
    swap_->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
    CreateBackBufferView();
    bb_w_ = w;
    bb_h_ = h;
}

void D3D11Backend::FinishCapture(const Surface& front) {
    CapStep(Surface{});
    if (Target* f = FindTarget(front, false)) {
        CapSave(*f, "final");
        Resolve(*f);
        CapSave({.res = f->res.Get(), .fmt = f->fmt, .w = f->w, .h = f->h, .mul = f->range}, "final_host");  // host pixels
        cap_shown_ = true;  // and the window's picture once it is drawn (DrawFrame)
    }
    for (auto& t : cap_tex_) {
        char name[32];
        snprintf(name, sizeof(name), "tex_%08X", t.data);
        CapSave({.res = t.res.Get(), .fmt = t.fmt, .w = t.w, .h = t.h}, name);
    }
    fclose(cap_);
    cap_ = nullptr;
    cap_tex_.clear();
    LOGI("d3d11: frame captured to %s", cap_dir_.string().c_str());
}

void D3D11Backend::StartCapture() {
    SYSTEMTIME tm;
    GetLocalTime(&tm);
    char stamp[32];
    snprintf(stamp, sizeof(stamp), "%02u%02u%02u", tm.wHour, tm.wMinute, tm.wSecond);
    std::error_code ec;
    cap_dir_ = std::filesystem::weakly_canonical(app::ExeDir() / diag::CaptureDir() / stamp, ec);
    std::filesystem::create_directories(cap_dir_, ec);
    cap_ = _wfopen((cap_dir_ / "frame.txt").c_str(), L"w");
    cap_i_ = cap_rt_ = 0;
    cap_seen_.clear();
    cap_sh_.clear();
}

// ramp_ holds the red, green and blue ramps, 256 entries each
constexpr int kRampRed = 0;
constexpr int kRampGreen = 256;
constexpr int kRampBlue = 512;

void D3D11Backend::UploadGammaRamp() {
    ramp_dirty_ = false;
    uint8_t px[256 * 4];
    bool identity = true;
    for (int i = 0; i < 256; i++) {
        uint8_t* p = px + i * 4;
        p[0] = ramp_[kRampBlue + i];
        p[1] = ramp_[kRampGreen + i];
        p[2] = ramp_[kRampRed + i];
        p[3] = 255;
        identity &= ramp_[kRampRed + i] == i && ramp_[kRampGreen + i] == i && ramp_[kRampBlue + i] == i;
    }
    gamma_ = !identity;
    ctx_->UpdateSubresource(lut_.Get(), 0, nullptr, px, sizeof(px), sizeof(px));
}

// aa: the frame after SMAA, null to show t as it is
void D3D11Backend::BlitFrame(Target& t, ID3D11ShaderResourceView* aa) {
    // 16:9 when the console reports a widescreen display, 4:3 times WideFactor when the game is drawn wider, else
    // 4:3; never stretched, bars fill the rest
    bool wide = app::Widescreen();
    float aspect = wide ? 16.0f / 9.0f : 4.0f / 3.0f * app::WideFactor();
    float uv[4] = {0, 0, 1, 1};
    // widescreen on: gameplay fills the screen as drawn; a scene the game letterboxes (in-engine cutscenes) shows its
    // 16:9 band, filling the screen; anything else (movies, the legal screens, menus, the character select) is 4:3,
    // cut only to the picture inside any black borders (MeasurePicture), never into the picture
    bool movie = app::g_movie > 0 || (!last_gameplay_ && !last_band_h_);
    if (movie) aspect = 4.0f / 3.0f;
    // a still without 3D (the legal screens) and a movie the game's hooks frame by name (app::MovieFraming)
    using MF = app::MovieFraming;
    // the menus and the character select (a few 3D draws: the rings) draw their picture in rows 49 to 432 across the
    // frame, black above and below: that box from their first frame; a still without 3D (the legal screens) is whole
    // 4:3; only a movie the hooks leave Measured is cut to its picture as it plays
    constexpr uint64_t kMenuBox = 0 | 49ull << 16 | 640ull << 32 | 433ull << 48;
    // (after the first movie, the title's fade in on black takes the menus' box too, so nothing jumps when they come)
    if (app::g_movie > 0) movies_seen_ = true;
    MF framing = app::g_movie > 0 ? MF(app::g_movie_framing.load()) : last_frame_3d_ || movies_seen_ ? MF::Box : MF::Whole;
    uint64_t box = app::g_movie > 0 ? app::g_movie_box.load() : kMenuBox;
    if (movie && !wide && app::WideFactor() > 1.001f && t.gw && t.gh && framing != MF::Measured) {
        if (framing == MF::Fill) {
            float band = t.gw * 9.0f / 16.0f;
            uv[1] = (t.gh - band) / 2 / t.gh;
            uv[3] = band / t.gh;
            aspect = 16.0f / 9.0f;
        } else if (framing == MF::Box) {
            uint64_t b = box;
            float x0 = float(b & 0xFFFF), y0 = float(b >> 16 & 0xFFFF);
            float x1 = std::min(float(b >> 32 & 0xFFFF), float(t.gw)), y1 = std::min(float(b >> 48 & 0xFFFF), float(t.gh));
            if (x1 > x0 && y1 > y0) {
                uv[0] = x0 / t.gw;
                uv[1] = y0 / t.gh;
                uv[2] = (x1 - x0) / t.gw;
                uv[3] = (y1 - y0) / t.gh;
                aspect = (x1 - x0) / (y1 - y0);
                if (app::g_movie == 0) {
                    aspect *= menu_wide_;  // a menu drawn wider reaches the screen's edges
                    // a screen narrower than the menu (16:10): the menu fills its height, the sides cut evenly
                    float screen = bb_h_ ? float(bb_w_) / float(bb_h_) : aspect;
                    if (screen < aspect - 0.001f) {
                        float keep = uv[2] * screen / aspect;
                        uv[0] += (uv[2] - keep) / 2;
                        uv[2] = keep;
                        aspect = screen;
                    }
                }
            }
        }
    } else if (movie && pic_active_ && !wide && t.gw && t.gh) {
        // the picture inside any black borders, as large as the screen takes it, at most a third larger than the
        // whole frame would be (a small title on black stays small); the box grows about its middle to that limit
        PicBox b = pic_shown_;
        float bw = (b.x1 - b.x0) * t.gw, bh = (b.y1 - b.y0) * t.gh;
        if (bw > 8 && bh > 8) {
            float W = float(bb_w_), H = float(bb_h_);
            float whole = std::min(W / t.gw, H / t.gh);
            float zoom = std::min(W / bw, H / bh);
            float cap = whole * 4.0f / 3.0f;
            if (zoom > cap) {
                float need_w = W / cap, need_h = H / cap;  // guest pixels the box must span
                float cx = (b.x0 + b.x1) * 0.5f * t.gw, cy = (b.y0 + b.y1) * 0.5f * t.gh;
                bw = std::min(std::max(bw, need_w), float(t.gw));
                bh = std::min(std::max(bh, need_h), float(t.gh));
                float x0 = std::clamp(cx - bw / 2, 0.0f, t.gw - bw), y0 = std::clamp(cy - bh / 2, 0.0f, t.gh - bh);
                b = {x0 / t.gw, y0 / t.gh, (x0 + bw) / t.gw, (y0 + bh) / t.gh};
            }
            uv[0] = b.x0;
            uv[1] = b.y0;
            uv[2] = b.x1 - b.x0;
            uv[3] = b.y1 - b.y0;
            aspect = bw / bh;
        }
    }
    if (!wide && !movie && !last_gameplay_ && app::WideFactor() > 1.001f && t.gh && t.gw) {
        uint32_t band_y = last_band_y_, band_h = last_band_h_;
        if (band_h) {
            uv[1] = float(band_y) / t.gh;  // offset and size
            uv[3] = float(band_h) / t.gh;
            aspect = float(t.gw) / band_h;
        }
    }
    float w = float(bb_w_);
    float h = float(bb_h_);
    float vw = std::min(w, h * aspect);
    float vh = vw / aspect;
    D3D11_VIEWPORT vp{(w - vw) / 2, (h - vh) / 2, vw, vh, 0, 1};
    D3D11_RECT scissor{0, 0, LONG(bb_w_), LONG(bb_h_)};
    ctx_->RSSetViewports(1, &vp);
    ctx_->RSSetScissorRects(1, &scissor);
    binds_.rasterizer = false;
    if (aa) {
        BlitView(aa, uv, {.gamma = gamma_});
    } else {
        Blit(t.res.Get(), t.fmt, uv, {.gamma = gamma_});
    }
}

void D3D11Backend::RenderUi() {
    std::lock_guard lock(app::UiLock());
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    if (app::kGame.ui) app::kGame.ui(fps_);
    ImGui::Render();
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
}

// A movie or still with black borders: its picture, measured on a 160 x 120 copy of the frame read back a few frames
// late (never waiting on the GPU), the union over about the last second and a half so a dark moment does not zoom
void D3D11Backend::ResetPicture() {
    pic_have_ = pic_prev_have_ = false;
    pic_samples_ = 0;
    pic_count_ = pic_head_ = 0;  // copies of an earlier picture still in flight are not read
    pic_shown_ = {};
}

void D3D11Backend::MeasurePicture(Target& t) {
    constexpr uint32_t kW = 160, kH = 120;
    constexpr uint32_t kWindow = 45;  // samples, one every other frame
    if (!pic_small_) {
        D3D11_TEXTURE2D_DESC td = Texture2DDesc(kBgra, kW, kH, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
        if (FAILED(dev_->CreateTexture2D(&td, nullptr, &pic_small_))) return;
        td.Usage = D3D11_USAGE_STAGING;
        td.BindFlags = 0;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        for (auto& st : pic_stage_)
            if (FAILED(dev_->CreateTexture2D(&td, nullptr, &st))) return;
    }
    if (pic_tick_++ & 1) return;
    // the oldest copy, if the GPU is done with it
    if (pic_count_ >= 3) {
        ID3D11Texture2D* st = pic_stage_[pic_head_].Get();
        D3D11_MAPPED_SUBRESOURCE m;
        if (ctx_->Map(st, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m) == S_OK) {
            const uint8_t* p = static_cast<const uint8_t*>(m.pData);
            auto lit = [&](uint32_t x, uint32_t y) {
                const uint8_t* q = p + size_t(y) * m.RowPitch + x * 4;
                return std::max({q[0], q[1], q[2]}) > 28;
            };
            int top = -1, bottom = -1, left = int(kW), right = -1;
            for (uint32_t y = 0; y < kH; y++)
                for (uint32_t x = 0; x < kW; x++)
                    if (lit(x, y)) {
                        if (top < 0) top = int(y);
                        bottom = int(y);
                        left = std::min(left, int(x));
                        right = std::max(right, int(x));
                    }
            ctx_->Unmap(st, 0);
            if (top >= 0) {
                PicBox b{float(left) / kW, float(top) / kH, float(right + 1) / kW, float(bottom + 1) / kH};
                if (!pic_have_) pic_cur_ = b;
                pic_cur_ = {std::min(pic_cur_.x0, b.x0), std::min(pic_cur_.y0, b.y0), std::max(pic_cur_.x1, b.x1),
                            std::max(pic_cur_.y1, b.y1)};
                pic_have_ = true;
            }
            if (++pic_samples_ >= kWindow) {
                pic_prev_ = pic_cur_;
                pic_prev_have_ = pic_have_;
                pic_have_ = false;
                pic_samples_ = 0;
            }
            PicBox u = pic_have_ ? pic_cur_ : pic_prev_;
            if (pic_have_ && pic_prev_have_)
                u = {std::min(u.x0, pic_prev_.x0), std::min(u.y0, pic_prev_.y0), std::max(u.x1, pic_prev_.x1),
                     std::max(u.y1, pic_prev_.y1)};
            if (pic_have_ || pic_prev_have_) pic_shown_ = u;
        }
    }
    // this frame's copy
    Shrink(t.res.Get(), t.fmt, kW, kH, {.into = pic_small_.Get()});
    uint32_t slot = pic_count_ >= 3 ? pic_head_ : pic_count_;
    ctx_->CopyResource(pic_stage_[slot].Get(), pic_small_.Get());
    if (pic_count_ < 3) pic_count_++;
    else pic_head_ = (pic_head_ + 1) % 3;
}

void D3D11Backend::DrawFrame(Target* t) {
    last_frame_3d_ = frame_3d_;
    frame_3d_ = false;
    last_band_y_ = band_y_;
    last_band_h_ = band_h_;
    band_y_ = band_h_ = 0;
    last_gameplay_ = frame_3d_draws_ >= kGameplayDraws && !last_band_h_;
    frame_3d_draws_ = 0;
    app::g_gameplay = last_gameplay_;
    if (app::g_movie > 0) movies_seen_ = true;
    bool menu = app::g_movie == 0 && !last_gameplay_ && !last_band_h_ && movies_seen_;
    float k = app::Widescreen() ? 1.0f : app::WideFactor();
    menu_wide_ = menu && k > 1.001f ? std::clamp(4.0f / 3.0f * k / (640.0f / 384.0f), 1.0f, 3.0f) : 1.0f;
    app::g_camera_wide = last_gameplay_ ? k : menu_wide_;
    {
        uint32_t i = app::g_frames_drawn.load();
        app::g_wide_drawn[i & 7] = app::g_camera_wide;
        app::g_frames_drawn.store(i + 1);
    }
    // widescreen: a movie or still is measured for black borders (BlitFrame zooms to its picture)
    bool picture = app::WideFactor() > 1.001f && !app::Widescreen() && app::g_movie > 0 &&
                   app::g_movie_framing == int(app::MovieFraming::Measured);
    if (picture && t) {
        if (!pic_active_) ResetPicture();
        MeasurePicture(*t);
    }
    pic_active_ = picture && t;
    // SMAA first: it binds targets of its own
    ID3D11ShaderResourceView* aa = t ? SmaaApply(dev_.Get(), ctx_.Get(), t->srv.Get(), t->w, t->h, app::Get().smaa) : nullptr;
    float black[4] = {0, 0, 0, 1};
    ctx_->ClearRenderTargetView(bb_rtv_.Get(), black);
    ID3D11RenderTargetView* rv = bb_rtv_.Get();
    ctx_->OMSetRenderTargets(1, &rv, nullptr);
    bound_rt_ = bound_ds_ = nullptr;
    if (t) BlitFrame(*t, aa);
    if (cap_shown_) {
        cap_shown_ = false;
        ComPtr<ID3D11Resource> r;
        bb_rtv_->GetResource(&r);
        ComPtr<ID3D11Texture2D> bb;
        if (SUCCEEDED(r.As(&bb))) {
            D3D11_TEXTURE2D_DESC d;
            bb->GetDesc(&d);
            std::vector<uint8_t> px;
            if (ReadBack(bb.Get(), d.Width, d.Height, px)) {
                if (FILE* f = _wfopen((cap_dir_ / "shown.bmp").c_str(), L"wb")) {
                    BITMAPFILEHEADER fh{0x4D42, DWORD(sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER) + px.size()), 0, 0,
                                        DWORD(sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER))};
                    BITMAPINFOHEADER ih{sizeof(ih), LONG(d.Width), -LONG(d.Height), 1, 32, BI_RGB};
                    std::fwrite(&fh, sizeof(fh), 1, f);
                    std::fwrite(&ih, sizeof(ih), 1, f);
                    std::fwrite(px.data(), px.size(), 1, f);
                    std::fclose(f);
                }
            }
        }
    }
    RenderUi();
    binds_ = {};
}

void D3D11Backend::ReleaseOldTextures() {
    constexpr uint64_t kSweepEvery = 60;    // presents between sweeps
    constexpr size_t kTexturesKept = 2048;  // no sweep below this many
    constexpr uint64_t kIdleFrames = 600;
    // textures unused for ten seconds go, levels stream theirs in and out
    if (presents_ % kSweepEvery != 0 || textures_.size() <= kTexturesKept) return;
    for (auto it = textures_.begin(); it != textures_.end();) {
        if (it->second.frame + kIdleFrames < presents_) {
            it = textures_.erase(it);
        } else {
            ++it;
        }
    }
    binds_.views = false;
}

void D3D11Backend::CountFps() {
    fps_n_++;
    auto now = std::chrono::steady_clock::now();
    double el = std::chrono::duration<double>(now - fps_t_).count();
    if (el >= 0.5) {
        fps_ = fps_n_ / el;
        fps_n_ = 0;
        fps_t_ = now;
    }
}

void LogPerf() {
    static PerfClock::time_point perf_start = PerfClock::now();
    static uint64_t perf_frames = 0;
    perf_frames++;
    double el = PerfMs(perf_start);
    if (el < 1000.0) return;
    Perf& p = g_perf;
    double n = double(perf_frames);
    double host = p.draw + p.clear + p.copy + p.present + p.sync;
    LOGR("perf: %.1f fps %.2f ms/frame | host %.2f (draw %.2f: assemble %.2f bind %.2f [check %.2f, upload %.2f] "
         "compile %.2f; clear %.2f copy %.2f sync %.2f present %.2f [swap %.2f]) other %.2f",
         n * 1000.0 / el, el / n, host / n, p.draw / n, p.assemble / n, p.bind / n, p.sig / n, p.texup / n,
         p.compile / n, p.clear / n, p.copy / n, p.sync / n, p.present / n, p.swap / n, (el - host) / n);
    LOGR("perf: title thread per frame: recording %.2f ms, waiting %.2f ms (%.1f waits) | read-backs waited for: "
         "%.1f lock, %.1f NOOVERWRITE",
         g_perf_capture_ns.exchange(0) / n / 1e6, g_perf_wait_ns.exchange(0) / n / 1e6, g_perf_waits.exchange(0) / n,
         g_perf_sync_block.exchange(0) / n, g_perf_sync_late.exchange(0) / n);
    LOGR("perf: per frame %.0f draws (%.0f raw) %.0fk verts %.1f MB upload %.1f overflow | %.1f tex uploads %.2f MB, "
         "%.1f new tex, %.1f new targets, %.1f target uploads, %.1f shrinks, %.1f read-backs %.1f late | %llu shaders "
         "%llu pipelines this second",
         p.draws / n, p.raw / n, p.verts / n / 1000.0, p.upload / n / 1048576.0, p.overflow / n, p.texups / n,
         p.texup_bytes / n / 1048576.0, p.newtex / n, p.targets / n, p.rtups / n, p.shrinks / n, p.syncs / n,
         p.lates / n, (unsigned long long)p.shaders, (unsigned long long)p.psos);
    g_perf = Perf{};
    perf_start = PerfClock::now();
    perf_frames = 0;
}

#ifdef HR_TESTING
// Debug clip (testing builds): the last 3 seconds of frames, 960 wide, kept on the GPU and written to logs\clipN\ as
// BMPs when Delete is pressed (or logs\clip.now appears, for scripted tests), with frames.txt naming each frame's
// number, the one g_clip_frame gives the logs
namespace {
constexpr int kClip = 180;
constexpr int kClipBmpHeader = 54;
struct Clip {
    ComPtr<ID3D11Texture2D> tex[kClip];
    uint32_t frame[kClip] = {};
    double when[kClip] = {};
    uint32_t w = 0, h = 0, next = 0, count = 0;
    bool held = false;
} g_clip;
auto g_clip_t0 = std::chrono::steady_clock::now();
}  // namespace

void D3D11Backend::ClipStep(Target* t) {
    gpu::g_clip_frame.fetch_add(1);
    if (!t || !t->res || !t->gw || !t->gh) return;
    uint32_t w = 960, h = 960 * t->gh / t->gw;
    if (w != g_clip.w || h != g_clip.h) {
        for (auto& x : g_clip.tex) x.Reset();
        g_clip.w = w;
        g_clip.h = h;
        g_clip.next = g_clip.count = 0;
    }
    uint32_t k = g_clip.next;
    ComPtr<ID3D11Texture2D> d = Shrink(t->res.Get(), t->depth ? kDepthRead : t->fmt, w, h,
                                       {.into = g_clip.tex[k].Get(), .mul = t->depth ? 1.f : t->range});
    if (!d) return;
    g_clip.tex[k] = d;
    g_clip.frame[k] = gpu::g_clip_frame.load();
    g_clip.when[k] = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_clip_t0).count();
    g_clip.next = (k + 1) % kClip;
    if (g_clip.count < kClip) g_clip.count++;
    bool down = (GetAsyncKeyState(VK_DELETE) & 0x8000) != 0;
    if (g_clip.frame[k] % 30 == 0 && std::filesystem::exists("logs/clip.now")) {
        std::error_code e;
        std::filesystem::remove("logs/clip.now", e);
        down = true;
        g_clip.held = false;
    }
    bool press = down && !g_clip.held;
    g_clip.held = down;
    if (!press) return;
    std::filesystem::path dir;
    for (int i = 1; i < 1000; i++) {
        dir = std::filesystem::path("logs") / ("clip" + std::to_string(i));
        if (!std::filesystem::exists(dir)) break;
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    LOGR("clip: saving %u frames to %s (frames %u..%u)", g_clip.count, dir.string().c_str(),
         g_clip.frame[(g_clip.next + kClip - g_clip.count) % kClip], g_clip.frame[k]);
    FILE* list = _wfopen((dir / "frames.txt").c_str(), L"w");
    std::vector<uint8_t> px;
    for (uint32_t i = 0; i < g_clip.count; i++) {
        uint32_t s = (g_clip.next + kClip - g_clip.count + i) % kClip;
        if (!g_clip.tex[s] || !ReadBack(g_clip.tex[s].Get(), w, h, px)) continue;
        char name[64];
        snprintf(name, sizeof name, "f%03u_%u.bmp", i, g_clip.frame[s]);
        if (list) fprintf(list, "%s frame %u time %.3f\n", name, g_clip.frame[s], g_clip.when[s]);
        FILE* f = _wfopen((dir / name).c_str(), L"wb");
        if (!f) continue;
        uint8_t hd[kClipBmpHeader] = {'B', 'M'};
        auto put = [&](int o, uint32_t v) { std::memcpy(hd + o, &v, 4); };
        put(2, kClipBmpHeader + uint32_t(px.size()));
        put(10, kClipBmpHeader);
        put(14, 40);
        put(18, w);
        put(22, uint32_t(-int32_t(h)));
        hd[26] = 1;
        hd[28] = 32;
        put(34, uint32_t(px.size()));
        fwrite(hd, 1, kClipBmpHeader, f);
        fwrite(px.data(), 1, px.size(), f);
        fclose(f);
    }
    if (list) fclose(list);
    LOGR("clip: saved %s", dir.string().c_str());
}
#endif  // HR_TESTING

void D3D11Backend::Present(const Surface& front) {
    PerfScope perf_present{g_perf.present};
    if (cap_) {
        FinishCapture(front);
    } else if (g_capture.exchange(false) && CaptureOn()) {
        StartCapture();
    }
    ResizeSwap();
    Target* t = EnsureTarget(front, false);
    if (t && LatchCpuWrite(*t)) UploadTarget(*t, front);
    if (t) Resolve(*t);
#ifdef HR_TESTING
    ClipStep(t);
#endif
    if (ramp_dirty_) UploadGammaRamp();
    DrawFrame(t);
    DeliverReports();
    bool vsync = app::Get().vsync;
    {
        PerfScope perf_swap{g_perf.swap};
        swap_->Present(vsync ? 1 : 0, !vsync && tearing_ ? DXGI_PRESENT_ALLOW_TEARING : 0);
    }
    // the flip model unbinds the back buffer
    bound_rt_ = bound_ds_ = nullptr;
    binds_ = {};
    {
        D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT, 0};
        ComPtr<ID3D11Query> q;
        if (SUCCEEDED(dev_->CreateQuery(&qd, &q))) ctx_->End(q.Get());
        std::lock_guard lock(present_lock_);
        present_query_[presents_ % (kFrames + 1)] = q;
    }
    presents_++;
    presents_seen_.store(presents_);
    frame_++;
    overflow_.clear();
    ReleaseOldTextures();
    CountFps();
    if (diag::Perf()) LogPerf();
    ApplySettings();
}

// the slot is not reused before the caller's wait: the title runs at most one present ahead
void D3D11Backend::WaitGpuFrame(uint64_t n) {
    ComPtr<ID3D11Query> q;
    {
        std::lock_guard lock(present_lock_);
        q = present_query_[n % (kFrames + 1)];
    }
    if (!q) return;
    BOOL done = FALSE;
    while (ctx_->GetData(q.Get(), &done, sizeof(done), 0) == S_FALSE) {
#ifdef __ANDROID__
        std::this_thread::sleep_for(std::chrono::microseconds(200));  // a core kept busy here costs battery
#else
        std::this_thread::yield();
#endif
    }
}

void D3D11Backend::ApplySettings() {
    if (texturedumper::Update()) {
        pack_textures_.clear();
        for (auto& [k, tx] : textures_) tx.swap = nullptr;
    }
    float want = app::RenderScale(guest_h_);
    float want_wide = app::WideFactor();
    bool remake = ext_ && ext_->Settings();
    if (std::fabs(want - scale_) > 1e-4f || std::fabs(want_wide - wide_) > 1e-4f || remake) {
        wide_ = want_wide;
        ctx_->OMSetRenderTargets(0, nullptr, nullptr);
        targets_.clear();
        late_.clear();
        scale_ = want;
        if (ext_) ext_->Reset(*this);
        bound_rt_ = bound_ds_ = nullptr;
        binds_ = {};
    }
}

// the target resolved, then shrunk with o when it is not guest sized BGRA; res null on failure
D3D11Backend::CopySource D3D11Backend::PrepareCopySource(Target& t, const ShrinkOptions& o) {
    Resolve(t);
    CopySource out{t.res.Get(), nullptr};
    if (t.w != t.gw || t.h != t.gh || t.fmt != kBgra) {
        out.down = Shrink(t.res.Get(), t.fmt, t.gw, t.gh, o);
        out.res = out.down.Get();
    }
    return out;
}

// long unused: the title freed it and other data is at this address now
bool D3D11Backend::TargetStale(uint32_t data) const {
    auto it = target_used_.find(data);
    uint64_t used = it == target_used_.end() ? 0 : it->second;
    return frame_ - used > kStaleFrames;
}

// the CPU reads a surface the GPU drew: bring the pixels back
void D3D11Backend::Sync(uint32_t data, uint32_t) {
    auto it = targets_.find(TargetMapKey(data, false));
    if (it == targets_.end() || !it->second.drawn || TargetStale(data)) return;
    PerfScope perf_sync{g_perf.sync};
    g_perf.syncs++;
    if (diag::Perf()) {
        LOG_FIRST(16, "perf: read-back of %08X (%ux%u guest, %ux%u host)", data, it->second.gw, it->second.gh,
                  it->second.w, it->second.h);
    }
    Target& t = it->second;
    CopySource src = PrepareCopySource(t, {});
    if (!src.res) return;
    std::vector<uint8_t> px;
    if (!ReadBack(src.res, t.gw, t.gh, px)) return;
    // color targets are 32 bit linear in guest memory, the pitch rounds to 64 bytes
    uint32_t pitch = GuestPitch(t.gw);
    uint8_t* guest = static_cast<uint8_t*>(kernel::HostPtr(data));
    for (uint32_t y = 0; y < t.gh; y++) std::memcpy(guest + size_t(y) * pitch, &px[size_t(y) * t.gw * 4], t.gw * 4);
    t.read = std::move(px);
    t.drawn = false;
    t.sig = MemSig(t.data, t.bytes);
}

// A NOOVERWRITE lock: the console reads whatever the GPU has finished, so a surface locked every frame gets the newest
// finished copy (a frame or two old) and the CPU never waits on the GPU; one locked now and then still waits in Sync
void D3D11Backend::SyncLate(uint32_t data) {
    if (!DeliverLate(data)) Sync(data, 0);
    RecordLate(data);
}

// any thread: the context is multithread protected
bool D3D11Backend::DeliverLate(uint32_t data) {
    std::lock_guard lock(late_lock_);
    auto it = late_.find(data);
    if (it == late_.end()) return false;
    Late& l = it->second;
    uint64_t now = presents_seen_.load();
    // newest first; the first that maps without waiting is the newest finished copy
    int order[kFrames];
    for (int i = 0; i < kFrames; i++) order[i] = i;
    std::sort(order, order + kFrames, [&](int a, int b) { return l.seq[a] > l.seq[b]; });
    for (int i : order) {
        if (!l.seq[i] || !l.rb[i] || now - l.frame[i] > uint64_t(kFrames) + 1) continue;
        D3D11_MAPPED_SUBRESOURCE m;
        HRESULT hr = ctx_->Map(l.rb[i].Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING) continue;
        if (FAILED(hr)) return false;
        if (l.seq[i] > l.delivered) {
            uint32_t pitch = GuestPitch(l.gw);
            uint8_t* dst = static_cast<uint8_t*>(kernel::HostPtr(data));
            const uint8_t* p = static_cast<const uint8_t*>(m.pData);
            for (uint32_t y = 0; y < l.gh; y++) std::memcpy(dst + size_t(y) * pitch, p + size_t(y) * m.RowPitch, l.gw * 4);
            l.delivered = l.seq[i];
        }
        ctx_->Unmap(l.rb[i].Get(), 0);
        return true;
    }
    if (diag::Perf()) LOG_FIRST(16, "perf: late %08X nothing finished", data);
    return false;
}

void D3D11Backend::RecordLate(uint32_t data) {
    auto it = targets_.find(TargetMapKey(data, false));
    if (it == targets_.end() || TargetStale(data)) return;
    Target& t = it->second;
    PerfScope perf_sync{g_perf.sync};
    g_perf.lates++;
    // what DeliverLate or Sync left in guest memory is no CPU write to upload back
    t.sig = MemSig(t.data, t.bytes);
    t.read.clear();
    std::lock_guard lock(late_lock_);
    Late& l = late_[data];
    if (l.gw != t.gw || l.gh != t.gh) {
        if (diag::Perf()) LOG_FIRST(16, "perf: late %08X ring reset, %ux%u -> %ux%u", data, l.gw, l.gh, t.gw, t.gh);
        l = Late{};
        l.gw = t.gw;
        l.gh = t.gh;
    }
    uint32_t slot = l.next;
    // a copy for a later lock, unless the GPU is a whole ring behind
    if (l.seq[slot] && l.rb[slot]) {
        D3D11_MAPPED_SUBRESOURCE m;
        if (ctx_->Map(l.rb[slot].Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m) == DXGI_ERROR_WAS_STILL_DRAWING) {
            return;
        }
        ctx_->Unmap(l.rb[slot].Get(), 0);
    }
    ShrinkOptions reuse{.into = l.down.Get()};
    CopySource src = PrepareCopySource(t, reuse);
    if (src.down) l.down = src.down;
    if (!src.res) return;
    if (!l.rb[slot]) {
        D3D11_TEXTURE2D_DESC td = Texture2DDesc(kBgra, t.gw, t.gh, 0);
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(dev_->CreateTexture2D(&td, nullptr, &l.rb[slot]))) return;
    }
    ctx_->CopyResource(l.rb[slot].Get(), src.res);
    l.seq[slot] = ++late_seq_;
    l.frame[slot] = presents_;
    l.next = (slot + 1) % kFrames;
}

// filters src into a w x h BGRA texture (o.into when given)
ComPtr<ID3D11Texture2D> D3D11Backend::Shrink(ID3D11Texture2D* src, DXGI_FORMAT fmt, uint32_t w, uint32_t h,
                                             const ShrinkOptions& o) {
    g_perf.shrinks++;
    ComPtr<ID3D11Texture2D> down = o.into;
    if (!down) {
        D3D11_TEXTURE2D_DESC td = Texture2DDesc(kBgra, w, h, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
        if (FAILED(dev_->CreateTexture2D(&td, nullptr, &down))) return nullptr;
    }
    ComPtr<ID3D11RenderTargetView> rtv;
    if (FAILED(dev_->CreateRenderTargetView(down.Get(), nullptr, &rtv))) return nullptr;
    SetBlitTarget(rtv.Get(), w, h);
    float uv[4] = {0, 0, 1, 1};
    Blit(src, fmt, uv, {.alpha = true, .taps = o.taps, .mul = o.mul});
    return down;
}

// a BGRA texture to the CPU, rows packed; waits for the GPU
bool D3D11Backend::ReadBack(ID3D11Texture2D* res, uint32_t w, uint32_t h, std::vector<uint8_t>& out) {
    D3D11_TEXTURE2D_DESC td;
    res->GetDesc(&td);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    td.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> rb;
    if (FAILED(dev_->CreateTexture2D(&td, nullptr, &rb))) return false;
    ctx_->CopyResource(rb.Get(), res);
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx_->Map(rb.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    out.resize(size_t(w) * h * 4);
    const uint8_t* p = static_cast<const uint8_t*>(m.pData);
    for (uint32_t y = 0; y < h; y++) std::memcpy(&out[size_t(y) * w * 4], p + size_t(y) * m.RowPitch, w * 4);
    ctx_->Unmap(rb.Get(), 0);
    return true;
}

// BMP file and info header: byte offsets of the fields CapSave writes
constexpr int kBmpHeaderBytes = 54;

void D3D11Backend::CapSave(const CapImage& img, const char* name) {
    ComPtr<ID3D11Texture2D> down = Shrink(img.res, img.fmt, img.w, img.h, {.mul = img.mul});
    std::vector<uint8_t> px;
    if (!down || !ReadBack(down.Get(), img.w, img.h, px)) return;
    FILE* f = _wfopen((cap_dir_ / (std::string(name) + ".bmp")).c_str(), L"wb");
    if (!f) return;
    uint8_t hd[kBmpHeaderBytes] = {'B', 'M'};  // BITMAPFILEHEADER and BITMAPINFOHEADER, top down 32 bit
    auto put = [&](int o, uint32_t v) { std::memcpy(hd + o, &v, 4); };
    put(2, kBmpHeaderBytes + uint32_t(px.size()));
    put(10, kBmpHeaderBytes);
    put(14, 40);
    put(18, img.w);
    put(22, uint32_t(-int32_t(img.h)));
    hd[26] = 1;
    hd[28] = 32;
    put(34, uint32_t(px.size()));
    fwrite(hd, 1, kBmpHeaderBytes, f);
    fwrite(px.data(), 1, px.size(), f);
    fclose(f);
}

void D3D11Backend::CapSave(Target& t, const char* name) {
    DXGI_FORMAT fmt = t.depth ? kDepthRead : t.fmt;
    float mul = t.depth ? 1 : t.range;
    CapSave({.res = t.res.Get(), .fmt = fmt, .w = t.gw, .h = t.gh, .mul = mul}, name);
}

// the frame moves to another target: save the one it leaves
void D3D11Backend::CapStep(const Surface& rt) {
    uint32_t d = rt.header ? mem::VirtualFromPhysical(rt.data) : 0;
    if (d == cap_rt_) return;
    auto it = targets_.find(TargetMapKey(cap_rt_, false));
    if (cap_rt_ && it != targets_.end()) {
        char name[32];
        snprintf(name, sizeof(name), "%04u_%08X", cap_i_, cap_rt_);
        CapSave(it->second, name);
    }
    auto z = targets_.find(TargetMapKey(cap_rt_, true));
    if (cap_rt_ && z != targets_.end()) {
        char name[32];
        snprintf(name, sizeof(name), "%04u_%08X_z", cap_i_, cap_rt_);
        CapSave(z->second, name);
    }
    cap_rt_ = d;
}

void D3D11Backend::Capture(Target& t, const char* tag, float mul) {
    if (!cap_) return;
    char name[32];
    snprintf(name, sizeof(name), "%04u_%s_%08X", cap_i_, tag, t.data);
    CapSave({.res = t.res.Get(), .fmt = t.fmt, .w = t.gw, .h = t.gh, .mul = mul}, name);
}

void D3D11Backend::SetGamma(const uint8_t* ramp) {
    std::memcpy(ramp_, ramp, sizeof(ramp_));
    ramp_dirty_ = true;
}

}  // namespace

std::unique_ptr<Backend> CreateBackend() { return std::make_unique<D3D11Backend>(); }

}  // namespace gpu

namespace gpu {
// backend.h
bool ShaderBuildStatus(int* done, int* total) { return BuildStatusNow(done, total); }

int BuildOnlineKeys() {
    D3D11Backend* b = g_live;
    return b ? b->BuildOnlineKeys() : -1;
}

ShaderStats TakeShaderStats() {
    ShaderStats st;
    st.waited = g_shader_stats.waited.exchange(0);
    st.wait_ms = uint32_t(g_shader_stats.wait_us.exchange(0) / 1000);
    st.built = g_shader_stats.built.exchange(0);
    st.skipped = g_shader_stats.skipped.exchange(0);
    return st;
}

std::vector<std::string> SharedShaderKeys(size_t from, std::string* layout) {
    if (layout) *layout = "HRSHKEY1 " + std::to_string(sizeof(PixelKey)) + " " + std::to_string(sizeof(FixedKey));
    std::lock_guard lock(g_share_mu);
    if (from >= g_share.size()) return {};
    return {g_share.begin() + ptrdiff_t(from), g_share.end()};
}
}  // namespace gpu
