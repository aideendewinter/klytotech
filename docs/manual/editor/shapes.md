---
title: Shapes
summary: The built-in grey-box shapes (cube, sphere, cylinder, capsule, plane and ramp), how to add them in the editor and from scripts, their sizes, colliders and material.
---

Shapes are six models every project has without a file: **Cube**,
**Sphere**, **Cylinder**, **Capsule**, **Plane** and **Ramp**. Use them to
block out a level in the editor (grey-boxing) before there are models for
it: floors, walls, steps, ramps and stand-ins for props. A built game draws
them and collides with them like any model, and ships no file for them.

## Add a shape

Choose **Edit > Shape** and a shape, or click **Shape** at the top of the
[Outliner](editor/outliner) and pick one. The command palette has them too
(`shape.cube`, `shape.sphere`, `shape.cylinder`, `shape.capsule`,
`shape.plane`, `shape.ramp`).

The new entity is centred 10 m in front of the viewport camera, inside the
active zone (the zone is created on the first edit, as for **Create
Entity**), clamped to the zone's placement limit, and selected. It is
named after the shape: *Cube*, then *Cube_2*, *Cube_3* and so on while the
name is taken. It has:

| Component | Value |
| --- | --- |
| `KlyTransform` | The position, no rotation, scale 1. |
| `KlyStaticMesh` | `asset` the built-in model, `mesh` 0, no `material`. |
| `KlyCollider` | The collider that fits the shape (table below). |
| `KlyRigidBody` | A static body (`motion` *Static*, friction 0.2, gravity factor 1). |

Adding a shape is one undo step.

Move, rotate and scale it with the [viewport](editor/viewport) gizmo or the
[Inspector](editor/inspector) like any entity.

## Sizes

Every shape is centred on its entity's position. Sizes are in metres at
scale 1:

| Shape | Size | Collider |
| --- | --- | --- |
| Cube | 1 x 1 x 1 | Box, half extents 0.5 0.5 0.5 |
| Sphere | 1 across (32 segments, 16 rings) | Sphere, radius 0.5 |
| Cylinder | 1 across, 1 tall, along Y (32 segments) | Cylinder, radius 0.5, half height 0.5 |
| Capsule | 1 across, 2 tall: a 1 m cylinder between two half spheres | Capsule, radius 0.5, half height 0.5 |
| Plane | 1 x 1 in X and Z, facing up (+Y), seen from above only | Box 1 cm thick, half extents 0.5 0.005 0.5 |
| Ramp | A 1 x 1 x 1 wedge: the slope rises from the front bottom edge (+Z) to the back top edge (-Z) | Convex hull of the ramp model |

Walking forward (towards -Z) climbs an unrotated ramp; rotate it about Y
to face it another way. The cube, plane, ramp and the cylinder's caps
have flat normals; the sphere, the capsule and the cylinder's side are
smooth.

The collider scales with the shape: its sizes are in the entity's own
units, so a cube scaled to 4 x 1 x 4 keeps half extents 0.5 0.5 0.5 and
collides as a 4 x 1 x 4 box, and a scaled ramp's hull is scaled the
same way. A sphere's radius follows its largest scale, and a capsule's
or cylinder's radius the larger of X and Z (their height follows Y), so a
sphere or capsule scaled unevenly collides as the round shape that holds
it rather than an exact squashed one. See
[Collider sizes and scale](gameplay/physics#collider-sizes-and-scale).

## The grey-box material

The shapes are drawn with a light grey 1 m grid with a faint 0.5 m
checker. A shape's texture coordinates are in metres, and a scaled shape
that stands still (a static body, or no body) keeps a 1 m grid: a cube
scaled to 4 x 1 x 4 shows 4 x 4 squares on top, not one stretched square.
Curved surfaces use the mean of the X and Z scales around them and the Y
scale along them, so a sphere scaled unevenly stretches a little.

Shapes that move (a body that isn't static, or `KlyDynamic`) are drawn on
their own and keep the grid of the unscaled shape.

To use another look, set `KlyStaticMesh.material` to a material asset
(`.kmat`, see [Shader-graph materials](look/shader-graphs)); every part
of the shape is then drawn with it.

## Change the shape

The Inspector's `KlyStaticMesh` **asset** picker lists the shapes after
the project's models, as *Built-in: Cube*, *Built-in: Sphere* and so on.
Pick another to swap the mesh; set the `KlyCollider` to match (its
**asset** picker lists them too, for a convex hull or mesh collider of a
shape). Every Inspector field that takes a model lists them.

## From scripts

`kly/assets.h` names the shapes (`KLY_BUILTIN_CUBE`, ...,
`KLY_BUILTIN_RAMP`) and their model GUIDs (`KLY_BUILTIN_MODEL_CUBE`, ...,
`KLY_BUILTIN_MODEL_RAMP`); scripts see them through `kly/script.h`.
`kly_spawn_shape` makes one in the script's zone:

```c
/* a 1 m crate that falls, 2 m above this entity */
KlyVec3 at = kly_transform(s)->pos;
at.y += 2.0f;
kly_spawn_shape(s, KLY_BUILTIN_CUBE, at, KLY_MOTION_DYNAMIC);
```

It gives the entity the same components as **Edit > Shape**, with a rigid
body of the motion you pass, plus `KlyDynamic` so that it is drawn (static
meshes are only gathered when a zone loads). `kly_builtin_shape_collider`
(`kly/runtime.h`) returns the collider for a shape, for code that builds
entities itself. See [Spawn and destroy entities](gameplay/spawning).

## In files

Zone files store a shape like any model reference: the GUID in
`KlyStaticMesh asset=` (and `KlyCollider asset=` for the ramp). The
shapes' GUIDs are fixed and reserved: no asset of a project gets one.
They are listed under [File formats](reference/formats#builtin-models).

## Next

- [Outliner](editor/outliner): the **Shape** button.
- [Menus](editor/menus#edit): **Edit > Shape**.
- [Physics queries and triggers](gameplay/physics): bodies and colliders.
