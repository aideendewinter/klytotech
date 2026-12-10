# Architecture

How the modules fit together. The design (what and why) is in
[design.md](design.md); code rules are in [conventions.md](conventions.md).

## Layers

```
apps            klyto-player · klyto-editor · example generators
-------------------------------------------------------------------------
runtime         the fixed-tick loop that drives every system below
editor          ImGui panels, undo, play-mode host, extensions (never in games)
-------------------------------------------------------------------------
gameplay        world · stream · tiles · terrain · save · agents · portal · shift · anim
                camera · timeline · physics · settings · ui (kgui) · text · graph · module
presentation    rhi (Vulkan) · render · audio
input/assets    platform (SDL3, input actions) · assets (import, cook)
-------------------------------------------------------------------------
core            ecs · reflection · KDL · serialization · jobs · math · fs
```

Each module is a public header in `include/kly/` and a directory in
`engine/<module>/`. Modules talk through public headers only; internals live
in `*_internal.h`.

## Everything is data in one ECS

There is one entity registry per process. Worlds and zones are entities;
membership is a relationship (`(InWorld, w)`, `(InZone, z)`). Every component
type is registered with a full reflected description, which drives:

- the editor inspector and undo (field-level deltas),
- text (KDL) and binary serialization, zone files and save deltas,
- hot-reload migration (by field name),
- per-component state digests for replay verification.

Stable identity across sessions comes from 64-bit GUIDs (`kly_entity_guid`).
A zone entity's GUID is its zone key, the hash of its fully qualified location
ID (`w:Main/x+0003.y-0001.z+0000`).

## A tick

`kly_runtime_tick` advances the simulation by one fixed step (60 Hz default):

1. Sample input actions (or replay them).
2. ECS phases: PreUpdate (Timeline.tick, then Anim.tick), Update, PostUpdate,
   PhysicsSync (Jolt step), PreRender (character positions, then Camera.tick).
   Then character secondary motion on the posed rigs (`rt_char_secondary`:
   crossed legs turned apart, hair strands simulated).
3. Portal traversal (`kly_portal_step`).
4. Zone membership for dynamic entities (2 m hysteresis).
5. Active zone per view; on change, exact physics rebase for that world.
6. Portal streaming inputs, then the streaming tick: residency changes are
   applied only here, at tick boundaries, decided by simulation state alone.
7. World shifts (`kly_shift_update`).
8. Offscreen agents.
9. State digest when recording or verifying.

Rendering, settings application and module reloads happen between ticks.
Pending settings apply at the frame boundary and, the same way, before a
capture (`kly_runtime_render_offscreen`, `kly_runtime_render_to_texture`),
so a capture always shows the settings as they are; settings are
presentation and never part of the state digest.

## Animation, timelines and cameras

Everything that animates is driven in the tick, in this order:

1. **Timeline.tick** (PreUpdate): directors (`KlyDirector`) advance their
   timelines and apply their tracks for this tick: animation and property
   tracks become anim overlays on the bound rigs, camera tracks override a
   camera brain, activation tracks set visibility, signals fire.
2. **Anim.tick** (PreUpdate): each rig's pose comes from its animator
   (`KlyAnimator`: the animation graph's state machines, blend trees and
   layers) or its player clip, then the timeline's overlays, drivers and
   constraints (IK); root motion moves `KlyTransform`. Sampling runs on the
   job system, results merge in entity order; rigs whose drivers read what
   other rigs write run in later dependency levels, so driver chains
   across entities settle within the tick. Gameplay sets animator
   parameters in Update; they take effect at the next tick.
3. Physics steps with the new transforms (PhysicsSync).
4. **Camera.tick** (PreRender, after the character controllers' pull):
   virtual cameras follow this tick's movement (bodies, aims, collision
   casts, noise, impulses, confiners), state-driven cameras pick their
   children, then each camera brain picks its live camera and blends.
5. Portal traversal moves cameras that crossed a portal plane (they are
   travellers like any entity) and turns their angle state with them.

All of it is reflected component state (animator layers, director time,
camera angles and blends), so saves and digests carry it with no extra
chunks. Rendering interpolates poses (`kly_anim_present`) and brain views
(`kly_camera_brain_present`) between the last two ticks; the animation and
camera chunks keep those two ticks' poses and brain outputs (presentation),
so the frames after a load are the ones the run that saved would draw.

Cameras relate their targets through the runtime's frames: zone anchors
within a world, the portal link of the last crossing across worlds (a
camera keeps following its target through a portal until it crosses
itself), the same place in a paired world when a world shift moves between
paired worlds (cameras that opt in keep going without a cut), and a
relocation cut when nothing relates them. Animation graphs are cooked by
the asset database (the `.kgraph` importer) to their binary form, which the
runtime loads and reloads when a graph or an animated model recooks.

## Streaming a zone

`stream` decides what each zone should be (Active, Full, LOD, Prefetch,
Unloaded) from the neighbour graph, hints, portals and velocity. The runtime's
loader then:

1. reads the `.kzone` file (or runs a zone generator) on the I/O job queue,
   along with the column's `.kterr` terrain tile if it isn't resident yet,
2. instantiates its entities with GUIDs and `(InZone, zone)`,
3. lets `save` apply the zone's deltas and `agents` materialize its agents,
4. creates physics bodies and uploads render batches.

Unloading runs the same steps in reverse. Loads requested in one tick apply in
the next, so replays stay deterministic regardless of I/O speed.

## Determinism

- Fixed timestep; simulation never reads the wall clock (`tools/lint-determinism.sh`).
- Containers iterate in insertion order; parallel work merges by index.
- ECS command buffers flush in system order, each in recorded order (batches of
  a multi-threaded system in chunk order), matching immediate mode.
- Jolt is built with cross-platform determinism; bodies are created in GUID order.
- Randomness comes only from named, seeded `KlyRng` streams.
- Floating point: no fast-math, no FMA contraction.

The replay tests run the same session on 0, 1 and 4 worker threads and compare
per-tick digests.

## Saves

`save` stores only what changed: field-level deltas against each zone's
authored state, tombstones for destroyed entities, full records for runtime
spawns and global entities (the player, agents). Binary data is
self-describing by field name, so older saves load into newer builds.

## Rendering

The RHI is a thin Vulkan 1.3 layer (bindless, dynamic rendering, timeline
semaphores, generational handles). Frames are render graphs: passes declare
reads and writes, the graph orders them, inserts barriers and aliases
transient memory. Zone geometry is cooked into instanced and merged draws
split into clusters, culled on the GPU and drawn with multi-draw-indirect.
Portal views and world-shift blends are subgraphs per view.

## Characters

`character` loads the base (the MakeHuman-based mesh, skeleton, skin,
shape and expression targets, compiled from the MakeHuman assets by
`klyto-charbase`, whose importer in `engine/character/build/` is never
linked into the runtime) and its parts and wear library, and bakes
descriptions (`KlyCharacter`, the content of
a `.kchar`) into skinned meshes; `kly/char_anim.h` turns a bake into the
animation contract (`KlySkeleton`, `KlyAnimMesh` with skin, inverse binds
and morph targets) and retargets clips. In the runtime
(`runtime_char.c`), every entity with a `KlyCharacter` has a baker: at the
end of a tick changed characters start baking on the job system, and at
the start of the next tick the runtime waits for them and puts the
skeleton and mesh into the animation library, giving the entity a
`KlyAnimRig` and `KlySkinnedMesh`; from there clips, graphs and GPU
skinning treat it like any imported model. Bakes are incremental (a slider
edit re-sums the vertices it touched and re-pushes only the clothing near
them) and live shape weights skip the mesh entirely. After the ECS
phases of each tick the runtime runs the characters' secondary motion on
their posed rigs (`kly_char_secondary_step`): legs that a pose crosses are
turned apart at the hip or knee, and long hair's strand rig (bones under
Head) and the chains of parts (a tail) are simulated as verlet chains
(`kly/anim_chain.h`) against the body's capsules, so they are part of the
tick and of the state hash. Parts (`parts/<id>.kpb`) and wear
(`wear/<id>.kwear`) are read through a library (`kly_char_library_open`)
that lists what is installed; a baker given the library binds them to the
body, so they follow every slider, expression and live shape. `.kchar` files are
assets cooked by an importer the character module registers with the
asset database; the base files are cooked into the project so games ship
them. Saves store parameters only. `charui` builds the creator screen in
any kgui context from the parameter metadata and drives a preview entity
and camera through the ECS; the editor's Character panel shows the same
controls with ImGui and edits through the undo stack.

## Shader-graph materials

A shader graph (`graph`, the `shader` type registered by `shadergraph`)
generates a Slang module against the material contract
(`shaders/kly_material.slang`); slangc turns it into one SPIR-V module
with the entry points of every mesh pass. The asset database cooks
`.kgraph` files to that compiled data and `.kmat` files (a graph's GUID
plus parameter overrides) to canonical text. The scene library
(`render_assets`) maps both with the models; a mesh instance with a
material (`KlyStaticMesh.material`) cooks into its zone batch with the
graph's pipeline flags and fallback factors, and at upload the graph's
SPIR-V is registered with the renderer under the graph's GUID and the
material's parameter block becomes a buffer the zone owns. The renderer
builds pipeline variants per pass, key and shader, and swaps them when a
key is set again: the editor does this after each live compile (the
Shader Graph panel compiles on a background thread), the runtime when a
graph recooks. Materials whose shader is missing draw with the built-in
PBR shader.

## Editor and play mode

The editor is the runtime plus editor-only panels. Pressing Play starts a
child process running the real runtime on a snapshot of the editor's zones
and unsaved terrain tiles, talking over shared memory; a crash in game code
ends only the child. Starting is a fixed, bounded sequence: save the
project files, take the snapshot, wait for asset cooks, build the game
modules with the runtime's own build (so the child's build is a cache hit),
then launch the child, which must reach its first tick within a timeout.

The editor never loses or overwrites work silently. It keeps a ledger of
the project files it reads and writes (content hash as last seen, and the
hash of its own serialization of zones, worlds, links and the project), so
Save writes only files whose content changed, the window title carries a
`*` while anything is unsaved, and quitting, closing or switching projects
asks Save / Discard / Cancel. The ledger is compared with the disk every
second: a file changed outside the editor is reloaded when the editor has
no unsaved changes to it, and otherwise prompted for (Reload, Keep Mine,
Show Both); a file changed on disk is never written until that is decided.
Native file dialogs come from the host (SDL3's, through the platform
layer), with a typed path as the fallback.

Reflected fields say what they reference (`KLY_ENTITY_REF`,
`KLY_ENTITY_GUID`, `KLY_ZONE_REF`, `KLY_ASSET_REF_OF("kmat")`, see
`kly/reflect.h`), and the Inspector gives them pickers: entities picked in
the viewport or outliner, zones on the Zone Map, assets filtered by kind
and dropped from the Assets panel. IDs are shown as the files store them
(decimal), with Copy buttons.

The editor owns the project's asset database and cooks in the background;
it polls for changes every 30 frames, and recooked models and textures
replace the old ones in the viewport (the renderer keys textures by GUID
and cook key).
