//! Engine shaders compiled with slangc at build time (build_deps.zig).
//! Each entry becomes SPIR-V named "<file>.<entry>", found at runtime with
//! kly_rhi_embedded_shader() / kly_shader_embedded().
pub const Stage = enum { vertex, fragment, compute };
pub const Entry = struct { file: []const u8, entry: []const u8, stage: Stage };

/// Shared modules imported by the shaders below (rebuild triggers).
pub const modules = [_][]const u8{ "bindless", "render_common", "lighting", "kly_material", "material_entries" };

/// Sources embedded as text (kly_shader_source), for the shader-graph
/// materials compiled at runtime against the material contract.
pub const sources = [_][]const u8{ "bindless", "render_common", "lighting", "kly_material", "material_entries" };

pub const entries = [_]Entry{
    .{ .file = "rhi_test", .entry = "cs_fill", .stage = .compute },
    .{ .file = "rhi_test", .entry = "vs_tri", .stage = .vertex },
    .{ .file = "rhi_test", .entry = "fs_tri", .stage = .fragment },
    .{ .file = "cull", .entry = "cs_cull", .stage = .compute },
    .{ .file = "hiz", .entry = "cs_hiz", .stage = .compute },
    .{ .file = "skin", .entry = "cs_skin", .stage = .compute },
    .{ .file = "forward", .entry = "vs_main", .stage = .vertex },
    .{ .file = "forward", .entry = "fs_main", .stage = .fragment },
    .{ .file = "forward", .entry = "fs_depth", .stage = .fragment },
    .{ .file = "forward", .entry = "fs_mask", .stage = .fragment },
    .{ .file = "forward", .entry = "vs_velocity", .stage = .vertex },
    .{ .file = "forward", .entry = "fs_velocity", .stage = .fragment },
    .{ .file = "pbr", .entry = "fs_pbr", .stage = .fragment },
    .{ .file = "material_default", .entry = "vs_main", .stage = .vertex },
    .{ .file = "material_default", .entry = "fs_lit", .stage = .fragment },
    .{ .file = "material_default", .entry = "fs_basic", .stage = .fragment },
    .{ .file = "material_default", .entry = "fs_depth", .stage = .fragment },
    .{ .file = "material_default", .entry = "fs_mask", .stage = .fragment },
    .{ .file = "material_default", .entry = "vs_velocity", .stage = .vertex },
    .{ .file = "material_default", .entry = "fs_velocity", .stage = .fragment },
    .{ .file = "material_default", .entry = "vs_terrain_layer", .stage = .vertex },
    .{ .file = "material_default", .entry = "fs_terrain_layer", .stage = .fragment },
    .{ .file = "clusters", .entry = "cs_clusters", .stage = .compute },
    .{ .file = "post", .entry = "vs_fullscreen", .stage = .vertex },
    .{ .file = "post", .entry = "vs_far", .stage = .vertex },
    .{ .file = "post", .entry = "fs_sky", .stage = .fragment },
    .{ .file = "post", .entry = "fs_taa", .stage = .fragment },
    .{ .file = "post", .entry = "fs_bloom_down", .stage = .fragment },
    .{ .file = "post", .entry = "fs_bloom_up", .stage = .fragment },
    .{ .file = "post", .entry = "fs_tonemap", .stage = .fragment },
    .{ .file = "post", .entry = "fs_fxaa", .stage = .fragment },
    .{ .file = "post", .entry = "fs_outline", .stage = .fragment },
    .{ .file = "effects", .entry = "fs_ao", .stage = .fragment },
    .{ .file = "effects", .entry = "fs_ao_blur", .stage = .fragment },
    .{ .file = "effects", .entry = "cs_fog_inject", .stage = .compute },
    .{ .file = "effects", .entry = "cs_fog_integrate", .stage = .compute },
    .{ .file = "effects", .entry = "fs_fog_apply", .stage = .fragment },
    .{ .file = "effects", .entry = "cs_exposure_histogram", .stage = .compute },
    .{ .file = "effects", .entry = "cs_exposure_adapt", .stage = .compute },
    .{ .file = "effects", .entry = "fs_dof_prepare", .stage = .fragment },
    .{ .file = "effects", .entry = "fs_dof_blur", .stage = .fragment },
    .{ .file = "effects", .entry = "fs_dof_composite", .stage = .fragment },
    .{ .file = "effects", .entry = "fs_motion_blur", .stage = .fragment },
    .{ .file = "upscale", .entry = "fs_easu", .stage = .fragment },
    .{ .file = "upscale", .entry = "fs_rcas", .stage = .fragment },
    .{ .file = "upscale", .entry = "fs_bilinear", .stage = .fragment },
    .{ .file = "upscale", .entry = "fs_temporal", .stage = .fragment },
    .{ .file = "ui", .entry = "vs_ui", .stage = .vertex },
    .{ .file = "ui", .entry = "fs_ui", .stage = .fragment },
    .{ .file = "shift", .entry = "vs_fullscreen", .stage = .vertex },
    .{ .file = "shift", .entry = "fs_composite", .stage = .fragment },
    .{ .file = "portal", .entry = "vs_composite", .stage = .vertex },
    .{ .file = "portal", .entry = "fs_composite", .stage = .fragment },
    .{ .file = "portal", .entry = "vs_blit", .stage = .vertex },
    .{ .file = "portal", .entry = "fs_blit", .stage = .fragment },
    .{ .file = "terrain", .entry = "vs_terrain", .stage = .vertex },
    .{ .file = "terrain", .entry = "fs_terrain", .stage = .fragment },
    .{ .file = "terrain", .entry = "vs_foliage", .stage = .vertex },
    .{ .file = "terrain", .entry = "fs_foliage", .stage = .fragment },
    .{ .file = "terrain", .entry = "fs_terrain_lit", .stage = .fragment },
    .{ .file = "terrain", .entry = "fs_terrain_depth", .stage = .fragment },
    .{ .file = "terrain", .entry = "fs_foliage_lit", .stage = .fragment },
};
