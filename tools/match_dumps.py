"""Adds what a dump of the running game shows to the extracted textures (texturepack/, tools/extract_textures.py).

    python -I tools/match_dumps.py <dumps folder> [...] [--pack texturepack]

Turn on texture dumping (settings.toml: dump_textures = true, texture_dump_format = 1) and play: the game writes
each texture it uses once to textures/dumps/ beside it, named <W>x<H>_<key>_<FORMAT>. This reads those dumps and:

  - marks the extracted DXT images the game used (their keys are computed by the extractor): seen_in_game
  - gives a BMP or TGA image its key and pack name when a dump shows the same picture (the game converts these to P8
    or A8R8G8B8 as it loads them, sometimes into a larger texture: the legal screen's 640 x 480 into 1024 x 512)
  - copies the textures the game builds itself, which no file holds (font pages, HUD atlases), into
    <pack>/runtime/ under their pack names, with rows of their own

index.csv is rewritten; run it again with more dumps as more of the game is played.
"""
import argparse
import csv
import re
import shutil
from pathlib import Path

from PIL import Image, ImageChops

NAME = re.compile(r'^(\d+)x(\d+)_([0-9a-f]{16})_(\w+)$')


def rgb(path):
    with Image.open(path) as im:
        return im.convert('RGB')


def matches(dump, image):
    """The dump shows image at its top left, as stored or upside down (BMP rows run bottom up)."""
    if image.width > dump.width or image.height > dump.height:
        return False
    region = dump.crop((0, 0, image.width, image.height))
    for candidate in (image, image.transpose(Image.FLIP_TOP_BOTTOM)):
        if ImageChops.difference(region, candidate).getbbox() is None:
            return True
    return False


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('dumps', nargs='+', type=Path)
    ap.add_argument('--pack', type=Path, default=Path(__file__).resolve().parent.parent / 'texturepack')
    args = ap.parse_args()
    index = args.pack / 'index.csv'
    rows = list(csv.DictReader(open(index, encoding='utf-8')))
    fields = list(rows[0].keys())
    for extra in ('seen_in_game', 'key_from'):
        if extra not in fields:
            fields.append(extra)
    for r in rows:
        r.setdefault('seen_in_game', '')
        r.setdefault('key_from', 'file' if r['key'] else '')
    by_key = {}
    for r in rows:
        if r['key']:
            by_key.setdefault(r['key'], []).append(r)
    unkeyed = [r for r in rows if not r['key'] and not r['duplicate_of'] and r['type'] in ('BMP', 'TGA', 'PNG')]
    cache = {}

    dumps = sorted({p for d in args.dumps for p in d.rglob('*') if p.suffix.lower() in ('.dds', '.png')})
    seen = picture = runtime = 0
    for p in dumps:
        m = NAME.match(p.stem)
        if not m:
            continue
        w, h, key, fmt = int(m.group(1)), int(m.group(2)), m.group(3), m.group(4)
        if key in by_key:
            for r in by_key[key]:
                if not r['seen_in_game']:
                    r['seen_in_game'] = 'yes'
            seen += 1
            continue
        try:
            dump = rgb(p)
        except Exception as e:
            print(f'{p.name}: cannot read ({e})')
            continue
        found = None
        for r in unkeyed:
            rw, rh = int(r['width'] or 0), int(r['height'] or 0)
            if not rw or rw > w or rh > h:
                continue
            if r['file'] not in cache:
                cache[r['file']] = rgb(args.pack / 'extracted' / r['file'])
            if matches(dump, cache[r['file']]):
                found = r
                break
        if found:
            pack = f'{w}x{h}_{key}_{fmt}.dds'
            for r in rows:  # the image and its copies in other archives
                if r is found or r['duplicate_of'] == found['file']:
                    r.update(key=key, pack_name=pack, key_from='game dump (picture)', seen_in_game='yes')
            by_key.setdefault(key, []).append(found)
            unkeyed.remove(found)
            picture += 1
            continue
        dest = args.pack / 'runtime' / p.name
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(p, dest)
        row = dict.fromkeys(fields, '')
        row.update(archive='(built by the game)', path=p.stem, type='DDS' if p.suffix.lower() == '.dds' else 'PNG',
                   format=fmt, width=w, height=h, key=key, pack_name=f'{w}x{h}_{key}_{fmt}.dds',
                   file=f'../runtime/{p.name}', seen_in_game='yes', key_from='game dump (built by the game)')
        rows.append(row)
        by_key[key] = [row]
        runtime += 1

    with open(index, 'w', newline='', encoding='utf-8') as f:
        wr = csv.DictWriter(f, fieldnames=fields)
        wr.writeheader()
        wr.writerows(rows)
    keyed = len({r['key'] for r in rows if r['key']})
    print(f'{len(dumps)} dumps: {seen} known by key, {picture} BMP/TGA keyed by picture, {runtime} built by the game '
          f'(copied to {args.pack / "runtime"})')
    print(f'index: {len(rows)} rows, {keyed} keys; {len(unkeyed)} BMP/TGA images still without a key '
          f'(not yet seen in a dump)')


if __name__ == '__main__':
    main()
