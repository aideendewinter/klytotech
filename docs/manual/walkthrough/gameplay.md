---
title: 11. The gameplay scripts
summary: Add the five small C scripts that make it a game (Jac's vitals and controls, the greeter, the doors and the death zone), play the whole session, and build a game you can share.
time: 1 hour
---

In this last chapter you make it a game. Five short scripts do the work:
Jac gets health, a controller and the look from chapter 6; the greeter
learns how far Jac is; the doors slide up as Jac comes near; and the pond
kills Jac and sends the player to the Spirit world. Then you play the
whole session and build it.

:::shot walkthrough-jac-hall
Jac in the Entrance Hall seen from the third-person camera, the greeter waving, the HUD in the top-left corner
caption: Jac's first session, playing.
:::

## How scripts work

A **script** is a component written in C, like a MonoBehaviour in Unity
or a script attached to a node in Godot. Its fields show in the Inspector
and are saved with the zone; its callbacks (`on_start`, `on_update` and
so on) run every tick on each entity that has it. Scripts live in the
project's `scripts/` folder, and the editor rebuilds them as soon as you
save, while the editor keeps running.

You write them in the editor's **Code** panel. [Components and
systems](gameplay/components) has more; this chapter explains just what
these five scripts use.

:::shot walkthrough-code-panel
The Code panel with JacDoor.c open: its fields, the on_start and on_update callbacks, and the Problems list empty
caption: A script in the Code panel. Saving rebuilds it.
:::

## A shared header

`JacVitals`, Jac's health, is read by three scripts and the HUD, so its
fields go in a small header the scripts share.

1. Choose **File > New Script...**. In the dialog, pick **Header (.h)**,
   type `jac` and click **Create**. The editor writes `scripts/jac.h` and
   opens it in the **Code** panel.
2. Select all (`Ctrl+A`), paste this text over it, and press `Ctrl+S`:

   ```c
   /* Types more than one of Jac's scripts reads. */
   #ifndef JAC_H
   #define JAC_H
   #include "kly/script.h"

   /* On the player: health, deaths, the world shift in flight; the HUD binds
    * to it (JacVitals.c). */
   #define JAC_VITALS_FIELDS(F)                                      \
       F(float, health, KLY_RANGE(0.0, 1000.0))                      \
       F(float, max_health, KLY_RANGE(1.0, 1000.0))                  \
       F(uint32_t, deaths, KLY_READ_ONLY)                            \
       F(bool, dead, KLY_READ_ONLY)                                  \
       F(uint32_t, shift, KLY_TRANSIENT KLY_HIDDEN)
   KLY_SCRIPT_TYPE(JacVitals, JAC_VITALS_FIELDS)
   #endif
   ```

A script's fields are a list: type, name, then hints for the Inspector
(`KLY_RANGE` gives a slider's range, `KLY_READ_ONLY` shows but doesn't
edit, `KLY_HIDDEN` doesn't show). `KLY_TRANSIENT` fields aren't saved.

## Make a script

A script starts in one of two ways:

- **On an entity you placed**: select it, click **Add Component** in the
  Inspector, pick **New Script...**, type the name and click **Create and
  Add**. The editor writes `scripts/<name>.c` from a template, builds it
  and adds it to the entity.
- **On no entity yet**: choose **File > New Script...**, leave **Script
  (.c)** picked, type the name and click **Create**. Two of the scripts
  belong on the player, who only exists while the game runs, and one on
  the doors, which come with the tiles; these scripts find their own
  entities.

Either way the script opens in the **Code** panel (**View > Code**).
Select all (`Ctrl+A`), type or paste the script's text below, and press
`Ctrl+S`. The editor rebuilds; problems show under the code.

## JacVitals: Jac's health

Make it with **File > New Script...**:

```c
/* JacVitals: on the player (added when it appears): health, deaths and the
 * world shift in flight (JacDeathZone kills); alive again, at full health,
 * once the shift is done. */
#include "jac.h"

KLY_SCRIPT_DEFINE(JacVitals, JAC_VITALS_FIELDS, on_late_update)
KLY_DEFAULTS(JacVitals, .health = 100, .max_health = 100)
KLY_SCRIPT_OPTIONS(JacVitals, .player = true)

static void JacVitals_on_late_update(KlyScript *s, JacVitals *self, float dt) {
    (void)dt;
    if (!self->dead || !kly_shift_done(s, self->shift)) return;
    self->dead = false;
    self->shift = 0;
    self->health = self->max_health;
}
```

- `KLY_SCRIPT_DEFINE` is the script whose fields are in the header;
  `KLY_SCRIPT` (below) declares the fields in the `.c` file itself.
- `KLY_DEFAULTS` are the values a new component starts with.
- `.player = true` adds the script to the player when it appears.
- `on_late_update` runs after every other script's update: once the death
  shift has finished, Jac is alive again at full health.

## JacController: walking and the look

Make it with **File > New Script...**:

:::snippet ../../examples/jac/scripts/JacController.c
:::

- `on_start` runs once. It gives Jac a character controller (a capsule
  that walks and climbs steps, like Unity's CharacterController), lets Jac
  go through portals, puts on the look from chapter 6 by its asset name,
  and makes the game's view follow `main_camera`.
- `on_update` sets the walking speed, freezes Jac while dead or while the
  `intro` cutscene plays, and turns Jac to face the way they walk.
- `kly_action` reads the input map's actions (`move_x`, `move_z`).

## JacGreeter: the greeter's eyes

Select the greeter and make it there:

:::snippet ../../examples/jac/scripts/JacGreeter.c
:::

Every tick it measures how far Jac is, across the floor, and hands the
greeter's animation graph its two parameters: `near` and `distance`
(chapter 7). In the Inspector, set **Jac Greeter**'s **Radius** to `4`.

## JacDoor: sliding doors

Make it with **File > New Script...**:

:::snippet ../../examples/jac/scripts/JacDoor.c
:::

Each door tile spawns a door panel that already has **Jac Door** with a
**Radius** of 3 metres and an **Open Height** of 2.7. `on_start` remembers
where the door rests; `on_update` slides it up while Jac is within the
radius and down again when Jac leaves. The door's collider moves with it.

## JacDeathZone: the pond

Make the Meadow active, select `death_by_the_pond` and make it there:

:::snippet ../../examples/jac/scripts/JacDeathZone.c
:::

When Jac steps inside the box, `kly_shift_to` moves the player to a spot
in another zone, playing an effect over the move, and the script marks Jac
dead. The field hints make the Inspector helpful: `KLY_HALF_EXTENTS` draws
the box in the viewport, `KLY_ZONE_REF` picks a zone, `KLY_POINT_IN` a
point inside it, and `KLY_ASSET_REF_OF("kfx")` an effect.

Set its fields in the Inspector:

1. **Half Extents** `3`, `2`, `3`: a 6 by 6 metre box over the pond.
2. **Respawn Zone**: the `Spirit Hall`.
3. **Respawn Pos** `17`, `0.2`, `17`: the same spot as the hall's start.
4. **Effect**: `fx/shift_death.kfx`. **Duration** `1.5`.
5. Press `Ctrl+S`.

## Play the session

Make the Entrance Hall active and click **Play**. The intro glides to the
greeter, then you're behind Jac, in their T-shirt and curls, with the HUD
showing "Health 100" and "Deaths 0". Walk to the greeter and it waves.
Walk east and the door slides up. Go back through the portal into the
Meadow and walk into the pond: the picture dissolves into the cold Spirit
Hall, the HUD says "Deaths 1", and Jac gets up. Press `Esc`.

## Build the game

1. Choose **File > Build Game...**.
2. Leave **Target** on this computer's system and **Configuration** on
   `Release`, and click **Build**. The editor saves, cooks every asset,
   compiles the shaders and scripts, and puts the game in a folder of its
   own.
3. Click **Run** to play the built game, or **Open Output Folder** to see
   it. Zip that folder and anyone can play your game.

## What you made

Three worlds, thirteen zones, a tiled house with sliding doors, a meadow
with a pond, a portal between them, a death and a rebirth, a character, a
waving greeter, a cutscene, a glowing material, a HUD, five scripts and a
build. That's every part of the engine a game uses.

## Next

- [Components and systems](gameplay/components)
- [Hot reload](gameplay/hot-reload)
- [Package your game](ship/package)
