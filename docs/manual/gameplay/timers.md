---
title: Timers and sequences
summary: Cooldowns, repeating timers and step-by-step sequences with waits, written as fields so they save, replay and survive a hot reload.
time: 15 minutes
needs: Scripts and components (gameplay/components)
---

Klytotech has no timer objects, `Invoke` or coroutines. You don't need
them: a timer is a number in a field that your update counts up or down.
That has a bonus over other engines' timers: a field is saved with the
game, compared by replays and kept across a hot reload, so a cooldown
that was half done is still half done after a load.

This page shows the three patterns most games need. Each is a complete
script you can paste.

## The game's clock

Every callback gets the game's time, never the computer's:

| You want | Use |
| --- | --- |
| The length of this tick (1/60 s) | `dt`, or `s->dt` |
| Seconds since the game started | `s->time` |
| Ticks since the game started | `s->tick` |

These only move while the game runs: pausing (**F6**) stops them, and
**Step** (**F7**) moves them by one tick. Never read the computer's clock
(`time()`, `clock()`) to decide anything; see [Deterministic
replays](gameplay/replays#rules).

## A cooldown

Store the time the action is ready again, and compare:

:::snippet snippets/gameplay-timers.c#cooldown
:::

Add a `dash` button action in **View > Input Map** to try it. `ready_at`
is a `double`, like `s->time`, so it stays exact after hours of play.

## A repeating timer

Count a field down by `dt`, and add the period back when it runs out:

:::snippet snippets/gameplay-timers.c#repeat
:::

Adding the period back (`left += period`) rather than setting it
(`left = period`) keeps the beat even when the period isn't a whole
number of ticks.

## A sequence with waits

Where you would write a coroutine in Unity (`yield return new
WaitForSeconds(2)`), keep a **step** field and the time spent on that
step, and switch on the step:

:::snippet snippets/gameplay-timers.c#sequence
:::

`KLY_ENUM` names the steps, so the Inspector shows *Warning* or *Open*
instead of a number while you play. Each case is one "between two
waits" part of the coroutine.

## Good to know

- **Fields, not statics.** A `static float timer` is shared by every
  entity with the script, lost on hot reload and missing from saves. Put
  it in a field; use `KLY_HIDDEN` to keep it out of the Inspector.
- **Waiting a number of ticks** works the same way with a `uint64_t`
  field set from `s->tick`.
- **Several timers on one entity** are just several fields.
- **Cutscenes** are timed better in the **Timeline**: a script starts one
  with `kly_play` and listens for its signals with `kly_signal_fired`.
  See [Cutscenes and cameras](look/cutscenes).

## Next

- [Spawn and destroy entities](gameplay/spawning): a spawner on a timer.
- [Debug a script](gameplay/debugging): watch a timer run.
- [Hot reload](gameplay/hot-reload): change the waits while the game runs.
