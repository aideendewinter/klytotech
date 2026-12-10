---
title: Project Settings
summary: Every section of Project Settings - the project, streaming, physics layers, the default player settings, game modules, worlds and world pairs.
---

**Project Settings** holds what belongs to the whole game: its title and
version, where a new game starts, the player's character, how zones
stream, the physics layers, the settings players start with, the game modules, the worlds
and which worlds are paired. Each world's own settings are in **World
Settings**.

:::shot tools-project-settings
The Project Settings panel on the example: the Project section with title, version, start zone and player character, then the Streaming, Default player settings, Game modules, Worlds and World pairs headers
caption: Project Settings.
:::

## Open it

**File > Project Settings...**, or **View > Project Settings**. It opens
on the right. **File > New World...** opens it with the new-world form
open.

Every change is one undo step, and **Save** writes it. When the panel
refuses a value, it says why at the top in red.

## Project

| Field | What it does |
| --- | --- |
| **Title** | The game's name; the built game is named after it. Can't be empty. |
| **Version** | The game's version, part of the build's folder name. |
| **Folder** | The project's folder (read only). |
| **Start zone** | Where a new game starts: the player spawns in this zone. Lists every zone of every world, and **(none)** at the top, which clears it: the game then spawns no player of its own (the Console says *runtime: no zone to spawn the player in*) until you pick one. |
| **Use active zone** | Makes the zone you're editing the start zone. |
| **Play from here** | Plays starting in the zone you're editing, without changing the start zone. |
| **Player character** | The character (`.kchar`) the player is drawn as. |
| **Allow nudity** | Lets the character creator offer nudity, and adds a **Nudity** player setting under **Default player settings > Content** at once (unticking it takes the setting away again). |
| **Allow young ages** | Lets the character creator offer young ages. |

## Streaming

How zones load around the player. A value left at its default is stored
as "default".

| Field | What it does | Range, default |
| --- | --- | --- |
| **Look-ahead** | How far ahead of a moving player zones load, along its velocity (0: off). | 0 to 30 s, 2 |
| **LOD distance** | Zones within this distance of the player show as far versions. | 64 m and up, 2048 |
| **HLOD error** | How simplified a level-0 far version may be; each level up doubles it. | 0.01 to 1000 m, 1 |
| **Screen error** | How far a far version may stray on screen before a finer one loads. | 0.1 to 100 px, 2 |
| **Cross-fade** | How long a zone takes to fade between its far and full versions (0: at once). | 0 to 10 s, 0.25 |
| **Loads at once** | How many zones load at the same time. | 1 to 64, 4 |
| **Full budget** | Memory for zones loaded in full (0: no limit). The zone the player is in is never dropped. | MiB |
| **Prefetch budget** | Memory for zones loaded ahead of need. | MiB |
| **LOD budget** | Memory for far versions. | MiB |

## Physics layers

Names for the game's physics layers, and which layers collide. A Rigid
Body's **Layer** and **Collides With** in the Inspector list these names,
and scripts find a layer with `kly_layer(s, "Enemies")` (see [Physics
queries and triggers](gameplay/physics#layers)).

| Field | What it does |
| --- | --- |
| **Layer 6** to **Layer 15** | The game layers' names, `User6` to `User15` until you name them. Names must be unique and not empty. Layers 0 to 5 are built in: *Auto*, *Static*, *Dynamic*, *Kinematic*, *Sensor* and *Character*. |
| The grid | A checkbox for each pair of layers, from *Static* to the last game layer: ticked, bodies on those two layers collide; unticked, they pass through each other. Pairs that never collide (*Static* with *Static* or *Sensor*, *Sensor* with *Sensor*, *Character* with *Character*) are greyed out. Hover a box for the pair's names. |

The section is stored in `project.kproj` as a `physics-layers` node with
only what differs from the defaults:

```kdl
physics-layers {
    name 6 "Enemies"
    name 7 "Pickups"
    ignore "Enemies" "Pickups"
}
```

Each change is one undo step. The game reads the layers when it starts,
so a change reaches a running game the next time you press Play.

## Default player settings

The graphics, display and audio settings your game starts players on,
stored in `settings.default`. Players change their own in the game; these are the
starting point. Until you change one, the game uses the engine's.

| Control | What it does |
| --- | --- |
| **Preset** | **Low**, **Medium**, **High**, **Ultra** or **Custom**. A preset sets many settings at once; changing one of them makes it *Custom*. |
| **Display** | Window mode, resolution, render scale, VSync, frame rate cap, HDR, brightness, field of view. |
| **Anti-aliasing** | Anti-aliasing (Off, FXAA, TAA), sharpening, upscaler. |
| **Detail** | Texture quality, anisotropic filtering, mesh detail bias, distant zone detail, view distance, foliage density. |
| **Lighting** | Shadow quality, light probe updates, shadow cascades, shadow distance, ambient occlusion, volumetric fog. |
| **Post-process** | Bloom, motion blur, auto exposure, depth of field, chromatic aberration, film grain, colour grading. |
| **Portals** | Portal quality, recursion, views per frame, resolution. |
| **World shifts** | World shift effects: Full or Simplified. |
| **Audio** | **Master volume**, 0 to 100 % (100 to start with): how loud everything the game plays is. Play uses it too, so turn it down here to play quietly. |
| **Content** | Nudity, when the project allows it. |
| **Reset to engine defaults** | Goes back to the engine's settings. |

Each group is closed at first; click it to open. Hover a setting for
what it does. Every option shows here, whatever your own graphics card
supports. **Play** uses these settings, even unsaved; editing them clears
the settings an earlier Play kept. What each setting does is in
[Settings and performance](ship/performance).

## Game modules

The project's hand-written game modules: see [Problems and game
modules](editor-tools/modules#game-modules-in-project-settings).

## Worlds

One row per world: its name, a mark on the one you're editing, and its
key, cell size, number of zones and pair.

| Control | What it does |
| --- | --- |
| **Settings** | Opens **World Settings** for the world. |
| **Open** | Starts editing the world (its first zone). |
| Bin button | Asks first: *Delete the world NAME and its N zones? Undo brings it back; its folder goes to .klyto/trash when you save.* Press **Delete world** or **Cancel**. **Undo** brings a deleted world back. Its folder goes to `.klyto/trash` when you save. A project keeps at least one world. |
| **New World...** | Opens the new-world form. |

The new-world form:

| Field | What it does | Default |
| --- | --- | --- |
| **World key** | The world's name in files and code: starts with a letter; letters, digits, `-` and `_`. | |
| **World name** | The name shown in the editor. | |
| **World seed** | The seed its generators and scatter use. | |
| **World cell size** | Metres along x, y and z: powers of two. | 128 x 64 x 128 |
| **World overlap** | How far a zone's contents may reach past its cell, up to half the smallest side. | 16 m |
| **World HLOD levels** | How many far versions. | 4 |
| **World tileset** | What the Build tools and generators place. | (none) |
| **Create World** / **Cancel** | Creates the world, or closes the form. | |

## World pairs

Paired worlds share a cell size, and a zone's partner in the other world
stays loaded (or loaded as a far version), so a world shift between them
is instant. See [Author a world shift](worlds/shifts).

| Control | What it does |
| --- | --- |
| Pair rows | *A <-> B (mirror lod / prefetch)*, with **Unpair**. |
| **Pair world A**, **Pair world B** | The two worlds. |
| **Mirror** | **prefetch** (the partner zone loads in full) or **lod** (as a far version). |
| **Pair** | Pairs them. |

## See also

- [Make a world of zones](worlds/zones), [Package your game](ship/package).
