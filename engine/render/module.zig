//! GPU-driven renderer: mesh data, cook-time zone batching and clusters,
//! HLOD baking, GPU culling, the forward path, portal/view math.
pub const name = "render";
pub const files = [_][]const u8{
    "engine/render/render_view.c",
    "engine/render/render_cook.c",
    "engine/render/render_hlod.c",
    "engine/render/render_cull.c",
    "engine/render/render_renderer.c",
};
/// Third-party dependencies (build_deps.zig).
pub const uses = [_][]const u8{"meshoptimizer"};
pub const tests = [_][]const u8{ "render", "render_view" };
