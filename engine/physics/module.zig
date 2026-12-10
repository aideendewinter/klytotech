//! Physics: Jolt-backed worlds, shapes, bodies, queries, characters, and
//! the PhysicsSync ECS systems. C++ is confined to engine/physics/jolt/.
pub const name = "physics";
pub const files = [_][]const u8{
    "engine/physics/physics_ecs.c",
    "engine/physics/physics_jobs.c",
    "engine/physics/physics_layers.c",
};
/// Compiled with third_party/jolt/build_jolt.zig's flags and include path.
pub const jolt_files = [_][]const u8{
    "engine/physics/jolt/jolt_body.cpp",
    "engine/physics/jolt/jolt_character.cpp",
    "engine/physics/jolt/jolt_constraint.cpp",
    "engine/physics/jolt/jolt_physics.cpp",
    "engine/physics/jolt/jolt_query.cpp",
    "engine/physics/jolt/jolt_save.cpp",
    "engine/physics/jolt/jolt_shape.cpp",
    "engine/physics/jolt/jolt_world.cpp",
};
pub const tests = [_][]const u8{ "physics", "physics_ecs", "physics_save" };
