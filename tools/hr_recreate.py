"""Recreates character textures as new 4x high-detail realistic art (not an upscale), on a CUDA PC.

    python hr_recreate.py --list chars.json --src src --base out --dst recreated [--models sd] [--strength 0.55]

For each texture (chars.json: [{"name": <pack stem>, "path": <index.csv path>}], tools/hr_char_prompts.json says what
it shows) SDXL (RealVisXL V5.0, a photographic model) repaints the 4x upscale from tools/hr_upscale.py with a tile
ControlNet holding it to that picture: the UV layout, shapes and seams stay where they are, so the art still wraps
the game's models, while the surface is painted anew (cloth weave, leather grain, metal wear, skin pores). Then the
same strict rules as the upscaler:

  - colours and gradients: the result's 4 x 4 averages are pushed back onto the original's pixels (consistent), so
    every area keeps the original's colour and shading; only the detail inside a texel is new
  - alpha: the upscaler's alpha, unchanged (cutouts stay cutouts, soft edges stay soft)
  - flat cels (a pixel and its 8 neighbours alike: the black around UV islands, solid fills): exactly the original

Textures over 256 px (2048 px at 4x) are painted in overlapping 1024 px tiles, blended. Needs diffusers,
transformers, accelerate and the models in --models (realvis/RealVisXL_V5.0_fp16.safetensors, cn_tile: xinsir's
controlnet-tile-sdxl-1.0, vae: madebyollin's sdxl-vae-fp16-fix, sdxl_cfg: SDXL base's configs and tokenizers).
"""
import argparse, json, pathlib, sys, time
import numpy as np
from PIL import Image

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import hr_upscale as hu

TILE = 1024
STRIDE = 768
STYLE = ("highly detailed photorealistic game character texture, {}, realistic material detail, fine surface "
         "texture, sharp focus, high resolution scan")
STYLES = {'character': STYLE,
          'environment': ("highly detailed photorealistic game environment texture, {}, realistic material detail, "
                          "fine surface texture, sharp focus, high resolution scan")}
NEGATIVE = ("blurry, soft, smooth, oil painting, painting, watercolor, cartoon, anime, illustration, cgi plastic, "
            "lowres, jpeg artifacts, noise, watermark, text, signature, deformed, extra limbs")


def prompt_for(path, table):
    best, text = -1, None
    for key, value in table.items():
        if key.startswith('_'):
            continue
        if (path == key or path.startswith(key + '/')) and len(key) > best:
            best, text = len(key), value
    return best >= 0, text


def load(models):
    import torch
    from diffusers import (AutoencoderKL, ControlNetModel, StableDiffusionXLControlNetImg2ImgPipeline,
                           DPMSolverMultistepScheduler)
    m = pathlib.Path(models)
    cn = ControlNetModel.from_pretrained(m / 'cn_tile', torch_dtype=torch.float16)
    vae = AutoencoderKL.from_pretrained(m / 'vae', torch_dtype=torch.float16)
    pipe = StableDiffusionXLControlNetImg2ImgPipeline.from_single_file(
        str(m / 'realvis' / 'RealVisXL_V5.0_fp16.safetensors'), controlnet=cn, vae=vae,
        config=str(m / 'sdxl_cfg'), torch_dtype=torch.float16, local_files_only=True)
    pipe.scheduler = DPMSolverMultistepScheduler.from_config(pipe.scheduler.config, use_karras_sigmas=True)
    # 8 GB: the UNet (5 GB) and the ControlNet (2.5 GB) run together every step and, in fp16, overflowed into shared
    # system memory (minutes per tile). Their weights are kept in fp8 and computed in fp16: half the memory.
    # A 20 GB or larger card (a rented RTX 4090 or A6000) holds it all in fp16.
    if torch.cuda.get_device_properties(0).total_memory < 20 * 2**30:
        for net in (pipe.unet, pipe.controlnet):
            net.enable_layerwise_casting(storage_dtype=torch.float8_e4m3fn, compute_dtype=torch.float16)
        pipe.enable_model_cpu_offload()     # only the part that runs is on the GPU
    else:
        pipe.to('cuda')
    pipe.enable_vae_tiling()
    pipe.set_progress_bar_config(disable=True)
    return pipe


def paint(pipe, img, prompt, strength, seed, cn=0.7):
    import torch
    g = torch.Generator('cpu').manual_seed(seed)
    return pipe(prompt=prompt, negative_prompt=NEGATIVE, image=img, control_image=img, strength=strength,
                num_inference_steps=40, guidance_scale=5.0, controlnet_conditioning_scale=cn,
                control_guidance_end=1.0, generator=g, width=img.width, height=img.height).images[0]


def positions(n):
    if n <= TILE:
        return [0]
    p = list(range(0, n - TILE, STRIDE)) + [n - TILE]
    return sorted(set(p))


def recreate(pipe, base_rgb, prompt, strength, seed, cn=0.7):
    """base_rgb: float HxWx3. Paints it in TILE squares, feathered where they overlap."""
    h, w, _ = base_rgb.shape
    if h < TILE or w < TILE:  # small or thin: paint it at the model's size, then back
        im = Image.fromarray(hu.to8(base_rgb)).resize((max(w, TILE), max(h, TILE)), Image.LANCZOS)
        out = paint(pipe, im, prompt, strength, seed, cn).resize((w, h), Image.LANCZOS)
        return np.asarray(out, np.float32) / 255
    acc = np.zeros((h, w, 3), np.float32)
    wsum = np.zeros((h, w, 1), np.float32)
    ramp = np.minimum(np.arange(TILE) + 1, TILE - np.arange(TILE)).astype(np.float32)
    ramp = np.minimum(ramp / (TILE - STRIDE), 1.0)
    win = (ramp[:, None] * ramp[None, :])[..., None]
    spots = [(y, x) for y in positions(h) for x in positions(w)]
    for n, (y, x) in enumerate(spots, 1):
        t = time.time()
        tile = Image.fromarray(hu.to8(base_rgb[y:y + TILE, x:x + TILE]))
        out = np.asarray(paint(pipe, tile, prompt, strength, seed, cn), np.float32) / 255
        print(f'  tile {n}/{len(spots)} {time.time() - t:.0f}s', flush=True)
        acc[y:y + TILE, x:x + TILE] += out * win
        wsum[y:y + TILE, x:x + TILE] += win
    return acc / np.maximum(wsum, 1e-6)


def process(pipe, name, src, base, prompt, strength):
    orig8 = np.asarray(Image.open(src / f'{name}.png').convert('RGBA'))
    up8 = np.asarray(Image.open(base / f'{name}.png').convert('RGBA'))
    a = orig8.astype(np.float32) / 255
    ty, tx = hu.tiles(a, 0), hu.tiles(a, 1)
    alpha = a[..., 3]
    rgb_in = a[..., :3]  # never filled from neighbours: alpha is often a mask, the colour under it is drawn
    seed = int(name.split('_')[1][:8], 16)
    rgb = recreate(pipe, up8[..., :3].astype(np.float32) / 255, prompt, strength, seed)
    rgb = hu.consistent(rgb, rgb_in, ty, tx)                 # the original's colours and gradients
    fm = hu.blow(hu.flat_mask(orig8))                        # flat cels: exactly the original
    src_up = np.repeat(np.repeat(a, hu.SCALE, 0), hu.SCALE, 1)
    rgb[fm] = src_up[..., :3][fm]
    out = np.dstack([hu.to8(rgb), up8[..., 3]])              # the upscaler's alpha
    return Image.fromarray(out, 'RGBA')


def enlarge(a, f, ty=False, tx=False):
    """Bicubic enlargement of float HxWxC by an integer factor (wrap-aware for tiling textures)."""
    p = 2
    pa = np.pad(a, ((p, p), (0, 0), (0, 0)), mode='wrap' if ty else 'edge')
    pa = np.pad(pa, ((0, 0), (p, p), (0, 0)), mode='wrap' if tx else 'edge')
    size = (pa.shape[1] * f, pa.shape[0] * f)
    u = np.dstack([np.asarray(Image.fromarray(np.ascontiguousarray(pa[..., c], np.float32), 'F')
                              .resize(size, Image.BICUBIC)) for c in range(pa.shape[2])])
    q = p * f
    return np.clip(u[q:q + a.shape[0] * f, q:q + a.shape[1] * f], 0, 1)


def shrink(a, k):
    h, w = a.shape[0] // k, a.shape[1] // k
    return a[:h * k, :w * k].reshape(h, k, w, k, -1).mean((1, 3))


def lock(rgb, orig, f, block, ty, tx, passes=3):
    """The original's colours and gradients at a coarse scale only: every block x block group of original texels
    keeps its average colour; everything finer is the new art's. rgb is orig enlarged f times."""
    for _ in range(passes):
        diff = shrink(orig, block) - shrink(rgb, f * block)
        rgb = np.clip(rgb + enlarge(diff, f * block, ty, tx), 0, 1)
    return rgb


def process8(pipe, name, src, base, prompt, s1, s2, block):
    """8x in two passes: pass 1 repaints the whole skin freely at 4x (new materials, shading, wear), pass 2 adds
    fine detail at 8x, held closely to pass 1. Colours are held to the original at block x block texels."""
    orig8 = np.asarray(Image.open(src / f'{name}.png').convert('RGBA'))
    up8 = np.asarray(Image.open(base / f'{name}.png').convert('RGBA'))
    a = orig8.astype(np.float32) / 255
    ty, tx = hu.tiles(a, 0), hu.tiles(a, 1)
    levels = np.unique(orig8[..., 3])
    rgb_in = a[..., :3]  # never filled from neighbours: alpha is often a mask, the colour under it is drawn
    seed = int(name.split('_')[1][:8], 16)
    print(f'  pass 1 (4x, strength {s1})', flush=True)
    p1 = recreate(pipe, enlarge(rgb_in, 4, ty, tx), prompt, s1, seed, cn=0.6)
    p1 = lock(p1, rgb_in, 4, block, ty, tx)
    print(f'  pass 2 (8x, strength {s2})', flush=True)
    p2in = np.asarray(Image.fromarray(hu.to8(p1)).resize((p1.shape[1] * 2, p1.shape[0] * 2), Image.LANCZOS),
                      np.float32) / 255
    rgb = recreate(pipe, p2in, prompt, s2, seed + 1, cn=0.85)
    rgb = lock(rgb, rgb_in, 8, block, ty, tx)
    fm = np.repeat(np.repeat(hu.flat_mask(orig8), 8, 0), 8, 1)  # flat cels: exactly the original
    src_up = np.repeat(np.repeat(a, 8, 0), 8, 1)
    rgb[fm] = src_up[..., :3][fm]
    al = Image.fromarray(up8[..., 3]).resize((rgb.shape[1], rgb.shape[0]), Image.LANCZOS)
    al = np.asarray(al)
    if levels.size == 1:
        al = np.full(al.shape, levels[0], np.uint8)
    elif set(levels.tolist()) <= {0, 255}:
        al = np.where(al >= 128, 255, 0).astype(np.uint8)   # a clean cutout stays one
    return Image.fromarray(np.dstack([hu.to8(rgb), al]), 'RGBA')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--list', required=True)
    ap.add_argument('--src', required=True, help='the original PNGs (tools/prepare_upscale.py)')
    ap.add_argument('--base', required=True, help="tools/hr_upscale.py's 4x PNGs")
    ap.add_argument('--dst', required=True)
    ap.add_argument('--prompts', default=str(pathlib.Path(__file__).with_name('hr_char_prompts.json')))
    ap.add_argument('--models', default='sd')
    ap.add_argument('--strength', type=float, default=0.55, help='4x mode: the repaint strength')
    ap.add_argument('--scale', type=int, choices=(4, 8), default=4)
    ap.add_argument('--s1', type=float, default=0.7, help='8x: pass 1 (the free repaint) strength')
    ap.add_argument('--s2', type=float, default=0.33, help='8x: pass 2 (fine detail) strength')
    ap.add_argument('--block', type=int, default=2, help='8x: colours held to the original per block x block texels')
    ap.add_argument('--style', choices=sorted(STYLES), default='character')
    ap.add_argument('--only', nargs='*', help='pack stems to do (default: all in --list)')
    ap.add_argument('--overwrite', action='store_true')
    ap.add_argument('--bench', action='store_true', help='time one 1024 px tile and stop')
    args = ap.parse_args()
    if args.bench:
        import torch
        pipe = load(args.models)
        img = Image.new('RGB', (TILE, TILE), (90, 80, 70))
        for i in range(2):
            t = time.time()
            paint(pipe, img, STYLE.format('worn leather jacket'), args.strength, 1)
            print(f'tile {i + 1}: {time.time() - t:.1f}s, peak VRAM {torch.cuda.max_memory_allocated() / 2**30:.1f} GB',
                  flush=True)
        return
    table = json.load(open(args.prompts, encoding='utf-8'))
    items = json.load(open(args.list, encoding='utf-8'))
    src, base, dst = pathlib.Path(args.src), pathlib.Path(args.base), pathlib.Path(args.dst)
    dst.mkdir(parents=True, exist_ok=True)
    todo = []
    for it in items:
        if args.only and it['name'] not in args.only:
            continue
        found, text = prompt_for(it['path'], table)
        if not found:
            print('no description, skipped:', it['path'], flush=True)
        elif text and (args.overwrite or not (dst / f"{it['name']}.png").exists()):
            # a description, or {"text", "s1", "s2"}: a gentler repaint for lettering
            s1, s2 = args.s1, args.s2
            if isinstance(text, dict):
                s1, s2, text = text.get('s1', s1), text.get('s2', s2), text['text']
            todo.append((it['name'], it['path'], STYLES[args.style].format(text), s1, s2))
    pipe = load(args.models)
    t0 = time.time()
    for i, (name, path, prompt, s1, s2) in enumerate(todo, 1):
        t = time.time()
        if args.scale == 8:
            img = process8(pipe, name, src, base, prompt, s1, s2, args.block)
        else:
            img = process(pipe, name, src, base, prompt, args.strength)
        img.save(dst / f'{name}.png')
        print(f'{i}/{len(todo)} {time.time() - t:.0f}s {name} {path}', flush=True)
    print(f'done: {len(todo)} in {time.time() - t0:.0f}s', flush=True)


if __name__ == '__main__':
    main()
