//! Runtime: every engine module tied into a running game (fixed-timestep
//! loop, streaming loader, saves, physics worlds, rendering, determinism
//! harness) and the klyto-player command line.
pub const name = "runtime";
pub const files = [_][]const u8{
    "engine/runtime/runtime.c",
    "engine/runtime/runtime_loader.c",
    "engine/runtime/runtime_physics.c",
    "engine/runtime/runtime_modules.c",
    "engine/runtime/runtime_scripts.c",
    "engine/runtime/runtime_ui.c",
    "engine/runtime/runtime_save.c",
    "engine/runtime/runtime_hash.c",
    "engine/runtime/runtime_replay.c",
    "engine/runtime/runtime_frame.c",
    "engine/runtime/runtime_render.c",
    "engine/runtime/runtime_anim.c",
    "engine/runtime/runtime_movers.c",
    "engine/runtime/runtime_shaders.c",
    "engine/runtime/runtime_char.c",
    "engine/runtime/runtime_cine.c",
    "engine/runtime/runtime_cli.c",
    "engine/runtime/runtime_water.c",
    "engine/runtime/runtime_sound.c",
    "engine/runtime/runtime_slots.c",
    "engine/runtime/runtime_rebind.c",
};
pub const tests = [_][]const u8{ "runtime", "script", "runtime_world", "runtime_portal", "runtime_physics", "runtime_ui", "runtime_example", "runtime_char", "story", "script_io", "script_queries", "input_rebind", "runtime_shapes" };
// The UI suite shapes real text with an OFL font fetched at build time.
pub const test_uses = [_][]const u8{"test_fonts"};
