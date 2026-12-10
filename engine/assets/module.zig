//! Asset database (sidecars, stable GUIDs, moves, hot reload), importers
//! (glTF, images, KTX2, audio), background cooking and cooked formats.
pub const name = "assets";
pub const files = [_][]const u8{
    "engine/assets/asset_db.c",
    "engine/assets/cooked.c",
    "engine/assets/builtin.c",
    "engine/assets/cook_model.c",
    "engine/assets/cook_image.c",
    "engine/assets/cook_audio.c",
    "engine/assets/portal.c",
    "engine/assets/ktx2.c",
    "engine/assets/json_kdl.c",
};
pub const tests = [_][]const u8{ "assets", "assets_import", "builtin_shapes" };
