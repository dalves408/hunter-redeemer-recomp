# Character models: getting them into Blender

The hunters, their weapons and the two DLC costume sets can be opened in Blender with their skeletons and textures.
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

## The game's limits

These matter for a model meant to go back into the game:
- Every vertex must use only the hunter's existing bones. The animations are per bone, and the DLC costumes kept the
  original skeletons.
- Each mesh part (a run of triangles) uses at most 4 bones, and its vertices at most 3 stored weights. The game splits a
  mesh into parts by bone set. An exporter has to do that split too.
- Positions and texture coordinates are stored as 16-bit numbers scaled to the mesh's bounds, so detail finer than about
  1/65000 of the model's size is lost.

## Not done yet

- Writing `.xgg` back out (the exporter), and building a costume package (`.CHP` + `content.jam`).
- The base game's crossbow (`PRIEST/COSBOW*.xgg`): its geometry is stored in another way (the DLC's copies, with
  `.v00`/`.i00` files, work).
- Animations (`.xka`).
