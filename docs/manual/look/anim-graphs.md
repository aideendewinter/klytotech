---
title: Animation graphs
summary: State machines and blend trees in .kgraph files, previewed in the editor and driven by parameters from game code.
time: 40 minutes
needs: The example project (examples/jac) open in the editor; a game module you can build (see Your first game module)
---

An animation graph decides which clips a rigged entity plays and how it
blends between them. In this guide you open the greeter's graph from the
example project, read every node in it, drive its preview by hand, then
extend it with a trigger and write the few lines of game code that set
its parameters, the same way the example's `JacGreeter` makes the
greeter wave when Jac walks up.

By the end you will know:

- what the `.kgraph` file of an animation graph holds and how its nodes
  connect (layers, states, transitions, clips, blend trees, parameters);
- how the **Anim Graphs** and **Graph** panels edit, compile and preview a
  graph;
- how a `KlyAnimator` component plays a graph, and how gameplay code sets
  its parameters with `animator_set`.

## How the pieces fit

Three things make an animated entity:

| Piece | Where it lives | What it does |
| --- | --- | --- |
| `KlyAnimRig` | component on the entity | binds a skeleton (from an imported model) to the entity |
| `KlyAnimator` | component on the entity | names a graph (`graph`, an asset reference), its playback `speed`, `playing`, and holds the parameter values and per-layer state |
| `.kgraph` file | `assets/` | the graph: parameters, layers, states, transitions and motions |

The greeter in the Entrance Hall (`worlds/Main/zones/x+0000.y+0000.z+0000.kzone`)
has all three:

```kdl
entity 5350631499571922176 {
    KlyName name="greeter"
    KlyTransform { pos 14.0 0.2 14.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }
    KlyAnimRig skeleton=5156137469729568487 setup=0
    KlyAnimator graph=13765087628987763161 speed=1.0 playing=#true
    KlySkinnedMesh mesh=6527534042745938575 rig=0 dual_quaternion=#false
    JacGreeter radius=4.0
}
```

`graph=13765087628987763161` is the GUID in
`assets/anim/greeter.kgraph.kmeta`. The asset database cooks the `.kgraph`
into a compact binary form; the runtime loads it and reloads it whenever
the graph is cooked again. Each tick, in the PreUpdate phase, `Anim.tick`
evaluates every animator: the graph's state machines and blend trees
write the rig's pose, then timeline overlays, drivers and constraints run
on top, then root motion moves the entity. Parameters you set during the
Update phase are read at the next tick.

`JacGreeter` is a component of the example's game module
(`src/jac_game/jac_game.c`). Without `--modules` the player warns
`skipping unknown component "JacGreeter"` and the greeter only idles,
because nothing sets its parameters.

## Open and preview the greeter's graph

:::steps
### Open the example and find the greeter
Start the editor on the example:

```sh
zig-out/bin/klyto-editor --project examples/jac
```

In the **Outliner**, select `greeter`. The **Inspector** lists its
components, `KlyAnimator` among them, with `graph`, `speed` and `playing`.

### Open the Anim Graphs panel
Choose **View > Anim Graphs**. The panel lists every `.kgraph` under
`assets/` (it rescans the folder every couple of seconds), each with an
**Edit** button: `anim/greeter.kgraph`, `materials/pond_water.kgraph` and
`materials/portal_glow.kgraph`. The two material graphs are shader
graphs; see [Shader-graph materials](look/shader-graphs).

### Edit the greeter's graph
Click **Edit** next to `anim/greeter.kgraph`. The **Graph** panel opens
with the graph on its canvas, and the Anim Graphs panel shows
`Editing anim/greeter.kgraph` and a **Compile** button, with
"(saved with File > Save)" beside it.

On the canvas, middle-drag pans and the mouse wheel zooms. Click a node to
select it; its properties show in the **Inspector**.

### Compile it
Click **Compile**. The status line reads `Compiled into graph
...` followed by the graph's id in hexadecimal. The editor's animation
library now holds this version of the graph, so the preview plays it.

### Turn on the preview
Under **Preview** in the Anim Graphs panel, tick **Drive the preview with
the graph**. The panel adds a slider or checkbox for each parameter
(`near`, `distance`), a line per layer naming its current state
(`Base: idle  t=...`), and a button per state with a **fade** button
beside it.

The preview runs in a private world of its own (its own ECS holding a
copy of the greeter's rig and animator), so nothing you do here changes the
zone.

### Play it
Open **View > Animation** and press play on its transport (or
**Tools > Play / Pause Animation**, **Alt+A**). The greeter in the
viewport breathes: the `idle` state plays `greeter_idle`, a 2-second
loop that sways the shoulder.

In the Graph panel the active state, transition and motion nodes glow, and
parameter values and blend weights show on their nodes.

### Make the greeter wave
Tick `near` in the parameter list. The layer line changes to
`Base: idle -> wave (..%)` for 0.3 seconds, then `Base: wave`: the
transition's conditions (`near`) hold, so it fires and cross-fades.

Drag `distance` between 2 and 6. Below 2 the greeter plays the full wave
(the model's own clip); above 6 the small wave (`greeter_wave_small`);
in between, the 1D blend tree mixes the two.

### Let it go back
Untick `near`. The greeter finishes most of its wave before it returns to
idle: the way back has an exit time of 0.9, so it fires only when the
wave's normalised time crosses 0.9 of a loop.

Click a state's name button to jump to it, or its **fade** button to
cross-fade to it over 0.3 seconds; neither needs a transition.
:::

:::shot look-anim-graphs-greeter
The Graph panel showing the greeter's animation graph with the wave state, its transition and the blend tree glowing; the Anim Graphs panel beside it with the preview on, near ticked and distance at 4
caption: The greeter's graph previewed live: the active state, transition and motions are highlighted.
:::

## What just happened

The preview built an animator for the selected entity and evaluated the
compiled graph on it every frame, exactly as `Anim.tick` does in the game.
Ticking `near` set a **bool parameter**; the transition from `idle`
checks its condition once per tick, and the first transition whose
conditions hold (and whose exit time, if it has one, is reached) fires.

## The graph file

Here is `assets/anim/greeter.kgraph` as the example generator writes it:

```kdl
graph type="animation" version=1 next-id=22 {
    node 1 "anim.parameter" x=-400 y=-200 {
        props name="near" type="bool"
    }
    node 2 "anim.parameter" x=-400 y=-120 {
        props name="distance" value=10.0
    }
    node 3 "anim.layer" x=-400 y=0 {
        props name="Base"
    }
    node 4 "anim.state" x=0 y=-80 {
        props name="idle" is_default=#true
    }
    node 5 "anim.state" x=0 y=120 {
        props name="wave"
    }
    node 6 "anim.clip" x=-200 y=-80 {
        props clip=15572367557287368251
    }
    node 7 "anim.blend1d" x=-200 y=120 {
        props param="distance" {
            thresholds 2.0 6.0
        }
    }
    node 8 "anim.clip" x=-400 y=100 {
        props clip=10762529022638561871
    }
    node 9 "anim.clip" x=-400 y=180 {
        props clip=15586576082864695711
    }
    node 10 "anim.transition" x=200 y=0 {
        props duration=0.3 fixed_duration=#true conditions="near"
    }
    node 11 "anim.transition" x=200 y=60 {
        props duration=0.4 fixed_duration=#true has_exit_time=#true exit_time=0.9 conditions="!near"
    }
    link 12 from=3 out="states" to=4 in="parent"
    link 13 from=3 out="states" to=5 in="parent"
    link 14 from=6 out="motion" to=4 in="motion"
    link 15 from=7 out="motion" to=5 in="motion"
    link 16 from=8 out="motion" to=7 in="child0"
    link 17 from=9 out="motion" to=7 in="child1"
    link 18 from=4 out="exit" to=10 in="from"
    link 19 from=10 out="to" to=5 in="enter"
    link 20 from=5 out="exit" to=11 in="from"
    link 21 from=11 out="to" to=4 in="enter"
}
```

Read it as a picture:

- **Parameters** (nodes 1, 2): `near` (bool) and `distance` (float,
  default 10). Gameplay sets them by name.
- **Layer** (node 3): `Base`. Its `states` pin is linked to the `parent`
  pin of each state in it.
- **States** (nodes 4, 5): `idle` (the default) and `wave`. Each state's
  `motion` pin takes one motion.
- **Motions**: `idle` plays clip `greeter_idle` (node 6). `wave` plays a
  1D blend tree (node 7) on `distance` with thresholds 2 and 6: `child0`
  is the model's embedded wave (node 8), `child1` is `greeter_wave_small`
  (node 9).
- **Transitions** (nodes 10, 11): a transition node sits between the
  `exit` pin of its source state and the `enter` pin of its destination.

Clip GUIDs are those in the clips' `.kanim` files (and `.kmeta`
sidecars); `10762529022638561871` is the first animation inside
`kit/greeter.gltf`. See [Import from Blender](look/blender) for making
your own clips.

### Node types

Every node is added from the Graph panel's search (right-click on the
canvas, or press Space, then type). The search shows the titles below.

| Node (file name) | Title in the search | Properties | Pins |
| --- | --- | --- | --- |
| `anim.parameter` | Parameter | `name`, `type` (`float` default, `int`, `bool`, `trigger`), `value` (default) | none |
| `anim.layer` | Layer | `name`, `blend` (`override` default, `additive`), `weight`, `mask` (comma-separated bone names), `mask_children`, `sync` (name of a source layer), `order`, `additive_reference` (`rest`, `first_frame`), `root_motion` (`auto`, `on`, `off`), `sync_timing` | out `states` |
| `anim.machine` | Sub-State Machine | `name`, `default_state`, `exit_only` | in `parent`, out `states`, in `enter`, out `exit` |
| `anim.state` | State | `name`, `speed`, `speed_param`, `cycle_offset`, `is_default` | in `parent`, in `motion`, in `enter`, out `exit` |
| `anim.any_state` | Any State | none | in `parent`, out `exit` |
| `anim.exit` | Exit | none | in `enter` |
| `anim.transition` | Transition | `duration`, `fixed_duration`, `offset`, `has_exit_time`, `exit_time`, `interruption`, `ordered`, `can_self`, `priority`, `conditions` | in `from`, out `to` |
| `anim.clip` | Clip | `clip` (asset), `loop`, `speed` | out `motion` |
| `anim.blend1d` | Blend Tree 1D | `param`, `thresholds` (one per child) | out `motion`, in `child0`... |
| `anim.blend2d` | Blend Tree 2D | `mode` (`simple`, `directional`, `cartesian`), `param_x`, `param_y`, `positions` (x y pairs, one per child) | out `motion`, in `child0`... |
| `anim.direct` | Direct Blend | `params` (comma-separated weight parameters) | out `motion`, in `child0`... |
| `anim.sync_motion` | Synced Motion | `state` | in `layer`, in `motion` |

A blend node has one `child` pin per threshold, position or parameter you
give it. Drag from an output pin to an input pin to link them; select
nodes and press Delete to remove them (Ctrl+Z undoes, while the Graph
panel has focus).

### Transitions

A transition fires when all of its conditions hold and, if
`has_exit_time` is set, when the source state's normalised time crosses
`exit_time` (with `exit_time` below 1 it can fire once per loop; 1.0 is
one full length of the state). `duration` is seconds with
`fixed_duration`, otherwise a fraction of the source state's length.
`offset` is where the destination starts (normalised).

`conditions` is a small expression over parameters, joined with `&&`:

```text
near                    bool true, trigger set, or number not 0
!near                   the opposite
distance > 2.5          also <, ==, !=
speed > 0.5 && !hurt    several conditions, all must hold
```

Triggers are named like bools (`conditions="ring"`); the transition that
reads a trigger consumes it when it fires.

Per tick and per layer, the layer's **Any State** transitions are checked
first, then the current state's, then those of every enclosing sub-state
machine (innermost first); within a list, by `priority`, then node id.
`interruption` says whose transitions may interrupt a running one: `none`,
`source`, `destination`, `source_then_destination` or
`destination_then_source`; `ordered` limits source interruptions to
transitions of higher priority.

### Layers, masks and blend trees

Layer 0 is the base. Each later layer blends over the result with its
`weight`, only on the bones in its `mask` (with `mask_children`, their
descendants too). An `additive` layer adds its pose relative to the rest
pose, or to its clips' first frames with `additive_reference="first_frame"`.
A layer with `sync` runs no machine of its own: it follows another layer's
states, with its own motion per state given by **Synced Motion** nodes.

Blend trees play their children in sync (every clip follows the state's
normalised time). **Blend Tree 1D** interpolates the two neighbours of the
parameter's value; **Blend Tree 2D** places children at 2D positions
(`simple` directional, freeform `directional` or `cartesian`); **Direct
Blend** weights each child by its own parameter.

## Add a trigger and drive it from game code

Now extend the idea: a bell that idles, sways while the player is near,
and rings once each time the player presses Jump next to it. The graph
needs a `ring` trigger and a state for it; the game code sets the
parameters.

:::steps
### Make the graph file
There is no "new animation graph" button in the editor yet: the Anim Graphs
panel edits existing files. Copy `assets/anim/greeter.kgraph` (only the
`.kgraph`, not its `.kmeta`) to `assets/anim/bell.kgraph` in your project.
The asset database gives the copy a sidecar with a GUID of its own when
it imports it.

After a few seconds `anim/bell.kgraph` appears in the Anim Graphs panel.
Click its **Edit**.

### Add the trigger parameter
Right-click on an empty part of the canvas, type `Parameter` and pick it.
Select the new node and, in the Inspector, set `name` to `ring` and `type`
to `trigger`.

### Add the ring state
Add a **State** node, name it `ring`, link the `Base` layer's `states` pin
to its `parent` pin, and link a **Clip** node's `motion` to its `motion`
pin. Set the clip's `clip` to the bell's ring animation.

### Add the transitions
Add a **Transition** from `idle`'s `exit` to `ring`'s `enter` with
`conditions` set to `ring`, `duration` 0.1 and `fixed_duration` on. Add
another from `ring`'s `exit` back to `idle`'s `enter` with
`has_exit_time` on and `exit_time` 1.0, so the ring plays once and
returns.

### Compile and save
Click **Compile** in the Anim Graphs panel. If it fails, each problem is
listed as `node N: message` and the node carries a badge on the canvas.
Fix them, compile again, then choose **File > Save** (Ctrl+S) to write the
file.

### Preview the trigger
Select the bell entity (it needs a `KlyAnimRig` and a `KlyAnimator`
whose `graph` is `bell.kgraph`), tick **Drive the preview with the
graph** and press play. The `ring` parameter shows as a **Fire** button:
click it and the state line shows `idle -> ring`.

### Write the game code
Add this component and system to your game module. The component goes on
the bell entity; the system measures the player's distance and sets the
parameters every tick:

:::snippet snippets/look-anim-bell.c#component
:::

:::snippet snippets/look-anim-bell.c#system
:::

Register both in `kly_module_load`:

:::snippet snippets/look-anim-bell.c#load
:::

### Put the component on the bell
Add a `Bell radius=3.0` line to the bell entity in its `.kzone`, next to
its `KlyAnimator`, the way the example's greeter carries
`JacGreeter radius=4.0`. Components are covered in
[Components and systems](gameplay/components).

### Play it
Press Play in the editor (it builds the game modules), or run the player
with `--modules`:

```sh
KLY_INCLUDE_DIR=include zig-out/bin/klyto-player path/to/MyGame --modules
```

Walk up to the bell and press Space (the `jump` action): it rings.
:::

## What just happened

Game modules link no engine symbols, so they reach the runtime through the
`KlyGameApi` table in `ctx->host_user`. Its `animator_set(rt, entity,
name, value)` sets a parameter by name (bools and triggers take 1 or 0),
and `animator_get` reads one back. Both return false when the entity has
no animator or the graph has no such parameter; an animator's parameter
list fills in at its first tick, so a set in the very first tick of a new
entity may be dropped.

All of the animator's state (parameter values, each layer's state, time
and transition, even a frozen interrupted transition) is reflected
component data, so saves, replays and the state hash carry it and a game
saved mid-transition resumes exactly.

For engine-side C (tools, tests, your own host) `kly/anim_graph.h` also
has a builder (`kly_anim_graph_add_param`, `kly_anim_graph_add_state`,
`kly_anim_graph_add_transition`, ...) that produces the same structure as
a `.kgraph`, and `kly_animator_set`, `kly_animator_trigger` and
`kly_animator_cross_fade` for code that holds the ECS directly. Game
modules use the `KlyGameApi` calls instead.

## The other animation panels

The graph plays clips; these panels make and inspect them. All of them
share one time cursor and one selection, every edit is one undo step, and
**File > Save** writes edited clips to `assets/anim/<name>.kanim` (edits
of imported clips go to an override layer under `assets/anim/overrides/`).

- **Animation**: the transport (play, loop, step, preview range, project
  fps), the clip picker for the selected entity, pose-mode tools (bone
  display **Octahedral** / **Stick**, transform space **Local** /
  **Parent** / **World**, **IK handle**, **Key Loc**, **Key Rot**,
  **Key Scale**, **Key All**, **Reset Pose**) and **Onion skin**.
  **Tools > New Animation Clip** and **Tools > Make Clip Editable** (bakes
  an imported clip and its layer into an independent project clip).
- **Dope Sheet**: keys as diamonds per channel, grouped by bone, object
  or component; click, box and lasso (Ctrl+drag) selection; move and
  scale in time with frame snapping; copy, paste and mirrored paste.
- **Graph Editor**: the f-curves with their handles; interpolation,
  easing, handle type and extrapolation of the **Active Keyframe**; the
  modifier stack (generator, noise, cycles, stepped, limits).
- **Shape Keys**: one slider per morph target of the selected entity,
  showing the weights at the cursor; the key icon beside a slider records
  a key (it turns yellow where one is keyed).
- **Rig Setup**: the selected rig's constraints, drivers and follow-path
  splines. **New rig setup** starts one, then **Add constraint**,
  **Add driver** (an expression with live compile errors, and its
  variables) and **Add spline**. It is saved into the `.kanim` the setup
  came from, or a new one.

## Troubleshooting

**The Anim Graphs panel says "No .kgraph files under assets/."** The
panel only looks under the project's `assets/` folder. Move the file
there.

**"Select an entity with a KlyAnimator to preview its graph."** The
preview needs a selected entity with an animator. Select the entity in the
Outliner; give it a `KlyAnimator` with the **Add Component** button in the
Inspector if it has none.

**"Compile failed: N diagnostics"** followed by lines such as:

- `node 10: unknown parameter 'nearby'`: a condition or blend tree names a
  parameter no Parameter node declares.
- `node 5: state 'wave' is not inside a layer or sub-state machine`: link
  the layer's (or machine's) `states` pin to the state's `parent` pin.
- `node 7: child 1 is not connected`: a blend tree has more thresholds or
  positions than linked children.
- `node 12: transition needs a source and a destination`: link both its
  `from` and `to` pins.
- `node 10: condition: expected '&&' at ...`: conditions are joined with
  `&&` only; there is no `||` (use two transitions).
- `node 4: state 'idle': empty or duplicate name in its layer`.

The game logs the same problems when it loads the graph, as
`anim: PATH: node N: message`, and the entity then has no graph to play.

**The character never leaves its default state in the game.** Nothing is
setting the parameters. Check that the game module is built (the player
needs `--modules`; the editor's Play builds them) and that the log has no
`skipping unknown component` for your component. `animator_set` returns
false when the parameter's name doesn't match the graph's.

**My edits don't show in the game.** The editor previews the graph it
compiled; the game plays the cooked file. Save with **File > Save** so the
asset database cooks the new version.

Animation features that aren't finished are listed in
[Known issues](reference/known-issues).

## Next

- [Cutscenes and cameras](look/cutscenes): timelines that play clips over
  an animator, and state-driven cameras that follow an animator's states.
- [Import from Blender](look/blender): make the clips a graph plays.
- [7. A greeter that waves](walkthrough/greeter): the greeter, built step
  by step in the walkthrough.
- [Components and systems](gameplay/components): the component and system
  code used above.
- [File formats](reference/formats): `.kgraph`, `.kanim` and the rest.
