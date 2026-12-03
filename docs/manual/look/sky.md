---
title: Sky, time of day and grading
summary: Set a world's procedural sky, sun, clouds, ambient light, fog, exposure and colour grade, override them from a component, and drive a day-night cycle from game code.
time: 30 minutes
needs: The example project, built; a text editor
---

Every world has a lighting environment: a procedural sky with a sun,
haze and clouds, the ambient light derived from that sky, volumetric fog,
an exposure, and a colour grade applied after tonemapping. In this guide
you will turn the example's Meadow to golden hour by editing the
`environment` node of its world file, watch the change land in a running
game without restarting it, give the Spirit world a grade of its own, and
finally move the sun from game code with a `KlyEnvironment` component.

:::shot sky
The Meadow at golden hour, looking into a low sun over the grass and trees
caption: The Meadow's procedural sky with a low sun.
:::

## Where each setting lives

| What | Where it is set | Who changes it |
| --- | --- | --- |
| Sky, sun, clouds, ambient, fog, exposure, grade of a world | the `environment` node of `worlds/<World>/<World>.kworld` | you, in a text editor |
| An override of part of it while an entity is loaded | a `KlyEnvironment` component on an entity in one of the world's zones | the Inspector, or game code |
| Whether TAA, auto exposure, bloom, fog and grading run at all | the graphics settings (`render.aa.mode`, `render.post.auto_exposure`, `render.post.grading`, ...) | the player, through the options menu; see [Settings and performance](ship/performance) |

There is no environment editor panel yet: the `environment` node is edited
as text. The editor reads it to light its viewport, so you can preview the
result there, but it has no widgets for it.

:::warn
**Edit world files with the editor closed.** The editor writes every world
file it has loaded when it saves, and pressing Play saves first. An
`environment` you typed into a `.kworld` while the editor had the project
open is overwritten by the editor's copy. Close the editor (or the
project) first, or use the standalone player with `--hot-reload` as below.
:::

## The environment node

This is the Outdoors world's environment, from
`examples/jac/worlds/Outdoors/Outdoors.kworld`:

```kdl
environment {
    exposure 1.45
    fog density=0.002 height_falloff=0.05 base_height=0.0 anisotropy=0.6 distance=160.0
    sky time_of_day=16.0 sun_azimuth=20.0 sun_elevation=55.0 turbidity=2.8 sun_intensity=1.0 ambient=0.7 {
        sun_direction 0.35 1.0 0.55
        sun_tint 1.0 1.0 1.0
        zenith 1.0 1.0 1.0
        horizon 1.0 1.0 1.0
        ground 0.16 0.21 0.1
        clouds coverage=0.32 scale=0.75 speed=6.0 direction=30.0
    }
    grade preset="neutral" saturation=1.06 contrast=0.9 temperature=0.12 tint=0.02 lut_strength=1.0 {
        lift 0.012 0.01 0.016
        gamma 1.0 1.0 1.0
        gain 1.0 0.99 0.97
    }
}
```

Everything is optional: a value you leave out keeps its default. A world
with no `environment` node at all (the example's Spirit world) gets the
defaults: mid-afternoon (15.5 h), a noon sun at 58 degrees, light haze, a
few soft clouds, no fog, and the painterly grade.

### The sun and the sky

| Key | Meaning |
| --- | --- |
| `time_of_day` | Hours, 0-24, 12 = noon. The sun rises in the east at 6, crosses the sky and sets in the west at 18; at night it is below the horizon. A negative value uses `sun_direction` instead. |
| `sun_azimuth` | Degrees the whole day arc is turned about the vertical (0: rising towards +X, culminating towards +Z). |
| `sun_elevation` | The noon sun's height above the horizon in degrees. |
| `sun_direction` | Direction towards the sun, used only when `time_of_day` is negative. |
| `turbidity` | Haze, 1 clear to 10 milky: a whiter horizon and a wider glow round the sun. |
| `sun_intensity`, `sun_tint` | Multiplier and colour multiplier on the sunlight. |
| `ambient` | Multiplier on the diffuse light from the sky. |
| `zenith`, `horizon` | Colour multipliers on the sky gradient. |
| `ground` | Albedo of the ground below the horizon (it bounces sun and sky light). |
| `clouds` | `coverage` 0 clear to 1 overcast, `scale` (larger = bigger clouds), `speed` (metres per second at cloud height), `direction` (degrees about +Y from +X). |

The sun's elevation drives every colour: the sunlight through the air of
that elevation, a deeper blue sky and warm horizon at golden hour, a
purple band at dusk, a dark night. The ambient light and the reflections
of materials, terrain and foliage come from the same sky model, so they
always match what is drawn. Clouds drift with presentation time, so they
move even while the simulation is paused.

### Fog and exposure

`fog` is volumetric: `density` is extinction per metre at `base_height`
(an absolute height in metres), falling off by `height_falloff` per metre
above it; `anisotropy` is how much light scatters forwards (0.6 gives
bright shafts towards the sun); `distance` is how far the fog volume
reaches (default 120 m). A child `albedo R G B` sets the scattering
colour and `color R G B` the ambient light it scatters (by default the
sky's horizon). Density 0, or no `fog` node, means no fog.

`exposure` is a multiplier on the scene before tonemapping. The example's
Main world uses 1.25 and Outdoors 1.45.

### The grade

The grade runs in the tonemap pass. Before the filmic curve: white balance
(`temperature` -1 cool to 1 warm, `tint` -1 green to 1 magenta),
`saturation` (1 unchanged, 0 grey) and `contrast` (1 unchanged). After it,
on display values: `lift` (added to the shadows), `gamma` (midtones) and
`gain` (a multiplier), each an RGB triple. Last, an optional lookup table.

- `preset="painterly"` (the default) starts from the engine's look:
  slightly warm, soft contrast, gentle saturation, cool lifted shadows.
  `preset="neutral"` starts from no change. Values you give replace the
  preset's.
- `grade off=#true` turns grading off for the world.
- `lut=GUID lut_strength=1` adds a 3D lookup table: an image asset laid out
  as a strip of N slices of N x N side by side (N*N wide, N high; blue
  picks the slice, red runs along x, green down y), display values in and
  out, blended by `lut_strength`. A PNG works (it cooks to RGBA8). The GUID
  is the `guid=` in the image's `.kmeta`.

## Golden hour in the Meadow

:::steps
### Look at the sky in the editor first
Open the example in the editor and switch to the Outdoors world (the
toolbar breadcrumb, or the Zone Map). By default the viewport's background
is the theme colour. Click the globe icon in the viewport toolbar (tooltip
**Sky preview (the world's sky behind the scene)**): the world's sky
appears behind the terrain. The viewport is lit by the world's
environment either way.

:::compare look-sky-preview-off look-sky-preview-on
The Meadow in the editor viewport without and with the sky preview
caption: The viewport's sky preview off and on.
:::

### Close the editor
Quit with **File > Quit** so that it won't write `Outdoors.kworld` over
your edit.

### Run the game with hot reload
From the checkout:

```sh
KLY_INCLUDE_DIR=include zig-out/bin/klyto-player examples/jac --hot-reload
```

```powershell
$env:KLY_INCLUDE_DIR = "include"; zig-out\bin\klyto-player.exe examples\jac --hot-reload
```

`--hot-reload` builds and reloads the game modules when their sources
change (so it compiles `src/` with `zig cc` like `--modules`), and also
watches the world files: every 30 frames the runtime reads each `.kworld`
again and, when its content changed, takes its new `environment` node.
Walk Jac through the portal into the Meadow.

### Move the sun towards evening
Open `examples/jac/worlds/Outdoors/Outdoors.kworld` in a text editor and
change the `sky` line's `time_of_day=16.0` to `time_of_day=18.4`. Save.
Within half a second the game logs
`runtime: reloaded the environment of Outdoors` and the sun drops to the
horizon, the light turns orange and the shadows stretch.

### Warm the haze and thin the clouds
Raise `turbidity` to `4.5` and set the clouds' `coverage` to `0.2`. Save.
The horizon whitens and the glow round the sun widens.

### Push the grade
In the `grade` node set `temperature=0.3` and `saturation=1.15`. Save. The
whole image warms; the grade applies after tonemapping, so it changes the
look without changing the lighting.

### Add evening fog
Change the `fog` line to
`fog density=0.006 height_falloff=0.08 base_height=0.0 anisotropy=0.7 distance=160.0`.
Save. Mist gathers in the low ground and light shafts show towards the
sun.

### Keep it or revert it
The file is the source: keep the edit and commit it, or undo it in your
text editor (the game picks the old values up again the same way). Later
editor sessions read whatever the file holds.
:::

**What just happened.** The world's `environment` node is presentation
only: it is not simulation state, it never enters a save or a replay
digest, and the runtime can take a new one at any frame. Only the
`environment` node is reloaded: other changes to a `.kworld` (cells,
zones, terrain settings) need a restart. The sky model (sun colour,
gradient, cloud colours and the ambient's spherical harmonics) is
computed on the CPU only when the settings change.

## Give the Spirit world its own look

The Spirit world has no `environment` node. Give it a cold, washed-out
grade and a dim, overcast sky.

:::steps
### Add the node
With the editor closed, open `examples/jac/worlds/Spirit/Spirit.kworld`
and add, after the `hlod-levels 4` line (before the first `zone`):

```kdl
environment {
    exposure 1.1
    sky time_of_day=19.0 turbidity=6.0 sun_intensity=0.6 ambient=0.9 {
        clouds coverage=0.8
    }
    grade preset="painterly" saturation=0.55 temperature=-0.35 contrast=0.85 {
        lift 0.02 0.03 0.05
    }
}
```

### See it
Play and walk into the pond in the Meadow: Jac dies and is shifted to the
Spirit world, which is now cold and desaturated. The world shift's effect
blends from one world's image to the other, each graded by its own
environment.
:::

## Override the environment from a component

A `KlyEnvironment` component overrides the world file's environment while
its entity is in the world a view renders (that is, while its zone is
loaded). With several, the highest `priority` wins; ties go to the lowest
GUID. Use it for a storm that rolls in, a room-sized change of exposure,
or a day cycle.

The override has two kinds of fields:

- **Fog and exposure replace the file's.** `fog_density`,
  `fog_height_falloff`, `fog_base_height`, `fog_anisotropy`, `fog_albedo`,
  `fog_distance` and `exposure` are taken as they are: `fog_density` 0
  means no fog and `exposure` 0 means 1. Copy the world's values into the
  component if you want to keep them.
- **Sky and grade fields override only where they are not 0.**
  `time_of_day` (use 24 for midnight, since 0 means "keep"),
  `sun_direction` (wins over any time of day), `turbidity`,
  `sun_intensity`, `sun_tint`, `ambient`, `cloud_coverage` (below 0 = a
  clear sky), `fog_color`, `grade_saturation`, `grade_contrast` and
  `grade_temperature` (below 0 = cooler).

:::steps
### Create an entity in the Meadow
Open the editor on the example, switch to the Outdoors world and make the
Meadow's zone `x+0000.y+0000.z+0000` active (double-click it on the Zone
Map). Choose **Edit > Create Entity** (Ctrl+N). A new entity named
`Entity` appears in the Outliner, selected.

### Add KlyEnvironment
In the Inspector, click **Add Component** and choose **KlyEnvironment**.
All its fields start at 0.

### Copy the fog and exposure
Set `exposure` to 1.45, `fog_density` to 0.002, `fog_height_falloff` to
0.05, `fog_anisotropy` to 0.6 and `fog_distance` to 160, the world file's
values, so the override keeps them.

### Override the sky
Set `cloud_coverage` to 0.9 and `sun_intensity` to 0.5: an overcast
afternoon. Leave the other sky fields at 0 to keep the world's.

### Play
Save (Ctrl+S) and press **Play > Play** (F5). In the Meadow the sky is
overcast. The editor's own viewport doesn't apply `KlyEnvironment`
components; it shows the world file's environment.
:::

## A day-night cycle from game code

A game module can write `KlyEnvironment` fields like any component. This
one adds a `DayCycle` component with a speed and the current hour, and a
system that advances the hour by the fixed simulation step and writes it
into the `KlyEnvironment` on the same entity. The component is the state,
so saves and hot reloads keep the time of day.

:::snippet snippets/look-sky-day-cycle.c#component
:::

:::snippet snippets/look-sky-day-cycle.c#system
:::

:::snippet snippets/look-sky-day-cycle.c#load
:::

Save it as a module of its own, `src/day_cycle.c` in your project (a
module's sources are `src/<name>/*.c`, or `src/<name>.c`), and list it in
`project.kproj` next to the example's `module "jac_game"` line:

```kdl
module "day_cycle"
```

Its `kly_module_load` must not share a source folder with another
module's (see [Your first game module](gameplay/first-module)). Then add
**DayCycle** to the entity with the `KlyEnvironment` from the previous
section and set `hours_per_minute` to 60 (a day in 24 minutes) and `hour`
to 15. In play the sun crosses the sky, sets in the west, and the night
falls dark.

:::note
**The night is dark, and only dark.** The sky has no stars or moon yet,
and clouds cast no shadows on the ground. See
[Known issues](reference/known-issues).
:::

## Exposure, TAA and the graphics settings

These belong to the player's graphics settings, not to the world, and are
listed with the rest in [Settings and performance](ship/performance):

- **Auto exposure** (`render.post.auto_exposure`, on from the Medium
  preset up) adapts the exposure to the scene's brightness over time, like
  an eye. The world's `exposure` is a compensation on top of it. Auto
  exposure meters the sky with the ground (the 40th to 95th percentile of
  the whole image), so a bright sky darkens the ground; the example's
  worlds raise their `exposure` to compensate. The editor viewport does
  not apply auto exposure, so the game may look brighter or darker than
  the viewport.
- **Anti-aliasing** (`render.aa.mode`: Off, FXAA or TAA; TAA by default)
  and **sharpening** (`render.aa.sharpening`). TAA jitters the projection
  and accumulates frames; it is also what converges ambient occlusion and
  dithered alpha (`alpha_dither` materials, hair).
- **Colour grading** (`render.post.grading`: Off, Basic, Full). Basic
  applies the grade without its LUT; Full adds the LUT.
- **Volumetric fog** (`render.volumetric_fog`: Off, Low, High). With it
  off, the world's `fog` isn't drawn.
- **Bloom** (`render.post.bloom`) makes emissive surfaces and the sun glow.

## Troubleshooting

**Nothing changes when I save the `.kworld`.** Only a runtime started with
`--hot-reload` (or the editor's Play, which runs with hot reload) watches
world files; a plain `klyto-player` reads them once. Also check the log:
on a parse error the runtime keeps the old environment and logs
`runtime: PATH: ERROR (environment kept)`.

**My environment edit disappeared.** The editor saved its loaded copy of
the world over it (on **File > Save** or on Play). Edit world files with
the editor closed.

**`runtime: grading LUT GUID is not an RGBA8 strip of n*n x n`.** The LUT
image isn't N*N pixels wide and N high, or it didn't cook to RGBA8 (an
HDR or KTX2 image). Export it as PNG. The grade runs without the LUT.

**The viewport doesn't show the LUT.** The editor previews a world's grade
without its LUT; the LUT is loaded by the game's runtime only.

**Interiors are lit by the sky.** There are no light probes yet: rooms
take the sky's ambient light through their walls and reflect the sky
indoors. Lower the room world's `ambient` and light rooms with lamps (see
[Lights and shadows](look/lights)).

**Fog or the grade is missing in the game.** Check the player's settings:
`render.volumetric_fog` Off hides fog and `render.post.grading` Off skips
the grade. Portal views at reduced quality skip volumetric fog too.

**A `KlyEnvironment` removed my fog.** Its fog and exposure replace the
world file's; copy the world's fog values into the component.

## Next

- [Lights and shadows](look/lights): lamps for interiors and nights
- [Shader-graph materials](look/shader-graphs): materials lit by this sky
- [Settings and performance](ship/performance): presets and every
  `render.*` setting
- [Author a world shift](worlds/shifts): the effect that blends two
  worlds' looks
- [Hot reload](gameplay/hot-reload)
