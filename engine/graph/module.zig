//! Node graph framework: graph types, .kgraph assets, editing with undo,
//! validation, compilation and live-debug state.
pub const name = "graph";
pub const files = [_][]const u8{
    "engine/graph/graph.c",
    "engine/graph/graph_type.c",
    "engine/graph/graph_io.c",
    "engine/graph/graph_compile.c",
    "engine/graph/graph_debug.c",
};
pub const tests = [_][]const u8{"graph"};
