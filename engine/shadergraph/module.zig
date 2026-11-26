//! Shader graphs: the built-in "shader" graph type (node library, Slang
//! code generation against the material contract, slangc with a cache and
//! error mapping), the .kgraph and .kmat asset importers and node previews.
pub const name = "shadergraph";
pub const files = [_][]const u8{
    "engine/shadergraph/sg_nodes.c",
    "engine/shadergraph/sg_codegen.c",
    "engine/shadergraph/sg_eval.c",
    "engine/shadergraph/sg_offset.c",
    "engine/shadergraph/sg_compile.c",
    "engine/shadergraph/sg_assets.c",
};
pub const tests = [_][]const u8{ "shader_graph", "shader_graph_render" };
