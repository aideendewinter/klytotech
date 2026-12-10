---
title: Systems and queries
summary: When scripts aren't enough - a hand-written game module with its own component, a system that runs over every entity that has it, and an observer.
time: 30 minutes
needs: Scripts and components (gameplay/components); comfortable with C
---

Component scripts call your code once per entity. Sometimes you want the
other shape, the one ECS engines such as Unity DOTS or Bevy use: a
**system** that runs once per tick over every entity matching a
**query**, with the components laid out in arrays. Klytotech's own
features are written that way, and your game can add systems in a
hand-written **game module**.

You don't need this for most games. Reach for it when one script on
thousands of entities is too slow, or when you need something scripts
don't offer: observers, or a [zone generator](worlds/generators).

In this guide you write a module named `spinners` with a `Spinner`
component and a system that turns every entity that has one.

## Add the module

:::steps
### List it in the project
**File > Project Settings...**, open **Game modules**, type `spinners`
in the **module name** field and press **Add module**. **Save**
(**Ctrl+S**).

### Create its source file
Adding a module only lists its name: the editor doesn't make its folder
or files. Create the folder `src/spinners/` in your project folder and an
empty `spinners.c` inside it, with your file manager or your own code
editor. Then open it in the Code panel, or in your own editor.
:::

:::note
**Creating files in src/ happens outside the editor.** **New Script**
makes files in `scripts/` only. See [Known issues](reference/known-issues).
:::

## Write it

Paste this into `src/spinners/spinners.c` and save:

:::snippet snippets/gameplay-module-system.c#module
:::

Saving a file under `src/` rebuilds the module. The Console says
`[modules] spinners loaded: 1 component(s), 1 system(s) (not run in the
editor)`, and errors go to the **Problems** panel like a script's.

Select an entity with a **Dynamic** component, choose **Add
Component > Spinner**, and press **F5**: it turns at 90 degrees a second.

## What the parts do

**The component.** `KLY_COMPONENT` declares the struct from a field list,
in the same `F(type, name, options)` form as a script; `KLY_COMPONENT_IMPL`
makes its description (once, in one `.c` file). `KLY_MODULE_REGISTER`
registers it in `kly_module_load`. Unlike a script, it has no callbacks
and no **Enabled** checkbox.

**Engine components.** A module links no engine code, so it looks up the
ids of the engine's components it uses: `KLY_MODULE_USES(KlyTransform)`
at the top, `KLY_MOD_LOOKUP(ctx, KlyTransform)` in `load`.

**Types first.** The editor loads your module only to learn its types; it
never runs its systems. `KLY_MODULE_TYPES_DONE(ctx)` returns there, so
register components before it and systems after it.

**The query.** A system's `query` lists up to 16 terms. Each names a
component, how the system uses it (`KLY_ACCESS_READ`, `KLY_ACCESS_WRITE`,
or `KLY_ACCESS_NONE` to filter only) and whether the entity must have it
(`KLY_OPER_AND`), may have it (`KLY_OPER_OPTIONAL`, its column is `NULL`
when absent) or must not (`KLY_OPER_NOT`).

**The system.** The engine calls it with batches of matching entities:
`it->count` of them, `it->entities`, one array per term
(`kly_field(it, T, index)`) and the tick's `it->dt`. The **phase** says
when it runs: `KLY_PHASE_PRE_UPDATE`, `KLY_PHASE_UPDATE` (where scripts'
updates run), `KLY_PHASE_POST_UPDATE` or `KLY_PHASE_PHYSICS_SYNC`.
Within a phase, systems run in `order`, then in the order they were
registered.

**The observer.** `.on_add` runs when the component is added to an
entity, after its value is made; `.on_remove` runs before it goes. They
are the ECS's events.

**Changes land later.** Systems run deferred: adding or removing
components and creating or deleting entities inside one is applied when
the phase ends, as in scripts.

**State.** Keep everything in components. On a hot reload the module is
unloaded and loaded again, its systems removed and registered again;
components are kept and migrated by field name. A `static` variable
doesn't survive.

## Determinism

The rules for scripts apply (see [Deterministic
replays](gameplay/replays#rules)): no clocks, no `rand()`, no threads of
your own, nothing that depends on memory addresses. A system marked
`multi_threaded` splits its entities across worker threads; it must then
only touch the rows it is given.

## Next

- [Write a zone generator](worlds/generators): a module that builds
  zones.
- [Scripting reference](gameplay/scripting): scripts reach the same API
  through `s->ctx`.
- [Build steps](reference/build#scripts-module): how modules are compiled.
- See the reference: [Problems and game modules](editor-tools/modules), [Code](editor-tools/code).
