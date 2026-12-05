---
title: Settings and performance
summary: The graphics settings and presets a player gets, how to ship a default, the knobs that cost the most, and the measuring tools that exist today.
time: 30 minutes
needs: The example project, built with -Doptimize=ReleaseFast
---

Every graphics option in Klytotech is a registered setting with a key, a
range, a value per quality preset and an apply cost (`include/kly/settings.h`).
The runtime builds the in-game options screen from that registry, reads the
player's choices from `settings.user`, and hands the applied values to the
renderer, the streamer and the foliage. This page goes through the presets
and the settings that matter most for frame time: render scale and the
upscaler, HLOD distance and foliage density. It then covers the threads the
simulation uses and the tools for measuring a frame: `--bench`, the Play
panel's profiler and the stats functions. Along the way you will measure the
example with `--bench`, ship a default preset with your game, and see what
each setting costs.

## The presets

There are four presets, **Low**, **Medium**, **High** and **Ultra**, plus
**Custom**, which a player's settings become as soon as one preset-controlled
value differs from the preset. The defaults equal High
(`engine/settings/settings_defaults.c`), so a fresh install reports `high`.

Settings with presets, and their values per preset:

| Key | Label | Low | Medium | High | Ultra | Applies |
| --- | --- | --- | --- | --- | --- | --- |
| `display.render_scale` | Render scale | 0.75 | 0.85 | 1.0 | 1.0 | next frame |
| `render.aa.mode` | Anti-aliasing | FXAA | TAA | TAA | TAA | next frame |
| `render.texture.quality` | Texture quality | low | medium | high | ultra | restart |
| `render.anisotropy` | Anisotropic filtering | 2 | 4 | 8 | 16 | next frame |
| `render.mesh_lod_bias` | Mesh detail bias | 1 | 0.5 | 0 | -0.5 | immediately |
| `render.hlod.distance` | Distant zone detail | 0.5 | 0.75 | 1 | 1.5 | immediately |
| `render.view_distance` | View distance (m) | 1000 | 1500 | 2000 | 4000 | immediately |
| `render.foliage.density` | Foliage density | 0.25 | 0.5 | 0.75 | 1 | immediately |
| `render.shadows.quality` | Shadow quality | low | medium | high | ultra | next frame |
| `render.shadows.cascades` | Shadow cascades | 1 | 2 | 3 | 4 | next frame |
| `render.shadows.distance` | Shadow distance (m) | 50 | 100 | 150 | 300 | immediately |
| `render.ao` | Ambient occlusion | off | SSAO | GTAO | GTAO | next frame |
| `render.volumetric_fog` | Volumetric fog | off | low | high | high | next frame |
| `render.post.bloom` | Bloom | off | on | on | on | next frame |
| `render.post.auto_exposure` | Auto exposure | off | on | on | on | next frame |
| `render.post.depth_of_field` | Depth of field | off | on | on | on | next frame |
| `render.post.grading` | Colour grading | basic | full | full | full | next frame |
| `render.portal.quality` | Portal quality | reduced | reduced | full | full | next frame |
| `render.portal.recursion_depth` | Portal recursion | 1 | 1 | 2 | 3 | immediately |
| `render.portal.views_per_frame` | Portal views per frame | 2 | 4 | 6 | 10 | immediately |
| `render.portal.resolution_scale` | Portal resolution | 0.5 | 0.75 | 1 | 1 | next frame |
| `render.shift.quality` | World shift effects | simplified | simplified | full | full | next frame |

Settings without presets (the player sets them, the preset leaves them
alone): `display.window_mode` (windowed, borderless, fullscreen; default
borderless), `display.vsync` (on), `display.frame_cap` (0 = unlimited),
`display.brightness`, `display.fov` (90 degrees), `render.aa.sharpening`
(0.3), `render.aa.upscaler` (off), `render.post.motion_blur`,
`render.post.chromatic_aberration` and `render.post.film_grain` (all off).

"Next frame" settings wait for the next frame boundary and rebuild
pipelines. "Restart" ones (texture quality) apply when the runtime starts.

:::note
**Registered but not used yet.** `display.width`, `display.height` and
`display.hdr` are in the table and in the options screen. No code reads them,
so changing them does nothing. The window's size is the window's, and the 3D
resolution follows `display.render_scale`. See
[Known issues](reference/known-issues).
:::

## How a player changes them

With a window and the game UI on, **Escape** (or **Start** on a gamepad)
opens the options screen. The runtime generates it from the registry
(`kly_gui_build_options`): one section per category (Display,
Anti-aliasing, Detail, Lighting, Post-process, Portals, World shifts) and one
row per supported setting. A toggle stands for a bool, a slider for a number,
and a button that cycles through the options for a choice. The game's input
map gets no keys while it is open. Changes apply at the next frame boundary.

:::warn
**Choices aren't saved, and there's no preset row.** The generated screen
lists the individual settings only. `klyto-player` reads
`<project>/settings.user` at start but never writes it, so a player's
changes last until the game closes. A game module can't save them either: a
module reaches the runtime through `KlyGameApi`, which has no settings
calls. A launcher of your own can (see
[Presets and saving from a launcher](#presets-and-saving-from-a-launcher)).
:::

## Ship a default {#ship-a-default}

`settings.user` is KDL. The first node names the preset; the rest lists every
value that differs from it, by key. Choices are stored by option name, and
booleans are `#true` and `#false`.

:::steps
### Write the file
Make `settings.user` at the top of your project (next to `project.kproj`):

```kdl
settings version=1 preset="medium"
render.foliage.density 0.4
render.aa.upscaler "fsr"
render.post.film_grain #true
```

This starts the game on Medium, with less foliage than Medium's 0.5,
the spatial upscaler and film grain.

### Start the player
```sh
zig-out/bin/klyto-player examples/jac
```

Press Escape. The options screen shows **Foliage density** at 0.4 and
**Upscaler** at *Spatial (FSR 1 style)*.

### Check the warnings
A key the registry doesn't know, or a value of the wrong type, is skipped
with a warning at start. Misspell a key to see it:

```text
runtime: settings: settings.user:2: unknown setting 'render.foliage.denisty' ignored
```

A bad value logs `bad value for 'KEY' ignored`, and a file that isn't KDL
logs `runtime: .../settings.user is not valid KDL`.

### Package it
Copy the file into your package's project folder (see
[Package your game](ship/package)). The example's `.gitignore` lists
`settings.user`, so a project started from it doesn't commit the file by
accident: add it on purpose, or write it into the package only.
:::

## The expensive knobs

### Render scale and the upscaler

`display.render_scale` (0.5 to 2.0) sets the 3D resolution relative to the
output. The UI is drawn after the upscale and stays sharp. Below 1.0,
`render.aa.upscaler` picks how the image is brought back up:

| Option | What it does |
| --- | --- |
| `off` | Bilinear scaling |
| `fsr` | Spatial (FSR 1 style): edge-adaptive upsampling, then contrast-adaptive sharpening with `render.aa.sharpening` |
| `temporal` | Temporal (FSR 2 style): jittered frames accumulated into a full-resolution history, replacing TAA, then sharpened |
| `plugin` | A game's own upscaler registered with `kly_renderer_set_upscaler_plugin`; the temporal path without one |

All of these are the engine's own code (`engine/render/render_post.c`). The
temporal path reprojects with motion vectors and depth. In the test scenes
it resolves about as much detail as the spatial path, not more (see
[Known issues](reference/known-issues)). Try **fsr** at 0.75 first.

### HLOD distance

Zones that aren't loaded in full are drawn from hierarchical LODs baked in
the background. Each world sets how many levels with `hlod-levels` in its
`.kworld` (the example's worlds use `hlod-levels 4`). The streamer refines
an HLOD node while its screen-space error is above a threshold of 2 pixels.
`render.hlod.distance` divides that threshold, so 1.5 (Ultra) keeps finer
levels further away and 0.5 (Low) switches to coarse ones sooner. It is
presentation only: HLOD nodes carry no entities, so changing it never
changes the simulation.

### Foliage density

`render.foliage.density` (0 to 1) draws that fraction of the scattered
foliage instances. The same instances are skipped every frame, spread evenly
by a hash of the instance (`shaders/terrain.slang`). The setting's
description says "grass and small plants", but the code thins every foliage
type, trees included. If your world needs its trees, make the forest with
fewer, larger foliage types rather than relying on the setting. How far
foliage draws is set per foliage type in the world's terrain settings
(`distance=`, and `lod1=` / `lod2=` for its levels of detail; see
[Scatter foliage](worlds/foliage)).

### Portals

Each portal on screen is a view rendered again. `render.portal.quality`
*reduced* renders portal views at half resolution, without AO, volumetrics,
motion blur or depth of field, and reuses the main view's shadows.
`render.portal.views_per_frame` caps how many are re-rendered each frame;
the rest reuse older frames.

## Worker threads

The runtime runs systems, animation sampling, character bakes and other
jobs on a job system. Streaming I/O has a second one with one thread.

| `klyto-player` | Threads |
| --- | --- |
| (no flag) | CPU count minus one workers |
| `--workers N` | N workers |
| `--workers 0` | None: every job runs inline on the main thread |

The simulation gives the same result at any thread count: the replay tests
run the same session on 0, 1 and 4 workers and compare the per-tick state
hashes (see [Deterministic replays](gameplay/replays)). So the worker count
is a performance choice only. Fewer workers help on machines with few cores
that also run other work. Character re-bakes miss their 8 ms goal without
workers (see [Known issues](reference/known-issues)).

## Measure

:::steps
### Build optimised
```sh
zig build -Doptimize=ReleaseFast
```

Debug builds are many times slower and say nothing about a shipped game.

### Time the simulation with --bench
```sh
KLY_INCLUDE_DIR=include zig-out/bin/klyto-player examples/jac --modules --headless --ticks 600 --bench
```

When it finishes it prints one line:

```text
600 ticks, 0.412 ms per tick
```

(Your number will differ.) It is wall-clock time over the whole run, divided
by the ticks. With `--headless` there is no renderer, so this is the cost of
the simulation alone: ECS systems, physics, streaming, animation, agents.
At 60 ticks per second the budget for a tick is 16.7 ms, and the frame needs
most of it.

:::note
**Use --bench with --headless.** In a window, ticks run at real time, so the
same division gives you roughly 16.7 ms whatever the cost.
:::

### Compare thread counts
```sh
for w in 0 1 2 4; do
  KLY_INCLUDE_DIR=include zig-out/bin/klyto-player examples/jac --modules --headless --ticks 600 --bench --workers $w
done
```

### Watch a play session in the editor
Open the project in the editor, open the **Play** panel and press **Play**
(F5). While the game runs, the panel shows a line such as `tick 1234
0.380 ms/tick  812 entities  frame 4.10 ms  frames 1180`, and under it a
plot of the last 120 tick times (`tick ms`). The child process sends these
samples (`ED_MSG_PROFILE` in `engine/editor/ed_ipc.h`). The play child is a
Debug or Release build depending on how you built the editor.
:::

:::shot ship-play-profiler
The editor's Play panel during a play session of the example: the profiler line with tick time, entity count and frame time, and the tick-time plot under it
caption: The Play panel's profiler line and plot.
:::

## What exists for profiling

There is no profiler overlay in the game, no CPU sampling profiler and no
trace capture. What exists:

| Tool | What it gives | Where |
| --- | --- | --- |
| `klyto-player --bench` | Mean milliseconds per tick | `engine/runtime/runtime_cli.c` |
| Play panel | Tick time, frame time, entity count, a plot | The editor |
| `zig build bench -Doptimize=ReleaseFast` | ECS micro-benchmarks | `bench/bench_ecs.c` |
| `kly_rhi_gpu_scopes` | GPU time per render-graph pass of the last finished frame | `include/kly/rhi.h` |
| `kly_runtime_render_stats` | Zones on the GPU, HLOD nodes and bakes, skinned meshes, shaders compiling, presentation | `include/kly/runtime.h` |
| `kly_stream_stats` | Resident and wanted zones, bytes per tier, reads in flight | `include/kly/stream.h` |
| `kly_runtime_physics_stats`, `kly_runtime_char_stats` | Physics content; character bakes | `include/kly/runtime.h` |

The C functions are for a launcher of your own or a test. Game modules don't
link the engine, so they can't call them.

### GPU time per pass

The render graph wraps every pass in a GPU timing scope named after the pass
(`engine/rhi/vulkan/vk_graph.c`). After a frame, a launcher can print them:

:::snippet snippets/ship-performance.c#gpu
:::

### Streaming and render counts

:::snippet snippets/ship-performance.c#stats
:::

## Presets and saving from a launcher {#presets-and-saving-from-a-launcher}

A launcher you write (route B in [Package your game](ship/package)) holds
the `KlyRuntime` and can use the settings API directly. Two functions fill
the gaps in the stock player.

:::steps
### Pick a preset on the first start
:::snippet snippets/ship-performance.c#preset
:::

Call it after `kly_runtime_create`, which has already loaded
`settings.user` if there is one. Pass whether the file existed. Applying a
preset sets every preset-controlled value. Changes wait for their apply
cost; restart settings (texture quality) take effect at the next start.

### Save the player's choices at exit
:::snippet snippets/ship-performance.c#save
:::

Call it before `kly_runtime_destroy`. The file lists the preset and only the
values that differ from it, sorted by key, so it stays short and diffs
cleanly.
:::

The full file is `docs/manual/snippets/ship-performance.c`.

## Troubleshooting

**`runtime: settings: settings.user:N: unknown setting '...' ignored`.**
Misspelled key, or a setting from another build. Keys are listed in the
tables above.

**`runtime: setting KEY refused VALUE`.** The options screen asked for a
value the registry rejected: unsupported on this machine, or out of range.

**The upscaler option is missing.** Options need capabilities (`gpu.upscaler`
and per option). The runtime supplies them all at start, so they should
show. If one doesn't, the setting is hidden for this machine.

**VSync off has no effect.** The display's surface may not support
presenting without vsync. `kly_runtime_render_stats` reports
`vsync_optional`.

**Frame rate is uneven with `display.frame_cap`.** The cap sleeps out the
rest of the frame in whole milliseconds, so caps near the refresh rate can
stutter. Prefer vsync.

## Next

- [Package your game](ship/package): where `settings.user` goes.
- [Sky, time of day and grading](look/sky): what colour grading and auto
  exposure do.
- [Scatter foliage](worlds/foliage): foliage types and their distances.
- [Deterministic replays](gameplay/replays): why thread counts don't change
  the game.
- [Command line](reference/cli): every flag.
