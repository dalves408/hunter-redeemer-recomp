"""Unlocks hi-res textures from the texture keys players' games logged.

    python -I tools/merge_texture_keys.py <log or seen_keys.txt> [...] [--pack texturepack]

The game logs every texture it uses that its pack has no image for (sdk/runtime/gpu/texturedumper.cpp, Seen): in
textures/seen_keys.txt beside it and, at each start, in its log as "[TEX-KEY] HRT1 <W>x<H>_<key>_<FORMAT>
<fingerprint>". A BMP or TGA image the game converts as it loads it (P8, A8R8G8B8) has no key the extractor can work
out; its fingerprint (an 8 x 8 grid of average colours and the top left 4 x 4 pixels of the texture as the game holds
it) finds it among the extracted images still without one (texturepack/index.csv). Then:

  - index.csv gets its key and pack name (key_from: seen key)
  - its upscaled image, waiting as texturepack/hires/pending/nokey__<archive>__<path>.dds, is copied into the pack
    as texturepack/hires/pack/<pack name> (the name the game looks for)

Keys no extracted image matches (textures the game builds itself, or a DXT texture no file holds) are listed: those
need a dump of the running game (dump_textures, then tools/match_dumps.py).
"""
import argparse
import csv
import re
import shutil
from pathlib import Path

import numpy as np
from PIL import Image

LINE = re.compile(r'(\d+)x(\d+)_([0-9a-f]{16})_(\w+)\s+(\S+)')
TOLERANCE = 6  # per channel, on 0-255: the game's conversion and the extractor's decode may differ by rounding


def entries(paths):
    """{key: (w, h, format, fingerprint or None)} from logs and seen_keys.txt files."""
    out = {}
    for p in paths:
        for line in open(p, encoding='utf-8', errors='replace'):
            at = line.find('[TEX-KEY] HRT1 ')
            text = line[at + 15:] if at >= 0 else line
            m = LINE.search(text)
            if not m:
                continue
            w, h, key, fmt, fp = int(m.group(1)), int(m.group(2)), m.group(3), m.group(4), m.group(5)
            out[key] = (w, h, fmt, None if fp == '-' else fp)
    return out


def parse_fp(fp):
    grid_hex, tl_hex = fp.split(':')
    grid = np.frombuffer(bytes.fromhex(grid_hex), np.uint8).reshape(8, 8, 4).astype(np.int16)
    tl = np.frombuffer(bytes.fromhex(tl_hex), np.uint8).reshape(4, 4, 4).astype(np.int16)
    return grid, tl


def candidate_fp(img, W, H):
    """The fingerprint the game would log for img placed at the top left of a W x H texture: the grid cells img
    covers entirely (the rest is unknown padding), and the top left 4 x 4 pixels."""
    a = np.asarray(img, np.int16)
    h, w = a.shape[:2]
    cells = {}
    for gy in range(8):
        for gx in range(8):
            x0, x1 = gx * W // 8, (gx + 1) * W // 8
            y0, y1 = gy * H // 8, (gy + 1) * H // 8
            if x1 <= w and y1 <= h and x1 > x0 and y1 > y0:
                cells[(gy, gx)] = a[y0:y1, x0:x1].reshape(-1, 4).sum(0) // ((x1 - x0) * (y1 - y0))
    return cells, a[:4, :4]


def matches(fp, img, W, H):
    grid, tl = fp
    cells, ctl = candidate_fp(img, W, H)
    if len(cells) < 4 or ctl.shape[:2] != (4, 4):
        return False
    if np.abs(ctl[..., :3] - tl[..., :3]).max() > TOLERANCE:  # colour only: a BMP's alpha is the game's choice
        return False
    return all(np.abs(v[:3] - grid[gy, gx, :3]).max() <= TOLERANCE for (gy, gx), v in cells.items())


def main():
    root = Path(__file__).resolve().parent.parent
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('inputs', nargs='+', type=Path, help='game logs and/or textures/seen_keys.txt files')
    ap.add_argument('--pack', type=Path, default=root / 'texturepack')
    args = ap.parse_args()
    index = args.pack / 'index.csv'
    rows = list(csv.DictReader(open(index, encoding='utf-8')))
    fields = list(rows[0].keys())
    for extra in ('seen_in_game', 'key_from'):
        if extra not in fields:
            fields.append(extra)
            for r in rows:
                r[extra] = ''
    known = {r['key'] for r in rows if r['key']}
    waiting = [r for r in rows if not r['key'] and not r['duplicate_of'] and r['type'] in ('BMP', 'TGA', 'PNG')]
    seen = entries(args.inputs)
    new = {k: v for k, v in seen.items() if k not in known}
    pending, pack = args.pack / 'hires' / 'pending', args.pack / 'hires' / 'pack'
    images, unlocked, unmatched = {}, [], []
    for key, (W, H, fmt, fp) in sorted(new.items()):
        found = None
        if fp:
            f = parse_fp(fp)
            for r in waiting:
                w, h = int(r['width'] or 0), int(r['height'] or 0)
                if not w or w > W or h > H:
                    continue
                if r['file'] not in images:
                    with Image.open(args.pack / 'extracted' / r['file']) as im:
                        images[r['file']] = im.convert('RGBA')
                img = images[r['file']]
                if matches(f, img, W, H) or matches(f, img.transpose(Image.FLIP_TOP_BOTTOM), W, H):
                    found = r
                    break
        if not found:
            unmatched.append(f'{W}x{H}_{key}_{fmt}' + ('' if fp else ' (no fingerprint: a DXT texture)'))
            continue
        name = f'{W}x{H}_{key}_{fmt}.dds'
        for r in rows:
            if r is found or r['duplicate_of'] == found['file']:
                r.update(key=key, pack_name=name, key_from='seen key (fingerprint)', seen_in_game='yes')
        waiting.remove(found)
        hires = pending / ('nokey__' + found['archive'] + '__' + found['path'].replace('/', '__') + '.dds')
        if hires.exists():
            pack.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(hires, pack / name)
            unlocked.append(f'{found["archive"]}/{found["path"]} -> {name}')
        else:
            unlocked.append(f'{found["archive"]}/{found["path"]} -> {name} (no upscaled image in {pending} yet)')

    with open(index, 'w', newline='', encoding='utf-8') as f:
        w = csv.DictWriter(f, fieldnames=fields)
        w.writeheader()
        w.writerows(rows)
    print(f'{len(seen)} keys read, {len(new)} not in the index yet')
    print(f'{len(unlocked)} unlocked:')
    for u in unlocked:
        print('  ' + u)
    print(f'{len(unmatched)} without an extracted image (need a dump of the running game):')
    for u in unmatched[:50]:
        print('  ' + u)
    print(f'{len(waiting)} extracted BMP/TGA images still waiting for their key')


if __name__ == '__main__':
    main()
