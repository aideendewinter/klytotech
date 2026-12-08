---
title: Make a new project
summary: Create a project from a template, place a model, add the template's sample script to it, and play.
time: 20 minutes
needs: The editor installed (Install and run the example)
---

In this guide you start a game of your own: a small first-person scene
with a floor, a player and a few crates, ready to play. You'll place a
model from the starter content, make it spin with the template's sample
script, and walk around it in Play mode. At the end you have a project ready for the
[walkthrough](walkthrough/index) or your own ideas.

## Create the project

:::steps
### Go to the welcome screen
Start the editor. If a project opens, choose **File > Close Project**.

### Fill in New Project
- **Project name**: the name of your game and of its folder, for example
  `Lantern`. It can't contain `/`, `\` or `:`.
- **Location**: the folder your project goes in. It starts as your
  projects folder (`Documents/Klytotech Projects`); **Browse...** picks
  another.
- **Template**: pick **First Person**.
- **Starter content**: leave the packs ticked. They copy the example's
  architecture kit and some free (CC0) art into your project, and credit
  them in its `CREDITS.md`.

| Template | What you get |
| --- | --- |
| Empty | An empty world, *Main*, with one empty zone. |
| First Person | A solid floor, a player start with a first-person camera, three crates to push and a spinning box. |
| Third Person | The same with a visible player and a camera that follows behind. |

Every template also gets a sample script, `Spinner` (on the spinning
box), and a default input map (move with **W A S D**, jump with
**Space**). The First Person and Third Person templates play as soon as
they're made.

:::shot start-new-project
The welcome screen with New Project filled in: name Lantern, a location, First Person selected
caption: New Project on the welcome screen.
:::

### Press Create Project
The editor creates the project and opens it. You should see the toast
*Created project Lantern (First Person)*, and the toolbar's breadcrumb
reads *Lantern › Main › x+0000.y+0000.z+0000*: the start zone, named by its
location until you give it a name in **Zone Settings**.
:::

If a red line appears instead, it says what's wrong:

| Message | What to do |
| --- | --- |
| *Name and location are required* | Fill in both fields. |
| *The name can't contain '/'* | Pick a name without `/`, `\` or `:`. |
| *A project already exists at ...* | Open it with **Open Project**, or pick another name. |
| *Could not create the project at ...* | Pick a location you can write to. |

## Find your way around

Your project has one world, *Main*, and one zone in it, the start zone.
A zone is a piece of your game world that the engine loads and saves as
one: a room, a building, a stretch of landscape. It's the one you're
editing, so it's outlined in the viewport, with a dashed box showing how
far its contents may reach. ([Key ideas](start/concepts) has more on
zones and worlds.)

:::steps
### Look at the template's entities
The **Outliner** lists **Floor**, **Player** (with **Camera** under it),
**Crate 1** to **Crate 3** and **Spinner**. Click **Player**: its
**Player Start** in the **Inspector** says where the player appears and
faces, how fast it walks (**Move Speed**) and how high it jumps (**Jump
Height**). Click **Camera**: its **Camera Rig** is a first-person camera
with a 75 degree field of view.

### Frame them
With something selected, press **F**. The template draws its entities as
simple boxes: the floor, three crates in a row and the small Spinner box
beyond the player start. The player start is the tall orange box: the
player's feet go where its bottom is.

### Look at the Zone Map
The **Zone Map** shows your zone with empty cells around it. Double-click
an empty cell to edit there; it becomes a zone the moment you put
something in it.
:::

:::shot start-template
The editor on a new First Person project: the floor, player and crates as plain boxes, Player selected in the Outliner
caption: A new First Person project, with Player selected.
:::

## Place a model

:::steps
### Open the kit
In the **Assets** panel, open the `kit` folder (from the starter
content). Thumbnails appear as each model is prepared for the engine.
If you unticked the starter content, add it now with **File > Add Starter
Content...**.

### Drag the crate onto the floor
Drag **crate** from the Assets panel onto the floor in the viewport. You
should see a textured crate on the floor, selected, and a new *crate*
entity in the Outliner.

### Move it
Press **W** for the Move gizmo and drag an arrow. Turn on **Grid
snapping** in the viewport's top-left buttons to move in whole metres. If
you drag it past the dashed box it stops: everything in a zone stays
within that box.

### Undo and redo
Press **Ctrl+Z**: the move is undone. **Ctrl+Y** redoes it.
:::

**Ctrl+N** (**Edit > Create Entity**) makes an empty entity in front of
the camera, and **Add Component** in the Inspector gives it whatever it
needs: a light, a collider, a model, or one of your scripts.

The Inspector shows components and fields by readable names (**Rigid
Body**, **Half Extents**). Hover over one to see the name the code uses
(`KlyRigidBody`, `half_extents`).

## Make it spin

The template wrote a sample script, `Spinner`, that turns its entity and
bobs it up and down. The **Spinner** box already has it; now give it to
your crate too.

:::steps
### Add the script
With the crate selected, press **Add Component** in the Inspector. Your
scripts come first, under *Scripts*: choose **Spinner**.

### Change its values
The Inspector shows Spinner's fields: **Degrees Per Second** (90) and
**Bob Height** (0.25 m). Set **Degrees Per Second** to `180`.

### Look at the code
Press **Edit Script** on Spinner's header. The **Code** panel opens
`scripts/Spinner.c`. You don't need to change anything now; [Your first
script](gameplay/first-module) explains every line.
:::

## Save and play

:::steps
### Save
Press **Ctrl+S**. You should see the toast *Saved Lantern*. The editor
doesn't save on its own, but it asks before closing with unsaved work.

### Play
Press **F5**. The **Play** panel shows *Preparing* (saving and building
your scripts), *Starting*, then *Running*, and the game appears in the
viewport. You stand at the player start, looking the way it faces. Move
the mouse over the game, then walk with **W A S D**, look around with the
mouse and jump with **Space**. Walk into one of the template's crates
to push it. Your crate and the Spinner box spin and bob.

### Change something while it runs
In the Code panel, change `2.0f` in the `sinf` line to `6.0f` and press
**Ctrl+S**. The script rebuilds and reloads while the game keeps running:
the boxes bob faster, and keep their places and their values.

### Stop
Press **Shift+F5**. Your scene is exactly as you left it.
:::

## Change how the player plays

The game spawns its player at **Player** and sets up its view from
**Camera**, so their fields change the game:

- Move or turn **Player** to change where the player starts and which way
  it faces. Its **Move Speed** and **Jump Height** set how it walks and
  jumps.
- On **Camera**, change the **Camera Rig**'s **FOV**, or set its
  **Mode** to **ThirdPerson** and **Distance** to `3.5` for a camera that
  follows behind. Then give the player a body to look at: on **Player**,
  set the Player Start's **Model** to `shapes/player.gltf` (the Third
  Person template starts with it).

Press **F5** again to try each change. The [walkthrough](walkthrough/index)
shows a player set up by a script instead, with its own controls.

## Troubleshooting

| You see | What to do |
| --- | --- |
| No `kit` folder in Assets | The starter content wasn't added: **File > Add Starter Content...**. |
| The crate is grey | It's still being prepared; give it a moment. |
| *Placement blocked at the ... face of ...* | Move it back inside the dashed box, or make the neighbouring zone active. |
| Spinner isn't under *Scripts* in Add Component | The scripts are still building, or didn't build: the **Problems** panel says which. |
| You fall through the floor in Play | Something you placed under the player start has no collider. Floors need a **Collider** and a static **Rigid Body**, like the template's **Floor**. |

## Next

- [Key ideas](start/concepts): zones, worlds and replays, in a few minutes.
- [Your first script](gameplay/first-module): write a script of your own.
- [Make a world of zones](worlds/zones): grow your world zone by zone.
- [The full walkthrough](walkthrough/index): build the whole example, step by step.
- See the reference: [Welcome screen and projects](editor/welcome).
