# Costume packs: the complete guide

This guide covers making new costumes (skins and models) for Hunter: The Reckoning - Redeemer and installing them in
the recomp, from start to finish. It is written so that a person or an AI model can follow it without other context.
The short references are [`DLC.md`](DLC.md) (packs) and [`MODELS.md`](MODELS.md) (models); this guide puts them
together, with the details and the pitfalls.

## 1. What a costume pack is

The game supports downloadable costume packs, the way the original Xbox Live "Costume Set #1" and "Costume Set #2"
were delivered. The recomp loads those official packs, and packs you build yourself load the same way.

- A **pack** is one folder holding three files, installed in the game's save drive. It can hold any number of
  costumes.
- A **costume** dresses one hunter: a new body model and/or textures, a portrait, and a character select picture.
  The hunter keeps its own skeleton, animations, moves and voice.
- In the game, costumes appear at **character select**: on a hunter, press Up/Down to cycle through that hunter's
  costumes.

What you can change:

| Change | How | Tested |
|---|---|---|
| Repaint a costume (colours, patterns, logos) | Edit its textures as PNG and convert them back | Yes |
| Change the body shape, add parts (hair, hats, spikes, armour, bare arms...) | Edit the `.xgg` model in Blender and export it back | Yes |
| Change a weapon's look | Same as the body, with the weapon's `.xgg` and texture | Models: yes |
| Portrait and character select picture | Repaint `<HUNTER>N.dds`, `<HUNTER>NH.dds`, `HGCS<xxx>N.dds` | Yes |
| Higher-resolution textures for a costume | The recomp's texture replacement (`textures/replacement/`) | Yes |

What you cannot change yet:

- **New materials** (a new texture slot): every face must use one of the model's existing materials.
- **A new skeleton or new bones**: new parts must be weighted to the hunter's existing bones.
- **Animations** (`.xka`).
- **The base game's crossbow** (`PRIEST/COSBOW*.xgg`) as a starting model: use the DLC copies instead.

Custom packs work **only in the recomp**. An Xbox checks a signature made with Microsoft's keys; the recomp skips that
check, and packs built here leave the signature empty.

## 2. What you need

- The recomp, installed, with the game's files (`<game>` below is the folder that has `HunterRedeemer.exe`).
- **An official costume pack (#1 or #2)** in the game's save drive, as the starting point. The tools copy an official
  costume and rename it; they need its portrait and character select files, which the base game's hunters don't
  have. Starting from a base-game hunter folder is not supported by the tools yet.
- The project's tools, from the source repository (`git clone https://github.com/dalves408/hunter-redeemer-recomp`):
  everything is in `tools/`. Run the commands below from the repository's root folder.
- **Python 3.10 or later** with `numpy` (`pip install numpy`). It is needed to write textures; the rest uses only
  Python's standard library.
- An image editor that keeps the **alpha channel** (GIMP, Krita, Photoshop, Paint.NET).
- For model changes: **Blender 3.6 or later** (tested with 5.3.1).

Where packs live:

```
<game>\hdd\E\TDATA\5655002d\$c\5655002d<8 hex digits>\
```

- `5655002d` is the game's title id.
- The 8 hex digits are the pack's **offering number**. The official packs are `00000001` and `00000002`.
- The official packs, if you have them, are at `...\$c\5655002d00000001` and `...\$c\5655002d00000002`.
- `$c` is a real folder name. In PowerShell, write it in single quotes (`'...\$c\...'`) so `$c` isn't read as a
  variable.

## 3. Numbers and names (rules that must hold)

| Thing | Rule | Example |
|---|---|---|
| Hunter base names | `BIKER`, `COP`, `KAYLIE`, `PRIEST`, `RAVER` (the five the official packs dress) | `KAYLIE` |
| Costume number | One digit, **2 to 9** (0 and 1 are the official packs' costumes) | `KAYLIE2` |
| Costume folder and `.chp` | `<HUNTER><number>` and `<HUNTER><number>.chp` | `KAYLIE2\`, `KAYLIE2.chp` |
| File names | **At most 8 characters** before the extension | `KAYLIE2B.agi` |
| Offering number | Unique per pack, **3 or higher** (1 and 2 are official) | `3` → folder `5655002d00000003` |

Two packs must never use the same offering number. Two costumes must never use the same name. Packs already built in
this project's testing use offering 3 (`KAYLIE2`) and offering 4 (`KAYLIE3`), so pick numbers that don't collide
with packs you have installed.

## 4. Step by step

The examples make a new Kaylie costume, `KAYLIE2`, in a pack named "Costume Set #3", offering 3. Replace the paths in
`<...>` with your own.

### Step 1: extract an official pack

```
python -I tools/hr_dlc.py extract "<game>\hdd\E\TDATA\5655002d\$c\5655002d00000001" work1
```

`work1\` now holds one `.chp` file and one folder per costume: `BIKER0`, `COP0`, `KAYLIE0`, `PRIEST0`, `RAVER0`
(pack 2 holds the `...1` costumes).

### Step 2: copy one costume as your new costume

```
python -I tools/hr_dlc.py new-costume work1\KAYLIE0 2 mypack
```

This makes `mypack\KAYLIE2\` and `mypack\KAYLIE2.chp`. It renames the costume's own files and the names inside them:

- the portraits `KAYLIE0.dds` → `KAYLIE2.dds` and `KAYLIE0H.dds` → `KAYLIE2H.dds`;
- the character select picture `HGCSKAY0.dds` → `HGCSKAY2.dds`;
- the `.agi` and `.aua` files that name these pictures.

`mypack\` is your **work folder**: everything in it goes into the pack. To put several costumes in one pack, run
`new-costume` again into the same work folder (for example `work1\COP0 2 mypack`).

### Step 3: repaint the textures

Write every texture of the costume as PNG:

```
python -I tools/hr_dlc.py textures mypack\KAYLIE2 png
```

It prints each texture with its size. For Kaylie from pack 1:

| Texture | Size | What it is |
|---|---|---|
| `KAYLIEV2` | 512x512 | **The body** (the costume's main skin) |
| `KAYLIE2` | 128x256 | The portrait |
| `KAYLIE2H` | 64x128 | The small portrait (HUD) |
| `HGCSKAY2` | 128x256 | The character select picture |
| `KYSWD...`, `KSWORD1..3`, `KGBLD`, `KGUN`, `K_GUN..3` | 128x128 | Weapons |
| `HAIRCLIP` | 64x64 | Hair clip |
| `TEETH02` | 64x64 | Teeth |
| `SHINE`, `MTLSHN`, `BSHIN`, `GSHIN` | 32x32 to 64x64 | Reflection maps (usually leave alone) |

**Which texture a model uses** is in its `.agm` file (plain text), in `ProgShaderTexture`. Kaylie's `KAYLIE.agm`
lists `"shine"`, `"kaylieV2"`, `"Hairclip"`, `"teeth02"`, so her body is `KAYLIEV2.dds`. The base-game texture
`KAYLIE.dds` in the same folder is not used by this costume's body.

Paint over the PNGs. Then:

- **Keep each image the same size.** Sides must be multiples of 4; the game's own sizes (powers of two) are safest.
  For more detail, use hi-res replacement (step 7) instead of a bigger texture.
- **Keep the alpha channel.** In the body texture the **alpha is the shine mask**, not transparency: where alpha is
  high, the chrome reflection shows. Paint it on purpose (black = matte, white = shiny). In the hair and teeth
  textures, alpha is real transparency.
- Line your painting up with the **UV layout**: the PNG is the model's unwrapped surface. A quick way to see where
  each part is: fill an area with a bright colour, build, and look in the game, or open the model in Blender.

Put each edited PNG back. The command keeps the game's compression for that texture (DXT1 or DXT3):

```
python -I tools/hr_dlc.py texture png\KAYLIEV2.png mypack\KAYLIE2\KAYLIEV2.dds
```

Repaint the portraits and character select picture too, so the new costume is easy to tell apart in the menu.

### Step 4 (optional): change the model in Blender

1. Make the add-on: `python -I tools/hr_model.py zip`, which writes `io_hunter_redeemer.zip`.
2. In Blender: Edit > Preferences > Add-ons > Install... > pick the zip, and enable it.
3. File > Import > **Hunter Redeemer model (.xgg)** > pick `mypack\KAYLIE2\KAYLIE.xgg`.
   - The importer reads the mesh, its skeleton (`.akc`), materials (`.agm`, `.ags`) and textures (`.dds`) beside it.
   - The model comes in its bind pose, Z up, facing +X, in meters (about 1.8 m tall), with the armature and bone
     names (`pelvisR`, `lforarmR`, ...).
4. Edit the mesh. The rules:
   - **Keep the armature as imported**: don't rename, add or delete bones, and don't change its rest pose.
   - **Weight every new vertex to existing bones.** Vertex groups are named like the bones. A hat goes on the head
     bone, a sleeve on the arm bones. Unweighted parts won't follow the animations.
   - **At most 4 bones per vertex.** The exporter keeps the strongest 4 and normalises them.
   - **Use only the model's existing materials** on every face. Blender's `.001` copies count as the original. New
     parts can use the body material and get their colour from a free area of the body texture, so paint that area
     in step 3.
   - Keep UVs inside the texture (0 to 1).
   - Model in the rest pose. The mesh is exported as it stands in the rest pose.
5. Select the edited mesh, then File > Export > **Hunter Redeemer model (.xgg)**, and pick the file it replaces:
   `mypack\KAYLIE2\KAYLIE.xgg`. The first export keeps the old file as `KAYLIE.xgg.bak`. **Delete the `.bak` before
   building the pack**, or it goes into the pack too.

Without Blender, any 3D program that reads and writes glTF binary works:

```
python -I tools/hr_model.py glb mypack\KAYLIE2\KAYLIE.xgg kaylie.glb
REM edit kaylie.glb elsewhere, keeping the skeleton, bone names and material names, then:
python -I tools/hr_model.py xgg kaylie_edited.glb mypack\KAYLIE2\KAYLIE.xgg
python -I tools/hr_model.py info mypack\KAYLIE2\KAYLIE.xgg
```

`info` lists the model's parts, buffers, materials and bones, which is a quick check that the export went through.

### Step 5: build the pack into the game

```
python -I tools/hr_dlc.py pack mypack 3 "Costume Set #3" "<game>\hdd\E\TDATA\5655002d\$c"
```

- `3` is the offering number. It creates `...\$c\5655002d00000003\` with `content.jam`, `ContentMeta.xbx` and
  `contentimage.xbx`.
- `"Costume Set #3"` is the pack's name in every language.
- An icon can be added as a last argument (a PNG, scaled to 64x64). Without it, the first costume's character select
  picture is used.
- The command lists each costume it found (`KAYLIE2: Hunter kaylie, N files`). If a `.chp`'s folder is missing, it
  stops and says so.

Run the same command again after every change. It rebuilds the pack in place.

### Step 6: test it in the game

1. Start the game (close it first if it was running: packs are read at startup).
2. Start or load a game, go to character select, pick the hunter and press **Up/Down**. Your costume is listed after
   the official ones.
3. Play a level: check the model in motion (run, attack, every weapon), the portrait on the HUD, and the reflection.

The game's log (`<game>\logs\`) says `content: ContentMeta.xbx accepted without the console key signature` when it
loads a pack built here.

### Step 7 (optional): hi-res textures for the costume

The recomp can replace any texture with a larger one, through `<game>\textures\replacement\`. A replacement is
matched by a **key** in its file name, made from the texture's original pixels:

```
<W>x<H>_<16 hex key>_<FORMAT>.dds        for example 512x512_0123456789abcdef_DXT3.dds
```

- **Textures you didn't repaint** keep their pixels, so the hi-res texture pack (`textures-1`) already covers them.
- **Textures you repainted** have a new key. To find it:
  1. Set `dump_textures = true` in `<game>\settings.toml`.
  2. Play with your costume.
  3. Find the texture in `<game>\textures\dumps\` (by size and picture). Its file name is the key.
  4. Save your large version under that same name in `<game>\textures\replacement\`. Any size works, as PNG or DDS
     (BC7 is fine).
  5. Set `dump_textures` back to `false`.

  Repaint first, then make the hi-res version: every repaint changes the key.

## 5. The files in a costume

Plain-text files (`.chp`, `.agm`, `.agi`, `.aua`) can be read in any text editor. Edit only what this guide says.

| File | What it is |
|---|---|
| `<HUNTER>N.chp` | The costume's entry: `AssetName`, `Type "Hunter"`, `BaseType` (the hunter it dresses), `Folder` |
| `<HUNTER>.xgg` | The body model (mesh) |
| `<HUNTER>.akc` | The skeleton (don't change) |
| `<HUNTER>.agm`, `.ags`, `.agt` | Materials, and which textures they use |
| `<HUNTER>.xka`, `.aka`, `.akw`, `.asb`, `.fra`, `.rot`, `.tra` | Animations and their data (don't change) |
| `ACTORTST.*` | Shared actor data (don't change) |
| weapons (`KYSWD*`, `KYPSTL*`, ...: `.xgg`, `.akc`, `.agm`, ...) | Weapon models, same rules as the body |
| `*.dds` | Textures (DXT1 or DXT3) |
| `<HUNTER>N.agi`, `.aua` | Name the portraits `<HUNTER>N` and `<HUNTER>NH` |
| `<HUNTER>NB.agi`, `.aua` | Name the character select picture `HGCS<xxx>N` |

A `.chp`, as made by `new-costume` (the official ones also carry a few `//` comment lines, which are harmless):

```
Content
{
	AssetName	"kaylie2"
	Type		"Hunter"
	BaseType	"kaylie"
	Folder		"kaylie2"
}
```

The pack's files:

| File | What it is |
|---|---|
| `content.jam` | An archive of the work folder (`tools/jam.py`) |
| `ContentMeta.xbx` | Title id, offering number, the name in each language, SHA-1s of the contents. Rebuilt by `pack` every time: never edit it by hand, as any change breaks the SHA-1s. |
| `contentimage.xbx` | The 64x64 icon |

## 6. Sharing a pack

- **To share:** share the pack folder (`5655002d0000000N` with its three files).
- **To install:** copy that folder into `<game>\hdd\E\TDATA\5655002d\$c\`.
- **Hi-res textures:** these go separately, as files for `<game>\textures\replacement\`.
- **Online play:** a guest plays on a copy of the host's whole save drive, so packs installed on the host should reach
  the guests automatically. This comes from how the code works; it hasn't been tested with a custom pack.
  - Hi-res replacement textures are **not** copied: each player needs their own.
- **Rights:** a pack made by editing the game's or the official packs' art contains that art. Share only what you
  have the right to share.

## 7. Troubleshooting

| Problem | Likely cause |
|---|---|
| The costume isn't listed at character select | The pack isn't in the `$c` folder, or the game wasn't restarted. Another possibility is an offering number or costume name already used by another pack. |
| `pack` says a folder is missing | The `.chp`'s `Folder` doesn't match the folder name in the work folder |
| `new-costume` says "names are at most 8 characters" | A renamed file would be longer than 8 characters. Use a shorter hunter/number combination. |
| `texture sides must be multiples of 4` | The PNG was resized: keep the original size |
| The body looks chrome or patchy | The texture's alpha (shine mask) was lost or filled white. Restore the original alpha. |
| Hair or teeth turned to holes or boxes | The alpha in `HAIRCLIP`/`TEETH02` was changed. Keep their transparency. |
| A new part stays still or stretches during animations | Its vertices aren't weighted to bones, or weighted to the wrong bones |
| A new part is invisible or the wrong colour | Its faces use a material that isn't one of the model's, or its UVs point at an empty area of the texture |
| Export refuses a material or bone | The name doesn't match the imported model's. Use the imported armature and materials. |
| Hi-res replacement doesn't show | The texture was repainted after the key was taken: take the key again from a new dump |
| A `.bak` file shows up in `content.jam` | Delete `*.xgg.bak` from the work folder before `pack` |

## 8. Checklist for an AI model doing this

Follow these steps exactly; each needs the one before it to have succeeded.

1. Confirm the inputs exist:
   - `<game>\HunterRedeemer.exe`;
   - an official pack folder `<game>\hdd\E\TDATA\5655002d\$c\5655002d0000000{1,2}` with `content.jam`;
   - the repository with `tools/hr_dlc.py` and `tools/hr_model.py`;
   - Python 3.10+ with numpy.
2. List `<game>\hdd\E\TDATA\5655002d\$c\` to see the offering numbers in use. Pick a new one (3 or higher) and a
   costume number 2-9 not used by any installed pack (extract them to check their `.chp` names).
3. `python -I tools/hr_dlc.py extract "<official pack folder>" work1`
4. `python -I tools/hr_dlc.py new-costume work1\<HUNTER>0 <n> mypack`. Use `<HUNTER>1` from pack 2 as the source if
   it's closer to the wanted look.
5. Read `mypack\<HUNTER><n>\<HUNTER>.agm`: the body texture is the costume-specific name in `ProgShaderTexture`
   (`kaylieV2` for Kaylie).
6. `python -I tools/hr_dlc.py textures mypack\<HUNTER><n> png`, then edit PNGs:
   - same size;
   - alpha kept (the body alpha is the shine mask).
7. For each edited PNG: `python -I tools/hr_dlc.py texture png\<NAME>.png mypack\<HUNTER><n>\<NAME>.dds`
8. Model changes, if any:
   - use the Blender add-on or the glb round trip;
   - keep the bones, rest pose and materials;
   - give every new vertex bone weights (at most 4);
   - export over `mypack\<HUNTER><n>\<HUNTER>.xgg`;
   - delete `*.bak`;
   - check the result with `python -I tools/hr_model.py info`.
9. `python -I tools/hr_dlc.py pack mypack <offering> "<pack name>" "<game>\hdd\E\TDATA\5655002d\$c"`
10. Verify that the folder `5655002d<offering as 8 hex digits>` has the three files.
11. Ask the person to test in the game: restart, then character select, the hunter, Up/Down, and play a level.
    Report what wasn't tested.

Never edit `ContentMeta.xbx`, `.akc`, `.xka` or the animation files by hand. Never reuse offering 1 or 2 or costume
numbers 0 or 1. Never write into the official packs' folders.
