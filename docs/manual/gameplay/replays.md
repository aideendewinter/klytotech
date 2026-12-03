---
title: Deterministic replays
summary: Record a play session, replay it headless with verification, break determinism on purpose and read the divergence report, and give a module its own deterministic random numbers.
time: 30 minutes
needs: Your first game module (gameplay/first-module)
---

The simulation is deterministic: the same project, the same build and the
same input give the same state, tick after tick, on any number of worker
threads. A recorded session is therefore just the input, plus a digest of
the state of every tick to check against. In this guide you:

- write a `wander` module whose entities walk to random points, using a
  random generator the module keeps in a component;
- record a session in a window and verify it headless;
- break determinism on purpose and read which entity and component
  diverged, and at which tick;
- learn the rules that keep module code deterministic.

## What a session holds

`klyto-player --record FILE` writes two files:

- `FILE`: the tick rate, a hash of the input map, the project name and the
  input actions of every tick;
- `FILE.khash`: the state digest of every tick.

The digest has one cell per (entity GUID, component), hashed from the
component's reflected fields, plus `(Relation)` cells for pairs and cells
for state outside components: `#agents`, `#physics/<world>`, `#input`,
`#residency`, `#guid`, `#rng`, `#time`. Entities without a GUID share one
`#anonymous` group. `KLY_TRANSIENT` fields are left out, so caches may
differ without failing a replay.

`--replay FILE` feeds the recorded actions back instead of the keyboard;
with `--verify`, the runtime digests each tick and compares it with the
recording, stopping at the first difference.

## A module that uses random numbers

The engine's generators (`kly/rng.h`: `kly_rng_stream`, `kly_rng_below`,
...) are engine functions, which a module can't call (see
[Components and systems](gameplay/components)). The way to get random
numbers in a module is to keep the generator's state **in a component**:
it is then saved with the game, restored on load, and covered by the
digest.

:::steps
### Declare the module
Add `module "wander"` to `~/jac-bobber/project.kproj` and create
`~/jac-bobber/src/wander/wander.c`.

### The head and the component
:::snippet snippets/gameplay-wander.c#head
:::

:::snippet snippets/gameplay-wander.c#component
:::

`rng` is 64 bits of generator state. It is `KLY_HIDDEN`, not
`KLY_TRANSIENT`: it must be saved and digested, or a loaded game would draw
other numbers than the one that saved.

### The generator
:::snippet snippets/gameplay-wander.c#rng
:::

SplitMix64 is a small, well-known generator; this is the module's own
code, not engine code. The stream for each entity is seeded from a name
and the entity's GUID, so it doesn't depend on the order entities were
created or loaded in.

### The system and load
:::snippet snippets/gameplay-wander.c#system
:::

:::snippet snippets/gameplay-wander.c#load
:::

The system reads `KlyGuid` (looked up like any engine component) to seed
each stream. Every entity loaded from a zone file has one.

### Add two wanderers
At the end of the hall's zone file,
`~/jac-bobber/worlds/Main/zones/x+0000.y+0000.z+0000.kzone`:

```kdl
entity 7310000000000000020 {
    KlyName name="wanderer_a"
    KlyTransform { pos 12.0 0.5 20.0; rot 0.0 0.0 0.0 1.0; scale 0.4 0.4 0.4; }
    KlyStaticMesh asset=8614101272992829041 mesh=0
    KlyDynamic
    Wander radius=3.0 speed=1.5
}
entity 7310000000000000021 {
    KlyName name="wanderer_b"
    KlyTransform { pos 22.0 0.5 22.0; rot 0.0 0.0 0.0 1.0; scale 0.4 0.4 0.4; }
    KlyStaticMesh asset=8614101272992829041 mesh=0
    KlyDynamic
    Wander radius=4.0 speed=1.0
}
```
:::

## Record and verify

:::steps
### Record a session in a window
```sh
KLY_INCLUDE_DIR=$PWD/include zig-out/bin/klyto-player ~/jac-bobber --modules --record /tmp/walk.rec
```

Walk Jac around for twenty seconds or so; push the crate if you like. The
two small crates wander. Close the window. The player prints the tick count
and leaves `/tmp/walk.rec` and `/tmp/walk.rec.khash`:

```text
1342 ticks
```

### Replay and verify, headless
```sh
KLY_INCLUDE_DIR=$PWD/include zig-out/bin/klyto-player ~/jac-bobber --modules --replay /tmp/walk.rec --verify --headless
```

Headless replays run to the end of the recording, as fast as they can:

```text
replay verified: 1342 ticks
1342 ticks
```

The exit code is 0.

### Verify with another thread count
```sh
KLY_INCLUDE_DIR=$PWD/include zig-out/bin/klyto-player ~/jac-bobber --modules --replay /tmp/walk.rec --verify --headless --workers 0
```

`--workers 0` runs every system inline on the main thread. The replay
still verifies: the scheduler's results never depend on threads.
:::

The file name is yours to choose; the engine's own docs use `.rec`.

## Break it on purpose

:::steps
### Seed from the clock
In `wander.c`, add `#include <time.h>` and change the seed line in
`wander_system` to:

```c
w[i].rng = stream_seed("wander", guid[i].value) ^ (uint64_t)time(NULL);
```

### Replay the old session
Run the same verify command. The module builds again, and the replay stops
at the first tick whose state differs:

```text
klyto-player: replay diverged at tick 1: KlyTransform of entity 657256451c1b0014 (expected 3f0c..., got 91a2...)
```

The exit code is 2. The tick number, the component (the first differing
cell in the order of the digest, so `KlyTransform` or `Wander`) and the
hashes depend on your run.

### Find the entity
The GUID prints in hexadecimal, zone files use decimal. Convert it:

```sh
printf '%d\n' 0x657256451c1b0014
```

```text
7310000000000000020
```

That is `wanderer_a`.

### Undo the change
Remove the `time(NULL)` term. Record a new session if you changed
anything else: a session verifies only against the code that recorded it.
:::

## Rules for deterministic module code {#rules}

The engine keeps its own code deterministic and checks it
(`tools/lint-determinism.sh` scans `engine/`, not your project). For your
module, the rules are:

1. **Time comes from the tick.** Use `it->dt` and `g->tick(rt)`, never
   `time()`, `clock()`, `gettimeofday` or a frame time.
2. **Random numbers come from saved state.** No `rand()`, no addresses, no
   `/dev/urandom`. Seed from GUIDs and names, keep the state in a component.
3. **Iterate in a defined order.** Query order is the ECS's and is
   deterministic. Don't order by pointer values or by a hash of pointers.
4. **Declare what you write.** Two systems in the same level that write the
   same data without declaring it race. Put every component a system
   writes in its query with `KLY_ACCESS_WRITE`, or in `.extra_writes`.
5. **No threads of your own.** Let the scheduler split work
   (`.multi_threaded`).
6. **Keep state in components.** Static variables aren't saved, aren't
   digested and reset on hot reload.
7. **Mind the floating point.** Modules build with `-ffp-contract=off` and
   `-fno-fast-math`, so the same build on the same platform gives the same
   bits. `sinf`, `cosf` and the other libm functions may give different
   bits on another platform or C library: the guarantee is the same
   platform and build. See [Determinism rules](reference/determinism).
8. **Don't hot reload while recording.** When a reload happens depends on
   when you saved the file.

## Troubleshooting

**`klyto-player: --verify needs --replay`** and
**`klyto-player: --record and --replay are exclusive`.** As they say.

**`runtime: missing or invalid digest stream for /tmp/walk.rec`.** The
`.khash` file is missing or isn't a digest stream. Keep both files
together.

**`runtime: digest stream is corrupt at tick 812`.** The `.khash` file was
cut short or damaged; the replay reports a `#corrupt` divergence there.

**`runtime: session was recorded at 30 Hz, the runtime ticks at 60 Hz`.**
The session was made with another tick rate; it can't replay.

**`runtime: session input map differs; actions are matched by name`.** The
project's `input.kdl` changed since the recording. Actions that kept their
name still replay; if none did, the log says
`runtime: no recorded action matches the input map`.

**`runtime: session was recorded with project "..."`.** A warning: the
session comes from another project.

**`replay diverged` at an early tick, every time, without changes.** The
recording ran with modules that the replay lacks, or the other way round:
pass `--modules` to both. A module that failed to build in one run
diverges too.

**`replay diverged at tick N: #anonymous of entity 0000000000000000`.** The difference is in an entity without a GUID, typically one
a module spawned at run time. Entities without a GUID are hashed together,
so the report can't say which.

## Next

- [Saves](gameplay/saves): save and load state, and replay from a save
  with `--load`.
- [Determinism rules](reference/determinism): the full list.
- [Command line](reference/cli): every player option.
- [Components and systems](gameplay/components): access modes and
  levels.
