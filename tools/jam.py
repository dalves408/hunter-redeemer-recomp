"""Reader for Hunter: The Reckoning - Redeemer's .jam archives (High Voltage's JAM2 format).

    python -I tools/jam.py list <file.jam>                 # every file: path, type, size, offset
    python -I tools/jam.py types <Media folder>            # file types across all archives, with counts
    python -I tools/jam.py extract <file.jam> <out dir>    # every file, under its folder path

Layout (little endian), worked out from the archives:
  0x00  "JAM2", a stamp, u32 size of the header (where file data starts), the archive's name (16 bytes)
  0x1C  u16 name count, u16 extension count
  0x20  names, 8 characters each (zero padded); then extensions, 4 characters each ("" first, then ADR AGD ...)
  then  u16 root folder count, u16 root file count, and the directory tree: a directory entry is u32 (name index | subfolders << 12 |
        files << 21) and u32 offset of its children, which are its subfolder entries then its file entries; a file
        entry is u16 name index, u16 extension index, u32 offset
  file  u32 size, u32 size, 24 bytes FF 2D 42 39 71 88 (as u32s), then the data
"""
import struct
import sys
from collections import Counter
from pathlib import Path

FILE_HEADER = 32  # size, size, 6 marker u32s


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
    else:
        sys.exit(__doc__)


if __name__ == '__main__':
    main()
