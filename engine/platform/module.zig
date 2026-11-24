//! Platform layer: SDL3 windows, events, Vulkan surface hooks, gamepads and
//! audio device (platform_sdl.c), plus backend-free input actions with
//! per-tick recording and replay (input.c).
pub const name = "platform";
pub const files = [_][]const u8{
    "engine/platform/platform_sdl.c",
    "engine/platform/input.c",
    "engine/platform/input_names.c",
};
pub const tests = [_][]const u8{ "platform", "platform_input" };
