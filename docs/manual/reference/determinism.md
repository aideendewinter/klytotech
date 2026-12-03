---
title: Determinism rules
summary: The rules simulation code follows so that the same content, seeds and input always give the same game, with do and don't examples for game modules.
---

Klytotech's simulation is deterministic: the same project, the same seeds
and the same input produce the same state, tick for tick. That is what
makes a recorded session replay exactly (`klyto-player --replay FILE
--verify`), a save load and continue exactly, and a hot reload keep a game
running. The engine follows these rules everywhere; your game code has to
follow them too, because the engine can't check it for you.

The rules come from [Conventions](contrib/conventions) ("Determinism") and
the [Design document](contrib/design) ("Determinism"). This page turns them
into practical do and don't rules for game modules, with a module that
follows all of them:

:::snippet snippets/reference-determinism.c#component
:::

## What is deterministic, and what isn't

| Deterministic (simulation) | Not part of it (presentation) |
| --- | --- |
| Components of every entity, ECS systems in every phase | Rendering, frame rate, interpolation between ticks |
| Physics (Jolt, built with its cross-platform determinism option) | Audio mixing |
| Animation, timelines and cameras (their state is in components) | UI animation (kgui transitions) |
| Zone streaming: what is resident, decided at tick boundaries | How long loading takes |
| World shifts, portals, offscreen agents | Graphics settings (`settings.user`) |
| Tile solving (WFC), zone generators, foliage scatter, terrain brushes | The editor's own GUIDs for new entities |

The guarantee is the same results on the same platform with the same
build. Identical results across platforms or compilers are not promised
(an open question in the design). Rendering aims to be a deterministic
function of the scene too, but drawing any number of frames never changes
the simulation.

## Time

**Do** advance by the fixed step. A tick is `1/tick_hz` seconds (60 Hz
unless the runtime is created with another `tick_hz`). In a system the
step is `it->dt`; through the game API it is `g->dt(rt)`, and
`g->tick(rt)` is the tick index.

:::snippet snippets/reference-determinism.c#system
:::

**Don't** read the wall clock to decide anything: `time()`, `clock()`,
`gettimeofday()`, `clock_gettime()`, `QueryPerformanceCounter()`,
`GetTickCount64()` or `kly_time_ns()`. A frame's time depends on the
machine and its load; a tick's doesn't. If you need "seconds since the
door opened", count it in a component, as `open_for` does above.

## Randomness

**Do** keep a generator's state in a component and derive its seed from
something stable: the entity's GUID, the world seed, a name. Then the
sequence is saved with the entity, replayed with the session and kept
across a reload.

Game modules link no engine symbols (see [Your first game
module](gameplay/first-module)), and neither the module API table nor the
game API (`KlyGameApi`) offers the engine's random streams. The inline
hash helpers of `kly/mem.h` are available, so a counter-based roll (the
n-th roll is a hash of the seed and n) is the simplest correct generator:

:::snippet snippets/reference-determinism.c#roll
:::

Engine code, and code linked into the executable, uses the named streams
of `kly/rng.h`:

```c
KlyRng rng = kly_rng_stream("loot.chest");      /* seeded from the world seed + the name */
uint32_t roll = kly_rng_below(&rng, 6);
```

`kly_rng_stream` returns a fresh generator every call, so calling it again
next tick gives the same numbers again. Keep the `KlyRng` (16 bytes, two
`uint64_t`) where it survives, and register it with `kly_save_track_rng`
so saves carry its state. Named streams keep systems independent: a new
roll in one stream never shifts another. The world seed is the `seed` of
the start zone's `.kworld`.

**Don't** use `rand()`, `srand()`, `random()`, `drand48()` or OS entropy
for anything that affects the game. `kly_rng_entropy()` is the engine's
one explicit opt-in to nondeterminism: a session that uses it for
simulation won't replay.

## State

**Do** keep everything that carries from one tick to the next in
components. Component data is what saves store (as field deltas against
the authored zone), what replays compare and what hot reload migrates by
field name.

**Don't** keep game state in `static` variables, in the module's
`module_user` memory or in your own heap structures. The module's
per-load memory is for caches and queries; it is thrown away on every
reload, and saves and replay digests never see it. A field marked
`KLY_TRANSIENT` is never saved either: use it for caches that can be
rebuilt, not for state.

**Don't** keep pointers or entity handles in your own memory across
ticks: an entity can be destroyed, unloaded with its zone or moved to a
new handle. Keep references in component fields (a `uint64_t` field
tagged `KLY_ENTITY_REF`, which zone files and saves write as the target's
GUID), or keep the GUID (`g->entity_guid`) and look the entity up each
tick with `g->entity_by_guid`.

## Order

**Do** make results independent of iteration order, or impose an order.
Queries visit tables in creation order, which is a function of the
operations alone, but it changes when a save loads (tables are recreated in
an order of their own). The engine's own systems never depend on query
order: when order matters, they sort by GUID. Do the same.

**Don't** iterate anything keyed by pointer value, and don't use a hash
map whose iteration order depends on addresses. `KlyMap` iterates in
insertion order; sort anything else before iterating it.

**Do** merge parallel work by index. A system with `multi_threaded = true`
has its query's chunks split across jobs; structural changes (add, remove,
destroy) go through command buffers, which flush in system order and, per
buffer, in recorded order, so the result is the same on any number of
workers. Never combine results in the order jobs finish.

Systems with `main_thread = true` and no query run exclusively, in
registration order within their phase (or by `KlySystemDesc.order`), as the
example's `jac_game` systems do.

## Input

**Do** read input only through the project's input actions
(`g->action_value`, `g->action_down`, `g->action_pressed`; see
[input.kdl](reference/formats#input)). Actions are what recordings store,
per tick.

**Don't** read keys, the mouse or gamepads any other way in simulation
code. A replay can't reproduce input it never recorded.

## Streaming and loading

**Don't** make gameplay wait for a zone to load, or behave differently
depending on whether a load has finished. Loading takes a variable amount
of time, so the engine applies residency changes only at tick boundaries,
decided by simulation state (focus position, hints, portals); loads
requested in one tick apply in the next. Use stream hints to ask for zones
in advance; they raise priority but never force a synchronous load.

## Floating point

Engine code and game modules are compiled with `-ffp-contract=off` and
`-fno-fast-math`, so the same binary gives the same results (module
builds add the same flags; see [Build steps](reference/build)).

**Don't** add `-ffast-math`, `-Ofast` or `-ffp-contract=fast` to anything
that runs simulation, and don't rely on `long double` or on functions
whose results differ between libraries for game decisions.

## Seeds and hashes

**Do** derive seeds and generated names from `kly_hash_*`
(`kly_hash_u64`, `kly_hash_combine`, `kly_hash_cstr`). Their output never
changes between versions: changing it would change every world built from
it.

## Checking your work

### Replays

Record a session and verify it, on any worker count:

```sh
zig-out/bin/klyto-player examples/jac --headless --modules --ticks 600 --record session.rec
zig-out/bin/klyto-player examples/jac --headless --modules --replay session.rec --verify --workers 0
```

A verified replay prints `replay verified: 600 ticks`. A divergence exits
with code 2 and names the first tick, component and entity:

```text
klyto-player: replay diverged at tick TICK: COMPONENT of entity GUID (expected HASH, got HASH)
```

The digest compared every tick covers each entity's components (one cell
per GUID and component), the agent table, the physics state, the tick's
input actions and the runtime's own state (residency, GUID allocation,
RNG seed, time). A replay must start like its recording (a new game, or
the same `--load SAVE`), with the same tick rate (`runtime: session was
recorded at N Hz, the runtime ticks at M Hz`). A changed input map
replays by action name, with a warning: `runtime: session input map
differs; actions are matched by name`.

### The lint {#lint}

`tools/lint-determinism.sh` searches `engine/` for
calls to `rand`, `srand`, `random`, `drand48`, `time`, `clock`,
`gettimeofday`, `clock_gettime`, `QueryPerformanceCounter`,
`GetTickCount`, `GetTickCount64`, `timespec_get`, `kly_time_ns` and
`kly_rng_entropy`:

```text
Nondeterministic calls in engine code (add '// determinism: <reason>' if intentional):
engine/...
```

A line that reads the clock for presentation only (frame pacing, timing a
build) opts out with a trailing comment saying why:

```c
uint64_t t0 = kly_time_ns(); // determinism: editor frame timing (presentation only)
```

The renderer and RHI, the module build tooling and the platform's thread
and RNG implementations are exempt. The lint reads `engine/` only: it does
not check your project's `src/`. Search your module for the same names
yourself.

## Next

- [Deterministic replays](gameplay/replays): recording and verifying sessions in practice.
- [Saves](gameplay/saves): what saves store and how loads continue exactly.
- [Components and systems](gameplay/components): phases, queries and command buffers.
- [Worlds, zones and determinism](start/concepts): the ideas behind these rules.
