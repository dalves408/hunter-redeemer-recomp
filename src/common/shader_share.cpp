// Sharing new shaders with the project: when the player has said yes (share_shaders in settings.toml, asked once by
// the overlay after the shaders are built, F1 > CONTROLS and Config.exe change it), the shader keys this PC has that
// the shipped list lacks (gpu::SharedShaderKeys: the ones from earlier runs, then each new one as it is met) are posted
// in the background to the project's Google Form. Its responses sheet is read by scripts/merge_shader_keys.py, which
// folds them into installer/shader_keys.bin for the next release.
//
// A post is the form's one field: a layout line ("HRSHKEY1 <pixel key size> <fixed key size>") and up to ~30,000
// characters of "HRK1 <base64>" lines. A key is what a shader is generated from, no names, paths or hardware details.
// Keys sent are remembered in shader_keys_shared.txt beside the exe (a hash each), so each goes once; a failed post
// is tried again later.
//
// The other way, with the same yes: the newest key list the project has published (the shader-keys release on GitHub,
// grown from those submissions with scripts/publish_shader_keys.py) is fetched in the background into
// shader_keys_online.bin beside the exe; the shaders it adds are built at once on an idle thread
// (gpu::BuildOnlineKeys) and every start builds the whole list (gpu/d3d11.cpp StartShaderBuild), so players get them
// without a new release. A list from a build with another key layout is not kept. Players can
// also download it from the release page and put it beside the exe as shader_keys_online.bin.
//
// Linux and Android also send and fetch the pipelines the game draws with (d3dvk::SharedPipelines: which two shaders go
// together, the vertex layout and drawing states), which a phone's driver is slow to build: as posts of their own to
// the same field, "HRPIPE01 <record size>" and "HRP1 <base64>" lines, and as pipelines.bin of the same release, kept as
// pipelines_online.bin and built at the next start.
//
// Without a yes nothing is sent and nothing is fetched: the thread waits until the setting is on (the player may turn
// it on in F1 during the run). The log's [SHADER-KEY] lines and shader_keys_local.bin are written either way, as
// before: they stay on the PC unless the player sends a log themselves.
//
// XBE_SHARE_URL and XBE_SHARE_FIELD (testing) stand in for the form's address and field, XBE_KEYS_URL for the list's.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifdef _WIN32
#include <winhttp.h>
#else
#include "posix/http.h"
#endif

#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include "app/app.h"
#include "core/log.h"
#include "gpu/backend.h"

#ifdef _WIN32
#pragma comment(lib, "winhttp.lib")
#endif

#ifndef _WIN32
namespace d3dvk {
std::vector<std::string> SharedPipelines(size_t from, std::string* layout);  // posix/d3d11_vk.cpp, as SharedShaderKeys
}
#endif

namespace shareshaders {

namespace {

// the project's form: its formResponse address and the long-answer field's entry name
constexpr char kFormUrl[] =
    "https://docs.google.com/forms/d/e/1FAIpQLSf9uH-HtHk81FTOK07rcBKbXbzaO5o5TX041Wsxy8YP-AoNpg/formResponse";
constexpr char kField[] = "entry.888787887";

// the published key list
constexpr char kKeysUrl[] =
    "https://github.com/dalves408/hunter-redeemer-recomp/releases/download/shader-keys/shader_keys.bin";

constexpr char kPipesUrl[] =
    "https://github.com/dalves408/hunter-redeemer-recomp/releases/download/shader-keys/pipelines.bin";

constexpr size_t kPostChars = 30000;      // a Sheets cell holds 50,000
constexpr int kFirstDelay = 20;           // seconds after the start: the keys from earlier runs
constexpr int kEvery = 300;               // then new ones at most this often
constexpr int kRetry = 900;               // after a failed post

std::string Env(const char* name, const char* fallback) {
    const char* v = std::getenv(name);
    return v && *v ? v : fallback;
}
std::string Url() { return Env("XBE_SHARE_URL", kFormUrl); }
std::string Field() { return Env("XBE_SHARE_FIELD", kField); }

uint64_t Fnv(const std::string& s) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) h = (h ^ c) * 1099511628211ull;
    return h;
}

std::filesystem::path SentFile() { return app::ExeDir() / "shader_keys_shared.txt"; }

std::unordered_set<uint64_t> ReadSent() {
    std::unordered_set<uint64_t> sent;
    FILE* f = _wfopen(SentFile().c_str(), L"r");
    if (!f) return sent;
    unsigned long long h;
    while (std::fscanf(f, "%llx", &h) == 1) sent.insert(h);
    std::fclose(f);
    return sent;
}

void MarkSent(const std::vector<uint64_t>& hashes) {
    FILE* f = _wfopen(SentFile().c_str(), L"a");
    if (!f) return;
    for (uint64_t h : hashes) std::fprintf(f, "%016llx\n", static_cast<unsigned long long>(h));
    std::fclose(f);
}

std::string FormEncode(const std::string& s) {
    static const char hex[] = "0123456789ABCDEF";
    std::string o;
    o.reserve(s.size() * 11 / 10);
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += char(c);
        else if (c == ' ') o += '+';
        else {
            o += '%';
            o += hex[c >> 4];
            o += hex[c & 15];
        }
    }
    return o;
}

#ifdef _WIN32
// one form post; the HTTP status (0: no answer)
DWORD Post(const std::string& payload) {
    std::string url = Url();
    std::wstring wurl(url.begin(), url.end());
    URL_COMPONENTS uc{sizeof(uc)};
    wchar_t host[256], path[2048];
    uc.lpszHostName = host;
    uc.dwHostNameLength = DWORD(std::size(host));
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = DWORD(std::size(path));
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) return 0;
    std::string body = Field() + "=" + FormEncode(payload);
    DWORD status = 0;
    HINTERNET s = WinHttpOpen(L"HunterRedeemer", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET c = s ? WinHttpConnect(s, host, uc.nPort, 0) : nullptr;
    HINTERNET r = c ? WinHttpOpenRequest(c, L"POST", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                    : nullptr;
    if (r) {
        WinHttpSetTimeouts(r, 10000, 10000, 20000, 20000);
        static const wchar_t kType[] = L"Content-Type: application/x-www-form-urlencoded\r\n";
        DWORD size = sizeof(status);
        if (WinHttpSendRequest(r, kType, DWORD(-1), body.data(), DWORD(body.size()), DWORD(body.size()), 0) &&
            WinHttpReceiveResponse(r, nullptr))
            WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                                &status, &size, WINHTTP_NO_HEADER_INDEX);
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    if (s) WinHttpCloseHandle(s);
    return status;
}

// a GET's body; false unless it answered 200
bool Get(const std::string& url, std::string& body) {
    std::wstring wurl(url.begin(), url.end());
    URL_COMPONENTS uc{sizeof(uc)};
    wchar_t host[256], path[2048];
    uc.lpszHostName = host;
    uc.dwHostNameLength = DWORD(std::size(host));
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = DWORD(std::size(path));
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) return false;
    DWORD status = 0;
    HINTERNET s = WinHttpOpen(L"HunterRedeemer", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET c = s ? WinHttpConnect(s, host, uc.nPort, 0) : nullptr;
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                    : nullptr;
    if (r) {
        WinHttpSetTimeouts(r, 10000, 10000, 20000, 30000);
        DWORD size = sizeof(status);
        if (WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(r, nullptr) &&
            WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                                &status, &size, WINHTTP_NO_HEADER_INDEX) &&
            status == 200) {
            for (DWORD n = 0; WinHttpQueryDataAvailable(r, &n) && n && body.size() < (16u << 20);) {
                size_t at = body.size();
                body.resize(at + n);
                DWORD got = 0;
                if (!WinHttpReadData(r, body.data() + at, n, &got)) break;
                body.resize(at + got);
            }
        }
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    if (s) WinHttpCloseHandle(s);
    return status == 200 && !body.empty();
}
#else
DWORD Post(const std::string& payload) {
    std::string form = Field() + "=" + FormEncode(payload);
    return DWORD(HttpRequest(Url(), &form, nullptr, 0));
}
bool Get(const std::string& url, std::string& body) {
    return HttpRequest(url, nullptr, &body, 16u << 20) == 200 && !body.empty();
}
#endif

// a published list into its file; false when it was there already, or cannot be written
bool Keep(const std::filesystem::path& file, const std::string& body) {
    std::string have;
    if (FILE* f = _wfopen(file.c_str(), L"rb")) {
        char buf[65536];
        for (size_t n; (n = std::fread(buf, 1, sizeof(buf), f)) > 0;) have.append(buf, n);
        std::fclose(f);
    }
    if (have == body) {
        LOGR("shader list: %s is up to date (%zu bytes)", file.filename().string().c_str(), body.size());
        return false;
    }
    std::filesystem::path tmp = file;
    tmp += L".tmp";
    FILE* f = _wfopen(tmp.c_str(), L"wb");
    if (!f) return false;
    bool ok = std::fwrite(body.data(), 1, body.size(), f) == body.size();
    ok = std::fclose(f) == 0 && ok;
    if (ok && MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    _wremove(tmp.c_str());
    return false;
}

#ifndef _WIN32
// the published pipelines, built at the next start
void UpdatePipelines() {
    std::string body, layout;
    if (!Get(Env("XBE_PIPES_URL", kPipesUrl), body)) return;
    d3dvk::SharedPipelines(~size_t(0), &layout);  // "HRPIPE01 <record size>"
    uint32_t size = 0;
    if (body.size() >= 12) std::memcpy(&size, body.data() + 8, 4);
    if (body.compare(0, 8, layout, 0, 8) != 0 || std::to_string(size) != layout.substr(9)) {
        LOGR("shader list: the published pipelines are for another build, not kept");
        return;
    }
    if (Keep(app::CacheDir() / "pipelines_online.bin", body))
        LOGR("shader list: new pipelines fetched (%zu bytes), built at the next start", body.size());
}
#endif

// the published key list into shader_keys_online.bin when it is new and of this build's layout
void UpdateKeys() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_IDLE);
    std::string url = Env("XBE_KEYS_URL", kKeysUrl), body;
    if (!Get(url, body)) {
        LOGR("shader list: no published list to fetch");
        return;
    }
    std::string layout;
    gpu::SharedShaderKeys(~size_t(0), &layout);  // "HRSHKEY1 <pixel key size> <fixed key size>"
    uint32_t pk = 0, fk = 0;
    std::sscanf(layout.c_str(), "HRSHKEY1 %u %u", &pk, &fk);
    uint32_t h[2]{};
    if (body.size() < 16 || body.compare(0, 8, "HRSHKEY1") != 0 || (std::memcpy(h, body.data() + 8, 8), h[0] != pk) ||
        h[1] != fk) {
        LOGR("shader list: the published list is for another build, not kept");
        return;
    }
    if (!Keep(app::CacheDir() / "shader_keys_online.bin", body)) return;
    // its new shaders are built now, in the background (the startup build read the old list)
    for (int tries = 0;; tries++) {
        int n = gpu::BuildOnlineKeys();
        if (n >= 0) {
            LOGR("shader list: a new list fetched (%zu bytes), %d new key%s, building them now", body.size(), n,
                 n == 1 ? "" : "s");
            break;
        }
        if (tries == 60) {
            LOGR("shader list: a new list fetched (%zu bytes); its shaders are built at the next start", body.size());
            break;
        }
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
}

// the keys in shader_keys_online.bin, hashed as their "HRK1 <base64>" lines: the project has them, so they are not sent
std::unordered_set<uint64_t> Published() {
    std::unordered_set<uint64_t> out;
    FILE* f = _wfopen((app::CacheDir() / "shader_keys_online.bin").c_str(), L"rb");
    if (!f) return out;
    std::string d;
    char buf[65536];
    for (size_t n; (n = std::fread(buf, 1, sizeof(buf), f)) > 0;) d.append(buf, n);
    std::fclose(f);
    static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (size_t at = 16; at + 5 <= d.size();) {
        uint32_t size;
        std::memcpy(&size, d.data() + at + 1, 4);
        if (size > d.size() - at - 5) break;
        // a record is the kind, the key's size, the key; a line is the kind and the key in base64
        std::string raw(1, d[at]), line = "HRK1 ";
        raw.append(d.data() + at + 5, size);
        for (size_t i = 0; i < raw.size(); i += 3) {
            auto u = [&](size_t k) { return k < raw.size() ? uint32_t(uint8_t(raw[k])) : 0u; };
            uint32_t v = u(i) << 16 | u(i + 1) << 8 | u(i + 2);
            line += b64[v >> 18 & 63];
            line += b64[v >> 12 & 63];
            line += i + 1 < raw.size() ? b64[v >> 6 & 63] : '=';
            line += i + 2 < raw.size() ? b64[v & 63] : '=';
        }
        out.insert(Fnv(line));
        at += 5 + size;
    }
    return out;
}

void Run() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_IDLE);
    std::unordered_set<uint64_t> sent = ReadSent();
    for (uint64_t h : Published()) sent.insert(h);  // the project has these already
    struct Source {
        std::vector<std::string> (*lines)(size_t from, std::string* layout);
        const char* what;
        size_t seen = 0;  // read up to here
        std::string layout;
        std::vector<std::pair<std::string, uint64_t>> pending;
    };
    std::vector<Source> sources;
    sources.push_back({gpu::SharedShaderKeys, "shader"});
#ifndef _WIN32
    sources.push_back({d3dvk::SharedPipelines, "pipeline"});
#endif
    int wait = kFirstDelay;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(wait));
        wait = kEvery;
        for (Source& src : sources) {
            for (std::string& line : src.lines(src.seen, &src.layout)) {
                src.seen++;
                uint64_t h = Fnv(line);
                if (sent.insert(h).second) src.pending.emplace_back(std::move(line), h);
            }
            auto& pending = src.pending;
            if (pending.empty() || app::Get().share_shaders != 1) continue;
            size_t done = 0;
            while (done < pending.size()) {
                std::string payload = src.layout;
                std::vector<uint64_t> hashes;
                size_t end = done;
                while (end < pending.size() && (end == done || payload.size() + pending[end].first.size() < kPostChars)) {
                    payload += "\n" + pending[end].first;
                    hashes.push_back(pending[end].second);
                    end++;
                }
                DWORD status = Post(payload);
                if (status != 200) {
                    LOGR("share: sending %zu new %s%s failed (HTTP %u), trying again later", pending.size() - done,
                         src.what, pending.size() - done == 1 ? "" : "s", unsigned(status));
                    wait = kRetry;
                    break;
                }
                MarkSent(hashes);
                LOGR("share: sent %zu new %s%s", hashes.size(), src.what, hashes.size() == 1 ? "" : "s");
                done = end;
            }
            pending.erase(pending.begin(), pending.begin() + ptrdiff_t(done));
        }
    }
}

}  // namespace

// the form is set (a build without one never asks)
bool Configured() { return !Url().empty() && !Field().empty(); }

// the player has not been asked yet
bool ShouldAsk() { return Configured() && app::Get().share_shaders < 0; }

// once, at the start: a thread that does nothing until the player has said yes, then fetches the published list
// and sends new keys (only while the setting stays on)
void Start() {
    if (!Configured()) return;
    std::thread([] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_IDLE);
        while (app::Get().share_shaders != 1) std::this_thread::sleep_for(std::chrono::seconds(2));
        LOGR("share: on; fetching the newest shader list, sending new shaders");
        UpdateKeys();
#ifndef _WIN32
        UpdatePipelines();
#endif
        Run();
    }).detach();
}

}  // namespace shareshaders
