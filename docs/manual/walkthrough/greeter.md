---
title: 7. A greeter that waves
summary: Stand a skinned figure in the Entrance Hall and give it an animation graph that idles, then waves when Jac comes near, with a blend tree that makes the wave bigger the closer Jac is; the clips are .kanim files and the game module drives the graph's parameters.
time: 60 minutes
needs: Chapters 1 to 4 (with the game module copied in chapter 4)
---

In this chapter you add a character that reacts to the player: a simple
figure by the hall's west wall that sways gently while it waits and lifts
its arm to wave when Jac comes within 4 m. From close up the wave is a
full one; from further away it is a smaller lift of the hand.

You will meet the pieces of the animation system:

- a **skinned model**, `kit/greeter.gltf`: a figure with three joints
  (Hips, Shoulder, Forearm), a `smile` morph target and a looping `wave`
  animation;
- two **clips** in `.kanim` files, `greeter_idle` and
  `greeter_wave_small`;
- an **animation graph**, `greeter.kgraph`: a state machine with an `idle`
  and a `wave` state, switched by a `near` parameter, the wave being a
  blend tree on a `distance` parameter;
- the game module's `JacGreeter` component, which sets `near` and
  `distance` every tick.

:::shot walkthrough-anim-graph
The editor with the greeter selected: the Graph panel showing greeter.kgraph's layer, the idle and wave states, their transitions and the blend tree, the active state glowing; the Anim Graphs panel with the preview on and the near and distance parameters
caption: The greeter's graph in the Graph panel, previewed live on the selected greeter.
:::

## The model and the clips

The greeter model came with the kit in chapter 2
(`assets/kit/greeter.gltf`). The example's generator made it and its two
small clips, so copy the clips too, with their sidecars:

```sh
mkdir -p assets/anim
cp .../examples/jac/assets/anim/greeter_idle.kanim* assets/anim/
cp .../examples/jac/assets/anim/greeter_wave_small.kanim* assets/anim/
```

A `.kanim` is a clip as text. The idle clip turns the shoulder a little
and back over two seconds, and loops:

```kdl
kanim version=1 name="greeter_idle" guid=15572367557287368251 fps=30.0 start=0.0 end=2.0 loop=#true {
    channel "bone:Shoulder.euler" index=2 {
        key 0.0 0.0
        key 1.0 0.07999999821186066
        key 2.0 0.0
    }
}
```

A channel names what it animates (`bone:Shoulder.euler` is the Shoulder
joint's rotation as Euler angles; `index=2` the rotation about Z, in
radians) and lists keys of time and value. The small wave adds a forearm
channel that sways twice, and an **event**, a named marker that fires when
playback passes it:

```kdl
    channel "bone:Forearm.euler" index=2 {
        key 0.0 0.0
        key 0.5 0.30000001192092896
        key 1.0 -0.20000000298023224
        key 1.5 0.30000001192092896
        key 2.0 0.0
    }
    event 1.0 "wave_peak" value=0.5
```

You can make clips like these in the editor's **Animation** panel: type a
name, click **New Clip** (it writes `assets/anim/<name>.kanim`), pose the
joints in **Pose Mode** and press `I` (**Tools > Insert Keyframes**) at
each time. [Animation graphs](look/anim-graphs) walks through that. The
third clip, the full wave, is the model's own `wave` animation; open
**View > Shape Keys** with the greeter selected later in this chapter to
see the `smile` morph it steps.

## Place the greeter

The Assets panel places models as static meshes, and the greeter needs a
skeleton, a skinned mesh and an animator instead. The editor knows those
three components; `JacGreeter` it doesn't. Write the entity in the zone
file, with the editor closed:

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

Add it to `worlds/Main/zones/x+0000.y+0000.z+0000.kzone`, before the
`tiles` section. Keep the GUID `5350631499571922176`: the cutscene in
chapter 8 refers to the greeter by it.

- `KlyAnimRig skeleton=` names the model's skeleton and
  `KlySkinnedMesh mesh=` its first mesh. Both IDs are derived from the
  model's GUID, so they are the same in your project as in the example
  as long as `greeter.gltf.kmeta` was copied with the model.
- `KlyAnimator graph=` is the GUID of `anim/greeter.kgraph`, which you make
  next; `13765087628987763161` is the example's (see below).
- `JacGreeter radius=4.0` is the distance at which the greeter notices Jac.

## Build the graph

The editor edits animation graphs in the **Graph** panel, but has no
command to create one, so start the file by hand.

:::steps
### Start the file
Create `assets/anim/greeter.kgraph` with one line:

```kdl
graph type="animation" version=1
```

To keep the example's GUID (the one the greeter entity above uses), copy
`examples/jac/assets/anim/greeter.kgraph.kmeta` next to it. Otherwise,
after the editor has scanned the file, put the GUID the Assets panel shows
for it into the greeter's `KlyAnimator graph=`.

### Open it
Open the editor. In **View > Anim Graphs**, the list under "Animation
graphs" shows `anim/greeter.kgraph` with an **Edit** button. Click it: the
**Graph** panel opens on the empty graph.

### Add the parameters
Right-click the canvas (or press `Space` over it) to open the **Add node**
search. Pick **Parameter** (under Parameters). Select the new node: the
**Inspector** shows its properties. Set `name` to `near` and `type` to
`bool`. Add a second **Parameter** with `name` `distance` and `value` 10
(the type stays the default, float).

### Add the layer and the states
Add a **Layer** (under Layers) and name it `Base`. Add two **State**
nodes (under States), `idle` with `is_default` ticked, and `wave`. Drag
from the layer's `states` pin to each state's `parent` pin: the states
belong to the layer's state machine.

### Give idle its clip
Add a **Clip** (under Motions) and set its `clip` to `greeter_idle`. Drag
its `motion` pin to the `idle` state's `motion` pin.

### Make the wave a blend tree
Add a **Blend Tree 1D** (under Motions). Set its `param` to `distance`, and
in `thresholds` press the plus button twice and set the values to 2 and 6:
the node grows a `child0` and a `child1` pin. Add two more **Clip** nodes:
the greeter model's `wave` animation (GUID `10762529022638561871`) into
`child0`, `greeter_wave_small` into `child1`. Drag the blend tree's
`motion` pin to the `wave` state's `motion` pin.

At `distance` 2 m or less the full wave plays, at 6 m or more the small
one, and in between the two are mixed.

### Connect the transitions
Add a **Transition**. Drag the `idle` state's `exit` pin to the
transition's `from`, and its `to` pin to the `wave` state's `enter`. Set
`duration` 0.3, tick `fixed_duration`, and set `conditions` to `near`.

Add a second **Transition** from `wave` back to `idle`, with `duration`
0.4, `fixed_duration` and `has_exit_time` ticked, `exit_time` 0.9 and
`conditions` `!near`: when Jac walks off, the greeter finishes 90 per cent
of the wave's cycle before dropping its arm.

### Compile and save
Click **Compile** in the Anim Graphs panel. Errors are listed there as
"node N: message" and badge the nodes. Then `Ctrl+S`: the open graph is
saved with the project.
:::

Your file now reads like the example's
(`examples/jac/assets/anim/greeter.kgraph`), apart from node positions
and IDs:

```kdl
graph type="animation" version=1 next-id=22 {
    node 1 "anim.parameter" x=-400 y=-200 {
        props name="near" type="bool"
    }
    ...
    node 7 "anim.blend1d" x=-200 y=120 {
        props param="distance" {
            thresholds 2.0 6.0
        }
    }
    ...
    node 10 "anim.transition" x=200 y=0 {
        props duration=0.3 fixed_duration=#true conditions="near"
    }
    ...
    link 18 from=4 out="exit" to=10 in="from"
    link 19 from=10 out="to" to=5 in="enter"
    ...
}
```

## Preview it in the editor

:::steps
### Select the greeter
Click `greeter` in the Outliner (the Entrance Hall must be active). The
figure stands by the west wall in its rest pose.

### Drive the preview
In the Anim Graphs panel, under **Preview**, tick **Drive the preview with
the graph** and start playback with the Animation panel's transport (or
**Tools > Play / Pause Animation**, `Alt+A`). The figure sways in `idle`;
in the Graph panel the active state glows.

### Try the parameters
The preview lists the graph's parameters. Tick `near`: after 0.3 s the
greeter is waving. Drag `distance` from 2 to 6 and watch the wave shrink.
Untick `near` and it goes back to idle at the end of the cycle.
:::

The preview runs in a private copy of the entity, so it never changes the
zone's saved state.

## Let the game drive it

The game module's `jac.greeters` system measures the horizontal distance
from each greeter to the player every tick and sets the two parameters
through the game API:

:::snippet snippets/walkthrough-jac-game.c#greeter-system
:::

`animator_set` takes a parameter by name, so the module needs no IDs from
the graph; a bool parameter takes 1 or 0.

Save, quit the editor, check `git diff` for the `JacGreeter` line (the
editor's save drops it; see
[What the editor keeps](walkthrough/project#what-the-editor-keeps)), and
commit.

## Check your work

```sh
KLY_INCLUDE_DIR=include zig-out/bin/klyto-player ~/projects/jac --modules
```

You should now see the greeter by the hall's west wall, swaying slightly.
Walk towards it. About 4 m away it lifts its arm into a small wave, and the
closer you get the bigger the wave. Walk away and it finishes the wave and
drops its arm.

## Troubleshooting

- **The greeter stands still in its rest pose**: the `KlyAnimator`'s graph
  GUID doesn't match `greeter.kgraph`'s `.kmeta`, or the graph failed to
  compile; click **Compile** in the Anim Graphs panel to see why.
- **It idles but never waves**: `JacGreeter` is missing (an editor save
  dropped it) or the module isn't running.
- **"No .kgraph files under assets/."**: the file isn't under `assets/`, or
  the editor hasn't rescanned yet; reopen the project.
- **Compile lists errors**: check that every state's `parent` pin is
  connected to the layer's `states` (the pin is required) and that every
  clip node names a clip.

## Next

- [8. The intro cutscene](walkthrough/cutscene)
- [Animation graphs](look/anim-graphs)
