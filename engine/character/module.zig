//! Character creator core: procedural base mesh and skeleton, body/face
//! parameters as morph targets, modular anatomy (gated), skin, hair,
//! accessories, clothing fitting and the bake to a skinned mesh.
pub const name = "character";
pub const files = [_][]const u8{
    "engine/character/char_math.c",
    "engine/character/char_params.c",
    "engine/character/char_color.c",
    "engine/character/char_body.c",
    "engine/character/char_mesh.c",
    "engine/character/char_cage.c",
    "engine/character/char_template.c",
    "engine/character/char_targets.c",
    "engine/character/char_expr.c",
    "engine/character/char_base.c",
    "engine/character/char_bake.c",
    "engine/character/char_parts.c",
    "engine/character/char_attach.c",
    "engine/character/char_hair.c",
    "engine/character/char_locks.c",
    "engine/character/char_sculpt.c",
    "engine/character/char_hairfield.c",
    "engine/character/char_beard.c",
    "engine/character/char_correct.c",
    "engine/character/char_skin.c",
    "engine/character/char_paint.c",
    "engine/character/char_cloth.c",
    "engine/character/char_file.c",
    "engine/character/char_anim.c",
    "engine/character/char_random.c",
    "engine/character/char_proxy.c",
    "engine/character/char_materials.c",
};
pub const tests = [_][]const u8{ "character", "character_render", "character_anim" };
