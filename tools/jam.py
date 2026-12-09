"""Hunter: The Reckoning - Redeemer's .jam archives (High Voltage's JAM2 format): read and write.

    python -I tools/jam.py list <file.jam>                 # every file: path, type, size, offset
    python -I tools/jam.py types <Media folder>            # file types across all archives, with counts
    python -I tools/jam.py extract <file.jam> <out dir>    # every file, under its folder path
    python -I tools/jam.py build <folder> <file.jam>       # an archive of every file under folder

Layout (little endian), worked out from the archives:
  0x00  "JAM2", a stamp, u32 size of the header (where file data starts), the archive's name (16 bytes)
  0x1C  u16 name count, u16 extension count
  0x20  names, 8 characters each (zero padded); then extensions, 4 characters each ("" first, then ADR AGD ...)
  then  u16 root folder count, u16 root file count, and the directory tree: a directory entry is u32 (name index | subfolders << 12 |
        files << 21) and u32 offset of its children, which are its subfolder entries then its file entries; a file
        entry is u16 name index, u16 extension index, u32 offset
  file  u32 size, u32 size, 24 bytes FF 2D 42 39 71 88 (as u32s), then the data
The names (8 characters at most, upper case) are sorted and include an unused "ROOT"; the extensions are sorted. The
tree lists each folder's subfolders, then its files, by name; the folders' child lists follow the root's in breadth-
first order, and the header ends with them. The files' data follow in the same breadth-first order (the root's files
first), each on a 16-byte boundary, the gap filled with the start of the marker. build() rebuilds the game's archives
byte for byte.
"""
import struct
import sys
from collections import Counter
from pathlib import Path

FILE_HEADER = 32  # size, size, 6 marker u32s
MARKER = struct.pack('<6I', 0xFF, 0x2D, 0x42, 0x39, 0x71, 0x88)


class Jam:
    def __init__(self, path):
        self.path = Path(path)
        self.data = self.path.read_bytes()
        d = self.data
        if d[:4] != b'JAM2':
            raise ValueError(f'{path}: not a JAM2 archive')
        self.header_end = struct.unpack_from('<I', d, 8)[0]
        n_names, n_exts = struct.unpack_from('<HH', d, 0x1C)
        self.names = [d[0x20 + i * 8:0x28 + i * 8].split(b'\0')[0].decode('latin-1') for i in range(n_names)]
        eo = 0x20 + n_names * 8
        self.exts = [d[eo + i * 4:eo + i * 4 + 4].split(b'\0')[0].decode('latin-1') for i in range(n_exts)]
        self.tree_at = eo + n_exts * 4

    def files(self):
        """(path, extension, offset of the data, size) for every file."""
        d = self.data
        out = []
        root_dirs, root_files = struct.unpack_from('<HH', d, self.tree_at)

        def walk(entry, at, prefix, depth):
            if depth > 32:
                raise ValueError(f'{self.path}: directory tree too deep')
            name = entry & 0xFFF
            subs = (entry >> 12) & 0x1FF
            nfiles = entry >> 21
            here = prefix + [self.names[name]] if prefix is not None else []  # the root has no name
            for i in range(subs):
                e, off = struct.unpack_from('<II', d, at + i * 8)
                walk(e, off, here, depth + 1)
            for i in range(nfiles):
                n, x, off = struct.unpack_from('<HHI', d, at + (subs + i) * 8)
                size, size2 = struct.unpack_from('<II', d, off)
                if size != size2:
                    raise ValueError(f'{self.path}: file at 0x{off:X} has sizes {size} and {size2}')
                out.append(('/'.join(here + [self.names[n]]), self.exts[x], off + FILE_HEADER, size))

        # the root: its folders and files are listed right after the counts
        walk(root_dirs << 12 | root_files << 21, self.tree_at + 4, None, 0)
        return out

    def read(self, offset, size):
        return self.data[offset:offset + size]


def build(files, name='test', stamp=0x3F5BF79F):
    """A JAM2 archive of files ({'FOLDER/NAME.EXT': bytes}, any depth, root files too) as bytes."""
    root = {'dirs': {}, 'files': []}
    for path, data in files.items():
        *dirs, fn = path.replace('\\', '/').upper().split('/')
        stem, _, ext = fn.partition('.')
        if len(stem) > 8 or len(ext) > 4 or any(len(x) > 8 for x in dirs):
            raise ValueError(f'{path}: names are at most 8 characters, extensions 4')
        node = root
        for d in dirs:
            node = node['dirs'].setdefault(d, {'dirs': {}, 'files': []})
        node['files'].append((stem, ext, bytes(data)))
    names, exts = {'ROOT'}, {''}

    def collect(n):
        for k, c in n['dirs'].items():
            names.add(k)
            collect(c)
        for st, e, _ in n['files']:
            names.add(st)
            exts.add(e)
    collect(root)
    names, exts = sorted(names), sorted(exts)
    if len(names) > 0xFFF:
        raise ValueError('too many names for one archive')
    ni = {n: i for i, n in enumerate(names)}
    ei = {e: i for i, e in enumerate(exts)}

    def kids(n):
        return sorted(n['dirs'].items()), sorted(n['files'], key=lambda f: (f[0], f[1]))
    tree_at = 0x20 + len(names) * 8 + len(exts) * 4
    rd, rf = kids(root)
    at = tree_at + 4 + 8 * (len(rd) + len(rf))
    block, queue = {}, [c for _, c in rd]
    while queue:
        c = queue.pop(0)
        d_, f_ = kids(c)
        block[id(c)] = at
        at += 8 * (len(d_) + len(f_))
        queue += [cc for _, cc in d_]
    header_end = at
    order, queue = [], [root]
    while queue:
        n = queue.pop(0)
        d_, f_ = kids(n)
        order += f_
        queue += [c for _, c in d_]
    if not order:
        raise ValueError('no files')
    where, pos = {}, (header_end + 15) & ~15
    for f in order:
        where[id(f)] = pos
        pos = (pos + FILE_HEADER + len(f[2]) + 15) & ~15
    last = order[-1]
    buf = bytearray(where[id(last)] + FILE_HEADER + len(last[2]))
    buf[0:4] = b'JAM2'
    struct.pack_into('<II', buf, 4, stamp, header_end)
    buf[0x0C:0x1C] = name.encode('latin-1')[:16].ljust(16, bytes(1))
    struct.pack_into('<HH', buf, 0x1C, len(names), len(exts))
    for i, n in enumerate(names):
        buf[0x20 + i * 8:0x28 + i * 8] = n.encode('latin-1').ljust(8, bytes(1))
    eo = 0x20 + len(names) * 8
    for i, e in enumerate(exts):
        buf[eo + i * 4:eo + i * 4 + 4] = e.encode('latin-1').ljust(4, bytes(1))
    struct.pack_into('<HH', buf, tree_at, len(rd), len(rf))

    def entries(n, at):
        d_, f_ = kids(n)
        for k, c in d_:
            dd, ff = kids(c)
            if len(dd) > 0x1FF or len(ff) > 0x7FF:
                raise ValueError(f'{k}: too many entries in one folder')
            struct.pack_into('<II', buf, at, ni[k] | len(dd) << 12 | len(ff) << 21, block[id(c)])
            at += 8
        for f in f_:
            struct.pack_into('<HHI', buf, at, ni[f[0]], ei[f[1]], where[id(f)])
            at += 8
        for _, c in d_:
            entries(c, block[id(c)])
    entries(root, tree_at + 4)
    prev = header_end
    for f in order:
        p = where[id(f)]
        buf[prev:p] = MARKER[:p - prev]
        struct.pack_into('<II', buf, p, len(f[2]), len(f[2]))
        buf[p + 8:p + FILE_HEADER] = MARKER
        buf[p + FILE_HEADER:p + FILE_HEADER + len(f[2])] = f[2]
        prev = p + FILE_HEADER + len(f[2])
    return bytes(buf)


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    cmd = sys.argv[1]
    if cmd == 'list':
        for path, ext, off, size in Jam(sys.argv[2]).files():
            print(f'{path}.{ext}\t{size}\t0x{off:X}')
    elif cmd == 'types':
        c = Counter()
        for p in sorted(Path(sys.argv[2]).rglob('*.jam')):
            for _, ext, _, _ in Jam(p).files():
                c[ext] += 1
        for ext, n in c.most_common():
            print(f'{ext or "(none)"}\t{n}')
    elif cmd == 'extract':
        j = Jam(sys.argv[2])
        out = Path(sys.argv[3])
        for path, ext, off, size in j.files():
            dest = out / (path + ('.' + ext.lower() if ext else ''))
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(j.read(off, size))
        print(f'{len(j.files())} files to {out}')
    elif cmd == 'build':
        src = Path(sys.argv[2])
        files = {f.relative_to(src).as_posix(): f.read_bytes() for f in sorted(src.rglob('*')) if f.is_file()}
        Path(sys.argv[3]).write_bytes(build(files))
        print(f'{len(files)} files to {sys.argv[3]}')
    else:
        sys.exit(__doc__)


if __name__ == '__main__':
    main()
