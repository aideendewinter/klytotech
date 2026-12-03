---
title: Cutscenes and cameras
summary: Timelines with animation, property, camera and signal tracks, played by a director; virtual cameras, camera brains and blends; starting a cutscene from game code.
time: 45 minutes
needs: The example project (examples/jac) open in the editor; a game module you can build (see Your first game module)
---

A cutscene in Klytotech is a **timeline** (a `.ktimeline` file) played by
a **director** (a `KlyDirector` component on an entity). Its tracks move
cameras, play clips on characters, animate any reflected field and fire
named signals into gameplay. Cameras are entities too: **virtual
cameras** describe shots, and a **camera brain** on the camera a view
renders picks the live shot and blends between them.

In this guide you take apart the example's intro (a 5-second dolly shot
towards the greeter, who waves, ending in a blend back to the player's
camera), preview it in the editor, retime it, then write a second
cutscene and start it from game code when the player walks into a spot.

## The pieces in the example

The Entrance Hall zone (`worlds/Main/zones/x+0000.y+0000.z+0000.kzone`)
holds every entity the intro uses:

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
entity 5350631499571922434 {
    KlyName name="intro_camera"
    KlyTransform { pos 21.0 2.6 22.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }
    KlyVirtualCamera enabled=#false look_at=5350631499571922176 fov_deg=50.0
    KlyCamDolly path=669051733437656633
    KlyCamHardLookAt
}
entity 5350631499571922435 {
    KlyName name="intro"
    KlyDirector timeline=17318042719113953329 playing=#true wrap=0 {
        bindings { - role="greeter" guid=5350631499571922176; - role="brain" guid=5350631499571922432; }
    }
    SaveProfile kind="ZoneLocal"
}
```

- `main_camera` is what view 0 renders: a `KlyCamera` (the lens) with a
  `KlyCameraBrain`. The game module calls
  `view_follow_camera(rt, 0, "main_camera")` when it first sees the
  player.
- `player_camera` is a virtual camera with priority 10 and a third-person
  body following the player (by GUID), turned by the `look_x` input
  action. Outside cutscenes it is the brain's live camera.
- `intro_camera` is disabled, so the brain never picks it on its own. Its
  body is a dolly on the spline `assets/anim/intro_dolly.kspline`, and
  `KlyCamHardLookAt` aims it at the greeter (`look_at`).
- `intro` is the director. `playing=#true` starts it with the game;
  `wrap=0` stops it at the end and releases its effect. Its bindings map
  the timeline's roles to entities: `greeter` to the greeter, `brain` to
  `main_camera`.

The dolly track is a plain spline file:

```kdl
kspline version=1 guid=669051733437656633 type="catmull_rom" closed=#false {
    point 21.0 2.6 22.0
    point 19.0 2.2 19.5
    point 16.8 1.9 17.2
}
```

`type` is `polyline`, `catmull_rom` (through the points) or `bezier`
(anchors and handles as points); a point may carry `tilt=`.

## The timeline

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

A track drives one entity, bound by a fixed `guid`, by a `role` the
director's bindings resolve, or (with neither) the director's own entity.

| Track type | What it does |
| --- | --- |
| `camera` | overrides the bound camera brain with the clip's virtual camera (`camera=` GUID, or `role=`); overlapping clips blend cameras; ease-in and ease-out blend with the brain's own choice |
| `property` | curves on the bound entity's reflected fields (an embedded `kanim`, keyed in timeline seconds; with `local` in clip-local time) |
| `animation` | plays library clips on the bound rig over its animator, with the track's `weight` (or `additive`); overlapping clips cross-fade |
| `activation` | the bound entity is visible while a clip covers the time; `post` (`keep`, `inactive`, `active`) says what happens after |
| `audio` | starts sound assets as playback enters their clips, from the right offset |
| `signal` | named markers that fire gameplay events when playback crosses them; `retroactive` ones also fire when skipped over |
| `nested` | other timelines, with the same bindings |

Clips have `start`, `duration`, `clip-in` (offset into the source),
`speed`, `ease-in` / `ease-out` in seconds with a curve (`linear`,
`smooth`, `in`, `out`) and `loop`. Where two clips of a track overlap, the
later one eases in over the overlap and the earlier one out, so the
weights sum to 1.

So the intro: the shot is `intro_camera` for 5 seconds, easing back to the
brain's own choice (the player camera) over the last 1.5; the property
track moves `KlyCamDolly.position` along the spline from 0 to 1 in 4
seconds; the greeter waves from 0.5 s to 3.5 s over its animation graph;
`greet` fires at 1 s and `intro_done` at the end.

## Preview the intro in the editor

:::steps
### Open the example
```sh
zig-out/bin/klyto-editor --project examples/jac
```

### Select the director
In the **Outliner**, select `intro`. The **Inspector** shows its
`KlyDirector`: `timeline`, `time`, `speed`, `playing`, `wrap` and the
`bindings` list.

### Open the Timeline panel
Choose **View > Timeline**. The selected director's timeline opens by
itself; the picker at the top left reads `intro`. There is one row per
track, its header naming the track, its type and binding:

- `Shots  (camera @brain)`
- `Dolly  (property #602)` (a fixed GUID shows as its last six hex digits)
- `Greeter  (animation @greeter)`
- `Story  (signal director)`

Clips are coloured bars with their ease ramps shaded, signals are flags,
and the property track's keys are diamonds. The toolbar ends with
`5.00 s  150 frames`.

### Scrub
Drag in the ruler above the tracks to move the time cursor. The greeter
in the viewport waves between 0.5 s and 3.5 s: the editor previews the
animation track on the bound rig.

### Look through the shot
Tick **Preview cameras** in the Timeline toolbar. The viewport now looks
through the camera track's camera at the cursor: scrub from 0 to 4 s and
the view slides down the dolly track towards the greeter, aimed at him.
**View > Cameras** lists every virtual camera, the live one marked
`(timeline)`.
:::

:::shot timeline
The Timeline panel on the intro cutscene at t=1.6s, with the viewport looking through the dolly shot camera at the greeter
caption: The intro in the Timeline panel, previewed through its camera.
:::

The camera system itself (bodies, aims, damping, blends) runs only in the
game: the editor's previews place the viewport at the camera's position
and aim, and never write the ECS.

## Edit the timing

:::steps
### Move a signal
In the `Story` row, drag the `greet` flag from 1.0 s to 2.0 s. With the
magnet (**Snap to frames**) on, it snaps to frames at the timeline's fps.

### Trim a clip
Drag the right end of the `wave` clip in the `Greeter` row. Trimming the
start moves `clip-in` with it, so the content stays where it was. Below
the tracks, the selected clip's line updates, e.g.
`wave: start 0.50 s, duration 2.50 s, clip-in 0.00 s, ease 0.30 / 0.30 s`.

### Move a clip
Drag the middle of a clip to move it; drop it on another track of the same
type to move it there.

### Add and remove
**+ Track** adds a track of the type you pick (named after it, e.g.
`Signal 5`). Select a track, then **+ Clip** adds a clip at the cursor
(an animation track gets the bound entity's current clip; a camera track
the selected virtual camera), and **Signal** adds a signal named `signal`
at the cursor on a signal track. **Delete** (or X) removes the selected
clip, signal or track. The checkbox at the left of a track mutes it.

Every edit is one undo step (**Edit > Undo**, Ctrl+Z).

### Edit the clip's animation in context
Double-click the `wave` clip. The editor selects the greeter and opens the
clip in the **Dope Sheet** with its cursor at the matching clip time.

### Save
**File > Save** (Ctrl+S) writes the edited timelines back to their
`.ktimeline` files.
:::

:::note
**Some fields are only in the file.** The Timeline panel moves, trims,
adds and deletes, but it has no fields for a clip's name, ease times and
curves, speed or loop, a track's role, GUID, weight or `post`, or a
signal's name, payload and `retroactive` flag. Edit those in the
`.ktimeline` text (it is plain KDL) while the editor is closed, or reopen
the project afterwards: the editor reads timelines when it opens a
project. There is also no "new timeline" command yet. See
[Known issues](reference/known-issues) for unfinished editor work.
:::

## Cameras

A virtual camera is an entity with `KlyVirtualCamera` (`priority`,
`channel`, `enabled`, lens: `fov_deg`, `near_m`, `far_m`, `dutch_deg`;
targets: `follow`, `look_at` as entity GUIDs) plus at most one **body**
and one **aim** component, chosen in this order when several are present:

| Kind | Component | Behaviour |
| --- | --- | --- |
| body | `KlyCamDolly` | along a spline (`path`), at `position` 0..1, or `auto_dolly` to the point closest to the follow target |
| body | `KlyCamThirdPerson` | over the follow target's shoulder: `shoulder`, `arm`, `distance`, yaw and pitch from input (`input_x`, `input_y`, `speed_x`, `speed_y`) or the target's heading, `collide` with physics |
| body | `KlyCamOrbital` | around the follow target at a `radius`, heading and elevation from input |
| body | `KlyCamFraming` | keeps the follow target at a screen point and `distance` (dead and soft zones) |
| body | `KlyCamFollow` | an `offset` from the follow target |
| body | (none) | fixed where it is placed |
| aim | `KlyCamGroupFraming` | frames a `KlyCamTargetGroup` by zooming or dollying |
| aim | `KlyCamComposer` | keeps the look-at target in a dead zone, eases it back from the soft zone |
| aim | `KlyCamHardLookAt` | looks straight at the look-at target |

On top of those: `KlyCamDeoccluder` keeps the look-at target in sight
(sphere casts; pull in or move round the obstacle), `KlyCamConfiner`
keeps the camera in a box or volume, `KlyCamNoise` adds handheld shake and
`KlyCamImpulseListener` reacts to `KlyCamImpulseSource` entities. Damping
times are Cinemachine's: after a damping time T the camera has covered
99% of the way; 0 is instant.

The **brain** (`KlyCameraBrain`, on the entity with the `KlyCamera`) picks
the live camera among the enabled ones on its `channel`: the highest
priority wins, and on a tie the most recently activated. When the live
camera changes it blends with `default_style` and `default_time`, unless
a rule in its `blends` list matches the pair (`from`, `to`, `style`,
`time`, `hint`). Styles: 0 cut, 1 linear, 2 ease in-out, 3 ease in,
4 ease out, 5 hard in, 6 hard out, 7 custom (a clip's curve). A blend's
`hint` moves the position linearly (0), or orbits the look-at targets
spherically (1) or cylindrically (2).

A `KlyStateDrivenCamera` is a virtual camera that shows one of its child
cameras depending on the current state of an animator layer (`animator`,
`layer`, `cameras` mapping state names to cameras), with blends of its
own.

The **Cameras** panel lists every virtual camera with its priority and
FOV (`disabled` when it is), **Look through** / **Release** buttons, the
**Show camera gizmos** checkbox (frustums, target lines, dolly tracks,
deoccluder casts and group bounds in the viewport) and **Free camera**,
which gives the viewport back.

:::shot look-cutscenes-cameras
The viewport in the Entrance Hall from under the ceiling behind the player start, showing the camera gizmos: the selected intro camera's frustum by the sitting room and the player camera's frustum behind the player start; the Cameras panel lists player_camera and intro_camera with Look through buttons
caption: Camera gizmos and the Cameras panel.
:::

## Write a second cutscene and play it from game code

Now a short scene of your own: when the player steps onto the rug in the
hall, the camera cuts to the intro shot, the greeter waves again and a
signal fires. The director doesn't play on its own; game code starts it.

:::steps
### Write the timeline file
Close the editor and create `examples/jac/assets/cutscenes/greeting.ktimeline`
(or the same path in your own project):

```kdl
ktimeline version=1 name="greeting" guid=1 duration=3.0 fps=30.0 {
    track "Shots" type="camera" role="brain" {
        clip "close" start=0.0 duration=3.0 camera=5350631499571922434 ease-in=0.5 ease-out=0.8 ease-in-curve="smooth" ease-out-curve="smooth"
    }
    track "Greeter" type="animation" role="greeter" {
        clip "wave" start=0.2 duration=2.5 asset=15586576082864695711 ease-in=0.3 ease-out=0.3 loop=#true
    }
    track "Story" type="signal" {
        signal 1.5 "greeting_wave"
        signal 3.0 "greeting_done" retroactive=#true
    }
}
```

The camera clip reuses `intro_camera`; the animation clip is
`greeter_wave_small`.

### Give it its GUID
Open the editor on the project. The asset database tracks the new file
and writes `greeting.ktimeline.kmeta` with a GUID. Close the editor, copy
that GUID into the file's `guid=` (replacing `1`) and open the editor
again. The director's `timeline` field picks assets by their `.kmeta`
GUID, and the runtime finds timelines by the `guid` written in the file,
so the two must be equal (the example's files are written that way by
its generator).

### Add the director
With the Entrance Hall as the active zone (new entities belong to it), choose **Edit > Create Entity**
(Ctrl+N), and with **Add Component** in the Inspector add `KlyName`
(name `greeting`) and `KlyDirector`. Set `timeline` to `cutscenes/greeting.ktimeline`,
leave `playing` off and `wrap` at 0, and add two `bindings`: role
`greeter` with the greeter's GUID (5350631499571922176) and role `brain`
with `main_camera`'s (5350631499571922432).

### Preview it
With the director selected, the Timeline panel opens `greeting`. Tick
**Preview cameras** and scrub: the view cuts to the dolly camera and the
greeter waves.

### Write the trigger
In your game module, add a component that names a director by GUID and
starts it once when the player comes within `radius`; while the director
plays, Jump skips it:

:::snippet snippets/look-cutscenes-trigger.c#component
:::

:::snippet snippets/look-cutscenes-trigger.c#play
:::

### React to signals
A second system reads the signals that fired this tick:

:::snippet snippets/look-cutscenes-trigger.c#signals
:::

Register both systems in `kly_module_load`:

:::snippet snippets/look-cutscenes-trigger.c#load
:::

### Place the trigger
Put a `CutsceneTrigger` on an entity where the scene should start, with
`director` set to the `greeting` entity's GUID and `radius` 1.5. Module
components go into the `.kzone` the way the example's `JacGreeter` does
(see [Components and systems](gameplay/components)).

### Play
Press Play in the editor, or run the player with `--modules`:

```sh
KLY_INCLUDE_DIR=include zig-out/bin/klyto-player examples/jac --modules
```

Walk onto the spot: the view blends to the dolly shot, the greeter waves,
the log shows `timeline signal greeting_wave`, and after 3 seconds the
view eases back to the player camera.
:::

## What just happened

The trigger system runs in the Update phase. `director_play` sets the
director's `playing` (rewinding it first if it had finished), and at the
next tick `Timeline.tick` (PreUpdate, before `Anim.tick`) advances it and
applies its tracks: the camera track overrides the brain for that tick,
the animation track becomes an overlay on the greeter's rig over its
animator, signals crossed by the tick fire. `timeline_signal(rt, i, &name,
&director)` returns them in order; `director_skip` jumps to the end and
fires the retroactive signals it passed, so `greeting_done` fires even
when the player skips.

Game modules reach directors only through `KlyGameApi`: `director_play`,
`director_skip` and `timeline_signal`. They can also read the
`KlyDirector` component (as `in_cutscene()` in the example's
`jac_game.c` does, to freeze Jac while the intro plays) and write its
fields. The fuller C API in `kly/timeline.h` (`kly_director_pause`,
`kly_director_stop`, `kly_director_scrub`, `kly_director_bind`) is for
engine-side code that holds the timeline system.

A director's state (time, playing, loops) and the overlays' rest values
are saved with the game, so a game saved mid-cutscene resumes exactly
where it was, sounds included.

## Troubleshooting

**The Timeline panel says "Select a director, or pick a timeline
(assets/**/*.ktimeline)."** Nothing is open. Select a director entity, or
pick a timeline from the picker. A timeline that isn't in the picker
wasn't loaded: the editor loads every `.ktimeline` under `assets/` when it
opens the project, and skips files it can't parse or whose `guid` is 0.

**The game logs `timeline: PATH: ...`.** The file failed to parse; the
message says where. The timeline is skipped.

**The director plays but nothing moves.** A track whose role isn't in the
director's `bindings` (or whose `guid` names no live entity) binds
nothing. Check the role names, and that the director's `timeline` equals
the file's `guid`.

**The camera doesn't change.** The camera track must bind the entity with
the `KlyCameraBrain` (here the `brain` role, `main_camera`), and the view
must follow that camera (`view_follow_camera`). The clip's `camera=` must
be a virtual camera's GUID.

**The cutscene plays once and never again.** With `wrap` 0 the director
stops at the end; `director_play` restarts a finished director from the
start. The trigger above fires once per game (`fired` is saved).

**`timeline_signal` gives no payload.** The game API passes the signal's
name and director only; the payload and value are not exposed to game
modules yet.

## Next

- [Animation graphs](look/anim-graphs): the animator the animation
  tracks play over.
- [8. The intro cutscene](walkthrough/cutscene): the intro, built step by
  step in the walkthrough.
- [Saves](gameplay/saves): how directors and cameras are saved.
- [File formats](reference/formats): `.ktimeline`, `.kspline` and the rest.
