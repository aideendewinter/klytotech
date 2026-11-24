//! Audio: miniaudio mixer with buses, 3D voices, voice limiting and
//! streaming; the device comes from the platform layer.
pub const name = "audio";
pub const files = [_][]const u8{"engine/audio/audio.c"};
pub const tests = [_][]const u8{"audio"};
