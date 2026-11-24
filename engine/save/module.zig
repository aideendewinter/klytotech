//! Save games: save profiles, zone deltas, global entities, .ksave files.
pub const name = "save";
pub const files = [_][]const u8{
    "engine/save/save.c",
    "engine/save/save_file.c",
    "engine/save/save_record.c",
};
pub const tests = [_][]const u8{"save"};
