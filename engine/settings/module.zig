//! Settings registry: typed settings, presets, capabilities, settings.user.
pub const name = "settings";
pub const files = [_][]const u8{
    "engine/settings/settings.c",
    "engine/settings/settings_defaults.c",
};
pub const tests = [_][]const u8{"settings"};
