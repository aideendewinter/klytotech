---
title: Cutscenes and cameras
summary: Lay a camera track on a spline, sequence shots, animation and signals on a timeline, and start the scene from a script when the player walks up.
time: 45 minutes
needs: The example project (examples/jac) open in the editor
---

A cutscene is a **timeline** played by a **director**. The timeline holds
tracks, like Unity's Timeline or Godot's AnimationPlayer: camera shots,
animation clips on characters, keyed values and named signals. The
director is a component on an entity in the zone; it plays the timeline
and says which entities the tracks drive.

In this guide you look at the example's intro (a dolly shot towards the
greeter, who waves, then a blend back to the player's camera), then make
a short scene of your own: a dolly track, a camera on it, a timeline with
a shot and a wave, and a script that starts it when Jac walks up.

:::shot timeline
The Timeline panel on the intro cutscene at t=1.6s, with the viewport looking through the dolly shot camera at the greeter
caption: The intro in the Timeline panel, previewed through its camera.
:::

## Cameras in Klytotech

Cameras work the way Cinemachine does in Unity:

- The **camera brain** is the camera a view renders: an entity with a
  **Camera** (the lens) and a **Camera Brain**. In the example it is
  `main_camera`. The brain shows the live **virtual camera** and blends
  when that changes.
- A **virtual camera** (**Virtual Camera** in the Inspector) is a shot:
  where a camera could be and what it looks at. The brain picks the
  enabled one with the highest **Priority**. `player_camera` (priority 10) follows Jac over the
  shoulder.
- A cutscene shot is a virtual camera that is **disabled**, so the brain
  never picks it on its own. A timeline's camera track switches to it
  while the scene plays and blends back when it ends.

The example's script `JacController` points view 0 at `main_camera` when
Jac appears (`kly_follow_camera(s, 0, "main_camera")`). Your own game does
the same once, in any script.

## Look at the intro

:::steps
### Open the cameras
Choose **View > Cameras**. The panel lists every virtual camera in the
loaded zones with its priority and field of view: `player_camera` and
`intro_camera` (marked `disabled`). Tick **Show camera gizmos**: the
viewport draws each camera's frustum, a line to what it looks at, and the
intro camera's dolly track.

### Look through a shot
Press **Look through** next to `intro_camera`. The viewport shows that
camera's view. Press **Release** (or **Free camera**) to get your own view
back.

### Open the intro's timeline
In the **Outliner**, select `intro`, the director. Choose **View >
Timeline**: it opens the director's timeline, `intro`. There is one row per
track, its header naming the track, its type and what it drives:

- `Shots (camera @brain)`: the shot, on the entity bound to the role
  `brain`
- `Dolly (property #...)`: the dolly camera's position along its track
- `Greeter (animation @greeter)`: the wave
- `Story (signal director)`: two signals

Clips are coloured bars with their ease-in and ease-out ramps shaded,
signals are flags and the property track's keys are diamonds. The end of the toolbar reads
`5.00 s  150 frames`.

### Scrub and preview
Drag in the ruler above the tracks. The greeter waves between 0.5 s and
3.5 s. Tick **Preview cameras**: the viewport now looks through the camera
track's shot, so scrubbing from 0 to 4 s slides the view down the dolly
track towards the greeter. The Cameras panel marks that camera
`(timeline)`.

### Play it
Press **Play** (F5). The intro runs when the game starts, because the
director's **Playing** box is ticked in the Inspector (the timeline was
made with **Play on start** ticked).
:::

:::shot look-cutscenes-cameras
The viewport in the Entrance Hall from under the ceiling behind the player start, showing the camera gizmos: the selected intro camera's frustum by the sitting room and the player camera's frustum behind the player start; the Cameras panel lists player_camera and intro_camera with Look through buttons
caption: Camera gizmos and the Cameras panel.
:::

The editor's previews put the viewport where a camera is and aim it.
Damping, collision, blends and the rest of the camera behaviour run in
Play.

## Make a dolly track

A dolly shot rides a **spline**, a curve you draw in the viewport.

:::steps
### Create the spline
Choose **View > Splines**. Type `greeting_dolly` in the name field and
press **+ New Spline**. The editor makes the spline with two points ahead
of the view, lists it and opens it. (**Tools > New Spline** does the same
with the name in the field.)

### Shape it
With **Edit points in the viewport** ticked:

- click a point to select it, and drag it to move it;
- **Ctrl**+click adds a point after the selected one;
- **Shift**+click on the curve inserts a point there;
- **Del** or **X** removes the selected point.

Tick **Snap to surfaces** to drop points onto the floor, raised by the
offset next to it (1.6 m puts the track at eye height). The point rows and
the fields below them edit the selected point by number: **Position** and
**Tilt** (the camera's roll at that point).

### Pick the curve type
**Type** is **Polyline** (straight lines), **Catmull-Rom** (a smooth curve
through every point) or **Bezier** (smooth, with handles you drag). With
Bezier, each point has a **Handles** mode:

| Handles | What it does |
| --- | --- |
| **Auto** | the editor keeps the curve smooth through the point |
| **Aligned** | the two handles stay in a line, each with a length of its own |
| **Free** | each handle moves on its own, for a sharp corner |

Dragging an Auto handle turns it Aligned. **Closed** joins the last point
to the first. **Length** shows the curve's length in metres.
:::

## Put a camera on it

:::steps
### Pick what the camera looks at
Select `greeter` in the Outliner. A new shot camera aims at the selected
entity.

### Create the camera
In the Splines panel (with `greeting_dolly` open), press **Create Dolly
Camera**. The editor adds `dolly_camera` at the start of the track:
disabled, a 50 degree field of view, with a **Dolly Camera** on the
spline and a **Camera Hard Look At** aimed at the greeter.

The same cameras come from the Edit menu (**Create Camera Brain**,
**Create Third-Person Camera**, **Create Dolly Camera**, **Create Look-At
Camera**) and from the Cameras panel's **+ Camera** list:

| + Camera | What you get |
| --- | --- |
| **Camera brain (main camera)** | `main_camera`: the camera a view renders, blending ease in-out over 1 s |
| **Third-person camera** | `player_camera`: priority 10, follows the player over the shoulder, turned by the `look_x` action, pulled in by walls |
| **Dolly camera** | `dolly_camera`: a disabled shot on the open spline, looking at the selected entity |
| **Look-at camera** | `look_at_camera`: a disabled shot where you made it, looking at the selected entity |

Each is one undo step, created in the active zone.

### Rename it
In the Inspector, type `greeting_camera` into the name field. Its
**Dolly Camera**'s **Position** (0 at the start of the track, 1 at the end) is
where it sits on the track; the timeline will animate it.
:::

## Build the timeline

:::steps
### Create it
In the Timeline panel press **+ New**, type `greeting`, tick **With a
director entity playing it**, untick **Play on start** and press
**Create**. The editor makes the timeline (5 seconds long), opens it, and
adds an entity named `greeting` with a director that plays it.

With **Play on start** ticked, the director's **Playing** box would be
ticked and the scene would run as soon as the game starts. Unticked, the
director waits for a script to start it with `kly_play`, as the one below
does. Its **Wrap** is **None**, so it stops at the end and hands the
camera back.

:::shot look-cutscenes-timeline-new
The Timeline panel's New popup: the name greeting, With a director entity playing it ticked and Play on start unticked, above the Create button
caption: A new timeline with a director that waits for a script.
:::

### Set the length
With nothing selected in the timeline, the inspector column on the right
edits the timeline itself: set **Duration** to 3.

### Add the shot
Choose **+ Track > camera**. Select `greeting_camera` in the Outliner,
click the new track's row, and press **+ Clip**: the clip uses the
selected camera. In the clip's inspector set **Start** 0, **Duration** 3,
**Ease In** 0.5 and **Ease Out** 0.8, both curves **Smooth**: the view
blends into the shot and back out to the player's camera.

A camera track drives a brain. Click the track's header and type `brain`
in its **Role**. Under **Director bindings** at the bottom of the
inspector, `brain` now has an entity field: pick `main_camera` (press the
picker button next to the field, then click `main_camera` in the
Outliner).

### Move the camera along the track
Choose **+ Track > property**. In its inspector, set **Guid** to
`greeting_camera` with the picker: the track drives that entity. Open
**+ Channel from the bound entity** and choose `KlyCamDolly.position [0]`.
Move the cursor to 0 s and press **+ Key at cursor**; set the key's value
to 0. Move the cursor to 2.5 s, press **+ Key at cursor** again and set
that key's value to 1. Tick **Preview cameras** and scrub: the view slides
along your spline.

### Add the wave
Choose **+ Track > animation**, give it the role `greeter`, and under
**Director bindings** pick the greeter for it. Select the greeter, pick
its wave clip in the **Animation** panel, then click the track and press
**+ Clip**: the clip is the greeter's current clip, at the cursor. Set its
**Start** to 0.2, **Ease In** and **Ease Out** to 0.3, and tick **Loop**
if the clip is shorter than the shot.

### Add a signal
Choose **+ Track > signal**, move the cursor to 1.5 s and press
**Signal**. In its inspector, name it `greeting_wave`. Tick
**Retroactive** on a signal that must fire even when the player skips
past it. The script below reacts to it.

### Save
With the Timeline panel focused, press **Ctrl+S**: it writes the timeline,
the spline and the zone with the director and the camera (from anywhere,
**File > Save All**, Ctrl+Shift+S, does the same).
:::

:::shot look-cutscenes-timeline-inspector
The Timeline panel on the example's intro timeline with its camera clip selected: its inspector on the right (start, duration, ease in and out with their curves, camera) and the Director bindings below it, brain bound to main_camera and greeter to the greeter
caption: A clip's inspector and the director's bindings.
:::

### Editing in the Timeline panel

- Drag a clip to move it, or onto another track of the same type. Drag
  its ends to trim it; the content stays where it is.
- Drag a signal flag to retime it.
- The magnet (**Snap to frames**) snaps to the timeline's frames.
- **Del** or **X** (with the Timeline focused), or the **Delete** button,
  removes the selected clip, signal or track; it never deletes the
  director entity. The box at the left of a track mutes it.
- **+ Clip** adds a clip at the cursor on the selected track: on an audio
  track the sound selected in the **Assets** panel, on a nested track the
  timeline selected there (or an empty clip whose **Asset** you set in
  the inspector).
- Double-click an animation clip to open it on its entity in the **Dope
  Sheet**, at the matching time.
- Every edit is one undo step.

What each track type does:

| Track | What it does |
| --- | --- |
| **camera** | switches the bound brain to the clip's camera; overlapping clips blend between shots |
| **animation** | plays clips on the bound character over its animation graph, with a **Weight**, or **Additive** |
| **property** | keys number fields of the bound entity |
| **activation** | shows the bound entity while a clip covers the time; **Post** (**Keep**, **Inactive**, **Active**) says what happens after |
| **audio** | plays sounds, with a **Volume** |
| **signal** | named markers your game code can react to |
| **nested** | plays another timeline with the same bindings |

A track is bound by a **role** (a name the director's bindings resolve, so
one timeline can be reused with other actors), by a fixed entity
(**Guid**), or, with neither, to the director's own entity.

## Start it from a script

The trigger is a component script: put it on an entity where the scene
should start, pick the director, and it plays the scene once when the
player comes close. Jump skips it.

:::steps
### Create the script
Make an entity where the player should trigger the scene (**Edit > Create
Entity**, then move it there). In the Inspector choose **Add Component >
New Script...**, type `CutsceneTrigger` and press Enter. The editor writes
`scripts/CutsceneTrigger.c` and opens it in the **Code** panel.

### Write it
Replace the file's text with:

:::snippet snippets/look-cutscenes-trigger.c#script
:::

Save (Ctrl+S). The editor builds the script and adds the component to the
entity.

### Pick the director
In the Inspector, set **Cutscene Trigger**'s **Director** to the
`greeting` entity with the picker, and **Radius** to 1.5.

### Play
Press **Play** (F5) and walk Jac to the spot. The view blends into the
dolly shot, the camera slides along the track, the greeter waves, and
after 3 seconds the view eases back to the player's camera. The
**Console** shows `[CutsceneTrigger] the greeter waves` at the signal,
then `[CutsceneTrigger] cutscene finished`.
:::

The script uses these calls from the script API:

| Call | What it does |
| --- | --- |
| `kly_play(s, director)` | starts the director, from the start if it had finished |
| `kly_skip(s, director)` | jumps to the end; signals marked retroactive still fire |
| `kly_playing(s, director)` | whether it is playing now |
| `kly_signal_fired(s, "name", director)` | whether that director fired the signal this tick (director 0: any director) |
| `kly_timeline_signal(s, i, &name, &director)` | the i-th signal fired this tick and its director, false past the last: for a script that handles many signals |
| `kly_follow_camera(s, view, "main_camera")` | makes a view render a camera brain |

`kly_playing` is also how the example freezes Jac during the intro:
`JacController` sets `frozen` while `kly_playing(s, kly_find(s, "intro"))`.

A signal is seen by every script on the tick it fires, and only then: to
remember it, set a field. To react to the end of a scene, watch
`kly_playing` as the script above does, or put a signal at the end.

A director's state (its time, whether it plays) is saved with the game, so
a game saved mid-scene resumes where it was.

## More camera components

Add these to a virtual camera with **Add Component**. A camera uses one
**body** (where it is) and one **aim** (where it looks):

| Component | Kind | What it does |
| --- | --- | --- |
| **Dolly Camera** | body | rides a spline; **Position** 0 to 1, or **Auto Dolly** to the point nearest the follow target |
| **Third Person Camera** | body | over the follow target's shoulder, turned by input, pulled in by walls |
| **Orbital Camera** | body | circles the follow target, turned by input |
| **Framing Camera** | body | keeps the follow target at a point on screen |
| **Follow Camera** | body | an offset from the follow target |
| **Camera Hard Look At** | aim | looks straight at the look-at target |
| **Camera Composer** | aim | keeps the target in a screen zone, easing it back |
| **Camera Group Framing** | aim | frames a group of targets (**Camera Target Group**) |
| **Camera Deoccluder** | extra | keeps the target in sight when something gets in the way |
| **Camera Confiner** | extra | keeps the camera inside a box or volume |
| **Camera Noise** | extra | handheld shake |

A **Damping** time works as in Cinemachine: after that many seconds the
camera has covered nearly all the way to where it should be; 0 is instant.

The brain's **Default Style** and **Default Time** say how it blends when
the live camera changes. The Inspector shows the styles by name: **Cut**,
**Linear**, **EaseInOut**, **EaseIn**, **EaseOut**, **HardIn**,
**HardOut** and **Custom** (a curve of your own). Rules in its **Blends**
list override that for particular pairs of cameras.

## Troubleshooting

**The Timeline panel says "Select a director, or pick a timeline".**
Nothing is open. Select a director entity, or pick a timeline from the
list next to **+ New**.

**"No director plays this timeline" under Director bindings.** Select an
entity, add a **Director** and set its **Timeline**, or create the
timeline with **With a director entity playing it** ticked.

**The scene plays but nothing moves.** A track whose role isn't bound
drives nothing. Every role the timeline uses is listed under **Director
bindings** and needs an entity.

**The camera doesn't change.** The camera track must drive the entity with
the **Camera Brain** (the `brain` role, bound to `main_camera`), and view 0
must follow that brain (`kly_follow_camera`, which the example does in
`JacController`).

**The scene plays as soon as the game starts.** The director's **Playing**
box is ticked (the timeline was made with **Play on start**). Untick it
and start the scene from a script.

**The scene never starts.** The director's **Playing** box is unticked
and no script calls `kly_play` on it, or the script's **Director** field
is empty.

**A signal never reaches the script.** Check the name's spelling and the
director passed to `kly_signal_fired` (0 accepts any). A skipped scene
fires only the signals marked **Retroactive**.

**The scene plays once and never again.** The trigger fires once per game
(`fired` is saved). `kly_play` restarts a finished director from the
start.

## Next

- [Animation graphs](look/anim-graphs): the animator the animation tracks
  play over.
- [8. The intro cutscene](walkthrough/cutscene): the intro, built step by
  step.
- [Saves](gameplay/saves): what a save keeps.
- The [`.ktimeline`](reference/formats#ktimeline) and
  [`.kspline`](reference/formats#kspline) file formats are in Reference >
  File formats.
- See the reference: [Timeline](editor-tools/timeline), [Cameras](editor-tools/cameras), [Splines](editor-tools/splines).
