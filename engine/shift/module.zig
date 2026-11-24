//! World shifts: the shift state machine, .kfx blend effects and blend rendering.
pub const name = "shift";
pub const files = [_][]const u8{
    "engine/shift/shift.c",
    "engine/shift/shift_fx.c",
    "engine/shift/shift_render.c",
};
pub const tests = [_][]const u8{ "shift", "shift_render" };
