"""A glTF binary (.glb, e.g. from Blender) back to a Redeemer mesh (.xgg), for the game.

The mesh replaces an existing one (the template): it keeps the template's skeleton (.akc beside it, unchanged, since
the animations are made for it) and its material names (.agm). In the glTF, the skin's joints are matched to the
skeleton's bones by name and each primitive's material to the template's materials by name; that is how the importer
(gltf.py) names them, so a model imported from the game and edited exports back as long as the bone and material
names stay.

What the game needs, and what this does to get there:
  - at most 4 bones per vertex: the strongest 4 are kept and the weights scaled back to 1;
  - parts of at most 4 bones: each material's triangles are grouped into parts whose vertices use at most 4 bones
    together (a triangle needing more keeps its 4 strongest), vertices shared between parts are copied;
  - a vertex buffer per bone count (a part with n bones goes in a buffer storing n - 1 weights, as in the game's
    files), each under 65536 vertices;
  - positions and texture coordinates as 16-bit numbers scaled to each buffer's range, normals packed in 32 bits.
The vertices are taken as the file's joints place them (joint world x inverse bind matrix): the mesh as it stands in
Blender's rest pose. Leave the armature's rest pose as imported: the game animates the vertices from its own skeleton.
"""
import json
import math
import re
import struct
from pathlib import Path

from . import akc
from .xgg import Part, VertexBuffer, Xgg, write

_COMP = {5120: 'b', 5121: 'B', 5122: 'h', 5123: 'H', 5125: 'I', 5126: 'f'}
_N = {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3, 'VEC4': 4, 'MAT4': 16}


def read_glb(path):
    d = Path(path).read_bytes()
    if d[:4] != b'glTF':
        raise ValueError(f'{path}: not a glTF binary (.glb)')
    n = struct.unpack_from('<I', d, 12)[0]
    gl = json.loads(d[20:20 + n])
    binary = d[20 + n + 8:] if len(d) > 20 + n else b''

    def accessor(i):
        a = gl['accessors'][i]
        v = gl['bufferViews'][a['bufferView']]
        fmt, k = _COMP[a['componentType']], _N[a['type']]
        size = struct.calcsize(fmt)
        stride = v.get('byteStride', size * k)
        base = v.get('byteOffset', 0) + a.get('byteOffset', 0)
        out = []
        for e in range(a['count']):
            vals = struct.unpack_from(f'<{k}{fmt}', binary, base + e * stride)
            if a.get('normalized'):
                top = {'B': 255, 'H': 65535, 'b': 127, 'h': 32767}[fmt]
                vals = tuple(max(x / top, -1.0) for x in vals)
            out.append(vals if k > 1 else vals[0])
        return out
    return gl, accessor


def _mat(cm):
    """a column-major glTF matrix as rows"""
    return [[cm[c * 4 + r] for c in range(4)] for r in range(4)]


def _mul(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(4)) for j in range(4)] for i in range(4)]


def _apply(m, v, w=1.0):
    return [m[i][0] * v[0] + m[i][1] * v[1] + m[i][2] * v[2] + m[i][3] * w for i in range(3)]


def _quant(values, dims):
    """(scale, offset, shorts) the game's way: one scale for all dims, the range's ends at -16383 and 16384"""
    lo = min(v[i] for v in values for i in range(dims))
    hi = max(v[i] for v in values for i in range(dims))
    s = (hi - lo) / 32767 if hi > lo else 1.0 / 32767
    o = lo + 16383 * s
    return s, o, [tuple(max(-32768, min(32767, round((v[i] - o) / s))) for i in range(dims)) for v in values]


def _pack_normal(n):
    ln = math.sqrt(sum(c * c for c in n)) or 1.0
    x, y, z = (c / ln for c in n)
    xi = max(-1023, min(1023, round(x * 1023))) & 0x7FF
    yi = max(-1023, min(1023, round(y * 1023))) & 0x7FF
    zi = max(-511, min(511, round(z * 511))) & 0x3FF
    return xi | yi << 11 | zi << 22


def convert(glb_path, template_xgg, out_path=None):
    """Writes the .xgg (out_path, or the template's path) from a glb; returns (path, notes)."""
    template_xgg = Path(template_xgg)
    tpl = Xgg.load(template_xgg)
    folder = template_xgg.parent
    stem = Path(template_xgg.name[:-4] if template_xgg.name.lower().endswith('.bak') else template_xgg.name).stem
    skel_file = next((f for f in folder.iterdir() if f.name.lower() == stem.lower() + '.akc'), None)
    bones = akc.read_skeleton(skel_file) if skel_file else []
    notes = []
    gl, acc = read_glb(glb_path)
    nodes = gl.get('nodes', [])

    bone_index = {b['name']: i for i, b in enumerate(bones)}

    # each node's place in the scene (Blender gives its bones its own orientations, so the vertices are taken where
    # the file's own joints put them: joint world x inverse bind matrix, the mesh as it stands in the file)
    parent = {c: i for i, n in enumerate(nodes) for c in n.get('children', [])}
    world_cache = {}

    def local(n):
        if 'matrix' in n:
            return _mat(n['matrix'])
        tx, ty, tz = n.get('translation', (0, 0, 0))
        qx, qy, qz, qw = n.get('rotation', (0, 0, 0, 1))
        sx, sy, sz = n.get('scale', (1, 1, 1))
        r = [[1 - 2 * (qy * qy + qz * qz), 2 * (qx * qy - qz * qw), 2 * (qx * qz + qy * qw)],
             [2 * (qx * qy + qz * qw), 1 - 2 * (qx * qx + qz * qz), 2 * (qy * qz - qx * qw)],
             [2 * (qx * qz - qy * qw), 2 * (qy * qz + qx * qw), 1 - 2 * (qx * qx + qy * qy)]]
        return [[r[0][0] * sx, r[0][1] * sy, r[0][2] * sz, tx], [r[1][0] * sx, r[1][1] * sy, r[1][2] * sz, ty],
                [r[2][0] * sx, r[2][1] * sy, r[2][2] * sz, tz], [0, 0, 0, 1]]

    def world(i):
        if i not in world_cache:
            m = local(nodes[i])
            world_cache[i] = _mul(world(parent[i]), m) if i in parent else m
        return world_cache[i]

    mesh_nodes = [n for n in nodes if 'mesh' in n]
    if not mesh_nodes:
        raise ValueError('no mesh in the glTF')
    mat_index = {name: i for i, name in enumerate(tpl.materials)}
    tris_by_mat = {}
    verts = []  # (pos game space, normal game space, uv, [(bone, weight)])
    for node in mesh_nodes:
        mesh = gl['meshes'][node['mesh']]
        skin = gl['skins'][node['skin']] if 'skin' in node else None
        if skin:
            ibm = [_mat(m) for m in acc(skin['inverseBindMatrices'])] if 'inverseBindMatrices' in skin else \
                [[[1.0 if i == j else 0.0 for j in range(4)] for i in range(4)] for _ in skin['joints']]
            jmap, jmove = [], []
            for k, jn in enumerate(skin['joints']):
                name = nodes[jn].get('name', '')
                if name not in bone_index:
                    raise ValueError(f'bone "{name}" is not in the skeleton {skel_file.name if skel_file else "(none)"}')
                jmap.append(bone_index[name])
                jmove.append(_mul(world(jn), ibm[k]))
        elif bones:
            notes.append(f'{mesh.get("name", "mesh")}: not skinned, all of it on bone {bones[0]["name"]}')
        for prim in mesh['primitives']:
            if prim.get('mode', 4) != 4:
                raise ValueError('only triangle meshes')
            mname = gl['materials'][prim['material']].get('name', '') if 'material' in prim else ''
            if mname not in mat_index:  # Blender's copies (kaylieV2.001), or an unnamed material by number (#2)
                mname = re.sub(r'\.\d{3}$', '', mname)
            if mname not in mat_index and re.fullmatch(r'#\d+', mname) and int(mname[1:]) < len(tpl.materials):
                mname = tpl.materials[int(mname[1:])]
            if mname not in mat_index:
                raise ValueError(f'material "{mname}": the mesh\'s materials must be named as the template\'s: '
                                 f'{", ".join(tpl.materials)}')
            a = prim['attributes']
            P = acc(a['POSITION'])
            N = acc(a['NORMAL']) if 'NORMAL' in a else [(0.0, 1.0, 0.0)] * len(P)
            T = acc(a['TEXCOORD_0']) if 'TEXCOORD_0' in a else [(0.0, 0.0)] * len(P)
            if skin and 'JOINTS_0' in a:
                J, W = acc(a['JOINTS_0']), acc(a['WEIGHTS_0'])
                if 'JOINTS_1' in a:
                    J = [j + j2 for j, j2 in zip(J, acc(a['JOINTS_1']))]
                    W = [w + w2 for w, w2 in zip(W, acc(a['WEIGHTS_1']))]
            else:
                J = W = None
            base = len(verts)
            for i in range(len(P)):
                if J:
                    inf = {}
                    for j, w in zip(J[i], W[i]):
                        if w > 0:
                            inf[j] = inf.get(j, 0.0) + w
                    if not inf:
                        inf = {J[i][0]: 1.0}
                    pos, nrm = [0.0] * 3, [0.0] * 3
                    tot = sum(inf.values())
                    for j, w in inf.items():
                        p = _apply(jmove[j], P[i])
                        n = _apply(jmove[j], N[i], 0.0)
                        pos = [x + w / tot * y for x, y in zip(pos, p)]
                        nrm = [x + w / tot * y for x, y in zip(nrm, n)]
                    infl = {}
                    for j, w in inf.items():
                        infl[jmap[j]] = infl.get(jmap[j], 0.0) + w
                    infl = sorted(infl.items(), key=lambda t: -t[1])[:4]
                else:
                    pos, nrm, infl = list(P[i]), list(N[i]), [(0, 1.0)]
                s = sum(w for _, w in infl)
                infl = [(b, w / s) for b, w in infl]
                # glTF Y up to the game's Z up: (x, y, z) -> (x, -z, y)
                verts.append(((pos[0], -pos[2], pos[1]), (nrm[0], -nrm[2], nrm[1]), tuple(T[i][:2]), infl))
            idx = acc(prim['indices']) if 'indices' in prim else list(range(len(P)))
            tris = tris_by_mat.setdefault(mat_index[mname], [])
            tris += [tuple(base + idx[t + k] for k in range(3)) for t in range(0, len(idx) - 2, 3)]

    # parts: each material's triangles grouped by the bones they use, at most 4 per part
    parts = []  # (material, bone list, [(vertex, its influences in the part)] , local triangles)
    for mi in sorted(tris_by_mat):
        groups = []
        for t in tris_by_mat[mi]:
            need = {}
            for v in t:
                for b, w in verts[v][3]:
                    need[b] = need.get(b, 0.0) + w
            if len(need) > 4:
                need = dict(sorted(need.items(), key=lambda kv: -kv[1])[:4])
            groups.append((tuple(sorted(need)), t))
        groups.sort(key=lambda g: g[0])
        cur = None
        for key, t in groups:
            if cur is None or len(set(cur['bones']) | set(key)) > 4 or len(cur['verts']) > 65000:
                cur = {'bones': set(key), 'verts': {}, 'tris': []}
                parts.append((mi, cur))
            cur['bones'] |= set(key)
            for v in t:
                cur['verts'].setdefault(v, len(cur['verts']))
            cur['tris'].append(tuple(cur['verts'][v] for v in t))
    # buffers by bone count; vertices with their weights in the part's bones
    out_parts, buffers = [], {}
    for mi, cur in parts:
        bl = sorted(cur['bones'])
        k = len(bl)
        vb_list = buffers.setdefault(k, [[]])
        if len(vb_list[-1]) + len(cur['verts']) > 65535:
            vb_list.append([])
        vbuf = vb_list[-1]
        first = len(vbuf)
        for v in sorted(cur['verts'], key=cur['verts'].get):
            pos, nrm, uv, infl = verts[v]
            w = {b: 0.0 for b in bl}
            for b, x in infl:
                if b in w:
                    w[b] += x
            if sum(w.values()) <= 0:
                w[max(infl, key=lambda t: t[1])[0] if infl[0][0] in w else bl[0]] = 1.0
            s = sum(w.values())
            ws = [w[b] / s for b in bl]
            stored = [round(x * 255) for x in ws[:-1]]
            while sum(stored) > 255:
                stored[stored.index(max(stored))] -= 1
            vbuf.append((pos, nrm, uv, bytes(stored)))
        p = Part(vb=None, first_vertex=first, first_index=None, index_count=len(cur['tris']) * 3,
                 vertex_count=len(cur['verts']), material=mi, bones=[b + 1 for b in bl],
                 indices=[i for t in cur['tris'] for i in t])
        p._key = (k, len(vb_list) - 1)
        out_parts.append(p)
    groups = {}
    for v in tpl.vbs:
        groups.setdefault(v.weights, v.group)
    common = max(set(v.group for v in tpl.vbs), key=[v.group for v in tpl.vbs].count) if tpl.vbs else 0
    vbs, where = [], {}
    for k in sorted(buffers):
        for n, vbuf in enumerate(buffers[k]):
            if not vbuf:
                continue
            ps, po, qp = _quant([v[0] for v in vbuf], 3)
            us, uo, qu = _quant([v[2] for v in vbuf], 2)
            vb = VertexBuffer(count=len(vbuf), flags=0, weights=k - 1, format=0, stride=13 + k)
            vb.pos_scale, vb.pos_offset = (ps, ps, ps), (po, po, po)
            vb.uv_scale, vb.uv_offset = (us, us), (uo, uo)
            vb.group = groups.get(k - 1, common)
            vb.centre = tuple(sum(v[0][i] for v in vbuf) / len(vbuf) for i in range(3))
            vb.raw = [(qp[i], vbuf[i][3], _pack_normal(vbuf[i][1]), qu[i]) for i in range(len(vbuf))]
            where[(k, n)] = len(vbs)
            vbs.append(vb)
    for p in out_parts:
        p.vb = where[p._key]
    out_parts.sort(key=lambda p: (p.vb, p.material, p.first_vertex))
    data = write(tpl.material_raw, tpl.object_raw, out_parts, vbs)
    out = Path(out_path) if out_path else template_xgg
    out.write_bytes(data)
    n_tris = sum(len(p.indices) // 3 for p in out_parts)
    notes.insert(0, f'{n_tris} triangles, {sum(v.count for v in vbs)} vertices, {len(out_parts)} parts, '
                    f'{len(vbs)} vertex buffers')
    return out, notes
