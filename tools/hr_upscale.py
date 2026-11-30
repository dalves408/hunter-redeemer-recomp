"""4x hi-res textures for Hunter: The Reckoning - Redeemer, in a modern realistic look, held strictly to the
originals' alpha, transparency, gradients and colours. Runs on a PC with a CUDA graphics card
(PyTorch + spandrel + Pillow + numpy; an RTX 3070 made the shipped pack). Adapted from the Auto Modellista pack's upscaler (same rules, a realistic model).

    python hr_upscale.py --src src --dst out --model 4x-UltraSharp.pth --model RealESRGAN_x4plus.pth [--list names.txt]
    python hr_upscale.py --src src --classify      (just print each texture's mode)

Input: texturepack/upscale/src from tools/prepare_upscale.py, each PNG named by the texture's pack name. Same file
names out as in (the game matches a replacement by the key in its name). Rules:

* Look: two realistic 4x models averaged (4x-UltraSharp's detail, RealESRGAN_x4plus's clean handling of the
  DXT compression blocks): photographic detail, no painted or anime look, no amplified block hatching.
* Smooth textures (lightmaps, glows, soft skies and fire light: almost no fine detail) are enlarged smoothly
  instead, then held to the original like the rest: a model would put grain into their gradients.
* Text and UI (the menu, HUD, loading and intro UI archives, and the textures the game builds itself: font pages,
  HUD atlases; --meta list.csv says which is which) may be "glyph" (lettering in the alpha) and, when their alpha is
  mostly fully on or off, get the same crisp alpha edges, so letters, numbers and icon outlines come out clean. The
  rest of the game never gets glyph edges (its blood, smoke and debris decals keep their soft alpha).
* Colours and gradients: the result, shrunk back by 4 (area average), must
  give the original. Three correction passes push the low frequencies back
  onto the original while the model's detail stays; flat areas (a pixel and
  its 8 neighbours the same colour) are set to exactly that colour, so they
  stay clean flat cels without model noise.
* Alpha: upscaled on its own. Constant alpha stays constant; a 1-bit cutout
  stays a clean 1-bit cutout; soft alpha is corrected like the colours and,
  with up to 8 levels, snapped back to the original's levels. The colour
  under fully transparent pixels is filled from their opaque neighbours
  before the model sees it, so edges get no dark fringe when filtered.
* Text, numbers, logos, UI: a texture with few colours ("flat", <= 32
  colours) comes out with every pixel snapped to one of the original's
  colours and alpha levels: crisp edges, exact colours, no smear. A texture
  whose shape is in its alpha over near-uniform colour ("glyph": text and
  marking sheets) gets its alpha edges hardened to about one pixel of
  anti-aliasing at the new size, so letters read like a clean font.
* Tiling: an axis whose opposite edges continue each other is wrap-padded
  so the seam still tiles; other axes are mirror-padded.
* Strips and tiny textures (a side of 1 px, or both sides <= 8 px): exact
  nearest-neighbour 4x; a model would smear lookup values.
"""
import argparse, csv, os, pathlib, time
import numpy as np
from PIL import Image

SCALE = 4
PAD = 16
OVL = 16


class Model:
    """One model, or several averaged (--model A --model B): 4x-UltraSharp's detail with RealESRGAN_x4plus's clean
    handling of the originals' DXT compression blocks, which UltraSharp alone sharpens into hatching."""

    def __init__(self, paths):
        import torch
        from spandrel import ModelLoader
        self.t = torch
        self.nets = []
        self.half = True
        for path in paths:
            d = ModelLoader().load_from_file(path)
            assert d.scale == SCALE, f"{path}: scale {d.scale}"
            half = d.architecture.name not in ("DAT",)   # DAT is unstable in fp16
            self.half &= half
            net = d.model.eval().cuda()
            self.nets.append(net)
        self.nets = [n.half() if self.half else n for n in self.nets]
        self.arch = "+".join(pathlib.Path(p).stem for p in paths)
        self.chunk = 320 if self.half else 160

    def run(self, img):  # float32 HxWx3 [0,1] -> (4H)x(4W)x3
        h, w, _ = img.shape
        C = self.chunk
        out = np.zeros((h * SCALE, w * SCALE, 3), np.float32)
        ys = list(range(0, max(h - OVL, 1), C)) if h > C + 2 * OVL else [0]
        xs = list(range(0, max(w - OVL, 1), C)) if w > C + 2 * OVL else [0]
        for y0 in ys:
            for x0 in xs:
                y1 = h if len(ys) == 1 else min(h, y0 + C)
                x1 = w if len(xs) == 1 else min(w, x0 + C)
                a, b = max(0, y0 - OVL), min(h, y1 + OVL)
                c, d = max(0, x0 - OVL), min(w, x1 + OVL)
                x = self.t.from_numpy(np.ascontiguousarray(img[a:b, c:d].transpose(2, 0, 1)[None])).cuda()
                x = x.half() if self.half else x
                with self.t.inference_mode():
                    y = sum(n(x).float().clamp_(0, 1) for n in self.nets) / len(self.nets)
                    y = y[0].permute(1, 2, 0).cpu().numpy()
                oy, ox = (y0 - a) * SCALE, (x0 - c) * SCALE
                out[y0 * SCALE:y1 * SCALE, x0 * SCALE:x1 * SCALE] = y[oy:oy + (y1 - y0) * SCALE, ox:ox + (x1 - x0) * SCALE]
        return np.clip(out, 0, 1)


# ---- helpers ----------------------------------------------------------------

def tiles(a, axis):
    a = np.moveaxis(a, axis, 0)
    if a.shape[0] < 8:
        return False
    seam = np.abs(a[0] - a[-1]).mean()
    inner = np.abs(np.diff(a, axis=0)).mean()
    return seam <= max(1.6 * inner, 2 / 255)


def pad(a, ty, tx):
    p = PAD
    a = np.pad(a, ((p, p), (0, 0), (0, 0)), mode="wrap" if ty else "symmetric")
    return np.pad(a, ((0, 0), (p, p), (0, 0)), mode="wrap" if tx else "symmetric")


def padded_run(model, img, ty, tx):
    h, w, _ = img.shape
    out = model.run(pad(img, ty, tx))
    p = PAD * SCALE
    return out[p:p + h * SCALE, p:p + w * SCALE]


def down(a):
    """Area-average shrink by SCALE."""
    h, w = a.shape[0] // SCALE, a.shape[1] // SCALE
    return a.reshape(h, SCALE, w, SCALE, -1).mean((1, 3))


def up_smooth(a, ty, tx):
    """Bilinear-ish enlarge by SCALE of a low-frequency correction (wrap-aware)."""
    import torch
    import torch.nn.functional as F
    p = 2
    pa = np.pad(a, ((p, p), (0, 0), (0, 0)), mode="wrap" if ty else "edge")
    pa = np.pad(pa, ((0, 0), (p, p), (0, 0)), mode="wrap" if tx else "edge")
    t = torch.from_numpy(np.ascontiguousarray(pa.transpose(2, 0, 1)[None]))
    u = F.interpolate(t, scale_factor=SCALE, mode="bicubic", align_corners=False)[0].permute(1, 2, 0).numpy()
    q = p * SCALE
    return u[q:q + a.shape[0] * SCALE, q:q + a.shape[1] * SCALE]


def consistent(up, orig, ty, tx, passes=3):
    """Push up's low frequencies onto orig: down(up) ~= orig."""
    for _ in range(passes):
        up = np.clip(up + up_smooth(orig - down(up), ty, tx), 0, 1)
    return up


def flat_mask(a):
    """Source pixels whose 8 neighbours all match them exactly (any channel count)."""
    h, w = a.shape[:2]
    p = np.pad(a, ((1, 1), (1, 1), (0, 0)), mode="edge")
    m = np.ones((h, w), bool)
    for dy in (0, 1, 2):
        for dx in (0, 1, 2):
            m &= (p[dy:dy + h, dx:dx + w] == a).all(-1)
    return m


def blow(m):
    return np.repeat(np.repeat(m, SCALE, 0), SCALE, 1)


def bleed(rgb, alpha):
    """Colour under fully transparent pixels from the nearest opaque ones."""
    rgb = rgb.copy()
    known = alpha > 0
    if known.all() or not known.any():
        return rgb
    for _ in range(64):
        if known.all():
            break
        acc = np.zeros_like(rgb); cnt = np.zeros(rgb.shape[:2], np.float32)
        for dy, dx in ((-1, 0), (1, 0), (0, -1), (0, 1), (-1, -1), (1, 1), (-1, 1), (1, -1)):
            k = np.roll(np.roll(known, dy, 0), dx, 1)
            acc += np.roll(np.roll(rgb, dy, 0), dx, 1) * k[..., None]
            cnt += k
        new = (~known) & (cnt > 0)
        rgb[new] = acc[new] / cnt[new][:, None]
        known = known | new
    return rgb


def snap(up_rgba, colours):
    """Every pixel to the nearest of the original's RGBA colours."""
    out = np.empty_like(up_rgba)
    flat = up_rgba.reshape(-1, 4)
    o = out.reshape(-1, 4)
    wgt = np.array([2.0, 4.0, 1.0, 3.0], np.float32)
    for s in range(0, len(flat), 1 << 16):
        c = flat[s:s + (1 << 16)]
        d = (((c[:, None, :] - colours[None]) ** 2) * wgt).sum(-1)
        o[s:s + len(c)] = colours[d.argmin(1)]
    return out


def to8(a):
    return (np.clip(a, 0, 1) * 255 + 0.5).astype(np.uint8)


UI_ARCHIVES = {"menu", "ingameui", "UITRANS", "IntroUI", "(built by the game)"}
SMOOTH_DETAIL = 12.0  # mean 3x3 Laplacian of luminance (0-255) below which a texture is a smooth gradient


def detail(rgba8):
    a = rgba8.astype(np.float32)
    lum = a[..., :3] @ np.array([0.3, 0.59, 0.11], np.float32)
    lap = np.abs(4 * lum[1:-1, 1:-1] - lum[:-2, 1:-1] - lum[2:, 1:-1] - lum[1:-1, :-2] - lum[1:-1, 2:])
    m = a[1:-1, 1:-1, 3] > 12
    return float(lap[m].mean()) if m.any() else 0.0


def classify(rgba8, ui=False):
    al = rgba8[..., 3]
    cols = np.unique(rgba8.reshape(-1, 4), axis=0)
    if len(cols) <= 32:
        return "flat"
    if min(rgba8.shape[:2]) >= 8 and detail(rgba8) < SMOOTH_DETAIL:
        return "smooth"
    if not ui:
        return "art"
    vis = al > 128
    solid = (al == 255).sum() / max(1, (al > 0).sum())       # lettering is solid inside
    if vis.mean() > 0.02 and (al == 0).mean() > 0.25 and len(np.unique(al)) > 8 and solid > 0.4:
        lum = rgba8[..., :3].astype(np.float32) @ np.array([0.3, 0.59, 0.11], np.float32)
        if lum[vis].std() < 22:
            return "glyph"
    hard = ((al < 16) | (al > 239)).mean()
    return "ui-sharp" if (al < 16).any() and hard > 0.9 else "art"


# ---- one texture --------------------------------------------------------------

def process(model, path, ui=False):
    im = Image.open(path)
    w, h = im.size
    if min(w, h) == 1 or (w <= 8 and h <= 8):
        return im.resize((w * SCALE, h * SCALE), Image.NEAREST), "nearest (strip/tiny)"
    rgba8 = np.asarray(im.convert("RGBA"))
    mode = classify(rgba8, ui)
    a = rgba8.astype(np.float32) / 255
    alpha = a[..., 3]
    levels = np.unique(rgba8[..., 3])
    ty, tx = tiles(a, 0), tiles(a, 1)
    # the colour under zero alpha stays exactly as stored: in many of the game's textures alpha is a mask (shine,
    # reflection) and that colour is drawn opaque (the zombies, guns, brick and concrete walls); filling it from the
    # neighbours (bleed) wrecked them
    rgb_in = a[..., :3]
    if mode == "smooth":  # no model: a smooth enlargement held to the original
        rgb = consistent(up_smooth(rgb_in, ty, tx), rgb_in, ty, tx)
        al = alpha[..., None] if levels.size > 1 else None
        al = consistent(up_smooth(al, ty, tx), al, ty, tx)[..., 0] if al is not None else \
            np.full(rgb.shape[:2], levels[0] / 255, np.float32)
        return Image.fromarray(to8(np.dstack([rgb, al])), "RGBA"), f"smooth, alpha levels {levels.size}"
    rgb = padded_run(model, rgb_in, ty, tx)

    # alpha
    if levels.size == 1:
        al = np.full(rgb.shape[:2], levels[0] / 255, np.float32)
    else:
        al = padded_run(model, np.repeat(alpha[..., None], 3, 2), ty, tx).mean(2)
        if mode in ("glyph", "ui-sharp"):
            al = consistent(al[..., None], alpha[..., None], ty, tx)[..., 0]
            if levels.size <= 16:
                # crisp edges on the original's own levels: a faint (half transparent) part stays exactly as faint
                lv = levels.astype(np.float32) / 255
                al = lv[np.abs(al[..., None] - lv).argmin(-1)]
            else:
                e = 0.10                                     # ~1 px of edge at 4x
                t = np.clip((al - 0.5 + e) / (2 * e), 0, 1)
                al = t * t * (3 - 2 * t)
        elif set(levels.tolist()) <= {0, 255}:
            al = (al >= 0.5).astype(np.float32)              # a clean cutout stays one
        else:
            al = consistent(al[..., None], alpha[..., None], ty, tx)[..., 0]
            if levels.size <= 8:                             # back to the original's levels
                lv = levels.astype(np.float32) / 255
                al = lv[np.abs(al[..., None] - lv).argmin(-1)]

    if mode == "flat":
        cols = np.unique(rgba8.reshape(-1, 4), axis=0).astype(np.float32) / 255
        out = snap(np.dstack([rgb, al]).astype(np.float32), cols)
        return Image.fromarray(to8(out), "RGBA"), f"flat ({len(cols)} colours)"

    rgb = consistent(rgb, rgb_in, ty, tx)
    fm = blow(flat_mask(rgba8))                              # flat cels: exactly the original colour
    src_up = np.repeat(np.repeat(a, SCALE, 0), SCALE, 1)
    rgb[fm] = src_up[..., :3][fm]
    if levels.size > 1 and mode not in ("glyph", "ui-sharp"):
        al[fm] = src_up[..., 3][fm]
    note = f"{mode}, tile {'Y' if ty else '-'}{'X' if tx else '-'}, alpha levels {levels.size}"
    return Image.fromarray(to8(np.dstack([rgb, al])), "RGBA"), note


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", required=True)
    ap.add_argument("--dst")
    ap.add_argument("--model", action="append", help="a 4x model; give it twice to average two")
    ap.add_argument("--list")
    ap.add_argument("--meta", help="list.csv from tools/prepare_upscale.py: each texture's archive (UI or not)")
    ap.add_argument("--classify", action="store_true")
    ap.add_argument("--overwrite", action="store_true")
    args = ap.parse_args()
    src = pathlib.Path(args.src).resolve()
    rels = ([pathlib.Path(l.strip()) for l in open(args.list) if l.strip()] if args.list
            else sorted(p.relative_to(src) for p in src.glob("*.png")))
    ui_set = set()
    meta = pathlib.Path(args.meta) if args.meta else src / "list.csv"
    if meta.exists():
        ui_set = {r["png"] for r in csv.DictReader(open(meta, encoding="utf-8"))
                  if r["archive"] in UI_ARCHIVES or r["path"].upper().startswith("UI/")}
    if args.classify:
        for rel in rels:
            print(rel, classify(np.asarray(Image.open(src / rel).convert("RGBA")), str(rel) in ui_set))
        return
    dst = pathlib.Path(args.dst).resolve()
    dst.mkdir(parents=True, exist_ok=True)
    model = Model(args.model)
    log = open(dst / "upscale_log.csv", "a", newline="")
    wr = csv.writer(log)
    t0 = time.time()
    for i, rel in enumerate(rels):
        out = dst / rel
        if out.exists() and not args.overwrite:
            continue
        t1 = time.time()
        try:
            img, note = process(model, src / rel, str(rel) in ui_set)
            tmp = out.with_suffix(".tmp.png")
            img.save(tmp, compress_level=6)
            os.replace(tmp, out)
        except Exception as e:
            note = f"error: {e!r}"
        wr.writerow([str(rel), note, f"{time.time() - t1:.2f}"]); log.flush()
        if i % 25 == 0 or args.list:
            print(f"{i + 1}/{len(rels)} {time.time() - t0:.0f}s {rel} {note}", flush=True)
    print("done", model.arch, len(rels), f"{time.time() - t0:.0f}s")


if __name__ == "__main__":
    main()
