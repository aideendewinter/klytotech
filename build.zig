//! Klytotech build.
//!
//!   zig build                 build the engine library and tools
//!   zig build test            build and run every test suite
//!   zig build test -Dfilter=ecs   run suites whose name contains "ecs"
//!   zig build test -Dtest-filter=map   run test cases whose name contains "map"
//!   zig build bench           run the micro-benchmarks (ReleaseFast recommended)
//!
//! Engine sources are listed per module below; adding a file means adding it
//! here. Every C file is compiled with the same determinism flags.
const std = @import("std");

const c_flags_common = [_][]const u8{
    "-std=c17",
    "-Wall",
    "-Wextra",
    "-Wshadow",
    "-Wno-unused-parameter",
    "-Wno-missing-field-initializers",
    "-Wstrict-prototypes",
    "-Wvla",
    // Determinism: no FMA contraction, no fast-math (docs/determinism.md).
    "-ffp-contract=off",
    "-fno-fast-math",
    "-fno-strict-aliasing",
    "-D_DEFAULT_SOURCE",
    "-D_GNU_SOURCE",
};

/// Engine modules in dependency order. Each module's sources live in
/// engine/<name>/ and its public headers in include/kly/.
const Module = struct { name: []const u8, files: []const []const u8 };

const engine_modules = [_]Module{
    .{ .name = "core", .files = &.{
        "engine/core/mem.c",
        "engine/core/thread.c",
        "engine/core/log.c",
        "engine/core/rng.c",
        "engine/core/math.c",
        "engine/core/fs.c",
        "engine/core/job.c",
        "engine/core/reflect.c",
        "engine/core/kdl.c",
        "engine/core/serial.c",
    } },
    .{ .name = "ecs", .files = &.{
        "engine/ecs/ecs.c",
        "engine/ecs/ecs_cmd.c",
        "engine/ecs/ecs_query.c",
        "engine/ecs/ecs_system.c",
    } },
};

/// Test suites: tests/test_<name>.c, each built into its own executable.
const test_suites = [_][]const u8{
    "core",
    "reflect",
    "ecs",
    "serial",
};

pub fn build(b: *std.Build) void {
    const target = b.standardTargetOptions(.{});
    const optimize = b.standardOptimizeOption(.{});
    const werror = b.option(bool, "werror", "Treat warnings as errors (default: true)") orelse true;
    const filter = b.option([]const u8, "filter", "Only run test suites whose name contains this");
    const test_filter = b.option([]const u8, "test-filter", "Only run test cases whose name contains this");

    var flags: std.ArrayList([]const u8) = .empty;
    flags.appendSlice(b.allocator, &c_flags_common) catch @panic("OOM");
    if (werror) flags.append(b.allocator, "-Werror") catch @panic("OOM");
    const cflags = flags.items;

    // ---- engine library ----
    const engine_mod = b.createModule(.{ .target = target, .optimize = optimize, .link_libc = true });
    engine_mod.addIncludePath(b.path("include"));
    engine_mod.addIncludePath(b.path("engine"));
    for (engine_modules) |m| engine_mod.addCSourceFiles(.{ .files = m.files, .flags = cflags });
    if (target.result.os.tag == .windows) {
        engine_mod.linkSystemLibrary("bcrypt", .{});
    } else {
        engine_mod.linkSystemLibrary("pthread", .{});
        engine_mod.linkSystemLibrary("m", .{});
    }
    const engine = b.addLibrary(.{ .name = "klytotech", .root_module = engine_mod });
    b.installArtifact(engine);

    // ---- tests ----
    const test_step = b.step("test", "Run all test suites");
    for (test_suites) |suite| {
        if (filter) |f| if (std.mem.indexOf(u8, suite, f) == null) continue;
        const mod = b.createModule(.{ .target = target, .optimize = optimize, .link_libc = true });
        mod.addIncludePath(b.path("include"));
        mod.addIncludePath(b.path("engine"));
        mod.addIncludePath(b.path("tests"));
        mod.addCSourceFiles(.{
            .files = &.{ b.fmt("tests/test_{s}.c", .{suite}), "tests/test_main.c" },
            .flags = cflags,
        });
        mod.linkLibrary(engine);
        const exe = b.addExecutable(.{ .name = b.fmt("test_{s}", .{suite}), .root_module = mod });
        const install = b.addInstallArtifact(exe, .{ .dest_dir = .{ .override = .{ .custom = "tests" } } });
        const run = b.addRunArtifact(exe);
        run.step.dependOn(&install.step);
        if (test_filter) |tf| run.addArg(tf);
        test_step.dependOn(&run.step);
    }
}
