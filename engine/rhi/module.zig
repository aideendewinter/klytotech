//! Rendering hardware interface: backend-neutral API, render graph, and the
//! Vulkan backend (engine/rhi/vulkan/).
pub const name = "rhi";
pub const files = [_][]const u8{
    "engine/rhi/rhi_common.c",
    "engine/rhi/render_graph.c",
    "engine/rhi/vulkan/vk_device.c",
    "engine/rhi/vulkan/vk_resources.c",
    "engine/rhi/vulkan/vk_cmd.c",
    "engine/rhi/vulkan/vk_pipeline.c",
    "engine/rhi/vulkan/vk_swapchain.c",
    "engine/rhi/vulkan/vk_graph.c",
};
/// Compiled as C++ (see build_deps.zig).
pub const cxx_files = [_][]const u8{"engine/rhi/vulkan/vma_impl.cpp"};
/// Third-party dependencies and generated sources (build_deps.zig).
pub const uses = [_][]const u8{ "vulkan", "shaders" };
pub const tests = [_][]const u8{ "rhi", "rhi_graph" };
