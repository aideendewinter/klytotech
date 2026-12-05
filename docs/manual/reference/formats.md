---
title: File formats
summary: Every file in a Klytotech project, what it holds, who writes it (the editor, a tool or you), and a real excerpt from the example project.
---

A project is a directory of text files in [KDL](https://kdl.dev), plus
source assets (glTF, images, audio) and a few binary files. Text files
diff and merge cleanly; each zone is its own file, so two people editing
different zones don't conflict. Everything under `.klyto/` is generated
and is not committed.

The excerpts below are from `examples/jac`, which `klyto-example-jac`
writes (see [Command line](reference/cli#example-jac)).

## Project layout

```text
MyGame/
  project.kproj                     the project: worlds, world pairs, modules, start zone
  links.klinks                      portal links and explicit edges between worlds
  input.kdl                         input actions (optional)
  settings.user                     the player's graphics and input settings (not committed)
  worlds/<Key>/<Key>.kworld         one world: cell size, zones, environment, terrain settings
  worlds/<Key>/zones/<id>.kzone     one zone's content
  worlds/<Key>/terrain/<col>.kterr  terrain tiles, one per zone column (binary)
  tilesets/*.ktiles                 tilesets for the Build tools
  assets/                           source assets, each with a .kmeta sidecar
  ui/hud.kui, ui/*.kstyle           the game UI
  src/<module>/*.c or src/<module>.c  game module sources
  .klyto/                           generated: cooked assets, module builds, editor layout
```

New Project creates `project.kproj`, `links.klinks`,
`worlds/Main/Main.kworld` and the folders `assets`, `tilesets`, `ui`,
`shaders`, `behaviors`, `fx` and `.klyto` (see
[Make a new project](start/new-project)).

## Who writes what

| File | Format | Written by |
| --- | --- | --- |
| `project.kproj` | KDL | Editor (New Project, every save); by hand for worlds, pairs and modules |
| `links.klinks` | KDL | Editor (cross-world links from the Zone Map, every save); portal links by hand |
| `input.kdl` | KDL | By hand |
| `.kworld` | KDL | Editor (zones, names, edges, overlaps, notes); environment, terrain layers, foliage types and the tileset by hand |
| `.kzone` | KDL | Editor (every save of a changed zone) |
| `.kterr` | Binary | Editor (Terrain panel, on save) |
| `.ktiles` | KDL | By hand |
| `.kmeta` | KDL | The asset database (editor and player), on first sight of a source file |
| `.kanim` | KDL | Editor (Animation, Dope Sheet, Graph Editor, Rig Setup), Blender export, or by hand |
| `.kspline` | KDL | By hand |
| `.ktimeline` | KDL | Editor (Timeline panel) or by hand |
| `.kgraph` | KDL | Editor (Graph panel, through Shader Graph or Anim Graphs) |
| `.kmat` | KDL | Editor (Shader Graph panel: *New material*) or by hand |
| `.kchar` | KDL | Editor (Character panel: *Save as preset*) or by hand |
| `.kfx` | KDL | By hand |
| `.kui`, `.kstyle` | KDL | By hand |
| `.kcbase` | Binary | `klyto-charbase` (generated at build time, never committed) |
| save files | Binary | The runtime (`klyto-player --save`, `kly_runtime_save`) |
| session recordings | Binary | The runtime (`klyto-player --record`) |

Writers sort their output (zones by location ID, settings by key) so the
bytes depend only on the content. Readers report errors as
`file:line: message`.

## project.kproj {#kproj}

The project: its name and version, the worlds (each must have
`worlds/<Key>/<Key>.kworld`), world pairs for world shifts, the game
modules to build and the zone a new game starts in.

```kdl
project "Jac's First Session" version="0.1.0"
world "Main"
world "Outdoors"
world "Spirit"
pair "Main" "Spirit" mirror="prefetch"
module "jac_game"
start "w:Main/x+0000.y+0000.z+0000"
```

| Node | Meaning |
| --- | --- |
| `project NAME version=` | Required. |
| `world KEY` | A world. Keys match `[A-Za-z][A-Za-z0-9_-]*`, never change, and name the world's folder. |
| `pair A B mirror="prefetch"` (or `"lod"`) | Two worlds that shift into each other. Both must be listed before, share a cell size, and have no other partner. |
| `module NAME` | A game module, built from `src/NAME/*.c` or else `src/NAME.c`. |
| `start "w:World/x+0000.y+0000.z+0000"` | The start zone, fully qualified. |
| `content nudity=#false young-ages=#false` | Content switches for the character creator. |

Other nodes are kept for other modules. Errors read like
`project.kproj:4: pair "Main" "Spirit": a world can only have one partner`.

## links.klinks {#klinks}

Portal links and explicit neighbour-graph edges between worlds.

```kdl
portal a=5350631499571921664 b=5350631499571921665 zone-a="w:Main/x+0000.y+0000.z+0000" zone-b="w:Outdoors/x+0000.y+0000.z+0000"
```

`portal` links two entities that carry a `KlyPortal` component, by GUID,
with the zones they are in. `edge A B level="full"|"lod"|"none"` nodes
hold explicit edges between zones of different worlds (the Zone Map's
*Add link*). The editor has no tool for linking portals yet: write the
`portal` node by hand; the editor keeps it when it saves.

## input.kdl {#input}

Input actions: what game code reads by name
(`action_value(rt, "move_x")`) and what recordings store per tick.
Without the file the runtime uses a built-in map with `move_x`, `move_z`,
`move_y` and `jump`.

```kdl
action "move_x" kind="axis" {
    key "D"
    key "A" scale=-1.0
    gamepad-axis "left_x" deadzone=0.2
}
action "jump" kind="button" {
    key "Space"
    gamepad-button "south"
}
action "look_x" kind="axis" clamp=#false {
    mouse-axis "x" scale=0.1
    gamepad-axis "right_x" deadzone=0.2
}
```

## .kworld {#kworld}

One world: its key and display name, seed, cell size (metres, powers of
two), default overlap, HLOD levels, zones with their cells, edge overrides
and the settings other modules keep here (environment, terrain, tileset).
Abridged from `worlds/Main/Main.kworld`:

```kdl
world "Main" name="Main" seed=1
cell-size 32 16 32
overlap 4.0
hlod-levels 4
tileset "interior"
environment {
    exposure 1.25
    sky time_of_day=16.0 sun_azimuth=20.0 sun_elevation=55.0 turbidity=2.8 sun_intensity=1.0 ambient=0.7 {
        sun_direction 0.35 1.0 0.55
        clouds coverage=0.32 scale=0.75 speed=6.0 direction=30.0
    }
}
zone "x+0000.y+0000.z+0000" name="Entrance Hall" {
    cell 0 0 0
}
zone "x+0001.y+0000.z+0000" name="Gallery" {
    cell 1 0 0
}
```

| Node | Meaning |
| --- | --- |
| `world KEY name= seed=` | Header. Without `cell-size` the cell is 128 x 64 x 128 m; without `overlap` it is 16 m. |
| `zone ID name= { cell X Y Z; alias ID; overlap ... }` | A zone: its anchor's location ID, display name, cells, aliases and per-face overlap overrides. |
| `edge A B level="none"` (or `"lod"`, `"full"`) | An override of the neighbour graph inside this world. |
| `tileset NAME` | The tileset the Build panel uses in this world (`tilesets/NAME.ktiles`). |
| `environment { ... }` | Exposure, fog, sky and colour grade. |
| `terrain resolution= height-min= height-max= { layer ...; foliage ... }` | Terrain settings, splat layers and foliage types. |

The Outdoors world's terrain settings, abridged:

```kdl
terrain resolution=65 height-min=-32.0 height-max=96.0 {
    layer "grass" detail=0.35 style="grass" {
        color 0.22 0.4 0.11 1.0
    }
    foliage "oak" shape="tree" layer=0 density=0.0007 min-slope=0.0 max-slope=25.0 min-height=2.0 max-height=96.0 min-scale=0.55 max-scale=1.25 size=8.5 hlod=#true {
        color 0.22 0.42 0.12 1.0
    }
}
```

## .kzone {#kzone}

One zone's authored content: entities with their components (by
reflected field name), and sections that other modules own (tiles,
foliage). Cells that were never edited have no file.

```kdl
zone "x+0000.y+0000.z+0000" world="Main"
entity 5350631499571922176 {
    KlyName name="greeter"
    KlyTransform { pos 14.0 0.2 14.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }
    KlyAnimRig skeleton=5156137469729568487 setup=0
    KlyAnimator graph=13765087628987763161 speed=1.0 playing=#true
    KlySkinnedMesh mesh=6527534042745938575 rig=0 dual_quaternion=#false
    JacGreeter radius=4.0
}
section "tiles" {
    tiles tileset="interior" version=1 {
        layer "structure" {
            row x=1 y=0 z=2 "outside" "wall_corner" "wall*8" "wall_corner@3" "outside"
        }
        layer "opening" {
            row x=11 y=0 z=8 "door@1"
        }
    }
}
```

- `entity GUID { ... }`: the number is the entity's stable 64-bit GUID.
  Positions are zone-local metres.
- A component the reader doesn't know is skipped with
  `skipping unknown component "JacGreeter"`. Components of game modules
  are known only when the module is loaded (`klyto-player --modules`).
- `section "tiles"`: solved tiles per layer and row: `NAME`, `NAME@R`
  (rotation in quarter turns), `NAME*N` (repeated). Loading never runs
  the solver.
- `section "foliage"` (Outdoors): scattered instances per foliage type.

## .kterr {#kterr}

Terrain for one zone column (`terrain/x+0000.z+0000.kterr`): heights,
splat weights per layer and holes, compressed. Binary, written by the
editor; the format is documented at the top of
`engine/terrain/terrain_file.c` (a 48-byte header starting `KTER`, then
the encoded planes). The bytes are a pure function of the data.

## .ktiles {#ktiles}

A tileset: the grid unit, sockets and their compatibility, and tiles
with their layer, mesh, weight, rotations, face sockets and constraints.

```kdl
tileset "interior" version=1 {
    grid 2.0 4.0 2.0
    tags "wall" "doorway" "floor" "ceiling" "air" "outside"
    socket "W"
    socket "S"
    socket "open" any=#true
    socket "v" vertical=#true
    compat "S" "F"
    tile "wall" layer="structure" mesh="kit/wall.gltf" weight=10 rotations=2 {
        faces px="W" nx="W" py="v" ny="v" pz="S" nz="S"
        tags "wall"
        connects "px" "nx"
    }
    tile "wall_window" layer="structure" mesh="kit/wall_window.gltf" weight=3 rotations=2 {
        faces px="W" nx="W" py="v" ny="v" pz="S" nz="S"
        tags "wall"
        connects "px" "nx"
        exterior-only
    }
}
```

Mesh paths are relative to `assets/`. See
[Build rooms with the tile tools](worlds/rooms).

## .kmeta {#kmeta}

The sidecar of every source file under `assets/` (`crate.gltf.kmeta`):
the asset's stable GUID, its type, the source's content hash and importer
settings. References between assets and from zones use the GUID, so a
file can be renamed or moved with its sidecar (the Assets panel's
*Rename / Move* does both).

```kdl
asset version=1 guid=8614101272992829041 type="model" hash=133261404607603900
settings
```

Types are `model` (glTF), `image`, `audio`, and those registered by
importers: `graph` (`.kgraph`), `material` (`.kmat`), `character`
(`.kchar`). Files no importer cooks (`.kanim`, `.kspline`, `.ktimeline`,
`.kfx`) get `type="unknown"`: the GUID is all they need.

## .kanim {#kanim}

An animation clip: channels of keyframes (and modifiers), or an override
layer on an imported clip; a rig's setup (constraints, drivers) is a
`rig` node in one.

```kdl
kanim version=1 name="greeter_idle" guid=15572367557287368251 fps=30.0 start=0.0 end=2.0 loop=#true {
    channel "bone:Shoulder.euler" index=2 {
        key 0.0 0.0
        key 1.0 0.07999999821186066
        key 2.0 0.0
    }
}
```

## .kspline {#kspline}

A spline for dolly cameras and follow-path constraints.

```kdl
kspline version=1 guid=669051733437656633 type="catmull_rom" closed=#false {
    point 21.0 2.6 22.0
    point 19.0 2.2 19.5
    point 16.8 1.9 17.2
}
```

## .ktimeline {#ktimeline}

A timeline for cutscenes: tracks of camera, property, animation and
signal clips, bound to entities by role. A `KlyDirector` component plays
it.

```kdl
ktimeline version=1 name="intro" guid=17318042719113953329 duration=5.0 fps=30.0 {
    track "Shots" type="camera" role="brain" {
        clip "dolly" start=0.0 duration=5.0 camera=5350631499571922434 ease-out=1.5 ease-out-curve="smooth"
    }
    track "Greeter" type="animation" role="greeter" {
        clip "wave" start=0.5 duration=3.0 asset=10762529022638561871 ease-in=0.3 ease-out=0.3 ease-in-curve="smooth" ease-out-curve="smooth" loop=#true
    }
    track "Story" type="signal" {
        signal 1.0 "greet" payload="Welcome, Jac"
        signal 5.0 "intro_done" retroactive=#true
    }
}
```

## .kgraph {#kgraph}

A node graph of any registered graph type: `type="animation"` (state
machines, blend trees, layers) or `type="shader"` (a material). Abridged
from `assets/anim/greeter.kgraph` and `assets/materials/portal_glow.kgraph`:

```kdl
graph type="animation" version=1 next-id=22 {
    node 1 "anim.parameter" x=-400 y=-200 {
        props name="near" type="bool"
    }
    node 4 "anim.state" x=0 y=-80 {
        props name="idle" is_default=#true
    }
    node 6 "anim.clip" x=-200 y=-80 {
        props clip=15572367557287368251
    }
}
```

```kdl
graph type="shader" version=1 next-id=31 {
    node 14 "param.color" x=0 y=0 {
        props name="glow" {
            value 0.5 0.9 3.0 1.0
        }
    }
    node 16 "input.time" x=0 y=200
    link 18 from=16 out="time" to=17 in="t"
}
```

## .kmat {#kmat}

A material: a shader graph's GUID and parameter overrides.

```kdl
material version=1 shader=18181638775040567505 {
    param "glow" 0.6 0.95 2.6 1.0
}
```

## .kchar {#kchar}

A character made in the creator: shape, anatomy, skin, hair, eyes, limbs,
clothing and accessories, as parameters (the mesh is baked from them).

```kdl
kchar version=1
character seed=4866371 shading="soft" nudity=#false cover_top=#false live_morphs=#false aligned_rest=#false {
    hair length=0.35 volume=0.5 coil=0.6 clump=0.5 shrinkage=0.5 melanin=0.85 redness=0.3 gray=0.0 brows=0.5 style="curly" facial="none" dyed=#false {
        dye 0.55 0.2 0.65
    }
    eyes gaze=0.4 heterochromia=#false {
        iris 0.36 0.24 0.12
    }
}
```

(Abridged: the `shape`, `anatomy`, `skin`, `limbs` and clothing nodes are left out.)

## .kfx {#kfx}

A world-shift effect: the composite, its duration and curve, the
post-processing of the target world and sound cues.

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

A custom composite is a `NAME.slang` next to the effect or in `shaders/`
or `assets/`, compiled with slangc when the effect is cooked.

## .kui and .kstyle {#kui}

The game UI. The runtime loads every `ui/*.kstyle` and then `ui/hud.kui`.
Nodes bind to component fields of named entities.

```kdl
box id="hud" position="absolute" left=16 top=16 padding=8 gap=4 direction="column" {
    text id="health" bind="player.JacVitals.health" format="Health {0:.0}"
    text id="deaths" bind="player.JacVitals.deaths" format="Deaths {0}"
}
```

A game `.kstyle` holds style rules; the runtime's built-in sheet for the
options screen is written the same way:

```kdl
style ".options-header" { color "#f0d890"; font-size 22 }
style ".options-control:focus" { border-color "#f0d890"; border-width 2 }
```

The editor's theme is also a `.kstyle` file, with `theme` nodes instead
(`engine/editor/editor_theme.kstyle`; pass a copy with
`klyto-editor --theme`):

```kdl
kstyle version=1

theme "Klytotech Dark" variant="dark" {
    colors {
        accent "#ff8a2a"
        tier-full "#3d8bfd"
    }
    rounding window=6.0 frame=4.0 tab=4.0
    fonts ui="Inter" mono="JetBrains Mono" size=15.0 mono-size=14.0 icon-size=14.0
}
```

Unknown colour names in a theme are errors with their line.

## Binary and generated files

| File | What it is |
| --- | --- |
| `.kcbase` | The character creator's base (template mesh, skeleton, targets), from `klyto-charbase`. Cooked into a project as `.klyto/cooked/character/humanoid.kcbase`. |
| save files (`--save`) | `KSAV` header with the type registry's hash and the types the file uses by name, then chunks: static state, the global chunk, one chunk per touched zone (field-level deltas), extension chunks; a checksum. Any extension works; the design calls them `.ksave`. See [Saves](gameplay/saves). |
| `FILE` and `FILE.khash` (`--record`) | The input actions per tick, and the per-tick state digests used by `--verify`. See [Deterministic replays](gameplay/replays). |
| `settings.user` | The player's settings (`settings version= preset= ...`), written by the options screen. |
| `.klyto/cooked/*.kc` | Cooked assets, named `<guid>-<cook key>.kc`. |
| `.klyto/bin/` | Game module libraries (`jac_game.1.so`, `jac_game.2.so`, ...: every build gets a new number). |
| `.klyto/shaders/` | Compiled custom shaders. |
| `.klyto/editor_layout.kdl` | The editor's dock layout and open panels for this project. |
| `.klyto/anim_editor.kdl` | The animation editor's settings for this project. |

Deleting `.klyto/` makes everything cook and build again (and resets the editor layout).

## Next

- [Worlds, zones and determinism](start/concepts): what the files describe.
- [Make a world of zones](worlds/zones): zones and the neighbour graph in the editor.
- [Command line](reference/cli): the tools that write and read these files.
