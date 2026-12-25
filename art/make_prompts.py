"""The button prompts for the controllers the console never had, drawn from scratch: the pictures the game shows in
place of its own A, B, X, Y, L and R (src/common/prompts.cpp) and of its two controller diagrams.

    python -I art/make_prompts.py [sheet.png]

Writes resources/prompts.bin: "HRPR", the number of pictures, then for each its style, slot, width, height, offset and
size (little endian, u8 u8 u16 u16 u16 u32 u32), then the data: 256 colours (BGRA) and the pixels as runs, (count - 1, colour).
Styles: 0 Xbox, 1 PlayStation, 2 Nintendo by position (B at the bottom), 3 Nintendo by letter, 4 keyboard and mouse.
Slots: 0-5 A B X Y left trigger right trigger, 6 the diagram in the Controller S's order, 7 in the first controller's.
"""
import struct
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent
K = 4                      # drawn this many times larger
INK = (10, 12, 18, 255)    # every outline, and the colour behind clear pixels
CREAM = (255, 240, 214, 255)
LINE = (120, 255, 30, 255)
FONT = 'C:/Windows/Fonts/arialbd.ttf'
XBOX, PS, NIN, NINL, KEYS = range(5)


def font(size):
    return ImageFont.truetype(FONT, int(size))


def mix(a, b, t):
    return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(3)) + (255,)


def text(d, x, y, s, size, fill=CREAM, stroke=0):
    d.text((x, y), s, font=font(size), fill=fill, anchor='mm', stroke_width=int(stroke), stroke_fill=INK)


def ball(im, x, y, r, col):
    """a glossy button: dark rim, lit from the top left"""
    d = ImageDraw.Draw(im)
    d.ellipse((x - r, y - r, x + r, y + r), fill=INK)
    r *= .88
    n = 24
    for i in range(n):
        t = i / (n - 1)
        q = r * (1 - .8 * t)
        o = -r * .22 * t
        d.ellipse((x + o - q, y + o - q, x + o + q, y + o + q), fill=mix([c * .55 for c in col[:3]], [min(255, c * 1.15 + 18) for c in col[:3]], t))


def shape(im, x, y, r, kind, col, w):
    """cross, circle, square and triangle, outlined in ink"""
    d = ImageDraw.Draw(im)
    for ww, c in ((w * 1.9, INK), (w, col)):
        e = (ww - w) / 2
        if kind == 'cross':
            for s in (-1, 1):
                a, b = (x - r, y - r * s), (x + r, y + r * s)
                d.line((a, b), fill=c, width=int(ww))
                for p in (a, b):
                    d.ellipse((p[0] - ww / 2, p[1] - ww / 2, p[0] + ww / 2, p[1] + ww / 2), fill=c)
        elif kind == 'circle':
            q = r * 1.12 + w / 2 + e
            d.ellipse((x - q, y - q, x + q, y + q), outline=c, width=int(ww))
        else:
            pts = ([(x - r, y - r), (x + r, y - r), (x + r, y + r), (x - r, y + r)] if kind == 'square' else
                   [(x, y - r * 1.2), (x + r * 1.2, y + r * .85), (x - r * 1.2, y + r * .85)])
            for a, b in zip(pts, pts[1:] + pts[:1]):
                d.line((a, b), fill=c, width=int(ww))
                d.ellipse((a[0] - ww / 2, a[1] - ww / 2, a[0] + ww / 2, a[1] + ww / 2), fill=c)


FACE = {'A': (86, 176, 60), 'B': (214, 52, 48), 'X': (46, 104, 214), 'Y': (240, 196, 24)}
SHAPES = {'cross': (138, 176, 255, 255), 'circle': (255, 112, 104, 255), 'square': (246, 150, 220, 255), 'triangle': (96, 230, 170, 255)}


def plate(d, box, r, light=(172, 174, 180), dark=(104, 106, 114)):
    x0, y0, x1, y1 = box
    u = (y1 - y0) * .05
    d.rounded_rectangle(box, r, fill=INK)
    d.rounded_rectangle((x0 + u, y0 + u, x1 - u, y1 - u), r * .85, fill=dark + (255,))
    d.rounded_rectangle((x0 + u, y0 + u, x1 - u, y1 - u * 3), r * .85, fill=light + (255,))


def mouse(im, x, y, h, button):
    """button: 'l', 'r', 'move' or ''"""
    d = ImageDraw.Draw(im)
    w = h * .66
    o = h * .055
    b = (x - w / 2, y - h / 2, x + w / 2, y + h / 2)
    d.rounded_rectangle(b, w * .48, fill=INK)
    i = (b[0] + o, b[1] + o, b[2] - o, b[3] - o)
    m = Image.new('L', im.size, 0)
    ImageDraw.Draw(m).rounded_rectangle(i, w * .44, fill=255)
    body = Image.new('RGBA', im.size, (226, 228, 234, 255))
    bd = ImageDraw.Draw(body)
    split = y - h * .04
    for side, box in (('l', (0, 0, x, split)), ('r', (x, 0, im.width, split))):
        if button == side:
            bd.rectangle(box, fill=(232, 56, 44, 255))
    bd.line((0, split, im.width, split), fill=INK, width=int(o))
    bd.line((x, 0, x, split), fill=INK, width=int(o))
    im.paste(body, (0, 0), m)
    d.rounded_rectangle((x - w * .09, y - h * .36, x + w * .09, y - h * .14), w * .09, fill=INK)


def key(im, x, y, w, h, label, size=None):
    d = ImageDraw.Draw(im)
    b = (x - w / 2, y - h / 2, x + w / 2, y + h / 2)
    plate(d, b, h * .2, (240, 240, 244), (150, 152, 162))
    ty = y - h * .04
    if label == 'space':  # the bar's own sign
        q, t = w * .27, h * .1
        d.line((x - q, ty, x - q, ty + h * .16, x + q, ty + h * .16, x + q, ty), fill=INK, width=int(t), joint='curve')
    else:
        text(d, x, ty, label, size or h * .62, INK)


def pill(im, x, y, w, h, label):
    d = ImageDraw.Draw(im)
    plate(d, (x - w / 2, y - h / 2, x + w / 2, y + h / 2), h * .32, (70, 74, 86), (40, 42, 52))
    if label == 'menu' or label == 'view':
        u = h * .09
        if label == 'menu':
            for i in (-1, 0, 1):
                d.rectangle((x - h * .24, y + i * h * .18 - u / 2, x + h * .24, y + i * h * .18 + u / 2), fill=CREAM)
        else:
            d.rectangle((x - h * .28, y - h * .24, x + h * .08, y + h * .08), outline=CREAM, width=int(u))
            d.rectangle((x - h * .08, y - h * .08, x + h * .28, y + h * .24), fill=(70, 74, 86, 255), outline=CREAM, width=int(u))
    else:
        text(d, x, y, label, h * (.6 if len(label) < 5 else .46), CREAM)


def stick(im, x, y, r, label):
    ball(im, x, y, r, (66, 70, 82))
    d = ImageDraw.Draw(im)
    d.ellipse((x - r * .62, y - r * .62, x + r * .62, y + r * .62), outline=(150, 156, 170, 255), width=int(r * .09))
    text(d, x, y, label, r * .85)


def cross_pad(im, x, y, r):
    d = ImageDraw.Draw(im)
    for g, c in ((r * .12, INK), (0, (74, 78, 90, 255))):
        t = r * .34 + g
        d.rounded_rectangle((x - r - g, y - t, x + r + g, y + t), r * .14, fill=c)
        d.rounded_rectangle((x - t, y - r - g, x + t, y + r + g), r * .14, fill=c)
    for dx, dy in ((0, -1), (1, 0), (0, 1), (-1, 0)):
        a = r * .7
        d.polygon([(x + dx * (a + r * .17), y + dy * (a + r * .17)), (x + dx * (a - r * .1) + dy * r * .16, y + dy * (a - r * .1) + dx * r * .16),
                   (x + dx * (a - r * .1) - dy * r * .16, y + dy * (a - r * .1) - dx * r * .16)], fill=CREAM)


def face(im, x, y, r, style, slot):
    """slot 0-3 as the game's A B X Y, that is the bottom, right, left and top button"""
    if style == PS:
        kind = ('cross', 'circle', 'square', 'triangle')[slot]
        ball(im, x, y, r, (44, 47, 58))
        shape(im, x, y + (r * .06 if kind == 'triangle' else 0), r * .4, kind, SHAPES[kind], r * .17)
    elif style == KEYS:
        key(im, x, y, r * 1.9, r * 1.9, ('space', 'Q', 'E', 'R')[slot])
    else:
        c = 'ABXY'[slot] if style != NIN else 'BAYX'[slot]
        ball(im, x, y, r, FACE[c] if style == XBOX else (56, 59, 70))
        text(ImageDraw.Draw(im), x, y + r * .02, c, r * 1.3, CREAM, r * .1)


SHOULDER = {XBOX: ('LT', 'RT', 'LB', 'RB'), PS: ('L2', 'R2', 'L1', 'R1'), NIN: ('ZL', 'ZR', 'L', 'R'), NINL: ('ZL', 'ZR', 'L', 'R')}


def trigger(im, x, y, w, h, left, label):
    """as the game's own: a plate with its outer top corner drawn out"""
    d = ImageDraw.Draw(im)
    s = -1 if left else 1
    o = h * .05
    pts = [(x + s * w * .5, y - h * .5), (x - s * w * .42, y - h * .5), (x - s * w * .42, y + h * .5), (x + s * w * .36, y + h * .5), (x + s * w * .36, y - h * .1)]
    d.polygon(pts, fill=INK)
    cx = sum(p[0] for p in pts) / 5
    cy = sum(p[1] for p in pts) / 5
    d.polygon([(p[0] + (cx - p[0]) * .1, p[1] + (cy - p[1]) * .1) for p in pts], fill=(158, 160, 168, 255))
    text(d, x - s * w * .03, y + o, label, h * .56, CREAM, h * .05)


def icon(style, slot):
    n = 128 * K
    im = Image.new('RGBA', (n, n), INK[:3] + (0,))
    c = n / 2
    if slot < 4:
        face(im, c, c, n * .46, style, slot)
    elif style == KEYS:
        mouse(im, c, c, n * .94, 'r' if slot == 4 else 'l')
    else:
        trigger(im, c, c, n * .96, n * .84, slot == 4, SHOULDER[style][slot - 4])
    return im.resize((128, 128), Image.LANCZOS)


# --- the diagrams: the game writes its captions over the ends of the lines, so those stay where they were --------------
S_LEFT = [(80, 'lt'), (145, 'ls'), (221, 'back'), (297, 'start'), (377, 'dpad')]
S_RIGHT = [(5, 'rt'), (70, 'x'), (145, 'y'), (221, 'b'), (300, 'a'), (374, 'black'), (445, 'white'), (508, 'rs')]
O_LEFT = [(79, 'lt'), (144, 'ls'), (220, 'dpad'), (295, 'back'), (376, 'start')]
O_RIGHT = [(3, 'rt'), (68, 'y'), (144, 'white'), (220, 'black'), (298, 'b'), (373, 'a'), (444, 'x'), (506, 'rs')]


def control(im, x, y, what, style, u):
    h = 44 * u
    if what in 'abxy':
        face(im, x, y, h * .56, style, 'abxy'.index(what))
    elif style == KEYS:
        if what in ('lt', 'rt'):
            mouse(im, x, y, h * 1.25, 'r' if what == 'lt' else 'l')
        elif what == 'rs':
            mouse(im, x, y, h * 1.2, '')
            d = ImageDraw.Draw(im)
            for s in (-1, 1):
                q = h * .72
                d.polygon([(x + s * (q + h * .24), y), (x + s * q, y - h * .2), (x + s * q, y + h * .2)], fill=LINE)
        elif what in ('ls', 'dpad'):
            k = h * .56
            for i, c in enumerate('WASD' if what == 'ls' else 'IJKL'):
                key(im, x + (0 if not i else (i - 2) * k), y + (-k / 2 if not i else k / 2), k * .96, k * .96, c)
        else:
            t = {'start': 'Enter', 'back': 'Tab', 'black': 'C', 'white': 'F'}[what]
            key(im, x, y, h * (1 if len(t) == 1 else 1.7), h * .92, t, h * (.56 if len(t) == 1 else .46))
    elif what in ('lt', 'rt', 'white', 'black'):
        t = SHOULDER[style][('lt', 'rt', 'white', 'black').index(what)]
        if what in ('lt', 'rt'):
            trigger(im, x, y, h * 1.3, h, what == 'lt', t)
        else:
            pill(im, x, y, h * 1.4, h * .74, t)
    elif what in ('ls', 'rs'):
        stick(im, x, y, h * .58, what[0].upper())
    elif what == 'dpad':
        cross_pad(im, x, y, h * .54)
    else:
        t = {XBOX: ('view', 'menu'), PS: ('SHARE', 'OPTIONS'), NIN: ('\u2212', '+'), NINL: ('\u2212', '+')}[style][what == 'start']
        pill(im, x, y, h * (1.05 if len(t) == 1 or style == XBOX else 1.55), h * .7, t)


def pad(im, x, y, w, style):
    """the device itself, small, between the two columns"""
    d = ImageDraw.Draw(im)
    if style == KEYS:
        h = w * .42
        plate(d, (x - w / 2, y - h / 2, x + w / 2, y + h / 2), w * .05, (62, 66, 78), (36, 38, 48))
        k = w * .082
        for r in range(4):
            n = 10 - (r == 2)
            for i in range(n):
                kx, ky = x + (i - (n - 1) / 2) * k * 1.12, y - h * .31 + r * k * 1.12
                if r == 3 and 2 < i < 7:
                    continue
                d.rounded_rectangle((kx - k / 2, ky - k / 2, kx + k / 2, ky + k / 2), k * .2, fill=(214, 216, 224, 255))
        ky = y - h * .31 + 3 * k * 1.12
        d.rounded_rectangle((x - k * 2.2, ky - k / 2, x + k * 2.2, ky + k / 2), k * .2, fill=(214, 216, 224, 255))
        return
    body, edge = ((58, 62, 74, 255), INK)
    for g, c in ((w * .02, edge), (0, body)):
        for s in (-1, 1):
            grip = Image.new('RGBA', (int(w), int(w)), (0, 0, 0, 0))
            q = w / 2
            ImageDraw.Draw(grip).rounded_rectangle((q - w * .13 - g, q - w * .3 - g, q + w * .13 + g, q + w * .3 + g), w * .13, fill=c)
            grip = grip.rotate(s * -16, Image.BICUBIC)
            im.alpha_composite(grip, (int(x + s * w * .34 - q), int(y + w * .08 - q)))
        d.rounded_rectangle((x - w * .42 - g, y - w * .25 - g, x + w * .42 + g, y + w * .1 + g), w * .14, fill=c)
    sticks = ((-.17, .04), (.17, .04)) if style == PS else ((-.29, -.1), (.15, .04))
    dp = (-.29, -.1) if style == PS else (-.15, .04)
    for sx, sy in sticks:
        ball(im, x + sx * w, y + sy * w, w * .085, (92, 96, 110))
    cross_pad(im, x + dp[0] * w, y + dp[1] * w, w * .06)
    spots = ((0, 1), (1, 0), (-1, 0), (0, -1)) if style != NINL else ((1, 0), (0, 1), (0, -1), (-1, 0))
    for i, (sx, sy) in enumerate(spots):
        face(im, x + w * (.29 + sx * .075), y + w * (-.1 + sy * .075), w * .042, style, i)


def spot(at, what):
    return at - 48 if what in ('rt', 'rs') else at  # the outermost lines are too close to their neighbours'


def diagram(style, first):
    u = 2 * 2  # 1024 pixels wide, drawn twice as large
    n = 512 * u
    im = Image.new('RGBA', (n, n), INK[:3] + (0,))
    d = ImageDraw.Draw(im)
    left, right = (O_LEFT, O_RIGHT) if first else (S_LEFT, S_RIGHT)
    for rows, edge, at in ((left, 0, 142), (right, 512, 372)):
        for y, what in rows:
            d.line((edge * u, y * u, spot(at, what) * u, y * u), fill=LINE, width=int(6 * u))
        for y, what in rows:
            control(im, spot(at, what) * u, min(max(y, 27), 484) * u, what, style, u)
    pad(im, 257 * u, 235 * u, 150 * u, style)
    return im.resize((1024, 1024), Image.LANCZOS)


def pack(im):
    """256 colours and runs; clear pixels all take the outline's colour, so no light fringe shows when shrunk"""
    px = [(p if p[3] > 7 else INK[:3] + (0,)) for p in (im.get_flattened_data() if hasattr(im, 'get_flattened_data') else im.getdata())]
    im.putdata(px)
    q = im.quantize(256, method=Image.Quantize.FASTOCTREE, dither=Image.Dither.NONE)
    pal = q.getpalette('RGBA')
    pal = [tuple(pal[i:i + 4]) for i in range(0, len(pal), 4)]
    pal += [(0, 0, 0, 0)] * (256 - len(pal))
    pal = [p if p[3] > 7 else INK[:3] + (0,) for p in pal]
    out = bytearray(b''.join(bytes((p[2], p[1], p[0], p[3])) for p in pal))
    data = q.tobytes()
    i = 0
    while i < len(data):
        j = i
        while j < len(data) and data[j] == data[i] and j - i < 256:
            j += 1
        out += bytes((j - i - 1, data[i]))
        i = j
    shown = Image.new('RGBA', im.size)
    shown.putdata([pal[b] for b in data])
    return bytes(out), shown


def main():
    pics = []
    for style in range(5):
        for slot in range(8):
            if style == XBOX and slot < 6:
                continue  # the game's own
            pics.append((style, slot, icon(style, slot) if slot < 6 else diagram(style, slot == 7)))
    packed = [(s, n, im.size, *pack(im)) for s, n, im in pics]
    at = 8 + 16 * len(packed)
    head, body = b'HRPR' + struct.pack('<I', len(packed)), b''
    for s, n, size, data, _ in packed:
        head += struct.pack('<BBHHHII', s, n, size[0], size[1], 0, at + len(body), len(data))
        body += data
    (ROOT / 'resources/prompts.bin').write_bytes(head + body)
    print('resources/prompts.bin', len(head + body), 'bytes,', len(packed), 'pictures')
    if len(sys.argv) > 1:
        sheet = Image.new('RGB', (5 * 420, 100 + 2 * 420), (40, 62, 52))
        for s, n, size, _, im in packed:
            w = 64 if n < 6 else 416
            p = im.resize((w, w), Image.LANCZOS)
            sheet.paste(p, (s * 420 + (n * 68 if n < 6 else 0), 10 if n < 6 else 90 + (n - 6) * 420), p)
        sheet.save(sys.argv[1])


main()
