---
title: Assets
summary: The Assets panel, importing files, renaming and moving assets, what opens each file type, and the Blender location.
---

The **Assets** panel browses your project's `assets/` folder, like Unity's
Project window: folders, thumbnails, a search box and a type filter. Your
scripts, UI files and tilesets are listed too. Files you save from other
programs (Blender, an image editor) show up on their own and are cooked in
the background.

:::shot editor-assets
The Assets panel along the bottom on the kit folder, the crate model selected with its GUID, cook state, path and the Rename / Move, Reimport and Open buttons below
caption: The **Assets** panel.
:::

## Open it

**View > Assets**. It is open in the default layout, along the bottom.

## The toolbar

| Control | What it does |
| --- | --- |
| **Search assets** | Finds assets whose path contains the text (upper and lower case alike), in every folder. |
| Type filter | **All types**, **Models**, **Images**, **Audio** or **Other** (everything else: materials, characters, graphs and files of no known type). |
| **New Script** | Makes a script (`scripts/NAME.c`, a component to add to entities) or a header for scripts to share. |
| Summary | How many assets there are, how many are cooked, how many are cooking, and how many failed. |

Under it, the folder you're in as a path: click **assets** or a folder in
it to go back up.

## Tiles

Folders come first, then the folder's assets; at the top level, then your
scripts, then the files of `ui/` and `tilesets/`.

| Tile | Click | Double-click |
| --- | --- | --- |
| Folder | | Opens it. |
| Asset | Selects it and shows its details. | Opens it in its editor (below). |
| Script | | Opens it in the **Code** panel. |
| UI file or tileset | | Opens it in **UI Layout** or **Tileset**. |

Models, images and materials show a thumbnail once cooked; other files
show an icon. A badge in the corner shows **~** while the file cooks,
**!** in red when the cook failed, and **w** when it cooked with warnings.
Hover an asset for its path, type and state.

Drag an asset to use it: a model or a prefab onto the [viewport](editor/viewport#drop-assets)
to place it, a material onto a mesh in the viewport, or any asset onto a
matching field in the [Inspector](editor/inspector).

Right-click an asset for its menu:

| Item | What it does |
| --- | --- |
| **Open** | As double-click. |
| **Reimport...** | Selects it and asks before cooking it again, as **Reimport** below. |
| **Delete** | Moves the file, with its `.kmeta` sidecar, to the project's trash, `.klyto/trash/` (keeping its path under `assets/`). The toast says *Deleted PATH (moved to .klyto/trash; Undo puts it back)*. One undo step: undo puts the file back with the same GUID, so everything that used it finds it again. A `.gltf` takes the files it names with it: its `.bin` buffers and image files (with their `.kmeta` sidecars), and the toast says *Deleted PATH and N files it uses*; undo puts them all back. Files another `.gltf` in the same folder also names stay, as do files outside the `.gltf`'s folder tree. |

Entities and fields that use a deleted asset keep pointing at it and show
nothing until it is back. Empty `.klyto/trash/` in your file manager when
you no longer need what is in it.

Folders exist only when they hold files: there is no **New Folder**, and
an empty folder isn't shown. There is no multiple selection: organise
files in your file manager, or move them with **Rename / Move**.

## Details

Below the tiles, for the selected asset:

| Row | What it shows or does |
| --- | --- |
| **GUID** | The asset's permanent ID, with a copy button. Zones and fields refer to assets by it. |
| **Type** | Model, Image, Audio or File. |
| **Cook** | Cooking, Cooked, Cook failed or Not cooked. |
| **Cooked** | The cooked version's key. |
| **Path** | The path under `assets/`. Type a new one and press **Rename / Move**. |
| **Rename / Move** | *Moves the file with its .kmeta sidecar, so its GUID and every reference to it are kept (a .gltf takes the buffers and images it names along). Undo moves it back.* Folders are made as needed. One undo step. |
| **Reimport** | Reads the file and its settings again and cooks it if they changed. It first asks *Cook NAME again from its file? This can't be undone; if the cook fails, the last good cook stays in use.*: press **Reimport now** or **Cancel**. |
| **Open** | As double-click. |

When the cook failed: *The importer rejected this file. The last good cook
stays in use.*, and the importer's message.

## What opens each file

| File | Opens in |
| --- | --- |
| `.c`, `.h` | **Code** |
| `.kmat` | **Material** |
| `.kgraph` | **Shader Graph** for a material graph, **Graph** for an animation graph |
| `.kfx` | **Effects** |
| `.kchar` | **Character** |
| `.kprefab` | The viewport: an instance to edit, placed where the view looks, with **Save Prefab** in the [Inspector](editor/inspector#prefabs) |
| `.ktiles` | **Tileset** |
| `.kui`, `.kstyle`, `.kstrings` | **UI Layout** |
| `.kspline`, `.ktimeline` | **Splines**, **Timeline** |
| `.kanim` | **Animation** and **Dope Sheet**, on the selected entity |
| `.gltf`, `.glb` | Nothing: *Drag ... onto the viewport to place it* |
| Images, audio, `.blend` and other files | Nothing: *No editor is registered for ...* |

Editor extensions can register editors for their own file types.

## Import {#import}

**File > Import Assets...** copies files from anywhere into the project.
The dialog filters **Models, images, audio and tilesets**, **glTF
models**, **Blender files**, **Images**, **Audio**, **Tilesets** and
**All files**; pick several at once.

- A `.gltf` goes into a folder of its own, `assets/NAME/`, with the
  buffers and images it names.
- A `.ktiles` goes into `tilesets/`; a font (`.ttf`, `.otf`) into
  `ui/fonts/`.
- Anything else goes into `assets/`. A file whose name is taken gets
  `_2`, `_3`, ... added.

You can also drag files from your file manager onto the editor window:
they go into the folder the Assets panel shows, and a model dropped onto
the viewport is placed there once it has cooked.

The model formats are glTF (`.gltf`, `.glb`) and Blender (`.blend`);
images are PNG, JPEG, TGA, HDR and KTX2; audio is WAV, Ogg, FLAC and MP3.

### Blender files

A `.blend` file in `assets/` is exported through Blender in the background
(see [Import from Blender](look/blender)). **Tools > Blender Location...**
sets where Blender is: type its path or press **Detect**; leave it empty to
let the editor find it. The choice is kept for every project.

## Undo and play mode

**Rename / Move** is one undo step: undo moves the file (with its sidecar
and the files a `.gltf` took along) back to where it was, and redo moves
it again. Importing and **Reimport** are not undo steps; **Reimport** asks
before it cooks. Placing a model from the panel is one undo step. The
panel works while the game runs.

## Next

- [Import from Blender](look/blender).
- [Viewport](editor/viewport) and [Inspector](editor/inspector): where you
  use assets.
