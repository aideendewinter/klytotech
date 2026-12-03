---
title: Components and systems
summary: Write a module with three components, a parallel system, an exclusive system that talks to the runtime, an optional and a negated query term, and an observer; learn when each change takes effect.
time: 45 minutes
needs: Your first game module (gameplay/first-module)
---

In [Your first game module](gameplay/first-module) you wrote one component
and one system. This page builds a second module, `pickups`, that uses
the rest of the ECS a module can reach:

- `Spin`, turned by a system that runs **in parallel** on job threads;
- `Pickup`, collected by an **exclusive** system that asks the runtime where
  the player is;
- `Score`, added to the player the first time it collects something, with
  an **observer** that runs when it appears;
- a query with an **optional** term, a **negated** term and a **wildcard
  pair**;
- **deferred** changes: entities deleted and components added while
  systems run, applied at the end of the phase.

You play it in the copy of the example from the first guide, `~/jac-bobber`.

## The ECS in one page

Entities are 64-bit handles. Components are reflected C structs attached
to them; a component with no fields is a **tag**. Entities with the same
set of components share an archetype table, stored in chunks, so a system
walks contiguous arrays.

A **pair** `(relation, target)` attaches a relation to an entity: the
engine's `(ChildOf, parent)`, `(InWorld, world)` and `(InZone, zone)` are
pairs. `kly_pair(KLY_ID(InZone), zone)` makes one; `kly_pair_wildcard(KLY_ID(InZone))`
matches any target in a query.

Built-in components a module may look up by name:

| Component | What it is |
| --- | --- |
| `KlyTransform` | `pos`, `rot`, `scale`; zone-local, metres, +Y up. |
| `KlyName` | The entity's name (`api->entity_name`, `api->entity_set_name`). |
| `KlyGuid` | The stable 64-bit GUID (field `value`, read-only). Saves and replays name entities by it. |
| `ChildOf` | Relation to a parent; deleting the parent deletes the children. |
| `InZone` | Relation to the zone entity the entity belongs to (one at a time). |
| `InWorld` | Relation from a zone entity to its world. |
| `KlyPlayer`, `KlyDynamic`, `KlyStaticMesh`, ... | Runtime components, declared in `include/kly/runtime.h` and the headers it includes. |

A module reaches them through `KLY_MODULE_USES(T)` at file scope and
`KLY_MOD_LOOKUP(ctx, T)` in `load`, which looks the type up by the C name
`T`. The one exception is the save profile, registered as `"SaveProfile"`
while its C type is `KlySaveProfile`: see [Saves](gameplay/saves).

## Systems, phases and threads

Each system belongs to a **phase**. A tick runs, after input:
`KLY_PHASE_PRE_UPDATE` (timelines and animation), `KLY_PHASE_UPDATE` (game
modules and the built-in player controller), `KLY_PHASE_POST_UPDATE`
(character controllers read their desired velocity),
`KLY_PHASE_PHYSICS_SYNC` (the physics step) and `KLY_PHASE_PRE_RENDER`
(cameras). Put gameplay in `Update`, and code that must see the results of
other game systems in `PostUpdate`.

Inside a phase the scheduler places each system in a **level**: one more
than the highest level of any earlier system it conflicts with. Two
systems conflict when one writes a component the other reads or writes.
The query's terms say what a system touches (`KLY_ACCESS_READ`,
`KLY_ACCESS_WRITE`, `KLY_ACCESS_NONE`); `NOT` terms and `NONE` terms count
as reads; `.extra_reads` and `.extra_writes` (up to eight ids each) declare
components the system touches outside its query.

Systems in one level run at the same time on job threads, unless
`.main_thread` is set. With `.multi_threaded`, one system's chunks are split
across workers too.

A system with **no query terms** is **exclusive**: it conflicts with every
other system, runs alone, and is called once per tick with `it->count == 0`.
That is the place for code that reads arbitrary entities or calls the
runtime's game API.

Systems run **deferred**. `entity_new` returns a handle at once, but
`entity_delete`, `add_id`, `remove_id`, `set_id` and `ensure_id` on a
missing component are recorded and applied at the end of the phase, in
system order, then in the order they were recorded. Writes through a
pointer from `get_mut_id` (or `kly_field` on a `WRITE` term) are immediate.
Because the flush order is fixed, results never depend on which thread ran
first.

:::note
**Ordering inside a phase.** `.order` (default 0) sorts systems within a
phase before registration order. Leave it at 0 unless the registration
order itself depends on the session.
:::

## Write the pickups module

:::steps
### Declare the module
Add `module "pickups"` to `~/jac-bobber/project.kproj`, after the others,
and create `~/jac-bobber/src/pickups/pickups.c`.

### Includes and engine components
:::snippet snippets/gameplay-pickups.c#head
:::

`kly/runtime.h` brings `KlyGameApi`, `KlyPlayer` and the runtime
components along with `kly/module.h`. Including it is fine: a module may use
every type, macro and `static inline` function of the public headers, just
no engine function.

### Three components
:::snippet snippets/gameplay-pickups.c#components
:::

### Per-load state
:::snippet snippets/gameplay-pickups.c#state
:::

Systems get it through `.ctx`; the module keeps it in
`ctx->module_user` so `unload` can free it.

### A parallel system
:::snippet snippets/gameplay-pickups.c#spin
:::

It reads `Spin` and writes `KlyTransform`, and nothing else, so it can run
beside any system that doesn't touch `KlyTransform`. `kly_quat_axis_angle`,
`kly_quat_mul` and `kly_quat_norm` are `static inline` in `kly/math.h`.

### An exclusive system
:::snippet snippets/gameplay-pickups.c#collect
:::

What to notice:

- `p->g->entity_by_guid(rt, KLY_RUNTIME_PLAYER_GUID)` finds the player the
  runtime spawned; `entity_world_pos` gives positions in the world's
  frame in `double`, so the test works across zone borders.
- The first time, `get_mut_id` finds no `Score`; `set_id` records it, and
  it lands at the end of the phase. The next tick finds it.
- `kly_field(&q, Spin, 2)` is `NULL` for a batch whose entities have no
  `Spin`: an `OPTIONAL` term is a column only where it exists. The same
  holds for tags, which have no data.
- `entity_delete` is deferred: the deleted pickup's row stays valid for the
  rest of the loop.

### The observer and load
:::snippet snippets/gameplay-pickups.c#observer
:::

:::snippet snippets/gameplay-pickups.c#load
:::

The query is created once per load with `query_new`, with five terms (up
to 16 are allowed):

- `Pickup` and `KlyTransform`, `AND`: required.
- `Spin`, `OPTIONAL`: matched where present.
- `KlyPlayer`, `NOT`: entities with it are skipped.
- `(InZone, *)`, `AND` with `NONE` access: only entities in some zone;
  `q.ids[4]` would tell you which zone.

`KLY_MODULE_REGISTER_DESC` passes `KlyComponentDesc` fields: `.on_add`
runs after a value is constructed, `.on_remove` before one is destroyed,
both with `.user`. Observers run when the change is applied, which for a
deferred `set_id` is the end-of-phase flush.

The `host_user` check matters: `KlyGameApi` only exists in the runtime.
Another host (a test executable, say) may pass `NULL`.

### Unload
:::snippet snippets/gameplay-pickups.c#unload
:::

The host removes the module's systems by itself; the query and the memory
are the module's to free.

### Place some pickups
Add to the end of
`~/jac-bobber/worlds/Main/zones/x+0000.y+0000.z+0000.kzone`:

```kdl
entity 7310000000000000010 {
    KlyName name="coin_a"
    KlyTransform { pos 19.0 0.7 17.0; rot 0.0 0.0 0.0 1.0; scale 0.3 0.3 0.3; }
    KlyStaticMesh asset=8614101272992829041 mesh=0
    KlyDynamic
    Pickup radius=1.5 value=5
    Spin speed=90.0
}
entity 7310000000000000011 {
    KlyName name="coin_b"
    KlyTransform { pos 21.0 0.7 17.0; rot 0.0 0.0 0.0 1.0; scale 0.3 0.3 0.3; }
    KlyStaticMesh asset=8614101272992829041 mesh=0
    KlyDynamic
    Pickup radius=1.5 value=5
}
```

### Play
```sh
KLY_INCLUDE_DIR=$PWD/include zig-out/bin/klyto-player ~/jac-bobber --modules
```

Two small crates sit a few metres from where Jac starts, the first one
turning. Walk into the
turning one, then the other. The log shows the observer once, then one
line per pickup; the first is worth 10 (it spins), the second 5:

```text
[info] pickups:0: entity ... keeps score now
[info] pickups:0: picked up 657256451c1b000a: 10 points
[info] pickups:0: picked up 657256451c1b000b: 15 points
```

The entity number in the first line depends on the run. The GUIDs are the
zone file's decimal numbers printed in hexadecimal (`%016llx`).
:::

### What just happened

`pickups.spin` and `pickups.collect` are both in `Update`. `collect` has
no query, so it is exclusive and the scheduler puts it in a level of its
own; `spin` shares a level with any system that doesn't conflict with it.
The deletions `collect` recorded were applied when `Update` ended, before
physics ran, so a collected pickup never reaches the renderer again.

## The module API at a glance

Everything a module can do to the ECS is in `KlyModuleApi`
(`include/kly/module.h`):

| Group | Functions |
| --- | --- |
| Components | `component_register`, `component_lookup` |
| Systems | `system_register`, `system_set_enabled` |
| Entities | `entity_new`, `entity_delete`, `entity_alive`, `entity_set_name`, `entity_name`, `entity_lookup` |
| Data | `add_id`, `remove_id`, `has_id`, `get_id`, `get_mut_id`, `ensure_id`, `set_id`, `target` |
| Queries | `query_new`, `query_free`, `query_iter`, `query_next`, `query_count` |
| Log | `log` (use `kly_mod_logf`) |

Shorthands: `KLY_MOD_GET`, `KLY_MOD_GET_MUT`, `KLY_MOD_ENSURE`, `KLY_MOD_SET`,
`KLY_MOD_HAS`. `entity_lookup` finds an entity by name, the one with the
lowest index if several share it.

And everything it can ask the runtime is in `KlyGameApi`
(`include/kly/runtime.h`): the tick number and step (`tick`, `dt`), input
actions by name (`action_value`, `action_down`, `action_pressed`),
entities by GUID, world positions, worlds and zone points, world shifts,
asset GUIDs by path, animator parameters, cameras and timeline directors.

:::warn
**No RNG, saves or agents from a module.** Engine functions such as
`kly_rng_stream`, `kly_save_*`, `kly_agents_*`, `kly_quat_slerp` or the
`kly_get` / `kly_set` macros are not in either table, and the player
exports no engine symbols, so a module that calls one fails to load with
`dlopen failed: ... undefined symbol`. [Deterministic replays](gameplay/replays)
shows a module-side random generator; [Saves](gameplay/saves) and
[NPC agents](gameplay/agents) say what host code is needed. See
[Known issues](reference/known-issues).
:::

## Troubleshooting

**`skipping pair "..." (unknown relation or target not loaded)`** in the
log while a zone loads. A zone file names a pair whose relation isn't
registered yet (its module didn't load) or whose target isn't in a loaded
zone.

**A system never runs.** Check that every `AND` term's component is
registered and present on the entities, and that no `KLY_MOD_LOOKUP`
returned 0: `component_lookup` returns 0 for a name it doesn't know, so a
misspelt name fails silently. Log `KLY_ID(T)` in `load` if in doubt.

**Data changes "a tick late".** The change was deferred: `set_id`,
`add_id` or `ensure_id` of a missing component inside a system lands at the
end of the phase. Read it in a later phase, or write through `get_mut_id`.

**Values differ between runs** or a replay diverges. Two systems in the same
level wrote the same data and one forgot to declare it: add the component to
the query with `KLY_ACCESS_WRITE`, or to `.extra_writes`. See
[Deterministic replays](gameplay/replays).

**A crash after a reload in a function of the old library.** Something kept
a pointer into the old library (a function pointer in a component, a
callback registered with `.user` from a static). See
[Hot reload](gameplay/hot-reload).

## Next

- [Hot reload](gameplay/hot-reload): change these components while the game
  runs.
- [Deterministic replays](gameplay/replays): prove the module is
  deterministic.
- [Saves](gameplay/saves): which of these components a save keeps.
- [Determinism rules](reference/determinism): the rules systems must follow.
- [C API](reference/api): every header.
