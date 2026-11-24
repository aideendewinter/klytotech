//! Animation: Blender-style curves and clips (.kanim), override layers,
//! skeletons, skins and morph targets, poses and blending, constraints and
//! IK, drivers, glTF animation import, GPU skinning, ECS playback.
pub const name = "anim";
pub const files = [_][]const u8{
    "engine/anim/anim_curve.c",
    "engine/anim/anim_clip.c",
};
pub const tests = [_][]const u8{ "anim_curve", "anim_clip" };
