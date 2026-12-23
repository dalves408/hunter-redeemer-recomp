// Linux and Android: the part of GDI and GDI+ the menus draw with (posix/gdi.cpp), on 32-bit top-down bitmaps, and
// the layered window they are shown in, which is a picture the renderer lays over the game (posix/d3d11_vk.cpp).
#pragma once
#include <cstdint>
#include <vector>

#include "win_types.h"

struct GdiDc;
using HDC = GdiDc*;
using HGDIOBJ = void*;
using HBITMAP = void*;
using HFONT = void*;
using HBRUSH = void*;
using COLORREF = DWORD;

#define RGB(r, g, b) (COLORREF(BYTE(r)) | COLORREF(BYTE(g)) << 8 | COLORREF(BYTE(b)) << 16)
#define GetRValue(c) (BYTE(c))
#define GetGValue(c) (BYTE((c) >> 8))
#define GetBValue(c) (BYTE((c) >> 16))

enum { DT_TOP = 0, DT_LEFT = 0, DT_CENTER = 1, DT_RIGHT = 2, DT_VCENTER = 4, DT_WORDBREAK = 0x10, DT_SINGLELINE = 0x20,
       DT_NOPREFIX = 0x800, DT_END_ELLIPSIS = 0x8000 };
enum { FW_NORMAL = 400, FW_SEMIBOLD = 600, FW_BOLD = 700, DEFAULT_CHARSET = 1, ANTIALIASED_QUALITY = 4, TRANSPARENT = 1,
       HALFTONE = 4, DIB_RGB_COLORS = 0, IMAGE_BITMAP = 0, LR_CREATEDIBSECTION = 0x2000, AC_SRC_OVER = 0, AC_SRC_ALPHA = 1,
       ULW_ALPHA = 2, SW_HIDE = 0, SW_SHOWNOACTIVATE = 4 };
constexpr DWORD SRCCOPY = 0x00CC0020;

struct BITMAPINFO {
    BITMAPINFOHEADER bmiHeader;
    DWORD bmiColors[1];
};
struct BITMAP {
    LONG bmType, bmWidth, bmHeight, bmWidthBytes;
    WORD bmPlanes, bmBitsPixel;
    void* bmBits;
};
struct LOGFONTA {
    LONG lfHeight, lfWidth, lfEscapement, lfOrientation, lfWeight;
    char lfFaceName[32];
};
struct BLENDFUNCTION {
    BYTE BlendOp, BlendFlags, SourceConstantAlpha, AlphaFormat;
};

HDC GetDC(HWND);
int ReleaseDC(HWND, HDC);
HDC CreateCompatibleDC(HDC);
BOOL DeleteDC(HDC dc);
HBITMAP CreateDIBSection(HDC, const BITMAPINFO* bi, UINT, void** bits, void*, DWORD);
HGDIOBJ SelectObject(HDC dc, HGDIOBJ o);
BOOL DeleteObject(HGDIOBJ o);
int GetObjectA(HGDIOBJ o, int size, void* out);
#define GetObject GetObjectA
inline BOOL GdiFlush() { return TRUE; }
HFONT CreateFontA(int height, int, int, int, int weight, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD,
                  const char* face);
int SetBkMode(HDC, int);
COLORREF SetTextColor(HDC dc, COLORREF c);
int DrawTextA(HDC dc, const char* s, int n, RECT* r, UINT fmt);
BOOL GetTextExtentPoint32A(HDC dc, const char* s, int n, SIZE* out);
HBRUSH CreateSolidBrush(COLORREF c);
int FillRect(HDC dc, const RECT* r, HBRUSH b);
inline int SetStretchBltMode(HDC, int) { return 0; }
inline BOOL SetBrushOrgEx(HDC, int, int, POINT*) { return TRUE; }
BOOL StretchBlt(HDC dc, int x, int y, int w, int h, HDC src, int sx, int sy, int sw, int sh, DWORD);
BOOL GdiAlphaBlend(HDC dc, int x, int y, int w, int h, HDC src, int sx, int sy, int sw, int sh, BLENDFUNCTION bf);
inline BOOL InflateRect(RECT* r, int dx, int dy) {
    r->left -= dx, r->right += dx, r->top -= dy, r->bottom += dy;
    return TRUE;
}

// the game's pictures, which are resources of the Windows executable: a .bmp file's bytes by its number (the game's)
const unsigned char* HostResource(int id, size_t* size);
#define MAKEINTRESOURCEW(id) (id)
inline void* GetModuleHandleW(const wchar_t*) { return nullptr; }
HGDIOBJ LoadImageW(void*, int id, UINT, int, int, UINT);

// the menus' window: a handle that is not the game's
HWND CreateMenuWindow();
BOOL UpdateLayeredWindow(HWND, HDC, POINT*, SIZE* size, HDC src, POINT*, COLORREF, BLENDFUNCTION*, DWORD);
BOOL ShowWindow(HWND, int how);
BOOL IsWindowVisible(HWND);

enum { PixelFormat32bppPARGB = 0 };

namespace Gdiplus {

struct GdiplusStartupInput {};
inline int GdiplusStartup(ULONG_PTR*, const GdiplusStartupInput*, void*) { return 0; }

struct Color {
    BYTE a, r, g, b;
    Color(BYTE a, BYTE r, BYTE g, BYTE b) : a(a), r(r), g(g), b(b) {}
};
struct PointF {
    float X = 0, Y = 0;
    PointF() = default;
    PointF(float x, float y) : X(x), Y(y) {}
};
struct RectF {
    float X = 0, Y = 0, Width = 0, Height = 0;
    RectF() = default;
    RectF(float x, float y, float w, float h) : X(x), Y(y), Width(w), Height(h) {}
};

struct Brush {
    Color c0, c1;  // from y0 down to y1
    float y0 = 0, y1 = 0;
    Brush(Color a, Color b) : c0(a), c1(b) {}
};
struct SolidBrush : Brush {
    explicit SolidBrush(Color c) : Brush(c, c) {}
};
struct LinearGradientBrush : Brush {  // vertical ones only
    LinearGradientBrush(PointF a, PointF b, Color ca, Color cb) : Brush(ca, cb) { y0 = a.Y, y1 = b.Y; }
};
struct Pen {
    Color c;
    float width;
    Pen(Color c, float w) : c(c), width(w) {}
};

struct GraphicsPath {  // one closed figure
    std::vector<PointF> p;
    void AddArc(float x, float y, float w, float h, float start, float sweep);
    void CloseFigure() {}
};

enum { FontStyleRegular = 0, FontStyleBold = 1 };
enum { UnitPixel = 2 };
struct Font {
    void* face;
    float size;
    Font(const wchar_t* name, float size, int style, int unit);
};

enum { StringFormatFlagsNoWrap = 0x1000, StringFormatFlagsMeasureTrailingSpaces = 0x800 };
enum StringAlignment { StringAlignmentNear, StringAlignmentCenter, StringAlignmentFar };
enum { StringTrimmingEllipsisCharacter = 3 };
struct StringFormat {
    int flags = 0, trimming = 0;
    StringAlignment align = StringAlignmentNear, line = StringAlignmentNear;
    static const StringFormat* GenericTypographic();
    StringFormat() = default;
    explicit StringFormat(const StringFormat* o) : StringFormat(*o) {}
    int GetFormatFlags() const { return flags; }
    void SetFormatFlags(int f) { flags = f; }
    void SetTrimming(int t) { trimming = t; }
    void SetLineAlignment(StringAlignment a) { line = a; }
    void SetAlignment(StringAlignment a) { align = a; }
};

struct Bitmap {
    uint32_t* px;
    int w, h;
    Bitmap(int w, int h, int, int, BYTE* bits) : px(reinterpret_cast<uint32_t*>(bits)), w(w), h(h) {}
};

enum { SmoothingModeNone = 3, SmoothingModeAntiAlias = 4, TextRenderingHintAntiAliasGridFit = 3, PixelOffsetModeHalf = 4 };
class Graphics {
public:
    explicit Graphics(Bitmap* b) : b_(*b) {}
    void SetSmoothingMode(int m) { smooth_ = m != SmoothingModeNone; }
    void SetTextRenderingHint(int) {}
    void SetPixelOffsetMode(int) {}
    void FillPath(const Brush* b, const GraphicsPath* p) { FillPolygon(b, p->p.data(), int(p->p.size())); }
    void DrawPath(const Pen* pen, const GraphicsPath* p) { DrawPolygon(pen, p->p.data(), int(p->p.size())); }
    void FillPolygon(const Brush* b, const PointF* p, int n);
    void DrawPolygon(const Pen* pen, const PointF* p, int n) { Stroke(pen, p, n, true); }
    void DrawLine(const Pen* pen, float x0, float y0, float x1, float y1) {
        PointF p[2] = {{x0, y0}, {x1, y1}};
        Stroke(pen, p, 2, false);
    }
    void FillRectangle(const Brush* b, float x, float y, float w, float h);
    void FillEllipse(const Brush* b, float x, float y, float w, float h);
    void MeasureString(const wchar_t* s, int n, const Font* f, PointF, const StringFormat*, RectF* out) const;
    void DrawString(const wchar_t* s, int n, const Font* f, const RectF& r, const StringFormat* fmt, const Brush* b);

private:
    void Stroke(const Pen* pen, const PointF* p, int n, bool closed);
    Bitmap b_;
    bool smooth_ = true;
};

}  // namespace Gdiplus
