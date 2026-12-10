---
title: Timers, sequences and events
summary: Start one-shot and repeating timers on an entity, chain them into sequences with waits, and send events from one script to another. All of it saves, replays and survives a hot reload.
time: 20 minutes
needs: Scripts and components (gameplay/components)
---

A script can start **timers** on its entity: once after a wait, or again
and again. When one runs out, the script's `on_timer` callback runs with
the timer's name. Scripts also talk to each other with **events**: a name
and a small payload, sent to one entity or to every script.

Both belong to the game, not the computer: they count the game's ticks,
are saved with the entity, are checked by [replays](gameplay/replays)
and are kept across a [hot reload](gameplay/hot-reload). A cooldown that
was half done is still half done after a load.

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

## Timer calls

| Call | Does |
| --- | --- |
| `kly_timer_start(s, seconds, "name")` | Fires once, `seconds` from now. Returns a `KlyTimer`. |
| `kly_timer_repeat(s, seconds, "name")` | Fires every `seconds`, the first time `seconds` from now. |
| `kly_timer_start_ticks`, `kly_timer_repeat_ticks` | The same, in ticks. |
| `kly_timer_cancel(s, t)`, `kly_timer_cancel_named(s, "name")` | Stops one timer, or every timer with that name (`NULL`: all of them). |
| `kly_timer_left(s, t)`, `kly_timer_left_named(s, "name")` | Seconds until it fires; -1 when it isn't running. `kly_timer_left_ticks` counts ticks. |
| `kly_timer_running(s, "name")` | Whether a timer with that name is running. |
| `kly_timer_fired(s, "name")` | Whether it fired this tick, from any callback. |
| `kly_timer_is(t, "name")` | In `on_timer`: whether `t` is that timer. |

A timer belongs to the script that started it. List `on_timer` in the
script's `KLY_SCRIPT` line to be told when one fires; `t->count` says how
many times it has fired and `t->repeating` whether it will again. The name
is optional (pass `NULL`), but a name lets you ask about the timer later
without keeping its handle in a field.

## A cooldown

Start a timer when the action is used, and refuse the action while it
runs:

:::snippet snippets/gameplay-timers.c#cooldown
:::

Add a `dash` button action in **View > Input Map** to try it.

## A repeating timer

Start it once, in `on_start`, and handle it in `on_timer`:

:::snippet snippets/gameplay-timers.c#repeat
:::

A repeating timer keeps its beat: it fires exactly every period, however
long the game runs.

## A sequence with waits

Where you would write a coroutine in Unity (`yield return new
WaitForSeconds(2)`), start a timer named after what comes next, and do it
in `on_timer`:

:::snippet snippets/gameplay-timers.c#sequence
:::

The **step** field says where the sequence is, so `on_update` knows what
to animate and the Inspector shows *Warning* or *Open* while you play.
`kly_timer_left_named` tells how far through a step the gate is.

## Events between scripts

`kly_send(s, entity, "name", &payload)` sends an event to every script on
another entity that lists `on_event`; `kly_broadcast(s, "name", &payload)`
sends it to every script that does. The payload (`KlyScriptEvent`) has
room for a number (`value`), a vector (`vec`), an entity (`entity`) and a
short text (`text`); pass `NULL` when there is nothing to say. In
`on_event`, `ev->sender` is the entity that sent it.

:::snippet snippets/gameplay-timers.c#events
:::

## When things happen

Timers and events run at fixed points of the tick, the same in every run
and with any number of worker threads:

- **Timers** fire in the Update phase, after `on_start` and before
  `on_fixed_update` and `on_update`. A timer started in tick *N* for *k*
  ticks fires in tick *N + k*. Seconds become the nearest whole number of
  ticks, at least one.
- When several timers fire in one tick, they go script by script (by
  `KLY_SCRIPT_OPTIONS(.order)`, then name), then entity by entity in
  GUID order, then by the tick they were due, then in the order they were
  started.
- **Events** are never delivered at once. Ones sent up to and in
  `on_update` arrive after every `on_update`; ones sent later (in
  `on_late_update` or the contact callbacks) arrive after the contact
  callbacks. They arrive in the order they were sent. An event sent from
  `on_event` arrives in the same round, after the ones already waiting.
  Up to 4096 events a tick (`KLY_EVENT_MAX_PER_TICK`); past that,
  `kly_send` returns `false`.

## Good to know

- **Saves and replays.** Timers live in a hidden field of the script
  (`script_timers`), so a save keeps them and a load continues them on
  the same ticks. Events never wait from one tick to the next, so there
  is nothing about them to save.
- **Disabled scripts** keep their timers counting. A timer that runs out
  while the script is disabled fires on the first tick it runs again; a
  repeating one fires once for the beats it missed and keeps its beat.
  Disabled scripts and scripts that haven't started don't get events.
- **Copies start clean.** An entity made with `kly_spawn` or
  `kly_spawn_prefab` has no timers, whatever the original had.
- **Removing the script** or destroying the entity ends its timers.
- **Fields still work** for anything a timer doesn't fit, such as a
  value that ramps every tick: count `dt` in a field, and keep it out of
  the Inspector with `KLY_HIDDEN`.
- **Cutscenes** are timed better in the **Timeline**: a script starts one
  with `kly_play` and listens for its signals with `kly_signal_fired`.
  See [Cutscenes and cameras](look/cutscenes).

## Next

- [Spawn and destroy entities](gameplay/spawning): a spawner on a timer.
- [Prefabs](gameplay/prefabs): spawn whole groups of entities.
- [Debug a script](gameplay/debugging): watch a timer run.
