# Wanted shots: ship (Out of the Forge)

Shots the ship/ pages need that are not captured yet. Each is framed in `examples/jac`.

## ship-play-profiler
- Used by: ship/performance.
- Shows: the editor's **Play** panel during a running play session. It shows the profiler line (`tick N  X ms/tick  E entities  frame F ms  frames N`) and the tick-time plot (`tick ms`) under it, anchor `play.profiler` in `engine/editor/ed_play.c`.
- Panels: Viewport, Outliner, Inspector, Play (default layout with the Play panel visible; crop or frame so the Play panel is legible).
- World/zone: Main, active zone x+0000.y+0000.z+0000 (the Entrance Hall); default editor camera.
- UI state: play started with `play.start` (F5) and left running for at least two seconds, so the plot has 120 samples. The project's game module (`jac_game`) built by play mode. Nothing selected, so the "Live: KlyTransform" block is absent.
- Captured: docs_ship.c shot_play_profiler

## ship-build-game
- Used by: ship/package.
- Shows: the Build Game panel (File > Build Game...) after a successful release build of the example for this system: Target Linux x86_64, Configuration Release, the output folder, Zip off; Build, Open Output Folder and Run; the full progress bar, the "Built ..." line and the build log.
- Panels: the default layout with Build Game open (command `file.build_game`), docked on the right.
- World/zone: Main, x+0000.y+0000.z+0000; nothing selected.
- UI state: `kly_editor_set_game_build_settings` (host target, KLY_BUILD_RELEASE, output in a scratch folder), `kly_editor_build_game`, frames until `kly_editor_game_build_wait` returns.
- Needs: `zig build install` first (zig-out/bin/klyto-player and zig-out/share/klytotech/licenses; or KLY_PLAYERS_DIR / KLY_LICENSES_DIR) and ZIG (set by `zig build screenshots`). The build's child process is klyto-screenshots again, caught by a constructor in docs_ship.c. Without them the panel is captured before a build. The log and the output field show paths: run with a neutral TMPDIR (e.g. `TMPDIR=/tmp/kly-shots`); the compiler appears as `<example>-toolchain/zig`.
- Captured: docs_ship.c shot_build_game
