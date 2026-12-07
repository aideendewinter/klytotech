# Klytotech Engine — Design Document

Nov 23, 2026 · Ada Graves

## Overview

Klytotech is a 3D game engine written in C, built around **zones in a world** rather than scenes. The editor runs the same runtime as the game. Its standout features are seamless zone streaming with baked LODs, portals that work across zones and worlds, and scripted shifts between parallel worlds.

**Goals**

- One continuous world made of zones of one or more cells. Only the active zone and its linked neighbours are loaded in full; everything else visible is a baked LOD.
- Procedural generation designed in from v0: rule-based 3D tilemaps solved with wave function collapse, and seeded zone generators that regenerate in the background.
- Building as easy as Townscaper or Tiny Glade, indoors and out, with automatic batching and mesh merging.
- Portals as a first-class feature: rendering, traversal, physics and streaming all aware of them.
- A living world: save profiles that store only what changed, and NPC agents that keep their schedules while offscreen, with behavior fully in designers' hands.
- Deterministic engine systems; only designers introduce randomness.
- An editor that always makes the active zone and its boundaries obvious, with crash-isolated play mode, a node graph framework and an extensions interface.
- Hot-reloadable gameplay code, with editor support driven by reflected types.
- Every graphics option available to scripts, so games can offer it to players.

**Non-goals for v1**

- Consoles, mobile and web.
- Networking and multiplayer.
- Visual scripting.
- D3D12 and Metal backends. The RHI is designed so they can be added later.

**Platforms:** Windows and Linux first-class, macOS through MoltenVK.

**Stack**

| Area | Choice | Notes |
| --- | --- | --- |
| Language | C17, moving to C23 where compilers allow | Dear ImGui and Jolt are the only C++ dependencies, both behind C APIs |
| Build | Zig build system and toolchain | Cross-compiles to every desktop target; `zig cc` also builds hot-reloaded game modules |
| Platform | SDL3 | Window, input, gamepads, audio device, Vulkan surface |
| Graphics | Own RHI, Vulkan 1.3 baseline | volk loader, VMA allocator |
| Shaders | Slang | Compiled to SPIR-V; HLSL/MSL outputs reserved for future backends |
| Physics | Jolt via JoltC | One physics system per loaded world |
| Editor UI | Dear ImGui (docking) via cimgui | Custom Klytotech theme and widget layer |
| Game UI | Own framework | Retained tree, flex layout, gamepad navigation |
| ECS | Own | Archetype storage, Flecs-style type registration and reflection |
| Assets | cgltf, stb_image, KTX, meshoptimizer | meshoptimizer also drives LOD simplification |
| Text | FreeType + HarfBuzz | Shared by editor and game UI |
| Audio | miniaudio |  |

## User story: Jac's first session

Jac goes from an empty project to an interior linked by a portal to an outdoor world in one session. Each step below names the system that makes it work.

| # | Jac does | Engine behaviour | Section |
| --- | --- | --- | --- |
| 1 | Opens Klytotech | Welcome screen: recent projects, Open, New Project | Editor |
| 2 | Creates a new project | Project scaffolded with world `Main` and zone `w:Main/x+0000.y+0000.z+0000`, which becomes the active zone | Worlds and zones |
| 3 | Renames the zone to "Entrance Hall" | Display name saved in the world file. The location ID never changes, so links and references stay valid | Worlds and zones |
| 4 | Imports Blender assets | glTF import; meshes, materials and textures cooked in the background; portal faces and kit metadata read from glTF extras | File formats |
| 5 | Defines a tileset: walls, ceilings, walls with door holes, doors, and their rules | Each tile gets sockets on its faces, a layer and a weight. Tiles on different layers may share a cell (door-hole wall plus door) | Editor |
| 6 | Paints rooms and walls on the 3D grid | The WFC solver fills walls, doors and floors from the painted layout. Loose props use object snapping, clamped to the zone's placement limit | Editor |
| 7 | Saves | Static meshes sharing a material are instanced or merged at cook time; zone HLODs re-bake in the background | Rendering |
| 8 | Creates world `Outdoors` and builds a terrain scene | New world file with its own zone grid; terrain tiles aligned to zone footprints | Worlds and zones, Editor |
| 9 | Places a portal mesh in each world and links them | Each portal shows the view through its partner. Walking through moves Jac between worlds with no load screen | Portals |
| 10 | Scripts a death sequence that shifts the player to a spirit world | `kly_world_shift` with a blend effect; both worlds resident during the transition | Multi-world and world shifting |

## Architecture

Four layers: platform (SDL3, Vulkan, filesystem, threads) → engine core (ECS, reflection, jobs, assets, RHI) → engine systems (worlds and zones, streaming, tiles, portals, saves, agents, rendering, UI, physics, audio) → game modules and the editor.

The editor and game modules sit on the same engine core, so the editor is the runtime plus extra systems. Every core system stores its state in the ECS and describes its types through the reflection registry.

## Determinism

Every engine system is deterministic: the same content, seeds and player input always produce the same simulation. Only designers can introduce randomness or nondeterminism, and only by asking for it explicitly.

**Rules the engine follows**

- **Fixed timestep.** Gameplay, physics and agents advance in fixed simulation ticks (60 Hz by default). Frame time affects only rendering and interpolation.
- **Simulation time, never wall-clock time.** No engine system reads the system clock to make a decision. The agent thread advances on simulation time too, so it reaches the same state however far behind it runs.
- **Order that ignores thread timing.** The job system can run work on any thread, but results are merged in a fixed order: command buffers flush sorted by system, then by entity ID; parallel reductions combine in index order.
- **Stable iteration.** Hash maps and sets used by simulation code iterate in insertion or key order, never by memory address.
- **Deterministic physics.** Jolt is built with its cross-platform determinism option, and bodies are added in a stable order. Several resident worlds step in the order of their world GUIDs (`KlySystemDesc.order` of their PhysicsSync systems), not in the order they became resident. Saves carry the physics worlds' own state (contact caches, sleep timers, body ids), the portal ghosts and every world resident at the time, through portals too, so a loaded game steps exactly like the one that saved (see "Saving and save profiles").
- **Loads continue exactly.** Everything that carries simulation state across ticks is saved: components, the physics worlds, the rigs' state outside components (overlay rest values), skipped timeline signals, the cameras' last outputs and the stream hints. The save tests compare `KLY_DIGEST_PORTABLE | KLY_DIGEST_PHYSICS` digests of a loaded game with the uninterrupted run, on 0, 1 and 4 workers and loading over a running game, mid-cutscene, mid-transition and mid-camera-blend.
- **Floating point.** Simulation code is compiled without fast-math and with `-ffp-contract=off`, so identical binaries give identical results.
- **Streaming doesn't change outcomes.** Loading takes a variable amount of time, so gameplay never waits on it. Zone residency changes at tick boundaries, decided by focus position and hints, which are themselves simulation state.
- **Seeded generation.** WFC, zone generators and HLOD baking use seeds derived from the world seed and IDs.

**Randomness belongs to designers**

```c
KlyRng rng = kly_rng_stream("loot.chest");   // seeded from world seed + stream name
uint32_t roll = kly_rng_u32(&rng);

KlyRng chaos = kly_rng_entropy();              // explicit opt-in to OS entropy
```

Named streams keep systems independent: adding a roll in one stream never shifts another. RNG stream states are saved in the global chunk, so loading a save continues the same sequences.

**Verification.** The engine can record input and replay a session. In CI, replays compare a hash of all simulation state every tick and report the first tick and component where they diverge.

**Scope.** Rendering, audio mixing and UI animation are presentation only: they never change the simulation (drawing any number of frames leaves the per-tick digests alone). Rendering still aims to be a deterministic function of the scene state and the frame's inputs (the frame index and the view's history, the camera, what is resident): GPU culling emits each group's draws in item order, never in thread completion order, and noise patterns (TAA jitter, AO, fog, dithering) are functions of the frame index, so the same frames drawn by two runtimes are the same bytes on one device and driver. Without temporal AA they hold still (frame 0), the HLOD cross-fade dither included, and cross-fades advance by presentation time (simulation time plus the interpolation alpha) rather than by frames drawn: a frame shows the fade state of its time at any frame rate, and a second capture at the same time draws the same bytes. What is resident is one of a frame's inputs by design: streamed textures and async zone uploads land when their loaders finish, and a frame that waited for them (a capture, a test, `kly_runtime_wait_resident`) is a pure function of the scene, while a live frame draws whatever has landed rather than stalling on I/O, which is what streaming is for. Standalone material tables (terrain layer and foliage materials) are not such an input: a frame that draws one submits its copy ahead of the frame and waits for it on the GPU, so no frame shows their fallback. Bit-identical frames are checked on lavapipe; other drivers' compute and blending aren't required to match it. Identical results on the same platform and build is the v1 guarantee; cross-platform determinism is an open question.

## ECS and type registration

The ECS is archetype-based, and every component type is registered at runtime with full field metadata. That metadata drives the inspector, serialization, undo and hot-reload migration from a single description.

**Storage**

- **Entity IDs** are 64-bit: a 32-bit index plus a 32-bit generation. Stale handles are detected, never dereferenced.
- **Archetypes** store components as structure-of-arrays in 16 KB chunks. Adding or removing a component moves the entity to another archetype.
- **Tags** are zero-size components. **Relationships** are pair components such as `(ChildOf, parent)` and `(InZone, zone)`, as in Flecs.
- **Sparse components** opt out of archetype moves. They are for data toggled often, such as `Selected` in the editor.

**Type registration**

Types can be registered two ways, and both produce the same `KlyTypeDesc`:

1. At runtime, by passing a descriptor. This is the Flecs `meta` equivalent, and it suits tools and generated code.
2. At compile time, with an X-macro that declares the struct and its descriptor together, so they cannot drift apart.

```c
#define HEALTH_FIELDS(F)                          \
    F(float, current, KLY_RANGE(0.0f, 10000.0f)) \
    F(float, max,     KLY_RANGE(1.0f, 10000.0f)) \
    F(bool,  invulnerable, KLY_NONE)
KLY_COMPONENT(Health, HEALTH_FIELDS)

// in module init
kly_register(world, Health);
```

A type descriptor records:

- Name, size and alignment.
- A layout hash, used to detect changes on hot reload.
- A version number.
- Hooks: `ctor`, `dtor`, `copy`, `move`, `on_add`, `on_remove`.
- For each field: name, type ID, offset, array count, and attributes. Attributes include range, units (m, deg, s), editor hints (color, asset reference, entity reference, hidden, read-only) and serialization flags (transient, editor-only).

Primitive types, enums (names reflected), bitmasks, fixed arrays, nested structs, `KlyVec` dynamic arrays, strings, asset handles and entity references are all reflectable.

**Queries and systems**

- Queries are cached and matched incrementally as archetypes are created. Terms support `read`, `write`, `optional`, `not`, and relationship wildcards (`(InZone, *)`).
- Systems are registered into phases: `PreUpdate`, `Update`, `PostUpdate`, `PhysicsSync`, `PreRender`, `EditorUpdate`.
- The scheduler builds a dependency graph from each system's declared read/write sets and runs independent systems on the job system. A system that writes a component runs after every system that reads it earlier in the same phase.
- Structural changes (add, remove, destroy) made during iteration are deferred to command buffers and flushed at phase boundaries.
- Tables are visited in the order they were created. Empty tables are freed after a while (a deleted `ChildOf` chain leaves one per link) at fixed ticks (`KLY_ECS_TABLE_IDLE_TICKS`), and nothing is kept for an archetype without a table, so the ECS's bookkeeping is bounded by its live tables. Collecting keeps the relative order of the tables that stay; a table made again for a collected archetype is a new table, visited after every live one. Iteration order is therefore a function of the operations (collection included, which never depends on time or threads), the same on any number of workers.
- An entity can be moved to a fresh index (`kly_entity_relocate`: same row, components and GUID, a new handle), and an index's generation always advances past every handle it handed out, even after `kly_entity_new_at` restored an older one.

**One ECS, many worlds and zones**

There is a single entity registry per running process. World and zone membership are components and relationships, not separate registries, so queries can span worlds when needed (for example in portal rendering) and filter otherwise.

**Editor-only systems** live in the editor module. They are registered only when the editor runs, so the game binary carries none of them.

## Worlds and zones

A world is a 3D grid of cells, and a zone is one or more connected cells. Each zone has its own file, and one world file holds the zone list and the neighbour graph. Any number of worlds can make up a project.

**Zone identity**

- Each world has an immutable **world key** chosen at creation, such as `Main`, plus a display name that can change.
- A zone's **location ID** encodes its anchor cell (the zone's lowest X, then Y, then Z cell): `x+0003.y-0001.z+0000` (Y is up). Fully qualified, it is `w:Main/x+0003.y-0001.z+0000`.
- Display names ("Entrance Hall") are metadata only. All references, links and file names use the location ID, so renaming never breaks anything.
- Cells that have never been edited have no file and cost nothing. That is what makes empty sky and empty ground cheap.

**Multi-cell zones.** A zone owns a set of face-connected cells, listed in the world file. This covers a great hall, a long corridor or a cavern without splitting it at arbitrary lines.

- Each cell belongs to at most one zone.
- Adding or removing cells never changes the zone's ID: the anchor is fixed when the zone is created. If the anchor cell itself is removed, the old ID stays as an alias.
- Merging two zones moves the absorbed zone's entities into the survivor and keeps the absorbed ID as an alias, so references still resolve.
- Streaming cost depends on content, not cell count, so a large, sparse zone is cheap.

**Cell size** is set per world, defaulting to 128 m × 64 m × 128 m (X × Y × Z). Cell sizes must be powers of two, so physics rebasing (below) shifts positions by exact amounts. A dense interior world might use 32 m cells; an open landscape might use 256 m. Changing the cell size of a world that already has content is an offline migration, not a live edit.

**Boundaries.** Every zone has three nested regions:

| Region | Definition | Used for |
| --- | --- | --- |
| Core | The zone's cells | Ownership, active-zone detection, streaming |
| Overlap | A margin around the core, shared with neighbours. Default 16 m per world, overridable per face of a zone | Lets objects straddle a seam (a bridge, a doorway) |
| Placement limit | Core plus overlap | The editor will not let an object's bounding box leave it |

Placement limits apply only to authoring. At runtime, NPCs, projectiles and other dynamic entities move freely between zones.

**Ownership.** Every authored entity is saved in exactly one zone file: the zone that was active when it was placed, even if it sits in the overlap. Dynamic entities carry an `(InZone, zone)` relationship that the runtime updates when they cross a core boundary, with 2 m of hysteresis. Save games and streaming use that relationship.

**Active zone**

- In the game, the active zone is the one whose core contains the **focus point**: by default the player, or a camera the script names. It changes only once the focus is 2 m past the core boundary, so standing on a seam doesn't cause flicker.
- In the editor, the active zone is chosen explicitly, never inferred from the camera.
- Changes raise `ZoneExited` and `ZoneEntered` events.
- There is exactly one active zone per world view. A split-screen game has one per player.

**Neighbour graph.** Edges are **directed** and carry a level:

| Level | Meaning when the source zone is active |
| --- | --- |
| Full | Target is loaded in full: simulated, rendered and collidable |
| LOD | Target is shown only as its baked LOD, even when close |
| None | Target is ignored, even if it is spatially adjacent |

Edges come from three sources:

1. **Spatial (implicit).** Every zone owning a cell next to one of this zone's cells, in all 26 directions, at level Full. In practice 9–12 of these are populated, and empty cells cost nothing. These are not written to the world file unless overridden.
2. **Explicit.** Added in the editor, between any two zones in any worlds, at any distance. They are used for teleporters, elevators, cutscenes, or any place whose destination must be ready in advance.
3. **Portal.** Generated automatically when two portals are linked (see Portals).

The world file stores only **overrides**: removed or downgraded spatial edges, plus explicit edges. The editor toggles edges in symmetric pairs by default; holding a modifier edits one direction only.

*Example:* zone B lies below zone A but can only be seen or entered from zone C, two cells away. The fix is to set A → B to None, and add an explicit C → B edge at Full.

**Coordinates over long distances**

- Entity transforms are stored zone-local in 32-bit floats, relative to the zone's origin (the anchor cell's minimum corner). Float precision therefore stays at sub-millimetre levels everywhere, whatever the world's size.
- A global position is the cell coordinate (three `int32`) plus a local offset. It is converted to `double` only when needed.
- Rendering is camera-relative. Each zone's offset from the camera's zone is computed in integers and doubles, then uploaded as a float.
- Neighbours linked by explicit or portal edges have no spatial relationship. Kilometres apart, or in another world, makes no difference, because the graph decides what loads, not distance.

**Physics rebasing.** Each world's Jolt system uses the active zone's anchor as its origin, so simulation near the player always runs at full float precision.

- When the active zone changes, every body in that world is shifted by the offset between the old and new anchors, at the next physics step boundary.
- Because cell sizes are powers of two, the shift is exact and bodies do not drift.
- The cost is one pass over that world's bodies, only when the active zone changes. With 9–12 resident zones that is small, and the 2 m active-zone hysteresis prevents repeated shifts on a seam.
- A world that is resident only through a portal uses the anchor of the zone the portal opens into.

## Zone streaming and LOD

The streamer keeps the active zone and its Full neighbours resident. Everything else in view is drawn from a hierarchy of baked LODs, and a zone is never swapped from LOD to full until its full data is resident.

**Residency tiers**

| Tier | Contents | Who is in it |
| --- | --- | --- |
| Active | Full data, editable in the editor | The focus zone |
| Full | Entities, physics, full meshes | Targets of Full edges from the active zone, plus zones near a visible portal |
| LOD | Baked HLOD meshes and textures only, no entities | Zones in view distance not in a higher tier, plus targets of LOD edges |
| Prefetch | Zone file read into memory, not instantiated | Hint targets and predicted destinations |
| Unloaded | Nothing | Everything else |

**Baked hierarchical LODs (HLODs)**

- **Level 0** is one merged, simplified mesh per zone with a baked material atlas, built with meshoptimizer.
- **Level 1** covers a 2×2×2 block of zones, **level 2** a 4×4×4 block, and so on up to a per-world limit. Each level is simplified from the one below.
- **The last level** can be an impostor: an octahedral billboard for small isolated content, or a single low-poly shell.
- **Empty cells contribute nothing.** A block that is entirely empty has no HLOD at all, so the hierarchy stays sparse.
- **Baking** runs in the background after a zone is saved. Only the zone's own level-0 and the parent blocks containing it are rebuilt. The editor shows stale HLODs with a badge until baking finishes.
- **Level selection** is by projected screen-space error, not raw distance, so a large cliff keeps detail longer than a pebble field.

**Moving vertically through empty zones**

Vertical motion is the case where a naive per-zone scheme falls apart: rising from the ground, the active zone changes every 64 m, and every new zone is empty. Klytotech handles it like this:

- **Empty zones are cheap to make active.** There is nothing to load, so the active zone can change many times a second with no I/O.
- **Full residency depends on content, not adjacency.** An empty cell needs no residency, so when climbing, the Full tier usually contains only the empty cells around the focus and the ground stays as LOD.
- **LOD levels change with altitude.** As the camera climbs, screen-space error drops and coarser HLOD levels replace finer ones. Rising high above a map therefore converges on a handful of level-2 and level-3 blocks.
- **Transitions cross-fade** with a temporal dither over 0.25 s (configurable), in both directions. A coarse LOD stays visible until its replacement is resident and has rendered one frame, so the picture never shows a gap.

**Velocity prediction.** The streamer projects the focus point ahead by its velocity (default 2 s) and prefetches zones along that path. Fast travel gets prefetching without any script involvement.

**Preload hints from scripts**

Scripts can tell the streamer where the focus is heading. Hints raise priority but never force synchronous loads.

```c
// Camera high above the map is about to zoom to a landmark
KlyStreamHint h = kly_stream_hint_point(world, target_pos, (KlyHintDesc){
    .radius_m   = 64.0f,
    .tier       = KLY_TIER_FULL,
    .deadline_s = 3.0f,   // when the focus is expected to arrive
    .priority   = KLY_HINT_HIGH,
});

// Or hint a specific zone, in any world
kly_stream_hint_zone("w:Outdoors/x+0002.y+0000.z-0005", (KlyHintDesc){ .tier = KLY_TIER_FULL });

// Or a path: a camera spline sampled into points with arrival times
kly_stream_hint_path(world, points, times, count, (KlyHintDesc){ .tier = KLY_TIER_LOD });

bool ready = kly_stream_hint_ready(h);   // e.g. gate the final zoom on this
kly_stream_hint_release(h);
```

**Scheduling.** I/O and decode run on a dedicated job queue, in this order: the active zone; Full neighbours of the active zone; zones near visible portals; hints sorted by deadline; velocity prediction; LOD refinement. Memory budgets are set per tier; when one is exceeded, the zone furthest from the focus in graph distance is evicted first.

## 3D tilemaps and procedural generation

Structures are built on a 3D tile grid that a wave function collapse (WFC) solver fills from rules the designer defines per tileset. The same tilesets, solver and zone generators serve hand-building in the editor and procedural generation at runtime, starting from v0.

**Tilesets.** A tileset (`.ktiles`) defines:

| Element | What it holds | Purpose |
| --- | --- | --- |
| Grid unit | Tile size, e.g. 2 × 3 × 2 m | Must divide the zone cell size evenly |
| Tiles | Mesh (or empty), weight, rotation variants (1, 2 or 4), mirror variants | The pieces the solver chooses from |
| Sockets | A label on each of the 6 faces, plus a compatibility table | Two tiles may touch when their facing sockets are compatible |
| Layers | Structure, Opening, Trim, Decor | Solved in order; tiles on different layers can share a cell, so a door is chosen after the wall that holds it |
| Constraints | Grounded, height band, exterior only, max count, must neighbour tile X | Rules that sockets alone can't express |
| Corner rules | Tiles indexed by which of their 8 corners are filled | Turns painted cells into the right walls, corners and roofs (the Townscaper approach) |

**Tileset editor**

- A sample grid where the designer places tiles and clicks faces to assign sockets.
- *Learn from example*: infers sockets and adjacency from a hand-built sample, which the designer then refines.
- A test bench that solves random volumes with many seeds, reporting contradictions, tiles that can never be placed, and sockets with no partner.

**Building the Townscaper and Tiny Glade way.** Designers paint intent, and the solver picks tiles, or they place tiles by hand. This works the same outdoors (buildings, walls, paths) and indoors (room layouts).

| Tool | What the designer does | What the solver does |
| --- | --- | --- |
| Paint / Erase | Clicks cells to fill or empty them | Corner rules pick shells; WFC picks variations (windows, balconies, roof shapes) by weight |
| Room | Drags out room volumes | Generates walls between rooms and to the outside, floors and ceilings; adds doors until every room is reachable |
| Line | Draws a wall, fence or path line | Lays tiles along it, using diagonal and curve variants when the tileset has them |
| Place / Remove | Puts any tile (by name, rotation and mirror, on its layer) in a cell, or clears it; placing over a solved tile overrides it | Nothing for the cell itself; re-solves only the neighbours the change made incompatible |
| Eyedrop | Clicks a tile | Nothing: reads its variant and state for the next Place |
| Pin | Clicks a solved tile to lock it | Treats locked tiles as fixed constraints |
| Reroll | Selects a region | Re-solves it with a new seed |

**Authoring states.** Every placed tile is *auto* (owned by the solver), *pinned* (solver-chosen, then locked) or *manual* (placed or overridden by the designer). Locked tiles are hard constraints the solver never changes. A manual tile may break socket and constraint rules on purpose. The state is stored with the tile in zone files and undo records.

**Solves are stored, not recomputed.** A zone's tiles section holds the final tiles and their states, plus the intent that produced them (painted voxels, rooms, lines, manual intent, the build seed and any queued edits), so later edits and Rerolls build on it exactly as in the session that saved it. Loading a zone never runs the solver; the solver runs only in response to an edit or an explicit Reroll.

**Edits re-solve only what they invalidate.** When a cell's intent changes, the cell is re-solved. When a tile changes (Place, Remove, a solve result, undo or redo), its dependents are checked: the six face neighbours on its layer and the higher layers of the same cell. Only *auto* dependents whose tile now breaks a rule are re-solved, together, with everything else fixed. If that hits a contradiction, the frontier grows a ring at a time around the failing cells (bounded, with the solver's backtracking and local restarts inside each attempt). Tiles a re-solve changes are checked the same way, so the change spreads only as far as the incompatibility does. Every other cell keeps its exact tile. Re-solves run on job threads and are applied in a fixed order, so the same edits give the same grid whatever the thread timing.

**Conflicts.** An override stays even when a neighbour can't be satisfied. The neighbour keeps its old tile, and the conflict is reported with the cells and the broken rule for the editor to highlight. The validator tells violations caused by a manual override apart from solver failures. A pure manual mode never runs the solver at all.

**Solver**

- **Deterministic:** the same tileset version, seed and constraints give the same result on every platform. Selection uses integer weights and the engine's own PRNG, never floats.
- **Algorithm:** lowest-entropy-first collapse with constraint propagation over bitset domains (256 variants per layer, which fit in four 64-bit words).
- **Contradictions:** bounded backtracking, then a local restart over a growing radius. If that fails, the cell is highlighted in the editor and reported to scripts.
- **Incremental:** solves any region with its boundary cells held fixed. Editor and runtime use the same C API.
- **Output:** each cell stores a tile index and rotation (3 bytes), with the authoring state in two spare bits. Meshes are derived at load and go through the normal instancing and merge path.
- **Kit meshes:** a tile's mesh is placed on its cell's floor, centred in X and Z, and its triangles (all but portal faces and *detail*) are also the tile's collision. Dressing that shouldn't collide (skirting, casings, sills, beams) goes in primitives, meshes or materials whose glTF extras say `"kly_detail": true`: drawn, left out of collision and camera occlusion. A wall standing in the middle of its cell leaves half a cell to its sides, so floors and ceilings reach past their own cell, under and over the walls next to them (the example's reach 0.85 m, to just inside a 0.4 m wall), with UVs mapped from cell-local positions so overlapping neighbours draw the same texels.

**Across zone boundaries.** The tile grid is continuous across the world, but tile data is stored per zone: each tile belongs to the zone that owns its cell.

- In the editor, neighbour zones are always loaded, so their edge tiles act as fixed boundary conditions.
- For runtime generation, seams are solved first, from a seed derived from both zone IDs, and then each zone's interior is solved with its seams fixed. The result is the same whichever zone generates first.

**Zone generators**

- A generator is a game-module function registered for a world or a region of cells: `kly_zone_generator_register(world, region, fn)`.
- Inputs: zone ID, a seed (the world seed hashed with the zone ID), seam data, and parameters from the world file.
- Outputs: tile content, terrain edits and entity spawns, written into the zone exactly like authored content.
- **Baked:** the editor runs a generator and saves the result as an ordinary zone file for designers to edit further.
- **Runtime:** the zone is generated on first load and stores only its seed and generator version. Player changes are saved as deltas (see Saving).
- Streaming gains a **Generate** stage between Prefetch and Full, on job threads. A generator can also provide a cheap coarse pass (block silhouettes) for far LOD before full generation. HLODs are built after generation, at low priority.

**Regeneration never blocks.** When a generator, its parameters or a tileset changes, affected zones regenerate in the background on job threads:

- The current content (or its LOD) stays visible and playable until the new result is ready. It is then swapped at a tick boundary, with a visual cross-fade.
- Player deltas are re-applied by entity GUID. Deltas whose entity no longer exists are logged and kept, so a later generator version can bring them back.
- In the editor, editing generator code or a tileset triggers regeneration of the generated zones in view first, then the rest of the world at low priority.
- In a shipped game, zones regenerate when a new generator version is installed: visited zones first, then the rest as they come near.

## Portals

A portal is a mesh with one face marked as the portal surface. Linking two portals renders each one's view through the other and lets entities pass through, across zones and worlds alike.

**Authoring**

- In Blender, the portal face is given a material named `KLY_PORTAL`, or a glTF extras property `kly_portal: true`. It can also be marked in the editor's mesh inspector.
- A portal face must be planar. The importer checks this, then stores the face's plane, outward normal and an oriented rectangle that bounds it.
- A `Portal` component holds the mesh, the face index and a stable portal GUID.
- **Linking:** select two portals and choose *Link*, or drag from one portal's link gizmo onto another, in any zone or world. Links are bidirectional by default. A one-way link (a window, a security camera) renders on the source only and does not allow traversal.
- Links within one world are stored in that world file. Links between worlds are stored in the project's `links.klinks` registry, because neither world file owns them.

**The link transform** maps the source portal's frame to the destination's, rotated 180° about the portal's up axis so that entering the front of A means exiting the front of B. It is recalculated whenever either portal moves, so moving or animated portals work.

**Rendering**

1. Each frame, linked portal faces are frustum-culled and occlusion-tested, then sorted by screen area.
2. For each visible portal, the destination is rendered from a **virtual camera**: the main camera multiplied by the link transform.
3. The virtual camera uses an **oblique near plane** aligned with the destination portal's surface, so geometry behind the exit is clipped.
4. The view renders into a pooled target sized to the portal's projected screen rectangle and scissored to it. The portal face then samples that target in screen space.
5. **Recursion** (portals seen through portals) is limited by depth (default 2) and a per-frame budget of portal views (default 6). Past the limit, a portal shows the previous frame's result for that view, then a fallback material.
6. A portal view renders the destination world's entities and that world's lighting, fog and post-process settings, so a portal into another world looks like that world. Each view uses the full post-process stack or a cheaper reduced mode, chosen by the scriptable `render.portal.quality` setting, which can be shown to players (see Rendering).

**Camera at the portal plane.** When the camera is closer to the portal than its near-plane distance, the portal face is extruded into a thin box on the camera's side, so it never clips open for a frame.

**Traversal**

- An entity's centre is tested against the portal plane each physics step, using its swept position, so fast objects cannot tunnel through.
- On crossing within the portal rectangle, the link transform is applied to position, rotation, linear and angular velocity.
- If the destination is in another world, the entity's `(InWorld, w)` and `(InZone, z)` relationships are updated and its physics body moves to that world's Jolt system.
- Cameras attached to the entity are transformed in the same step, so the view does not jump.
- **Objects partly through a portal**: a ghost body is created on the far side while an object straddles the plane, and collision with the wall around each portal is disabled for it. The object still moves through when its centre crosses. A ghost body's save key is its object's body key with the portal's GUID, and saves keep each ghost (its portal, exit world and the layer to give the object back), so a game saved mid-crossing loads with the same ghost, id and state included.

**Streaming.** Each portal link becomes a pair of graph edges between the zones that contain the portals. The destination zone is promoted to Full when the source portal is within 32 m of the focus or visible above a screen-size threshold, and kept at LOD otherwise. A portal into another world therefore streams in that world's zones without the rest of it.

## Multi-world and world shifting

Several worlds can be resident at once. A **world shift** moves the player from one world to another at the same location, with an authored blend between them, like the shift between the material and spectral realms in Soul Reaver.

**Multiple resident worlds**

- Each loaded world has its own Jolt physics system, lighting environment (sky, fog, ambient, sun), post-process volume defaults and time scale. The physics systems step one after another in world GUID order, so the order worlds became resident in (or a load made them in) changes nothing.
- Systems iterate per world by default. Cross-world queries are opt-in, used by portal rendering and shifts.
- A world counts as resident if any of its zones are above Unloaded. Its settings load with its first zone.

**Paired worlds.** Two worlds can be declared a **pair** in the project file: for example, `Main` with `Spirit`. A pair:

- Must share a cell size and origin, so zone `x+0003.y+0000.z-0002` covers the same space in both.
- Mirrors residency: when a zone is Full in one world, the same zone in its partner is kept at Prefetch (default) or LOD. A shift can then complete in one frame.
- Can be edited side by side, with the editor's *Show paired world* overlay ghosting the other world over the viewport.

Shifts between worlds that are not paired also work. The script supplies a target position, and the call reports when the destination is ready.

**Shift API**

```c
KlyShift s = kly_world_shift(player, (KlyShiftDesc){
    .to_world   = kly_world_get("Spirit"),
    .position   = KLY_SHIFT_SAME_POSITION,  // or an explicit target
    .effect     = kly_asset("fx/shift_death.kfx"),
    .duration_s = 1.5f,
    .on_ready   = KLY_SHIFT_WAIT,           // wait for residency, or KLY_SHIFT_FORCE
    .flags      = KLY_SHIFT_CARRY_ATTACHED, // camera, held items, followers
});
KlyShiftState st = kly_world_shift_state(s); // Pending, Blending, Done
```

**Blend effects.** A shift effect (`.kfx`) is an asset made of:

- A Slang **composite shader** that receives both worlds' colour, depth and normals plus a `t` value from 0 to 1.
- **Curves** driving `t` and any extra parameters over the duration.
- Optional **world-specific post-process**: desaturation, distortion, tint.
- **Audio** cues and an optional camera shake or FOV curve.

The built-in effects are crossfade, noise dissolve, radial wipe from the player, and heat-haze warp.

During the blend, the renderer draws the source and destination views of the same camera, and the composite shader merges them. Gameplay runs in the destination world from the first frame of the blend; the source world only renders.

**Geometry morphing.** Soul Reaver's signature effect morphs geometry between realms. Meshes authored as matched pairs (same vertex count and order) name each other in glTF extras (`"kly_morph_pair": "<mesh>"`); the importer verifies the pair (submeshes, vertex counts and index order must match, else it warns and drops the pair). During a shift the vertex shader blends positions and normals by the shift's `t`: the source world's meshes towards their pair, the destination's from their pair's shape, so both views show the same geometry while the composite runs.

## Lost displays

An X server that drops the connection doesn't end the process (Xlib's exit is replaced, `kly_platform_display_lost`). The player keeps the game in memory, paused (or, with `--tick-while-lost` / `kly_runtime_set_tick_while_lost`, still ticking without a window: the same fixed steps, so recordings replay alike), while `kly_platform_reconnect` tears SDL's video down (the dead connection closed: Xlib requests to it are dropped, its full output buffer emptied first) and connects again once a server answers on `DISPLAY` (up to `KLY_RECONNECT_SECONDS`, default 30), then presents into a new window (`kly_runtime_set_window`): GPU zones, textures and the simulation stay, and a new window whose swapchain has another format gets its frames converted (a blit into the swapchain image). SDL's second Xlib connection is guarded by wrapping the XCloseDisplay pointer SDL links in (static SDL builds only: Xlib takes a display's exit handler before it calls the process-wide IO error handler, so a connection SDL keeps to itself can't be guarded through Xlib's API). On Wayland, SDL itself survives the compositor going away (the `wl_display` is left in error and SDL sends a quit); the platform notices the error after pumping and takes the same path: lost, one quit, then on reconnect SDL's video quit (the dead display disconnected) and initialised again on the Wayland driver once a compositor answers on `WAYLAND_DISPLAY`. The lost / down / live steps are one state machine for both (`engine/platform/display_link.c`).

## Saving and save profiles

Every entity has a save profile that decides what a save file stores about it. Static content stores nothing, so a save holds mostly the differences from authored or generated state.

| Profile | Typical use | What a save stores | Where it goes |
| --- | --- | --- | --- |
| None (default) | Static geometry, tiles, terrain, lights, decoration | Nothing while untouched (rebuilt from the zone file or its generator); what game code changes on an authored one (a component added or removed, a field, a relation, the entity destroyed) is saved like a zone-local entity's change. Entities made at run time without a profile are never saved | That zone's chunk |
| Zone-local | Pushable props, doors, containers, switches, pickups | Field-level deltas from the authored state; tombstones for destroyed entities; full records for entities spawned at runtime | That zone's chunk |
| Global | The player, NPCs with schedules, quest items, anything that crosses zones on its own | Full reflected state, kept while its zone is unloaded | Global chunk |

- The profile is set per prefab or per entity in the inspector (`SaveProfile` component). Individual components can be marked transient so they never save (render caches, physics handles).
- Deltas use reflection: each saved component is compared field by field with its baseline from the zone file or generator, and only changed fields are written. Every authored entity with a GUID has a baseline (an entity whose record still equals it costs a comparison, nothing in the file).
- A saved reference (a relation's target, an entity field) to an entity of a zone that loads after the one holding it is applied when that zone loads, within the same residency pass (a tick's, or a load's or save's settle); one whose entity didn't load by then is dropped, as the running game would have lost it when that entity unloaded.
- If a zone-local entity does cross a zone anyway (a crate pushed through a doorway), it is moved into the new zone's chunk and a tombstone is left in the old one.
- Delta chunks for unloaded zones stay in memory, since they are small, and are applied when the zone loads again.
- **File layout:** header (save version, type-registry hashes), global chunk, one chunk per touched zone, agent simulation state. Loading goes through the same by-name migration as hot reload, so saves survive component changes.
- A global entity can also be flagged as an **agent**, which hands it to the offscreen simulation below.
- **Physics continues exactly.** The runtime chunk (version 3 and later) carries, after each world's origin, that world's physics state (`kly_physics_world_save`, a versioned blob of its own; empty when the world has no physics). Bodies are still made by their owners from saved components and zone content; the blob holds what stepping changed, which components can't: per body its pose, velocities, accumulated force and torque, sleep test and activity (Jolt's per-body state) plus the run-time settings Jolt's state leaves out (motion type, layer, friction, restitution); the contact cache with its warm-start impulses; each joint's state and solver priority; each character controller's state (its contacts, ground, last step) and desired velocity, in update order; the step counter, accumulator, gravity, layer table and a pending rebase; and Jolt's body id allocator: every slot's sequence number and the free list in order. Saves of versions 1 and 2 load as before (bodies start cold from their components).
- **Every resident world comes back.** A world can be resident only through a portal (the example's Outdoors, behind the hall's meadow portal): portal records are rebuilt by the portal step, which a load's settle doesn't run, so they can't promote its zones before the next tick. The runtime chunk (version 4) therefore also saves the streamer's portal input, the zones portals made resident, and the load's settle requests exactly those; a world restoring a saved state stays through the settle, resident or not yet, and is released after it only if it didn't come back (a version 3 save). Version 4 also saves the portal ghosts (each one's traveller, portal, exit world, the traveller's own layer and what drawing it needs; the ghost body is keyed by its traveller's body key and the portal) and each portal's frame at the last step (what the next step sweeps a moving portal from). After the settle the load makes every owner's bodies in every restoring world first, then the ghosts (copies of their travellers' bodies, which may live in another world) with their saved ids, then finishes the restores.
- **What Jolt's character state leaves out.** A character controller's saved contacts and ground don't hold the other side's user data, material or character; the finish fills them in from the bodies and characters as they are, and a body or character given new user data (`kly_entity_relocate` re-points them at the moved entity) updates the contacts naming it (`kly_physics_character_contacts`).
- **Why it is exact.** Jolt continues bit for bit when, at the start of a step, the same bodies exist with the same ids, settings and state; creation order doesn't matter once ids match (contacts and joints are solved in an order derived from ids and priorities, never from list positions), and pair finding checks real bounds, so a rebuilt broadphase finds the same pairs. A load therefore makes the world again from an empty Jolt system: `kly_physics_world_restore_begin` recreates the id allocator (a placeholder holds each saved body's slot with its saved id; freeing the free slots tail first rebuilds the free list). After the load's settle, every owner makes its bodies with a stable key (entity GUID for ECS bodies and characters, zone key and box for tile chunks, column for terrain) and each takes its saved id; bodies the save didn't have get the ids they would have had. The finish applies the saved state to each body made again with an unchanged shape, restores contacts between those, puts characters back in their update order and frees the slots of saved bodies nobody made. This happens before the next tick, so its kinematic targets, teleports and forces land on the saved state like in the run that saved. The transient sync state of ECS handles and character controllers (activity, the last pulled pose) is set to what the last pull left, so a transform game code moved after it still reads as a teleport. Loading over a running game drops its physics worlds first (zones keep their offsets) and makes them the same way, so it continues like a fresh runtime does; a failed load's rollback reads its snapshot's physics state back the same way. Saving between ticks while a restore is still pending writes the pending state back unchanged.
- **Animation, timelines and cameras continue exactly.** Their simulation state is mostly in components (player times, animator layers and transitions, first-evaluation captures, director time and flags, brain blends and snapshots, damped camera state). What they keep outside components goes in chunks of their own: the animation chunk (`kly_anim_attach_save`) holds each rig's property slots with their rest values (what a timeline's property or animation track blends from and leaves behind, captured from the entity's value when the slot first binds), whether the rig has been evaluated (a new rig's first tick fires the events at its start time), game code's settings (driven, morph overrides, unnamed constraint targets, a driven rig's pose) and the overlays queued for the next tick, and for presentation every rig's pose and the previous tick's with its morph names (version 2). A load drops every rig state and applies the saved ones as the rigs bind again in the next tick; slots are made again in their saved order before the rig's own bindings add theirs. Until then frames present skinned meshes from the saved poses, and that tick's frames blend from the saved pose, so what is drawn after a load is what the uninterrupted run draws. The timeline chunk (`kly_timeline_attach_save`) holds the retroactive signals a skip between ticks fired for the next tick; a load stops the sounds playing and the next tick cues them again at their offsets. The camera chunk (`kly_camera_attach_save`) holds each camera's output of the last tick, which the next tick reads before making it again (a brain's lens feeds the portal streaming at the start of the tick, and a blend interrupted in it starts from a snapshot with the brain's last FOV); since version 2 also each brain's presentation history (its last two ticks' outputs and their zone and cut keys: `kly_camera_brain_present` after a load interpolates as before it) and a timeline override set between ticks for the next one (`override_*` are transient component fields, so neither saved nor digested with the brain; like the animation overlays queued for the next tick a save keeps it, and it applies after the load unless the timeline, which evaluates every director each tick before Camera.tick, gives the brain a fresh one first). A game saved mid-cutscene, mid-transition or mid-blend continues like the uninterrupted run.
- **Stream hints are saved.** A hint game code holds is simulation input (a Full hint keeps its zones instantiated): the runtime chunk (version 5) saves the hints with their ids, so they are back before the load's settle and a handle kept across a load still names its hint. A world shift's hint is marked unsaved (`kly_stream_hint_set_saved`): the shift chunk resumes the shift, which hints again.
- **Not saved: the ECS's tick counter.** It only times the collection of empty archetype tables (`KLY_ECS_TABLE_IDLE_TICKS`). Collection changes nothing but the order queries visit a recreated archetype's rows in, a load recreates every table in an order of its own anyway, and no simulation system depends on query order (they sort by GUID or entity), so a load at another collection phase, or one followed by an extra collection, continues the same (the save tests load at other phases).
- **A failed load rolls back.** Registered chunks are validated before anything changes (the runtime chunk checks its physics states too); one whose reader still fails after the commit loads back a snapshot taken before it. Every saved entity gets its exact handle back: saved entities the failed load recreated elsewhere are deleted first, and an entity that isn't saved (made by a chunk reader or an observer during the load) sitting on a saved entity's index is moved off it (`kly_entity_relocate`: pairs naming it and KlyEntity fields holding it follow it, and modules keeping state by handle, such as physics bodies, animation and character controllers, are told through relocate hooks). Handles the failed load handed out stay stale for good (generations only advance).

## Agents and offscreen simulation

Agents are global entities that keep living when their zone is unloaded. A low-priority background thread advances offscreen agents on an abstract model, and they hand off to the full ECS simulation when their zone loads.

| Level | When | Model | Cost |
| --- | --- | --- | --- |
| Full | Agent's zone is Active or Full | Normal ECS systems: navmesh, physics, animation, perception, behavior | Every frame |
| Abstract | Zone is LOD or unloaded | Schedule, needs, current activity, travel along a coarse route graph | Event-driven: only agents whose next event is due are processed |

**Background thread**

- Owns its own agent table, never the ECS. It runs at the lowest OS priority, with a CPU budget per tick.
- If it falls behind, it catches up in batches instead of blocking the game.
- It exchanges messages with the main thread through double-buffered queues at frame boundaries:
  - **Main to agents:** an agent went offscreen; world events that affect routes or activities (a door locked, a bridge destroyed).
  - **Agents to main:** an agent entered a zone that needs it materialized; state updates for saving.

**Routes.** Offscreen travel uses a coarse graph: the zone graph plus waypoints at each zone's entrances and exits, baked from the navmesh, with travel costs. Portal links are edges too, so agents can travel between worlds.

**Handoff**

- **In:** when a zone reaches the Full tier, agents inside it are spawned at their estimated position, snapped to the navmesh, partway through their current activity. Agents travelling between waypoints are placed by interpolating along the route.
- **Out:** when a zone drops below Full, its agents' state goes back into the agent table and they continue abstractly.

**Behavior belongs to the designer.** The engine provides the infrastructure (agent table, offscreen thread, routes, handoff, saving) but no fixed behavior model. Behavior trees, utility AI, goal planners or plain state machines are all written in game modules, and edited with graph editors built through the editor extensions interface.

Each agent type registers two update functions:

```c
kly_agent_type_register(&(KlyAgentTypeDesc){
    .name           = "Villager",
    .state_type     = KLY_TYPE(VillagerMind),   // reflected; saved with the agent
    .online_system  = villager_update,          // normal ECS system while in a Full zone
    .offline_update = villager_offline,         // runs on the agent thread
    .offline_tick   = 1.0f,                     // seconds of simulation time between calls
    .materialize    = villager_materialize,     // abstract state -> full entity
    .dematerialize  = villager_dematerialize,   // full entity -> abstract state
});
```

- `offline_update` gets the agent's state, the elapsed simulation time, a read-only view of the route graph and world facts, and its own RNG stream. It must not touch the ECS. It can move the agent along routes, change its state, and post messages to the main thread.
- Offline updates run on the agent thread in simulation-time order, so they are deterministic like the rest of the engine.
- Designers choose how detailed the offline model is: a schedule lookup, a cheap needs simulation, or the same behavior tree with offline-only leaf nodes.

The agent table is serialized into the save's global chunk.

## Rendering and RHI

The RHI is a thin, explicit C API modelled on Vulkan 1.3. The renderer above it is GPU-driven: static zone geometry is drawn with indirect draws grouped by material, so batching is automatic.

**RHI principles**

- **Baseline:** Vulkan 1.3 with dynamic rendering, synchronization2 and descriptor indexing. No render-pass objects, no per-draw descriptor sets.
- **Handles, not pointers.** `KlyBuffer`, `KlyTexture` and `KlyPipeline` are 32-bit generational handles. Freeing is deferred until the GPU has finished with the frame that last used the resource.
- **Bindless.** One global descriptor heap for textures, samplers and buffers. Shaders index into it with IDs passed in push constants or per-draw data.
- **Command lists** are recorded on any thread and submitted on the render thread. There are queues for graphics, async compute (culling, HLOD transitions) and transfer (streaming uploads).
- **Render graph.** Passes declare their reads and writes; the graph inserts barriers, aliases transient memory and culls unused passes. Portal views and world-shift blends are subgraphs, instantiated per view.
- **Pipelines** are created from Slang modules plus a fixed-state description, and cached on disk. Slang is compiled offline in cooked builds and at runtime in the editor for shader hot reload.
- The API leaves room for D3D12 and Metal later: nothing Vulkan-only leaks into the interface.

**Frame structure**

1. GPU culling (compute): frustum and hierarchical-Z occlusion per mesh cluster, for each view (main camera, portal views, shadow cascades); each group's drawn commands are then packed in item order, chunks of 256 items in parallel (a count pass, then each chunk placed after its group's earlier ones), so a group of thousands of clusters costs as many workgroups as it has chunks.
2. Depth pre-pass and visibility buffer.
3. Clustered forward lighting, with cascaded sun shadows and point/spot shadow atlas.
4. Transparent pass; portal surfaces composited.
5. Post-process: tonemap, bloom, TAA, plus world-shift composite when active.
6. Game UI, then (in the editor) Dear ImGui.

**Static batching and mesh merging.** At cook time, each zone's static geometry is processed like this:

- **Instances of the same mesh** (most kit pieces) become one instanced indirect draw per material.
- **Unique meshes sharing a material** are merged into one vertex/index buffer per zone.
- **Merged geometry is split into clusters** of about 128 triangles with bounds, so culling stays fine-grained after merging; each large merged source gets its own LOD chain, like instanced kit pieces.
- **The draw list** is one multi-draw-indirect call per material and pipeline state, with per-instance data in a storage buffer.
- **Entities stay separate.** Merged geometry keeps a map back to the source entities, so selection and editing work. The editor renders unmerged until a zone is saved, then switches to the merged form in the background.

Dynamic and skinned meshes use the same indirect path, without merging.

**Graphics settings.** Every graphics option is a registered setting. Scripts can read and change any of them, and a game can show them in its options menu without extra code.

- **Setting description:** each setting has a key (`render.shadows.quality`), a reflected type (bool, int, float or enum), range, default, the quality presets that set it, and an apply cost (immediate, next frame with a pipeline rebuild, or restart). A hardware check hides options the GPU can't support.
- **API:** `kly_setting_get`, `kly_setting_set`, change callbacks, `kly_settings_apply_preset("high")`, `kly_settings_save_user()`.
- **Presets:** Low, Medium, High, Ultra, Custom. User choices are saved per machine in `settings.user`.
- **Options menu:** `kgui` can generate an options screen from the registry, grouped by category with descriptions, or designers can build their own with data binding.

| Category | Settings in v1 |
| --- | --- |
| Display | Window mode, resolution, render scale, vsync, frame cap, HDR, brightness, FOV |
| Anti-aliasing | AA mode (off, FXAA, TAA), sharpening, upscaler (spatial FSR 1 style, temporal FSR 2 style, or a game's plugin) |
| Detail | Texture quality, anisotropic filtering, mesh LOD bias, HLOD distance, view distance, foliage density |
| Lighting | Shadow quality, cascade count, shadow distance, ambient occlusion, volumetric fog |
| Post-process | Bloom, motion blur, depth of field, chromatic aberration, film grain, colour grading (off, basic without the LUT, full) |
| Portals | `render.portal.quality` (full or reduced), recursion depth, views per frame, view resolution scale |
| World shifts | Effect quality (full or simplified composite) |

**Sky, environment and grading.** The look is stylized and painterly: soft, warm and clean. Every world has a lighting environment, the `environment` node of its `.kworld` (fog, exposure, `sky`, `grade`; a `KlyEnvironment` component in the world overrides it), read again when the file changes while a game runs with hot reload. The sky is procedural (no HDRI): a zenith-to-horizon gradient with Rayleigh- and Mie-flavoured colours, a sun disc with a soft glow, horizon haze and a painterly cloud layer (two octaves of value-noise fbm with soft edges, drifting with presentation time). The sun is placed by a time of day (sunrise in the east, a noon elevation, sunset in the west) or a direction, and its elevation drives every colour: sunlight through the air mass of its elevation, a deeper blue and warm horizon at golden hour, a purple band at dusk, a dark night. Lighting comes from the same model (`kly_sky_model`, computed on the CPU only when the settings change): the sun's colour and intensity, the diffuse ambient as second-order spherical harmonics projected from the sky (clouds by their average cover), the specular environment of mesh materials, terrain and foliage (the sky along the reflection, its clouds fading with roughness), and the fog's ambient colour (the horizon unless the fog names one). Game and portal views draw the sky; the editor lights its viewport with the world's environment and shows its sky on request (otherwise the theme's background). Colour grading runs in the tonemap pass: white balance, saturation and contrast before the filmic curve, lift, gamma and gain after it, then an optional 3D LUT (an image asset, a 2D strip of slices); the default grade is slightly warm with soft contrast and gentle saturation. Point and spot lights are `KlyLight` components; each view draws its world's lights whose range reaches near the camera, the nearest 64, in GUID order. All of it is presentation: none of it is simulation state or changes a digest.

**Sky and celestial bodies.** A world can have a celestial system (`kly/celestial.h`, module `celestial`, core only): its calendar, suns, moons, stars and tides, the `celestial` child of its `environment` node (or a `.ksky` file of the same node). Without one the sky is the time-of-day sky above, unchanged. With one the bodies place and light the sky.

- **Time.** Everything is a pure function of celestial time: `start + tick * dt * rate` seconds since the calendar's epoch, so the sky, the date and the sea level are the same in every replay, on every machine and with any number of workers (doubles in a fixed order, integer calendar arithmetic, seeded hashes for every random choice, nothing cached between calls). Scripts may branch on them.
- **Calendar.** Gregorian (epoch 2000-01-01 00:00 UTC, with a UTC offset for local dates) or custom: a day of any length in seconds divided into named units, named months of any length, intercalary days by a rule (every n years, plus a seeded count between a minimum and a maximum, spread evenly through the year), and authored years that override the rule (importable from a JSON list of years with lengths and intercalary days). The year's fraction is the season.
- **Sphere worlds** (a planet) stand at a latitude and longitude with an axial tilt and a year; the sun is a direction from the ecliptic, the stars turn with sidereal time. `earth` uses low-precision ephemerides for the Sun and Moon (within a fraction of a degree, topocentric parallax for the Moon) and the Yale Bright Star Catalogue. More suns stand at fixed or orbiting offsets along the ecliptic.
- **Plane worlds** have real geometry: suns and moons are bodies at positions over the plane, and what is seen depends on where the observer stands. The suns form a lattice, a 2D grid at a height that moves along a track (rows across it too); each sun is varied by a seed of its cell (size, temperature and so spectrum, spots, corona) and a few have a companion on an offset path (two-sun days). Light falls off with distance squared and discs shrink with distance; the air between the observer and a far sun dims and reddens it, so night is real although the grid never ends. Seasons are fitted, not simulated: a season table (culmination, rise offset and day length at points of the year) is reproduced exactly at a home location by moving and tilting the track through the year; elsewhere the same geometry gives other skies, and a traveller who keeps pace with a sun keeps it overhead. Unequal day lengths let solar noon wander like Earth's equation of time.
- **Moons** follow their own orbits: Earth's Moon, a path across the sky (lit by its phase; spheres along the ecliptic), a vertical circle through a plane world (hidden while under it) or a circle above it, with periods that may vary per cycle, retrograde and vanished cycles, hidden ranges, colour changes through a cycle and spin. A moon is lit by the suns that actually stand where it is (plane orbits by the two strongest), so phases are right from any direction, and it lights the world in turn. Its shape is a sphere, a seeded lumpy ellipsoid or a mesh asset, kept as a 64 x 32 grid of radii (the farthest crossing of a ray from the centre) that the sky shader marches; its surface is a texture or seeded seas.
- **Stars**: the catalogue, a seeded field, or none, turning about an axis once per period (or never) and drifting through the year.
- **Tides** are physical and the single source of the sea level: each body pulls with a coefficient times its alignment (the second Legendre polynomial of its elevation, and for bodies over a plane its distance cubed), summed with an amplitude over a mean (`kly_celestial_tide`, `kly_runtime_tide`; the height and its rate). Water, buoyancy and flooding read it.
- **Lighting.** `kly_sky_celestial` turns the bodies into the sky model and lights: every sun's light scattered into the gradient in its spectrum, the glow of the brightest, moonlight brightening the night sky, and directional lights for every visible sun and moon through the air mass of its elevation, brightest first. The brightest is the view's sun with the main cascades; up to four more light everything the sun lights (meshes, terrain, foliage, fog), and the first of those that may cast shadows gets a second set of cascades beside the first in a twice-as-wide atlas (two suns, two shadows). Clouds can shade the ground (`cloud_shadows`): the sky's cloud pattern where the ray towards each light meets the cloud layer, with the sky anchored to the ground under the camera. The sky pass draws the bodies over the gradient: sun discs with limb darkening, spots and corona, moons lit by up to two lights (Lommel-Seeliger), in front of the stars and of any sun they eclipse, and stars as points from a cube-face grid of the catalogue or a hashed field, with optional twinkle. All of it is presentation except the calendar, positions and tides, which scripts and the simulation read.
- **Authoring.** The Environment panel's sky section edits everything: presets (Earth at a latitude, longitude and date; a generic lattice plane with three moons), the calendar, suns, the lattice and its season table, moons with texture and mesh pickers, stars and tides, with a preview time (day and hour) the viewport shows. Edits reach a running game through the environment node. Worlds stay authored zones: the sky is endless, the land is not.

**Portal quality.** *Full* renders the destination with its complete post-process stack. *Reduced* renders at half resolution, skips ambient occlusion, volumetrics, motion blur and depth of field, and reuses the main view's shadow cascades. A per-portal override forces full quality where it matters, such as a story moment.

## Animation and cameras

Animation is one system from the lowest level up. Keyframe clips are the
building block; animation graphs (state machines and blend trees) and the
timeline both play clips; cameras are entities driven by the same system plus
procedural camera behaviours. Anything reflected can be animated.

**Clips and curves (Blender parity).** A clip (`.kanim`, KDL) holds f-curves,
one per animated channel: a property path (`Arm/Hand:KlyTransform.rot`,
`bone:Spine.rot`, `morph:smile`, `Light.color`, any reflected field) plus an
array index, exactly like Blender's data path + index.

- Keyframes: time, value, interpolation (constant, linear, bezier) and the
  easing family (sine, quad, cubic, quart, quint, expo, circ, back, bounce,
  elastic, each in/out/in-out), with handle types (free, aligned, vector, auto,
  auto-clamped).
- Extrapolation: constant, linear, cyclic, cyclic with offset. Curve modifiers:
  noise, cycles, generator, stepped, limits. The noise modifier keeps
  Blender's structure (scale, strength, phase, offset, depth, blend) over
  the engine's own deterministic gradient noise rather than Blender's noise
  tables: those are GPL-2 code, which the engine's linking exception for
  games rules out, so imported noise matches in character, not in values.
- Bone channels are absolute parent-relative transforms (glTF's);
  importers of Blender's rest-relative pose channels convert them
  (`kly_clip_convert_rest`). Constraints work in world, pose, local,
  rest-local or custom space, and limit distance / stretch-to capture their
  length on the first evaluation like Blender (kept on the rig, saved).
- Covered animation kinds: object transforms; armatures (bones, poses, bone
  constraints including IK, copy/limit location/rotation/scale, damped track,
  track to, stretch to, child of, follow path); shape keys (blend shapes) with
  relative keys; drivers (expressions over other properties); material, light,
  camera and custom properties; visibility; path animation along splines;
  vertex caches (baked per-vertex animation); flipbook frames (the stroke and
  image-sequence style of 2D animation). Blender's NLA (actions as strips with
  blending) maps onto animation-graph layers and timeline tracks.
- Import: glTF skins, animations and morph targets. Imported clips stay
  read-only sources; edits live in a non-destructive override layer stored in
  the project and keyed by the source clip's GUID, so re-importing keeps them.
  *Make editable* bakes an independent copy.
- Blender: an add-on (`tools/blender`, outside the engine) exports actions
  as `.kanim` in the engine's conventions (absolute bone channels, x y z w
  quaternions, seconds, +Y up, Blender's keyframe settings and modifiers).
  `.blend` files under assets/ go through Blender itself, headless
  (`kly_module_export_blends`, `tools/blender/blend_export.py`): a .glb of
  their meshes and armatures and a `.kanim` per action land in
  `<file>.blend.export/`, cached by content, and are imported like any
  source; without Blender the file is reported and skipped. The engine
  doesn't parse the format: it is a dump of Blender's structs that changes
  with every release, and what it holds (modifiers, drivers, constraints,
  geometry nodes) only means something evaluated by Blender.

**Poses and blending.** A rig binds clip channels to a skeleton, morph weights
and properties once; sampling writes a pose. Poses blend (override, additive),
with masks per bone or channel. Root motion is extracted from a chosen bone.

**Animation graphs.** State machines with transitions (conditions on
parameters, exit times, interruption rules), sub-state machines, layers
(override/additive with masks and weights), and blend trees (1D, 2D simple
directional, 2D freeform, direct). Parameters (float, int, bool, trigger) are
set by gameplay. Events fire from clips. Authored with the node graph
framework (`.kgraph` with the `animation` graph type), cooked by the asset
database to the compact binary form the runtime loads. Interrupted
transitions keep a bounded chain of frozen snapshots; additive layers can
use the clip's first frame as reference; any layer may contribute root
motion; exit times are crossed playing backwards too; leaving a sub-state
machine takes its node's transitions (Unity); synced layers can mix their
timing into the source layer's. A sub-state machine's own transitions also
apply from inside it by default; a machine marked `exit_only` takes them
only on exit, exactly like Unity's (the choice for imported controllers).

**Timeline.** `.ktimeline` assets with tracks: animation (on a rig, blending
with or overriding its animation graph), activation, property, audio, camera,
signal (events into gameplay), and nested timelines. Clips have ease-in/out and
blend overlaps. A director component plays, pauses, scrubs and loops a
timeline; cutscenes are timelines. Audio resumes mid-clip after scrubs and
loads (sample-accurate start offsets in the mixer); nested timelines loop
inside their clips, signals included; property curves may be keyed in
clip-local time. Tracks play as overlays on their targets' rigs, blending
from each property's rest value (its value when the slot first bound);
saves carry those rests, so a game saved mid-cutscene continues exactly
(see "Saving and save profiles").

**Cameras.** Virtual cameras are entities with a priority; a camera brain on
each view picks the live one and blends between them with authored blend
curves. Each virtual camera combines a body (fixed, follow/transposer, orbital,
third person with physics collision avoidance, dolly along a spline track,
framing), an aim (look at, composer with dead/soft zones, group framing), noise
profiles, impulses, confiners, and a deoccluder keeping the look-at target in
sight (sphere casts; pull in, or go around at the same height or distance;
Cinemachine's minimum occlusion time, ignore tag and layers, minimum
distance from the target, distance limit, smoothing time, detect only; the
ignore tag is any registered component on the hit body's entity or an
ancestor of it, every hit along the cast considered; bodies of no entity,
terrain and tile colliders, are left out by layer).
Blends can orbit the look-at target (spherical or cylindrical hints); a
camera without one pivots on the other camera's target, the brain's last
target, or a point along its forward axis.
State-driven cameras switch with animation graph states, with per-state
blends; timeline camera tracks override the brain during cutscenes. Cameras
attached to an entity turn with it through portals; across paired worlds a
world shift carries cameras over without a cut.

Rig setups (constraints, drivers, follow-path splines) live in .kanim
files by bone name and resolve against their skeleton when the library has
it. Drivers read pose channels and entity properties (descendants or any
entity by GUID). Rigs whose drivers read what other rigs write this tick
are evaluated after them (dependency levels, ties in entity order, cycles
broken at their lowest entity), so chains of drivers across entities
settle within one tick and results never depend on the thread count.
Dependencies are per field and known before sampling: a clip's keyed
channels are its channel list, so a transform slot writes only the
position and scale floats and the rotation its clips key (an animator: the
union over its graph's clips), root motion the position and rotation, and
a reader of a channel no rig keys doesn't wait.

**Determinism.** Animation that affects simulation (root motion, events,
curves that drive gameplay, camera logic read by gameplay) is evaluated in
simulation ticks on simulation time and is part of the state hash. Pure
presentation (bone matrices for rendering) may interpolate between ticks.

**Rendering.** Skinning (linear blend, optional dual quaternion with each
joint's uniform scale blended linearly, or optimized centres of rotation
after Le and Hodgins 2016: the vertex turns by the blended joint rotation
about a precomputed rest centre that follows the linear blend,
`KLY_SKINNING_CENTER_OF_ROTATION` with `KlyAnimMeshDesc.centers` from
`kly_anim_compute_centers`, a deterministic precompute any skinned mesh can
use) and sparse
morph targets run in compute and feed the normal mesh path. Animated meshes are
excluded from static batching and HLOD merging. Static meshes an activation
track may hide are cooked as instances of their own (detected from the
timelines and the zone's directors) and hidden per instance; one hidden
while merged (bound at run time, by a director elsewhere or by game code)
is hidden from the same frame by collapsing its vertex ranges in place on
the GPU (restored byte for byte when shown) and gets an instance of its
own from its zone's next cook. Hidden instances don't make a zone copy its
instances every frame: the host copies are written only when they change.
The static meshes hidden when their zone unloads are left out of its HLODs
(they rebake), and saved with the game, so a far zone looks as it was
left.

**Editor.** Dope sheet, graph editor (curves and handles), timeline editor,
animation graph editor, pose mode with gizmos and IK handles, auto-key, onion
skinning, a rig-setup panel (constraints, drivers, follow-path splines), and
camera previews with virtual-camera gizmos (deoccluder probes, group
bounds). The pose preview evaluates rig setups through the runtime's own
path (drivers with entity inputs, constraints in the entity's world).

## Character creator

A character creator for stylized characters, embeddable in games (built on
kgui) and used by designers in the editor. It produces a character asset
(`.kchar`) that bakes to a skinned mesh with morph targets and materials.

**Bodies are a spectrum.** There are no "male" and "female" bodies.

- The base's two gender macro ends are blend endpoints on a continuous
  *presentation* axis, not categories.
- Every other body parameter is independent of presentation and never defaulted
  from it: height, build, muscle, fat distribution, shoulder, chest, waist and
  hip widths, limb and torso proportions, posture, age.
- Neither data nor UI labels bodies by sex or gender; parameters are named for
  the geometry they change.
- The creator never infers pronouns or voice from a body; those are separate
  game-level choices.

**Anatomy is modular and optional.**

- Nudity is off by default, enabled per project and, where the game allows,
  per player. When it is off, bodies render smooth (or with an underwear layer)
  and anatomy parts are not loaded.
- When on, any combination of sex characteristics can be used on any base and
  any presentation: chest from flat to breasts (continuous size and shape),
  genitals (none, vulva, penis, with variations), each chosen independently.
- Anatomy is stylized and consistent with the art style.
- Anatomy and nudity are only available on adult bodies; the age parameter's
  adult range gates them.

**Faces.** Shape parameters for every feature (eyes, brows, nose, mouth, ears,
jaw, cheeks), plus a standard set of expression blend shapes for animation and
lip sync. The face variation sliders (mid-face projection, face breadth,
feature width) are principal components of face shape taken at import from
data inside the MakeHuman package; that data stays hidden: it is never a
parameter, a name or a label.

**Skin and hair.**

- Skin tone is continuous across the full human range on a perceptual scale,
  with undertone (cool, neutral, warm, olive).
- Skin features: freckles, vitiligo, birthmarks, scars, blush, stretch marks,
  and body hair density per region (independent of presentation).
- Hair styles, facial hair and colours (natural and dyed) are available to
  every body.
- Stylized skin shading (soft PBR or toon) is designed for readability at every
  tone.

**Diversity.** Limb differences and prosthetics, a wide age range, and
accessories such as glasses and hearing aids.

**Clothing** fits any body through shared-topology morph transfer, in layers.
Authored clothing and hair (wear) and body parts (ears, horns, a tail, legs
of another shape) are bound to the base, so they fit every body too.

**Content.** The body is MakeHuman's base mesh (CC0): an authored mesh of
13,380 body vertices, all quads, watertight and exactly mirror-symmetric,
with modelled toes, nostrils and ears, and hidden helper geometry (tights,
skirt and hair proxies, eyes, teeth, tongue, eyelashes) that bound items
follow. It replaced a procedurally generated body (a subdivided cage fitted
to an implicit field of primitives), which kept failing on small anatomy:
fused toes, nostril pockets with open edges, a thumb root whose change
broke the mirror map and the skin weights, elbows and knees that lost
volume in deep bends. An authored mesh settles those once, and parts let
it carry bodies the human base doesn't have. The skeleton stays the
engine's own (the `J_*` joints, with twist bones), so one clip plays on
every body. The MakeHuman assets are pinned dependencies read only when
the engine is built: `klyto-charbase` compiles them into the base files,
the engine reads only those, and no MakeHuman code is used (the engine's
own importer reads the file formats).

Characters are reflected components, so their parameters can be animated (shape
keys), saved in save games and edited in the inspector.

**Implementation (v1).** `include/kly/character.h`, `engine/character/`.

*The importer* (`engine/character/build/`, compiled only into
`klyto-charbase`, `zig build charbase`) reads MakeHuman's OBJ, target,
`.mhskel` weights, `.mhclo` and manifest files itself. Numbers are parsed
without `strtod` (an integer mantissa and a decimal exponent, then one IEEE
division, which also turns decimetres into metres) and every sum runs in a
fixed order with the module's own math, so the same packages give the same
bytes on every machine. It reindexes the mesh (body vertices, then the
helpers; the joint cubes dropped once their means are taken), re-poses it
to the engine's rest (the arms at the 45 degree A-pose, the legs straight,
the feet level), places the `J_*` joints at the means of MakeHuman's joint
cubes (`build/mh_joints.inc`; twist joints at fixed fractions along their
bones), sums MakeHuman's bones onto them (`build/mh_bones.inc`), splits the
twist, keeps four influences and mirrors them exactly (`build/weights.c`),
and freezes the rings parts and limb differences cut along
(`build/mh_rings.inc`). Every target is read in MakeHuman's own numbering,
re-posed with the mesh and only then reduced to joint, landmark and vertex
deltas, so the skeleton and the surface move together.

*The KCB2 base* (`char_base2.c`, `docs/character-formats.md`) is three
files: `humanoid.kcbase` (the topology with its mirror map and face tags,
the repacked UVs, the skeleton and landmarks, skin weights, centres of
rotation, rings, the core targets, a head-and-neck distance grid and the
system meshes: eyes, teeth, tongue and eyelashes as MakeHuman bindings),
`humanoid_anatomy.kcbase` (KCA2: the breast macro, read only when a bake
needs it) and `humanoid_young.kcbase` (KCY2: the baby-age corners, read
only with young ages on). Deltas are int16 triples with a power-of-two
quantum per target over runs of vertex indices; readers check every count,
index and float, so a corrupt file fails cleanly.

*Macros and slider targets.* Presentation, age, muscle and body fat drive
MakeHuman's universal macro corners (gender × age × muscle × weight, the
other macro corners folded in at a fixed equal mix at import): gender is
`0.5 + 0.5·presentation`, ages 1, 11, 25 and 90 map to 0, 0.1875, 0.5 and
1, and muscle and fat map so the defaults land on MakeHuman's average; a
corner's weight is the product of its axes' factors. Height is a uniform
scale, the height over the young adult's of average build at that gender,
so age and build change the stature as MakeHuman's corners do. The other
sliders keep their names and ranges: each end is one shape target, summed
at import from the MakeHuman targets `build/mh_sliders.inc` lists. Macros
move the skeleton, so presentation, age, muscle and fat are skeletal
parameters (a re-bake), and so are face width, face length and jaw width,
whose targets scale the whole head.

*Expressions* are MakeHuman's 52 face units (the `faceunits01` extra
targets, named as ARKit's shapes), one target each. They move the helpers
too, so the eyelashes, eyeballs, lower teeth and tongue follow, and the
jaw's shapes carry the jaw's rigid motion (a turn about the hinge and a
translation, fitted by least squares to the lower teeth's helper, which
the lower teeth and tongue follow in the bake). The units were authored
one at a time, so the importer generates their correctives
(`build/mh_expr_pairs.c`): every lip and lid shape, and every pair the
face combines (the lip shapes with each other and with the cheeks and
sneer; one eye's lid shapes with each other and with the brows, cheeks and
sneer; mouthClose with jawOpen and with each other lip shape over the jaw
it closes), is summed on a lattice of weights, a guard keeps the lips from
passing each other's seam and the upper lid above the lower one and out of
the eye, and each correction becomes a driven morph target
(`KlyMorphTargetDesc.drivers`) with hats a half, a quarter or an eighth
wide, the finer only where the coarser leave work: about 1100 nodes,
mirrored to the right side.

*The body field* (`char_field.c`, `CharField`): hair, beards, garments,
locks and skin painting ask where the skin is. A bounding volume hierarchy
over the default rest mesh's triangles (median split, ties broken by
index, so builds are byte-identical) answers with the exact distance, the
sign from angle-weighted pseudonormals (the whole mesh's winding number
where the surface folds over itself), and a smooth gradient interpolated
from the vertices' pseudonormals; a group mask selects an open piece of
the body, closed across its border. It is built once per base, never per
bake.

*Shoes* (`char_shoe.c`) are a mesh of their own, not the skin's shell:
on each foot a loft of 44 sections from a pole behind the heel to one
in front of the toes, each a row of 25 vertices from one welt up over
the top to the other, and a flat sole of 9 across between the welts.
The cuff is a level ellipse round the leg at the ankle's height plus
3 cm: the 12 sections across it stop at its ring (their tops split into
its two sides), the 8 behind it close over the heel and the 24 in front
over the instep and toes. The topology, its UVs (the upper unwrapped
round, both halves on the same texels, and the sole, on a chart of their
own at the clothes atlas's right edge, `CHAR_UV_SHOE`, where
`char_cloth.c` paints the leather with its welt, collar, heel and toe cap
seams, creases over the ball and laces) and its two coarser levels
(every second and every fourth section, row and column) are the same on
every body. Each bake fits the mesh over that body's foot, in the
foot's frame (heel to toe tip along it, every length the template's
times the foot's length over the template's): the foot's shell (its
skin out by 1.4 cm, `CHAR_SHOE_UPPER`, whatever else is worn: the shoe
is the outermost layer on the foot; a trousers hem over two layers
hangs at or inside its cuff) below the cuff, in 48 bins along the foot
and 96 round each, gives the farthest shell point each way from
the bin's centre, so the upper follows the skin's own height column by
column across the instep and hugs its sides; over the toes the bins are
widened and made convex, so the toe box is one rounded shape and not
the toes'. That hull is smoothed round and along, grown wherever a
shell point would still be outside, and rounded to the poles over the
heel's first centimetres (a quarter ellipse, closing towards a point
3 mm above the sole) and the toe's last 3.5 (a superellipse of power 3,
so the toe box stays round to near its end, closing towards a point
halfway from 8 mm above the sole, the toe's spring, up to the section's
centre: a dome, not a slope down to a point at the sole). Each section's
row is spread by arc length (its first step the sole's edge) and the
sections along the foot by the arc length of the shoe's profile, the
toe's last 2 cm counted up to half as long again, so they gather where
the caps and the instep turn and where the toe cap closes; a side whose end at the cuff is
inside the hull goes up the hull and in along the cuff's height, not
through it. Each quad takes the diagonal that folds it least where its
vertices are, again after the push out of the body. The shoe is skinned
to the foot and, past the ball, the toe, its cuff blending to the leg
skin's own weights at the ankle, and bound for morphs to the foot's and
leg's triangles, never a toe's. The skin under it (the foot's and
leg's faces wholly 1.2 cm below the cuff) isn't drawn, as under a worn
item that hides it; a foot whose skin a limb difference removes loses
its shoe. Its clearance for the push is 0.35 of its offset rather than
the shells' 0.6: the fit already keeps it off the foot, and the push
moves single vertices. The sole is flat, 1.2 cm (`CHAR_SHOE_SOLE`, at
the body's scale) below the foot's lowest skin, and a bake that draws a
shoe stands the body on it: its rest is grounded so that the lowest skin
of the shod feet is the sole's depth above the floor, rather than by the
heels' and toe tips' landmarks. Whether a shoe is drawn (worn, not in
conflict with a part, not over a replace part's hole such as goat legs'
hooves, not covered by worn clothes, on a foot a limb difference leaves)
is decided from the template before the rest, so a barefoot body, or
one whose shoes aren't drawn, bakes byte for byte as it did; one cut leg
leaves the body standing on the other shoe. The lift is the bake's
alone: the physics capsule (`KlyCharacterBody`) and the character's
transform at its feet are unchanged, and the mesh and skeleton stand on
the soles above them.

*Parts* (`char_partfile.c`, `parts/<id>.kpb`, KCP2) are compiled from a
`.kpart` source and its glb. A replace part removes the faces past its
rings and draws its seam on the body's own ring vertices, so it is
watertight; an addon sits on the surface. Every other vertex, and the
ends of the part's bones and of the joints it moves, is bound to a body
triangle (or an anchor triangle, for rigid pieces), so a part follows
every macro, slider, expression and live shape. Its settings are live
morphs; its bones come after the hair rig's, a chain of them simulated
and saved like a hair strand; a joint it moves keeps its name, so clips
still play. *Wear* (`char_wear.c`, `wear/<id>.kwear`, KCW1) is MakeHuman
clothing and hair converted by `klyto-charbase` from the system package's
`.mhclo` items (`tools/charbase/wear.list`): each vertex a MakeHuman
binding on three base vertices (body or helper) with a scaled offset, the
body faces the item hides, its layer and textures. A worn item takes the
skin of the vertices it is bound to, hides its faces of the body and draws
with its own material, tinted; worn hair replaces the hair style. The
parts and wear library (`char_library.c`) reads only the files' headers;
`kly_char_sanitize_with_library` resolves conflicts (of two parts the
later goes; a wear item that conflicts with a part goes).

A `KlyCharBaker` turns a `KlyCharacter`
into vertex arrays with JOINTS_0/WEIGHTS_0, inverse binds, sparse morph
targets, materials and RGBA8 textures; edits re-sum only the touched
vertices and report what changed; an expression or corrective whose inputs
(the scale, the bindings, the vertices it reads) are bit for bit the last
bake's keeps its last output, and the others are made from a plan of the
output vertices they move kept per bind index, so a skeletal slider remakes
no face shape; the face's live shapes likewise keep their morphs and their
strand rig and collider deltas while every input they read (the face's
body, landmarks and parts, the hair colliders, the guides, the stature) is
bit for bit the last bake's. Given a job system, a bake pushes
garments out, builds morph targets and hashes its output on the workers
(the same bytes as on one thread); interactive bakes (a slider being
dragged) leave the morph targets (the expressions, their correctives and
the live shapes, with the live shapes' garment push-out in creases), the
garment corrective, and the fit of the limb bend correctives whose inputs
changed (the table's blend meanwhile; a chain whose inputs are the last
fitted ones keeps its fit, so an edit elsewhere leaves nothing pending),
to a refinement that runs in the background and lands the full bake's
bytes. Meanwhile an interactive bake keeps the last bake's morph targets
in place when the output vertex layout is the same (no part, garment or
limb difference added or removed), their deltas made on that body; when
the layout changed it has them without deltas (count 0) until the
refinement lands. Either way the morph list (names, kinds, weights,
drivers) and the live shapes' strand rig and collider deltas, all the
simulation reads of the morphs, are the full bake's. The morph caches
(the expressions' and correctives' last outputs, the face shapes',
the normal deltas) are checked against the body the targets were last
made on, not the last update's. A
re-bake of the same topology updates the animated mesh in place
(`kly_anim_mesh_assign`: same address, no new library generation) and
its GPU skinning instance uploads only what changed. Waits on the job
system help only their own job tree, so one character's background
refinement never runs inline in another's bake.
Characters skin with centres of rotation (Le and Hodgins, "Real-time
Skeletal Skinning with Optimized Centers of Rotation", 2016;
`KLY_SKINNING_CENTER_OF_ROTATION`, `KlyAnimMeshDesc.centers`): the
importer computes a rest centre per vertex from the body's triangles
weighted by how alike their skin weights are (`kly_anim_compute_centers`,
`build/mh_cor.c`), a bake moves each with its joints
(`c = S·(c0 + Σ w·(J − J0))`, `char_centers.c`), and the skinning turns a
vertex about its centre by the blend of its joints' rotations and moves
the centre linearly; the CPU reference and the GPU path give the same
result, and a mesh without centres skins linearly. The skeleton has twist bones for the upper arms, forearms and thighs
(appended after the standard joints, so those keep their indices; never
keyed: the secondary motion turns each onto its limb's twist, the skin's
share of it growing along the limb, the inner thigh's excepted, so a 90
degree twist of the hand keeps every forearm section within 3% of its rest
area). A raised arm takes its shoulder girdle with it (the scapulohumeral
rhythm, in the same secondary step for any clip): past the bind pose's 45
degrees the clavicle rises by about a quarter of the arm's further
elevation (8 degrees with the arm out to the side, 30 overhead) and turns
forward with an arm reaching forward, less what the clip already raised
it, the arm keeping the direction the pose gave it. The joints' bends drive pose
correctives (elbow, knee, the shoulder raised to the side and forward, hip
flexion; each weighted by its bone's swing from rest: the swing's angle,
signed by the side of the corrective's plane, among its direction's
samples, times the squared cosine between the swing's axis and its
hinge, so a bend across a corrective's plane drives none of it and one
between two planes shares out between them, adding up to one: the arm
raised forward drives none of the side raise's, a diagonal raise about a
third of it and two thirds of the forward raise's; made by the bake by
bending the joint 45, 90 and 135 degrees (the elbow and the knee 112.5 too)
with that skinning and moving the skin back to its rest distance from the
limb's axis, bent round an arc at the joint, garments following; the
elbow's and knee's arc, crease, strength and sideways spread fitted per
sample to the sections: by the importer on each macro corner's body
(gender, age, muscle and weight), then by each bake from the best of its
corners' shapes and their blend in a pass over the choices (the left
limbs; the right take their shapes), their halves stopping where they
meet; at the shoulder only the arm's share of the
skin, the torso round the joint keeping its own shape; the forward raise's
fitted alike (its axis going on into the chest as the tube's other half,
the arm's skin stopping where it meets the chest's, the choices scored on
the upper arm's signed sections a quarter and half way down it, so the
chest's skin no longer folds back against the raised arm) and fading
again as the arm goes on overhead, where the side raise's takes over;
and the armpit's hollow, driven by the arm's elevation however it is
raised, none at the rest pose's 45 degrees and full from 105: made
with the arm raised to the side, the skin under the joint drawn up into
the armpit between the pectoral fold in front and the latissimus fold
behind, the chest and back beyond them left alone), so a bent elbow or knee keeps its sections
either side of the bend within 10% of rest up to 112.5 degrees and the one
across it within 0.85 to 1.25 (the halves pressing together past it:
docs/known-issues.md), and an arm raised
to the side, forward or overhead keeps the upper arm's sections within
15%, the body's volume within 3%, its skin out of the torso's, and an
armpit at least 3.5 mm deep (4 overhead) where the skinning alone leaves
a smooth web.
Skin uses two material parameters (`KlyMaterialDesc.wrap`, `.toon`).
Faces are drawn as painted faces, after the tempera portraits of
Botticelli (a painting style applied to every face, not one face: each
feature's range and the skin tones stay as wide as they were): a soft,
warm contour line where the skin turns from the eye
(`KlyMaterialDesc.contour_width`, `.contour_color`: the built-in
shader's FULL path draws it from the smooth normal's turn, its width in
pixels from that turn's screen derivative, heavier on the shadow side,
fading far away; its colour a multiple of the surface's own,
`.contour_color`, so the skin's is its own tone deeper and warmer and a
garment's its colour deepened: the same drawn line on the lightest and
the deepest tones, never black ink) with the lid crease, the lips'
edges, the nose's wings and the mouth's corners drawn in the skin
texture; tempera modelling (`KlyMaterialDesc.tempera`: the base colour's
hue turned at the same Oklab chroma, towards green earth in the
half-tones round the sun's terminator, towards rose in the lights and
warm umber in the shadows, with a matte sheen and a wider wrap: soft
gradations without grey); and a painted flush across the cheeks, nose and
lips. The eyes rest looking a
little down (`KlyCharEyes.gaze`, "Resting gaze", level to lowered by 14
degrees; 0.4 by default).
Textures are painted on the base's UV atlas (MakeHuman's islands repacked,
with room left for caps and strips) per texel from the rest position (so features land on the body, not the layout), in a stylized,
painterly look: the skin (1024 square by default) with soft value dabs,
warmer cheeks, nose, ears, knuckles, elbows and knees, cooler under the
eyes, and creases darker and richer, all shifts in L*a*b* from the tone
itself so the lightest and the deepest tones keep their colour; a
normal map (pores on the face, creases at the knuckles, elbows and
knees, lip lines, nails, painted toes, the lid fold, raised scars) and
an ORM map (oilier T-zone and lips, the wetline) go with it
(`KlyCharMaterial.normal_texture`, `.orm_texture`;
`kly_char_material_desc` binds them). The eyes' normal map carries a
cornea bulge over the iris (its highlight, and the iris's depth), a soft
limbus, an off-white sclera shaded under the upper lid and towards the
corners, and a large, softly painted iris framed by the lids with a
painted highlight (a spark that stays under any light). The clothes share one texture (the outermost
garment where layers overlap; the skirt's and coat's flares and the
hair's tubes and bun in free strips of the atlas, their rings mapped
round and back so they close without a seam): each garment's fabric
(`KlyCharGarment.fabric`: knit, weave, denim, leather or linen, the
kind's own by default) in its colour, seams, hems, waistbands and a
coat's buttons painted and stitched, with normal and ORM maps. Hair
is sculpted, the way stylized games and films make it: a few big,
readable shapes rather than many strands (`char_sculpt.c`). Each style
grows from a hair volume (`HairVol`, `char_hair.c`, a procedural take on
the sculpted volumes of Bhokare, Montalvo, Diaz and Yuksel, "Real-Time
Hair Rendering with Hair Meshes", SIGGRAPH 2024): an irregular hairline
(the temples receding a little, a wander of a few millimetres), a growth
direction over the scalp (away from a parting and the crown on top, down
the sides and back, to a tie for ponytails, buns, puffs and knots,
straight back along cornrows), the volume's lift and the locks' size
(`clump`), coil definition (`coil`, picked out to defined) and shrinkage,
and the cut's recipe, so a style reads as a particular haircut rather
than a type: the parting's side and how far off the middle it is
(`part`), the fringe (`fringe`: the front swept back, or forward over the
forehead with locks of its own), the volume on top against the sides
(`top`) and the length in front against the back (`front`: a short cut's
fringe against its nape, long hair's face-framing locks against the
back's, a cloud reaching forward). Every style reads the ones that mean
something for it (a cloud has no parting) and ignores the others.
What is sculpted from it:

- *The mass*: one continuous surface over the scalp (`hair.locks`), a
  height field along rays from inside the head over a disc of directions
  (azimuthally equidistant about a pole tilted back over the crown). Its
  locks are ridges along evenly spaced streamlines of the growth field
  (Jobard and Lefer, "Creating Evenly-Spaced Streamlines of Arbitrary
  Density", 1997): each a lock from its root (the parting, the crown, or
  rising gently from between two locks that diverge) to where it leaves
  the scalp or runs under its neighbours, a rounded dome across; their
  union is a smooth maximum, so where two meet there is a groove, and the
  mass reads as locks lying side by side over the skull with believable
  thickness. It parts at the parting (the scalp's under-layer, the cap,
  shows in a thin line), tapers to the hairline and feathers there by its
  coverage (alpha-tested, dithered). The lock size is `clump`; volume its
  thickness. Coily hair's mass is a cloud instead: a round volume over the
  head (an ellipsoid about the skull grown by the cloud's thickness, its
  size the length shrunk by its shrinkage, taller or wider by the volume
  on top, reaching forward with the length in front) made of medium
  rounded clumps with smaller ones over them (softer where the coils are
  picked out); over the face it lifts off the hairline gradually to its
  full depth, framing the face (no brim), while round the sides and the
  back it keeps its width down to the hairline (its edge rounded over a
  short band, the hair standing out there). Curly
  hair's mass is a smaller cloud of bigger, softer clumps close round the
  head, with ringlets hanging from it (below);
  afro puffs are two such clouds tied high, the mass sleek between them.
  A bun is the tail wound into a flat coil round its middle, a bantu
  knot each section twisted and coiled into a cone.
- *Free locks*: sweeps with a flattened lens section, their width,
  thickness, twist and taper along their length (`SculptLock`), where the
  hair leaves the scalp: long hair's hanging locks (two layers, the inner
  one between the outer ones and deeper in tone, so the neck never shows
  through; each starts inside the mass, fills out a little below it and
  tapers to a point over its last third, at uneven lengths; they fall in
  the calm rhythm of Botticelli's hair in *The Birth of Venus* and
  *Primavera*: each an S along its fall, its phase turning slowly round
  the head so neighbours flow together, its tip turning into a gentle
  spiral), the
  short cut's tips (crisp, at the fringe, one down each sideburn and a
  few at the nape, lying close on the skin; none over the ears), a
  fringe's locks over the forehead, a few lifted ends breaking other
  styles' silhouettes, curly hair's ringlets (ribbons wound round an axis
  that leaves the mass and falls clear of the body, the helix opening
  below the root and closing into a spiral at the tip, their sizes and
  lengths varied, hanging from the lower half of the mass and, with a
  fringe, over the forehead), a ponytail's tail (six locks
  bundled round its guide, swelling below the tie and splaying a little
  to their tips). The small ones (tips and lifted ends) are their own
  material, `hair.tips`. Levels of detail: the mass and the locks have
  coarser triangles over the same vertices (`KlyCharBake.lod_submeshes`:
  the mass's grid in blocks of 2 by 2 and 4 by 4 cells where whole, finer
  at its edges; the locks with every second side and every second or
  fourth ring), so they cost no vertex and no morph delta; the runtime
  draws them while the head covers under 5% of the view's height, the
  coarsest under 2%, and leaves the small locks out there (with a 15%
  margin back).
- *The protective styles* (after Darke, Olander and Kim, "More Than
  Killmonger Locs: A Style Guide for Black Hair (in Computer Graphics)",
  2024, and Dove and Unilever's "Code My Crown", 2022) are their own forms
  on the cap: cornrows (braided tubes on the scalp along their parting
  lines, the scalp showing between them), box braids, locs and twists
  (round tubes over the crown, lying on the cap, roots close enough that
  their tubes touch, each swept from a centre parting (the roots beside
  it start on it) sideways and back, the front ones out towards the
  temples, and ending at the hairline or where the rig's tubes hang: as
  thick as those, radii of 5.2 mm for box braids, 6.8 for locs and 6.4
  for twists at the middle clump; the hanging ones start down the head in
  three layers, each row's roots and fall over the row below, and pair up
  into loose clumps towards their tips; grown on the rest body, they
  slide off what they land on top of, a shoulder, to its front or back
  and their bends are relaxed round; each bake keeps them off the
  colliders and in front of or behind the torso with the worn clothes
  over it, softly, a point's push reaching its three neighbours each way,
  so a lock bends round a shoulder instead of kinking), bantu knots (coiled knots on their sections), each with a
  relief in its geometry: box braids and braids the classic stylized
  braid's interlocking lobes (chevrons down it), twists two ropes wound
  round each other, locs rope-like with an irregular thickness; laid
  edges are painted in waves along the front of the hairline of every
  textured style, and the cap's coils follow Curly-Cue's look (Wu, Shi,
  Darke and Kim, "Curly-Cue: Geometric Methods for Highly Coiled Hair",
  SIGGRAPH Asia 2024: tight helices seen end on, defined or picked out).

Every sculpted vertex carries the hair shader's data in its colour
(`KlyCharBake.colors`, white elsewhere): occlusion (dark in the grooves
between locks, under them and where they emerge from the mass), a painted
value (each lock its own tone, a few long strokes along it, the roots
darker), the highlight's shift (per lock) and coverage; and the strands'
direction for its tangent. Facial hair is sculpted the same way
(`char_beard.c`): a mass over the lower face, a height field on a
cylindrical grid round it (each node the base's outermost skin along
its ray, the head's and neck's quads rasterized into the grid, the
columns closer together at the mouth), over a thin shell close on the
skin (feathered by its texture's alpha, over skin tinted where it grows).
Its thickness is designed over the face: thin by the mouth, where it
wraps the lips (their red, the base's vermilion faces) with a
clearance of about 2 mm, so the lips show and no ring of skin round them,
and under the lower lip it fills the fold to the lip's reach rather than
stepping down into it; fuller down the cheeks
to the jaw and the chin; thinner back towards the ear, its cheek line a
soft rounded edge feathered by coverage. Below the chin a full beard
hangs, each column keeping the jaw's reach as it comes down over the
neck, slanting in, to a bottom that rises along the jaw towards the ears.
Its locks follow the flow down and in towards the chin: big clumps as
rounded ridges with grooves between them (a smooth maximum, as the
scalp's locks meet), the bottom edge coming down to a tapered point under
each clump, so the tips are the mass's own. A moustache's two flat masses
lie on it, from the philtrum out over the upper lip and down past the
corners into the beard; a goatee is a rounded mass about the chin below
the mouth, a short beard all of it close to the skin, a moustache its two
masses alone (each ring bound to the skin under it, so the ends follow
the mouth's corners).
Every vertex binds to the skin under it (what hangs below the chin to
the jaw above it), so it follows the jaw, the expressions and live
shapes. Hair shades
with a stylized highlight (`KLY_RENDER_MATERIAL_HAIR`): the painted value
applied to the hair's colour (darker strokes deeper, lighter ones lifted
and a little hued, so they read on black hair as on blond), a soft
painterly band along the strands where Kajiya and Kay's strand term peaks
(gathered into soft-edged bands after Shin, Haller and Mukundan's "A
Stylized Cartoon Hair Renderer", 2006), shifted per lock along the
strands as Scheuermann shifts it ("Practical Real-Time Hair Rendering
and Shading", 2004), so the band across the crown (the "angel ring")
breaks up lock by lock; on the sculpted hair the band is faint and the
light is painted instead as Botticelli paints it, a few fine lines
along each lock (gold on fair and red hair, the hair's own hue lifted on
dark hair), broken here and there along it, brightest where the strands
catch the sun, from the mass's and locks' coordinates across and along
their locks (UVs; round each clump on coily hair); values stay soft
(shallow occlusion in the grooves); a wider tinted lobe towards the tips; on dark
hair the band keeps the hair's hue (a sheen, not grey); a softer sheen
from the sky; a rim of sky light along the silhouette; the sun through
the hair where it is behind it; occlusion on all of it. Long hair, locs,
box braids, twists, braids and ponytails are guide strands with a strand
rig (bone chains under Head) and the geometry that follows them: long
hair's and the ponytail's sculpted locks (`hair.hanging`: on the head
where they start, on their two guides a few centimetres below), tubes
for braids, locs and twists; short, curly and coily styles' masses spring
on short stiff guides (little by the guides' roots, so a guide turning
there never swings the mass beside it into the scalp), a bun is a knot on a guide of its own. Bakes also measure the
body's capsules (head, neck, shoulders, upper back for hair; thighs and
shins, feet and toes for leg contact; arms and hands for hair too). In the runtime, after animation, crossed legs are
turned apart at the hip or knee (planted feet, low and slow in the world,
kept in place; crossed shins over planted feet swing their knees past each
other; feet that overlap each other give way, since two feet can't share
a place and both stay where the pose put them; regional flattening
correctives where the legs press) and the
strands are simulated (verlet
chains in world space with gravity, damping and a pull to the styled
shape, against those capsules) in simulation ticks. Live shape morphs
carry the bake's corrections: the legs' mid-plane contact, the turn of
each clothing binding's frame (and of the normal it is offset along), and
the push-out against the displaced body where clothing, the hair cap or
facial hair sits in a crease or near another surface, plus a corrective
that makes the garments, the hair cap and facial hair exactly the
re-bake's at the baked weights; the parts placed from the body (eyes,
teeth and tongue, glasses, hearing aids, limb caps, prostheses, the
anatomy part) are placed again from each target's displaced landmarks and
body, so they move (rigid parts rigidly) as a re-bake places them. A re-bake's push in a
crease is discontinuous in the weights (a garment vertex flips between laid
on its own skin and pushed off the other thigh), so no morph follows it;
instead a weight-only update pushes the garment vertices that can sit in a
crease (the base's creases, those pushed at rest or corrected, and two
rings around them) and the hair cap and facial hair out again on the body
at the new weights, on the
workers, and hands their places on as rest positions for the morphs at
those weights (`KlyCharBake.crease_rest`, `KLY_CHAR_DIRTY_CREASES`), which
the runtime and the editor write into the mesh in place
(`kly_anim_mesh_set_positions`: the rest stream's revision moves). That is
presentation only: nothing the simulation reads (skeleton, colliders,
strand rig, rig and collider deltas) depends on it. The bake's scale (the
height over the head joint's tip) is a function of the skeleton, which
live shapes never move, so a live shape never rescales a re-bake. And the hair: each live
target measures the colliders and the strand rig again on the body it
displaces, and the differences move the strands' locks and tubes (morph deltas), the
strand rig's rest and every collider, blended with the live weights in the
simulation ticks; there the styled shape is pushed out of the blended
colliders again (as a bake pushes its guides), so shapes growing the same
capsule don't leave the strands inside it. Gates: anatomy only on adult bodies, and
anatomical detail only with project, player and character all allowing it.

Bakes become animation data through `kly/char_anim.h` (skeleton with
identity or bone-aligned rest orientations (character clips keyed in the
identity frame, `KLY_CLIP_IDENTITY_REST`, play on either), skinned mesh with the expression
morphs and live shape morphs) and play clips and graphs like imported models;
clips from other rigs are retargeted by name and rest-pose alignment, with a
sampled path that folds unmapped bones' motion into their mapped ancestor
(the folded chain landed on the source's joint by the least squares turn of
its mapped bones),
curls finger segments the source lacks, and optionally corrects limb length
and plants feet with heel-to-toe roll and hands (two-bone IK, contacts
detected on the source, or on scene geometry through a contact query, or
authored as `contact:<joint>` channels; a hand also has to hold its pose;
written as channels of `KlyCharContacts` on request, an optional component
the runtime turns into contact IK at play time, holding each contact where
it began in the world, in the simulation ticks (after the shoulder rhythm,
`kly_char_secondary_step_contacts`, so a held hand on a raised arm stays
put); sampled four times as often where
held). The runtime bakes
`KlyCharacter` components on the job system and applies results at tick
boundaries; with workers the bakes after a character's first (a full
one) are interactive and their
refinement lands in the background whenever it finishes, which only
presentation sees: it changes nothing but the mesh's morph deltas
(expressions, correctives, live shapes, bend correctives) and the garment
corrective, while everything the simulation reads (skeleton, colliders,
strand rig, the morph names and weights, the live shapes' rig and
collider deltas) is the interactive
bake's own, the full bake's bytes, so ticks are the same on any number of
workers and in replays (`runtime_char_interactive_bakes_refine_without_touching_the_simulation`); `.kchar` files are assets and the base files are cooked with the
project (the base loads on a job, and is never generated at run time,
while characters show stand-in mannequins, a capsule per bone,
`char_proxy.c`; a recorded session notes the tick of the switch and
replays make it there: recordings from version 3 of the replay format on;
older recordings carry no such tick and replay as they did). The hair's simulation state is saved with the game
and carried over from bake to bake. Gates come from the project (`content nudity=#true` in
`project.kproj`) and the player (`content.nudity`). The embeddable creator
(`kly/char_creator.h`) is generated from the parameter metadata for any
kgui context and drives a live preview through the ECS; the editor's
Character panel offers the same controls with undo and presets; its
front view is a second view of the viewport's scene renderer (the
viewport's GPU instance of the character when it draws one), the
animation preview's pose maps onto the character by bone name, and the
hair preview steps by real time in fixed 1/60 s steps.

## Editor

The editor is the game runtime plus editor-only systems and Dear ImGui panels, in one executable. You open a world, pick an active zone, and the editor loads that zone and its Full neighbours; everything else shows as LOD.

**Welcome screen and projects**

- On launch: recent projects with thumbnails, *Open Project*, *New Project*.
- New Project asks for a name, location and template (Empty, First Person, Third Person). It creates the project folder, world `Main`, and zone `x+0000.y+0000.z+0000`, which opens as the active zone.

**Making the active zone obvious**

The active zone has to be obvious at all times. It is shown in four places:

- **Toolbar breadcrumb:** `Project › World › Entrance Hall (x+0000.y+0000.z+0000)`. Click a part to switch worlds or zones.
- **Viewport overlays:** the core is drawn as a solid accent-coloured box and the placement limit as a dashed box. Full neighbours get a faint tint and LOD zones are desaturated. Entities from other zones can be seen but are locked; clicking one offers *Make this zone active*.
- **Status bar:** active zone, number of resident zones, memory per tier, HLOD bake queue.
- **Zone Map panel:** a 2D map of the world's zones with a layer slider for Y, coloured by tier, with the active zone outlined.

**Zone Map and the neighbour graph**

- Double-click a cell to make it active; empty cells are created on first edit.
- Click the edge between two zones to cycle Full → LOD → None. Overridden edges are drawn in a distinct colour so overrides are easy to audit.
- *Add link* drags an explicit edge to any zone, including one in another world, through a picker.
- Per-zone settings in this panel: display name, overlap overrides per face, notes, and *Rebake HLOD*.

**Placement and snapping**

- Snapping modes: grid (with a per-world default unit and per-tool override), rotation increments, vertex, edge, face and pivot snapping, and surface alignment with a normal-aligned drop.
- Placement is clamped to the active zone's placement limit. A blocked drag shows the limit face in red with a tooltip explaining why.
- Undo and redo work at the level of reflected field changes and structural edits, using the type registry.

**Building with tilemaps**

Buildings, walls, paths and interiors are built with the tilemap tools described in *3D tilemaps and procedural generation*. In the editor they appear as a Build panel:

| Panel area | Contents |
| --- | --- |
| Tileset picker | The project's tilesets, with thumbnails; one active at a time |
| Tools | Paint, Erase, Room, Line, Place, Remove, Eyedrop, Pin, Reroll; an Auto / Manual mode switch (Manual never runs the solver) |
| Overlay | Painted cells, solved tiles, tile states (auto, pinned, manual), conflicts and failed cells, drawn on the active zone's grid |
| Solve status | Cells re-solved by the last edit, solve time, seed, conflicts (override-caused or solver) |

A door lands in a wall-with-door-hole because the two tiles sit on different layers and the door's sockets only match the opening. Loose props outside the grid still use object snapping. Kit metadata such as sockets and layers can be set in Blender with glTF extras, or in the tileset editor.

**Zone-native terrain**

- Terrain is a heightfield split into tiles that match each zone column's XZ footprint. Tiles are stored per column (see File formats) and stream with any zone in that column.
- Brushes (raise, lower, smooth, flatten, ramp, noise, erode) and material painting (splat layers) work across tile seams. Shared edge vertices are kept identical, so there are no cracks.
- Editing is limited to columns of the active zone and its Full neighbours, matching the rule for objects.
- Terrain holes let interiors and caves cut through. Overhangs, arches and cliffs are custom meshes placed over the terrain; the heightfield never needs to represent them.
- Foliage scattering is stored per zone and included in the HLOD bake.
- **Nature art is procedural by default** (`engine/procgen`, `kly/procgen.h`): deterministic generators (the same bytes on every run and any worker count) make the painterly textures (grass blade, flower, leaf and needle sprays, bark, birch bark, stone, and the terrain layer styles grass / dirt / rock / sand with normal maps: soft patches, short hand-painted strokes, darkened edges) and the built-in foliage shapes, with two or three levels of detail each: grass clumps of 5-9 curved blade cards, flowers (stems, leaves, petal heads), reeds (`reed`: tall narrow leaves round stalks with brown seed heads, of the stem colour), bushes (leafy puffs), rocks (noise-displaced spheres, mossy on top) and tree species: an oak-like broadleaf (`tree`), a tall slender `birch` (pale bark with lenticels, an airy crown of small clumps), a small bushy `round-tree`, an open `pine` (irregular whorls of branches ending in needle pads), a dense conical `spruce` (overlapping skirts of needle sprays) and a bare `dead-tree`. Small plants have three variants, trees eight: six mature and two young (slimmer, smaller and sparser crowns, fewer tiers), each varying its proportions, crown asymmetry, lean, trunk curve, limbs and tier count. An instance's variant is a hash of its position, among a tree's young variants when its scale is in the lowest fifth of its type's range (the scatter skews trees' scales towards mature: 1 - (1 - r)^2), so renderer and HLOD bakes place the same variant; HLODs bake its last level. A crown shades as one soft painterly mass: normals of its clumps and sprays blend the clump's sphere with the crown's (an ellipsoid round a broadleaf, a cone round a conifer), occlusion darkens the inside and underside, and the lit pass adds sunlight through leaves and needles seen against the sun, strongest at the crown's rim. A conifer ends in a leader of needle sprays round a slim core (the trunk stops inside it). Cards are cut out by their alpha, dithered under TAA; leaf sprays seen edge-on thin out so none reads as a sliver against the sky. A layer's `style` tints its texture by the layer's colour (rock is projected on three axes); a foliage type's colour tints its leaves, blades or petals and its `stem-color` stems, trunks and moss. Foliage is drawn instanced per zone, type, variant and level: instances are culled in 16 m runs, each level keeps the instances in its distance band (`lod1`, `lod2`, `distance`, defaults per shape scaled by size), neighbouring levels and the far end cross-fade dithered. Plants sway in the terrain's `wind`, or the world's own wind where it has one (`wind` node, see Ocean, tides and wind) (gusts rolling over the ground, a sway per plant from its root, fluttering tips) in every pass, so depth, shadows and colour agree, with motion vectors for TAA; wind is a pure function of presentation time and never reaches the simulation. A type may name a model asset (`mesh=`) drawn instead of its shape (its meshes placed by its nodes, simplified into levels of detail by the runtime, its materials' base colours and textures, cut out where masked); HLOD bakes place the model itself, and built-in shapes their last level.
- Splat layers drawn with shader-graph materials may move the terrain with their vertex offsets. Their static part (no time or view input) is evaluated on the CPU, and that one surface is what everything uses: the physics heightfield, foliage placement heights, the terrain's HLOD meshes, `kly_terrain_height_at` and terrain rays (picking, brushes' targets), and the drawn terrain, whose tile vertices are the sculpted heights plus those offsets (the same float sum the heightfield holds) with normals from them, so the drawn and the collided surface are the same bits. The GPU adds only the animated part on top (evaluated on the static surface), or the whole offset of a layer whose static part only the GPU can run (custom Slang code; the cook warns and physics ignores that layer's offset). The graph's cook compiles the static part into a small program of exactly rounded IEEE operations and the module's own transcendentals (see Shader graphs), and a tile's offsets are a pure function of its own samples, its column and the programs, evaluated in a fixed order: the same heights on any worker count, load order or run. Two consequences are decisions, not gaps: a heightfield moves vertically only, so the static part's x and z are dropped (drawn and collided alike, logged once per layer) because a sideways displacement of a heightfield can fold it into overhangs no heightfield collider can hold, and those belong to meshes over the terrain; and the normal input has no slope across a tile's border (central differences inside the tile) because the border samples are shared with a neighbour that may not be resident, and a one-sided difference would give the two tiles different offsets for the same sample (a crack), while using the neighbour would make a tile's heights depend on load order. A runtime reads the layer materials' programs from the cooked assets before any zone loads (a headless runtime opens the assets for them too), so bodies never depend on when a cook or compile finishes; a hot reload of a layer's graph or `.kmat` applies new offsets at the start of the next tick (bodies rebuilt in column order, stored foliage moved with the surface under it, the HLODs over the terrain rebaked). In the editor the Shader Graph panel's live edits reach the terrain at once. A runtime that doesn't cook reads what is cooked: a layer material never cooked has no data, like any uncooked asset, and its layer no offset until it is.

**Play mode runs in a separate process**, so a crash in gameplay code never takes down the editor.

- Pressing Play writes the loaded zones and editor state to a snapshot in shared memory, then launches the player runtime in child mode with the game modules.
- The child renders into an image shared with the editor through Vulkan external memory, shown in the editor viewport, and the editor forwards input. Playing in a detached window is also supported.
- An IPC channel carries pause and step, live inspector reads and edits (by reflected field), console, profiler data and hot-reload notices.
- If the child crashes, the editor shows the stack trace and the last log lines and offers *Restart*. The editor's own state is untouched, because gameplay never ran in it.
- Stopping play ends the child, so there is nothing to restore.

**Klytotech style for Dear ImGui.** Klytotech gives ImGui its own look:

- A theme file (`editor_theme.kstyle`) with colours, rounding, spacing and fonts (Inter for UI, JetBrains Mono for code). Dark and light variants.
- An icon font for toolbar and outliner icons.
- A `kui_` widget layer on top of ImGui (property rows, asset pickers, entity pickers, vector fields with drag labels, collapsible component headers). Every panel uses it, so the editor stays consistent.
- The inspector is generated entirely from type metadata: field attributes choose widgets, ranges and units.

**Moving static meshes** (KlyDynamic or a non-static body) are instanced across entities: movers of one mesh and material in one zone and one 32 m cell of it (with 4 m of hysteresis) share one zone of instance slots (`own_instance`), so a group is culled and distance-limited where its members are; a member holds a slot from joining until it leaves, joining and leaving only take and free slots (the zone is recooked only when a group outgrows its slots, then with twice as many), each instance moved to its entity's transform every frame (motion vectors; a slot's first frame with a new member has none) and hidden by `KlyVisibility`; one partly through a portal is drawn from a zone of its own while its ghost shows. Editor thumbnails, material and node previews and parameter blocks upload like zones (asynchronously, drawn once resident; `kly_editor_wait_resident` for captures).

## Editor extensions and node graphs

The editor is extensible through a C plugin interface, and a node graph framework is part of it. The built-in shader and blend-tree editors are written against the same interface designers use, so a behavior tree editor needs no engine changes.

**Editor extensions**

An extension is a hot-reloadable editor module (`kly_editor_ext_load` / `unload`) that can register:

| Extension point | Examples |
| --- | --- |
| Panels and menus | A quest browser, a dialogue timeline, a debug view of agents |
| Inspectors | A custom widget for one component type or field attribute |
| Asset types | Importers, thumbnails, double-click editors for new file types |
| Viewport tools and gizmos | A spline tool, an NPC patrol-route painter |
| Graph types | Node sets, pin types, rules and compilers for a node graph (below) |
| Commands | Undoable operations, available from menus, hotkeys and scripts |

Extensions use the `kui_` widget layer, so they match the Klytotech style. They run in the editor process for responsiveness. A *Safe mode* launch option starts the editor with every extension disabled.

**Node graph framework**

- **Graph asset (`.kgraph`):** nodes, pins, links, comments, groups and subgraphs, stored as text for clean diffs.
- **Graph type:** registered by an extension. It defines the node set, pin types and colours, which pins can connect (with implicit conversion nodes), validation rules, and a **compile** callback.
- **Node types:** declared from reflected structs. Input and output pins come from fields, and properties appear in the inspector automatically.
- **Editor widget:** pan and zoom, search-to-add, reroute points, minimap, copy and paste between graphs, undo, live error badges on nodes.
- **Live debugging:** while play mode runs, the editor can show values flowing through a graph and highlight active nodes (the play process reports them over IPC).
- **Compile step:** turns the graph into runtime data. The runtime never interprets the editor graph.

| Graph type | Ships with | Compiles to |
| --- | --- | --- |
| Shader graph | Engine | Slang module, hot-reloaded in the editor |
| Animation blend tree | Engine | Runtime blend tree data |
| Behavior tree, dialogue, quests | Designer extensions | Whatever the extension's compiler emits, read by game modules |

**Shader graphs**

The built-in `shader` graph type (`include/kly/shader_graph.h`, `engine/shadergraph/`) describes a material and compiles to one Slang module.

- **Pins:** float, vec2, vec3, vec4, colour (RGBA), bool, mat3, mat4, texture2D, sampler, and a dynamic *vector* that takes the widest of its connected inputs, so one Add node serves every width. Connecting two fixed types inserts a hidden conversion node (float splats, wider vectors truncate, narrower ones pad with 0 and alpha 1; colour and vec4 share data). Each type has its own pin colour.
- **Node library** (117 nodes, a table in `sg_nodes.c`): inputs (UV, position, normal, tangent and bitangent in object, world, camera-relative or view space, view direction, vertex colour, presentation time, screen position, camera, front face); constants; parameters (float, vector, colour, bool, texture, each with a name, group, default and slider range; nodes sharing a name share the parameter); math (arithmetic, lerp, inverse lerp, clamp, saturate, step, smoothstep, pow, exp/log, trig, remap, dot, cross, normalize, length, distance, reflect, refract, swizzle, split, combine, derivatives); matrices (multiply, transpose, build, axis rotation, world/view transforms); textures (sample, sample at a level, sampler state, triplanar, normal unpack and blend, parallax offset); procedural (value, gradient and 3D noise, Voronoi, fractal noise, checker, four-stop gradient ramp); utility (fresnel, rim, hue/saturation/value, contrast, ten blend modes, posterize, ordered dither, luminance, HSV conversions, branch, compare, logic); outputs (*PBR* metallic-roughness: base colour, metallic, roughness, normal, emissive, occlusion, alpha and cutoff, vertex offset; *Toon*: the stylized wrap and band terms of the character skin plus a ramp texture; *Unlit*), each with blend mode (opaque, masked, transparent; a masked output may dither its alpha test under temporal AA like the hair's feathered edges, `alpha_dither`), double-sidedness, normal space (tangent or world) and vertex-offset space (object or world); subgraphs; and a *custom Slang* node with declared input and output pins (`float3 a, float b`) and inline code.
- **Validation** reports per node: missing, extra or misplaced outputs, mistyped links, bad swizzle masks and custom declarations, nameless or conflicting parameters, fragment-only inputs (screen position, derivatives, parallax) feeding the vertex stage, cycles (refused at connect).
- **Code generation** is a pure function of graph content. Code is produced on demand from the output node, so nodes that don't reach it produce nothing; temporaries are named after node ids and numbers printed shortest-round-trip, so the same graph gives the same bytes (golden files in `tests/fixtures/shadergraph`). Exactly representable operations on constants are folded on the CPU (arithmetic, min/max, clamps, lerps, smoothstep, swizzles, vector building, sqrt); transcendental ones only at points where every implementation is exact (exp(0), exp2 of an integer, log2 of a power of two, pow of a power of two by an integer), the rest is left to slangc, so folded constants never depend on the host's libm. This is a deliberate decision, not a gap: neither host libm nor GPU transcendental instructions are correctly rounded (they differ by platform, driver and by a few ulps from each other), so folding exp(0.3) on the host would make the generated bytes, the shader cache key and the drawn result depend on the machine that compiled the graph, and would differ from the same graph evaluated unfolded on the GPU; the cost of leaving them to the GPU is a few instructions per pixel that slangc or the driver may still hoist. Partially constant expressions are simplified algebraically: identities (x + 0, x * 1, lerp at t = 0 or 1, clamp to 0..1 as saturate, branches on constant conditions) and constant parts computed once (a remap with constant ranges becomes one multiply-add). Subgraphs become Slang functions per stage; custom nodes become functions with their code under a `#line` directive naming the node.
- **Static vertex offsets on the CPU:** generation splits the vertex offset into addends at Add and Subtract nodes (through reroutes and conversions). Addends that read time, the camera, the view direction or camera-relative / view-space inputs are animated and only drawn; the others are the static part, compiled into a program (`KlyMaterialShaderData.offset_program`, cooked with the graph) that `kly_shader_graph_static_offset` evaluates. CPU-evaluable nodes: constants, float / vector / colour / bool parameters (read from the material's parameter block), object- and world-space position and normal, UV sets, vertex colour, conversions, swizzles, split / combine, the exact math ops of constant folding plus round, fmod, rsqrt and reflect, value noise (2D and 3D), gradient and fractal noise 3D, Voronoi, checker, ramp, blend modes, hue / saturation, HSV conversions and rim; transcendental functions only at exact points of constant inputs; subgraphs are inlined. The transcendental functions (sin, cos, tan, their inverses, atan2, pow, exp, exp2, log, log2) and the noises built on them run too, through the module's own implementations: range reduction and polynomials in double from correctly rounded operations only, the same bits on every host (about an ulp of float from libm); unlike constant folding, which must agree with what the GPU computes for the same graph, the static program only has to agree with itself, because the drawn terrain takes its values. Texture samples (Sample Texture 2D and the LOD variant) of texture parameters read the material's cooked image on the CPU (RGBA8 sRGB or linear and float formats, bilinear within a level, linear between levels, the sampler's wrap); a block-compressed image can't be read there and leaves its layer without an offset (logged). What is left GPU-only, with a cook warning on the node, is a design decision rather than a gap: custom Slang code (compiled for the GPU only; there is no Slang on the CPU to run it), triplanar samples, matrices and tangents (inputs a terrain point doesn't carry). Like folding, this keeps host libm out of anything the simulation sees.
- **The material contract** (`shaders/kly_material.slang`, `shaders/material_entries.slang`): the generated module defines `SG_*` constants, `sg_vertex_offset(SgVertex)` and `sg_surface(SgPixel)`, then includes the entry points every mesh pass binds: `vs_main` (vertex offset applied in the depth pre-pass, shadows and lit passes alike), `fs_lit` (lighting.slang's `lit_color`, the same function the built-in PBR shader ends in), `fs_basic`, `fs_depth` (alpha clipping in depth and shadow passes), `fs_mask` (selection outlines), `vs_velocity` and `fs_velocity` (motion vectors: the previous end evaluates the vertex offset with last frame's time, camera, eye and view, from the previous frame's view constants the view constants name, `VIEW_PREV`), and for terrain and foliage `vs_terrain_layer`, `fs_terrain_surface`, `cs_terrain_offset` (also with last frame's inputs, `TERRAIN_PREV_FRAME`), `vs_foliage` and `vs_foliage_velocity`. The contract module provides parameter reads, texture sampling with streamed-texture residency and fallbacks, the material sampler table, space conversions and the procedural and colour functions. "World" positions are absolute, wrapped every 4096 m so they stay precise as floats.
- **Compilation:** slangc (`$KLY_SLANGC`, else `slangc` on PATH) compiles all the entry points into one SPIR-V module, with the contract's sources (embedded in the engine) written next to the generated file, cached by a hash of the module, the contract and the flags in `.klyto/shaders/<hash>.spv`. Its machine-readable diagnostics map back to nodes: through the `#line` file name for custom code (with the line of the node's code), through the generated line table elsewhere.
- **Renderer:** shaders are registered under the graph's GUID; materials (`KlyMaterialDesc.shader`, `.params`) name the shader and a parameter block (a storage buffer at the compiled layout: 4-word values first, by name). Pipeline variants are created per pass, pipeline key and shader; draw groups already split by material. Setting the same key again swaps the pipelines under every material using it (hot reload); a material whose shader is unset, cleared or fails to build draws with the built-in PBR shader from its fallback factors (the output node's constant inputs or parameter defaults).
- **Assets:** a shader graph is a `.kgraph` asset; the `graph` importer cooks it to its compiled data (layout, flags, fallback, SPIR-V when slangc runs, the generated source). Materials are `.kmat` files (KDL: the graph's GUID and parameter overrides by name, `include/kly/material.h`), cooked to canonical text. Materials reach every kind of geometry: `KlyStaticMesh.material` and `KlySkinnedMesh.material` draw every submesh of an entity with a material, a glTF material names one in its extras (`"kly_material": "water.kmat"`, resolved at import), tileset kits per tile (`material=`), terrain splat layers per layer (their surfaces blended by the splat weights and lit once; their vertex offsets move the terrain, and their static part also its physics, foliage and HLODs), terrain foliage types per type (their vertex offsets move the shapes as on a mesh instanced there; animated parts of layers' and foliage's offsets get motion vectors: in the renderer's velocity hook stage the terrain draws chunks with this frame's offsets and the same layers evaluated with last frame's inputs, and foliage through its material's velocity pipeline; foliage is drawn unsorted in one instanced draw per type, so a transparent or dithered material's alpha becomes coverage: kept above a per-pixel hash, turning per frame under temporal AA, in the lit pass, the depth pre-pass and the shadow views alike; clipped ones clip there too, through the renderer's per-shadow-view constants), and characters per region (`KlyCharacterMaterials`, the stylized skin by default). Meshes carry a second UV set and vertex colours to the graphs' UV and Vertex Color nodes. Compiled SPIR-V is also written to the project's shipped cache (`shaders/compiled`, committed; the example's is generated with the example), keyed by the module, the contract's sources and the flags, so a fresh checkout or a game never runs slangc; a graph in neither cache cooks without SPIR-V in a runtime and compiles in the background (its materials draw with the fallback meanwhile; `kly_runtime_wait_shaders` waits); then, in a source project, the graph recooks with the SPIR-V (whether its module is cached is part of its cook key, `KlyAssetImporter.salt`), so later sessions draw it from the start. The example's shipped cache is regenerated with the example (`klyto-example-jac examples/jac`), not by the build: a material-contract change makes `example_matches_its_generator` fail and name the cache, which is the reminder; a build step was ruled out because it would run slangc in every build touching the contract and write into the source tree, and until the cache is regenerated the example still runs (its graphs compile in the background once, and write back). A `.kmat` edit rebuilds the parameter blocks of loaded zones, re-keys their draw groups when the blend mode or double-sidedness changed and releases the textures the replaced blocks held. HLOD atlases bake shader-graph materials with their shader: the CPU bake records their triangles (each also grown by the CPU bake's conservative slack, drawn first, so thin chart triangles cover the same texels on the GPU; every vertex carries its barycentric weights in its source triangle, and `fs_bake` reads the triangle's attributes with them clamped to its edges, as the CPU bake does, so a slack texel is the same texel with the same inputs) and the GPU draws them in atlas space through the contract's `vs_bake` / `fs_bake`, with the parameter blocks' textures read whole even under texture streaming. A runtime bakes each HLOD node's shader-graph triangles on the main thread at the start of a tick once no shader compile is running (a graph whose shader can't run keeps its fallback factors, made final), before any parent bakes from it (a parent waits for its children, bottom up), so every level's atlas is the same whatever order nodes were uploaded in; material assets get thumbnails drawn with their shader. Terrain layers blend their shading terms too: wrap and toon bands over the toon layers' share, and where toon and smooth layers share a pixel it is lit both ways and the two mixed by the toon share (a border fades from one shading to the other); unlit layers are lit not at all.
- **Editor:** the Shader Graph panel (`kly/editor_shader.h`) works with the Graph panel: swatches under nodes (CPU-evaluated where possible, else a per-node preview module compiled in the background and rendered on the GPU: textures, custom code, subgraph instances, derivatives; nodes inside a subgraph opened on its own preview with the inputs of the instance it was opened through (what that instance's pins are connected to, evaluated in the graph holding it), or opened by id the first instance of it, zeros only when nothing instantiates it; a subgraph opens on its own in the Graph panel by double-clicking an instance or from the instance's context menu, is edited there with its own undo stack, previews and error badges, and a breadcrumb leads back; a few render a frame, any number per graph; optionally on the material preview's mesh, turning with it a sixteenth of a turn at a time so each image is redrawn once per step), live compilation on a background thread after every edit pushed into the viewport (no save needed), a material preview (sphere, plane, cube or any model asset) rendered through the renderer, the exposed parameters edited through the graph's undo, Slang errors badged on their nodes (also those of the play process's background compiles, passed to the editor until the graph compiles there), and the graph's materials. A runtime outside the editor reports its background compiles' errors through `kly_runtime_shader_error` and the log only, by design: a shipped game compiles nothing (its graphs come from the shipped cache), in a source project the editor cooks and compiles the same graphs itself and badges their errors, and whether engine diagnostics are drawn over a game's frames is the game's choice, which the API leaves to it. Materials are assigned in the Inspector or by dragging them onto a mesh in the viewport.

## Game UI framework

Game UI is a separate retained-mode framework, `kgui`, built for players rather than developers. It has flex layout, styles, gamepad navigation and world-space panels, and Dear ImGui stays in the editor only.

- **Tree.** A retained tree of nodes (box, text, image, button, slider, list, scroll view, custom). Nodes are stored in the ECS as components, so they get reflection, inspection and serialization for free.
- **Two ways to build it.** Layouts are authored as `.kui` files (a small declarative text format) and edited in a WYSIWYG panel in the editor. They can also be built from C with an immediate-style builder that produces the same retained tree.
- **Layout:** a flexbox subset (direction, wrap, grow and shrink, align, justify, gap), absolute anchoring, and safe-area insets. Layout reruns only on dirty subtrees.
- **Styles:** a cascade of style sheets with states (hover, focus, pressed, disabled) and tweened transitions.
- **Text:** FreeType + HarfBuzz shaping, multi-channel SDF glyph atlases, font fallback chains, right-to-left support, and IME input via SDL3. The backend (`kly/text.h`) uses SheenBidi for the Unicode bidirectional algorithm and generates MSDFs with a C port of msdfgen's core; atlas pages only grow, so glyph UVs never move.
- **Input:** mouse, touch, keyboard and gamepad. Focus navigation is spatial by default, and each node can override it explicitly.
- **Data binding:** node properties can bind to reflected component fields (`player.Health.current`). Bindings update only when the value changes.
- **World-space UI:** any panel can render into a texture shown on a mesh surface, the same mechanism as portal faces. Raycasts are routed back to it for in-world screens and terminals.
- **Rendering:** batched into a handful of draw calls per frame, drawn after post-processing.
- **Localization:** string tables keyed by ID, with plural rules.

## Scripting and hot reload

Gameplay code is C, compiled into one or more **game modules** (shared libraries) that the engine loads and hot-reloads. Every piece of persistent state lives in ECS components the engine owns, so a reload never loses it.

**Component scripts** (scripting.md, kly/script.h) are the everyday way in: one C file per component in `scripts/`, with Unity-style callbacks (`on_start`, `on_update`, `on_trigger_enter`, ...), built into one game module with generated glue. The module contract below is what they sit on.

**Module contract**

```c
KLY_EXPORT void kly_module_load(KlyModuleCtx *ctx);    // register types, systems, UI
KLY_EXPORT void kly_module_unload(KlyModuleCtx *ctx);  // release non-ECS resources
```

- Modules use only the engine's public C API (`klytotech.h`) and never keep static pointers into engine memory across reloads.
- Systems, observers, UI callbacks and stream hints registered by a module are tagged with its ID. Unloading removes them all at once.

**Reload flow**

1. A file watcher sees a source change and the build runs (`zig cc`, or clang, configured per project). The build writes to a new file name, so the old library stays loaded.
2. At the next frame boundary the engine calls `unload`, then loads the new library and calls `load`.
3. Each re-registered component type's layout hash is compared with the old one. If it changed, live components are migrated field by field **by name**, using both descriptors. New fields take their default values; removed fields are dropped and logged; type changes convert where safe (int to float, for example), and otherwise use the default with a warning.
4. Cached queries are rebuilt, and the editor shows a toast with the reload time and any migration warnings.

**In the editor.** The editor builds the project's modules too (on a worker thread, with the same command as the player and the play-mode child) and loads them into its own process through a *types-only* host: `ctx->flags` has `KLY_MODULE_TYPES_ONLY`, `host_user` is NULL, and `system_register` records the system for display without registering it. So a module's components are real in the editor (Inspector, Add Component, zone files) while none of its gameplay runs in edit mode. `load()` therefore registers its types before it touches the game, and either returns there (`KLY_MODULE_TYPES_DONE(ctx)`) or goes on to register its systems without using the game API. Source changes rebuild and reload the module; a failed build keeps the loaded version, and its errors go to the Console and to a diagnostics list (`kly/editor_modules.h`).

**Nothing is lost.** A zone file's components that no registered type reads (a module that failed to build or isn't loaded yet, a type removed for now) and pairs whose relation or target is missing stay on their entity as the KDL they were read from (`KlyZoneRaw`) and are written back in place; the Inspector shows them as unknown and kept. They become real components once their module loads.

**Safety.** Debug builds of modules are compiled with AddressSanitizer and UndefinedBehaviorSanitizer. In the editor, a module's gameplay code runs only in a child process: the play-mode process, or the same kind of host when the editor previews a module's code outside play (a zone generator, say). The editor process itself only runs a module's `load()` and `unload()` to learn its types. A crash ends that process, and the editor reports it and stays open.

**Scripting surface.** The C API covers entity and component access, queries, events, zone and stream hints, portals, world shifts, physics (raycasts, shapes, character controller via Jolt), audio, input actions, `kgui`, and assets. A Lua binding layer, generated from the same reflection data, is an option for later if designers need a lighter language.

## Ocean, tides and wind

Module `water` (`include/kly/water.h`, `water_types.h`, `water_render.h`;
`engine/water/`), after terrain in the module order, read by the runtime,
the physics glue, the renderer and the editor.

**Wind.** One field per world, the `wind` node of its `.kworld`
(`KlyWindDesc`): a mean speed and direction, gusts (two octaves of seeded
lattice noise over position, advected along the mean wind) and the weather
(seeded noise over time with period `period`: the speed varies by
`variation`, the direction veers by up to `veer`). `kly_wind_at(desc,
time, x, z)` is a pure function of simulated seconds and world metres.
Readers: foliage sway (the terrain's wind uniform, `KlyTerrainView.wind`,
replacing the terrain settings' direction and scaling their strength by
speed / 5 m/s), hair strands (`kly_char_secondary_set_wind`, a pull along
the wind added to gravity in the chain step), scripts (`kly_wind`), and
the waves (the mean wind only, so the sea never jumps when the weather
turns). A world without the node has no wind: foliage keeps the terrain's
own sway and hair sees exactly the old forces, which keeps existing
projects' simulation output unchanged.

**Ocean.** The `ocean` node (`KlyOceanDesc`): mean level, whether it
follows the tide, where the tide is measured, wave scale, longest wave,
choppiness, spread, wave count, seed, density and look. Waves are a sum of
up to 12 Gerstner waves (`kly_ocean_waves`, a pure function of the ocean
and the mean wind): the longest from the fully developed sea of the wind
speed (peak length 2 pi U^2 / (0.877^2 g)), each next one shorter by a
seeded ratio, amplitudes from a Pierson-Moskowitz-like spectrum scaled so
the significant height is 0.0257 x peak length x `wave_scale`, steepness
from choppiness (never folding), directions fanned around the wind by
`spread`, deep-water dispersion (omega^2 = g k), seeded phases. The surface
at (x, z) is found by four fixed-point iterations that undo the
horizontal displacement (`kly_waves_sample`: height, normal, orbital
velocity, crest fold). Sea level = `level` + the celestial tide
(`kly_runtime_tide_at` at `tide_at`, which includes `tides.mean`) + waves.
The tide is evaluated once per world per tick (it is three celestial
evaluations) and cached by tick; waves are evaluated per query. Time is
`tick / hz` in double; positions are world metres in double, so the sea
is the same far from the origin.

**Volumes.** `KlyWater` is a box (`half_extents`, turned by the entity's
yaw, scaled by its transform) whose top is a still surface: ponds, pools,
lakes. No tide, no waves (rendered ripples only), its own look and
density. Points inside a volume's box answer from the volume (first by
GUID); elsewhere from the ocean.

**Queries.** `kly_runtime_water_at(rt, world, p)` gives kind (none, ocean,
volume), surface height, depth, normal, water velocity, density and the
volume's GUID; `kly_runtime_wind_at`, `kly_runtime_sea_level`. Scripts get
them through appended `KlyGameApi` entries (`water_at`, `wind_at`,
`sea_level`, `add_force`) and `kly/script.h` wrappers. No state is
stored: everything is recomputed from the tick, so saves and replays need
nothing new.

**Buoyancy.** `KlyBuoyancy` on a dynamic body. A main-thread PostUpdate
system (`Runtime.water.buoyancy`) visits the bodies in GUID order, reads
each body's pose and velocities from Jolt, cuts its shape's bounds into a
grid of cells (`resolution` along the longest side, default 4; spheres,
capsules and cylinders keep the cells inside them) and calls
`kly_buoyancy_compute`: per cell the submerged fraction of its vertical
extent below the surface over its centre, buoyancy rho g V along -gravity,
drag towards the water's orbital velocity, torque about the body origin,
plus angular damping scaled by the submerged share. The total force (at
the origin) and torque go to `kly_physics_body_add_force_at` /
`add_torque` and act in the PhysicsSync step that follows. All math is
in a fixed cell order on one thread, so 1 or N workers give the same
bits. The default volume is the collider's (bounds for hulls and meshes).

**Swimming.** In `chars_push` (PostUpdate, main thread) each character's
feet are queried: deeper than 0.65 of its height, it swims. Stateless: the
depth decides every tick. Swimming sets
`kly_physics_character_set_swimming` (Jolt's CharacterVirtual takes the
desired velocity in all three axes with no gravity and no stick-to-floor)
and the move becomes 0.6 x the player's, plus half the water's flow, with
a vertical spring towards floating at 0.75 of the height under the
surface. Wading (shallower) is unchanged walking, which is what keeps the
example's pond, where Jac dies before the water is that deep, identical.

**Rendering.** `KlyWaterRenderer` adds passes to a FULL view's OPAQUE hook
stage (after opaque geometry and terrain, before fog, transparents and
post): a copy of the HDR image and depth; the ocean as a camera-centred
polar grid (96 rings growing geometrically from 0.5 m to 92% of the far
distance, a skirt beyond to the horizon held just inside the far plane so
the sea meets the sky), its vertices displaced by the same Gerstner waves
with phases folded with the camera position and time in double on the
CPU, each wave fading out over 40 of its lengths; volumes as 32x32 grids;
per-pixel wave normals plus noise ripples; light absorbed along the view
ray through the water (Beer-Lambert from clarity and the shallow colour)
with the deep colour scattered back; screen-space refraction; reflection
of the sky plus a 16-step screen-space march; sun glint with the cascade
shadow; crest foam and shore foam where the water above the bottom is
shallow; haze into the horizon. Seen from below, Snell's window. When the
camera is under a surface a fullscreen pass fogs the view with the water's
colour. Water writes depth. The BASIC path and the velocity pass draw no
water (TAA treats it as static). Presentation only: time is `tick + alpha`.

**Editor.** The Environment panel's **Wind** and **Ocean** sections
(`ed_water.c`) write the nodes; world undo snapshots include them; Play
pushes them live (`ED_MSG_WATER`, `kly_runtime_set_world_water`; unlike the
environment this changes the simulation from the next tick). The viewport
draws the ocean and volumes at a preview time (tide from the celestial
start plus the preview hours). KlyWater and KlyBuoyancy are ordinary
components in Add Component (a new KlyWater is a 10 x 10 x 2 m pool).

**Component ids.** KlyWater and KlyBuoyancy register after the player
start and camera rig, so every earlier engine id is unchanged; game
modules' ids shift by two, which only digests taken across versions see.

## File formats and project layout

Source files are text and diff cleanly in version control. Runtime files are cooked binaries derived from them. One world file per world plus one file per zone keeps merge conflicts limited to the zones two people actually touched.

```
MyGame/
  project.kproj              project settings, world list, world pairs, module list
  links.klinks               portal links and explicit edges between worlds
  assets/                    source assets (.glb, .png, .wav) + .kmeta sidecars
  tilesets/                  tileset definitions and rules (.ktiles)
  worlds/
    Main/
      Main.kworld            cell size, overlap, seed, generators, zone list and cells, edge overrides
      zones/
        x+0000.y+0000.z+0000.kzone
      terrain/
        x+0000.z+0000.kterr  heightfield, splat weights, holes for one column
    Spirit/ ...
  ui/                        .kui layouts, .kstyle sheets
  shaders/                   .slang (custom shift composites)
  scripts/                   component scripts (one game module, kly/script.h)
  src/                       game module C sources, including zone generators
  .klyto/                    cooked data, HLODs, shader and pipeline caches (not committed)
```

| File | Format | Contents |
| --- | --- | --- |
| `.kproj` | Text (KDL key/value tree) | Name, version, worlds, pairs, modules, platform settings |
| `.kworld` | Text | World key and display name, cell size, overlap default, world seed, generator regions, environment (fog, exposure, sky, grade), zone entries (ID, display name, cells, aliases), edge overrides, links within the world |
| `.kzone` | Text, with optional binary sidecar | Entities and components through the type registry, sorted by stable GUID for clean diffs; tile grid (tile index, rotation, pinned flag); generator seed and version for generated zones |
| `.ktiles` | Text | Tiles, sockets, compatibility table, layers, constraints, corner rules, weights |
| `.kterr` | Binary | Height (16-bit), splat weights, holes for one zone column |
| `.kanim` | Text | Animation clip: f-curves per channel, keyframes, modifiers; or an override layer on an imported clip |
| `.ktimeline` | Text | Timeline: tracks, clips, bindings |
| `.kchar` | Text | Character: creator parameters, parts, materials |
| `.kgraph` | Text | Node graph of any graph type (`type="shader"`: a material's shader graph) |
| `.kmat` | Text | Material: a shader graph's GUID and parameter overrides |
| `.klinks` | Text | Portal pairs and explicit edges between worlds |
| `.ksave` | Binary | Header with type-registry hashes, global chunk, per-zone delta chunks, agent table |
| `settings.user` | Text | Graphics and input settings chosen by the player |
| Cooked `.kzc` | Binary, memory-mappable | Merged geometry, instance lists, entity blob, physics shapes |
| Cooked `.khlod` | Binary | HLOD meshes and atlases per level and block |

Every saved component records its type name and version, so loading old data goes through the same by-name migration path as hot reload. Asset references use stable GUIDs stored in `.kmeta` sidecars, so files can be moved or renamed without breaking links.

## Milestones

| Milestone | Scope | Gate (step of Jac's story) |
| --- | --- | --- |
| M0 | Build, core runtime, test harness, determinism rules | CI green on Windows and Linux |
| M1 | ECS, reflection, serialization, KDL text formats | Components round-trip through text and binary |
| M2 | Worlds and zones, project files, neighbour graph | Steps 2–3 |
| M3 | Tilesets and WFC solver, building tools | Steps 5–6 |
| M4 | Zone streaming, residency tiers, HLOD hierarchy | Step 7 |
| M5 | Saves and save profiles | Saves survive component changes |
| M6 | Agents and offscreen simulation | Agents keep schedules offscreen |
| M7 | RHI, renderer, graphics settings, assets | Step 4 and 7 render |
| M8 | Portals and world shifts | Steps 8–10 |
| M9 | Editor, play mode, kgui, node graphs, hot reload | Step 1 to 10 end to end |

Tilemaps and WFC land in M3 so procedural building shapes everything after it. Zones, streaming, saves and agents come before portals and world shifts, because those depend on the neighbour graph, residency tiers and save profiles. Each gate is a step from Jac's story, so progress is checked against the user experience, not just the feature list.

## Open questions and risks

The biggest risks are portal rendering cost, WFC solves that feel slow or hit contradictions while painting, and determinism breaking quietly as systems grow. Settled so far: multi-cell zones, 26-direction adjacency (9–12 populated in practice), physics rebased on the active zone, crash-isolated play mode, terrain holes plus overlay meshes, save profiles, scriptable portal quality, designer-owned behavior, background regeneration, 256 tile variants per layer, and deterministic engine systems.

**Open questions**

- [ ] Cross-platform determinism: is same-platform, same-build enough, or must Windows, Linux and macOS replays match each other?
- [x] The animation runtime: see *Animation and cameras*.
- [ ] Should editor extensions run in the editor process (current plan) or in an isolated host like play mode?
- [ ] Does MoltenVK support the external memory needed to show the play-mode child in the editor viewport, or does macOS fall back to a detached window?

**Risks**

| Risk | Impact | Mitigation |
| --- | --- | --- |
| Portal recursion and many visible portals blow the frame budget | High | Depth and per-frame view limits, reduced portal quality, reusing last frame's view |
| WFC contradictions or slow solves make painting feel sluggish | High | Incremental region solves on job threads, tileset test bench catches bad rules early, bounded backtracking with local restarts |
| Determinism breaks quietly as systems are added | High | Replay tests in CI comparing per-tick state hashes; lint for wall-clock reads and unseeded randomness in engine code |
| Offscreen agents end up somewhere that contradicts what the player saw | Medium | Route graph baked from the navmesh, handoff snaps to the navmesh, world events sent to the agent thread |
| Dense content in 9–12 Full zones exceeds memory | Medium | Per-tier budgets, LOD-edge overrides, measured in the streaming milestone |
| HLOD bakes and background regeneration slow down iteration | Medium | Incremental work per block or zone, background jobs, stale badges rather than blocking |
| A faulty editor extension crashes the editor | Medium | Sanitizer builds for extension development, Safe mode launch, autosave before reloading an extension |
| Hot-reload migration corrupts state on tricky layout changes | Medium | By-name migration with logging; reloads happen in the play process, which can restart from the snapshot |
| Vulkan driver differences, MoltenVK gaps | Medium | Vulkan 1.3 core features only, validation layers in CI, a test matrix across NVIDIA, AMD, Intel and Apple GPUs |
| Play-mode IPC adds input or display latency | Low | Shared GPU memory with no copies; detached-window fallback |
| C++ dependencies (ImGui, Jolt) complicate the pure-C build | Low | Isolated behind cimgui and JoltC; built as static libraries by the same build script |
