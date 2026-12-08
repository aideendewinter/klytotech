---
title: Timeline
summary: Every control of the Timeline panel, the editor's cutscene tool: tracks, clips, signals, the inspector column, New and camera previews.
---

The **Timeline** panel edits timelines: a cutscene's camera shots,
character animation, keyed values, sounds and named signals, laid out on
tracks over time. A timeline is played in the game by an entity with a
**Director** component. It works like Unity's Timeline window, or
Blender's Sequencer and NLA together. There is no separate cutscene tool:
the Timeline panel is where you make cutscenes, with the
[Cameras](editor-tools/cameras) and [Splines](editor-tools/splines)
panels for the shots.

:::shot tools-timeline
The Timeline panel on the intro cutscene: the Shots, Dolly, Greeter and Story tracks, the wave clip on the Greeter track selected, the cursor at 1.6 s, and the inspector column on the right with the clip's settings and the Director bindings, brain bound to main_camera and greeter to the greeter
caption: The Timeline panel.
:::

## Open it

- Choose **View > Timeline**. It is open by default, docked at the
  bottom of the editor.
- Select an entity with a **Director**: its timeline opens.
- Double-click a `.ktimeline` file in the **Assets** panel.
- Choose **Tools > New Timeline**, or press **New** in the panel (below).
- Pick a timeline in the list in the panel's toolbar.

With nothing open the panel says *Select a director, or pick a
timeline*, followed by `(assets/**/*.ktimeline)`.

## Toolbar

From left to right. Everything after the timeline list appears only
while a timeline is open.

| Control | What it does | Options / default |
| --- | --- | --- |
| **New** | Opens the new-timeline box (below). | |
| Timeline list | The open timeline; pick another one by name. | *No timeline* |
| **Track** | Adds a track of the type you pick, named after it (*Animation 1*). | **animation**, **activation**, **property**, **audio**, **camera**, **signal**, **nested** |
| **Clip** | Adds a 1 s clip at the cursor on the selected track. On an animation track it is the clip open in the [Animation panel](editor-tools/animation); on a camera track, the selected entity if it is a virtual camera. Works on animation, activation and camera tracks only. | |
| **Signal** | Adds a signal named `signal` at the cursor. Works on a signal track only. | |
| **Delete** | Deletes the selected clip, else the selected signal, else the selected track. | |
| **Snap to frames** (magnet) | Clips and signals you drag land on whole frames. | on |
| **Preview cameras** | The viewport looks through the camera that the timeline's camera track shows at the cursor, so scrubbing previews the shots. | off |
| Length | The timeline's length, in seconds and in frames. | |

### New timeline

| Control | What it does | Default |
| --- | --- | --- |
| Name box | The name; the file is `assets/cutscenes/<name>.ktimeline`. | empty (makes `cutscene`) |
| **With a director entity playing it** | Also creates an entity, named after the timeline, in the active zone, with a **Director** that plays it. | off |
| **Play on start (else a script starts it with kly_play)** | Ticks the director's **Playing** box, so the timeline plays as soon as the game starts. Only with a director. | on |
| **Create** | Makes the timeline, 5 seconds long at the project frame rate, and opens it. | |

**Tools > New Timeline** uses the same settings.

## Tracks and lanes

Each track has a header on the left and a lane on the right.

- The header has a colour strip for the track type, a box that mutes the
  track, and the track's name with its type and what it drives: an entity
  name, `#` and an entity id, `@` and a role, or `director` (the
  director's own entity). Click the header to select the track.
- Clips are bars, with their ease-in and ease-out ramps shaded. Signals
  are flags. Keys of property tracks are diamonds.
- A line in the warning colour marks the end of the timeline.
- The ruler at the top shows time; click or drag in it to move the time
  cursor. The cursor is shared with the other animation panels.

What each track type does:

| Track | What it does |
| --- | --- |
| **animation** | Plays clips on the bound character, over its animation graph. |
| **activation** | Shows the bound entity while a clip covers the time. |
| **property** | Keys number, bool and vector fields of the bound entity. |
| **audio** | Plays sounds. |
| **camera** | Switches the bound camera brain to each clip's virtual camera, blending where clips overlap. |
| **signal** | Named markers your scripts react to. |
| **nested** | Plays another timeline. |

Below the lanes, a selected clip is summed up: its start, duration, clip
in and ease times. On an animation track it adds *(double-click: edit the
clip)*.

## Mouse

| Action | What it does |
| --- | --- |
| Click | Selects the track, clip or signal under the mouse. |
| Drag a clip | Moves it in time, or onto another track of the same type. |
| Drag a clip's end | Trims it. |
| Drag a signal | Retimes it. |
| Double-click an animation clip | Selects the entity the track drives, opens the clip in the Animation panel and the [Dope Sheet](editor-tools/dope-sheet), with the cursor at the matching time. |
| Click or drag in the ruler | Moves the time cursor. |
| Mouse wheel | Zooms time. |
| Middle-drag | Pans. |

## Inspector column

The inspector column edits what is selected. It sits to the right of the
lanes when the panel is wide enough (about 840 pixels), otherwise below
them. Hover a label to see the name used in the file.

**Nothing selected: the timeline.**

| Field | What it does | Range |
| --- | --- | --- |
| **Name** | The timeline's name. | |
| **Duration** | Its length, in seconds. | 0 to 36000 |
| **Fps** | Its frame rate. | 1 to 1000 |
| **Guid** | Its id (read-only). | |

**A track.**

| Field | What it does | Tracks |
| --- | --- | --- |
| **Name** | The track's name. | all |
| **Role** | A name the director binds to an entity, so the timeline can be reused with other actors. Setting a role clears **Guid**. | all |
| **Guid** | A fixed entity to drive, chosen with the picker. Picking one clears **Role**. | all |
| **Binds** | Shown with neither: the track drives *the director's own entity*. | all |
| **Weight** | How strongly the track applies. | animation, property (0 to 1) |
| **Additive** | Adds the animation on top instead of replacing it. | animation |
| **Post** | What happens to the entity after the last clip: **Keep**, **Inactive** or **Active**. | activation |
| **Clip Local Curves** | The keys play inside the track's clips, timed from each clip's start (once per pass when the clip loops), instead of on the timeline's own time. | property |

A property track also has **Channels**: a row per keyed field with its
key count; **Channel from the bound entity** to add a field of the bound
entity (*Bind the track first (role or GUID)* when it has no binding);
a path box, an index box and **Add** to type a field by hand. For the
selected channel: **Key at cursor**, **Channel** (with a trash icon:
removes the channel), and a row per key (time and value) with an **x**
button to delete it.

**A clip.**

| Field | What it does | Tracks |
| --- | --- | --- |
| **Name** | The clip's name. | all |
| **Start** | When it starts, in seconds. | all |
| **Duration** | How long it lasts. | all |
| **Clip In** | How far into its content it starts. | not camera, activation |
| **Speed** | Playback speed. | animation, audio, nested, property (0.01 to 100) |
| **Loop** | Repeats the content to fill the clip. | animation, audio, nested, property |
| **Ease In**, **Ease In Curve** | Blend-in time and its shape: **Linear**, **Smooth**, **Ease in**, **Ease out**. | all |
| **Ease Out**, **Ease Out Curve** | The same at the end. | all |
| **Asset** | The animation clip, sound or nested timeline it plays. | animation, audio, nested |
| **Camera**, **Camera Role** | The virtual camera of the shot, as an entity or a role. | camera |
| **Volume** | Loudness. | audio (0 to 4) |

**A signal:** **Name**, **Time**, **Payload** (a text), **Value** (a
number) and **Retroactive** (fires even when the scene is skipped past
it).

**Director bindings**, always at the bottom, lists the director playing
this timeline and an entity picker for every role its tracks and camera
clips use. Without a director it says *No director plays this
timeline...* and how to add one.

## Shortcuts

| Key | What it does | When |
| --- | --- | --- |
| **X** | Deletes the selected clip, signal or track. | Timeline focused, not typing |
| **Ctrl+S** | Saves timelines and the other documents. | Timeline focused |
| **Ctrl+Z**, **Ctrl+Y** | Undo, redo. | anywhere |
| **Alt+A** | Play or pause. | anywhere, not typing |

## Files and undo

- **New** writes `assets/cutscenes/<name>.ktimeline` at once (with `_2`,
  `_3`, ... when the name is taken). Your edits are written when you save.
- The director entity **New** makes is part of the zone, saved with the
  scene.
- Every edit is one undo step. Undo removes a director entity made by
  **New**, but not the timeline file.

The file format is in [Reference > File
formats](reference/formats#ktimeline).

## Limitations

- **Del doesn't delete timeline items.** It deletes the selected entity,
  often the director, since selecting a director opens its timeline. Use
  **X** or the **Delete** button. See [Known
  issues](reference/known-issues).
- **Clip does nothing on audio, nested, property and signal tracks**, and
  doesn't say so; you can't add sound or nested-timeline clips in the
  editor yet. **Signal** likewise does nothing unless a signal track is
  selected. See [Known issues](reference/known-issues).
- **Double-clicking an animation clip opens the Dope Sheet only**, not the
  Graph Editor. See [Known issues](reference/known-issues).
- **Key rows don't show their units**: the two numbers are seconds and
  value. See [Known issues](reference/known-issues).
- **Ctrl+S in the Timeline saves the timeline but not the zone**, so a new
  director entity needs **File > Save All**. See [Known
  issues](reference/known-issues).

## See also

- [Cutscenes and cameras](look/cutscenes): build a cutscene step by step.
- [8. The intro cutscene](walkthrough/cutscene): how the example's intro
  was made.
- [Cameras](editor-tools/cameras) and [Splines](editor-tools/splines): the
  shots and their tracks.
- [Dope Sheet](editor-tools/dope-sheet): edit an animation clip from the
  timeline.
