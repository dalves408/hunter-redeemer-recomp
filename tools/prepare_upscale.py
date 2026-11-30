"""Gathers the textures to upscale for the hi-res pack: one PNG per unique texture, level 0 as RGBA.

    python -I tools/prepare_upscale.py [--pack texturepack] [--out texturepack/upscale/src]

From texturepack/index.csv (tools/extract_textures.py, tools/match_dumps.py):

  - a texture with a key is written as <pack name>.png (<W>x<H>_<key>_<FORMAT>.png): its upscale, saved as a DDS of
    the same name in textures/replacement/, replaces it in the game. The picture comes from the extracted file, or,
    for a texture the game converts or builds itself, from its dump in texturepack/dumps/ (the texture as the game
    holds it: the legal screen sits in the top left of a 1024 x 512 texture there)
  - a BMP or TGA image without a key yet is written as nokey__<archive>__<path>.png, so it is upscaled too and only
    needs renaming once a dump gives its key (tools/match_dumps.py)

Duplicates (the same texture in several archives) are written once. list.csv beside the PNGs names each one's source.
"""
import argparse
import csv
import io
from pathlib import Path

from PIL import Image


def main():
    root = Path(__file__).resolve().parent.parent
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--pack', type=Path, default=root / 'texturepack')
    ap.add_argument('--out', type=Path)
    args = ap.parse_args()
    out = args.out or args.pack / 'upscale' / 'src'
    out.mkdir(parents=True, exist_ok=True)
    rows = list(csv.DictReader(open(args.pack / 'index.csv', encoding='utf-8')))
    dumps = {p.stem.split('_')[1]: p for p in (args.pack / 'dumps').glob('*.dds') if p.stem.count('_') >= 2}
    done, listing, skipped = set(), [], 0
    for r in rows:
        if r['duplicate_of']:
            continue
        key = r.get('key', '')
        ident = key or r['file']
        if ident in done:
            continue
        done.add(ident)
        if key:
            name = Path(r['pack_name']).stem + '.png'
            from_dump = r.get('key_from', '').startswith('game dump')
            src = dumps.get(key) if from_dump else args.pack / 'extracted' / r['file']
            if from_dump and src is None:
                src = args.pack / 'runtime' / Path(r['file']).name
        else:
            name = 'nokey__' + r['archive'] + '__' + r['path'].replace('/', '__') + '.png'
            src = args.pack / 'extracted' / r['file']
        try:
            with Image.open(src) as im:
                im.load()
                im.convert('RGBA').save(out / name)
        except Exception as e:
            print(f'{src}: {e}')
            skipped += 1
            continue
        listing.append({'png': name, 'source': str(src.relative_to(args.pack)).replace('\\', '/'),
                        'archive': r['archive'], 'path': r['path'], 'format': r['format'],
                        'width': r['width'], 'height': r['height'], 'key': key})
    with open(out / 'list.csv', 'w', newline='', encoding='utf-8') as f:
        w = csv.DictWriter(f, fieldnames=list(listing[0].keys()))
        w.writeheader()
        w.writerows(listing)
    keyed = sum(1 for l in listing if l['key'])
    print(f'{len(listing)} textures to upscale ({keyed} with a key, {len(listing) - keyed} waiting for one), '
          f'{skipped} unreadable -> {out}')


if __name__ == '__main__':
    main()
