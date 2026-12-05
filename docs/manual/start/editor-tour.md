---
title: A tour of the editor
summary: Every panel of klyto-editor, what it is for, how to open it and its key interactions, plus the welcome screen, play mode, undo, layouts and themes.
time: 20 minutes
needs: The engine built and the example project (Install and run the example)
---

This page walks through the editor on the example project: the welcome
screen, the shell around the panels, and then every panel, grouped by what
you use it for. Keep the editor open beside it and try each thing as you
read. Panel and button names below are the ones on screen.

The editor is the game runtime plus editor-only panels, in one
executable. It never runs your game code itself: pressing Play starts the
game in a separate process (see [Play mode](start/editor-tour#play-mode)).

:::steps
### Start the editor on the example
```sh
zig-out/bin/klyto-editor --project examples/jac
```

The project opens on its start zone, the Entrance Hall.

### Or start it without a project
```sh
zig-out/bin/klyto-editor
```

You get the welcome screen, described next.
:::

## The welcome screen

Without `--project`, or after **File > Close Project**, the editor shows
the welcome screen:

- **Recent projects**: cards with each project's name and path, the most
  recent first (up to 12). Click one to open it. The list lives in
  `editor.kdl` in your config directory (`~/.config/klytotech` on Linux,
  `%APPDATA%\Klytotech` on Windows).
- **Open Project**: type a folder into **Project folder** and press
  **Open Project**. A folder that isn't a project shows the reason in red,
  for example `Could not open ...: ...project.kproj: ...`.
- **New Project**: **Project name**, **Location** and **Template**
  (Empty, First Person or Third Person), then **Create Project**. See
  [Make a new project](start/new-project).
- The last line says *Extensions enabled*, or *Safe mode: extensions are
  disabled* when started with `--safe-mode`.

:::shot start-welcome
The welcome screen: recent projects on the left, Open Project and New Project on the right
caption: The welcome screen with the example in the recent list.
:::

## The shell

Around the panels are four fixed pieces.

**Menu bar.** **File** (Save **Ctrl+S**, Close Project, Quit **Ctrl+Q**),
**Edit** (Undo **Ctrl+Z**, Redo **Ctrl+Y**, Delete **Del**, Create Entity
**Ctrl+N**, Focus Selection **F**), **View** (every panel, with a check
mark when open), **Play** (Play **F5**, Stop **Shift+F5**, Pause / Resume
**F6**, Step **F7**, and a debug item that crashes the play session on
purpose) and **Tools** (Move **W**, Rotate **E**, Scale **R**, Toggle
Light / Dark, Reset Layout, the animation commands, and whatever
extensions add). A menu with no commands is hidden; extensions can add
**Zone** and **Help** items.

**Toolbar.** On the left, the breadcrumb *Project › World › Zone name
(location ID)*, which always names the active zone. Click the project for
Save and Close project, the world to switch to another world, the zone to
switch to another zone of this world. On the right: Undo, Redo, the Move,
Rotate and Scale gizmos, Grid snapping, and Play / Stop.

**Status bar.** The active zone's full ID (`w:Main/x+0000.y+0000.z+0000`,
with *(empty)* for a cell that has no zone yet), *Resident N (1 active, F
full, L LOD)*, memory by tier, the *HLOD bake queue* and the frame time.

**Dock space.** Every panel is a dockable window: drag a tab to move it,
drag it onto another panel to make tabs, drag it out to float it.

## Layouts

The layout is saved per project in `<project>/.klyto/editor_layout.kdl`
(which panels are open and where they are), so each project reopens the
way you left it. Without one, the default layout is:

| Area | Panels |
| --- | --- |
| Centre | Viewport (and Graph, when opened) |
| Left | Outliner; below it Zone Map and Zone Settings |
| Right | Inspector, Character, Shader Graph, Rig Setup |
| Bottom | Build (in front), Terrain, Assets, Console, Play, Extensions, Animation, Shape Keys, Dope Sheet, Graph Editor, Timeline, Anim Graphs, Cameras, and panels from extensions |

Every panel is open by default except Graph, Character and Shader Graph.
**Tools > Reset Layout** rebuilds the default layout and opens every panel
but Graph.

## Themes

The editor has a dark and a light theme. **Tools > Toggle Light / Dark**
switches, and the choice is remembered in `editor.kdl`. `--light` starts
in the light theme; `--theme FILE` replaces the built-in theme file
(`engine/editor/editor_theme.kstyle`) with your own copy. The theme's
`accent` colour marks the active zone and primary actions everywhere;
`tier-full`, `tier-lod` and `edge-override` colour the Zone Map. See
[File formats](reference/formats#kui).

## Undo

**Ctrl+Z** and **Ctrl+Y** (or the toolbar arrows) undo and redo every
edit: field changes in the Inspector (a whole drag is one step), creating
and deleting entities (with their children), adding and removing
components, gizmo moves, tile edits, terrain strokes, foliage scatters,
zone names, edges and overlaps, timeline edits and animation keys. While
the Graph panel has focus, undo and redo act on the open graph's own
history instead. The history is per project and is cleared when the
project closes.

## Scene panels

### Viewport

The 3D view of the resident zones. The active zone's core is drawn as a
solid box in the accent colour and its placement limit (the core plus the
overlap) as a dashed box. Full neighbours are tinted faintly, LOD zones
are desaturated.

- **Camera.** Hold the right mouse button and move the mouse to look;
  while holding it, **W A S D** fly, **E** / **Q** go up and down,
  **Shift** is faster. Middle drag pans, the wheel moves forward and back.
  **F** frames the selection.
- **Selecting.** Click an entity. Entities of other zones are visible but
  locked: clicking one opens *"NAME" belongs to zone ... Entities from
  other zones are locked.* with a **Make this zone active** button.
- **Gizmos.** **W**, **E**, **R** pick Move, Rotate and Scale; drag a
  handle of the selected entity. Moves are clamped to the placement limit:
  a blocked drag shows the limit's face in red and the tooltip *Placement
  blocked at the +X face of ...'s placement limit*.
- **Snapping toolbar** (top left of the viewport): **Grid snapping** and
  its unit in metres, **Rotation snapping** and its step in degrees, the
  object snap mode (No object snap, Vertex, Edge, Face, Pivot), **Align to
  surface**, and **Sky preview** (the world's sky behind the scene).
- **Dropping assets.** Drag a model from the Assets panel onto the
  viewport to place it in the active zone; drop a material on a mesh to
  assign it.

### Outliner

The active zone's entities as a tree (children under their parents),
headed by the zone's ID. Click to select. Right-click an entity for
**Create child** and **Delete**. The **Entity** button creates a new
entity in front of the camera (as **Ctrl+N** does). Entities of the other
loaded zones are listed below, locked. An empty cell says *Empty cell: the
zone is created on the first edit.*

### Inspector

Every component of the selected entity, generated from its reflected type:
numbers are drag fields with their range and units, vectors get X / Y / Z
drag labels, enums are combo boxes, colours colour pickers, asset and
entity references pickers. The header shows the name (editable), **GUID**,
**Zone** and **Parent**.

- **Add Component** lists every registered component the entity doesn't
  have yet.
- Each component header has a menu with **Remove component** and **Reset
  to defaults**.
- The key icon beside a field inserts an animation key for it at the time
  cursor (grey: not animated, green: animated, yellow: keyed at the
  cursor).
- With a node selected in the Graph panel, the Inspector shows that
  node's properties instead.

:::note
**The example extension changes the Inspector.** A normal build installs
`kly_ext_example` into `zig-out/extensions/`, and the editor loads every
library there: it adds a custom inspector for `KlyTransform`, a *Quest
Browser* panel, **Tools > New Quest Graph** and **Bump Quest Counter**,
and a *Quest marker* viewport tool. Start with `--safe-mode` to see the
editor without it. See [Editor extensions](gameplay/extensions).
:::

## Zone panels

### Zone Map

A 2D map of the active world's cells on one Y layer (**Layer Y**), each
cell coloured by its zone's tier, with the active zone outlined in the
accent colour.

- **Double-click** a cell to make it the active zone. An empty cell
  becomes an implicit zone, created on the first edit.
- **Click the edge** between two zones to cycle its level Full, LOD,
  None (both directions; hold **Shift** to change only the direction away
  from the active zone). Overridden edges are drawn in their own colour.
- **Add link** (the link button) then drag from one zone to another
  creates an explicit edge at the level in the combo box (Full or LOD);
  drop anywhere else for a list of every zone in every world. Links are
  listed under the map, where you can toggle their level or remove them.
- **Active** recentres the map on the active zone. Middle drag pans, the
  wheel zooms.

### Zone Settings

The active zone's **Display name**, **Location ID** and number of
**Cells**, an overlap override per face (**Overlap -X** to **Overlap
+Z**, in metres), free-form **Notes** (kept in the world file), and
**Rebake HLOD** with the zone's HLOD triangle count, or *HLOD stale
(queued)*. *Unsaved changes* shows when the zone needs saving. For an
empty cell there is **Create zone**.

:::shot start-zone-map
The Zone Map on the Outdoors world with the Meadow active, and Zone Settings below it
caption: The Outdoors world: nine zones, the Meadow active and outlined.
:::

## World-building panels

### Build

The tile tools for the active zone (see [Build rooms with the tile
tools](worlds/rooms)). The **Tileset** combo shows the world's tileset
(the `tileset` node of its `.kworld`). **Auto** / **Manual**: Manual never
runs the solver. The tool buttons are Select (no tool), **Paint**,
**Erase**, **Room**, **Line**, **Place**, **Remove**, **Eyedrop**, **Pin**
and **Reroll**; **Level** is the Y level of the grid you paint on and
**Room height** the storeys Room makes. With a tool picked, drag on the
viewport's grid; Place uses the tile palette with **Rotation** and
**Mirror**. The status area shows **Tiles**, **Seed**, **Dirty cells**,
**Conflicts**, **Failed cells** and **Last re-solve**, and **Solve queued
changes** when edits are waiting.

### Terrain

Sculpting and painting for worlds with terrain (see [Sculpt and paint
terrain](worlds/terrain)). Tools: Select, **Raise**, **Lower**,
**Smooth**, **Flatten**, **Ramp**, **Noise**, **Erode**, **Paint** and
**Hole**. The brush has **Size**, **Strength**, **Hardness**, **Spacing**
and **Falloff** (Smooth, Linear, Sphere, Constant), plus **Target
height** for Flatten, **Noise scale** and **Seed** for Noise,
**Iterations** for Erode and **Cut** / **Fill** for Hole. Click a layer
under **Layers** to paint it. Only columns of the active zone and its Full
neighbours are editable (**Editable columns**); the brush ring turns red
elsewhere. **Scatter foliage** re-scatters the world's foliage types.

:::shot start-terrain
The Terrain panel with the Raise tool selected and the brush ring over the Meadow
caption: The Terrain panel on the Outdoors world.
:::

## Content panels

### Assets

A folder view of the project's `assets/`: a breadcrumb, sub-folders, and
tiles with thumbnails and cook status, a search box (across folders) and a
type filter. The summary line says *N assets, M cooked*. Select a tile for
its **GUID**, **Type**, **Cook** state and **Path**, with **Rename / Move**
(the `.kmeta` sidecar goes along, so references keep working),
**Reimport** and **Open**. Drag a model onto the viewport to place it. The
editor cooks in the background and checks for changed files every 30
frames, so files you save from other tools show up on their own.

:::shot start-assets
The Assets panel on assets/kit with the crate model selected and its details below
caption: The Assets panel: thumbnails, cook state and the selected asset's details.
:::

### Character

The character creator for the selected entity's `KlyCharacter`, with the
same controls the in-game creator has: a section per group, sliders,
choices and colours, **Randomize**, **Save as preset** (a `.kchar` under
`assets/characters/`) and the presets found there. An entity without a
character offers **Add character**. Closed by default: open it from
**View**. See [The character creator](look/characters).

:::shot start-character
The Character panel open on a new entity with a character, beside the viewport showing it
caption: The Character panel and its preview.
:::

### Shader Graph and Graph

**Shader Graph** lists the project's shader graphs (**Shader graphs**,
each with **Edit**, and **New**), compiles the open one (**Compile**, or
**Live** to recompile on every change), shows a **Preview** on a model or
on the selected mesh, the graph's **Parameters**, and its **Materials**
with **New material**. Without `slangc` it says *Generated (slangc not
found: set KLY_SLANGC to compile)*.

**Graph** is the node editor every graph type uses (shader graphs,
animation graphs, the example extension's quests): right-click or
**Space** to search and add a node, drag from an output pin to an input
pin to connect, double-click a link to add a reroute point, **Delete**,
**Ctrl+C** / **Ctrl+V**, middle drag to pan, wheel to zoom, and a minimap.
Nodes with errors carry a badge. It opens when you edit a graph from
Shader Graph or Anim Graphs. See [Shader-graph
materials](look/shader-graphs).

:::shot shader-graph
The Shader Graph and Graph panels on materials/portal_glow.kgraph with node previews
caption: The portal's glow material in the Graph panel, with live node previews.
:::

## Animation panels

These work on the selected entity's animation (see
[Animation graphs](look/anim-graphs) and [Cutscenes and
cameras](look/cutscenes)). They share one time cursor.

| Panel | What it is for |
| --- | --- |
| Animation | The hub: the clip picker, **New Clip**, **Make Editable** (an imported clip's edits go to an override layer), the transport (start, previous frame, play / pause, next frame, end), **Loop**, **Frame**, **Project fps**, **Speed**, **Preview range**, pose mode, auto-key, bone display (**Octahedral**, **Stick**), transform space (**Local**, **Parent**, **World**), **Key All**, **Key Loc**, **Key Rot**, **Key Scale**, **Reset Pose**, **IK handle** and **Onion skin**. |
| Shape Keys | The entity's morph targets as sliders, keyable. |
| Dope Sheet | Keys per bone, object, component and shape key. Click and drag keys, box select, **Ctrl** drag to lasso. Keys: **I** insert, **X** or **Delete** delete, **Ctrl+C** / **Ctrl+V**, **Ctrl+Shift+V** paste flipped, **A** select all. **Filters** limits the rows. |
| Graph Editor | Each channel's f-curve: drag keys and handles, box select, **View All**, **View Selected**, **Normalize**, and a sidebar for the active key and the channel's modifiers. |
| Timeline | The selected director's `.ktimeline`: tracks, clips with ease ramps, signals. Drag to move and trim, **Delete**, add tracks, clips and signals, and **Preview cameras** to look through the camera track at the cursor. |
| Anim Graphs | The project's animation `.kgraph` files: **Edit** opens one in the Graph panel, **Compile** checks it; the **Preview** drives the selected entity with the graph and its parameters. |
| Cameras | Every virtual camera in the loaded zones: **Look through** / **Release**, **Free camera**, and **Show camera gizmos** (frustums, targets, dolly tracks). |
| Rig Setup | The selected rig's constraints, drivers, follow-path splines and external targets (**New rig setup**, **Add constraint**, **Add driver**, ...). |

**Tools** has the animation commands: **Insert Keyframes** (**I**),
**Play / Pause Animation** (**Alt+A**), **Pose Mode**, **Auto-Key**, **New
Animation Clip** and **Make Clip Editable**. Animation edits are written
by **File > Save**.

:::shot timeline
The Timeline panel on the intro cutscene at 1.6 seconds, the viewport looking through the shot camera
caption: The intro cutscene in the Timeline panel.
:::

:::shot start-animation
The Animation and Dope Sheet panels with the greeter selected, its idle clip shown at frame 15
caption: The greeter's idle clip in the Animation panel and the Dope Sheet.
:::

## Running panels

### Play mode {#play-mode}

**Play** (**F5**, the toolbar's play button, or **Play** in the Play
panel) runs the game in a child process. It goes through fixed stages,
shown in the Play panel and in the viewport:

1. **Preparing**: the editor saves the project and world files, takes a
   snapshot of every loaded zone (unsaved edits and unsaved terrain
   included), waits for asset cooks and builds the game modules with
   `zig cc`. A module that fails to build is reported (*Game module NAME
   did not build (see the Console)*) and play goes on without it. A build
   or cook that takes over 180 seconds fails the start.
2. **Starting**: the child (`klyto-editor --play-child`) starts from the
   snapshot and must reach its first tick within 90 seconds.
3. **Running**: the game's frames show in the viewport; input goes to the
   game while the mouse is over the viewport. Hot reload works: edit a
   module's source and the child rebuilds and swaps it (*Hot reload: ...*).

**Pause** / **Resume** (**F6**) and **Step** (**F7**) control the child;
**Stop** (**Shift+F5**) ends it. Nothing is restored after Stop because
nothing in the editor changed: the game ran in another process.

The Play panel shows the state (*Stopped, Preparing, Starting, Running,
Paused, Crashed, Failed*), a profiler line (*tick ... ms/tick ... entities
... frame ... ms*) with a plot, and *Live: KlyTransform*: the selected
entity's transform as the game sees it.

**Crash isolation.** If game code crashes, only the child dies. The
editor shows *The play session crashed. See the Play panel for the stack
trace; Restart is there.*, and the Play panel shows *Play session
crashed* with the stack trace and the last log lines, and **Restart**. A
start that fails shows *Play could not start* with the reason (for
example *building game module NAME took longer than 180 s (is the compiler
stuck? set ZIG to the zig executable)*) and **Retry**. The **Crash child**
button (and **Play > Crash Play Session (debug)**) crashes the child on
purpose so you can see this.

The child finds `zig` through `$ZIG` or `PATH`, and the engine headers
through `$KLY_INCLUDE_DIR` or `include/` next to the editor's `bin/`
(`zig-out/include`), so play mode works from a normal build without
setting anything. There is no detached game window: the game always
shows in the viewport.

### Console

The engine's log and the play session's output, coloured by level
(warnings yellow, errors red), with **Clear**. Toasts (the short messages
in the bottom right, like *Saved Jac's First Session*) are copied here
too.

### Extensions

The loaded extensions, each with its generation (it goes up on every hot
reload) and path, or the error that stopped it loading, and the asset
types they registered. Extensions are loaded from `extensions/` next to
the editor's `bin/`; an extension rebuilt while the editor runs is
reloaded. See [Editor extensions](gameplay/extensions).

## Commands for scripts

Every menu item is a named command that extensions and tests can run
(`kly_editor_run_command`): `file.save`, `file.close_project`,
`file.quit`, `edit.undo`, `edit.redo`, `edit.delete`,
`edit.create_entity`, `edit.focus`, `tools.move`, `tools.rotate`,
`tools.scale`, `view.toggle_theme`, `view.reset_layout`, `play.start`,
`play.stop`, `play.pause`, `play.step`, `play.debug_crash`, the
animation commands (`anim.insert_keys`, `anim.play`, `anim.pose_mode`,
`anim.auto_key`, `anim.new_clip`, `anim.make_editable`) and panel toggles
(`view.viewport`, `view.outliner`, `view.inspector`, `view.zone_map`,
`view.zone_settings`, `view.build`, `view.console`, `view.play`,
`view.extensions`, `view.graph`, `view.shader_graph`, `view.animation`,
`view.dope_sheet`, `view.graph_editor`, `view.shape_keys`,
`view.timeline`, `view.anim_graphs`, `view.cameras`). Terrain, Assets,
Character and Rig Setup have no toggle command; open them from **View**
(or with `kly_editor_show_panel`).

## Troubleshooting

| You see | What to do |
| --- | --- |
| *"NAME" belongs to zone ... Entities from other zones are locked.* | Press **Make this zone active**, or double-click its cell on the Zone Map. |
| *Placement blocked at the ... face of ...'s placement limit* | Objects are saved in the active zone and must stay inside its placement limit. Make the neighbouring zone active to place further. |
| *Save failed (see the console)* | A file couldn't be written; the Console has the path (`project: cannot write ...`). |
| The viewport is empty after opening a project | Assets are still cooking (the Assets panel shows *N cooking*); they appear as they finish. |
| *Play could not start* | The Play panel has the reason. A stuck compiler: set `ZIG` to a 0.17.x `zig`. |
| *no engine include directory (set KLY_INCLUDE_DIR, or install the engine headers next to the editor)* in the Console | Run the editor from `zig-out/bin/`, or set `KLY_INCLUDE_DIR`. |
| A panel is gone | Open it from **View**, or **Tools > Reset Layout**. |

Rough edges are listed in [Known issues](reference/known-issues).

## Next

- [Make a new project](start/new-project): use these panels on a project of your own.
- [Worlds, zones and determinism](start/concepts): what active zones, tiers and edges mean.
- [Make a world of zones](worlds/zones): the Zone Map in depth.
- [Your first game module](gameplay/first-module): game code that runs in play mode.
