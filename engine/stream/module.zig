//! Zone streaming and HLOD residency.
pub const name = "stream";
pub const files = [_][]const u8{
    "engine/stream/stream.c",
    "engine/stream/stream_desired.c",
    "engine/stream/stream_hlod.c",
    "engine/stream/stream_sched.c",
};
pub const tests = [_][]const u8{"stream"};
