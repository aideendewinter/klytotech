---
title: Determinism rules
summary: What determinism gives your game (replays, exact saves, hot reload), the rules your scripts follow to keep it, and how to check them with a recorded replay.
---

Klytotech's simulation is deterministic: the same project and the same
input give the same game, tick for tick, every time it runs. That gives
you three things:

- **Replays.** A recorded session is only the player's input. Played
  back, it reproduces the whole game exactly, so a bug report can be a
  recording you watch happen again.
- **Small, exact saves.** A save stores only what changed since the zone
  was authored, and a loaded game continues exactly as the saved one
  would have.
- **Hot reload.** Rebuilt scripts carry on from the state they left,
  without restarting the game.

The engine keeps its side of this everywhere: physics, animation,
timelines, streaming, world shifts, tile solving, foliage scatter and
zone generators give the same results on any number of worker threads.
Your scripts keep their side by following a few rules, because the
engine can't check them for you. This chest follows all of them:

:::snippet snippets/reference-determinism.c#fields
:::

## What is part of the simulation

| Part of the simulation (deterministic) | Not part of it (presentation) |
| --- | --- |
| Every component field of every entity | Rendering, frame rate, smoothing between ticks |
| Physics, contacts and character controllers | Audio mixing (what the speakers play) |
| Animation, timelines, cameras | UI animation (kgui transitions) |
| Which zones are loaded, decided at tick boundaries | How long loading takes |
| World shifts, portals, offscreen NPC agents | Graphics and audio settings (`settings.user`; the master volume) |
| Tile solving, zone generators, foliage scatter, terrain brushes | The GUIDs the editor gives new entities |
| Sound calls and Sound Emitters (which sounds start, stop and change, at which tick) | What the save folder holds (a recording keeps what the game read from it) |

Drawing any number of frames never changes the simulation. The
guarantee is the same results with the same build on the same platform;
identical results across platforms or compilers are not promised.

## The rules for scripts

### Keep state in fields

Everything that carries from one tick to the next goes in the script's
fields. Fields are what saves store, what replays compare and what hot
reload keeps (matched by field name).

- **Don't** keep game state in `static` variables or memory of your own:
  it is lost on reload, and saves and replays never see it.
- A field only the script needs: `KLY_HIDDEN`. A cache you can rebuild:
  `KLY_TRANSIENT` (never saved). Don't put real state in a transient
  field.
- **Don't** keep an entity handle from one tick to the next in your own
  memory: an entity can be destroyed or unloaded with its zone. Keep its
  GUID (`kly_guid`) in a `uint64_t` field and find it again with
  `kly_by_guid` (tag the field `KLY_ENTITY_GUID` to get a picker in the
  Inspector), or use a `KlyEntity` field tagged `KLY_ENTITY_REF`, which
  zone files and saves store as the target's GUID.

### Use simulation time

A tick is a fixed step: 1/60 s unless the game sets another rate. Use the
`dt` a callback receives (or `s->dt`), `s->time` (simulated seconds) and
`s->tick`.

:::snippet snippets/reference-determinism.c#time
:::

**Don't** read the wall clock to decide anything: `time()`, `clock()`,
`gettimeofday()`, `clock_gettime()`, `QueryPerformanceCounter()`,
`GetTickCount64()`. A frame's length depends on the machine; a tick's
doesn't. For "seconds since the chest opened", count it in a field, as
`open_for` does.

### Random numbers from a seed you keep

Keep a seed in a field and derive it from something stable: the entity's
GUID, a name, a counter. A counter-based roll, where the n-th roll is a
hash of the seed and n, is the simplest correct generator. The hash
helpers (`kly_hash_u64`, `kly_hash_combine`, `kly_hash_cstr`) come with
`kly/script.h`, and their results never change between engine versions.

:::snippet snippets/reference-determinism.c#seed
:::

:::snippet snippets/reference-determinism.c#roll
:::

**Don't** use `rand()`, `srand()`, `random()`, `drand48()` or the
operating system's entropy for anything that affects the game.

### Read input through actions

Read input only through the project's input actions: `kly_action`,
`kly_action_down` and `kly_action_pressed`. The actions are set up in the
**Input Map** panel and stored in [input.kdl](reference/formats#input).
They are what a recording stores, tick by tick.

**Don't** read keys, the mouse or gamepads any other way in a script. A
replay can't reproduce input it never recorded.

### Don't depend on an order you didn't choose

Callbacks run in a fixed order: script by script (by `order`, then by
name), entity by entity in GUID order, and contacts in the physics'
sorted order (the scripting guide, `docs/scripting.md`, lists the whole
order). `kly_find_all_with` returns entities lowest GUID first. Keep it
that way:

- **Don't** sort or iterate by pointer value, or use a hash map whose
  iteration order depends on addresses.
- If you gather entities yourself, sort them by GUID before acting on
  them.

### Don't wait on loading

Loading takes a different time on every machine, so the engine applies
zone loads only at tick boundaries, decided by the simulation itself.
Don't make gameplay depend on how long a load takes; `kly_shift_to`
already waits for its destination in simulation terms.

### Floating point

Scripts are compiled with `-ffp-contract=off` and `-fno-fast-math`, like
the engine. Don't base game decisions on `long double` or on maths
functions whose results differ between C libraries.

## Check it with a replay {#verify}

Record a session while you play, then replay it and compare the state
every tick:

```sh
klyto-player MyGame --modules --record session.rec
klyto-player MyGame --modules --headless --replay session.rec --verify
```

Use `--modules` in both runs when the project has scripts: it builds and
loads them (a [game build](reference/build#game-builds) has them built
in). `--record FILE` writes two files: `FILE`, the input actions per
tick, and `FILE.khash`, a digest of the state per tick. A verified replay
prints:

```text
replay verified: 1832 ticks
```

A divergence exits with code 2 (code 3 is a game build that can't start
at all) and names the first tick, component and entity where the state
differs; the component named is usually the script that broke a rule:

```text
klyto-player: replay diverged at tick TICK: COMPONENT of entity GUID (expected HASH, got HASH)
```

- A replay must start the way its recording did: a new game, or the same
  `--load SAVE`, at the same tick rate.
- It must verify on any number of workers: try `--workers 0` (everything
  on one thread) as well as the default.
- A changed input map replays by action name, with the warning
  `runtime: session input map differs; actions are matched by name`.
- A game build runs the same simulation as its project: a session
  recorded with one verifies with the other.
- `--digest` prints the state digest at the end of a run
  (`digest TICK HASH`), a quick way to compare two runs.

The flags are in [Command line](reference/cli#klyto-player); recording
in practice is in [Deterministic replays](gameplay/replays).

## The engine's lint {#lint}

For engine contributors: `tools/lint-determinism.sh` searches `engine/`
for wall-clock reads and unseeded randomness (`rand`, `srand`, `random`,
`drand48`, `time`, `clock`, `gettimeofday`, `clock_gettime`,
`QueryPerformanceCounter`, `GetTickCount`, `GetTickCount64`,
`timespec_get`, `kly_time_ns`, `kly_rng_entropy`). A line that reads the
clock for presentation only opts out with a comment saying why:

```c
uint64_t t0 = kly_time_ns(); // determinism: editor frame timing (presentation only)
```

The renderer, the RHI, the module build tooling and the platform's
thread and RNG implementations are exempt. The lint does not read a
project's `scripts/` or `src/`: search your own code for the same names.

## Next

- [Deterministic replays](gameplay/replays): recording and verifying sessions in practice.
- [Saves](gameplay/saves): what saves store and how loads continue exactly.
- [Worlds, zones and determinism](start/concepts): the ideas behind these rules.
