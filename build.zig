//! Klytotech build.
//!
//!   zig build                          build the engine library
//!   zig build test                     build and run every test suite
//!   zig build test -Dfilter=ecs        suites whose name contains "ecs"
//!   zig build test -Dtest-filter=map   test cases whose name contains "map"
//!   zig build -Doptimize=ReleaseFast   optimised build
//!
//! Each engine module lists its sources and test suites in
//! engine/<module>/module.zig and is added to `modules` below.
const std = @import("std");
const third_party = @import("third_party/deps.zig");

const modules = .{
    @import("engine/core/module.zig"),
    @import("engine/ecs/module.zig"),
    @import("engine/platform/module.zig"),
    @import("engine/assets/module.zig"),
    @import("engine/audio/module.zig"),
};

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

    // ---- third-party libraries (third_party/deps.zig) ----
    const deps = third_party.add(b, target, optimize);
    // Installs the prebuilt third-party archives; tools/sanitize.sh links
    // them into its system-compiler builds.
    const tp_step = b.step("third-party", "Install third-party static libraries");
    tp_step.dependOn(&b.addInstallArtifact(deps.sdl, .{}).step);
    tp_step.dependOn(&b.addInstallArtifact(deps.third_party, .{}).step);

    // ---- engine library ----
    const engine_mod = b.createModule(.{ .target = target, .optimize = optimize, .link_libc = true });
    engine_mod.addIncludePath(b.path("include"));
    engine_mod.addIncludePath(b.path("engine"));
    inline for (modules) |m| engine_mod.addCSourceFiles(.{ .files = &m.files, .flags = cflags });
    deps.use(engine_mod);
    if (target.result.os.tag == .windows) {
        engine_mod.linkSystemLibrary("bcrypt", .{});
    } else {
        engine_mod.linkSystemLibrary("pthread", .{});
        engine_mod.linkSystemLibrary("m", .{});
        engine_mod.linkSystemLibrary("dl", .{});
    }
    const engine = b.addLibrary(.{ .name = "klytotech", .root_module = engine_mod });
    b.installArtifact(engine);

    // ---- benchmarks: bench/bench_<name>.c ----
    const bench_step = b.step("bench", "Run benchmarks (use -Doptimize=ReleaseFast)");
    inline for (.{"ecs"}) |name| {
        const mod = b.createModule(.{ .target = target, .optimize = optimize, .link_libc = true });
        mod.addIncludePath(b.path("include"));
        mod.addCSourceFiles(.{ .files = &.{"bench/bench_" ++ name ++ ".c"}, .flags = cflags });
        mod.linkLibrary(engine);
        deps.use(mod);
        const exe = b.addExecutable(.{ .name = "bench_" ++ name, .root_module = mod });
        bench_step.dependOn(&b.addRunArtifact(exe).step);
    }

    // ---- tests: tests/test_<suite>.c, one executable per suite ----
    const test_step = b.step("test", "Run all test suites");
    const test_bins_step = b.step("test-bins", "Build test suites without running them");
    inline for (modules) |m| {
        for (m.tests) |suite| {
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
            deps.use(mod);
            const exe = b.addExecutable(.{ .name = b.fmt("test_{s}", .{suite}), .root_module = mod });
            const install = b.addInstallArtifact(exe, .{ .dest_dir = .{ .override = .{ .custom = "tests" } } });
            test_bins_step.dependOn(&install.step);
            const run = b.addRunArtifact(exe);
            run.step.dependOn(&install.step);
            if (test_filter) |tf| run.addArg(tf);
            test_step.dependOn(&run.step);
        }
    }
}
