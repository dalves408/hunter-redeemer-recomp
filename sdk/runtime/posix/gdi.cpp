// See include/gdi.h. Text is drawn by stb_truetype (the copy in Dear ImGui). The menus' Windows fonts may not be given
// away: a fonts folder beside the game comes first, then whichever installed font is closest.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

#include "app/app.h"
#include "core/log.h"
#include "posix/include/windows.h"

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "imstb_truetype.h"
#pragma clang diagnostic pop

namespace {

// ---- fonts ----------------------------------------------------------------------------------------------------------

struct Glyph {
    int x0 = 0, y0 = 0, w = 0, h = 0;
    std::vector<uint8_t> cov;
};
struct Face {
    std::vector<uint8_t> data;
    stbtt_fontinfo info{};
    int asc = 0, desc = 0;                       // font units
    std::unordered_map<uint64_t, Glyph> glyphs;  // by size (1/16 px), place in the pixel (1/4) and glyph

    float Scale(float em) const { return stbtt_ScaleForMappingEmToPixels(&info, em); }
    int Index(uint32_t c) const { return stbtt_FindGlyphIndex(&info, int(c)); }
    float Advance(uint32_t c, float em) const {
        int a = 0, l = 0;
        stbtt_GetGlyphHMetrics(&info, Index(c), &a, &l);
        return float(a) * Scale(em);
    }
    const Glyph& Get(uint32_t c, float em, int quarter) {
        int gi = Index(c);
        uint64_t key = uint64_t(std::lround(em * 16)) << 32 | uint64_t(quarter) << 24 | uint32_t(gi);
        auto [it, fresh] = glyphs.try_emplace(key);
        Glyph& g = it->second;
        if (fresh) {
            float s = Scale(em), shift = float(quarter) / 4;
            int x1 = 0, y1 = 0;
            stbtt_GetGlyphBitmapBoxSubpixel(&info, gi, s, s, shift, 0, &g.x0, &g.y0, &x1, &y1);
            g.w = x1 - g.x0, g.h = y1 - g.y0;
            if (g.w > 0 && g.h > 0) {
                g.cov.resize(size_t(g.w) * size_t(g.h));
                stbtt_MakeGlyphBitmapSubpixel(&info, g.cov.data(), g.w, g.h, g.w, s, s, shift, 0, gi);
            }
        }
        return g;
    }
};

std::recursive_mutex g_mu;  // the faces

enum Style { kImpact, kBody, kBodyBold, kSans, kSansSemi, kSansBold, kStyles };
const std::vector<const char*> kFiles[kStyles] = {
    {"Anton-Regular.ttf", "impact.ttf", "Impact.ttf", "NotoSans-ExtraCondensedBlack.ttf", "NotoSans-CondensedBlack.ttf",
     "NotoSans-CondensedBold.ttf", "DejaVuSansCondensed-Bold.ttf"},
    {"BarlowSemiCondensed-Regular.ttf", "NotoSans-SemiCondensed.ttf", "NotoSans-Condensed.ttf",
     "RobotoCondensed-Regular.ttf", "DejaVuSansCondensed.ttf"},
    {"BarlowSemiCondensed-SemiBold.ttf", "NotoSans-SemiCondensedSemiBold.ttf", "NotoSans-CondensedSemiBold.ttf",
     "RobotoCondensed-Bold.ttf", "DejaVuSansCondensed-Bold.ttf"},
    {"OpenSans-Regular.ttf", "segoeui.ttf"},
    {"OpenSans-SemiBold.ttf", "seguisb.ttf", "NotoSans-SemiBold.ttf"},
    {"OpenSans-Bold.ttf", "segoeuib.ttf", "NotoSans-Bold.ttf", "Roboto-Bold.ttf", "DejaVuSans-Bold.ttf",
     "LiberationSans-Bold.ttf"},
};
const char* const kAny[] = {"NotoSans-Regular.ttf", "Roboto-Regular.ttf", "DejaVuSans.ttf", "LiberationSans-Regular.ttf"};

Face* LoadFace(Style style) {
    static Face* faces[kStyles] = {};
    if (faces[style]) return faces[style];
    namespace fs = std::filesystem;
    static const std::map<std::string, fs::path> installed = [] {
        std::map<std::string, fs::path> m;
        const char* home = std::getenv("HOME");
        std::string h = home ? home : "";
        for (const fs::path& dir : {app::ExeDir() / "fonts", fs::path(h + "/.local/share/fonts"), fs::path(h + "/.fonts"),
                                    fs::path("/usr/local/share/fonts"), fs::path("/usr/share/fonts"),
                                    fs::path("/system/fonts"), fs::path("/run/host/fonts")}) {
            std::error_code ec;
            for (auto it = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec);
                 !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
                if (auto ext = it->path().extension(); ext == ".ttf" || ext == ".TTF" || ext == ".otf")
                    m.try_emplace(it->path().filename().string(), it->path());
        }
        return m;
    }();
    auto open = [&](const fs::path& p) {
        FILE* in = std::fopen(p.c_str(), "rb");
        if (!in) return false;
        auto f = std::make_unique<Face>();
        std::fseek(in, 0, SEEK_END);
        f->data.resize(size_t(std::max(std::ftell(in), 0L)));
        std::fseek(in, 0, SEEK_SET);
        bool ok = std::fread(f->data.data(), 1, f->data.size(), in) == f->data.size() && f->data.size() > 64;
        std::fclose(in);
        if (!ok || !stbtt_InitFont(&f->info, f->data.data(), stbtt_GetFontOffsetForIndex(f->data.data(), 0))) return false;
        int gap = 0;
        stbtt_GetFontVMetrics(&f->info, &f->asc, &f->desc, &gap);
        LOGR("menus: font %d: %s", int(style), p.filename().c_str());
        faces[style] = f.release();
        return true;
    };
    for (const char* name : kFiles[style])
        if (auto it = installed.find(name); it != installed.end() && open(it->second)) return faces[style];
    for (const char* name : kAny)
        if (auto it = installed.find(name); it != installed.end() && open(it->second)) return faces[style];
    for (auto& [name, path] : installed)
        if (open(path)) return faces[style];
    static bool told = false;
    if (!told) LOGE("menus: no font found, the menus have no text");
    told = true;
    return nullptr;
}

uint32_t Blend(uint32_t d, uint32_t r, uint32_t g, uint32_t b, uint32_t a) {  // onto premultiplied
    uint32_t n = 255 - a;
    auto ch = [&](int s, uint32_t v) { return (((d >> s) & 255) * n + v * a + 127) / 255 << s; };
    return ch(24, 255) | ch(16, r) | ch(8, g) | ch(0, b);
}

// a glyph with its origin at (x, y); GDI's text leaves the alpha alone
void PutGlyph(uint32_t* px, int w, int h, const RECT& clip, const Glyph& g, int x, int y, uint32_t r, uint32_t gr,
              uint32_t b, uint32_t alpha, bool keep_alpha) {
    int x0 = std::max({x + g.x0, int(clip.left), 0}), x1 = std::min({x + g.x0 + g.w, int(clip.right), w});
    int y0 = std::max({y + g.y0, int(clip.top), 0}), y1 = std::min({y + g.y0 + g.h, int(clip.bottom), h});
    for (int j = y0; j < y1; j++)
        for (int i = x0; i < x1; i++) {
            uint32_t c = g.cov[size_t(j - y - g.y0) * size_t(g.w) + size_t(i - x - g.x0)] * alpha / 255;
            if (!c) continue;
            uint32_t& p = px[size_t(j) * size_t(w) + size_t(i)];
            uint32_t v = Blend(p, r, gr, b, c);
            p = keep_alpha ? (v & 0xFFFFFF) | (p & 0xFF000000u) : v;
        }
}

// ---- GDI's objects --------------------------------------------------------------------------------------------------

enum Kind { kBitmap, kFont, kBrush };
struct Obj {
    Kind kind;
    bool stock = false;
};
struct BitmapObj : Obj {
    std::vector<uint32_t> px;
    int w = 0, h = 0;
};
struct FontObj : Obj {
    LOGFONTA lf{};
    Face* face = nullptr;
    float em = 0;
};
struct BrushObj : Obj {
    COLORREF c;
};

// what a new DC has selected
BitmapObj* StockBitmap() {
    static BitmapObj b;
    b.kind = kBitmap, b.stock = true;
    return &b;
}
FontObj* StockFont() {
    static FontObj f;
    f.kind = kFont, f.stock = true;
    return &f;
}

int GdiAdvance(const FontObj& f, char c) { return int(std::lround(f.face->Advance(uint8_t(c), f.em))); }
int GdiWidth(const FontObj& f, const std::string& s) {
    int w = 0;
    for (char c : s) w += GdiAdvance(f, c);
    return w;
}

}  // namespace

struct GdiDc {
    BitmapObj* bm = StockBitmap();
    FontObj* font = StockFont();
    COLORREF text = 0;
};

HDC GetDC(HWND) { return new GdiDc; }
int ReleaseDC(HWND, HDC dc) {
    delete dc;
    return 1;
}
HDC CreateCompatibleDC(HDC) { return new GdiDc; }
BOOL DeleteDC(HDC dc) {
    delete dc;
    return TRUE;
}
HBITMAP CreateDIBSection(HDC, const BITMAPINFO* bi, UINT, void** bits, void*, DWORD) {
    auto* b = new BitmapObj;
    b->kind = kBitmap;
    b->w = bi->bmiHeader.biWidth;
    b->h = std::abs(bi->bmiHeader.biHeight);
    b->px.resize(size_t(b->w) * size_t(b->h));
    if (bits) *bits = b->px.data();
    return static_cast<Obj*>(b);
}
HGDIOBJ SelectObject(HDC dc, HGDIOBJ o) {
    auto* obj = static_cast<Obj*>(o);
    if (!obj) return nullptr;
    if (obj->kind == kBitmap) return static_cast<Obj*>(std::exchange(dc->bm, static_cast<BitmapObj*>(obj)));
    if (obj->kind == kFont) return static_cast<Obj*>(std::exchange(dc->font, static_cast<FontObj*>(obj)));
    return nullptr;
}
BOOL DeleteObject(HGDIOBJ o) {
    auto* obj = static_cast<Obj*>(o);
    if (!obj || obj->stock) return FALSE;
    if (obj->kind == kBitmap) delete static_cast<BitmapObj*>(obj);
    else if (obj->kind == kFont) delete static_cast<FontObj*>(obj);
    else delete static_cast<BrushObj*>(obj);
    return TRUE;
}
int GetObjectA(HGDIOBJ o, int size, void* out) {
    auto* obj = static_cast<Obj*>(o);
    if (obj->kind == kFont && size == int(sizeof(LOGFONTA))) {
        *static_cast<LOGFONTA*>(out) = static_cast<FontObj*>(obj)->lf;
        return size;
    }
    if (obj->kind == kBitmap && size == int(sizeof(BITMAP))) {
        auto* b = static_cast<BitmapObj*>(obj);
        *static_cast<BITMAP*>(out) = {0, b->w, b->h, b->w * 4, 1, 32, b->px.data()};
        return size;
    }
    return 0;
}

HFONT CreateFontA(int height, int, int, int, int weight, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD,
                  const char* name) {
    std::lock_guard lock(g_mu);
    auto* f = new FontObj;
    f->kind = kFont;
    f->lf.lfHeight = height;
    f->lf.lfWeight = weight;
    std::snprintf(f->lf.lfFaceName, sizeof(f->lf.lfFaceName), "%s", name);
    f->face = LoadFace(!std::strcmp(name, "Impact") ? kImpact : weight >= FW_SEMIBOLD ? kBodyBold : kBody);
    f->em = float(std::abs(height));
    return static_cast<Obj*>(f);
}
int SetBkMode(HDC, int) { return TRANSPARENT; }
COLORREF SetTextColor(HDC dc, COLORREF c) { return std::exchange(dc->text, c); }

BOOL GetTextExtentPoint32A(HDC dc, const char* s, int n, SIZE* out) {
    std::lock_guard lock(g_mu);
    *out = {};
    FontObj* f = dc->font;
    if (!f->face) return FALSE;
    out->cx = GdiWidth(*f, std::string(s, size_t(n)));
    out->cy = LONG(std::lround(float(f->face->asc - f->face->desc) * f->face->Scale(f->em)));
    return TRUE;
}

int DrawTextA(HDC dc, const char* s, int n, RECT* r, UINT fmt) {
    std::lock_guard lock(g_mu);
    FontObj* f = dc->font;
    if (!f->face) return 0;
    std::string text = n < 0 ? std::string(s) : std::string(s, size_t(n));
    float scale = f->face->Scale(f->em);
    int asc = int(std::lround(float(f->face->asc) * scale));
    int line_h = asc + int(std::lround(-float(f->face->desc) * scale));
    int width = r->right - r->left;
    std::vector<std::string> lines;
    if (fmt & DT_SINGLELINE) {
        lines.push_back(text);
    } else {
        std::string cur;
        for (size_t at = 0; at <= text.size();) {
            size_t e = text.find_first_of(" \n", at);
            if (e == std::string::npos) e = text.size();
            std::string word = text.substr(at, e - at), with = cur.empty() ? word : cur + " " + word;
            if ((fmt & DT_WORDBREAK) && !cur.empty() && GdiWidth(*f, with) > width) {
                lines.push_back(cur);
                cur = word;
            } else {
                cur = with;
            }
            if (e < text.size() && text[e] == '\n') {
                lines.push_back(cur);
                cur.clear();
            }
            at = e + 1;
        }
        lines.push_back(cur);
    }
    if (std::string& l = lines.back(); (fmt & DT_END_ELLIPSIS) && GdiWidth(*f, l) > width) {
        int dots = GdiWidth(*f, "...");
        while (!l.empty() && GdiWidth(*f, l) + dots > width) l.pop_back();
        l += "...";
    }
    int y = r->top;
    if ((fmt & DT_VCENTER) && (fmt & DT_SINGLELINE)) y += (r->bottom - r->top - line_h) / 2;
    BitmapObj& b = *dc->bm;
    for (const std::string& l : lines) {
        int x = r->left;
        if (fmt & DT_CENTER) x += (width - GdiWidth(*f, l)) / 2;
        else if (fmt & DT_RIGHT) x = r->right - GdiWidth(*f, l);
        for (char c : l) {
            PutGlyph(b.px.data(), b.w, b.h, *r, f->face->Get(uint8_t(c), f->em, 0), x, y + asc, GetRValue(dc->text),
                     GetGValue(dc->text), GetBValue(dc->text), 255, true);
            x += GdiAdvance(*f, c);
        }
        y += line_h;
    }
    return line_h * int(lines.size());
}

HBRUSH CreateSolidBrush(COLORREF c) {
    auto* b = new BrushObj;
    b->kind = kBrush;
    b->c = c;
    return static_cast<Obj*>(b);
}
int FillRect(HDC dc, const RECT* r, HBRUSH brush) {
    BitmapObj& b = *dc->bm;
    COLORREF c = static_cast<BrushObj*>(static_cast<Obj*>(brush))->c;
    uint32_t v = uint32_t(GetRValue(c)) << 16 | uint32_t(GetGValue(c)) << 8 | GetBValue(c);
    for (int y = std::max<int>(r->top, 0); y < std::min<int>(r->bottom, b.h); y++)
        for (int x = std::max<int>(r->left, 0); x < std::min<int>(r->right, b.w); x++)
            b.px[size_t(y) * size_t(b.w) + size_t(x)] = v;
    return 1;
}

namespace {

// a part of a picture scaled to w x h: the average of what a pixel covers, or between pixels when made larger
template <typename F>
void ScalePicture(const BitmapObj& s, int sx, int sy, int sw, int sh, int w, int h, F&& put) {
    float kx = float(sw) / float(w), ky = float(sh) / float(h);
    auto sample = [&](float fx, float fy, float out[4]) {
        fx = std::clamp(fx - 0.5f, 0.0f, float(sw - 1)), fy = std::clamp(fy - 0.5f, 0.0f, float(sh - 1));
        int x0 = int(fx), y0 = int(fy), x1 = std::min(x0 + 1, sw - 1), y1 = std::min(y0 + 1, sh - 1);
        float tx = fx - float(x0), ty = fy - float(y0);
        const struct {
            int x, y;
            float w;
        } four[] = {{x0, y0, (1 - tx) * (1 - ty)}, {x1, y0, tx * (1 - ty)}, {x0, y1, (1 - tx) * ty}, {x1, y1, tx * ty}};
        for (auto& q : four) {
            uint32_t p = s.px[size_t(sy + q.y) * size_t(s.w) + size_t(sx + q.x)];
            for (int c = 0; c < 4; c++) out[c] += float((p >> (c * 8)) & 255) * q.w;
        }
    };
    int nx = std::clamp(int(std::ceil(kx)), 1, 8), ny = std::clamp(int(std::ceil(ky)), 1, 8);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            float sum[4] = {};
            for (int j = 0; j < ny; j++)
                for (int i = 0; i < nx; i++)
                    sample((float(x) + (float(i) + 0.5f) / float(nx)) * kx, (float(y) + (float(j) + 0.5f) / float(ny)) * ky,
                           sum);
            uint32_t p = 0;
            for (int c = 0; c < 4; c++) p |= uint32_t(std::clamp(sum[c] / float(nx * ny) + 0.5f, 0.0f, 255.0f)) << (c * 8);
            put(x, y, p);
        }
}

bool Inside(const BitmapObj& s, int sx, int sy, int sw, int sh, int w, int h) {
    return w > 0 && h > 0 && sw > 0 && sh > 0 && sx >= 0 && sy >= 0 && sx + sw <= s.w && sy + sh <= s.h;
}

}  // namespace

BOOL StretchBlt(HDC dc, int x, int y, int w, int h, HDC src, int sx, int sy, int sw, int sh, DWORD) {
    BitmapObj &d = *dc->bm, &s = *src->bm;
    if (!Inside(s, sx, sy, sw, sh, w, h)) return FALSE;
    ScalePicture(s, sx, sy, sw, sh, w, h, [&](int i, int j, uint32_t p) {
        int dx = x + i, dy = y + j;
        if (dx >= 0 && dy >= 0 && dx < d.w && dy < d.h) d.px[size_t(dy) * size_t(d.w) + size_t(dx)] = p;
    });
    return TRUE;
}
BOOL GdiAlphaBlend(HDC dc, int x, int y, int w, int h, HDC src, int sx, int sy, int sw, int sh, BLENDFUNCTION bf) {
    BitmapObj &d = *dc->bm, &s = *src->bm;
    if (!Inside(s, sx, sy, sw, sh, w, h)) return FALSE;
    uint32_t k = bf.SourceConstantAlpha;
    ScalePicture(s, sx, sy, sw, sh, w, h, [&](int i, int j, uint32_t p) {
        int dx = x + i, dy = y + j;
        if (dx < 0 || dy < 0 || dx >= d.w || dy >= d.h) return;
        uint32_t& o = d.px[size_t(dy) * size_t(d.w) + size_t(dx)];
        uint32_t n = 255 - (p >> 24) * k / 255, out = 0;
        for (int c = 0; c < 32; c += 8)
            out |= std::min(((p >> c) & 255) * k / 255 + ((o >> c) & 255) * n / 255, 255u) << c;
        o = out;
    });
    return TRUE;
}

HGDIOBJ LoadImageW(void*, int id, UINT, int, int, UINT) {
    size_t size = 0;
    const unsigned char* f = HostResource(id, &size);
    BITMAPINFOHEADER h;
    if (!f || size < 14 + sizeof(h)) return nullptr;
    uint32_t off = 0;
    std::memcpy(&off, f + 10, 4);
    std::memcpy(&h, f + 14, sizeof(h));
    int w = h.biWidth, hh = std::abs(h.biHeight), bytes = h.biBitCount / 8;
    if ((bytes != 3 && bytes != 4) || w <= 0) return nullptr;
    size_t pitch = (size_t(w) * size_t(bytes) + 3) & ~size_t(3);
    if (off + pitch * size_t(hh) > size) return nullptr;
    auto* b = new BitmapObj;
    b->kind = kBitmap;
    b->w = w, b->h = hh;
    b->px.resize(size_t(w) * size_t(hh));
    for (int y = 0; y < hh; y++) {
        const unsigned char* row = f + off + pitch * size_t(h.biHeight > 0 ? hh - 1 - y : y);
        for (int x = 0; x < w; x++, row += bytes)
            b->px[size_t(y) * size_t(w) + size_t(x)] = uint32_t(row[0]) | uint32_t(row[1]) << 8 | uint32_t(row[2]) << 16 |
                                                       (bytes == 4 ? uint32_t(row[3]) << 24 : 0);
    }
    return static_cast<Obj*>(b);
}

// ---- the menus' window ----------------------------------------------------------------------------------------------

namespace d3dvk {  // d3d11_vk.cpp
void SetMenuPicture(const uint32_t* px, int w, int h);  // premultiplied BGRA
void ShowMenuPicture(bool on);
}  // namespace d3dvk

static bool g_menu_shown = false;
HWND CreateMenuWindow() { return reinterpret_cast<HWND>(&g_menu_shown); }
BOOL UpdateLayeredWindow(HWND, HDC, POINT*, SIZE* size, HDC src, POINT*, COLORREF, BLENDFUNCTION*, DWORD) {
    if (size->cx != src->bm->w || size->cy != src->bm->h) return FALSE;
    d3dvk::SetMenuPicture(src->bm->px.data(), src->bm->w, src->bm->h);
    return TRUE;
}
BOOL ShowWindow(HWND, int how) {
    g_menu_shown = how != SW_HIDE;
    d3dvk::ShowMenuPicture(g_menu_shown);
    return TRUE;
}
BOOL IsWindowVisible(HWND) { return g_menu_shown; }

// ---- GDI+ -----------------------------------------------------------------------------------------------------------

namespace Gdiplus {

namespace {

// how much of each pixel in a box a shape covers
struct Cover {
    int x0, y0, w, h;
    std::vector<float> a;
    Cover(const Bitmap& b, float l, float t, float r, float bt) {
        x0 = std::max(int(std::floor(l)), 0), y0 = std::max(int(std::floor(t)), 0);
        w = std::max(std::min(int(std::ceil(r)), b.w) - x0, 0), h = std::max(std::min(int(std::ceil(bt)), b.h) - y0, 0);
        a.assign(size_t(w) * size_t(h), 0);
    }
    void Paint(const Bitmap& b, const Brush& br) const {
        for (int y = 0; y < h; y++) {
            float t = br.y1 > br.y0 ? std::clamp((float(y0 + y) + 0.5f - br.y0) / (br.y1 - br.y0), 0.0f, 1.0f) : 0;
            auto mix = [&](BYTE p, BYTE q) { return uint32_t(float(p) + (float(q) - float(p)) * t + 0.5f); };
            uint32_t cr = mix(br.c0.r, br.c1.r), cg = mix(br.c0.g, br.c1.g), cb = mix(br.c0.b, br.c1.b);
            float ca = float(mix(br.c0.a, br.c1.a));
            for (int x = 0; x < w; x++) {
                float c = a[size_t(y) * size_t(w) + size_t(x)];
                if (c <= 0) continue;
                uint32_t& p = b.px[size_t(y0 + y) * size_t(b.w) + size_t(x0 + x)];
                p = Blend(p, cr, cg, cb, uint32_t(std::min(c, 1.0f) * ca + 0.5f));
            }
        }
    }
};

struct Box {
    float l, t, r, b;
    Box(const PointF* p, int n) : l(p[0].X), t(p[0].Y), r(l), b(t) {
        for (int i = 1; i < n; i++)
            l = std::min(l, p[i].X), r = std::max(r, p[i].X), t = std::min(t, p[i].Y), b = std::max(b, p[i].Y);
    }
};

float TextWidth(const Face& f, const std::wstring& s, float em) {
    float w = 0;
    for (wchar_t c : s) w += f.Advance(uint32_t(c), em);
    return w;
}

}  // namespace

void GraphicsPath::AddArc(float x, float y, float w, float h, float start, float sweep) {
    int n = std::clamp(int(std::max(w, h) / 2), 4, 24);
    for (int i = 0; i <= n; i++) {
        float t = (start + sweep * float(i) / float(n)) * 3.14159265f / 180;
        p.push_back({x + w / 2 + std::cos(t) * w / 2, y + h / 2 + std::sin(t) * h / 2});
    }
}

void Graphics::FillPolygon(const Brush* br, const PointF* p, int n) {
    if (n < 3) return;
    Box box(p, n);
    Cover c(b_, box.l, box.t, box.r, box.b);
    constexpr int kSub = 4;
    std::vector<float> xs;
    for (int y = 0; y < c.h; y++)
        for (int s = 0; s < kSub; s++) {
            float fy = float(c.y0 + y) + (float(s) + 0.5f) / kSub;
            xs.clear();
            for (int i = 0, j = n - 1; i < n; j = i++)
                if ((p[i].Y > fy) != (p[j].Y > fy))
                    xs.push_back(p[j].X + (p[i].X - p[j].X) * (fy - p[j].Y) / (p[i].Y - p[j].Y));
            std::sort(xs.begin(), xs.end());
            for (size_t k = 0; k + 1 < xs.size(); k += 2) {
                float a = std::max(xs[k] - float(c.x0), 0.0f), e = std::min(xs[k + 1] - float(c.x0), float(c.w));
                for (int x = int(a); x < c.w && float(x) < e; x++)
                    c.a[size_t(y) * size_t(c.w) + size_t(x)] +=
                        std::max(std::min(e, float(x + 1)) - std::max(a, float(x)), 0.0f) / kSub;
            }
        }
    c.Paint(b_, *br);
}

void Graphics::FillRectangle(const Brush* b, float x, float y, float w, float h) {
    float r = x + w, bt = y + h;
    if (!smooth_) x = std::round(x), y = std::round(y), r = std::round(r), bt = std::round(bt);  // whole pixels
    PointF p[4] = {{x, y}, {r, y}, {r, bt}, {x, bt}};
    FillPolygon(b, p, 4);
}

void Graphics::FillEllipse(const Brush* b, float x, float y, float w, float h) {
    GraphicsPath p;
    for (int a = 0; a < 360; a += 90) p.AddArc(x, y, w, h, float(a), 90);
    FillPath(b, &p);
}

void Graphics::Stroke(const Pen* pen, const PointF* p, int n, bool closed) {
    if (n < 2) return;
    float half = std::max(pen->width, 1.0f) / 2, m = half + 1;
    Box box(p, n);
    Cover c(b_, box.l - m, box.t - m, box.r + m, box.b + m);
    for (int i = 0; i < (closed ? n : n - 1); i++) {
        PointF a = p[i], e = p[(i + 1) % n];
        float dx = e.X - a.X, dy = e.Y - a.Y, len = std::hypot(dx, dy);
        if (len < 1e-4f) continue;
        dx /= len, dy /= len;
        int x0 = std::max(int(std::min(a.X, e.X) - m) - c.x0, 0), x1 = std::min(int(std::max(a.X, e.X) + m) + 1 - c.x0, c.w);
        int y0 = std::max(int(std::min(a.Y, e.Y) - m) - c.y0, 0), y1 = std::min(int(std::max(a.Y, e.Y) + m) + 1 - c.y0, c.h);
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++) {
                float qx = float(c.x0 + x) + 0.5f - a.X, qy = float(c.y0 + y) + 0.5f - a.Y;
                float along = qx * dx + qy * dy, off = std::fabs(qx * dy - qy * dx);
                // round where two sides meet, square at a line's ends
                float cov = closed ? half + 0.5f - std::hypot(off, std::max({-along, along - len, 0.0f}))
                                   : std::min(half + 0.5f - off, std::min(along, len - along) + 0.5f);
                float& q = c.a[size_t(y) * size_t(c.w) + size_t(x)];
                q = std::max(q, std::clamp(cov, 0.0f, 1.0f));
            }
    }
    c.Paint(b_, SolidBrush(pen->c));
}

Font::Font(const wchar_t* name, float size, int style, int) : size(size) {
    std::lock_guard lock(g_mu);
    face = LoadFace(style & FontStyleBold ? kSansBold : std::wcsstr(name, L"Semibold") ? kSansSemi : kSans);
}

const StringFormat* StringFormat::GenericTypographic() {
    static const StringFormat f;
    return &f;
}

void Graphics::MeasureString(const wchar_t* s, int n, const Font* f, PointF, const StringFormat*, RectF* out) const {
    std::lock_guard lock(g_mu);
    *out = {};
    if (auto* face = static_cast<Face*>(f->face)) {
        out->Width = TextWidth(*face, std::wstring(s, size_t(n)), f->size);
        out->Height = float(face->asc - face->desc) * face->Scale(f->size);
    }
}

void Graphics::DrawString(const wchar_t* s, int n, const Font* f, const RectF& r, const StringFormat* fmt, const Brush* b) {
    std::lock_guard lock(g_mu);
    auto* face = static_cast<Face*>(f->face);
    if (!face) return;
    std::wstring t(s, size_t(n));
    float w = TextWidth(*face, t, f->size);
    if (fmt->trimming && w > r.Width + 0.5f) {
        float dots = TextWidth(*face, L"...", f->size);
        while (!t.empty() && TextWidth(*face, t, f->size) + dots > r.Width) t.pop_back();
        t += L"...";
        w = TextWidth(*face, t, f->size);
    }
    float x = fmt->align == StringAlignmentNear     ? r.X
              : fmt->align == StringAlignmentCenter ? r.X + (r.Width - w) / 2
                                                    : r.X + r.Width - w;
    float scale = face->Scale(f->size), h = float(face->asc - face->desc) * scale;
    float y = fmt->line == StringAlignmentCenter ? r.Y + (r.Height - h) / 2 : r.Y;
    int base = int(std::lround(y + float(face->asc) * scale));
    RECT clip{0, 0, b_.w, b_.h};
    for (wchar_t c : t) {
        float at = std::floor(x * 4) / 4;
        int px = int(std::floor(at));
        PutGlyph(b_.px, b_.w, b_.h, clip, face->Get(uint32_t(c), f->size, int((at - float(px)) * 4)), px, base, b->c0.r,
                 b->c0.g, b->c0.b, b->c0.a, false);
        x += face->Advance(uint32_t(c), f->size);
    }
}

}  // namespace Gdiplus
