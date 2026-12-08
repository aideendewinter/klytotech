---
title: Rig Setup
summary: Every control of the Rig Setup panel, where you give a rig constraints, drivers, follow-path splines and external targets.
---

The **Rig Setup** panel adds behaviour to a character's skeleton that
runs on top of its animation: constraints (IK on the legs, a head that
tracks a target, a bone that copies another's rotation, limits),
drivers (a bone or value computed by an expression from other values),
the splines a follow-path constraint rides, and external targets your
game moves. It is the Bone Constraints and Drivers of Blender, or Unity's
Animation Rigging package. The setup is saved in a file of its own, and
the entity's **Anim Rig** points at it.

:::shot tools-rig-setup
The Rig Setup panel on the greeter after New rig setup and Add constraint: an IK constraint on the Shoulder bone expanded with its type, owner, influence, target, chain length, iterations and solver rows, and the Drivers, Follow-path splines and External targets headers folded below
caption: The Rig Setup panel.
:::

## Open it

Choose **View > Rig Setup**. It is open by default, docked on the right.
It shows the setup of the selected entity's rig (its **Anim Rig**).

Before there is anything to edit, the panel says why:

| Message | What it means |
| --- | --- |
| *Select an entity with a rig (KlyAnimRig).* | The selection has no skeleton. |
| *The rig's skeleton isn't in the animation library.* | The model's skeleton isn't loaded (yet). |
| *This rig has no setup.* | Press **New rig setup** to make one. |
| *Rig setup ... isn't loaded.* | The setup file is missing or can't be read. **New rig setup** makes a fresh one. |
| *The rig setup doesn't resolve against its skeleton.* | The setup names bones the skeleton doesn't have. |

With a setup, the panel names the entity and the setup, then four
sections you fold open.

## Constraints

Each constraint is a row, *number, type and* **on** *bone*. Open it to
edit it:

| Field | What it does |
| --- | --- |
| **type** | The kind of constraint (list below). |
| **owner** | The bone it acts on. |
| **influence** | How much it applies, 0 to 1. |
| **space** | For copy and limit constraints: **World**, **Local (with parent)**, **Pose**, **Custom** (adds **space frame**: another bone to measure in) or **Local (rest)**. |
| **target** | What it aims at or copies (not on limit or follow-path constraints): **None**, **Bone** (with **bone** and **head / tail**), **External** (with **target**, one of the setup's external targets, *(new target)* to add one) or **Point** (a fixed **point**). |

Then the fields of its type:

| Type | What it does | Fields |
| --- | --- | --- |
| **IK** | Bends a chain of bones so its end reaches the target. | **chain length** (0 to 64), **iterations** (1 to 256), **solver** (**Auto**, **Two bone**, **CCD**, **FABRIK**), **pole**, **pole angle**, **stretch** |
| **Copy Location**, **Copy Rotation**, **Copy Scale** | Copies the target's transform. | **axes** (x, y, z), **invert**, **offset** |
| **Limit Location**, **Limit Rotation**, **Limit Scale** | Keeps the bone within a range. | **use min** per axis, **use max**, **min**, **max** |
| **Limit Distance** | Keeps the bone at a distance from the target. | **distance (0 = capture)**, **mode** (**Inside**, **Outside**, **Surface**) |
| **Damped Track**, **Track To** | Points the bone at the target. | **track axis**, **up axis** (X, Y, Z, -X, -Y, -Z) |
| **Stretch To** | Points the bone at the target and stretches it to reach. | **rest length (0 = capture)**, **bulge** |
| **Child Of** | Parents the bone to the target. | **inherit** location, rotation, scale |
| **Follow Path** | Moves the bone along a spline. | **spline** (one of the follow-path splines below), **offset**, **forward axis**, **up axis**, **follow curve**, **zone frame** |

**Remove constraint** deletes it. To add one, pick the type in the list
at the bottom of the section and press **Add constraint**: it goes on the
active bone in [pose mode](editor-tools/pose-mode), else on the first
bone. A value of 0 marked *capture* takes the distance or length the bone
has when the constraint starts.

In pose mode, IK constraints show their targets in the viewport as
magenta squares you can drag to try them.

## Drivers

A driver sets one channel from an expression, like Blender's drivers: a
corrective bone that turns as the elbow bends.

| Field | What it does |
| --- | --- |
| **driven channel**, **index** | The channel the driver sets, such as `bone:Shoulder.loc` index 0. |
| **expression** | The formula, using the variables below. An error shows under it as you type. |
| **var ... name** | A variable's name, used in the expression. |
| **type** | **Single property**, **Transform channel**, **Rotational difference** or **Distance**. |
| **property path**, or **from** and **to** | What the variable reads: a property path, or `bone:<name>` or an entity. |
| **index**, **channel**, **space** | Which component, which transform channel (**X Location** to **Z Scale**) and in which space. |

**Remove variable**, **Add variable** and **Remove driver** do what they
say. **Add driver** adds a driver on the active bone's location with the
expression `0`.

## Follow-path splines

The splines that **Follow Path** constraints can use. Each row is a
spline list (with its length, or *not in the library*) and **Remove**.
**Add spline** adds a row. Make splines in the [Splines
panel](editor-tools/splines).

## External targets

*A named target follows that entity; an unnamed one is set by game code
(kly_anim_set_target).*

| Control | What it does |
| --- | --- |
| **target ...** | The target's name. |
| **entity** | The entity it follows, chosen with the picker. |
| **Remove target** | Deletes it. |
| **Add target** | Adds one. |

## Shortcuts

| Key | What it does | When |
| --- | --- | --- |
| **Ctrl+S** | Saves the setup and the other documents. | Rig Setup focused |
| **Ctrl+Z**, **Ctrl+Y** | Undo, redo. | anywhere |

The panel has no keys of its own.

## Files and undo

- The setup is written back into the `.kanim` file it came from.
- **New rig setup** writes `assets/anim/rigs/<entity>.kanim` and points
  the entity's **Anim Rig** at it.
- Every edit, and every drag when you let go, is one undo step.

## Limitations

- **Rig Setup is the only animation panel with no command of its own**:
  open it from the **View** menu. See [Known
  issues](reference/known-issues).
- **Editor extensions can't edit rig setups**: unlike the other
  animation panels, Rig Setup has no functions in the editor API. See
  [Known issues](reference/known-issues).

## See also

- [Pose mode and onion skins](editor-tools/pose-mode): the IK handle and
  the constraint targets in the viewport.
- [Splines](editor-tools/splines): paths for **Follow Path**.
- [Import from Blender](look/blender): rigs and their clips.
- [Animation graphs](look/anim-graphs).
