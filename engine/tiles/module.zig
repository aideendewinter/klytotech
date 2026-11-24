//! Tilesets, WFC solver, building tools and zone generators.
pub const name = "tiles";
pub const files = [_][]const u8{
    "engine/tiles/tileset.c",
    "engine/tiles/ktiles.c",
    "engine/tiles/grid.c",
    "engine/tiles/wfc.c",
    "engine/tiles/example.c",
    "engine/tiles/seam.c",
    "engine/tiles/bench.c",
};
pub const tests = [_][]const u8{ "tiles", "wfc" };
