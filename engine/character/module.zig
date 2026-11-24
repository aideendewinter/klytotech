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
};
pub const tests = [_][]const u8{"character"};
