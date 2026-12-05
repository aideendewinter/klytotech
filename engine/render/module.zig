//! GPU-driven renderer: mesh data, cook-time zone batching and clusters,
//! HLOD baking, GPU culling, materials and textures, clustered forward
//! lighting with shadows, post-processing, portal/view math.
pub const name = "render";
pub const files = [_][]const u8{
    "engine/render/render_view.c",
    "engine/render/render_cook.c",
    "engine/render/render_hlod.c",
    "engine/render/render_atlas.c",
    "engine/render/render_cull.c",
    "engine/render/render_renderer.c",
    "engine/render/render_texture.c",
    "engine/render/render_light.c",
    "engine/render/render_frame.c",
    "engine/render/render_post.c",
    "engine/render/render_sky.c",
    "engine/render/render_celestial.c",
    "engine/render/render_effects.c",
    "engine/render/render_ui.c",
    "engine/render/render_assets.c",
    "engine/render/render_material.c",
    "engine/render/render_probes.c",
};
/// Third-party dependencies (build_deps.zig).
pub const uses = [_][]const u8{"meshoptimizer"};
pub const tests = [_][]const u8{ "render", "render_view", "render_full", "render_effects", "render_ui", "render_sky", "render_celestial" };
