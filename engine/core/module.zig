//! Core runtime: memory, containers, threads, jobs, rng, math, fs,
//! reflection, KDL text format and serialization.
pub const name = "core";
pub const files = [_][]const u8{
    "engine/core/mem.c",
    "engine/core/thread.c",
    "engine/core/log.c",
    "engine/core/rng.c",
    "engine/core/math.c",
    "engine/core/detmath.c",
    "engine/core/fs.c",
    "engine/core/job.c",
    "engine/core/reflect.c",
    "engine/core/kdl.c",
    "engine/core/serial.c",
    "engine/core/version.c",
};
pub const tests = [_][]const u8{ "core", "reflect", "serial", "headers" };
