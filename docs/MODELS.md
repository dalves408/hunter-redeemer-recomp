# Character models: Blender and back

The hunters, their weapons and the two DLC costume sets can be opened in Blender with their skeletons and textures,
edited, and exported back to the game's `.xgg` format. To get the result into the game, put it in a costume pack
(`DLC.md`).
Code: `tools/io_hunter_redeemer/` (a Blender add-on, also used by `tools/hr_model.py` on the command line).

## Steps

1. Extract the archive that holds the models:
   - base game: `python -I tools/jam.py extract assets/Media/playerjam.jam <folder>` (the hunters are under `HUNTERS/`)
   - a DLC costume set: `python -I tools/jam.py extract <...>/TDATA/5655002d/$c/5655002d00000001/content.jam <folder>`
2. Either
   - in Blender (tested with 5.3.1; 3.6 or later should work): `python -I tools/hr_model.py zip` makes `io_hunter_redeemer.zip`; install it in
     Edit > Preferences > Add-ons > Install..., then File > Import > Hunter Redeemer model (.xgg) and pick e.g.
     `HUNTERS/KAYLIE/KAYLIE.xgg`;
   - or convert to glTF and import that anywhere: `python -I tools/hr_model.py glb <file.xgg> [out.glb]`
     (`glb-all <folder> <out folder>` does a whole tree).

The importer reads the mesh (`.xgg`), the skeleton beside it (`.akc`, same name), the materials (`.agm`, `.ags`) and their
textures (`.dds`).

## What comes in

- The mesh in the game's bind pose, Z up, facing +X, in meters. Characters are about 1.8 m tall.
- One material per game material. The body material's texture alpha is the shine mask (where the chrome reflection shows),
  not transparency, so it imports as opaque. Hair clips import blended, teeth cut out.
- The skeleton, with the game's bone names (`pelvisR`, `lforarmR`, ...) and its bind pose. Each vertex has up to 4 bone
  weights, as the game stores them.

## Exporting back to the game

In Blender: select the edited mesh, then File > Export > Hunter Redeemer model (.xgg) and pick the game mesh it replaces
(e.g. `mypack/KAYLIE2/KAYLIE.xgg`, see `DLC.md`). The first time, the old file is kept as `.xgg.bak`. Elsewhere: export
glTF binary and run `python -I tools/hr_model.py xgg <model.glb> <game mesh.xgg> [out.xgg]`.

The exporter keeps the replaced mesh's skeleton (`.akc`, unchanged) and its material names:
- Bones are matched by name, so keep the imported armature and its bone names. New parts must be weighted to existing
  bones (vertex groups named as the bones), as the game's animations are per bone.
- Materials are matched by name (Blender's `.001` copies count as the original): each face must use one of the mesh's
  imported materials. A new texture means repainting that material's `.dds` (`DLC.md`).
- Leave the armature's rest pose as imported. The mesh is taken as it stands in the rest pose.

What it does for the game's limits:
- At most 4 bones per vertex (the strongest 4 are kept).
- Parts of at most 4 bones: each material's triangles are grouped into parts by the bones they use, and a buffer per bone
  count (a part with n bones in a buffer storing n - 1 weights, as the game's files do).
- Positions and texture coordinates as 16-bit numbers scaled to each buffer's range (about 0.1 mm on a character).

Tested: the writer rebuilds all 108 of the game's and the DLC's meshes byte for byte; an imported, exported mesh lands
within 0.1 mm of the original with its weights; Kaylie with a spike added on her head in Blender, exported and packed,
plays in the game with the spike following her head.

## Not done yet

- New materials or a new skeleton (a mesh keeps the replaced one's).
- The base game's crossbow (`PRIEST/COSBOW*.xgg`): its geometry is stored in another way (the DLC's copies, with
  `.v00`/`.i00` files, work).
- Animations (`.xka`).
