// Linux and Android: the game's HLSL compiled to SPIR-V by glslang, behind D3DCompile and gpu/hlsl.h
#include <SPIRV/GlslangToSpv.h>
#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "gpu/hlsl.h"
#include "posix/include/d3d11_vk.h"
#include "posix/spirv_blob.h"

namespace d3dvk {
namespace {

struct Blob final : ID3DBlob {
    std::vector<uint8_t> data;
    std::atomic<uint32_t> refs{1};
    HRESULT QueryInterface(REFIID, void** out) override {
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG AddRef() override { return ++refs; }
    ULONG Release() override {
        uint32_t n = --refs;
        if (!n) delete this;
        return n;
    }
    void* GetBufferPointer() override { return data.data(); }
    SIZE_T GetBufferSize() override { return data.size(); }
};

void SetText(ID3DBlob** out, const std::string& s) {
    if (!out) return;
    auto* b = new Blob;
    b->data.assign(s.begin(), s.end());
    b->data.push_back(0);
    *out = b;
}

// The input semantics and the texture types out of the module; the semantics' decorations need an extension the
// drivers may lack, so they are taken out
void Reflect(std::vector<uint32_t>& code, BlobHeader& h) {
    enum { OpExtension = 10, OpTypeImage = 25, OpTypePointer = 32, OpVariable = 59, OpDecorate = 71,
           OpDecorateString = 5632, OpMemberDecorateString = 5633 };
    constexpr uint32_t kLocation = 30, kBinding = 33, kUserSemantic = 5635, kInput = 1;
    std::unordered_map<uint32_t, uint32_t> image_dim, pointee, location, binding;
    std::unordered_map<uint32_t, std::string> semantic;
    std::vector<uint32_t> out(code.begin(), code.begin() + 5);
    std::vector<uint32_t> inputs;
    for (size_t i = 5; i < code.size();) {
        const uint32_t* w = &code[i];
        uint32_t op = w[0] & 0xFFFF, n = w[0] >> 16;
        if (!n || i + n > code.size()) break;
        i += n;
        switch (op) {
            case OpExtension:
                if (std::strstr(reinterpret_cast<const char*>(w + 1), "SPV_GOOGLE_")) continue;
                break;
            case OpDecorateString:
                if (w[2] == kUserSemantic) semantic[w[1]] = reinterpret_cast<const char*>(w + 3);
                continue;
            case OpMemberDecorateString: continue;
            case OpTypeImage: image_dim[w[1]] = w[3]; break;
            case OpTypePointer: pointee[w[1]] = w[3]; break;
            case OpDecorate:
                if (w[2] == kLocation) location[w[1]] = w[3];
                if (w[2] == kBinding) binding[w[1]] = w[3];
                break;
            case OpVariable:
                if (w[3] == kInput) inputs.push_back(w[2]);
                if (auto p = pointee.find(w[1]); p != pointee.end()) {
                    if (auto d = image_dim.find(p->second); d != image_dim.end()) {
                        uint32_t slot = binding[w[2]] - kBindTexture;
                        if (slot < kTextureSlots) h.dims[slot] = d->second == 2 ? kDim3D : d->second == 3 ? kDimCube : kDim2D;
                    }
                }
                break;
            default: break;
        }
        out.insert(out.end(), w, w + n);
    }
    code = std::move(out);
    if (h.stage != kStageVertex) return;
    for (uint32_t id : inputs) {
        auto s = semantic.find(id);
        auto l = location.find(id);
        if (s == semantic.end() || l == location.end() || h.ninputs == 16) continue;
        BlobInput& in = h.inputs[h.ninputs++];
        std::string name = s->second;
        size_t end = name.size();
        while (end && std::isdigit(static_cast<unsigned char>(name[end - 1]))) end--;
        in.index = end < name.size() ? uint32_t(std::stoul(name.substr(end))) : 0;
        for (size_t c = 0; c < end && c < sizeof(in.name) - 1; c++)
            in.name[c] = char(std::toupper(static_cast<unsigned char>(name[c])));
        in.location = l->second;
    }
}

}  // namespace
}  // namespace d3dvk

HRESULT D3DCreateBlob(SIZE_T size, ID3DBlob** out) {
    auto* b = new d3dvk::Blob;
    b->data.resize(size);
    *out = b;
    return S_OK;
}

HRESULT D3DCompile(const void* src, SIZE_T size, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR entry,
                   LPCSTR target, UINT, UINT, ID3DBlob** code, ID3DBlob** err) {
    using namespace d3dvk;
    static std::once_flag once;
    std::call_once(once, [] { glslang::InitializeProcess(); });
    if (err) *err = nullptr;
    *code = nullptr;
    // imgui passes strings with their length, the renderer std::strings
    std::string text(static_cast<const char*>(src), size);
    text.resize(std::strlen(text.c_str()));

    BlobHeader h{};
    h.magic = kBlobMagic;
    h.version = kBlobVersion;
    EShLanguage lang;
    switch (target[0]) {
        case 'v': lang = EShLangVertex; h.stage = kStageVertex; break;
        case 'g': lang = EShLangGeometry; h.stage = kStageGeometry; break;
        default: lang = EShLangFragment; h.stage = kStagePixel; break;
    }
    const auto messages = EShMessages(EShMsgSpvRules | EShMsgVulkanRules | EShMsgReadHlsl);
    glslang::TShader sh(lang);
    const char* strings[1] = {text.c_str()};
    sh.setStrings(strings, 1);
    sh.setEntryPoint("main");
    sh.setSourceEntryPoint(entry);
    sh.setEnvInput(glslang::EShSourceHlsl, lang, glslang::EShClientVulkan, 100);
    sh.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_1);
    sh.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_3);
    sh.setEnvTargetHlslFunctionality1();
    sh.setShiftUboBinding(h.stage * kUbosPerStage);
    sh.setShiftTextureBinding(kBindTexture);
    sh.setShiftSamplerBinding(kBindSampler);
    sh.setAutoMapBindings(true);
    sh.setAutoMapLocations(true);
    glslang::TProgram prog;
    if (!sh.parse(GetDefaultResources(), 100, false, messages)) {
        SetText(err, sh.getInfoLog());
        return E_FAIL;
    }
    prog.addShader(&sh);
    if (!prog.link(messages) || !prog.mapIO()) {
        SetText(err, prog.getInfoLog());
        return E_FAIL;
    }
    std::vector<uint32_t> words;
    glslang::SpvOptions opt;
    opt.disableOptimizer = true;
    glslang::GlslangToSpv(*prog.getIntermediate(lang), words, &opt);
    if (words.size() < 5) {
        SetText(err, "no code");
        return E_FAIL;
    }
    Reflect(words, h);
    // the names and source notes, half the code, are for tools only
    size_t kept = 5;
    for (size_t i = 5; i < words.size();) {
        uint32_t op = words[i] & 0xFFFF, n = std::max(words[i] >> 16, 1u);
        // OpSourceContinued, OpSource, OpSourceExtension, OpName, OpMemberName, OpString, OpLine
        if (!((op >= 2 && op <= 8) || op == 317))
            for (size_t k = 0; k < n && i + k < words.size(); k++) words[kept++] = words[i + k];
        i += n;
    }
    words.resize(kept);
    h.words = uint32_t(words.size());
    auto* b = new Blob;
    b->data.resize(sizeof(h) + words.size() * 4);
    std::memcpy(b->data.data(), &h, sizeof(h));
    std::memcpy(b->data.data() + sizeof(h), words.data(), words.size() * 4);
    *code = b;
    return S_OK;
}

namespace gpu::hlsl {

HRESULT Compile(const void* src, size_t size, const char* name, const char* entry, const char* target, UINT flags,
                ID3DBlob** code, ID3DBlob** err) {
    return D3DCompile(src, size, name, nullptr, nullptr, entry, target, flags, 0, code, err);
}
HRESULT CreateBlob(size_t size, ID3DBlob** blob) { return D3DCreateBlob(size, blob); }
bool UnderWine() { return false; }

}  // namespace gpu::hlsl
