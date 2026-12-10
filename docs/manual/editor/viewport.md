---
title: Viewport
summary: Camera navigation, selection, the gizmos, every snapping option, dropping assets, the sky preview and what the viewport draws.
---

The **Viewport** is the 3D view of the world you're editing, like Unity's
Scene view. It shows the active zone and the zones loaded around it, lit
the way the game lights them. The task guide for moving around is [A tour
of the editor](start/editor-tour).

:::shot editor-viewport
The viewport on the Entrance Hall with the snapping toolbar at the top left, the selected portal to the Meadow with the Move gizmo, the active zone's accent outline and dashed placement limit
caption: The viewport, with a selected entity and its Move gizmo.
:::

## Open it

**View > Viewport**. It fills the middle of the default layout.

## Move the camera

The camera moves while the mouse is over the viewport.

| Mouse and keys | What it does |
| --- | --- |
| Right button, held, and move | Look around. |
| W, S (right button held) | Fly forward and back. |
| A, D (right button held) | Fly left and right. |
| E, Q (right button held) | Fly straight up and down. |
| Left Shift (right button held) | Fly four times as fast. |
| Middle button, drag | Pan. |
| Wheel | Move forward and back, 3 m a notch. |
| Wheel (right button held) | Change the fly speed: each notch up flies a fifth faster, each notch down a fifth slower, from 1 to 500 m/s. The viewport shows the new speed for a moment. |
| F | **Focus Selection**: puts the selection 8 m in front of the camera, keeping its direction. |

The fly speed starts at 20 m/s (four times that with Shift) and stays as
you set it until the editor closes. The field of
view is 60 degrees. Switching to another zone of the same world keeps the
camera where it is; switching world moves it over the new zone.

## Select

Click an entity to select it; click empty space to clear the selection.
Picking uses each entity's bounding box. There is one selection at a time:
no box select and no Shift or Ctrl selection. The selected entity is
outlined in the accent colour.

Entities of other zones are locked. Clicking one opens a message: *"NAME"
belongs to zone ... Entities from other zones are locked.*, with **Make
this zone active** (switches to its zone and selects it) and **Close**.

## Gizmos

The selected entity of the active zone shows a gizmo. **W**, **E** and
**R** (or the toolbar buttons, or **Tools > Move**, **Rotate**, **Scale**)
switch between:

| Gizmo | Drag | What it does |
| --- | --- | --- |
| **Move** | an axis tip (a dot) | Moves along that axis. |
| **Rotate** | an axis (the rings show the three axes) | Turns around that axis: drag left and right. |
| **Scale** | an axis tip (a square) | Scales along that axis, down to 0.01. |

The gizmo's axes are the world's X (red), Y (green) and Z (blue); there is
no local mode and no plane or free handles. It keeps the same size on
screen. A drag goes on while you hold the button, even outside the
viewport, and the whole drag is one undo step (*Move*, *Rotate* or
*Scale*).

### The placement limit

What you place belongs to the active zone, so it must stay inside the
zone's *placement limit*: its cells plus their overlap, drawn as a dashed
box. A move or scale that would take an entity's box past it stops at the
edge, the face it hit turns red, and the tooltip says *Placement blocked at
the ... face of ...'s placement limit*. To build further, make the
neighbouring zone active.

## Snapping {#snapping}

The toolbar at the top left of the viewport:

| Control | Range | Default | What it does |
| --- | --- | --- | --- |
| **Grid snapping** | | on | Moving snaps the dragged coordinate to the grid. The magnet in the main toolbar is the same switch. |
| Grid unit | 0.05 to 64 m | 1 m | The grid step. The grid on the active zone's floor is drawn every 8 units. Goes back to 1 m when you switch world. |
| **Rotation snapping** | | on | Rotating turns in steps. |
| Rotation step | 1 to 90 degrees | 15 | The step. |
| **Scale snapping** | | off | Scaling changes the dragged axis in steps, never below one step. |
| Scale step | 0.01 to 10 | 0.1 | The step. |
| Object snap | **No object snap**, **Vertex**, **Edge**, **Face**, **Pivot** | No object snap | While moving, snaps to the nearest corner, edge, face or centre of another entity's bounding box, within two grid units. Wins over grid snapping. |
| **Align to surface** | | off | With **Face** snapping, turns the moved entity so its up matches the face it snaps to. |
| **Sky preview (the world's sky behind the scene)** | | off | Draws the world's sky behind the scene, at the Environment panel's preview time. Off, the background is plain but the sky still lights the scene. |

Object snapping works on bounding boxes, not on the mesh, so **Vertex**
and **Edge** mean the box's corners and edges. Snap settings aren't saved
with the project.

Editor extensions can add their own tool buttons after these (see [Editor
extensions](gameplay/extensions)).

## Drop assets

Drag from the [Assets](editor/assets) panel into the viewport:

- **a model** is placed on the surface under the mouse, standing on it,
  named after its file and selected. It gets a **Static Mesh**, or for a
  skinned model an animation rig, a skinned mesh and an animator. One
  undo step. If it would cross the placement limit it is placed at the
  edge (*Placed ... at the edge of the placement limit*).
- **a material** is assigned to the mesh under the mouse (*Drop materials
  on a mesh* when there is none).
- **a prefab** (`.kprefab`) is placed as a new instance, its root on the
  surface under the mouse, and selected. One undo step. See
  [Prefabs](gameplay/prefabs).
- anything else says *Only models and prefabs can be placed; drop ... on
  an Inspector field*.

Files dropped from your file manager are imported into the project; a
model dropped over the viewport is placed once it is ready.

## What it draws

| Overlay | Meaning |
| --- | --- |
| Accent box | The active zone's cells. |
| Dashed box | The placement limit. |
| Blue and grey outlines | Zones loaded in full and as distant views around it. Surfaces of Full zones are tinted blue. |
| Grid | On the active zone's floor, every 8 grid units. |
| Coloured stars | Lights, in their colour. A selected light shows its range or cone. |
| Wire boxes with square handles | Size fields (a collider's box, a water volume): drag a handle to resize both sides at once, one undo step. |

The Build, Terrain, Foliage and animation tools, splines and portals draw
their own overlays while they are in use (see their pages).

The viewport is lit by the world's environment and, when **Light the
viewport with the scene's lights** is on in the **Environment** panel, by
the scene's lights and light probes. There are no other view modes
(wireframe, unlit).

## Play mode

While the game runs, the viewport shows the game inside a frame, and the
toolbar, gizmos and overlays are gone. The game gets the keyboard and the
mouse while the mouse is over it. See [Play mode](editor/play).

## Next

- [Outliner](editor/outliner) and [Inspector](editor/inspector).
- [Keyboard shortcuts](editor/shortcuts).
