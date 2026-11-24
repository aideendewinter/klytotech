//! Editor-only shaders, compiled like the engine's (build_deps.zig) into
//! their own table, found at runtime with kly_editor_embedded_shader().
const engine = @import("../../../shaders/shaders.zig");

/// Modules in this directory imported by the shaders below.
pub const modules = [_][]const u8{};

pub const entries = [_]engine.Entry{
    .{ .file = "imgui", .entry = "vs_imgui", .stage = .vertex },
    .{ .file = "imgui", .entry = "fs_imgui", .stage = .fragment },
    .{ .file = "imgui", .entry = "vs_blit", .stage = .vertex },
    .{ .file = "imgui", .entry = "fs_blit", .stage = .fragment },
    .{ .file = "imgui", .entry = "fs_thumb", .stage = .fragment },
    .{ .file = "tiers", .entry = "vs_tiers", .stage = .vertex },
    .{ .file = "tiers", .entry = "fs_tiers", .stage = .fragment },
};
