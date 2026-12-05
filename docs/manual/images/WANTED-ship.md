# Wanted shots: ship (Out of the Forge)

Shots the ship/ pages need that are not captured yet. Each is framed in `examples/jac`.

## ship-play-profiler
- Used by: ship/performance.
- Shows: the editor's **Play** panel during a running play session. It shows the profiler line (`tick N  X ms/tick  E entities  frame F ms  frames N`) and the tick-time plot (`tick ms`) under it, anchor `play.profiler` in `engine/editor/ed_play.c`.
- Panels: Viewport, Outliner, Inspector, Play (default layout with the Play panel visible; crop or frame so the Play panel is legible).
- World/zone: Main, active zone x+0000.y+0000.z+0000 (the Entrance Hall); default editor camera.
- UI state: play started with `play.start` (F5) and left running for at least two seconds, so the plot has 120 samples. The project's game module (`jac_game`) built by play mode. Nothing selected, so the "Live: KlyTransform" block is absent.
- Captured: docs_ship.c shot_play_profiler
