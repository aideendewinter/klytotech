//! Klytotech build.
//!
//!   zig build                          build the engine library
//!   zig build test                     build and run every test suite
//!   zig build test -Dfilter=ecs        suites whose name contains "ecs"
//!   zig build test -Dtest-filter=map   test cases whose name contains "map"
//!   zig build test -Dsuites=ecs,world  exactly these suites (tools/test.sh --changed)
//!   zig build -Doptimize=ReleaseFast   optimised build
//!   zig build charbase                 generate the character base files
//!   zig build dist -Ddist -Dtarget=x86_64-linux
//!                                      the editor's install tree for a target
//!                                      (<prefix>/dist/, see addDist)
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
const zon = @import("build.zig.zon");

/// The version of everything this build makes: the engine (kly_version),
/// the editor, klyto-player, klyto-build and the install tree's name.
const version: []const u8 = zon.version;

const modules = .{
    @import("engine/core/module.zig"),
    @import("engine/procgen/module.zig"),
    @import("engine/celestial/module.zig"),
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
    @import("engine/water/module.zig"),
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
    .{ "klyto-editor", .{ "apps/editor/main.c", "apps/editor/self_test.c" } },
    // runs the editor headless through a step file of UI actions (docs/manual/reference/drive.md)
    .{ "klyto-drive", .{ "apps/drive/main.c", "apps/drive/drive.c" } },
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
    // The Blender helpers a modeller uses (the editor's Help > Open Blender
    // Scripts Folder opens <prefix>/share/klytotech/blender), as a release
    // lays them out (addDist).
    inline for (blender_files) |f| b.getInstallStep().dependOn(&b.addInstallFileWithDir(b.path("tools/blender/" ++ f), .prefix, "share/klytotech/blender/" ++ f).step);
    b.installDirectory(.{ .source_dir = b.path("tools/blender/klytotech_kanim"), .install_dir = .prefix, .install_subdir = "share/klytotech/blender/klytotech_kanim", .exclude_extensions = &.{".pyc"} });
    // Public headers, for game modules built outside this build (the runtime
    // and the editor's play mode look in <prefix>/include).
    b.installDirectory(.{ .source_dir = b.path("include/kly"), .install_dir = .header, .install_subdir = "kly" });

    // ---- editor library ----
    const editor = addEditorLib(b, target, opts, &third_party, eng);
    third_party.addSanitizePrep();
    b.installArtifact(editor);

    // Example editor extension: a shared library that links nothing from the
    // engine (it reaches the editor through the API table it is handed).
    var ext_installs: std.ArrayList(*std.Build.Step) = .empty;
    for (editor_module.extensions) |ext| {
        const lib = addExtension(b, target, opts, ext);
        const inst = b.addInstallArtifact(lib, .{ .dest_dir = .{ .override = .{ .custom = "extensions" } } });
        b.getInstallStep().dependOn(&inst.step);
        ext_installs.append(b.allocator, &inst.step) catch @panic("OOM");
    }

    // ---- editor apps ----
    const drive_step = b.step("drive", "Run klyto-drive: `zig build drive -- STEPS [options]` (headless; see docs/manual/reference/drive.md)");
    inline for (editor_apps) |app| {
        const exe = addApp(b, target, opts, eng, editor, app[0], &app[1], false);
        b.installArtifact(exe);
        if (comptime std.mem.eql(u8, app[0], "klyto-drive")) {
            // (in the folder `zig build` runs in: relative paths in the arguments stay as typed)
            const run = b.addRunArtifact(exe);
            // game modules a driven project builds use this zig
            run.setEnvironmentVariable("ZIG", b.graph.zig_exe);
            // and these engine headers (the run isn't in the checkout, so they aren't found beside it)
            run.addPrefixedDirectoryArg("--include-dir=", b.path("include"));
            // Build Game in a driven editor: this checkout's players and
            // licences (`zig build players`), unless the environment names
            // others (the run isn't in an install, so none are beside it)
            run.addPrefixedDirectoryArg("--players-dir=", b.path("zig-out/players"));
            run.addPrefixedDirectoryArg("--licenses-dir=", b.path("zig-out/share/klytotech/licenses"));
            // never a window (klyto-drive also clears these itself)
            run.removeEnvironmentVariable("DISPLAY");
            run.removeEnvironmentVariable("WAYLAND_DISPLAY");
            run.addPassthruArgs();
            run.has_side_effects = true;
            drive_step.dependOn(&run.step);
        }
    }

    // ---- screenshots: the README's (docs/images) or the manual's
    // (-Dshot-set=docs: docs/manual/images), rendered offscreen ----
    const shots_step = b.step("screenshots", "Render the README screenshots into docs/images, or -Dshot-set=docs the manual's into docs/manual/images (tools/screenshots.sh also recompresses them)");
    // the run, given the character base once the charbase step exists (below)
    var shots_run: ?*std.Build.Step.Run = null;
    {
        const mod = b.createModule(.{ .target = target, .optimize = optimize, .link_libc = true });
        mod.addIncludePath(b.path("include"));
        mod.addIncludePath(b.path("engine")); // the editor's viewport camera
        mod.addCSourceFiles(.{ .files = &.{
            "apps/screenshots/main.c",            "apps/screenshots/docs_start.c",
            "apps/screenshots/docs_walkthrough.c", "apps/screenshots/docs_worlds.c",
            "apps/screenshots/docs_gameplay.c",    "apps/screenshots/docs_look.c",
            "apps/screenshots/docs_ship.c",        "apps/screenshots/docs_hero.c",
            "apps/screenshots/docs_editor.c",
            "apps/screenshots/docs_tools.c",
        }, .flags = cflags });
        mod.linkLibrary(editor);
        mod.linkLibrary(engine);
        media.use(mod);
        const exe = b.addExecutable(.{ .name = "klyto-screenshots", .root_module = mod });
        const run = b.addRunArtifact(exe);
        run.setCwd(b.path("."));
        const set = b.option([]const u8, "shot-set", "readme (default) or docs: the manual's shots (`zig build screenshots`)") orelse "readme";
        const docs_set = std.mem.eql(u8, set, "docs");
        run.addArg(b.option([]const u8, "shots-dir", "Where `zig build screenshots` writes (default: docs/images, docs/manual/images for -Dshot-set=docs)") orelse
            if (docs_set) "docs/manual/images" else "docs/images");
        run.addArgs(&.{ "--set", set });
        // shots with game modules (runtime_with .build_modules) build them with this zig (and include/: main.c)
        run.setEnvironmentVariable("ZIG", b.graph.zig_exe);
        // the private copy of the example goes under TMPDIR: parallel checkouts each set their own.
        // An option, not only the environment: zig reuses a cached configuration when just the
        // environment changes, which would keep an earlier TMPDIR (tools/screenshots.sh passes it).
        const shots_tmp = b.option([]const u8, "shots-tmp", "Where `zig build screenshots` copies the example (default: $TMPDIR)") orelse b.graph.environ_map.get("TMPDIR");
        if (shots_tmp) |t| run.setEnvironmentVariable("TMPDIR", t);
        if (b.option([]const u8, "shot", "Only these screenshots: names separated by commas, NAME* by prefix (`zig build screenshots`)")) |only| run.addArgs(&.{ "--only", only });
        if (b.option([]const u8, "shot-look", "Render one view instead: \"WORLD CELL_X EX EY EZ AX AY AZ\" (`zig build screenshots`)")) |v| run.addArgs(&.{ "--look", v });
        if (deps.slangc(b)) |sc| run.addPrefixedFileArg("--slangc=", sc);
        run.has_side_effects = true;
        shots_step.dependOn(&run.step);
        shots_run = run;
    }

    // ---- documentation site: docs/manual -> HTML (tools/docs-site) ----
    const docs_step = b.step("docs-site", "Build the documentation site from docs/manual (-Ddocs-out=DIR, -Ddocs-version=main)");
    {
        // libc only: it never needs the engine, a GPU or the dependencies
        const mod = b.createModule(.{ .target = b.graph.host, .optimize = .ReleaseSafe, .link_libc = true });
        mod.addCSourceFiles(.{ .files = &.{"tools/docs-site/main.c"}, .flags = cflags });
        const exe = b.addExecutable(.{ .name = "klyto-docs-site", .root_module = mod });
        const run = b.addRunArtifact(exe);
        run.setCwd(b.path("."));
        run.addArgs(&.{ "--repo", "." });
        run.addArgs(&.{ "--out", b.option([]const u8, "docs-out", "Where `zig build docs-site` writes (default: zig-out/docs)") orelse "zig-out/docs" });
        run.addArgs(&.{ "--version", b.option([]const u8, "docs-version", "The docs version, a path segment (default: main)") orelse "main" });
        if (b.option([]const u8, "docs-image-ext", "Image extension the pages reference (png; webp when the site converts them)")) |ext| run.addArgs(&.{ "--image-ext", ext });
        if (b.option(bool, "docs-strict", "Fail on screenshots not captured yet") orelse false) run.addArg("--strict");
        run.has_side_effects = true;
        docs_step.dependOn(&run.step);
    }

    // ---- the manual's C snippets compile against the public headers ----
    const snippets_step = b.step("docs-snippets", "Compile docs/manual/snippets/*.c against include/ with the engine's warnings");
    {
        const io = b.graph.io;
        const snip_dir = b.pathJoin(&.{ if (b.root.sub_path.len > 0) b.root.sub_path else ".", "docs/manual/snippets" });
        if (b.root.root_dir.handle.openDir(io, snip_dir, .{ .iterate = true })) |dir| {
            defer dir.close(io);
            var it = dir.iterate();
            while (it.next(io) catch null) |entry| {
                if (entry.kind != .file or !std.mem.endsWith(u8, entry.name, ".c")) continue;
                const mod = b.createModule(.{ .target = target, .optimize = .Debug, .link_libc = true });
                mod.addIncludePath(b.path("include"));
                mod.addCSourceFiles(.{ .files = &.{b.fmt("docs/manual/snippets/{s}", .{entry.name})}, .flags = cflags });
                const obj = b.addObject(.{ .name = b.dupe(entry.name[0 .. entry.name.len - 2]), .root_module = mod });
                snippets_step.dependOn(&obj.step);
            }
        } else |_| {}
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
        const exe = addApp(b, target, opts, eng, null, app[0], &app[1], false);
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
    var game_builds: [game_targets.len]GameBuild = undefined;
    inline for (game_targets, 0..) |gt, gi| {
        const t = gameTarget(b, gt[1]);
        {
            const tp = b.allocator.create(deps.ThirdParty) catch @panic("OOM");
            tp.* = deps.ThirdParty.init(b, t, deps_optimize);
            const po = EngineOptions{ .optimize = player_optimize, .deps_optimize = deps_optimize, .jolt_optimize = jolt_optimize, .cflags = cflags, .werror = werror };
            const ge = addEngine(b, t, po, tp);
            const exe = addPlayer(b, t, po, ge, false);
            players_step.dependOn(&b.addInstallArtifact(exe, .{ .dest_dir = .{ .override = .{ .custom = "players/" ++ gt[0] } } }).step);
            game_builds[gi] = .{ .name = gt[0], .target = t, .tp = tp, .opts = po, .engine = ge };
        }
        const exe_name = "klyto-player" ++ (if (gt[1] == .windows) ".exe" else "");
        if (target.result.os.tag == gt[1] and target.result.cpu.arch == .x86_64) {
            _ = test_players.addCopyFile(host_player.?.getEmittedBin(), gt[0] ++ "/" ++ exe_name);
        } else {
            var tp = deps.ThirdParty.init(b, t, deps_optimize);
            const exe = addPlayer(b, t, opts, addEngine(b, t, opts, &tp), false);
            _ = test_players.addCopyFile(exe.getEmittedBin(), gt[0] ++ "/" ++ exe_name);
        }
    }

    // ---- generated character base: files written at build time, never committed ----
    const charbase_step = b.step("charbase", "Generate the character base files into <prefix>/share/klytotech/character");
    // klyto-charbase and its MakeHuman importer are build tools: always
    // optimised (the engine they link is this build's).
    const charbuild = addCharBuild(b, target, cflags);
    const charbase_dir = blk: {
        const mod = b.createModule(.{ .target = target, .optimize = .ReleaseFast, .link_libc = true });
        mod.addIncludePath(b.path("include"));
        mod.addIncludePath(b.path("engine"));
        mod.addCSourceFiles(.{ .files = &.{"apps/charbase/main.c"}, .flags = cflags });
        mod.linkLibrary(charbuild);
        mod.linkLibrary(engine);
        media.use(mod);
        const exe = b.addExecutable(.{ .name = "klyto-charbase", .root_module = mod });
        // the engine it links may be a checked build
        exe.bundle_ubsan_rt = true;
        b.installArtifact(exe);
        const run = b.addRunArtifact(exe);
        const dir = run.addOutputDirectoryArg("character");
        addMakeHumanArgs(b, run);
        const lic = addCharbaseLicences(run);
        const inst = b.addInstallDirectory(.{ .source_dir = dir, .install_dir = .prefix, .install_subdir = "share/klytotech/character" });
        charbase_step.dependOn(&inst.step);
        const inst_lic = b.addInstallDirectory(.{ .source_dir = lic, .install_dir = .prefix, .install_subdir = "share/klytotech/licenses" });
        charbase_step.dependOn(&inst_lic.step);
        break :blk dir;
    };
    // The characters in the shots need the generated base: without it they
    // render as stand-ins (apps/screenshots/main.c sets KLY_CHAR_BASE_DIR).
    if (shots_run) |r| r.addPrefixedDirectoryArg("--char-base=", charbase_dir);

    // ---- the install tree: zig build dist -Ddist -Dtarget=... ----
    addDist(b, .{
        .target = target,
        .game_builds = &game_builds,
        .licenses = licenses,
    });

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
            // test_charbase drives the MakeHuman importer itself;
            // test_gamebuild builds with the character sources step.
            if (std.mem.eql(u8, suite, "charbase") or std.mem.eql(u8, suite, "gamebuild")) mod.linkLibrary(charbuild);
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
                // test_charbase reads the MakeHuman packages (tests/test_main.c
                // sets KLY_TEST_MH, KLY_TEST_MH_FACEUNITS, KLY_TEST_MH_SYSTEM);
                // test_editor_char imports a starter clothing item from the
                // system package as a project's own.
                if (std.mem.eql(u8, suite, "charbase") or std.mem.eql(u8, suite, "editor_char")) addMakeHumanTestArgs(b, run);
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
const game_build_suites = "gamebuild,editor_build,tutorial";

/// Test suites that read the build's generated character base (tests/char_base.h).
const char_base_suites = "charbase,character,character_anim,character_render,editor_build,editor_char,editor_modules,gamebuild,runtime_char,runtime_example,runtime_physics,story,tutorial";

/// The MakeHuman importer of klyto-charbase (engine/character/build/):
/// tool-only, never in the runtime library, and always optimised.
/// The Blender helpers installed under share/klytotech/blender (with the
/// klytotech_kanim add-on folder): the .blend import script and the part
/// scripts (parts/: partlib.py, build_parts.py and the example parts),
/// which build parts from the guide the editor exports.
const blender_files = [_][]const u8{
    "README.md",
    "blend_export.py",
    "parts/partlib.py",
    "parts/build_parts.py",
    "parts/ears_pointed.py",
    "parts/horns.py",
    "parts/tail.py",
    "parts/goat_legs.py",
};

const charbuild_files = [_][]const u8{
    "engine/character/build/mh_num.c",
    "engine/character/build/mh_json.c",
    "engine/character/build/mh_obj.c",
    "engine/character/build/mh_target.c",
    "engine/character/build/weights.c",
    "engine/character/build/mh_build.c",
    "engine/character/build/mh_rings.c",
    "engine/character/build/mh_face.c",
    "engine/character/build/mh_uv.c",
    "engine/character/build/mh_cor.c",
    "engine/character/build/mh_expr_pairs.c",
    "engine/character/build/mh_face_units.c",
    "engine/character/build/face_pca.c",
    "engine/character/build/mh_system.c",
    "engine/character/build/mh_wear.c",
    "engine/character/build/part_compile.c",
    "engine/character/build/char_sources.c",
    "engine/character/build/char_build.c",
};

fn addCharBuild(b: *std.Build, target: std.Build.ResolvedTarget, cflags: []const []const u8) *std.Build.Step.Compile {
    const mod = b.createModule(.{ .target = target, .optimize = .ReleaseFast, .link_libc = true });
    mod.addIncludePath(b.path("include"));
    mod.addIncludePath(b.path("engine"));
    mod.addCSourceFiles(.{ .files = &charbuild_files, .flags = cflags });
    return b.addLibrary(.{ .name = "klytotech_charbuild", .root_module = mod });
}

/// The MakeHuman packages (CC0 assets, lazy dependencies) klyto-charbase
/// compiles the KCB2 base from: --mh, --faceunits, --system.
const makehuman_packages = .{
    .{ "mh", "art_makehuman" },
    .{ "faceunits", "art_makehuman_faceunits" },
    .{ "system", "art_makehuman_system" },
};

fn addMakeHumanArgs(b: *std.Build, run: *std.Build.Step.Run) void {
    inline for (makehuman_packages) |p| {
        if (b.lazyDependency(p[1], .{})) |dep| {
            run.addArg("--" ++ p[0]);
            run.addDirectoryArg(dep.path(""));
        }
    }
    // the starter wear converted from the system package
    run.addArg("--wear-list");
    run.addFileArg(b.path("tools/charbase/wear.list"));
    // the parts' sources (made by tools/blender/parts; Blender never runs here)
    run.addArg("--parts");
    run.addDirectoryArg(b.path("assets/character/parts"));
    // a directory argument's cache key doesn't cover the files in it: each
    // file is an input too, so editing a part rebuilds the .kpb files
    addTreeInputs(b, run, "assets/character/parts");
}

/// Every file under `sub` (relative to the build root, recursively, in name
/// order) as a file input of `run`.
fn addTreeInputs(b: *std.Build, run: *std.Build.Step.Run, sub: []const u8) void {
    const io = b.graph.io;
    const path = b.pathJoin(&.{ if (b.root.sub_path.len > 0) b.root.sub_path else ".", sub });
    const dir = b.root.root_dir.handle.openDir(io, path, .{ .iterate = true }) catch return;
    defer dir.close(io);
    var names: std.ArrayList([]const u8) = .empty;
    var dirs: std.ArrayList(bool) = .empty;
    var it = dir.iterate();
    while (it.next(io) catch null) |entry| {
        if (entry.kind != .file and entry.kind != .directory) continue;
        names.append(b.allocator, b.dupe(entry.name)) catch @panic("OOM");
        dirs.append(b.allocator, entry.kind == .directory) catch @panic("OOM");
    }
    // (sorted, so the inputs' order doesn't depend on the file system)
    const order = b.allocator.alloc(usize, names.items.len) catch @panic("OOM");
    for (order, 0..) |*o, i| o.* = i;
    std.mem.sort(usize, order, names.items, struct {
        fn less(n: [][]const u8, a: usize, c: usize) bool {
            return std.mem.lessThan(u8, n[a], n[c]);
        }
    }.less);
    for (order) |i| {
        const child = b.fmt("{s}/{s}", .{ sub, names.items[i] });
        if (dirs.items[i]) addTreeInputs(b, run, child) else run.addFileInput(b.path(child));
    }
}

/// klyto-charbase's licences output: the converted MakeHuman items'
/// authors (share/klytotech/licenses/makehuman-assets.txt).
fn addCharbaseLicences(run: *std.Build.Step.Run) std.Build.LazyPath {
    run.addArg("--licences");
    return run.addOutputDirectoryArg("licenses");
}

fn addMakeHumanTestArgs(b: *std.Build, run: *std.Build.Step.Run) void {
    inline for (makehuman_packages) |p| {
        if (b.lazyDependency(p[1], .{})) |dep| run.addPrefixedDirectoryArg("--" ++ p[0] ++ "=", dep.path(""));
    }
}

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
    engine_mod.addCMacro("KLY_VERSION_STRING", "\"" ++ version ++ "\"");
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
fn addPlayer(b: *std.Build, target: std.Build.ResolvedTarget, o: EngineOptions, eng: Engine, strip: bool) *std.Build.Step.Compile {
    return addApp(b, target, o, eng, null, "klyto-player", &.{"apps/player/main.c"}, strip);
}

/// The editor library (klytotech_editor) on an engine library.
fn addEditorLib(b: *std.Build, target: std.Build.ResolvedTarget, o: EngineOptions, tp: *deps.ThirdParty, eng: Engine) *std.Build.Step.Compile {
    const mod = b.createModule(.{ .target = target, .optimize = o.optimize, .link_libc = true });
    mod.addIncludePath(b.path("include"));
    mod.addIncludePath(b.path("engine"));
    mod.addCSourceFiles(.{ .files = &editor_module.files, .flags = o.cflags });
    for (editor_module.uses) |dep| tp.use(mod, dep);
    // The editor compiles a project's own character parts and wear on
    // import (ed_charsrc.c): the tool library klyto-charbase links, in the
    // editor only (never the runtime library or the players).
    mod.linkLibrary(addCharBuild(b, target, o.cflags));
    mod.linkLibrary(eng.lib);
    eng.media.use(mod);
    return b.addLibrary(.{ .name = "klytotech_editor", .root_module = mod });
}

/// An editor extension: a shared library linking nothing from the engine.
fn addExtension(b: *std.Build, target: std.Build.ResolvedTarget, o: EngineOptions, ext: editor_module.Extension) *std.Build.Step.Compile {
    const mod = b.createModule(.{ .target = target, .optimize = o.optimize, .link_libc = true });
    mod.addIncludePath(b.path("include"));
    mod.addCSourceFiles(.{ .files = ext.files, .flags = o.cflags });
    return b.addLibrary(.{ .name = ext.name, .linkage = .dynamic, .root_module = mod });
}

/// An executable linked with the engine (and the editor library when
/// given). On Windows it gets the icon, version information and manifest
/// (windowsResources); the editor and the player are GUI-subsystem
/// programs there (no console window).
fn addApp(b: *std.Build, target: std.Build.ResolvedTarget, o: EngineOptions, eng: Engine, editor: ?*std.Build.Step.Compile, comptime name: []const u8, files: []const []const u8, strip: bool) *std.Build.Step.Compile {
    const mod = b.createModule(.{ .target = target, .optimize = o.optimize, .link_libc = true, .strip = if (strip) true else null });
    mod.addIncludePath(b.path("include"));
    mod.addCSourceFiles(.{ .files = files, .flags = o.cflags });
    if (editor) |e| mod.linkLibrary(e);
    // klyto-build compiles a project's own character parts and wear before
    // packaging (kly/char_build.h); the editor gets the importer through
    // its library. Never the players.
    if (comptime std.mem.eql(u8, name, "klyto-build")) mod.linkLibrary(addCharBuild(b, target, o.cflags));
    mod.linkLibrary(eng.lib);
    eng.media.use(mod);
    const exe = b.addExecutable(.{ .name = name, .root_module = mod });
    const gui = comptime std.mem.eql(u8, name, "klyto-editor") or std.mem.eql(u8, name, "klyto-player");
    if (target.result.os.tag == .windows) windowsResources(b, exe, appDescription(name), gui);
    return exe;
}

fn appDescription(comptime name: []const u8) []const u8 {
    if (comptime std.mem.eql(u8, name, "klyto-editor")) return "Klytotech Editor";
    if (comptime std.mem.eql(u8, name, "klyto-player")) return "Klytotech Player";
    if (comptime std.mem.eql(u8, name, "klyto-build")) return "Klytotech game builder";
    if (comptime std.mem.eql(u8, name, "klyto-drive")) return "Klytotech editor automation";
    return "Klytotech " ++ name;
}

/// Windows executables: the Klytotech icon, a VERSIONINFO resource
/// (version from build.zig.zon) and tools/dist/windows/klytotech.manifest
/// (UTF-8 as the process code page, long paths, Windows 10 and later).
/// GUI programs use the windows subsystem; started from a terminal they
/// attach to it (apps/common/win_console.h).
fn windowsResources(b: *std.Build, exe: *std.Build.Step.Compile, desc: []const u8, gui: bool) void {
    if (gui) exe.subsystem = .windows;
    exe.win32_manifest = b.path("tools/dist/windows/klytotech.manifest");
    const v = std.SemanticVersion.parse(version) catch @panic("build.zig.zon: bad version");
    const file_name = b.fmt("{s}.exe", .{exe.name});
    const rc = b.fmt(
        \\1 ICON "klytotech.ico"
        \\1 VERSIONINFO
        \\FILEVERSION {d},{d},{d},0
        \\PRODUCTVERSION {d},{d},{d},0
        \\FILEFLAGSMASK 0x3f
        \\FILEFLAGS 0x0
        \\FILEOS 0x40004
        \\FILETYPE 0x1
        \\FILESUBTYPE 0x0
        \\BEGIN
        \\  BLOCK "StringFileInfo"
        \\  BEGIN
        \\    BLOCK "040904b0"
        \\    BEGIN
        \\      VALUE "CompanyName", "Klytotech"
        \\      VALUE "FileDescription", "{s}"
        \\      VALUE "FileVersion", "{s}"
        \\      VALUE "InternalName", "{s}"
        \\      VALUE "LegalCopyright", "GPL-3.0-or-later with the Klytotech linking exception"
        \\      VALUE "OriginalFilename", "{s}"
        \\      VALUE "ProductName", "Klytotech"
        \\      VALUE "ProductVersion", "{s}"
        \\    END
        \\  END
        \\  BLOCK "VarFileInfo"
        \\  BEGIN
        \\    VALUE "Translation", 0x409, 1200
        \\  END
        \\END
        \\
    , .{ v.major, v.minor, v.patch, v.major, v.minor, v.patch, desc, version, exe.name, file_name, version });
    const wf = b.addWriteFiles();
    const file = wf.add(b.fmt("{s}.rc", .{exe.name}), rc);
    exe.root_module.addWin32ResourceFile(.{ .file = file, .include_paths = &.{b.path("tools/dist/icons")} });
}

/// The targets a game is built for (kly/gamebuild.h, KlyBuildTarget):
/// folder name under <prefix>/players/ and the target.
const game_targets = .{
    .{ "x86_64-linux", std.Target.Os.Tag.linux },
    .{ "x86_64-windows", std.Target.Os.Tag.windows },
};

/// The oldest glibc the Linux binaries we ship need (the editor, players,
/// klyto-build and the game modules games are built with): Debian 10,
/// Ubuntu 18.10, RHEL 8 and later.
const glibc_floor: std.SemanticVersion = .{ .major = 2, .minor = 28, .patch = 0 };

/// Baseline x86_64 (no host-specific CPU features), glibc pinned on Linux.
fn gameTarget(b: *std.Build, os: std.Target.Os.Tag) std.Build.ResolvedTarget {
    return b.resolveTargetQuery(.{ .cpu_arch = .x86_64, .os_tag = os, .abi = .gnu, .glibc_version = if (os == .linux) glibc_floor else null });
}

/// One game target's engine, built in `zig build players`'s mode: shared by
/// its player and by the install tree of that target (addDist).
const GameBuild = struct {
    name: []const u8,
    target: std.Build.ResolvedTarget,
    tp: *deps.ThirdParty,
    opts: EngineOptions,
    engine: Engine,
};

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
    .{ "font_inter", "LICENSE.txt", "Inter (the default UI font)", "OFL-1.1", "https://github.com/rsms/inter" },
};

/// More notices of what games include, beside player_licenses: a file of
/// a dependency, or of this repository (the dependency ""), the name it
/// ships under in third-party/, and its index line. FreeType is used under
/// the FTL (its LICENSE.TXT offers it or the GPL-2.0), whose text is
/// FTL.TXT; the glyph SDFs are a C port of msdfgen; Windows builds link
/// the mingw-w64 runtime (through Zig).
const player_notices = .{
    .{ "freetype", "docs/FTL.TXT", "freetype-FTL.txt", "FreeType: used under the FreeType Project License (FTL)" },
    .{ "", "third_party/notices/msdfgen.txt", "msdfgen.txt", "msdfgen (ported to C in the text renderer): MIT (https://github.com/Chlumsky/msdfgen)" },
    .{ "", "third_party/notices/mingw-w64.txt", "mingw-w64.txt", "mingw-w64 runtime (Windows builds): ZPL-2.1 and others (https://www.mingw-w64.org)" },
    .{ "", "third_party/notices/bsc5.txt", "bsc5.txt", "Yale Bright Star Catalogue, 5th revised edition (the sky's stars): public domain (http://tdc-www.harvard.edu/catalogs/bsc5.html)" },
};

fn noticePath(b: *std.Build, comptime dep: []const u8, comptime file: []const u8) std.Build.LazyPath {
    return if (dep.len == 0) b.path(file) else b.dependency(dep, .{}).path(file);
}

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
    inline for (player_notices) |n| {
        _ = wf.addCopyFile(noticePath(b, n[0], n[1]), "third-party/" ++ n[2]);
        readme.appendSlice(b.allocator, "  " ++ n[3] ++ ", " ++ n[2] ++ "\n") catch @panic("OOM");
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

// ---- the install tree (zig build dist) ----

const DistConfig = struct {
    target: std.Build.ResolvedTarget,
    game_builds: []const GameBuild,
    licenses: std.Build.LazyPath,
};

/// Notices of what the editor's install holds beyond what games link
/// (player_licenses): dependency, licence file, name, licence, project.
const editor_notices = .{
    .{ "imgui", "LICENSE.txt", "Dear ImGui", "MIT", "https://github.com/ocornut/imgui" },
    .{ "cimgui", "LICENSE", "cimgui", "MIT", "https://github.com/cimgui/cimgui" },
    .{ "font_jetbrains_mono", "OFL.txt", "JetBrains Mono", "OFL-1.1", "https://github.com/JetBrains/JetBrainsMono" },
    .{ "font_awesome", "LICENSE.txt", "Font Awesome Free", "CC-BY-4.0 (icons), OFL-1.1 (font)", "https://fontawesome.com" },
};

/// Dependencies the install tree bundles, fetched only with -Ddist (they
/// are lazy: no other build downloads them).
// The zig archives' single top folder is stripped when fetched: the
// package root is the release's root.
const dist_zig = .{
    .{ "x86_64-linux", "zig_x86_64_linux" },
    .{ "x86_64-windows", "zig_x86_64_windows" },
};
const zig_version = "0.17.1";
const dist_slang = .{ .{ "x86_64-linux", "slang_linux_x86_64" }, .{ "x86_64-windows", "slang_windows_x86_64" } };

/// The files of Slang's release slangc needs to compile to SPIR-V: the
/// compiler library and glslang (SPIR-V optimisation and validation). The
/// LLVM backend (CPU targets, ~150 MB) and the rest are left out.
const slang_files_linux = .{ "bin/slangc", "lib/libslang-compiler.so.0.2026.21", "lib/libslang-glslang-2026.21.so" };
const slang_files_windows = .{ "bin/slangc.exe", "bin/slang-compiler.dll", "bin/slang-glslang.dll" };

/// Starter content packs (kly/editor.h, kly_editor_add_pack): the art
/// packs' glTF models, copied whole. id, dependency, glTF directory in
/// the package, licence file, the folder under assets/, title, author,
/// licence, page.
const dist_art_packs = .{
    .{ "kaykit-furniture", "art_kaykit_furniture_bits", "addons/kaykit_furniture_bits/Assets/gltf", "addons/kaykit_furniture_bits/Assets/LICENSE.txt", "kaykit_furniture", "KayKit Furniture Bits 1.0", "Kay Lousberg", "CC0 1.0", "https://kaylousberg.itch.io/furniture-bits", "Couches, chairs, tables, lamps, rugs, cabinets, shelves, books and plants for interiors." },
    .{ "kaykit-medieval", "art_kaykit_medieval_hexagon", "addons/kaykit_medieval_hexagon_pack/Assets/gltf", "addons/kaykit_medieval_hexagon_pack/LICENSE.txt", "kaykit_medieval", "KayKit Medieval Hexagon Pack 1.0", "Kay Lousberg", "CC0 1.0", "https://kaylousberg.itch.io/kaykit-medieval-hexagon", "Hex tiles, buildings in five colours, trees, rocks and props for outdoors." },
};

/// Parts of the Zig release the bundled toolchain leaves out: its docs and
/// the C library headers and sources of systems games aren't built for.
const zig_trim = .{
    "-x", "doc",                                 "-x", "lib/docs",
    "-x", "lib/libc/darwin",                     "-x", "lib/libc/freebsd",
    "-x", "lib/libc/netbsd",                     "-x", "lib/libc/openbsd",
    "-x", "lib/libc/wasi",                       "-x", "lib/libc/include/any-darwin-any",
    "-x", "lib/libc/include/generic-freebsd",    "-x", "lib/libc/include/generic-netbsd",
    "-x", "lib/libc/include/generic-openbsd",    "-x", "lib/libc/include/wasm-wasi-musl",
    "-n", "*-freebsd-*",                         "-n", "*-netbsd-*",
    "-n", "*-openbsd-*",
};

/// `zig build dist -Ddist -Dtarget=x86_64-linux|x86_64-windows` writes the
/// editor's relocatable install tree to <prefix>/dist/Klytotech-<version>-<target>/
/// (what the installers and archives of tools/dist/ package):
///
///   bin/                      klyto-editor, klyto-build (stripped, optimised)
///   extensions/               editor extensions
///   include/kly/              the engine headers scripts and modules use
///   players/<target>/         klyto-player for both game targets
///   toolchain/zig/            Zig (lazy dependency, docs and BSD/macOS/WASI
///                             libc trimmed), compiles scripts and modules
///   toolchain/slang/          slangc and the two libraries it needs for SPIR-V
///   examples/jac/             the example project with its art installed
///   share/klytotech/packs/    starter content: the example's kit, the CC0 art packs
///   share/klytotech/licenses/ the licences a game build ships
///   share/klytotech/character/ the generated character base
///   share/klytotech/blender/  the Blender helpers: blend_export.py, the .kanim add-on, parts/
///   share/klytotech/icons/, share/applications/ (Linux)  icon, .desktop file
///   licenses/                 GPL, linking exception and every third-party
///                             notice of what the tree holds (THIRD-PARTY-NOTICES.txt)
///   README.md, CHANGELOG.md, CREDITS.md, LICENSE, LINKING-EXCEPTION
///
/// Every path the programs use is found relative to the executable
/// (kly_module_install_path); nothing is written into the tree at run time.
/// -Ddist is the opt-in that lets the build fetch the bundled Zig, Slang
/// for the other system and the art packs: without it the step fails.
fn addDist(b: *std.Build, cfg: DistConfig) void {
    const step = b.step("dist", "Write the editor's install tree to <prefix>/dist/ (needs -Ddist; -Dtarget=x86_64-linux or x86_64-windows)");
    const fetch = b.option(bool, "dist", "Fetch what `zig build dist` bundles (Zig, Slang, the art packs)") orelse false;
    if (!fetch) {
        step.dependOn(&b.addFail("zig build dist bundles Zig, Slang and the art packs, fetched only when asked: zig build dist -Ddist -Dtarget=x86_64-linux").step);
        return;
    }
    const os = cfg.target.result.os.tag;
    if (cfg.target.result.cpu.arch != .x86_64 or (os != .linux and os != .windows)) {
        step.dependOn(&b.addFail("zig build dist: the editor ships for x86_64-linux and x86_64-windows (-Dtarget)").step);
        return;
    }
    const gi: usize = if (os == .windows) 1 else 0;
    const g = cfg.game_builds[gi];
    const root = b.fmt("dist/Klytotech-{s}-{s}", .{ version, g.name });
    const win = os == .windows;

    // Trees copied with klyto-disttool (exclusions, symlinks followed) land
    // in its output folders and are installed from there. The prefix isn't
    // emptied first: dist into a fresh --prefix (CI does).
    const tool_mod = b.createModule(.{ .target = b.graph.host, .optimize = .ReleaseFast, .link_libc = true });
    tool_mod.addCSourceFile(.{ .file = b.path("tools/dist/disttool.c"), .flags = &.{"-std=c11"} });
    const tool = b.addExecutable(.{ .name = "klyto-disttool", .root_module = tool_mod });
    const D = struct {
        b: *std.Build,
        step: *std.Build.Step,
        tool: *std.Build.Step.Compile,
        root: []const u8,
        fn add(d: @This(), s: *std.Build.Step) void {
            d.step.dependOn(s);
        }
        /// klyto-disttool copy src (with its -x / -n rules) into rel.
        fn copy(d: @This(), src: std.Build.LazyPath, rel: []const u8, rules: []const []const u8) void {
            const run = d.b.addRunArtifact(d.tool);
            run.addArg("copy");
            run.addDirectoryArg(src);
            const out = run.addOutputDirectoryArg("tree");
            run.addArgs(rules);
            d.tree(out, rel);
        }
        fn dir(d: @This(), sub: []const u8) std.Build.InstallDir {
            return .{ .custom = d.b.fmt("{s}/{s}", .{ d.root, sub }) };
        }
        fn file(d: @This(), src: std.Build.LazyPath, rel: []const u8) void {
            d.add(&d.b.addInstallFileWithDir(src, .{ .custom = d.root }, rel).step);
        }
        fn tree(d: @This(), src: std.Build.LazyPath, rel: []const u8) void {
            d.add(&d.b.addInstallDirectory(.{ .source_dir = src, .install_dir = .{ .custom = d.root }, .install_subdir = rel }).step);
        }
        fn artifact(d: @This(), c: *std.Build.Step.Compile, sub: []const u8) void {
            d.add(&d.b.addInstallArtifact(c, .{ .dest_dir = .{ .override = d.dir(sub) }, .pdb_dir = .disabled, .implib_dir = .disabled, .h_dir = .disabled }).step);
        }
    };
    const d = D{ .b = b, .step = step, .tool = tool, .root = root };

    // Tools run at build time: on the game target this host runs (its
    // engine is built anyway), whatever -Dtarget is.
    const host_gi: usize = if (b.graph.host.result.os.tag == .windows) 1 else 0;
    const hg = cfg.game_builds[host_gi];
    const charbase_exe = addApp(b, hg.target, hg.opts, hg.engine, null, "klyto-charbase", &.{"apps/charbase/main.c"}, false);
    charbase_exe.root_module.addIncludePath(b.path("engine"));
    charbase_exe.root_module.linkLibrary(addCharBuild(b, hg.target, hg.opts.cflags));
    const charbase_run = b.addRunArtifact(charbase_exe);
    const charbase = charbase_run.addOutputDirectoryArg("character");
    addMakeHumanArgs(b, charbase_run);
    const charbase_licences = addCharbaseLicences(charbase_run);
    const example_gen = addApp(b, hg.target, hg.opts, hg.engine, null, "klyto-example-jac", &.{ "apps/example-jac/main.c", "examples/jac/gen_jac.c" }, false);

    // ---- programs: optimised and stripped, on the players' engine ----
    const editor = addEditorLib(b, g.target, g.opts, g.tp, g.engine);
    inline for (editor_apps) |app| d.artifact(addApp(b, g.target, g.opts, g.engine, editor, app[0], &app[1], true), "bin");
    d.artifact(addApp(b, g.target, g.opts, g.engine, null, "klyto-build", &.{"apps/gamebuild/main.c"}, true), "bin");
    for (editor_module.extensions) |ext| d.artifact(addExtension(b, g.target, g.opts, ext), "extensions");
    for (cfg.game_builds) |pg| d.artifact(addPlayer(b, pg.target, pg.opts, pg.engine, true), b.fmt("players/{s}", .{pg.name}));
    d.tree(b.path("include/kly"), "include/kly");

    // ---- toolchain: Zig and slangc ----
    var all = true;
    inline for (dist_zig) |z| if (std.mem.eql(u8, z[0], g.name)) {
        if (b.lazyDependency(z[1], .{})) |dep| {
            d.copy(dep.path("."), "toolchain/zig", &zig_trim);
        } else all = false;
    };
    const notices = b.addWriteFiles();
    inline for (dist_slang) |sl| if (std.mem.eql(u8, sl[0], g.name)) {
        if (b.lazyDependency(sl[1], .{})) |dep| {
            if (win) {
                inline for (slang_files_windows) |f| d.file(dep.path(f), "toolchain/slang/" ++ f);
            } else {
                inline for (slang_files_linux) |f| d.file(dep.path(f), "toolchain/slang/" ++ f);
            }
            _ = notices.addCopyFile(dep.path("LICENSE"), "third-party/slang/LICENSE.txt");
            _ = notices.addCopyDirectory(dep.path("LICENSES"), "third-party/slang/LICENSES", .{});
            _ = notices.addCopyDirectory(dep.path("third-party-notices"), "third-party/slang/third-party-notices", .{});
        } else all = false;
    };

    // ---- notices: licenses/ ----
    _ = notices.addCopyFile(b.path("LICENSE"), "LICENSE");
    _ = notices.addCopyFile(b.path("LINKING-EXCEPTION"), "LINKING-EXCEPTION");
    var index: std.ArrayList(u8) = .empty;
    const a = b.allocator;
    index.appendSlice(a, b.fmt(
        \\Klytotech {s}
        \\
        \\Klytotech (https://klytotech.dev) is licensed under the GNU General Public
        \\License version 3 or later (LICENSE) with a linking exception
        \\(LINKING-EXCEPTION) that lets games built with it use any licence.
        \\
        \\This installation includes the following third-party software and fonts.
        \\Their licences are in third-party/.
        \\
        \\Linked into the engine, the editor, the players and every game built:
        \\
        \\
    , .{version})) catch @panic("OOM");
    inline for (player_licenses) |l| {
        _ = notices.addCopyFile(b.dependency(l[0], .{}).path(l[1]), "third-party/" ++ l[0] ++ ".txt");
        index.appendSlice(a, b.fmt("  {s}: {s} ({s}), third-party/{s}.txt\n", .{ l[2], l[3], l[4], l[0] })) catch @panic("OOM");
    }
    inline for (player_notices) |n| {
        _ = notices.addCopyFile(noticePath(b, n[0], n[1]), "third-party/" ++ n[2]);
        index.appendSlice(a, "  " ++ n[3] ++ ", third-party/" ++ n[2] ++ "\n") catch @panic("OOM");
    }
    index.appendSlice(a, "\nLinked into the editor:\n\n") catch @panic("OOM");
    inline for (editor_notices) |l| {
        _ = notices.addCopyFile(b.dependency(l[0], .{}).path(l[1]), "third-party/" ++ l[0] ++ ".txt");
        index.appendSlice(a, b.fmt("  {s}: {s} ({s}), third-party/{s}.txt\n", .{ l[2], l[3], l[4], l[0] })) catch @panic("OOM");
    }
    index.appendSlice(a,
        \\
        \\Bundled tools (in toolchain/):
        \\
        \\  Zig 0.17.1 (https://ziglang.org): MIT, third-party/zig/LICENSE.txt. It
        \\    carries its own notices for what it ships under toolchain/zig/lib:
        \\    LLVM libc++, libc++abi, libunwind and compiler-rt (Apache-2.0 WITH
        \\    LLVM-exception), the mingw-w64 runtime (third-party/zig/mingw-w64.txt),
        \\    glibc and musl headers (third-party/zig/glibc-LICENSES.txt, musl.txt).
        \\    Programs built with Zig (the editor, the players, games' modules) link
        \\    libc++, libc++abi, libunwind and compiler-rt, and on Windows the
        \\    mingw-w64 runtime.
        \\  Slang (https://github.com/shader-slang/slang): Apache-2.0 WITH
        \\    LLVM-exception, third-party/slang/ (with the notices of glslang,
        \\    SPIRV-Tools and the other libraries it includes).
        \\
        \\Content: the example project and the starter content packs credit their
        \\art in CREDITS.md (at the root of this installation) and in
        \\share/klytotech/packs/CREDITS.md. The KayKit packs by Kay Lousberg are
        \\CC0 1.0.
        \\
    ) catch @panic("OOM");
    _ = notices.add("THIRD-PARTY-NOTICES.txt", index.items);
    inline for (dist_zig) |z| if (std.mem.eql(u8, z[0], g.name)) {
        if (b.lazyDependency(z[1], .{})) |dep| {
            _ = notices.addCopyFile(dep.path("LICENSE"), "third-party/zig/LICENSE.txt");
            _ = notices.addCopyFile(dep.path("lib/libcxx/LICENSE.TXT"), "third-party/zig/llvm-libcxx.txt");
            _ = notices.addCopyFile(dep.path("lib/libc/mingw/COPYING"), "third-party/zig/mingw-w64.txt");
            _ = notices.addCopyFile(dep.path("lib/libc/glibc/LICENSES"), "third-party/zig/glibc-LICENSES.txt");
            _ = notices.addCopyFile(dep.path("lib/libc/musl/COPYRIGHT"), "third-party/zig/musl.txt");
        }
    };
    d.tree(notices.getDirectory(), "licenses");
    d.tree(cfg.licenses, "share/klytotech/licenses");

    // ---- data: character base, Blender script, icons, desktop entry ----
    d.tree(charbase, "share/klytotech/character");
    d.tree(charbase_licences, "share/klytotech/licenses");
    inline for (blender_files) |f| d.file(b.path("tools/blender/" ++ f), "share/klytotech/blender/" ++ f);
    d.tree(b.path("tools/blender/klytotech_kanim"), "share/klytotech/blender/klytotech_kanim");
    d.file(b.path("tools/dist/icons/klytotech.svg"), "share/klytotech/icons/klytotech.svg");
    d.file(b.path("tools/dist/icons/klytotech-256.png"), "share/klytotech/icons/klytotech.png");
    if (win) {
        d.file(b.path("tools/dist/icons/klytotech.ico"), "share/klytotech/icons/klytotech.ico");
    } else {
        d.file(b.path("tools/dist/linux/klytotech.desktop"), "share/applications/dev.klytotech.Editor.desktop");
        d.file(b.path("tools/dist/linux/klytotech-kproj.xml"), "share/mime/packages/dev.klytotech.Editor.xml");
    }
    inline for (.{ "README.md", "CHANGELOG.md", "CREDITS.md", "LICENSE", "LINKING-EXCEPTION" }) |f| d.file(b.path(f), f);

    // ---- the example, with its art ----
    d.copy(b.path("examples/jac"), "examples/jac", &.{ "-x", "gen_jac.c", "-x", "assets/thirdparty", "-x", "builds", "-n", ".klyto", "-n", "settings.user" });
    // The art goes to assets/thirdparty of an empty folder, installed over it.
    const art = b.addRunArtifact(example_gen);
    art.addArg("--art");
    d.tree(art.addOutputDirectoryArg("example-art"), "examples/jac");

    // ---- starter content: share/klytotech/packs/<id>/ ----
    const pack_meta = b.addWriteFiles();
    var credits: std.ArrayList(u8) = .empty;
    credits.appendSlice(a,
        \\# Starter content credits
        \\
        \\The packs here are what File > Add Starter Content copies into a project.
        \\Adding one also adds its credit to the project's CREDITS.md, which a game
        \\build ships in licenses/project/.
        \\
        \\| Pack | Author | License |
        \\| --- | --- | --- |
        \\| Klytotech architecture kit (the example's walls, floors, doors, lamps, paintings and their tilesets) | The Klytotech authors | GPL-3.0-or-later with the Klytotech linking exception, like the engine; use it in your games under any licence |
        \\
    ) catch @panic("OOM");
    _ = pack_meta.add("kit/pack.kdl",
        \\pack "kit" title="Klytotech architecture kit" author="The Klytotech authors" license="GPL-3.0-or-later with the Klytotech linking exception" url="https://klytotech.dev" {
        \\    description "The example's interior kit: walls, windows, doors, floors, ceilings, pillars, lamps, paintings and furnishings, with the interior and terrain tilesets."
        \\    credit "Architecture kit (assets/kit/, tilesets/): Klytotech example kit by the Klytotech authors, GPL-3.0-or-later with the Klytotech linking exception (https://klytotech.dev)"
        \\}
        \\
    );
    d.copy(b.path("examples/jac/assets/kit"), "share/klytotech/packs/kit/assets/kit", &.{});
    inline for (.{ "interior.ktiles", "terrain.ktiles" }) |f| d.file(b.path("examples/jac/tilesets/" ++ f), "share/klytotech/packs/kit/tilesets/" ++ f);
    inline for (dist_art_packs) |p| {
        if (b.lazyDependency(p[1], .{})) |dep| {
            art.addPrefixedDirectoryArg(p[1] ++ "=", dep.path(""));
            d.copy(dep.path(p[2]), "share/klytotech/packs/" ++ p[0] ++ "/assets/thirdparty/" ++ p[4], &.{});
            d.file(dep.path(p[3]), "share/klytotech/packs/" ++ p[0] ++ "/assets/thirdparty/" ++ p[4] ++ "/LICENSE.txt");
        } else all = false;
        _ = pack_meta.add(p[0] ++ "/pack.kdl", b.fmt(
            \\pack "{s}" title="{s}" author="{s}" license="{s}" url="{s}" {{
            \\    description "{s}"
            \\    credit "{s} (assets/thirdparty/{s}/): {s}, {s} ({s})"
            \\}}
            \\
        , .{ p[0], p[5], p[6], p[7], p[8], p[9], p[5], p[4], p[6], p[7], p[8] }));
        credits.appendSlice(a, b.fmt("| [{s}]({s}) | {s} | [{s}](https://creativecommons.org/publicdomain/zero/1.0/) |\n", .{ p[5], p[8], p[6], p[7] })) catch @panic("OOM");
    }
    _ = pack_meta.add("CREDITS.md", credits.items);
    d.tree(pack_meta.getDirectory(), "share/klytotech/packs");
    if (!all) step.dependOn(&b.addFail("zig build dist: bundled dependencies are still being fetched").step);
}
