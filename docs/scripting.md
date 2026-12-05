# Scripting

Gameplay in Klytotech is written as **component scripts**: one C file per
component in the project's `scripts/` folder. A script declares its fields
(the Inspector shows and edits them, zone files and saves store them) and
the engine callbacks it implements. Everything in `scripts/` builds into one
hot-reloadable game module, with the glue generated: there is no module,
system or registration code to write.

The header is `include/kly/script.h`; its opening comment is the reference
this page summarises.

## A script

```c
/* scripts/Door.c */
#include "kly/script.h"

#define DOOR_FIELDS(F)                                       \
    F(float, radius, KLY_RANGE(0, 100) KLY_UNITS("m"))       \
    F(float, open_height, KLY_UNITS("m"))                    \
    F(float, openness, KLY_READ_ONLY)
KLY_SCRIPT(Door, DOOR_FIELDS, on_update)
KLY_DEFAULTS(Door, .radius = 3, .open_height = 2.5f)

static void Door_on_update(KlyScript *s, Door *self, float dt) {
    bool near = kly_distance(s, kly_self(s), kly_player(s)) < self->radius;
    self->openness = near ? fminf(self->openness + dt, 1) : fmaxf(self->openness - dt, 0);
}
```

- `KLY_SCRIPT(T, FIELDS, callbacks...)` declares `struct T` (your fields,
  then `bool enabled` and a hidden `script_flags`), registers it and hooks up
  the callbacks listed. Each callback is a `static` function named
  `T_<callback>`. A listed callback that isn't defined is a compile error; one
  defined but not listed never runs (the compiler warns that it's unused).
- `KLY_DEFAULTS(T, ...)` (optional): the values a new component starts with,
  in the editor's Add Component too.
- `KLY_SCRIPT_OPTIONS(T, .order = -10, .player = true)` (optional): `order`
  runs lower first (default 0, then by name); `player` adds the script to the
  player when it appears.
- A script other scripts read (`kly_get(s, e, Door)`) puts its type in a
  header with `KLY_SCRIPT_TYPE(Door, DOOR_FIELDS)` and uses
  `KLY_SCRIPT_DEFINE` (same arguments as `KLY_SCRIPT`) in its `.c` file.

Field annotations are the reflection ones (`KLY_RANGE`, `KLY_UNITS`,
`KLY_READ_ONLY`, `KLY_HIDDEN`, `KLY_TRANSIENT`, `KLY_ENTITY_GUID`, ...;
`kly/reflect.h`). An integer field with `KLY_ENUM("Idle Patrol Chase")`
shows those names in the Inspector instead of a number (0, 1, 2; a name
may set its value, `"Idle Alert=10 Chase"`); it is still saved as the
number.

## Callbacks

| Callback | Signature | When |
|---|---|---|
| `on_awake` | `(s, self)` | first sight, once (also while disabled) |
| `on_enable` | `(s, self)` | enabled: after `on_awake`, and on re-enable |
| `on_start` | `(s, self)` | once, before its first update |
| `on_fixed_update` | `(s, self, dt)` | every physics step (one per tick), before `on_update` |
| `on_update` | `(s, self, dt)` | every tick |
| `on_late_update` | `(s, self, dt)` | every tick, after every `on_update` |
| `on_disable` | `(s, self)` | `enabled` cleared, or before `on_destroy` |
| `on_destroy` | `(s, self)` | the component or its entity goes away |
| `on_trigger_enter/stay/exit` | `(s, self, KlyEntity other)` | a sensor touches this entity, or this sensor is touched |
| `on_collision_enter/stay/exit` | `(s, self, const KlyCollision *c)` | solid contact: `c->other`, `point` (zone-local), `normal` (pointing away from this entity), `penetration` |
| `on_shift` | `(s, self, const KlyShiftEvent *ev)` | world shift events (kly/shift.h) |

`s` is the call's context (`s->entity`, `s->dt`, `s->time`, `s->tick`, and
the low-level `s->ctx`, `s->game`, `s->ecs`); `self` is this entity's
component, live: write to it directly.

Clearing `enabled` (Inspector or code) stops the updates and contact
callbacks and calls `on_disable`; setting it again calls `on_enable` (not
`on_start`).

## Order and determinism

Every callback runs on the main thread, in the same order in every run,
whatever the worker count. Within one tick:

1. **PreUpdate**: scripts with `.player` are added to the player.
2. **Update**: `on_shift` (last tick's shift events), then for every script
   `on_awake` / `on_enable` / `on_disable`, then `on_start`, then
   `on_fixed_update`, then `on_update`.
3. **PostUpdate**: `on_late_update`.
4. **PhysicsSync**, after every world has stepped: contacts, world by world,
   each pair in the physics' sorted order (the first entity's scripts, then
   the second's), then character controllers by entity GUID.

Each pass goes script by script (by `order`, then by name) and, within a
script, entity by entity in GUID order. `on_destroy` runs when the component
is removed (its entity deleted, its zone unloaded), never at shutdown.

Callbacks run inside ECS systems, which are deferred: structural changes
(`kly_add`, `kly_remove`, `kly_set`, `kly_spawn`, `kly_destroy`) land at the
end of the phase, and reads see the state from before.

**State lives in fields.** A hot reload keeps every component and its values
(migrated by field name) and saves store them; a `static` variable is lost on
reload and breaks determinism. Fields only the script needs: `KLY_HIDDEN`
(`KLY_TRANSIENT` also keeps them out of saves).

## API

Scripts link no engine symbols: they use `kly/script.h` (which calls through
the game API, `KlyGameApi` in kly/runtime.h). The low-level module API
(`kly/module.h`, `s->ctx->api`) is still there for systems of your own.

| Area | Functions |
|---|---|
| Self | `kly_self(s)`, `kly_transform(s)`, `kly_transform_of(s, e)` |
| Components | `kly_get(s, e, T)`, `kly_get_mut`, `kly_has`, `kly_add`, `kly_ensure`, `kly_set(s, e, T, {...})`, `kly_remove`: any script or engine component (`KLY_SCRIPT_ENGINE_COMPONENTS`) |
| Entities | `kly_alive`, `kly_name`, `kly_guid`, `kly_by_guid`, `kly_find(s, name)`, `kly_find_with(s, T)`, `kly_find_all_with(s, T, out, cap)`, `kly_player(s)` |
| Spawn / destroy | `kly_spawn(s, original, pos)` (a copy with a GUID of its own, in the original's zone), `kly_destroy(s, e)` |
| Space | `kly_world_pos(s, e, &world, &pos)`, `kly_distance(s, a, b)` (across zones) |
| Input | `kly_action(s, "move_x")`, `kly_action_down`, `kly_action_pressed` |
| Time | `s->dt`, `s->time`, `s->tick` |
| Random | `kly_random(s)` (0..1), `kly_random_range(s, lo, hi)`, `kly_random_int(s, lo, hi)` (both included), `kly_random_chance(s, p)`, `kly_random_u32`: deterministic, seeded per callback from the world seed, the entity, the script and the tick (never `rand()`) |
| Physics | `kly_raycast(s, origin, dir, max, &hit)`, `kly_overlap_sphere(s, center, r, out, cap)` (zone-local to `s->entity`) |
| Worlds | `kly_shift_to(s, e, zone, pos, effect, seconds)`, `kly_shift_done`, `kly_zone_world`, `kly_world_name` |
| Timelines | `kly_play(s, director)`, `kly_skip`, `kly_playing` |
| Animation | `kly_anim_set(s, e, "param", v)`, `kly_anim_get` |
| Cameras | `kly_follow_camera(s, view, "camera name")` |
| Assets | `kly_asset_of(s, "characters/jac.kchar")` |
| Log | `kly_print`, `kly_warn`, `kly_error` (prefixed `[ScriptName]`) |

Tags: an empty script works as a tag (`KLY_SCRIPT(Enemy, KLY_NO_FIELDS)`,
then `kly_find_with(s, Enemy)`).

## In the editor

- **Add Component > New Script...**: type a name, press Enter. The editor
  writes `scripts/<Name>.c` from a template with every common callback
  stubbed, opens it in the **Code** panel, builds the scripts module and adds
  the component to the selected entity once it has loaded (undoable).
- Scripts are listed first in Add Component (under *Scripts*) and as tiles at
  the top of the **Assets** panel; double-click one, or press **Edit Script**
  on its component in the Inspector, to open it in the Code panel.
- The Code panel: tabs, line numbers, C highlighting, undo/redo, find and
  replace (Ctrl+F, Ctrl+H; match case, whole word), go to line (Ctrl+G),
  Tab/Shift+Tab indent a selection, Ctrl+/ comments it, Ctrl+Space completes
  `kly_*` names and, after `self->`, the script's fields; the signature of
  the call you are typing shows above it, hovering a name shows its
  documentation, F12 opens its declaration in `kly/script.h`. **API Docs**
  opens this page. Ctrl+S saves; closing a tab with unsaved text asks first,
  and a file changed elsewhere reloads (or asks, when both changed).
- To use another editor, the gear in the Code panel takes a command, e.g.
  `code -g {file}:{line}` (`{file}`, `{line}`, `{column}` are filled in);
  it is kept in the editor's settings. `KlyEditorHost.open_file` or
  `kly_editor_set_source_opener` take over from both.
- Saving a script rebuilds and reloads it; adding or removing a file in
  `scripts/` does too. Values in the editor are kept. The Code panel's header
  shows the build's state.
- Compile errors and warnings go to the **Problems** panel as `file:line`
  and are marked in the Code panel (a squiggle, a dot in the gutter, the
  message on hover); click a problem to open it there. A failed build keeps
  the version that is loaded.
- **Play** builds and runs the same module.

## Unity to Klytotech

| Unity | Klytotech |
|---|---|
| `class Door : MonoBehaviour` | `KLY_SCRIPT(Door, DOOR_FIELDS, ...)` in `scripts/Door.c` |
| `public float radius = 3;` | `F(float, radius, KLY_NONE)` + `KLY_DEFAULTS(Door, .radius = 3)` |
| `[HideInInspector]`, `[Range(0, 10)]` | `KLY_HIDDEN`, `KLY_RANGE(0, 10)` |
| `public Mode mode;` (a C# enum) | `F(uint32_t, mode, KLY_ENUM("Walk Run Swim"))` |
| `Awake`, `OnEnable`, `Start` | `on_awake`, `on_enable`, `on_start` |
| `Update`, `FixedUpdate`, `LateUpdate` | `on_update`, `on_fixed_update`, `on_late_update` |
| `OnDisable`, `OnDestroy` | `on_disable`, `on_destroy` |
| `OnTriggerEnter(Collider other)` | `on_trigger_enter(s, self, KlyEntity other)` |
| `OnCollisionEnter(Collision c)` | `on_collision_enter(s, self, const KlyCollision *c)` |
| `enabled = false` | `self->enabled = false` |
| `transform.position` | `kly_transform(s)->pos` (zone-local) |
| `GetComponent<Door>()` | `kly_get_mut(s, kly_self(s), Door)` |
| `AddComponent<Door>()` / `Destroy(component)` | `kly_add(s, e, Door)` / `kly_remove(s, e, Door)` |
| `GameObject.Find("name")` | `kly_find(s, "name")` |
| `FindObjectsOfType<Door>()` | `kly_find_all_with(s, Door, out, cap)` |
| `Instantiate(prefab, pos, rot)` | `kly_spawn(s, original, pos)` |
| `Destroy(gameObject)` | `kly_destroy(s, e)` |
| `Input.GetAxis("Horizontal")` | `kly_action(s, "move_x")` |
| `Input.GetButtonDown("Jump")` | `kly_action_pressed(s, "jump")` |
| `Time.deltaTime`, `Time.time` | `dt` (or `s->dt`), `s->time` |
| `Random.value`, `Random.Range(a, b)` | `kly_random(s)`, `kly_random_range(s, a, b)` / `kly_random_int(s, a, b)` |
| `Physics.Raycast` | `kly_raycast(s, origin, dir, max, &hit)` |
| `Physics.OverlapSphere` | `kly_overlap_sphere(s, center, r, out, cap)` |
| `SceneManager.LoadScene` | `kly_shift_to(s, e, zone, pos, effect, seconds)` (world shift) |
| `PlayableDirector.Play()` | `kly_play(s, director)` |
| `animator.SetFloat("speed", v)` | `kly_anim_set(s, e, "speed", v)` |
| `Debug.Log` | `kly_print(s, ...)` |
| Script Execution Order | `KLY_SCRIPT_OPTIONS(T, .order = -10)` |

Differences worth knowing: callbacks are deferred (an added component exists
from the next phase), there is one update per fixed tick (no variable-rate
`Update`), and positions are zone-local (`kly_world_pos` for global ones).

## Example

`examples/jac/scripts/` is the example game's gameplay, one script per file:
`JacController` (the player's movement and facing), `JacVitals` (health,
deaths, revival), `JacGreeter` (an animator parameter when Jac is near),
`JacDoor` (a door that slides open) and `JacDeathZone` (a box that kills and
shifts Jac to the spirit world).
