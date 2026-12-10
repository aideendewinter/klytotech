---
title: Generators
summary: Where zone generators are set up and run in the editor, what Generate does, and every message it gives.
---

A zone generator is code in your game module that fills a zone with
objects and tiles, like a procedural room or a dungeon floor (see [Write a
zone generator](worlds/generators)). There is no Generators panel: a
world's generators are set up in **World Settings**, and a zone is
generated from **Zone Settings**.

:::shot editor-generators
World Settings scrolled to its Generators section, with a generator's Name, Parameters and Generate new zones, and Zone Settings showing Generated in the game and Generate
caption: Generators in **World Settings** and **Zone Settings**.
:::

## World Settings: Generators

Open **World Settings** (**View > World Settings**, or the world in the
toolbar's breadcrumb), and scroll to **Generators**, the last section. It
edits the world picked at the top of World Settings.

Each generator the world uses has a row:

| Field | What it does |
| --- | --- |
| **Name** | The name the game module registers the generator under. Clearing it removes the row. |
| **Parameters** | Values for the generator, as `name=value` pairs: `pillars=12 size=32.0`. |
| **Generate new zones** | Generate every zone the editor makes in this world, as soon as it is made. |
| **Remove** | Removes the generator from the world. |

**Add generator**, the empty row at the end, adds one (up to 16). Fields
apply when you press Enter or leave them. When your modules are built,
the section lists the generators they register: *The game modules
register: ...*.

Wrong input is refused with a message (*Generator parameters must be
name=value pairs, like pillars=12 size=32.0*; *This world already has a
generator named ...*), shown under the row. What you typed stays in the
field so you can fix it; **Revert** puts back the world's values.

## Zone Settings: Generate

With a generator in the world, **Zone Settings** shows, for the active
zone:

| Control | What it does |
| --- | --- |
| **Generated in the game** | Marks the zone as generated: the game runs the generator for it when it loads. One undo step. Ticking it doesn't generate in the editor. |
| **Generate** | *Saves the whole project, then runs the world's generator for this zone and bakes what it makes into the zone (one undo step)*. |

Generate saves the whole project first, because the generator runs in a
separate program that reads the project's files, like the game. The
panel says so under the button, and when there was something to save the
toast says *Saved the project for the generator; generating ...*. When it
is done, what it made is added to the zone: objects as entities, tiles as
placed tiles of the **Build** panel. Generating again replaces what the
last generation put there, however many objects it made. The toast says
*Generated N objects and M tiles in ...*.

When you change and rebuild a game module that registers generators, the
editor generates again every loaded zone of the world that was generated
before, one at a time (*A zone generator changed: baking N zones again
(saves the project)*), each as its own undo step. Like **Generate**, each
saves the project first.

## Messages

| Message | What to do |
| --- | --- |
| *A generator is already running* | Wait for it to finish. |
| *This world has no generator (World Settings > Generator)* | Add one under **World Settings > Generators**. |
| *Couldn't save the project for the generator* | Saving failed; see the Console. |
| *The generator failed (or none is registered for this world)* | Check the name against the module's, and the Console. |
| *The generator wrote no result (see the log)* | The generator stopped early; see the Console. |
| *Open the zone's world to bake what the generator made* | You switched world while it ran: go back and press **Generate** again. |

## Undo and play mode

Each generation is one undo step, *Generate zone*; each change of the
generator settings is one, *Zone generator settings*. The automatic
re-generation after a module rebuild waits while the game runs.

## Next

- [Write a zone generator](worlds/generators): the task guide.
- [Zone Map and Zone Settings](editor/zones).
