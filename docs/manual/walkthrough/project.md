---
title: 1. The project
summary: Create the project with the starter content, give the Main world its grid and tileset, set its afternoon sky, and make and name the house's three zones.
time: 20 minutes
---

In this chapter you create the project the rest of the walkthrough fills
in. By the end you have a project called "Jac's First Session" with one
world, **Main**, cut into three named zones: the Entrance Hall, the Gallery
and the Library, under a warm afternoon sky.

:::shot walkthrough-zone-settings
The Zone Settings panel for the Entrance Hall: Display name "Entrance Hall", Location ID x+0000.y+0000.z+0000, its one cell and the Notes box, with the toolbar breadcrumb above
caption: Zone Settings: the display name is for people, the location ID for links and saves.
:::

Two words first. A **world** is one continuous space with its own grid, sky
and terrain, a bit like a Unity scene or a Godot main scene, except the
engine never loads all of it at once. A **zone** is one cell of that grid:
a room or a stretch of landscape that the engine loads, saves and resets as
one piece. [Worlds, zones and determinism](start/concepts) has more.

## Create the project

1. Start the editor. On the **Welcome** screen, under **New Project**, type
   `jac` in **Project name**. Leave **Location** as it is.
2. Under **Template**, pick **Empty** ("World Main with one empty zone").
3. Under **Starter content**, keep **Klytotech architecture kit** ticked.
   It copies the walls, doors, furniture and portal frame this walkthrough
   uses into your project, with two tilesets that draw rooms and ground
   from them.
4. Click **Create Project**.

:::shot walkthrough-new-project
The Welcome screen's New Project form: Project name "jac", the Empty template picked, and the Klytotech architecture kit ticked under Starter content
caption: New Project with the starter content ticked.
:::

The editor opens the project with the **Main** world and its first zone.
The **Assets** panel lists the kit under `kit/`. The project also starts
with an input map that walks with `W` `A` `S` `D`, looks with the mouse and
jumps with `Space`; you can see it in **View > Input Map**, but you don't
need to change it.

## Name the game

1. Choose **File > Project Settings...**.
2. Set **Title** to `Jac's First Session` and **Version** to `0.1.0`.

The title is what the built game's window shows.

## Give Main its grid and tileset

The house is a row of three zones, each 32 by 32 metres of floor and 16
metres tall.

1. Open **View > World Settings**. **World** shows `Main`.
2. Set **Seed** to `1`. Tile rooms are solved from this number, so the
   same seed always gives the same rooms.
3. Under **Cell size**, set the three fields to `32`, `16` and `32`.
4. Set **Overlap** to `4`. A zone's neighbours start loading when Jac
   comes within 4 metres of the border.
5. Set **Tileset** to `interior`, the starter content's room kit.

## The afternoon sky

1. Open **View > Environment**.
2. Under **Sky**, set **Time of day** to `16`, **Sun azimuth** to `20`,
   **Sun elevation** to `55` and **Haze (turbidity)** to `2.8`. Set
   **Ground** to `0.22`, `0.2`, `0.17`, a warm brown that tints the light
   bouncing up from below.
3. Under **Clouds**, set **Cloud coverage** to `0.32`, **Cloud scale** to
   `0.75` and **Cloud speed** to `6`.
4. Under **Fog and exposure**, set **Exposure** to `1.25`.

Leave **Colour grade** as it is; its defaults are the look the example
uses.

## Make and name the zones

1. Open **View > Zone Map**. It shows Main's grid seen from above, with the
   first zone, `x+0000.y+0000.z+0000`, outlined as the active one.
2. Open **View > Zone Settings**. With the first zone active, type
   `Entrance Hall` into **Display name** and press Enter.
3. In the **Zone Map**, double-click the cell east of it (to the right).
   **Zone Settings** says "Empty cell (no zone yet)". Click **Create zone**,
   then name it `Gallery`.
4. Do the same for the next cell east and name it `Library`.
5. Double-click the Entrance Hall's cell again to make it active.
6. Press `Ctrl+S` (**File > Save**).

## What just happened

Each zone is saved as its own file, so a zone you don't touch never
changes. The display name is only for people: links, saves and scripts use
the zone's location ID, which never changes when you rename it.

## Next

- [2. Rooms from a tileset](walkthrough/rooms)
- [Make a world of zones](worlds/zones), for more on zones and the Zone Map
