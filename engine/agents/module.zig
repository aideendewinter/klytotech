//! Agents: offscreen agent simulation, route graph, handoff, agent table saving.
pub const name = "agents";
pub const files = [_][]const u8{
    "engine/agents/agents.c",
    "engine/agents/agents_save.c",
    "engine/agents/routes.c",
};
pub const tests = [_][]const u8{"agents"};
