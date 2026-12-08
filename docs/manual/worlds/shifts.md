---
title: Author a world shift
summary: Pair two worlds, design a shift effect in the Effects panel, and shift the player between worlds from a script.
time: 25 minutes
needs: The example project open in the editor; Your first script
---

A **world shift** moves the player (or anything else) from one world to
another with a blend between the two views: the material and spectral
realms of *Soul Reaver*, a dream, a memory, a time jump. There is no
doorway. Between two **paired** worlds, which are laid over each other,
the player stays at the same spot and the shift starts instantly.

The example has one: walk into the Meadow's pond and Jac dies, dissolving
into the Spirit world's version of the Entrance Hall. In this guide you
look at how that works, design an effect of your own, and write a script
that shifts between the house and its spirit twin at the press of a key.

:::shot pond
The pond in the Meadow: reeds, stones, shader-graph water, and the portal beyond
caption: The pond is the example's death zone: walk in, and Jac shifts to the Spirit world.
:::

## The example's death shift

:::steps
### Try it
Press **Play**, walk through the Entrance Hall's portal into the Meadow
and on into the pond. The Console says *Jac died (1); shifting to Spirit*
and the picture dissolves into the Spirit Hall: a floor and four pillars
where the Entrance Hall stands in the Main world. When the blend ends,
Jac is alive again.

### Find the death zone
Stop the game (**Shift+F5**), go to the **Meadow** and select
`death_by_the_pond` in the Outliner. Its **Jac Death Zone** script has:
- **Half Extents**: the size of the box, drawn round the object in the
  viewport with a handle on each face to drag;
- **Respawn Zone**: the zone to wake up in, picked from every zone of the
  project;
- **Respawn Pos**: where in that zone; the pick button next to it jumps to
  the zone so you can click the spot;
- **Effect**: the shift effect, `fx/shift_death.kfx`;
- **Duration**: how long the blend takes, in seconds.
:::

:::shot worlds-shifts-spirit-hall
The editor on the Spirit world: the Zone Map shows Spirit Hall, Spirit Gallery and Spirit Library in a row with Spirit Hall active, and the viewport shows its four pillars
caption: The Spirit world's zones cover the same cells as the Main world's Entrance Hall, Gallery and Library.
:::

The script is short. Each tick it checks whether the player is inside the
box, and if so shifts them with one call (`examples/jac/scripts/JacDeathZone.c`):

```c
KlyShift sh = kly_shift_to(s, player, self->respawn_zone, self->respawn_pos, self->effect, self->duration);
```

`kly_shift_to` waits until the destination is loaded, moves the player and
the camera, and plays the effect. A second script, **JacVitals**, waits
for the shift to finish (`kly_shift_done`) before bringing Jac back.

## Paired worlds

The Meadow and the Spirit world aren't paired, so the death shift names
an exact place to land. *Main* and *Spirit* **are** paired: the same cell
size, laid over each other, so every spot in the house has a spot in the
spirit house, and a shift can keep the player exactly where they are.

Pairs are set in **File > Project Settings...**, under **World pairs**:
pick **Pair world A** and **Pair world B** and press **Pair**. Each world
can have one partner, and paired worlds share a cell size (pairing two
worlds of different sizes is refused). **Mirror** says how ready the
partner is kept:

- **prefetch**: the partner's zones are read into memory, ready to appear
  at once;
- **lod**: the partner's zones are also drawn, simplified.

Either way a shift into the partner starts on the tick you ask for it.
**Unpair** removes a pair.

To work on the partner world, switch to it in the breadcrumb: the same
cells, the other world's content.

## Design an effect

:::steps
### Open the Effects panel
Choose **View > Effects**. Pick `fx/shift_death.kfx` under **Effect** to
see the example's.

### Make a new effect
Type `shift_spirit` in the field next to **New Effect** and press it. The
panel opens `assets/fx/shift_spirit.kfx`, a dissolve.

### Pick a composite
**Composite** is how the two views blend:
- **crossfade**: a plain fade;
- **dissolve**: a noisy, burning-paper transition;
- **radial-wipe**: a circle growing out from the player;
- **heat-haze**: a shimmering, distorted fade;
- **custom**: a shader of your own (below).

Pick **radial-wipe**, and set **Duration** to `0.8` s.

### Shape the curve
Under **Curves**, **t** drives the blend from the world you leave (0) to
the one you arrive in (1). Each key has a time, a value and how it
reaches the next (linear, step or smooth); **+ Key** adds one. Shape it to
ease in, hold, or snap. **+ strength** adds a curve the composite uses for
its own parameter.

### Shake the camera (optional)
**+ shake** adds a camera shake curve: 0 is still, 1 a strong shake. Key
it up early in the blend and back to 0 by the end. **+ fov** adds a curve
of degrees added to the camera's field of view: a negative dip pulls the
view in. The game applies both to the player's camera during the shift,
and the viewport preview to its own. The shake is the same on every run,
so a replay shows it the same way.

### Tint the spirit side
Under **Post (per world)**, press **+ Post**, pick **Spirit** as
**World**, and set **Desaturate** `0.6` and a pale blue **Tint**. While
the blend runs, the Spirit world's view is washed out and tinted, fading
in with the blend.

### Preview it
Tick **Preview in viewport**: the viewport blends between the scene and
the sky with your effect, looping over its duration, with its camera
shake and field of view. Untick **Loop** to scrub through it by hand.

### Save
Press **Save** in the panel (or **Ctrl+Shift+S**).
:::

:::shot worlds-shifts-effect
The Effects panel on fx/shift_death.kfx: the effect picker, Preview in viewport ticked, the composite set to dissolve, its t curve and a Post entry for the Spirit world, beside the viewport showing the Entrance Hall half dissolved into the sky
caption: The Effects panel, previewing the death shift's dissolve halfway through.
:::

**Cues** fire once when the blend passes their time (0 to 1). **+ Cue**
adds one, starting with `sfx/` for you to finish. A cue that names a sound
in your project's `assets/` folder plays it: `sfx/shift_whoosh` plays
`assets/sfx/shift_whoosh.wav` (or `.ogg`, `.mp3`, `.flac`), and so does
the full name with its extension. Every cue, sound or not, also reaches
your scripts' `on_shift` callback, so a cue such as `burst` can start a
particle effect at the right moment. The preview fires each cue as it
passes it: its name shows next to the preview's time, and a sound cue
plays.

## Shift with a key

:::steps
### Add an input action
Open **View > Input Map**. Type `spirit` in the action name field, press
**Add button**, then **Capture binding** under it and press **T**. A toast
says *Bound key "T" to spirit*.

### Write the script
Choose **File > New Script...**, name it `SpiritSight` and press Enter.
Replace the code in the **Code** panel with:

:::snippet snippets/worlds-shifts.c#script
:::

Save (**Ctrl+S**). The script builds; errors show in the **Problems**
panel. It doesn't need to be on any object: `.player = true` adds it to
the player when the game starts.

### Play and press T
Press **Play**. In the Entrance Hall, press **T**: the Spirit Hall wipes
in from Jac outwards, and Jac stands on the same spot of the spirit floor.
Press **T** again to go back.
:::

### What the script does

`s->game->world_shift` asks for a shift with these settings:

| Setting | Meaning |
| --- | --- |
| `to_world` | The world to go to. |
| `position` | `KLY_SHIFT_SAME_POSITION` (paired worlds), or a place in the other world. `kly_shift_to` takes a zone and a spot in it instead. |
| `effect` | The effect's asset; 0 is a plain crossfade. |
| `duration_s` | Seconds; 0 uses the effect's **Duration**. |
| `on_ready` | `KLY_SHIFT_WAIT` waits for the destination to load; `KLY_SHIFT_FORCE` goes at once. |
| `flags` | `KLY_SHIFT_CARRY_ATTACHED` brings the camera and anything attached along. |

From the first tick of the blend the player is in the new world: physics,
scripts and input all happen there, and the old world is only drawn.
Blends run on game time, so a recorded session replays the same shift on
the same ticks, and a game saved mid-shift resumes mid-shift.

## More effects

- **Morphing geometry.** A mesh can morph into a partner mesh during a
  shift: a ruined wall into a whole one. In your modelling tool, give the
  mesh the custom property `kly_morph_pair` naming the partner mesh, in
  the same file, with exactly the same vertices in the same order.
- **A custom composite.** Choose **custom** and type a shader name in
  **Shader**: a Slang file `NAME.slang` in the project's `shaders/` or
  `assets/` that blends the two views. See
  [Shader-graph materials](look/shader-graphs) for shaders in Klytotech.

## Troubleshooting

| You see | What to do |
| --- | --- |
| *Paired worlds must share a cell size* | Give both worlds the same **Cell size** in World Settings first (changing one changes its partner's too, once paired). |
| *... is already paired with ...* | Each world has one partner. **Unpair** first. |
| *shift: ... keeps the position only between worlds with the same cell size; give a target* in the Console | Same-place shifts need paired worlds. Use `kly_shift_to` with a zone and a spot. |
| *shift: entity ... is already shifting* | One shift at a time per object: wait for `kly_shift_done`, as the script does. |
| *shift: effect ... not found; using crossfade* | The effect's path is wrong or the file has an error; open it in the Effects panel. |
| A cue plays no sound | The name doesn't match a sound's path under `assets/` (without `assets/`, with or without the extension). Check it in the **Assets** panel. |
| The shift never starts | The destination spot has no zone in the other world, so it never loads. Pick a spot inside a zone. |

See the reference: [Effects](editor/effects) lists every control.

## Next

- [Link worlds with a portal](worlds/portals): move between worlds through a doorway instead.
- [5. Death and the Spirit world](walkthrough/spirit): the walkthrough's version of this shift.
- [Make a world of zones](worlds/zones): worlds, cell sizes and what loads with what.
- [Deterministic replays](gameplay/replays): shifts replay tick for tick.
