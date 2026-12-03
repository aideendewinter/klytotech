---
title: 1. The project
summary: Create the project in the editor, give the Main world the example's grid, make and name its three zones, add the input map, and set up Git so nothing the editor drops goes unnoticed.
time: 30 minutes
needs: The engine built (zig build), Git
---

In this chapter you create the project that the rest of the walkthrough
fills in. By the end you will have a project called "Jac's First Session"
with one world, `Main`, cut into 32 by 16 by 32 metre cells, three zones
named Entrance Hall, Gallery and Library, an input map for walking, and a
Git repository that records every step.

This is steps 1 to 3 of the user story in the design document: Jac opens
Klytotech, creates a project and renames its first zone.

## Make the project

:::steps
### Start the editor
Run the editor without a project:

```sh
zig-out/bin/klyto-editor
```

You should see the welcome screen: **Recent projects** on the left (empty
the first time: "No recent projects yet."), **Open Project** and **New
Project** on the right.

### Fill in New Project
Under **New Project**, type `jac` as the **Project name** and a folder you
keep projects in (for example `~/projects`) as the **Location**. Pick the
**Empty** template. The line under the templates should read "World Main
with one empty zone."

The project's folder is the name inside the location: `~/projects/jac`.
Keep the name short and plain, because it becomes a folder name; you will
give the project its real title in a moment.

### Create it
Click **Create Project**. The welcome screen closes, a toast says "Created
project jac (Empty)", and the editor opens on the new project. The
toolbar's breadcrumb reads `jac`, `Main`, then the active zone:
"Unnamed zone (x+0000.y+0000.z+0000)".

### Name the first zone
Open the **Zone Settings** panel (**View > Zone Settings** if it is
closed). It shows the zone's location ID, `x+0000.y+0000.z+0000`, and a
**Display name** field. Type `Entrance Hall` into **Display name** and press
Enter.

The breadcrumb now ends in "Entrance Hall (x+0000.y+0000.z+0000)", and the
panel says "Unsaved changes".

:::shot walkthrough-zone-settings
The Zone Settings panel for the Entrance Hall: Display name "Entrance Hall", Location ID x+0000.y+0000.z+0000, its one cell, the six overlap fields and the Notes box, with the toolbar breadcrumb above
caption: Zone Settings: the display name is for people, the location ID for links and saves.
:::

### Save
Press `Ctrl+S` (**File > Save**). A toast says "Saved jac".

### Close the editor
Choose **File > Quit** (`Ctrl+Q`). The next step edits a file the editor
has open, and the editor would write its own copy back over your edit.
:::

### What just happened

The editor scaffolded a project: a `project.kproj`, the `Main` world with
one zone at cell (0, 0, 0), and empty folders for what comes later.

```text
jac/
  project.kproj
  worlds/Main/Main.kworld
  assets/  tilesets/  ui/  shaders/  behaviors/  fx/
  .klyto/              editor layout and caches (not source)
```

A zone has two names. Its **location ID**, `x+0000.y+0000.z+0000`, is the
cell it sits in, never changes, and is what links, portals and saves refer
to; its fully qualified form names the world too:
`w:Main/x+0000.y+0000.z+0000`. Its **display name** is only for people.
Renaming the zone changed one property in `Main.kworld` and nothing else.

## Give Main the example's grid

A new world gets 128 by 64 by 128 metre cells with 16 m of overlap. The
example's interior uses smaller cells, 32 by 16 by 32 m, so that each room
streams on its own. The editor has no field for a world's cell size yet,
so set it in the world file.

:::steps
### Open the world file
Open `worlds/Main/Main.kworld` in a text editor. It looks like this:

```kdl
world "Main" name="Main" seed=0
cell-size 128 64 128
overlap 16.0
hlod-levels 4
zone "x+0000.y+0000.z+0000" name="Entrance Hall" {
    cell 0 0 0
}
```

### Change the cells, the overlap and the seed
Make the first three lines match the example:

```kdl
world "Main" name="Main" seed=1
cell-size 32 16 32
overlap 4.0
hlod-levels 4
```

`cell-size` takes three powers of two in metres (x, y, z). `overlap` is
how far, in metres, a zone's content may reach past its cell before the
neighbour has to be loaded too; it can be at most half the smallest side
(here 8 m). The `seed` feeds everything seeded in the world (tile solves,
generators, HLOD bakes), and the example uses 1.

### Give the project its title
Open `project.kproj` and change the first line from `project "jac"` to:

```kdl
project "Jac's First Session" version="0.1.0"
```

The folder stays `jac`; the title is what the editor's breadcrumb and the
recent-projects list show.
:::

## Add the Gallery and Library zones

:::steps
### Reopen the project
```sh
zig-out/bin/klyto-editor --project ~/projects/jac
```

The breadcrumb reads "Jac's First Session", `Main`, "Entrance Hall
(x+0000.y+0000.z+0000)". The viewport outlines the zone's 32 m cell.

### Go to the next cell east
In the **Zone Map** panel, double-click the cell to the right of the
Entrance Hall (cell x 1, z 0). It becomes the active cell. Zone Settings
says "Empty cell (no zone yet). Edit anything here to create it." and
offers a **Create zone** button.

### Create and name the Gallery
Click **Create zone**. The panel now shows the new zone's location ID,
`x+0001.y+0000.z+0000`, and its **Display name** field. Type `Gallery` and
press Enter.

### Do the same for the Library
Double-click the next cell east (x 2, z 0), click **Create zone** and name
it `Library`.

### Save and quit
`Ctrl+S`, then `Ctrl+Q`.
:::

`Main.kworld` now lists three zones, as the example's does:

```kdl
zone "x+0000.y+0000.z+0000" name="Entrance Hall" {
    cell 0 0 0
}
zone "x+0001.y+0000.z+0000" name="Gallery" {
    cell 1 0 0
}
zone "x+0002.y+0000.z+0000" name="Library" {
    cell 2 0 0
}
```

You could also have typed these nodes into the file yourself: a zone node
names its location ID, its display name and the cells it covers.

## Add the input map

The runtime reads the player's controls from `input.kdl` in the project
folder (with no file it uses a built-in map). The editor has no input
editor, so create the file by hand, with the same actions as the example:

```kdl
action "move_x" kind="axis" {
    key "D"
    key "A" scale=-1.0
    gamepad-axis "left_x" deadzone=0.2
}
action "move_z" kind="axis" {
    key "S"
    key "W" scale=-1.0
    gamepad-axis "left_y" deadzone=0.2
}
action "move_y" kind="axis" {
    key "E"
    key "Q" scale=-1.0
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

An axis action adds up its bindings, each scaled: `W` gives `move_z` -1
(forward), `S` +1. `look_x` isn't clamped to -1..1, because the mouse moves
by more than one unit a frame; the player's camera reads it in chapter 8.

## Put the project under Git

:::steps
### Ignore what isn't source
Create `.gitignore` in the project folder, the same as the example's:

```text
.klyto/
settings.user
assets/thirdparty/
```

`.klyto/` holds the editor layout, cooked assets and built game modules,
all of which are made again from the source files.

### Commit
```sh
cd ~/projects/jac
git init
git add -A
git commit -m "Chapter 1: the project"
```
:::

## What the editor keeps {#what-the-editor-keeps}

Read this before chapter 2: it decides how you work for the rest of the
walkthrough.

When the editor opens a zone it reads every component of every entity into
its own ECS, and when it saves it writes the zone back from that ECS. A
component type the editor doesn't know is skipped on load, with a warning
in the **Console**:

```text
worlds/Main/zones/x+0000.y+0000.z+0000.kzone:42: skipping unknown component "JacGreeter"
```

and is then missing from the file the editor writes. Two kinds of
component are affected:

- **Your game module's components** (`JacGreeter`, `JacDoor`,
  `JacDeathZone` in this project). The editor doesn't load game modules;
  only the player and the editor's play sessions do.
- **Runtime components the editor doesn't register.** The editor registers
  the runtime's physics, mesh, camera, animation, timeline, character and
  save components (`ed_register_types` in `engine/editor/ed_project.c`),
  but not `KlyLight`, `KlyPortal` or `KlyPortalTraveller`, which this
  project's lamps, portals and cameras use.

**File > Save** writes every zone the editor has fully loaded (the active
zone and its neighbours), not only the ones you changed, and starting a
play session from the editor sends the zones as the editor holds them.
So from chapter 2 on, follow this routine:

1. Make your editor changes, save, and quit the editor before you edit a
   zone file by hand.
2. After every save in the editor, run `git diff --stat` and look at any
   zone file that changed. If lines you wrote by hand are gone, take them
   back with `git checkout -p -- worlds/` (answer `y` to the hunks that
   removed them, `n` to your editor changes), or paste them in again.
3. Commit at the end of each chapter.
4. Check your work with `klyto-player`, which reads the zone files from
   disk with every component, rather than with the editor's **Play**.

Other files are safe: `links.klinks` and the nodes of a `.kworld` the
editor doesn't use (environment, terrain settings, tileset) are kept as
they are, and so are zone sections it doesn't handle. See
[Known issues](reference/known-issues) for the state of this.

## Check your work

You should now have:

- `project.kproj` starting with `project "Jac's First Session"`, listing
  `world "Main"` and `start "w:Main/x+0000.y+0000.z+0000"`;
- `worlds/Main/Main.kworld` with `cell-size 32 16 32`, `overlap 4.0` and
  three zones;
- `input.kdl` and `.gitignore`, and one commit.

Open the project again with `klyto-editor --project ~/projects/jac`: the
Zone Map shows three zones in a row, and the breadcrumb's world menu
(click `Main`) lists one world. Then run the player headless for one second
of simulation (60 ticks):

```sh
zig-out/bin/klyto-player ~/projects/jac --headless --ticks 60
```

It should finish without errors: the project loads, the player is spawned
in the start zone and the empty world ticks.

Compare with `examples/jac/project.kproj` and
`examples/jac/worlds/Main/Main.kworld`. The example's world file also has
a `tileset` node and an `environment` node; you add those in chapter 2.

## Troubleshooting

- **"Name and location are required"** or **"The name can't contain '/'"**
  under Create Project: the project name becomes a folder, so it can't be
  empty or contain `/`, `\` or `:`.
- **"A project already exists at ..."**: the location already has a folder
  of that name with a `project.kproj` in it. Pick another name, or open it
  with **Open Project**.
- **"Could not open ...: .../Main.kworld:2: cell-size needs three powers of
  two (metres)"** when opening: a cell side isn't a power of two.
- **"overlap is more than half the smallest cell side"**: with 32 by 16 by
  32 m cells the overlap can be at most 8 m.
- **"world key must be \"Main\""**: the first argument of the `world` node
  must match the world's key in `project.kproj` and the file's name.
- **"Tiles are edited in the active zone only"** (later, in the Build
  panel): you are in a different zone than you think. The breadcrumb always
  shows the active zone.

## Next

- [2. Rooms from a tileset](walkthrough/rooms)
- [Make a new project](start/new-project), the same steps without the walkthrough
- [Make a world of zones](worlds/zones), for zones with several cells, overlap per face and zone links
