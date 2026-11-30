"""Icon choices for Hunter: The Reckoning - Redeemer, from the Xbox cover (art/source/front_xbox_usa.jpg) and the
Hunter glyphs in Prima's strategy guide (redrawn here as vectors, so they stay sharp down to 16 px).

    python -I art/make_icons.py    # art/icons/NN_name.ico (16-256 px), choices.png (1-10), choices_kaylie.png (11-20)

Each .ico holds 16, 20, 24, 32, 40, 48, 64, 96, 128 and 256 px images.
"""
import math
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageFilter

HERE = Path(__file__).resolve().parent
SRC = HERE / 'source'
OUT = HERE / 'icons'
N = 1024  # drawing size; every icon is made at this size and scaled down
SIZES = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256]

RED = (226, 32, 38)
RED_DARK = (120, 8, 12)
NIGHT = (8, 16, 40)
BLUE = (38, 78, 160)
CYAN = (110, 200, 255)
STEEL = (178, 192, 206)


def cover():
    return Image.open(SRC / 'front_xbox_usa.jpg').convert('RGB')


def rounded_mask(size=N, radius=0.2):
    m = Image.new('L', (size, size), 0)
    ImageDraw.Draw(m).rounded_rectangle((0, 0, size - 1, size - 1), int(size * radius), fill=255)
    return m


def radial(inner, outer, center=(0.5, 0.42), reach=0.75):
    """A radial glow from inner (at center) to outer."""
    small = 256
    im = Image.new('RGB', (small, small))
    px = im.load()
    cx, cy = center[0] * small, center[1] * small
    for y in range(small):
        for x in range(small):
            t = min(math.hypot(x - cx, y - cy) / (small * reach), 1.0)
            t = t * t * (3 - 2 * t)
            px[x, y] = tuple(int(inner[i] + (outer[i] - inner[i]) * t) for i in range(3))
    return im.resize((N, N), Image.BICUBIC)


def frame(im, rim=STEEL, width=0.022, radius=0.2):
    """Rounded square with a thin rim, transparent outside."""
    im = im.convert('RGBA')
    d = ImageDraw.Draw(im)
    w = int(N * width)
    d.rounded_rectangle((w // 2, w // 2, N - 1 - w // 2, N - 1 - w // 2), int(N * radius), outline=rim + (255,), width=w)
    im.putalpha(ImageChops.multiply(im.getchannel('A'), rounded_mask(N, radius)))
    return im


# --- the glyphs (guide page 19), drawn on a 0..1 square ------------------------------------------------------------

def stroke_layer(draw_fn, color, width, outline=None, outline_w=0.0, glow=None):
    """Draws the glyph's strokes (draw_fn(draw, w, color)) with an optional dark outline and glow, as RGBA."""
    layer = Image.new('RGBA', (N, N), (0, 0, 0, 0))
    if glow:
        g = Image.new('RGBA', (N, N), (0, 0, 0, 0))
        draw_fn(ImageDraw.Draw(g), width * 2.2, glow + (200,))
        layer = Image.alpha_composite(layer, g.filter(ImageFilter.GaussianBlur(N * 0.035)))
    if outline:
        o = Image.new('RGBA', (N, N), (0, 0, 0, 0))
        draw_fn(ImageDraw.Draw(o), width + outline_w * 2, outline + (255,))
        layer = Image.alpha_composite(layer, o)
    s = Image.new('RGBA', (N, N), (0, 0, 0, 0))
    draw_fn(ImageDraw.Draw(s), width, color + (255,))
    return Image.alpha_composite(layer, s)


def P(x, y, box):
    x0, y0, s = box
    return (x0 + x * s, y0 + y * s)


def line(d, a, b, w, c):
    d.line([a, b], fill=c, width=int(w))
    r = w / 2
    for p in (a, b):
        d.ellipse((p[0] - r, p[1] - r, p[0] + r, p[1] + r), fill=c)


def ring(d, p, r, w, c):
    d.ellipse((p[0] - r, p[1] - r, p[0] + r, p[1] + r), outline=c, width=int(w))


def dot(d, p, r, c):
    d.ellipse((p[0] - r, p[1] - r, p[0] + r, p[1] + r), fill=c)


def glyph_speed(box):
    def draw(d, w, c):
        x0, y0, s = box
        q = lambda x, y: P(x, y, box)
        line(d, q(0.5, 0.02), q(0.5, 0.98), w, c)
        line(d, q(0.02, 0.5), q(0.98, 0.5), w, c)
        for (ax, ay), (bx, by) in [((0.5, 0.02), (0, 1)), ((0.5, 0.98), (0, -1)), ((0.02, 0.5), (1, 0)), ((0.98, 0.5), (-1, 0))]:
            # chevron arms point back from the tip
            px, py = by, -bx
            tip = q(ax + bx * 0.04, ay + by * 0.04)
            line(d, tip, q(ax + bx * 0.15 + px * 0.11, ay + by * 0.15 + py * 0.11), w, c)
            line(d, tip, q(ax + bx * 0.15 - px * 0.11, ay + by * 0.15 - py * 0.11), w, c)
        ring(d, q(0.5, 0.5), s * 0.26, w, c)
        ring(d, q(0.5, 0.5), s * 0.15, w * 0.8, c)
        dot(d, q(0.5, 0.5), s * 0.055, c)
    return draw


def glyph_ward(box):
    def draw(d, w, c):
        x0, y0, s = box
        q = lambda x, y: P(x, y, box)
        pts = [q(0.5, 0.06), q(0.94, 0.5), q(0.5, 0.94), q(0.06, 0.5)]
        for i in range(4):
            line(d, pts[i], pts[(i + 1) % 4], w, c)
        line(d, pts[0], pts[2], w, c)
        line(d, pts[1], pts[3], w, c)
        ring(d, q(0.5, 0.5), s * 0.22, w, c)
        ring(d, q(0.5, 0.5), s * 0.125, w * 0.8, c)
        dot(d, q(0.5, 0.5), s * 0.05, c)
        for p in pts:
            dot(d, p, w * 1.25, c)
    return draw


def glyph_armor(box):
    def draw(d, w, c):
        q = lambda x, y: P(x, y, box)
        top, l, r, bot = q(0.5, 0.06), q(0.2, 0.3), q(0.8, 0.3), q(0.5, 0.94)
        for a, b in [(top, l), (top, r), (l, r), (l, bot), (r, bot)]:
            line(d, a, b, w, c)
        for p in (top, l, r, bot):
            dot(d, p, w * 1.3, c)
    return draw


def glyph_ammo(box):
    def draw(d, w, c):
        x0, y0, s = box
        q = lambda x, y: P(x, y, box)
        l, r, bot = q(0.22, 0.42), q(0.78, 0.42), q(0.5, 0.95)
        for a, b in [(l, r), (l, bot), (r, bot)]:
            line(d, a, b, w, c)
        line(d, q(0.22, 0.42), q(0.22, 0.1), w, c)
        line(d, q(0.78, 0.42), q(0.78, 0.1), w, c)
        ring(d, q(0.5, 0.27), s * 0.14, w, c)
        line(d, q(0.5, 0.1), l, w, c)
        line(d, q(0.5, 0.1), r, w, c)
        for p in (q(0.22, 0.1), q(0.78, 0.1), q(0.5, 0.1), l, r, bot):
            dot(d, p, w * 1.2, c)
    return draw


def glyph_gate(box):
    """The Information / Exit glyph: a bracket with two posts."""
    def draw(d, w, c):
        q = lambda x, y: P(x, y, box)
        line(d, q(0.12, 0.25), q(0.12, 0.75), w, c)
        line(d, q(0.88, 0.25), q(0.88, 0.75), w, c)
        line(d, q(0.12, 0.75), q(0.88, 0.75), w, c)
        dot(d, q(0.12, 0.25), w * 1.4, c)
        dot(d, q(0.88, 0.25), w * 1.4, c)
    return draw


def glyph_icon(glyph, bg, color, outline=None, glow=None, pad=0.15, width=0.042, rim=STEEL):
    s = N * (1 - 2 * pad)
    box = (N * pad, N * pad, s)
    layer = stroke_layer(glyph(box), color, N * width, outline, N * 0.012, glow)
    im = Image.alpha_composite(bg.convert('RGBA'), layer)
    return frame(im, rim)


# --- from the cover ------------------------------------------------------------------------------------------------

def crop_square(im, box, size=N):
    return im.crop(box).resize((size, size), Image.LANCZOS)


def cover_bg(box, darken=0.55, blur=0):
    im = crop_square(cover(), box)
    if blur:
        im = im.filter(ImageFilter.GaussianBlur(blur))
    return Image.blend(Image.new('RGB', (N, N), NIGHT), im, 1 - darken) if darken else im


def logo_mask(region):
    """The logo's letters, keyed out of the cover: bright orange/red, white and steel-blue strokes over the dark
    outline, which is kept as a black edge."""
    im = cover().crop(region)
    return im


def make_all():
    c = cover()
    night = radial(BLUE, NIGHT)
    deep = radial((40, 60, 120), (4, 8, 20), reach=0.65)
    black = radial((40, 10, 14), (6, 4, 6), reach=0.7)
    icons = []

    icons.append(('speed_glyph', glyph_icon(glyph_speed, night, RED, outline=(20, 4, 6), glow=(255, 60, 60))))
    icons.append(('ward_glyph', glyph_icon(glyph_ward, night, RED, outline=(20, 4, 6), glow=(255, 60, 60))))
    icons.append(('armor_glyph', glyph_icon(glyph_armor, night, RED, outline=(20, 4, 6), glow=(255, 60, 60), width=0.048)))
    icons.append(('redeemer_glyph', glyph_icon(glyph_speed, black, CYAN, outline=(4, 14, 30), glow=(60, 160, 255),
                                               rim=(70, 120, 190))))
    icons.append(('ammo_glyph', glyph_icon(glyph_ammo, deep, RED, outline=(20, 4, 6), glow=(255, 60, 60), width=0.045)))

    # the HUNTER "H" from the cover logo, on the logo's own black with its red edge
    hl = c.crop((193, 156, 258, 279))
    hh = int(N * 0.74)
    hw = int(hh * hl.width / hl.height)
    bg = radial((34, 8, 10), (4, 2, 3), reach=0.7)
    bg.paste(hl.resize((hw, hh), Image.LANCZOS), ((N - hw) // 2, (N - hh) // 2))
    icons.append(('logo_h', frame(bg, rim=RED)))

    # the whole logo on the cover's night blue
    logo = c.crop((176, 140, 614, 438))
    lw = int(N * 0.9)
    lh = int(lw * logo.height / logo.width)
    bg = radial(BLUE, NIGHT, center=(0.5, 0.5))
    bg.paste(logo.resize((lw, lh), Image.LANCZOS), ((N - lw) // 2, (N - lh) // 2))
    icons.append(('logo_full', frame(bg)))

    # Kaylie Winter's face
    icons.append(('kaylie', frame(crop_square(c, (392, 446, 772, 826)))))

    # Kaylie, with the speed glyph in the corner
    k = crop_square(c, (360, 420, 780, 840))
    s = N * 0.34
    layer = stroke_layer(glyph_speed((N * 0.6, N * 0.6, s)), RED, N * 0.028, (20, 4, 6), N * 0.009, (255, 60, 60))
    icons.append(('kaylie_glyph', frame(Image.alpha_composite(k.convert('RGBA'), layer))))

    # the blade and its spirits, the cover's left side
    icons.append(('blade', frame(crop_square(c, (0, 430, 320, 750)))))
    return icons


# --- the Kaylie set (11 to 20) ---------------------------------------------------------------------------------------

GUIDE_KAYLIE = SRC / 'guide_kaylie_sword.png'  # Prima's guide, page 3 (288 x 441 on flat grey)
FONT = 'C:/Windows/Fonts/impact.ttf'


def fire_texture(size):
    """The HUNTER logo's fire as a fill: pale yellow at the top through orange to deep red, with a little grain."""
    import random
    w, h = size
    stops = [(0.0, (255, 236, 150)), (0.3, (255, 160, 50)), (0.65, (235, 70, 20)), (1.0, (150, 14, 10))]
    im = Image.new('RGB', (1, h))
    for y in range(h):
        t = y / max(h - 1, 1)
        for (t0, c0), (t1, c1) in zip(stops, stops[1:]):
            if t0 <= t <= t1:
                k = (t - t0) / (t1 - t0)
                im.putpixel((0, y), tuple(int(c0[i] + (c1[i] - c0[i]) * k) for i in range(3)))
                break
    im = im.resize((w, h))
    rnd = random.Random(5)
    grain = Image.new('L', (max(w // 6, 1), max(h // 6, 1)))
    grain.putdata([rnd.randint(170, 255) for _ in range(grain.width * grain.height)])
    grain = grain.resize((w, h), Image.BICUBIC)
    return ImageChops.multiply(im, Image.merge('RGB', [grain] * 3))


def logo_text(im, text, box, fill='fire', stroke=(8, 4, 4), rough=True):
    """text in Impact fitted to box (x0, y0, x1, y1), filled with the cover's fire or a colour, black edged."""
    import random
    from PIL import ImageFont
    x0, y0, x1, y1 = [int(v) for v in box]
    w, h = x1 - x0, y1 - y0
    size = h * 2
    while size > 8:
        font = ImageFont.truetype(FONT, size)
        l, t, r, b = font.getbbox(text)
        if r - l <= w and b - t <= h:
            break
        size -= 4
    l, t, r, b = font.getbbox(text)
    tx, ty = x0 + (w - (r - l)) // 2 - l, y0 + (h - (b - t)) // 2 - t
    sw = max(2, size // 10)
    edge = Image.new('L', im.size, 0)
    ImageDraw.Draw(edge).text((tx, ty), text, font=font, fill=255, stroke_width=sw, stroke_fill=255)
    core = Image.new('L', im.size, 0)
    ImageDraw.Draw(core).text((tx, ty), text, font=font, fill=255)
    if rough:  # the logo's chipped letters: small bites out of the fill
        rnd = random.Random(len(text) * 7 + size)
        dd = ImageDraw.Draw(core)
        for _ in range(int(w * h / 1400)):
            px, py = rnd.randint(x0, x1), rnd.randint(y0, y1)
            rr = rnd.randint(1, max(2, size // 30))
            dd.ellipse((px - rr, py - rr, px + rr, py + rr), fill=0)
    im = im.convert('RGBA')
    im.paste(Image.new('RGBA', im.size, stroke + (255,)), (0, 0), edge)
    if fill == 'fire':
        tex = Image.new('RGBA', im.size)
        tex.paste(fire_texture((w, h)).convert('RGBA'), (x0, y0))
    else:
        tex = Image.new('RGBA', im.size, fill + (255,))
    im.paste(tex, (0, 0), core)
    return im


def vignette(im, strength=0.65, color=NIGHT):
    m = radial((255, 255, 255), (0, 0, 0), center=(0.5, 0.45), reach=0.8).convert('L')
    m = m.point(lambda v: int(255 - (255 - v) * strength))
    return Image.composite(im.convert('RGB'), Image.new('RGB', im.size, color), m)


def duotone(im, dark, light):
    g = im.convert('L')
    return Image.merge('RGB', [g.point(lambda v, i=i: int(dark[i] + (light[i] - dark[i]) * v / 255)) for i in range(3)])


def band(im, y0, y1, color=(6, 4, 6), alpha=210):
    o = Image.new('RGBA', im.size, (0, 0, 0, 0))
    ImageDraw.Draw(o).rectangle((0, int(y0), N, int(y1)), fill=color + (alpha,))
    return Image.alpha_composite(im.convert('RGBA'), o)


def guide_kaylie():
    """The guide's Kaylie with her sword, keyed off its flat grey, as RGBA."""
    im = Image.open(GUIDE_KAYLIE).convert('RGB')
    px = im.load()
    bg = px[2, 2]
    a = Image.new('L', im.size, 0)
    ap = a.load()
    for y in range(im.height):
        for x in range(im.width):
            r, g, b = px[x, y]
            dist = abs(r - bg[0]) + abs(g - bg[1]) + abs(b - bg[2])
            ap[x, y] = 0 if dist < 18 else 255 if dist > 48 else int((dist - 18) * 255 / 30)
    a = a.filter(ImageFilter.MinFilter(3)).filter(ImageFilter.GaussianBlur(0.8))
    im = im.convert('RGBA')
    im.putalpha(a)
    return im


def speed_ring(d, w, col):
    """The speed glyph's arrows around a ring that frames a portrait."""
    q = lambda x, y: (x * N, y * N)
    ring(d, q(0.5, 0.5), N * 0.31, w, col)
    for (ax, ay), (bx, by) in [((0.5, 0.04), (0, 1)), ((0.5, 0.96), (0, -1)), ((0.04, 0.5), (1, 0)), ((0.96, 0.5), (-1, 0))]:
        line(d, q(ax, ay), q(ax + bx * 0.15, ay + by * 0.15), w, col)
        px_, py_ = by, -bx
        tip = q(ax, ay)
        line(d, tip, q(ax + bx * 0.08 + px_ * 0.06, ay + by * 0.08 + py_ * 0.06), w, col)
        line(d, tip, q(ax + bx * 0.08 - px_ * 0.06, ay + by * 0.08 - py_ * 0.06), w, col)


def make_kaylie():
    c = cover()
    face = crop_square(c, (392, 446, 772, 826))       # as icon 8
    tight = crop_square(c, (440, 480, 730, 770))      # eyes to lips
    night = radial(BLUE, NIGHT)
    glow_red = lambda glyph, box, w=0.03: stroke_layer(glyph(box), RED, N * w, (20, 4, 6), N * 0.009, (255, 60, 60))
    icons = []

    # 11: the face, vignetted into the night, red rim
    icons.append(('kaylie_night', frame(vignette(face, 0.7), rim=RED)))

    # 12: moonlight duotone, the speed glyph glowing at her shoulder
    d = duotone(face, (4, 10, 30), (190, 220, 255))
    icons.append(('kaylie_moon', frame(Image.alpha_composite(d.convert('RGBA'),
                                                             glow_red(glyph_speed, (N * 0.56, N * 0.56, N * 0.4))),
                                       rim=(90, 140, 210))))

    # 13: blood-red monotone, the HUNTER logo's colours
    icons.append(('kaylie_blood', frame(duotone(tight, (10, 0, 0), (255, 120, 60)), rim=RED)))

    # 14: her eyes in a band across the night, the warding diamond behind
    eyes = c.crop((400, 545, 780, 655)).resize((N, int(N * 110 / 380)), Image.LANCZOS)
    bg = Image.alpha_composite(night.convert('RGBA'),
                               stroke_layer(glyph_ward((N * 0.1, N * 0.1, N * 0.8)), (150, 20, 26), N * 0.034))
    bg.paste(eyes, (0, (N - eyes.height) // 2))
    icons.append(('kaylie_eyes', frame(bg)))

    # 15: RECOMP under her face, in the logo's fire
    im = band(face, N * 0.72, N, alpha=200)
    im = logo_text(im, 'RECOMP', (N * 0.07, N * 0.75, N * 0.93, N * 0.96))
    icons.append(('kaylie_recomp', frame(im, rim=RED)))

    # 16: REDEEMER over RECOMP, a cover-style title block
    im = band(vignette(face, 0.5), N * 0.64, N, alpha=215)
    im = logo_text(im, 'REDEEMER', (N * 0.07, N * 0.665, N * 0.93, N * 0.8), fill=(205, 222, 228), rough=False)
    im = logo_text(im, 'RECOMP', (N * 0.16, N * 0.81, N * 0.84, N * 0.96))
    icons.append(('kaylie_redeemer_recomp', frame(im)))

    # 17: a medallion: her face inside the speed glyph's ring
    med = night.convert('RGBA')
    m = Image.new('L', (N, N), 0)
    ImageDraw.Draw(m).ellipse((N * 0.2, N * 0.2, N * 0.8, N * 0.8), fill=255)
    portrait = crop_square(c, (392, 446, 772, 826), int(N * 0.62))
    med.paste(portrait, (int(N * 0.19), int(N * 0.19)), m.crop((int(N * 0.19), int(N * 0.19),
                                                                int(N * 0.19) + portrait.width,
                                                                int(N * 0.19) + portrait.height)))
    med = Image.alpha_composite(med, stroke_layer(speed_ring, RED, N * 0.035, (20, 4, 6), N * 0.01, (255, 60, 60)))
    icons.append(('kaylie_medallion', frame(med)))

    # 18: the guide's Kaylie with her sword on the night, RECOMP across the bottom
    k = guide_kaylie()
    k = k.crop((0, 0, k.width, k.width))  # head to hips
    kw = int(N * 1.02)
    k = k.resize((kw, kw), Image.LANCZOS)
    bg = Image.alpha_composite(night.convert('RGBA'),
                               stroke_layer(glyph_speed((N * 0.1, N * 0.02, N * 0.8)), (150, 18, 24), N * 0.03))
    bg.paste(k, ((N - kw) // 2, int(N * 0.02)), k)
    bg = band(bg, N * 0.76, N, alpha=220)
    bg = logo_text(bg, 'RECOMP', (N * 0.08, N * 0.79, N * 0.92, N * 0.97))
    icons.append(('kaylie_sword_recomp', frame(bg, rim=RED)))

    # 19: the logo's H as a badge in the lower right corner of her face
    im = face.convert('RGBA')
    hl = c.crop((193, 156, 258, 279))
    hh = int(N * 0.34)
    hw = int(hh * hl.width / hl.height)
    plate = Image.new('RGBA', (hw + 36, hh + 36), (6, 2, 2, 235))
    ImageDraw.Draw(plate).rectangle((0, 0, plate.width - 1, plate.height - 1), outline=RED + (255,), width=10)
    plate.paste(hl.resize((hw, hh), Image.LANCZOS), (18, 18))
    im.paste(plate, (N - plate.width - int(N * 0.07), N - plate.height - int(N * 0.07)), plate)
    icons.append(('kaylie_h_badge', frame(im)))

    # 20: her face, HUNTER in fire over RECOMP in steel
    im = band(vignette(tight, 0.55), N * 0.7, N, alpha=200)
    im = logo_text(im, 'HUNTER', (N * 0.1, N * 0.72, N * 0.9, N * 0.84))
    im = logo_text(im, 'RECOMP', (N * 0.18, N * 0.85, N * 0.82, N * 0.96), fill=(205, 222, 228), rough=False)
    icons.append(('kaylie_hunter_recomp', frame(im)))
    return icons


def save(icons, start=1, sheet_name='choices.png'):
    OUT.mkdir(parents=True, exist_ok=True)
    for i, (name, im) in enumerate(icons, start):
        base = OUT / f'{i:02d}_{name}'
        im.resize((256, 256), Image.LANCZOS).save(base.with_suffix('.png'))
        im.save(base.with_suffix('.ico'), sizes=[(s, s) for s in SIZES])
    # the choice sheet: each icon at 256, 64, 32 and 16 px (the small ones twice up, nearest, to see their pixels)
    cell_w, cell_h = 420, 340
    sheet = Image.new('RGB', (cell_w * 5, cell_h * 2 + 10), (24, 24, 28))
    d = ImageDraw.Draw(sheet)
    for i, (name, im) in enumerate(icons):
        x, y = (i % 5) * cell_w + 14, (i // 5) * cell_h + 14
        big = im.resize((256, 256), Image.LANCZOS)
        sheet.paste(big, (x, y), big)
        yy = y
        for s in (64, 32, 16):
            small = im.resize((s, s), Image.LANCZOS)
            sheet.paste(small, (x + 270, yy), small)
            yy += s + 14
        d.text((x, y + 266), f'{i + start}. {name}', fill=(230, 230, 230))
    sheet.save(OUT / sheet_name)
    return OUT / sheet_name


if __name__ == '__main__':
    print(save(make_all()))
    print(save(make_kaylie(), 11, 'choices_kaylie.png'))
