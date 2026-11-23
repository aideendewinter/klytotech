//! Entity component system.
pub const name = "ecs";
pub const files = [_][]const u8{
    "engine/ecs/ecs.c",
    "engine/ecs/ecs_cmd.c",
    "engine/ecs/ecs_query.c",
    "engine/ecs/ecs_system.c",
};
pub const tests = [_][]const u8{"ecs"};
