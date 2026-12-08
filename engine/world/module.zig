//! Worlds, zones, the neighbour graph and project files.
pub const name = "world";
pub const files = [_][]const u8{
    "engine/world/world.c",
    "engine/world/world_files.c",
    "engine/world/world_graph.c",
    "engine/world/world_id.c",
    "engine/world/world_space.c",
    "engine/world/world_zone_file.c",
    "engine/world/world_prefab.c",
};
pub const tests = [_][]const u8{ "world", "project" };
