"""A Redeemer mesh (.xgg) with its skeleton (.akc), materials (.agm) and textures (.dds) as one glTF binary (.glb).

The game's space is Z up (a hunter faces +X); glTF's is Y up, so (x, y, z) is written as (x, z, -y). Blender's glTF
import turns it back, so in Blender the model sits exactly as it does in the game's files.
"""
import json
import math
import struct
from pathlib import Path

from . import akc, dds
from .xgg import Xgg


# --- 4x4 matrices as lists of rows, column-vector convention (p' = M p) -----------------------------------------------
def _mul(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(4)) for j in range(4)] for i in range(4)]


def _transpose(a):
    return [list(r) for r in zip(*a)]


def _inverse(m):
    a = [list(r) + [1.0 if i == j else 0.0 for j in range(4)] for i, r in enumerate(m)]
    for c in range(4):
        p = max(range(c, 4), key=lambda r: abs(a[r][c]))
        a[c], a[p] = a[p], a[c]
        d = a[c][c]
        a[c] = [v / d for v in a[c]]
        for r in range(4):
            if r != c and a[r][c]:
                f = a[r][c]
                a[r] = [x - f * y for x, y in zip(a[r], a[c])]
    return [r[4:] for r in a]


# Z up (game) -> Y up (glTF): (x, y, z) -> (x, z, -y)
_C = [[1, 0, 0, 0], [0, 0, 1, 0], [0, -1, 0, 0], [0, 0, 0, 1]]
_CI = _transpose(_C)


def _conv(m):
    return _mul(_mul(_C, m), _CI)


def _p(v):
    return (v[0], v[2], -v[1])


def _colmajor(m):
    return [m[r][c] for c in range(4) for r in range(4)]


def _find(folder, name, exts):
    """a file in folder named name.<ext>, any case"""
    want = {(name + e).lower() for e in exts}
    for f in Path(folder).iterdir():
        if f.name.lower() in want:
            return f
    return None


class _Buf:
    def __init__(self):
        self.data = bytearray()
        self.views = []
        self.accessors = []

    def add(self, raw, target=None):
        while len(self.data) % 4:
            self.data.append(0)
        v = {'buffer': 0, 'byteOffset': len(self.data), 'byteLength': len(raw)}
        if target:
            v['target'] = target
        self.data += raw
        self.views.append(v)
        return len(self.views) - 1

    def accessor(self, fmt, ctype, typ, values, target=None, minmax=False, normalized=False):
        n = len(typ.replace('VEC', '')) and {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3, 'VEC4': 4, 'MAT4': 16}[typ]
        flat = [c for v in values for c in (v if n > 1 else (v,))]
        a = {'bufferView': self.add(struct.pack(f'<{len(flat)}{fmt}', *flat), target), 'componentType': ctype,
             'count': len(values), 'type': typ}
        if normalized:
            a['normalized'] = True
        if minmax:
            a['min'] = [min(v[i] for v in values) for i in range(n)]
            a['max'] = [max(v[i] for v in values) for i in range(n)]
        self.accessors.append(a)
        return len(self.accessors) - 1


def convert(xgg_path, out_path=None, texture_dirs=()):
    """Writes <xgg>.glb (or out_path); returns its path and a list of notes (what was missing)."""
    xgg_path = Path(xgg_path)
    folder = xgg_path.parent
    stem = xgg_path.stem
    notes = []
    x = Xgg.load(xgg_path)
    if not any(p.indices for p in x.parts):
        raise ValueError(f'{xgg_path.name}: this mesh keeps its triangles in another file (not read yet)')
    skel_file = _find(folder, stem, ('.akc',))
    bones = akc.read_skeleton(skel_file) if skel_file else []
    if not bones and any(p.bones for p in x.parts):
        notes.append('no skeleton (.akc) beside the mesh: imported without bones')
    agm = _find(folder, stem, ('.agm',))
    mats = akc.read_materials(agm) if agm else {}

    buf = _Buf()
    gl = {'asset': {'version': '2.0', 'generator': 'Hunter Redeemer recomp tools/io_hunter_redeemer'},
          'scene': 0, 'scenes': [{'nodes': []}], 'nodes': [], 'meshes': [], 'materials': [], 'textures': [],
          'images': [], 'samplers': [{'magFilter': 9729, 'minFilter': 9987, 'wrapS': 10497, 'wrapT': 10497}]}

    # textures and materials, one per material name the mesh uses
    image_of = {}

    def image(tex):
        if tex in image_of:
            return image_of[tex]
        f = _find(folder, tex, ('.dds',))
        for d in texture_dirs:
            f = f or _find(d, tex, ('.dds', '.png'))
        if not f:
            notes.append(f'texture {tex} not found')
            image_of[tex] = None
            return None
        if f.suffix.lower() == '.png':
            raw = f.read_bytes()
        else:
            w, h, rgba = dds.read(f.read_bytes())
            raw = dds.png(w, h, rgba)
        gl['images'].append({'bufferView': buf.add(raw), 'mimeType': 'image/png', 'name': tex})
        gl['textures'].append({'sampler': 0, 'source': len(gl['images']) - 1})
        image_of[tex] = len(gl['textures']) - 1
        return image_of[tex]

    for mi, name in enumerate(x.materials):
        m = mats.get(name, {})
        mat = {'name': name or f'#{mi}', 'pbrMetallicRoughness': {'metallicFactor': 0.0, 'roughnessFactor': 0.8}}
        if m.get('texture'):
            t = image(m['texture'])
            if t is not None:
                mat['pbrMetallicRoughness']['baseColorTexture'] = {'index': t}
        # the body's alpha is where the shine goes, not see-through
        mat['alphaMode'] = m.get('blend', 'OPAQUE')
        if mat['alphaMode'] == 'MASK':
            mat['alphaCutoff'] = 0.5
        mat['extras'] = {'hr_texture': m.get('texture'), 'hr_alpha': 'shine mask' if mat['alphaMode'] == 'OPAQUE' else 'alpha'}
        gl['materials'].append(mat)

    # the vertices of each material's parts, with their bones
    skinned = bool(bones)
    prims = []
    for mi in range(max(len(x.materials), 1)):
        pos, nrm, uv, jnt, wgt, idx = [], [], [], [], [], []
        for part in x.parts:
            if part.material != mi or not part.indices:
                continue
            vb = x.vbs[part.vb]
            base = len(pos)
            for k in range(part.vertex_count):
                v = part.first_vertex + k
                pos.append(_p(vb.positions[v]))
                n = _p(vb.normals[v])
                ln = math.sqrt(sum(c * c for c in n)) or 1.0
                nrm.append(tuple(c / ln for c in n))
                uv.append(vb.uvs[v])
                if skinned:
                    ws = vb.weight_values[v][:len(part.bones)] if part.bones else []
                    js = [b - 1 for b in part.bones[:len(ws)]]  # the parts count the skeleton's bones from 1
                    if not js:
                        js, ws = [0], [1.0]
                    s = sum(ws) or 1.0
                    ws = [w / s for w in ws]
                    while len(js) < 4:
                        js.append(0)
                        ws.append(0.0)
                    jnt.append(tuple(min(j, len(bones) - 1) for j in js[:4]))
                    wgt.append(tuple(ws[:4]))
            idx += [base + i for i in part.indices]
        if not idx:
            continue
        attrs = {'POSITION': buf.accessor('f', 5126, 'VEC3', pos, 34962, minmax=True),
                 'NORMAL': buf.accessor('f', 5126, 'VEC3', nrm, 34962),
                 'TEXCOORD_0': buf.accessor('f', 5126, 'VEC2', uv, 34962)}
        if skinned:
            attrs['JOINTS_0'] = buf.accessor('B', 5121, 'VEC4', jnt, 34962)
            attrs['WEIGHTS_0'] = buf.accessor('f', 5126, 'VEC4', wgt, 34962)
        p = {'attributes': attrs, 'indices': buf.accessor('I' if len(pos) > 65535 else 'H',
                                                         5125 if len(pos) > 65535 else 5123, 'SCALAR', idx, 34963),
             'mode': 4}
        if mi < len(x.materials):
            p['material'] = mi
        prims.append(p)
    gl['meshes'].append({'name': x.object_name or stem, 'primitives': prims})
    mesh_node = {'name': x.object_name or stem, 'mesh': 0}

    if skinned:
        # bind pose: the inverse of each bone's LocalDrawingTransform (row-vector, so transposed for column vectors)
        ibm = [_conv(_transpose(b['inverse_bind'])) for b in bones]
        bind = [_inverse(m) for m in ibm]
        first = len(gl['nodes']) + 1  # the mesh node goes first
        joint_nodes = []
        for i, b in enumerate(bones):
            local = bind[i] if b['parent'] < 0 else _mul(_inverse(bind[b['parent']]), bind[i])
            joint_nodes.append({'name': b['name'], 'matrix': _colmajor(local)})
        for i, b in enumerate(bones):
            if b['parent'] >= 0:
                joint_nodes[b['parent']].setdefault('children', []).append(first + i)
        roots = [first + i for i, b in enumerate(bones) if b['parent'] < 0]
        gl['nodes'].append(mesh_node)
        gl['nodes'] += joint_nodes
        mesh_node['skin'] = 0
        gl['skins'] = [{'name': stem, 'joints': list(range(first, first + len(bones))),
                        'skeleton': roots[0],
                        'inverseBindMatrices': buf.accessor('f', 5126, 'MAT4', [_colmajor(m) for m in ibm])}]
        armature = {'name': stem + '_armature', 'children': roots + [0]}
        gl['nodes'].append(armature)
        gl['scenes'][0]['nodes'] = [len(gl['nodes']) - 1]
    else:
        gl['nodes'].append(mesh_node)
        gl['scenes'][0]['nodes'] = [0]

    for k in ('textures', 'images', 'materials'):
        if not gl[k]:
            del gl[k]
    if 'textures' not in gl:
        del gl['samplers']
    gl['bufferViews'] = buf.views
    gl['accessors'] = buf.accessors
    gl['buffers'] = [{'byteLength': len(buf.data)}]
    js = json.dumps(gl, separators=(',', ':')).encode()
    js += b' ' * (-len(js) % 4)
    bin_ = bytes(buf.data) + b'\0' * (-len(buf.data) % 4)
    glb = (struct.pack('<III', 0x46546C67, 2, 12 + 8 + len(js) + 8 + len(bin_)) +
           struct.pack('<II', len(js), 0x4E4F534A) + js + struct.pack('<II', len(bin_), 0x004E4942) + bin_)
    out = Path(out_path) if out_path else xgg_path.with_suffix('.glb')
    out.write_bytes(glb)
    return out, notes
