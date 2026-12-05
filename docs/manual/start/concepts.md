---
title: Key ideas: zones, worlds and replays
summary: The few ideas that make Klytotech different from Unity or Godot, what they give you, and the rules your scripts follow.
time: 10 minutes to read
---

Klytotech is made for games whose places connect in ways ordinary 3D
space can't: a doorway in a house that opens onto a meadow somewhere else,
a room bigger inside than out, a spirit world laid over the real one. This
page explains the handful of ideas behind that. There's nothing to do
here: read it once, and come back when a guide uses a word you don't
know.

## Projects and worlds

A **project** is your game: one folder with its worlds, art and scripts.

A **world** is one continuous 3D space. A game can have as many as it
likes. The example has three: *Main* (Jac's house), *Outdoors* (the
Meadow and around it) and *Spirit* (the house as a ghost sees it).

If you come from Unity, a world is closest to a scene, except that you
never load or unload a world as a whole: the engine streams it in pieces,
the zones.

## Zones

Every world is divided into a grid of equal boxes, **cells** (128 by 64
by 128 metres unless you choose otherwise; 32 by 16 by 32 m in the
example's house). A **zone** is one or more cells side by side: a room, a
building, a stretch of landscape. The engine loads, saves and unloads a
zone as one piece, the way Unity loads an additive scene or Godot
instances a sub-scene.

- A zone has a name you choose (*Entrance Hall*) and a **location ID**
  that never changes (`x+0000.y+0000.z+0000`, the cell it starts at).
- In the editor you always work in one zone, the **active zone**: what
  you place goes into it, and the other zones' objects are shown but
  locked. Double-click a cell on the Zone Map to switch.
- What you place may reach a little past the zone's cells (16 m by
  default), but no further: the editor shows that limit as a dashed box.
- An empty cell costs nothing. You can stand in it and edit there; it
  becomes a real zone when you put something in it.

:::shot hall
Inside the example's house: armchairs around a low table, a railing, and the portal frame at the back
caption: The Entrance Hall in the Main world: each room of the house is a zone.
:::

See [Make a world of zones](worlds/zones).

## What loads with what

When the player is in a zone, the engine also loads its neighbours. By
default those are the zones next to it, and you can change that per
pair, on the Zone Map:

| Level | What the player gets |
| --- | --- |
| Full | The neighbour is fully there: its objects, physics and scripts run. |
| LOD | The neighbour is only drawn, as a simplified distant view. |
| None | The neighbour isn't loaded or drawn from here. |

So a closed room can load nothing around it, and a window can show a
valley far away without loading it. A link can also join zones that
aren't side by side, even in different worlds. Links go one way: the hall
can show the meadow without the meadow showing the hall.

Loading happens in the background and the game never waits for it: the
player walks on while the next zones arrive. Far away, zones are drawn
from simplified meshes the editor makes for you.

:::shot start-tiers
The Outdoors world from high above the Meadow: the active zone outlined in the accent colour with its dashed limit, its eight neighbours outlined in blue
caption: The active Meadow and its eight fully loaded neighbours.
:::

## Portals and world shifts

A **portal** is a doorway you can see and walk through into another
place: another zone of the same world, or another world. Through the
portal you see the other side, live, and walking through takes you there
with no loading screen. See [Link worlds with a portal](worlds/portals).

A **world shift** moves the player between two worlds laid over each
other, at the same spot: when Jac dies in the house, Jac wakes in the
Spirit version of the house. The two worlds are a **pair** (set up
in **Project Settings**), the other world is kept ready so the shift is
instant, and an effect (a dissolve, a heat haze) plays across it. See
[Author a world shift](worlds/shifts).

## Entities, components and scripts

Everything in a zone is an **entity** with **components**, like a Unity
GameObject with its components or a Godot node with its scripts. The
engine has components for meshes, lights, colliders, rigid bodies,
cameras, characters and more; you add your own as **scripts**.

A script is one C file in your project's `scripts/` folder. It declares
the fields the Inspector shows (like public fields in Unity) and the
callbacks it wants (`on_start`, `on_update`, `on_trigger_enter`, ...).
Saving it rebuilds and reloads it, even while the game runs, and every
entity keeps its values. See [Your first script](gameplay/first-module).

When you press **Play**, the game runs as a separate program inside the
viewport, so a crash in your code ends only the game, never the editor.

## Determinism: the same game every time {#determinism}

The game advances in fixed steps, **ticks** (60 a second). Given the same
project and the same input, it plays out exactly the same way, tick for
tick, on any run. That gives you:

- **Replays**: a recording is only the player's input, and playing it
  back reproduces the whole session. The **Play** panel's **Record** and
  **Replay** buttons check it tick by tick, and a bug report with a
  recording reproduces the bug.
- **Small saves**: a save stores only what changed from your level as
  you built it.
- **Hot reload that keeps the game going**: a rebuilt script picks up
  where the old one left off.
- **Generated content** (tiles, foliage, generated zones) that comes out
  the same every time, so it doesn't need storing.

Rendering isn't part of it: a slow machine draws fewer frames, but plays
the same ticks.

For this to hold, your scripts follow a few rules:

- **Keep state in fields**, never in `static` or global variables. Fields
  are saved, replayed and kept across a reload; globals aren't.
- **Use the game's time**: `dt` and `s->time`, never the computer's clock.
- **No `rand()`.** Roll dice with `kly_random` and its friends, which
  give the same numbers in every run.
- **Do the work in callbacks.** Callbacks run one at a time in a fixed
  order, so don't start threads of your own.

[Deterministic replays](gameplay/replays) has the details, and shows how
to record and check a session.

## Saves

A save keeps only what changed: the crate the player moved, the door
they opened, the enemy they defeated. Zones nobody touched cost nothing.
Because a save stores fields by name, it still loads after you add a
field to a script. See [Saves](gameplay/saves), and for characters who
carry on with their lives while the player is elsewhere, [NPC
agents](gameplay/agents).

## Words used in this manual

| Word | Meaning |
| --- | --- |
| World | One continuous space; a game has one or more. |
| Cell | One box of a world's grid. |
| Zone | One or more cells loaded and saved as one piece: a room, a building, a stretch of land. |
| Active zone | The zone you're editing, or the one the player is in. |
| Link | Which zones load (fully, or as a distant view) when the player is in a zone. |
| Portal | A doorway you see and walk through into another place. |
| Pair, shift | Two worlds laid over each other, and moving the player between them. |
| Script | Your gameplay code: a component with fields and callbacks. |
| Tick | One fixed step of the game, 1/60 of a second. |

## Next

- [A tour of the editor](start/editor-tour): where each idea shows up on screen.
- [Make a world of zones](worlds/zones): zones and links in practice.
- [Your first script](gameplay/first-module): gameplay code.
- [Determinism rules](reference/determinism): the full rules, for reference.
