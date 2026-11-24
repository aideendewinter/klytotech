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
//! * imgui         Dear ImGui (docking branch) and its generated C API, cimgui,
//!                 built with zig c++ into one static library (editor only).
//! * editor_shaders  engine/editor/shaders/*.slang, compiled like `shaders`
//!                 into their own table (kly_editor_embedded_shader).
//! * editor_fonts  Inter, JetBrains Mono and Font Awesome (all SIL OFL),
//!                 fetched and embedded as byte arrays by a small host tool
//!                 (third_party/editor/bin2c.c).
//!
//! `zig build sanitize-prep` writes the same lists as a shell file for
//! tools/sanitize.sh, which rebuilds everything with the system compiler.
const std = @import("std");
const shaders = @import("shaders/shaders.zig");
const editor_shaders = @import("engine/editor/shaders/shaders.zig");

/// A set of Slang shaders compiled into one C lookup table.
const ShaderSet = struct {
    dir: []const u8, // where <file>.slang live
    entries: []const shaders.Entry,
    modules: []const []const u8, // modules imported from `dir` (rebuild triggers)
    prefix: []const u8, // symbol prefix of the SPIR-V arrays
    table: []const u8, // generated C file name
    lookup: []const u8, // lookup function name
};

const engine_shader_set = ShaderSet{
    .dir = "shaders",
    .entries = &shaders.entries,
    .modules = &.{},
    .prefix = "kly_spv",
    .table = "kly_shaders.c",
    .lookup = "kly_rhi_embedded_shader",
};
const editor_shader_set = ShaderSet{
    .dir = "engine/editor/shaders",
    .entries = &editor_shaders.entries,
    .modules = &editor_shaders.modules,
    .prefix = "kly_ed_spv",
    .table = "kly_editor_shaders.c",
    .lookup = "kly_editor_embedded_shader",
};

/// Dear ImGui sources (docking branch); cimgui.cpp is the generated C API.
/// imgui_demo.cpp is needed by cimgui (it wraps the demo windows).
const imgui_sources = [_][]const u8{ "imgui.cpp", "imgui_demo.cpp", "imgui_draw.cpp", "imgui_tables.cpp", "imgui_widgets.cpp" };
/// Shared by the ImGui library and every file including cimgui.h. No Win32
/// clipboard/IME or shell calls (the editor provides its own), so the
/// library needs nothing beyond libc++.
pub const imgui_defines = [_][]const u8{ "IMGUI_DISABLE_WIN32_FUNCTIONS", "IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS" };

/// Fonts embedded into the editor: symbol, dependency, path in the package.
const editor_fonts = [_][3][]const u8{
    .{ "kly_font_inter_regular", "font_inter", "extras/ttf/Inter-Regular.ttf" },
    .{ "kly_font_inter_semibold", "font_inter", "extras/ttf/Inter-SemiBold.ttf" },
    .{ "kly_font_jetbrains_mono", "font_jetbrains_mono", "fonts/ttf/JetBrainsMono-Regular.ttf" },
    .{ "kly_font_awesome_solid", "font_awesome", "webfonts/fa-solid-900.ttf" },
};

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
    imgui: ?*std.Build.Step.Compile = null,
    shader_dir: ?std.Build.LazyPath = null,
    editor_shader_dir: ?std.Build.LazyPath = null,
    imgui_include: ?std.Build.LazyPath = null,
    fonts_c: ?std.Build.LazyPath = null,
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
        } else if (std.mem.eql(u8, name, "editor_shaders")) {
            const dir = tp.editorShaderDir() orelse return;
            mod.addCSourceFile(.{ .file = dir.path(b, editor_shader_set.table), .flags = &.{"-std=c17"} });
        } else if (std.mem.eql(u8, name, "imgui")) {
            const lib = tp.imgui orelse blk: {
                const l = tp.staticLib("kly_imgui");
                l.root_module.addIncludePath(tp.imguiInclude());
                for (imgui_defines) |d| l.root_module.addCMacro(d, "1");
                const flags = [_][]const u8{ "-std=c++17", "-fno-exceptions", "-fno-rtti", "-ffp-contract=off", "-w" };
                l.root_module.addCSourceFiles(.{ .root = b.dependency("imgui", .{}).path(""), .files = &imgui_sources, .flags = &flags });
                l.root_module.addCSourceFile(.{ .file = b.dependency("cimgui", .{}).path("cimgui.cpp"), .flags = &flags });
                l.root_module.link_libcpp = true;
                tp.imgui = l;
                break :blk l;
            };
            mod.linkLibrary(lib);
            mod.addIncludePath(b.dependency("cimgui", .{}).path(""));
            for (imgui_defines) |d| mod.addCMacro(d, "1");
            tp.needs_cpp = true;
        } else if (std.mem.eql(u8, name, "editor_fonts")) {
            mod.addCSourceFile(.{ .file = tp.fontsSource(), .flags = &.{"-std=c17"} });
        } else {
            std.debug.panic("unknown third-party dependency '{s}'", .{name});
        }
        if (tp.needs_cpp) mod.link_libcpp = true;
    }

    fn shaderDir(tp: *ThirdParty) ?std.Build.LazyPath {
        if (tp.shader_dir == null) tp.shader_dir = compileShaders(tp.b, engine_shader_set);
        return tp.shader_dir;
    }

    fn editorShaderDir(tp: *ThirdParty) ?std.Build.LazyPath {
        if (tp.editor_shader_dir == null) tp.editor_shader_dir = compileShaders(tp.b, editor_shader_set);
        return tp.editor_shader_dir;
    }

    /// cimgui.cpp includes "./imgui/imgui.h": a directory holding the ImGui
    /// headers under imgui/.
    fn imguiInclude(tp: *ThirdParty) std.Build.LazyPath {
        if (tp.imgui_include) |p| return p;
        const wf = tp.b.addWriteFiles();
        _ = wf.addCopyDirectory(tp.b.dependency("imgui", .{}).path(""), "imgui", .{ .include_extensions = &.{".h"} });
        tp.imgui_include = wf.getDirectory();
        return tp.imgui_include.?;
    }

    /// kly_editor_fonts.c (fonts and the default theme), generated by the bin2c
    /// host tool.
    fn fontsSource(tp: *ThirdParty) std.Build.LazyPath {
        if (tp.fonts_c) |p| return p;
        const b = tp.b;
        const mod = b.createModule(.{ .target = b.graph.host, .optimize = .ReleaseFast, .link_libc = true });
        mod.addCSourceFile(.{ .file = b.path("third_party/editor/bin2c.c"), .flags = &.{"-std=c11"} });
        const exe = b.addExecutable(.{ .name = "kly_bin2c", .root_module = mod });
        const run = b.addRunArtifact(exe);
        const out = run.addOutputFileArg("kly_editor_fonts.c");
        for (editor_fonts) |f| {
            run.addArg(f[0]);
            run.addFileArg(b.dependency(f[1], .{}).path(f[2]));
        }
        // The default theme ships embedded too (the source stays editable text).
        run.addArg("kly_editor_theme_kstyle");
        run.addFileArg(b.path("engine/editor/editor_theme.kstyle"));
        tp.fonts_c = out;
        return out;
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
        const cimgui_root = depRoot(b, "cimgui", "");
        const imgui_root = depRoot(b, "imgui", "");
        // Generated editor pieces are installed under the prefix by this step;
        // tools/sanitize.sh sets kly_prep to that prefix before sourcing.
        appendf(&sh, a, "kly_dep_includes=(\"{s}\" \"{s}\" \"{s}\" \"{s}\" \"{s}\" \"${{kly_prep}}/imgui_include\")\n", .{ vk_inc, volk_root, vma_inc, mo_src, cimgui_root });
        sh.appendSlice(a, "kly_dep_defines=(-DVK_NO_PROTOTYPES=1") catch @panic("OOM");
        for (imgui_defines) |d| appendf(&sh, a, " -D{s}=1", .{d});
        sh.appendSlice(a, ")\n") catch @panic("OOM");
        appendf(&sh, a, "kly_dep_c=(\"{s}/volk.c\" \"${{kly_prep}}/editor_shaders/{s}\" \"${{kly_prep}}/editor_fonts/kly_editor_fonts.c\")\n", .{ volk_root, editor_shader_set.table });
        sh.appendSlice(a, "kly_dep_cxx=(") catch @panic("OOM");
        for (meshopt_sources) |s| appendf(&sh, a, "\"{s}/{s}\" ", .{ mo_src, s });
        for (imgui_sources) |s| appendf(&sh, a, "\"{s}/{s}\" ", .{ imgui_root, s });
        appendf(&sh, a, "\"{s}/cimgui.cpp\" ", .{cimgui_root});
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
        if (tp.editorShaderDir()) |dir| {
            step.dependOn(&b.addInstallDirectory(.{ .source_dir = dir, .install_dir = .prefix, .install_subdir = "editor_shaders" }).step);
        }
        step.dependOn(&b.addInstallDirectory(.{ .source_dir = tp.imguiInclude(), .install_dir = .prefix, .install_subdir = "imgui_include" }).step);
        step.dependOn(&b.addInstallFileWithDir(tp.fontsSource(), .prefix, "editor_fonts/kly_editor_fonts.c").step);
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
fn compileShaders(b: *std.Build, set: ShaderSet) ?std.Build.LazyPath {
    const exe = slangc(b) orelse return null;
    const wf = b.addWriteFiles();
    var table: std.ArrayList(u8) = .empty;
    const a = b.allocator;
    table.appendSlice(a,
        \\/* Generated by build_deps.zig: SPIR-V for every entry point of a shader set. */
        \\#include <stddef.h>
        \\#include <stdint.h>
        \\#include <string.h>
        \\
    ) catch @panic("OOM");
    for (set.entries) |e| {
        const sym = b.fmt("{s}_{s}_{s}", .{ set.prefix, e.file, e.entry });
        const run = std.Build.Step.Run.create(b, b.fmt("slangc {s}.{s}", .{ e.file, e.entry }));
        run.addFileArg(exe);
        run.addFileArg(b.path(b.fmt("{s}/{s}.slang", .{ set.dir, e.file })));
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
        if (!std.mem.eql(u8, set.dir, "shaders")) run.addPrefixedDirectoryArg("-I", b.path(set.dir));
        run.addArg("-o");
        const out = run.addOutputFileArg(b.fmt("{s}.h", .{sym}));
        for (shaders.modules) |m| run.addFileInput(b.path(b.fmt("shaders/{s}.slang", .{m})));
        for (set.modules) |m| run.addFileInput(b.path(b.fmt("{s}/{s}.slang", .{ set.dir, m })));
        _ = wf.addCopyFile(out, b.fmt("{s}.h", .{sym}));
        appendf(&table, a, "#include \"{s}.h\"\n", .{sym});
    }
    table.appendSlice(a,
        \\
        \\typedef struct KlyShaderBlobEntry { const char *name; const uint32_t *code; size_t size; } KlyShaderBlobEntry;
        \\static const KlyShaderBlobEntry g_shaders[] = {
        \\
    ) catch @panic("OOM");
    for (set.entries) |e| {
        const sym = b.fmt("{s}_{s}_{s}", .{ set.prefix, e.file, e.entry });
        appendf(&table, a, "    {{ \"{s}.{s}\", {s}, sizeof({s}) }},\n", .{ e.file, e.entry, sym, sym });
    }
    table.appendSlice(a,
        \\};
        \\
    ) catch @panic("OOM");
    appendf(&table, a, "const uint32_t *{s}(const char *name, size_t *out_size) {{\n", .{set.lookup});
    table.appendSlice(a,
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
    _ = wf.add(set.table, table.items);
    return wf.getDirectory();
}
