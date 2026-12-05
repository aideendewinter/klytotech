---
title: Deterministic replays
summary: What determinism gives your game, the rules your scripts follow to keep it, a script with random numbers that replays exactly, and how to record and verify a session.
time: 25 minutes
needs: Scripts and components (gameplay/components)
---

Klytotech games are **deterministic**: the same project and the same player
input give the same game, tick for tick, every time, on any machine of the
same platform. That gives you:

- **Replays for free.** A recording is only the player's input. Played
  back, it reproduces the whole session: every enemy, every physics crate,
  every random roll.
- **Bug reports you can reproduce.** A tester's recording replays the bug
  on your machine, and a check tells you the exact tick, entity and
  component where two runs first differ.
- **Small saves.** The world is rebuilt from your zones, so a save keeps
  only what changed ([Saves](gameplay/saves)).

The engine keeps its own side deterministic. Your scripts keep theirs by
following a few rules.

## Rules for scripts {#rules}

1. **Time comes from the game.** Use `dt`, `s->time` and `s->tick`, never
   the computer's clock (`time()`, `clock()` and friends).
2. **Random numbers come from a field.** Don't use `rand()`. Keep a small
   generator's state in a `KLY_HIDDEN` field and seed it from something
   that is the same every run, such as the entity's GUID (below).
3. **Keep state in fields.** `static` variables aren't saved, aren't
   checked by replays and reset on every hot reload.
4. **No threads of your own.** Callbacks already run in a fixed order.
5. **Don't depend on memory addresses.** Don't sort or pick by pointer
   values; sort by GUID or name.
6. **Don't hot reload while recording.** When a reload happens depends on
   when you saved.

Floating-point maths gives the same bits for the same build on the same
platform; a replay recorded on Windows may not verify on Linux. The full
list is in [Determinism rules](reference/determinism).

## Random numbers that replay

:::note
**Scripts have no random-number functions yet.** The engine's own
generators can't be called from a script. Until they can, use a few lines
of your own, as here.
:::

:::steps
### Write the script
Make a script named `Wander` (**Add Component > New Script...**) and
replace it with:

:::snippet snippets/gameplay-wander.c#script
:::

:::snippet snippets/gameplay-wander.c#random
:::

:::snippet snippets/gameplay-wander.c#callbacks
:::

The generator's whole state is the `rng` field. Because it is a field, a
save keeps it (a loaded game draws the same numbers the saved one would
have), a replay checks it, and a hot reload keeps it. Seeding from the
entity's GUID gives every wanderer its own sequence, the same in every
run, whatever order the entities were loaded in.

### Add two wanderers
Drag two crates from the Assets panel's `kit` folder into the hall, set
their **scale** to `0.4`, add **KlyDynamic** and the `Wander` script to
each. Give one a **radius** of `4`.

### Play
Press **F5**. The two crates walk to random points around where they
started, the same points every time you play.
:::

## Record and verify a session

:::warn
**Recording and replaying are outside the editor for now.** Play mode has no
record or replay button; your built game does it from its command line.
See [Known issues](reference/known-issues).
:::

:::steps
### Build the game
**File > Build Game...**, then **Build** (see
[Package your game](ship/package)), and open the output folder.

### Record
From a terminal in that folder (the executable is named after your game):

```powershell
.\Jacs-First-Session.exe --record walk.rec
```

Walk around for a while, push the crate, then close the window. The game
writes `walk.rec` (your input) and `walk.rec.khash` (a fingerprint of the
game's state for every tick).

### Replay and verify
```powershell
.\Jacs-First-Session.exe --replay walk.rec --verify --headless
```

The replay runs without a window, as fast as it can, and compares every
tick with the recording:

```text
replay verified: 1342 ticks
```

Leave out `--headless` to watch it.
:::

## Break it on purpose

:::steps
### Seed from the clock
In `Wander.c`, change the seed line in `Wander_on_start` to use the clock,
which breaks rule 1:

```c
self->rng = kly_guid(s, kly_self(s)) ^ (uint64_t)time(NULL);
```

Add `#include <time.h>` at the top, save, and build the game again.

### Record and replay
Record a short session and replay it as above. This time the replay stops
at the first tick that differs and names what differed:

```text
klyto-player: replay diverged at tick 1: Wander of entity 657256451c1b0014 (expected 3f0c..., got 91a2...)
```

The tick, the component and the entity's GUID tell you where to look. The
Inspector shows each entity's **GUID** at the top.

### Put it back
Remove the clock from the seed. A recording verifies only against the game
that recorded it, so record again after any change to your scripts.
:::

## Troubleshooting

**`replay diverged` at an early tick, every time.** Something in a script
breaks a rule above: the clock, `rand()`, a `static` variable, or the order
of a loop over pointers.

**The replay warns that the input map differs.** You changed the Input Map
since recording; actions are matched by name, so renamed actions don't
replay.

**A replay started from a save.** Pass the same `--load` file to the replay
as to the recording.

## Next

- [Saves](gameplay/saves): what a save keeps.
- [Determinism rules](reference/determinism): every rule, in full.
- [Command line](reference/cli): every option of the game executable.
