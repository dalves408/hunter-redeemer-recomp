// SMAA 1x anti-aliasing on the presented frame, the Ultra preset (edge threshold 0.05, 32 search steps, 16 diagonal
// steps, corner rounding 25). A C++ port of AutoModellista's am_smaa.c: SMAA (Jimenez et al., external/smaa, MIT
// licence) in its three passes, colour edge detection, blending weights (with the precomputed area and search
// textures) and neighbourhood blending. It runs once a present on the frame at the size it was drawn (render scale
// included), before it is scaled to the window; the game's own reads of its frames see the unfiltered frame, as on
// the Xbox. The shaders compile on a thread of their own at first use: frames show unfiltered until they are ready
// (about a second), so a present never waits.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <string>
#include <thread>

#include "gpu/smaa.h"
#include "gpu/hlsl.h"

#include "core/log.h"
#include "smaa/Textures/AreaTex.h"
#include "smaa/Textures/SearchTex.h"
#include "smaa_hlsl.h"  // kSmaaHlsl: external/smaa/SMAA.hlsl, written by XbeRecomp.cmake

using Microsoft::WRL::ComPtr;

namespace gpu {

namespace {

// What SMAA.hlsl needs from us (SMAA_CUSTOM_SL: registers of our own, so the passes' bindings do not depend on which
// samplers each uses), and the three passes' entry points around its functions
const char kPrefix[] =
    "#define SMAA_PRESET_ULTRA 1\n"
    "cbuffer SmaaCB : register(b0) { float4 SMAA_RT_METRICS; };\n"
    "SamplerState LinearSampler : register(s0);\n"
    "SamplerState PointSampler : register(s1);\n"
    "#define SMAA_CUSTOM_SL 1\n"
    "#define SMAATexture2D(tex) Texture2D tex\n"
    "#define SMAATexturePass2D(tex) tex\n"
    "#define SMAASampleLevelZero(tex, coord) tex.SampleLevel(LinearSampler, coord, 0)\n"
    "#define SMAASampleLevelZeroPoint(tex, coord) tex.SampleLevel(PointSampler, coord, 0)\n"
    "#define SMAASampleLevelZeroOffset(tex, coord, offset) tex.SampleLevel(LinearSampler, coord, 0, offset)\n"
    "#define SMAASample(tex, coord) tex.Sample(LinearSampler, coord)\n"
    "#define SMAASamplePoint(tex, coord) tex.Sample(PointSampler, coord)\n"
    "#define SMAASampleOffset(tex, coord, offset) tex.Sample(LinearSampler, coord, offset)\n"
    "#define SMAA_FLATTEN [flatten]\n"
    "#define SMAA_BRANCH [branch]\n"
    "#define SMAAGather(tex, coord) tex.Gather(LinearSampler, coord, 0)\n";

const char kPasses[] =
    "\n"
    "Texture2D t0 : register(t0);\n"
    "Texture2D t1 : register(t1);\n"
    "Texture2D t2 : register(t2);\n"
    "void fs_tri(uint id, out float4 pos, out float2 uv) {\n"
    "  uv = float2((id << 1) & 2, id & 2);\n"
    "  pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); }\n"
    "struct VE { float4 pos : SV_Position; float2 uv : TEXCOORD0;\n"
    "            float4 o0 : TEXCOORD1; float4 o1 : TEXCOORD2; float4 o2 : TEXCOORD3; };\n"
    "VE edge_vs(uint id : SV_VertexID) {\n"
    "  VE o; float4 off[3]; fs_tri(id, o.pos, o.uv);\n"
    "  SMAAEdgeDetectionVS(o.uv, off); o.o0 = off[0]; o.o1 = off[1]; o.o2 = off[2]; return o; }\n"
    "float2 edge_ps(VE i) : SV_Target {\n"
    "  float4 off[3] = { i.o0, i.o1, i.o2 };\n"
    "  return SMAAColorEdgeDetectionPS(i.uv, off, t0); }\n"
    "struct VB { float4 pos : SV_Position; float2 uv : TEXCOORD0; float2 pix : TEXCOORD1;\n"
    "            float4 o0 : TEXCOORD2; float4 o1 : TEXCOORD3; float4 o2 : TEXCOORD4; };\n"
    "VB blend_vs(uint id : SV_VertexID) {\n"
    "  VB o; float4 off[3]; fs_tri(id, o.pos, o.uv);\n"
    "  SMAABlendingWeightCalculationVS(o.uv, o.pix, off); o.o0 = off[0]; o.o1 = off[1]; o.o2 = off[2]; return o; }\n"
    "float4 blend_ps(VB i) : SV_Target {\n"
    "  float4 off[3] = { i.o0, i.o1, i.o2 };\n"
    "  return SMAABlendingWeightCalculationPS(i.uv, i.pix, off, t0, t1, t2, float4(0, 0, 0, 0)); }\n"
    "struct VN { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 o : TEXCOORD1; };\n"
    "VN neigh_vs(uint id : SV_VertexID) {\n"
    "  VN o; fs_tri(id, o.pos, o.uv); SMAANeighborhoodBlendingVS(o.uv, o.o); return o; }\n"
    "float4 neigh_ps(VN i) : SV_Target {\n"
    "  return float4(SMAANeighborhoodBlendingPS(i.uv, i.o, t0, t1).rgb, 1); }\n";

enum { kEdge, kBlend, kNeigh, kPasses_ };
const char* const kVsEntry[kPasses_] = {"edge_vs", "blend_vs", "neigh_vs"};
const char* const kPsEntry[kPasses_] = {"edge_ps", "blend_ps", "neigh_ps"};

enum State : int { kNotStarted, kCompiling, kReady, kFailed };

struct Smaa {
    ID3D11Device* dev = nullptr;
    std::atomic<int> state{kNotStarted};
    ComPtr<ID3D11VertexShader> vs[kPasses_];
    ComPtr<ID3D11PixelShader> ps[kPasses_];
    ComPtr<ID3D11Buffer> cb;
    ComPtr<ID3D11SamplerState> linear, point;
    ComPtr<ID3D11RasterizerState> rs;
    ComPtr<ID3D11BlendState> bs;
    ComPtr<ID3D11DepthStencilState> dss;
    ComPtr<ID3D11ShaderResourceView> area, search;
    // per frame size: edges (RG8), weights (RGBA8), the result (BGRA8)
    UINT w = 0, h = 0;
    ComPtr<ID3D11Texture2D> tex[3];
    ComPtr<ID3D11RenderTargetView> rtv[3];
    ComPtr<ID3D11ShaderResourceView> srv[3];
};
Smaa g;

ComPtr<ID3D11ShaderResourceView> Lut(const void* bytes, UINT w, UINT h, UINT pitch, DXGI_FORMAT f) {
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = f;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd{bytes, pitch, 0};
    ComPtr<ID3D11Texture2D> t;
    ComPtr<ID3D11ShaderResourceView> v;
    if (SUCCEEDED(g.dev->CreateTexture2D(&td, &sd, &t))) g.dev->CreateShaderResourceView(t.Get(), nullptr, &v);
    return v;
}

void Compile() {
    auto start = std::chrono::steady_clock::now();
    std::string src = std::string(kPrefix) + kSmaaHlsl + kPasses;
    bool ok = true;
    for (int i = 0; i < kPasses_ && ok; i++) {
        for (int stage = 0; stage < 2 && ok; stage++) {
            ComPtr<ID3DBlob> code, err;
            const char* entry = stage ? kPsEntry[i] : kVsEntry[i];
            HRESULT hr = hlsl::Compile(src.data(), src.size(), "SMAA.hlsl", entry,
                                    stage ? "ps_5_0" : "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, &code, &err);
            if (FAILED(hr)) {
                LOGE("smaa: %s did not compile: %s", entry, err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
                ok = false;
            } else if (stage) {
                ok = SUCCEEDED(g.dev->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g.ps[i]));
            } else {
                ok = SUCCEEDED(g.dev->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g.vs[i]));
            }
        }
    }
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    LOGR("SMAA Ultra shaders %s (%.0f ms)", ok ? "ready" : "failed, frames stay unfiltered", ms);
    g.state = ok ? kReady : kFailed;
}

bool Start(ID3D11Device* dev) {
    g.dev = dev;
    g.area = Lut(areaTexBytes, AREATEX_WIDTH, AREATEX_HEIGHT, AREATEX_PITCH, DXGI_FORMAT_R8G8_UNORM);
    g.search = Lut(searchTexBytes, SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, SEARCHTEX_PITCH, DXGI_FORMAT_R8_UNORM);
    D3D11_BUFFER_DESC bd{16, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
    dev->CreateBuffer(&bd, nullptr, &g.cb);
    D3D11_SAMPLER_DESC sm{};
    sm.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sm.AddressU = sm.AddressV = sm.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sm.MaxAnisotropy = 1;
    sm.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sm.MaxLOD = D3D11_FLOAT32_MAX;
    dev->CreateSamplerState(&sm, &g.linear);
    sm.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    dev->CreateSamplerState(&sm, &g.point);
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    dev->CreateRasterizerState(&rd, &g.rs);
    D3D11_BLEND_DESC bld{};
    bld.RenderTarget[0].SrcBlend = bld.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bld.RenderTarget[0].DestBlend = bld.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    bld.RenderTarget[0].BlendOp = bld.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bld.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    dev->CreateBlendState(&bld, &g.bs);
    D3D11_DEPTH_STENCIL_DESC dd{};
    dev->CreateDepthStencilState(&dd, &g.dss);
    if (!g.area || !g.search || !g.cb || !g.linear || !g.point || !g.rs || !g.bs || !g.dss) return false;
    std::thread(Compile).detach();
    return true;
}

bool TargetsFor(UINT w, UINT h) {
    static const DXGI_FORMAT kFmt[3] = {DXGI_FORMAT_R8G8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM,
                                        DXGI_FORMAT_B8G8R8A8_UNORM};
    if (w == g.w && h == g.h && g.tex[0]) return true;
    for (int i = 0; i < 3; i++) {
        g.srv[i].Reset();
        g.rtv[i].Reset();
        g.tex[i].Reset();
    }
    g.w = g.h = 0;
    for (int i = 0; i < 3; i++) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = kFmt[i];
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(g.dev->CreateTexture2D(&td, nullptr, &g.tex[i])) ||
            FAILED(g.dev->CreateRenderTargetView(g.tex[i].Get(), nullptr, &g.rtv[i])) ||
            FAILED(g.dev->CreateShaderResourceView(g.tex[i].Get(), nullptr, &g.srv[i]))) {
            return false;
        }
    }
    g.w = w;
    g.h = h;
    return true;
}

void Pass(ID3D11DeviceContext* ctx, int p, ID3D11ShaderResourceView* const* srv, UINT n) {
    ID3D11ShaderResourceView* none[3] = {};
    ID3D11RenderTargetView* rt = g.rtv[p].Get();
    ctx->OMSetRenderTargets(1, &rt, nullptr);
    ctx->VSSetShader(g.vs[p].Get(), nullptr, 0);
    ctx->PSSetShader(g.ps[p].Get(), nullptr, 0);
    ctx->PSSetShaderResources(0, n, srv);
    ctx->Draw(3, 0);
    ctx->PSSetShaderResources(0, 3, none);
}

}  // namespace

ID3D11ShaderResourceView* SmaaApply(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* color,
                                    UINT w, UINT h, bool on) {
    if (!on || !color || !w || !h) return nullptr;
    if (g.state == kNotStarted) {
        g.state = kCompiling;
        if (!Start(dev)) {
            LOGE("smaa: could not be set up, frames stay unfiltered");
            g.state = kFailed;
        }
    }
    if (g.state != kReady || !TargetsFor(w, h)) return nullptr;

    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ctx->Map(g.cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        float k[4] = {1.0f / float(w), 1.0f / float(h), float(w), float(h)};
        std::memcpy(m.pData, k, sizeof(k));
        ctx->Unmap(g.cb.Get(), 0);
    }
    D3D11_VIEWPORT vp{0, 0, float(w), float(h), 0, 1};
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(g.rs.Get());
    ctx->OMSetBlendState(g.bs.Get(), nullptr, 0xFFFFFFFF);
    ctx->OMSetDepthStencilState(g.dss.Get(), 0);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->GSSetShader(nullptr, nullptr, 0);
    ID3D11Buffer* cb = g.cb.Get();
    ctx->VSSetConstantBuffers(0, 1, &cb);
    ctx->PSSetConstantBuffers(0, 1, &cb);
    ID3D11SamplerState* smp[2] = {g.linear.Get(), g.point.Get()};
    ctx->PSSetSamplers(0, 2, smp);
    // the edge pass discards pixels with no edge, the weight pass those the edges skip: both start each frame clear
    const float zero[4] = {};
    ctx->ClearRenderTargetView(g.rtv[kEdge].Get(), zero);
    ctx->ClearRenderTargetView(g.rtv[kBlend].Get(), zero);
    ID3D11ShaderResourceView* e[1] = {color};
    Pass(ctx, kEdge, e, 1);
    ID3D11ShaderResourceView* b[3] = {g.srv[kEdge].Get(), g.area.Get(), g.search.Get()};
    Pass(ctx, kBlend, b, 3);
    ID3D11ShaderResourceView* n[2] = {color, g.srv[kBlend].Get()};
    Pass(ctx, kNeigh, n, 2);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    return g.srv[kNeigh].Get();
}

}  // namespace gpu
