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
shifts, Audio), with a toggle, a slider or a list for each setting. Changes apply
at once (**Texture quality** at the next start); the game's own controls
are paused while the screen is open.

The first row is **Quality preset**: **Low**, **Medium**, **High** or
**Ultra** sets every setting below it at once. Changing one of those
settings on its own turns the preset to **Custom**.

The game saves the player's choices whenever they change and when it
closes, and starts with them the next time. Each player has their own
settings file, kept outside the game's folder.

The settings start at the **High** preset, unless your game ships
defaults of its own (below). These are the ones that cost the most, and
what the presets do with them:

| Setting | Low | Medium | High | Ultra | What it costs |
| --- | --- | --- | --- | --- | --- |
| **Render scale** | 0.75 | 0.85 | 1.0 | 1.0 | the 3D resolution; the UI stays sharp |
| **Anti-aliasing** | FXAA | TAA | TAA | TAA | |
| **Shadow quality**, **Shadow cascades**, **Shadow distance** | low, 1, 50 m | medium, 2, 100 m | high, 3, 150 m | ultra, 4, 300 m | the sun's shadows |
| **Ambient occlusion** | off | SSAO | GTAO | GTAO | contact shadows |
| **Light probe updates** | 2 | 4 | 8 | 16 | light probes redrawn per frame while the light changes |
| **Volumetric fog** | off | low | high | high | |
| **View distance** | 1000 m | 1500 m | 2000 m | 4000 m | how far zones draw |
| **Distant zone detail** | 0.5 | 0.75 | 1 | 1.5 | how soon far zones switch to simpler versions |
| **Foliage density** | 0.25 | 0.5 | 0.75 | 1 | the share of scattered plants drawn |
| **Portal recursion**, **Portal views per frame** | 1, 2 | 1, 4 | 2, 6 | 3, 10 | each visible portal draws the scene again |
| **World shift effects** | simplified | simplified | full | full | the transition effect of a world shift |

Below a render scale of 1, the **Upscaler** setting brings the image back
up. **Temporal (FSR 2 style)** builds the full-resolution image over a
few frames and gets back fine detail (grass, fences, distant edges) that
**Spatial (FSR 1 style)** can only smooth; it also works through portals
and world shifts. **Spatial** costs a little less and has nothing to
settle after a fast camera turn.

**Audio** holds **Master volume** (0 to 100 %), how loud everything the
game plays is. The presets leave it alone.

Settings change only what is drawn and heard, never the game itself: a player on Low
and a player on Ultra play exactly the same game, and replays and saves
work across them.

:::note
**Limitations.** **Resolution width**, **Resolution height** and **HDR**
are listed but have no effect.
:::

The setting names, their ranges and every preset value are in
[Reference > File formats](reference/formats#settings-user).

## Ship your own defaults

To start players on another preset, or with some settings changed (a wider
field of view, foliage thinned out), set your game's defaults in the
editor:

:::steps
### Open the defaults
Choose **File > Project Settings...** and open **Default player settings**.

### Pick the preset and the settings
Choose a **Preset**, then change any setting under its group (**Display**,
**Lighting**, ...). Changing a setting the preset controls makes it
**Custom**. **Reset to engine defaults** starts again from the engine's.

### Save
Save the project (**File > Save**). Each change is one undo step.
:::

The editor keeps them in `settings.default`, next to `project.kproj`.
**Build Game** ships it with the game, and the game starts from it until
the player changes something. **Play** in the editor starts from it too,
unsaved changes included.

Options you change during **Play** in the editor (on the game's options
screen, or from a script) are kept for the project: the next Play starts
from them. They stay on your machine and never ship with the game.
Changing the defaults drops them, so the next Play shows the new defaults.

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
- See the reference: [Project Settings](editor-tools/project-settings).
