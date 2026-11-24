//! Runtime: every engine module tied into a running game (fixed-timestep
//! loop, streaming loader, saves, physics worlds, rendering, determinism
//! harness) and the klyto-player command line.
pub const name = "runtime";
pub const files = [_][]const u8{
    "engine/runtime/runtime.c",
    "engine/runtime/runtime_loader.c",
    "engine/runtime/runtime_save.c",
    "engine/runtime/runtime_hash.c",
    "engine/runtime/runtime_replay.c",
    "engine/runtime/runtime_frame.c",
    "engine/runtime/runtime_render.c",
    "engine/runtime/runtime_cli.c",
};
pub const tests = [_][]const u8{ "runtime", "runtime_world", "runtime_portal", "runtime_example" };
