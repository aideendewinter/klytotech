---
title: Saves
summary: Learn what a save stores about each entity, give entities your module spawns a save profile so they persist, save and load from the player, and check that saves are canonical.
time: 30 minutes
needs: Components and systems (gameplay/components)
---

A Klytotech save doesn't store the world. Zone files already hold the
authored state, so a save stores **what changed**: fields game code set,
entities it destroyed or spawned, and the full state of a few global
entities such as the player. Which of these applies to an entity is its
**save profile**.

In this guide you:

- write a `crumbs` module that drops a small crate where Jac stands each
  time you press Space, and makes those crates persist;
- save at exit and load the save with the player;
- see which of your components' fields a save keeps;
- check that the same state always gives the same save file.

:::warn
**Game code can't save or load yet.** Neither `KlyModuleApi` nor
`KlyGameApi` has a save or load call. Saving is done by the host: the
player's `--save` and `--load` options, or `kly_runtime_save` and
`kly_runtime_load` in an executable of your own (see
[NPC agents](gameplay/agents) for one). A pause menu with Save and Load
can't be written as a module today. See
[Known issues](reference/known-issues).
:::

## Save profiles

Every entity has a profile, the `SaveProfile` component; without one, the
profile is `None`.

| Profile | Stored in a save |
| --- | --- |
| `None` | Nothing while untouched: the zone file rebuilds it. An authored entity that game code changes (a field set, a component added or removed, a relation changed, the entity deleted) is saved like `ZoneLocal`. **An entity made at run time without a profile is never saved.** |
| `ZoneLocal` | Field-level differences from the zone file, a tombstone if it was deleted, a full record if it was spawned at run time. Stored with its zone. |
| `Global` | The full state, kept while its zone is unloaded. The player has this profile. |

In zone files, the profile is a line like any component:

```kdl
SaveProfile kind="ZoneLocal"
```

The hall's pushable crate in the example has it, so where you pushed it is
saved.

What happens to the modules from the earlier guides:

- the bobbing crate (`None`, authored): its `Bobber` fields and transform
  change every tick, so they are saved as differences;
- collected pickups (`None`, authored, deleted): saved as tombstones, so
  they stay collected;
- the player's `Score` (`Global` entity): saved in full.

Within a component, every field is saved except `KLY_TRANSIENT` ones.
`KLY_HIDDEN` and `KLY_READ_ONLY` fields are saved like the others.

## The crumbs module

:::steps
### Declare the module
Add `module "crumbs"` to `~/jac-bobber/project.kproj` and create
`~/jac-bobber/src/crumbs/crumbs.c`.

### Head and components
:::snippet snippets/gameplay-crumbs.c#head
:::

:::snippet snippets/gameplay-crumbs.c#component
:::

`pulse` is computed from `age` every tick, so it is transient: not saved,
not part of replay digests.

### Drop a crumb
:::snippet snippets/gameplay-crumbs.c#drop
:::

The crumb gets `(InZone, zone)` from the player's own pair
(`api->target(ecs, player, KLY_ID(InZone), 0)`), so it belongs to the zone
Jac stands in, and its transform is the player's, which is relative to that
zone. `"jump"` is the example's Space bar action in `input.kdl`.

The last `set_id` is the one that makes it persist. A spawned entity with
no GUID gets one when it is first saved.

### Age the crumbs, and load
:::snippet snippets/gameplay-crumbs.c#age
:::

:::snippet snippets/gameplay-crumbs.c#load
:::

The save profile is registered as `"SaveProfile"` while its C type is
`KlySaveProfile`, so `KLY_MOD_LOOKUP(ctx, KlySaveProfile)`, which looks up
the C name, would find nothing. Look it up by its registered name.
:::

## Save and load

:::steps
### Play and save at exit
```sh
KLY_INCLUDE_DIR=$PWD/include zig-out/bin/klyto-player ~/jac-bobber --modules --save /tmp/crumbs.ksave
```

Walk around and press Space a few times. Each press drops a small crate
and logs a line:

```text
[info] crumbs:0: crumb 0 dropped
[info] crumbs:0: crumb 1 dropped
[info] crumbs:0: crumb 2 dropped
```

Close the window. `--save` writes the save as the player exits.

### Load it
```sh
KLY_INCLUDE_DIR=$PWD/include zig-out/bin/klyto-player ~/jac-bobber --modules --load /tmp/crumbs.ksave
```

Jac stands where you closed the window, the crumbs are where you dropped
them, the hall's crate is where you pushed it, and the next Space press
logs `crumb 3 dropped`: `CrumbTrail.dropped` was saved with the player.
:::

### What just happened

`--load` read the file and restored the runtime's state: the tick, the
views, the zones that were active, the physics worlds, then each zone's
chunk as the zone loaded: deltas patched the authored entities, tombstones
deleted, spawn records recreated your crumbs. Global entities were restored
from the global chunk.

The save is **migrated** on load like a hot reload: components are matched
by name, and fields by name, with the same conversion rules (see
[Hot reload](gameplay/hot-reload)). So a save made before you added or
removed a field still loads.

:::note
**Load warnings aren't shown by the player.** Migration warnings ("component
'Bobber' changed layout since the save; migrating by field name") and
skipped data ("component 'Crumb' is not registered; its saved data is
skipped") go into a `KlySaveReport` that `kly_runtime_load` fills only for
callers that pass one; the player passes none. See
[Known issues](reference/known-issues).
:::

## Saves are canonical

The same state always gives the same bytes: zones are written by key,
records by GUID, components by name. Use this to check your module.

:::steps
### Save the same run twice
```sh
KLY_INCLUDE_DIR=$PWD/include zig-out/bin/klyto-player ~/jac-bobber --modules --headless --ticks 600 --save /tmp/a.ksave
KLY_INCLUDE_DIR=$PWD/include zig-out/bin/klyto-player ~/jac-bobber --modules --headless --ticks 600 --save /tmp/b.ksave
cmp /tmp/a.ksave /tmp/b.ksave && echo same
```

```text
600 ticks
600 ticks
same
```

### Continue from a save
Run 300 ticks, save, load and run 300 more, and compare with 600 ticks in
one go:

```sh
KLY_INCLUDE_DIR=$PWD/include zig-out/bin/klyto-player ~/jac-bobber --modules --headless --ticks 300 --save /tmp/half.ksave
KLY_INCLUDE_DIR=$PWD/include zig-out/bin/klyto-player ~/jac-bobber --modules --headless --ticks 300 --load /tmp/half.ksave --save /tmp/c.ksave
cmp /tmp/a.ksave /tmp/c.ksave && echo same
```

The second run prints `600 ticks`: the count includes the ticks restored
from the save. If the files differ, some state your module relies on isn't
in a component (a static variable, a cache not marked transient that is
rebuilt differently), or a generator's state isn't saved (see
[Deterministic replays](gameplay/replays#rules)).
:::

A session recorded with `--record` holds only input, so a session started
from a save replays only from the same save: pass the same `--load` to the
`--replay` run.

## From host code

An executable that links the engine saves and loads with:

```c
bool kly_runtime_save(KlyRuntime *rt, const char *path);
bool kly_runtime_load(KlyRuntime *rt, const char *path, KlySaveReport *report);
```

Pass a `KlySaveReport` to `kly_runtime_load` to get the warnings (one per
line in `report.warnings`) and, when it fails, `report.error`; free it with
`kly_save_report_free`. Saving writes to a temporary file and renames it,
so a crash mid-save leaves the old file intact. A failed load leaves the
running state untouched.

## Troubleshooting

**`klyto-player: could not start /tmp/crumbs.ksave`.** The load failed.
The reason is logged at debug level only, which the player doesn't show.
The reasons the loader can give are: `cannot read '<path>'`,
`save file is truncated`, `not a save file`,
`save file is corrupt or truncated`, `save file version is not supported`
and `chunk '<name>' failed to load: ...`.

**`[error] save_file.c:174: save: cannot write '/tmp/crumbs.ksave'`.** The
directory doesn't exist or isn't writable; the exit code is 1.

**The crumbs are gone after loading.** They had no `SaveProfile`: check the
last `set_id` in `drop_system` and that the lookup of `"SaveProfile"` didn't
return 0. Or the module didn't run during the load: pass `--modules`, or the
saved `Crumb` data is skipped because the component isn't registered.

**A field comes back as zero.** It is `KLY_TRANSIENT`, or it was renamed
since the save (a rename is a removal plus a new field).

**Saves of the same run differ.** See the second step above: something
isn't deterministic.

## Next

- [NPC agents](gameplay/agents): entities that live on, offscreen, and are
  saved with the game.
- [Deterministic replays](gameplay/replays): sessions and digests.
- [File formats](reference/formats): the save file's layout.
