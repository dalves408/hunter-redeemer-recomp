// The game: its files or a disc image (.iso, .xiso) in assets, the copy the player picked before (game_path.txt beside
// the exe), or a disc image beside the exe under any name; with none of these the player is asked to pick one. The
// xbe must be the one this executable was recompiled from; another release's would run its own data under this code.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifdef _WIN32
#include <shobjidl.h>
#endif

#include <algorithm>
#include <cwctype>
#include <fstream>

#include "app/app.h"
#include "core/log.h"
#include "image_symbols.h"
#include "kernel/crypto.h"
#include "kernel/disc.h"

#ifdef _WIN32
#pragma comment(lib, "ole32.lib")
#endif

extern const char kImageSha1[];  // the xbe recompiled into this executable, written by CMake

namespace app {

#ifndef _WIN32
std::filesystem::path PickPath(bool folder);  // posix/window.cpp: the desktop's file dialog, empty when cancelled
#endif

namespace {

namespace fs = std::filesystem;

// assets beside the exe or in any folder above it (the build output)
fs::path FindAssets() {
    auto dir = ExeDir();
    std::error_code ec;
    for (int i = 0; i < 6; i++) {
        if (fs::is_directory(dir / "assets", ec)) return dir / "assets";
        if (!dir.has_parent_path() || dir.parent_path() == dir) break;
        dir = dir.parent_path();
    }
    return {};
}

bool IsImage(const fs::path& p) {
    std::wstring ext = p.extension().wstring();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](wchar_t c) { return wchar_t(std::towlower(c)); });
    return ext == L".iso" || ext == L".xiso";
}

std::vector<fs::path> ImagesIn(const fs::path& dir) {
    std::vector<fs::path> out;
    std::error_code ec;
    if (dir.empty()) return out;
    for (auto& e : fs::directory_iterator(dir, ec))
        if (IsImage(e.path()) && e.is_regular_file(ec)) out.push_back(e.path());
    std::sort(out.begin(), out.end());
    return out;
}

// the copy the player picked: one line, UTF-8
fs::path SavedPathFile() { return ExeDir() / "game_path.txt"; }

fs::path SavedPath() {
    std::ifstream f(SavedPathFile(), std::ios::binary);
    std::string line;
    if (!f || !std::getline(f, line)) return {};
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) line.pop_back();
    return line.empty() ? fs::path() : fs::path(std::u8string(line.begin(), line.end()));
}

void SavePath(const fs::path& p) {
    std::ofstream f(SavedPathFile(), std::ios::binary | std::ios::trunc);
    auto u = p.u8string();
    f.write(reinterpret_cast<const char*>(u.data()), std::streamsize(u.size()));
    f << "\r\n";
}

// asks for the player's copy: a disc image or the folder with default.xbe; empty when they cancel
#ifdef __ANDROID__
fs::path PickGame(const wchar_t*) { return {}; }  // SetupActivity asks and copies it to assets
#else
fs::path PickGame(const wchar_t* why) {
    std::wstring text = std::wstring(why) +
                        L"\n\nChoose your copy of the game (the Xbox disc, USA):\n\n"
                        L"Yes:  a disc image (.iso, .xiso)\nNo:  a folder with the game's files (default.xbe)\n"
                        L"Cancel:  quit\n\nThe game remembers your choice. A disc image put beside the game is found "
                        L"by itself.";
    int r = MessageBoxW(nullptr, text.c_str(), kGame.short_title, MB_ICONINFORMATION | MB_YESNOCANCEL);
    if (r == IDCANCEL) return {};
    bool folder = r == IDNO;
#ifdef _WIN32
    HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    fs::path out;
    IFileOpenDialog* dlg = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
        DWORD opts = 0;
        dlg->GetOptions(&opts);
        dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | (folder ? FOS_PICKFOLDERS : FOS_FILEMUSTEXIST));
        if (folder) {
            dlg->SetTitle(L"The folder with the game's files (default.xbe)");
        } else {
            COMDLG_FILTERSPEC types[] = {{L"Xbox disc image (*.iso, *.xiso)", L"*.iso;*.xiso"}, {L"All files", L"*.*"}};
            dlg->SetFileTypes(2, types);
            dlg->SetTitle(L"Your disc image of the game");
        }
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->Show(nullptr)) && SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                out = path;
                CoTaskMemFree(path);
            }
            item->Release();
        }
        dlg->Release();
    }
    if (SUCCEEDED(co)) CoUninitialize();
#else
    fs::path out = PickPath(folder);
#endif
    return out;
}
#endif

bool ReadHostFile(const fs::path& path, std::vector<uint8_t>& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), {});
    return true;
}

}  // namespace

std::string Sha1(const std::vector<uint8_t>& data) {
    alignas(8) uint8_t ctx[128];
    uint8_t digest[20];
    crypto::ShaInit(ctx);
    crypto::ShaUpdate(ctx, data.data(), data.size());
    crypto::ShaFinal(ctx, digest);
    std::string hex;
    for (uint8_t b : digest) {
        hex += "0123456789abcdef"[b >> 4];
        hex += "0123456789abcdef"[b & 15];
    }
    return hex;
}

bool FindGame(GameFiles& game) {
    fs::path assets = FindAssets();

    // the first copy with this xbe wins; another release is kept to offer
    GameFiles other;
    std::unique_ptr<kernel::Disc> other_disc;
    fs::path other_name;
    auto consider = [&](const fs::path& name, const fs::path& dir, std::vector<uint8_t> xbe,
                        std::unique_ptr<kernel::Disc> disc) {
        std::string sha = Sha1(xbe);
        bool match = sha == kImageSha1;
        LOGR("Game: %s in %s, sha1 %s%s", IMAGE_XBE, name.string().c_str(), sha.c_str(), match ? "" : ", another release");
        if (match) {
            game = {dir, std::move(xbe)};
            kernel::MountDisc(std::move(disc));
            return true;
        }
        if (other_name.empty()) {
            other = {dir, std::move(xbe)};
            other_disc = std::move(disc);
            other_name = name;
        }
        return false;
    };
    // a folder with the extracted files, or a disc image (its folder stands in for the files beside it)
    auto try_copy = [&](const fs::path& p) {
        std::error_code ec;
        std::vector<uint8_t> xbe;
        if (fs::is_directory(p, ec)) return ReadHostFile(p / IMAGE_XBE, xbe) && consider(p, p, std::move(xbe), nullptr);
        if (!fs::is_regular_file(p, ec)) return false;
        auto disc = std::make_unique<kernel::Disc>();
        std::string error;
        if (!disc->Open(p, error)) {
            LOGW("game: %s: %s", p.string().c_str(), error.c_str());
            return false;
        }
        if (!disc->Load(IMAGE_XBE, xbe)) {
            LOGW("game: %s has no %s", p.string().c_str(), IMAGE_XBE);
            return false;
        }
        return consider(p, p.parent_path(), std::move(xbe), std::move(disc));
    };

    // assets (the installers' copy) first, then the player's pick, then disc images beside the exe
    std::vector<fs::path> copies;
    if (!assets.empty()) {
        copies.push_back(assets);
        for (auto& i : ImagesIn(assets)) copies.push_back(i);
    }
    if (fs::path saved = SavedPath(); !saved.empty()) copies.push_back(saved);
    for (auto& i : ImagesIn(ExeDir())) copies.push_back(i);
    for (const fs::path& p : copies)
        if (try_copy(p)) return true;

    // nothing here: ask, until a copy with this xbe is picked or the player gives up
    const wchar_t* why = kGame.missing;
    while (other_name.empty()) {
        fs::path picked = PickGame(why);
        if (picked.empty()) return false;
        if (try_copy(picked)) {
            SavePath(picked);
            return true;
        }
        if (!other_name.empty()) {
            SavePath(picked);
            break;
        }
        why = L"That is not the game: no default.xbe was found there.";
    }
    std::wstring text = other_name.filename().wstring() +
                        L" is a different release of the game than this build was made from, and will most likely "
                        L"crash.\n\nStart it anyway?";
    if (MessageBoxW(nullptr, text.c_str(), kGame.short_title, MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES) return false;
    game = std::move(other);
    kernel::MountDisc(std::move(other_disc));
    return true;
}

}  // namespace app
