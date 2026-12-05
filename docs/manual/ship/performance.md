---
title: Settings and performance
summary: The graphics options your players get, how to watch your game's frame time in the editor, and what to check in your content before you ship.
time: 20 minutes
needs: The example project open in the editor
---

Every game made with Klytotech comes with an options screen: players pick
their window mode, resolution scale, shadows, foliage and the rest to fit
their machine. You don't build it. This page shows what players get, how
to watch your game's cost while it runs in the editor, and the parts of
your content that cost the most.

## What players get

In the game, **Escape** (or **Start** on a gamepad) opens the options
screen. It is built from the engine's settings: one section per category
(Display, Anti-aliasing, Detail, Lighting, Post-process, Portals, World
shifts), with a toggle, a slider or a list for each setting. Changes apply
at once (**Texture quality** at the next start); the game's own controls
are paused while the screen is open.

The settings start at the **High** preset. These are the ones that cost
the most, and what the presets do with them:

| Setting | Low | Medium | High | Ultra | What it costs |
| --- | --- | --- | --- | --- | --- |
| **Render scale** | 0.75 | 0.85 | 1.0 | 1.0 | the 3D resolution; the UI stays sharp |
| **Anti-aliasing** | FXAA | TAA | TAA | TAA | |
| **Shadow quality**, **Shadow cascades**, **Shadow distance** | low, 1, 50 m | medium, 2, 100 m | high, 3, 150 m | ultra, 4, 300 m | the sun's shadows |
| **Ambient occlusion** | off | SSAO | GTAO | GTAO | contact shadows |
| **Volumetric fog** | off | low | high | high | |
| **View distance** | 1000 m | 1500 m | 2000 m | 4000 m | how far zones draw |
| **Distant zone detail** | 0.5 | 0.75 | 1 | 1.5 | how soon far zones switch to simpler versions |
| **Foliage density** | 0.25 | 0.5 | 0.75 | 1 | the share of scattered plants drawn |
| **Portal recursion**, **Portal views per frame** | 1, 2 | 1, 4 | 2, 6 | 3, 10 | each visible portal draws the scene again |
| **World shift effects** | simplified | simplified | full | full | the transition effect of a world shift |

Below a render scale of 1, the **Upscaler** setting brings the image back
up: **Spatial (FSR 1 style)** is the one to try first.

Settings change only what is drawn, never the game itself: a player on Low
and a player on Ultra play exactly the same game, and replays and saves
work across them.

:::note
**Limitations.** The options screen lists the settings one by one; it has
no preset row. Players' changes last until the game closes: they aren't
saved yet, and there is no way to ship a different default than High.
**Resolution width**, **Resolution height** and **HDR** are listed but
have no effect. See [Known issues](reference/known-issues).
:::

The setting names, their ranges and every preset value are in
[Reference > File formats](reference/formats#settings-user).

## Watch your game's cost

:::steps
### Open the Play panel
Choose **View > Play**.

### Play
Press **Play** (F5). While the game runs, the panel shows a line like
`tick 1234  0.380 ms/tick  812 entities  frame 4.10 ms  frames 1180`, and
under it a graph of the last 120 tick times (`tick ms`).

- **ms/tick** is the cost of your game's logic for one step: scripts,
  physics, animation, streaming. The game takes 60 steps a second, so the
  whole frame has 16.7 ms; keep the step well under that.
- **entities** is how many are loaded now.
- **frame** is the time to draw one frame.

### Find the expensive moment
Walk through your game and watch the graph. A spike when you enter a
place, start a cutscene or spawn something points at what to look at.
**Pause** (F6) and **Step** (F7) stop the game and advance it one step at
a time.
:::

:::shot ship-play-profiler
The editor's Play panel during a play session of the example: the profiler line with tick time, entity count and frame time, and the tick-time plot under it
caption: The Play panel's profiler line and plot.
:::

:::note
**Measure a Release build too.** The editor's Play runs your scripts as
they are built for editing. Before you ship, build the game with **File >
Build Game...** in the **Release** configuration and play it on the
slowest machine you want to support. For timing runs without a window,
see `--bench` in [Reference > Command line](reference/cli#klyto-player).
:::

## What costs the most in your content

**Lights with shadows.** Each light with **Shadows** ticked in its
**Light** component renders the scene again for its shadow. Tick it on the lights
that matter: the main lamp in a room, not every candle.

**Portals.** Every portal on screen draws the world on its other side.
Keep the number of portals visible at once small; players can lower
**Portal views per frame** on slow machines.

**Foliage.** Scattered plants are the easiest way to fill a frame. In
**View > Foliage**, each plant type has a **Density**, the distances its
simpler versions take over (**Detail 1 from**, **Detail 2 from**) and
where it fades out (**Fades out at**). Lower density and shorter fade
distances for small plants help most. **Foliage density** in the options
thins every type, trees too, so a forest made of a few large trees holds
up better on Low than one made of many small ones.

**Distant zones.** Zones far from the player are drawn from simplified
versions built in the background. **HLOD levels** in **World
Settings** sets how many levels of simplification a world gets: more
levels let large worlds draw far for less.

**Characters.** Each animated character costs animation and skinning
every frame. Characters far from the camera switch to simpler versions
by themselves; crowds close to the camera are what to watch.

## Threads

The game spreads its work over the processor's cores: by default one
worker thread per core, less one. The game plays exactly the same with any
number of threads, so this is about speed only. To try other counts from
the command line, see `--workers` in
[Reference > Command line](reference/cli#klyto-player).

## Next

- [Package your game](ship/package): the Release build to measure.
- [Scatter foliage](worlds/foliage): plant types and their distances.
- [Lights and shadows](look/lights): lights and their shadows.
- [Deterministic replays](gameplay/replays): why settings and threads
  never change the game.
