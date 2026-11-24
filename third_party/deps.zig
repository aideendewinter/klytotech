//! Third-party dependencies (fetched through build.zig.zon).
//!
//!   SDL3          castholm/SDL: upstream SDL 3.4 sources with a zig build
//!                 (Linux X11 + Wayland loaded at runtime, Windows native,
//!                 macOS Cocoa; dummy/offscreen drivers for headless runs).
//!   cgltf, stb    header-only; implementation units in third_party/impl/.
//!   miniaudio     single file, device I/O compiled out (SDL owns devices).
//!   meshoptimizer C++ sources behind a C API.
//!
//! Everything except SDL is compiled into one static library,
//! `kly_third_party`, with relaxed warnings and no sanitizer instrumentation
//! (it isn't our code). The engine and every test executable link both.
const std = @import("std");

/// Defines that must match between miniaudio_impl.c and engine/audio.
pub const miniaudio_macros = [_][2][]const u8{
    .{ "MA_NO_DEVICE_IO", "1" },
    .{ "MA_NO_ENCODING", "1" },
    .{ "MA_NO_RESOURCE_MANAGER", "1" },
};

const meshopt_sources = [_][]const u8{
    "allocator.cpp",      "clusterizer.cpp",     "indexanalyzer.cpp", "indexcodec.cpp",
    "indexgenerator.cpp", "meshletcodec.cpp",    "meshletutils.cpp",  "opacitymap.cpp",
    "overdrawoptimizer.cpp", "partition.cpp",    "quantization.cpp",  "rasterizer.cpp",
    "remesher.cpp",       "simplifier.cpp",      "spatialorder.cpp",  "stripifier.cpp",
    "tangentspace.cpp",   "vcacheoptimizer.cpp", "vertexcodec.cpp",   "vertexfilter.cpp",
    "vfetchoptimizer.cpp",
};

pub const Deps = struct {
    sdl: *std.Build.Step.Compile,
    third_party: *std.Build.Step.Compile,
    cgltf: *std.Build.Dependency,
    stb: *std.Build.Dependency,
    miniaudio: *std.Build.Dependency,
    meshopt: *std.Build.Dependency,

    /// Include paths and libraries for a module that uses the deps.
    pub fn use(self: Deps, mod: *std.Build.Module) void {
        self.addIncludes(mod);
        mod.linkLibrary(self.third_party);
        mod.linkLibrary(self.sdl);
    }

    pub fn addIncludes(self: Deps, mod: *std.Build.Module) void {
        mod.addIncludePath(self.cgltf.path(""));
        mod.addIncludePath(self.stb.path(""));
        mod.addIncludePath(self.miniaudio.path(""));
        mod.addIncludePath(self.meshopt.path("src"));
        for (miniaudio_macros) |m| mod.addCMacro(m[0], m[1]);
    }
};

pub fn add(b: *std.Build, target: std.Build.ResolvedTarget, optimize: std.builtin.OptimizeMode) Deps {
    const sdl_dep = b.dependency("sdl", .{
        .target = target,
        .optimize = optimize,
        .preferred_linkage = .static,
    });
    var deps = Deps{
        .sdl = sdl_dep.artifact("SDL3"),
        .third_party = undefined,
        .cgltf = b.dependency("cgltf", .{}),
        .stb = b.dependency("stb", .{}),
        .miniaudio = b.dependency("miniaudio", .{}),
        .meshopt = b.dependency("meshoptimizer", .{}),
    };

    const mod = b.createModule(.{
        .target = target,
        .optimize = optimize,
        .link_libc = true,
        .link_libcpp = true,
        .sanitize_c = .off,
    });
    deps.addIncludes(mod);
    mod.addIncludePath(b.path("include")); // stb allocators use kly/mem.h
    const c_flags = [_][]const u8{ "-std=c11", "-w", "-ffp-contract=off", "-fno-fast-math" };
    mod.addCSourceFiles(.{
        .root = b.path("third_party/impl"),
        .files = &.{ "cgltf_impl.c", "stb_impl.c", "miniaudio_impl.c" },
        .flags = &c_flags,
    });
    mod.addCSourceFiles(.{
        .root = deps.meshopt.path("src"),
        .files = &meshopt_sources,
        .flags = &.{ "-std=c++17", "-w", "-ffp-contract=off", "-fno-exceptions", "-fno-rtti" },
    });
    if (target.result.os.tag != .windows) {
        mod.linkSystemLibrary("pthread", .{});
        mod.linkSystemLibrary("m", .{});
        mod.linkSystemLibrary("dl", .{});
    }
    deps.third_party = b.addLibrary(.{ .name = "kly_third_party", .root_module = mod });
    // Installed with the library for builds outside zig (tools/sanitize.sh).
    const headers = [_]struct { *std.Build.Dependency, []const u8 }{
        .{ deps.cgltf, "cgltf.h" },         .{ deps.stb, "stb_image.h" },
        .{ deps.stb, "stb_image_write.h" }, .{ deps.miniaudio, "miniaudio.h" },
        .{ deps.meshopt, "src/meshoptimizer.h" },
    };
    for (headers) |h| deps.third_party.installHeader(h[0].path(h[1]), std.fs.path.basename(h[1]));
    return deps;
}
