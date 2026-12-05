//! Water and wind: the wind field, the ocean's waves on a tide-driven sea
//! level, water volumes, buoyancy, and the water surface's rendering.
pub const name = "water";
pub const files = [_][]const u8{
    "engine/water/water_sim.c",
    "engine/water/water_buoyancy.c",
    "engine/water/water_render.c",
};
pub const tests = [_][]const u8{ "water", "water_render", "water_runtime" };
