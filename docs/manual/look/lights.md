---
title: Lights and shadows
summary: Light rooms with point and spot lights, choose which lights cast shadows, build a lamp like the example's, and make a light flicker from a script.
time: 25 minutes
needs: The example project open in the editor (see Install and run the example)
---

The sun comes from the world's sky (see [Sky, time of day and
grading](look/sky)). Every other light is a **point** or **spot** light:
a **Light** component on an entity, the way a Light component sits on
a GameObject in Unity. In this guide you look at how the example's warm
pendant lamps are made, add a spot light with shadows, and make a lamp
flicker with a script.

:::shot hall
The Entrance Hall's sitting room lit by warm pendant lamps over the furniture
caption: The Entrance Hall, lit by three pendant lamps; the one over the sitting room casts shadows.
:::

## The Light component

The Inspector shows it as **Light**; in scripts it is `KlyLight`.

| Field | What it does |
| --- | --- |
| **Type** | **Point** shines in every direction; **Spot** shines in a cone along the entity's forward (-Z) axis |
| **Color** | The light's colour (black means white) |
| **Intensity** | Brightness at 1 metre; light falls off with the square of the distance |
| **Range** | Where the light has faded to nothing, in metres (0 means 10) |
| **Inner Angle**, **Outer Angle** | A spot's cone: full brightness inside the inner angle, fading to nothing at the outer one (0 means 25 and 40 degrees) |
| **Shadows** | The light casts shadows |

Lights only change how the game looks, never how it plays, so changing
them can't break a replay or a saved game.

## Look at a lamp

:::steps
### Open the Entrance Hall
Open the example. It starts in the Main world with the Entrance Hall as
the active zone.

### Find the lamps
Every light is drawn in the viewport as a small three-armed star in its
colour. Look up under the ceiling: there are three warm stars over the
hall.

### Select the sitting-room lamp
Click `hall_lamp_2` in the **Outliner** and press **F** to frame it. The
viewport draws the light's range as three circles (10 m), and the
**Inspector** shows its **Transform**, **Light** and **Static Mesh**.

The viewport is lit the way the game is: the lamps light the room, and
the sitting-room lamp casts soft shadows from the furniture. To see the
room by the sky alone, untick **Light the viewport with the scene's
lights** in the **Environment** panel.

### Change the lamp
In the Inspector, set the lamp's **Intensity** to 30 and its **Color** to
a cooler white. The sitting room turns brighter and whiter as you drag.
**Edit > Undo** (Ctrl+Z) takes each change back.

### Change it while the game runs
Press **Play > Play** (F5) and keep the lamp selected. Change its
**Intensity** again: the running game takes the new value at once. Stop
the game (**Play > Stop**, Shift+F5); your change stays in the editor.
:::

:::shot look-lights-selected
The Entrance Hall in the editor with the sitting-room lamp selected: its warm star and range circles in the viewport, and its Light in the Inspector with Type Point
caption: A selected light shows its range in the viewport.
:::

### How the lamp is made

Each lamp is one entity with a light and a mesh:

- **Light**: a warm **Point** light, 2.9 m up under the ceiling, with
  **Shadows** ticked on this one.
- **Static Mesh**: the kit's `kit/lamp.gltf`, built around the light: a
  chain, an iron cap, a shade open below and a bulb. The bulb and the
  inside of the shade use a glowing (emissive) material, so they glow and
  bloom. A glowing surface lights nothing by itself: the Light does.
- The bulb sits just above the light, so a shadow-casting light isn't
  shut in by its own shade.

The other two lamps in the hall, the Gallery's and the Library's are the
same without shadows.

## Add a spot light with shadows

Next, a reading light over the writing table: a spot pointing down that
casts shadows.

:::steps
### Create the entity
Look at the spot where you want the light and choose **Edit > Create
Entity** (Ctrl+N). A new entity named `Entity` appears in front of the
camera, in the active zone, and is selected.

### Name and place it
In the Inspector, type `reading_light` into the name field at the top.
Move it with the move gizmo (**W**) to about 2.6 m above the floor.

### Add the light
Click **Add Component** and choose **Light**. Set **Type** to **Spot**,
**Intensity** to 25, **Range** to 6, **Inner Angle** to 20, **Outer
Angle** to 35, pick a warm **Color**, and tick **Shadows**.

### Point it down
A selected spot light draws its cone in the viewport. It points along the
entity's forward axis, which is level at first. Switch to the rotate
gizmo (**E**) and turn the entity until the cone points at the floor. The
pool of light follows in the viewport as you turn it.

### Give it a lamp (optional)
Drag `kit/lamp.gltf` from the **Assets** panel into the viewport and move
it to the same place, or add a **Static Mesh** to `reading_light` and
pick the lamp in its **Asset** field. Keep the light below the shade, or
the shade blocks it.

### Save and play
Save (Ctrl+S) and press F5. In the game too, a pool of warm light falls on
the floor, with sharp shadows from what stands under it.
:::

## Shadows

- **The sun** casts shadows over the first 150 m from the camera (the
  player's shadow settings change the distance).
- **Point and spot lights** with **Shadows** ticked share a budget of 16
  shadow slots. A spot light takes one, a point light six (one per
  direction). So at most two shadowed point lights fit beside four
  shadowed spots, or sixteen shadowed spots. Lights past the budget still
  light the scene, without shadows.

Lamp shadows need the player's shadow quality at Medium or better, and
aren't drawn in views through a portal at reduced quality. They don't
depend on the sun: lamps cast shadows at night too.

Because the budget is shared, give shadows to the one or two lamps whose
shadows the player will notice, as the example does with `hall_lamp_2`,
and leave the rest without.

## Light an interior

Without help, a room takes the sky's ambient light straight through its
walls and ceiling. **Light probes** fix that: a grid of probes fills the
room, each one looks around and records how much sky it can see and the
light bouncing off the walls, and surfaces in the room are lit by what
the nearest probes saw. A room with a doorway is bright by the door and
darker at the back; a closed cellar is dark except for its lamps.

A **reflection probe** does the same for shiny surfaces: it takes a
picture of the room around it, and polished floors and metal in the room
reflect the room instead of the sky.

:::steps
### Stand in the room
Fly the viewport camera into the room you want to light.

### Add the probes
In the **Environment** panel, click **Add room probes**. The editor finds
the walls, floor and ceiling around the camera and adds two entities
sized to the room: `light_probes` (a grid) and `reflection_probe`. The
room darkens where the sky can't reach as the probes fill in, over a
second or two.

### Check the box
Select `light_probes`. Its **Light Probe** component's **Size** is the
room's, and **Spacing** is the distance between probes (0 means 2 m).
If the room is L-shaped or the walls were missed, move the entity to the
room's middle and click **Fit to room** under the component, or set the
**Size** by hand. Give each part of an L-shaped room its own probes.

### Bake
Probes update a few at a time while the light changes (the time of day,
a lamp you edit). Click **Bake probes** to update them all at once, for
example before taking a screenshot; it takes three frames, one for each
bounce of light off the walls.
:::

| Field | What it does |
| --- | --- |
| **Type** | **Grid** fills the box with light probes; **Reflection** takes one picture from the entity's position for the box's shiny surfaces |
| **Size** | The box, in metres, centred on the entity and lined up with the world's axes |
| **Spacing** | Grid: metres between probes (0 means 2). Reflection: how far the reflection blends in at the box's edges (0 means 0.5 m) |

Tips:

- Keep the grid's box just inside the walls. Surfaces outside the box,
  like the outside of the walls, keep the sky's light.
- Probes see the zones' objects and lamps, not the terrain.
- In the game, the player's **Light probe updates** setting decides how
  many probes are redrawn per frame while the light changes (see
  [Settings and performance](ship/performance)).
- Ambient occlusion still darkens corners and creases on top, and warm
  lamps give the rooms their colour.

## Make a lamp flicker

A script can change a light every tick. This one dims the light by a
random amount every few ticks. `kly_random` gives each lamp its own
numbers, the same on every run and in a replay.

:::steps
### Create the script
Select a lamp (`hall_lamp_0`), click **Add Component** and choose **New
Script...**. Type `LampFlicker` and press Enter. The script opens in the
**Code** panel.

### Write it
Replace the text with:

:::snippet snippets/look-lights-flicker.c#script
:::

Press **Ctrl+S**. The editor builds the script and adds **Lamp
Flicker** to the lamp.

### Tune it
In the Inspector, **Lamp Flicker** starts with **Depth** 0.4 (how far
the light dims) and **Ticks Per Step** 4 (60 ticks are one second). Leave
**Base Intensity** at 0 to flicker around the light's own intensity.
Every flickering lamp flickers differently.

### Play
Press F5. The lamp flickers.
:::

## Troubleshooting

**The lamp doesn't light anything in the editor.** Check that **Light
the viewport with the scene's lights** is ticked in the **Environment**
panel, and that the lamp's zone is in the world you are viewing: the
viewport, like the game, lights a world with its own lamps only.

**A light has no shadows.** Check, in order: **Shadows** is ticked; the
player's shadow quality is Medium or better; the shadow budget isn't
already used up by other lights in view (six slots per shadowed point
light, one per spot); the light isn't seen through a portal.

**A light pops on and off in the distance.** A view draws at most the 64
nearest lights whose range reaches within 250 m of the camera. Lower
ranges, or merge lamps that sit together into one light.

**A light shows in one world but not through a portal.** A view draws
its own world's lights only.

**A room is too bright with the lamps off.** That is the sky's ambient
coming through the walls: the room has no light probes, or its probes'
box doesn't reach that part of the room. Add probes (above), or check
the **Size** of the ones there.

**A dark band or blotch on a wall inside a probe box.** A probe sits
inside a wall or a large object. Move the grid or change its
**Spacing** so the probes fall in open space; probes buried in
something are ignored once they've been captured.

## Next

- [Sky, time of day and grading](look/sky)
- [Shader-graph materials](look/shader-graphs): glowing materials for
  bulbs and screens
- [Settings and performance](ship/performance): shadow quality and
  ambient occlusion
- [Rooms from a tileset](walkthrough/rooms), where the lamps hang
- See the reference: [Inspector](editor/inspector), [Environment and sky](editor/environment).
