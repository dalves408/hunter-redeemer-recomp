"""Hunter: The Reckoning - Redeemer models on the command line (the same code as the Blender add-on).

    python -I tools/hr_model.py info <file.xgg>                 # parts, buffers, materials
    python -I tools/hr_model.py glb <file.xgg> [out.glb]        # mesh + skeleton + textures as glTF binary
    python -I tools/hr_model.py glb-all <folder> <out folder>   # every .xgg under folder
    python -I tools/hr_model.py xgg <in.glb> <game.xgg> [out.xgg] # a glTF back to the game, replacing game.xgg
    python -I tools/hr_model.py zip [out.zip]                   # the Blender add-on, to install
"""
import sys
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from io_hunter_redeemer import export, gltf  # noqa: E402
from io_hunter_redeemer.xgg import Xgg  # noqa: E402


def main():
    a = sys.argv[1:]
    if not a:
        print(__doc__)
        return 1
    if a[0] == 'info':
        x = Xgg.load(a[1])
        print(f'{x.object_name}: {len(x.parts)} parts, materials {x.materials}')
        for i, vb in enumerate(x.vbs):
            print(f'  vertex buffer {i}: {vb.count} vertices, {vb.weights} weights, {vb.stride} bytes each')
        for i, p in enumerate(x.parts):
            print(f'  part {i}: buffer {p.vb}, vertices {p.first_vertex}+{p.vertex_count}, '
                  f'{p.index_count // 3} triangles, material {p.material}, bones {p.bones}')
    elif a[0] == 'glb':
        out, notes = gltf.convert(a[1], a[2] if len(a) > 2 else None)
        print(out, *notes, sep='\n  ')
    elif a[0] == 'glb-all':
        src, dst = Path(a[1]), Path(a[2])
        bad = 0
        for f in sorted(src.rglob('*')):
            if f.suffix.lower() != '.xgg':
                continue
            o = dst / f.relative_to(src).with_suffix('.glb')
            o.parent.mkdir(parents=True, exist_ok=True)
            try:
                _, notes = gltf.convert(f, o)
                print('ok  ', f.relative_to(src), '; '.join(notes))
            except Exception as e:  # noqa: BLE001
                bad += 1
                print('FAIL', f.relative_to(src), e)
        return 1 if bad else 0
    elif a[0] == 'xgg':
        out, notes = export.convert(a[1], a[2], a[3] if len(a) > 3 else None)
        print(out, *notes, sep='\n  ')
    elif a[0] == 'zip':
        out = Path(a[1] if len(a) > 1 else 'io_hunter_redeemer.zip')
        pkg = Path(__file__).resolve().parent / 'io_hunter_redeemer'
        with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED) as z:
            for f in sorted(pkg.glob('*.py')):
                z.write(f, f'io_hunter_redeemer/{f.name}')
        print(out)
    return 0


if __name__ == '__main__':
    sys.exit(main())
