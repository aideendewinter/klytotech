---
title: Sky, time of day and grading
summary: Set a world's sky, sun, clouds, fog, exposure and colour grade in the Environment panel, give it real suns, moons, stars, a calendar and tides (Earth's or your own), change them while the game runs, override them from a component, and run a day-night cycle from a script.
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
  scale**, **Cloud speed**, **Cloud direction**, and **Cloud shadows**
  (how dark the clouds' shadows on the ground are; 0 for none).
- **Suns, moons and stars**: a sky with real bodies in it, Earth's or
  one you design ([below](#suns-moons-and-stars)).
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

For a sky that keeps its own time, with the sun, moon and stars where
they belong on any date, use a celestial sky instead (next section).

## Suns, moons and stars {#suns-moons-and-stars}

Tick **Suns, moons and stars** in the Environment panel and the world's
sky is made of real bodies: one or more suns, moons, a starry night, a
calendar and tides. The game clock drives them, so dawn comes when the
calendar says, the moon goes through its phases, and every replay sees
the same sky. **Time of day** no longer places the sun; the haze,
clouds, tints, fog and grade above still shape the look.

:::shot look-sky-celestial-earth
The Meadow at night under Earth's sky: the Moon at first quarter, stars over the trees
caption: Earth's sky over the Meadow: the Moon lit from the west, the stars turning about the pole.
:::

### Earth's sky

:::steps
### Turn it on
In the Environment panel (Outdoors world), open **Suns, moons and
stars** and tick **Suns, moons and stars**. The sky becomes Earth's at
the place and date under **Presets**.

### Pick a place and a date
Set **Earth latitude** and **Earth longitude** (degrees; north and east
are positive) and **Earth year**, **Earth month** and **Earth day**, then
click **Earth**. The sun, the Moon (with its real phase) and the 9,000
brightest stars stand where they stood there on that date.

### Scrub through the day
Drag **Preview time of day**. The viewport shows the sky at that hour:
the sun crosses, sets in the west, and the stars come out and turn about
the pole star. **Preview day** moves through the year: the noon sun
climbs in summer and sinks in winter, and the Moon waxes and wanes.

### Start the game there
Click **Start here** to make the previewed moment the start of the game's
clock. **Time rate** speeds the sky up (60 runs a day in 24 minutes).
Save and press F5.
:::

The preview is only for the editor; it isn't saved. **Back to the start**
returns to the game's start.

### A sky of your own

The same section builds any sky. Click **Lattice plane, three moons** for
an example to start from: a flat world under a moving grid of suns, with
three very different moons.

:::shot look-sky-celestial-plane
A flat world at dusk: two suns low over the horizon, a large pale moon and a small dark one above
caption: The example sky: a lattice of suns, a two-sun evening, three moons.
:::

- **World** is **Sphere (a planet)**, like Earth, or **Plane**: a flat
  world without an edge. On a plane the suns and moons are real bodies
  at a height over the ground, so where you stand changes what you see.
  Travel far enough and the arcs shift; a ship that keeps pace with a sun
  keeps it overhead. Far suns sink towards the horizon and fade in the
  air, so nights are dark.
- **Calendar**: Gregorian, or **Custom**: a day of any length divided
  into your own units (watches, bells, anything), your own months, and
  **intercalary** days outside the months, added by a rule (**Leap
  every**, **Leap days**) or a seeded number between **Intercalary min**
  and **Intercalary max**. Years you have written down (a chronicle, a
  campaign's history) override the rule: put them in a JSON file and
  click **Import years** (Reference > Formats shows the layout).
- **Suns**: **Add sun** for each, with its **temperature** (its colour:
  3,000 K is red, 5,778 K white like ours, 10,000 K blue), **diameter**,
  **limb darkening**, **corona** and **spots**, and whether it **Casts
  shadows**. Every sun that is up lights the world and, with shadows
  ticked, casts its own shadow: two suns, two shadows.
- **Sun lattice** (planes): a grid of suns moving across the sky,
  **Spacing** apart along their track and **Row spacing** across it, at
  **Height**. Each sun differs a little (**Size variation**, a
  **Temperature** range); **Companion chance** gives a few of them a
  companion, so some days have two suns.
- **Seasons** (planes): how the year feels at **Home x**/**Home z**: at
  each point of the year (**At**), how high the suns climb
  (**Culmination**), how far their rising point moves (**Rise offset**)
  and how long the day is. The sky is fitted to the table at home;
  elsewhere it differs as it would.
- **Moons**: **Add moon** for each. Its **Orbit** is a **Path** across
  the sky, a circle **Through the plane** (it disappears below the world
  for part of each cycle) or **Above the plane**. Periods can vary from
  cycle to cycle (**Period max**), moons can run backwards
  (**Retrograde chance**), skip a cycle (**Vanish chance**), change
  **Colours through a cycle**, and spin. Pick a **Texture** for its
  surface or let **Seas** paint one, and a **Mesh** for a moon that isn't
  round (or **Shape** and **Lumps** for a seeded potato). Every moon is
  lit by the suns where it is, so its phase is right whichever way the
  light comes.
- **Stars**: Earth's **Catalogue**, a **Procedural** field of your own
  (**Star density**, **Star seed**) or **None**, turning about an axis
  once per **Rotation period** and drifting through the year.
- **Tide amplitude** and **Mean sea level**: the sea rises and falls with
  the bodies' pull (each moon's and sun's **Tide**).

### Ask the sky from a script

Scripts read the date, the bodies and the sea level, and they are the
same in every replay, so you can branch on them:

```c
KlyCalendarDate today;
if (kly_sky_date(s, &today) && today.intercalary)
    kly_print(s, "a day outside the months");

KlyCelestialBody sun;
bool day = kly_sky_sun(s, &sun);     /* the brightest sun that is up */

KlyCelestialBody moon;
if (kly_sky_moon(s, 0, &moon) && moon.visible && moon.phase > 0.45f && moon.phase < 0.55f)
    kly_print(s, "full moon tonight");

KlyTide tide;
if (kly_tide(s, &tide))              /* the sea level under this entity */
    kly_print(s, "sea at %.2f m, %s", tide.height, tide.rate > 0 ? "rising" : "falling");
```

`kly_sky_state(s, &state)` gives every body at once and
`kly_sky_system(s, &desc)` the calendar's names. The full list is in
[Scripting](gameplay/first-module).

## What the player's settings change

Some of the look depends on the player's graphics settings, listed in
[Settings and performance](ship/performance):

- **Auto exposure** (on from the Medium preset up) adapts the exposure to
  the scene over time, like an eye; the world's **Exposure** is added on
  top. It meters what the player looks at, the middle of the screen most,
  and barely counts the sky, so a bright sky doesn't darken the ground.
  What is seen through a portal counts as well, so a dark room through a
  portal in a sunlit field looks dark at first and opens up as you walk
  in, with no jump when you step through.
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

**The sun doesn't follow Time of day.** With **Suns, moons and stars**
ticked the bodies place the sun; untick it to go back to **Time of
day**, or use **Preview time of day** to look at another hour.

**A moon's mesh shows round.** The mesh is still cooking, or isn't a
model. The Console says `moon mesh ... can't be loaded`.

**Interiors are lit by the sky.** Give the rooms light probes (see
"Light an interior" in [Lights and shadows](look/lights)): without them a room
takes the sky's ambient light through its walls.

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
- See the reference: [Environment and sky](editor/environment).
