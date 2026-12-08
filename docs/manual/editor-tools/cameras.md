---
title: Cameras
summary: Every control of the Cameras panel, the camera gizmos in the viewport, looking through a camera, and the commands that create cameras.
---

The **Cameras** panel lists every virtual camera in the loaded zones and
lets you look through one in the viewport, show or hide the camera
gizmos, and create the cameras a game and its cutscenes need. Cameras in
Klytotech work like Cinemachine in Unity: a **camera brain** is the
camera a view renders, and **virtual cameras** are shots the brain
switches and blends between. A cutscene shot is a disabled virtual
camera that a timeline's camera track turns to.

:::shot tools-cameras
The Cameras panel on the example listing player_camera (prio 10, fov 60) and intro_camera (prio 0, fov 50, disabled) with their Look through buttons, beside the viewport in the Entrance Hall showing both cameras' frustums, intro_camera's line to the greeter and its dolly track
caption: The Cameras panel and the camera gizmos.
:::

## Open it

Choose **View > Cameras**. It is open by default, docked at the bottom of
the editor.

## Controls

| Control | What it does | Default |
| --- | --- | --- |
| **Camera** list (plus icon) | Creates a camera of the kind you pick (below). | |
| **Show camera gizmos** | Draws the cameras in the viewport. | on |
| **Free camera** | Gives you back your own viewport camera: stops looking through a camera and turns off the Timeline's **Preview cameras**. | |
| Camera rows | One per virtual camera: its name (*(timeline)* after it when the Timeline is previewing through it), **Look through** or **Release**, and its priority and field of view, plus *disabled* for a disabled camera. | |

## Create a camera

Pick a kind in the **Camera** list, or choose it from the **Edit** menu.
The camera is created 3 m in front of the view, in the active zone, and
selected; the editor says *Created ...*.

| Camera list | Edit menu | What you get |
| --- | --- | --- |
| **Camera brain (main camera)** | **Create Camera Brain** | `main_camera`: the camera a view renders (field of view 60), blending between shots with ease in-out over 1 s. It is saved with the project, not one zone, and travels through portals. |
| **Third-person camera** | **Create Third-Person Camera** | `player_camera`: priority 10, follows the player at 4 m, turned by the `look_x` action. Saved with the project. |
| **Dolly camera** | **Create Dolly Camera** | `dolly_camera`: a disabled shot riding the spline open in the [Splines panel](editor-tools/splines) (else the first spline), field of view 50, looking at the selected entity. |
| **Look-at camera** | **Create Look-At Camera** | `look_at_camera`: a disabled shot where you made it, field of view 60, looking at the selected entity. |

A second camera of the same kind gets `_2`, `_3`, ... after its name.
The Splines panel's **Create Dolly Camera** button does the same as the
dolly camera here.

Dolly and look-at cameras are disabled so the brain never picks them on
its own; a timeline's camera track switches to them while a cutscene
plays. See [Timeline](editor-tools/timeline).

## Look through a camera

Press **Look through** on a row. The viewport takes that camera's
position, aim and field of view, and keeps following it every frame, so
you see a moving camera move. **Release** (or **Free camera**) puts your
own view back where it was.

When the Timeline's **Preview cameras** is on, the camera its camera track
shows at the cursor wins over the one you look through.

Looking through shows where a camera is and what it aims at. Damping,
blends, collision and the other camera behaviour run only when you play.

## Camera gizmos

With **Show camera gizmos** ticked, each virtual camera is drawn in the
viewport:

- a 1 m frustum with a tick on its top edge, in purple; the Timeline's
  live camera in the accent colour and the selected camera in a lighter
  accent; disabled cameras faded;
- a dot with the camera's name;
- a line to its look-at target and one to its follow target;
- a dolly camera's track;
- for a camera with a **Camera Deoccluder**: the line to its target (red
  where something blocks it), its radius and probe points (green clear,
  red blocked), and a label such as *clear, deocclude: pull forward*;
- for **Camera Group Framing**: a box around the group.

The camera you are looking through isn't drawn.

## Shortcuts

The Cameras panel has no keys of its own. **Ctrl+Z** undoes a camera you
created.

## Files and undo

Creating a camera is one undo step. Cameras are entities: they are saved
with the scene (**Ctrl+S** in the viewport, or **File > Save All**).
Looking through and the gizmo setting aren't saved.

## Limitations

- **Ctrl+S with the Cameras panel focused saves the scene only**, not
  timelines or splines you changed. Use **File > Save All**. See [Known
  issues](reference/known-issues).

## See also

- [Cutscenes and cameras](look/cutscenes): camera components, brains and
  blends, and a cutscene step by step.
- [Timeline](editor-tools/timeline): camera tracks and **Preview cameras**.
- [Splines](editor-tools/splines): dolly tracks.
- [8. The intro cutscene](walkthrough/cutscene).
