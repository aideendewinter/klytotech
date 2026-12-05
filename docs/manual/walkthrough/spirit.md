---
title: 5. Death and the Spirit world
summary: Add a third world, Spirit, paired with Main, write the dissolve effect shift_death.kfx, and put a death zone in the Meadow's pond that kills Jac and shifts the player into the Spirit world's hall.
time: 45 minutes
needs: Chapters 1 to 4 (with the game module copied in chapter 4)
---

In this chapter you script Jac's death, the last step of the user story
(step 10): walking into the Meadow's pond kills Jac, the screen dissolves
from the Meadow into a cold blue-tinted view of a bare stone hall, and Jac
gets up there. The move is a **world shift**: the player, its physics body
and its camera move to another world in one tick, while an effect blends
the old world's picture into the new one's.

You will make three things: the Spirit world, the effect file, and an
entity with the game module's `JacDeathZone` component.

:::shot walkthrough-spirit-hall
The Spirit Hall at runtime: a bare floor slab under the Spirit world's sky, four stone pillars at the corners of a 16 m square, seen from head height at the south edge of the square
caption: The Spirit world: the same grid as the interior, with nothing in it but stone.
:::

## Add the Spirit world

:::steps
### List it and pair it with Main
With the editor closed, add two lines to `project.kproj`, after
`world "Outdoors"`:

```kdl
world "Spirit"
pair "Main" "Spirit" mirror="prefetch"
```

A `pair` must come after both worlds it names. Paired worlds must have the
same cell size; in exchange, while a Main zone is loaded the zone in the
same cell of Spirit is kept prefetched (`mirror="prefetch"`; `"lod"` keeps
it at LOD instead), so a shift between the two starts blending in the tick
it is asked for.

### Write the world file
Create `worlds/Spirit/Spirit.kworld`:

```kdl
world "Spirit" name="Spirit" seed=3
cell-size 32 16 32
overlap 4.0
hlod-levels 4
```

The cells and overlap must match Main's. The Spirit world has no tileset
and no `environment`, so it gets the default sky and lighting.

### Make its three zones
Open the editor, pick **Spirit** in the breadcrumb's world list, and in
the **Zone Settings** panel click **Create zone** on cell (0, 0, 0). Name it
`Spirit Hall`. Double-click cells (1, 0, 0) and (2, 0, 0) on the **Zone
Map**, create them and name them `Spirit Gallery` and `Spirit Library`.
:::

## Furnish the Spirit Hall

The Spirit world's zones each have a floor slab and four stone pillars.
Everything here is in the editor.

:::steps
### The floor
With Spirit Hall active, create an entity (`Ctrl+N`) and give it the same
`KlyRigidBody` (`motion` 0, `friction` 0.6) and box `KlyCollider`
(`half_extents` 16, 0.5, 16) as the Main zones' slabs, at (16, -0.3, 16).

### The pillars
Drag `kit/pillar.gltf` from the Assets panel four times and set the
pillars' positions to (8, 0.2, 8), (24, 0.2, 8), (8, 0.2, 24) and (24, 0.2,
24).

### The other two zones
Do the same in Spirit Gallery and Spirit Library (the example gives all
three zones the same slab and pillars).

### Save and quit
`Ctrl+S`, check `git diff --stat`, `Ctrl+Q`.
:::

## Write the shift effect

A shift effect is a small KDL file. Create `assets/fx/shift_death.kfx`:

```kdl
kfx version=1
composite "dissolve"
duration 1.5
curve "t" {
    key 0 0 interp="smooth"
    key 1 1
}
post "Spirit" desaturate=0.6 distortion=0.1 {
    tint 0.6 0.7 1.0
}
cue "sfx/shift_whoosh" at=0.0
```

- `composite` is how the two worlds' pictures are mixed: one of
  `crossfade`, `dissolve`, `radial-wipe` and `heat-haze`, or the name of
  your own Slang composite.
- `duration` is the default length in seconds when the shift gives none.
- `curve "t"` drives the blend over the duration: here it eases in and
  runs linearly to the end.
- `post "Spirit"` washes the Spirit world's picture out (60 per cent grey,
  a little distortion, a blue tint) during the blend, scaled by it: none
  at the start, all of it at the end of the blend.
- `cue` fires an audio cue by name a fraction of the way through. The
  example has no sound asset of that name, so the cue does nothing audible.

The game code refers to the effect by its asset GUID. Open the editor once
so it scans `assets/` and writes `assets/fx/shift_death.kfx.kmeta`; the
GUID is the `guid=` in that file, and the **Assets** panel shows it when
you select the effect. To keep the example's GUID instead, copy
`examples/jac/assets/fx/shift_death.kfx.kmeta` next to your file before
the scan:

```kdl
asset version=1 guid=5784384168098028541 type="unknown" hash=10232871689084772523
settings
```

[Author a world shift](worlds/shifts) covers the camera curves and custom
composites.

## Put a death zone in the pond

`JacDeathZone` is a component of the game module: an axis-aligned box that
kills the player who walks into it and shifts them to a point in another
zone. The editor doesn't know it, so write the entity in the zone file.

:::steps
### Add the entity to the Meadow
With the editor closed, add to
`worlds/Outdoors/zones/x+0000.y+0000.z+0000.kzone`, before the first
`section`:

```kdl
entity 5350631499571921666 {
    KlyName name="death_by_the_pond"
    KlyTransform { pos 32.0 0.0 52.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }
    JacDeathZone respawn_zone=11302940439461674434 effect=5784384168098028541 duration=1.5 {
        half_extents 3.0 2.0 3.0
        respawn_pos 17.0 0.2 17.0
    }
}
```

Use your effect's GUID for `effect` if it differs.

### Understand the fields
- The box is centred on the entity, 6 by 4 by 6 m: the pond's middle
  (the water is 14 m across, so the shallows are safe).
- `respawn_zone` is the zone key of `w:Spirit/x+0000.y+0000.z+0000`, the
  Spirit Hall. A zone key is a 64-bit hash of the world's key and the
  zone's cell, so it is the same in every project with a world called
  `Spirit`; the editor doesn't show it, so copy this number.
- `respawn_pos` is a point in that zone, in its local metres: the middle
  of the Spirit Hall's floor.
- `duration` overrides the effect's.

### Commit
`git add -A && git commit -m "Chapter 5: death and the Spirit world"`
:::

### What just happened

The module's `jac.death` system runs every tick after the update phase.
It finds the player's position and world, and for each `JacDeathZone` in
the same world checks whether the player is inside its box. When Jac is,
it sets `JacVitals.health` to 0 and `dead`, counts a death, and asks the
runtime for a world shift through the game API:

:::snippet snippets/walkthrough-jac-game.c#death-system
:::

`KLY_SHIFT_WAIT` makes the shift wait until the destination zone is
loaded (Outdoors isn't paired with Spirit, so the Spirit Hall is loaded
on demand; from Main it would already be prefetched).
`KLY_SHIFT_CARRY_ATTACHED` takes the camera along. While Jac is dead the
controller freezes the player; when the shift reports `KLY_SHIFT_DONE`,
the system brings Jac back to full health.

## Check your work

Run the player with modules:

```sh
KLY_INCLUDE_DIR=include zig-out/bin/klyto-player ~/projects/jac --modules
```

Walk through the portal into the Meadow and on into the pond, 12 m past
the frame. You should now see the Meadow dissolve, in about a second and a
half, into the Spirit Hall: four pillars on a bare floor, with the blue,
washed-out tint fading as the blend ends. The console logs:

```text
Jac died (1); shifting to Spirit
```

Jac can't move during the blend and walks again once it is done.

## Troubleshooting

- **Nothing happens in the pond**: the module isn't running (look for
  `runtime: game module 'jac_game' is not running` or a build error), or
  the zone file lost the `JacDeathZone` to an editor save (see
  [What the editor keeps](walkthrough/project#what-the-editor-keeps)), or
  the entity's box isn't where you think: your pond may be at a different
  height; `half_extents` is half the size along each axis.
- **`... skipping unknown component "JacDeathZone"`** from the player: the
  module didn't load before the zone; run with `--modules`.
- **Jac dies but the picture cuts instead of dissolving**: the effect's
  GUID is wrong, so the shift has no effect; compare `effect=` with the
  `.kmeta`.
- **The project doesn't open: "pair \"Main\" \"Spirit\": worlds must be
  listed before and differ"**: move the `pair` line below both `world`
  lines.
- **"paired worlds Main and Spirit must share a cell size"**: the two
  `cell-size` lines differ.
- **Jac falls forever in the Spirit world**: the Spirit Hall has no floor
  slab, or `respawn_zone` names another zone.

## Next

- [6. Jac's character](walkthrough/character)
- [Author a world shift](worlds/shifts)
- [Saves](gameplay/saves), for what a death and a shift do to a save
