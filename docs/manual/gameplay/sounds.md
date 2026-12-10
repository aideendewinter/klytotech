---
title: Play sounds from scripts
summary: Place a looping sound with the Sound Emitter component, play one-shots, music and positioned sounds from a script, and change their volume and pitch, all in a way that saves and replays.
time: 20 minutes
needs: Scripts and components (gameplay/components)
---

In this guide you place a humming machine that loops by itself, then
write a script that starts music when the game starts, rings a chime when
the player walks into a room and dips the music while they are there.

Sounds are audio assets: `.wav`, `.ogg`, `.mp3` or `.flac` files under
`assets/`. Drop a few into an `assets/sounds` folder from your file
manager; they show up in the **Assets** panel under **Audio**.

## Place a sound without code

The **Sound Emitter** component plays a sound from its entity, like
Unity's Audio Source or Godot's AudioStreamPlayer3D.

:::steps
### Add the emitter
Select an entity in the hall (a crate will do), then **Add Component >
Sound Emitter**. It starts with **Volume** 1, **Autoplay** and
**Spatial** on, heard from 1 m (**Min Distance**) out to 30 m (**Max
Distance**).

### Pick the sound
Drag a sound from the Assets panel onto the **Sound** field, or click the
field and pick one. Tick **Loop**. While the entity is selected, the
viewport shows two spheres around it: the solid one is **Min Distance**,
the dashed one **Max Distance**.

### Play
Press **F5** and walk towards the crate and away: the hum gets louder and
quieter, and moves between your ears as you turn.
:::

:::shot editor-sound-emitter
A Sound Emitter on an entity in the Entrance Hall, selected: the Inspector shows its Sound, Bus, Volume, Pitch, Loop, Autoplay, Spatial and distance fields; the viewport shows its 2 m and 6 m spheres
caption: A **Sound Emitter** in the Inspector, and its distance spheres in the viewport.
:::

The emitter's fields:

| Field | What it does |
| --- | --- |
| **Sound** | The audio asset. |
| **Bus** | Which volume control it is under: *Effects*, *Music*, *Ambience*, *Voice* or *Interface*. |
| **Volume** | 1 plays the file as it is, 0.5 at half, 0 silent. |
| **Pitch** | Playback speed: 2 is an octave up and twice as fast; 0 counts as 1. |
| **Loop** | Plays until stopped. Without it, the sound plays once each time it starts. |
| **Autoplay** | Starts when the game starts, or when the entity is made. |
| **Spatial** | Heard from the entity's position. Off, it sounds the same in both ears (music, a radio in your hand). |
| **Min Distance**, **Max Distance** | Full volume inside the first; quieter with distance up to the second. 0 means 1 m and 100 m. The viewport draws both as spheres around the selected entity (solid: min, dashed: max) when **Spatial** is on. |
| **Playing** | Whether it plays now (shown while the game runs). |

A script starts or stops an emitter with `kly_sound_emitter_play(s, e)`
and `kly_sound_emitter_stop(s, e)`. A looping emitter is saved with its
entity: after loading, or when its zone streams back in, it plays on from
where the sound would be.

## Play sounds from a script

:::steps
### Make the room's trigger
Select the hall's sensor (or add an entity with **Rigid Body**, its
**Sensor** ticked, and a box **Collider** around the doorway; see
[Physics queries and triggers](gameplay/physics)).

### Write the script
Choose **Add Component > New Script...**, name it `Chime`, and replace
the file with:

:::snippet snippets/gameplay-sounds.c#script
:::

### Pick the sounds
Save. The Inspector shows the script's **Chime** and **Music** fields:
drag a short sound onto **Chime** and a long one onto **Music**.

### Play
Press **F5**. The music starts; walk through the doorway and the chime
rings from it while the music dips, and comes back as you walk out.
:::

### What just happened

Each `kly_sound_*` call returns a **handle** (`KlySound`), a number you
keep in a field to change or stop that sound later. These are the calls:

| Call | Plays |
| --- | --- |
| `kly_sound_play(s, asset, volume)` | Once, in both ears, on the *Effects* bus. |
| `kly_sound_play_on(s, e, asset, volume)` | Once, from entity `e`, following it as it moves. |
| `kly_sound_play_at(s, pos, asset, volume)` | Once, from a point in this entity's zone. |
| `kly_sound_loop(s, asset, volume)` | Looping, in both ears, on the *Effects* bus. |
| `kly_music_play(s, asset, volume)` | Looping, in both ears, on the *Music* bus. |
| `kly_sound_play_desc(s, &desc)` | Anything else: a looping sound on an entity, the *Ambience* bus, a pitch, distances (`KlySoundDesc`). |

| Call | Does |
| --- | --- |
| `kly_sound_stop(s, h)` | Stops it. |
| `kly_sound_set_volume(s, h, v)`, `kly_sound_set_pitch(s, h, p)` | Changes a playing sound. |
| `kly_sound_looping(s, h)` | Whether a looping sound still plays. |
| `kly_sound_set_bus_volume(s, bus, v)`, `kly_sound_bus_volume(s, bus)` | A whole bus: `KLY_SOUND_MUSIC`, `KLY_SOUND_EFFECTS`, ... |

`kly_asset_of(s, "sounds/chime.wav")` gives a sound by its path when you
don't want a field for it.

A looping sound on an entity stops when the entity is destroyed or its
zone unloads. For a sound that should come back with its zone, use a
**Sound Emitter**.

## Fade the music out

Change a volume a little every tick. A field counts the time, so the fade
is saved and replayed like any other state:

:::snippet snippets/gameplay-sounds.c#fade
:::

Set `left` to `2` to start it.

## Sounds, saves and replays

A sound call is part of the game, like moving an entity: the same calls
happen at the same ticks in a [replay](gameplay/replays), on any number
of threads, and the handles are the same numbers. What you hear is not:
the speakers never change the game, and a game running without sound
(a test, a server) behaves the same.

The player's **Master volume** (the options screen's **Audio** section,
and **Project Settings > Default player settings > Audio** for the
starting value) scales everything the game plays. It is a setting, not
part of the game: it is never saved with a game or recorded in a replay,
and scripts' bus volumes sit under it.

A [save](gameplay/saves) keeps the looping sounds that play and the bus
volumes; after loading, each loop plays on from where it was in the
sound. A one-shot that was playing when you saved isn't played again.

## Troubleshooting

**Nothing plays.** The **Sound** field is empty, or **Volume** is 0. In
`kly_sound_play_desc`, `volume` must be set: 0 is silent there.

**A spatial sound is silent.** The camera is further than **Max
Distance** (select the entity to see its spheres), or in another world.

**Everything is quiet.** **Master volume** is low in the player's
settings (in the editor: **Project Settings > Default player settings >
Audio**, which Play uses).

**The music stops after a load.** It was started in `on_update` every
time the game started: start it in `on_start` (which a loaded game
doesn't run again) and keep the handle in a field.

## Next

- [Saves](gameplay/saves): a save menu for your game.
- [Deterministic replays](gameplay/replays): record a session and play it back.
- [Scripting reference](gameplay/scripting): every call.
