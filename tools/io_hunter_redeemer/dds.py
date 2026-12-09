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


def read_png(data):
    """(width, height, bytearray of RGBA rows) from an 8-bit PNG (grey, RGB, palette, with or without alpha)"""
    if data[:8] != b'\x89PNG\r\n\x1a\n':
        raise ValueError('not a PNG file')
    o, idat, pal, trns = 8, b'', None, None
    while o < len(data):
        n, t = struct.unpack_from('>I4s', data, o)
        body = data[o + 8:o + 8 + n]
        if t == b'IHDR':
            w, h, depth, ctype, _, _, interlace = struct.unpack('>IIBBBBB', body)
            if depth != 8 or interlace:
                raise ValueError('only 8-bit, non-interlaced PNGs')
        elif t == b'PLTE':
            pal = body
        elif t == b'tRNS':
            trns = body
        elif t == b'IDAT':
            idat += body
        o += 12 + n
    ch = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[ctype]
    raw = zlib.decompress(idat)
    stride = w * ch
    rows, prev, p = [], bytearray(stride), 0
    for _ in range(h):
        f, line = raw[p], bytearray(raw[p + 1:p + 1 + stride])
        p += 1 + stride
        for i in range(stride):
            a = line[i - ch] if i >= ch else 0
            b = prev[i]
            c = prev[i - ch] if i >= ch else 0
            if f == 1:
                line[i] = (line[i] + a) & 255
            elif f == 2:
                line[i] = (line[i] + b) & 255
            elif f == 3:
                line[i] = (line[i] + (a + b) // 2) & 255
            elif f == 4:
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(line)
        prev = line
    out = bytearray(w * h * 4)
    for y, line in enumerate(rows):
        for x in range(w):
            q = (y * w + x) * 4
            if ctype == 6:
                out[q:q + 4] = line[x * 4:x * 4 + 4]
            elif ctype == 2:
                out[q:q + 4] = line[x * 3:x * 3 + 3] + b'\xff'
            elif ctype == 0:
                out[q:q + 4] = bytes((line[x],) * 3) + b'\xff'
            elif ctype == 4:
                out[q:q + 4] = bytes((line[x * 2],) * 3) + bytes((line[x * 2 + 1],))
            else:
                i = line[x]
                out[q:q + 4] = pal[i * 3:i * 3 + 3] + bytes((trns[i] if trns and i < len(trns) else 255,))
    return w, h, out


def write(w, h, rgba, kind='DXT3'):
    """a DDS file the game reads: DXT1 or DXT3, one mip level, like the game's own textures"""
    import numpy as np
    if w % 4 or h % 4:
        raise ValueError('texture sides must be multiples of 4')
    px = np.frombuffer(bytes(rgba), np.uint8).reshape(h // 4, 4, w // 4, 4, 4).transpose(0, 2, 1, 3, 4)
    px = px.reshape(-1, 16, 4).astype(np.float64)
    col, alpha = px[:, :, :3], px[:, :, 3]
    # endpoints: the block's extremes along its main colour direction
    mean = col.mean(1, keepdims=True)
    d = col - mean
    cov = np.einsum('nki,nkj->nij', d, d)
    axis = np.ones((len(col), 3))
    for _ in range(8):
        axis = np.einsum('nij,nj->ni', cov, axis)
        axis /= np.linalg.norm(axis, axis=1, keepdims=True) + 1e-12
    proj = np.einsum('nki,ni->nk', d, axis)
    lo = col[np.arange(len(col)), proj.argmin(1)]
    hi = col[np.arange(len(col)), proj.argmax(1)]

    def to565(c):
        r, g, b = (np.clip(np.round(c[:, 0] * 31 / 255), 0, 31).astype(np.int64),
                   np.clip(np.round(c[:, 1] * 63 / 255), 0, 63).astype(np.int64),
                   np.clip(np.round(c[:, 2] * 31 / 255), 0, 31).astype(np.int64))
        return r << 11 | g << 5 | b

    def from565(v):
        r, g, b = (v >> 11) & 31, (v >> 5) & 63, v & 31
        return np.stack([r << 3 | r >> 2, g << 2 | g >> 4, b << 3 | b >> 2], 1).astype(np.float64)

    c0, c1 = to565(hi), to565(lo)
    swap = c0 < c1
    c0, c1 = np.where(swap, c1, c0), np.where(swap, c0, c1)
    a, b = from565(c0), from565(c1)
    pal = np.stack([a, b, (2 * a + b) // 3, (a + 2 * b) // 3], 1)  # (n, 4, 3)
    dist = ((col[:, :, None, :] - pal[:, None, :, :]) ** 2).sum(-1)  # (n, 16, 4)
    idx = dist.argmin(2).astype(np.int64)
    idx[c0 == c1] = 0
    shifts = np.arange(16, dtype=np.int64) * 2
    bits = (idx << shifts).sum(1)
    out = bytearray()
    flags, linear = 0x81007, (w // 4) * (h // 4) * (8 if kind == 'DXT1' else 16)
    out += b'DDS ' + struct.pack('<7I', 124, flags, h, w, linear, 0, 0) + b'\0' * 44
    # (0x100 where the bit count would be, as in the game's own files)
    out += struct.pack('<2I4s5I', 32, 4, kind.encode(), 0x100, 0, 0, 0, 0) + struct.pack('<5I', 0x1000, 0, 0, 0, 0)
    blocks = np.zeros((len(col), 8 if kind == 'DXT1' else 16), np.uint8)
    colour = np.stack([c0, c1, bits], 1)
    cb = np.zeros((len(col), 8), np.uint8)
    cb[:, 0], cb[:, 1], cb[:, 2], cb[:, 3] = c0 & 255, c0 >> 8, c1 & 255, c1 >> 8
    for k in range(4):
        cb[:, 4 + k] = (bits >> (8 * k)) & 255
    if kind == 'DXT1':
        blocks[:] = cb
    elif kind == 'DXT3':
        a4 = np.clip(np.round(alpha / 17), 0, 15).astype(np.int64)
        ab = (a4 << (np.arange(16, dtype=np.int64) * 4)).sum(1)
        for k in range(8):
            blocks[:, k] = (ab >> (8 * k)) & 255
        blocks[:, 8:] = cb
    else:
        raise ValueError(kind)
    del colour
    out += blocks.reshape(h // 4, w // 4, -1).tobytes()
    return bytes(out)


def kind(data):
    """'DXT1', 'DXT3', ... of a DDS file"""
    return data[84:88].decode('latin-1')
