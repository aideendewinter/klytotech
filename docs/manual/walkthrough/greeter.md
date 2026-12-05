---
title: 7. A greeter that waves
summary: Stand an animated figure in the Entrance Hall, key two small clips, and build an animation graph that idles, then waves when Jac comes near, bigger the closer Jac is.
time: 50 minutes
---

In this chapter you add a figure that reacts to the player: it sways
gently while it waits and lifts its arm to wave when Jac comes within
4 metres. From close up the wave is a full one; from further away it's a
smaller lift of the hand.

:::shot walkthrough-anim-graph
The editor with the greeter selected: the Graph panel showing greeter.kgraph's layer, the idle and wave states, their transitions and the blend tree; the Anim Graphs panel with the preview on and the near and distance parameters
caption: The greeter's graph in the Graph panel, previewed live on the selected greeter.
:::

You'll use three pieces of the animation system, the same ones Unity's
Animator and Godot's AnimationTree use:

- a **skinned model**: the starter content's `kit/greeter.gltf`, a figure
  with three joints (Hips, Shoulder, Forearm) and a looping `wave`
  animation;
- two **clips** you key yourself: `greeter_idle` and `greeter_wave_small`;
- an **animation graph**: a state machine with an `idle` and a `wave`
  state, switched by a `near` parameter, the wave mixing two clips by a
  `distance` parameter.

## Place the greeter

1. Make the Entrance Hall active. Drag `kit/greeter.gltf` into the
   viewport and set **pos** to `14`, `0.2`, `14`.
2. Look at the Inspector: because the model is skinned, the entity got a
   rig, a skinned mesh and a clip player (`KlyAnimPlayer`) playing the
   model's own `wave`.

## Key the idle clip

The idle sways the shoulder a little and back over two seconds. Joint
rotations in clips are in radians.

1. With the greeter selected, open **View > Animation**. Type
   `greeter_idle` and click **New Clip**.
2. Choose **Tools > Pose Mode** and click the Shoulder joint.
3. At **Time** `0`, press `I` (**Tools > Insert Keyframes**) to key the
   joint's rotation.
4. Set **Time** to `1`, set the Shoulder's Z rotation to `0.08` and press
   `I`. Set **Time** to `2`, the rotation back to `0`, and press `I`.
5. Open **View > Graph Editor** to see the curve. Select a key to type an
   exact **Value**.

## Key the small wave

1. Type `greeter_wave_small` and click **New Clip**.
2. Key the Shoulder's Z rotation at `0`, `0.6`, `0` at times `0`, `1`,
   `2`: the arm lifts.
3. Key the Forearm's Z rotation at times `0`, `0.5`, `1`, `1.5`, `2` with
   the values `0`, `0.3`, `-0.2`, `0.3`, `0`: the hand waves twice.
4. A graph will play the clips from now on, so swap the clip player for
   an animator: in the Inspector, open the menu on `KlyAnimPlayer` and pick
   **Remove component**, then **Add Component** `KlyAnimator`.
5. Press `Ctrl+S`.

## Build the graph

1. With the greeter selected, open **View > Anim Graphs**, name the graph
   `greeter` and click **New Animation Graph**. The **Graph** panel opens
   on it, and the greeter's animator uses it.
2. Right-click the canvas (or press `Space` over it) to add nodes. Select
   a node to set its fields in the **Inspector**. Add:

   | Node | Fields |
   |---|---|
   | **Parameter** | **name** `near`, **type** `bool` |
   | **Parameter** | **name** `distance`, **value** `10` |
   | **Layer** | **name** `Base` |
   | **State** | **name** `idle`, **is_default** ticked |
   | **State** | **name** `wave` |
   | **Clip** | **clip** `greeter_idle` |
   | **Blend Tree 1D** | **param** `distance`, **thresholds** `2` and `6` |
   | **Clip** | **clip** the greeter model's `wave` |
   | **Clip** | **clip** `greeter_wave_small` |

3. Drag wires: the layer's **states** pin to both states' **parent** pins;
   the `greeter_idle` clip's **motion** to the `idle` state's **motion**;
   the model's `wave` clip to the blend tree's **child0** and
   `greeter_wave_small` to **child1**; the blend tree's **motion** to the
   `wave` state's **motion**.
4. Add a **Transition** from `idle` to `wave`: the `idle` state's **exit**
   to its **from**, its **to** to the `wave` state's **enter**. Set
   **duration** `0.3`, tick **fixed_duration**, and set **conditions** to
   `near`.
5. Add a second **Transition** from `wave` back to `idle`: **duration**
   `0.4`, **fixed_duration** and **has_exit_time** ticked, **exit_time**
   `0.9`, **conditions** `!near`. When Jac walks off, the greeter finishes
   most of its wave before dropping its arm.
6. Click **Compile** in the Anim Graphs panel. It lists any problems; there
   should be none. Press `Ctrl+S`.

At a `distance` of 2 metres or less the full wave plays, at 6 or more the
small one, and in between the two are mixed.

## Check your work

1. In the Anim Graphs panel, under **Preview**, tick **Drive the preview
   with the graph** and press `Alt+A` (**Tools > Play / Pause
   Animation**). The greeter sways; the active state glows in the Graph
   panel.
2. Tick `near`: after 0.3 seconds it waves. Drag `distance` from 2 to 6
   and watch the wave shrink. Untick `near` and it goes back to idle.

The preview never changes the saved scene. In the game, the greeter's
script sets `near` and `distance` from Jac's position; you add it in
chapter 11.

## Next

- [8. The intro cutscene](walkthrough/cutscene)
- [Animation graphs](look/anim-graphs)
