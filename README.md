# Klytotech

A 3D game engine in C, built around zones in a world rather than scenes.
The editor runs the same runtime as the game.

## Building

Requires [Zig 0.17.1](https://ziglang.org/download/) (used as the build system
and C/C++ toolchain).

```sh
zig build                      # engine library
zig build test                 # all test suites
zig build test -Dfilter=core   # suites whose name contains "core"
zig build test -Dtest-filter=map   # test cases whose name contains "map"
tools/sanitize.sh              # tests under AddressSanitizer + UBSan (system cc)
tools/test-windows.sh          # WSL: cross-compile tests for Windows, run them natively
tools/lint-determinism.sh      # no wall-clock reads or unseeded randomness in engine code
```

On WSL with the repository on a Windows drive (`/mnt/c`, `/mnt/b`, ...), keep
Zig's cache on the Linux filesystem, because directory renames fail on
Windows mounts:

```sh
zig build test --cache-dir ~/.cache/klytotech-zig
```

## Layout

| Path | Contents |
| --- | --- |
| `include/kly/` | Public C API, one header per module |
| `engine/<module>/` | Module implementation |
| `tests/` | Test suites (`test_<suite>.c`) and the test harness |
| `tools/` | Developer scripts |
| `docs/` | `design.md` (specification), `conventions.md` (how the code is written) |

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
