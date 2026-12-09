"""The game's text asset files beside a mesh: the skeleton (.akc) and the materials (.agm, .agt).

.akc: RotTransCoordSys "<bone>" { Position x y z; Orientation x y z w (the pose the animators used); Parent "<bone>";
LocalDrawingTransform (16 numbers, a row-vector 4x4 from the mesh's space to the bone's: the inverse bind matrix) }.
The bones' order is the order the meshes' parts count them in.
"""
import re
from pathlib import Path


def _nums(s):
    return [float(v) for v in s.split()]


def read_skeleton(path):
    """[{'name', 'parent' (index or -1), 'inverse_bind' (row-vector 4x4 as 4 rows)}]"""
    txt = Path(path).read_text(encoding='latin-1')
    bones = []
    for m in re.finditer(r'RotTransCoordSys\s+"([^"]+)"\s*\{(.*?)\}', txt, re.S):
        body = m.group(2)
        ldt = re.search(r'LocalDrawingTransform\s+([-+\deE.\s]+)', body)
        par = re.search(r'Parent\s+"([^"]+)"', body)
        n = _nums(ldt.group(1))[:16] if ldt else [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]
        bones.append({'name': m.group(1), 'parent_name': par.group(1) if par else None,
                      'inverse_bind': [n[0:4], n[4:8], n[8:12], n[12:16]]})
    names = {b['name']: i for i, b in enumerate(bones)}
    for b in bones:
        b['parent'] = names.get(b.pop('parent_name'), -1)
    return bones


def _block_list(txt, header):
    m = re.search(header + r'\[\d+\]\s*\{(.*?)\}', txt, re.S)
    return re.findall(r'"([^"]*)"|\b(Default)\b', m.group(1)) if m else []


def read_shader_textures(ags_path):
    """{shader name: its colour texture} from an .ags: the first texture stage whose coordinates are the mesh's own
    (the others are generated reflections)"""
    out = {}
    folder, stem = Path(ags_path).parent, Path(ags_path).stem.lower()
    f = next((p for p in folder.iterdir() if p.name.lower() == stem + '.ags'), None)
    if not f:
        return out
    txt = f.read_text(encoding='latin-1')
    heads = list(re.finditer(r'\n\tShader\s+"([^"]+)"', txt))
    for i, h in enumerate(heads):
        body = txt[h.end():heads[i + 1].start() if i + 1 < len(heads) else len(txt)]
        for st in re.finditer(r'TextureStage\s*\{(.*?)\}', body, re.S):
            t = re.search(r'Texture\s+"([^"]+)"', st.group(1))
            if t and 'CoordGen' not in st.group(1):
                out[h.group(1)] = t.group(1)
                break
    return out


def read_materials(agm_path):
    """{material name: {'texture': texture name or None, 'blend': 'OPAQUE'|'BLEND'|'MASK'}}"""
    txt = Path(agm_path).read_text(encoding='latin-1')
    shaders = read_shader_textures(agm_path)
    prog = [a or b for a, b in _block_list(txt, 'ProgShaderTexture')]
    staged = [a or b for a, b in _block_list(txt, 'StagedShaderTexture')]
    out = {}
    for m in re.finditer(r'Material\s+"([^"]+)"\s*\{(.*?)\n\t\}', txt, re.S):
        name, body = m.group(1), m.group(2)
        body = re.sub(r'//[^\n]*', '', body)
        tex = None
        s = re.search(r'SimpleTextureShader\s+(\d+)', body)
        if s:
            i = int(s.group(1))
            for lst in (staged, prog):
                if i < len(lst) and lst[i] not in ('Default', ''):
                    tex = lst[i]
                    break
        elif (sh := re.search(r'\bShader\s+"([^"]+)"', body)) and sh.group(1) in shaders:
            tex = shaders[sh.group(1)]
        elif sh:
            # a named shader: the characters' put a reflection cube map first and the colour texture after it; the
            # weapons' list just their texture, often among the staged ones
            tex = next((t for t in prog[1:] + staged + prog[:1] if t not in ('Default', '')), None)
        blend = 'BLEND' if re.search(r'Blend\s+BlendAlpha', body) else (
            'MASK' if re.search(r'AlphaCompare', body) else 'OPAQUE')
        out[name] = {'texture': tex, 'blend': blend}
    return out


def texture_names(agt_path):
    """the 2D textures an .agt declares (their files are <name>.dds beside it)"""
    txt = Path(agt_path).read_text(encoding='latin-1')
    return re.findall(r'Texture2D\s+"([^"]+)"', txt)
