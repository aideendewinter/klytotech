---
title: 8. The intro cutscene
summary: Give the hall a camera brain and a third-person player camera, then add a five-second intro in which a dolly camera glides along a spline towards the greeter while it waves, fires two signals and eases back to the player's camera.
time: 60 minutes
needs: Chapters 1 to 4 and 7 (the greeter)
---

In this chapter you set up the project's cameras and its first cutscene.
When the game starts, the view glides from the hall's south-east corner
towards the greeter, which waves; after four seconds the shot eases back
to the camera behind Jac, and the player can move.

The pieces:

- a **camera brain**, `main_camera`: the real camera that view 0 renders
  from. It looks through whichever **virtual camera** has the highest
  priority, and blends when that changes;
- two virtual cameras: `player_camera`, a third-person camera following
  Jac, and `intro_camera`, a dolly camera on a spline, aimed at the greeter;
- a **spline**, `intro_dolly.kspline`, the dolly's track;
- a **timeline**, `intro.ktimeline`, with four tracks: the shot, the
  dolly's position, the greeter's wave and two signals;
- a **director**, the entity `intro`, which plays the timeline and binds
  its roles to entities.

:::shot timeline
The Timeline panel on intro.ktimeline: the Shots camera track with the dolly clip and its ease-out ramp, the Dolly property track's keys, the Greeter animation clip and the Story signals
caption: The intro in the Timeline panel.
:::

## The cameras

The camera components are all known to the editor, but the cameras must
also carry `KlyPortalTraveller` (so they follow Jac through the portal),
which it doesn't keep, and the timeline refers to them by GUID. So write
them in the Entrance Hall's zone file, with the editor closed, using the
example's GUIDs:

```kdl
entity 5350631499571922432 {
    KlyName name="main_camera"
    KlyTransform { pos 17.4 1.95 21.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }
    KlyCamera fov_deg=60.0 near_m=0.1 far_m=4000.0
    KlyCameraBrain default_style=2 default_time=1.0
    KlyDynamic
    KlyPortalTraveller
    SaveProfile kind="Global"
}
entity 5350631499571922433 {
    KlyName name="player_camera"
    KlyTransform { pos 17.4 1.95 21.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }
    KlyVirtualCamera priority=10 follow=8100957003753586689 fov_deg=60.0
    KlyCamThirdPerson arm=0.25 distance=4.0 collide=#true radius=0.25 damping_out=0.6 input_x="look_x" speed_x=120.0 {
        shoulder 0.4 1.5 0.0
        damping 0.1 0.25 0.1
    }
    KlyDynamic
    KlyPortalTraveller
    SaveProfile kind="Global"
}
```

- `main_camera` is the brain. `default_style=2` blends between shots with
  an ease in and out, over `default_time` 1 s. The game module points view
  0 at it by name when it first sees the player
  (`view_follow_camera(rt, 0, "main_camera")`). `SaveProfile
  kind="Global"` keeps it in saves whichever zone it is in.
- `player_camera` follows the entity with GUID `8100957003753586689`, the
  player (the runtime always gives the player that GUID). It sits 4 m
  behind and over the right shoulder (`shoulder` 0.4 m right, 1.5 m up),
  pulls in when a wall is in the way (`collide`), and turns with the
  `look_x` action from chapter 1 at 120 degrees a second. Its priority, 10,
  makes it the brain's shot whenever no other camera is enabled.

## The dolly track

:::steps
### Write the spline
The editor has no spline editor. Create `assets/anim/intro_dolly.kspline`:

```kdl
kspline version=1 guid=669051733437656633 type="catmull_rom" closed=#false {
    point 21.0 2.6 22.0
    point 19.0 2.2 19.5
    point 16.8 1.9 17.2
}
```

Three points in the hall's zone-local metres: from the south-east corner
at head height, gently down towards the greeter. A Catmull-Rom spline
passes through every point. Copy the example's
`intro_dolly.kspline.kmeta` next to it so the asset keeps the GUID the
camera below uses.

### Add the intro camera
Add to the zone file:

```kdl
entity 5350631499571922434 {
    KlyName name="intro_camera"
    KlyTransform { pos 21.0 2.6 22.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }
    KlyVirtualCamera enabled=#false look_at=5350631499571922176 fov_deg=50.0
    KlyCamDolly path=669051733437656633
    KlyCamHardLookAt
}
```

It is disabled, so the brain ignores it until the timeline uses it. It
rides the spline (`KlyCamDolly`, at `position` 0 to 1 along it) and always
aims at the greeter (`look_at` the greeter's GUID, with
`KlyCamHardLookAt`), with a slightly narrower lens.
:::

## The timeline

:::steps
### Write the timeline
The Timeline panel edits timelines but can't create one, nor set a
track's role or a camera clip's camera. Create
`assets/cutscenes/intro.ktimeline`:

```kdl
ktimeline version=1 name="intro" guid=17318042719113953329 duration=5.0 fps=30.0 {
    track "Shots" type="camera" role="brain" {
        clip "dolly" start=0.0 duration=5.0 camera=5350631499571922434 ease-out=1.5 ease-out-curve="smooth"
    }
    track "Dolly" type="property" guid=5350631499571922434 {
        kanim version=1 name="Dolly" guid=0 fps=30.0 start=0.0 end=0.0 {
            channel "KlyCamDolly.position" index=0 {
                key 0.0 0.0
                key 4.0 1.0
            }
        }
    }
    track "Greeter" type="animation" role="greeter" {
        clip "wave" start=0.5 duration=3.0 asset=10762529022638561871 ease-in=0.3 ease-out=0.3 ease-in-curve="smooth" ease-out-curve="smooth" loop=#true
    }
    track "Story" type="signal" {
        signal 1.0 "greet" payload="Welcome, Jac"
        signal 5.0 "intro_done" retroactive=#true
    }
}
```

and copy the example's `intro.ktimeline.kmeta` next to it.

### Add the director
Add the entity that plays it:

```kdl
entity 5350631499571922435 {
    KlyName name="intro"
    KlyDirector timeline=17318042719113953329 playing=#true wrap=0 {
        bindings { - role="greeter" guid=5350631499571922176; - role="brain" guid=5350631499571922432; }
    }
    SaveProfile kind="ZoneLocal"
}
```

`playing=#true` starts it as soon as the zone loads; `wrap=0` plays it
once, then stops and releases what it controlled (1 holds the last frame,
2 loops). The bindings say which entity each role means here: `greeter` is
the greeter, `brain` the main camera. `SaveProfile kind="ZoneLocal"` puts
the director's state in the zone's part of a save
([Saves](gameplay/saves)).

### Commit
`git add -A && git commit -m "Chapter 8: cameras and the intro"`
:::

### What the tracks do

| Track | Type | What it does |
| --- | --- | --- |
| Shots | camera | For the clip's 5 s, the brain bound to `brain` looks through `intro_camera`, whatever the priorities say. The 1.5 s `ease-out` blends back to the brain's normal shot, the player camera, from 3.5 s. |
| Dolly | property | Animates a field of the entity with that GUID: `KlyCamDolly.position` from 0 at 0 s to 1 at 4 s, so the camera travels the whole spline in four seconds. |
| Greeter | animation | Plays the greeter model's `wave` clip on the entity bound to `greeter` from 0.5 s to 3.5 s, looping, faded in and out over 0.3 s on top of its animator. |
| Story | signal | Fires `greet` (with a text payload) at 1 s and `intro_done` at the end. `retroactive=#true` fires it even when playback starts or skips past it. |

Signals are for game code: a module reads the signals that fired in a tick
with the game API's `timeline_signal`. The example's module doesn't use
them; instead it checks whether the `intro` director is still playing and
keeps the player frozen until it isn't.

## Look at it in the editor

:::shot walkthrough-cameras-panel
The editor in the Entrance Hall with intro_camera selected: the Cameras panel listing player_camera and intro_camera with their Look through buttons, and the camera gizmos (intro_camera's marker, player_camera's frustum) in the viewport; the Inspector showing intro_camera's KlyVirtualCamera and KlyCamDolly
caption: The Cameras panel and the intro camera's gizmo.
:::

:::steps
### Open the Cameras panel
Open the editor and choose **View > Cameras**. With **Show camera gizmos**
on, the viewport draws each camera's frustum and the dolly's path. The
panel lists the virtual cameras with their priority and field of view
("prio 10  fov 60" for the player camera; the intro camera is marked
"disabled"). **Look through** puts the viewport behind a camera;
**Release** or **Free camera** gives it back.

### Open the timeline
Select `intro` in the Outliner and open **View > Timeline**. The panel
shows the director's timeline: one row per track, the `dolly` clip as a
bar with its ease-out ramp, the property keys as ticks, the `wave` clip
and the two signals as flags.

### Scrub and preview
Tick **Preview cameras** and drag the time cursor: the viewport looks
through the camera track's camera at that time, travelling down the
spline. Drag the `wave` clip to start later, or drag the signal flags to
retime them; each edit is one undo step, and `Ctrl+S` writes the
timeline. Use **Signal** to add a signal at the cursor on the Story track.
:::

The editor won't keep `KlyPortalTraveller` on the cameras when it saves
the zone. Check `git diff` and take the lines back if they went.

## Check your work

```sh
KLY_INCLUDE_DIR=include zig-out/bin/klyto-player ~/projects/jac --modules
```

You should now see the game open on the hall from its south-east corner,
the view gliding down towards the greeter as it raises its arm and waves.
After about four seconds the view eases round to behind Jac's shoulder,
and from then on `W`, `A`, `S`, `D` walk and the mouse turns the camera.
Walk through the portal: the camera comes with you.

## Troubleshooting

- **The game starts behind Jac with no intro**: the director's `timeline`
  GUID doesn't match the timeline's `.kmeta`, or the `intro` entity is
  missing from the zone.
- **The intro plays but the view never moves**: the Shots track's role
  isn't bound to the brain (`role="brain"` in the timeline,
  `role="brain" guid=...` in the director), or `view_follow_camera` never
  ran because the module isn't running.
- **The camera stays still while the shot plays**: the Dolly track's
  `guid` isn't the intro camera's GUID, or the camera's `path` isn't the
  spline's GUID.
- **Jac can never move**: the director is still playing. With `wrap=2`
  (loop) it never ends; use `wrap=0`.
- **The camera stays in the hall when Jac goes through the portal**: the
  cameras lost `KlyPortalTraveller` to an editor save.

## Next

- [9. A glowing portal material](walkthrough/glow)
- [Cutscenes and cameras](look/cutscenes)
