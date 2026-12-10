---
title: Terrain
summary: Every tool, brush setting, layer field and import option of the Terrain panel, and the terrain settings in World Settings.
---

The **Terrain** panel sculpts and paints the active world's ground. Each
world has its own terrain, split into pieces that stream with the zones
above them. The task guide is [Sculpt and paint terrain](worlds/terrain).

:::shot editor-terrain
The Terrain panel along the bottom with the Raise tool selected, the brush settings, the Layers list with grass selected and the status block, and the brush ring over the Meadow in the viewport
caption: The **Terrain** panel on the Outdoors world.
:::

## Open it

**View > Terrain**. It is open in the default layout, along the bottom. It
works on the active world. When the world's terrain settings in its file
are wrong, it shows only *This world's terrain settings are invalid (see
the console)*.

## Tools

Hover a tool for its name. Clicking a terrain tool turns off the
**Foliage** panel's tools.

| Tool | What a stroke does |
| --- | --- |
| **Select (no tool)** | No tool: the viewport selects as usual. The default. |
| **Raise** | Raises the ground under the brush. |
| **Lower** | Lowers it. |
| **Smooth** | Softens bumps and edges. |
| **Flatten** | Pulls the ground towards **Target height**. Ctrl-click the ground to set **Target height** to the height there (that click doesn't flatten). |
| **Ramp** | Press at one end and release at the other: a straight slope between the two, as wide as twice the **Size**. Nothing shows until you release. |
| **Noise** | Adds bumps. |
| **Erode** | Slumps steep slopes, like weathering. |
| **Paint** | Paints the layer highlighted under **Layers**. |
| **Hole** | Cuts holes in the ground (nothing collides there), or fills them back. |

Tools use the left mouse button; hold it and drag to paint a stroke. The
right and middle buttons still move the camera. There are no keyboard
shortcuts and one modifier: with **Flatten**, Ctrl-click picks the
**Target height**. Lower is its own tool, not Ctrl+Raise, and the wheel
doesn't resize the brush.

## Brush settings

| Setting | Range | Default | Shown for | What it does |
| --- | --- | --- | --- | --- |
| **Size** | 0.5 to 256 m | 8 | all | The brush radius: the outer ring. |
| **Strength** | 0 to 1 | 0.5 | all | How much each dab changes. |
| **Hardness** | 0 to 1 | 0.3 | all | How much of the radius is at full strength: the inner ring. |
| **Spacing** | 0.05 to 2 | 0.25 | all | How far apart the dabs of a stroke are, as a fraction of the radius. Smaller is smoother. |
| **Falloff** | **Smooth**, **Linear**, **Sphere**, **Constant** | Smooth | all | How strength fades towards the rim. **Constant** is full strength right up to it. |
| **Target height** | the world's height range | 0 | Flatten | The height Flatten pulls towards. Type it, or pick it from the ground: strokes never change it. |
| **Pick target** | | | Flatten | The eyedropper button: the next click on the ground sets **Target height** to the height there and doesn't flatten (the panel says *Click the terrain* until you do; click the button again to cancel). Ctrl-click with **Flatten** does the same without the button. |
| **Noise scale** | 0 to 256 m | 0 | Noise | The size of the bumps; 0 is half the brush size. |
| **Seed** | 0 and up | 1 | Noise | Which bumps. |
| **Iterations** | 1 to 64 | 8 | Erode | How strong the erosion is. |
| **Hole mode** | **Cut**, **Fill** | Cut | Hole | Cut a hole, or fill one. |

Brush settings belong to the editor session: they aren't saved with the
project and aren't undo steps.

## In the viewport

While a tool is active or the panel is open, the edge of the ground you
can edit is outlined in the accent colour. With a tool, a ring follows the
ground: the outer ring is **Size**, the inner one **Hardness**. The ring
is red over ground you can't edit, and the tooltip says *Column ... is
outside the active zone and its Full neighbours*.

You can edit the ground under the **active zone and its Full neighbours**.
Where there is no ground yet, the brush works on the height 0 and the
first stroke creates the ground, flat. In an empty cell the first stroke
creates the zone too.

## Layers

The ground is painted with up to eight layers. A new world has **grass**,
**dirt**, **rock** and **sand**.

The list shows each layer's colour and name. Clicking a layer selects it
for the fields below, makes it the layer **Paint** uses, and switches to
**Paint**. Under the list:

| Button | What it does |
| --- | --- |
| **Add layer** | Adds `layer N`, grey, Plain. |
| Trash | **Remove the selected layer**. |
| Up, down arrows | **Move the selected layer up** or **down**. |

Adding, removing and moving a layer rewrites every piece of the world's
ground, so they take a moment on a large world. Plants that grow on a
layer follow it when it moves. **Paint** always paints the highlighted
layer: a new layer is highlighted when you add it, and a moved one stays
highlighted.

The selected layer's fields:

| Field | Range | What it does |
| --- | --- | --- |
| **Layer name** | up to 31 characters | Its name. Applied when you leave the field. |
| **Layer colour** | | Its base colour. |
| **Layer style** | **Plain**, **Grass**, **Dirt**, **Rock**, **Sand** | A built-in painted look. Rock wraps around steep slopes. |
| **Layer detail** | 0 to 1 | How much large, natural-looking patchiness it has (new layers: 0.3). |
| **Layer material** | | A material of your own for the layer, drawn instead of the colour and style once compiled (see [Shader-graph materials](look/shader-graphs)). |

## Status

| Row | What it shows |
| --- | --- |
| **Resolution** | Height points per piece of ground, and their spacing in metres. |
| **Editable columns** | How many pieces of ground you can edit: the active zone and its Full neighbours. |
| **Loaded tiles** | How many pieces are loaded. |

*The first stroke creates the active zone.* shows on an empty cell. When
the world has plant types, **Scatter foliage** scatters them again over
the active zone and its Full neighbours (plants placed by hand stay; see
[Foliage](editor/foliage)). The last line reports the last stroke, such as
*Raise: 1204 samples changed, 0 blocked, 3 ms*, in red when nothing could
change (*Outside the active zone and its Full neighbours: nothing
changed*).

## Import heightmap

At the bottom of the panel:

| Field | Range | Default | What it does |
| --- | --- | --- | --- |
| **Heightmap file** | | | The file: a 16-bit PNG, or RAW (`.raw`, `.r16`, 16-bit little-endian). **Browse...** opens a file dialog. |
| **Height offset** | | 0 m | The height of black. |
| **Height range** | | 32 m | The height difference from black to white. A negative range turns the image upside down. |
| **RAW width** | 0 to 65536 | 0 | A RAW file's width in samples; 0 guesses a square. |
| **Import into the active zone** | | | Stretches the image over the active zone (only that zone, at most 64 columns). One undo step. |

## World Settings: Terrain

Each world's terrain settings are in **World Settings**, under **Terrain**:

| Field | Range | Default | What it does |
| --- | --- | --- | --- |
| **Terrain resolution** | 17, 33, 65, 129, 257, 513, 1025 | 129 | Height points along a side of each piece of ground. |
| **Lowest terrain height** | | -256 m | The lowest the ground can go. |
| **Highest terrain height** | | 768 m | The highest. |
| **Foliage sway** | 0 to 100 | 1 | How much plants sway (0 still). Without an **Environment > Wind**, 1 is a breeze; with one, plants sway with that wind, and 1 sways them as a 5 m/s wind does. |
| **Wind direction** | -360 to 360 degrees | 0 | Where plants sway towards, from +X (0) to +Z (90), while the world has no **Environment > Wind**. Once it has one, this row shows that wind's direction and speed, read-only. |

Once the world has any terrain, resolution and heights are fixed and
shown read-only (*Resolution and heights are fixed once the world has
terrain tiles.*). A world has one wind: its **Wind** in the Environment
panel (see [Water](editor/water)), which also drives waves and hair. Under
the table the panel says which one plants follow: *Foliage sways in the
world's wind: Environment > Wind.* or *No Environment > Wind: foliage
sways by Foliage sway and Wind direction.*

## Undo, selection and play mode

Each stroke is one undo step (*Terrain Raise*, *Terrain Paint*, ...), and
so is a heightmap import, each layer change and each settings change.
Choosing tools and brush settings is not. The panel doesn't use the
selection.

While the game runs, the viewport shows the game, so you can't sculpt.
Play takes the ground as it is in the editor, saved or not. Ground edits
reach a running game the next time you press Play.

## Next

- [Sculpt and paint terrain](worlds/terrain): the task guide.
- [Foliage](editor/foliage): plants that grow on the layers.
