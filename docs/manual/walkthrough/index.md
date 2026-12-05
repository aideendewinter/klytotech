---
title: Jac's First Session
summary: Build the example project, examples/jac, yourself: rooms from a tileset, an outdoor world, a portal between them, a death that shifts you to a spirit world, a character, a waving greeter, a cutscene, a glowing material, a HUD and the C code that runs it all.
time: 6 to 8 hours over eleven chapters
needs: The engine built (zig build), Git, a Vulkan 1.3 driver for the windowed checks
---

This walkthrough rebuilds `examples/jac`, the project that ships with the
engine, one piece at a time. The design document tells it as a user story:
Jac opens Klytotech, makes a project, builds an entrance hall from a
tileset, makes an outdoor world, links the two with a portal and scripts a
death that shifts the player into a spirit world. The finished example adds
a character made in the character creator, an animated greeter, a short
intro cutscene, shader-graph materials and a HUD. You will make all of it.

Each chapter does as much as it can in the editor, and edits the project's
KDL text files where the editor can't do the job yet. Every chapter says
which is which, and why.

## What you will build

Two worlds joined by a portal. The **Main** world is an interior: an
Entrance Hall, a Gallery, a passage and a Library, painted with the Build
panel's Room tool, joined by doors, furnished and lit by warm pendant lamps.

:::shot hall
The Entrance Hall's sitting room: armchairs, a couch and a low table under warm pendant lamps, a timber screen, and the hall beyond
caption: The Entrance Hall (chapter 2), lit by its pendant lamps.
:::

The **Outdoors** world is a three-by-three grid of zones around a level
meadow in a bowl of rolling hills, with a dirt path, a reedy pond and
groves of trees. A portal frame stands in the hall and another in the
Meadow; each shows the view through the other, and walking through one
takes you to the other world with no loading screen.

:::shot meadow
The portal in the Meadow, with the Entrance Hall's floor, walls and window seen through it, the meadow's grass and hills around
caption: The Meadow's portal (chapter 4), looking into the Entrance Hall.
:::

Past the Meadow's portal lies a pond. Walk into it and Jac dies: a
dissolve effect, tinted a cold blue, shifts the player into the **Spirit**
world (a bare stone floor with pillars on the same grid as the interior),
and Jac comes back to life there.

:::shot pond
The Meadow's pond from its south bank: reeds and stones on a muddy shore, shader-graph water, the portal frame beyond
caption: The pond (chapter 3) hides the death trigger of chapter 5.
:::

Jac looks like the character you make in the character creator. The
creator is the same one players get in a game.

:::shot characters
Seven characters made with the character creator standing in a row on the Meadow's grass
caption: Characters from the creator (chapter 6). Jac is one of them.
:::

On top of that come a greeter in the hall that waves when Jac comes near
(chapter 7), a five-second intro cutscene with a dolly camera (chapter 8), a
pulsing glow material on both portal frames (chapter 9), a HUD with Jac's
health and deaths (chapter 10), and the game module in C that makes the
player walk, opens the doors, drives the greeter and kills Jac at the pond
(chapter 11).

## Before you start

You need:

- The engine built: `zig build` in the repository (see
  [Install and run the example](start/install)). The editor is
  `zig-out/bin/klyto-editor`, the player `zig-out/bin/klyto-player`.
- Zig 0.17.1 on `PATH` (or in `$ZIG`): the player compiles your game
  module with `zig cc` when you pass `--modules`.
- Git. The walkthrough asks you to commit after each chapter, and Git is
  how you will notice when the editor drops something from a file (see
  [What the editor keeps](walkthrough/project#what-the-editor-keeps)).
- A Vulkan 1.3 driver for the editor and for playing in a window. Without a
  GPU, Mesa's lavapipe works (slowly).
- Optional: the example's furniture and props. They come from CC0 art
  packs that aren't in the repository; `zig build example-assets
  -Dfetch-art` installs them into `examples/jac/assets/thirdparty/`.
  Without them everything still works, with the generated architecture,
  lamps, paintings, screens and bookcases only.

Try the finished example first, so you know what you are aiming for:

```sh
zig build
zig-out/bin/klyto-editor --project examples/jac
KLY_INCLUDE_DIR=include zig-out/bin/klyto-player examples/jac --modules
```

In the player, `W`, `A`, `S` and `D` walk (the `move_x` and `move_z`
actions of `input.kdl`), the mouse turns the camera (`look_x`) and `Space`
jumps.

## The chapters

1. [The project](walkthrough/project): a new project, the Main world's
   grid, three named zones, the input map, and how to keep your work safe.
2. [Rooms from a tileset](walkthrough/rooms): the interior kit, the Room
   tool, doors between rooms, and pendant lamps.
3. [The Meadow outdoors](walkthrough/outdoors): a second world of nine
   zones, terrain sculpted and painted, a path, a pond, foliage and groves.
4. [A portal between worlds](walkthrough/portal): two portal frames and
   the link between them in `links.klinks`.
5. [Death and the Spirit world](walkthrough/spirit): a world paired with
   Main, a death zone by the pond and the shift effect
   `assets/fx/shift_death.kfx`.
6. [Jac's character](walkthrough/character): `jac.kchar` from the
   character creator.
7. [A greeter that waves](walkthrough/greeter): a skinned figure, its
   animation graph (idle to wave on `near`, a blend tree on `distance`) and
   `.kanim` clips.
8. [The intro cutscene](walkthrough/cutscene): a timeline, a dolly camera
   on a spline, signals and the camera brain.
9. [A glowing portal material](walkthrough/glow): the shader graph
   `portal_glow.kgraph` and its material.
10. [The HUD](walkthrough/hud): `ui/hud.kui`, bound to the player's
    `JacVitals`.
11. [The gameplay module](walkthrough/gameplay): `jac_game.c`, its five
    components and their systems, built with `--modules` and hot-reloaded.

Chapters 1 to 4 build on each other. From chapter 5 on, most chapters only
need chapters 1 to 4, so you can take them in any order. Chapters 5, 7, 10
and 11 share the game module: chapter 4 has you copy the example's module
into your project so the earlier chapters can run it, and chapter 11 has
you write it yourself.

## Editor or text file

The editor and the KDL files are two views of the same project: the
editor reads and writes the same `.kproj`, `.kworld`, `.kzone`, `.ktiles`,
`.kgraph` and `.ktimeline` files you can open in a text editor. Some jobs
only have one of the two today:

| Job | Where |
| --- | --- |
| New project, zones, zone names | Editor (welcome screen, Zone Map, Zone Settings) |
| A second world, world pairs, world settings and environment | Text: `project.kproj`, `<World>.kworld` |
| Rooms, walls, doors | Editor: Build panel (rooms that cross a zone border: text) |
| Terrain sculpting, painting, foliage scattering | Editor: Terrain panel |
| Terrain layers and foliage types, hand-placed trees | Text: the `.kworld`'s `terrain` node, the zone's `foliage` section |
| Props and static meshes | Editor: drag from the Assets panel |
| Lights, portals, portal links | Text: zone files and `links.klinks` |
| Components from your game module | Text: zone files |
| Characters | Editor: Character panel |
| Animation graphs, shader graphs | Editor: Graph, Anim Graphs and Shader Graph panels (new subgraphs: text) |
| Timelines, splines, clip files, shift effects, HUD layouts | Text, then the Timeline panel to edit and preview |

Where the editor can't do something the manual says so, and
[Known issues](reference/known-issues) lists the unfinished work.

## Compare your work with examples/jac

You can check your project against the example at any point:

- **Read the example's files.** Every file the walkthrough asks you to
  make has a counterpart under `examples/jac/` with the same path. The
  chapters quote them.
- **Copy what you don't want to make by hand.** Asset GUIDs in the example
  are stable (the generator derives them from the asset's path, and every
  asset has a `.kmeta` sidecar holding its GUID), so a file copied together
  with its `.kmeta` keeps its GUID, and entity blocks copied from the
  example's zone files refer to the right assets in your project.
- **Make a fresh reference copy.** The example is generated by
  `examples/jac/gen_jac.c`, and the generator writes the same bytes every
  time. You can make a clean copy without touching the repository's (see
  below).
- **Run both the same way.** `klyto-player` takes any project folder, so
  the commands in each chapter's check work on `examples/jac` too.

To make a fresh reference copy and compare a world with yours:

```sh
zig-out/bin/klyto-example-jac /tmp/jac-reference
diff -r /tmp/jac-reference/worlds ~/projects/jac/worlds | less
```

Expect differences: the solver picks windows and wall pieces with a
different seed in the editor, your terrain is your own, and your entity
GUIDs are random where the example's are fixed.

## Next

- [1. The project](walkthrough/project)
- [A tour of the editor](start/editor-tour), if you haven't opened the editor before
- [Worlds, zones and determinism](start/concepts), for the ideas behind worlds and zones
