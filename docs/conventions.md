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

## Coordinate conventions

- Right-handed, metres, +Y up, -Z forward, +X right. An entity's forward is
  its -Z axis: `kly_quat_look_rotation` builds rotations whose -Z points
  along forward, and cameras, the player controller and game code turning
  an entity to face its movement all use it.
- glTF assets face +Z and are imported as authored (no rotation is
  applied); place or turn such entities in the scene (a model at identity
  rotation faces +Z of the world).
- Characters from the creator are generated and baked in glTF's frame
  (facing +Z, their left +X), and turned once when they enter the
  animation system: the skeleton's Root joint carries a 180-degree yaw
  (`kly_char_facing`, `include/kly/char_anim.h`) while the inverse binds
  stay those of the +Z bind pose, so the skinned body, clothing, hair,
  accessories and morphs face -Z of their entity. Bones below Root work in
  the character's own frame (+X its left, +Z its front), and
  `kly_char_retarget_clip` maps clips of +Z-facing sources into it.
- A first-person view (a view whose focus entity carries the eye) does not
  draw that entity's skinned body by default, so the camera never looks
  out from inside the head (`runtime_anim.c`, `carries_eye`).
  `kly_runtime_view_set_body` selects, per view, a headless body (the head
  and what rides on it removed) and/or a shadow-only whole body.
- Character skeletons keep identity rest orientations below Root unless a
  character asks for bone-aligned rests (`KlyCharacter.aligned_rest`,
  `KLY_CHAR_REST_BONE_ALIGNED`: +Y along the bone, +Z its front, mirrored
  rolls); the -Z facing through Root is the same in both. Character clips
  (the creator's poses, everything `kly_char_retarget_clip` writes for a
  character skeleton) are keyed in the identity frame and carry
  `KLY_CLIP_IDENTITY_REST`, so they play on either rest and on every body;
  binding converts them where the rig's rests differ.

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
- Windowed tests (names containing `windowed`: the RHI swapchain, the
  runtime's window mode / vsync / foliage density) open real windows, so they
  only run when asked for with `KLY_TEST_WINDOWED=1` (or
  `KLY_TEST_REQUIRE_WINDOW=1`, which also turns their skips into failures, as
  CI does); a plain test run never opens windows on a desktop. Locally:
  `tools/xvfb-test.sh` runs them (platform, rhi, terrain_runtime) on a
  private Xvfb with a window manager when one is installed (openbox,
  fluxbox, evilwm, ... or `KLY_TEST_WM_CMD`; it then sets `KLY_TEST_WM` and
  the full-screen size is asserted), or pass a command:
  `tools/xvfb-test.sh zig-out/tests/test_terrain_runtime windowed`. Prefer
  Xvfb over a desktop display (windows pop up there; WSLg's full screen is
  emulated, see known-issues). On
  Windows run the test executables from a desktop session: processes started
  through WSL interop may land in session 0, which has no visible desktop.
- `tools/test.sh` (zig build test) and `tools/sanitize.sh` (ASan + UBSan, system
  compiler) must both pass before committing.
- Determinism tests compare `kly_ecs_state_hash` or module-specific hashes across
  thread counts and runs.

## Commits

Brief, descriptive subject line in the imperative ("Add zone streaming tiers");
optional body explaining why. No trailers.
