//! The embeddable character creator: a kgui screen generated from the
//! character parameter metadata, with a live preview driven through the
//! animation system.
pub const name = "charui";
pub const files = [_][]const u8{
    "engine/charui/char_creator.c",
};
pub const tests = [_][]const u8{"char_creator"};
