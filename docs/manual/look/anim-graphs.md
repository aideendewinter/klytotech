---
title: Animation graphs
summary: Build state machines and blend trees in the editor's Graph panel, preview them live, and drive them from a component script.
time: 40 minutes
needs: The example project (examples/jac) open in the editor
---

An animation graph decides which clips a rigged model plays and how it
blends between them: idle until the player comes close, then wave; ring
when the player presses a button. It is Klytotech's version of Unity's
Animator Controller or Godot's AnimationTree. Scripts don't play clips
themselves; they set the graph's **parameters** (`near`, `speed`,
`ring`), and the graph does the rest.

In this guide you'll open the greeter's graph from the example and drive
its preview by hand, then build a graph of your own from scratch for a
bell, and write the short script that rings it.

:::shot look-anim-graphs-greeter
The Graph panel showing the greeter's animation graph with the wave state, its transition and the blend tree glowing; the Anim Graphs panel beside it with the preview on, near ticked and distance at 4
caption: The greeter's graph previewed live: the active state, transition and clips are highlighted.
:::

## How the pieces fit

An animated entity has three components:

| Component | What it does |
| --- | --- |
| **Anim Rig** | the skeleton |
| **Skinned Mesh** | the mesh, bent by the skeleton |
| **Animator** | plays an animation graph (**Graph**), at a **Speed**, while **Playing** is ticked; it also holds the graph's parameter values. **Root Motion** picks which of the clips' root movement moves the entity: **None**, **Horizontal**, **Vertical**, **Turn**, combinations of them, or **All** |

You rarely add them by hand. Dragging a rigged model from the **Assets**
panel onto the viewport adds the rig and the skinned mesh, and something
to drive them: an **Animator** when the project has a graph for the
model, else a clip player (**Anim Player**) looping the model's first
animation. **New Animation Graph** swaps a clip player for an animator
(see [Import from Blender](look/blender)). The greeter in the Entrance Hall has
them, plus the example's `JacGreeter` script, which sets the parameters.

The graph is an asset of its own (`.kgraph`, under `assets/`). Many
entities can share one graph; each animator keeps its own parameter
values and current state.

## Part 1: preview the greeter's graph

:::steps
### Select the greeter
In the **Outliner**, select `greeter`. The **Inspector** shows its
components, **Animator** among them, with **Graph** set to
`anim/greeter.kgraph`.

### Open the Anim Graphs panel
Choose **View > Anim Graphs**. At the top are a name box and the **New
Animation Graph** button; below, under *Animation graphs*, every
animation graph in the project with an **Edit** button. Shader graphs,
which are `.kgraph` files too, aren't listed (see
[Shader-graph materials](look/shader-graphs)).

### Open the graph
Click **Edit** next to `anim/greeter.kgraph`. The **Graph** panel opens
with the graph on its canvas, and the Anim Graphs panel shows a
**Compile** button.

On the canvas, middle-drag pans and the mouse wheel zooms. A node with a
name shows it as its title, with its kind dimmed beside it: `idle`
*State*, `near` *Parameter*. Click a node to select it; its settings show
in the **Inspector**.

### Compile it
Click **Compile**. The status line reads *Compiled into graph ...*: the
editor now plays this version of the graph in its preview.

### Turn on the preview
Under **Preview**, tick **Drive the preview with the graph**. The panel
lists the graph's parameters (`near` as a checkbox, `distance` as a
number), a line for the layer saying which state it's in
(`Base: idle  t=...`), and a button per state with a **fade** button
beside it.

The preview runs on a private copy of the greeter, so nothing you do here
changes the scene.

### Play it
Open **View > Animation** and press its play button (or choose **Tools >
Play / Pause Animation**, Alt+A). The greeter breathes: the `idle` state
loops a gentle sway. In the Graph panel the active state and clip glow,
and parameter values and blend weights show on their nodes.

### Make the greeter wave
Tick `near`. The layer line reads `Base: idle -> wave (..%)` for 0.3
seconds, then `Base: wave`: the transition from `idle` to `wave` checks
`near`, so it fires and cross-fades.

Now change `distance` between 2 and 6. Below 2 the greeter plays its full
wave, above 6 a small one, and in between a blend of the two.

### Let it go back
Untick `near`. The greeter finishes most of its wave before it returns to
idle: the way back waits until the wave is 90% through.

Click a state's button to jump straight to it, or its **fade** button to
cross-fade to it over 0.3 seconds.
:::

### Reading the graph

The greeter's graph, node by node:

- Two **Parameter** nodes: `near` (a bool) and `distance` (a float).
  Scripts set them by name.
- A **Layer** node, `Base`. Its **states** pin links to the **parent**
  pin of every state in the layer.
- Two **State** nodes, `idle` (the default state) and `wave`. Each
  state's **motion** pin takes what it plays.
- `idle` plays a **Clip**. `wave` plays a **Blend Tree 1D** on
  `distance`, which mixes two clips (its **child0** and **child1** pins).
- Two **Transition** nodes. A transition sits between the **exit** pin of
  the state it leaves and the **enter** pin of the state it goes to.

## Part 2: build a graph for a bell

Now make a graph from scratch: a bell that idles, sways while the player
is near, and rings when the player presses Jump beside it. You need a
rigged bell model with three actions, `bell_idle`, `bell_sway` and
`bell_ring` (see [Import from Blender](look/blender)).

:::steps
### Place the bell
Drag the bell model from the **Assets** panel onto the viewport. The new
entity, `bell`, is selected, with a clip player (**Anim Player**) looping
its first animation.

### Create the graph
With the bell selected, click **New Animation Graph** in the Anim Graphs
panel (or choose **Tools > New Animation Graph**). The panel says
*Created anim/bell.kgraph for bell*: the graph is named after the
selection (type another name in the box first to choose one) and opened
in the Graph panel. The bell plays it from now on: its clip player makes
way for an **Animator** with the new graph (one undo step). An entity
that already has an animator gets the new graph in place of its old one.

### Add the parameters
Right-click an empty part of the canvas (or press Space), type
`Parameter` and pick it. Select the new node; in the Inspector set
**Name** to `near` and pick `bool` in the **Type** list. The node's title
on the canvas turns to `near`. Add a second Parameter with **Name** `ring`
and **Type** `trigger`.

A trigger is a one-shot bool: it stays set until a transition that checks
it fires, then clears itself.

### Add the layer and the states
Add a **Layer** node and name it `Base`. Add three **State** nodes named
`idle`, `sway` and `ring`, and tick **Is Default** on `idle`. Drag from
the Layer's **states** pin to each state's **parent** pin.

### Give each state a clip
Add three **Clip** nodes. Set their **Clip** to `bell_idle`, `bell_sway`
and `bell_ring` (the list shows the project's clips by name). Tick
**Loop** on the first two and leave it off on `bell_ring`. Link each
Clip's **motion** pin to its state's **motion** pin.

### Sway while the player is near
Add a **Transition**. Link `idle`'s **exit** pin to its **from** pin, and
its **to** pin to `sway`'s **enter** pin. Set **Conditions** to `near`,
**Duration** to 0.3 and tick **Fixed Duration**.

Add another Transition from `sway` back to `idle` with **Conditions**
`!near`.

### Ring from any state
Add an **Any State** node and link the Layer's **states** pin to its
**parent** pin. Add a Transition from the Any State's **exit** to
`ring`'s **enter**, with **Conditions** `ring` and **Duration** 0.1.

Add one more Transition from `ring` back to `idle`, with no conditions:
tick **Has Exit Time** and set **Exit Time** to 1. It fires when the ring
clip has played once.

### Compile
Click **Compile** in the Anim Graphs panel. If something is wrong, each
problem is listed as *node N: message* and the node carries a badge on
the canvas. Fix them and compile again.

### Preview the trigger
Tick **Drive the preview with the graph** and press play in the
Animation panel. Tick `near`: the bell sways. The `ring` parameter shows
as a **Fire** button: click it and the layer line shows `sway -> ring`,
then back to `idle` when the ring is done.

### Save
With the Graph panel focused, choose **File > Save** (Ctrl+S), or choose
**File > Save All**. The game always plays the saved graph.
:::

## Part 3: ring it from a script

The graph is ready; now the game has to set `near` and fire `ring`. This
script does it every tick:

:::snippet snippets/look-anim-bell.c#script
:::

:::steps
### Create the script
With the bell selected, click **Add Component** in the Inspector and
choose **New Script...**. Type `Bell` and press Enter. The **Code** panel
opens `scripts/Bell.c`. Replace its text with the script above and save
(Ctrl+S). The editor builds it and adds a **Bell** component to the bell.

### Set the radius
In the Inspector, set the Bell's **Radius** (3 m by default).

### Play
Press **Play** (F5). Walk up to the bell: it sways. Press Space (the
`jump` action): it rings, and the Bell's **Rings** count goes up in the
Inspector.
:::

`kly_anim_set` sets a parameter by name; bools and triggers take 1 or 0.
It returns false when the entity has no animator or its graph has no such
parameter, so a typo shows up as a parameter that never changes. The
animator reads parameters at the start of the next tick.

The animator's whole state (parameter values, current states, a
transition half-way through) is saved with the game and replays exactly.

## Node reference

Add nodes from the canvas search (right-click or Space, then type the
title). Their settings are edited in the Inspector. Settings with a fixed
set of values (**Type**, **Blend**, **Mode**, ...) are lists to pick from;
**(default)** leaves the setting at the value the table names as the
default.

| Node | Settings | Pins |
| --- | --- | --- |
| **Parameter** | **Name**, **Type** (`float` by default, `int`, `bool`, `trigger`), **Value** (its starting value) | none |
| **Layer** | **Name**, **Blend** (`override` by default, `additive`), **Weight**, **Mask** (bone names, comma-separated), **Mask Children**, **Sync** (another layer's name), **Order**, **Additive Reference** (`rest` by default, `first_frame`), **Root Motion** (`auto` by default, `on`, `off`), **Sync Timing** | out **states** |
| **Sub-State Machine** | **Name**, **Default State**, **Exit Only** | in **parent**, out **states**, in **enter**, out **exit** |
| **State** | **Name**, **Speed**, **Speed Param**, **Cycle Offset**, **Is Default** | in **parent**, in **motion**, in **enter**, out **exit** |
| **Any State** | none | in **parent**, out **exit** |
| **Exit** | none: leaves a sub-state machine | in **enter** |
| **Transition** | **Duration**, **Fixed Duration**, **Offset**, **Has Exit Time**, **Exit Time**, **Interruption**, **Ordered**, **Can Self**, **Priority**, **Conditions** | in **from**, out **to** |
| **Clip** | **Clip**, **Loop**, **Speed** | out **motion** |
| **Blend Tree 1D** | **Param**, **Thresholds** (one per child) | out **motion**, in **child0**, **child1**, ... |
| **Blend Tree 2D** | **Mode** (`simple`, `directional` by default, `cartesian`), **Param X**, **Param Y**, **Positions** (an x, y pair per child) | out **motion**, in **child0**, ... |
| **Direct Blend** | **Params** (one weight parameter per child, comma-separated) | out **motion**, in **child0**, ... |
| **Synced Motion** | **State** | in **layer**, in **motion** |

A blend node has one **child** pin per threshold, position or parameter
you give it. Drag from an output pin to an input pin to link them; select
nodes and press Delete to remove them. Ctrl+C and Ctrl+V copy and paste,
and Ctrl+Z undoes while the Graph panel has focus.

### Transitions

A transition fires when all of its **Conditions** hold and, with
**Has Exit Time**, once the state it leaves has played up to
**Exit Time** (1 is one full length of the state; 0.9 is 90% of it).
**Duration** is the cross-fade in seconds with **Fixed Duration**,
otherwise a fraction of the state's length. **Offset** is where the next
state starts (0 to 1).

**Conditions** is a short expression over parameters:

```text
near                    a bool that is true, a trigger that is set, a number that isn't 0
!near                   the opposite
distance > 2.5          also <, ==, !=
speed > 0.5 && !hurt    several, all of which must hold
```

There is no "or": use two transitions.

Each tick, a layer checks its **Any State** transitions first, then the
current state's, then those of the sub-state machines around it
(innermost first); within one list, by **Priority**, then by the order
you added them. **Interruption** says which transitions may cut in while
one is running: `none`, `source`, `destination`,
`source_then_destination` or `destination_then_source`.

### Layers and blend trees

The first layer is the base. Each later layer blends over it with its
**Weight**, only on the bones in its **Mask** (with **Mask Children**,
their children too): a waving arm layer over a walking body, for example.
An `additive` layer adds its motion on top instead of replacing it. A
layer with **Sync** follows another layer's states, with its own clip per
state given by **Synced Motion** nodes.

Blend trees play their clips in step with each other. **Blend Tree 1D**
mixes the two clips around a parameter's value (walk to run by speed);
**Blend Tree 2D** places clips on a 2D grid (strafing by x and y
speed); **Direct Blend** weights each clip by its own parameter.

## The other animation panels

These make and inspect the clips a graph plays. They share one time
cursor and selection, every edit is one undo step, and **File > Save All**
writes edited clips. Editing a clip that came with an imported model
keeps your changes in a separate layer, so re-importing the model doesn't
lose them.

- **Animation**: the clip picker for the selected entity, **New Clip**,
  **Make Editable** (turns an imported clip and your changes into a clip
  of your own), the transport (play, step, **Loop**, **Frame**, **Project
  fps**, **Speed**, **Preview range**), pose mode (select and pose bones
  in the viewport; **Octahedral** / **Stick** bones, **Local** /
  **Parent** / **World** space, **IK handle**), **Key Loc**, **Key Rot**,
  **Key Scale**, **Key All**, **Reset Pose**, and **Onion skin**. **Tools
  > Insert Keyframes** (I) and **Tools > Auto-Key** work here too.
- **Dope Sheet**: keys as diamonds, grouped by bone, object, component or
  shape keys; click, box and lasso (Ctrl+drag) selection; drag to move
  keys in time (Alt to scale them); copy, paste and flipped paste.
- **Graph Editor**: the animation curves with their handles; the active
  key's interpolation, easing and handle types, the curve's
  extrapolation, and its modifiers (generator, noise, cycles, stepped,
  limits).
- **Shape Keys**: a slider per shape key of the selected entity; the key
  button beside a slider records a key at the cursor.
- **Rig Setup**: constraints (IK, copy, limit, track, follow path, ...),
  drivers (a value driven by an expression) and the splines follow-path
  constraints use, for the selected entity's rig. **New rig setup** starts
  one; **Add constraint**, **Add driver** and **Add spline** add to it.

## Troubleshooting

**The Anim Graphs panel says *No animation graphs (.kgraph) under
assets/*.** The panel only lists animation graphs in the project's
`assets/` folder. Use **New Animation Graph** to make one there.

**The preview says *Select an entity with a KlyAnimator to preview its
graph*.** Select the entity in the Outliner. If it has no **Animator**,
select it and click **New Animation Graph**, or add **Animator** with
**Add Component** and set its **Graph**.

**Compile lists problems** such as:

- *unknown parameter 'nearby'*: a condition or blend tree names a
  parameter no Parameter node declares.
- *state 'wave' is not inside a layer or sub-state machine*: link the
  layer's **states** pin to the state's **parent** pin.
- *child 1 is not connected*: a blend tree has more thresholds or
  positions than linked clips.
- *transition needs a source and a destination*: link both its **from**
  and **to** pins.
- *condition: expected '&&' at ...*: conditions are joined with `&&`
  only.
- *state 'idle': empty or duplicate name in its layer*.
- *unknown parameter type 'boolean'*: settings such as **Type**,
  **Blend** and **Mode** take only the words listed in the
  [node reference](look/anim-graphs#node-reference). The Inspector offers
  only those; a different word comes from a file edited by hand.

The game reports the same problems in the **Console** when it loads the
graph, and the entity then plays nothing.

**The model never leaves its default state in the game.** Nothing sets
the parameters. Check that the script is on the entity, that the
**Problems** panel shows no build errors, and that the parameter names in
the script match the graph's exactly.

**My changes don't show in the game.** The preview plays what you
compiled; the game plays what you saved. Save the graph.

Animation features that aren't finished are listed in
[Known issues](reference/known-issues).

## Next

- [Cutscenes and cameras](look/cutscenes): timelines that play clips over
  an animator, and cameras that follow an animator's states.
- [Import from Blender](look/blender): make the clips a graph plays.
- [7. A greeter that waves](walkthrough/greeter): the greeter, built step
  by step in the walkthrough.
- [Reference > File formats](reference/formats#kgraph): the `.kgraph`
  file.
- See the reference: [Anim Graphs](editor-tools/anim-graphs), [Animation and Shape Keys](editor-tools/animation).
