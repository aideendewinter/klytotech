---
title: Physics queries and triggers
summary: Find what is in front of the player with a ray, sweep shapes and filter by layer, react to things entering a trigger, gather the bodies in a sphere, push them, and notice hard collisions.
time: 30 minutes
needs: Respond to input (gameplay/input)
---

Physics in Klytotech works like in Unity: an entity with a **Rigid Body**
and a **Collider** is a body; a **Dynamic** one falls and gets pushed
around, a **Static** one stays put, and a body with **Sensor** ticked is a
trigger that only reports what touches it. Your scripts react to contacts
with callbacks and ask questions with queries.

In this guide you write four small scripts for the example's Entrance
Hall: Jac shoves the crate in front of them, an alarm notices Jac walking
into a doorway, a shockwave throws every crate nearby, and a crate warns
when it lands hard.


## The parts you use

| To | Use | Unity |
| --- | --- | --- |
| Find the first body along a line | `kly_raycast(s, origin, dir, max_distance, &hit)` | `Physics.Raycast` |
| Find every body along a line | `kly_raycast_all(s, origin, dir, max_distance, &filter, hits, max)` | `Physics.RaycastAll` |
| Sweep a shape along a line | `kly_sphere_cast`, `kly_capsule_cast`, `kly_box_cast` | `Physics.SphereCast`, `CapsuleCast`, `BoxCast` |
| Find every body in a sphere | `kly_overlap_sphere(s, centre, radius, out, max)` | `Physics.OverlapSphere` |
| Find every body in a box or capsule | `kly_overlap_box`, `kly_overlap_capsule`, `kly_overlap` | `Physics.OverlapBox`, `OverlapCapsule` |
| Only some layers, or the player too | a `KlyHitFilter` (below) | `layerMask`, `QueryTriggerInteraction` |
| Push a dynamic body | `kly_add_force(s, e, force, torque)` | `AddForce`, `AddTorque` |
| Know something entered a trigger | `on_trigger_enter`, `_stay`, `_exit` | `OnTriggerEnter` ... |
| Know something hit this body | `on_collision_enter`, `_stay`, `_exit` | `OnCollisionEnter` ... |

Positions in queries are relative to this entity's zone, like
`kly_transform(s)->pos`. A ray starts at `origin`, goes along `dir` (any
length; the engine normalises it) and ignores the entity running the
script. A hit (`KlyHit`) has the `entity` (0 for terrain and tiles), the
`point`, the surface `normal` and the `distance`.

## Set up the hall

:::steps
### Some crates
Drag `crate` from the Assets panel's `kit` folder into the hall three
times, a few metres in front of where Jac starts. On each, add **Rigid
Body** (keep **Motion** at *Dynamic*, set **Mass** to `20`) and
**Collider** (**Type** *Box*, **Half Extents** about the crate's size).
A dynamic body falls with gravity and comes to rest.

### Actions
In **View > Input Map** add two button actions: `interact` on **F**
and `blast` on **B** (see [Respond to input](gameplay/input)).
:::

## Push what's in front

:::steps
### The script
**File > New Script...**, name it `Pusher`, and write:

:::snippet snippets/gameplay-physics.c#push
:::

### Try it
Press **F5**, walk up to a crate and press **F**. It slides away and the
Console says how far it was. Press **F** facing a wall and it says the
wall doesn't move.
:::

`kly_add_force` acts during the next physics step only (one tick, 1/60 s
by default), so to change a body's speed by `shove` it pushes with mass
times speed divided by the step. Keep pushing every tick for a steady
force, like Unity's `ForceMode.Force`.

## A trigger

:::steps
### Make the doorway a sensor
Create an entity (**Edit > Create Entity**) in the hall's doorway, name it
`doorway`, and add **Rigid Body** with **Motion** *Static* and **Sensor**
ticked, and a **Collider** of **Type** *Box* covering the doorway. Drag
the box's handles in the viewport to size it.

### The script
With `doorway` selected, **Add Component > New Script...**, name it
`Alarm`:

:::snippet snippets/gameplay-physics.c#alarm
:::

### Try it
Play and walk through the doorway: *intruder in doorway*, then *all
clear* once you've left.
:::

Trigger callbacks run on both sides: the sensor's scripts get the entity
that came in, and that entity's scripts get the sensor. A sensor never
blocks anything.

## Everything in a radius

Create an empty entity in the middle of the hall, name it `blast`, and
give it this script with **Add Component > New Script...**. The blast
comes from where the entity stands:

:::snippet snippets/gameplay-physics.c#shockwave
:::

`kly_overlap_sphere` writes up to `max` entities and returns how many
overlap, which can be more; that's why the loop stops at 32. They come in
the same order every run.

## Hard landings

Put this on one of the crates and push it off something high:

:::snippet snippets/gameplay-physics.c#landing
:::

Contacts are reported after the physics step, when the hit has already
slowed the body down. So the script remembers the speed in `on_update`,
before the step, and compares that. `c->normal` points from this body
towards the other, and `c->point` is where they touch, relative to this
entity's zone.

## When callbacks run

Within a tick, scripts' `on_update` runs first, then the physics steps,
then every contact is delivered: world by world, pair by pair in a fixed
order, the first body's scripts, then the second's. So a force you add
in `on_update` acts in the same tick, and the contacts you hear about
are the ones it caused. The order never changes between runs, which is
what keeps [replays](gameplay/replays) exact.

## Every hit, shapes and layers

`kly_raycast` stops at the first body. The calls below find them all,
sweep a shape instead of a line, and choose what they see with a
**filter**:

```c
int32_t enemies = kly_layer(s, "Enemies"); /* -1 if no layer has that name */
KlyHitFilter f = { .mask = KLY_LAYER_BIT(KLY_LAYER_STATIC) | (enemies > 0 ? KLY_LAYER_BIT(enemies) : 0),
                   .characters = true };
```

| Filter field | What it does |
| --- | --- |
| `.mask` | The layers the query sees, as `KLY_LAYER_BIT(layer)`s. 0 (or no filter, `NULL`) sees every layer but **Sensor**; add `KLY_LAYER_BIT(KLY_LAYER_SENSOR)` to find triggers. |
| `.characters` | Also hit character controllers, such as the player. They aren't bodies, so queries pass through them otherwise. They are on the **Character** layer, so a mask must include it. The runtime's player also has a kinematic body on that layer, which queries hit unless the mask leaves the layer out. |

A cast writes up to `max` hits and returns how many there are. Hits come
nearest first, each entity once, at its nearest point. Hits at the same
distance (within 0.1 mm) are ordered by the entity's GUID, with terrain
and tiles after entities. The order is the same on every machine and
with any number of worker threads, so it is safe in
[replays](gameplay/replays). A shape that starts inside something hits it
at distance 0. Overlaps return the entities touching the shape, ordered
by GUID, and leave terrain and tiles out.

This guard sweeps a sphere the size of a head down its line of sight. It
sees walls, the Enemies layer and the player, but not crates:

:::snippet snippets/gameplay-physics.c#sweep
:::

An overlap with only the Character layer tells you who stands in a
doorway, without a sensor:

:::snippet snippets/gameplay-physics.c#overlap
:::

Capsule shapes stand along the rotation's Y axis. `half_height` runs from
the centre to each end sphere's centre, as on a Collider.

### Layers

A Rigid Body's **Layer** is *Auto* (from its Motion), one of the built-in
layers (**Static**, **Dynamic**, **Kinematic**, **Sensor**, **Character**)
or one of the ten game layers, 6 to 15. Name the game layers in
**Project Settings > Physics layers**; the Inspector's Layer list then
shows the names, and `kly_layer(s, "Enemies")` finds one from a script
(-1 if there is none). The same section has a grid of which layers
collide: untick a pair, such as *Enemies* and *Pickups*, and bodies on
those layers pass through each other.

A body's own **Collides With** narrows that further. It has a box for
each layer, and *Everything* by default. A body collides with another
only when each one's Collides With includes the other's layer. Use it
for a ghost that walks through walls (untick *Static*) without making a
new layer.

Layers and masks are part of the scene and of saves, and they decide
collisions and queries the same way in every run.

## Collider sizes and scale

A Collider's sizes are in its entity's own units: they scale with the
entity's **Transform** scale. A crate model 1 m across with half extents
0.5 0.5 0.5 still fits when you scale the entity to 0.4, and a cube
scaled to 4 x 1 x 4 collides as a 4 x 1 x 4 box. Size a collider to the
unscaled model and scale the entity, not the collider.

| Collider | How scale applies |
| --- | --- |
| Box | Each half extent by the scale on its axis. |
| Sphere | The radius by the largest of the three scales. |
| Capsule, Cylinder | The radius by the larger of the X and Z scales, the half height by Y. |
| Convex Hull, Mesh, Heightfield, Compound | The shape made from the model, scaled on each axis. |

Spheres and capsules stay round: scaled unevenly, they become the round
shape that holds the scaled one. A compound whose parts are rotated takes
the nearest scale it can. A negative scale counts as its size (colliders
are never mirrored), and a zero one as a very thin collider. Changing an
entity's scale while the game runs makes its body again, keeping its
velocity, like changing its Collider.

The scale is the entity's own `KlyTransform.scale`. A character
controller (`KlyCharacterBody`, the player's walking capsule) has its own
radius and height and ignores the scale.

## Troubleshooting

| You see | What to do |
| --- | --- |
| *nothing to push* facing a crate | The ray starts 1.2 m up; a small crate may be under it. Lower the `1.2f`, or raise `Reach`. |
| The trigger never fires | It needs a **Rigid Body** with **Sensor** and a **Collider**, and the box has to overlap where you walk. |
| A crate doesn't move when pushed | Its **Motion** must be *Dynamic* and its **Mass** above 0. |
| A cast with a mask misses a body | Check the layer's name in **Project Settings > Physics layers**: `kly_layer` returns -1 for a name it doesn't know. A body on *Auto* is on Static, Dynamic or Kinematic by its Motion, not on a game layer. |
| A scaled entity's collider is too big or too small | Collider sizes scale with the entity. Size the collider to the unscaled model (a 1 m cube has half extents 0.5) and let the scale do the rest. |
| A cast never finds the player | Set `.characters = true`, and include `KLY_LAYER_BIT(KLY_LAYER_CHARACTER)` when you give a mask. |

## Next

- [Spawn and destroy entities](gameplay/spawning): make crates on the fly.
- [Scripts and components](gameplay/components): triggers for pickups.
- [Scripting reference](gameplay/scripting#physics): every physics call.
- [Inspector](editor/inspector) and [Project Settings](editor-tools/project-settings): the Layer and Collides With fields, and the layer names.
