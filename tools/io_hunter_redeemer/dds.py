"""DDS textures (DXT1, DXT3, DXT5, 32-bit) to RGBA and PNG, in plain Python, so it also runs in Blender (no Pillow).
Only the first mip level is read."""
import struct
import zlib


def _565(c):
    r, g, b = (c >> 11) & 31, (c >> 5) & 63, c & 31
    return (r << 3 | r >> 2, g << 2 | g >> 4, b << 3 | b >> 2)


def _colors(c0, c1, four):
    a, b = _565(c0), _565(c1)
    if four:
        return [a + (255,), b + (255,),
                tuple((2 * x + y) // 3 for x, y in zip(a, b)) + (255,),
                tuple((x + 2 * y) // 3 for x, y in zip(a, b)) + (255,)]
    return [a + (255,), b + (255,), tuple((x + y) // 2 for x, y in zip(a, b)) + (255,), (0, 0, 0, 0)]


def read(data):
    """(width, height, bytearray of RGBA rows, top first)"""
    if data[:4] != b'DDS ':
        raise ValueError('not a DDS file')
    h, w = struct.unpack_from('<II', data, 12)
    pf_flags, fourcc, bits = struct.unpack_from('<I4sI', data, 80)
    o = 128
    out = bytearray(w * h * 4)
    if pf_flags & 4:  # compressed
        kind = fourcc.decode('latin-1')
        if kind not in ('DXT1', 'DXT3', 'DXT5'):
            raise ValueError(f'unsupported DDS format {kind}')
        bw, bh = max(1, (w + 3) // 4), max(1, (h + 3) // 4)
        for by in range(bh):
            for bx in range(bw):
                alpha = None
                if kind == 'DXT3':
                    a = int.from_bytes(data[o:o + 8], 'little')
                    alpha = [((a >> (4 * i)) & 15) * 17 for i in range(16)]
                    o += 8
                elif kind == 'DXT5':
                    a0, a1 = data[o], data[o + 1]
                    bits_a = int.from_bytes(data[o + 2:o + 8], 'little')
                    if a0 > a1:
                        pal = [a0, a1] + [((6 - i) * a0 + (i + 1) * a1) // 7 for i in range(6)]
                    else:
                        pal = [a0, a1] + [((4 - i) * a0 + (i + 1) * a1) // 5 for i in range(4)] + [0, 255]
                    alpha = [pal[(bits_a >> (3 * i)) & 7] for i in range(16)]
                    o += 8
                c0, c1, idx = struct.unpack_from('<HHI', data, o)
                o += 8
                pal = _colors(c0, c1, c0 > c1 or kind != 'DXT1')
                for i in range(16):
                    x, y = bx * 4 + (i & 3), by * 4 + (i >> 2)
                    if x >= w or y >= h:
                        continue
                    px = pal[(idx >> (2 * i)) & 3]
                    p = (y * w + x) * 4
                    out[p:p + 3] = bytes(px[:3])
                    out[p + 3] = alpha[i] if alpha is not None else px[3]
    elif bits == 32:
        rm, gm, bm, am = struct.unpack_from('<IIII', data, 92)
        def shift(m):
            return (m & -m).bit_length() - 1 if m else 0
        sh = [shift(m) for m in (rm, gm, bm, am)]
        for i in range(w * h):
            v = struct.unpack_from('<I', data, o + i * 4)[0]
            out[i * 4:i * 4 + 4] = bytes([(v & m) >> s if m else 255 for m, s in zip((rm, gm, bm, am), sh)])
    else:
        raise ValueError(f'unsupported DDS ({bits} bits)')
    return w, h, out


def png(w, h, rgba):
    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xFFFFFFFF)
    raw = b''.join(b'\0' + bytes(rgba[y * w * 4:(y + 1) * w * 4]) for y in range(h))
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0)) +
            chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))
