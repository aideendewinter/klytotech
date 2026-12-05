/* Klytotech — shader graphs: the built-in "shader" graph type.
 *
 * A shader graph (.kgraph, `graph type="shader"`) describes a material: an
 * output node (PBR metallic-roughness, stylized toon or unlit) whose inputs
 * are wired from inputs (UVs, positions, normals, view direction, time,
 * screen position, camera), constants, exposed parameters, math, texture
 * sampling, procedural noise and utility nodes, subgraphs (reusable
 * functions) and custom Slang nodes. It compiles to one Slang module that
 * implements the material contract (shaders/kly_material.slang; the renderer
 * side is render.h "Shader-graph materials"), and through slangc to SPIR-V.
 *
 * Pin types: float, vec2, vec3, vec4, color (RGBA), bool, mat3, mat4,
 * texture2D, sampler, and "vector": a dynamic vector that takes the widest
 * of its connected inputs (float to vec4), so one Add node serves every
 * width. Connecting two different fixed types inserts a conversion node
 * (float splats, wider vectors truncate, narrower ones pad with 0 and an
 * alpha of 1, colour <-> vec4 are the same data, bool <-> float are 0/1).
 * Unconnected inputs use the node's property of the same name (shown in the
 * inspector); some inputs default to the mesh instead (a texture sample's
 * uv is the mesh UV, a fresnel's normal the surface normal).
 *
 * Code generation is a pure function of graph content: nodes are emitted
 * on demand from the output node (dead nodes produce nothing), in
 * dependency order, with temporaries named after node ids and numbers
 * printed shortest-round-trip, so the same graph gives the same bytes.
 * Exactly representable operations on constants (arithmetic, min/max,
 * clamps, lerps, swizzles, vector building, sqrt) are folded, and so are
 * transcendental ones (exp, log, trig, pow, rsqrt, round) at points where
 * their result is exact for every implementation (exp(0), exp2 of an
 * integer, log2 of a power of two, pow of a power of two by an integer,
 * ...); other transcendental values are left to slangc, because neither
 * the host's libm nor GPU instructions are correctly rounded, so a folded
 * value would differ by host and from what the GPU computes unfolded.
 * Partially constant expressions are simplified algebraically: identities
 * (x + 0, x * 1, x / 1, lerp at t = 0 or 1, pow(x, 1), clamp(x, 0, 1) as
 * saturate, branches on constant conditions, and/or with a constant) and
 * constant parts computed once (a remap or inverse lerp with constant
 * ranges becomes a multiply-add with folded scale and offset, a division by
 * a power of two a multiplication). Subgraphs
 * become Slang functions (one per stage that uses them), custom Slang nodes
 * functions with their declared pins and the code inlined under a #line
 * directive naming the node, so slangc errors map back to nodes (and lines
 * of the node's code); errors elsewhere map through the generated line
 * table. Diagnostics carry (subgraph, node) like every graph diagnostic.
 *
 * Parameters (param.* nodes) are the material's exposed properties: name,
 * group, default, slider range; texture parameters name a default image
 * asset or a fallback (white, black, grey, flat normal) and whether they are
 * data (linear). Nodes sharing a name share the parameter. The block layout
 * is sorted by name, 4-word values first (see kly/material.h).
 *
 * Compiling to SPIR-V runs slangc ($KLY_SLANGC, else slangc on PATH) on
 * the module plus the contract sources (embedded in the engine, written
 * next to it), caching by hash in <cache>/<hash>.spv: the editor and cooks
 * use <project>/.klyto/shaders, so an unchanged graph never recompiles.
 * Games use the cooked SPIR-V and never run slangc.
 *
 * Assets: kly_shader_graph_register_importers adds the "graph" type
 * (.kgraph: shader graphs cook to KLY_COOKED_SHADER_KIND; other graph
 * types cook to an empty marker) and the "material" type (.kmat, see
 * kly/material.h). */
#ifndef KLY_SHADER_GRAPH_H
#define KLY_SHADER_GRAPH_H

#include "graph.h"
#include "material.h"
#include "terrain.h"

KLY_EXTERN_C_BEGIN

#define KLY_SHADER_GRAPH_TYPE "shader"

/* Pin type names. */
#define KLY_SG_FLOAT "float"
#define KLY_SG_VEC2 "vec2"
#define KLY_SG_VEC3 "vec3"
#define KLY_SG_VEC4 "vec4"
#define KLY_SG_COLOR "color"
#define KLY_SG_BOOL "bool"
#define KLY_SG_MAT3 "mat3"
#define KLY_SG_MAT4 "mat4"
#define KLY_SG_TEXTURE "texture2D"
#define KLY_SG_SAMPLER "sampler"
#define KLY_SG_VECTOR "vector" /* dynamic: float .. vec4 */

/* Registers the "shader" graph type (node library, pin types and colours,
 * conversions, validation rules, compiler) in reg; returns the existing
 * type when already registered. */
KlyGraphType *kly_shader_graph_register(KlyGraphRegistry *reg);

/* The node set: kly_graph_type_node_count / kly_graph_type_node_info on
 * the registered type. Node props are reflected structs named
 * "KlySg_<node name>" (dots as underscores), with one field per input
 * default plus the node's own properties. */

typedef struct KlyShaderGraphLine {
    uint32_t line;          /* 1-based line of the generated source */
    KlyGraphId subgraph;    /* 0 = root graph */
    KlyGraphId node;
} KlyShaderGraphLine;
typedef KlyVec(KlyShaderGraphLine) KlyShaderGraphLineList;

typedef struct KlyShaderGraphOutput {
    char *source;                 /* the generated Slang module (NULL on errors) */
    KlyMaterialShaderData data;   /* layout, flags, fallback; SPIR-V after compiling */
    KlyGraphDiagList diags;
    KlyShaderGraphLineList lines; /* generated line -> node, for lines that belong to a node */
    uint32_t folded;              /* constant-folded node outputs */
    uint32_t simplified;          /* partially constant outputs simplified */
    uint32_t emitted;             /* nodes that produced code */
} KlyShaderGraphOutput;

/* Validates the graph and generates its module. False (with diagnostics)
 * on errors. */
bool kly_shader_graph_generate(const KlyGraph *g, KlyShaderGraphOutput *out);
void kly_shader_graph_output_free(KlyShaderGraphOutput *o);

/* ---- slangc ---- */

typedef struct KlyShaderCompileDesc {
    const char *slangc;     /* NULL = kly_shader_graph_slangc() */
    const char *cache_dir;  /* NULL = kly_shader_graph_cache_dir() */
} KlyShaderCompileDesc;

/* slangc to run: $KLY_SLANGC when set, else the installed editor's
 * toolchain/slang, else "slangc" (PATH); kly_module_find_slangc. */
const char *kly_shader_graph_slangc(void);
/* Whether that slangc runs (checked once per process and path). */
bool kly_shader_graph_slangc_available(void);
/* Process-wide cache directory for cooks and the editor (a project's
 * .klyto/shaders); NULL resets to the system temp directory. */
void kly_shader_graph_set_cache_dir(const char *dir);
const char *kly_shader_graph_cache_dir(void);

/* Compiles a generated module into out->data.spirv (cached by hash).
 * slangc errors become diagnostics on the nodes they come from; the raw
 * compiler output is appended to log (optional). */
bool kly_shader_graph_compile_spirv(KlyShaderGraphOutput *out, const KlyShaderCompileDesc *desc, KlyStrBuf *log);
/* Maps a slangc log (machine-readable diagnostics, as compile_spirv's
 * log) onto the graph's nodes, into out->diags (compiles that run on
 * another thread map here, on the graph's thread). */
void kly_shader_graph_map_errors(const KlyGraph *g, KlyShaderGraphOutput *out, const char *log);
/* For a compile that ran without the graph (a runtime's background
 * compile of a cooked module): loads the .kgraph text, generates it and
 * maps the slangc log onto its nodes, appending to out. False when the
 * text doesn't load or generate (out then holds those diagnostics). */
bool kly_shader_graph_diagnose(KlyStr kgraph_text, const char *log, KlyGraphDiagList *out);
/* generate + compile. */
bool kly_shader_graph_build(const KlyGraph *g, const KlyShaderCompileDesc *desc, KlyShaderGraphOutput *out);
/* The type a node's output pin evaluates to, as a pin type name ("float",
 * "vec3", "color", ...): dynamic "vector" pins resolved from what feeds
 * them; in a subgraph, input ports take their declared types. NULL when it
 * can't be told. (The graph editor's collapse-to-subgraph types its ports
 * with it, see kly_graph_collapse.) */
const char *kly_shader_graph_pin_type(const KlyGraph *g, KlyGraphId node, const char *pin);
/* The hash naming a module's SPIR-V in the cache (source, contract, flags). */
uint64_t kly_shader_graph_cache_key(const char *source);
/* The shipped shader cache: a directory committed with the project
 * (<project>/shaders/compiled, set by the runtime and the editor) that
 * compiles also write into and that is read before slangc runs. Its files
 * are named by kly_shader_graph_cache_key, which covers the generated
 * module, the material contract's sources (the contract version) and the
 * compiler flags, so a stale entry is never used: a contract change just
 * misses. A project copied without .klyto (a fresh checkout, a shipped
 * game) cooks every graph from it without running slangc; with neither an
 * entry nor slangc the cook keeps the fallback factors. NULL = none. */
void kly_shader_graph_set_shipped_dir(const char *dir);
const char *kly_shader_graph_shipped_dir(void);
/* Whether a module's SPIR-V is in the cache or the shipped cache. */
bool kly_shader_graph_cached(const char *source, const KlyShaderCompileDesc *desc);

/* Background compiles. Cooks of a graph whose module is in neither cache
 * run slangc in the cook job while cook compiles are on (the default:
 * tools, the editor); a runtime turns them off, so such a graph cooks at
 * once without SPIR-V (its materials draw with the fallback factors) and
 * the runtime compiles its module in the background, then swaps the
 * shader in (kly_runtime_wait_shaders waits for that when asked to).
 * Process-wide. */
void kly_shader_graph_set_cook_compiles(bool on);
bool kly_shader_graph_cook_compiles(void);
/* One module compiled on a thread of its own into the cache (and the
 * shipped cache); desc is copied (NULL: the process-wide settings now). */
typedef struct KlyShaderCompileJob KlyShaderCompileJob;
KlyShaderCompileJob *kly_shader_graph_compile_start(const char *source, const KlyShaderCompileDesc *desc);
bool kly_shader_graph_compile_done(const KlyShaderCompileJob *j);
/* Waits for it and frees it: whether it compiled, the SPIR-V (optional,
 * the caller's to kly_free) and slangc's output appended to log (optional). */
bool kly_shader_graph_compile_finish(KlyShaderCompileJob *j, uint32_t **spirv, size_t *spirv_size, KlyStrBuf *log);

/* ---- assets ---- */

/* Registers the "graph" (.kgraph) and "material" (.kmat) importers
 * (process-wide, idempotent); returns the graph asset type. */
int kly_shader_graph_register_importers(void);
/* Asset type of .kmat files (KLY_ASSET_UNKNOWN before registration). */
int kly_shader_graph_material_type(void);

/* Reads a .kgraph's graph type name from its text ("" if none). */
bool kly_shader_graph_file_type(KlyStr text, char *type, size_t cap);

/* ---- static vertex offsets on the CPU ----
 * A graph's vertex offset is split into addends at Add and Subtract nodes
 * (through reroutes and conversions). Addends reading time, the camera,
 * the view direction or camera-relative / view-space inputs are animated:
 * drawn only (KLY_MATERIAL_SHADER_ANIMATED_OFFSET). The others form the
 * static part, compiled at generation (so at cook time) into a CPU program
 * (KlyMaterialShaderData.offset_program, KLY_MATERIAL_SHADER_STATIC_OFFSET)
 * that terrain physics, foliage placement, terrain HLODs and the drawn
 * terrain use. These nodes run on the CPU: constants; float, vector,
 * colour and bool parameters (from the material's block); position and
 * normal in object or world space; UV sets; vertex colour; conversions,
 * swizzles, split / combine; the exactly rounded math ops (arithmetic,
 * min / max, clamps, lerps, steps, sqrt, dot, cross, normalize, length,
 * distance, remap, posterize, luminance, branch, compare, logic,
 * contrast) plus round, fmod, rsqrt and reflect; the transcendental
 * functions (sin, cos, tan, their inverses, atan2, pow, exp, exp2, log,
 * log2: the module's own, deterministic, not libm's); value, gradient and
 * fractal noise (2D, 3D), Voronoi, checker, gradient ramp, blend modes,
 * hue / saturation, HSV conversions, rim and fresnel; texture samples
 * (Sample Texture 2D and its LOD variant) of texture parameters, from the
 * material's cooked image (kly_shader_graph_static_offset_images).
 * Subgraphs are inlined. A static addend using anything else (custom Slang
 * code, matrices, triplanar samples, tangents) leaves the material without
 * a program (KLY_MATERIAL_SHADER_GPU_OFFSET) and generation warns on it:
 * Slang is compiled for the GPU only, there is nothing to run it on the
 * CPU. Evaluation uses correctly rounded IEEE operations in a fixed
 * order, so the same inputs give the same bits on every run, thread and
 * host. */
typedef struct KlyShaderOffsetPoint {
    KlyVec3 pos_os;           /* object space */
    KlyVec3 pos_ws;           /* absolute world, wrapped every 4096 m */
    KlyVec3 normal_os, normal_ws;
    KlyVec2 uv, uv1;
    KlyVec4 color;
} KlyShaderOffsetPoint;
/* The static offsets (the output's space) at count points; params is the
 * material's parameter block (kly_material_params_pack; NULL = defaults).
 * False when the shader has no static offset program. Any thread. */
bool kly_shader_graph_static_offset(const KlyMaterialShaderData *sh, const uint32_t *params, uint32_t param_words,
                                    const KlyShaderOffsetPoint *pts, uint32_t count, KlyVec3 *out);
/* An image a static offset samples: the texture parameter it is bound to
 * (KlyMaterialParam.offset) and its mips, largest first, as linear float
 * RGBA (sRGB images decoded). Samples are bilinear (nearest for point
 * samplers) within a level and linear between the two around the lod,
 * with the sampler's wrap; a parameter without an image samples its
 * default (KlyMaterialTexDefault). */
typedef struct KlyShaderOffsetMip {
    uint32_t width, height;
    const float *rgba;
} KlyShaderOffsetMip;
typedef struct KlyShaderOffsetImage {
    uint32_t param;
    uint32_t mip_count;
    KlyShaderOffsetMip mips[16];
} KlyShaderOffsetImage;
bool kly_shader_graph_static_offset_images(const KlyMaterialShaderData *sh, const uint32_t *params, uint32_t param_words,
                                           const KlyShaderOffsetImage *images, uint32_t image_count,
                                           const KlyShaderOffsetPoint *pts, uint32_t count, KlyVec3 *out);
/* The texture parameters (word offsets) a static offset program samples;
 * up to cap written, the count returned. */
uint32_t kly_shader_graph_static_offset_textures(const KlyMaterialShaderData *sh, uint32_t *params, uint32_t cap);

/* Terrain layers (kly/terrain.h "static vertex offsets"): offsets of the
 * layers whose material has a static offset program, NULL when none has.
 * lookup resolves a .kmat GUID to its graph's compiled data and its file
 * (false = unknown), valid until its next call; both are copied (the
 * parameters packed), so the result is immutable and safe on any thread. */
typedef bool (*KlyShaderGraphMaterialFn)(void *user, uint64_t kmat, const KlyMaterialShaderData **shader,
                                         const KlyMaterialFile **material);
KlyTerrainOffsets *kly_shader_graph_terrain_offsets(const KlyTerrainSettings *s, KlyShaderGraphMaterialFn lookup,
                                                    void *user);
/* Images of the layers' textures (texture parameters the static parts
 * sample): fills out (its mips' rgba owned by the caller then, freed with
 * kly_free) for an image GUID; false when it can't be read on the CPU (the
 * layer then has no offset, logged). */
typedef bool (*KlyShaderGraphImageFn)(void *user, uint64_t image, bool linear, KlyShaderOffsetImage *out);
KlyTerrainOffsets *kly_shader_graph_terrain_offsets_ex(const KlyTerrainSettings *s, KlyShaderGraphMaterialFn lookup,
                                                       KlyShaderGraphImageFn image, void *user);
/* The same from the cooked .kmat, .kgraph and image files of an asset
 * database (a layer whose material isn't cooked is logged and has no
 * offset; images are read from their cooked mips: RGBA8, sRGB or linear,
 * and float formats; a block-compressed image (KTX2 BCn) can't be read on
 * the CPU and leaves its layer without an offset, logged). */
typedef struct KlyAssetDb KlyAssetDb;
KlyTerrainOffsets *kly_shader_graph_terrain_offsets_cooked(const KlyTerrainSettings *s, KlyAssetDb *db);
/* The same with one graph's live generation (an editor's unsaved edits,
 * `live` with its offset program) in place of its cooked data: layers
 * whose material uses graph `graph` follow the edit at once. */
KlyTerrainOffsets *kly_shader_graph_terrain_offsets_live(const KlyTerrainSettings *s, KlyAssetDb *db, uint64_t graph,
                                                         const KlyMaterialShaderData *live);

/* ---- previews ----
 * Small swatches of a node output's values over the unit square (uv),
 * evaluated on the CPU for nodes that don't need the GPU (inputs, constants,
 * parameters at their defaults, math, procedural noise, utility); texture
 * samples, custom code and derivatives can't be previewed. Values are
 * shown as colours (floats grey, vectors xyz as rgb, clamped). */
bool kly_shader_graph_previewable(const KlyGraph *g, KlyGraphId node);
/* GPU previews (every node the CPU can't evaluate: texture samples, custom
 * code, subgraph instances, derivatives): a module, like a graph's, whose
 * unlit surface is the node output's value as a colour (floats grey,
 * vectors xyz as rgb, clamped; the graph's own output node is left out),
 * to compile and draw over the unit square (the editor renders it into a
 * small target per node, kly/editor_shader.h). g may be a subgraph opened
 * on its own (kly_graph_subgraph): its nodes are previewed with the inputs
 * an instance of it passes (what the instance's input pins are connected
 * to, evaluated in the graph holding the instance; unconnected ones at
 * their defaults, no texture: a sample's default): the first instance in
 * the root graph, depth first through subgraphs in node order, or with
 * the subgraph's inputs at zero when nothing instantiates it. pin NULL =
 * the first output. False (diagnostics in out) when the node can't be
 * previewed or the graph doesn't generate. */
bool kly_shader_graph_preview_generate(const KlyGraph *g, KlyGraphId node, const char *pin, KlyShaderGraphOutput *out);
/* The same through a given instance: instances[0] is a node of the root
 * graph instantiating a subgraph, instances[i] a node of the subgraph
 * instances[i - 1] instantiates, and the last one instantiates g (a
 * subgraph opened from that instance). count 0, or a path that doesn't
 * lead to g: as kly_shader_graph_preview_generate. */
bool kly_shader_graph_preview_generate_in(const KlyGraph *g, const KlyGraphId *instances, uint32_t count, KlyGraphId node,
                                          const char *pin, KlyShaderGraphOutput *out);
bool kly_shader_graph_preview(const KlyGraph *g, KlyGraphId node, const char *pin, uint32_t size, float time,
                              uint8_t *rgba);

KLY_EXTERN_C_END

#endif
