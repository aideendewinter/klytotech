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
//! * editor_fonts  Inter SemiBold, JetBrains Mono and Font Awesome (all SIL
//!                 OFL), fetched and embedded as byte arrays by a small host
//!                 tool (third_party/editor/bin2c.c).
//! * ui_font       Inter Regular (SIL OFL), embedded the same way into the
//!                 engine: kgui's default text face when a game ships no
//!                 fonts (kly_text_default_font), and the editor's UI text.
//! * text          FreeType (outlines and reference rasterisation), HarfBuzz
//!                 (shaping, built from its amalgamated harfbuzz.cc) and
//!                 SheenBidi (UAX #9), compiled into one static library,
//!                 `kly_text_deps`, always optimised and without sanitizer
//!                 instrumentation (third-party code). HarfBuzz and FreeType
//!                 allocate through kly_alloc (hb_*_impl hooks and FT_Memory
//!                 live in engine/text), SheenBidi through its allocator API.
//!
//! Test suites may declare `pub const test_uses` (see useTest):
//!
//! * test_fonts    OFL fonts fetched as lazy dependencies (Source Sans 3,
//!                 Noto Sans Arabic, Noto Sans Hebrew), embedded into the test
//!                 executable with .incbin so no font binaries are committed.
//! * text_includes FreeType/HarfBuzz include paths, for tests of engine/text
//!                 internals.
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
    sources: []const []const u8 = &.{}, // modules also embedded as text (kly_shader_source)
};

const engine_shader_set = ShaderSet{
    .dir = "shaders",
    .entries = &shaders.entries,
    .modules = &.{},
    .prefix = "kly_spv",
    .table = "kly_shaders.c",
    .lookup = "kly_rhi_embedded_shader",
    .sources = &shaders.sources,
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
/// library needs nothing beyond libc++. No obsolete API either: cimgui.h
/// is generated without it, and with it ImGuiIO has fields the C structs
/// lack, which moves every ImGuiContext field after it (C code reading
/// igGetCurrentContext()->... would read and write the wrong memory).
pub const imgui_defines = [_][]const u8{ "IMGUI_DISABLE_WIN32_FUNCTIONS", "IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS", "IMGUI_DISABLE_OBSOLETE_FUNCTIONS" };

/// Fonts embedded into the editor: symbol, dependency, path in the package.
/// Inter Regular is the engine's (ui_font); the editor links it from there.
const editor_fonts = [_][3][]const u8{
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
    /// The mode the third-party static libraries are built in (build.zig's
    /// -Ddeps-optimize), whatever the engine's.
    optimize: std.builtin.OptimizeMode,
    vulkan: ?*std.Build.Step.Compile = null,
    meshopt: ?*std.Build.Step.Compile = null,
    imgui: ?*std.Build.Step.Compile = null,
    shader_dir: ?std.Build.LazyPath = null,
    editor_shader_dir: ?std.Build.LazyPath = null,
    imgui_include: ?std.Build.LazyPath = null,
    fonts_c: ?std.Build.LazyPath = null,
    ui_font_c: ?std.Build.LazyPath = null,
    bin2c: ?*std.Build.Step.Compile = null,
    text: ?*std.Build.Step.Compile = null,
    text_cfg: ?std.Build.LazyPath = null,
    test_fonts: ?std.Build.LazyPath = null,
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
        } else if (std.mem.eql(u8, name, "text")) {
            mod.linkLibrary(tp.textLib());
            tp.addTextIncludes(mod);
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
        } else if (std.mem.eql(u8, name, "ui_font")) {
            mod.addCSourceFile(.{ .file = tp.uiFontSource(), .flags = &.{"-std=c17"} });
        } else {
            std.debug.panic("unknown third-party dependency '{s}'", .{name});
        }
        if (tp.needs_cpp) mod.link_libcpp = true;
    }

    /// Adds what a test suite's module declares in `test_uses`.
    pub fn useTest(tp: *ThirdParty, mod: *std.Build.Module, name: []const u8) void {
        if (std.mem.eql(u8, name, "test_fonts")) {
            const file = tp.testFonts() orelse return; // lazy fonts still being fetched
            mod.addCSourceFile(.{ .file = file, .flags = &.{"-std=c17"} });
        } else if (std.mem.eql(u8, name, "text_includes")) {
            tp.addTextIncludes(mod); // white-box tests of engine/text internals
        } else {
            std.debug.panic("unknown test dependency '{s}'", .{name});
        }
    }

    fn addTextIncludes(tp: *ThirdParty, mod: *std.Build.Module) void {
        const b = tp.b;
        mod.addIncludePath(tp.textConfig());
        mod.addIncludePath(b.dependency("freetype", .{}).path("include"));
        mod.addIncludePath(b.dependency("harfbuzz", .{}).path("src"));
        mod.addIncludePath(b.dependency("sheenbidi", .{}).path("Headers"));
        for (text_macros) |m| mod.addCMacro(m[0], m[1]);
    }

    /// FreeType configuration headers: the module list and options we build with.
    fn textConfig(tp: *ThirdParty) std.Build.LazyPath {
        if (tp.text_cfg) |p| return p;
        const wf = tp.b.addWriteFiles();
        _ = wf.add("kly_ftmodule.h", ft_module_h);
        _ = wf.add("kly_ftoption.h", ft_option_h);
        tp.text_cfg = wf.getDirectory();
        return tp.text_cfg.?;
    }

    fn textLib(tp: *ThirdParty) *std.Build.Step.Compile {
        if (tp.text) |l| return l;
        const b = tp.b;
        // Third-party: always optimised (HarfBuzz at -O0 makes every shaping
        // test slow) and never instrumented.
        const mod = b.createModule(.{
            .target = tp.target,
            .optimize = .ReleaseFast,
            .link_libc = true,
            .link_libcpp = true, // libc++ headers for HarfBuzz; it uses no C++ runtime
            .sanitize_c = .off,
        });
        tp.addTextIncludes(mod);
        const ft = b.dependency("freetype", .{});
        mod.addCSourceFiles(.{ .root = ft.path("src"), .files = &ft_sources, .flags = &ft_flags });
        const hb = b.dependency("harfbuzz", .{});
        var hb_flags: std.ArrayList([]const u8) = .empty;
        hb_flags.appendSlice(b.allocator, &hb_cxx_flags) catch @panic("OOM");
        if (tp.target.result.os.tag != .windows) hb_flags.append(b.allocator, "-DHAVE_PTHREAD=1") catch @panic("OOM");
        mod.addCSourceFile(.{ .file = hb.path("src/harfbuzz.cc"), .flags = hb_flags.items });
        const sb = b.dependency("sheenbidi", .{});
        mod.addIncludePath(sb.path("Source"));
        mod.addCSourceFile(.{ .file = sb.path("Source/SheenBidi.c"), .flags = &sb_flags });
        const l = b.addLibrary(.{ .name = "kly_text_deps", .root_module = mod });
        tp.text = l;
        return l;
    }

    /// kly_test_fonts.c: the test fonts as .incbin blobs. Null while the lazy
    /// font packages are still being fetched.
    fn testFonts(tp: *ThirdParty) ?std.Build.LazyPath {
        if (tp.test_fonts) |p| return p;
        const b = tp.b;
        var src: std.ArrayList(u8) = .empty;
        const a = b.allocator;
        src.appendSlice(a, test_fonts_prelude) catch @panic("OOM");
        for (test_fonts) |f| {
            const root = lazyDepRoot(b, f.dep) orelse return null;
            // Forward slashes: the path sits in a C string and then in the
            // assembler's .incbin string, where a Windows backslash would be
            // read as an escape by both.
            const path = b.pathJoin(&.{ root, f.file });
            std.mem.replaceScalar(u8, path, '\\', '/');
            appendf(&src, a, "KLY_FONT({s}, \"{s}\");\n", .{ f.sym, path });
        }
        const wf = b.addWriteFiles();
        tp.test_fonts = wf.add("kly_test_fonts.c", src.items);
        return tp.test_fonts;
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

    /// kly_editor_fonts.c (fonts, the default theme, the script API header
    /// and its docs page), generated by the bin2c
    /// host tool.
    fn bin2cExe(tp: *ThirdParty) *std.Build.Step.Compile {
        if (tp.bin2c) |e| return e;
        const b = tp.b;
        const mod = b.createModule(.{ .target = b.graph.host, .optimize = .ReleaseFast, .link_libc = true });
        mod.addCSourceFile(.{ .file = b.path("third_party/editor/bin2c.c"), .flags = &.{"-std=c11"} });
        tp.bin2c = b.addExecutable(.{ .name = "kly_bin2c", .root_module = mod });
        return tp.bin2c.?;
    }

    /// kly_ui_font.c: Inter Regular, the engine's default UI face.
    fn uiFontSource(tp: *ThirdParty) std.Build.LazyPath {
        if (tp.ui_font_c) |p| return p;
        const b = tp.b;
        const run = b.addRunArtifact(tp.bin2cExe());
        const out = run.addOutputFileArg("kly_ui_font.c");
        run.addArg("kly_font_inter_regular");
        run.addFileArg(b.dependency("font_inter", .{}).path("extras/ttf/Inter-Regular.ttf"));
        tp.ui_font_c = out;
        return out;
    }

    fn fontsSource(tp: *ThirdParty) std.Build.LazyPath {
        if (tp.fonts_c) |p| return p;
        const b = tp.b;
        const run = b.addRunArtifact(tp.bin2cExe());
        const out = run.addOutputFileArg("kly_editor_fonts.c");
        for (editor_fonts) |f| {
            run.addArg(f[0]);
            run.addFileArg(b.dependency(f[1], .{}).path(f[2]));
        }
        // The default theme ships embedded too (the source stays editable text).
        run.addArg("kly_editor_theme_kstyle");
        run.addFileArg(b.path("engine/editor/editor_theme.kstyle"));
        // The code editor's script API help and offline docs: the header and
        // page of this checkout, so they always match the engine.
        run.addArg("kly_editor_script_h");
        run.addFileArg(b.path("include/kly/script.h"));
        run.addArg("kly_editor_scripting_md");
        run.addFileArg(b.path("docs/scripting.md"));
        tp.fonts_c = out;
        return out;
    }

    fn staticLib(tp: *ThirdParty, name: []const u8) *std.Build.Step.Compile {
        const b = tp.b;
        // Third-party: not instrumented (like the text stack and the media
        // libraries).
        const mod = b.createModule(.{ .target = tp.target, .optimize = tp.optimize, .link_libc = true, .sanitize_c = .off });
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
        const ft_inc = depRoot(b, "freetype", "include");
        const hb_src = depRoot(b, "harfbuzz", "src");
        const sb_inc = depRoot(b, "sheenbidi", "Headers");
        // Paths under the prep prefix use $kly_prep (set by tools/sanitize.sh).
        appendf(&sh, a, "kly_dep_includes=(\"{s}\" \"{s}\" \"{s}\" \"{s}\" \"{s}\" \"{s}\" \"{s}\" \"$kly_prep/text\" \"{s}\" \"$kly_prep/imgui_include\")\n", .{ vk_inc, volk_root, vma_inc, mo_src, ft_inc, hb_src, sb_inc, cimgui_root });
        sh.appendSlice(a, "kly_dep_defines=(-DVK_NO_PROTOTYPES=1") catch @panic("OOM");
        for (text_macros) |m| appendf(&sh, a, " '-D{s}={s}'", .{ m[0], m[1] });
        for (imgui_defines) |d| appendf(&sh, a, " -D{s}=1", .{d});
        appendf(&sh, a, " '-DKLY_VERSION_STRING=\"{s}\"'", .{@import("build.zig.zon").version});
        sh.appendSlice(a, ")\n") catch @panic("OOM");
        appendf(&sh, a, "kly_dep_c=(\"{s}/volk.c\" \"$kly_prep/text/kly_test_fonts.c\" \"$kly_prep/editor_shaders/{s}\" \"$kly_prep/editor_fonts/kly_editor_fonts.c\" \"$kly_prep/editor_fonts/kly_ui_font.c\")\n", .{ volk_root, editor_shader_set.table });
        // Linked uninstrumented, like the media libraries.
        sh.appendSlice(a, "kly_dep_libs=(\"$kly_prep/lib/libkly_text_deps.a\")\n") catch @panic("OOM");
        step.dependOn(&b.addInstallArtifact(tp.textLib(), .{}).step);
        step.dependOn(&b.addInstallDirectory(.{ .source_dir = tp.textConfig(), .install_dir = .prefix, .install_subdir = "text" }).step);
        if (tp.testFonts()) |f| step.dependOn(&b.addInstallFile(f, "text/kly_test_fonts.c").step);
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
        step.dependOn(&b.addInstallFileWithDir(tp.uiFontSource(), .prefix, "editor_fonts/kly_ui_font.c").step);
    }
};

fn appendf(list: *std.ArrayList(u8), a: std.mem.Allocator, comptime fmt: []const u8, args: anytype) void {
    list.print(a, fmt, args) catch @panic("OOM");
}

/// Defines shared by the text libraries and the code that includes their
/// headers (so both see the same FreeType configuration).
const text_macros = [_][2][]const u8{
    .{ "FT_CONFIG_MODULES_H", "<kly_ftmodule.h>" },
    .{ "FT_CONFIG_OPTIONS_H", "<kly_ftoption.h>" },
};

const ft_sources = [_][]const u8{
    "base/ftsystem.c",     "base/ftinit.c",       "base/ftdebug.c",  "base/ftbase.c",
    "base/ftbbox.c",       "base/ftglyph.c",      "base/ftbitmap.c", "base/ftmm.c",
    "sfnt/sfnt.c",         "truetype/truetype.c", "cff/cff.c",       "psaux/psaux.c",
    "pshinter/pshinter.c", "psnames/psnames.c",   "smooth/smooth.c",
};

const ft_flags = [_][]const u8{ "-std=c11", "-w", "-ffp-contract=off", "-fno-fast-math", "-DFT2_BUILD_LIBRARY" };
const sb_flags = [_][]const u8{
    "-std=c11",         "-w",                                 "-ffp-contract=off", "-fno-fast-math",
    "-DSB_CONFIG_UNITY", "-DSB_CONFIG_DISABLE_SCRATCH_MEMORY",
};
// HarfBuzz allocates through hooks defined in engine/text/text.c. No
// exceptions, RTTI or thread-safe statics, so it needs no C++ runtime.
const hb_cxx_flags = [_][]const u8{
    "-std=c++17",                     "-w",                               "-ffp-contract=off",
    "-fno-fast-math",                 "-fno-exceptions",                  "-fno-rtti",
    "-fno-threadsafe-statics",        "-fvisibility-inlines-hidden",      "-Dhb_malloc_impl=kly_hb_malloc",
    "-Dhb_calloc_impl=kly_hb_calloc", "-Dhb_realloc_impl=kly_hb_realloc", "-Dhb_free_impl=kly_hb_free",
};

/// FreeType drivers: TrueType and CFF outlines (sfnt container), plus the
/// smooth rasteriser for reference coverage. No hinting is used.
const ft_module_h =
    \\FT_USE_MODULE( FT_Driver_ClassRec, tt_driver_class )
    \\FT_USE_MODULE( FT_Driver_ClassRec, cff_driver_class )
    \\FT_USE_MODULE( FT_Module_Class, psaux_module_class )
    \\FT_USE_MODULE( FT_Module_Class, psnames_module_class )
    \\FT_USE_MODULE( FT_Module_Class, pshinter_module_class )
    \\FT_USE_MODULE( FT_Module_Class, sfnt_module_class )
    \\FT_USE_MODULE( FT_Renderer_Class, ft_smooth_renderer_class )
    \\
;

/// FreeType's default options minus compressed formats (no zlib), Mac
/// resource forks and the FREETYPE_PROPERTIES environment variable (output
/// must not depend on the environment).
const ft_option_h =
    \\#ifndef KLY_FTOPTION_H
    \\#define KLY_FTOPTION_H
    \\#include <freetype/config/ftoption.h>
    \\#undef FT_CONFIG_OPTION_USE_LZW
    \\#undef FT_CONFIG_OPTION_USE_ZLIB
    \\#undef FT_CONFIG_OPTION_MAC_FONTS
    \\#undef FT_CONFIG_OPTION_GUESSING_EMBEDDED_RFORK
    \\#undef FT_CONFIG_OPTION_ENVIRONMENT_PROPERTIES
    \\#endif
    \\
;

const test_fonts_prelude =
    \\/* Generated by build_deps.zig: OFL test fonts embedded with .incbin.
    \\ * Each font spans <sym>[] up to <sym>_end[]. */
    \\#define KLY_STR2(x) #x
    \\#define KLY_STR(x) KLY_STR2(x)
    \\#if defined(_WIN32)
    \\#define KLY_RODATA ".section .rdata,\"dr\"\n"
    \\#elif defined(__APPLE__)
    \\#define KLY_RODATA ".const\n"
    \\#else
    \\#define KLY_RODATA ".section .rodata\n"
    \\#endif
    \\#define KLY_SYM(s) KLY_STR(__USER_LABEL_PREFIX__) #s
    \\#define KLY_FONT(s, path) \
    \\    __asm__(KLY_RODATA ".globl " KLY_SYM(s) "\n.balign 16\n" KLY_SYM(s) ":\n.incbin \"" path \
    \\            "\"\n.globl " KLY_SYM(s##_end) "\n" KLY_SYM(s##_end) ":\n.byte 0\n.text\n")
    \\
;

const TestFont = struct { sym: []const u8, dep: []const u8, file: []const u8 };
const test_fonts = [_]TestFont{
    .{ .sym = "kly_test_font_latin", .dep = "source_sans", .file = "OTF/SourceSans3-Regular.otf" },
    .{ .sym = "kly_test_font_arabic", .dep = "noto_sans_arabic", .file = "NotoSansArabic/unhinted/ttf/NotoSansArabic-Regular.ttf" },
    .{ .sym = "kly_test_font_hebrew", .dep = "noto_sans_hebrew", .file = "NotoSansHebrew/unhinted/ttf/NotoSansHebrew-Regular.ttf" },
};

/// Absolute root of a lazy dependency, or null while it is being fetched.
fn lazyDepRoot(b: *std.Build, name: []const u8) ?[]const u8 {
    const dep = b.lazyDependency(name, .{}) orelse return null;
    const r = dep.builder.root;
    const dir = r.root_dir.path orelse ".";
    const base = b.pathJoin(&.{ dir, r.sub_path });
    return if (std.fs.path.isAbsolute(base)) base else b.pathJoin(&.{ absRoot(b), base });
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
pub fn slangc(b: *std.Build) ?std.Build.LazyPath {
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
    if (set.sources.len > 0) {
        // Module sources as text, for shaders compiled at runtime against
        // them (shader-graph materials): bin2c arrays plus a lookup by name.
        const mod = b.createModule(.{ .target = b.graph.host, .optimize = .ReleaseFast, .link_libc = true });
        mod.addCSourceFile(.{ .file = b.path("third_party/editor/bin2c.c"), .flags = &.{"-std=c11"} });
        const bin2c = b.addExecutable(.{ .name = "kly_bin2c_shaders", .root_module = mod });
        const run = b.addRunArtifact(bin2c);
        const inc = run.addOutputFileArg("kly_shader_sources.inc");
        for (set.sources) |src| {
            run.addArg(b.fmt("kly_slang_src_{s}", .{src}));
            run.addFileArg(b.path(b.fmt("{s}/{s}.slang", .{ set.dir, src })));
        }
        _ = wf.addCopyFile(inc, "kly_shader_sources.inc");
        table.appendSlice(a,
            \\
            \\#include "kly_shader_sources.inc"
            \\typedef struct KlyShaderSourceEntry { const char *name; const unsigned char *text; const size_t *size; } KlyShaderSourceEntry;
            \\static const KlyShaderSourceEntry g_sources[] = {
            \\
        ) catch @panic("OOM");
        for (set.sources) |src| appendf(&table, a, "    {{ \"{s}\", kly_slang_src_{s}, &kly_slang_src_{s}_size }},\n", .{ src, src, src });
        table.appendSlice(a,
            \\};
            \\const char *kly_shader_source(const char *name, size_t *out_size) {
            \\    for (size_t i = 0; i < sizeof(g_sources) / sizeof(g_sources[0]); i++) {
            \\        if (strcmp(g_sources[i].name, name) == 0) {
            \\            if (out_size) *out_size = *g_sources[i].size;
            \\            return (const char *)g_sources[i].text;
            \\        }
            \\    }
            \\    if (out_size) *out_size = 0;
            \\    return NULL;
            \\}
            \\
        ) catch @panic("OOM");
    }
    _ = wf.add(set.table, table.items);
    return wf.getDirectory();
}
