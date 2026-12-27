// Linux and Android: D3D11 as gpu/d3d11.cpp uses it (posix/include/d3d11_vk.h), on Vulkan 1.1.
//
// Work is recorded into batches: each has an upload command buffer that runs first (textures the batch has not drawn
// with yet) and the main one, a fence and a serial number. Everything that must outlive the GPU's use of it is tagged
// with the serial of the batch that used it. The back buffer is an ordinary image, copied to the swap chain's at
// Present. Render passes begin at the first draw to a target and end when something else needs to be recorded.
#include "posix/include/d3d11_vk.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <strings.h>
#include <volk.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "app/app.h"
#include "core/log.h"
#include "gpu/hlsl.h"
#include "posix/include/wrl/client.h"
#include "posix/spirv_blob.h"

namespace app {
bool ScreenTooSlow();  // posix/window.cpp
}

using Microsoft::WRL::ComPtr;

namespace d3dvk {

namespace {

// A recursive lock whose holder takes it again for next to nothing: the renderer holds it over a whole draw (HoldContext)
class ContextMutex {
public:
    void lock() {
        const void* me = &t_me;
        if (owner_.load(std::memory_order_relaxed) == me) {
            depth_++;
            return;
        }
        m_.lock();
        owner_.store(me, std::memory_order_relaxed);
        depth_ = 1;
    }
    void unlock() {
        if (--depth_) return;
        owner_.store(nullptr, std::memory_order_relaxed);
        m_.unlock();
    }

private:
    static inline thread_local char t_me = 0;
    std::mutex m_;
    std::atomic<const void*> owner_{nullptr};
    uint32_t depth_ = 0;
};
ContextMutex g_mu;  // the immediate context and everything batches own
using Lock = std::lock_guard<ContextMutex>;

struct Gpu {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t family = 0;
    VkPhysicalDeviceProperties props{};
    VkPhysicalDeviceMemoryProperties mem{};
    VkPhysicalDeviceFeatures feat{};
    bool border_colors = false;
    VkFormat depth_format = VK_FORMAT_D32_SFLOAT_S8_UINT;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout pipe_layout = VK_NULL_HANDLE;
    VkPipelineCache pipe_cache = VK_NULL_HANDLE;
};
Gpu g;
std::atomic<uint64_t> g_ids{1};

void Check(VkResult r, const char* what) {
    if (r >= 0) return;
    LOG_FIRST(16, "vulkan: %s failed (%d)", what, int(r));
    if (r == VK_ERROR_DEVICE_LOST) {
        LOGE("vulkan: the GPU stopped answering");
        logx::Flush();
        std::abort();
    }
}

// ---- memory --------------------------------------------------------------------------------------------------------

struct Block {
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    uint32_t type = 0;
    bool buffers = false;  // buffers and images never share a block (bufferImageGranularity)
    uint8_t* mapped = nullptr;
    std::map<VkDeviceSize, VkDeviceSize> free;  // offset to size
};
struct Alloc {
    Block* block = nullptr;
    VkDeviceSize off = 0, size = 0;
};
std::vector<std::unique_ptr<Block>> g_blocks;
constexpr VkDeviceSize kBlockSize = 64u << 20;

bool Take(Block& b, VkDeviceSize size, VkDeviceSize align, Alloc& a) {
    for (auto it = b.free.begin(); it != b.free.end(); ++it) {
        VkDeviceSize start = it->first, end = it->first + it->second;
        VkDeviceSize at = (start + align - 1) & ~(align - 1);
        if (at + size > end) continue;
        b.free.erase(it);
        if (at > start) b.free[start] = at - start;
        if (at + size < end) b.free[at + size] = end - at - size;
        a = {&b, at, size};
        return true;
    }
    return false;
}

int MemoryType(uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < g.mem.memoryTypeCount; i++)
        if ((bits >> i & 1) && (g.mem.memoryTypes[i].propertyFlags & want) == want) return int(i);
    return -1;
}

bool Allocate(const VkMemoryRequirements& req, VkMemoryPropertyFlags want, VkMemoryPropertyFlags prefer, bool buffers,
              Alloc& a) {
    Lock lock(g_mu);
    int type = MemoryType(req.memoryTypeBits, want | prefer);
    if (type < 0) type = MemoryType(req.memoryTypeBits, want);
    if (type < 0) type = MemoryType(req.memoryTypeBits, 0);
    if (type < 0) return false;
    for (auto& b : g_blocks)
        if (b->type == uint32_t(type) && b->buffers == buffers && Take(*b, req.size, req.alignment, a)) return true;
    auto b = std::make_unique<Block>();
    b->size = std::max(req.size, kBlockSize);
    b->type = uint32_t(type);
    b->buffers = buffers;
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.memoryTypeIndex = b->type;
    ai.allocationSize = b->size;
    VkResult r = vkAllocateMemory(g.dev, &ai, nullptr, &b->mem);
    if (r != VK_SUCCESS && b->size > req.size) {
        ai.allocationSize = b->size = req.size;
        r = vkAllocateMemory(g.dev, &ai, nullptr, &b->mem);
    }
    if (r != VK_SUCCESS) {
        Check(r, "vkAllocateMemory");
        return false;
    }
    if (g.mem.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT && buffers)
        vkMapMemory(g.dev, b->mem, 0, VK_WHOLE_SIZE, 0, reinterpret_cast<void**>(&b->mapped));
    b->free[0] = b->size;
    Take(*b, req.size, req.alignment, a);
    g_blocks.push_back(std::move(b));
    return true;
}

void Free(Alloc& a) {
    if (!a.block) return;
    Block& b = *a.block;
    auto it = b.free.emplace(a.off, a.size).first;
    if (auto next = std::next(it); next != b.free.end() && it->first + it->second == next->first) {
        it->second += next->second;
        b.free.erase(next);
    }
    if (it != b.free.begin()) {
        auto prev = std::prev(it);
        if (prev->first + prev->second == it->first) {
            prev->second += it->second;
            b.free.erase(it);
            it = prev;
        }
    }
    // an empty block goes back, but one of each kind stays
    if (it->second == b.size) {
        int same = 0;
        for (auto& o : g_blocks) same += o->type == b.type && o->buffers == b.buffers;
        if (same > 1) {
            vkFreeMemory(g.dev, b.mem, nullptr);
            std::erase_if(g_blocks, [&](auto& o) { return o.get() == &b; });
        }
    }
    a = {};
}

struct HostBuffer {
    VkBuffer buf = VK_NULL_HANDLE;
    Alloc mem;
    uint8_t* p = nullptr;
    VkDeviceSize size = 0;
};

bool MakeHostBuffer(VkDeviceSize size, VkBufferUsageFlags usage, bool read, HostBuffer& b) {
    VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    ci.size = size;
    ci.usage = usage;
    if (VkResult r = vkCreateBuffer(g.dev, &ci, nullptr, &b.buf); r != VK_SUCCESS) {
        Check(r, "vkCreateBuffer");
        return false;
    }
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(g.dev, b.buf, &req);
    if (!Allocate(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                  read ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : 0, true, b.mem) ||
        !b.mem.block->mapped) {
        vkDestroyBuffer(g.dev, b.buf, nullptr);
        b = {};
        return false;
    }
    vkBindBufferMemory(g.dev, b.buf, b.mem.block->mem, b.mem.off);
    b.p = b.mem.block->mapped + b.mem.off;
    b.size = size;
    return true;
}

void DestroyHostBuffer(HostBuffer& b) {
    if (b.buf) vkDestroyBuffer(g.dev, b.buf, nullptr);
    Free(b.mem);
    b = {};
}

// ---- batches -------------------------------------------------------------------------------------------------------

struct Query;
constexpr uint32_t kQuerySlots = 256;

struct SetKey {
    VkBuffer ubo[kUboSlots];
    uint64_t range[kUboSlots];
    uint64_t view[kTextureSlots];
    uint64_t sampler[kTextureSlots];
    bool operator==(const SetKey& o) const { return !std::memcmp(this, &o, sizeof(*this)); }
};
uint64_t HashWords(const void* p, size_t bytes) {
    uint64_t h = 0x9E3779B97F4A7C15ull;
    const uint8_t* b = static_cast<const uint8_t*>(p);
    for (; bytes >= 8; bytes -= 8, b += 8) {
        uint64_t w;
        std::memcpy(&w, b, 8);
        h = (h ^ w) * 0xD6E8FEB86659FD93ull;
        h ^= h >> 32;
    }
    return h;
}
template <class K>
struct Hasher {
    size_t operator()(const K& k) const { return HashWords(&k, sizeof(k)); }
};

struct UploadedImage {
    VkImage img;
    VkImageAspectFlags aspect;
};

struct Batch {
    uint64_t serial = 0;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer up = VK_NULL_HANDLE, main = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    bool recorded = false;
    std::vector<HostBuffer> chunks;
    size_t chunk = 0;
    VkDeviceSize used = 0;
    std::vector<VkDescriptorPool> pools;
    size_t pool_i = 0;
    std::unordered_map<SetKey, VkDescriptorSet, Hasher<SetKey>> sets;
    std::vector<VkQueryPool> query_pools;
    uint32_t query_n = 0;
    std::vector<ComPtr<ID3D11Query>> queries;  // by slot
    std::vector<UploadedImage> uploaded;
    std::vector<std::function<void()>> trash;
};

std::vector<std::unique_ptr<Batch>> g_batches;
std::deque<Batch*> g_flight;  // submitted, oldest first
std::vector<Batch*> g_idle;
Batch* g_cur = nullptr;
uint64_t g_next_serial = 1;
std::atomic<uint64_t> g_submitted{0}, g_done{0};
constexpr size_t kMaxBatches = 16;
constexpr VkDeviceSize kChunk = 8u << 20;

void Retire(Batch& b);
void Submit(VkSemaphore wait = VK_NULL_HANDLE, VkSemaphore signal = VK_NULL_HANDLE);

void Poll() {
    while (!g_flight.empty() && vkGetFenceStatus(g.dev, g_flight.front()->fence) == VK_SUCCESS) Retire(*g_flight.front());
}

void WaitSerial(uint64_t s) {
    if (g_done >= s) return;
    if (g_cur && s >= g_cur->serial) Submit();
    while (!g_flight.empty() && g_done < s) {
        Check(vkWaitForFences(g.dev, 1, &g_flight.front()->fence, VK_TRUE, UINT64_MAX), "vkWaitForFences");
        Retire(*g_flight.front());
    }
}

void ForgetBound();  // a new command buffer starts with nothing bound

Batch& Cur() {
    if (g_cur) return *g_cur;
    Poll();
    if (g_idle.empty() && g_batches.size() >= kMaxBatches) WaitSerial(g_flight.front()->serial);
    if (g_idle.empty()) {
        auto b = std::make_unique<Batch>();
        VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pc.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        pc.queueFamilyIndex = g.family;
        Check(vkCreateCommandPool(g.dev, &pc, nullptr, &b->pool), "vkCreateCommandPool");
        VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ca.commandPool = b->pool;
        ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ca.commandBufferCount = 2;
        VkCommandBuffer two[2];
        Check(vkAllocateCommandBuffers(g.dev, &ca, two), "vkAllocateCommandBuffers");
        b->up = two[0];
        b->main = two[1];
        VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        Check(vkCreateFence(g.dev, &fc, nullptr, &b->fence), "vkCreateFence");
        g_idle.push_back(b.get());
        g_batches.push_back(std::move(b));
    }
    g_cur = g_idle.back();
    g_idle.pop_back();
    g_cur->serial = g_next_serial++;
    g_cur->recorded = false;
    vkResetCommandPool(g.dev, g_cur->pool, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(g_cur->up, &bi);
    vkBeginCommandBuffer(g_cur->main, &bi);
    ForgetBound();
    return *g_cur;
}
VkCommandBuffer Main() {
    Batch& b = Cur();
    b.recorded = true;
    return b.main;
}
VkCommandBuffer Up() {
    Batch& b = Cur();
    b.recorded = true;
    return b.up;
}

// fn runs once the GPU is done with everything recorded so far
void Trash(std::function<void()> fn) {
    if (g_cur) {
        g_cur->trash.push_back(std::move(fn));
    } else if (!g_flight.empty()) {
        g_flight.back()->trash.push_back(std::move(fn));
    } else {
        fn();
    }
}

struct Span {
    VkBuffer buf;
    VkDeviceSize off;
    uint8_t* p;
};
// memory for this batch's constants and texture uploads
bool Stream(VkDeviceSize size, VkDeviceSize align, Span& s) {
    Batch& b = Cur();
    for (;; b.chunk++, b.used = 0) {
        if (b.chunk == b.chunks.size()) {
            HostBuffer c;
            if (!MakeHostBuffer(std::max(size, kChunk), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                false, c))
                return false;
            b.chunks.push_back(c);
        }
        HostBuffer& c = b.chunks[b.chunk];
        VkDeviceSize at = (b.used + align - 1) / align * align;
        if (at + size > c.size) continue;
        b.used = at + size;
        s = {c.buf, at, c.p + at};
        return true;
    }
}

// ---- objects -------------------------------------------------------------------------------------------------------

ID3D11Device* TheDevice();  // a new reference

template <class I>
struct Com : I {
    std::atomic<uint32_t> refs{1};
    virtual bool Is(REFIID iid) const { return iid == IidOf<I>() || iid == IidOf<IUnknown>(); }
    HRESULT QueryInterface(REFIID iid, void** out) override {
        *out = nullptr;
        if (!Is(iid)) return E_NOINTERFACE;
        refs++;
        *out = static_cast<I*>(this);
        return S_OK;
    }
    ULONG AddRef() override { return ++refs; }
    ULONG Release() override {
        uint32_t n = --refs;
        if (!n) delete this;
        return n;
    }
};
template <class I>
struct Child : Com<I> {
    uint64_t id = g_ids++;
    void GetDevice(ID3D11Device** out) override { *out = TheDevice(); }
};

struct Backing {
    HostBuffer b;
    uint64_t serial = 0;
};

}  // namespace

struct Resource {
    enum Kind { kBuffer, kImage, kStaging } kind = kBuffer;
    // images
    VkImage img = VK_NULL_HANDLE;
    Alloc mem;
    VkFormat fmt = VK_FORMAT_UNDEFINED;
    DXGI_FORMAT dxgi = DXGI_FORMAT_UNKNOWN;
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    uint32_t w = 0, h = 0, d = 1, mips = 1, layers = 1;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;  // as the main command buffer finds it
    uint64_t main_serial = 0;                          // the last batch whose main command buffer names it
    uint64_t up_serial = 0;                            // the last batch that uploaded to it ahead of its draws
    std::vector<uint32_t> up_subs;                     // the subresources that did
    VkImageAspectFlags clear = 0;                      // cleared, not yet written
    VkClearValue clear_value[2] = {};                  // colour, depth and stencil
    // staging textures
    HostBuffer host;
    uint32_t pitch = 0;
    uint64_t serial = 0;
    // buffers: constants keep a copy each batch streams, the rest live in host memory
    std::vector<uint8_t> shadow;
    bool dirty = true;
    Span streamed{};
    uint64_t streamed_serial = 0;
    std::vector<Backing> backings;
    size_t backing = 0;
    VkBufferUsageFlags usage = 0;
    uint32_t bytes = 0;

    ~Resource() {
        Lock lock(g_mu);
        if (img || host.buf || !backings.empty())
            Trash([img = img, mem = mem, host = host, bk = std::move(backings)]() mutable {
                if (img) vkDestroyImage(g.dev, img, nullptr);
                Free(mem);
                DestroyHostBuffer(host);
                for (Backing& b : bk) DestroyHostBuffer(b.b);
            });
    }
};

namespace {

struct FormatInfo {
    VkFormat vk;
    uint32_t bytes;  // per texel, or per 4 x 4 block
    bool block;
    uint32_t soft = 0;  // BC1 to BC3 on a GPU without them: the bytes of a block, decoded by Upload
};
FormatInfo Format(DXGI_FORMAT f) {
    if (!g.feat.textureCompressionBC) {
        switch (f) {
            case DXGI_FORMAT_BC1_UNORM: return {VK_FORMAT_R8G8B8A8_UNORM, 4, false, 8};
            case DXGI_FORMAT_BC1_UNORM_SRGB: return {VK_FORMAT_R8G8B8A8_SRGB, 4, false, 8};
            case DXGI_FORMAT_BC2_UNORM:
            case DXGI_FORMAT_BC3_UNORM: return {VK_FORMAT_R8G8B8A8_UNORM, 4, false, 16};
            case DXGI_FORMAT_BC2_UNORM_SRGB:
            case DXGI_FORMAT_BC3_UNORM_SRGB: return {VK_FORMAT_R8G8B8A8_SRGB, 4, false, 16};
            // texture packs only
            case DXGI_FORMAT_BC4_UNORM: case DXGI_FORMAT_BC4_SNORM: case DXGI_FORMAT_BC5_UNORM: case DXGI_FORMAT_BC5_SNORM:
            case DXGI_FORMAT_BC6H_UF16: case DXGI_FORMAT_BC6H_SF16: case DXGI_FORMAT_BC7_UNORM:
            case DXGI_FORMAT_BC7_UNORM_SRGB: return {VK_FORMAT_UNDEFINED, 0, false};
            default: break;
        }
    }
    switch (f) {
        case DXGI_FORMAT_R32G32B32A32_FLOAT: return {VK_FORMAT_R32G32B32A32_SFLOAT, 16, false};
        case DXGI_FORMAT_R32G32B32_FLOAT: return {VK_FORMAT_R32G32B32_SFLOAT, 12, false};
        case DXGI_FORMAT_R32G32_FLOAT: return {VK_FORMAT_R32G32_SFLOAT, 8, false};
        case DXGI_FORMAT_R16G16B16A16_FLOAT: return {VK_FORMAT_R16G16B16A16_SFLOAT, 8, false};
        case DXGI_FORMAT_R16G16B16A16_UNORM: return {VK_FORMAT_R16G16B16A16_UNORM, 8, false};
        case DXGI_FORMAT_R16G16B16A16_SNORM: return {VK_FORMAT_R16G16B16A16_SNORM, 8, false};
        case DXGI_FORMAT_R16G16B16A16_SINT: return {VK_FORMAT_R16G16B16A16_SINT, 8, false};
        case DXGI_FORMAT_R32G8X24_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS: return {g.depth_format, 8, false};
        case DXGI_FORMAT_R8G8B8A8_UNORM: return {VK_FORMAT_R8G8B8A8_UNORM, 4, false};
        case DXGI_FORMAT_B8G8R8A8_UNORM: return {VK_FORMAT_B8G8R8A8_UNORM, 4, false};
        case DXGI_FORMAT_R16G16_SNORM: return {VK_FORMAT_R16G16_SNORM, 4, false};
        case DXGI_FORMAT_R16G16_SINT: return {VK_FORMAT_R16G16_SINT, 4, false};
        case DXGI_FORMAT_R32_FLOAT: return {VK_FORMAT_R32_SFLOAT, 4, false};
        case DXGI_FORMAT_R32_UINT: return {VK_FORMAT_R32_UINT, 4, false};
        case DXGI_FORMAT_R8G8_UNORM: return {VK_FORMAT_R8G8_UNORM, 2, false};
        case DXGI_FORMAT_R16_FLOAT: return {VK_FORMAT_R16_SFLOAT, 2, false};
        case DXGI_FORMAT_R16_UNORM: return {VK_FORMAT_R16_UNORM, 2, false};
        case DXGI_FORMAT_R16_UINT: return {VK_FORMAT_R16_UINT, 2, false};
        case DXGI_FORMAT_R16_SNORM: return {VK_FORMAT_R16_SNORM, 2, false};
        case DXGI_FORMAT_R16_SINT: return {VK_FORMAT_R16_SINT, 2, false};
        case DXGI_FORMAT_R8_UNORM: return {VK_FORMAT_R8_UNORM, 1, false};
        case DXGI_FORMAT_BC1_UNORM: return {VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 8, true};
        case DXGI_FORMAT_BC1_UNORM_SRGB: return {VK_FORMAT_BC1_RGBA_SRGB_BLOCK, 8, true};
        case DXGI_FORMAT_BC2_UNORM: return {VK_FORMAT_BC2_UNORM_BLOCK, 16, true};
        case DXGI_FORMAT_BC2_UNORM_SRGB: return {VK_FORMAT_BC2_SRGB_BLOCK, 16, true};
        case DXGI_FORMAT_BC3_UNORM: return {VK_FORMAT_BC3_UNORM_BLOCK, 16, true};
        case DXGI_FORMAT_BC3_UNORM_SRGB: return {VK_FORMAT_BC3_SRGB_BLOCK, 16, true};
        case DXGI_FORMAT_BC4_UNORM: return {VK_FORMAT_BC4_UNORM_BLOCK, 8, true};
        case DXGI_FORMAT_BC4_SNORM: return {VK_FORMAT_BC4_SNORM_BLOCK, 8, true};
        case DXGI_FORMAT_BC5_UNORM: return {VK_FORMAT_BC5_UNORM_BLOCK, 16, true};
        case DXGI_FORMAT_BC5_SNORM: return {VK_FORMAT_BC5_SNORM_BLOCK, 16, true};
        case DXGI_FORMAT_BC6H_UF16: return {VK_FORMAT_BC6H_UFLOAT_BLOCK, 16, true};
        case DXGI_FORMAT_BC6H_SF16: return {VK_FORMAT_BC6H_SFLOAT_BLOCK, 16, true};
        case DXGI_FORMAT_BC7_UNORM: return {VK_FORMAT_BC7_UNORM_BLOCK, 16, true};
        case DXGI_FORMAT_BC7_UNORM_SRGB: return {VK_FORMAT_BC7_SRGB_BLOCK, 16, true};
        default: return {VK_FORMAT_UNDEFINED, 0, false};
    }
}
bool IsDepth(DXGI_FORMAT f) {
    return f == DXGI_FORMAT_R32G8X24_TYPELESS || f == DXGI_FORMAT_D32_FLOAT_S8X24_UINT ||
           f == DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
}

struct Buffer final : Child<ID3D11Buffer> {
    Resource r;
    D3D11_BUFFER_DESC desc{};
    Buffer() { vk = &r; }
    bool Is(REFIID i) const override { return Com::Is(i) || i == IidOf<ID3D11Resource>(); }
    void GetDesc(D3D11_BUFFER_DESC* d) override { *d = desc; }
};
struct Texture2D final : Child<ID3D11Texture2D> {
    Resource r;
    D3D11_TEXTURE2D_DESC desc{};
    Texture2D() { vk = &r; }
    bool Is(REFIID i) const override { return Com::Is(i) || i == IidOf<ID3D11Resource>(); }
    void GetDesc(D3D11_TEXTURE2D_DESC* d) override { *d = desc; }
};
struct Texture3D final : Child<ID3D11Texture3D> {
    Resource r;
    D3D11_TEXTURE3D_DESC desc{};
    Texture3D() { vk = &r; }
    bool Is(REFIID i) const override { return Com::Is(i) || i == IidOf<ID3D11Resource>(); }
    void GetDesc(D3D11_TEXTURE3D_DESC* d) override { *d = desc; }
};

// framebuffers by colour and depth view ids
struct FbKey {
    uint64_t c, d;
    bool operator==(const FbKey&) const = default;
};
std::unordered_map<FbKey, VkFramebuffer, Hasher<FbKey>> g_framebuffers;

template <class I>
struct View final : Child<I> {
    ComPtr<ID3D11Resource> res;
    VkImageView view = VK_NULL_HANDLE;
    TexDim dim = kDim2D;
    ~View() override {
        Lock lock(g_mu);
        std::vector<VkFramebuffer> fbs;
        if constexpr (!std::is_same_v<I, ID3D11ShaderResourceView>) {
            std::erase_if(g_framebuffers, [&](auto& e) {
                if (e.first.c != this->id && e.first.d != this->id) return false;
                fbs.push_back(e.second);
                return true;
            });
        }
        Trash([v = view, fbs = std::move(fbs)] {
            for (VkFramebuffer f : fbs) vkDestroyFramebuffer(g.dev, f, nullptr);
            vkDestroyImageView(g.dev, v, nullptr);
        });
    }
    void GetResource(ID3D11Resource** out) override {
        res->AddRef();
        *out = res.Get();
    }
};
using Srv = View<ID3D11ShaderResourceView>;
using Rtv = View<ID3D11RenderTargetView>;
using Dsv = View<ID3D11DepthStencilView>;

template <class I>
struct Shader final : Child<I> {
    BlobHeader h{};
    VkShaderModule mod = VK_NULL_HANDLE;
    uint64_t content = 0;  // HashWords of the code: the same in every run
    ~Shader() override {
        Lock lock(g_mu);
        Trash([m = mod] { vkDestroyShaderModule(g.dev, m, nullptr); });
    }
};
using Vs = Shader<ID3D11VertexShader>;
using Gs = Shader<ID3D11GeometryShader>;
using Ps = Shader<ID3D11PixelShader>;

struct Layout final : Child<ID3D11InputLayout> {
    std::vector<VkVertexInputAttributeDescription> attrs;
    uint32_t slots = 0;    // buffers read
    uint64_t content = 0;  // the same for layouts alike
};
struct BlendObj final : Child<ID3D11BlendState> {
    VkPipelineColorBlendAttachmentState s{};
};
struct DepthObj final : Child<ID3D11DepthStencilState> {
    D3D11_DEPTH_STENCIL_DESC d{};
};
struct RasterObj final : Child<ID3D11RasterizerState> {
    D3D11_RASTERIZER_DESC d{};
};
struct SamplerObj final : Child<ID3D11SamplerState> {
    VkSampler s = VK_NULL_HANDLE;
    ~SamplerObj() override {
        Lock lock(g_mu);
        Trash([s = s] { vkDestroySampler(g.dev, s, nullptr); });
    }
};

struct Query final : Child<ID3D11Query> {
    D3D11_QUERY type = D3D11_QUERY_EVENT;
    uint64_t serial = 0;   // the batch End was recorded in
    uint64_t samples = 0;  // of the batches retired
};

void Retire(Batch& b) {
    // before the pools are used again
    for (uint32_t i = 0; i < b.query_n; i += kQuerySlots) {
        uint64_t v[kQuerySlots] = {};
        uint32_t n = std::min(kQuerySlots, b.query_n - i);
        vkGetQueryPoolResults(g.dev, b.query_pools[i / kQuerySlots], 0, n, sizeof(v), v, 8,
                              VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
        for (uint32_t q = 0; q < n; q++) static_cast<Query*>(b.queries[i + q].Get())->samples += v[q];
    }
    b.queries.clear();
    b.query_n = 0;
    vkResetFences(g.dev, 1, &b.fence);
    std::erase(g_flight, &b);
    // a long load's uploads leave with it
    for (size_t i = b.chunks.size(); i-- > 0;)
        if (i >= 4 || b.chunks[i].size > kChunk) {
            DestroyHostBuffer(b.chunks[i]);
            b.chunks.erase(b.chunks.begin() + ptrdiff_t(i));
        }
    b.chunk = 0;
    b.used = 0;
    for (size_t i = 0; i < b.pools.size() && i <= b.pool_i; i++) vkResetDescriptorPool(g.dev, b.pools[i], 0);
    b.pool_i = 0;
    b.sets.clear();
    b.uploaded.clear();
    auto trash = std::move(b.trash);
    b.trash.clear();
    for (auto& fn : trash) fn();
    g_done = b.serial;
    g_idle.push_back(&b);
}

// ---- the context's state -------------------------------------------------------------------------------------------

struct State {
    ComPtr<ID3D11InputLayout> il;
    D3D_PRIMITIVE_TOPOLOGY topology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    ComPtr<ID3D11Buffer> vb[16];
    UINT stride[16] = {}, vb_off[16] = {};
    ComPtr<ID3D11Buffer> ib;
    DXGI_FORMAT ib_fmt = DXGI_FORMAT_R16_UINT;
    UINT ib_off = 0;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11GeometryShader> gs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11Buffer> cb[kUboSlots];
    ComPtr<ID3D11ShaderResourceView> srv[kTextureSlots];
    ComPtr<ID3D11SamplerState> smp[kTextureSlots];
    ComPtr<ID3D11RasterizerState> rs;
    D3D11_VIEWPORT vp{};
    D3D11_RECT scissor{};
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11DepthStencilView> dsv;
    ComPtr<ID3D11BlendState> bs;
    FLOAT factor[4] = {1, 1, 1, 1};
    ComPtr<ID3D11DepthStencilState> dss;
    UINT ref = 0;
    ComPtr<ID3D11Query> query;  // an occlusion query between Begin and End
};
State C;

struct Pass {
    bool on = false;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11DepthStencilView> dsv;
};
Pass g_pass;

// what the command buffer has bound
struct Bound {
    VkPipeline pipe = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    uint32_t dyn[kUboSlots] = {};
    VkViewport vp{};
    VkRect2D sc{};
    float factor[4] = {-1, -1, -1, -1};
    uint32_t ref = ~0u;
    float bias[3] = {-1e30f, 0, 0};
    VkBuffer vb[16] = {};
    VkDeviceSize vb_off[16] = {};
    VkBuffer ib = VK_NULL_HANDLE;
    VkDeviceSize ib_off = 0;
    VkIndexType ib_type = VK_INDEX_TYPE_UINT16;
};
Bound g_bound;
void ForgetBound() { g_bound = {}; }

void EndPass() {
    if (!g_pass.on) return;
    vkCmdEndRenderPass(Main());
    g_pass = {};
}

struct Sync {
    VkPipelineStageFlags stage;
    VkAccessFlags write, all;
};
Sync SyncOf(VkImageLayout l) {
    switch (l) {
        case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
            return {VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT};
        case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
            return {VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT};
        case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
            return {VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, VK_ACCESS_SHADER_READ_BIT};
        case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
            return {VK_PIPELINE_STAGE_TRANSFER_BIT, 0, VK_ACCESS_TRANSFER_READ_BIT};
        case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
            return {VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT};
        case VK_IMAGE_LAYOUT_GENERAL:
            return {VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT};
        default: return {VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, 0};
    }
}

void Barrier(VkCommandBuffer cmd, VkImage img, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to) {
    Sync a = SyncOf(from), b = SyncOf(to);
    // an image last used by an earlier batch: wait for all of it
    if (from == VK_IMAGE_LAYOUT_UNDEFINED) a.stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkImageMemoryBarrier m{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    m.srcAccessMask = a.write;
    m.dstAccessMask = b.all;
    m.oldLayout = from;
    m.newLayout = to;
    m.srcQueueFamilyIndex = m.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    m.image = img;
    m.subresourceRange = {aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    vkCmdPipelineBarrier(cmd, a.stage, b.stage, 0, 0, nullptr, 0, nullptr, 1, &m);
}

// the image ready for a use by the main command buffer; ends the pass when it has to change
void To(Resource& r, VkImageLayout to) {
    VkCommandBuffer cmd = Main();
    r.main_serial = g_cur->serial;
    if (r.layout == to && to != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL && to != VK_IMAGE_LAYOUT_GENERAL) return;
    EndPass();
    Barrier(cmd, r.img, r.aspect, r.layout, to);
    r.layout = to;
}

// a clear no pass took as its load operation
void FlushClear(Resource& r) {
    if (!r.clear) return;
    VkImageAspectFlags what = std::exchange(r.clear, 0);
    EndPass();
    To(r, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageSubresourceRange range{what, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    if (what & VK_IMAGE_ASPECT_COLOR_BIT)
        vkCmdClearColorImage(Main(), r.img, r.layout, &r.clear_value[0].color, 1, &range);
    else
        vkCmdClearDepthStencilImage(Main(), r.img, r.layout, &r.clear_value[1].depthStencil, 1, &range);
}

// kDrawsScreen: the last frame's batch and the one after it that put it on the screen
uint64_t g_drawn = 0, g_shown = 0;

void Submit(VkSemaphore wait, VkSemaphore signal) {
    if (!g_cur) return;
    EndPass();
    Batch& b = *g_cur;
    for (const UploadedImage& u : b.uploaded)
        Barrier(b.up, u.img, u.aspect, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    vkEndCommandBuffer(b.up);
    vkEndCommandBuffer(b.main);
    VkCommandBuffer cmds[2] = {b.up, b.main};
    // what writes the screen's image (kDrawsScreen)
#ifdef __ANDROID__
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
#else
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
#endif
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 2;
    si.pCommandBuffers = cmds;
    if (wait) {
        si.waitSemaphoreCount = 1;
        si.pWaitSemaphores = &wait;
        si.pWaitDstStageMask = &stage;
    }
    if (signal) {
        si.signalSemaphoreCount = 1;
        si.pSignalSemaphores = &signal;
    }
    Check(vkQueueSubmit(g.queue, 1, &si, b.fence), "vkQueueSubmit");
    g_submitted = b.serial;
    g_flight.push_back(&b);
    g_cur = nullptr;
}

// ---- resources -----------------------------------------------------------------------------------------------------

bool MakeImage(Resource& r, DXGI_FORMAT f, uint32_t w, uint32_t h, uint32_t d, uint32_t mips, uint32_t layers, UINT bind,
               bool cube) {
    r.kind = Resource::kImage;
    r.dxgi = f;
    r.fmt = Format(f).vk;
    if (!r.fmt) return false;
    r.w = w;
    r.h = h;
    r.d = d;
    r.mips = mips;
    r.layers = layers;
    if (IsDepth(f)) r.aspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
    ci.imageType = d > 1 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    ci.format = r.fmt;
    ci.extent = {w, h, d};
    ci.mipLevels = mips;
    ci.arrayLayers = layers;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (bind & D3D11_BIND_RENDER_TARGET) ci.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (bind & D3D11_BIND_DEPTH_STENCIL) ci.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (VkResult res = vkCreateImage(g.dev, &ci, nullptr, &r.img); res != VK_SUCCESS) {
        Check(res, "vkCreateImage");
        r.img = VK_NULL_HANDLE;
        return false;
    }
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(g.dev, r.img, &req);
    if (!Allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, false, r.mem)) return false;
    Check(vkBindImageMemory(g.dev, r.img, r.mem.block->mem, r.mem.off), "vkBindImageMemory");
    return true;
}

// one 4 x 4 block of BC1 (8 bytes), BC2 or BC3 (16) to RGBA
void DecodeBlock(DXGI_FORMAT f, const uint8_t* b, uint32_t out[16]) {
    bool bc1 = f == DXGI_FORMAT_BC1_UNORM || f == DXGI_FORMAT_BC1_UNORM_SRGB;
    bool bc2 = f == DXGI_FORMAT_BC2_UNORM || f == DXGI_FORMAT_BC2_UNORM_SRGB;
    const uint8_t* c = bc1 ? b : b + 8;
    uint32_t ends[2] = {uint32_t(c[0] | c[1] << 8), uint32_t(c[2] | c[3] << 8)}, bits;
    std::memcpy(&bits, c + 4, 4);
    uint32_t p[4][3], pal[4];
    for (int i = 0; i < 2; i++) {
        uint32_t v = ends[i], red = v >> 11, green = v >> 5 & 63, blue = v & 31;
        p[i][0] = red << 3 | red >> 2;
        p[i][1] = green << 2 | green >> 4;
        p[i][2] = blue << 3 | blue >> 2;
    }
    bool four = !bc1 || ends[0] > ends[1];
    for (int k = 0; k < 3; k++) {
        p[2][k] = four ? (2 * p[0][k] + p[1][k] + 1) / 3 : (p[0][k] + p[1][k]) / 2;
        p[3][k] = four ? (p[0][k] + 2 * p[1][k] + 1) / 3 : 0;
    }
    for (int i = 0; i < 4; i++) pal[i] = p[i][0] | p[i][1] << 8 | p[i][2] << 16 | (i == 3 && !four ? 0u : 0xFF000000u);
    uint64_t alpha = 0;
    uint32_t a[8] = {b[0], b[1]};
    if (!bc1) std::memcpy(&alpha, b, 8);
    if (!bc1 && !bc2) {
        alpha >>= 16;
        if (a[0] > a[1]) {
            for (uint32_t i = 1; i < 7; i++) a[i + 1] = ((7 - i) * a[0] + i * a[1] + 3) / 7;
        } else {
            for (uint32_t i = 1; i < 5; i++) a[i + 1] = ((5 - i) * a[0] + i * a[1] + 2) / 5;
            a[6] = 0;
            a[7] = 255;
        }
    }
    for (int i = 0; i < 16; i++) {
        uint32_t t = pal[bits >> (2 * i) & 3];
        if (bc2) t = (t & 0xFFFFFF) | uint32_t(alpha >> (4 * i) & 15) * 17 << 24;
        else if (!bc1) t = (t & 0xFFFFFF) | a[alpha >> (3 * i) & 7] << 24;
        out[i] = t;
    }
}

void Upload(Resource& r, uint32_t sub, const D3D11_BOX* box, const void* data, uint32_t pitch, uint32_t slice_pitch) {
    FormatInfo f = Format(r.dxgi);
    if (r.kind != Resource::kImage || !data || !f.bytes) return;
    uint32_t mip = sub % r.mips, layer = sub / r.mips;
    uint32_t mw = std::max(1u, r.w >> mip), mh = std::max(1u, r.h >> mip), md = std::max(1u, r.d >> mip);
    D3D11_BOX b = box ? *box : D3D11_BOX{0, 0, 0, mw, mh, md};
    uint32_t w = b.right - b.left, h = b.bottom - b.top, d = b.back - b.front;
    if (!w || !h || !d || b.right > mw || b.bottom > mh || b.back > md) return;
    std::vector<uint32_t> plain;
    if (f.soft) {
        plain.resize(size_t(w) * h * d);
        uint32_t t[16];
        for (uint32_t z = 0; z < d; z++)
            for (uint32_t y = 0; y < h; y += 4)
                for (uint32_t x = 0; x < w; x += 4) {
                    DecodeBlock(r.dxgi, static_cast<const uint8_t*>(data) + size_t(z) * slice_pitch + size_t(y / 4) * pitch +
                                            size_t(x / 4) * f.soft, t);
                    for (uint32_t j = 0; j < 4 && y + j < h; j++)
                        for (uint32_t i = 0; i < 4 && x + i < w; i++)
                            plain[(size_t(z) * h + y + j) * w + x + i] = t[j * 4 + i];
                }
        data = plain.data();
        pitch = w * 4;
        slice_pitch = pitch * h;
    }
    uint32_t row = f.block ? (w + 3) / 4 * f.bytes : w * f.bytes;
    uint32_t rows = f.block ? (h + 3) / 4 : h;
    Span s;
    if (!Stream(VkDeviceSize(row) * rows * d, std::lcm<VkDeviceSize>(16, g.props.limits.optimalBufferCopyOffsetAlignment), s))
        return;
    for (uint32_t z = 0; z < d; z++)
        for (uint32_t y = 0; y < rows; y++)
            std::memcpy(s.p + (size_t(z) * rows + y) * row,
                        static_cast<const uint8_t*>(data) + size_t(z) * slice_pitch + size_t(y) * pitch, row);
    VkBufferImageCopy c{};
    c.bufferOffset = s.off;
    c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, layer, 1};
    c.imageOffset = {int32_t(b.left), int32_t(b.top), int32_t(b.front)};
    c.imageExtent = {w, h, d};
    FlushClear(r);
    Batch& cur = Cur();
    if (r.main_serial == cur.serial) {
        // this batch has drawn with it already: in order with those draws
        To(r, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        vkCmdCopyBufferToImage(Main(), s.buf, r.img, r.layout, 1, &c);
        return;
    }
    VkCommandBuffer up = Up();
    if (r.up_serial != cur.serial) {
        Barrier(up, r.img, r.aspect, r.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        cur.uploaded.push_back({r.img, r.aspect});
        r.up_serial = cur.serial;
        r.up_subs.clear();
    } else if (std::find(r.up_subs.begin(), r.up_subs.end(), sub) != r.up_subs.end()) {
        Barrier(up, r.img, r.aspect, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    }
    r.up_subs.push_back(sub);
    vkCmdCopyBufferToImage(up, s.buf, r.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    r.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;  // once the upload command buffer is done
}

void CopyRegion(Resource& dst, uint32_t dsub, uint32_t x, uint32_t y, uint32_t z, Resource& src, uint32_t ssub,
                const D3D11_BOX* box) {
    if (src.kind != Resource::kImage) return;
    uint32_t smip = ssub % src.mips, slayer = ssub / src.mips;
    uint32_t mw = std::max(1u, src.w >> smip), mh = std::max(1u, src.h >> smip), md = std::max(1u, src.d >> smip);
    D3D11_BOX b = box ? *box : D3D11_BOX{0, 0, 0, mw, mh, md};
    b.right = std::min(b.right, mw);
    b.bottom = std::min(b.bottom, mh);
    if (b.right <= b.left || b.bottom <= b.top || b.back <= b.front) return;
    VkExtent3D ext{b.right - b.left, b.bottom - b.top, b.back - b.front};
    FlushClear(src);
    if (dst.kind == Resource::kStaging) {
        if (src.aspect != VK_IMAGE_ASPECT_COLOR_BIT) return;
        To(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        EndPass();
        uint32_t texel = Format(dst.dxgi).bytes;
        VkBufferImageCopy c{};
        c.bufferOffset = VkDeviceSize(y) * dst.pitch + VkDeviceSize(x) * texel;
        c.bufferRowLength = dst.pitch / texel;
        c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, smip, slayer, 1};
        c.imageOffset = {int32_t(b.left), int32_t(b.top), int32_t(b.front)};
        c.imageExtent = {std::min(ext.width, dst.w - x), std::min(ext.height, dst.h - y), 1};
        vkCmdCopyImageToBuffer(Main(), src.img, src.layout, dst.host.buf, 1, &c);
        VkMemoryBarrier m{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        m.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        m.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(Main(), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &m, 0, nullptr, 0,
                             nullptr);
        dst.serial = g_cur->serial;
        return;
    }
    if (dst.kind != Resource::kImage || dst.fmt != src.fmt) return;
    FlushClear(dst);
    EndPass();
    if (&dst == &src) {
        To(src, VK_IMAGE_LAYOUT_GENERAL);
    } else {
        To(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        To(dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    }
    VkImageCopy c{};
    c.srcSubresource = {src.aspect, smip, slayer, 1};
    c.srcOffset = {int32_t(b.left), int32_t(b.top), int32_t(b.front)};
    c.dstSubresource = {dst.aspect, dsub % dst.mips, dsub / dst.mips, 1};
    c.dstOffset = {int32_t(x), int32_t(y), int32_t(z)};
    c.extent = ext;
    vkCmdCopyImage(Main(), src.img, src.layout, dst.img, dst.layout, 1, &c);
}

// ---- passes and pipelines ------------------------------------------------------------------------------------------

struct PassKey {
    uint32_t color, depth;
    uint32_t color_load, depth_load, stencil_load, pad;
    bool operator==(const PassKey&) const = default;
};
std::unordered_map<PassKey, VkRenderPass, Hasher<PassKey>> g_passes;

VkRenderPass RenderPass(const PassKey& k) {
    auto& rp = g_passes[k];
    if (rp) return rp;
    VkAttachmentDescription at[2]{};
    VkAttachmentReference cr{VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}, dr{};
    uint32_t n = 0;
    auto add = [&](uint32_t fmt, VkImageLayout l, uint32_t load, uint32_t sload) {
        VkAttachmentDescription& a = at[n];
        a.format = VkFormat(fmt);
        a.samples = VK_SAMPLE_COUNT_1_BIT;
        a.loadOp = VkAttachmentLoadOp(load);
        a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        a.stencilLoadOp = VkAttachmentLoadOp(sload);
        a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
        a.initialLayout = a.finalLayout = l;
        return VkAttachmentReference{n++, l};
    };
    if (k.color) cr = add(k.color, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, k.color_load, VK_ATTACHMENT_LOAD_OP_DONT_CARE);
    if (k.depth) dr = add(k.depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, k.depth_load, k.stencil_load);
    VkSubpassDescription sp{};
    sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    if (k.color) {
        sp.colorAttachmentCount = 1;
        sp.pColorAttachments = &cr;
    }
    if (k.depth) sp.pDepthStencilAttachment = &dr;
    // passes to the same target follow one another in order
    VkSubpassDependency dep{};
    dep.srcSubpass = VK_SUBPASS_EXTERNAL;
    dep.srcStageMask = dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                          VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                          VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dep.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dep.dstAccessMask = dep.srcAccessMask | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
    VkRenderPassCreateInfo ci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    ci.attachmentCount = n;
    ci.pAttachments = at;
    ci.subpassCount = 1;
    ci.pSubpasses = &sp;
    ci.dependencyCount = 1;
    ci.pDependencies = &dep;
    Check(vkCreateRenderPass(g.dev, &ci, nullptr, &rp), "vkCreateRenderPass");
    return rp;
}

// Whether what is set now can be drawn in the pass that is open. Without a depth buffer one stays in the pass that has
// one, unused: a phone's GPU writes the picture to memory and reads it back for every change of pass.
bool InPass() {
    if (!g_pass.on || g_pass.rtv != C.rtv) return false;
    if (g_pass.dsv == C.dsv) return true;
    if (C.dsv || !C.rtv) return false;
    Resource& c = *static_cast<Rtv*>(C.rtv.Get())->res->vk;
    Resource& d = *static_cast<Dsv*>(g_pass.dsv.Get())->res->vk;
    return d.w >= c.w && d.h >= c.h;
}

bool BeginPass() {
    auto* c = static_cast<Rtv*>(C.rtv.Get());
    auto* d = static_cast<Dsv*>(C.dsv.Get());
    if (!c && !d) return false;
    if (InPass()) return true;
    EndPass();
    Resource* cr = c ? c->res->vk : nullptr;
    Resource* dr = d ? d->res->vk : nullptr;
    if (cr) To(*cr, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    if (dr) To(*dr, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    auto load = [](Resource* r, VkImageAspectFlags a) {
        return uint32_t(r && (r->clear & a) ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD);
    };
    PassKey k{};
    k.color = cr ? cr->fmt : 0;
    k.depth = dr ? dr->fmt : 0;
    k.color_load = load(cr, VK_IMAGE_ASPECT_COLOR_BIT);
    k.depth_load = load(dr, VK_IMAGE_ASPECT_DEPTH_BIT);
    k.stencil_load = load(dr, VK_IMAGE_ASPECT_STENCIL_BIT);
    VkRenderPass rp = RenderPass(k);
    uint32_t w = cr ? cr->w : dr->w, h = cr ? cr->h : dr->h;
    if (cr && dr) {
        w = std::min(w, dr->w);
        h = std::min(h, dr->h);
    }
    VkFramebuffer& fb = g_framebuffers[{c ? c->id : 0, d ? d->id : 0}];
    if (!fb) {
        VkImageView v[2];
        VkFramebufferCreateInfo fc{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        if (c) v[fc.attachmentCount++] = c->view;
        if (d) v[fc.attachmentCount++] = d->view;
        fc.renderPass = rp;
        fc.pAttachments = v;
        fc.width = w;
        fc.height = h;
        fc.layers = 1;
        Check(vkCreateFramebuffer(g.dev, &fc, nullptr, &fb), "vkCreateFramebuffer");
    }
    VkClearValue cv[2];
    VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    if (cr) cv[bi.clearValueCount++] = cr->clear_value[0];
    if (dr) cv[bi.clearValueCount++] = dr->clear_value[1];
    bi.renderPass = rp;
    bi.framebuffer = fb;
    bi.renderArea.extent = {w, h};
    bi.pClearValues = cv;
    vkCmdBeginRenderPass(Main(), &bi, VK_SUBPASS_CONTENTS_INLINE);
    if (cr) cr->clear = 0;
    if (dr) dr->clear = 0;
    g_pass.on = true;
    g_pass.rtv = C.rtv;
    g_pass.dsv = C.dsv;
    return true;
}

struct PipeKey {
    uint64_t vs, gs, ps, layout, bs, ds;
    uint32_t color, depth;
    uint16_t stride[16];
    uint8_t topology, fill, cull, ccw, clip, bias, pad[2];
    bool operator==(const PipeKey& o) const { return !std::memcmp(this, &o, sizeof(*this)); }
};
static_assert(sizeof(PipeKey) % 8 == 0);
std::unordered_map<PipeKey, VkPipeline, Hasher<PipeKey>> g_pipes;

// without geometry shaders a point is an instance of four corners, which its vertex shader (PointCornersHlsl) places
bool PointsAsQuads(D3D11_PRIMITIVE_TOPOLOGY t) { return t == D3D_PRIMITIVE_TOPOLOGY_POINTLIST && !g.feat.geometryShader; }
size_t g_pipes_saved = 0;

VkCompareOp Cmp(D3D11_COMPARISON_FUNC f) { return f ? VkCompareOp(f - 1) : VK_COMPARE_OP_ALWAYS; }
VkStencilOp Sop(D3D11_STENCIL_OP o) {
    switch (o) {
        case D3D11_STENCIL_OP_ZERO: return VK_STENCIL_OP_ZERO;
        case D3D11_STENCIL_OP_REPLACE: return VK_STENCIL_OP_REPLACE;
        case D3D11_STENCIL_OP_INCR_SAT: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
        case D3D11_STENCIL_OP_DECR_SAT: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
        case D3D11_STENCIL_OP_INVERT: return VK_STENCIL_OP_INVERT;
        case D3D11_STENCIL_OP_INCR: return VK_STENCIL_OP_INCREMENT_AND_WRAP;
        case D3D11_STENCIL_OP_DECR: return VK_STENCIL_OP_DECREMENT_AND_WRAP;
        default: return VK_STENCIL_OP_KEEP;
    }
}
VkBlendFactor Factor(D3D11_BLEND b) {
    switch (b) {
        case D3D11_BLEND_ONE: return VK_BLEND_FACTOR_ONE;
        case D3D11_BLEND_SRC_COLOR: return VK_BLEND_FACTOR_SRC_COLOR;
        case D3D11_BLEND_INV_SRC_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        case D3D11_BLEND_SRC_ALPHA: return VK_BLEND_FACTOR_SRC_ALPHA;
        case D3D11_BLEND_INV_SRC_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        case D3D11_BLEND_DEST_ALPHA: return VK_BLEND_FACTOR_DST_ALPHA;
        case D3D11_BLEND_INV_DEST_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        case D3D11_BLEND_DEST_COLOR: return VK_BLEND_FACTOR_DST_COLOR;
        case D3D11_BLEND_INV_DEST_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
        case D3D11_BLEND_SRC_ALPHA_SAT: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
        case D3D11_BLEND_BLEND_FACTOR: return VK_BLEND_FACTOR_CONSTANT_COLOR;
        case D3D11_BLEND_INV_BLEND_FACTOR: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
        default: return VK_BLEND_FACTOR_ZERO;
    }
}
VkBlendOp Bop(D3D11_BLEND_OP o) {
    switch (o) {
        case D3D11_BLEND_OP_SUBTRACT: return VK_BLEND_OP_SUBTRACT;
        case D3D11_BLEND_OP_REV_SUBTRACT: return VK_BLEND_OP_REVERSE_SUBTRACT;
        case D3D11_BLEND_OP_MIN: return VK_BLEND_OP_MIN;
        case D3D11_BLEND_OP_MAX: return VK_BLEND_OP_MAX;
        default: return VK_BLEND_OP_ADD;
    }
}

std::filesystem::path CachePath() { return app::CacheDir() / "vulkan.cache"; }

void SavePipelines() {
    static std::mutex mu;
    std::lock_guard lock(mu);
    size_t n = 0;
    if (vkGetPipelineCacheData(g.dev, g.pipe_cache, &n, nullptr) != VK_SUCCESS || !n) return;
    std::vector<uint8_t> d(n);
    if (vkGetPipelineCacheData(g.dev, g.pipe_cache, &n, d.data()) != VK_SUCCESS) return;
    // whole or not at all
    std::filesystem::path path = CachePath(), tmp = path;
    tmp += ".new";
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) return;
    bool ok = std::fwrite(d.data(), 1, n, f) == n;
    ok = !std::fclose(f) && ok;
    std::error_code ec;
    if (ok) std::filesystem::rename(tmp, path, ec);
}

// Everything a pipeline is made of, in values that mean the same in every run. Drivers take up to 30 ms for one, so the
// ones used are kept in pipelines_local.bin and made ahead at the next start, with those the app comes with
// (pipelines.bin) and the project's newest list (pipelines_online.bin). scripts/merge_pipelines.py has the same layout.
struct PipeRecord {
    uint64_t vs, gs, ps;  // Shader::content, 0 none
    VkVertexInputAttributeDescription attrs[16];
    uint32_t nattrs, slots;
    VkPipelineColorBlendAttachmentState blend;
    uint32_t color, depth;  // VkFormat; the depth format is this GPU's own when made ahead
    VkStencilOpState front, back;
    uint16_t stride[16];
    uint8_t ztest, zwrite, zfunc, stencil;
    uint8_t topology, fill, cull, ccw, clip, bias, pad[6];
    bool operator==(const PipeRecord& o) const { return !std::memcmp(this, &o, sizeof(*this)); }
};
static_assert(sizeof(PipeRecord) % 8 == 0 && std::is_trivially_copyable_v<PipeRecord>);
constexpr char kPipesMagic[8] = {'H', 'R', 'P', 'I', 'P', 'E', '0', '1'};
constexpr size_t kPipesMost = 4096;

std::mutex g_ahead_mu;  // the three below; taken after g_mu, never before it
std::unordered_map<PipeRecord, VkPipeline, Hasher<PipeRecord>> g_ahead;  // null: not made ahead (yet)
std::vector<PipeRecord> g_ahead_list;  // in the order first used
FILE* g_pipes_out = nullptr;
std::vector<std::string> g_pipes_share;  // those neither list has, for gpu::SharedPipelines

// Whether a driver can be given this: the lists hold what players sent, and a driver need not survive nonsense.
bool Plausible(const PipeRecord& r) {
    auto usable = [](uint32_t f, bool vertex, bool blend) {
        if (!f || f > VK_FORMAT_D32_SFLOAT_S8_UINT) return false;
        VkFormatProperties p;
        vkGetPhysicalDeviceFormatProperties(g.phys, VkFormat(f), &p);
        if (vertex) return (p.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) != 0;
        VkFormatFeatureFlags need = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
        if (blend) need |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;
        return (p.optimalTilingFeatures & need) == need;
    };
    if (!r.vs || r.nattrs > 16 || r.slots >> 16 || (!r.color && !r.depth)) return false;
    for (uint32_t i = 0; i < r.nattrs; i++) {
        const auto& a = r.attrs[i];
        if (a.location >= g.props.limits.maxVertexInputAttributes || a.binding >= 16 || !(r.slots >> a.binding & 1) ||
            a.offset >= 2048 || !usable(a.format, true, false))
            return false;
        for (uint32_t j = 0; j < i; j++)
            if (r.attrs[j].location == a.location) return false;
    }
    for (uint16_t n : r.stride)
        if (n > 2048) return false;
    const auto& b = r.blend;
    for (uint32_t f : {b.srcColorBlendFactor, b.dstColorBlendFactor, b.srcAlphaBlendFactor, b.dstAlphaBlendFactor})
        if (f > VK_BLEND_FACTOR_SRC_ALPHA_SATURATE) return false;
    if (b.blendEnable > 1 || b.colorBlendOp > VK_BLEND_OP_MAX || b.alphaBlendOp > VK_BLEND_OP_MAX || b.colorWriteMask > 15)
        return false;
    if (r.color && !usable(r.color, false, b.blendEnable)) return false;
    for (const VkStencilOpState* s : {&r.front, &r.back})
        if (s->failOp > 7 || s->passOp > 7 || s->depthFailOp > 7 || s->compareOp > 7) return false;
    return r.ztest <= 1 && r.zwrite <= 1 && r.zfunc <= 7 && r.stencil <= 1 && r.topology >= 1 && r.topology <= 5 &&
           (r.fill == D3D11_FILL_WIREFRAME || r.fill == D3D11_FILL_SOLID) && r.cull >= 1 && r.cull <= 3 && r.ccw <= 1 &&
           r.clip <= 1 && r.bias <= 1;
}

// "HRP1 <base64>": the record with each run of zeros as a zero and their count. Of the depth format, which GPUs differ
// in, only that there is one.
std::string PipeLine(PipeRecord r) {
    if (r.depth) r.depth = 1;
    auto* p = reinterpret_cast<const uint8_t*>(&r);
    std::vector<uint8_t> z;
    for (size_t i = 0; i < sizeof(r);) {
        z.push_back(p[i]);
        if (p[i++]) continue;
        uint8_t n = 1;
        while (i < sizeof(r) && !p[i] && n < 255) i++, n++;
        z.push_back(n);
    }
    static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string o = "HRP1 ";
    for (size_t i = 0; i < z.size(); i += 3) {
        uint32_t v = uint32_t(z[i]) << 16 | (i + 1 < z.size() ? uint32_t(z[i + 1]) << 8 : 0) | (i + 2 < z.size() ? z[i + 2] : 0);
        o += b64[v >> 18 & 63];
        o += b64[v >> 12 & 63];
        o += i + 1 < z.size() ? b64[v >> 6 & 63] : '=';
        o += i + 2 < z.size() ? b64[v & 63] : '=';
    }
    return o;
}

VkPipeline MakePipeline(const PipeRecord& k, VkShaderModule vs, VkShaderModule gs, VkShaderModule ps) {
    VkPipelineShaderStageCreateInfo st[3]{};
    uint32_t nst = 0;
    auto stage = [&](VkShaderStageFlagBits s, VkShaderModule m) {
        st[nst].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        st[nst].stage = s;
        st[nst].module = m;
        st[nst++].pName = "main";
    };
    stage(VK_SHADER_STAGE_VERTEX_BIT, vs);
    if (gs) stage(VK_SHADER_STAGE_GEOMETRY_BIT, gs);
    if (ps) stage(VK_SHADER_STAGE_FRAGMENT_BIT, ps);

    bool corners = PointsAsQuads(D3D11_PRIMITIVE_TOPOLOGY(k.topology));
    VkVertexInputBindingDescription vb[16];
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    for (uint32_t i = 0; i < 16; i++)
        if (k.slots >> i & 1)
            vb[vi.vertexBindingDescriptionCount++] = {i, k.stride[i], corners ? VK_VERTEX_INPUT_RATE_INSTANCE
                                                                              : VK_VERTEX_INPUT_RATE_VERTEX};
    vi.pVertexBindingDescriptions = vb;
    vi.vertexAttributeDescriptionCount = k.nattrs;
    vi.pVertexAttributeDescriptions = k.attrs;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = corners ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : VkPrimitiveTopology(k.topology - 1);  // the same order
    ia.primitiveRestartEnable = k.topology == D3D_PRIMITIVE_TOPOLOGY_LINESTRIP || k.topology == D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.depthClampEnable = !k.clip && g.feat.depthClamp;
    rs.polygonMode = k.fill == D3D11_FILL_WIREFRAME && g.feat.fillModeNonSolid ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
    rs.cullMode = k.cull == D3D11_CULL_BACK ? VK_CULL_MODE_BACK_BIT : k.cull == D3D11_CULL_FRONT ? VK_CULL_MODE_FRONT_BIT : 0;
    rs.frontFace = k.ccw ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    rs.depthBiasEnable = k.bias;
    rs.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    if (k.depth) {
        ds.depthTestEnable = k.ztest;
        ds.depthWriteEnable = k.zwrite;
        ds.depthCompareOp = VkCompareOp(k.zfunc);
        ds.stencilTestEnable = k.stencil;
        ds.front = k.front;
        ds.back = k.back;
    }
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = k.color ? 1 : 0;
    cb.pAttachments = &k.blend;
    const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
                                  VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_DEPTH_BIAS};
    VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = 5;
    dy.pDynamicStates = dyn;
    PassKey pk{k.color, k.depth, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_LOAD_OP_LOAD, 0};
    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    ci.stageCount = nst;
    ci.pStages = st;
    ci.pVertexInputState = &vi;
    ci.pInputAssemblyState = &ia;
    ci.pViewportState = &vp;
    ci.pRasterizationState = &rs;
    ci.pMultisampleState = &ms;
    ci.pDepthStencilState = &ds;
    ci.pColorBlendState = &cb;
    ci.pDynamicState = &dy;
    ci.layout = g.pipe_layout;
    {
        Lock lock(g_mu);  // the table of passes; the game's thread has it already
        ci.renderPass = RenderPass(pk);
    }
    VkPipeline p = VK_NULL_HANDLE;
    Check(vkCreateGraphicsPipelines(g.dev, g.pipe_cache, 1, &ci, nullptr, &p), "vkCreateGraphicsPipelines");
    return p;
}

// the pipeline of what is set now: made ahead, or made here
VkPipeline FindPipeline(const PipeKey& k) {
    auto* vs = static_cast<Vs*>(C.vs.Get());
    auto* gs = static_cast<Gs*>(C.gs.Get());
    auto* ps = static_cast<Ps*>(C.ps.Get());
    PipeRecord r;
    std::memset(&r, 0, sizeof(r));
    r.vs = vs->content;
    r.gs = gs ? gs->content : 0;
    r.ps = ps ? ps->content : 0;
    if (auto* il = static_cast<Layout*>(C.il.Get())) {
        r.nattrs = uint32_t(std::min<size_t>(il->attrs.size(), 16));
        std::copy_n(il->attrs.begin(), r.nattrs, r.attrs);
        r.slots = il->slots;
    }
    std::memcpy(r.stride, k.stride, sizeof(r.stride));
    r.blend.colorWriteMask = 15;
    if (C.bs) r.blend = static_cast<BlendObj*>(C.bs.Get())->s;
    if (!ps) r.blend.colorWriteMask = 0;
    r.color = k.color;
    r.depth = k.depth;
    if (k.depth && !C.dsv) {
        r.zfunc = VK_COMPARE_OP_ALWAYS;
    } else if (k.depth) {
        D3D11_DEPTH_STENCIL_DESC dd{TRUE, D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_LESS, FALSE, 255, 255, {}, {}};
        if (C.dss) dd = static_cast<DepthObj*>(C.dss.Get())->d;
        r.ztest = dd.DepthEnable != 0;
        r.zwrite = dd.DepthEnable && dd.DepthWriteMask;
        r.zfunc = uint8_t(Cmp(dd.DepthFunc));
        r.stencil = dd.StencilEnable != 0;
        auto face = [&](const D3D11_DEPTH_STENCILOP_DESC& o) {
            return VkStencilOpState{Sop(o.StencilFailOp), Sop(o.StencilPassOp), Sop(o.StencilDepthFailOp), Cmp(o.StencilFunc),
                                    dd.StencilReadMask, dd.StencilWriteMask, 0};
        };
        r.front = face(dd.FrontFace);
        r.back = face(dd.BackFace);
    }
    r.topology = k.topology;
    r.fill = k.fill;
    r.cull = k.cull;
    r.ccw = k.ccw;
    r.clip = k.clip;
    r.bias = k.bias;
    {
        std::lock_guard lock(g_ahead_mu);
        auto it = g_ahead.find(r);
        if (it != g_ahead.end()) {
            // MakePipeline takes g_mu for a moment, which this thread has: what is only begun is made here instead
            if (it->second) return it->second;
        } else {
            g_ahead.emplace(r, VkPipeline(VK_NULL_HANDLE));
            if (g_pipes_out && g_ahead.size() <= kPipesMost) {
                g_pipes_share.push_back(PipeLine(r));
                std::fwrite(&r, sizeof(r), 1, g_pipes_out);
                std::fflush(g_pipes_out);
            }
        }
    }
    static const bool perf = std::getenv("XBE_PERF") != nullptr;
    auto t0 = std::chrono::steady_clock::now();
    VkPipeline p = MakePipeline(r, vs->mod, gs ? gs->mod : VK_NULL_HANDLE, ps ? ps->mod : VK_NULL_HANDLE);
    if (perf)
        LOGR("vulkan: a pipeline made while drawing, %.1f ms",
             std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    return p;
}

VkPipeline Pipeline() {
    PipeKey k;
    std::memset(&k, 0, sizeof(k));
    auto id = [](auto* o) { return o ? o->id : uint64_t(0); };
    k.vs = id(static_cast<Vs*>(C.vs.Get()));
    k.gs = id(static_cast<Gs*>(C.gs.Get()));
    k.ps = id(static_cast<Ps*>(C.ps.Get()));
    k.bs = id(static_cast<BlendObj*>(C.bs.Get()));
    if (C.rtv) k.color = C.rtv.Get() ? static_cast<Rtv*>(C.rtv.Get())->res->vk->fmt : 0;
    if (C.dsv) {
        k.depth = static_cast<Dsv*>(C.dsv.Get())->res->vk->fmt;
        k.ds = id(static_cast<DepthObj*>(C.dss.Get()));
    } else if (InPass() && g_pass.dsv) {
        k.depth = static_cast<Dsv*>(g_pass.dsv.Get())->res->vk->fmt;
        k.ds = ~0ull;  // no test, no write
    }
    if (auto* il = static_cast<Layout*>(C.il.Get())) {
        k.layout = il->content;
        for (uint32_t i = 0; i < 16; i++)
            if (il->slots >> i & 1) k.stride[i] = uint16_t(C.stride[i]);
    }
    k.topology = uint8_t(C.topology);
    k.fill = D3D11_FILL_SOLID;
    k.cull = D3D11_CULL_BACK;
    k.clip = 1;
    if (auto* rs = static_cast<RasterObj*>(C.rs.Get())) {
        k.fill = uint8_t(rs->d.FillMode);
        k.cull = uint8_t(rs->d.CullMode);
        k.ccw = rs->d.FrontCounterClockwise != 0;
        k.clip = rs->d.DepthClipEnable != 0;
        k.bias = rs->d.DepthBias || rs->d.SlopeScaledDepthBias != 0;
    }
    static PipeKey last;  // most draws use the pipeline of the one before
    static VkPipeline last_pipe = VK_NULL_HANDLE;
    if (last_pipe && k == last) return last_pipe;
    auto it = g_pipes.find(k);
    if (it == g_pipes.end()) it = g_pipes.emplace(k, FindPipeline(k)).first;
    last = k;
    last_pipe = it->second;
    return it->second;
}

// ---- draws ---------------------------------------------------------------------------------------------------------

ComPtr<ID3D11Buffer> g_no_buffer;                 // zeroes for a constant or vertex buffer left unbound
ComPtr<ID3D11ShaderResourceView> g_no_texture[4];  // by TexDim: transparent black
ComPtr<ID3D11SamplerState> g_no_sampler;

VkDescriptorSet DescriptorSet(const SetKey& k, Srv* const views[kTextureSlots], SamplerObj* const smp[kTextureSlots]) {
    Batch& b = Cur();
    if (auto it = b.sets.find(k); it != b.sets.end()) return it->second;
    VkDescriptorSet set = VK_NULL_HANDLE;
    for (;; b.pool_i++) {
        if (b.pool_i == b.pools.size()) {
            constexpr uint32_t kSets = 512;
            const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, kSets * kUboSlots},
                                                  {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kSets * kTextureSlots},
                                                  {VK_DESCRIPTOR_TYPE_SAMPLER, kSets * kTextureSlots}};
            VkDescriptorPoolCreateInfo pc{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            pc.maxSets = kSets;
            pc.poolSizeCount = 3;
            pc.pPoolSizes = sizes;
            VkDescriptorPool p = VK_NULL_HANDLE;
            Check(vkCreateDescriptorPool(g.dev, &pc, nullptr, &p), "vkCreateDescriptorPool");
            if (!p) return VK_NULL_HANDLE;
            b.pools.push_back(p);
        }
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = b.pools[b.pool_i];
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &g.set_layout;
        if (vkAllocateDescriptorSets(g.dev, &ai, &set) == VK_SUCCESS) break;
    }
    VkDescriptorBufferInfo bi[kUboSlots];
    VkDescriptorImageInfo ti[kTextureSlots]{}, si[kTextureSlots]{};
    for (uint32_t i = 0; i < kUboSlots; i++) bi[i] = {k.ubo[i], 0, k.range[i]};
    for (uint32_t i = 0; i < kTextureSlots; i++) {
        ti[i].imageView = views[i]->view;
        ti[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        si[i].sampler = smp[i]->s;
    }
    // the constant buffers are of different stages, so each has a write of its own
    VkWriteDescriptorSet w[kUboSlots + 2]{};
    for (auto& x : w) {
        x.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        x.dstSet = set;
    }
    for (uint32_t i = 0; i < kUboSlots; i++) {
        w[i].dstBinding = i;
        w[i].descriptorCount = 1;
        w[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        w[i].pBufferInfo = &bi[i];
    }
    VkWriteDescriptorSet &wt = w[kUboSlots], &ws = w[kUboSlots + 1];
    wt.dstBinding = kBindTexture;
    wt.descriptorCount = kTextureSlots;
    wt.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    wt.pImageInfo = ti;
    ws.dstBinding = kBindSampler;
    ws.descriptorCount = kTextureSlots;
    ws.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    ws.pImageInfo = si;
    vkUpdateDescriptorSets(g.dev, kUboSlots + 2, w, 0, nullptr);
    b.sets.emplace(k, set);
    return set;
}

// a constant buffer's bytes where this batch can read them
bool StreamConstants(Resource& r) {
    if (!r.dirty && r.streamed_serial == Cur().serial) return true;
    if (!Stream(r.shadow.size(), g.props.limits.minUniformBufferOffsetAlignment, r.streamed)) return false;
    std::memcpy(r.streamed.p, r.shadow.data(), r.shadow.size());
    r.streamed_serial = Cur().serial;
    r.dirty = false;
    return true;
}

bool PrepareDraw(bool indexed) {
    if (!C.vs || !C.topology || C.vp.Width <= 0 || C.vp.Height <= 0) return false;
    if (!C.rtv && !C.dsv) return false;
    Cur();
    auto* ps = static_cast<Ps*>(C.ps.Get());
    Resource* rt = C.rtv ? static_cast<Rtv*>(C.rtv.Get())->res->vk : nullptr;
    Resource* ds = C.dsv ? static_cast<Dsv*>(C.dsv.Get())->res->vk : nullptr;

    // textures first: getting one ready may end the pass
    Srv* views[kTextureSlots];
    SamplerObj* smp[kTextureSlots];
    for (uint32_t i = 0; i < kTextureSlots; i++) {
        TexDim dim = ps ? TexDim(ps->h.dims[i]) : kDimNone;
        auto* v = static_cast<Srv*>(C.srv[i].Get());
        // one the shader does not read, of another kind, or being drawn to reads as nothing
        if (!dim || !v || v->dim != dim || v->res->vk == rt || v->res->vk == ds)
            v = static_cast<Srv*>(g_no_texture[dim ? dim : kDim2D].Get());
        FlushClear(*v->res->vk);
        To(*v->res->vk, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        views[i] = v;
        smp[i] = static_cast<SamplerObj*>(C.smp[i] ? C.smp[i].Get() : g_no_sampler.Get());
    }
    SetKey sk;
    std::memset(&sk, 0, sizeof(sk));
    uint32_t dyn[kUboSlots];
    for (uint32_t i = 0; i < kUboSlots; i++) {
        Resource* r = (C.cb[i] ? C.cb[i] : g_no_buffer)->vk;
        if (r->shadow.empty()) r = g_no_buffer->vk;
        if (!StreamConstants(*r)) return false;
        sk.ubo[i] = r->streamed.buf;
        sk.range[i] = r->shadow.size();
        dyn[i] = uint32_t(r->streamed.off);
    }
    for (uint32_t i = 0; i < kTextureSlots; i++) {
        sk.view[i] = views[i]->id;
        sk.sampler[i] = smp[i]->id;
    }
    VkDescriptorSet set = DescriptorSet(sk, views, smp);
    VkPipeline pipe = Pipeline();
    if (!set || !pipe || !BeginPass()) return false;

    VkCommandBuffer cmd = Main();
    if (pipe != g_bound.pipe) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    g_bound.pipe = pipe;
    if (set != g_bound.set || std::memcmp(dyn, g_bound.dyn, sizeof(dyn))) {
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g.pipe_layout, 0, 1, &set, kUboSlots, dyn);
        g_bound.set = set;
        std::memcpy(g_bound.dyn, dyn, sizeof(dyn));
    }
    // D3D's clip space has y up: a viewport of negative height
    VkViewport vp{C.vp.TopLeftX, C.vp.TopLeftY + C.vp.Height, C.vp.Width, -C.vp.Height, C.vp.MinDepth, C.vp.MaxDepth};
    if (std::memcmp(&vp, &g_bound.vp, sizeof(vp))) vkCmdSetViewport(cmd, 0, 1, &vp);
    g_bound.vp = vp;
    int32_t tw = int32_t(rt ? rt->w : ds->w), th = int32_t(rt ? rt->h : ds->h);
    auto* rs = static_cast<RasterObj*>(C.rs.Get());
    RECT r = rs && rs->d.ScissorEnable ? C.scissor : RECT{0, 0, tw, th};
    int32_t x0 = std::clamp(r.left, 0, tw), y0 = std::clamp(r.top, 0, th);
    VkRect2D sc{{x0, y0}, {uint32_t(std::max(std::min(r.right, tw) - x0, 0)), uint32_t(std::max(std::min(r.bottom, th) - y0, 0))}};
    if (std::memcmp(&sc, &g_bound.sc, sizeof(sc))) vkCmdSetScissor(cmd, 0, 1, &sc);
    g_bound.sc = sc;
    if (std::memcmp(C.factor, g_bound.factor, sizeof(C.factor))) vkCmdSetBlendConstants(cmd, C.factor);
    std::memcpy(g_bound.factor, C.factor, sizeof(C.factor));
    if (C.ref != g_bound.ref) vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, C.ref);
    g_bound.ref = C.ref;
    float bias[3] = {};
    if (rs) {
        bias[0] = float(rs->d.DepthBias);
        bias[2] = rs->d.SlopeScaledDepthBias;
    }
    if (std::memcmp(bias, g_bound.bias, sizeof(bias))) vkCmdSetDepthBias(cmd, bias[0], bias[1], bias[2]);
    std::memcpy(g_bound.bias, bias, sizeof(bias));

    auto current = [](ID3D11Buffer* b) -> Backing* {
        Resource* r = b ? b->vk : nullptr;
        if (!r || r->backings.empty()) r = g_no_buffer->vk;
        Backing& k = r->backings[r->backing];
        k.serial = g_cur->serial;
        return &k;
    };
    if (auto* il = static_cast<Layout*>(C.il.Get())) {
        for (uint32_t i = 0; i < 16; i++) {
            if (!(il->slots >> i & 1)) continue;
            VkBuffer b = current(C.vb[i].Get())->b.buf;
            VkDeviceSize off = C.vb[i] ? C.vb_off[i] : 0;
            if (b == g_bound.vb[i] && off == g_bound.vb_off[i]) continue;
            vkCmdBindVertexBuffers(cmd, i, 1, &b, &off);
            g_bound.vb[i] = b;
            g_bound.vb_off[i] = off;
        }
    }
    if (indexed) {
        if (!C.ib) return false;
        VkBuffer b = current(C.ib.Get())->b.buf;
        VkIndexType t = C.ib_fmt == DXGI_FORMAT_R32_UINT ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
        if (b != g_bound.ib || C.ib_off != g_bound.ib_off || t != g_bound.ib_type) vkCmdBindIndexBuffer(cmd, b, C.ib_off, t);
        g_bound.ib = b;
        g_bound.ib_off = C.ib_off;
        g_bound.ib_type = t;
    }
    return true;
}

// draws inside an occlusion query count into a slot each: a Vulkan query cannot span render passes
struct CountedDraw {
    VkQueryPool pool = VK_NULL_HANDLE;
    uint32_t slot = 0;
    CountedDraw() {
        if (!C.query) return;
        Batch& b = *g_cur;
        if (b.query_n % kQuerySlots == 0) {
            if (b.query_n / kQuerySlots == b.query_pools.size()) {
                VkQueryPoolCreateInfo qc{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
                qc.queryType = VK_QUERY_TYPE_OCCLUSION;
                qc.queryCount = kQuerySlots;
                VkQueryPool p = VK_NULL_HANDLE;
                Check(vkCreateQueryPool(g.dev, &qc, nullptr, &p), "vkCreateQueryPool");
                if (!p) return;
                b.query_pools.push_back(p);
            }
            vkCmdResetQueryPool(Up(), b.query_pools[b.query_n / kQuerySlots], 0, kQuerySlots);
        }
        pool = b.query_pools[b.query_n / kQuerySlots];
        slot = b.query_n++ % kQuerySlots;
        b.queries.push_back(C.query);
        vkCmdBeginQuery(b.main, pool, slot, g.feat.occlusionQueryPrecise ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
    }
    ~CountedDraw() {
        if (pool) vkCmdEndQuery(g_cur->main, pool, slot);
    }
};

void ClearInPass(VkImageAspectFlags what, const VkClearValue& v, const VkClearRect* r, uint32_t n) {
    VkClearAttachment a{what, 0, v};
    vkCmdClearAttachments(Main(), 1, &a, n, r);
}

template <class T, class U>
void Give(const ComPtr<T>& from, U** out) {
    if (from) from->AddRef();
    *out = from.Get();
}

// set again to the same thing on most draws: then no reference is counted
template <class T>
void Set(ComPtr<T>& to, T* p) {
    if (to.Get() != p) to = p;
}

struct Threading final : Com<ID3D11Multithread> {
    BOOL SetMultithreadProtected(BOOL) override { return TRUE; }  // always is
};

struct Context final : Child<ID3D11DeviceContext1> {
    HRESULT QueryInterface(REFIID iid, void** out) override {
        if (iid == IidOf<ID3D11Multithread>()) {
            *out = static_cast<ID3D11Multithread*>(new Threading);
            return S_OK;
        }
        return Com::QueryInterface(iid, out);
    }
    bool Is(REFIID i) const override { return Com::Is(i) || i == IidOf<ID3D11DeviceContext>(); }

    void IASetInputLayout(ID3D11InputLayout* l) override { Lock k(g_mu); Set(C.il, l); }
    void IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY t) override { Lock k(g_mu); C.topology = t; }
    void IASetVertexBuffers(UINT first, UINT n, ID3D11Buffer* const* b, const UINT* stride, const UINT* off) override {
        Lock k(g_mu);
        for (UINT i = 0; i < n && first + i < 16; i++) {
            Set(C.vb[first + i], b[i]);
            C.stride[first + i] = stride[i];
            C.vb_off[first + i] = off[i];
        }
    }
    void IASetIndexBuffer(ID3D11Buffer* b, DXGI_FORMAT f, UINT off) override {
        Lock k(g_mu);
        Set(C.ib, b);
        C.ib_fmt = f;
        C.ib_off = off;
    }
    void VSSetShader(ID3D11VertexShader* s, ID3D11ClassInstance* const*, UINT) override { Lock k(g_mu); Set(C.vs, s); }
    void GSSetShader(ID3D11GeometryShader* s, ID3D11ClassInstance* const*, UINT) override { Lock k(g_mu); Set(C.gs, s); }
    void PSSetShader(ID3D11PixelShader* s, ID3D11ClassInstance* const*, UINT) override { Lock k(g_mu); Set(C.ps, s); }
    void SetCb(Stage st, UINT first, UINT n, ID3D11Buffer* const* b) {
        Lock k(g_mu);
        for (UINT i = 0; i < n && first + i < kUbosPerStage; i++) Set(C.cb[st * kUbosPerStage + first + i], b[i]);
    }
    void VSSetConstantBuffers(UINT f, UINT n, ID3D11Buffer* const* b) override { SetCb(kStageVertex, f, n, b); }
    void GSSetConstantBuffers(UINT f, UINT n, ID3D11Buffer* const* b) override { SetCb(kStageGeometry, f, n, b); }
    void PSSetConstantBuffers(UINT f, UINT n, ID3D11Buffer* const* b) override { SetCb(kStagePixel, f, n, b); }
    void PSSetShaderResources(UINT f, UINT n, ID3D11ShaderResourceView* const* v) override {
        Lock k(g_mu);
        for (UINT i = 0; i < n && f + i < kTextureSlots; i++) Set(C.srv[f + i], v[i]);
    }
    void PSSetSamplers(UINT f, UINT n, ID3D11SamplerState* const* s) override {
        Lock k(g_mu);
        for (UINT i = 0; i < n && f + i < kTextureSlots; i++) Set(C.smp[f + i], s[i]);
    }
    void RSSetState(ID3D11RasterizerState* s) override { Lock k(g_mu); Set(C.rs, s); }
    void RSSetViewports(UINT n, const D3D11_VIEWPORT* v) override { Lock k(g_mu); C.vp = n ? v[0] : D3D11_VIEWPORT{}; }
    void RSSetScissorRects(UINT n, const D3D11_RECT* r) override { Lock k(g_mu); C.scissor = n ? r[0] : D3D11_RECT{}; }
    void OMSetRenderTargets(UINT n, ID3D11RenderTargetView* const* rtv, ID3D11DepthStencilView* dsv) override {
        Lock k(g_mu);
        C.rtv = n && rtv ? rtv[0] : nullptr;
        C.dsv = dsv;
    }
    void OMSetBlendState(ID3D11BlendState* s, const FLOAT f[4], UINT) override {
        Lock k(g_mu);
        Set(C.bs, s);
        for (int i = 0; i < 4; i++) C.factor[i] = f ? f[i] : 1;
    }
    void OMSetDepthStencilState(ID3D11DepthStencilState* s, UINT ref) override {
        Lock k(g_mu);
        C.dss = s;
        C.ref = ref;
    }

    void IAGetInputLayout(ID3D11InputLayout** l) override { Give(C.il, l); }
    void IAGetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY* t) override { *t = C.topology; }
    void IAGetVertexBuffers(UINT first, UINT n, ID3D11Buffer** b, UINT* stride, UINT* off) override {
        for (UINT i = 0; i < n && first + i < 16; i++) {
            Give(C.vb[first + i], &b[i]);
            stride[i] = C.stride[first + i];
            off[i] = C.vb_off[first + i];
        }
    }
    void IAGetIndexBuffer(ID3D11Buffer** b, DXGI_FORMAT* f, UINT* off) override {
        Give(C.ib, b);
        *f = C.ib_fmt;
        *off = C.ib_off;
    }
    void VSGetShader(ID3D11VertexShader** s, ID3D11ClassInstance**, UINT* n) override { Give(C.vs, s); if (n) *n = 0; }
    void GSGetShader(ID3D11GeometryShader** s, ID3D11ClassInstance**, UINT* n) override { Give(C.gs, s); if (n) *n = 0; }
    void PSGetShader(ID3D11PixelShader** s, ID3D11ClassInstance**, UINT* n) override { Give(C.ps, s); if (n) *n = 0; }
    void VSGetConstantBuffers(UINT f, UINT n, ID3D11Buffer** b) override {
        for (UINT i = 0; i < n; i++) Give(C.cb[kStageVertex * kUbosPerStage + f + i], &b[i]);
    }
    void PSGetShaderResources(UINT f, UINT n, ID3D11ShaderResourceView** v) override {
        for (UINT i = 0; i < n; i++) Give(C.srv[f + i], &v[i]);
    }
    void PSGetSamplers(UINT f, UINT n, ID3D11SamplerState** s) override {
        for (UINT i = 0; i < n; i++) Give(C.smp[f + i], &s[i]);
    }
    void RSGetState(ID3D11RasterizerState** s) override { Give(C.rs, s); }
    void RSGetViewports(UINT* n, D3D11_VIEWPORT* v) override {
        if (v && *n) v[0] = C.vp;
        *n = 1;
    }
    void RSGetScissorRects(UINT* n, D3D11_RECT* r) override {
        if (r && *n) r[0] = C.scissor;
        *n = 1;
    }
    void OMGetBlendState(ID3D11BlendState** s, FLOAT f[4], UINT* mask) override {
        Give(C.bs, s);
        std::memcpy(f, C.factor, sizeof(C.factor));
        *mask = ~0u;
    }
    void OMGetDepthStencilState(ID3D11DepthStencilState** s, UINT* ref) override {
        Give(C.dss, s);
        *ref = C.ref;
    }

    void Draw(UINT n, UINT first) override {
        Lock k(g_mu);
        if (!n || !PrepareDraw(false)) return;
        CountedDraw count;
        if (PointsAsQuads(C.topology)) vkCmdDraw(Main(), 4, n, 0, first);
        else vkCmdDraw(Main(), n, 1, first, 0);
    }
    void DrawIndexed(UINT n, UINT first, INT base) override {
        Lock k(g_mu);
        if (!n || !PrepareDraw(true)) return;
        CountedDraw count;
        vkCmdDrawIndexed(Main(), n, 1, first, base, 0);
    }
    void ClearRenderTargetView(ID3D11RenderTargetView* v, const FLOAT c[4]) override {
        Lock k(g_mu);
        Resource& r = *static_cast<Rtv*>(v)->res->vk;
        VkClearValue cv{};
        std::memcpy(cv.color.float32, c, 16);
        if (g_pass.on && g_pass.rtv.Get() == v) {
            VkClearRect whole{{{0, 0}, {r.w, r.h}}, 0, 1};
            if (g_pass.dsv) {  // the pass covers what both targets have
                Resource& d = *static_cast<Dsv*>(g_pass.dsv.Get())->res->vk;
                whole.rect.extent = {std::min(r.w, d.w), std::min(r.h, d.h)};
            }
            ClearInPass(VK_IMAGE_ASPECT_COLOR_BIT, cv, &whole, 1);
            return;
        }
        r.clear = VK_IMAGE_ASPECT_COLOR_BIT;
        r.clear_value[0] = cv;
    }
    void ClearDepthStencilView(ID3D11DepthStencilView* v, UINT flags, FLOAT depth, UINT8 stencil) override {
        Lock k(g_mu);
        Resource& r = *static_cast<Dsv*>(v)->res->vk;
        VkImageAspectFlags what = (flags & D3D11_CLEAR_DEPTH ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) |
                                  (flags & D3D11_CLEAR_STENCIL ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        if (!what) return;
        VkClearValue cv{};
        cv.depthStencil = {depth, stencil};
        if (g_pass.on && g_pass.dsv.Get() == v) {
            VkClearRect whole{{{0, 0}, {r.w, r.h}}, 0, 1};
            if (g_pass.rtv) {
                Resource& c = *static_cast<Rtv*>(g_pass.rtv.Get())->res->vk;
                whole.rect.extent = {std::min(r.w, c.w), std::min(r.h, c.h)};
            }
            ClearInPass(what, cv, &whole, 1);
            return;
        }
        r.clear |= what;
        if (what & VK_IMAGE_ASPECT_DEPTH_BIT) r.clear_value[1].depthStencil.depth = depth;
        if (what & VK_IMAGE_ASPECT_STENCIL_BIT) r.clear_value[1].depthStencil.stencil = stencil;
    }
    void ClearView(ID3D11View* v, const FLOAT c[4], const D3D11_RECT* rects, UINT n) override {
        Lock k(g_mu);
        auto* rtv = static_cast<Rtv*>(static_cast<ID3D11RenderTargetView*>(v));
        Resource& r = *rtv->res->vk;
        VkClearValue cv{};
        std::memcpy(cv.color.float32, c, 16);
        // in a pass of its own when the view is not the one being drawn to
        ComPtr<ID3D11RenderTargetView> rt = C.rtv;
        ComPtr<ID3D11DepthStencilView> ds = C.dsv;
        if (!(g_pass.on && g_pass.rtv.Get() == rtv)) {
            C.rtv = rtv;
            C.dsv = nullptr;
            BeginPass();
            C.rtv = rt;
            C.dsv = ds;
        }
        uint32_t w = r.w, h = r.h;
        if (g_pass.dsv) {
            Resource& d = *static_cast<Dsv*>(g_pass.dsv.Get())->res->vk;
            w = std::min(w, d.w);
            h = std::min(h, d.h);
        }
        std::vector<VkClearRect> list;
        for (UINT i = 0; i < n; i++) {
            int32_t x0 = std::clamp(rects[i].left, 0, int32_t(w)), y0 = std::clamp(rects[i].top, 0, int32_t(h));
            int32_t x1 = std::clamp(rects[i].right, 0, int32_t(w)), y1 = std::clamp(rects[i].bottom, 0, int32_t(h));
            if (x1 > x0 && y1 > y0) list.push_back({{{x0, y0}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}}, 0, 1});
        }
        if (!list.empty()) ClearInPass(VK_IMAGE_ASPECT_COLOR_BIT, cv, list.data(), uint32_t(list.size()));
    }

    HRESULT Map(ID3D11Resource* res, UINT, D3D11_MAP mode, UINT flags, D3D11_MAPPED_SUBRESOURCE* m) override {
        Lock k(g_mu);
        Resource& r = *res->vk;
        *m = {};
        if (r.kind == Resource::kStaging) {
            if (r.serial > g_done) Poll();
            if (r.serial > g_done) {
                if (flags & D3D11_MAP_FLAG_DO_NOT_WAIT) return DXGI_ERROR_WAS_STILL_DRAWING;
                WaitSerial(r.serial);
            }
            *m = {r.host.p, r.pitch, r.pitch * r.h};
            return S_OK;
        }
        if (r.kind != Resource::kBuffer) return E_NOTIMPL;
        if (!r.shadow.empty()) {
            r.dirty = true;
            *m = {r.shadow.data(), r.bytes, r.bytes};
            return S_OK;
        }
        if (mode == D3D11_MAP_WRITE_DISCARD && r.backings[r.backing].serial > g_done) {
            Poll();
            size_t i = 0;
            while (i < r.backings.size() && r.backings[i].serial > g_done) i++;
            if (i == r.backings.size()) {
                Backing b;
                if (!MakeHostBuffer(r.bytes, r.usage, false, b.b)) {
                    WaitSerial(r.backings[r.backing].serial);
                    i = r.backing;
                } else {
                    r.backings.push_back(b);
                }
            }
            r.backing = i;
        }
        *m = {r.backings[r.backing].b.p, r.bytes, r.bytes};
        return S_OK;
    }
    void Unmap(ID3D11Resource*, UINT) override {}
    void UpdateSubresource(ID3D11Resource* res, UINT sub, const D3D11_BOX* box, const void* data, UINT pitch,
                           UINT slice) override {
        Lock k(g_mu);
        Resource& r = *res->vk;
        if (r.kind == Resource::kBuffer) {
            if (!r.shadow.empty() && !box) {
                std::memcpy(r.shadow.data(), data, r.bytes);
                r.dirty = true;
            }
            return;
        }
        Upload(r, sub, box, data, pitch, slice);
    }
    void CopyResource(ID3D11Resource* dst, ID3D11Resource* src) override {
        Lock k(g_mu);
        Resource &d = *dst->vk, &s = *src->vk;
        d.clear = 0;
        if (d.kind == Resource::kStaging) return CopyRegion(d, 0, 0, 0, 0, s, 0, nullptr);
        for (uint32_t i = 0; i < s.mips * s.layers; i++) CopyRegion(d, i, 0, 0, 0, s, i, nullptr);
    }
    void CopySubresourceRegion(ID3D11Resource* dst, UINT dsub, UINT x, UINT y, UINT z, ID3D11Resource* src, UINT ssub,
                               const D3D11_BOX* box) override {
        Lock k(g_mu);
        CopyRegion(*dst->vk, dsub, x, y, z, *src->vk, ssub, box);
    }

    void Begin(ID3D11Query* q) override {
        Lock k(g_mu);
        // a query used again starts from nothing, its last results having been read
        static_cast<Query*>(q)->samples = 0;
        C.query = q;
    }
    void End(ID3D11Query* q) override {
        Lock k(g_mu);
        if (C.query.Get() == q) C.query = nullptr;
        auto* query = static_cast<Query*>(q);
        query->serial = g_cur && g_cur->recorded ? g_cur->serial : g_submitted.load();
        // a present's: when the frame is drawn, not when the screen gave an image to show it in
        if (query->type == D3D11_QUERY_EVENT && query->serial == g_shown) query->serial = g_drawn;
    }
    HRESULT GetData(ID3D11Query* query, void* data, UINT size, UINT flags) override {
        auto* q = static_cast<Query*>(query);
        if (q->serial > g_done) {
            Lock k(g_mu);
            if (!(flags & D3D11_ASYNC_GETDATA_DONOTFLUSH) && g_cur && q->serial >= g_cur->serial) Submit();
            Poll();
            if (q->serial > g_done) return S_FALSE;
        }
        if (q->type == D3D11_QUERY_EVENT) {
            BOOL yes = TRUE;
            if (data) std::memcpy(data, &yes, std::min<size_t>(size, sizeof(yes)));
        } else if (data) {
            Lock k(g_mu);
            std::memcpy(data, &q->samples, std::min<size_t>(size, 8));
        }
        return S_OK;
    }
    void Flush() override {
        Lock k(g_mu);
        if (g_cur && g_cur->recorded) Submit();
    }
};

// ---- the device ----------------------------------------------------------------------------------------------------

struct DxgiDevice final : Com<IDXGIDevice> {
    HRESULT GetParent(REFIID, void** out) override { return GetAdapter(reinterpret_cast<IDXGIAdapter**>(out)); }
    HRESULT GetAdapter(IDXGIAdapter** out) override;
};

struct Device final : Com<ID3D11Device> {
    HRESULT QueryInterface(REFIID iid, void** out) override {
        if (iid == IidOf<IDXGIDevice>()) {
            *out = static_cast<IDXGIDevice*>(new DxgiDevice);
            return S_OK;
        }
        return Com::QueryInterface(iid, out);
    }
    D3D_FEATURE_LEVEL GetFeatureLevel() override { return D3D_FEATURE_LEVEL_11_0; }

    HRESULT CreateBuffer(const D3D11_BUFFER_DESC* d, const D3D11_SUBRESOURCE_DATA* init, ID3D11Buffer** out) override {
        *out = nullptr;
        ComPtr<Buffer> b;
        b.Attach(new Buffer);
        b->desc = *d;
        Resource& r = b->r;
        r.bytes = d->ByteWidth;
        if (d->BindFlags & D3D11_BIND_CONSTANT_BUFFER) {
            r.shadow.resize(d->ByteWidth);
            if (init) std::memcpy(r.shadow.data(), init->pSysMem, d->ByteWidth);
        }
        if (d->BindFlags & (D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER)) {
            r.usage = (d->BindFlags & D3D11_BIND_VERTEX_BUFFER ? VK_BUFFER_USAGE_VERTEX_BUFFER_BIT : 0) |
                      (d->BindFlags & D3D11_BIND_INDEX_BUFFER ? VK_BUFFER_USAGE_INDEX_BUFFER_BIT : 0);
            Backing k;
            if (!MakeHostBuffer(d->ByteWidth, r.usage, false, k.b)) return E_OUTOFMEMORY;
            if (init) std::memcpy(k.b.p, init->pSysMem, d->ByteWidth);
            r.backings.push_back(k);
        }
        *out = b.Detach();
        return S_OK;
    }
    HRESULT CreateTexture2D(const D3D11_TEXTURE2D_DESC* d, const D3D11_SUBRESOURCE_DATA* init, ID3D11Texture2D** out) override {
        *out = nullptr;
        ComPtr<Texture2D> t;
        t.Attach(new Texture2D);
        t->desc = *d;
        if (!t->desc.MipLevels) t->desc.MipLevels = 1;
        Resource& r = t->r;
        if (d->Usage == D3D11_USAGE_STAGING) {
            FormatInfo f = Format(d->Format);
            if (!f.bytes || f.block) return E_INVALIDARG;
            r.kind = Resource::kStaging;
            r.dxgi = d->Format;
            r.w = d->Width;
            r.h = d->Height;
            r.pitch = d->Width * f.bytes;
            if (!MakeHostBuffer(VkDeviceSize(r.pitch) * r.h, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, r.host)) return E_OUTOFMEMORY;
        } else {
            if (!MakeImage(r, d->Format, d->Width, d->Height, 1, t->desc.MipLevels, d->ArraySize, d->BindFlags,
                           d->MiscFlags & D3D11_RESOURCE_MISC_TEXTURECUBE))
                return E_OUTOFMEMORY;
            if (init) {
                Lock k(g_mu);
                for (UINT i = 0; i < r.mips * r.layers; i++)
                    Upload(r, i, nullptr, init[i].pSysMem, init[i].SysMemPitch, init[i].SysMemSlicePitch);
            }
        }
        *out = t.Detach();
        return S_OK;
    }
    HRESULT CreateTexture3D(const D3D11_TEXTURE3D_DESC* d, const D3D11_SUBRESOURCE_DATA* init, ID3D11Texture3D** out) override {
        *out = nullptr;
        ComPtr<Texture3D> t;
        t.Attach(new Texture3D);
        t->desc = *d;
        if (!MakeImage(t->r, d->Format, d->Width, d->Height, d->Depth, std::max(1u, d->MipLevels), 1, d->BindFlags, false))
            return E_OUTOFMEMORY;
        if (init) {
            Lock k(g_mu);
            for (UINT i = 0; i < t->r.mips; i++)
                Upload(t->r, i, nullptr, init[i].pSysMem, init[i].SysMemPitch, init[i].SysMemSlicePitch);
        }
        *out = t.Detach();
        return S_OK;
    }

    template <class V, class I>
    HRESULT MakeView(ID3D11Resource* res, TexDim dim, VkImageAspectFlags aspect, uint32_t base, uint32_t mips, I** out) {
        *out = nullptr;
        if (!res || res->vk->kind != Resource::kImage) return E_INVALIDARG;
        Resource& r = *res->vk;
        ComPtr<V> v;
        v.Attach(new V);
        v->res = res;
        v->dim = dim;
        VkImageViewCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        ci.image = r.img;
        ci.viewType = dim == kDim3D ? VK_IMAGE_VIEW_TYPE_3D : dim == kDimCube ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D;
        ci.format = r.fmt;
        ci.subresourceRange = {aspect, base, std::min(mips, r.mips - base), 0, dim == kDimCube ? 6u : 1u};
        if (VkResult e = vkCreateImageView(g.dev, &ci, nullptr, &v->view); e != VK_SUCCESS) {
            Check(e, "vkCreateImageView");
            v->view = VK_NULL_HANDLE;
            return E_FAIL;
        }
        *out = v.Detach();
        return S_OK;
    }
    HRESULT CreateShaderResourceView(ID3D11Resource* res, const D3D11_SHADER_RESOURCE_VIEW_DESC* d,
                                     ID3D11ShaderResourceView** out) override {
        TexDim dim = kDim2D;
        D3D11_MIPS mips{0, ~0u};
        if (d) {
            dim = d->ViewDimension == D3D11_SRV_DIMENSION_TEXTURE3D     ? kDim3D
                  : d->ViewDimension == D3D11_SRV_DIMENSION_TEXTURECUBE ? kDimCube
                                                                        : kDim2D;
            mips = d->Texture2D;
        }
        bool depth = res && IsDepth(res->vk->dxgi);
        return MakeView<Srv>(res, dim, depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, mips.MostDetailedMip,
                             mips.MipLevels, out);
    }
    HRESULT CreateRenderTargetView(ID3D11Resource* res, const D3D11_RENDER_TARGET_VIEW_DESC*,
                                   ID3D11RenderTargetView** out) override {
        return MakeView<Rtv>(res, kDim2D, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, out);
    }
    HRESULT CreateDepthStencilView(ID3D11Resource* res, const D3D11_DEPTH_STENCIL_VIEW_DESC*,
                                   ID3D11DepthStencilView** out) override {
        return MakeView<Dsv>(res, kDim2D, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, out);
    }

    template <class S, class I>
    HRESULT MakeShader(const void* code, SIZE_T n, uint32_t stage, I** out) {
        *out = nullptr;
        BlobHeader h;
        if (n < sizeof(h)) return E_INVALIDARG;
        std::memcpy(&h, code, sizeof(h));
        if (h.magic != kBlobMagic || h.version != kBlobVersion || h.stage != stage || n < sizeof(h) + size_t(h.words) * 4)
            return E_INVALIDARG;
        std::vector<uint32_t> words(h.words);
        std::memcpy(words.data(), static_cast<const uint8_t*>(code) + sizeof(h), size_t(h.words) * 4);
        ComPtr<S> s;
        s.Attach(new S);
        s->h = h;
        s->content = HashWords(code, n);
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = words.size() * 4;
        ci.pCode = words.data();
        if (VkResult e = vkCreateShaderModule(g.dev, &ci, nullptr, &s->mod); e != VK_SUCCESS) {
            Check(e, "vkCreateShaderModule");
            return E_FAIL;
        }
        *out = s.Detach();
        return S_OK;
    }
    HRESULT CreateVertexShader(const void* c, SIZE_T n, ID3D11ClassLinkage*, ID3D11VertexShader** out) override {
        return MakeShader<Vs>(c, n, kStageVertex, out);
    }
    HRESULT CreateGeometryShader(const void* c, SIZE_T n, ID3D11ClassLinkage*, ID3D11GeometryShader** out) override {
        if (!g.feat.geometryShader) {
            *out = nullptr;
            return E_NOTIMPL;
        }
        return MakeShader<Gs>(c, n, kStageGeometry, out);
    }
    HRESULT CreatePixelShader(const void* c, SIZE_T n, ID3D11ClassLinkage*, ID3D11PixelShader** out) override {
        return MakeShader<Ps>(c, n, kStagePixel, out);
    }
    HRESULT CreateInputLayout(const D3D11_INPUT_ELEMENT_DESC* e, UINT n, const void* code, SIZE_T size,
                              ID3D11InputLayout** out) override {
        *out = nullptr;
        BlobHeader h;
        if (size < sizeof(h)) return E_INVALIDARG;
        std::memcpy(&h, code, sizeof(h));
        if (h.magic != kBlobMagic) return E_INVALIDARG;
        ComPtr<Layout> l;
        l.Attach(new Layout);
        for (UINT i = 0; i < n; i++) {
            for (uint32_t j = 0; j < h.ninputs; j++) {
                if (h.inputs[j].index != e[i].SemanticIndex || strcasecmp(h.inputs[j].name, e[i].SemanticName)) continue;
                VkFormat f = Format(e[i].Format).vk;
                if (!f) return E_INVALIDARG;
                l->attrs.push_back({h.inputs[j].location, e[i].InputSlot, f, e[i].AlignedByteOffset});
                l->slots |= 1u << e[i].InputSlot;
            }
        }
        l->content = HashWords(l->attrs.data(), l->attrs.size() * sizeof(l->attrs[0]));
        *out = l.Detach();
        return S_OK;
    }
    HRESULT CreateBlendState(const D3D11_BLEND_DESC* d, ID3D11BlendState** out) override {
        auto* b = new BlendObj;
        const auto& r = d->RenderTarget[0];
        b->s.blendEnable = r.BlendEnable != 0;
        b->s.srcColorBlendFactor = Factor(r.SrcBlend);
        b->s.dstColorBlendFactor = Factor(r.DestBlend);
        b->s.colorBlendOp = Bop(r.BlendOp);
        b->s.srcAlphaBlendFactor = Factor(r.SrcBlendAlpha);
        b->s.dstAlphaBlendFactor = Factor(r.DestBlendAlpha);
        b->s.alphaBlendOp = Bop(r.BlendOpAlpha);
        b->s.colorWriteMask = r.RenderTargetWriteMask & 15;
        *out = b;
        return S_OK;
    }
    HRESULT CreateDepthStencilState(const D3D11_DEPTH_STENCIL_DESC* d, ID3D11DepthStencilState** out) override {
        auto* s = new DepthObj;
        s->d = *d;
        *out = s;
        return S_OK;
    }
    HRESULT CreateRasterizerState(const D3D11_RASTERIZER_DESC* d, ID3D11RasterizerState** out) override {
        auto* s = new RasterObj;
        s->d = *d;
        *out = s;
        return S_OK;
    }
    HRESULT CreateSamplerState(const D3D11_SAMPLER_DESC* d, ID3D11SamplerState** out) override {
        *out = nullptr;
        auto mode = [](D3D11_TEXTURE_ADDRESS_MODE a) {
            switch (a) {
                case D3D11_TEXTURE_ADDRESS_MIRROR: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
                case D3D11_TEXTURE_ADDRESS_CLAMP: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
                case D3D11_TEXTURE_ADDRESS_BORDER: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
                default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
            }
        };
        uint32_t f = d->Filter;
        bool aniso = (f & 0x40) && d->MaxAnisotropy > 1 && g.feat.samplerAnisotropy;
        VkSamplerCreateInfo ci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        ci.magFilter = f & 4 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        ci.minFilter = f & 0x10 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        ci.mipmapMode = f & 1 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
        ci.addressModeU = mode(d->AddressU);
        ci.addressModeV = mode(d->AddressV);
        ci.addressModeW = mode(d->AddressW);
        ci.mipLodBias = std::clamp(d->MipLODBias, -g.props.limits.maxSamplerLodBias, g.props.limits.maxSamplerLodBias);
        ci.anisotropyEnable = aniso;
        ci.maxAnisotropy = aniso ? std::min(float(d->MaxAnisotropy), g.props.limits.maxSamplerAnisotropy) : 1.0f;
        ci.compareEnable = (f & 0x80) != 0;
        ci.compareOp = Cmp(d->ComparisonFunc);
        ci.minLod = d->MinLOD;
        ci.maxLod = std::max(d->MaxLOD, d->MinLOD);
        // the nearest of the three every driver has; the exact colour where it can be given
        const float* b = d->BorderColor;
        ci.borderColor = b[3] < 0.5f                    ? VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK
                         : b[0] + b[1] + b[2] >= 1.5f ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE
                                                       : VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
        VkSamplerCustomBorderColorCreateInfoEXT cb{VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT};
        bool border = ci.addressModeU == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER ||
                      ci.addressModeV == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER ||
                      ci.addressModeW == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        bool plain = (b[0] == 0 && b[1] == 0 && b[2] == 0 && (b[3] == 0 || b[3] == 1)) ||
                     (b[0] == 1 && b[1] == 1 && b[2] == 1 && b[3] == 1);
        if (border && !plain && g.border_colors) {
            std::memcpy(cb.customBorderColor.float32, b, 16);
            ci.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
            ci.pNext = &cb;
        }
        VkSampler s = VK_NULL_HANDLE;
        if (VkResult e = vkCreateSampler(g.dev, &ci, nullptr, &s); e != VK_SUCCESS) {
            Check(e, "vkCreateSampler");
            return E_FAIL;
        }
        auto* o = new SamplerObj;
        o->s = s;
        *out = o;
        return S_OK;
    }
    HRESULT CreateQuery(const D3D11_QUERY_DESC* d, ID3D11Query** out) override {
        auto* q = new Query;
        q->type = d->Query;
        *out = q;
        return S_OK;
    }
};

ComPtr<Device> g_device;
ID3D11Device* TheDevice() {
    g_device->AddRef();
    return g_device.Get();
}

// ---- the menus over the game ---------------------------------------------------------------------------------------
// The menus' layered window (include/gdi.h): a picture blended over the frame as it is shown. While one is open the
// game may have stopped, so a change to the picture shows the last frame again.

// Android: the back buffer and the menus are drawn to the screen's image in one pass, turned the way the panel is
// mounted, so the display hardware shows it as it is. Copied unturned, the system would draw every frame once more.
#ifdef __ANDROID__
constexpr bool kDrawsScreen = true;
#else
constexpr bool kDrawsScreen = false;
#endif

struct MenuLayer {
    std::vector<uint32_t> px;
    int w = 0, h = 0;
    bool shown = false, dirty = false;
    ComPtr<ID3D11Texture2D> tex;
    VkImageView view = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkShaderModule vs = VK_NULL_HANDLE, ps = VK_NULL_HANDLE;
    VkRenderPass pass = VK_NULL_HANDLE;
    VkPipeline pipe = VK_NULL_HANDLE;
    VkPipeline whole = VK_NULL_HANDLE;  // kDrawsScreen: the back buffer, no blending
    VkFormat fmt = VK_FORMAT_UNDEFINED;
    // kDrawsScreen: the back buffer as a texture
    ID3D11Texture2D* frame = nullptr;
    VkImageView frame_view = VK_NULL_HANDLE;
    VkDescriptorPool frame_pool = VK_NULL_HANDLE;
    VkDescriptorSet frame_set = VK_NULL_HANDLE;

    static VkShaderModule Module(const char* src, const char* target) {
        ComPtr<ID3DBlob> code, err;
        if (FAILED(gpu::hlsl::Compile(src, std::strlen(src), "menu", "main", target, 0, code.GetAddressOf(), err.GetAddressOf()))) {
            LOGE("vulkan: the menus' shader: %s", err ? static_cast<const char*>(err->GetBufferPointer()) : "");
            return VK_NULL_HANDLE;
        }
        BlobHeader h;
        std::memcpy(&h, code->GetBufferPointer(), sizeof(h));
        std::vector<uint32_t> words(h.words);
        std::memcpy(words.data(), static_cast<const uint8_t*>(code->GetBufferPointer()) + sizeof(h), size_t(h.words) * 4);
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = words.size() * 4;
        ci.pCode = words.data();
        VkShaderModule m = VK_NULL_HANDLE;
        Check(vkCreateShaderModule(g.dev, &ci, nullptr, &m), "vkCreateShaderModule");
        return m;
    }

    bool MakeObjects(VkFormat f) {
        if (!vs) {
            vs = Module("float4 main(uint i : SV_VertexID, out float2 uv : TEXCOORD0) : SV_Position {"
                        " uint turn = i / 3; i %= 3;"  // quarter turns clockwise, by the first vertex of the draw
                        " uv = float2(i == 1 ? 2 : 0, i == 2 ? 2 : 0); float2 p = uv * 2 - 1;"
                        " if (turn == 1) p = float2(-p.y, p.x); else if (turn == 2) p = -p; else if (turn == 3) p = float2(p.y, -p.x);"
                        " return float4(p, 0, 1); }",
                        "vs_5_0");
            ps = Module("Texture2D t : register(t0); SamplerState s : register(s0);"
                        " float4 main(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target { return t.Sample(s, uv); }",
                        "ps_5_0");
            VkSamplerCreateInfo sc{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
            sc.magFilter = sc.minFilter = VK_FILTER_LINEAR;
            sc.addressModeU = sc.addressModeV = sc.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            Check(vkCreateSampler(g.dev, &sc, nullptr, &sampler), "vkCreateSampler");
            const VkDescriptorSetLayoutBinding b[2] = {
                {kBindTexture, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                {kBindSampler, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
            VkDescriptorSetLayoutCreateInfo lc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            lc.bindingCount = 2;
            lc.pBindings = b;
            Check(vkCreateDescriptorSetLayout(g.dev, &lc, nullptr, &set_layout), "vkCreateDescriptorSetLayout");
            VkPipelineLayoutCreateInfo pc{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            pc.setLayoutCount = 1;
            pc.pSetLayouts = &set_layout;
            Check(vkCreatePipelineLayout(g.dev, &pc, nullptr, &layout), "vkCreatePipelineLayout");
        }
        if (!vs || !ps || !layout) return false;
        if (pipe && f == fmt) return true;
        if (pipe)
            Trash([p = pipe, w = whole, r = pass] {
                vkDestroyPipeline(g.dev, p, nullptr);
                if (w) vkDestroyPipeline(g.dev, w, nullptr);
                vkDestroyRenderPass(g.dev, r, nullptr);
            });
        pipe = whole = VK_NULL_HANDLE;
        fmt = f;
        VkAttachmentDescription a{};
        a.format = f;
        a.samples = VK_SAMPLE_COUNT_1_BIT;
        a.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        a.initialLayout = a.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        VkSubpassDependency dep{};
        if (kDrawsScreen) {
            a.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            a.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            a.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            // after the wait for the image, which is on this stage
            dep.srcSubpass = VK_SUBPASS_EXTERNAL;
            dep.srcStageMask = dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
        }
        VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sp{};
        sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sp.colorAttachmentCount = 1;
        sp.pColorAttachments = &ref;
        VkRenderPassCreateInfo rc{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rc.attachmentCount = rc.subpassCount = 1;
        rc.pAttachments = &a;
        rc.pSubpasses = &sp;
        rc.dependencyCount = kDrawsScreen ? 1 : 0;
        rc.pDependencies = &dep;
        if (vkCreateRenderPass(g.dev, &rc, nullptr, &pass) != VK_SUCCESS) return false;
        VkPipelineShaderStageCreateInfo st[2]{};
        for (auto& s : st) s.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, s.pName = "main";
        st[0].stage = VK_SHADER_STAGE_VERTEX_BIT, st[0].module = vs;
        st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT, st[1].module = ps;
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.lineWidth = 1;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState ba{};
        ba.blendEnable = VK_TRUE;
        ba.srcColorBlendFactor = ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;  // premultiplied
        ba.dstColorBlendFactor = ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        ba.colorWriteMask = 0xF;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &ba;
        const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dy.dynamicStateCount = 2;
        dy.pDynamicStates = dyn;
        VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        ci.stageCount = 2;
        ci.pStages = st;
        ci.pVertexInputState = &vi;
        ci.pInputAssemblyState = &ia;
        ci.pViewportState = &vp;
        ci.pRasterizationState = &rs;
        ci.pMultisampleState = &ms;
        ci.pColorBlendState = &cb;
        ci.pDynamicState = &dy;
        ci.layout = layout;
        ci.renderPass = pass;
        Check(vkCreateGraphicsPipelines(g.dev, g.pipe_cache, 1, &ci, nullptr, &pipe), "vkCreateGraphicsPipelines");
        if (kDrawsScreen) {
            ba.blendEnable = VK_FALSE;
            Check(vkCreateGraphicsPipelines(g.dev, g.pipe_cache, 1, &ci, nullptr, &whole), "vkCreateGraphicsPipelines");
        }
        return pipe != VK_NULL_HANDLE && (whole || !kDrawsScreen);
    }

    // a view of r and a descriptor set to draw it with, in place of the ones before
    bool MakeSet(Resource& r, VkImageView& v, VkDescriptorPool& p, VkDescriptorSet& s) {
        if (v)
            Trash([v, p] {
                vkDestroyImageView(g.dev, v, nullptr);
                vkDestroyDescriptorPool(g.dev, p, nullptr);
            });
        v = VK_NULL_HANDLE, p = VK_NULL_HANDLE, s = VK_NULL_HANDLE;
        VkImageViewCreateInfo vc{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vc.image = r.img;
        vc.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vc.format = r.fmt;
        vc.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        Check(vkCreateImageView(g.dev, &vc, nullptr, &v), "vkCreateImageView");
        const VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1}, {VK_DESCRIPTOR_TYPE_SAMPLER, 1}};
        VkDescriptorPoolCreateInfo pc{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pc.maxSets = 1;
        pc.poolSizeCount = 2;
        pc.pPoolSizes = sizes;
        Check(vkCreateDescriptorPool(g.dev, &pc, nullptr, &p), "vkCreateDescriptorPool");
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = p;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &set_layout;
        if (vkAllocateDescriptorSets(g.dev, &ai, &s) != VK_SUCCESS) return false;
        VkDescriptorImageInfo ti{VK_NULL_HANDLE, v, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}, si{sampler, VK_NULL_HANDLE, {}};
        VkWriteDescriptorSet wr[2]{};
        for (auto& x : wr) x.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, x.dstSet = s, x.descriptorCount = 1;
        wr[0].dstBinding = kBindTexture, wr[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, wr[0].pImageInfo = &ti;
        wr[1].dstBinding = kBindSampler, wr[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER, wr[1].pImageInfo = &si;
        vkUpdateDescriptorSets(g.dev, 2, wr, 0, nullptr);
        return true;
    }

    // kDrawsScreen: the back buffer ready to be drawn
    bool PrepareFrame(VkFormat f, ID3D11Texture2D* bb) {
        if (!MakeObjects(f)) return false;
        if (frame != bb && !MakeSet(*bb->vk, frame_view, frame_pool, frame_set)) return false;
        frame = bb;
        To(*bb->vk, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        return true;
    }

    // the picture in its texture; false: nothing to draw
    bool Prepare(VkFormat f) {
        if (!shown || px.empty() || !MakeObjects(f)) return false;
        Resource* r = tex ? tex->vk : nullptr;
        if (!r || int(r->w) != w || int(r->h) != h) {
            D3D11_TEXTURE2D_DESC d{};
            d.Width = UINT(w), d.Height = UINT(h);
            d.MipLevels = d.ArraySize = 1;
            d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            d.SampleDesc.Count = 1;
            d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(g_device->CreateTexture2D(&d, nullptr, tex.ReleaseAndGetAddressOf()))) return false;
            r = tex->vk;
            if (!MakeSet(*r, view, pool, set)) return false;
            dirty = true;
        }
        if (dirty) Upload(*r, 0, nullptr, px.data(), uint32_t(w) * 4, 0);
        dirty = false;
        To(*r, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        r->main_serial = Cur().serial;
        return true;
    }

    // the menus over what the image holds, or (kDrawsScreen) the back buffer, then the menus if there are any
    void Draw(VkCommandBuffer cmd, VkFramebuffer fb, VkExtent2D ext, bool menus = true, uint32_t turn = 0) {
        VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        bi.renderPass = pass;
        bi.framebuffer = fb;
        bi.renderArea.extent = ext;
        vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport v{0, 0, float(ext.width), float(ext.height), 0, 1};
        VkRect2D sc{{0, 0}, ext};
        vkCmdSetViewport(cmd, 0, 1, &v);
        vkCmdSetScissor(cmd, 0, 1, &sc);
        auto draw = [&](VkPipeline p, VkDescriptorSet s) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &s, 0, nullptr);
            vkCmdDraw(cmd, 3, 1, turn * 3, 0);
        };
        if (kDrawsScreen) draw(whole, frame_set);
        if (menus) draw(pipe, set);
        vkCmdEndRenderPass(cmd);
        ForgetBound();
    }
};
MenuLayer g_menu;

// ---- the swap chain ------------------------------------------------------------------------------------------------

struct Swap;
Swap* g_swap = nullptr;
std::atomic<bool> g_background{false};   // Android: the app is not on screen
std::atomic<bool> g_menu_unseen{false};  // changed since a frame was last shown

struct Swap final : Com<IDXGISwapChain1> {
    SDL_Window* window = nullptr;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkSwapchainKHR chain = VK_NULL_HANDLE;
    VkFormat fmt = VK_FORMAT_UNDEFINED;
    VkExtent2D ext{};
    VkExtent2D window_ext{};  // kDrawsScreen: before the turn
    VkSurfaceTransformFlagBitsKHR turned = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;  // as the panel was
    uint32_t turn = 0;        // the quarter turns the picture is drawn with
    std::vector<VkImage> images;
    std::vector<VkSemaphore> done;  // by image: drawn, may be shown
    std::vector<VkImageView> views;  // by image, for the menus: made when first needed
    std::vector<VkFramebuffer> fbs;
    std::atomic<uint64_t> last{0};  // SDL_GetTicks of the last present by the game

    Swap() { g_swap = this; }
    ~Swap() {
        Lock k(g_mu);
        if (g_swap == this) g_swap = nullptr;
    }
    struct Acquire {
        VkSemaphore sem;
        uint64_t serial;
    };
    std::vector<Acquire> acquires;
    bool vsync = true, stale = true;
    ComPtr<ID3D11Texture2D> bb;
    std::deque<uint64_t> shown;  // serials of the presents not known to be finished

    bool MakeBackBuffer(UINT w, UINT h) {
        g_menu.frame = nullptr;
        D3D11_TEXTURE2D_DESC d{};
        d.Width = std::max(w, 1u);
        d.Height = std::max(h, 1u);
        d.MipLevels = d.ArraySize = 1;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        return SUCCEEDED(g_device->CreateTexture2D(&d, nullptr, bb.ReleaseAndGetAddressOf()));
    }
    HRESULT GetBuffer(UINT, REFIID iid, void** out) override { return bb->QueryInterface(iid, out); }
    HRESULT ResizeBuffers(UINT, UINT w, UINT h, DXGI_FORMAT, UINT) override {
        Lock k(g_mu);
        stale = true;
        return MakeBackBuffer(w, h) ? S_OK : E_OUTOFMEMORY;
    }

    void DestroyChain() {
        vkDeviceWaitIdle(g.dev);
        for (VkSemaphore s : done) vkDestroySemaphore(g.dev, s, nullptr);
        for (VkFramebuffer f : fbs) vkDestroyFramebuffer(g.dev, f, nullptr);
        for (VkImageView v : views) vkDestroyImageView(g.dev, v, nullptr);
        done.clear(), images.clear(), fbs.clear(), views.clear();
        if (chain) vkDestroySwapchainKHR(g.dev, chain, nullptr);
        chain = VK_NULL_HANDLE;
    }
    bool MakeSurface() {
        if (SDL_Vulkan_CreateSurface(window, g.instance, nullptr, &surface)) return true;
        LOGE("vulkan: no surface for the window: %s", SDL_GetError());
        surface = VK_NULL_HANDLE;
        return false;
    }
    bool MakeChain() {
        if (g_background || (!surface && !MakeSurface())) return false;
        VkSurfaceCapabilitiesKHR caps;
        VkResult r = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g.phys, surface, &caps);
        if (r == VK_ERROR_SURFACE_LOST_KHR) {
            DestroyChain();
            Leave();
            if (!MakeSurface()) return false;
            r = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g.phys, surface, &caps);
        }
        if (r != VK_SUCCESS) return false;
        ext = caps.currentExtent;
        if (ext.width == ~0u) {  // Wayland: the window takes the size of what it is shown
            int w = 0, h = 0;
            SDL_GetWindowSizeInPixels(window, &w, &h);
            ext.width = std::clamp(uint32_t(std::max(w, 1)), caps.minImageExtent.width, caps.maxImageExtent.width);
            ext.height = std::clamp(uint32_t(std::max(h, 1)), caps.minImageExtent.height, caps.maxImageExtent.height);
        }
        if (!ext.width || !ext.height) return false;  // minimised
        uint32_t n = 0;
        vkGetPhysicalDeviceSurfaceFormatsKHR(g.phys, surface, &n, nullptr);
        std::vector<VkSurfaceFormatKHR> fmts(n);
        vkGetPhysicalDeviceSurfaceFormatsKHR(g.phys, surface, &n, fmts.data());
        if (!n) return false;
        VkSurfaceFormatKHR pick = fmts[0];
        // the colours are the screen's already: no sRGB format
        for (VkFormat want : {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM})
            for (auto& f : fmts)
                if (f.format == want && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) pick = f;
        VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
        if (!vsync) {
            VkPresentModeKHR modes[16];
            n = 16;
            vkGetPhysicalDeviceSurfacePresentModesKHR(g.phys, surface, &n, modes);
            for (VkPresentModeKHR want : {VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR})
                if (std::find(modes, modes + n, want) != modes + n) mode = want;
        }
        VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        ci.surface = surface;
        ci.minImageCount = std::max(caps.minImageCount + 1, 3u);
        if (caps.maxImageCount) ci.minImageCount = std::min(ci.minImageCount, caps.maxImageCount);
        ci.imageFormat = fmt = pick.format;
        ci.imageColorSpace = pick.colorSpace;
        ci.imageExtent = ext;
        ci.imageArrayLayers = 1;
        ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | (kDrawsScreen ? 0 : VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        ci.preTransform = caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                                                                                           : caps.currentTransform;
        if (kDrawsScreen) {
            window_ext = ext;
            turned = caps.currentTransform;
            turn = turned == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR    ? 1
                   : turned == VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR ? 2
                   : turned == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR ? 3
                                                                       : 0;
            if (turn) ci.preTransform = turned;
            if (turn & 1) std::swap(ext.width, ext.height);
            ci.imageExtent = ext;
        }
        ci.compositeAlpha = caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
                                                                                            : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
        ci.presentMode = mode;
        ci.clipped = VK_TRUE;
        DestroyChain();
        if (r = vkCreateSwapchainKHR(g.dev, &ci, nullptr, &chain); r != VK_SUCCESS) {
            Check(r, "vkCreateSwapchainKHR");
            chain = VK_NULL_HANDLE;
            return false;
        }
        vkGetSwapchainImagesKHR(g.dev, chain, &n, nullptr);
        images.resize(n);
        vkGetSwapchainImagesKHR(g.dev, chain, &n, images.data());
        VkSemaphoreCreateInfo sc{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        done.resize(n);
        for (VkSemaphore& s : done) vkCreateSemaphore(g.dev, &sc, nullptr, &s);
        stale = false;
        LOGI("vulkan: swap chain %ux%u, %u images, format %d, present mode %d", ext.width, ext.height, n, int(fmt), int(mode));
        return true;
    }
    // of a suboptimal swap chain: Android calls it that on every frame the system turns, so what changed counts there
    bool Resized() {
#ifdef __ANDROID__
        int w = 0, h = 0;
        SDL_GetWindowSizeInPixels(window, &w, &h);
        if (uint32_t(w) != window_ext.width || uint32_t(h) != window_ext.height) return true;
        VkSurfaceCapabilitiesKHR caps;
        return vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g.phys, surface, &caps) == VK_SUCCESS && caps.currentTransform != turned;
#else
        return true;
#endif
    }
    VkSemaphore AcquireSemaphore(size_t& at) {
        for (at = 0; at < acquires.size(); at++)
            if (acquires[at].serial <= g_done) return acquires[at].sem;
        VkSemaphoreCreateInfo sc{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkSemaphore s = VK_NULL_HANDLE;
        Check(vkCreateSemaphore(g.dev, &sc, nullptr, &s), "vkCreateSemaphore");
        acquires.push_back({s, 0});
        return s;
    }

    bool MakeFramebuffers() {
        if (!fbs.empty()) return true;
        for (VkImage img : images) {
            VkImageViewCreateInfo vc{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vc.image = img;
            vc.viewType = VK_IMAGE_VIEW_TYPE_2D;
            vc.format = fmt;
            vc.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            VkImageView v = VK_NULL_HANDLE;
            if (vkCreateImageView(g.dev, &vc, nullptr, &v) != VK_SUCCESS) return false;
            views.push_back(v);
            VkFramebufferCreateInfo fc{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fc.renderPass = g_menu.pass;
            fc.attachmentCount = 1;
            fc.pAttachments = &v;
            fc.width = ext.width, fc.height = ext.height, fc.layers = 1;
            VkFramebuffer f = VK_NULL_HANDLE;
            if (vkCreateFramebuffer(g.dev, &fc, nullptr, &f) != VK_SUCCESS) return false;
            fbs.push_back(f);
        }
        return true;
    }

    // Android: the window's surface is about to go
    void Leave() {
        DestroyChain();
        if (surface) vkDestroySurfaceKHR(g.instance, surface, nullptr);
        surface = VK_NULL_HANDLE;
    }

    HRESULT Present(UINT sync, UINT) override {
        while (g_background) std::this_thread::sleep_for(std::chrono::milliseconds(20));  // the game stops with the app
        Lock k(g_mu);
        C.rtv = nullptr;  // the flip model unbinds the back buffer
        last = SDL_GetTicks();
        return Show(sync);
    }

    // the back buffer copied to the screen's image, the menus drawn over it
    void Copy(Resource& r, uint32_t image) {
        To(r, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        EndPass();
        bool menu = g_menu.Prepare(fmt) && MakeFramebuffers();
        VkCommandBuffer cmd = Main();
        VkImageMemoryBarrier m{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        m.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        m.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        m.srcQueueFamilyIndex = m.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        m.image = images[image];
        m.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr,
                             1, &m);
        VkImageBlit b{};
        b.srcSubresource = b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        b.srcOffsets[1] = {int32_t(r.w), int32_t(r.h), 1};
        b.dstOffsets[1] = {int32_t(ext.width), int32_t(ext.height), 1};
        bool same = ext.width == r.w && ext.height == r.h;
        vkCmdBlitImage(cmd, r.img, r.layout, m.image, m.newLayout, 1, &b, same ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
        m.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        m.oldLayout = m.newLayout;
        VkPipelineStageFlags from = VK_PIPELINE_STAGE_TRANSFER_BIT;
        if (menu) {
            m.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            m.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            vkCmdPipelineBarrier(cmd, from, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0, nullptr, 1, &m);
            g_menu.Draw(cmd, fbs[image], ext);
            from = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            m.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            m.oldLayout = m.newLayout;
        }
        m.dstAccessMask = 0;
        m.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        vkCmdPipelineBarrier(cmd, from, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0,
                             nullptr, 1, &m);
    }

    // the back buffer and the menus to the screen
    HRESULT Show(UINT sync) {
        g_menu_unseen = false;
        if (app::ScreenTooSlow()) sync = 0;
        if (vsync != (sync != 0)) {
            vsync = sync != 0;
            stale = true;
        }
        Resource& r = *bb->vk;
        Cur();
        FlushClear(r);
        // the GPU starts on the frame now: only the pass to the screen waits for the screen's image
        if (kDrawsScreen) {
            Submit();
            g_drawn = g_submitted;
            Cur();
        }
        uint32_t image = 0;
        bool have = false;
        size_t slot = 0;
        for (int tries = 0; tries < 2 && !have; tries++) {
            if ((stale || !chain) && !MakeChain()) break;
            Poll();
            VkSemaphore sem = AcquireSemaphore(slot);
            // a window nobody can see may never give an image back: the game goes on without showing the frame
            VkResult e = vkAcquireNextImageKHR(g.dev, chain, 100'000'000, sem, VK_NULL_HANDLE, &image);
            have = e == VK_SUCCESS || e == VK_SUBOPTIMAL_KHR;
            if ((e == VK_SUBOPTIMAL_KHR && Resized()) || e == VK_ERROR_OUT_OF_DATE_KHR || e == VK_ERROR_SURFACE_LOST_KHR)
                stale = true;
            if (e == VK_TIMEOUT || e == VK_NOT_READY) break;
            if (!have) Check(e == VK_ERROR_OUT_OF_DATE_KHR || e == VK_ERROR_SURFACE_LOST_KHR ? VK_SUCCESS : e, "vkAcquireNextImageKHR");
        }
        if (!have) {
            Submit();
        } else {
            if (kDrawsScreen) {
                bool ready = g_menu.PrepareFrame(fmt, bb.Get());
                bool menu = g_menu.Prepare(fmt);
                EndPass();
                if (ready && MakeFramebuffers()) g_menu.Draw(Main(), fbs[image], ext, menu, turn);
            } else {
                Copy(r, image);
            }
            acquires[slot].serial = g_cur->serial;
            Submit(acquires[slot].sem, done[image]);
            if (kDrawsScreen) g_shown = g_submitted;
            VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
            pi.waitSemaphoreCount = 1;
            pi.pWaitSemaphores = &done[image];
            pi.swapchainCount = 1;
            pi.pSwapchains = &chain;
            pi.pImageIndices = &image;
            VkResult e = vkQueuePresentKHR(g.queue, &pi);
            if (e == VK_ERROR_OUT_OF_DATE_KHR || e == VK_ERROR_SURFACE_LOST_KHR) stale = true;
            else if (e == VK_SUBOPTIMAL_KHR) stale = stale || Resized();
            else Check(e, "vkQueuePresentKHR");
        }
        // as DXGI, at most three frames ahead of the GPU
        shown.push_back(g_submitted);
        if (shown.size() > 3) {
            WaitSerial(shown.front());
            shown.pop_front();
        }
        if (g_pipes.size() >= g_pipes_saved + 64) {
            g_pipes_saved = g_pipes.size();
            std::thread(SavePipelines).detach();  // megabytes, which the game does not wait for
        }
        return S_OK;
    }
};

// the menus' picture or window size changed: shown at the game's next frame, or now when the game has stopped
void ShowAgain() {
    g_menu_unseen = true;
    if (g_swap && SDL_GetTicks() - g_swap->last > 100) g_swap->Show(1);
}

// ---- setting up ----------------------------------------------------------------------------------------------------

VKAPI_ATTR VkBool32 VKAPI_CALL DebugMessage(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT,
                                            const VkDebugUtilsMessengerCallbackDataEXT* d, void*) {
    LOGE("vulkan %s: %s", sev >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? "error" : "warning", d->pMessage);
    return VK_FALSE;
}

bool MakeInstance() {
    if (g.instance) return true;
    if (!SDL_Vulkan_LoadLibrary(nullptr)) {
        LOGE("vulkan: %s", SDL_GetError());
        return false;
    }
    volkInitializeCustom(reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_Vulkan_GetVkGetInstanceProcAddr()));
    uint32_t n = 0;
    const char* const* sdl = SDL_Vulkan_GetInstanceExtensions(&n);
    std::vector<const char*> ext(sdl, sdl + n);
    std::vector<const char*> layers;
    bool debug = std::getenv("XBE_D3D11_DEBUG") != nullptr;
    if (debug) {
        uint32_t c = 0;
        vkEnumerateInstanceLayerProperties(&c, nullptr);
        std::vector<VkLayerProperties> l(c);
        vkEnumerateInstanceLayerProperties(&c, l.data());
        for (auto& p : l)
            if (!std::strcmp(p.layerName, "VK_LAYER_KHRONOS_validation")) layers.push_back("VK_LAYER_KHRONOS_validation");
        if (layers.empty()) debug = false;
        else ext.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = app::kGame.log;
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo = &app;
    ci.enabledExtensionCount = uint32_t(ext.size());
    ci.ppEnabledExtensionNames = ext.data();
    ci.enabledLayerCount = uint32_t(layers.size());
    ci.ppEnabledLayerNames = layers.data();
    VkResult r = vkCreateInstance(&ci, nullptr, &g.instance);
    if (r != VK_SUCCESS) {
        LOGE("vulkan: no Vulkan 1.1 (%d)", int(r));
        g.instance = VK_NULL_HANDLE;
        return false;
    }
    volkLoadInstance(g.instance);
    if (debug) {
        VkDebugUtilsMessengerCreateInfoEXT d{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
        d.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        d.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
        d.pfnUserCallback = DebugMessage;
        VkDebugUtilsMessengerEXT m;
        vkCreateDebugUtilsMessengerEXT(g.instance, &d, nullptr, &m);
        LOGR("vulkan: validation on");
    }
    return true;
}

int GraphicsFamily(VkPhysicalDevice pd) {
    uint32_t n = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &n, nullptr);
    std::vector<VkQueueFamilyProperties> q(n);
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &n, q.data());
    for (uint32_t i = 0; i < n; i++)
        if ((q[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && SDL_Vulkan_GetPresentationSupport(g.instance, pd, i)) return int(i);
    return -1;
}

// the fastest kind of GPU; XBE_VK_DEVICE=n picks the nth of the log's list
bool PickGpu() {
    if (g.phys) return true;
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(g.instance, &n, nullptr);
    std::vector<VkPhysicalDevice> pds(n);
    vkEnumeratePhysicalDevices(g.instance, &n, pds.data());
    const char* want = std::getenv("XBE_VK_DEVICE");
    int best = -1;
    for (uint32_t i = 0; i < n; i++) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(pds[i], &p);
        int family = p.apiVersion >= VK_API_VERSION_1_1 ? GraphicsFamily(pds[i]) : -1;
        LOGR("vulkan: GPU %u: %s, Vulkan %u.%u.%u%s", i, p.deviceName, VK_API_VERSION_MAJOR(p.apiVersion),
             VK_API_VERSION_MINOR(p.apiVersion), VK_API_VERSION_PATCH(p.apiVersion), family < 0 ? " (unusable)" : "");
        if (family < 0) continue;
        int rank = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU     ? 4
                   : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 3
                   : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU    ? 2
                                                                            : 1;
        if (want && std::atoi(want) == int(i)) rank = 9;
        if (rank <= best) continue;
        best = rank;
        g.phys = pds[i];
        g.family = uint32_t(family);
        g.props = p;
    }
    if (best < 0) LOGE("vulkan: no usable GPU");
    return best >= 0;
}

bool MakeDevice() {
    vkGetPhysicalDeviceMemoryProperties(g.phys, &g.mem);
    VkPhysicalDeviceFeatures has;
    vkGetPhysicalDeviceFeatures(g.phys, &has);
    g.feat.geometryShader = has.geometryShader;
    g.feat.samplerAnisotropy = has.samplerAnisotropy;
    g.feat.fillModeNonSolid = has.fillModeNonSolid;
    g.feat.depthClamp = has.depthClamp;
    g.feat.occlusionQueryPrecise = has.occlusionQueryPrecise;
    g.feat.textureCompressionBC = has.textureCompressionBC;
    g.feat.robustBufferAccess = has.robustBufferAccess;  // D3D11's reads past a buffer's end give zeroes
    if (std::getenv("XBE_VK_PHONE")) g.feat.geometryShader = g.feat.textureCompressionBC = VK_FALSE;  // tests: as some phones
#ifdef __ANDROID__
    g.feat.geometryShader = VK_FALSE;  // Mali's compiler crashes on some, and they are slow on every phone's GPU
#endif
    if (!g.feat.geometryShader) LOGR("vulkan: no geometry shaders: points are drawn as quads");
    if (!g.feat.textureCompressionBC) LOGR("vulkan: no BC textures: they are decoded, a texture pack's are not used");

    uint32_t n = 0;
    vkEnumerateDeviceExtensionProperties(g.phys, nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> exts(n);
    vkEnumerateDeviceExtensionProperties(g.phys, nullptr, &n, exts.data());
    auto have = [&](const char* name) {
        return std::any_of(exts.begin(), exts.end(), [&](auto& e) { return !std::strcmp(e.extensionName, name); });
    };
    std::vector<const char*> on = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkPhysicalDeviceCustomBorderColorFeaturesEXT border{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT};
    if (have(VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME)) {
        VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &border};
        vkGetPhysicalDeviceFeatures2(g.phys, &f2);
        g.border_colors = border.customBorderColors && border.customBorderColorWithoutFormat;
        if (g.border_colors) on.push_back(VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME);
    }
    float prio = 1;
    VkDeviceQueueCreateInfo qc{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qc.queueFamilyIndex = g.family;
    qc.queueCount = 1;
    qc.pQueuePriorities = &prio;
    VkDeviceCreateInfo ci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    ci.pNext = g.border_colors ? &border : nullptr;
    ci.queueCreateInfoCount = 1;
    ci.pQueueCreateInfos = &qc;
    ci.enabledExtensionCount = uint32_t(on.size());
    ci.ppEnabledExtensionNames = on.data();
    ci.pEnabledFeatures = &g.feat;
    if (VkResult r = vkCreateDevice(g.phys, &ci, nullptr, &g.dev); r != VK_SUCCESS) {
        LOGE("vulkan: vkCreateDevice failed (%d)", int(r));
        g.dev = VK_NULL_HANDLE;
        return false;
    }
    volkLoadDevice(g.dev);
    vkGetDeviceQueue(g.dev, g.family, 0, &g.queue);
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(g.phys, VK_FORMAT_D32_SFLOAT_S8_UINT, &fp);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) g.depth_format = VK_FORMAT_D24_UNORM_S8_UINT;

    std::vector<VkDescriptorSetLayoutBinding> b;
    const VkShaderStageFlags stages[kStages] = {VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_VERTEX_BIT,
                                                g.feat.geometryShader ? VK_SHADER_STAGE_GEOMETRY_BIT : VK_SHADER_STAGE_VERTEX_BIT};
    for (uint32_t i = 0; i < kUboSlots; i++)
        b.push_back({i, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, stages[i / kUbosPerStage], nullptr});
    for (uint32_t i = 0; i < kTextureSlots; i++)
        b.push_back({kBindTexture + i, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr});
    for (uint32_t i = 0; i < kTextureSlots; i++)
        b.push_back({kBindSampler + i, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr});
    VkDescriptorSetLayoutCreateInfo lc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lc.bindingCount = uint32_t(b.size());
    lc.pBindings = b.data();
    Check(vkCreateDescriptorSetLayout(g.dev, &lc, nullptr, &g.set_layout), "vkCreateDescriptorSetLayout");
    VkPipelineLayoutCreateInfo pc{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pc.setLayoutCount = 1;
    pc.pSetLayouts = &g.set_layout;
    Check(vkCreatePipelineLayout(g.dev, &pc, nullptr, &g.pipe_layout), "vkCreatePipelineLayout");

    // the driver's own compiled pipelines from earlier runs; it ignores another driver's
    std::vector<uint8_t> cache;
    if (FILE* f = std::fopen(CachePath().c_str(), "rb")) {
        std::fseek(f, 0, SEEK_END);
        cache.resize(size_t(std::max(0L, std::ftell(f))));
        std::rewind(f);
        cache.resize(std::fread(cache.data(), 1, cache.size(), f));
        std::fclose(f);
    }
    VkPipelineCacheCreateInfo cc{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    cc.initialDataSize = cache.size();
    cc.pInitialData = cache.data();
    if (vkCreatePipelineCache(g.dev, &cc, nullptr, &g.pipe_cache) != VK_SUCCESS) {
        cc.initialDataSize = 0;
        Check(vkCreatePipelineCache(g.dev, &cc, nullptr, &g.pipe_cache), "vkCreatePipelineCache");
    }
    return true;
}

// what a draw reads where nothing is bound
void MakeFallbacks() {
    const uint8_t zero[256] = {};
    D3D11_BUFFER_DESC bd{256, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER | D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER,
                         0, 0, 0};
    D3D11_SUBRESOURCE_DATA init[6];
    for (auto& i : init) i = {zero, 4, 4};
    g_device->CreateBuffer(&bd, init, &g_no_buffer);
    D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
    D3D11_TEXTURE2D_DESC td{1, 1, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ComPtr<ID3D11Texture2D> t2, tc;
    g_device->CreateTexture2D(&td, init, &t2);
    sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sv.Texture2D.MipLevels = 1;
    g_device->CreateShaderResourceView(t2.Get(), &sv, &g_no_texture[kDim2D]);
    td.ArraySize = 6;
    td.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
    g_device->CreateTexture2D(&td, init, &tc);
    sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
    g_device->CreateShaderResourceView(tc.Get(), &sv, &g_no_texture[kDimCube]);
    // two deep: one deep would be made a 2D image
    D3D11_TEXTURE3D_DESC d3{1, 1, 2, 1, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ComPtr<ID3D11Texture3D> t3;
    g_device->CreateTexture3D(&d3, init, &t3);
    sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D;
    g_device->CreateShaderResourceView(t3.Get(), &sv, &g_no_texture[kDim3D]);
    D3D11_SAMPLER_DESC sd{};
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    g_device->CreateSamplerState(&sd, &g_no_sampler);
}

bool MakeAll() {
    if (g_device) return true;
    if (g.dev || !MakeInstance() || !PickGpu() || !MakeDevice()) return false;
    g_device.Attach(new Device);
    MakeFallbacks();
    LOGR("vulkan: %s, driver %u.%u.%u%s", g.props.deviceName, VK_API_VERSION_MAJOR(g.props.driverVersion),
         VK_API_VERSION_MINOR(g.props.driverVersion), VK_API_VERSION_PATCH(g.props.driverVersion),
         g.border_colors ? "" : ", border colours approximated");
    return true;
}

ComPtr<Swap> g_early;  // black with the menus, until the game's own swap chain
void DropEarly() {
    Lock k(g_mu);
    if (!g_early) return;
    g_early->DestroyChain();
    vkDestroySurfaceKHR(g.instance, g_early->surface, nullptr);
    g_early.Reset();
}

struct Factory final : Com<IDXGIFactory> {
    HRESULT GetParent(REFIID, void**) override { return E_NOTIMPL; }
    HRESULT CreateSwapChainForHwnd(IUnknown*, HWND hwnd, const DXGI_SWAP_CHAIN_DESC1* d, const void*, IDXGIOutput*,
                                   IDXGISwapChain1** out) override {
        *out = nullptr;
        DropEarly();
        ComPtr<Swap> s;
        s.Attach(new Swap);
        s->window = hwnd;
        if (!s->MakeSurface()) return E_FAIL;
        VkBool32 ok = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(g.phys, g.family, s->surface, &ok);
        if (!ok) {
            LOGE("vulkan: %s cannot draw to this window", g.props.deviceName);
            return E_FAIL;
        }
        if (!s->MakeBackBuffer(d->Width, d->Height)) return E_OUTOFMEMORY;
        *out = s.Detach();
        return S_OK;
    }
    HRESULT MakeWindowAssociation(HWND, UINT) override { return S_OK; }
    HRESULT CheckFeatureSupport(DXGI_FEATURE, void* data, UINT) override {
        BOOL yes = TRUE;
        std::memcpy(data, &yes, sizeof(yes));
        return S_OK;
    }
    HRESULT EnumAdapterByGpuPreference(UINT, DXGI_GPU_PREFERENCE, REFIID, void** out) override {
        *out = nullptr;  // D3D11CreateDevice picks the GPU
        return E_FAIL;
    }
};

struct Adapter final : Com<IDXGIAdapter> {
    HRESULT GetParent(REFIID iid, void** out) override { return CreateDXGIFactory2(0, iid, out); }
    HRESULT GetDesc(DXGI_ADAPTER_DESC* d) override {
        *d = {};
        for (int i = 0; i < 127 && g.props.deviceName[i]; i++) d->Description[i] = wchar_t(g.props.deviceName[i]);
        d->VendorId = g.props.vendorID;
        d->DeviceId = g.props.deviceID;
        for (uint32_t i = 0; i < g.mem.memoryHeapCount; i++)
            if (g.mem.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) d->DedicatedVideoMemory += g.mem.memoryHeaps[i].size;
        return S_OK;
    }
};
HRESULT DxgiDevice::GetAdapter(IDXGIAdapter** out) {
    *out = new Adapter;
    return S_OK;
}

}  // namespace
}  // namespace d3dvk

HRESULT CreateDXGIFactory2(UINT, REFIID, void** out) {
    *out = static_cast<IDXGIFactory*>(new d3dvk::Factory);
    return S_OK;
}

HRESULT D3D11CreateDevice(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT,
                          ID3D11Device** dev, D3D_FEATURE_LEVEL* level, ID3D11DeviceContext** ctx) {
    using namespace d3dvk;
    *dev = nullptr;
    *ctx = nullptr;
    static bool made = false;
    if (made || !MakeAll()) return E_FAIL;  // one device a run
    made = true;
    if (level) *level = D3D_FEATURE_LEVEL_11_0;
    *dev = TheDevice();
    *ctx = new d3dvk::Context;
    return S_OK;
}

namespace d3dvk {

void SetMenuPicture(const uint32_t* px, int w, int h) {
    Lock k(g_mu);
    g_menu.px.assign(px, px + size_t(w) * size_t(h));
    g_menu.w = w, g_menu.h = h;
    g_menu.dirty = true;
    if (g_menu.shown) ShowAgain();
}
// window thread, each turn of its loop: a change made just before the game stopped; true while one waits
bool MenuTick() {
    if (!g_menu_unseen) return false;
    Lock k(g_mu);
    if (g_menu_unseen) ShowAgain();
    return g_menu_unseen;
}
std::vector<std::string> SharedPipelines(size_t from, std::string* layout) {
    if (layout) *layout = std::string(kPipesMagic, 8) + " " + std::to_string(sizeof(PipeRecord));
    std::lock_guard lock(g_ahead_mu);
    if (from >= g_pipes_share.size()) return {};
    return {g_pipes_share.begin() + ptrdiff_t(from), g_pipes_share.end()};
}
// The pipelines of earlier runs, made ahead (gpu/d3d11.cpp calls both once the device is there): first the shaders they
// need, by HashWords of the code, then the pipelines from those.
uint64_t ShaderContent(const void* code, size_t n) { return HashWords(code, n); }
std::vector<uint64_t> PipelineShaders() {
    std::lock_guard lock(g_ahead_mu);
    auto drawn = g_ahead;  // already, before the lists were read
    std::vector<PipeRecord> mine;
    auto read = [&](const std::filesystem::path& path, bool own) {
        FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) return size_t(0);
        char magic[8];
        uint32_t size = 0;
        size_t n = 0;
        if (std::fread(magic, 8, 1, f) == 1 && !std::memcmp(magic, kPipesMagic, 8) && std::fread(&size, 4, 1, f) == 1 &&
            size == sizeof(PipeRecord)) {
            n = 1;
            for (PipeRecord r; n <= kPipesMost && std::fread(&r, sizeof(r), 1, f) == 1; n++) {
                if (r.depth) r.depth = g.depth_format;
                if (!Plausible(r)) continue;
                drawn.erase(r);
                if (!g_ahead.try_emplace(r).second) continue;
                g_ahead_list.push_back(r);
                if (own) mine.push_back(r);
            }
        }
        std::fclose(f);
        return n;
    };
    read(app::ShippedDir() / "pipelines.bin", false);
    read(app::CacheDir() / "pipelines_online.bin", false);
    size_t n = read(app::CacheDir() / "pipelines_local.bin", true);
    bool fresh = !n || n > kPipesMost;
    g_pipes_out = std::fopen((app::CacheDir() / "pipelines_local.bin").c_str(), fresh ? "wb" : "ab");
    if (g_pipes_out && fresh) {
        uint32_t size = sizeof(PipeRecord);
        std::fwrite(kPipesMagic, 8, 1, g_pipes_out);
        std::fwrite(&size, 4, 1, g_pipes_out);
    }
    for (auto& e : drawn) {
        if (g_pipes_out) std::fwrite(&e.first, sizeof(PipeRecord), 1, g_pipes_out);
        mine.push_back(e.first);
    }
    if (g_pipes_out) std::fflush(g_pipes_out);
    for (const PipeRecord& r : mine) g_pipes_share.push_back(PipeLine(r));
    std::vector<uint64_t> need;
    for (const PipeRecord& r : g_ahead_list)
        for (uint64_t h : {r.vs, r.gs, r.ps})
            if (h) need.push_back(h);
    return need;
}
void MakePipelinesAhead(std::unordered_map<uint64_t, std::vector<uint8_t>> codes) {
    auto t0 = std::chrono::steady_clock::now();
    struct Mod {
        VkShaderModule m = VK_NULL_HANDLE;
        BlobHeader h{};
    };
    std::unordered_map<uint64_t, Mod> mods;
    for (auto& [h, code] : codes) {
        BlobHeader b;
        if (code.size() < sizeof(b)) continue;
        std::memcpy(&b, code.data(), sizeof(b));
        if (b.magic != kBlobMagic || b.version != kBlobVersion || code.size() < sizeof(b) + size_t(b.words) * 4) continue;
        std::vector<uint32_t> words(b.words);
        std::memcpy(words.data(), code.data() + sizeof(b), size_t(b.words) * 4);
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = words.size() * 4;
        ci.pCode = words.data();
        VkShaderModule m = VK_NULL_HANDLE;
        if (vkCreateShaderModule(g.dev, &ci, nullptr, &m) == VK_SUCCESS) mods[h] = {m, b};
    }
    codes.clear();
    std::atomic<size_t> next{0}, made{0};
    size_t n;
    {
        std::lock_guard lock(g_ahead_mu);
        n = g_ahead_list.size();
    }
    auto work = [&] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_IDLE);
        for (size_t i; (i = next++) < n;) {
            PipeRecord r;
            {
                std::lock_guard lock(g_ahead_mu);
                r = g_ahead_list[i];
            }
            auto mod = [&](uint64_t h, uint32_t stage) -> const Mod* {
                auto it = mods.find(h);
                return it == mods.end() || it->second.h.stage != stage ? nullptr : &it->second;
            };
            const Mod *vs = mod(r.vs, kStageVertex), *gs = mod(r.gs, kStageGeometry), *ps = mod(r.ps, kStagePixel);
            if (!vs || (r.gs && !gs) || (r.ps && !ps)) continue;  // of another version of the shaders
            bool fed = true;  // everything the vertex shader reads is there
            for (uint32_t j = 0; j < vs->h.ninputs && j < 16; j++) {
                bool any = false;
                for (uint32_t a = 0; a < r.nattrs; a++) any |= r.attrs[a].location == vs->h.inputs[j].location;
                fed &= any;
            }
            if (!fed) continue;
            VkPipeline p = MakePipeline(r, vs->m, gs ? gs->m : VK_NULL_HANDLE, ps ? ps->m : VK_NULL_HANDLE);
            if (!p) continue;
            made++;
            std::lock_guard lock(g_ahead_mu);
            g_ahead[r] = p;
        }
    };
    std::thread second(work);
    work();
    second.join();
    for (auto& e : mods) vkDestroyShaderModule(g.dev, e.second.m, nullptr);
    LOGR("vulkan: %zu of %zu pipelines made ahead in %.1f s", made.load(), n,
         std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    if (made) SavePipelines();
}
bool HasGeometryShaders() { return g.feat.geometryShader; }
struct HoldContext {  // declared by gpu/d3d11.cpp
    HoldContext();
    ~HoldContext();
};
HoldContext::HoldContext() { g_mu.lock(); }
HoldContext::~HoldContext() { g_mu.unlock(); }
// Android, event thread: the app leaves the screen or is back
void Background(bool on) {
    g_background = on;
    Lock k(g_mu);
    if (on && g_swap) g_swap->Leave();
    if (on && g_pipes.size() > g_pipes_saved) {
        g_pipes_saved = g_pipes.size();
        SavePipelines();
    }  // the system may end the app from here without a word
}
// before the game starts (an online game connects first): Wayland shows no window that nothing was drawn to
void ShowEarly(SDL_Window* window) {
    Lock k(g_mu);
    if (!MakeAll()) return;
    ComPtr<Swap> s;
    s.Attach(new Swap);
    s->window = window;
    if (!s->MakeSurface() || !s->MakeBackBuffer(16, 16)) return;
    g_early = s;
    s->Show(1);
}
void ShowMenuPicture(bool on) {
    Lock k(g_mu);
    if (g_menu.shown == on) return;
    g_menu.shown = on;
    ShowAgain();
}

}  // namespace d3dvk
