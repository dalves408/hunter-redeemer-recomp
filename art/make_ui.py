"""The UI art for the menus, config.exe and the installer, from the Xbox cover and Prima's strategy guide (see
make_icons.py for the sources and the glyphs).

    python -I art/make_ui.py

Writes:
  resources/ui_strip.bmp            the side art of the F1 menu and config.exe: the logo over Kaylie with her sword
                                    (32-bit, 420 x 1080; the program scales it to the panel)
  resources/ui_glyph.bmp            the red speed glyph with its glow (32-bit premultiplied, 256 x 256, AlphaBlend)
  installer/art/wizard_large_*.png  Setup's side image (modern style: 202 x 386 at 100%, and 125/150/200%)
  installer/art/wizard_small_*.png  Setup's corner image (58 x 58 at 100%, and 125/150/200%)
  installer/art/wizard_back.png     Setup's page background: the night with the speed glyph, faint
"""
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFilter

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))  # python -I leaves the script's folder out
import make_icons as mi  # noqa: E402
ROOT = HERE.parent
PANEL = (12, 18, 38)  # the menus' panel colour, the strip fades into it at the right


def night(w, h, inner=mi.BLUE, outer=mi.NIGHT, center=(0.5, 0.35), reach=0.8):
    return mi.radial(inner, outer, center, reach).resize((w, h), Image.BICUBIC)


def glyph(w, h, box, fn=mi.glyph_speed, color=(150, 18, 24), width=0.03, glow=None):
    """A glyph drawn at N and scaled to w x h; box is (x, y, size) in 0..1 of that canvas."""
    x, y, s = box
    layer = mi.stroke_layer(fn((x * mi.N, y * mi.N, s * mi.N)), color, mi.N * width, glow=glow)
    return layer.resize((w, h), Image.LANCZOS)


def logo():
    """The cover's logo, its edges feathered into the cover's sky so no rectangle shows."""
    lg = mi.cover().crop((170, 134, 620, 444)).convert('RGBA')
    m = Image.new('L', lg.size, 0)
    ImageDraw.Draw(m).rounded_rectangle((14, 10, lg.width - 14, lg.height - 10), 30, fill=255)
    lg.putalpha(m.filter(ImageFilter.GaussianBlur(9)))
    return lg


def kaylie():
    return mi.guide_kaylie()


def poster(w, h, logo_frac=0.9, logo_top=0.03, kaylie_top=0.26, glyph_box=(0.0, 0.2, 1.0)):
    """The logo over Kaylie with her sword on the night, the red speed glyph behind her."""
    im = night(w, h).convert('RGBA')
    gw = max(w, h)
    g = glyph(gw, gw, glyph_box, color=(92, 12, 20), width=0.02)
    im.alpha_composite(g.crop(((gw - w) // 2, 0, (gw - w) // 2 + w, h)))
    k = kaylie()
    kw = int(w * 1.0)
    kh = int(kw * k.height / k.width)
    if kaylie_top * h + kh > h * 1.02:  # keep her boots in
        kh = int(h * (1.0 - kaylie_top))
        kw = int(kh * k.width / k.height)
    k = k.resize((kw, kh), Image.LANCZOS)
    im.alpha_composite(k, ((w - kw) // 2, int(kaylie_top * h)))
    lg = logo()
    lw = int(w * logo_frac)
    lh = int(lw * lg.height / lg.width)
    im.alpha_composite(lg.resize((lw, lh), Image.LANCZOS), ((w - lw) // 2, int(logo_top * h)))
    return im


def strip():
    """The menus' side art, fading into the panel colour on the right and at the bottom."""
    w, h = 420, 1080
    im = poster(w, h, logo_frac=0.92, logo_top=0.03, kaylie_top=0.27, glyph_box=(0.02, 0.3, 0.96))
    fade = Image.new('L', (w, h), 0)
    d = ImageDraw.Draw(fade)
    for x in range(w):
        t = max(0.0, (x - w * 0.72) / (w * 0.28))
        d.line([(x, 0), (x, h)], fill=int(255 * t * t))
    bottom = Image.new('L', (w, h), 0)
    d = ImageDraw.Draw(bottom)
    for y in range(h):
        t = max(0.0, (y - h * 0.9) / (h * 0.1))
        d.line([(0, y), (w, y)], fill=int(200 * t))
    from PIL import ImageChops
    m = ImageChops.lighter(fade, bottom)
    out = Image.composite(Image.new('RGBA', (w, h), PANEL + (255,)), im, m)
    return out


def write_bmp32(im, path, premultiply=False):
    """A bottom-up 32-bit BGRA BMP (BI_RGB) for LoadImage(LR_CREATEDIBSECTION), alpha kept; premultiplied for
    AlphaBlend when asked."""
    import struct
    im = im.convert('RGBA')
    if premultiply:  # Pillow's RGBa is the same bytes, premultiplied
        im = Image.frombytes('RGBA', im.size, im.convert('RGBa').tobytes())
    w, h = im.size
    r, g, b, a = im.transpose(Image.FLIP_TOP_BOTTOM).split()
    data = Image.merge('RGBA', (b, g, r, a)).tobytes()
    head = struct.pack('<2sIHHI', b'BM', 14 + 40 + len(data), 0, 0, 14 + 40)
    info = struct.pack('<IiiHHIIiiII', 40, w, h, 1, 32, 0, len(data), 2835, 2835, 0, 0)
    path.write_bytes(head + info + data)


def glyph_badge(size=256):
    """The red speed glyph with its glow on transparency, for the menus' title and buttons."""
    g = mi.stroke_layer(mi.glyph_speed((mi.N * 0.1, mi.N * 0.1, mi.N * 0.8)), mi.RED, mi.N * 0.05, (20, 4, 6),
                        mi.N * 0.012, (255, 60, 60))
    return g.resize((size, size), Image.LANCZOS)


def main():
    res = ROOT / 'resources'
    write_bmp32(strip(), res / 'ui_strip.bmp')
    write_bmp32(glyph_badge(), res / 'ui_glyph.bmp', premultiply=True)
    strip().save(HERE / 'ui_strip_preview.png')
    out = ROOT / 'installer' / 'art'
    out.mkdir(parents=True, exist_ok=True)
    for pct in (100, 125, 150, 200):
        w, h = 202 * pct // 100, 386 * pct // 100
        big = poster(w * 2, h * 2, logo_frac=0.94, logo_top=0.025, kaylie_top=0.25, glyph_box=(0.0, 0.25, 1.0))
        big.resize((w, h), Image.LANCZOS).convert('RGB').save(out / f'wizard_large_{pct}.png')
        s = 58 * pct // 100
        icon = Image.open(ROOT / 'art' / 'icons' / '19_kaylie_h_badge.png').convert('RGBA')
        small = Image.new('RGBA', (s, s), (0, 0, 0, 0))
        small.alpha_composite(icon.resize((s, s), Image.LANCZOS))
        small.save(out / f'wizard_small_{pct}.png')
    back = night(1200, 900, inner=(22, 40, 86), outer=(6, 10, 24), center=(0.7, 0.3), reach=0.9).convert('RGBA')
    back.alpha_composite(glyph(1200, 1200, (0.45, 0.2, 0.7), color=(52, 12, 20), width=0.018).crop((0, 0, 1200, 900)))
    back.convert('RGB').save(out / 'wizard_back.png')
    print('ok')


if __name__ == '__main__':
    main()
