---
title: Physics queries and triggers
summary: Find what is in front of the player with a ray, react to things entering a trigger, gather the bodies in a sphere, push them, and notice hard collisions.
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
| Find every body in a sphere | `kly_overlap_sphere(s, centre, radius, out, max)` | `Physics.OverlapSphere` |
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

## Limitations

- There is no shape cast (box or capsule sweep), no ray that returns every
  hit, and no layer mask for queries. The **Layer** on a Rigid Body
  decides what collides, not what a ray sees.
- Rays don't see the player's character controller: it isn't a body.
  Use `kly_distance` to the player instead.

See [Known issues](reference/known-issues).

## Troubleshooting

| You see | What to do |
| --- | --- |
| *nothing to push* facing a crate | The ray starts 1.2 m up; a small crate may be under it. Lower the `1.2f`, or raise `Reach`. |
| The trigger never fires | It needs a **Rigid Body** with **Sensor** and a **Collider**, and the box has to overlap where you walk. |
| A crate doesn't move when pushed | Its **Motion** must be *Dynamic* and its **Mass** above 0. |

## Next

- [Spawn and destroy entities](gameplay/spawning): make crates on the fly.
- [Scripts and components](gameplay/components): triggers for pickups.
- [Scripting reference](gameplay/scripting#physics): every physics call.
