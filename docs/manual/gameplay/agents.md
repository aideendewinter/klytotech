---
title: NPC agents
summary: Give a character a life offscreen: a route graph, an agent type with a schedule, the handoff to and from a real entity, and saving it, all from a host executable that links the engine.
time: 45 minutes
needs: Saves (gameplay/saves), a C toolchain through zig build
---

An **agent** is a character that keeps living while its zone isn't loaded.
Offscreen it is a small record in the agent table: your reflected state
struct, its own random stream, a place on a coarse **route graph** and the
time of its next update. A background thread advances the table in
simulation time. When the agent reaches a zone the game simulates in full,
it is **materialized** into a normal entity; when that zone drops out of
full simulation, it is **dematerialized** back into the table.

In this guide you write a librarian who spends the first minute of every
two-minute day in the Library of the example project and then walks to the
Entrance Hall. You run it headless, watch it go from offscreen to
materialized, and save and load it.

:::warn
**Agents need host code.** The agent API (`kly/agents.h`) isn't in
`KlyModuleApi` or `KlyGameApi`, so a hot-reloaded game module can't create
agent types or agents, and `klyto-player` registers none. You write a small
executable that links the engine, as below. Nothing in the project files
declares agents or route graphs yet. See
[Known issues](reference/known-issues).
:::

## Concepts

- **Route graph.** Nodes are points with a zone key and a global position
  (metres, double); links have a travel time in seconds. Agents travel
  along links in simulation time; paths are found with a deterministic
  shortest-path search. Edges can be disabled or re-costed while the game
  runs (`kly_agents_set_edge_enabled`, `kly_agents_set_edge_cost`).
- **Agent type.** A name, a reflected state type, an **offline update**
  (your behaviour), how often it runs (`offline_tick`), and the
  **materialize** and **dematerialize** functions. Optionally an
  **online system**, an ECS system in `Update` over this type's
  materialized entities.
- **Offline update.** Runs on the agent thread, never touches the ECS, and
  may only use the `KlyAgentCtx` fields and helpers: `kly_agent_node`,
  `kly_agent_zone`, `kly_agent_travelling`, `kly_agent_travel_to`,
  `kly_agent_stop`, `kly_agent_sleep`, `kly_agent_post`, `kly_agent_fact`,
  and the agent's own generator `ctx->rng` (saved with it).
- **Handoff.** When an offscreen agent arrives at a route node in a zone at
  the Full tier, it is materialized. Your function creates the entity; the
  agent module then gives it the agent's GUID, the `KlyAgent` component, a
  tag named `Agent.<type name>`, a `Global` save profile marked as an agent,
  and `(InZone, zone)` if you didn't add one. While materialized, the agent
  gets **no offline updates**: the entity is the game's to drive, with the
  online system. When the zone drops below Full, your dematerialize
  function writes the state and position back and the entity is deleted.
- **Messages.** Offline updates post `KlyAgentMsg` values with
  `kly_agent_post`; the main thread reads them with `kly_agents_poll`.
  The other way, `kly_agents_notify` wakes one agent with an event and
  `kly_agents_set_fact` sets world facts agents read with
  `kly_agent_fact`.

Everything happens in simulation time, in (time, agent GUID) order, so
the table is the same whether the thread keeps up or not, and a replay
gives the same agents.

## Write the host

:::steps
### Add an app to the build
Create `apps/librarian/main.c` in your checkout and add a line to the
`apps` list in `build.zig`:

```zig
const apps = .{
    .{ "klyto-player", .{"apps/player/main.c"} },
    .{ "klyto-example-jac", .{ "apps/example-jac/main.c", "examples/jac/gen_jac.c" } },
    .{ "klyto-librarian", .{"apps/librarian/main.c"} },
    // ...
};
```

Each entry is an executable linked with the engine library and installed
into `zig-out/bin`.

### Includes and the agent's state
:::snippet snippets/gameplay-librarian.c#head
:::

:::snippet snippets/gameplay-librarian.c#state
:::

The state is an ordinary reflected struct: it is saved with the agent and
migrated by field name when its layout changes, like a component.

### The route graph
:::snippet snippets/gameplay-librarian.c#routes
:::

The example's Main world has cells 32 m wide, and its three zones sit side
by side along x: `x+0000` Entrance Hall, `x+0001` Gallery, `x+0002` Library
(`worlds/Main/Main.kworld`). `kly_route_add_link` adds both directions;
node indices are returned in order, so `NODE_HALL` is 0.

### The schedule
:::snippet snippets/gameplay-librarian.c#schedule
:::

The update runs every `offline_tick` seconds of simulation time, and also
when the agent arrives (`ctx->arrived`). It checks the time of day, sets
off when it should be elsewhere, and posts a message when it leaves or
arrives. `kly_rng_below(ctx->rng, 3)` draws from the agent's own stream.

### Materialize and dematerialize
:::snippet snippets/gameplay-librarian.c#handoff
:::

`at->pos` is global; the entity's `KlyTransform` is relative to its zone.
`kly_world_zone_anchor`, `kly_world_global_to_zone` and
`kly_world_zone_to_global` convert between them. `KlyDynamic` makes the
runtime move the entity to another zone when it walks across a border.

### Reporting
:::snippet snippets/gameplay-librarian.c#report
:::

`kly_agents_info` works for offscreen and materialized agents alike.

### main
:::snippet snippets/gameplay-librarian.c#main
:::

The order matters:

1. The route graph goes in `KlyRuntimeDesc.routes`; the runtime copies it,
   creates the agent table and attaches it to saves.
2. Register the state component and the agent type before any load: a
   save naming an unregistered type drops its agents.
3. Add the agent (queued until the next tick), then start a new game. Or
   load a save, which brings the agent back.

### Build and run
```sh
zig build
zig-out/bin/klyto-librarian examples/jac --ticks 7200
```

The host doesn't build game modules, so the log warns about the example
module's components (`skipping unknown component "JacGreeter"`); that is
expected. On stdout, one report every ten seconds and a line for each
message:

```text
t=   0.0 s  librarian offscreen    in Library        at x= 80.0
...
t=  60.0 s  librarian sets off from node 2 to node 0
```

Then the librarian walks: twenty seconds to the Gallery node, twenty more
to the hall. At the first node it reaches in a zone at the Full tier, the
report switches to `materialized` in that zone. The new game puts Jac in
the Entrance Hall, so the hall is Full; whether the Gallery is too depends
on the project's streaming settings.
:::

### What just happened

The agent table advanced every tick, in step 9 of the tick, after
streaming. The offline update ran at t = 0, 5, 10, ... seconds and did
nothing until the second half of the day began at t = 60 s. Then
`kly_agent_travel_to` planned the path Library, Gallery, Hall, and the
agent travelled along it in simulation time. Arriving at a node whose zone
was Full, the table asked the main thread to materialize it; your function
made the entity, and from then on the offline update stopped running.

## Save and load an agent

:::steps
### Save while offscreen
```sh
zig-out/bin/klyto-librarian examples/jac --ticks 1800 --save /tmp/librarian.ksave
```

At t = 30 s the librarian is still in the Library, offscreen.

### Load and continue
```sh
zig-out/bin/klyto-librarian examples/jac --ticks 3600 --load /tmp/librarian.ksave
```

The reports pick up at t = 30 s, and the librarian sets off at 60 s as
before. Agents live in their own save chunk (`AGNT`), state, random stream,
route position and schedule included. A materialized agent is
dematerialized into the save (its entity stays) so the chunk is complete.
:::

## Troubleshooting

**`agents: invalid agent type`.** The type description lacks a name, a
`state_type`, an `offline_update` or a `materialize` function.

**`agents: agent type 'Librarian' already registered`.** One name per
type.

**`agents: invalid agent 6c69627261720001`.** `kly_agents_add` got a type
index of 0 (the registration failed) or an unknown one, a GUID of 0, or a
node outside the route graph (was `.routes` passed to
`kly_runtime_create`?).

**`agents: agent 6c69627261720001 already exists`.** The GUID is in use:
for example, the agent was added and a save containing it was loaded too.

**The agent is gone after a load.** Its type wasn't registered before
`kly_runtime_load`. The loader records `agent type 'Librarian' is not
registered; agent 6c69627261720001 dropped` in the `KlySaveReport`, which
this host doesn't pass; pass one to see it (see [Saves](gameplay/saves)).

**The agent never materializes.** Materialization happens when the agent
*arrives at a node* in a Full zone; an agent standing at a node in a zone
that becomes Full later is handed over when that zone loads. Check the
node's zone key: `kly_zone_key("Main", kly_iv3(x, y, z))` takes cell
coordinates, not metres.

**The agent appears in the wrong place.** The route node's position is
global; materialize must convert it into the zone's frame, as above.

## Next

- [Saves](gameplay/saves): save profiles and the player's `--save` /
  `--load`.
- [Deterministic replays](gameplay/replays): agents are part of the
  digest (`#agents`).
- [Worlds, zones and determinism](start/concepts): zones and tiers.
- [Build steps](reference/build): the build file.
