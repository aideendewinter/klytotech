//! Portals: linking, traversal, streaming inputs and portal rendering.
pub const name = "portal";
pub const files = [_][]const u8{
    "engine/portal/portal.c",
    "engine/portal/portal_ghost.c",
    "engine/portal/portal_render.c",
    "engine/portal/portal_stream.c",
    "engine/portal/portal_traverse.c",
};
pub const tests = [_][]const u8{ "portal", "portal_render" };
