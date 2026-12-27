// Linux and Android: the part of D3D11 and DXGI the renderer uses, declared under Microsoft's names so gpu/d3d11.cpp,
// gpu/smaa.cpp and imgui's D3D11 backend compile unchanged. posix/d3d11_vk.cpp implements it on Vulkan 1.1 and
// posix/hlsl_spirv.cpp compiles the shaders. One colour target, no compute or tessellation: what is missing here the
// game does not use.
#pragma once
#include "win_types.h"

#define D3D11_SDK_VERSION 7
#define D3DCOMPILER_DLL_A "d3dcompiler"
#define D3D11_FLOAT32_MAX 3.402823466e+38f
#define D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE 16
#define D3DCOMPILE_OPTIMIZATION_LEVEL1 0
#define D3DCOMPILE_OPTIMIZATION_LEVEL3 (1 << 15)
constexpr HRESULT DXGI_ERROR_WAS_STILL_DRAWING = HRESULT(0x887A000A);

enum DXGI_FORMAT : uint32_t {
    DXGI_FORMAT_UNKNOWN = 0,
    DXGI_FORMAT_R32G32B32A32_FLOAT = 2,
    DXGI_FORMAT_R32G32B32_FLOAT = 6,
    DXGI_FORMAT_R16G16B16A16_FLOAT = 10,
    DXGI_FORMAT_R16G16B16A16_UNORM = 11,
    DXGI_FORMAT_R16G16B16A16_SNORM = 13,
    DXGI_FORMAT_R16G16B16A16_SINT = 14,
    DXGI_FORMAT_R32G32_FLOAT = 16,
    DXGI_FORMAT_R32G8X24_TYPELESS = 19,
    DXGI_FORMAT_D32_FLOAT_S8X24_UINT = 20,
    DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS = 21,
    DXGI_FORMAT_R8G8B8A8_UNORM = 28,
    DXGI_FORMAT_R16G16_SNORM = 37,
    DXGI_FORMAT_R16G16_SINT = 38,
    DXGI_FORMAT_R32_FLOAT = 41,
    DXGI_FORMAT_R32_UINT = 42,
    DXGI_FORMAT_R8G8_UNORM = 49,
    DXGI_FORMAT_R16_FLOAT = 54,
    DXGI_FORMAT_R16_UNORM = 56,
    DXGI_FORMAT_R16_UINT = 57,
    DXGI_FORMAT_R16_SNORM = 58,
    DXGI_FORMAT_R16_SINT = 59,
    DXGI_FORMAT_R8_UNORM = 61,
    DXGI_FORMAT_BC1_UNORM = 71,
    DXGI_FORMAT_BC1_UNORM_SRGB = 72,
    DXGI_FORMAT_BC2_UNORM = 74,
    DXGI_FORMAT_BC2_UNORM_SRGB = 75,
    DXGI_FORMAT_BC3_UNORM = 77,
    DXGI_FORMAT_BC3_UNORM_SRGB = 78,
    DXGI_FORMAT_BC4_UNORM = 80,
    DXGI_FORMAT_BC4_SNORM = 81,
    DXGI_FORMAT_BC5_UNORM = 83,
    DXGI_FORMAT_BC5_SNORM = 84,
    DXGI_FORMAT_B8G8R8A8_UNORM = 87,
    DXGI_FORMAT_BC6H_UF16 = 95,
    DXGI_FORMAT_BC6H_SF16 = 96,
    DXGI_FORMAT_BC7_UNORM = 98,
    DXGI_FORMAT_BC7_UNORM_SRGB = 99,
};

enum D3D_DRIVER_TYPE { D3D_DRIVER_TYPE_UNKNOWN = 0, D3D_DRIVER_TYPE_HARDWARE = 1 };
enum D3D_FEATURE_LEVEL { D3D_FEATURE_LEVEL_11_0 = 0xb000, D3D_FEATURE_LEVEL_11_1 = 0xb100 };
enum D3D_PRIMITIVE_TOPOLOGY {
    D3D_PRIMITIVE_TOPOLOGY_UNDEFINED = 0,
    D3D_PRIMITIVE_TOPOLOGY_POINTLIST = 1,
    D3D_PRIMITIVE_TOPOLOGY_LINELIST = 2,
    D3D_PRIMITIVE_TOPOLOGY_LINESTRIP = 3,
    D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST = 4,
    D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP = 5,
};
using D3D11_PRIMITIVE_TOPOLOGY = D3D_PRIMITIVE_TOPOLOGY;
#define D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST

enum : UINT { D3D11_CREATE_DEVICE_DEBUG = 2, D3D11_CREATE_DEVICE_BGRA_SUPPORT = 0x20 };
enum D3D11_USAGE { D3D11_USAGE_DEFAULT, D3D11_USAGE_IMMUTABLE, D3D11_USAGE_DYNAMIC, D3D11_USAGE_STAGING };
enum : UINT {
    D3D11_BIND_VERTEX_BUFFER = 1,
    D3D11_BIND_INDEX_BUFFER = 2,
    D3D11_BIND_CONSTANT_BUFFER = 4,
    D3D11_BIND_SHADER_RESOURCE = 8,
    D3D11_BIND_RENDER_TARGET = 0x20,
    D3D11_BIND_DEPTH_STENCIL = 0x40,
};
enum : UINT { D3D11_CPU_ACCESS_WRITE = 0x10000, D3D11_CPU_ACCESS_READ = 0x20000 };
enum : UINT { D3D11_RESOURCE_MISC_TEXTURECUBE = 4 };
enum D3D11_MAP {
    D3D11_MAP_READ = 1,
    D3D11_MAP_WRITE = 2,
    D3D11_MAP_READ_WRITE = 3,
    D3D11_MAP_WRITE_DISCARD = 4,
    D3D11_MAP_WRITE_NO_OVERWRITE = 5,
};
enum : UINT { D3D11_MAP_FLAG_DO_NOT_WAIT = 0x100000 };
enum : UINT { D3D11_CLEAR_DEPTH = 1, D3D11_CLEAR_STENCIL = 2 };
enum : UINT { D3D11_ASYNC_GETDATA_DONOTFLUSH = 1 };
enum : UINT8 { D3D11_COLOR_WRITE_ENABLE_ALL = 15 };
enum D3D11_QUERY { D3D11_QUERY_EVENT = 0, D3D11_QUERY_OCCLUSION = 1 };
enum D3D11_INPUT_CLASSIFICATION { D3D11_INPUT_PER_VERTEX_DATA = 0 };

enum D3D11_BLEND {
    D3D11_BLEND_ZERO = 1,
    D3D11_BLEND_ONE,
    D3D11_BLEND_SRC_COLOR,
    D3D11_BLEND_INV_SRC_COLOR,
    D3D11_BLEND_SRC_ALPHA,
    D3D11_BLEND_INV_SRC_ALPHA,
    D3D11_BLEND_DEST_ALPHA,
    D3D11_BLEND_INV_DEST_ALPHA,
    D3D11_BLEND_DEST_COLOR,
    D3D11_BLEND_INV_DEST_COLOR,
    D3D11_BLEND_SRC_ALPHA_SAT,
    D3D11_BLEND_BLEND_FACTOR = 14,
    D3D11_BLEND_INV_BLEND_FACTOR,
};
enum D3D11_BLEND_OP {
    D3D11_BLEND_OP_ADD = 1,
    D3D11_BLEND_OP_SUBTRACT,
    D3D11_BLEND_OP_REV_SUBTRACT,
    D3D11_BLEND_OP_MIN,
    D3D11_BLEND_OP_MAX,
};
enum D3D11_COMPARISON_FUNC {
    D3D11_COMPARISON_NEVER = 1,
    D3D11_COMPARISON_LESS,
    D3D11_COMPARISON_EQUAL,
    D3D11_COMPARISON_LESS_EQUAL,
    D3D11_COMPARISON_GREATER,
    D3D11_COMPARISON_NOT_EQUAL,
    D3D11_COMPARISON_GREATER_EQUAL,
    D3D11_COMPARISON_ALWAYS,
};
enum D3D11_STENCIL_OP {
    D3D11_STENCIL_OP_KEEP = 1,
    D3D11_STENCIL_OP_ZERO,
    D3D11_STENCIL_OP_REPLACE,
    D3D11_STENCIL_OP_INCR_SAT,
    D3D11_STENCIL_OP_DECR_SAT,
    D3D11_STENCIL_OP_INVERT,
    D3D11_STENCIL_OP_INCR,
    D3D11_STENCIL_OP_DECR,
};
enum D3D11_TEXTURE_ADDRESS_MODE {
    D3D11_TEXTURE_ADDRESS_WRAP = 1,
    D3D11_TEXTURE_ADDRESS_MIRROR,
    D3D11_TEXTURE_ADDRESS_CLAMP,
    D3D11_TEXTURE_ADDRESS_BORDER,
};
enum D3D11_FILL_MODE { D3D11_FILL_WIREFRAME = 2, D3D11_FILL_SOLID = 3 };
enum D3D11_CULL_MODE { D3D11_CULL_NONE = 1, D3D11_CULL_FRONT, D3D11_CULL_BACK };
enum D3D11_DEPTH_WRITE_MASK { D3D11_DEPTH_WRITE_MASK_ZERO, D3D11_DEPTH_WRITE_MASK_ALL };
// bit 0 linear mip, 2 linear mag, 4 linear min, 6 anisotropic, 7 comparison
enum D3D11_FILTER : uint32_t {
    D3D11_FILTER_MIN_MAG_MIP_POINT = 0,
    D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT = 0x14,
    D3D11_FILTER_MIN_MAG_MIP_LINEAR = 0x15,
    D3D11_FILTER_ANISOTROPIC = 0x55,
    D3D11_FILTER_COMPARISON_MIN_MAG_MIP_POINT = 0x80,
    D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT = 0x94,
};
enum D3D11_SRV_DIMENSION {
    D3D11_SRV_DIMENSION_TEXTURE2D = 4,
    D3D11_SRV_DIMENSION_TEXTURE3D = 8,
    D3D11_SRV_DIMENSION_TEXTURECUBE = 9,
};
enum D3D11_DSV_DIMENSION { D3D11_DSV_DIMENSION_TEXTURE2D = 3 };

struct DXGI_SAMPLE_DESC {
    UINT Count, Quality;
};
struct D3D11_BUFFER_DESC {
    UINT ByteWidth;
    D3D11_USAGE Usage;
    UINT BindFlags, CPUAccessFlags, MiscFlags, StructureByteStride;
};
struct D3D11_TEXTURE2D_DESC {
    UINT Width, Height, MipLevels, ArraySize;
    DXGI_FORMAT Format;
    DXGI_SAMPLE_DESC SampleDesc;
    D3D11_USAGE Usage;
    UINT BindFlags, CPUAccessFlags, MiscFlags;
};
struct D3D11_TEXTURE3D_DESC {
    UINT Width, Height, Depth, MipLevels;
    DXGI_FORMAT Format;
    D3D11_USAGE Usage;
    UINT BindFlags, CPUAccessFlags, MiscFlags;
};
struct D3D11_SUBRESOURCE_DATA {
    const void* pSysMem;
    UINT SysMemPitch, SysMemSlicePitch;
};
struct D3D11_MAPPED_SUBRESOURCE {
    void* pData;
    UINT RowPitch, DepthPitch;
};
struct D3D11_BOX {
    UINT left, top, front, right, bottom, back;
};
using D3D11_RECT = RECT;
struct D3D11_VIEWPORT {
    FLOAT TopLeftX, TopLeftY, Width, Height, MinDepth, MaxDepth;
};
struct D3D11_MIPS {
    UINT MostDetailedMip, MipLevels;
};
struct D3D11_SHADER_RESOURCE_VIEW_DESC {
    DXGI_FORMAT Format;
    D3D11_SRV_DIMENSION ViewDimension;
    union {
        D3D11_MIPS Texture2D, Texture3D, TextureCube;
    };
};
struct D3D11_RENDER_TARGET_VIEW_DESC {
    DXGI_FORMAT Format;
};
struct D3D11_DEPTH_STENCIL_VIEW_DESC {
    DXGI_FORMAT Format;
    D3D11_DSV_DIMENSION ViewDimension;
    UINT Flags;
    struct {
        UINT MipSlice;
    } Texture2D;
};
struct D3D11_RENDER_TARGET_BLEND_DESC {
    BOOL BlendEnable;
    D3D11_BLEND SrcBlend, DestBlend;
    D3D11_BLEND_OP BlendOp;
    D3D11_BLEND SrcBlendAlpha, DestBlendAlpha;
    D3D11_BLEND_OP BlendOpAlpha;
    UINT8 RenderTargetWriteMask;
};
struct D3D11_BLEND_DESC {
    BOOL AlphaToCoverageEnable, IndependentBlendEnable;
    D3D11_RENDER_TARGET_BLEND_DESC RenderTarget[8];
};
struct D3D11_DEPTH_STENCILOP_DESC {
    D3D11_STENCIL_OP StencilFailOp, StencilDepthFailOp, StencilPassOp;
    D3D11_COMPARISON_FUNC StencilFunc;
};
struct D3D11_DEPTH_STENCIL_DESC {
    BOOL DepthEnable;
    D3D11_DEPTH_WRITE_MASK DepthWriteMask;
    D3D11_COMPARISON_FUNC DepthFunc;
    BOOL StencilEnable;
    UINT8 StencilReadMask, StencilWriteMask;
    D3D11_DEPTH_STENCILOP_DESC FrontFace, BackFace;
};
struct D3D11_RASTERIZER_DESC {
    D3D11_FILL_MODE FillMode;
    D3D11_CULL_MODE CullMode;
    BOOL FrontCounterClockwise;
    INT DepthBias;
    FLOAT DepthBiasClamp, SlopeScaledDepthBias;
    BOOL DepthClipEnable, ScissorEnable, MultisampleEnable, AntialiasedLineEnable;
};
struct D3D11_SAMPLER_DESC {
    D3D11_FILTER Filter;
    D3D11_TEXTURE_ADDRESS_MODE AddressU, AddressV, AddressW;
    FLOAT MipLODBias;
    UINT MaxAnisotropy;
    D3D11_COMPARISON_FUNC ComparisonFunc;
    FLOAT BorderColor[4];
    FLOAT MinLOD, MaxLOD;
};
struct D3D11_INPUT_ELEMENT_DESC {
    LPCSTR SemanticName;
    UINT SemanticIndex;
    DXGI_FORMAT Format;
    UINT InputSlot, AlignedByteOffset;
    D3D11_INPUT_CLASSIFICATION InputSlotClass;
    UINT InstanceDataStepRate;
};
struct D3D11_QUERY_DESC {
    D3D11_QUERY Query;
    UINT MiscFlags;
};
struct D3D_SHADER_MACRO {
    LPCSTR Name, Definition;
};
inline UINT D3D11CalcSubresource(UINT mip, UINT slice, UINT mips) { return mip + slice * mips; }

struct ID3DInclude;
struct ID3D11ClassInstance : IUnknown {};
struct ID3D11ClassLinkage;
struct ID3D11Device;
struct ID3D11HullShader;
struct ID3D11DomainShader;
struct ID3D11ComputeShader;

struct ID3DBlob : IUnknown {
    virtual void* GetBufferPointer() = 0;
    virtual SIZE_T GetBufferSize() = 0;
};
struct ID3D11DeviceChild : IUnknown {
    virtual void GetDevice(ID3D11Device** out) = 0;
};
namespace d3dvk {
struct Resource;
}
struct ID3D11Resource : ID3D11DeviceChild {
    d3dvk::Resource* vk = nullptr;  // the implementation's
};
struct ID3D11Buffer : ID3D11Resource {
    virtual void GetDesc(D3D11_BUFFER_DESC* d) = 0;
};
struct ID3D11Texture2D : ID3D11Resource {
    virtual void GetDesc(D3D11_TEXTURE2D_DESC* d) = 0;
};
struct ID3D11Texture3D : ID3D11Resource {
    virtual void GetDesc(D3D11_TEXTURE3D_DESC* d) = 0;
};
struct ID3D11View : ID3D11DeviceChild {
    virtual void GetResource(ID3D11Resource** out) = 0;
};
struct ID3D11ShaderResourceView : ID3D11View {};
struct ID3D11RenderTargetView : ID3D11View {};
struct ID3D11DepthStencilView : ID3D11View {};
struct ID3D11VertexShader : ID3D11DeviceChild {};
struct ID3D11GeometryShader : ID3D11DeviceChild {};
struct ID3D11PixelShader : ID3D11DeviceChild {};
struct ID3D11InputLayout : ID3D11DeviceChild {};
struct ID3D11BlendState : ID3D11DeviceChild {};
struct ID3D11DepthStencilState : ID3D11DeviceChild {};
struct ID3D11RasterizerState : ID3D11DeviceChild {};
struct ID3D11SamplerState : ID3D11DeviceChild {};
struct ID3D11Query : ID3D11DeviceChild {};
struct ID3D11Multithread : IUnknown {
    virtual BOOL SetMultithreadProtected(BOOL on) = 0;
};

struct ID3D11DeviceContext : ID3D11DeviceChild {
    virtual void IASetInputLayout(ID3D11InputLayout* l) = 0;
    virtual void IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY t) = 0;
    virtual void IASetVertexBuffers(UINT first, UINT n, ID3D11Buffer* const* b, const UINT* stride, const UINT* off) = 0;
    virtual void IASetIndexBuffer(ID3D11Buffer* b, DXGI_FORMAT f, UINT off) = 0;
    virtual void VSSetShader(ID3D11VertexShader* s, ID3D11ClassInstance* const*, UINT) = 0;
    virtual void GSSetShader(ID3D11GeometryShader* s, ID3D11ClassInstance* const*, UINT) = 0;
    virtual void PSSetShader(ID3D11PixelShader* s, ID3D11ClassInstance* const*, UINT) = 0;
    void HSSetShader(ID3D11HullShader*, ID3D11ClassInstance* const*, UINT) {}
    void DSSetShader(ID3D11DomainShader*, ID3D11ClassInstance* const*, UINT) {}
    void CSSetShader(ID3D11ComputeShader*, ID3D11ClassInstance* const*, UINT) {}
    virtual void VSSetConstantBuffers(UINT first, UINT n, ID3D11Buffer* const* b) = 0;
    virtual void GSSetConstantBuffers(UINT first, UINT n, ID3D11Buffer* const* b) = 0;
    virtual void PSSetConstantBuffers(UINT first, UINT n, ID3D11Buffer* const* b) = 0;
    virtual void PSSetShaderResources(UINT first, UINT n, ID3D11ShaderResourceView* const* v) = 0;
    virtual void PSSetSamplers(UINT first, UINT n, ID3D11SamplerState* const* s) = 0;
    virtual void RSSetState(ID3D11RasterizerState* s) = 0;
    virtual void RSSetViewports(UINT n, const D3D11_VIEWPORT* v) = 0;
    virtual void RSSetScissorRects(UINT n, const D3D11_RECT* r) = 0;
    virtual void OMSetRenderTargets(UINT n, ID3D11RenderTargetView* const* rtv, ID3D11DepthStencilView* dsv) = 0;
    virtual void OMSetBlendState(ID3D11BlendState* s, const FLOAT factor[4], UINT mask) = 0;
    virtual void OMSetDepthStencilState(ID3D11DepthStencilState* s, UINT ref) = 0;

    virtual void IAGetInputLayout(ID3D11InputLayout** l) = 0;
    virtual void IAGetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY* t) = 0;
    virtual void IAGetVertexBuffers(UINT first, UINT n, ID3D11Buffer** b, UINT* stride, UINT* off) = 0;
    virtual void IAGetIndexBuffer(ID3D11Buffer** b, DXGI_FORMAT* f, UINT* off) = 0;
    virtual void VSGetShader(ID3D11VertexShader** s, ID3D11ClassInstance**, UINT* n) = 0;
    virtual void GSGetShader(ID3D11GeometryShader** s, ID3D11ClassInstance**, UINT* n) = 0;
    virtual void PSGetShader(ID3D11PixelShader** s, ID3D11ClassInstance**, UINT* n) = 0;
    virtual void VSGetConstantBuffers(UINT first, UINT n, ID3D11Buffer** b) = 0;
    virtual void PSGetShaderResources(UINT first, UINT n, ID3D11ShaderResourceView** v) = 0;
    virtual void PSGetSamplers(UINT first, UINT n, ID3D11SamplerState** s) = 0;
    virtual void RSGetState(ID3D11RasterizerState** s) = 0;
    virtual void RSGetViewports(UINT* n, D3D11_VIEWPORT* v) = 0;
    virtual void RSGetScissorRects(UINT* n, D3D11_RECT* r) = 0;
    virtual void OMGetBlendState(ID3D11BlendState** s, FLOAT factor[4], UINT* mask) = 0;
    virtual void OMGetDepthStencilState(ID3D11DepthStencilState** s, UINT* ref) = 0;

    virtual void Draw(UINT n, UINT first) = 0;
    virtual void DrawIndexed(UINT n, UINT first, INT base) = 0;
    virtual void ClearRenderTargetView(ID3D11RenderTargetView* v, const FLOAT c[4]) = 0;
    virtual void ClearDepthStencilView(ID3D11DepthStencilView* v, UINT flags, FLOAT depth, UINT8 stencil) = 0;
    virtual HRESULT Map(ID3D11Resource* r, UINT sub, D3D11_MAP mode, UINT flags, D3D11_MAPPED_SUBRESOURCE* m) = 0;
    virtual void Unmap(ID3D11Resource* r, UINT sub) = 0;
    virtual void UpdateSubresource(ID3D11Resource* r, UINT sub, const D3D11_BOX* box, const void* data, UINT pitch,
                                   UINT slice_pitch) = 0;
    virtual void CopyResource(ID3D11Resource* dst, ID3D11Resource* src) = 0;
    virtual void CopySubresourceRegion(ID3D11Resource* dst, UINT dsub, UINT x, UINT y, UINT z, ID3D11Resource* src,
                                       UINT ssub, const D3D11_BOX* box) = 0;
    virtual void Begin(ID3D11Query* q) = 0;
    virtual void End(ID3D11Query* q) = 0;
    virtual HRESULT GetData(ID3D11Query* q, void* data, UINT size, UINT flags) = 0;
    virtual void Flush() = 0;
};
struct ID3D11DeviceContext1 : ID3D11DeviceContext {
    virtual void ClearView(ID3D11View* v, const FLOAT c[4], const D3D11_RECT* r, UINT n) = 0;
};

struct ID3D11Device : IUnknown {
    virtual HRESULT CreateBuffer(const D3D11_BUFFER_DESC* d, const D3D11_SUBRESOURCE_DATA* init, ID3D11Buffer** out) = 0;
    virtual HRESULT CreateTexture2D(const D3D11_TEXTURE2D_DESC* d, const D3D11_SUBRESOURCE_DATA* init,
                                    ID3D11Texture2D** out) = 0;
    virtual HRESULT CreateTexture3D(const D3D11_TEXTURE3D_DESC* d, const D3D11_SUBRESOURCE_DATA* init,
                                    ID3D11Texture3D** out) = 0;
    virtual HRESULT CreateShaderResourceView(ID3D11Resource* r, const D3D11_SHADER_RESOURCE_VIEW_DESC* d,
                                             ID3D11ShaderResourceView** out) = 0;
    virtual HRESULT CreateRenderTargetView(ID3D11Resource* r, const D3D11_RENDER_TARGET_VIEW_DESC* d,
                                           ID3D11RenderTargetView** out) = 0;
    virtual HRESULT CreateDepthStencilView(ID3D11Resource* r, const D3D11_DEPTH_STENCIL_VIEW_DESC* d,
                                           ID3D11DepthStencilView** out) = 0;
    virtual HRESULT CreateVertexShader(const void* code, SIZE_T n, ID3D11ClassLinkage*, ID3D11VertexShader** out) = 0;
    virtual HRESULT CreateGeometryShader(const void* code, SIZE_T n, ID3D11ClassLinkage*, ID3D11GeometryShader** out) = 0;
    virtual HRESULT CreatePixelShader(const void* code, SIZE_T n, ID3D11ClassLinkage*, ID3D11PixelShader** out) = 0;
    virtual HRESULT CreateInputLayout(const D3D11_INPUT_ELEMENT_DESC* e, UINT n, const void* code, SIZE_T size,
                                      ID3D11InputLayout** out) = 0;
    virtual HRESULT CreateBlendState(const D3D11_BLEND_DESC* d, ID3D11BlendState** out) = 0;
    virtual HRESULT CreateDepthStencilState(const D3D11_DEPTH_STENCIL_DESC* d, ID3D11DepthStencilState** out) = 0;
    virtual HRESULT CreateRasterizerState(const D3D11_RASTERIZER_DESC* d, ID3D11RasterizerState** out) = 0;
    virtual HRESULT CreateSamplerState(const D3D11_SAMPLER_DESC* d, ID3D11SamplerState** out) = 0;
    virtual HRESULT CreateQuery(const D3D11_QUERY_DESC* d, ID3D11Query** out) = 0;
    virtual D3D_FEATURE_LEVEL GetFeatureLevel() = 0;
};

// ---- DXGI ---------------------------------------------------------------------------------------------------------

enum DXGI_GPU_PREFERENCE { DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE = 2 };
enum DXGI_FEATURE { DXGI_FEATURE_PRESENT_ALLOW_TEARING = 0 };
enum DXGI_SWAP_EFFECT { DXGI_SWAP_EFFECT_DISCARD = 0, DXGI_SWAP_EFFECT_FLIP_DISCARD = 4 };
enum : UINT { DXGI_USAGE_RENDER_TARGET_OUTPUT = 0x20 };
enum : UINT { DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING = 2048 };
enum : UINT { DXGI_PRESENT_ALLOW_TEARING = 0x200 };
enum : UINT { DXGI_MWA_NO_ALT_ENTER = 2 };

struct DXGI_ADAPTER_DESC {
    WCHAR Description[128];
    UINT VendorId, DeviceId, SubSysId, Revision;
    SIZE_T DedicatedVideoMemory, DedicatedSystemMemory, SharedSystemMemory;
    LUID AdapterLuid;
};
struct DXGI_SWAP_CHAIN_DESC1 {
    UINT Width, Height;
    DXGI_FORMAT Format;
    BOOL Stereo;
    DXGI_SAMPLE_DESC SampleDesc;
    UINT BufferUsage, BufferCount;
    int Scaling;
    DXGI_SWAP_EFFECT SwapEffect;
    int AlphaMode;
    UINT Flags;
};
struct IDXGIOutput;

struct IDXGIObject : IUnknown {
    virtual HRESULT GetParent(REFIID iid, void** out) = 0;
};
struct IDXGIAdapter : IDXGIObject {
    virtual HRESULT GetDesc(DXGI_ADAPTER_DESC* d) = 0;
};
struct IDXGIAdapter1 : IDXGIAdapter {};
struct IDXGIDevice : IDXGIObject {
    virtual HRESULT GetAdapter(IDXGIAdapter** out) = 0;
};
struct IDXGISwapChain1 : IUnknown {
    virtual HRESULT GetBuffer(UINT i, REFIID iid, void** out) = 0;
    virtual HRESULT ResizeBuffers(UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT flags) = 0;
    virtual HRESULT Present(UINT sync, UINT flags) = 0;
};
struct IDXGIFactory : IDXGIObject {
    virtual HRESULT CreateSwapChainForHwnd(IUnknown* dev, HWND hwnd, const DXGI_SWAP_CHAIN_DESC1* d, const void*,
                                           IDXGIOutput*, IDXGISwapChain1** out) = 0;
    virtual HRESULT MakeWindowAssociation(HWND hwnd, UINT flags) = 0;
    virtual HRESULT CheckFeatureSupport(DXGI_FEATURE f, void* data, UINT size) = 0;
    virtual HRESULT EnumAdapterByGpuPreference(UINT i, DXGI_GPU_PREFERENCE p, REFIID iid, void** out) = 0;
};
using IDXGIFactory1 = IDXGIFactory;
using IDXGIFactory2 = IDXGIFactory;
using IDXGIFactory5 = IDXGIFactory;
using IDXGIFactory6 = IDXGIFactory;

HRESULT CreateDXGIFactory2(UINT flags, REFIID iid, void** out);
HRESULT D3D11CreateDevice(IDXGIAdapter* adapter, D3D_DRIVER_TYPE type, HMODULE, UINT flags,
                          const D3D_FEATURE_LEVEL* levels, UINT nlevels, UINT sdk, ID3D11Device** dev,
                          D3D_FEATURE_LEVEL* level, ID3D11DeviceContext** ctx);
HRESULT D3DCompile(const void* src, SIZE_T size, LPCSTR name, const D3D_SHADER_MACRO* macros, ID3DInclude* include,
                   LPCSTR entry, LPCSTR target, UINT flags1, UINT flags2, ID3DBlob** code, ID3DBlob** err);
HRESULT D3DCreateBlob(SIZE_T size, ID3DBlob** out);

#include <filesystem>
namespace app {
std::filesystem::path ShippedDir();  // posix/window.cpp: where the lists that come with the game are
}
