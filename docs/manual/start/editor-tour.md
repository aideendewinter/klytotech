---
title: A tour of the editor
summary: What every panel of the editor is for, where to find it, and the handful of controls you'll use all the time.
time: 20 minutes
needs: The editor installed and the example open (Install and run the example)
---

This page walks through the editor with the example project open. Keep it
open beside the editor and try things as you read. If you've used Unity or
Godot, most of it will feel familiar: there is a 3D viewport, a scene tree,
an inspector, an asset browser and a console. What's new is the **Zone
Map** and the panels around it, because a Klytotech game is made of
[zones and worlds](start/concepts).

Every panel is in the **View** menu. Panels dock like in Unity: drag a tab
to move it, drop it on another panel to make tabs, or drag it out to float
it. If you lose one, **View** opens it again, and **Tools > Reset Layout**
puts everything back where it started.

## The welcome screen

When no project is open, the editor shows the welcome screen:

- **Recent projects**: click a card to open that project.
- **Open Project**: type a project folder, or press **Browse...**, then
  **Open Project**.
- **Open the Example**: opens your own copy of *Jac's First Session*.
- **New Project**: a name, a location, a template and the starter content
  to copy in, then **Create Project** (see [Make a new
  project](start/new-project)).
- **About Klytotech**: the version, the licence and the credits.

:::shot start-welcome
The welcome screen: recent projects on the left, Open Project, Open the Example and New Project on the right
caption: The welcome screen.
:::

**File > Close Project** brings you back here.

## Around the panels

**The menu bar.** **File** has New Project, Open Project, Open Recent,
Save (**Ctrl+S**), Save All (**Ctrl+Shift+S**), Import Assets, Add Starter
Content, Project Settings, Build Game, New World, New Script and Quit. **Edit** has
Undo (**Ctrl+Z**), Redo (**Ctrl+Y**), Delete, Create Entity (**Ctrl+N**),
Focus Selection (**F**) and the portal commands. **View** lists every
panel. **Play** runs the game, and records and replays it. **Tools** has the gizmos, the animation
commands, Toggle Light / Dark, Reset Layout and **Script API Docs**.
**Help** has About Klytotech.

**The toolbar.** On the left is the breadcrumb, *Project › World › Zone*,
which always names the zone you're editing. Click the project for Save All
and Close Project, the world to switch worlds or open **World Settings**
and **Environment**, and the zone to jump to another zone of this world.
On the right are Undo, Redo, the Move, Rotate and Scale gizmos, and Play
and Stop.

**The status bar** shows the active zone, how many zones are loaded, and
the frame time.

**Undo** covers almost everything: moving and editing entities, adding
and removing components, tiles, terrain strokes, foliage, zone and world
settings, the input map, materials, timelines and animation keys. A whole
drag is one step.

**Save** (**Ctrl+S**) saves what the focused panel edits (the script in
the Code panel, or the scene); **Save All** saves everything. Closing the
editor with unsaved work asks first.

## Building your scene

### Viewport

The 3D view, like Unity's Scene view.

- **Look and fly**: hold the right mouse button and move the mouse; while
  holding it, **W A S D** fly, **E** and **Q** go up and down, **Shift**
  is faster. Middle-drag pans, the wheel moves forward and back. **F**
  frames the selection.
- **Select** by clicking. **W**, **E** and **R** switch between the Move,
  Rotate and Scale gizmos.
- **Snapping**: the buttons at the top left of the viewport turn on
  **Grid snapping** and **Rotation snapping** (with their step), snapping
  to vertices, edges, faces or pivots of other objects, **Align to
  surface**, and **Sky preview** (the world's sky behind the scene).
- **Lit like the game**: the viewport is lit by the world's environment
  (sky, fog, exposure and colour grade) and by the lamps in the scene. The
  **Environment** panel turns the lamps off for the viewport.
- **Drag a model** from the Assets panel into the viewport to place it;
  drop a material onto a mesh to assign it.

The zone you're editing is outlined in the accent colour. Things you
place belong to it and have to stay inside its dashed outline; other
zones' objects are visible but locked (click one and the editor offers
**Make this zone active**).

### Outliner

The active zone's entities as a tree, like Unity's Hierarchy. Click to
select, right-click for **Create child** and **Delete**; the **Entity**
button adds an empty entity in front of the camera. Entities of the
neighbouring zones are listed below, locked.

### Inspector

The selected entity's name and components, like Unity's Inspector.
Numbers drag, colours open a picker, and references to assets or other
entities have a picker you click and then point at the thing you want.

Components and fields show by readable names: **Rigid Body**, **Half
Extents**, your script `JacDoor` as **Jac Door**. Hover over one to see
the name your code uses (`KlyRigidBody`, `half_extents`).

- **Add Component** lists your project's scripts first, then the
  engine's components. **New Script...** at the top asks for a name,
  writes a new script and adds it (see [Your first
  script](gameplay/first-module)). A new **Rigid Body** falls with gravity
  and may sleep when it comes to rest.
- A script's header has **Edit Script**, which opens it in the Code panel.
- Each component's menu has **Remove component** and **Reset to
  defaults**.
- The key icon beside a field adds an animation key for it.

### Assets

Your project's `assets/` folder, like Unity's Project window: folders,
thumbnails, a search box and a type filter. Your scripts, UI layouts
(`ui/`) and tilesets (`tilesets/`) are the tiles at the top. Select a
tile to see its details, with **Rename / Move** (its references keep
working), **Reimport** and **Open**. Double-click a file to open it in its
editor: a script in **Code**, a material in **Material**, a shader or
animation graph in **Graph**, a UI layout or style in **UI Layout**, an
effect in **Effects**, a spline in **Splines**, a timeline in
**Timeline**, a tileset in **Tileset**, a character in **Character**.
Double-clicking a model tells you to drag it into the viewport. **New
Script** makes a script or a header. Files you save from other programs,
such as Blender, show up on their own. **File > Import Assets...** copies
files in.

:::shot start-assets
The Assets panel on assets/kit with the crate model selected and its details below
caption: The Assets panel.
:::

## Zones and worlds

### Zone Map

A map of the active world, seen from above. Each square is a cell;
coloured cells are zones. The zone you're editing is outlined.

- **Double-click** a cell to edit that zone. An empty cell becomes a zone
  the first time you put something in it.
- **Click the edge** between two zones to choose what one loads of the
  other: everything, only a distant view, or nothing.
- **Add link** connects two zones that aren't side by side, even in other
  worlds.

### Zone Settings

The active zone's name, notes, its size in cells and how far its contents
may reach past its edges. An empty cell has **Create zone**.

:::shot start-zone-map
The Zone Map on the Outdoors world with the Meadow active, and Zone Settings below it
caption: The Outdoors world on the Zone Map: nine zones, the Meadow active.
:::

### Project Settings and World Settings

**File > Project Settings...** holds the game's **Title** and
**Version**, the **Start zone** (with **Use active zone** and **Play from
here**), the **Player character**, which content the character creator
allows, the project's **Worlds** (with **New World...**), and **World
pairs** for worlds you shift between.

**World Settings** (from the world in the breadcrumb, or a world's
**Settings** button) holds one world's name, seed, cell size, overlap,
distant-view levels and tileset.

:::shot start-settings
The Project Settings panel on the example: title, version, start zone, player character, three worlds and the Main and Spirit pair
caption: Project Settings on the example.
:::

### Environment

The active world's sky, sun, clouds, fog, exposure and colour grade. The
viewport follows every change as you drag, and so does a running game.
**Light the viewport with the scene's lights** turns the lamps' light in
the viewport on and off. See [Sky, time of day and grading](look/sky).

### Links

Every portal link and zone link in the project, in one list. Portals are
doorways you see and walk through into another place; see [Link worlds
with a portal](worlds/portals).

### Effects

The transition a world shift plays (a crossfade, a dissolve, a radial
wipe or heat haze), its timing curves and each world's tint and post
effects, with a live preview in the viewport. See [Author a world
shift](worlds/shifts).

## Level-building tools

### Build and Tileset

**Build** paints rooms from a tileset: pick **Paint**, **Room** or
**Line**, drag on the grid in the viewport, and the editor picks the right
wall, corner and door pieces. **Place** puts an exact tile, **Pin** keeps
a tile from changing and **Reroll** tries another variation. **Tileset**
edits the tiles and their rules. See [Build rooms with the tile
tools](worlds/rooms).

### Terrain and Foliage

**Terrain** sculpts and paints landscape: **Raise**, **Lower**,
**Smooth**, **Flatten**, **Ramp**, **Noise**, **Erode**, **Paint** and
**Hole**, with a brush **Size**, **Strength** and **Falloff**.
**Foliage** sets up the plants a world scatters, **Scatter foliage**
spreads them, and its brush plants or erases them one by one. See [Sculpt
and paint terrain](worlds/terrain) and [Scatter foliage](worlds/foliage).

:::shot start-terrain
The Terrain panel with the Raise tool selected and the brush ring over the Meadow
caption: The Terrain panel on the Outdoors world.
:::

## Look and feel

| Panel | What it's for |
| --- | --- |
| **Material** | A material's colours, textures and values, with a preview; **New material** makes one. See [Shader-graph materials](look/shader-graphs). |
| **Shader Graph** and **Graph** | Shader graphs, edited as nodes in the Graph panel, with live previews. |
| **Character** | The character creator for the selected entity. See [The character creator](look/characters). |
| **UI Layout** and **UI Preview** | Your game's menus and HUD: widgets, styles and data bindings, with a live preview. See [A HUD with kgui](look/hud). |

:::shot start-character
The Character panel open on a new entity with a character, beside the viewport showing it
caption: The Character panel and its preview.
:::

:::shot shader-graph
The Shader Graph and Graph panels on materials/portal_glow.kgraph with node previews
caption: The portal's glow material in the Graph panel.
:::

## Animation and cutscenes

| Panel | What it's for |
| --- | --- |
| **Animation** | The selected character's clips: play, scrub, pose and key. |
| **Dope Sheet** and **Graph Editor** | Keys over time, and their curves. |
| **Shape Keys** | Face and body shapes, as keyable sliders. |
| **Anim Graphs** | State machines and blend trees that drive a character. See [Animation graphs](look/anim-graphs). |
| **Timeline** | Cutscenes: tracks, clips, camera cuts and signals. See [Cutscenes and cameras](look/cutscenes). |
| **Cameras** | Every camera in the scene: look through one, or show their gizmos. |
| **Splines** | Paths for dolly cameras and things that follow a path, edited in the viewport. |
| **Rig Setup** | Constraints and drivers on a rig. |

**Tools** has **Insert Keyframes** (**I**), **Play / Pause Animation**
(**Alt+A**), **Pose Mode**, **Auto-Key**, **New Animation Clip**, **New
Timeline**, **New Spline** and **New Animation Graph**.

:::shot start-animation
The Animation and Dope Sheet panels with the greeter selected, its idle clip shown at frame 15
caption: The greeter's idle clip in the Animation panel and the Dope Sheet.
:::

:::shot timeline
The Timeline panel on the intro cutscene, the viewport looking through the shot camera
caption: The intro cutscene in the Timeline panel.
:::

## Code and input

### Code

The built-in code editor for your scripts, with tabs, completion of
script functions and of your component's fields, documentation on hover,
find and replace, and **API Docs**. **New** (like **File > New
Script...**) makes a script that isn't attached to anything yet, or a
header (`scripts/<name>.h`) for code your scripts share. Saving a script rebuilds it and
reloads it, even while the game is playing. Prefer your own editor? The
gear button takes the command that opens it. See [Your first
script](gameplay/first-module).

### Problems

Errors and warnings from your scripts (and from **Build Game**). Click one
to open the file at that line. **Rebuild** builds the scripts again.

:::shot start-code
The Code panel on scripts/Spinner.c in a new project, with the Problems panel below saying every script built
caption: A script in the Code panel, and the Problems panel.
:::

### Input Map

Your game's actions (`move_x`, `jump`, ...) and the keys, mouse and
gamepad inputs bound to them, like Unity's Input Actions. **Capture**
takes the next key or button you press. Scripts read actions by name.

## Playing and shipping

### Play

**Play** (**F5**) runs your game in the viewport; **Stop** is
**Shift+F5**, **Pause / Resume** **F6** and **Step** (one tick) **F7**.
The Play panel shows what the game is doing (*Preparing*, *Starting*,
*Running*), a profiler line, and the selected entity's position as the
game sees it. **Record** plays and records the session; **Replay** plays
the last recording again and checks every tick against it, then says
*Replay verified* or where the two first differ (see [Deterministic
replays](gameplay/replays)).

While the game runs you can keep editing. Changes to the selected
entity (its components' fields in the Inspector or with the gizmos, a
component added with **Add Component** or removed) and to the
**Environment** reach the running game at once, without saving. They are
ordinary edits: they stay in the editor when you stop, and **Undo** takes
them back (in the game too). Other changes, such as new entities, take
effect the next time you press Play.

The game runs as a separate program, so stopping it never changes your
scene, and a crash in your code only ends the game: the Play panel shows
*Play session crashed*, what happened, and **Restart**.

### Console

Messages from the editor and from your game (`kly_print` in a script),
coloured by level, with **Clear**.

### Build Game

**File > Build Game...** makes the folder you give to players: pick the
**Target** (Windows or Linux), the **Configuration**, the **Output
folder**, and **Zip** if you want a zip too, then **Build**. See [Package
your game](ship/package).

### Extensions

The editor plugins that are loaded. See [Editor
extensions](gameplay/extensions).

## Themes

**Tools > Toggle Light / Dark** switches between the dark and the light
theme; the editor remembers your choice.

## Troubleshooting

| You see | What to do |
| --- | --- |
| *"NAME" belongs to zone ... Entities from other zones are locked.* | Press **Make this zone active**, or double-click its cell on the Zone Map. |
| *Placement blocked at the ... face of ...* | Things you place must stay inside the active zone's dashed outline. Make the neighbouring zone active to build further. |
| The viewport is empty after opening a project | The art is still being prepared: the Assets panel counts what's left, and things appear as they finish. |
| *Play could not start* | The Play panel says why. Script errors are in the **Problems** panel. |
| A panel is gone | Open it from **View**, or use **Tools > Reset Layout**. |

More rough edges are in [Known issues](reference/known-issues).

## Next

- [Make a new project](start/new-project): use these panels on a game of your own.
- [Key ideas](start/concepts): zones, worlds and replays.
- [Make a world of zones](worlds/zones): the Zone Map in depth.
- [Your first script](gameplay/first-module): gameplay code that runs when you press Play.
