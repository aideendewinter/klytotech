---
title: Your first script
summary: Make a crate float up and down with a component script, written and built in the editor, and tune it in the Inspector.
time: 20 minutes
needs: Klytotech installed and the example project open (Install and run the example)
---

Gameplay in Klytotech is written as **component scripts**: one C file per
component, much like a `MonoBehaviour` in Unity or a script attached to a
node in Godot. You add a script to an entity in the Inspector, its fields
show up there for you to tune, and the editor builds and reloads it every
time you save.

In this guide you put a crate in the example's Entrance Hall and give it a
`Bobber` script that floats it up and down. Then you play it, tune it while
you watch, and see what happens when the code has a mistake in it.

:::shot gameplay-code-panel
The editor with the Bobber script open in the Code panel, the crate selected and its Bobber component in the Inspector with Height and Period fields and an Edit Script button
caption: A script in the Code panel, and its fields in the Inspector.
:::

## Put a crate in the hall

:::steps
### Open the example
On the welcome screen, click **Open the Example**. It opens your own copy of
*Jac's First Session* in the Entrance Hall.

### Drag a crate into the room
In the **Assets** panel, open the `kit` folder and drag `crate` onto the
floor in the **Viewport**. A new entity appears where you drop it, selected.

### Name it
At the top of the **Inspector**, type `bobbing crate` into the name field.

### Let it move
Click **Add Component** and choose **Dynamic**. A crate that never moves
is baked into the room when the game loads; **Dynamic** tells the engine
this one will move, so it is drawn wherever your script puts it.
:::

## Make the script

:::steps
### Add a new script
With the crate still selected, click **Add Component > New Script...**.
The menu stays open and turns into a name field. Type `Bobber` and press
Enter (or click **Create and Add**).

The editor writes `scripts/Bobber.c` from a template, opens it in the
**Code** panel and compiles it. A toast says *Script Bobber created:
compiling*. When the build is done, the `Bobber` component is added to the
crate.

:::shot gameplay-new-script
The Inspector's Add Component menu in New Script mode: the name Bobber typed, scripts/Bobber.c under it, and the Create and Add and Cancel buttons
caption: Add Component > New Script... names the script and the file it goes in.
:::

### Write the script
The template has a callback for every common event. Replace the whole file
with this:

:::snippet snippets/gameplay-bobber.c#script
:::

Three parts make a script:

- **The fields** (`BOBBER_FIELDS`): one `F(type, name, options)` line per
  value. These are your public variables: the Inspector shows them, the
  zone file keeps what you set, and saves store them. `KLY_RANGE` gives the
  Inspector a slider range, `KLY_UNITS` a unit label, and `KLY_HIDDEN`
  keeps `base_y` out of sight because the script fills it in itself.
- **`KLY_SCRIPT`** names the component and lists the callbacks it uses,
  here `on_start` and `on_update`. **`KLY_DEFAULTS`** sets the values a new
  `Bobber` starts with.
- **The callbacks**: `Bobber_on_start` runs once, before the first update
  (Unity's `Start`), and `Bobber_on_update` every tick (Unity's `Update`).
  `self` is this crate's `Bobber`: read and write its fields directly.
  `kly_transform(s)` is the crate's position, rotation and scale, and
  `s->time` the seconds since the game started.

### Save
Press **Ctrl+S**. The Code panel's header says *Building...*, then *Built:
hot reloaded*. The Inspector now shows the crate's **Bobber** with **Height**
`0.5` and **Period** `2`, and an **Edit Script** button that brings the
file back into the Code panel.
:::

## Play it

:::steps
### Press Play
Press **F5** (or **Play** on the toolbar). The game runs in the viewport and
the crate floats half a metre up and down every two seconds. Walk Jac over
with **W A S D** to look at it.

### Tune it
Select the crate and set **Height** to `1.5` and **Period** to `4` in the
Inspector: the running game takes each value at once, and the crate bobs
slower and bigger. Values you set in the Inspector are saved with the zone
when you press **Ctrl+S**, whether or not the game is running.

### Change the code while it runs
With the game still running, change `0.5f * wave` to `wave` in the Code
panel. Save. The
game keeps running, and the crate moves twice as far from the next frame,
without restarting. See [Hot reload](gameplay/hot-reload).
:::

## When the code has a mistake {#in-the-editor}

:::steps
### Break it
Delete the `;` at the end of the `self->base_y = ...` line and save.

### Read the problem
The Code panel's header says *Build failed: 1 error*. The line is marked
with a red squiggle and a dot in the margin; hover over it to read the
compiler's message. The **Problems** panel opens and lists it as
`scripts/Bobber.c:LINE: ...`; click it to jump to the line.

The last version that built stays loaded, so the editor and a running game
carry on as before.

:::shot gameplay-problems
The Problems panel listing a compile error in scripts/Bobber.c with its line, and the Code panel with the line marked
caption: A compile error in the Problems panel and in the Code panel.
:::

### Fix it
Put the `;` back and save. The header says *Built: hot reloaded* again.
:::

## Writing scripts in the Code panel

- **Ctrl+Space** completes `kly_` functions and, after `self->`, your
  fields. While you type a call, its parameters show above it; hover a name
  for its documentation, and **F12** opens its declaration.
- **Ctrl+F** finds, **Ctrl+H** replaces, **Ctrl+G** goes to a line, **Ctrl+/**
  comments out the selection.
- **Tools > Script API Docs** (or **API Docs** in the Code panel) opens the
  list of everything a script can call.
- To write code in another editor, click the gear in the Code panel and
  enter its command, such as `code -g {file}:{line}`. Saving there rebuilds
  the scripts just the same.

Scripts are listed at the top of **Add Component** (under *Scripts*) and as
tiles at the top of the **Assets** panel (double-click one to open it).
Every `.c` file in the project's `scripts/` folder is built together;
adding or deleting one rebuilds them.

To make a script without adding it to anything yet (one for the player, or
for entities a tile spawns), choose **File > New Script...**, or **New** in
the Code panel. The same dialog makes a header (`scripts/<name>.h`) for
types your scripts share; [Scripts and components](gameplay/components)
uses one.

## What just happened

A script is a component: data on an entity, plus code that runs for every
entity that has it. Put `Bobber` on ten crates and each gets its own
`height`, `period` and `base_y`, and the same `on_update` runs for each.

Everything the script remembers lives in its fields. That is what lets the
editor reload your code without losing the crate's state, and what lets a
save or a replay bring it back exactly. A `static` variable would be lost on
every reload: keep state in fields, and hide the ones designers shouldn't
touch with `KLY_HIDDEN`.

:::note
**Game modules: the advanced path.** Underneath, the `scripts/` folder is
built into one *game module*, a library the engine loads and reloads. You
can also write modules by hand, in `src/`, with your own ECS systems and
queries, through `kly/module.h`. Scripts cover most gameplay; the module
API is in [C API](reference/api).
:::

## Next

- [Components and systems](gameplay/components): fields, callbacks, finding
  other entities, triggers, spawning, and scripts that work together.
- [Hot reload](gameplay/hot-reload): change a script's fields while the game
  runs.
- [Saves](gameplay/saves) and [Deterministic replays](gameplay/replays):
  what your fields give you.
- [11. The gameplay module](walkthrough/gameplay): the example's own scripts.
- See the reference: [Code](editor-tools/code), [Problems and game modules](editor-tools/modules).
