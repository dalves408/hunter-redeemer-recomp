"""Extracts every texture in the game files, ready to inspect and to process into a texture pack.

    python -I tools/extract_textures.py [--assets assets] [--out texturepack] [--no-previews]

Sources: the images in every .jam archive (DDS, BMP, TGA, PNG; see tools/jam.py) and the Xbox texture bundles
(XPR0: Media/dlcustom.xpr, titleimage.xbx). Writes:

  <out>/extracted/<archive>/<path in the archive>.<ext>   every image as stored (DDS kept with all its mips); an
                                                         XPR texture as a DDS
  <out>/previews/<archive>/<path>.png                    level 0 as PNG, to look through
  <out>/index.csv                                        one row per image: archive, path, type, format, size, mips,
                                                         bytes, key, the pack name, and the first copy of a duplicate
  <out>/README.md                                        what is where

The key is the one the game's texture replacement looks for (sdk/runtime/gpu/texturedumper.cpp, Key): a hash of the
texture's level 0 bytes with its format and size. A DXT image the game loads as stored gets its key here, and its pack
name, <W>x<H>_<key>_<FORMAT>.dds; an image saved under that name (any size) in textures/replacement/ beside the
game replaces it. BMP and TGA images are converted by the game as it loads them, so their keys come from a dump of the
running game (dump_textures), not from here.
"""
import argparse
import csv
import io
import struct
import sys
from collections import Counter
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from jam import Jam  # noqa: E402

IMAGE_TYPES = {'DDS', 'BMP', 'TGA', 'PNG'}
XBOX_FORMAT = {b'DXT1': (0x0C, 'DXT1', 8), b'DXT3': (0x0E, 'DXT3', 16), b'DXT5': (0x0F, 'DXT5', 16)}
XPR_FORMAT = {0x0C: (b'DXT1', 8), 0x0E: (b'DXT3', 16), 0x0F: (b'DXT5', 16)}


# --- the runtime's hash (sdk/runtime/gpu/shaders.cpp, Hash) ---------------------------------------------------------

M64 = (1 << 64) - 1
K0, K1 = 0x9E3779B97F4A7C15, 0xE7037ED1A0B428DB


def _mix(a, b):
    r = (a * b) & ((1 << 128) - 1)
    return (r & M64) ^ (r >> 64)


def runtime_hash(b, h=1469598103934665603):
    n = len(b)
    seed = h ^ K0
    i = 0
    while i + 16 <= n:
        x, y = struct.unpack_from('<QQ', b, i)
        seed = _mix(x ^ K1, y ^ seed)
        i += 16
    r = n - i
    if r:
        if r >= 8:
            x = struct.unpack_from('<Q', b, i)[0]
            y = struct.unpack_from('<Q', b, n - 8)[0]
        else:
            x = int.from_bytes(b[i:n], 'little')
            y = 0
        seed = _mix(x ^ K1, y ^ seed ^ r)
    return _mix(seed ^ K0, n ^ K1)


def texture_key(xbox_format, w, h, level0):
    """texturedumper::Key for an unswizzled texture."""
    key = runtime_hash(level0, runtime_hash(struct.pack('<III', xbox_format, w, h)))
    return key or 1


# --- DDS -------------------------------------------------------------------------------------------------------------

def dds_info(d):
    """(fourcc or None, width, height, mips, header size) of a DDS file."""
    if d[:4] != b'DDS ' or len(d) < 128:
        return None
    h, w = struct.unpack_from('<II', d, 12)
    mips = struct.unpack_from('<I', d, 28)[0] or 1
    pf_flags = struct.unpack_from('<I', d, 80)[0]
    fourcc = d[84:88] if pf_flags & 4 else None
    return fourcc, w, h, mips, 128


def dds_file(fourcc, w, h, data, mips=1):
    """A DXT DDS file around data."""
    hdr = bytearray(128)
    hdr[0:4] = b'DDS '
    struct.pack_into('<IIIIIII', hdr, 4, 124, 0x1 | 0x2 | 0x4 | 0x1000 | 0x80000 | (0x20000 if mips > 1 else 0),
                     h, w, len(data), 0, mips)
    struct.pack_into('<II', hdr, 76, 32, 4)
    hdr[84:88] = fourcc
    struct.pack_into('<I', hdr, 108, 0x1000 | (0x400008 if mips > 1 else 0))
    return bytes(hdr) + data


def level0_size(w, h, block):
    return max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * block


# --- the extraction --------------------------------------------------------------------------------------------------

class Extractor:
    def __init__(self, out, previews):
        self.out = Path(out)
        self.previews = previews
        self.rows = []
        self.first = {}  # key or content hash -> the first image's place
        self.preview_failed = Counter()

    def add(self, archive, path, kind, data, fourcc=None, w=0, h=0, mips=0):
        ext = kind.lower()
        rel = Path(archive) / (path + '.' + ext)
        dest = self.out / 'extracted' / rel
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(data)
        fmt, key, pack = '', '', ''
        if fourcc in XBOX_FORMAT and w and h:
            code, fmt, block = XBOX_FORMAT[fourcc]
            body = data[128:128 + level0_size(w, h, block)]
            k = texture_key(code, w, h, body)
            key = f'{k:016x}'
            pack = f'{w}x{h}_{key}_{fmt}.dds'
        elif fourcc:
            fmt = fourcc.decode('latin-1', 'replace')
        ident = key or f'content:{runtime_hash(data):016x}'
        dup = self.first.setdefault(ident, str(rel))
        if self.previews:
            self.preview(data, self.out / 'previews' / Path(archive) / (path + '.png'))
        if not w:
            w, h = self.image_size(data)
        self.rows.append({'archive': archive, 'path': path, 'type': kind, 'format': fmt or kind, 'width': w,
                          'height': h, 'mips': mips or '', 'bytes': len(data), 'key': key, 'pack_name': pack,
                          'duplicate_of': '' if dup == str(rel) else dup, 'file': str(rel).replace('\\', '/')})

    @staticmethod
    def image_size(data):
        try:
            from PIL import Image
            with Image.open(io.BytesIO(data)) as im:
                return im.size
        except Exception:
            return 0, 0

    def preview(self, data, dest):
        try:
            from PIL import Image
            with Image.open(io.BytesIO(data)) as im:
                im.load()
                im = im.convert('RGBA')
                dest.parent.mkdir(parents=True, exist_ok=True)
                im.save(dest)
        except Exception as e:
            self.preview_failed[type(e).__name__] += 1

    def jam(self, path):
        j = Jam(path)
        n = 0
        for fpath, ext, off, size in j.files():
            if ext not in IMAGE_TYPES:
                continue
            data = j.read(off, size)
            info = dds_info(data) if ext == 'DDS' else None
            if info:
                fourcc, w, h, mips, _ = info
                self.add(Path(path).stem, fpath, ext, data, fourcc, w, h, mips)
            else:
                self.add(Path(path).stem, fpath, ext, data)
            n += 1
        return n

    def xpr(self, path, archive):
        d = Path(path).read_bytes()
        if d[:4] != b'XPR0':
            return 0
        hdr = struct.unpack_from('<I', d, 8)[0]
        n, at = 0, 12
        while at + 20 <= hdr:
            common, offset, _lock, fmt, _size = struct.unpack_from('<IIIII', d, at)
            at += 20
            if common in (0, 0xFFFFFFFF) or (common >> 16) & 7 != 4:  # textures only
                break
            code = (fmt >> 8) & 0xFF
            w, h = 1 << ((fmt >> 20) & 0xF), 1 << ((fmt >> 24) & 0xF)
            if code not in XPR_FORMAT:
                print(f'{path}: texture {n} has format 0x{code:02X}, not extracted')
                continue
            fourcc, block = XPR_FORMAT[code]
            body = d[hdr + offset:hdr + offset + level0_size(w, h, block)]
            self.add(archive, f'texture{n}', 'DDS', dds_file(fourcc, w, h, body), fourcc, w, h, 1)
            n += 1
        return n

    def write_index(self):
        with open(self.out / 'index.csv', 'w', newline='', encoding='utf-8') as f:
            wr = csv.DictWriter(f, fieldnames=list(self.rows[0].keys()))
            wr.writeheader()
            wr.writerows(self.rows)


README = """# Hunter: The Reckoning - Redeemer textures

Every texture in the game files, extracted by `tools/extract_textures.py` for inspection and processing. Nothing here
is upscaled or converted yet.

- `extracted/<archive>/<path>`: each image as the game stores it, in the folders of its .jam archive. DDS files keep
  every mip level. The XPR bundles' textures (`dlcustom`, `titleimage`) are written as DDS.
- `previews/`: the same images as PNG (level 0), to look through.
- `index.csv`: one row per image. `key` and `pack_name` are filled for the DXT textures the game loads as stored: an
  image saved as `pack_name` (at any size, PNG or DDS; BC7 is fine) in `textures/replacement/` beside the game replaces
  that texture. `duplicate_of` names the first copy of a texture several archives hold. BMP and TGA images are
  converted by the game while it loads them: their keys come from a dump of the running game (`dump_textures = true`
  in settings.toml writes textures/dumps/), matched to these by picture with `tools/match_dumps.py`.
- `runtime/` (after `tools/match_dumps.py`): textures the game builds while it runs, which no file holds (font pages,
  HUD atlases), from the dumps, under their pack names.

{summary}
"""


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    root = Path(__file__).resolve().parent.parent
    ap.add_argument('--assets', type=Path, default=root / 'assets')
    ap.add_argument('--out', type=Path, default=root / 'texturepack')
    ap.add_argument('--no-previews', action='store_true')
    args = ap.parse_args()
    if (args.out / 'extracted').exists():
        sys.exit(f'{args.out / "extracted"} exists: move it away or pick another --out')
    x = Extractor(args.out, not args.no_previews)
    per = []
    for p in sorted((args.assets / 'Media').rglob('*.jam')):
        per.append((p.name, x.jam(p)))
    for p, name in ((args.assets / 'Media' / 'dlcustom.xpr', 'dlcustom'),
                    (args.assets / 'titleimage.xbx', 'titleimage'),
                    (args.assets / 'Media' / 'titleimage.xbx', 'titleimage_media')):
        if p.exists():
            per.append((p.name, x.xpr(p, name)))
    x.write_index()
    types = Counter(r['format'] for r in x.rows)
    unique = len({r['key'] or r['file'] for r in x.rows if not r['duplicate_of']})
    keyed = len({r['key'] for r in x.rows if r['key']})
    lines = [f'{len(x.rows)} images ({unique} unique), {keyed} with their replacement key.', '',
             '| Format | Images |', '|---|---|'] + [f'| {k} | {v} |' for k, v in types.most_common()]
    lines += ['', '| Source | Images |', '|---|---|'] + [f'| {a} | {n} |' for a, n in per if n]
    (args.out / 'README.md').write_text(README.replace('{summary}', '\n'.join(lines)), encoding='utf-8')
    print('\n'.join(lines))
    if x.preview_failed:
        print('previews not made:', dict(x.preview_failed))
    print(f'-> {args.out}')


if __name__ == '__main__':
    main()
