//! Zone-native terrain: heightfield tiles per zone column (.kterr), brushes
//! with undo, heightfield physics, chunked-LOD meshes with a splat shader,
//! foliage scattering stored per zone, and HLOD contributions.
pub const name = "terrain";
pub const files = [_][]const u8{
    "engine/terrain/terrain.c",
    "engine/terrain/terrain_file.c",
    "engine/terrain/terrain_brush.c",
    "engine/terrain/terrain_physics.c",
    "engine/terrain/terrain_foliage.c",
    "engine/terrain/terrain_mesh.c",
    "engine/terrain/terrain_offset.c",
    "engine/terrain/terrain_render.c",
};
pub const tests = [_][]const u8{ "terrain", "terrain_render", "terrain_runtime" };
