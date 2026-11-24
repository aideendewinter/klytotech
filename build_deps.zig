//! Third-party libraries and engine shaders, kept out of build.zig.
//!
//! Modules declare what they need in their module.zig:
//!
//!   pub const uses = .{ "vulkan", "meshoptimizer", "shaders" };
//!   pub const cxx_files = [_][]const u8{ "engine/rhi/vulkan/vma_impl.cpp" };
//!
//! * vulkan        Vulkan-Headers (fetched, used on every target so the headers
//!                 match volk), volk (loader, compiled as C) and VMA (its C API
//!                 header; the implementation is a module's .cpp file).
//! * meshoptimizer C++ sources built with zig c++, used through its C API.
//! * shaders       shaders/*.slang compiled to SPIR-V with slangc at build time
//!                 and embedded as uint32_t arrays (see shaders/shaders.zig).
//!                 slangc comes from Slang's prebuilt release for the host
//!                 (a lazy dependency), or from PATH on other hosts.
//!
//! `zig build sanitize-prep` writes the same lists as a shell file for
//! tools/sanitize.sh, which rebuilds everything with the system compiler.
const std = @import("std");
const shaders = @import("shaders/shaders.zig");

pub const cxx_flags = [_][]const u8{
    "-std=c++17",
    "-fno-exceptions",
    "-fno-rtti",
    "-ffp-contract=off",
    "-fno-fast-math",
    "-Wno-nullability-completeness",
    "-DVK_NO_PROTOTYPES",
};

const c_flags = [_][]const u8{
    "-std=c11",
    "-ffp-contract=off",
    "-fno-fast-math",
    "-DVK_NO_PROTOTYPES",
};

const meshopt_sources = [_][]const u8{
    "allocator.cpp",      "clusterizer.cpp",       "indexanalyzer.cpp", "indexcodec.cpp",
    "indexgenerator.cpp", "meshletcodec.cpp",      "meshletutils.cpp",  "opacitymap.cpp",
    "overdrawoptimizer.cpp", "partition.cpp",      "quantization.cpp",  "rasterizer.cpp",
    "remesher.cpp",       "simplifier.cpp",     "spatialorder.cpp",      "stripifier.cpp",    "tangentspace.cpp",
    "vcacheoptimizer.cpp", "vertexcodec.cpp",      "vertexfilter.cpp",  "vfetchoptimizer.cpp",
};

pub const ThirdParty = struct {
    b: *std.Build,
    target: std.Build.ResolvedTarget,
    optimize: std.builtin.OptimizeMode,
    vulkan: ?*std.Build.Step.Compile = null,
    meshopt: ?*std.Build.Step.Compile = null,
    shader_dir: ?std.Build.LazyPath = null,
    needs_cpp: bool = false,

    pub fn init(b: *std.Build, target: std.Build.ResolvedTarget, optimize: std.builtin.OptimizeMode) ThirdParty {
        return .{ .b = b, .target = target, .optimize = optimize };
    }

    /// Adds the named dependency to `mod` (the engine library module).
    pub fn use(tp: *ThirdParty, mod: *std.Build.Module, name: []const u8) void {
        const b = tp.b;
        if (std.mem.eql(u8, name, "vulkan")) {
            const lib = tp.vulkan orelse blk: {
                const l = tp.staticLib("kly_vulkan");
                l.root_module.addIncludePath(b.dependency("vulkan_headers", .{}).path("include"));
                l.root_module.addCSourceFile(.{ .file = b.dependency("volk", .{}).path("volk.c"), .flags = &c_flags });
                tp.vulkan = l;
                break :blk l;
            };
            mod.linkLibrary(lib);
            mod.addIncludePath(b.dependency("vulkan_headers", .{}).path("include"));
            mod.addIncludePath(b.dependency("volk", .{}).path(""));
            mod.addIncludePath(b.dependency("vma", .{}).path("include"));
            mod.addCMacro("VK_NO_PROTOTYPES", "1");
            tp.needs_cpp = true; // VMA implementation
        } else if (std.mem.eql(u8, name, "meshoptimizer")) {
            const lib = tp.meshopt orelse blk: {
                const l = tp.staticLib("kly_meshopt");
                const src = b.dependency("meshoptimizer", .{}).path("src");
                l.root_module.addCSourceFiles(.{ .root = src, .files = &meshopt_sources, .flags = &cxx_flags });
                l.root_module.link_libcpp = true;
                tp.meshopt = l;
                break :blk l;
            };
            mod.linkLibrary(lib);
            mod.addIncludePath(b.dependency("meshoptimizer", .{}).path("src"));
            tp.needs_cpp = true;
        } else if (std.mem.eql(u8, name, "shaders")) {
            const dir = tp.shaderDir() orelse return; // lazy slangc still being fetched
            mod.addIncludePath(dir);
            mod.addCSourceFile(.{ .file = dir.path(b, "kly_shaders.c"), .flags = &.{"-std=c17"} });
        } else {
            std.debug.panic("unknown third-party dependency '{s}'", .{name});
        }
        if (tp.needs_cpp) mod.link_libcpp = true;
    }

    fn shaderDir(tp: *ThirdParty) ?std.Build.LazyPath {
        if (tp.shader_dir == null) tp.shader_dir = compileShaders(tp.b);
        return tp.shader_dir;
    }

    fn staticLib(tp: *ThirdParty, name: []const u8) *std.Build.Step.Compile {
        const b = tp.b;
        const mod = b.createModule(.{ .target = tp.target, .optimize = tp.optimize, .link_libc = true });
        return b.addLibrary(.{ .name = name, .root_module = mod });
    }

    /// `zig build sanitize-prep --prefix DIR` writes DIR/deps.sh (include
    /// directories and third-party sources) and DIR/shaders/ for
    /// tools/sanitize.sh.
    pub fn addSanitizePrep(tp: *ThirdParty) void {
        const b = tp.b;
        const step = b.step("sanitize-prep", "Write third-party paths for tools/sanitize.sh");
        var sh: std.ArrayList(u8) = .empty;
        const a = b.allocator;
        sh.appendSlice(a, "# Generated by zig build sanitize-prep.\n") catch @panic("OOM");
        const vk_inc = depRoot(b, "vulkan_headers", "include");
        const volk_root = depRoot(b, "volk", "");
        const vma_inc = depRoot(b, "vma", "include");
        const mo_src = depRoot(b, "meshoptimizer", "src");
        appendf(&sh, a, "kly_dep_includes=(\"{s}\" \"{s}\" \"{s}\" \"{s}\")\n", .{ vk_inc, volk_root, vma_inc, mo_src });
        appendf(&sh, a, "kly_dep_defines=(-DVK_NO_PROTOTYPES=1)\n", .{});
        appendf(&sh, a, "kly_dep_c=(\"{s}/volk.c\")\n", .{volk_root});
        sh.appendSlice(a, "kly_dep_cxx=(") catch @panic("OOM");
        for (meshopt_sources) |s| appendf(&sh, a, "\"{s}/{s}\" ", .{ mo_src, s });
        sh.appendSlice(a, ")\n") catch @panic("OOM");
        const wf = b.addWriteFiles();
        const env = wf.add("deps.sh", sh.items);
        step.dependOn(&b.addInstallFile(env, "deps.sh").step);
        if (tp.shaderDir()) |dir| {
            step.dependOn(&b.addInstallDirectory(.{
                .source_dir = dir,
                .install_dir = .prefix,
                .install_subdir = "shaders",
            }).step);
        }
    }
};

fn appendf(list: *std.ArrayList(u8), a: std.mem.Allocator, comptime fmt: []const u8, args: anytype) void {
    list.print(a, fmt, args) catch @panic("OOM");
}

/// Absolute source directory of a fetched dependency (configure time).
fn depRoot(b: *std.Build, name: []const u8, sub: []const u8) []const u8 {
    const r = b.dependency(name, .{}).builder.root;
    const dir = r.root_dir.path orelse ".";
    const base = b.pathJoin(&.{ dir, r.sub_path });
    const abs = if (std.fs.path.isAbsolute(base)) base else b.pathJoin(&.{ absRoot(b), base });
    return if (sub.len == 0) abs else b.pathJoin(&.{ abs, sub });
}

/// Absolute directory of the root project (where build.zig lives).
fn absRoot(b: *std.Build) []const u8 {
    const r = b.root;
    const dir = r.root_dir.path orelse ".";
    const base = b.pathJoin(&.{ dir, r.sub_path });
    if (std.fs.path.isAbsolute(base)) return base;
    const cwd = b.graph.environ_map.get("PWD") orelse ".";
    return b.pathJoin(&.{ cwd, base });
}

/// The slangc executable for the host: the prebuilt release when one exists
/// for this host, otherwise `slangc` from PATH.
fn slangc(b: *std.Build) ?std.Build.LazyPath {
    const host = b.graph.host.result;
    const pkg: ?[]const u8 = switch (host.os.tag) {
        .linux => if (host.cpu.arch == .x86_64) "slang_linux_x86_64" else null,
        .windows => if (host.cpu.arch == .x86_64) "slang_windows_x86_64" else null,
        else => null,
    };
    if (pkg) |name| {
        const dep = b.lazyDependency(name, .{}) orelse return null;
        return dep.path(if (host.os.tag == .windows) "bin/slangc.exe" else "bin/slangc");
    }
    const found = b.findProgram(.{ .names = &.{"slangc"} }) orelse
        std.debug.panic("no prebuilt Slang for this host and slangc is not on PATH", .{});
    return .{ .cwd_relative = found };
}

/// Compiles every entry point in shaders/shaders.zig to SPIR-V embedded as a
/// C array, plus kly_shaders.c with the name -> code table. Returns the
/// directory holding them.
fn compileShaders(b: *std.Build) ?std.Build.LazyPath {
    const exe = slangc(b) orelse return null;
    const wf = b.addWriteFiles();
    var table: std.ArrayList(u8) = .empty;
    const a = b.allocator;
    table.appendSlice(a,
        \\/* Generated by build_deps.zig: SPIR-V for every engine shader entry point. */
        \\#include <stddef.h>
        \\#include <stdint.h>
        \\#include <string.h>
        \\
    ) catch @panic("OOM");
    for (shaders.entries) |e| {
        const sym = b.fmt("kly_spv_{s}_{s}", .{ e.file, e.entry });
        const run = std.Build.Step.Run.create(b, b.fmt("slangc {s}.{s}", .{ e.file, e.entry }));
        run.addFileArg(exe);
        run.addFileArg(b.path(b.fmt("shaders/{s}.slang", .{e.file})));
        run.addArgs(&.{
            "-target",                "spirv",
            "-entry",                 e.entry,
            "-stage",                 @tagName(e.stage),
            "-O2",                    "-matrix-layout-column-major",
            "-source-embed-style",    "u32",
            "-source-embed-language", "c",
            "-source-embed-name",     sym,
        });
        run.addPrefixedDirectoryArg("-I", b.path("shaders"));
        run.addArg("-o");
        const out = run.addOutputFileArg(b.fmt("{s}.h", .{sym}));
        for (shaders.modules) |m| run.addFileInput(b.path(b.fmt("shaders/{s}.slang", .{m})));
        _ = wf.addCopyFile(out, b.fmt("{s}.h", .{sym}));
        appendf(&table, a, "#include \"{s}.h\"\n", .{sym});
    }
    table.appendSlice(a,
        \\
        \\typedef struct KlyShaderBlobEntry { const char *name; const uint32_t *code; size_t size; } KlyShaderBlobEntry;
        \\static const KlyShaderBlobEntry g_shaders[] = {
        \\
    ) catch @panic("OOM");
    for (shaders.entries) |e| {
        const sym = b.fmt("kly_spv_{s}_{s}", .{ e.file, e.entry });
        appendf(&table, a, "    {{ \"{s}.{s}\", {s}, sizeof({s}) }},\n", .{ e.file, e.entry, sym, sym });
    }
    table.appendSlice(a,
        \\};
        \\
        \\const uint32_t *kly_rhi_embedded_shader(const char *name, size_t *out_size) {
        \\    for (size_t i = 0; i < sizeof(g_shaders) / sizeof(g_shaders[0]); i++) {
        \\        if (strcmp(g_shaders[i].name, name) == 0) {
        \\            if (out_size) *out_size = g_shaders[i].size;
        \\            return g_shaders[i].code;
        \\        }
        \\    }
        \\    if (out_size) *out_size = 0;
        \\    return NULL;
        \\}
        \\
    ) catch @panic("OOM");
    _ = wf.add("kly_shaders.c", table.items);
    return wf.getDirectory();
}
