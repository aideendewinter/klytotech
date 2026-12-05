---
title: 5. Death and the Spirit world
summary: Add a third world, Spirit, paired with the house, make the dissolve effect Jac's death plays, and mark the spot in the pond where Jac dies.
time: 30 minutes
---

In this chapter you set up Jac's death. Walking into the pond kills Jac:
the picture dissolves from the Meadow into a cold, blue-tinted stone hall,
and Jac gets up there. That move is a **world shift**: the player and the
camera move to another world in one step, while an effect blends one
world's picture into the other's.

:::shot walkthrough-spirit-hall
The Spirit Hall at runtime: a bare floor slab under the Spirit world's sky, four stone pillars at the corners of a 16 m square, seen from head height
caption: The Spirit world: the same grid as the house, with nothing in it but stone.
:::

You make three things here: the Spirit world, the effect, and the spot in
the pond. The script that ties them together comes in chapter 11.

## The Spirit world

1. Choose **File > New World...**. Set **World key** to `Spirit`, **World
   seed** to `3`, **World cell size** to `32`, `16`, `32` and **World
   overlap** to `4`, the same grid as Main. Leave the tileset empty. Click
   **Create World**.
2. Open **File > Project Settings...**. Under **World pairs**, set **Pair
   world A** to `Main`, **Pair world B** to `Spirit`, leave **Mirror** on
   `prefetch`, and click **Pair**.

Paired worlds are two versions of the same place, like the light and dark
worlds of a Zelda game. Each Main zone has a Spirit zone at the same spot,
and the engine keeps the partner ready so a shift is instant.

## Three spirit rooms

1. In the **Zone Map**, switch to **Spirit**. Make the first zone, name
   it `Spirit Hall`, and make the two east of it, `Spirit Gallery` and
   `Spirit Library`.
2. In each one, make a floor the same way as Main's (chapter 2): **Create
   Entity** at **Pos** `16`, `-0.3`, `16` with a static **Rigid Body**
   (**Friction** `0.6`) and a box **Collider** (**Half Extents** `16`,
   `0.5`, `16`).
3. In each one, drag `kit/pillar.gltf` in four times, to **Pos** `8`,
   `0.2`, `8`, then `24`, `0.2`, `8`, `8`, `0.2`, `24` and `24`, `0.2`,
   `24`.

## The death effect

1. Open **View > Effects**. Type `shift_death` and click **New Effect**.
   It starts as a dissolve: the old picture breaks up into the new one.
2. Set **Duration** to `1.5` seconds.
3. The effect's curve **t** runs from 0 to 1 over the duration and drives
   the dissolve. Set its first key's interpolation from `linear` to
   `smooth`, so the dissolve eases in.
4. Click **Post** to add a look for the arriving world. Set **World** to
   `Spirit`, **Desaturate** to `0.6`, **Distortion** to `0.1` and **Tint**
   to `0.6`, `0.7`, `1`: washed out, wavy and cold.
5. Click **Cue** and name it `sfx/shift_whoosh`, at `0` seconds. A cue is
   a named moment in the shift: it plays the sound of that name if your
   project has one (`assets/sfx/shift_whoosh.wav`, for example), and
   scripts hear about it either way.
6. Click **Save**. Click **Preview** to watch it over the viewport.

## Where Jac dies

1. Make the Meadow active (world **Outdoors**).
2. Press `Ctrl+N`, name the entity `death_by_the_pond` and set **Pos** to
   `32`, `0`, `52`, the middle of the pond.
3. Press `Ctrl+S`.

It's an empty marker for now. In chapter 11 it gets the `JacDeathZone`
script, where you set how big the deadly area is, the effect and where Jac
gets up.

## Check your work

Switch the **Zone Map** to **Spirit** and look at the Spirit Hall: a bare
floor and four pillars. In **File > Project Settings...**, **World pairs**
lists Main and Spirit.

## Next

- [6. Jac's character](walkthrough/character)
- [Author a world shift](worlds/shifts)
