# Making a costume pack

For the full walkthrough (requirements, texture and model rules, hi-res textures, sharing, troubleshooting, and a
checklist for AI models), see [`COSTUME_GUIDE.md`](COSTUME_GUIDE.md).

The recomp loads the game's own Xbox Live costume packs (the two official "Costume Set" packs), and new ones built with
`tools/hr_dlc.py` load the same way. They appear at character select next to the official costumes (Up/Down on a hunter
cycles them) and play in the game like any other costume.

To install packs from a zip, open the settings menu's EXTRAS tab and choose **Install DLC from a zip file**. The zip's
name and folders don't matter (`src/common/dlc.cpp`, `InstallZip`): a pack is any folder in it with `content.jam`,
`contentimage.xbx` and a `ContentMeta.xbx` of this game. The console's signature in that header is ignored, as each
console writes its own; the SHA-1s the pack lists for its own files must match. Restart the game to use new packs.

Without a zip, put the pack's folder anywhere in `hdd\E\TDATA` (or a `TDATA` folder beside the game). Each start, and
Setup, reads its `ContentMeta.xbx` and moves its three files to `hdd\E\TDATA\5655002d\$c\5655002d<offering>`
(`src/common/dlc.cpp`). A pack that is installed already is never replaced, and the log says what was moved or why a
pack can't be used.

Tested: a third pack ("Costume Set #3", offering 3) with a recoloured Kaylie lists, selects and plays. The official
Set #1 costume beside it keeps its own textures (texture names are per costume folder).

## Steps

1. Get a costume to start from: extract an official pack (`new-costume` needs an official costume's portrait and
   character select files, which the base game's hunter folders don't have).
   ```
   python -I tools/hr_dlc.py extract "<...>\hdd\E\TDATA\5655002d\$c\5655002d00000001" work1
   ```
2. Copy one as a new costume, numbered 2 to 9 (0 and 1 are the official packs):
   ```
   python -I tools/hr_dlc.py new-costume work1\KAYLIE0 2 mypack
   ```
   This makes `mypack\KAYLIE2\` and `mypack\KAYLIE2.chp`, with the costume's own names renamed (its portraits
   `KAYLIE2.dds` and `KAYLIE2H.dds`, its character select picture `HGCSKAY2.dds`, and the `.agi`/`.aua` files that
   name them).
3. Repaint: `python -I tools/hr_dlc.py textures mypack\KAYLIE2 png` writes every texture as PNG; after editing, put
   each back with `python -I tools/hr_dlc.py texture png\KAYLIEV2.png mypack\KAYLIE2\KAYLIEV2.dds` (it keeps the
   game's format for that texture, DXT1 or DXT3). Which texture the body uses is in `KAYLIE.agm` (see `MODELS.md`);
   the body texture's alpha is the shine mask.
4. Build the pack into the game's `$c` folder:
   ```
   python -I tools/hr_dlc.py pack mypack 3 "Costume Set #3" "<game>\hdd\E\TDATA\5655002d\$c"
   ```
   The offering number (3 here) names the pack folder `5655002d00000003`; give each pack its own. An icon PNG can be
   added at the end; by default the first costume's character select picture is used.

A pack can hold several costumes (one `.chp` and folder each, for any hunters).

## The files

- `content.jam`: the costumes (`tools/jam.py`; `jam.py build` rebuilds the official archives byte for byte).
- `ContentMeta.xbx`: the pack's header: title id, offering number, the name in each language and SHA-1s of the name
  block, the file list and each file. Its first 20 bytes are a signature made with the Xbox's own keys; the recomp
  skips that check (`src/game/hooks.cpp`), so packs built here leave it zero. They load in the recomp, not on an Xbox.
- `contentimage.xbx`: the 64x64 icon.
- a costume's `.chp`: `AssetName`, `Type "Hunter"`, `BaseType` (which hunter it dresses), `Folder`.

## New models

A costume's meshes (the body `KAYLIE.xgg`, the weapons `KYSWD.xgg`, ...) can be replaced with models edited in Blender:
import the costume's mesh, edit, and export over it (`MODELS.md`), then build the pack again. Tested: Kaylie with a spike
added on her head plays in the game, the spike following her head through the animations.
