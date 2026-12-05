---
title: NPC agents
summary: Characters who keep living while the player is elsewhere - what agents are, what a script can do with them today, and the host program that creates them.
time: 30 minutes
needs: Saves (gameplay/saves); for the second half, a source checkout of Klytotech
---

An **agent** is a character who keeps living while their zone isn't loaded:
a shopkeeper who opens in the morning and walks home at night, a courier
crossing the map, a rival who reaches the dungeon before you. Offscreen an
agent is a small record that moves along a **route graph** of points and
links, on its own schedule, in game time. When it walks into a zone around
the player, it becomes a normal entity you can see, talk to and push; when
that zone is unloaded again, it goes back to being a record.

Agents follow the same rules as the rest of the game: they are saved with
it, they replay exactly, and they are where they should be whether the
player was watching or not.

In this guide you see what a script can do with agents today, then the
host program that creates them, using a librarian in the example project
who spends the first minute of every two-minute day in the Library and
then walks to the Entrance Hall.

:::warn
**Agents can't be made in the editor or from scripts yet.** There is no
panel for route graphs or agent types, and scripts can't create agents.
They are made by a small C program of your own that links the engine, so
they need a source checkout of Klytotech rather than the installed editor.
See [Known issues](reference/known-issues).
:::

## Notice agents from a script

An agent that has become an entity carries the `KlyAgent` component, so
scripts find agents like any other component. This script, on the player,
says when one comes into the zones around the player and when one leaves:

:::snippet snippets/gameplay-agent-watch.c#script
:::

## How an agent lives

- **Route graph.** Points, each in a zone, and links between them with a
  travel time in seconds. Agents travel along links in game time, by the
  shortest path. Links can be closed or made slower while the game runs.
- **Agent type.** A name, the agent's own state (a struct of fields, saved
  with it like a component), how often its offscreen schedule runs, and two
  functions that turn it into an entity and back.
- **Schedule.** Runs offscreen only, every few seconds of game time and
  when the agent arrives somewhere. It can look at where the agent is,
  send it somewhere, make it wait, read world facts, post messages to the
  game, and draw from the agent's own random numbers.
- **Becoming an entity.** When an agent reaches a point in a zone that is
  fully loaded, your function creates its entity. From then on the game
  drives it like any other entity, and its schedule pauses. When the zone
  unloads, your other function writes the entity's state back into the
  agent.

## The host program

This part is C that links the engine, built in a source checkout with
`zig build`; it isn't a script.

:::steps
### Add the program to the build
Create `apps/librarian/main.c` and add it to the `apps` list in
`build.zig`:

```zig
.{ "klyto-librarian", .{"apps/librarian/main.c"} },
```

### The agent's state
:::snippet snippets/gameplay-librarian.c#state
:::

### The route graph
One point in the middle of each of the Main world's three zones, which sit
side by side: Entrance Hall, Gallery, Library.

:::snippet snippets/gameplay-librarian.c#routes
:::

### The schedule
It checks the time of day, sets off when the librarian should be
elsewhere, and posts a message when they leave or arrive.

:::snippet snippets/gameplay-librarian.c#schedule
:::

### Becoming an entity and back
Route points are in world coordinates; an entity's position is relative to
its zone, so the functions convert between the two.

:::snippet snippets/gameplay-librarian.c#handoff
:::

### Report and start
:::snippet snippets/gameplay-librarian.c#report
:::

:::snippet snippets/gameplay-librarian.c#main
:::

The order in `main` matters: the route graph goes to the runtime when it
is created, and the agent type is registered before a new game starts or
a save loads (a save naming an unknown type drops its agents).

### Run it
```sh
zig build
zig-out/bin/klyto-librarian examples/jac --ticks 7200
```

One report every ten seconds: the librarian sits in the Library, sets off
at 60 s, walks to the Gallery and on to the Hall, and becomes an entity
when they reach a zone that is fully loaded around Jac.

```text
t=   0.0 s  librarian offscreen    in Library        at x= 80.0
...
t=  60.0 s  librarian sets off from node 2 to node 0
```
:::

## Save and load an agent

```sh
zig-out/bin/klyto-librarian examples/jac --ticks 1800 --save /tmp/librarian.ksave
zig-out/bin/klyto-librarian examples/jac --ticks 3600 --load /tmp/librarian.ksave
```

The second run picks up at 30 s with the librarian still in the Library,
and they set off at 60 s as before: an agent's state, random numbers, place
on the route and schedule are all in the save.

## Troubleshooting

**The agent never becomes an entity.** It happens when the agent *arrives
at a point* in a fully loaded zone. Check the point's zone: zones are
named by cell, not by metres.

**The agent appears in the wrong place.** Route points are in world
coordinates; convert to the zone's coordinates when making the entity, as
above.

**The agent is gone after loading.** Register its type before loading the
save.

## Next

- [Saves](gameplay/saves): save profiles, and what a save keeps.
- [Deterministic replays](gameplay/replays): agents replay exactly too.
- [Worlds, zones and determinism](start/concepts): zones and what is
  loaded around the player.
