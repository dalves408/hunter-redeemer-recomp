"""Hunter: The Reckoning - Redeemer costume packs (the game's Xbox Live content format), for the recomp.

    python -I tools/hr_dlc.py extract <pack folder> <work folder>
        a pack (a folder with content.jam) to a work folder: the costumes' .chp files and their folders
    python -I tools/hr_dlc.py new-costume <costume folder> <number> <work folder>
        copies a costume (e.g. an extracted KAYLIE0) as a new one (KAYLIE2), renaming its own files and names
    python -I tools/hr_dlc.py textures <costume folder> <png folder>
        every texture of a costume as PNG, to paint over
    python -I tools/hr_dlc.py texture <image.png> <texture.dds>
        replaces a texture with a PNG, in the format the game used for it (DXT1 or DXT3)
    python -I tools/hr_dlc.py pack <work folder> <offering number> "<name>" <TDATA $c folder> [icon.png]
        builds the pack <TDATA $c folder>/5655002d<offering> from a work folder (.chp files and their folders)

A pack is a folder E:\\TDATA\\5655002d\\$c\\5655002d<8 hex digits> with three files:
  content.jam        the costumes: <HUNTER>N.CHP at the root, each naming its folder <HUNTER>N with the model,
                     textures, skeleton and animations (tools/jam.py; tools/hr_model.py for the models)
  ContentMeta.xbx    the pack's header: title id, offering number, its name in each language, and SHA-1s of the
                     name block, the file list and each file. The 20 bytes at the start are the console's keyed
                     signature; the recomp does not check them (src/game/hooks.cpp), so they are left zero.
  contentimage.xbx   the pack's 64x64 icon (XPR0, swizzled A8R8G8B8)
The game lists every pack's .chp files (BaseType is the hunter it dresses, Folder its folder), so a pack can hold any
number of costumes, numbered 2 to 9 to keep clear of the official packs' 0 and 1 (names are at most 8 characters:
KAYLIE2B).
"""
import hashlib
import re
import shutil
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import jam  # noqa: E402
from io_hunter_redeemer import dds  # noqa: E402

TITLE_ID = 0x5655002D
LANGUAGES = ('EN', 'DE', 'FR', 'ES', 'IT')
ICON_HEADER = (b'XPR0' + struct.pack('<IIIIIIII', 0x4800, 0x800, 0x00040001, 0, 0, 0x06610629, 0, 0xFFFFFFFF))


def _sha1(b):
    return hashlib.sha1(b).digest()


def content_meta(offering, name, jam_data, image_data):
    """ContentMeta.xbx for a pack holding content.jam and contentimage.xbx"""
    text = ('[default]\r\nName="%s"\r\n' % name + ''.join('[%s]\r\nName="%s"\r\n' % (l, name) for l in LANGUAGES))
    text = b'\xff\xfe' + text.encode('utf-16-le')
    list_at = max(0x200, (0x88 + len(text) + 15) & ~15)
    # the file list: two files, then their SHA-1s (content.jam's first), then each file's entry
    # (each entry padded to 8 bytes; the u32 before the entries is the first entry's length)
    files = struct.pack('<III', 2, 0, 0x34) + _sha1(jam_data) + _sha1(image_data)
    files += struct.pack('<I', 0x28)
    files += struct.pack('<HHIIIH', 1, 16, len(image_data), 0, len(image_data), 1) + b'contentimage.xbx' + bytes(6)
    files += struct.pack('<HHIIIH', 1, 11, len(jam_data), 0, len(jam_data), 0) + b'content.jam' + bytes(3)
    m = bytearray(list_at + len(files))
    m[0x14:0x18] = b'XCSF'
    struct.pack_into('<IIIIIIiII', m, 0x18, 0x88, 1, 1, TITLE_ID, offering, TITLE_ID, -1, 0x88, len(text))
    m[0x3C:0x50] = _sha1(text)
    struct.pack_into('<II', m, 0x50, list_at, len(files))
    m[0x58:0x6C] = _sha1(files)
    m[0x88:0x88 + len(text)] = text
    m[list_at:] = files
    return bytes(m)


def icon(w, h, rgba):
    """contentimage.xbx from an image (scaled to 64x64)"""
    px = bytearray(0x4000)
    for i in range(4096):
        x = y = 0
        for b in range(6):
            x |= ((i >> (2 * b)) & 1) << b
            y |= ((i >> (2 * b + 1)) & 1) << b
        sx, sy = x * w // 64, y * h // 64
        q = (sy * w + sx) * 4
        r, g, b_, a = rgba[q:q + 4]
        px[i * 4:i * 4 + 4] = bytes((b_, g, r, a))
    return ICON_HEADER + b'\xad' * (0x800 - len(ICON_HEADER)) + bytes(px)


def _image(path):
    data = Path(path).read_bytes()
    return dds.read_png(data) if data[:4] == b'\x89PNG' else dds.read(data)


def _find(folder, name):
    return next((f for f in Path(folder).iterdir() if f.name.lower() == name.lower()), None)


def read_chp(path):
    txt = Path(path).read_text(encoding='latin-1')
    return {k: v for k, v in re.findall(r'^\s*(AssetName|Type|BaseType|Folder)\s+"([^"]*)"', txt, re.M)}


def new_costume(src, number, work):
    """copies costume folder src (e.g. .../KAYLIE0, with KAYLIE0.chp beside it) to work as <HUNTER><number>"""
    src, work = Path(src), Path(work)
    m = re.fullmatch(r'([A-Za-z]+)(\d)', src.name)
    if not m:
        raise SystemExit(f'{src.name}: expected a costume folder such as KAYLIE0')
    base, old, new = m.group(1).upper(), m.group(2), str(number)
    if not ('2' <= new <= '9'):
        raise SystemExit('costume numbers 2 to 9 (0 and 1 are the official packs)')
    chp = _find(src.parent, src.name + '.chp')
    if not chp:
        raise SystemExit(f'{src.name}.chp not found beside the folder')
    # the character select picture: the image the <HUNTER>NB files name (HGCSKay0)
    b_agi = _find(src, f'{base}{old}B.agi')
    select = re.findall(r'Image\s+"([^"]+)"', b_agi.read_text(encoding='latin-1')) if b_agi else []
    renames = [(base + old, base + new)] + [(s, s[:-1] + new) for s in select if s.endswith(old)]

    def rename(text):
        for a, b in renames:
            text = re.sub(re.escape(a), lambda mm: b.upper() if mm.group().isupper() else
                          b.lower() if mm.group().islower() else b, text, flags=re.I)
        return text
    dst = work / rename(src.name).upper()
    if dst.exists():
        raise SystemExit(f'{dst} already exists')
    dst.mkdir(parents=True)
    for f in sorted(src.iterdir()):
        out = dst / rename(f.name)
        if len(out.stem) > 8:
            raise SystemExit(f'{out.name}: names are at most 8 characters')
        if f.suffix.lower() in ('.agi', '.aua'):
            out.write_text(rename(f.read_text(encoding='latin-1')), encoding='latin-1', newline='')
        else:
            shutil.copyfile(f, out)
    (work / (dst.name + '.chp')).write_text(rename(chp.read_text(encoding='latin-1')), encoding='latin-1', newline='')
    print(f'{dst} and {dst.name}.chp: {len(list(dst.iterdir()))} files')


def pack(work, offering, name, out_root, icon_png=None):
    work, offering = Path(work), int(offering)
    chps = sorted(f for f in work.iterdir() if f.suffix.lower() == '.chp')
    if not chps:
        raise SystemExit(f'{work}: no .chp files')
    for c in chps:
        info = read_chp(c)
        folder = _find(work, info.get('Folder', ''))
        if not folder or not folder.is_dir():
            raise SystemExit(f'{c.name}: its folder "{info.get("Folder")}" is not in {work}')
        print(f'  {c.stem}: {info.get("Type")} {info.get("BaseType")}, {len(list(folder.iterdir()))} files')
    files = {}
    for f in sorted(work.rglob('*')):
        if f.is_file():
            files[f.relative_to(work).as_posix()] = f.read_bytes()
    jam_data = jam.build(files)
    if icon_png:
        img = icon(*_image(icon_png))
    else:  # the first costume's character select picture
        info = read_chp(chps[0])
        folder = _find(work, info['Folder'])
        pics = sorted(folder.glob('HGCS*.dds')) or sorted(folder.glob('*.dds'))
        img = icon(*_image(pics[0]))
    meta = content_meta(offering, name, jam_data, img)
    out = Path(out_root) / f'{TITLE_ID:08x}{offering:08X}'
    out.mkdir(parents=True, exist_ok=True)
    (out / 'content.jam').write_bytes(jam_data)
    (out / 'ContentMeta.xbx').write_bytes(meta)
    (out / 'contentimage.xbx').write_bytes(img)
    print(f'{out}: content.jam {len(jam_data)} bytes, {len(files)} files')


def main():
    a = sys.argv[1:]
    if not a:
        sys.exit(__doc__)
    if a[0] == 'extract':
        j = jam.Jam(Path(a[1]) / 'content.jam')
        out = Path(a[2])
        for path, ext, off, size in j.files():
            dest = out / (path + ('.' + ext.lower() if ext else ''))
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(j.read(off, size))
        print(f'{len(j.files())} files to {out}')
    elif a[0] == 'new-costume':
        new_costume(a[1], a[2], a[3])
    elif a[0] == 'textures':
        out = Path(a[2])
        out.mkdir(parents=True, exist_ok=True)
        for f in sorted(Path(a[1]).glob('*.dds')):
            w, h, px = dds.read(f.read_bytes())
            (out / (f.stem + '.png')).write_bytes(dds.png(w, h, px))
            print(f'{f.stem}.png  {w}x{h}')
    elif a[0] == 'texture':
        w, h, px = _image(a[1])
        target = Path(a[2])
        kind = dds.kind(target.read_bytes()) if target.exists() else 'DXT3'
        target.write_bytes(dds.write(w, h, px, kind if kind in ('DXT1', 'DXT3') else 'DXT3'))
        print(f'{target}: {w}x{h} {kind}')
    elif a[0] == 'pack':
        pack(a[1], a[2], a[3], a[4], a[5] if len(a) > 5 else None)
    else:
        sys.exit(__doc__)


if __name__ == '__main__':
    main()
