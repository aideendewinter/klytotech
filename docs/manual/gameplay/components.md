---
title: Scripts and components
summary: Coins that spin, are collected when the player walks into them and add to a score - three scripts that use fields, callbacks, triggers, other entities and each other.
time: 40 minutes
needs: Your first script (gameplay/first-module)
---

Everything in a zone is an **entity** with **components** on it: a
transform, a mesh, a collider, and the scripts you write. This is the same
idea as a GameObject and its components in Unity, or a node and its script
in Godot, flattened: an entity has no behaviour of its own, only the
components you give it.

In this guide you make coins for the example's Entrance Hall with three
small scripts: `Spin` turns a coin, `Pickup` notices the player walking into
it, and `Score`, on the player, adds up what was collected. Along the way
you meet every part of a script you'll use day to day.

## Components you already have

**Add Component** in the Inspector lists the project's scripts first, then
the engine's components. The Inspector shows each by a readable name; the
name in code, which your scripts use, shows when you hover over it. The
ones gameplay touches most:

| In the Inspector | In code | What it is for |
| --- | --- | --- |
| **Transform** | `KlyTransform` | Position, rotation and scale, in metres, relative to the entity's zone. |
| **Static Mesh** | `KlyStaticMesh` | Draws a model. Dragging a model from Assets onto the viewport adds it. |
| **Dynamic** | `KlyDynamic` | Says the entity moves: it is drawn where it is each frame, and changes zone when it crosses a border. |
| **Rigid Body** and **Collider** | `KlyRigidBody`, `KlyCollider` | Physics: a body (**Motion** Static, Kinematic or Dynamic; **Sensor** for a trigger) and its shape. A new Rigid Body falls with gravity. |
| **Water** and **Buoyancy** | `KlyWater`, `KlyBuoyancy` | A pond or pool (a box of water up to its top) and floating: a dynamic body with Buoyancy floats or sinks by its weight. See [Water, waves and wind](worlds/water). |
| **Light**, **Light Probe**, **Camera**, **Animator**, ... | `KlyLight`, `KlyLightProbe`, `KlyCamera`, `KlyAnimator` | Lights, light probes, cameras and animation; see the Look and content guides. |
| **Save Profile** | `SaveProfile` | Whether and how a save keeps the entity: see [Saves](gameplay/saves). |

Fields work the same way: **Half Extents** in the Inspector is
`half_extents` in code. Your scripts read and change all of these with the
same few calls.


## Make a coin

:::steps
### Place it
Drag `crate` from the Assets panel's `kit` folder into the hall, a few
metres in front of where Jac starts. Name it `coin`. In its **Transform**,
set **Scale** to `0.3` on all three axes.

### Make it a trigger
Add **Rigid Body**, set **Motion** to *Static* and tick **Sensor**. Add
**Collider**, set **Type** to *Sphere* and **Radius** to `1`. A sensor
doesn't block anything; it only reports what walks into it, like a Unity
collider with *Is Trigger* ticked.

### Let it turn
Add **Dynamic**, so the coin is drawn wherever its rotation is.
:::

## Write the scripts

:::steps
### Spin
With the coin selected, choose **Add Component > New Script...**, name it
`Spin` and replace the file with:

:::snippet snippets/gameplay-pickups.c#spin
:::

Save. One field, **Speed**, in degrees per second, 90 to start with.

### A header for Score
`Pickup` changes the player's `Score`, so `Score`'s fields go in a header
that both scripts include. Choose **File > New Script...**, pick **Header
(.h)**, name it `score` and click **Create**.

:::shot gameplay-new-script-dialog
The New Script dialog over the editor: Header (.h) picked, the name score typed, scripts/score.h under it, and the Create and Cancel buttons
caption: File > New Script... makes a script or, here, a header.
:::

Replace the new `scripts/score.h` with:

:::snippet snippets/gameplay-pickups.c#header
:::

`KLY_SCRIPT_TYPE` declares the component's type, so any script that
includes the header can use it.

### Score
`Score` belongs on the player, not the coin, so make it with **File > New
Script...** (**Script (.c)**, named `Score`): a script made there is
attached to nothing. Its first line is `#include "score.h"` instead of
`#include "kly/script.h"`, then:

:::snippet snippets/gameplay-pickups.c#score
:::

Because the header already declares the type, `Score.c` uses
`KLY_SCRIPT_DEFINE` (the same arguments as `KLY_SCRIPT`). And
`KLY_SCRIPT_OPTIONS(Score, .player = true)` puts `Score` on the player when
the game starts, as if the player had been built with it.

### Pickup
With the coin selected, make the `Pickup` script with **Add Component >
New Script...**, also starting with `#include "score.h"`:

:::snippet snippets/gameplay-pickups.c#pickup
:::

`on_trigger_enter` runs when something walks into this entity's sensor
(Unity's `OnTriggerEnter`). `kly_get_mut(s, other, Score)` gets the
player's `Score` to change it (Unity's `GetComponent`), or `NULL` if there
is none. `kly_destroy` removes the coin.

### Set its value
In the Inspector, set the coin's **Pickup > Value** to `10`.
:::

There is no duplicate command yet, so make a second coin the same way:
place a crate, add the rigid body, collider and `Pickup` (from the
*Scripts* part of Add Component), leave out `Spin`, and keep **Value** at
`5`.

Press **F5** and walk Jac into each coin. Each one disappears, and the
**Console** shows:

```text
[Score] score starts at 0
[Pickup] coin collected: 10 points
[Pickup] coin collected: 15 points
```

## Fields

A script's fields are its Inspector, its saved state and its save data at
once. Each `F(type, name, options)` line takes a type and options:

| Type | Use it for |
| --- | --- |
| `bool`, `int32_t`, `uint32_t`, `float`, `double` (and the other sized integers) | Numbers and switches. |
| `KlyVec2`, `KlyVec3`, `KlyVec4`, `KlyQuat` | Positions, directions, colours, rotations. |
| `uint64_t` with `KLY_ENTITY_GUID` | A reference to another entity, picked in the Inspector. |
| `uint64_t` with `KLY_ASSET_REF` | A reference to an asset, picked or dropped from the Assets panel. |

| Option | In the Inspector |
| --- | --- |
| `KLY_NONE` | Nothing special. |
| `KLY_RANGE(lo, hi)` | A slider between `lo` and `hi`. It doesn't clamp values your code writes. |
| `KLY_UNITS("m")` | A unit label. |
| `KLY_ENUM("Idle Patrol Chase")` | A drop-down of names for an integer field (stored as 0, 1, 2). |
| `KLY_COLOR` | A colour picker (`KlyVec3`, `KlyVec4`). |
| `KLY_POINT` | A position you can pick by clicking in the viewport (`KlyVec3`). |
| `KLY_READ_ONLY` | Shown, not editable: values the script computes. |
| `KLY_HIDDEN` | Not shown. Still saved. |
| `KLY_TRANSIENT` | Not saved either: values the script recomputes every tick. |
| `KLY_DISPLAY("Field of View")` | The label, instead of the name made readable. |

Write options one after the other: `KLY_RANGE(0, 10) KLY_UNITS("m")`.

The Inspector labels a field with its name made readable: `jump_height`
shows as **Jump Height**, and your script `JacDoor` as **Jac Door**.
Hovering shows the name itself. `KLY_DISPLAY` picks another label; the
field keeps its name in code and in saved files.

## Callbacks

List the callbacks a script uses in `KLY_SCRIPT` and write each as a
`static` function named `Name_callback`. Listing one you didn't write is a
compile error.

| Callback | When it runs | Unity |
| --- | --- | --- |
| `on_awake(s, self)` | The first time the engine sees the component. | `Awake` |
| `on_enable(s, self)` | After `on_awake`, and when it is enabled again. | `OnEnable` |
| `on_start(s, self)` | Once, before its first update. | `Start` |
| `on_fixed_update(s, self, dt)` | Every tick, before `on_update`. | `FixedUpdate` |
| `on_update(s, self, dt)` | Every tick (60 a second). | `Update` |
| `on_late_update(s, self, dt)` | Every tick, after every script's `on_update`. | `LateUpdate` |
| `on_disable(s, self)` | **Enabled** is cleared, or before `on_destroy`. | `OnDisable` |
| `on_destroy(s, self)` | The component or its entity goes away, or its zone unloads. | `OnDestroy` |
| `on_trigger_enter/stay/exit(s, self, other)` | A sensor and something else start, keep, stop touching. | `OnTrigger...` |
| `on_collision_enter/stay/exit(s, self, c)` | Solid contact: `c->other`, `c->point`, `c->normal`. | `OnCollision...` |
| `on_shift(s, self, ev)` | A world shift starts, passes one of its effect's cues, or ends ([Author a world shift](worlds/shifts)). A script can also look at the same events in its update with `kly_shift_tick_event(s, i, &ev)`. | |

Every script also gets an **Enabled** checkbox in the Inspector
(`self->enabled` in code): clear it and the script's updates stop.

Callbacks always run in the same order: script by script (by name, or by
`KLY_SCRIPT_OPTIONS(T, .order = -10)`, lower first), and for each script
entity by entity. That order never changes between runs, which is part of
what makes [replays](gameplay/replays) exact.

## Reaching other entities

| To | Write |
| --- | --- |
| Get this entity, its transform | `kly_self(s)`, `kly_transform(s)` |
| Find the player | `kly_player(s)` |
| Find an entity by name | `kly_find(s, "front door")` |
| Find entities with a component | `kly_find_with(s, Pickup)`, `kly_find_all_with(s, Pickup, list, 16)` |
| Read or change a component | `kly_get(s, e, T)`, `kly_get_mut(s, e, T)`, `kly_has(s, e, T)` |
| Add, set or remove one | `kly_add(s, e, T)`, `kly_set(s, e, T, { .speed = 2 })`, `kly_remove(s, e, T)` |
| Walk the hierarchy | `kly_parent(s, e)`, `kly_children(s, e, list, 16)`, `kly_child(s, e, "Arm")`, `kly_find_child(s, e, "Arm/Hand")` |
| Find a component below or above | `kly_get_in_children(s, e, T)`, `kly_find_all_in_children(s, e, T, list, 16)`, `kly_get_in_parent(s, e, T)` |
| Find the prefab instance an entity is part of | `kly_prefab_root(s, e)` (a nested prefab's instance is its own) |
| Copy an entity (Instantiate) | `kly_spawn(s, original, position)` |
| Remove an entity | `kly_destroy(s, e)` |
| Measure | `kly_distance(s, a, b)`, even across zones |
| Roll random numbers | `kly_random(s)` (0 to 1), `kly_random_range(s, lo, hi)`, `kly_random_int(s, lo, hi)`, `kly_random_chance(s, p)`: the same in every run ([replays](gameplay/replays#random)) |
| Read input | `kly_action(s, "move_x")`, `kly_action_pressed(s, "jump")` (actions from **View > Input Map**) |
| Log | `kly_print`, `kly_warn`, `kly_error` (to the Console, prefixed with the script's name) |

The hierarchy lookups are deterministic: children come in their sibling
order (the Outliner's order, kept in the zone and prefab files; spawned or
reparented children go after the others), and searches go
depth first, an entity before its children (`kly_get_in_children` looks at
`e` itself first, then down; `kly_get_in_parent` at `e`, then up).

A script with no fields works as a **tag**:
`KLY_SCRIPT(Enemy, KLY_NO_FIELDS)` on every enemy, then
`kly_find_all_with(s, Enemy, ...)`.

:::note
**Changes land at the end of the step.** Adding, setting or removing
components, spawning and destroying are applied when the current group of
callbacks has finished: a coin you destroy in `on_trigger_enter` is still
there for the rest of that callback, and a component you add is there from
the next callback group. Writing to a field through `self` or `kly_get_mut`
takes effect at once.
:::

Positions are relative to the entity's **zone**. Two entities in different
zones can have the same `pos` and be a hundred metres apart; use
`kly_distance` (or `kly_world_pos`) to compare them.

## Troubleshooting

**`Pickup` never fires.** The coin needs a **Rigid Body** with **Sensor**
ticked and a **Collider**; walking through it must actually overlap the
sphere. Check the Console for the build: a script that didn't build isn't
running.

**`kly_get_mut` returns `NULL`.** The entity doesn't have that component
(yet): `Score` is added when the player appears, and a component you just
added lands at the end of the step.

**The coin doesn't turn.** It needs **Dynamic**, or it is drawn where it
was when the zone loaded.

## Next

- [Respond to input](gameplay/input), [Physics queries and triggers](gameplay/physics),
  [Spawn and destroy entities](gameplay/spawning) and [Timers, sequences and events](gameplay/timers):
  the next things most games need.
- [Hot reload](gameplay/hot-reload): change these scripts while the game
  runs.
- [Saves](gameplay/saves): which fields a save keeps.
- [Deterministic replays](gameplay/replays): the rules scripts follow.
- [Determinism rules](reference/determinism) and [C API](reference/api):
  the complete lists.
- See the reference: [Inspector](editor/inspector).
