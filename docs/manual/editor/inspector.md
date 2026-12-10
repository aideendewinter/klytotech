---
title: Inspector
summary: The selected entity's name and components, every kind of field, Add Component, and how edits undo and reach a running game.
---

The **Inspector** shows the selected entity: its name and its components,
with a field for each value, like Unity's Inspector. Components are the
engine's (**Transform**, **Rigid Body**, **Collider**, ...) and your
scripts' (see [Scripts and components](gameplay/components)).

:::shot editor-inspector
The Inspector on the Entrance Hall's portal: the name, GUID and zone, the Transform, Portal and Collider components with their fields, and the Add Component button
caption: The **Inspector** on a selected entity.
:::

## Open it

**View > Inspector**. It is open in the default layout, on the right.
With nothing selected it says *Select an entity in the viewport or the
outliner.* When you last clicked a node in the **Graph** panel, it shows
that node's properties instead.

## The header

| Row | What it does |
| --- | --- |
| Name | The entity's name, in bold. Changes show as you type; the rename is one undo step when you leave the field. |
| **GUID** | The entity's permanent ID, with a copy button. |
| **Zone** | The zone it belongs to. |
| **Parent** | Its parent's name, when it has one (read-only). |

An entity of a [prefab](gameplay/prefabs) instance has a **prefab bar**
under these rows; see [Prefabs](#prefabs).

An entity of another zone is locked: *Locked: this entity belongs to zone
...*, with **Make this zone active**. Its fields are greyed and can't be
changed.

## Components

Each component is a section with its name, open at first. Names are made
readable (`KlyRigidBody` shows as **Rigid Body**, your `JacDoor` as **Jac
Door**); hover a component or a field to see the name your code uses.

| Control | What it does |
| --- | --- |
| Right-click the header | **Remove component** and **Reset to defaults** (sets every field to its starting value). |
| **Edit Script** | On a script component: opens `scripts/NAME.c` in the **Code** panel. |
| Key icon beside a field | Adds an animation key for the field at the time cursor (see below). |

Some components add their own controls under their fields: a portal's
link (see [Portals and Links](editor/portals)), a light probe's fit and
bake buttons (see [Environment and sky](editor/environment)). Editor
extensions can draw a component their own way.

A component saved in the zone that no loaded type reads (a script whose
module isn't built, say) shows as *NAME (unknown, kept)*: it is saved
exactly as it was written.

### Add Component

**Add Component** at the bottom lists, in order:

1. **New Script...**: a name (default `NewScript`), with the file it
   writes (`scripts/NAME.c`), and **Create and Add**: writes the script,
   builds it and adds it once it is built.
2. **Search components**: a search field, ready to type in as the list
   opens.
3. **Scripts**: your project's script components.
4. **Components**: the engine's components.

Components the entity already has aren't listed. Typing in **Search
components** keeps only the scripts and components whose name contains
the text, upper and lower case alike (the name shown, such as *Rigid
Body*, or the type's name, such as `KlyRigidBody`); **Enter** adds the
first one listed. With no match the list says *No component matches
"TEXT".*
A new component starts with zero values, except a **Rigid Body**, which
has gravity and may sleep, a **Water** component, which is a 10 × 10 m
pool 2 m deep, and a **Sound Emitter**, which plays its sound at full
volume when the game starts, heard from 1 m out to 30 m (see [Play sounds
from scripts](gameplay/sounds)). While an entity with a spatial Sound
Emitter is selected, the viewport draws its **Min Distance** (solid) and
**Max Distance** (dashed) as spheres around it.

## Fields

| Value | Field |
| --- | --- |
| On/off | A checkbox. |
| Whole number | A number you drag or type; with its range and units when the component gives them. |
| Number | A number you drag (speed fits the range) or Ctrl+click to type; kept within its range. |
| Choice | A list of named values. |
| Text | A text field, up to 255 characters. |
| Vector | One number per axis, with **X** (red), **Y** (green), **Z** (blue) and **W** labels you can drag to scrub. |
| Colour | A colour swatch that opens a picker. |
| Rotation | Three angles in degrees: X (pitch), Y (yaw), Z (roll). |
| Flags | A checkbox per flag. |
| Physics layer | A list of the layers by name: *Auto*, the built-in ones and the game layers named in **Project Settings > Physics layers**. A Rigid Body's **Layer**. |
| Layer mask | A list with a checkbox per layer and **Everything** (all of them, the default). A Rigid Body's **Collides With**: the body only meets bodies on the ticked layers. |
| Group of values | A tree you open. |
| List | *Name (count)*, closed at first: **+** adds an element at the end, the trash button removes the last one. |
| Entity, zone or asset | A picker (below). |

### Pickers

A field that refers to an entity, a zone or an asset opens a list with a
**Search** box (upper and lower case alike) and **(none)**. Images and
materials show thumbnails. Next to it:

| Button | What it does |
| --- | --- |
| Crosshair | **Pick an entity in the viewport or the outliner**, or **Pick a zone on the Zone Map** (which opens the Zone Map). The Inspector says what to click; **Esc** cancels. |
| Copy | Copies the value as files store it. |
| Pencil | On a material: **Edit this material (Material panel)**. |

You can also drag an asset from the **Assets** panel onto an asset field
(*That asset doesn't fit ...* when it is the wrong kind).

Model fields (`KlyStaticMesh` **asset**, `KlyCollider` **asset**) also
list the built-in shapes after the project's models, as *Built-in: Cube*,
*Built-in: Sphere* and so on (see [Shapes](editor/shapes)).

### Positions and sizes

A position field that a script marks as a place in the world has **Pick
position in viewport**: click it, then click in the viewport (*Click the
position of ... (Esc cancels)*). When the position belongs to another
zone, the editor shows that zone from above for the click and comes back
afterwards. One undo step.

A size field (half extents: a box collider, a water volume) draws a wire
box with square handles in the viewport; drag a handle to resize. One
undo step per drag.

### The key icon

Fields that can be animated have a key icon: grey when the open clip
doesn't animate the field, green when it does, yellow when there is a key
at the time cursor. Click it to add or update a key; the editor makes a
clip for the entity if it has none. See the **Animation** panel.

## Prefabs {#prefabs}

On an entity of a prefab instance, the prefab bar reads *Prefab
prefabs/NAME.kprefab* (and *Part of an instance* on a child) and counts
the entity's **overrides**: fields whose value differs from the
prefab's, and components added or removed. The root's position, rotation
and name are never overrides.

| Control | What it does |
| --- | --- |
| Arrow by a field's name | Shown on an overridden field, at the end of its name: sets it back to the prefab's value. |
| **Revert** in a component's header | Shown when the component has overrides: all its fields back to the prefab's; a component the instance added is removed. |
| **Select Root** | On a child: selects the instance's root. |
| **Open** | Opens the prefab to edit (as double-clicking it in Assets). |
| **Apply** | Writes this instance to the prefab file. Every other instance takes the change and keeps its own overrides. |
| **▾** beside Apply | On an entity of a [nested prefab](gameplay/prefabs#prefabs-inside-prefabs): Apply to one of the prefabs it is part of, outermost first. Apply alone writes the outermost; the inner prefab is written only from here. |
| **Revert All** | Every override of this entity; on the root, of the whole instance, bringing back children you deleted. |
| **Unpack** | Removes the link: the entities stay as they are. |

While a prefab is open to edit, the bar reads *Editing prefab ...* with
**Save Prefab** (writes it, and updates every instance) and **Close
Prefab** (removes the instance you edited). Reverting and unpacking are
undo steps; saving a prefab changes its file, which undo doesn't take
back.

## Undo, selection and play mode

Each change is one undo step (a whole drag is one), named after the
component, such as *Edit KlyTransform*; so are adding, removing and
resetting a component. The Inspector always shows the selection of the
viewport and the Outliner.

While the game runs, the top of the Inspector has a switch:

| Choice | What the Inspector shows |
| --- | --- |
| **Game** (the default) | The selected entity's components and scripts as the game has them, refreshed four times a second. Read-only while the game runs. Right-click a field for **Watch Component.field**, which pins it to the Play panel's Watch list. While the game is paused, fields can be edited: each change goes to the game only, as a debug edit that a recording keeps. |
| **Scene** | The scene, editable as usual. Changes to the selected entity (its fields, components added or removed) reach the running game at once. They are ordinary edits: they stay when you stop, and **Undo** takes them back, in the game too. |

*This entity isn't in the game now* means the game destroyed it, or its
zone isn't loaded. See [Play mode](editor/play) and [Debug a
script](gameplay/debugging).

## Next

- [Scripts and components](gameplay/components): components of your own.
- [Outliner](editor/outliner) and [Viewport](editor/viewport).
