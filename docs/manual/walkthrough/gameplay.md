---
title: 11. The gameplay module
summary: Write jac_game.c yourself, from a one-component skeleton to the finished module with its five components and four systems; build it with --modules, change it while the game runs with --hot-reload, and give the doorways their sliding collision boxes.
time: 90 minutes
needs: Chapters 1 to 10, Zig 0.17.1 (the player builds modules with zig cc)
---

Since chapter 4 your project has run the example's game module. In this
chapter you replace it with your own, written up from nothing, and learn
how a module is built, loaded and reloaded. The finished file is the
example's `examples/jac/src/jac_game/jac_game.c`, line for line; the
manual keeps a copy, split into regions, in
`snippets/walkthrough-jac-game.c`.

The module does five jobs, one component each:

| Component | On | Job |
| --- | --- | --- |
| `JacController` | the player (added on first sight) | walking speed, facing the way you walk, freezing during the intro and while dead |
| `JacVitals` | the player (added on first sight) | health, deaths, the death shift in flight; the HUD reads it |
| `JacGreeter` | the greeter | sets its animator's `near` and `distance` |
| `JacDoor` | a box in each doorway | lifts it out of the way as Jac comes near |
| `JacDeathZone` | the box in the pond | kills Jac and shifts the player to the Spirit world |

and four systems run them: `jac.controller`, `jac.doors` and
`jac.greeters` in the update phase, `jac.death` after it.

## How modules work

A game module is a C library that the runtime builds and loads:

- `project.kproj` lists it: `module "jac_game"` (you added the line in
  chapter 4).
- Its sources are `src/jac_game/*.c` (or a single `src/jac_game.c`).
- With `--modules`, `klyto-player` compiles them with `zig cc` (`$ZIG`, else
  `zig` on `PATH`) against the engine's headers (`KLY_INCLUDE_DIR`) into
  `.klyto/bin/`, and loads the library before the zones, so the zones'
  module components are known when they load. The editor's **Play** builds
  and loads modules the same way.
- A module links no engine symbols. It reaches the ECS through
  `ctx->api`, a table of functions, and the runtime through the
  `KlyGameApi` table in `ctx->host_user`. The same library would load into
  any host.
- Everything that must last lives in components the engine owns. The
  module's own memory (queries, pointers) is per load, rebuilt by
  `kly_module_load` every time; that is what makes hot reload safe.

[Your first game module](gameplay/first-module) and
[Components and systems](gameplay/components) go into each rule.

## Start from a skeleton

:::steps
### Move the example's module aside
```sh
mv src/jac_game/jac_game.c /tmp/jac_game.example.c
```

### Write the skeleton
Create `src/jac_game/jac_game.c` with one component and one system. The
top of the file includes the runtime's header, stamps the module ABI
version and lists the engine components the module uses:

:::snippet snippets/walkthrough-module-skeleton.c#header
:::

### Declare the controller component
A component is declared with an X-macro: one `F(type, name, metadata)`
line per field. `KLY_COMPONENT` declares the struct and its type
description, `KLY_COMPONENT_IMPL` defines them. The metadata (a range and
units here) is what the editor's Inspector and the save system read.

:::snippet snippets/walkthrough-module-skeleton.c#component
:::

### Add the per-load state and the system
The state holds what the systems need: the context, the game API and a
query for entities with both `KlyPlayer` and `KlyTransform`. The system
gives the player a `JacController` the first time it sees it, and from
then on copies `walk_speed` into the runtime's own `KlyPlayer.speed`; the
runtime moves the player from the `move_x` and `move_z` actions at that
speed.

:::snippet snippets/walkthrough-module-skeleton.c#state
:::

:::snippet snippets/walkthrough-module-skeleton.c#system
:::

### Load and unload
`kly_module_load` checks that the runtime's game API is the version the
module was built for, looks up the engine components, registers its own,
makes the query and registers the system. `kly_module_unload` frees what
load made.

:::snippet snippets/walkthrough-module-skeleton.c#load
:::

:::snippet snippets/walkthrough-module-skeleton.c#unload
:::
:::

## Build it and reload it

:::steps
### Run with hot reload
```sh
KLY_INCLUDE_DIR=include zig-out/bin/klyto-player ~/projects/jac --modules --hot-reload
```

The console logs `jac_game generation 1 loaded`. The player walks at 5
m/s. Expect warnings such as `... skipping unknown component
"JacGreeter"` for the components the skeleton doesn't have yet; without
the full module there's no character body, portal travel, HUD values,
camera brain or death either.

### Change a default and save
Leave the player running. In the editor of your choice change
`.walk_speed = 5` to `.walk_speed = 8` and save. The runtime notices,
rebuilds the library under a new file name, and at the next frame
boundary unloads the old one and loads the new: `jac_game generation 2
loaded`.

Jac still walks at 5 m/s. The `JacController` on the player was made by
generation 1 and kept across the reload, because components belong to the
engine, not the module; the new default only applies to new controllers.

### Change the system and save
Now change the system: replace

```c
            if (c->walk_speed > 0) pl[i].speed = c->walk_speed;
```

with

```c
            if (c->walk_speed > 0) pl[i].speed = c->walk_speed * 2.0f;
```

and save. Generation 3 loads, and Jac walks twice as fast at once. Take
the change out again before you go on.

### Break it on purpose
Delete a semicolon and save. The console shows `runtime: game module
'jac_game' failed to build:` with the compiler's message, and the game
carries on with the last good generation. Put the semicolon back.
:::

## The finished module

Now grow the skeleton into the full module. Work through the regions of
`snippets/walkthrough-jac-game.c` in order (or copy
`/tmp/jac_game.example.c` back and read along).

:::steps
### The header
The full module also uses the character, timeline and maths headers and
five more engine components:

:::snippet snippets/walkthrough-jac-game.c#header
:::

### The five components
`JacController` is unchanged. `JacVitals` keeps Jac's health; fields
marked `KLY_READ_ONLY` show in the Inspector but can't be edited there,
and `KLY_TRANSIENT KLY_HIDDEN` keeps the shift handle out of saves and the
UI:

:::snippet snippets/walkthrough-jac-game.c#vitals-component
:::

:::snippet snippets/walkthrough-jac-game.c#greeter-component
:::

:::snippet snippets/walkthrough-jac-game.c#door-component
:::

:::snippet snippets/walkthrough-jac-game.c#death-zone-component
:::

### The state and two helpers
Four queries now, and two helpers: the player is the entity with the
runtime's fixed player GUID, and the intro is running while the entity
named `intro` has a playing `KlyDirector`.

:::snippet snippets/walkthrough-jac-game.c#state
:::

### The controller
On first sight the player gets `JacVitals` and `JacController`, a
`KlyCharacterBody` (a capsule 0.4 m in radius and 1.8 m tall that collides
with walls and climbs 0.4 m steps), a `KlyPortalTraveller`, Jac's look
from chapter 6, and view 0 follows the camera brain from chapter 8. Every
tick it freezes the player while dead or during the intro, and turns Jac
to face the direction of travel relative to the camera.

:::snippet snippets/walkthrough-jac-game.c#controller-system
:::

The components set in a system are applied at the end of the phase, so
the first tick only adds them and the next one uses them.

### The greeter and the doors
The greeter system you met in chapter 7. The door system lifts each door
box by its `openness` times `open_height`, opening at `speed` per second
while the player is within `radius` (measured flat, since the door moves
up) and closing again afterwards. It remembers the closed height the first
time it sees a door.

:::snippet snippets/walkthrough-jac-game.c#greeter-system
:::

:::snippet snippets/walkthrough-jac-game.c#door-system
:::

### Death
The death system from chapter 5:

:::snippet snippets/walkthrough-jac-game.c#death-system
:::

### Load and unload
Load registers the five components, makes the four queries and registers
the systems. They have no query of their own (each walks its queries
itself), so they run exclusively, on the main thread, in the order they
were registered.

:::snippet snippets/walkthrough-jac-game.c#load
:::

:::snippet snippets/walkthrough-jac-game.c#unload
:::
:::

Save the file with the player still running: generation N+1 loads, the
unknown-component warnings stop for zones loaded from now on, and the
HUD's values appear. Zones loaded before the reload skipped those
components, so restart the player to see everything.

## Doors with collision

The door tiles of chapter 2 have no collider. The example puts a
kinematic box in each doorway for the door system to move. The door tile's
mesh itself doesn't move: the box is invisible, and lifting it simply
lets Jac through. Add the three boxes to the zone files, with the editor
closed. In the Entrance Hall's file:

```kdl
entity 5350631499571921680 {
    KlyName name="door"
    KlyTransform { pos 23.00 1.50 17.00; rot 0.0 0.70710678 0.0 0.70710678; scale 1.0 1.0 1.0; }
    KlyRigidBody motion=1 friction=0.5 gravity_factor=1.0
    KlyCollider type=1 { half_extents 0.5 1.3 0.1; }
    JacDoor radius=3.0 open_height=2.7 speed=2.0
    SaveProfile kind="ZoneLocal"
}
```

and in the Gallery's, the passage's two doors, at (13, 1.5, 17) and (29,
1.5, 17) with GUIDs `5350631499571921681` and `5350631499571921682`.

- The box is 1 by 2.6 by 0.2 m, centred 1.5 m up in the door tile's cell
  (tile cell (11, 0, 8) is 22 to 24 m along X and 16 to 18 m along Z),
  turned a quarter turn to lie across the doorway in the east wall.
  Positions are in the zone's own metres, so the Gallery's doors are at
  13 and 29.
- `motion=1` is kinematic: moved by code, pushing the player, never pushed.
- `open_height` 2.7 m lifts the box clear of Jac's head; `speed` 2 opens it
  in half a second.

If your solve put the doors elsewhere, find the `door` tiles in each
zone's `opening` layer: a row `row x=11 y=0 z=8 "door@1"` is the tile cell
(11, 0, 8); its centre is at (2 * x + 1, 1.5, 2 * z + 1) in zone metres
for 2 m tiles, minus the zone's offset (32 m per zone along X).

Commit: `git add -A && git commit -m "Chapter 11: the gameplay module"`.

## Check your work

:::shot walkthrough-jac-hall
The player at runtime with modules: Jac from behind in the Entrance Hall, facing the door to the Gallery in the east wall, the HUD in the top-left corner
caption: Jac's first session, running from your own module.
:::

```sh
KLY_INCLUDE_DIR=include zig-out/bin/klyto-player ~/projects/jac --modules
```

You should now see the whole of Jac's first session:

- the intro glides to the greeter, which waves, and hands over to the
  camera behind Jac; you can't walk until it ends;
- Jac, in the look from the creator, walks at 5 m/s, turns to face the
  way you walk and is stopped by walls and the crate;
- the doorway to the Gallery blocks you until you are within 3 m, then
  lets you through, and closes again behind you;
- the greeter waves as you pass;
- the portal takes you to the Meadow, the pond kills you
  (`Jac died (1); shifting to Spirit`), the Meadow dissolves into the
  Spirit Hall, and the HUD counts the death.

Compare once more with `KLY_INCLUDE_DIR=include zig-out/bin/klyto-player
examples/jac --modules`. Then try a deterministic replay of your session:
`--record FILE`, then `--replay FILE --verify` (see
[Deterministic replays](gameplay/replays)).

## Troubleshooting

- **`runtime: no engine include directory for module builds (set
  KLY_INCLUDE_DIR)`**: run from the engine checkout with
  `KLY_INCLUDE_DIR=include`, or give the absolute path of its `include/`.
- **`runtime: game module 'jac_game' failed to build:`** followed by
  compiler output: fix the error the compiler names; with `--hot-reload`
  the last good generation keeps running.
- **`runtime: game module 'jac_game' has no sources under src/`**: the
  folder must have the module's name.
- **`jac_game needs the runtime's game API version 1`**: the module was
  built against other headers than the runtime's. Rebuild the engine and
  point `KLY_INCLUDE_DIR` at its `include/`.
- **`runtime: game module 'jac_game' is not running`**: it failed to load
  earlier; scroll up for the reason.
- **A change does nothing after a reload**: it changed a default that only
  applies to new components (see above), or the zones were loaded before
  the component existed. Restart the player.
- **Jac walks through the doorways**: the door boxes are missing or not in
  the doorways; check the positions against your `opening` rows.

## Next

- [Hot reload](gameplay/hot-reload), the rules in full
- [Deterministic replays](gameplay/replays)
- [Saves](gameplay/saves)
- [Walkthrough overview](walkthrough/index), to compare your project with the example once more
