//! Procedural generation: deterministic noise, painterly textures (foliage
//! cards, bark, stone, terrain layer styles) and nature meshes (grass,
//! flowers, bushes, rocks and tree species) with variants and levels of
//! detail.
pub const name = "procgen";
pub const files = [_][]const u8{
    "engine/procgen/procgen_image.c",
    "engine/procgen/procgen_texture.c",
    "engine/procgen/procgen_plant.c",
};
pub const tests = [_][]const u8{"procgen"};
