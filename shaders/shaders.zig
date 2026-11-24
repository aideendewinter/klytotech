//! Engine shaders compiled with slangc at build time (build_deps.zig).
//! Each entry becomes SPIR-V named "<file>.<entry>", found at runtime with
//! kly_rhi_embedded_shader() / kly_shader_embedded().
pub const Stage = enum { vertex, fragment, compute };
pub const Entry = struct { file: []const u8, entry: []const u8, stage: Stage };

/// Shared modules imported by the shaders below (rebuild triggers).
pub const modules = [_][]const u8{ "bindless" };

pub const entries = [_]Entry{
    .{ .file = "rhi_test", .entry = "cs_fill", .stage = .compute },
    .{ .file = "rhi_test", .entry = "vs_tri", .stage = .vertex },
    .{ .file = "rhi_test", .entry = "fs_tri", .stage = .fragment },
};
