# Getting started

## 1. Build

Install [Zig 0.17.1](https://ziglang.org/download/) and a Vulkan 1.3 driver.
Everything else (SDL3, Jolt, ImGui, FreeType, HarfBuzz, Slang, ...) is fetched
and built by Zig.

```sh
zig build                         # Debug build of the engine, player and editor
zig build -Doptimize=ReleaseFast  # optimised build
zig build test                    # run every test suite
```

The first build compiles Jolt Physics and the other dependencies and takes a
few minutes; later builds are incremental. Executables land in `zig-out/bin/`.

Cross-compiling works from any host: `zig build -Dtarget=x86_64-windows-gnu`,
`-Dtarget=aarch64-macos`, `-Dtarget=x86_64-linux-gnu`.

## 2. Run the example project

`examples/jac` follows the user story in the design document: an interior
world built from a tileset, an outdoor world, a portal between them and a
world shift to a spirit world. It is plain text (KDL), regenerated with
`zig-out/bin/klyto-example-jac`.

```sh
zig-out/bin/klyto-editor --project examples/jac   # open it in the editor
zig-out/bin/klyto-player examples/jac             # play it in a window
zig-out/bin/klyto-player examples/jac --headless --ticks 600
```

### Recording and verifying a session

Simulation is deterministic, so a recorded session replays exactly:

```sh
zig-out/bin/klyto-player examples/jac --headless --ticks 600 --record session.rec
zig-out/bin/klyto-player examples/jac --headless --replay session.rec --verify
```

`--verify` compares a hash of the whole simulation every tick and, on a
mismatch, reports the first divergent tick, component type and entity.
A replay must start the way its recording did (a new game, or the same
`--load SAVE`).

## 3. Create a project

In the editor's welcome screen choose **New Project**, pick a name, location
and template. The project starts with world `Main` and its first zone,
`x+0000.y+0000.z+0000`, as the active zone:

```
MyGame/
  project.kproj          worlds, world pairs, game modules
  worlds/Main/Main.kworld
  worlds/Main/zones/x+0000.y+0000.z+0000.kzone
  assets/                source assets with .kmeta sidecars
  tilesets/              .ktiles
  src/                   game module C sources
```

The active zone is always shown in the toolbar breadcrumb, outlined in the
viewport and on the Zone Map. Objects you place belong to it and are clamped
to its placement limit; double-click another cell on the Zone Map to switch.

## 4. Build with tiles

Open the **Build** panel, pick a tileset and paint:

- **Paint / Erase / Room / Line** describe intent; the solver picks tiles.
- **Manual** mode places exact tiles (any tile, rotation, mirror and layer)
  without running the solver; **Place** overrides any tile, even against the
  rules, and the conflict is reported instead of undone.
- **Pin** locks a solved tile, **Reroll** re-solves a region with a new seed.

Solved tiles are stored with the zone. Loading never re-solves, and an edit
only re-solves the neighbours it actually invalidates.

## 5. Write gameplay code

Gameplay is C, compiled into game modules that hot-reload while the game runs:

```c
#include "kly/module.h"

#define HEALTH_FIELDS(F)                          \
    F(float, current, KLY_RANGE(0.0f, 10000.0f)) \
    F(float, max,     KLY_RANGE(1.0f, 10000.0f))
KLY_COMPONENT(Health, HEALTH_FIELDS)
KLY_COMPONENT_IMPL(Health, HEALTH_FIELDS)

KLY_EXPORT void kly_module_load(KlyModuleCtx *ctx)   { /* register types and systems */ }
KLY_EXPORT void kly_module_unload(KlyModuleCtx *ctx) { /* release non-ECS resources */ }
```

All persistent state lives in ECS components, so a reload never loses it;
changed component layouts are migrated field by field by name. Randomness
comes from named streams (`kly_rng_stream("loot.chest")`) so simulation stays
deterministic.

## 6. Check your work

```sh
tools/test.sh                # tests
tools/sanitize.sh            # tests under ASan + UBSan, with leak checks
tools/lint-determinism.sh    # no wall-clock reads or unseeded randomness
tools/check-symbols.sh       # after sanitize.sh: duplicate symbols, header list
```

See [conventions.md](conventions.md) for code style and
[architecture.md](architecture.md) for how the modules fit together.
