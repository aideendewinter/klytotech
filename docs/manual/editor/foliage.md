---
title: Foliage
summary: Every field of the Foliage panel: plant types and their rules, scattering, and the brush that plants and erases by hand.
---

The **Foliage** panel sets up the plants a world grows (grass, flowers,
bushes, trees, rocks), scatters them over the terrain by rules, and plants
or erases them by hand. The task guide is [Scatter foliage](worlds/foliage).

:::shot editor-foliage
The Foliage panel on the right with a plant type selected and its fields, the Meadow's scattered grass and flowers in the viewport
caption: The **Foliage** panel on the Outdoors world.
:::

## Open it

**View > Foliage**. It is closed in a new project and docks on the right.
It works on the active world. Plant types belong to the world; the plants
themselves are saved in the zone that holds them.

## Tools

| Tool | What it does in the viewport |
| --- | --- |
| **Select (no tool)** | No tool. The default. |
| **Plant** | *Click to place one of the selected type (kept by Scatter)*. Each click plants one. |
| **Erase** | *Click or drag to remove plants*, scattered or planted by hand. |

Clicking a foliage tool turns off the **Terrain** panel's tools, and the
other way round. The tools use the left mouse button and need terrain
under the mouse. There are no shortcuts or modifier keys.

### Brush

With **Plant**:

| Field | Range | Default | What it does |
| --- | --- | --- | --- |
| **Random yaw and scale** | | on | Each plant gets a turn and a size from where it stands (the same spot always gives the same plant), within the type's scale range. |
| **Yaw** | 0 to 360 degrees | 0 | The turn, when not random. |
| **Scale** | 0.01 to 100 | 1 | The size, when not random. |

With **Erase**:

| Field | Range | Default | What it does |
| --- | --- | --- | --- |
| **Erase radius** | 0.1 to 64 m | 1 | The brush radius. |
| **Every type** | | off | Erase plants of every type, not only the selected one. |

In the viewport a ring shows the brush (0.5 m for Plant), in the accent
colour over ground you can edit and red elsewhere. Plants placed by hand
are marked with a pin while the panel is open.

## Foliage types

A world has up to 16 plant types. The list shows each type's colour, name
and shape. **Add type** adds `plant N`; the trash button removes the
selected type *and its plants*; the arrows move it up and down.

The selected type's fields:

| Field | Range | Default | What it does |
| --- | --- | --- | --- |
| **Name** | up to 31 characters | `plant N` | Its name; two types can't share one. Applied when you leave the field. |
| **Shape** | **Grass**, **Bush**, **Tree (broadleaf)**, **Rock**, **Flower**, **Pine**, **Birch**, **Round tree**, **Spruce**, **Dead tree**, **Reed** | Grass | A built-in, generated plant. |
| **Model** | | none | A model of your own (`.gltf`, `.glb`), drawn instead of the shape. |
| **Material** | | none | A material for it. |
| **Grows on layer** | the world's terrain layers | the first | Where it is scattered (see [Terrain](editor/terrain#layers)). |
| **Density** | 0 to 100 per m² | 0.1 | How many plants per square metre. |
| **Lowest slope**, **Steepest slope** | 0 to 90 degrees | 0, 30 | The slopes it grows on. |
| **Lowest ground**, **Highest ground** | metres | the world's terrain heights | The heights it grows between. |
| **Clearance** | 0 to 1000 m | 0 | *Scattered plants of this type keep this far from plants placed by hand.* |
| **Smallest scale**, **Largest scale** | 0.01 to 100 | 0.75, 1.3 | The range of random sizes. |
| **Size** | 0.01 to 1000 m | 0.6 | Its height at scale 1. |
| **Colour** | | green | Its colour. |
| **Own stem colour**, **Stem colour** | | off | A stem or trunk colour of your own (for rocks: the moss). Off uses the shape's. |
| **In HLODs** | | off | Include it in the zone's distant view. |
| **Wind** | -1 to 10 | 0 | How much it sways: *0 = the shape's own sway, negative = rigid*. |
| **Detail 1 from**, **Detail 2 from** | 0 to 10000 m | 0 | The distances where it switches to simpler versions; 0 uses the shape's defaults. |
| **Fades out at** | 0 to 10000 m | 0 | Where it disappears: *0 = the shape's defaults for its size*. |

## Scatter

| Control | What it does |
| --- | --- |
| **Rescatter when a rule changes** | On by default: changing a type's rules scatters the editable zones again as you drag. |
| **Scatter foliage** | Scatters every type again over the active zone and its Full neighbours. Plants placed by hand stay. |
| **Plants** | How many plants the editable zones have. |
| **Planted by hand** | How many of those you placed. |

Scattering gives the same plants every time for the same ground and
rules. Plants don't follow the ground when you sculpt it: press **Scatter
foliage** after sculpting.

## Undo, selection and play mode

Each plant click, each erase drag, each scatter and each change to a type
is one undo step (a type change includes the rescatter it caused). Tool
and brush choices are not. The panel doesn't use the selection.

While the game runs, the viewport shows the game and the tools do
nothing. Plants reach a running game the next time you press Play.

## Next

- [Scatter foliage](worlds/foliage): the task guide.
- [Terrain](editor/terrain): the layers plants grow on.
