//! Text: FreeType + HarfBuzz font backend for kgui (fallback chains, bidi,
//! shaping) with multi-channel signed distance field glyph atlases.
pub const name = "text";
pub const files = [_][]const u8{
    "engine/text/text.c",
    "engine/text/shape.c",
    "engine/text/msdf.c",
    "engine/text/atlas.c",
};
pub const uses = [_][]const u8{ "text", "ui_font" };
pub const tests = [_][]const u8{"text"};
pub const test_uses = [_][]const u8{ "test_fonts", "text_includes" };
