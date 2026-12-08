---
title: Splines
summary: Every control of the Splines panel, and how to add, move and delete spline points in the viewport.
---

A spline is a curve through points you place in the scene: the track of
a dolly camera, the path of a follow-path constraint, anything that
should move along a line. The **Splines** panel lists the project's
splines and edits the open one; you shape it by clicking and dragging its
points in the viewport. It is like Unity's Splines package or a Bezier
curve object in Blender.

:::shot tools-splines
The Splines panel with anim/intro_dolly.kspline open beside the viewport showing the dolly track in the accent colour from the sitting room towards the greeter, its points drawn as handles
caption: The Splines panel and a spline in the viewport.
:::

## Open it

- Choose **View > Splines**. It is open by default, docked on the right.
- Double-click a `.kspline` file in the **Assets** panel.
- Choose **Tools > New Spline**, or press **New Spline** in the panel.
- Click a spline in the panel's list.

## Controls

From top to bottom:

| Control | What it does | Default |
| --- | --- | --- |
| Name box | The name for the next new spline. | `dolly` |
| **New Spline** | Writes `assets/anim/<name>.kspline`, a Catmull-Rom curve with two points 5 m ahead of the view, and opens it. | |
| Status | *Created ...* or *Could not write ...*. | |
| **Show every spline** | Draws every spline in the viewport, the open one in the accent colour and the others dimmed. Off, only the open one is drawn. | on |
| Spline list | Every `.kspline` under `assets/`. Click one to open it. A `*` marks unsaved changes. With none it says *No .kspline files under assets/.* | |

While a spline is open:

| Control | What it does | Range / default |
| --- | --- | --- |
| **Edit points in the viewport** | Lets you pick and drag the points in the viewport (below). | on |
| **Snap to surfaces** | Points you drag land on the surface under the mouse, raised by the offset next to it. | off; offset -100 to 100 m |
| **Type** | **Polyline** (straight lines), **Catmull-Rom** (a smooth curve through every point) or **Bezier** (smooth, with handles). | **Catmull-Rom** |
| **Closed** | Joins the last point to the first. | off |
| **Length** | The curve's length in metres (read-only). | |
| **Guid** | The spline's id (read-only). | |
| **Point** (plus icon) | Adds a point after the selected one (after the last when none is selected): halfway to the next point, or beyond the end. | |
| **Point** (trash icon) | Deletes the selected point. | |
| **Create Dolly Camera** | Adds a dolly camera on this spline, looking at the selected entity. It stays disabled until a timeline's camera track uses it. See [Cameras](editor-tools/cameras). | |
| Point rows | One per point: its number and position. Click a row to select the point. | |

The selected point's fields (*Click a point in the viewport (or a row
above) to edit it.* when none is selected):

| Field | What it does | Range |
| --- | --- | --- |
| **Position** | Where the point is. | |
| **Tilt** | The roll at this point, in degrees: a dolly camera on the spline banks by it. | -360 to 360 |
| **Handles** | Bezier only: **Auto** (the editor keeps the curve smooth), **Aligned** (the handles stay in a line) or **Free** (each handle on its own). | |
| **In**, **Out** | Bezier only: the handle positions. Greyed out while **Handles** is **Auto**. | |

Hover a field's name to see the name used in the file.

## In the viewport

These work while the Splines panel is open, **Edit points in the
viewport** is ticked and a spline is open.

| Action | What it does |
| --- | --- |
| Click a point | Selects it. Drag to move it. |
| Drag a Bezier handle | Reshapes the curve. Dragging an **Auto** handle makes the point **Aligned**. |
| **Ctrl**+click | Adds a point after the selected one. |
| **Shift**+click on the curve | Inserts a point there. |
| **Del** | Deletes the selected point. |

The open spline's file name is drawn at its first point.

## Shortcuts

| Key | What it does | When |
| --- | --- | --- |
| **Del** | Deletes the selected spline point | a point picked, editing points |
| **Ctrl+Shift+S** | Save All: writes your splines | anywhere |
| **Ctrl+Z**, **Ctrl+Y** | Undo, redo | anywhere |

## Files and undo

- **New Spline** writes `assets/anim/<name>.kspline` at once (with `_2`,
  `_3`, ... when the name is taken; an empty name makes `spline`).
- Your edits are written with **File > Save All**, or **Ctrl+S** while an
  animation panel such as the Timeline is focused.
- Every point added, moved, inserted or deleted, and every field you
  change, is one undo step.

The file format is in [Reference > File formats](reference/formats#kspline).

## Limitations

- **Ctrl+S with the Splines panel focused doesn't save splines**: it
  saves the scene only. Use **File > Save All** (**Ctrl+Shift+S**). See
  [Known issues](reference/known-issues).
- **X doesn't delete a spline point**; only **Del** does. See [Known
  issues](reference/known-issues).
- **While the panel is open with Edit points on, clicks on spline points
  go to the spline**, not to the objects behind them. Untick **Edit
  points in the viewport** or close the panel to select those. See
  [Known issues](reference/known-issues).
- **Position, In and Out don't show their unit**: they are metres. See
  [Known issues](reference/known-issues).

## See also

- [Cameras](editor-tools/cameras): dolly cameras on a spline.
- [Cutscenes and cameras](look/cutscenes#make-a-dolly-track): make a
  dolly track step by step.
- [Rig Setup](editor-tools/rig-setup): follow-path constraints.
- [Timeline](editor-tools/timeline): move a camera along a spline in a
  cutscene.
