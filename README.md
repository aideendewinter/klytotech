# Klytotech

A 3D game engine in C, built around **zones in a world** rather than scenes.
Only the active zone and its linked neighbours are loaded in full; everything
else in view is a baked LOD. Portals work across zones and worlds, scripts can
shift the player between parallel worlds, and the editor runs the same runtime
as the game.

- **Worlds of zones** with seamless streaming, hierarchical LODs and exact
  physics rebasing, so worlds can be arbitrarily large.
- **3D tilemaps** solved with wave function collapse, Townscaper-style building
  tools, manual placement and overrides, and seeded zone generators.
- **Portals and world shifts**: rendering, traversal, physics and streaming all
  portal-aware; authored blend effects between worlds.
- **A living world**: delta saves that store only what changed, and NPC agents
  that keep their schedules while offscreen.
- **Deterministic simulation**: the same content, seeds and input always give
  the same result, verified by recorded replays.
- **Hot-reloadable C game modules**, an ImGui editor with crash-isolated play
  mode, a node graph framework and an extensions interface.

See [docs/design.md](docs/design.md) for the full design and
[docs/getting-started.md](docs/getting-started.md) to build and run it.

## Building

Requires [Zig 0.17.1](https://ziglang.org/download/), used as the build system
and C/C++ toolchain. Third-party libraries are fetched by the build.

```sh
zig build                          # engine, klyto-player, klyto-editor
zig build test                     # every test suite
zig build test -Dfilter=ecs        # suites whose name contains "ecs"
zig build test -Dtest-filter=map   # test cases whose name contains "map"
zig build bench -Doptimize=ReleaseFast
```

Developer scripts:

```sh
tools/test.sh                  # zig build test with the cache on the Linux filesystem
tools/sanitize.sh [suite]      # tests under AddressSanitizer + UBSan (system cc)
tools/check-symbols.sh         # duplicate symbols, public header list
tools/lint-determinism.sh      # no wall-clock reads or unseeded randomness in engine code
tools/test-windows.sh          # WSL: cross-compile tests for Windows, run them natively
```

On WSL with the repository on a Windows drive (`/mnt/c`, `/mnt/b`, ...), keep
Zig's cache on the Linux filesystem, because directory renames fail on
Windows mounts (`tools/test.sh` does this for you):

```sh
zig build test --cache-dir ~/.cache/klytotech-zig
```

The tools also keep that cache (shared by every checkout) and the sanitizer's
per-checkout object caches from filling the disk; see "Build caches" in
`docs/conventions.md`.

Platforms: Windows and Linux first-class, macOS through MoltenVK. Rendering
needs Vulkan 1.3; tests run headless on Mesa's lavapipe and skip GPU cases
when no device is present.

## Layout

| Path | Contents |
| --- | --- |
| `include/kly/` | Public C API, one header per module |
| `engine/<module>/` | Module implementation (`module.zig` lists its sources and tests) |
| `apps/` | `klyto-player`, `klyto-editor`, example generators |
| `examples/jac/` | Example project following the design's user story |
| `shaders/` | Engine shaders (Slang) |
| `tests/` | Test suites (`test_<suite>.c`) and the test harness |
| `third_party/` | Build helpers for fetched dependencies |
| `tools/` | Developer scripts |
| `docs/` | [design](docs/design.md), [architecture](docs/architecture.md), [getting started](docs/getting-started.md), [conventions](docs/conventions.md), [known issues](docs/known-issues.md) |

## License

Klytotech is free software: you can redistribute it and/or modify it under the
terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any later
version (`GPL-3.0-or-later`). See [LICENSE](LICENSE).

**Games are exempt.** The [game linking exception](LINKING-EXCEPTION) lets you
ship games built with Klytotech under any license, closed source included.
Your game's code and content stay yours; the engine itself, including any
changes you make to it, stays under the GPL, so its source must be available
when you distribute it.
