---
title: 8. The intro cutscene
summary: Give the hall a main camera and a third-person camera behind Jac, then make a five-second intro in which a dolly camera glides towards the waving greeter and hands back to the player.
time: 50 minutes
---

In this chapter you set up the game's cameras and its first cutscene.
When the game starts, the view glides from the hall's south-east corner
towards the greeter, which waves; after four seconds the shot eases back
to the camera behind Jac, and the player can move.

:::shot timeline
The Timeline panel with the intro open: the Shots, Dolly, Greeter and Story tracks, the dolly clip easing out, the greeter's looping wave, two signals
caption: The intro in the Timeline panel.
:::

The pieces work like Unity's Cinemachine and Timeline:

- a **camera brain**, `main_camera`: the real camera the game renders
  from. It looks through whichever **virtual camera** has the highest
  priority, and blends when that changes;
- two virtual cameras: `player_camera`, a third-person camera following
  Jac, and `intro_camera`, a dolly camera on a track, aimed at the greeter;
- a **spline**, the dolly's track;
- a **timeline** with four tracks, and a **director** entity that plays it.

## The cameras

1. Make the Entrance Hall active. Open **View > Cameras**, click
   **Create** and pick **Camera brain (main camera)**. Set its **Pos** to
   `17.4`, `1.95`, `21`.
2. Click **Create** again and pick **Third-person camera**. It follows the
   player. Set its **Pos** to the same point, and in **Third Person
   Camera** set **Arm** `0.25`, **Distance** `4`, tick **Collide**,
   **Radius** `0.25`, **Damping Out** `0.6`, **Speed X** `120`,
   **Shoulder** `0.4`, `1.5`, `0` and **Damping** `0.1`, `0.25`, `0.1`.
3. Both cameras travel with Jac between worlds, so their state belongs to
   the whole game, not one zone: on each, **Add Component** **Save
   Profile** and set **Kind** to `Global`.

## The dolly track

1. Open **View > Splines**, name the spline `intro_dolly` and click
   **New**.
2. Give it three points, in order: `21`, `2.6`, `22`, then `19`, `2.2`,
   `19.5`, then `16.8`, `1.9`, `17.2`. Click a point in the list to type
   its **position**, or tick **Edit points in the viewport** and drag them.
3. Select the greeter in the Outliner, then click **Create Dolly Camera**.
   The new camera rides the spline and looks at the greeter.
4. Name it `intro_camera`, set its **Pos** to `21`, `2.6`, `22`, and set
   **FOV Deg** in **Virtual Camera** to `50`, a little narrower.

The dolly camera starts disabled; the timeline turns it on.

## The timeline

1. Open **View > Timeline** and click **New**. Name it `intro`, tick
   **With a director entity playing it**, leave **Play on start** ticked
   so the intro plays as the game starts, and click **Create**. A director
   entity named `intro` appears in the Outliner.
2. Add a **Camera** track named `Shots` with the role `brain`. Add a
   **Clip** on it from `0` to `5` seconds, with the camera
   `intro_camera`, ease out `1.5` seconds with the **ease out curve**
   `smooth`. While the clip plays, the brain looks through the dolly; as
   it eases out, the view blends back to the player's camera.
3. Add a **Property** track named `Dolly` for `intro_camera`, with a
   **Channel** on `KlyCamDolly.position`. Key it `0` at `0` seconds and
   `1` at `4` seconds (**Key at cursor**): the camera travels the whole
   track in four seconds.
4. Add an **Animation** track named `Greeter` with the role `greeter`.
   Add a clip from `0.5` to `3.5` seconds playing the greeter model's
   `wave`, tick **loop**, and ease in and out `0.3` seconds, both
   `smooth`.
5. Add a **Signal** track named `Story`. Add a signal `greet` at `1`
   second with the payload `Welcome, Jac`, and a signal `intro_done` at
   `5` seconds with **retroactive** ticked, so a save loaded after the
   intro still knows it's over.
6. Select the `intro` director. Under **Director bindings**, bind
   `greeter` to the greeter and `brain` to `main_camera`.
7. Press `Ctrl+S`.

Roles let one timeline drive different entities: the timeline says
"greeter", the director says which entity that is.

## Check your work

1. Select `intro`. In the Timeline panel, tick **Preview cameras** and
   drag the time cursor: the viewport glides along the dolly towards the
   greeter, which waves.
2. Click **Play**. The intro plays, then the view settles behind the
   player. Press `Esc`.

:::shot walkthrough-cameras-panel
The Cameras panel listing main_camera (brain), player_camera (third person, priority 10) and intro_camera (dolly, disabled), with camera gizmos in the viewport
caption: The Cameras panel: every camera in the zone and which one the brain looks through.
:::

## Next

- [9. A glowing portal material](walkthrough/glow)
- [Cutscenes and cameras](look/cutscenes)
