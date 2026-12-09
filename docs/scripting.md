# Scripting

Gameplay in Klytotech is written as **component scripts**, in C. A script
is one file in your project's `scripts/` folder that adds one component:
its **fields**, which the Inspector shows and your levels and saves store,
and the **callbacks** it wants, such as `on_start` and `on_update`. If
you've written a `MonoBehaviour` in Unity or a node script in Godot, it's
the same idea. There's no registration code to write: the editor builds
every file in `scripts/` for you, and reloads it when you save.

The full reference is the comment at the top of `kly/script.h`; in the
Code panel, hover over a name for its documentation, or press **F12** to
open its declaration.

## Your first script

1. Select an entity, press **Add Component** in the Inspector and choose
   **New Script...**. Type a name, say `Door`, and press **Enter**.
2. The editor writes `scripts/Door.c` with every common callback ready to
   fill in, opens it in the **Code** panel, builds it and adds the
   component to the entity.
3. Write your code and press **Ctrl+S**. The script rebuilds and reloads,
   even while the game is playing, and every entity keeps its values.
4. Press **F5** to play.

Here's a door that slides open when the player comes close:

```c
/* scripts/Door.c */
#include "kly/script.h"

/* The fields: shown in the Inspector, saved with the level. */
#define DOOR_FIELDS(F)                                       \
    F(float, radius, KLY_RANGE(0, 100) KLY_UNITS("m"))       \
    F(float, open_height, KLY_UNITS("m"))                    \
    F(float, openness, KLY_READ_ONLY)
KLY_SCRIPT(Door, DOOR_FIELDS, on_update)          /* the callbacks it uses */
KLY_DEFAULTS(Door, .radius = 3, .open_height = 2.5f)

static void Door_on_update(KlyScript *s, Door *self, float dt) {
    bool near = kly_distance(s, kly_self(s), kly_player(s)) < self->radius;
    /* 0 is closed, 1 is open: open over one second, close the same way */
    self->openness = near ? fminf(self->openness + dt, 1) : fmaxf(self->openness - dt, 0);
}
```

## The parts of a script

- **`#define DOOR_FIELDS(F)`** lists the fields, one `F(type, name,
  options)` per line, each line but the last ending in `\`.
- **`KLY_SCRIPT(Door, DOOR_FIELDS, on_update)`** makes the component
  `Door` and names the callbacks it uses. Each callback is a `static`
  function called `Door_<callback>`. Forget to write one you listed and
  it's a compile error; write one you didn't list and it never runs (the
  compiler warns you).
- **`KLY_DEFAULTS(Door, ...)`** (optional) sets the values a new `Door`
  starts with, in the editor too.
- **`KLY_SCRIPT_OPTIONS(Door, .order = -10, .player = true)`** (optional):
  `order` runs this script before others (lower first; the default is 0,
  then by name), and `player` adds it to the player automatically when the
  player appears, as the example does for its controller.

Every script also gets an **Enabled** checkbox (`enabled`), like Unity's: clear it
(in the Inspector, or `self->enabled = false` in code) and the script
stops getting updates and contacts until it's enabled again.

## Fields

| Field | In the Inspector |
| --- | --- |
| `F(float, speed, KLY_NONE)` | A number you drag. `int32_t`, `uint32_t` and `double` work too. |
| `F(bool, locked, KLY_NONE)` | A checkbox. |
| `F(KlyString, message, KLY_NONE)` | A line of text. |
| `F(KlyVec3, offset, KLY_UNITS("m"))` | X, Y and Z. |
| `F(KlyVec4, tint, KLY_COLOR)` | A colour picker. |
| `F(uint32_t, mode, KLY_ENUM("Idle Patrol Chase"))` | A list to pick from (saved as 0, 1, 2). A name can set its number: `"Idle Alert=10 Chase"`. |
| `F(uint64_t, target, KLY_ENTITY_GUID)` | Pick another entity, in the viewport or the Outliner. The field holds its GUID: get the entity with `kly_by_guid(s, self->target)` (0 while it isn't loaded). |
| `F(KlyEntity, target, KLY_ENTITY_REF)` | The same picker, holding the entity's handle itself. Zone files and saves store it as the GUID and turn it back into a handle on load; it reads 0 once the entity is gone. Inside a [prefab](gameplay/prefabs), use this kind to point at the prefab's own entities. |
| `F(uint64_t, sound, KLY_ASSET_REF_OF("audio"))` | Pick an asset of that kind, or drop one from the Assets panel (`"model"`, `"image"`, `"kmat"`, `"kfx"`, ...). |
| `F(uint64_t, zone, KLY_ZONE_REF)` | Pick a zone, from a list or on the Zone Map. |
| `F(KlyVec3, spot, KLY_POINT)` | A position you click in the viewport. |
| `F(KlyVec3, size, KLY_HALF_EXTENTS)` | A box around the entity with handles you drag in the viewport. |

Options combine with spaces: `KLY_RANGE(0, 10) KLY_UNITS("m/s")`.

| Option | Effect |
| --- | --- |
| `KLY_RANGE(lo, hi)` | Limits the value in the Inspector. |
| `KLY_UNITS("m")` | Shows the unit. |
| `KLY_READ_ONLY` | Shown, but not editable: good for state you want to watch. |
| `KLY_HIDDEN` | Not shown: state only the script needs. It's still saved. |
| `KLY_TRANSIENT` | Not saved either (use with `KLY_HIDDEN`). |
| `KLY_DISPLAY("Field of View")` | The Inspector's label. Without it a field shows by its name made readable (`jump_height` as **Jump Height**); hovering shows the name itself. |

`enabled` and `script_flags` are taken: don't use them as field names.

## Callbacks

| Callback | Signature | When it runs |
| --- | --- | --- |
| `on_awake` | `(s, self)` | The first time the entity is seen, once (even if disabled). |
| `on_enable` | `(s, self)` | When it's enabled: after `on_awake`, and each time it's re-enabled. |
| `on_start` | `(s, self)` | Once, before its first update. |
| `on_fixed_update` | `(s, self, dt)` | Every physics step, before `on_update`. |
| `on_update` | `(s, self, dt)` | Every tick (60 a second). |
| `on_late_update` | `(s, self, dt)` | Every tick, after every script's `on_update`. |
| `on_disable` | `(s, self)` | When it's disabled, and before `on_destroy`. |
| `on_destroy` | `(s, self)` | When the component or its entity goes away, or its zone unloads. |
| `on_trigger_enter`, `_stay`, `_exit` | `(s, self, KlyEntity other)` | A trigger (sensor) touches this entity, or this trigger is touched. |
| `on_collision_enter`, `_stay`, `_exit` | `(s, self, const KlyCollision *c)` | Solid contact: `c->other`, `c->point`, `c->normal` (pointing away from this entity), `c->penetration`. |
| `on_shift` | `(s, self, const KlyShiftEvent *ev)` | A world shift starts, passes one of its effect's cues (`ev->cue`), or finishes. |
| `on_timer` | `(s, self, const KlyTimerEvent *t)` | A timer this script started runs out: `t->name`, `t->count`, `t->repeating`. |
| `on_event` | `(s, self, const KlyScriptEvent *ev)` | Another script sent this entity an event, or broadcast one: `ev->name`, `ev->sender`, `ev->value`, `ev->vec`, `ev->entity`, `ev->text`. |

`self` is this entity's component: read and write its fields directly.
`s` holds the rest: `s->entity` (this entity), `s->dt` (the length of a
tick in seconds), `s->time` (seconds since the game started) and
`s->tick` (ticks so far).

There's one update per tick, at a fixed 60 a second, so `dt` is always
the same; Klytotech has no variable-rate `Update`.

## The script API

| To... | Use |
| --- | --- |
| Move this entity | `kly_transform(s)->pos`, `->rot`, `->scale` (position within its zone, in metres); another entity's: `kly_transform_of(s, e)` |
| Read another component | `kly_get(s, e, Door)` (read only), `kly_get_mut(s, e, Door)` (to change it), `kly_has(s, e, Door)` |
| Add or remove one | `kly_add(s, e, Door)`, `kly_ensure`, `kly_set(s, e, Door, { .radius = 5 })`, `kly_remove(s, e, Door)` |
| Find entities | `kly_find(s, "name")`, `kly_find_with(s, Door)`, `kly_find_all_with(s, Door, out, max)` (lowest GUID first), `kly_player(s)`, `kly_name(s, e)`, `kly_alive(s, e)` |
| Walk the hierarchy | `kly_parent(s, e)`, `kly_children(s, e, out, max)`, `kly_child(s, e, "Arm")`, `kly_find_child(s, e, "Arm/Hand")` (by a path of names) |
| Find a component below or above | `kly_get_in_children(s, e, Door)` (e first, then its descendants), `kly_find_all_in_children(s, e, Door, out, max)`, `kly_get_in_parent(s, e, Door)` (e first, then up); the `_id` forms also give the entity found |
| Find the prefab instance an entity is part of | `kly_prefab_root(s, e)` (a nested prefab's instance is its own) |
| Remember an entity across ticks | `kly_guid(s, e)` (store it in a `uint64_t` field), `kly_by_guid(s, guid)` (0 once it is gone) |
| Hierarchy order | children come in their sibling order: the order in the zone or prefab file and the Outliner's (spawned or reparented children go after the others), the same in every run, replay and load; searches go depth first, an entity before its children |
| Spawn and destroy | `kly_spawn(s, original, pos)` (a copy of an entity, like Instantiate, placed in this entity's zone; `original` 0 makes an empty one), `kly_spawn_prefab(s, prefab, pos)`, `kly_spawn_prefab_path(s, "prefabs/crate.kprefab", pos)` (a prefab's entities, root at pos), `kly_destroy(s, e)` |
| Wait | `kly_timer_start(s, seconds, "name")`, `kly_timer_repeat`, `kly_timer_cancel_named`, `kly_timer_left_named`, `kly_timer_running`, `kly_timer_fired`; `_ticks` versions count ticks |
| Tell other scripts | `kly_send(s, e, "name", &(KlyScriptEvent){ .value = 1 })`, `kly_broadcast(s, "name", NULL)`; `kly_event_is(ev, "name")` in `on_event` |
| Measure | `kly_distance(s, a, b)` (works across zones), `kly_world_pos(s, e, &world, &pos)` |
| Read input | `kly_action(s, "move_x")` (an axis, -1 to 1), `kly_action_down(s, "jump")` (held), `kly_action_pressed(s, "jump")` (pressed this tick). Actions are set up in the **Input Map** panel. |
| Let the player rebind | `kly_input_listen(s, "jump", 0, 0)` (the next control pressed), `kly_input_rebound`, `kly_input_rebind`, `kly_input_reset`, `kly_input_binding_label` (see [Input](#input)) |
| Roll random numbers | `kly_random(s)` (0 to 1), `kly_random_range(s, lo, hi)`, `kly_random_int(s, lo, hi)` (both ends included), `kly_random_chance(s, p)`, `kly_random_u32(s)`: the same every run (seeded from the world seed, the entity, the script, the tick and the callback); never `rand()` |
| Ask physics | `kly_raycast(s, origin, dir, max_distance, &hit)`, `kly_raycast_all`, `kly_sphere_cast`, `kly_capsule_cast`, `kly_box_cast`, `kly_overlap_sphere(s, center, radius, out, max)`, `kly_overlap_box`, `kly_overlap_capsule`, `kly_layer(s, "Enemies")` |
| Read the sky and the sea | `kly_sky_date(s, &date)` (the world's calendar: year, month, day, intercalary days, the hour as its units), `kly_sky_sun(s, &body)` (the brightest sun that is up), `kly_sky_moon(s, i, &body)` (phase, lit fraction, whether it is up), `kly_sky_state(s, &state)` (every body seen from here), `kly_sky_system(s, &desc)` (calendar names, suns, moons), `kly_tide(s, &tide)` (the sea level under this entity and whether it rises); the same in every replay. False when the world has no celestial sky ([Sky](look/sky#suns-moons-and-stars)). |
| Push a body | `kly_add_force(s, e, force, torque)`: on a dynamic body for the next physics step |
| Ask about water and wind | `kly_water_at(s, e, &info)` (the ocean or a Water volume at e: its surface, how deep e is, the water's flow), `kly_in_water(s, e)`, `kly_sea_level(s)` (with the tide), `kly_wind(s, e)` (m/s) |
| Change worlds | `kly_shift_to(s, e, zone, pos, effect, seconds)`, then `kly_shift_done(s, shift)`; `kly_zone_world`, `kly_world_name`; `kly_shift_tick_event(s, i, &ev)` (the i-th shift event of the last tick, what `on_shift` gets, without taking it) |
| Play a cutscene | `kly_play(s, director)`, `kly_skip`, `kly_playing` |
| React to a cutscene's signals | `kly_signal_fired(s, "name", director)` (fired this tick; director 0: from any), `kly_timeline_signal(s, i, &name, &director)` (the i-th fired this tick) |
| Drive an animation graph | `kly_anim_set(s, e, "speed", v)`, `kly_anim_get` |
| Switch cameras | `kly_follow_camera(s, 0, "camera name")` |
| Find an asset | `kly_asset_of(s, "characters/jac.kchar")` |
| Drive the game's UI | `kly_ui_show`, `kly_ui_set_text`, `kly_ui_clicked`, ... (see Game UI below) |
| Change a character's look | `kly_set_look`, `kly_copy_look`, `kly_open_character_creator` (see Characters below) |
| Log | `kly_print(s, ...)`, `kly_warn`, `kly_error`: shown in the **Console**, labelled with the script's name |

`kly_get` and friends work with your scripts and with the engine's
components (`KlyTransform`, `KlyRigidBody`, `KlyCollider`, `KlyCamera`,
...: the list is `KLY_SCRIPT_ENGINE_COMPONENTS` in `kly/script.h`).

A script with no fields works as a **tag**:
`KLY_SCRIPT(Enemy, KLY_NO_FIELDS)` on every enemy, then
`kly_find_all_with(s, Enemy, out, max)` finds them.

**Scripts that use each other.** To read another script's fields
(`kly_get(s, e, Door)` from another file), put its fields in a header with
`KLY_SCRIPT_TYPE(Door, DOOR_FIELDS)`, include that header from both files,
and use `KLY_SCRIPT_DEFINE` instead of `KLY_SCRIPT` in `Door.c` (same
arguments). **File > New Script...** with **Header (.h)** makes the header
(`scripts/<name>.h`). The example's `scripts/jac.h` does this for
`JacVitals`.

## Rules your scripts follow

Klytotech plays the same game every time from the same input. That's
what gives you exact replays, small saves, and hot reloads that keep the
game going. Your scripts keep it that way by following four rules:

- **Keep state in fields.** Not in `static` or global variables: fields
  are saved, replayed and kept across a hot reload, globals are lost.
  Use `KLY_HIDDEN` for fields only the script needs.
- **Use the game's time**: `dt`, `s->time` and `s->tick`, never the
  computer's clock.
- **No `rand()`.** Use `kly_random` and its friends, which draw the same
  numbers in every run.
- **No threads of your own.** Callbacks run one at a time, always in the
  same order: script by script (by `order`, then by name), and entity by
  entity in a fixed order within each script.

Two things work differently from Unity:

- **Adding, removing and spawning land at the end of the step.** A
  component you add with `kly_add`, or an entity you spawn, exists from
  the next group of callbacks, not on the next line.
- **Positions are per zone.** `kly_transform(s)->pos` is relative to the
  entity's zone; `kly_world_pos` and `kly_distance` work across zones.

## In the editor

- **Add Component > New Script...** makes a script and adds it to the
  selected entity (undoable). **File > New Script...** (also **New
  Script** in the Assets panel and **New** in the Code panel) makes a
  script attached to nothing, for the player or for entities a tile
  spawns, or a header. Your scripts are listed first in **Add
  Component**, under *Scripts*, and as tiles at the top of the **Assets**
  panel; double-click one, or press **Edit Script** on its component in
  the Inspector, to open it.
- The **Code** panel has tabs, find and replace (**Ctrl+F**, **Ctrl+H**),
  go to line (**Ctrl+G**), **Ctrl+/** to comment lines, **Tab** and
  **Shift+Tab** to indent, and **Ctrl+Space** to complete `kly_*` names
  and, after `self->`, your fields. The function you're calling shows its
  parameters as you type; hover a name for its documentation; **F12** opens
  its declaration. **API Docs** opens this page. **Ctrl+S** saves.
- **Your own editor**: the gear in the Code panel takes a command, for
  example `code -g {file}:{line}` (`{file}`, `{line}` and `{column}` are
  filled in). From then on, **Edit Script** and clicking a problem open
  your editor instead.
- **Saving rebuilds.** Saving a script, or adding or removing a file in
  `scripts/`, rebuilds and reloads every script; values in the editor are
  kept. The Code panel's header shows how the build is going.
- **Errors** go to the **Problems** panel and are underlined in the Code
  panel (hover for the message). Click a problem to jump to its line. If a
  build fails, the last working version stays loaded.
- **Play** (**F5**) builds and runs the same scripts.

## Physics

`kly_raycast(s, origin, dir, max_distance, &hit)` finds the closest body
along a ray from `origin` (relative to this entity's zone) in direction
`dir` (normalised for you), up to `max_distance` metres, ignoring this
entity. On a hit it fills a `KlyHit`: `entity` (0 for terrain and tiles),
`point`, `normal` and `distance`. A character controller isn't a body, so
rays pass through it; the runtime's player also has a kinematic body on the
**Character** layer, which rays do hit unless a filter's mask leaves that
layer out.

Every hit, and shapes: `kly_raycast_all(s, origin, dir, max, &filter,
hits, cap)`, `kly_sphere_cast(s, centre, radius, dir, max, &filter, hits,
cap)`, `kly_capsule_cast` and `kly_box_cast` (with a rotation), or
`kly_shape_cast` with a `KlyCastShape`. They write up to `cap` hits,
nearest first, each entity once; equal distances are ordered by entity
GUID, with terrain and tiles last. They return how many there are. The
filter (`NULL` for the default) has `.mask`, the `KLY_LAYER_BIT()`s of the
layers to see (0: every layer but Sensor), and `.characters`, which adds
character controllers such as the player (on the Character layer).
`kly_overlap(s, shape, centre, &filter, out, cap)`, `kly_overlap_box` and
`kly_overlap_capsule` return the entities touching a shape, by GUID.
`kly_layer(s, "Enemies")` is a game layer named in **Project Settings >
Physics layers** (-1 if none). A Rigid Body's **Collides With** (`mask`)
limits what it collides with. See [Physics queries and
triggers](gameplay/physics#every-hit-shapes-and-layers).

`kly_overlap_sphere(s, centre, radius, out, max)` writes up to `max`
entities whose bodies overlap the sphere and returns how many there are
(possibly more than `max`).

`kly_add_force(s, e, force, torque)` pushes a dynamic body during the
next physics step only; to change its speed by `v` at once, push with
`mass * v / s->dt`. Contacts arrive as `on_trigger_*` (sensors) and
`on_collision_*` (solid bodies) after the physics step.

## Input

Scripts read actions (`kly_action`, `kly_action_down`,
`kly_action_pressed`), never keys. An options screen lets the player
change the bindings:

| To... | Use |
| --- | --- |
| Take the next control the player presses | `kly_input_listen(s, "jump", slot, sources)`: Escape cancels; `sources` is `KLY_LISTEN_KEYS`, `KLY_LISTEN_MOUSE_BUTTONS`, `KLY_LISTEN_MOUSE_MOTION`, `KLY_LISTEN_MOUSE_WHEEL`, `KLY_LISTEN_GAMEPAD_BUTTONS`, `KLY_LISTEN_GAMEPAD_AXES` or 0 for all |
| Know it ended | `kly_input_rebound(s, &action, &bound)` in a later tick; `kly_input_listening(s, &action)` meanwhile |
| Set or remove a binding | `kly_input_rebind(s, "jump", slot, &binding)` (`NULL` removes) |
| Go back to the project's bindings | `kly_input_reset(s, "jump")`, `NULL` for all |
| Show them | `kly_input_binding`, `kly_input_binding_count`, `kly_input_binding_label` (`"Space"`, `"Mouse Left"`) |

The bindings are saved to the player's `input.user` with their settings,
not in saved games. A recording keeps the bindings it started with and
each listen's answer, so replays are exact; a replay never writes
`input.user`. See [Respond to input](gameplay/input#let-players-rebind).

## Game UI

Scripts drive the game's menus and HUD (layouts in `ui/`, made in the
**UI Layout** panel) by widget id:

| To... | Use |
| --- | --- |
| Show or hide a layout | `kly_ui_show(s, "pause")`, `kly_ui_hide(s, "pause")` (`ui/pause.kui`) |
| Set a widget's text, or a string table key | `kly_ui_set_text(s, "score", "42")`, `kly_ui_set_loc(s, "title", "menu.title")` |
| Set a slider, visibility, enabled, checked | `kly_ui_set_value`, `kly_ui_set_visible`, `kly_ui_set_enabled`, `kly_ui_set_checked` |
| Read a slider or a toggle | `kly_ui_value(s, "volume", 1.0f)`, `kly_ui_checked(s, "subtitles", false)` |
| React to the player | `kly_ui_clicked(s, "game.pause")` (a widget's **On click** or id), `kly_ui_changed(s, "volume", &v)`, `kly_ui_submitted(s, "name", &text)`, or every event with `kly_ui_event(s, i, &ev)` |

What the player does in the UI between two ticks arrives at the start of
the next, seen by that tick's callbacks only, and recordings replay it.
Reads return what scripts wrote or the delivered changes set, never the
UI's live state. Text can also follow a field with no code at all: a
widget's **Bind** in the UI Layout panel. See [A HUD with kgui](look/hud).

## Characters

| To... | Use |
| --- | --- |
| Give a character another look | `kly_set_look(s, e, kly_asset_of(s, "characters/guard.kchar"))` |
| Copy one character's look to another | `kly_copy_look(s, dst, src)` |
| Let the player make their character | `kly_open_character_creator(s, e)`, then `kly_character_created(s, &done)` in a later tick (`done`: Done rather than Cancel) |

## Events

A script hears about things through its callbacks and a few per-tick
lists, each seen in one tick only:

| Event | How a script gets it |
| --- | --- |
| Contacts | `on_trigger_enter/stay/exit`, `on_collision_enter/stay/exit` |
| World shifts | `on_shift`, or `kly_shift_tick_event(s, i, &ev)` |
| Timeline signals | `kly_signal_fired(s, "name", director)`, `kly_timeline_signal(s, i, &name, &director)` |
| UI | `kly_ui_clicked`, `kly_ui_changed`, `kly_ui_submitted`, `kly_ui_event` |
| Input | `kly_action_pressed` (true for the tick it went down) |
| Lifetime | `on_awake`, `on_enable`, `on_start`, `on_disable`, `on_destroy` |
| Timers | `on_timer`, or `kly_timer_fired(s, "name")` |
| Your own events | `on_event` |

Scripts send each other events of their own with `kly_send` (to one
entity) and `kly_broadcast` (to every script that lists `on_event`). An
event is delivered in the tick it was sent, at a fixed point (see Order
within a tick), in the order events were sent. See [Timers, sequences and
events](gameplay/timers#events-between-scripts).

## Timers

`kly_timer_start(s, seconds, "name")` fires `on_timer` once, `seconds`
from now; `kly_timer_repeat` fires it every `seconds`. Timers count whole
ticks, belong to the script that started them, and are saved, replayed
and kept across hot reload with it. A sequence with waits (a coroutine
elsewhere) starts the next timer from `on_timer`. There are no stackful
coroutines. See [Timers, sequences and events](gameplay/timers).

## Audio

Play an audio asset once or looping, in both ears, from an entity (it
follows the entity) or from a point, on one of five buses: *Effects*,
*Music*, *Ambience*, *Voice*, *Interface*. Each call returns a handle
(`KlySound`) to keep in a field:

```c
self->music = kly_music_play(s, self->tune, 0.6f);        // looping, music bus
kly_sound_play_on(s, kly_self(s), self->chime, 1.0f);     // once, from this entity
kly_sound_set_volume(s, self->music, 0.2f);
kly_sound_stop(s, self->music);
```

| Call | Does |
| --- | --- |
| `kly_sound_play`, `kly_sound_play_on`, `kly_sound_play_at` | Once: in both ears, from an entity, from a zone-local point. |
| `kly_sound_loop`, `kly_music_play` | Looping, on the *Effects* or *Music* bus. |
| `kly_sound_play_desc(s, &(KlySoundDesc){ ... })` | Any bus, place, pitch, loop and distances. |
| `kly_sound_stop`, `kly_sound_set_volume`, `kly_sound_set_pitch`, `kly_sound_looping` | A playing sound. |
| `kly_sound_set_bus_volume`, `kly_sound_bus_volume` | A bus (`KLY_SOUND_MUSIC`, ...). |
| `kly_sound_emitter_play`, `kly_sound_emitter_stop` | A **Sound Emitter** component on an entity. |

The calls are part of the simulation: a replay makes them at the same
ticks and gets the same handles, and a save keeps looping sounds and bus
volumes (a loaded game plays them on). What the speakers do never
changes the game. The **Sound Emitter** component (**Add Component >
Sound Emitter**) places a sound with no code. See [Play sounds from
scripts](gameplay/sounds).

## Saves

Saves keep every script field except `KLY_TRANSIENT` ones, matched by
name, with the **Save Profile** component deciding which entities
persist. A game saves and loads itself through **slots**:

```c
kly_save_slot(s, 1, "Entrance Hall");     // or kly_save_game(s, "autosave", text)
kly_load_slot(s, 1);
KlySaveStatus st;
if (kly_save_finished(s, &st) && !st.ok) kly_warn(s, "%s", st.error);
KlySaveSlot slots[8];
uint32_t n = kly_save_list(s, slots, 8);  // newest first: name, meta, saved_at, tick
```

A request is carried out at the end of the tick that makes it; the next
tick's callbacks see the result (`kly_save_finished`, true for one tick)
and, after a load, the loaded game (`kly_game_loaded`). `kly_save_busy`
says a request is waiting. `kly_delete_game` and `kly_delete_slot`
delete. A recorded session keeps what the game read from the save folder
and its replay reads it from there, never touching the files. See
[Saves](gameplay/saves).

## Debugging

- `kly_print`, `kly_warn` and `kly_error` write to the **Console**,
  labelled with the script's name (`[play] [Door] ...` while playing),
  and to a built game's log.
- While the game runs, the **Inspector** shows the selected entity's
  components and script fields as the game has them, four times a
  second; right-click a field to **Watch** it in the **Play** panel.
  While paused, those values can be edited (a debug edit, which a
  recording keeps). `KLY_READ_ONLY` fields show but can't be typed into.
- **Pause / Resume** (**F6**) and **Step** (**F7**, one tick) in the
  **Play** menu; **Play and Record** and **Replay Last Recording**
  replay a session exactly.
- In the editor scripts are built with debug information and checks that
  stop the game on undefined behaviour (a `NULL` read, a signed
  overflow). A crash ends only the game; the **Play** panel shows a stack
  trace and **Restart**.
- There are no breakpoints in the editor: attach gdb, lldb or Visual
  Studio to the game's process (its id is in the **Play** panel), then
  break on a callback such as `Door_on_update`.

See [Debug a script](gameplay/debugging).

## Order within a tick

Every callback runs on the main thread, in the same order every run:

1. **Pre-update:** scripts with `.player = true` are added to the player.
2. **Update:** `on_shift` (last tick's shift events, in order); then, for
   every script, `on_awake`, `on_enable` and `on_disable` as needed,
   `on_start`; timers that are due (`on_timer`); `on_fixed_update`,
   `on_update`; then the events sent so far (`on_event`).
3. **Post-update:** `on_late_update`.
4. **Physics sync**, after every world has stepped: contacts, world by
   world (by world key), each pair in a fixed order, the first entity's
   scripts and then the second's; then character controllers (by entity
   GUID) and what they touch; then the events sent since step 2.

Each pass goes script by script (by `order`, then by name) and, within a
script, entity by entity in GUID order. Timers on one entity fire by the
tick they were due, then in the order they were started; events go in
the order they were sent. Changes made with `kly_add`,
`kly_remove`, `kly_set`, `kly_spawn` and `kly_destroy` land at the end of
each pass. `on_destroy` runs when a component is removed, its entity
destroyed or its zone unloaded, never when the game shuts down.

## Engine components

`kly_get`, `kly_get_mut`, `kly_has`, `kly_add`, `kly_set` and `kly_remove`
work with these engine components as well as your scripts (the list is
`KLY_SCRIPT_ENGINE_COMPONENTS` in `kly/script.h`): `KlyName`, `KlyGuid`,
`KlyTransform`, `KlyDynamic`, `KlyPlayer`, `KlyCharacterBody`,
`KlyCamera`, `KlyCameraFocus`, `KlyLight`, `KlyStaticMesh`,
`KlyEnvironment`, `KlyRigidBody`, `KlyCollider`, `KlyPortal`,
`KlyPortalTraveller`, `KlyCharacterAsset`, `KlyDirector`,
`KlyAnimPlayer`, `KlyVisibility`, `KlyFollowPath`, `KlyAnimator`,
`KlyVirtualCamera`, `KlyCameraBrain`, `KlyAgent`, `KlyWater`,
`KlyBuoyancy`, and the relations `ChildOf`, `InWorld` and `InZone`.

## Unity to Klytotech

| Unity | Klytotech |
| --- | --- |
| `class Door : MonoBehaviour` | `KLY_SCRIPT(Door, DOOR_FIELDS, ...)` in `scripts/Door.c` |
| `public float radius = 3;` | `F(float, radius, KLY_NONE)` and `KLY_DEFAULTS(Door, .radius = 3)` |
| `[HideInInspector]`, `[Range(0, 10)]` | `KLY_HIDDEN`, `KLY_RANGE(0, 10)` |
| `public Mode mode;` (an enum) | `F(uint32_t, mode, KLY_ENUM("Walk Run Swim"))` |
| `public GameObject target;` | `F(uint64_t, target, KLY_ENTITY_GUID)`, then `kly_by_guid(s, self->target)` |
| `Awake`, `OnEnable`, `Start` | `on_awake`, `on_enable`, `on_start` |
| `Update`, `FixedUpdate`, `LateUpdate` | `on_update`, `on_fixed_update`, `on_late_update` |
| `OnDisable`, `OnDestroy` | `on_disable`, `on_destroy` |
| `OnTriggerEnter(Collider other)` | `on_trigger_enter(s, self, KlyEntity other)` |
| `OnCollisionEnter(Collision c)` | `on_collision_enter(s, self, const KlyCollision *c)` |
| `enabled = false` | `self->enabled = false` |
| `transform.position` | `kly_transform(s)->pos` (within the zone) |
| `GetComponent<Door>()` | `kly_get_mut(s, kly_self(s), Door)` |
| `AddComponent<Door>()` / `Destroy(component)` | `kly_add(s, e, Door)` / `kly_remove(s, e, Door)` |
| `GameObject.Find("name")` | `kly_find(s, "name")` |
| `FindObjectsOfType<Door>()` | `kly_find_all_with(s, Door, out, max)` |
| `transform.parent`, `transform.GetChild(i)` | `kly_parent(s, e)`, `kly_children(s, e, out, max)` then `out[i]` |
| `transform.Find("Arm/Hand")` | `kly_find_child(s, e, "Arm/Hand")` |
| `GetComponentInChildren<Door>()`, `GetComponentsInChildren<Door>()` | `kly_get_in_children(s, e, Door)`, `kly_find_all_in_children(s, e, Door, out, max)` |
| `GetComponentInParent<Door>()` | `kly_get_in_parent(s, e, Door)` |
| `Instantiate(original, pos, rot)` | `kly_spawn(s, original, pos)` |
| `Instantiate(prefab, pos, rot)` | `kly_spawn_prefab(s, prefab, pos)` |
| `Invoke("Fire", 2)`, `InvokeRepeating` | `kly_timer_start(s, 2, "fire")`, `kly_timer_repeat`, then `on_timer` |
| `yield return new WaitForSeconds(2)` | a timer, and the next step in `on_timer` |
| `SendMessage("Open")`, `UnityEvent` | `kly_send(s, e, "open", NULL)`, `kly_broadcast`, then `on_event` |
| `Destroy(gameObject)` | `kly_destroy(s, e)` |
| `Input.GetAxis("Horizontal")` | `kly_action(s, "move_x")` |
| `Input.GetButtonDown("Jump")` | `kly_action_pressed(s, "jump")` |
| `Time.deltaTime`, `Time.time` | `dt` (or `s->dt`), `s->time` |
| `Random.value`, `Random.Range(a, b)` | `kly_random(s)`, `kly_random_range(s, a, b)` / `kly_random_int(s, a, b)` |
| `Physics.Raycast` | `kly_raycast(s, origin, dir, max, &hit)` |
| `Physics.OverlapSphere` | `kly_overlap_sphere(s, center, r, out, max)` |
| `rigidbody.AddForce` / `AddTorque` | `kly_add_force(s, e, force, torque)` |
| `WindZone` | `kly_wind(s, e)` |
| `SceneManager.LoadScene` | `kly_shift_to(s, e, zone, pos, effect, seconds)` (a world shift) |
| `PlayableDirector.Play()` | `kly_play(s, director)` |
| `SignalReceiver` | `kly_signal_fired(s, "name", director)` |
| `animator.SetFloat("speed", v)` | `kly_anim_set(s, e, "speed", v)` |
| `Debug.Log` | `kly_print(s, ...)` |
| Script Execution Order | `KLY_SCRIPT_OPTIONS(Door, .order = -10)` |

## The example's scripts

`examples/jac/scripts/` is the example game's gameplay, one script per
file: `JacController` (the player's movement and facing), `JacVitals`
(health, deaths, coming back to life), `JacGreeter` (tells the greeter's
animation graph how close Jac is), `JacDoor` (a door that slides open)
and `JacDeathZone` (a box that kills Jac and shifts Jac to the spirit
world). Open the example with **Open the Example** on the welcome screen
and read them in the Code panel.

## Going further: game modules

Everything in `scripts/` is built into one game module for you. For
things scripts can't do, such as an ECS system that runs over many
entities at once with a query, an observer that runs when a component is
added, or a zone generator, you can write a game module by hand against
the lower-level `kly/module.h` and `kly/ecs.h`: list it in **Project
Settings > Game modules** and put its C files in `src/<name>/`. See
[Systems and queries](gameplay/modules). Scripts reach the same API
through `s->ctx` and `s->game`. Most games never need it.
