/* Klytotech — the editor's shader graph tools.
 *
 * The Shader Graph panel works with the Graph panel's node editor (the
 * built-in `shader` graph type, kly/shader_graph.h):
 *
 *   - the project's shader graphs (.kgraph files of type "shader") with
 *     New / Edit; Edit opens the graph in the Graph panel, where nodes
 *     are added by search (grouped by category), typed pins are coloured,
 *     nodes carry a small swatch of their output (evaluated on the CPU
 *     where it can, else rendered on the GPU from a preview module per
 *     node: texture samples, custom code, subgraph instances, derivatives;
 *     compiled in the background one at a time, cached by the module's
 *     hash, at most one new image a frame; animated with time), and
 *     generation and Slang errors badge the nodes they belong to;
 *   - live compilation: every edit regenerates the module at once and
 *     compiles it with slangc on a background thread (cached by hash in
 *     <project>/.klyto/shaders); the result is pushed into the viewport's
 *     scene library and renderer under the graph's GUID, so every mesh
 *     using a material of the graph updates without saving (saving writes
 *     the .kgraph, which the asset database recooks for the game);
 *   - a material preview (sphere, plane, cube or any model asset, lit like
 *     the viewport, rendered through the real renderer with the compiled
 *     shader);
 *   - the exposed parameters, grouped, with their defaults, ranges and
 *     groups editable (each edit is one step of the graph's undo);
 *   - the graph's materials (.kmat files naming it): New material, and
 *     per-material parameter overrides.
 *
 * Materials are assigned per mesh entity (KlyStaticMesh.material): in the
 * Inspector (a picker of the project's materials) or by dragging a
 * material from the Assets panel onto a mesh in the viewport. Both are
 * undoable. Main-thread only. */
#ifndef KLY_EDITOR_SHADER_H
#define KLY_EDITOR_SHADER_H

#include "editor.h"
#include "shader_graph.h"

KLY_EXTERN_C_BEGIN

/* Opens a shader graph (path relative to assets/) in the Graph panel. */
bool kly_editor_shader_graph_open(KlyEditor *ed, const char *rel_path);
/* Writes a new shader graph (a PBR output and a colour parameter) to
 * assets/<rel_path> and opens it. */
bool kly_editor_shader_graph_new(KlyEditor *ed, const char *rel_path);
/* Regenerates and compiles the open shader graph now and waits for slangc
 * (the panel does this in the background after every edit). True when it
 * compiled; diagnostics either way. */
bool kly_editor_shader_graph_compile(KlyEditor *ed);
/* Waits for a background compile to finish and applies it. */
void kly_editor_shader_graph_wait(KlyEditor *ed);

typedef struct KlyEditorShaderStatus {
    bool open;                /* the Graph panel holds a shader graph */
    bool generated;           /* its module generated without errors */
    bool compiled;            /* the latest generation compiled (and is live in the viewport) */
    bool compiling;
    uint32_t errors, warnings;
    uint32_t params;
    uint64_t graph;           /* shader key: the graph's asset GUID (or a hash of its path) */
    uint32_t compiles;        /* compiles applied since the editor started */
    const char *source;       /* generated module (valid until the next edit) */
    uint32_t gpu_previews;    /* node previews drawn from the GPU in the last frame */
    uint32_t gpu_previews_compiling;
    float preview_yaw;        /* the material preview's turn (radians) */
    float node_preview_yaw;   /* node previews on its mesh: its turn in sixteenths */
} KlyEditorShaderStatus;
KlyEditorShaderStatus kly_editor_shader_graph_status(const KlyEditor *ed);
/* Diagnostics of the latest generation and compile (badges on nodes). */
const KlyGraphDiagList *kly_editor_shader_graph_diags(const KlyEditor *ed);

/* Sets the default of an exposed parameter on every param node of that
 * name (one undo step). */
bool kly_editor_shader_graph_set_param(KlyEditor *ed, const char *name, const float *v, uint32_t count);

/* GPU node previews drawn on the material preview's mesh (its shape or
 * model, seen like the material preview, turning with it in steps of a
 * sixteenth of a turn: each image is redrawn once per step) instead of
 * flat over the unit square. */
void kly_editor_shader_graph_node_previews_on_mesh(KlyEditor *ed, bool on);
/* Material preview shape: 0 sphere, 1 plane, 2 cube, 3 the preview model. */
void kly_editor_shader_graph_preview_shape(KlyEditor *ed, uint32_t shape);
/* A model asset as the material preview's mesh (shape 3: its meshes, every
 * material drawn with the graph's shader); 0 goes back to the sphere. */
void kly_editor_shader_graph_preview_model(KlyEditor *ed, uint64_t model);
/* Waits for the node previews compiling on the GPU path (texture samples,
 * custom code, subgraph instances, derivatives) to finish; they are drawn
 * by the following frames (one new image a frame). */
void kly_editor_shader_graph_previews_wait(KlyEditor *ed);

/* Creates assets/<rel_path> (.kmat) for the open graph; returns its GUID
 * once the database knows it (0 on failure). */
uint64_t kly_editor_material_new(KlyEditor *ed, const char *rel_path);
/* Sets a material's parameter override and saves the .kmat. */
bool kly_editor_material_set(KlyEditor *ed, uint64_t material, const char *name, const float *v, uint32_t count);
/* Assigns a material to a mesh entity (KlyStaticMesh.material; undoable). */
bool kly_editor_assign_material(KlyEditor *ed, KlyEntity e, uint64_t material);
/* What dropping a material on the viewport at window pixel (x, y) does:
 * assigns it to the mesh entity under the cursor. Returns that entity. */
KlyEntity kly_editor_drop_material(KlyEditor *ed, float x, float y, uint64_t material);

KLY_EXTERN_C_END

#endif
