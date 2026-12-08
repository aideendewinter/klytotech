---
title: Deterministic replays
summary: What determinism gives your game, the rules your scripts follow to keep it, a script with random numbers that replays exactly, and how to record and verify a session in the Play panel.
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
2. **Random numbers come from `kly_random`.** Don't use `rand()`; the
   script functions below give the same numbers in every run.
3. **Keep state in fields.** `static` variables aren't saved, aren't
   checked by replays and reset on every hot reload.
4. **No threads of your own.** Callbacks already run in a fixed order.
5. **Don't depend on memory addresses.** Don't sort or pick by pointer
   values; sort by GUID or name.
6. **Don't hot reload while recording.** When a reload happens depends
   on when you saved. Edits that reach the game while recording (the
   Inspector's, on the game or the scene) are debug edits: the recording
   keeps them, with the tick they arrived at, and a replay makes them
   again there.

Floating-point maths gives the same bits for the same build on the same
platform; a replay recorded on Windows may not verify on Linux. The full
list is in [Determinism rules](reference/determinism).

## Random numbers that replay {#random}

A script rolls dice with these:

| Call | Gives |
| --- | --- |
| `kly_random(s)` | A number from 0 up to 1. |
| `kly_random_range(s, lo, hi)` | A number from `lo` up to `hi`. |
| `kly_random_int(s, lo, hi)` | A whole number from `lo` to `hi`, both included (a die: `kly_random_int(s, 1, 6)`). |
| `kly_random_chance(s, p)` | True with probability `p` (`0.25`: one time in four). |
| `kly_random_u32(s)`, `kly_random_u64(s)` | Raw 32 or 64 random bits. |

They are like Unity's `Random.value` and `Random.Range`, with one
difference: the numbers are the same in every run. Each entity, script
and tick draws its own numbers, so two enemies don't move in step, a
replay draws exactly what the recording did, and a loaded save draws what
the original game would have.

:::steps
### Write the script
Make a script named `Wander` (**Add Component > New Script...**) and
replace it with:

:::snippet snippets/gameplay-wander.c#script
:::

:::snippet snippets/gameplay-wander.c#callbacks
:::

Each time the entity arrives, it picks its next point with
`kly_random_range`, up to **Radius** metres from home.

### Add two wanderers
Drag two crates from the Assets panel's `kit` folder into the hall, set
their **Scale** to `0.4`, add **Dynamic** and the `Wander` script to
each. Give one a **Radius** of `4`.

### Play
Press **F5**. The two crates walk to random points around where they
started, the same points every time you play.
:::

## Record and verify a session

The **Play** panel records a session and plays it back, checking every
tick against the recording.

:::steps
### Record
Click **Record** in the Play panel (or **Play > Play and Record**). The
game starts as with **Play**, and the panel says *Recording*. Walk
around for a while, push a crate, then press **Shift+F5** to stop. The
panel says how many ticks it recorded.

### Replay
Click **Replay** (**Play > Replay Last Recording**). The game starts
again from the beginning and plays your recorded input by itself, while
the engine compares the game's state with the recording every tick. When
the recording ends, the game holds its last frame and the panel says:

```text
Replay verified: 1342 ticks match the recording
```

Press **Shift+F5** to stop.

:::shot gameplay-replay-verified
The Play panel at the end of a replay: Running, holding the last frame, with the status Replay verified: 181 ticks match the recording, and the same line in the Console
caption: A replay that matched its recording, tick for tick.
:::
:::

Besides your input (the actions' values every tick), a recording keeps
what came from outside the game: game UI events (clicks, sliders, answers
to `kly_input_listen`), the player's input bindings when it started, the
debug edits made from the editor, what save slot requests read and
returned (a loaded save's bytes, the slots listed), and when a loaded
save's streaming settled. Each is kept at the number of ticks since
recording began, so a load that turns the game's own tick back doesn't
move them. A replay takes these from the recording instead of from you
and writes nothing to the player's files or the save folder.

**Replay** plays the last recording you made,
`.klyto/replays/last.krec`; each **Record** keeps the one before as
`.klyto/replays/N.krec` (the newest ten). A replay runs the project as it is now, so after
you change a script or the scene, record again.

Your built game records and replays too, from its command line
(`--record`, `--replay` and `--verify`), so a tester can send you a
recording of a bug: see [Command line](reference/cli).

## Break it on purpose

:::steps
### Use rand()
In `Wander.c`, add `#include <stdlib.h>` and `#include <time.h>` at the
top, seed C's own generator from the clock in `Wander_on_start`, which
breaks rules 1 and 2:

```c
srand((unsigned)time(NULL));
```

and pick the next point with `rand()` in `Wander_on_update`:

```c
self->target.x = self->home.x + self->radius * (rand() / (float)RAND_MAX * 2 - 1);
```

Save.

### Record and replay
**Record** a short session and **Replay** it. This time the Play panel
says, as soon as it happens, where the replay first differs from the
recording:

```text
Replay diverged at tick 1: Wander of entity 657256451c1b0014 (expected 3f0c..., got 91a2...)
```

The tick, the component and the entity's GUID tell you where to look. The
Inspector shows each entity's **GUID** at the top.

### Put it back
Go back to `kly_random_range`, remove `srand`, and record again.
:::

## Troubleshooting

**`replay diverged` at an early tick, every time.** Something in a script
breaks a rule above: the clock, `rand()`, a `static` variable, or the order
of a loop over pointers.

**`Replay diverged` after you changed something.** A replay runs the
project as it is now. Record again after changing a script, the scene or
the Input Map.

**Replay is greyed out.** There is no recording yet: click **Record**
first.

**A built game's replay started from a save.** Pass the same `--load`
file to the replay as to the recording.

## Next

- [Saves](gameplay/saves): what a save keeps.
- [Determinism rules](reference/determinism): every rule, in full.
- [Command line](reference/cli): recording and replaying a built game.
- See the reference: [Play mode](editor/play).
