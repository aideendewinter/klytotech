//! Klytotech build.
//!
//!   zig build                          build the engine library
//!   zig build test                     build and run every test suite
//!   zig build test -Dfilter=ecs        suites whose name contains "ecs"
//!   zig build test -Dtest-filter=map   test cases whose name contains "map"
//!   zig build test -Dsuites=ecs,world  exactly these suites (tools/test.sh --changed)
//!   zig build -Doptimize=ReleaseFast   optimised build
//!   zig build charbase                 generate the character base files
//!
//! Each engine module lists its sources and test suites in
//! engine/<module>/module.zig and is added to `modules` below. Optional
//! module declarations: `cxx_files` (C++ sources), `uses` (third-party
//! libraries and generated sources, see build_deps.zig) and `test_uses`
//! (extra inputs of the module's test suites, also in build_deps.zig).
//!
//! The editor is a separate library (`editor_module`) on top of the engine,
//! so game binaries never link editor-only code (see `editor_apps`).
const std = @import("std");
const jolt_build = @import("third_party/jolt/build_jolt.zig");
const deps = @import("build_deps.zig");
const media_build = @import("third_party/deps.zig");

const modules = .{
    @import("engine/core/module.zig"),
    @import("engine/procgen/module.zig"),
    @import("engine/ecs/module.zig"),
    @import("engine/world/module.zig"),
    @import("engine/stream/module.zig"),
    @import("engine/save/module.zig"),
    @import("engine/agents/module.zig"),
    @import("engine/settings/module.zig"),
    @import("engine/module/module.zig"),
    @import("engine/graph/module.zig"),
    @import("engine/ui/module.zig"),
    @import("engine/text/module.zig"),
    @import("engine/charui/module.zig"),
    @import("engine/tiles/module.zig"),
    @import("engine/physics/module.zig"),
    @import("engine/rhi/module.zig"),
    @import("engine/render/module.zig"),
    @import("engine/anim/module.zig"),
    @import("engine/camera/module.zig"),
    @import("engine/timeline/module.zig"),
    @import("engine/platform/module.zig"),
    @import("engine/assets/module.zig"),
    @import("engine/audio/module.zig"),
    @import("engine/portal/module.zig"),
    @import("engine/shift/module.zig"),
    @import("engine/terrain/module.zig"),
    @import("engine/character/module.zig"),
    @import("engine/shadergraph/module.zig"),
    @import("engine/runtime/module.zig"),
    @import("engine/gamebuild/module.zig"),
};

/// Executables: name and sources (main first), linked with the engine and installed.
const apps = .{
    .{ "klyto-player", .{"apps/player/main.c"} },
    .{ "klyto-build", .{"apps/gamebuild/main.c"} },
    .{ "klyto-example-jac", .{ "apps/example-jac/main.c", "examples/jac/gen_jac.c" } },
};

/// Editor-only systems and Dear ImGui panels: library klytotech_editor.
const editor_module = @import("engine/editor/module.zig");

/// Executables that link the editor library as well.
const editor_apps = .{
    .{ "klyto-editor", .{"apps/editor/main.c"} },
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
    const suites = b.option([]const u8, "suites", "Only these test suites (comma-separated names)");
    // Jolt at -O0 makes even small test scenes slow; it is third-party code
    // built with fixed determinism flags, so default it to ReleaseFast.
    const jolt_optimize = b.option(std.builtin.OptimizeMode, "jolt-optimize", "Optimisation mode for Jolt (default: fast)") orelse .fast;
    // The other third-party libraries (SDL3, cgltf/stb/miniaudio, volk,
    // meshoptimizer, Dear ImGui; the text stack is always optimised) aren't
    // what we debug either: optimised they make Debug tests faster, and one
    // build of them serves every -Doptimize mode and tools/sanitize.sh.
    const deps_optimize = b.option(std.builtin.OptimizeMode, "deps-optimize", "Optimisation mode for SDL3, media, Vulkan loader, meshoptimizer and ImGui (default: fast)") orelse .fast;

    var flags: std.ArrayList([]const u8) = .empty;
    flags.appendSlice(b.allocator, &c_flags_common) catch @panic("OOM");
    if (werror) flags.append(b.allocator, "-Werror") catch @panic("OOM");
    const cflags = flags.items;

    // ---- engine library (SDL3 and media libraries: third_party/deps.zig) ----
    var third_party = deps.ThirdParty.init(b, target, deps_optimize);
    const opts = EngineOptions{ .optimize = optimize, .deps_optimize = deps_optimize, .jolt_optimize = jolt_optimize, .cflags = cflags, .werror = werror };
    const eng = addEngine(b, target, opts, &third_party);
    const media = eng.media;
    const engine = eng.lib;
    // Installs the prebuilt archives; tools/sanitize.sh links them into its
    // system-compiler builds.
    const tp_step = b.step("third-party", "Install SDL3 and media static libraries");
    tp_step.dependOn(&b.addInstallArtifact(media.sdl, .{}).step);
    tp_step.dependOn(&b.addInstallArtifact(media.third_party, .{}).step);
    b.installArtifact(engine);
    // The licences a game build ships (kly/gamebuild.h): the engine's and the
    // third-party libraries' linked into klyto-player.
    const licenses = addLicenses(b);
    b.installDirectory(.{ .source_dir = licenses, .install_dir = .prefix, .install_subdir = "share/klytotech/licenses" });
    // Public headers, for game modules built outside this build (the runtime
    // and the editor's play mode look in <prefix>/include).
    b.installDirectory(.{ .source_dir = b.path("include/kly"), .install_dir = .header, .install_subdir = "kly" });

    // ---- editor library ----
    const editor_mod = b.createModule(.{ .target = target, .optimize = optimize, .link_libc = true });
    editor_mod.addIncludePath(b.path("include"));
    editor_mod.addIncludePath(b.path("engine"));
    editor_mod.addCSourceFiles(.{ .files = &editor_module.files, .flags = cflags });
    for (editor_module.uses) |dep| third_party.use(editor_mod, dep);
    third_party.addSanitizePrep();
    editor_mod.linkLibrary(engine);
    media.use(editor_mod);
    const editor = b.addLibrary(.{ .name = "klytotech_editor", .root_module = editor_mod });
    b.installArtifact(editor);

    // Example editor extension: a shared library that links nothing from the
    // engine (it reaches the editor through the API table it is handed).
    var ext_installs: std.ArrayList(*std.Build.Step) = .empty;
    for (editor_module.extensions) |ext| {
        const mod = b.createModule(.{ .target = target, .optimize = optimize, .link_libc = true });
        mod.addIncludePath(b.path("include"));
        mod.addCSourceFiles(.{ .files = ext.files, .flags = cflags });
        const lib = b.addLibrary(.{ .name = ext.name, .linkage = .dynamic, .root_module = mod });
        const inst = b.addInstallArtifact(lib, .{ .dest_dir = .{ .override = .{ .custom = "extensions" } } });
        b.getInstallStep().dependOn(&inst.step);
        ext_installs.append(b.allocator, &inst.step) catch @panic("OOM");
    }

    // ---- editor apps ----
    inline for (editor_apps) |app| {
        const mod = b.createModule(.{ .target = target, .optimize = optimize, .link_libc = true });
        mod.addIncludePath(b.path("include"));
        mod.addCSourceFiles(.{ .files = &app[1], .flags = cflags });
        mod.linkLibrary(editor);
        mod.linkLibrary(engine);
        media.use(mod);
        b.installArtifact(b.addExecutable(.{ .name = app[0], .root_module = mod }));
    }

    // ---- README screenshots: rendered offscreen into docs/images ----
    const shots_step = b.step("screenshots", "Render the README screenshots into docs/images (tools/screenshots.sh also recompresses them)");
    {
        const mod = b.createModule(.{ .target = target, .optimize = optimize, .link_libc = true });
        mod.addIncludePath(b.path("include"));
        mod.addIncludePath(b.path("engine")); // the editor's viewport camera
        mod.addCSourceFiles(.{ .files = &.{"apps/screenshots/main.c"}, .flags = cflags });
        mod.linkLibrary(editor);
        mod.linkLibrary(engine);
        media.use(mod);
        const exe = b.addExecutable(.{ .name = "klyto-screenshots", .root_module = mod });
        const run = b.addRunArtifact(exe);
        run.setCwd(b.path("."));
        run.addArg(b.option([]const u8, "shots-dir", "Where `zig build screenshots` writes (default: docs/images)") orelse "docs/images");
        if (b.option([]const u8, "shot", "Only this screenshot (`zig build screenshots`)")) |only| run.addArgs(&.{ "--only", only });
        if (b.option([]const u8, "shot-look", "Render one view instead: \"WORLD CELL_X EX EY EZ AX AY AZ\" (`zig build screenshots`)")) |v| run.addArgs(&.{ "--look", v });
        if (deps.slangc(b)) |sc| run.addPrefixedFileArg("--slangc=", sc);
        run.has_side_effects = true;
        shots_step.dependOn(&run.step);
    }

    // ---- benchmarks: bench/bench_<name>.c ----
    const bench_step = b.step("bench", "Run benchmarks (use -Doptimize=ReleaseFast)");
    inline for (.{"ecs"}) |name| {
        const mod = b.createModule(.{ .target = target, .optimize = optimize, .link_libc = true });
        mod.addIncludePath(b.path("include"));
        mod.addCSourceFiles(.{ .files = &.{"bench/bench_" ++ name ++ ".c"}, .flags = cflags });
        mod.linkLibrary(engine);
        media.use(mod);
        const exe = b.addExecutable(.{ .name = "bench_" ++ name, .root_module = mod });
        bench_step.dependOn(&b.addRunArtifact(exe).step);
    }

    // ---- apps: apps/<name>/main.c ----
    var host_player: ?*std.Build.Step.Compile = null;
    inline for (apps) |app| {
        const mod = b.createModule(.{ .target = target, .optimize = optimize, .link_libc = true });
        mod.addIncludePath(b.path("include"));
        mod.addCSourceFiles(.{ .files = &app[1], .flags = cflags });
        mod.linkLibrary(engine);
        media.use(mod);
        const exe = b.addExecutable(.{ .name = app[0], .root_module = mod });
        b.installArtifact(exe);
        if (comptime std.mem.eql(u8, app[0], "klyto-example-jac")) addExampleAssets(b, exe);
        if (comptime std.mem.eql(u8, app[0], "klyto-player")) host_player = exe;
    }

    // ---- players for game builds: <prefix>/players/<target>/klyto-player[.exe] ----
    // What an installed editor builds games with (kly/gamebuild.h): one
    // prebuilt player per target, cross-compiled from any host.
    const players_step = b.step("players", "Build klyto-player for every game target into <prefix>/players/<target>/ (-Dplayer-optimize)");
    const player_optimize = b.option(std.builtin.OptimizeMode, "player-optimize", "Optimisation mode of `zig build players` (default: fast)") orelse .fast;
    // Game build tests (suites in game_build_suites) get a player for every
    // target in one folder, the host's and a cross-compiled one, built in
    // the tests' mode (--players=DIR; KLY_PLAYERS_DIR).
    const test_players = b.addWriteFiles();
    inline for (game_targets) |gt| {
        const t = gameTarget(b, gt[1]);
        {
            var tp = deps.ThirdParty.init(b, t, deps_optimize);
            const po = EngineOptions{ .optimize = player_optimize, .deps_optimize = deps_optimize, .jolt_optimize = jolt_optimize, .cflags = cflags, .werror = werror };
            const exe = addPlayer(b, t, po, addEngine(b, t, po, &tp));
            players_step.dependOn(&b.addInstallArtifact(exe, .{ .dest_dir = .{ .override = .{ .custom = "players/" ++ gt[0] } } }).step);
        }
        const exe_name = "klyto-player" ++ (if (gt[1] == .windows) ".exe" else "");
        if (target.result.os.tag == gt[1] and target.result.cpu.arch == .x86_64) {
            _ = test_players.addCopyFile(host_player.?.getEmittedBin(), gt[0] ++ "/" ++ exe_name);
        } else {
            var tp = deps.ThirdParty.init(b, t, deps_optimize);
            const exe = addPlayer(b, t, opts, addEngine(b, t, opts, &tp));
            _ = test_players.addCopyFile(exe.getEmittedBin(), gt[0] ++ "/" ++ exe_name);
        }
    }

    // ---- generated character base: files written at build time, never committed ----
    const charbase_step = b.step("charbase", "Generate the character base files into <prefix>/share/klytotech/character");
    const charbase_dir = blk: {
        const mod = b.createModule(.{ .target = target, .optimize = optimize, .link_libc = true });
        mod.addIncludePath(b.path("include"));
        mod.addCSourceFiles(.{ .files = &.{"apps/charbase/main.c"}, .flags = cflags });
        mod.linkLibrary(engine);
        media.use(mod);
        const exe = b.addExecutable(.{ .name = "klyto-charbase", .root_module = mod });
        b.installArtifact(exe);
        const run = b.addRunArtifact(exe);
        const dir = run.addOutputDirectoryArg("character");
        const inst = b.addInstallDirectory(.{ .source_dir = dir, .install_dir = .prefix, .install_subdir = "share/klytotech/character" });
        charbase_step.dependOn(&inst.step);
        break :blk dir;
    };

    // ---- tests: tests/test_<suite>.c, one executable per suite ----
    const test_step = b.step("test", "Run all test suites");
    const test_bins_step = b.step("test-bins", "Build test suites without running them");
    inline for (modules ++ .{editor_module}) |m| {
        const is_editor = @hasDecl(m, "extensions");
        for (m.tests) |suite| {
            if (filter) |f| if (std.mem.indexOf(u8, suite, f) == null) continue;
            if (suites) |list| if (!listed(list, suite)) continue;
            const mod = b.createModule(.{ .target = target, .optimize = optimize, .link_libc = true });
            mod.addIncludePath(b.path("include"));
            mod.addIncludePath(b.path("engine"));
            mod.addIncludePath(b.path("tests"));
            mod.addCSourceFiles(.{
                .files = &.{ b.fmt("tests/test_{s}.c", .{suite}), "tests/test_main.c" },
                .flags = cflags,
            });
            if (is_editor) mod.linkLibrary(editor);
            if (@hasDecl(m, "test_uses")) for (m.test_uses) |dep| third_party.useTest(mod, dep);
            mod.linkLibrary(engine);
            media.use(mod);
            const exe = b.addExecutable(.{ .name = b.fmt("test_{s}", .{suite}), .root_module = mod });
            const install = b.addInstallArtifact(exe, .{ .dest_dir = .{ .override = .{ .custom = "tests" } } });
            test_bins_step.dependOn(&install.step);
            // The longest suites run as several processes at once, each
            // with a share of the cases (tests/test_main.c --shard).
            const shards = shardCount(suite);
            for (0..shards) |k| {
                // Run the compiler's own output, not the installed copy: the
                // build runner writes installed copies itself, and a test it
                // starts meanwhile can inherit that write handle, so starting
                // the copy fails with ETXTBSY ("FileBusy") on Linux.
                const run = if (shards > 1)
                    std.Build.Step.Run.create(b, b.fmt("run test_{s} {d}/{d}", .{ suite, k + 1, shards }))
                else
                    std.Build.Step.Run.create(b, b.fmt("run test_{s}", .{suite}));
                run.addFileArg(exe.getEmittedBin());
                // Output captured rather than inherited: a Run step inheriting
                // stdio holds a global lock, so the suites would run one at a
                // time whatever -j says. Zig prints a suite's captured output
                // under its step name (as "failed command" even when it
                // passed); with KLY_TEST_REPORT set they write it to
                // <dir>/<suite>.log instead and tools/test-times.sh shows the
                // logs of the suites that failed. Side effects: always run,
                // never answered from the cache.
                run.expectExitCode(0);
                run.has_side_effects = true;
                run.addArg("--log-to-report");
                if (shards > 1) run.addArg(b.fmt("--shard={d}/{d}", .{ k, shards }));
                if (test_filter) |tf| run.addArg(tf);
                // Suites that compile project shaders at runtime (custom shift
                // composites) get the build's slangc (tests/test_main.c sets KLY_SLANGC).
                if (deps.slangc(b)) |sc| run.addPrefixedFileArg("--slangc=", sc);
                // Suites that read the generated character base get the charbase
                // step's output, made once per build instead of in each suite
                // (tests/char_base.h).
                if (listed(char_base_suites, suite)) run.addPrefixedDirectoryArg("--char-base=", charbase_dir);
                // Suites that build game modules (and the story module) find
                // zig through $ZIG: default it to the zig running this build so
                // they run rather than skip under a plain `zig build test`.
                if (b.graph.environ_map.get("ZIG") == null) run.setEnvironmentVariable("ZIG", b.graph.zig_exe);
                // Game build suites: a player per target and the licences
                // a build ships (tests/test_main.c sets KLY_PLAYERS_DIR and
                // KLY_LICENSES_DIR).
                if (listed(game_build_suites, suite)) {
                    run.addPrefixedDirectoryArg("--players=", test_players.getDirectory());
                    run.addPrefixedDirectoryArg("--licenses=", licenses);
                }
                // Editor suites load the example extension from <prefix>/extensions.
                if (is_editor) for (ext_installs.items) |s| {
                    run.step.dependOn(s);
                    test_bins_step.dependOn(s);
                };
                test_step.dependOn(&run.step);
            }
        }
    }
}

/// Suites run as several processes, each with a share of the cases (the
/// slow ones dealt out separately), so a long suite doesn't keep the run
/// going on one core after everything else has finished.
const test_shards = .{
    .{ "character", 3 },
    .{ "runtime_example", 2 },
    .{ "editor_anim", 2 },
    .{ "character_anim", 2 },
};

fn shardCount(suite: []const u8) usize {
    inline for (test_shards) |t| if (std.mem.eql(u8, t[0], suite)) return t[1];
    return 1;
}

/// Test suites that build games (kly/gamebuild.h): they get players for
/// every target and the licence files.
const game_build_suites = "gamebuild,editor_build";

/// Test suites that read the build's generated character base (tests/char_base.h).
const char_base_suites = "character_anim,character_render,editor_build,editor_char,editor_modules,gamebuild,runtime_char,runtime_example,runtime_physics,story";

/// Whether `name` is one of the comma-separated names in `list`.
fn listed(list: []const u8, name: []const u8) bool {
    var it = std.mem.tokenizeScalar(u8, list, ',');
    while (it.next()) |item| if (std.mem.eql(u8, std.mem.trim(u8, item, " "), name)) return true;
    return false;
}

/// `zig build example-assets -Dfetch-art`: fetches the example's art packs
/// (the lazy dependencies art_*) and installs the files the example uses
/// into examples/jac/assets/thirdparty (ignored by git), with .kmeta
/// sidecars and the packs' licenses. The example runs without them.
///
/// The option is what keeps the packs lazy: a build script can't tell which
/// steps were asked for, and asking for a lazy dependency fetches it, so
/// without the option no build fetches them.
fn addExampleAssets(b: *std.Build, exe: *std.Build.Step.Compile) void {
    const step = b.step("example-assets", "Fetch the example's art packs into examples/jac/assets/thirdparty (with -Dfetch-art; see CREDITS.md)");
    const fetch = b.option(bool, "fetch-art", "Fetch the example's art packs (`zig build example-assets`)") orelse false;
    if (!fetch) {
        step.dependOn(&b.addFail("the example's art packs are fetched only when asked: zig build example-assets -Dfetch-art").step);
        return;
    }
    const packs = .{ "art_kaykit_furniture_bits", "art_kaykit_medieval_hexagon" };
    const run = b.addRunArtifact(exe);
    run.setCwd(b.path("."));
    run.addArgs(&.{ "--art", "examples/jac" });
    var all = true;
    inline for (packs) |name| {
        if (b.lazyDependency(name, .{})) |dep| {
            run.addPrefixedDirectoryArg(name ++ "=", dep.path(""));
        } else all = false;
    }
    run.has_side_effects = true;
    if (all) step.dependOn(&run.step);
}

const EngineOptions = struct {
    optimize: std.builtin.OptimizeMode,
    deps_optimize: std.builtin.OptimizeMode,
    jolt_optimize: std.builtin.OptimizeMode,
    cflags: []const []const u8,
    werror: bool,
};

const Engine = struct {
    lib: *std.Build.Step.Compile,
    media: media_build.Deps,
};

/// The engine library for a target: every module in `modules`, Jolt and
/// the C++ backend files that include it, SDL3 and the media libraries.
fn addEngine(b: *std.Build, target: std.Build.ResolvedTarget, o: EngineOptions, third_party: *deps.ThirdParty) Engine {
    const media = media_build.add(b, target, o.deps_optimize);
    const engine_mod = b.createModule(.{ .target = target, .optimize = o.optimize, .link_libc = true });
    engine_mod.addIncludePath(b.path("include"));
    engine_mod.addIncludePath(b.path("engine"));
    inline for (modules) |m| {
        engine_mod.addCSourceFiles(.{ .files = &m.files, .flags = o.cflags });
        if (@hasDecl(m, "cxx_files")) engine_mod.addCSourceFiles(.{ .files = &m.cxx_files, .flags = &deps.cxx_flags });
        if (@hasDecl(m, "uses")) for (m.uses) |dep| third_party.use(engine_mod, dep);
    }

    // Jolt and the C++ backend files that include it.
    const jolt = jolt_build.build(b, target, o.jolt_optimize);
    engine_mod.addIncludePath(jolt.include);
    engine_mod.link_libcpp = true;
    var cxx: std.ArrayList([]const u8) = .empty;
    cxx.appendSlice(b.allocator, &jolt_build.cxx_flags) catch @panic("OOM");
    cxx.appendSlice(b.allocator, &.{ "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-missing-field-initializers" }) catch @panic("OOM");
    if (o.werror) cxx.append(b.allocator, "-Werror") catch @panic("OOM");
    inline for (modules) |m| if (@hasDecl(m, "jolt_files")) engine_mod.addCSourceFiles(.{ .files = &m.jolt_files, .flags = cxx.items });
    engine_mod.linkLibrary(jolt.lib);

    // SDL3 and media libraries (cgltf, stb, miniaudio).
    media.use(engine_mod);
    if (target.result.os.tag == .windows) {
        engine_mod.linkSystemLibrary("bcrypt", .{});
    } else {
        engine_mod.linkSystemLibrary("pthread", .{});
        engine_mod.linkSystemLibrary("m", .{});
        engine_mod.linkSystemLibrary("dl", .{});
    }
    return .{ .lib = b.addLibrary(.{ .name = "klytotech", .root_module = engine_mod }), .media = media };
}

/// klyto-player linked against an engine library.
fn addPlayer(b: *std.Build, target: std.Build.ResolvedTarget, o: EngineOptions, eng: Engine) *std.Build.Step.Compile {
    const mod = b.createModule(.{ .target = target, .optimize = o.optimize, .link_libc = true });
    mod.addIncludePath(b.path("include"));
    mod.addCSourceFiles(.{ .files = &.{"apps/player/main.c"}, .flags = o.cflags });
    mod.linkLibrary(eng.lib);
    eng.media.use(mod);
    return b.addExecutable(.{ .name = "klyto-player", .root_module = mod });
}

/// The targets a game is built for (kly/gamebuild.h, KlyBuildTarget):
/// folder name under <prefix>/players/ and the target.
const game_targets = .{
    .{ "x86_64-linux", std.Target.Os.Tag.linux },
    .{ "x86_64-windows", std.Target.Os.Tag.windows },
};

fn gameTarget(b: *std.Build, os: std.Target.Os.Tag) std.Build.ResolvedTarget {
    return b.resolveTargetQuery(.{ .cpu_arch = .x86_64, .os_tag = os, .abi = .gnu });
}

/// Licence files of the libraries linked into klyto-player (and so into
/// every game): the dependency, its licence file, the licence's name.
const player_licenses = .{
    .{ "sdl", "LICENSE.txt", "SDL", "zlib", "https://github.com/libsdl-org/SDL" },
    .{ "jolt", "LICENSE", "Jolt Physics", "MIT", "https://github.com/jrouwe/JoltPhysics" },
    .{ "volk", "LICENSE.md", "volk", "MIT", "https://github.com/zeux/volk" },
    .{ "vulkan_headers", "LICENSE.md", "Vulkan-Headers", "Apache-2.0 OR MIT", "https://github.com/KhronosGroup/Vulkan-Headers" },
    .{ "vma", "LICENSE.txt", "Vulkan Memory Allocator", "MIT", "https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator" },
    .{ "meshoptimizer", "LICENSE.md", "meshoptimizer", "MIT", "https://github.com/zeux/meshoptimizer" },
    .{ "cgltf", "LICENSE", "cgltf", "MIT", "https://github.com/jkuhlmann/cgltf" },
    .{ "stb", "LICENSE", "stb", "MIT OR Unlicense", "https://github.com/nothings/stb" },
    .{ "miniaudio", "LICENSE", "miniaudio", "MIT-0 OR Unlicense", "https://github.com/mackron/miniaudio" },
    .{ "freetype", "LICENSE.TXT", "FreeType", "FTL OR GPL-2.0", "https://freetype.org" },
    .{ "harfbuzz", "COPYING", "HarfBuzz", "MIT", "https://github.com/harfbuzz/harfbuzz" },
    .{ "sheenbidi", "LICENSE", "SheenBidi", "Apache-2.0", "https://github.com/Tehreer/SheenBidi" },
};

/// share/klytotech/licenses: LICENSE (GPL-3.0), LINKING-EXCEPTION and
/// third-party/<library>.txt with an index (README.txt).
fn addLicenses(b: *std.Build) std.Build.LazyPath {
    const wf = b.addWriteFiles();
    _ = wf.addCopyFile(b.path("LICENSE"), "LICENSE");
    _ = wf.addCopyFile(b.path("LINKING-EXCEPTION"), "LINKING-EXCEPTION");
    var readme: std.ArrayList(u8) = .empty;
    readme.appendSlice(b.allocator,
        \\This game is made with Klytotech (https://klytotech.dev), licensed under the
        \\GNU General Public License version 3 (../LICENSE) with a linking exception
        \\(../LINKING-EXCEPTION) that lets games built with it use any licence.
        \\
        \\The engine includes these libraries; their licences are in this folder:
        \\
        \\
    ) catch @panic("OOM");
    inline for (player_licenses) |l| {
        _ = wf.addCopyFile(b.dependency(l[0], .{}).path(l[1]), "third-party/" ++ l[0] ++ ".txt");
        readme.appendSlice(b.allocator, b.fmt("  {s}: {s} ({s}), {s}.txt\n", .{ l[2], l[3], l[4], l[0] })) catch @panic("OOM");
    }
    readme.appendSlice(b.allocator,
        \\
        \\The C++ runtime (LLVM libc++, libc++abi, libunwind and compiler-rt, Apache-2.0
        \\WITH LLVM-exception) and, on Windows, the mingw-w64 runtime come with the Zig
        \\toolchain the engine is built with (https://ziglang.org).
        \\
    ) catch @panic("OOM");
    _ = wf.add("third-party/README.txt", readme.items);
    return wf.getDirectory();
}
