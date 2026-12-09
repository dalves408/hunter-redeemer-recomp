"""Reader for Hunter: The Reckoning - Redeemer's .xgg meshes (High Voltage's "HVSIXGG" geometry, version 2.11).

    python -I tools/xgg.py info <file.xgg>            # parts, vertex buffers, materials
    python -I tools/xgg.py obj <file.xgg> <out.obj>   # the mesh as it is stored, for a quick look

Layout (little endian), worked out from the hunters' meshes:

  0x00  "HVSIXGG\\0", u16 2, u16 11, u32 file size, u32 0x4BD900, u32 0x400
  0x18  u32 size of section 1 (the descriptions), 0
  0x20  u32 objects (1), u32 bytes of material names, u32 vertex buffers, u32 vertex buffer table (in section 1)
  0x30  u32 index buffers (0 or 1), u32 index buffer description (in section 1), 0, u32 end of section 1's tables
  0x40  u32 size of section 2 ... 0x54 u32 index data (in section 2), u32 size of section 2, u32 size of section 3
  0x68  section 1: material names (16 bytes each); the object: u32 parts, 0, u32 materials, a 12-byte name; then
        each part (0x2C bytes): u32 vertex buffer, 0, -1, u32 first vertex, u32 first index, u32 index count,
        u16 1 (triangle list), u16 vertex count, u16 0x11, u16 material, u16 triangles, u16 bones,
        u8 bones[4] (the skeleton's, counted from 1), 0;
        then the vertex buffer table: 0, and per buffer (0x3C bytes): u32 vertices, u32 flags, u32 weights per
        vertex, u32 format, 1, 0x1D, 0, u32, float[3] (a centre), u32 its index, 0, u32 stride, u32
  section 2: per vertex buffer 0x20 bytes then two 4x4 matrices (row vectors, D3D style): the position's (a short
        times the scale plus the offset) and the texture coordinate's; then the index data: 12 bytes, then u16
        indices (triangle lists), each part's counted from its first vertex
  section 3: the vertex buffers one after another, each starting on 4 bytes. A vertex: short[3] position,
        then (skinned) one byte per weight, u32 normal (Xbox NORMPACKED3: 11, 11, 10 bits), short[2] texture
        coordinate. With n weights the part's bones 0..n-1 take those weights and bone n takes what is left.
"""
import struct
import sys
from dataclasses import dataclass, field
from pathlib import Path


@dataclass
class Part:
    vb: int
    first_vertex: int
    first_index: int
    index_count: int
    vertex_count: int
    material: int
    bones: list
    indices: list = field(default_factory=list)  # from the part's first vertex


@dataclass
class VertexBuffer:
    count: int
    flags: int
    weights: int
    format: int
    stride: int
    pos_scale: tuple = (1, 1, 1)
    pos_offset: tuple = (0, 0, 0)
    uv_scale: tuple = (1, 1)
    uv_offset: tuple = (0, 0)
    positions: list = field(default_factory=list)
    normals: list = field(default_factory=list)
    uvs: list = field(default_factory=list)
    weight_values: list = field(default_factory=list)  # per vertex: weights for the part's bones 0..n


def unpack_normal(v):
    x, y, z = v & 0x7FF, (v >> 11) & 0x7FF, (v >> 22) & 0x3FF
    if x & 0x400:
        x -= 0x800
    if y & 0x400:
        y -= 0x800
    if z & 0x200:
        z -= 0x400
    return (x / 1023.0, y / 1023.0, z / 511.0)


class Xgg:
    def __init__(self, data, name=''):
        d = self.data = data
        self.name = name
        if d[:8] != b'HVSIXGG\0':
            raise ValueError(f'{name}: not an HVSIXGG mesh')
        (self.size, _, _, s1_size, _, objects, names_bytes, n_vb, vb_table, n_ib, ib_desc) = struct.unpack_from('<11I', d, 0x0C)
        ib_data = struct.unpack_from('<I', d, 0x54)[0]
        s2_size, s3_size = struct.unpack_from('<II', d, 0x58)
        s1, s2 = 0x68, 0x68 + s1_size
        s3 = s2 + s2_size
        self.materials = [d[s1 + i * 16:s1 + i * 16 + 16].split(b'\0')[0].decode('latin-1')
                          for i in range(names_bytes // 16)]
        o = s1 + names_bytes
        n_parts, _, self.n_materials = struct.unpack_from('<III', d, o)
        self.object_name = d[o + 12:o + 24].split(b'\0')[0].decode('latin-1')
        o += 24
        self.parts = []
        for _ in range(n_parts):
            vb, _, m1, first_v, first_i, n_i, prim, n_v, _, mat, _, n_b = struct.unpack_from('<IIiIIIHHHHHH', d, o)
            if m1 != -1 or prim != 1 or vb >= n_vb:
                raise ValueError(f'{name}: unexpected part at {o:#x}')
            self.parts.append(Part(vb, first_v, first_i, n_i, n_v, mat, list(d[o + 36:o + 36 + n_b])))
            o += 0x2C
        self.vbs = []
        for i in range(n_vb):
            r = struct.unpack_from('<IIII', d, s1 + vb_table + 4 + i * 0x3C)
            stride = struct.unpack_from('<I', d, s1 + vb_table + 4 + i * 0x3C + 0x34)[0]
            self.vbs.append(VertexBuffer(r[0], r[1], r[2], r[3], stride))
        # section 2: the matrices, then the indices
        for i, vb in enumerate(self.vbs):
            m = s2 + i * 0xA0 + 0x20
            p = struct.unpack_from('<16f', d, m)
            t = struct.unpack_from('<16f', d, m + 0x40)
            vb.pos_scale, vb.pos_offset = (p[0], p[5], p[10]), (p[12], p[13], p[14])
            vb.uv_scale, vb.uv_offset = (t[0], t[5]), (t[12], t[13])
        if n_ib:
            ib = s2 + ib_data + 12
            for part in self.parts:
                part.indices = list(struct.unpack_from(f'<{part.index_count}H', d, ib + part.first_index * 2))
        # section 3: the vertices
        o = s3
        for vb in self.vbs:
            o = (o + 3) & ~3
            for k in range(vb.count):
                v = o + k * vb.stride
                x, y, z = struct.unpack_from('<3h', d, v)
                vb.positions.append(tuple(c * s + f for c, s, f in zip((x, y, z), vb.pos_scale, vb.pos_offset)))
                w = list(d[v + 6:v + 6 + vb.weights])
                n = v + 6 + vb.weights
                vb.normals.append(unpack_normal(struct.unpack_from('<I', d, n)[0]))
                u, t = struct.unpack_from('<2h', d, n + 4)
                vb.uvs.append((u * vb.uv_scale[0] + vb.uv_offset[0], t * vb.uv_scale[1] + vb.uv_offset[1]))
                ws = [c / 255.0 for c in w]
                vb.weight_values.append(ws + [max(0.0, 1.0 - sum(ws))])
            o += vb.count * vb.stride

    @classmethod
    def load(cls, path):
        return cls(Path(path).read_bytes(), str(path))

    def triangles(self):
        """(part, (vb vertex index a, b, c)) for every triangle."""
        for part in self.parts:
            ix = part.indices
            for t in range(0, len(ix) - 2, 3):
                yield part, tuple(part.first_vertex + ix[t + k] for k in range(3))


def write_obj(x, out):
    lines = [f'# {x.name}']
    base = []
    n = 0
    for vb in x.vbs:
        base.append(n)
        for p, nm, uv in zip(vb.positions, vb.normals, vb.uvs):
            lines.append('v %.6f %.6f %.6f' % p)
            lines.append('vn %.5f %.5f %.5f' % nm)
            lines.append('vt %.6f %.6f' % (uv[0], 1 - uv[1]))
        n += vb.count
    for i, part in enumerate(x.parts):
        lines.append(f'g part{i}_{x.materials[part.material] if part.material < len(x.materials) else part.material}')
        for t in range(0, len(part.indices) - 2, 3):
            f = [base[part.vb] + part.first_vertex + part.indices[t + k] + 1 for k in range(3)]
            lines.append('f ' + ' '.join(f'{a}/{a}/{a}' for a in f))
    Path(out).write_text('\n'.join(lines) + '\n')


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        sys.exit(1)
    x = Xgg.load(sys.argv[2])
    if sys.argv[1] == 'info':
        print(f'{x.object_name}: {len(x.parts)} parts, materials {x.materials}')
        for i, vb in enumerate(x.vbs):
            print(f'  vb {i}: {vb.count} vertices, {vb.weights} weights, stride {vb.stride}, '
                  f'pos x{vb.pos_scale[0]:.3g}+{vb.pos_offset[0]:.3g}')
        for i, p in enumerate(x.parts):
            print(f'  part {i}: vb {p.vb} vertices {p.first_vertex}+{p.vertex_count} '
                  f'{p.index_count // 3} triangles, material {p.material}, bones {p.bones}')
    elif sys.argv[1] == 'obj':
        write_obj(x, sys.argv[3])


if __name__ == '__main__':
    main()
