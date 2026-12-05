---
title: Jac's First Session
summary: Make the example game, Jac's First Session, yourself in the editor, from an empty project to a build you can share.
time: 5 to 7 hours over eleven chapters
---

In this walkthrough you make the example game that comes with Klytotech,
*Jac's First Session*, from an empty project, one piece at a time. Every
step happens in the editor. At the end you build the game and play it the
way your players will.

You'll make two worlds joined by a portal. **Main** is a house: an Entrance
Hall, a Gallery, a passage and a Library, built from tiles, with doors that
open as Jac comes near and warm lamps overhead.

:::shot hall
The Entrance Hall's sitting room: armchairs, a couch and a low table under warm pendant lamps, a timber screen, and the hall beyond
caption: The Entrance Hall (chapter 2), lit by its pendant lamps.
:::

**Outdoors** is a meadow in a bowl of rolling hills, with a dirt path, a
reedy pond and groves of trees. A stone portal stands in the hall and
another in the meadow. Each one shows the view through the other, and
walking through one takes you to the other world with no loading screen.

:::shot meadow
The portal in the Meadow, with the Entrance Hall's floor, walls and window seen through it, the meadow's grass and hills around
caption: The Meadow's portal (chapter 4), looking back into the Entrance Hall.
:::

Walk into the pond and Jac dies. The picture dissolves, tinted a cold blue,
into a third world, **Spirit**: a bare stone hall on the same grid as the
house, where Jac gets up again.

:::shot pond
The Meadow's pond from its south bank: reeds and stones on a muddy shore, shader-graph water, the portal frame beyond
caption: The pond (chapter 3) hides the death of chapter 5.
:::

On top of that you'll make Jac's look in the character creator, a greeter
that waves when Jac comes near, a five-second intro cutscene, a glowing
material for the portals, a HUD with Jac's health and deaths, and the five
small C scripts that run the game.

:::shot characters
Seven characters made with the character creator standing in a row on the Meadow's grass
caption: Characters from the creator (chapter 6). Jac is one of them.
:::

## Before you start

1. Install the editor ([Install and run the example](start/install)).
2. Start it. On the **Welcome** screen, click **Open the Example**. The
   editor opens your own copy of the finished game, so you can't break the
   original.
3. Click **Play** in the toolbar. Walk with `W`, `A`, `S` and `D`, turn the
   camera with the mouse and jump with `Space`. Press `Esc` to stop.
4. Choose **File > Close Project** when you have seen enough.

Keep the example open in your mind as the target. Whenever you're unsure
what something should look like, open it again from **Recent projects** on
the **Welcome** screen.

If you're new to the editor, read [A tour of the editor](start/editor-tour)
first. It names the panels this walkthrough uses: the **Viewport**, the
**Outliner** (Unity's Hierarchy, Godot's Scene dock), the **Inspector** and
the **Assets** panel. Every panel you open here is in the **View** menu.

## The chapters

1. [The project](walkthrough/project): a new project with starter content,
   the house's world, its three zones and its sky.
2. [Rooms from a tileset](walkthrough/rooms): four rooms drawn with the
   Room tool, furniture, lamps and a floor to stand on.
3. [The Meadow outdoors](walkthrough/outdoors): a second world, terrain
   sculpted and painted, foliage, and a pond.
4. [A portal between worlds](walkthrough/portal): two portal frames and the
   link between them.
5. [Death and the Spirit world](walkthrough/spirit): a third world paired
   with the house, the death effect and the spot where Jac dies.
6. [Jac's character](walkthrough/character): Jac's look in the character
   creator.
7. [A greeter that waves](walkthrough/greeter): an animated figure, two
   clips and an animation graph.
8. [The intro cutscene](walkthrough/cutscene): cameras, a dolly track and a
   timeline.
9. [A glowing portal material](walkthrough/glow): a shader graph and its
   material.
10. [The HUD](walkthrough/hud): Jac's health and deaths on screen.
11. [The gameplay scripts](walkthrough/gameplay): the five scripts that make
    it a game, then a build you can share.

Take the chapters in order. Each one starts where the last one ended and
ends with a check you can do in the editor. Save often (`Ctrl+S`).

## Your project and the example

When you finish, your project has the same worlds, zones, rooms, settings,
assets and scripts as the example. A few things differ on purpose:

- **Your terrain and plants are your own.** You sculpt and paint the
  meadow by hand, so its hills and the plants scattered on them won't match
  the example's exactly.
- **The example has more furniture.** You place a handful of pieces; the
  example's rooms are furnished throughout, partly with props from the
  free KayKit packs, which you can add with **File > Add Starter Content**
  and place the same way. Its furniture also has collision boxes (each a
  separate "collider" entity), so Jac bumps into the couch.
- **The example has a swinging door** by the hall's west wall, and its pond
  water also ripples. Neither is needed for the game.
- **Its greeter's wave clip has an event** (a marker scripts can listen
  for) that the editor can't add yet. Nothing in the game uses it.
- **Everything you create gets its own ID**, so your files never match the
  example's byte for byte.

## Next

- [1. The project](walkthrough/project)
- [A tour of the editor](start/editor-tour)
- [Worlds, zones and determinism](start/concepts), for the ideas behind worlds and zones
