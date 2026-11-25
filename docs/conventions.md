# Engineering conventions

How code in this repository is organised and written. `docs/design.md` is
the specification; this file is about the code.

## Layout

| Path | Contents |
| --- | --- |
| `include/kly/<module>.h` | Public C API. One header per module, documented at the top. |
| `engine/<module>/` | Implementation. `module.zig` lists sources and test suites. |
| `engine/<module>/*_internal.h` | Private structures shared by that module's `.c` files only. |
| `tests/test_<suite>.c` | Test suites, one executable each. |
| `third_party/` | Vendored dependencies we patch or wrap (fetched ones go in `build.zig.zon`). |
| `tools/` | Developer scripts. |

Adding a module: create `engine/<name>/module.zig` (see `engine/ecs/module.zig`)
and add one `@import` line to the `modules` tuple in `build.zig`.

Module dependency order (a module may only include headers of modules to its left):

`core → ecs → graph → world → stream / tiles / terrain / save / agents / settings → physics → platform / assets / audio → rhi → render → anim → character / portal / shift → camera → timeline → ui → text → module / charui → shadergraph → runtime → editor`

(`graph` depends on core only, so animation can compile its `animation` graph type; `shadergraph` sits after `module`, whose process runner starts slangc.)

## C style

- C17, compiled with `-Wall -Wextra -Wshadow -Werror`. No VLAs, no GNU extensions
  in headers (`typeof`, statement expressions). `_Thread_local` and `_Atomic` are fine.
- Public names: `kly_<module>_<verb>` for functions, `Kly<Name>` for types,
  `KLY_<NAME>` for macros and enum constants. Internal (file-static) names are
  unprefixed; cross-file internals inside a module use `<module>_` (e.g. `ecs_record`).
- Four-space indent, 100–110 columns, `.clang-format` at the root.
- Allocate through `kly_alloc` / `kly_free` (tests check for leaks per test).
  Use `KlyArena` for per-frame or per-load scratch.
- Containers: `KlyVec(T)` (declare a typedef when a vector type crosses
  function boundaries: anonymous struct types are not compatible), `KlyMap`
  (u64 → u64, insertion-ordered).
- Errors: return `bool` / NULL and log with `kly_log_*`; reserve `kly_panic` for
  broken invariants. `KLY_CHECK` stays on in release builds, `KLY_ASSERT` doesn't.
- Comments explain *why*. Every public header starts with a short block on what
  the module is for and its key rules.

## Determinism (non-negotiable for simulation code)

- Never read the wall clock (`kly_time_ns`) to make a simulation decision.
- Never iterate anything keyed by pointer value. `KlyMap` iterates in insertion
  order; sort before iterating anything else.
- Parallel work merges results by index, never in completion order.
- Randomness only through `KlyRng` seeded from the world seed and stable IDs
  (`kly_rng_stream_from(seed, name)`). Never `rand()`.
- Seeds and file names derive from `kly_hash_*`, whose output must never change.

## Tests

- Every module ships with a suite. Test pure logic exhaustively; GPU code runs
  headless on lavapipe (`VK_ICD_FILENAMES` / Mesa's llvmpipe) when available
  and skips cleanly otherwise.
- Windowed swapchain tests need a display and skip without one (or with
  `KLY_HEADLESS=1`). CI runs them on Xvfb; locally:
  `xvfb-run -a tools/test.sh -Dfilter=rhi -Dtest-filter=windowed`.
- `tools/test.sh` (zig build test) and `tools/sanitize.sh` (ASan + UBSan, system
  compiler) must both pass before committing.
- Determinism tests compare `kly_ecs_state_hash` or module-specific hashes across
  thread counts and runs.

## Commits

Brief, descriptive subject line in the imperative ("Add zone streaming tiers");
optional body explaining why. No trailers.
