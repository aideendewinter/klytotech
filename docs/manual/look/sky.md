---
title: Sky, time of day and grading
summary: Set a world's sky, sun, clouds, fog, exposure and colour grade in the Environment panel, change them while the game runs, override them from a component, and run a day-night cycle from a script.
time: 30 minutes
needs: The example project open in the editor (see Install and run the example)
---

Every world has an **environment**: a sky with a sun, haze and clouds, the
ambient light that comes from that sky, fog, an exposure, and a colour
grade. It is the world's lighting setup, like Unity's Lighting window or a
Godot WorldEnvironment. In this guide you turn the example's Meadow to
golden hour, watch the change land in the running game, give the Spirit
world a cold look of its own, and move the sun from a script.

:::shot sky
The Meadow at golden hour, looking into a low sun over the grass and trees
caption: The Meadow's sky with a low sun.
:::

## The Environment panel

Open it with **View > Environment**, or click the world's name in the
breadcrumb at the top of the editor and choose **Environment**.

- **World** at the top picks the world you are editing. The viewport
  shows the world you are working in; the panel says so when you edit
  another one.
- **Show the sky in the viewport** draws the sky behind the scene (the
  globe button in the viewport toolbar does the same). The viewport is lit
  by the world's environment either way, with its fog and its full colour
  grade, LUT included.
- **Light the viewport with the scene's lights** (on by default) lights
  the viewport with the lamps in the scene, as the game does (see [Lights
  and shadows](look/lights)). Untick it to see the scene by the sky alone.
- **Sky**: **Time of day** (hours, 12 is noon; the sun rises at 6 and sets
  at 18), **Sun azimuth** (turns the sun's path around the horizon),
  **Sun elevation** (how high the noon sun climbs), **Haze (turbidity)**
  (1 clear to 10 milky), **Sun intensity**, **Ambient** (how much light
  the sky adds), and tints for the sun, the top of the sky, the horizon
  and the **Ground** below it. Tick **Sun by direction** to aim the sun
  with **Sun direction** instead of a time of day.
- **Clouds**: **Cloud coverage** (0 clear to 1 overcast), **Cloud
  scale**, **Cloud speed** and **Cloud direction**.
- **Fog and exposure**: **Exposure** brightens or darkens the whole
  picture. Tick **Fog** for volumetric fog: **Fog density** at **Fog base
  height**, thinning out by **Fog height falloff** above it, **Fog
  anisotropy** (how much it glows towards the sun), **Fog distance**, and
  its colours.
- **Colour grade**: with **Grade** ticked, **Saturation**, **Contrast**,
  **Temperature** (cool to warm), **Tint** (green to magenta), then
  **Lift**, **Gamma** and **Gain** for the shadows, midtones and
  highlights, and an optional **LUT** (a colour lookup table image) with
  its **LUT strength**.

A world you haven't touched uses the defaults: mid-afternoon, light haze,
a few soft clouds, no fog, and Klytotech's painterly grade (slightly warm,
soft contrast). Your first change gives the world its own environment;
**Use defaults** at the bottom goes back.

Every drag is one undo step, and the viewport follows it as you drag.
While the game runs, the game follows it too.

:::compare look-sky-preview-off look-sky-preview-on
The Meadow in the editor viewport without and with the sky shown behind it
caption: The viewport without and with the sky.
:::

## Golden hour in the Meadow

:::steps
### Go to the Meadow
Click the world's name in the breadcrumb at the top and choose
**Outdoors**. Click the globe button in the viewport toolbar (**Sky
preview**) so the sky shows behind the terrain.

### Open the Environment panel
Click **Outdoors** in the breadcrumb again and choose **Environment**.
The panel opens on the Outdoors world.

### Lower the sun
Under **Sky**, drag **Time of day** from 16 to about 18.4. The sun drops
to the horizon, the light turns orange and the shadows stretch.

### Warm the haze and thin the clouds
Raise **Haze (turbidity)** to 4.5 and lower **Cloud coverage** to 0.2.
The horizon whitens and the glow around the sun widens.

### Push the grade
Under **Colour grade**, set **Temperature** to 0.3 and **Saturation** to
1.15. The whole picture warms. The grade works like a photo filter: it
changes the look without changing the lighting.

### Add evening fog
Under **Fog and exposure**, set **Fog density** to 0.006, **Fog height
falloff** to 0.08 and **Fog anisotropy** to 0.7. Mist gathers in the low
ground, with light shafts towards the sun.

### Save
Choose **File > Save All** (Ctrl+Shift+S). The environment is part of the
world, so it is saved with it.
:::

## Change it while the game runs

You can tune the look with the game running and see the result in the
game itself.

:::steps
### Play
Press **Play > Play** (F5) and walk Jac through the portal into the
Meadow.

### Change it
In the Environment panel, drag **Time of day**. The game follows as you
drag: the **Console** shows `play: took the edited environment of
Outdoors`. You don't need to save first.

### Keep it
The change is an edit like any other: it stays in the editor when you
stop the game. Save with **File > Save All** to keep it.
:::

Only the environment changes live this way. Other world settings take
effect the next time you press Play.

## Give the Spirit world its own look

The Spirit world uses the defaults. Give it a cold, washed-out look.

:::steps
### Pick the world
In the Environment panel, set **World** to **Spirit**. The panel reads
`This world uses the default environment; any change here gives it its own.`

### Dim the sky
Set **Time of day** to 19, **Haze (turbidity)** to 6, **Sun intensity**
to 0.6, **Ambient** to 0.9 and **Cloud coverage** to 0.8. Set
**Exposure** to 1.1.

### Cool the grade
Set **Saturation** to 0.55, **Temperature** to -0.35 and **Contrast** to
0.85, and give **Lift** a little blue (0.02, 0.03, 0.05).

### See it
Press F5, go through the portal and walk into the pond in the
Meadow. Jac dies and is shifted to the Spirit world, now cold and grey.
The shift blends one world's picture into the other, each with its own
look.
:::

## Override the environment with a component

An **Environment** component (`KlyEnvironment` in scripts) changes the
environment while its entity is loaded: a storm that rolls in, a dark
cave zone, or a day cycle. If several are loaded, the one with the
highest **Priority** wins.

It has two kinds of fields:

- **Fog and exposure replace the world's.** **Fog Density**, **Fog
  Height Falloff**, **Fog Base Height**, **Fog Anisotropy**, **Fog
  Albedo**, **Fog Distance** and **Exposure** are used as they are: **Fog
  Density** 0 means no fog. Copy the world's values in if you want to
  keep them.
- **Sky and grade fields change the world's only where they aren't 0.**
  **Time Of Day** (use 24 for midnight, since 0 means "keep"), **Sun
  Direction**, **Turbidity**, **Sun Intensity**, **Sun Tint**,
  **Ambient**, **Cloud Coverage** (below 0 for a clear sky), **Fog
  Color**, **Grade Saturation**, **Grade Contrast** and **Grade
  Temperature**.

:::steps
### Create an entity in the Meadow
In the Outdoors world, double-click the Meadow's zone on the **Zone Map**
to make it active. Choose **Edit > Create Entity** (Ctrl+N). A new entity
named `Entity` appears in the Outliner, selected.

### Add Environment
In the Inspector, click **Add Component** and choose **Environment**.
Its fields start at 0.

### Keep the fog and exposure
Set **Exposure** to 1, **Fog Density** to 0.002, **Fog Height Falloff** to
0.05, **Fog Anisotropy** to 0.6 and **Fog Distance** to 160: the Meadow's own
values.

### Make it overcast
Set **Cloud Coverage** to 0.9 and **Sun Intensity** to 0.5. Leave the other
sky fields at 0 to keep the world's.

### Play
The viewport turns overcast as soon as you set the fields: it shows the
environment with the component over it, like the game. Save (Ctrl+S) and
press F5: the Meadow is overcast in the game too.
:::

## A day-night cycle

A script can write the environment's fields like any component's (as
`time_of_day` and so on). This one advances the hour every tick and
writes it into the `KlyEnvironment` on the same entity. The hour is a
field, so a saved game keeps the time of day.

:::steps
### Create the script
Select the entity with the Environment, click **Add Component** and
choose **New Script...**. Type `DayCycle` and press Enter. The script
opens in the **Code** panel.

### Write it
Replace the text with:

:::snippet snippets/look-sky-day-cycle.c#script
:::

Press **Ctrl+S**. The editor builds the script and adds **Day Cycle** to
the entity.

### Set the speed
In the Inspector, **Day Cycle** starts at **Hours Per Minute** 60 (a day in
24 minutes) and **Hour** 15.

### Play
Press F5. The sun crosses the sky, sets in the west, and night falls.
:::

See [Scripting](gameplay/first-module) for more on scripts.

:::note
**The night is dark, and only dark.** The sky has no stars or moon yet,
and clouds cast no shadows on the ground. See [Known
issues](reference/known-issues).
:::

## What the player's settings change

Some of the look depends on the player's graphics settings, listed in
[Settings and performance](ship/performance):

- **Auto exposure** (on from the Medium preset up) adapts the exposure to
  the scene over time, like an eye; the world's **Exposure** is added on
  top. It meters what the player looks at, the middle of the screen most,
  and barely counts the sky, so a bright sky doesn't darken the ground.
  The editor's viewport uses the world's **Exposure** alone, so the game
  can look brighter or darker than the viewport.
- **Colour grading**: Off, Basic (no LUT) or Full.
- **Volumetric fog**: with it off, the world's fog isn't drawn.
- **Bloom** makes emissive surfaces and the sun glow.
- **Anti-aliasing**: TAA (the default) also smooths dithered hair and
  soft shadows.

## Troubleshooting

**The game didn't pick up my change.** Of the world's settings, only the
environment reaches a running game; the rest take effect the next time
you press Play. An **Environment** component's fields reach the game while
its entity is selected in the Inspector.

**The viewport and the game look different.** Check the player's
settings below: auto exposure, fog and grading quality change only the
game.

**`runtime: grading LUT GUID is not an RGBA8 strip of n*n x n`.** A LUT
image is N slices of N x N side by side (N*N pixels wide, N high), saved
as PNG. The grade runs without it until it is fixed.

**Interiors are lit by the sky.** There are no light probes yet: rooms
take the sky's ambient light through their walls. Lower the room world's
**Ambient** and light rooms with lamps (see [Lights and
shadows](look/lights)).

**Fog or the grade is missing in the game.** Check the player's settings:
volumetric fog Off hides fog and colour grading Off skips the grade.
Views through a portal at reduced quality skip fog too.

**An Environment component removed my fog.** Its fog and exposure replace the
world's; copy the world's fog values into the component.

## Next

- [Lights and shadows](look/lights): lamps for interiors and nights
- [Shader-graph materials](look/shader-graphs): materials lit by this sky
- [Settings and performance](ship/performance): the player's graphics
  settings
- [Author a world shift](worlds/shifts): the effect that blends two
  worlds' looks
- [Reference > Formats](reference/formats#kworld): the `environment`
  block of a world file
