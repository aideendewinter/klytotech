---
title: File formats
summary: Every file in a Klytotech project, which panel of the editor writes it, and what is in it, with real excerpts from the example project.
---

You don't need this page to make a game: the editor writes every one of
these files. It is here for when you want to read a diff, merge two
people's work, generate content with a tool of your own, or find out
exactly what the editor stored.

A project is a folder of text files in [KDL](https://kdl.dev) (a small,
readable configuration language: `node arg prop=value { children }`),
plus your source assets (glTF, images, audio) and a few binary files.
Text files diff and merge cleanly in version control, and each zone is a
file of its own, so two people working in different zones don't
conflict. Everything under `.klyto/` is generated: don't commit it.

Every writer is deterministic: the same content always gives the same
bytes (lists sorted, numbers written the same way), so saving without
changes never shows up as a change. Readers report problems as
`file:line: message`.

The excerpts below are from the example project, `examples/jac`.

## Project layout {#layout}

```text
MyGame/
  project.kproj                      the project: title, worlds, start zone, player character
  links.klinks                       portal links between worlds
  input.kdl                          input actions
  worlds/<Key>/<Key>.kworld          a world: cells, zones, environment, terrain, tileset
  worlds/<Key>/zones/<id>.kzone      one zone's entities, tiles and foliage
  worlds/<Key>/terrain/<col>.kterr   terrain heights and paint (binary)
  tilesets/*.ktiles                  tilesets for the tile tools
  assets/                            your assets, each with a .kmeta sidecar
  scripts/*.c                        component scripts
  shaders/                           custom shader code (shift composites)
  ui/hud.kui, ui/*.kstyle            the game's HUD and its styles
  ui/*.kui                           other layouts scripts show (ui/credits.kui: the credits)
  ui/strings/<lang>.kstrings         string tables, one per language
  ui/fonts/                          fonts for the game UI
  CREDITS.md, LICENSE, NOTICE*       your credits, licence and notices, shipped with the game
  settings.default                   the game's default settings, shipped with the game
  settings.user                      settings of klyto-player runs of the project (not committed)
  .klyto/                            generated: cooked assets, builds, editor layout, save slots of play mode
```

**File > New Project...** creates `project.kproj`, `input.kdl`,
`worlds/Main/Main.kworld`, a `.gitignore` (for `.klyto/` and
`settings.user`) and the folders `assets`, `tilesets`, `ui`, `shaders`
and `.klyto`; the first script you add creates `scripts/`.

## Who writes what {#writers}

| File | Written by |
| --- | --- |
| `project.kproj` | **Project Settings** panel (title, version, start zone, worlds, pairs, player character, content, streaming) |
| `links.klinks` | **Edit > Link Portal To...**, the **Links** panel, the **Zone Map** (links between worlds) |
| `input.kdl` | **Input Map** panel |
| `.kworld` | **World Settings** (seed, cell size, tileset), **Environment** (sky, fog, grade), **Terrain** and **Foliage** panels, the **Zone Map** (zones, names, links) |
| `.kzone` | Every save of a changed zone: the Inspector, the viewport, the **Build** (tile) tools, Foliage |
| `.kterr` | **Terrain** panel |
| `.ktiles` | **Tileset** panel |
| `.kmeta` | The editor, the first time it sees a file in `assets/` |
| `.kanim` | **Animation**, **Dope Sheet**, **Graph Editor**, **Rig Setup**; the Blender add-on |
| `.kspline` | **Splines** panel (**Tools > New Spline**) |
| `.ktimeline` | **Timeline** panel (**Tools > New Timeline**) |
| `.kgraph` | **Graph** panel: shader graphs (**Shader Graph**), animation graphs (**Tools > New Animation Graph**) |
| `.kmat` | **Material** panel |
| `.kchar` | **Character** panel (*Save as preset*) |
| `.kprefab` | **Outliner > Create Prefab...**, the Inspector's **Apply** and **Save Prefab** |
| `.kfx` | **Effects** panel |
| `.kui`, `.kstyle`, `.kstrings` | **UI Layout** panel |
| `scripts/*.c`, `scripts/*.h` | You, in the **Code** panel (**Add Component > New Script...**, **File > New Script...**) |
| `settings.user` | The game's options screen, whenever a setting changes and when the game exits (Play in the editor: `.klyto/settings.user`) |
| `settings.default` | **Project Settings > Default player settings** (see [Settings and performance](ship/performance#ship-your-own-defaults)) |
| save files, recordings | The game (`klyto-player --save`, `--record`) |

## project.kproj {#kproj}

The project's title and version, its worlds, world pairs for world
shifts, the zone a new game starts in and the player's character.

```kdl
project "Jac's First Session" version="0.1.0"
world "Main"
world "Outdoors"
world "Spirit"
pair "Main" "Spirit" mirror="prefetch"
start "w:Main/x+0000.y+0000.z+0000"
```

| Node | Meaning |
| --- | --- |
| `project TITLE version=` | Required. The title names the game build. |
| `world KEY` | A world, in `worlds/KEY/KEY.kworld`. Keys match `[A-Za-z][A-Za-z0-9_-]*` and never change (the display name is in the `.kworld`). |
| `pair A B mirror="prefetch"` (or `"lod"`) | Two worlds the player shifts between, kept ready for each other. Both listed before, the same cell size, no other partner. |
| `start "w:WORLD/ZONE-ID"` | The start zone. |
| `player character=GUID` | The character asset (`.kchar`) the player is made from. |
| `content nudity=#false young-ages=#false underwear=#false` | What the character creator may offer. `underwear` dresses bodies without anatomy in briefs (and, per character, `cover_top`) instead of a smooth surface. |
| `streaming prediction=1.5 max-loads=2 budget-full=256` | How the game streams zones (**Project Settings > Streaming**): `prediction` (look-ahead, s), `view-distance` (LOD distance, m), `hlod-error` (m), `screen-error` (px), `fade` (cross-fade, s), `max-loads` (loads at once) and `budget-full`, `budget-prefetch`, `budget-lod` (MiB). An absent or 0 value is the engine's default (2 s, 2048 m, 1 m, 2 px, 0.25 s, 4 loads, no budget); a negative `prediction` or `fade` turns look-ahead or the cross-fade off. |
| `module NAME` | A hand-written game module in `src/NAME/` (see [Your scripts](reference/build#scripts-module)). Scripts in `scripts/` need no entry. |

Unknown nodes are kept. Errors read like
`project.kproj:4: pair "Main" "Spirit": a world can only have one partner`.

## links.klinks {#klinks}

Portal links between worlds. A link between two portals of the same
world is kept in that world's `.kworld` instead, in the same form.

```kdl
portal a=5350631499571921664 b=5350631499571921665 zone-a="w:Main/x+0000.y+0000.z+0000" zone-b="w:Outdoors/x+0000.y+0000.z+0000"
```

| Node | Meaning |
| --- | --- |
| `portal a=GUID b=GUID zone-a= zone-b= one-way=#true` | Two entities with a `KlyPortal` component, by GUID, and their zones. Two-way unless `one-way=#true` (then `a` is the source). |
| `edge A B level="full"|"lod"|"none"` | An explicit edge of the neighbour graph between zones of different worlds (the Zone Map's links). |

## input.kdl {#input}

The input actions scripts read by name (`kly_action(s, "move_x")`) and
that recordings store, tick by tick.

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
action "look_y" kind="axis" clamp=#false {
    mouse-axis "y" scale=-0.1
    gamepad-axis "right_y" scale=-1.0 deadzone=0.2
}
```

- `action NAME kind="button"|"axis" clamp=#true`: an action; axis values
  are clamped to -1..1 unless `clamp=#false` (for mouse look).
- Bindings: `key`, `mouse-button`, `mouse-axis` (`"x"`, `"y"`),
  `mouse-wheel`, `gamepad-button`, `gamepad-axis`, each naming a control,
  with `scale=` (default 1), `deadzone=` (0), `threshold=` (0.5: an axis
  counts as pressed beyond it) and `gamepad=` (a pad slot; default any).

Without the file the game uses a built-in map with `move_x`, `move_z`,
`move_y` and `jump`.

## .kworld {#kworld}

One world: its seed, cell size, zones, and the settings of other parts of
the engine (environment, terrain, tileset, same-world portal links). From
`worlds/Main/Main.kworld`:

```kdl
world "Main" name="Main" seed=1
cell-size 32 16 32
overlap 4.0
hlod-levels 4
tileset "interior"
environment {
    exposure 1.0
    sky time_of_day=16.0 sun_azimuth=20.0 sun_elevation=55.0 turbidity=2.8 sun_intensity=1.0 ambient=0.7 {
        sun_direction 0.35 1.0 0.55
        clouds coverage=0.32 scale=0.75 speed=6.0 direction=30.0
    }
    grade preset="neutral" saturation=1.06 contrast=0.9 temperature=0.12 tint=0.02 lut_strength=1.0 {
        lift 0.012 0.01 0.016
    }
}
zone "x+0000.y+0000.z+0000" name="Entrance Hall" {
    cell 0 0 0
}
```

| Node | Meaning |
| --- | --- |
| `world KEY name= seed=` | Header: the key, the display name, the seed procedural content derives from. |
| `cell-size X Y Z` | The grid cell in metres (default 128 x 64 x 128). |
| `overlap M` | How far (metres) zones load into their neighbours (default 16). |
| `hlod-levels N` | Levels of the distant-scenery hierarchy. |
| `zone ID name= { cell X Y Z; alias ID; overlap ...; generator ... }` | A zone: its anchor's location ID, display name, the cells it covers, old IDs it answers to, per-face overlap overrides, and `generator seed= version=` when the game generates it. |
| `edge A B level="none"|"lod"|"full"` | An override of the neighbour graph inside the world. |
| `tileset NAME` | The tileset the Build tools use here (`tilesets/NAME.ktiles`). |
| `generator name= new-zones= ...` | One of the world's zone generators, one node each ([Write a zone generator](worlds/generators)): its registered name, whether the editor bakes new zones, and its parameters as the other properties. |
| `environment { ... }` | Sky, fog, exposure and grade ([below](#environment)). |
| `wind ...` | The world's wind ([below](#wind)). |
| `ocean ... { ... }` | The world's ocean ([below](#ocean)). |
| `terrain ... { layer ...; foliage ... }` | Terrain settings, paint layers and foliage types ([below](#terrain-settings)). |
| `portal ...` | Portal links within the world, as in [links.klinks](#klinks). |

Zone IDs are `x+0000.y+0000.z+0000`: the anchor cell's coordinates.
Nodes the reader doesn't know are kept for whoever owns them.

### The environment node {#environment}

What the **Environment** panel edits. A world without the node uses the
defaults; **Use defaults** in the panel removes it.

| Node | Properties |
| --- | --- |
| `exposure E` | Exposure (a multiplier). |
| `fog` | `density`, `height_falloff`, `base_height`, `anisotropy` (default 0.6), `distance`; children `albedo R G B`, `color R G B`. |
| `sky` | `time_of_day` (hours), `sun_azimuth`, `sun_elevation` (degrees), `turbidity`, `sun_intensity`, `ambient`; children `sun_direction`, `sun_tint`, `zenith`, `horizon`, `ground` (each `R G B` or `X Y Z`), `clouds coverage= scale= speed= direction= shadows=` (`shadows`: how dark the clouds' shadows on the ground are, 0 none). |
| `grade` | `preset` (`neutral`, or the default `painterly`, which the values then adjust), `off=#true` (no grading), `saturation`, `contrast`, `temperature`, `tint`, `lut=GUID` (an image), `lut_strength`; children `lift`, `gamma`, `gain` (`R G B`). |
| `celestial` | The world's suns, moons, stars, calendar and tides ([below](#celestial)); without it the sky follows `time_of_day`. |

### The celestial node {#celestial}

What the **Suns, moons and stars** section of the Environment panel
edits, inside `environment`. A `.ksky` file holds the same node on its
own (the engine's test skies are `tests/fixtures/sky/*.ksky`). Values
left out keep their defaults; `off=#true` keeps the settings but uses the
plain sky. A plane world with a lattice of suns, one moon above the plane:

```kdl
celestial world="plane" seed=7 noon=0.5 {
    clock rate=1 year=1 day=100 at=0.5
    calendar kind="custom" day_seconds=88573.5 first_year=1 intercalary_min=4 intercalary_max=32 intercalary="Intercalary day" {
        unit "watch" 3
        unit "bell" 9
        month "First" 33
        month "Second" 33
        year 12 days=329 intercalary=32
    }
    lattice spacing=3.9e7 row_spacing=3.9e7 height=4e5 size_variation=0.12 temperature_min=3200 temperature_max=9500 companion_chance=0.002 companion_offset=3 {
        look temperature=5778 diameter=0.6 corona=0.4 spots=0.2
        companion intensity=0.6 diameter=0.35 { tint 0.75 0.55 1.0; }
    }
    season at=0 elevation=81 yaw=10 day_length=1.0005
    season at=0.5 elevation=40 yaw=-10 day_length=0.9995
    moon "Great moon" orbit="above" radius=2e6 period=28 diameter=1.6 albedo=0.2 tide=4.5 seed=11 {
        center 0 900000 0
    }
    stars kind="procedural" density=0.15 seed=7 rotation_period=-1 axis_elevation=10 drift=1
    tides amplitude=0.4
}
```

| Node | Properties |
| --- | --- |
| `celestial` | `world` (`sphere`, a planet, or `plane`), `seed` (every seeded choice), `heading` (degrees the compass turns), `noon` (the fraction of the day the suns culminate at), `moonlight` (a full moon's light, as a fraction of the sun's), `home_x`, `home_z` (plane: where the season table holds), `off`. |
| `sphere` | `earth` (Earth's Sun, Moon and stars), `latitude`, `longitude` (degrees, north and east positive), `axial_tilt`, `year_days` (0: the calendar's mean year). |
| `clock` | Where time starts and how fast it runs (`rate`: sky seconds per game second). Gregorian: `year`, `month`, `day`, `hour` (UTC); custom: `year`, `day` (of the year, from 1), `at` (fraction of the day). |
| `calendar` | `kind` (`gregorian` or `custom`), `utc_offset` (hours, Gregorian), `day_seconds`, `first_year`, `leap_every`, `leap_days`, `intercalary_min`, `intercalary_max` (a seeded number of extra days a year), `intercalary` (their name); children `unit NAME COUNT` (the day's subdivisions, largest first), `month NAME DAYS`, `year N days= intercalary=` (an authored year: it overrides the rule). |
| `sun NAME` | A sun: `temperature` (kelvin; the colour), `intensity`, `diameter` (degrees), `limb` (limb darkening), `corona`, `spots`, `shadows`, `tide`, `along`, `across` (degrees from the first sun's path), `orbit` (days to circle it); child `tint`. |
| `lattice` | Plane worlds: `spacing`, `row_spacing`, `height` (metres), `speed` (metres a second; 0: one spacing a day), `size_variation`, `temperature_min`, `temperature_max`, `companion_chance`, `companion_offset` (degrees), `visible` (most suns lit at once), `tide`, `off`; children `look` and `companion` with the sun's properties. |
| `season` | Plane worlds, as seen from home: `at` (fraction of the year), `elevation` (degrees the suns culminate at), `yaw` (degrees their rising point moves), `day_length` (times the calendar's day). |
| `moon NAME` | `earth` (Earth's Moon), `orbit` (`path`, `through` the plane or `above` it), `period`, `period_max` (days; a range draws each cycle's length), `phase`, `inclination`, `node_period`, `retrograde`, `vanish` (chances per cycle), `hide_from`, `hide_to` (part of the cycle it isn't seen), `radius`, `heading` (plane orbits), `diameter` (degrees), `albedo`, `tide`, `tide_max`, `texture=GUID` (an image), `mesh=GUID` (a model: its shape), `lumps`, `maria` (seeded dark seas), `seed`, `spin` (days a turn; 0 keeps one face to the world); children `tint`, `shape X Y Z` (ellipsoid radii), `center X Y Z` (plane orbits), `color R G B` (repeated: its colours through a cycle). |
| `stars` | `kind` (`none`, `catalogue` or `procedural`), `brightness`, `limit` (faintest magnitude), `density` (stars per square degree), `twinkle`, `seed`, `axis_azimuth`, `axis_elevation`, `rotation_period` (days; 0 never, -1 once a day), `drift` (turns a year). |
| `tides` | `amplitude` (metres per unit of the bodies' summed pull), `mean` (sea level without tides). |

Authored years can be imported in the panel from a JSON list:
`[{"year": 12, "days": 329, "intercalary": 32}, ...]` (`intercalary`
may be left out: the days beyond the months).

### The wind node {#wind}

What the **Wind** section of the **Environment** panel edits. A world
without it has no wind: foliage sways by the terrain's own `wind`
setting and hair hangs still.

```kdl
wind speed=5.0 direction=30.0 gusts=0.35 gust_size=40.0 variation=0.3 veer=20.0 period=600.0 seed=1
```

| Property | Meaning |
| --- | --- |
| `speed` | The mean wind in m/s (default 5). |
| `direction` | Degrees the wind blows towards, about +Y: 0 is +X, 90 is +Z (default 30). |
| `gusts` | 0 to 1: how much stronger gusts make it (default 0.35). |
| `gust_size` | Metres across a gust (default 40). |
| `variation` | 0 to 1: how much the weather raises and lowers the speed (default 0.3). |
| `veer` | Degrees the weather turns the direction either way (default 20). |
| `period` | Seconds over which the weather changes (default 600). |
| `seed` | Which gusts and weather. |

### The ocean node {#ocean}

What the **Ocean** section of the **Environment** panel edits: an endless
sea at a level, with waves from the wind and tides from the celestial
system (`environment { celestial ... }`).

```kdl
ocean level=0.0 tides=#true wave_scale=1.0 wave_length=0.0 choppiness=0.6 spread=45.0 waves=8 seed=1 density=1025.0 {
    tide_at 0.0 0.0
    look clarity=6.0 foam=0.6 shore_foam=1.2 refraction=0.5 ripples=0.5 {
        shallow 0.1 0.42 0.42
        deep 0.01 0.07 0.1
    }
}
```

| Node or property | Meaning |
| --- | --- |
| `off=#true` | The ocean is turned off (its settings kept). |
| `level` | The mean sea level, world Y in metres. |
| `tides` | The level follows the celestial tide (default on). |
| `wave_scale` | Multiplies the wind's wave height (0: a flat sea). |
| `wave_length` | Metres of the longest wave (0: from the wind speed). |
| `choppiness` | 0 to 1: sharp crests and flat troughs. |
| `spread` | Degrees the waves fan out from the wind's direction. |
| `waves` | How many waves are summed (1 to 12, default 8). |
| `seed` | Which waves. |
| `density` | kg/m3 (default 1025, sea water): what floats. |
| `tide_at X Z` | Where the tide is measured (world metres). |
| `look ...` | `clarity` (metres light travels), `foam` (crests), `shore_foam` (metres of shallow water that foams), `refraction`, `ripples`; children `shallow R G B` and `deep R G B` (linear colours). |

### The terrain node {#terrain-settings}

What the **Terrain** and **Foliage** panels edit. From the Outdoors world:

```kdl
terrain resolution=65 height-min=-32.0 height-max=96.0 {
    layer "meadow" detail=0.4 style="grass" {
        color 0.36 0.47 0.15 1.0
    }
    foliage "oak" shape="tree" layer=0 density=0.0007 min-slope=0.0 max-slope=25.0 min-height=2.0 max-height=96.0 min-scale=0.55 max-scale=1.25 size=8.5 hlod=#true clearance=6.0 {
        color 0.22 0.42 0.12 1.0
    }
}
```

- `terrain resolution= height-min= height-max=`: samples per zone column
  edge and the height range (metres).
- `layer NAME detail= style= material=GUID { color R G B A }`: a paint
  layer, in order (layer 0 first).
- `foliage NAME shape= layer= density= ...`: a foliage type: where it
  grows (`layer`, `min-slope`/`max-slope` degrees, `min-height`/`max-height`),
  how dense, its scale range and `size`, `hlod` (seen from far away),
  `clearance` (metres kept free of other plants), and optionally `mesh=`
  and `material=` (asset GUIDs), `wind`, `lod1`, `lod2`, `distance`, a
  `color` and a `stem` colour.
- `wind strength= direction=`: foliage sway, when not the default:
  `strength` is **Foliage sway** (how much plants sway), `direction` the
  way they sway while the world has no `wind` in its environment.

## .kzone {#kzone}

One zone's content: its entities with their components, and sections
other parts of the engine own (tiles, foliage). A cell nobody edited has
no file.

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
entity 5352135737868780034 {
    KlyRigidBody motion=2 friction=0.5 linear_damping=0.05 angular_damping=0.05 gravity_factor=1.0 allow_sleeping=#true
    KlyCollider type=1 { half_extents 0.5 0.5 0.5; }
    SaveProfile kind="ZoneLocal"
}
```

- `entity GUID { ... }`: the number is the entity's stable 64-bit GUID.
  Positions are zone-local metres.
- Each child is a component, by name, with its fields by name: simple
  fields as properties, vectors and structs as children. Fields left at
  their defaults are not written.
- A component the reader doesn't know (a script whose module isn't
  loaded) is kept on its entity exactly as written and saved back in
  place, so opening a project without its scripts built never loses
  data.
- `pair "ChildOf" GUID`: a relationship, here the entity's parent.
- `KlySibling order=N`: a child's place among its parent's children
  (lower first), as the Outliner shows them and scripts find them. A
  child without one takes its place in file order when the zone loads.
  The writer leaves it out where that's the order already (every child
  of the parent in this file, in file order), so files from before
  sibling orders save unchanged and a zone read and written again stays
  byte-identical; once the children are reordered, each writes its own.
- `generator seed= version=`: the zone was made by a zone generator.

### Built-in models {#builtin-models}

The [shapes](editor/shapes) are models with fixed GUIDs that no file
has. A zone refers to them like any model; the engine makes their meshes
in memory, and a game build ships nothing for them. A new asset's sidecar
never gets a GUID from 0x6b6c796275696c01 to 0x6b6c796275696cff, the
range they are kept in.

| Shape | GUID (hex) | As zone files write it |
| --- | --- | --- |
| Cube | 0x6b6c796275696c01 | 7740695323326639105 |
| Sphere | 0x6b6c796275696c02 | 7740695323326639106 |
| Cylinder | 0x6b6c796275696c03 | 7740695323326639107 |
| Capsule | 0x6b6c796275696c04 | 7740695323326639108 |
| Plane | 0x6b6c796275696c05 | 7740695323326639109 |
| Ramp | 0x6b6c796275696c06 | 7740695323326639110 |

The shapes' grid image is 0x6b6c796275696c80. In C they are
`KLY_BUILTIN_MODEL_CUBE` and so on (`kly/assets.h`).

### Enum fields {#enums}

Two kinds of fields show names in the Inspector:

- **Engine enum types** are written by name: `SaveProfile
  kind="ZoneLocal"`.
- **Integer fields with a name list** (`KLY_ENUM("Static Kinematic
  Dynamic")` in a script or component) show the names in the Inspector
  but are written as the number: `motion=2` is *Dynamic*. Values count up
  from 0 unless a name says `=value` (`"Calm Angry=5 Furious"` is 0, 5,
  6). Renaming an entry never changes saved data; reordering does.

### The tiles section {#tiles-section}

The tiles the Build tools placed, by layer and row, and the intent they
were built from:

```kdl
section "tiles" {
    tiles tileset="interior" version=1 {
        layer "structure" {
            row x=1 y=0 z=2 "outside" "wall_corner" "wall*3" "wall_window" "wall*2" "wall_window" "wall" "wall_corner@3" "outside"
            row x=1 y=0 z=8 "outside" "wall@1" "floor*8" "wall_door@1" "floor*4"
        }
        intent seed=1 ground-y=0 mode="auto" next-room=5 {
            room 1 2 0 2 12 1 14
            room 2 11 0 5 23 1 12
        }
    }
}
```

**Rows** list the cells along +X from `x= y= z=`, one token per cell:

| Token | Meaning |
| --- | --- |
| `NAME` | A tile, unrotated. |
| `NAME@R` | Turned `R` quarter turns (0-3) around +Y; `NAME@Rm` mirrored first. |
| `NAME*N` | The same tile `N` times. |
| `-` | No tile. |
| `NAME!` | Pinned: chosen by the solver, then locked. |
| `NAME+` | Placed by hand (may break the tileset's rules). |

**The intent block** is what the Room, Paint, Line and Reroll tools
recorded, so they carry on exactly where you left them after a reload:

| Node | Meaning |
| --- | --- |
| `intent seed= ground-y= mode=` | The solve's seed, ground row and `"auto"` or manual solving; `next-room=` is the next room ID. |
| `room ID X0 Y0 Z0 X1 Y1 Z1` | A room drawn with the Room tool: its ID and the cell box (min inclusive, max exclusive). Its walls, floors and doors are derived from the rooms again on load. |
| `voxels { row x= y= z= "1*10" 0 2 }` | Paint tool voxels along +X. |
| `manual { cell X Y Z tags= flags= }`, `line { cell ... connects= }` | Intent painted on single cells and laid by the Line tool. |
| `pending { dirty ...; reroll ... seed= }` | Work queued but not solved yet when the zone was saved. |

Loading a zone never runs the solver: the rows are the result.

### Other sections

`section "foliage"` (outdoor zones) holds the scattered and planted
foliage instances standing in the zone, per foliage type.

## .kterr {#kterr}

Terrain for one zone column (`terrain/x+0000.z+0000.kterr`): heights,
paint weights per layer and holes. Binary and compressed: a 48-byte
header starting `KTER` (resolution, layer count, height range, flags,
CRC-32s), then each plane as predicted, variable-length deltas. The
format is documented at the top of `engine/terrain/terrain_file.c`.

## .ktiles {#ktiles}

A tileset: the grid size, sockets (the edge profiles that decide which
tiles may touch) and the tiles, each with its mesh, layer, weight,
rotations and rules. Edited in the **Tileset** panel. From
`tilesets/interior.ktiles`:

```kdl
tileset "interior" version=1 {
    grid 2.0 4.0 2.0
    tags "wall" "doorway" "floor" "ceiling" "air" "outside"
    socket "W"
    socket "open" any=#true
    socket "v" vertical=#true
    compat "S" "F"
    tile "wall" layer="structure" mesh="kit/wall.gltf" weight=10 rotations=2 {
        faces px="W" nx="W" py="v" ny="v" pz="S" nz="S"
        tags "wall"
        connects "px" "nx"
    }
    tile "door" layer="opening" mesh="kit/door.gltf" weight=10 rotations=2 {
        faces px="open" nx="open" py="v" ny="v" pz="open" nz="open"
        on "structure" "wall_door" align=#true
        spawn name="door" {
            offset 0.0 1.5 0.0
            KlyRigidBody motion=1 friction=0.5 gravity_factor=1.0
            KlyCollider type=1 { half_extents 0.5 1.3 0.1; }
            JacDoor radius=3.0 open_height=2.7 speed=2.0
            SaveProfile kind="ZoneLocal"
        }
    }
}
```

| Node | Meaning |
| --- | --- |
| `grid X Y Z` | The cell size in metres. |
| `tags ...` | Tags tiles may carry; the Room tool asks for `wall`, `floor`, `ceiling`, `doorway`, `air` and `outside`. In rooms over one storey tall it asks for `wall-lower`, `wall-middle`, `wall-upper`, `floor-open` (a floor with no ceiling of its own) and `doorway-lower` instead, when the tileset has them. |
| `socket NAME vertical= symmetry= self= any=` | An edge profile. Side sockets match themselves (unless `self=#false`) or their mirror image (`edge'`); vertical ones match by `symmetry` (`all`, `rot2`, `mirror`, `axis`, `none`); `any=#true` matches everything. |
| `compat A B` | Two different sockets that may touch. |
| `tile NAME layer= mesh= material= weight= rotations= mirror=` | A tile on the `structure`, `opening`, `trim` or `decor` layer. `mesh` and `material` (a `.kmat`) are paths under `assets/`; `weight` is how often the solver picks it; `rotations` 1, 2 or 4; `mirror=#true` adds mirrored variants. |
| `faces px= nx= py= ny= pz= nz=` | The socket of each face (`sides=`, `top=`, `bottom=` as shorthands). |
| `tags`, `corners "bbbb/tttt"`, `connects ...` | What the painting tools match: tags, which cell corners are filled, which neighbours a line piece links to. |
| `grounded`, `exterior-only`, `empty` | Only on the ground row; only facing outside; places no mesh. |
| `height min= max=`, `max-count N`, `needs TILE... faces=` | Where the tile may go, how many per solve, which neighbours it requires. |
| `on LAYER TILE... align=`, `not-on LAYER TILE...` | Only on (or never on) these tiles of a lower layer in the same cell. |
| `spawn name= { offset X Y Z; components... }` | An entity every placed tile of this kind brings with it ([below](#tile-spawns)). |

Unknown nodes and properties are errors, reported with their line.

### Tile spawns {#tile-spawns}

A `spawn` block makes an entity wherever the tile is placed: a door's
collider and door script, a lamp's light. The `offset` is from the
tile's origin (bottom centre) and turns with the tile; the components
follow, written as in a zone file, and may include your scripts. The
entity appears when the tile's zone loads and goes with it, with a GUID
made from the world, the tile cell and the layer, so saves and replays
find it again. Spawns don't affect solving.

## .kmeta {#kmeta}

The sidecar of every file under `assets/` (`crate.gltf.kmeta`): the
asset's GUID, its type, the source's content hash and import settings.
Zones and other assets refer to assets by GUID, so renaming or moving a
file in the **Assets** panel (which moves its sidecar too) breaks
nothing. Keep sidecars in version control next to their files.

```kdl
asset version=1 guid=8614101272992829041 type="model" hash=133261404607603900
settings
```

Types: `model` (glTF), `image`, `audio`, `graph` (`.kgraph`), `material`
(`.kmat`) and `character` (`.kchar`). Files no importer cooks (`.kanim`,
`.kspline`, `.ktimeline`, `.kfx`) are `type="unknown"`: the GUID is all
they need.

## .kanim {#kanim}

An animation clip: channels of keyframes on data paths, events and
markers. Imported clips are read-only; your edits to them are an
*override layer*, a `.kanim` with `source=GUID` holding only what you
changed. A rig's setup (constraints, IK) is a `rig` node in a `.kanim`.

```kdl
kanim version=1 name="greeter_idle" guid=15572367557287368251 fps=30.0 start=0.0 end=2.0 loop=#true {
    channel "bone:Shoulder.euler" index=2 {
        key 0.0 0.0
        key 1.0 0.07999999821186066
        key 2.0 0.0
    }
}
```

| Item | Meaning |
| --- | --- |
| `channel PATH index= group= extrapolation=` | A curve. Paths: `loc`, `rot`, `euler`, `scale` (the entity), `Child/Path:loc` (a child entity by name), `bone:NAME.loc|rot|euler|axis_angle|scale`, `morph:NAME` (a shape key), `visible`, `flipbook`, or `Component.field` (any field, your scripts' included). `index` is the component (x, y, z, w). |
| `key TIME VALUE interp= easing= left= right= lh= rh=` | A keyframe; bezier with automatic handles unless it says otherwise. |
| `mod "noise" ...` | A modifier on the channel. |
| `event TIME NAME value= payload=`, `marker TIME NAME` | Events scripts receive; markers for editing. |
| `flipbook { frame ... }`, `cache ...` | Mesh or material swaps; baked vertex animation. |

In a layer, a channel's `mode` is `merge` (keys set at their times,
`delete`, `offset=`, `shift=`), `replace` or `remove`. Edits are keyed by
path and time, so re-importing the source keeps them.

## .kspline {#kspline}

A spline: a dolly track for a camera, a path to follow. Edited in the
**Splines** panel and in the viewport with **Edit points**.

```kdl
kspline version=1 guid=669051733437656633 type="catmull_rom" closed=#false {
    point 21.0 2.6 22.0
    point 19.0 2.2 19.5
    point 16.8 1.9 17.2
}
```

- `type`: `polyline`, `catmull_rom` (a smooth curve through the points)
  or `bezier`.
- `point X Y Z tilt=`: a point (zone-local metres); `tilt` in radians.
- In a `bezier` spline the points are anchors and handles in turn:
  anchor, its out handle, the next anchor's in handle, the next anchor,
  and so on (3n + 1 points open, 3n closed). An anchor may say
  `handle="auto"` (smooth, from its neighbours; the default),
  `"aligned"` (the two handles stay opposite, each keeping its length)
  or `"free"`: how the editor moves its handles. The curve reads only
  the points.

## .ktimeline {#ktimeline}

A timeline for a cutscene: tracks of clips, each track driving one
entity, bound by GUID or by a role the director fills in. Edited in the
**Timeline** panel; a `KlyDirector` component plays it.

```kdl
ktimeline version=1 name="intro" guid=17318042719113953329 duration=5.0 fps=30.0 {
    track "Shots" type="camera" role="brain" {
        clip "dolly" start=0.0 duration=5.0 camera=5350631499571922434 ease-out=1.5 ease-out-curve="smooth"
    }
    track "Dolly" type="property" guid=5350631499571922434 {
        kanim version=1 name="Dolly" guid=0 fps=30.0 start=0.0 end=0.0 {
            channel "KlyCamDolly.position" index=0 {
                key 0.0 0.0
                key 4.0 1.0
            }
        }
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

| Track `type` | Clips |
| --- | --- |
| `animation` | Animation clips (`asset=`) played on the bound character, blended by `weight=` or added. |
| `camera` | Virtual cameras (`camera=` GUID) that take over the bound camera brain; overlapping clips blend. |
| `property` | An embedded `kanim` animating the bound entity's fields; `local=#true` keys it in clip time. |
| `activation` | The entity is visible while a clip covers the time; `post=` says what happens after: keep, `inactive`, `active`. |
| `audio` | Sounds (`asset=`, `volume=`). |
| `signal` | `signal TIME NAME payload= value= retroactive=`: events scripts receive; `retroactive` ones fire even when skipped over. |
| `nested` | Other timelines (`asset=`), with the same bindings. |

Clips take `start`, `duration`, `clip-in`, `speed`, `loop`, `ease-in`,
`ease-out` (seconds) and `ease-in-curve`/`ease-out-curve` (`linear`,
`smooth`, `in`, `out`). Overlapping clips on a track cross-fade.

## .kgraph {#kgraph}

A node graph: `type="shader"` (a material's shader, edited through
**Shader Graph**) or `type="animation"` (state machines and blend trees,
**Anim Graphs**). Both open in the **Graph** panel. From
`assets/materials/portal_glow.kgraph`, abridged:

```kdl
graph type="shader" version=1 next-id=31 {
    node 14 "param.color" x=0 y=0 {
        props name="glow" {
            value 0.5 0.9 3.0 1.0
        }
    }
    node 16 "input.time" x=0 y=200
    node 17 "graph.subgraph" x=200 y=220 {
        props subgraph=1
    }
    link 18 from=16 out="time" to=17 in="t"
    subgraph 1 "pulse" {
        node 2 "graph.input" x=0 y=0 {
            props name="t" type="float"
        }
        node 4 "math.multiply" x=200 y=0
    }
}
```

- `node ID TYPE x= y= group= { props ... }`: a node, its position in the
  panel and its settings (only those that differ from the defaults).
- `link ID from= out= to= in=`: a connection from an output pin to an
  input pin.
- `comment` and `group` nodes: the panel's notes and frames.
- `subgraph ID NAME { ... }`: a subgraph (made with **Collapse to
  subgraph**); `graph.input`/`graph.output` nodes are its pins, and a
  `graph.subgraph` node with `subgraph=ID` uses it. Subgraphs are inlined
  when the graph compiles.

Shader graphs compile when cooked (with slangc); `.kgraph` files are
never copied into a game build, only their cooked result.

## .kmat {#kmat}

A material: a shader graph and the parameters it overrides. Edited in
the **Material** panel.

```kdl
material version=1 shader=18181638775040567505 {
    param "glow" 0.6 0.95 2.6 1.0
}
```

- `shader=GUID`: the `.kgraph` (type `shader`).
- `param NAME V...`: a float, vector, colour or bool parameter (1 to 4
  numbers). Parameters not listed keep the graph's defaults.
- `texture NAME GUID`: a texture parameter, an image asset (`0` = the
  graph's default).

## .kchar {#kchar}

A character from the character creator: every slider and choice of the
**Character** panel, as parameters (the mesh is baked from them).

```kdl
kchar version=2
character seed=4866371 shading="soft" nudity=#false cover_top=#false live_morphs=#false aligned_rest=#false {
    shape presentation=0.25 height=1.65 age=30.0 muscle=0.4 fat=0.25 ...
    skin tone=0.62 freckles=0.25 undertone="warm" ...
    hair length=0.3 volume=0.35 coil=0.6 fringe=0.0 melanin=0.95 style="curly" facial="none" dyed=#false {
        dye 0.55 0.2 0.65
    }
    eyes gaze=0.15 heterochromia=#false {
        iris 0.36078432 0.23921569 0.12156863
    }
    parts {
        - id="horns" {
            params 0.6 0.3 0.0 0.0
            color 0.78 0.72 0.62
        }
    }
    wear {
        - id="shirt01" {
            tint 1.0 1.0 1.0
        }
    }
}
```

Every setting is written, defaults included, in a fixed order, so the
same character always gives the same file. `seed`, `shading`, `nudity`,
`cover_top`, `live_morphs` and `aligned_rest` are on the `character`
node; the rest are in its children, by the field names below (the
Character panel's labels are in
[The Character panel](look/character-panel)). Choices are written by
name (`style="curly"`, `undertone="warm"`). `project.kproj`'s
`player character=` names the one the player uses.

| Key | Meaning |
| --- | --- |
| `shape ...` | The body and face sliders: `presentation`, `height` (metres), `age` (years), `frame`, `muscle`, `fat`, `posture`, the proportions (`shoulder_width` ... `foot_size`), fat distribution (`fat_abdomen` ... `fat_face`) and the face (`face_width` ... `feature_width`). |
| `anatomy ...` | `chest_size`, `chest_shape`, `genital_size`, `genitals` (`none`, `vulva`, `penis`), `genital_variant` (0 to 2). Cleared on bodies under 18. |
| `skin ...` | `tone`, `undertone_strength`, the skin features (`freckles` ... `stretch_marks`), body hair (`hair_arms` ... `hair_face`) and `undertone` (`cool`, `neutral`, `warm`, `olive`). |
| `hair ... { dye R G B }` | The hair sliders (`length`, `volume`, `coil`, `clump`, `shrinkage`, `part`, `fringe`, `top`, `front`, `melanin`, `redness`, `gray`, `brows`), `style`, `facial`, `dyed`, and the dye colour. |
| `eyes gaze= heterochromia= { iris; iris_right }` | The resting gaze and the iris colours (sRGB, 0 to 1). |
| `limbs { - cut= prosthetic= { color } }` | Four entries: left arm, right arm, left leg, right leg. `cut` is `full`, `distal`, `middle` or `root`. |
| `accessories glasses= hearing_aids= { glasses_color; hearing_aid_color }` | `glasses` is `none`, `round` or `rect`; `hearing_aids` is `none`, `left`, `right` or `both`. |
| `garments { - kind= fabric= { color } }` | The garments: `kind` is `tshirt`, `longsleeve`, `shorts`, `pants`, `skirt`, `shoes`, `coat` (or the underwear `briefs` and `top`); `fabric` is `default`, `knit`, `weave`, `denim`, `leather` or `linen`. |
| `parts { - id= { params; color } }` | Body parts from the parts library (pointed ears, horns, a tail, digitigrade legs), at most one of each. `params` are the part's own settings in the order the part declares them (up to 4, the rest 0); `color` is used by parts with their own material, such as horns. |
| `wear { - id= { tint } }` | Clothing and hair from the wear library. `tint` multiplies the item's colours (`1.0 1.0 1.0` keeps them). |

An id is lowercase letters, digits and `_` (parts up to 31 characters,
wear up to 47). When a character is loaded, values are clamped to their
ranges, a repeated id is dropped, and of two parts that can't be worn
together the later one is dropped; a wear item that can't be worn with a
part is dropped and the part stays. A part or item the game doesn't have
is kept in the file and left out of the character.

Files written before the **Ear point** slider was retired still load: an
`ear_point` above 0 (version 1 or 2) becomes the `ears_pointed` part with
that value as its point (or, when the file already has the part, is
dropped). `ear_point` is no longer written and has no effect of its own.

## Character base, parts and wear {#character-files}

The character creator builds every body from files that ship with the
editor in `share/klytotech/character` and are cooked into a project's
`.klyto/cooked/character/` (so a game reads its own copy). They are
binary, made by `klyto-charbase` when the engine is built, and never
edited by hand.

| File | Magic | What it holds |
| --- | --- | --- |
| `humanoid.kcbase` | `KCB2` | The base body: its mesh and UVs, the skeleton, skin weights and centres of rotation, the rings parts attach to, the body and face shape targets, the 52 expressions and their correctives, the eyes, teeth, tongue and eyelashes, and MakeHuman's vertex numbering (so MakeHuman clothes convert against it). Built from the MakeHuman base mesh and assets (CC0). |
| `humanoid_anatomy.kcbase` | `KCA2` | The anatomy targets (the chest form). Read only when a character needs them. |
| `humanoid_young.kcbase` | `KCY2` | The targets for ages under 11. Read only when **Allow young ages** is on and a character is that young. |
| `parts/<id>.kpb` | `KCP2` | A body part (pointed ears, horns, a tail), compiled from a `.kpart` source and its mesh. The **Parts** list in the Character panel is these files. |
| `wear/<id>.kwear` | `KCW1` | A clothing or hair item converted from a MakeHuman asset, with its textures beside it (`<id>_diffuse.png`, `<id>_normal.png`). The **Wear** list is these files. |

Each parts and wear file names the base it was made for and isn't
drawn on any other. The byte layouts are in
`docs/character-formats.md` in the engine's source.

A project's own parts and wear are compiled by the editor from their
sources in the project's `assets/` folder (a folder with `part.kpart` and
its glb; a MakeHuman `.mhclo` with its mesh and textures) into
`.klyto/cooked/character/project/` (`parts/`, `wear/`, `licences.txt`,
`credits.txt` and `sources.kdl`). They are listed before the installed
ones. A game build, from the editor or `klyto-build`, compiles the ones
that changed itself, ships them (without `sources.kdl`, which names your
source paths) and adds their licences and credits; a source that doesn't
compile fails the build.
A clothing item's licence is a `licence` file beside its `.mhclo`, with
`licence:` and `author:` lines (and optionally `label:` and `kind:`).

### .kpart {#kpart}

A part's source: `part.kpart` and a binary glTF mesh, in a folder named
for the part's id (`a-z`, `0-9` and `_`). The editor compiles one
anywhere in a project's `assets/` (see [Make a character part in
Blender](look/blender-parts)); `klyto-charbase --parts DIR` compiles each
folder in `DIR` into `parts/<id>.kpb` against the base. The
engine's own parts are in `assets/character/parts/` in its source, made
by the Blender scripts in `tools/blender/parts/`.

```kdl
kpart 1
part "goat_legs" label="Goat legs" kind="replace" mirror=#true
mesh "goat_legs.glb"
follow #true
blend 12972 12969 12979 from=0.06 to=0.18
ring "knee_l"
conflict "shoes02"
conflict "shoes03"
conflict "garment_shoes"
joints "LeftUpLeg" "LeftLeg" "LeftFoot" "LeftToeBase"
override "LeftFoot"
override "LeftToeBase"
```

A part with settings and bones of its own adds, for example,
`param "point" min=0.0 max=1.0 default=0.5` or
`bone "Tail1" parent="Hips" chain=0`.

| Node | Meaning |
| --- | --- |
| `part ID label= kind= mirror= material=` | `kind="replace"` takes the body's place past one or more rings; `kind="addon"` sits on the body's surface. `mirror=#true` builds the part again on the other side. `material=#true` gives the part its own colour (the Character panel's **colour**); without it the part is drawn in the skin. |
| `mesh FILE` | The glb beside `part.kpart`. |
| `anchor A B C` | Optional, up to 16: three body vertices whose triangle the part binds to, so it moves as one piece and keeps its shape on every body (horns on the skull). Without anchors each vertex binds to the body's nearest face. |
| `bind "kept"` | Optional: bind only to faces the part keeps (the default, `"any"`, includes the faces a replace part removes). |
| `follow #true` | Optional: a vertex on a vertex of the faces a replace part removes (exactly, or named by `_BODY`) stays on that vertex on every body (a part that starts with a copy of the body's own surface past the ring, so the seam shows no step). |
| `blend A B C from= to=` | Optional, for a replace part without anchors: near its seam the part follows the body's own surface (the nearest of the faces it removes, or with `bind "kept"` of those it keeps), and from `from` to `to` metres out over the part it comes to move with the triangle of body vertices `A B C` as one piece. So the root of a tail or a leg has no ledge on any body, and the rest keeps its shape. |
| `ring NAME` | A replace part's rings (at most 8): `neck`, `shoulder_l`, `wrist_l`, `waist`, `hip_l`, `knee_l`, `ankle_l`, `head_top`, `ear_l`, `sacrum` and the right side's `_r`. |
| `conflict ID` | A part or wear id it can't be worn with, or one of the creator's garments as `garment_` and its id (`garment_shoes`, `garment_pants`), at most 16. Garments are also cut away over the body a replace part removes, so trousers over goat legs end at the knee. |
| `param NAME min= max= default=` | A setting the Character panel shows as a slider (at most 4). |
| `joints NAME...` | What the mesh's `JOINTS_0` indexes: standard joints and the part's own bones. |
| `bone NAME parent= chain=` | A bone of the part's own (at most 16), its parent a standard joint or an earlier bone. Bones with the same `chain` swing as a chain, like long hair. |
| `override JOINT` | A standard joint the part moves (goat legs move the foot to the fetlock and the toe to the hoof). It keeps its name, so clips still play. |
| `color R G B` | Optional: the default of the part's own colour (sRGB, 0 to 1), for `material=#true` or the triangles from `extras.ownFrom` on. |
| `licence NAME author=` | Optional: the part's licence and author, for a game's licences and credits (`licence "CC0 1.0" author="Your Name"`). A project's part without one compiles with a warning. |

The glb holds a mesh named `part`: one indexed triangle primitive with
`POSITION` (metres, +Y up, +Z front, the body's left at +X), optionally
`TEXCOORD_0`, `JOINTS_0` and `WEIGHTS_0`, and a morph target per setting
that moves the part, named in the mesh's `extras.targetNames` (its shape
at the setting's value 1). With bones or overrides it also holds a mesh
named `bones`: a points primitive with each bone's head and tail, then
each override's, in the `.kpart`'s order. The mesh's `extras.ownFrom`
(a triangle index) draws the triangles from there on in the part's own
colour and the rest as the part is drawn: goat legs in the skin, their
hooves dark horn.

The optional `_BODY` attribute (an unsigned integer per vertex) names the
body vertex a vertex is: its index plus one, or 0 for none. An addon,
whose vertices are none of the body's, can instead hold a mesh named
`fit`: a points primitive with body vertices' positions and their
`_BODY`. The compiler moves and uniformly scales the part to fit those
vertices onto the base's, so a base that is only moved or scaled as a
whole needs no new source. If a vertex still misses by more than 0.5 mm,
the base's shape has changed there, and the part must be regenerated.

A replace part's open edge must lie on its rings (exactly, or named by
`_BODY`), so the seam is the body's own edge, and the rest of the part
must be closed. Without `TEXCOORD_0` the part takes the skin's texture
where it lies.

## .kprefab {#kprefab}

A prefab: an entity and its children, saved as an asset under `assets/`
to be placed in the editor and spawned by scripts
([Prefabs](gameplay/prefabs)). It uses the zone file's entity syntax,
with ids of its own (`1`, `2`, ... in file order) instead of GUIDs.

```kdl
kprefab version=1 name="lamp"
entity 1 {
    KlyName name="lamp"
    KlyTransform { pos 0.0 0.0 0.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }
    KlyStaticMesh asset=6638510294417251953
}
entity 2 {
    KlyName name="bulb"
    KlyTransform { pos 0.0 1.6 0.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }
    KlyLight intensity=4.0
    pair "ChildOf" 1
}
```

- `kprefab version= name=`: the format version (1) and the prefab's name.
- The first entity is the **root**, written at the origin; every other
  entity needs a `pair "ChildOf"` to an id in the file. Children are
  written depth first, each entity's children in their sibling order
  (`KlySibling`), which is the order an instance's children get.
- Components and fields are written as in a [.kzone](#kzone). Entity
  references (`KLY_ENTITY_REF` fields, pairs) hold the prefab's ids and
  point at the new entities of each instance; references to entities
  outside the prefab are dropped.
- A component whose type isn't registered (a script whose module isn't
  built) is skipped with a warning when an instance is made.
- Prefabs cook to the same text in canonical form and ship with the game
  like any asset.

### Prefab instances in zones {#prefab-instances}

An instance placed in the editor is written into its zone file whole,
like any entity, so a zone never needs the prefab to load. Each of its
entities carries a `KlyPrefabLink`:

```kdl
entity 5352135737868780291 {
    KlyName name="lamp"
    KlyTransform { pos 3.0 0.0 7.5; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }
    KlyStaticMesh asset=6638510294417251953
    KlyPrefabLink prefab=11290315826310485013 overrides="KlyStaticMesh.material\n"
}
```

- `prefab`: the prefab asset's GUID. `node`: which of the prefab's
  entities this is, counting from 0 (the root, left out as the default).
- `overrides`: what the instance changed, one per line:
  `Component.field` for a field, `+Component` for a component it added,
  `-Component` for one it removed and, on the root, `-#n` for a child it
  removed. When the editor loads the zone and the prefab has changed, the
  instance takes the new values of everything else.

A prefab that holds another prefab's instance stores it as a `nested`
reference after its entities: the prefab's GUID, the entity it goes under
(`parent`, its id in this file), its place there, and the holder's own
overrides of the nested prefab's entities, each a `node` (its index in
the nested prefab) with its lines and the values of the components they
name. Nothing else of the nested prefab is copied; it is made from its
own file and the overrides go on top:

```kdl
nested prefab=11290315826310485013 parent=1 {
    KlyTransform { pos 0.0 1.6 0.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }
    node 1 overrides="KlyLight.range\n" {
        KlyLight color=1.0 1.0 1.0 intensity=4.0 range=7.0
    }
}
```

In a zone, the root of a nested instance has `nest` in its link (1 + which
of its holder's references it is), and each of its entities lists in
`held` the lines of its `overrides` the holder sets; the rest are the
instance's own. The holder's root lists `-~n` for a nested instance it
removed and `~n` for one it moved.

Instances a game spawns with `kly_spawn_prefab` are linked the same way
(nothing keeps them up to date): in a save they are entities like any
other.

## .kfx {#kfx}

A world-shift effect: how the view blends from one world into another
(the death shift into the Spirit world, for example). Edited in the
**Effects** panel; scripts pass it to `kly_shift_to`.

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
camera {
    shake { key 0 0; key 0.2 1 interp="smooth"; key 1 0; }
}
```

| Node | Meaning |
| --- | --- |
| `composite NAME` | `crossfade` (default), `dissolve`, `radial-wipe` (outwards from the player), `heat-haze`, or the name of a custom Slang composite (below). |
| `duration S` | Seconds, when the shift doesn't give its own. |
| `curve "t" { key TIME VALUE interp= }` | The blend's progress over the effect (time and value 0..1; `interp` `linear`, `step` or `smooth`, for the segment after the key). Without it, linear. Other curves are extra parameters for a custom composite, in order (up to 4). |
| `post WORLD desaturate= distortion= { tint R G B }` | A post effect on one world's view during the blend, scaled by the blend: the destination's grows from 0, the source's fades out. Up to 4. |
| `cue NAME at=` | Fired once when the blend passes `at` (0..1); up to 8. NAME is looked up as an audio asset's path under `assets/`, as written, then with `.wav`, `.ogg`, `.mp3` and `.flac` added: a match plays that sound. Every cue also reaches scripts' `on_shift` (`KLY_SHIFT_EVENT_CUE`), matched or not. |
| `camera { shake { keys }; fov { keys } }` | Camera shake strength (1 turns the view by up to about 1.5 degrees, from noise over game time: the same every run) and degrees added to the field of view over the blend, applied to the game's camera. |

A custom composite is `NAME.slang` next to the effect, in `shaders/` or
in `assets/`, compiled when the effect is cooked; a game build ships the
compiled shader, never the source.

## .kui {#kui}

The game's HUD: `ui/hud.kui`, loaded after every `ui/*.kstyle`. Edited
in the **UI Layout** panel and previewed in **UI Preview**; the game
reloads it when it changes. Nodes are widgets; text can be bound to a
field of a named entity.

```kdl
box id="hud" position="absolute" left=16 top=16 padding=8 gap=4 direction="column" {
    text id="health" bind="player.JacVitals.health" format="Health {0:.0}"
    text id="deaths" bind="player.JacVitals.deaths" format="Deaths {0}"
    text "Furniture and props: KayKit by Kay Lousberg (CC0), see CREDITS.md" id="credits" font-size=11 color="#e8e0d0b0"
}
```

- Node kinds: `box`, `text`, `button`, `slider`, `scroll`, `list`,
  `image`, `custom`. A string argument becomes the text (or a text child).
- Properties: `id`, `class`, `loc` (a localised string), `on-click`,
  `disabled`, `hidden`, `focusable`, `toggle`, `checked`,
  `nav-up`/`-down`/`-left`/`-right` (`"#id"`), the kind's data (`min`,
  `max`, `value`, `step`, `texture`, ...) and the bindings below.
  Everything else is an inline style property (`padding`, `color`,
  `font-size`, `direction`, `gap`, ...).
- `bind="ENTITY.Component.field"`: show a field's value; `format` is the
  text with `{0}` for the value (`{0:.0}`: no decimals), `bind-prop`
  binds `value`, `visible`, `enabled` or `checked` instead of the text.
  `player` is the player's entity name.
- `image="assets/path.png"`: an image asset, at its own size unless the
  style sets one.

Other layouts in `ui/` are shown by scripts (`kly_ui_show`). A
`ui/credits.kui` replaces the built-in credits screen; a button with
`on-click="credits.close"` closes it.

## .kstrings {#kstrings}

A string table: the text of `loc` keys in one language,
`ui/strings/<lang>.kstrings`. Edited in the **UI Layout** panel.

```kdl
strings lang="fr" name="Français" {
    "menu.play" "Jouer"
    "menu.quit" "Quitter"
}
```

- `lang` is the language code the **Interface > Language** setting
  stores; `name` is what the options screen shows (the code when absent).
- Each child is a key and its text. A key missing from the chosen table
  takes the `en` table's text (else the first table's by file name), and
  a key in no table shows itself.
- Built-in keys the game uses: `options.*` (the options screen) and
  `credits.title`, `credits.open`, `credits.close`.

## .kstyle {#kstyle}

Style rules for the game UI, CSS-like: every `ui/*.kstyle`, loaded in
name order before the HUD.

```kdl
style "button" { background "#22303c"; padding 8 16; transition "background"; transition-duration 0.15; }
style "button:hover" background="#2f4354"
style ".options-header" { color "#f0d890"; font-size 22; }
style "#title" font-size=32
```

A selector is a widget kind, `.class`, `#id` and `:state` (`hover`,
`focus`, `pressed`, `disabled`, `checked`, `selected`), with spaces for
descendants; `*` matches any kind. More specific rules win, then later
sheets and rules. Properties may be children or node properties.

The editor's own theme is a `.kstyle` with `theme` nodes instead
(`engine/editor/editor_theme.kstyle`; use a copy with
`klyto-editor --theme FILE`, or save one from the Preferences panel).
`fonts` sets sizes (`size`, `mono-size`, `icon-size`) and, optionally,
font files: `ui="FILE"` and `mono="FILE"`, relative to the theme file
(left out, the built-in Inter and JetBrains Mono).

```kdl
kstyle version=1

theme "Klytotech Dark" variant="dark" {
    colors {
        accent "#ff8a2a"
    }
    rounding window=6.0 frame=4.0 tab=4.0
    fonts size=15.0 mono-size=14.0 icon-size=14.0
}
```

## Scripts {#scripts}

`scripts/*.c` are C component scripts (`#include "kly/script.h"`); the
scripting guide (`docs/scripting.md`) describes them. How they are
compiled into the game is in
[Your scripts](reference/build#scripts-module).

## settings.user {#settings-user}

The player's graphics, audio and input settings: the quality preset and
every value that differs from it, sorted by key. The game writes it
whenever a setting changes (the options screen, a script) and when it
exits. A game build keeps it in the player's config folder; `klyto-player`
run on the project keeps it in the project folder (not committed). Play in
the editor keeps its own, `.klyto/settings.user`, read when a session
starts and written like a game's.

```kdl
settings version=1 preset="high"
render.shadows.quality "medium"
interface.language "fr"
audio.master_volume 60.0
```

`audio.master_volume` is the player's master volume, 0 to 100 (%,
default 100); no preset changes it.

Choices are stored by option name, so reordering options never changes
a saved setting.

`settings.default`, at the root of the project, has the same format: the
game's own defaults, read before the player's `settings.user` (and by
Play in the editor). A game build ships it in `data/`; it never ships a
`settings.user`.

## Saves and recordings {#saves}

| File | What it is |
| --- | --- |
| Save files (`--save`, any name; `.ksave` by convention) | Binary: a `KSAV` header with the type registry's hash and the types used, then the global state, one chunk per changed zone (field-level differences from the authored zone) and a checksum. See [Saves](gameplay/saves). |
| Save slots (`kly_save_game`, `kly_save_slot`) | `<save folder>/NAME.ksave`, a save file as above, and `NAME.kslot`, KDL: `slot meta="..." saved_at=SECONDS tick=N seconds=S` (the game's text, the date in seconds since 1970, the game's clock). The save folder is `.klyto/saves` in the project; a built game's is `saves` in the player's settings folder, beside `settings.user`. See [Saves](gameplay/saves#a-save-menu-for-your-game). |
| `FILE` (`--record`) | The input actions of every tick. |
| `FILE.khash` | The state digest of every tick (`KLYH` header), compared by `--replay FILE --verify`, then the session's events, each at the ticks run since recording began: streaming settles, game UI events (with listen answers), what save slot requests read and returned (the slots listed, each loaded save's bytes, each result), which a replay uses instead of the save folder, the input bindings when recording started, and debug edits made from the editor (format version 6). See [Determinism rules](reference/determinism#verify). |

## Game builds {#build-kdl}

A game build's `data/` folder holds the cooked project, `assets.kidx`
(the index of its cooked assets) and `build.kdl`, the manifest the
player checks before it starts. Both are described in
[Game builds](reference/build#game-builds).

## Generated files {#generated}

Everything under `.klyto/` is made by the editor and the game and can be
deleted at any time (it is rebuilt; deleting it also resets the editor
layout):

| Path | What it is |
| --- | --- |
| `.klyto/cooked/` | Cooked assets (`<guid>-<cook key>.kc`) and the character base (`character/humanoid.kcbase` and its anatomy and young files, with the `parts/` and `wear/` libraries). |
| `.klyto/bin/` | Compiled scripts and modules (`scripts.1.so`, `scripts.2.so`, ...: each build gets a new number, for hot reload). |
| `.klyto/gen/scripts_module.c` | The generated glue that registers your scripts. |
| `.klyto/shaders/` | Compiled custom shaders. |
| `.klyto/build/` | Game build staging and `gamebuild.log`. |
| `.klyto/gamebuild.kdl` | The **Build Game** panel's settings for this project. |
| `.klyto/editor_layout.kdl` | The editor's dock layout and open panels. |
| `.klyto/anim_editor.kdl` | The animation editor's settings. |
| `.klyto/trash/` | The folders of worlds deleted in Project Settings, moved here when you save. |

The character base and the parts and wear libraries are cooked into
`.klyto/cooked/character/` too: see
[Character base, parts and wear](reference/formats#character-files).

## Next

- [Worlds, zones and determinism](start/concepts): what these files describe.
- [Command line](reference/cli): the tools that read and write them.
- [Build steps](reference/build): how scripts are compiled and what a game build contains.
