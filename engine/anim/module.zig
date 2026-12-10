//! Animation: Blender-style curves and clips (.kanim), override layers,
//! skeletons, skins and morph targets, poses and blending, constraints and
//! IK, drivers, glTF animation import, GPU skinning, ECS playback, animation
//! graphs (state machines, blend trees, layers) and animators.
pub const name = "anim";
pub const files = [_][]const u8{
    "engine/anim/anim_curve.c",
    "engine/anim/anim_clip.c",
    "engine/anim/anim_mesh.c",
    "engine/anim/anim_centers.c",
    "engine/anim/anim_pose.c",
    "engine/anim/anim_spline.c",
    "engine/anim/anim_constraint.c",
    "engine/anim/anim_driver.c",
    "engine/anim/anim_library.c",
    "engine/anim/anim_graph.c",
    "engine/anim/anim_animator.c",
    "engine/anim/anim_graph_type.c",
    "engine/anim/anim_ecs.c",
    "engine/anim/anim_gpu.c",
    "engine/anim/anim_chain.c",
};
pub const tests = [_][]const u8{ "anim_curve", "anim_clip", "anim_pose", "anim_import", "anim_ecs", "anim_gpu", "anim_graph", "anim_cor" };
