/* Klytotech — shader-graph material data.
 *
 * Two asset kinds carry materials built from shader graphs
 * (kly/shader_graph.h compiles the graphs; the renderer draws them, see
 * render.h "Shader-graph materials"):
 *
 *   compiled shader   a cooked shader graph (.kgraph with type "shader",
 *                     cooked kind KLY_COOKED_SHADER): the lighting model,
 *                     pipeline flags, the exposed parameters with their
 *                     defaults, ranges and groups, the parameter block
 *                     layout, fallback factors for the built-in PBR shader,
 *                     the SPIR-V of the material contract's entry points
 *                     (absent when slangc was unavailable or failed), and
 *                     the vertex offset's static part as a CPU program.
 *   material file     a .kmat (KDL text, cooked kind KLY_COOKED_MATERIAL as
 *                     canonical text): the shader graph's GUID plus parameter
 *                     overrides by name. glTF materials don't use either;
 *                     meshes opt in per instance (KlyStaticMesh.material,
 *                     KlySceneInstance.material).
 *
 * .kmat format:
 *
 *   material version=1 shader=1234567890123 {
 *       param "tint" 0.1 0.4 0.6 1.0      // float / vector / colour / bool: 1-4 numbers
 *       texture "ripples" 987654321      // texture parameter: image asset GUID (0 = the default)
 *   }
 *
 * Parameter blocks. A material's parameters are packed into 32-bit words at
 * the offsets of the compiled layout (floats as IEEE bits, vectors and
 * colours as 4 words, textures as one bindless index); shaders read them
 * through the block's bindless buffer index (KlyMaterialDesc.params).
 * Everything here is plain CPU data and deterministic. */
#ifndef KLY_MATERIAL_H
#define KLY_MATERIAL_H

#include "base.h"
#include "math.h"
#include "mem.h"

KLY_EXTERN_C_BEGIN

#define KLY_COOKED_SHADER_KIND 0x44485353u   /* 'SSHD' */
#define KLY_COOKED_MATERIAL_KIND 0x54414d4bu /* 'KMAT' */

typedef enum KlyMaterialModel {
    KLY_MATERIAL_MODEL_PBR,   /* metallic-roughness */
    KLY_MATERIAL_MODEL_TOON,  /* stylized: wrap, bands, ramp texture */
    KLY_MATERIAL_MODEL_UNLIT,
} KlyMaterialModel;

/* Compiled-shader flags beyond the renderer's pipeline bits
 * (KLY_RENDER_MATERIAL_DOUBLE_SIDED / ALPHA_MASK / ALPHA_BLEND / UNLIT). */
enum {
    KLY_MATERIAL_SHADER_VERTEX_OFFSET = 1u << 16,
    KLY_MATERIAL_SHADER_USES_TIME = 1u << 17,
    /* The vertex offset's static part (no time or view input) runs on the
     * CPU too: offset_program holds it (kly_shader_graph_static_offset). */
    KLY_MATERIAL_SHADER_STATIC_OFFSET = 1u << 18,
    /* Part of the vertex offset reads time or the view: drawn only. */
    KLY_MATERIAL_SHADER_ANIMATED_OFFSET = 1u << 19,
    /* The static part needs the GPU (textures, custom code, libm
     * functions): no offset_program; the cook warns. */
    KLY_MATERIAL_SHADER_GPU_OFFSET = 1u << 20,
};

typedef enum KlyMaterialParamType {
    KLY_MPARAM_FLOAT,
    KLY_MPARAM_VECTOR,   /* 4 floats */
    KLY_MPARAM_COLOR,    /* linear RGBA */
    KLY_MPARAM_TEXTURE,  /* image asset GUID -> bindless index */
    KLY_MPARAM_BOOL,     /* one word, 0 or 1 (as a float) */
} KlyMaterialParamType;

/* What an unset texture parameter samples as. */
typedef enum KlyMaterialTexDefault {
    KLY_MTEX_WHITE,
    KLY_MTEX_BLACK,
    KLY_MTEX_GREY,
    KLY_MTEX_NORMAL, /* flat tangent-space normal (0.5, 0.5, 1) */
} KlyMaterialTexDefault;

typedef struct KlyMaterialParam {
    char name[48];
    char group[32];        /* inspector grouping ("" = none) */
    uint32_t type;         /* KlyMaterialParamType */
    uint32_t offset;       /* in words */
    float value[4];        /* default */
    float min, max;        /* slider range (min == max = none) */
    uint64_t texture;      /* default image GUID (textures; 0 = tex_default) */
    uint32_t tex_default;  /* KlyMaterialTexDefault */
    uint32_t linear;       /* textures: sampled as data (no sRGB decode) */
    uint32_t order;        /* display order */
} KlyMaterialParam;

uint32_t kly_material_param_words(uint32_t type); /* words a parameter takes */

typedef struct KlyMaterialShaderData {
    uint32_t model;        /* KlyMaterialModel */
    uint32_t flags;        /* KLY_RENDER_MATERIAL_* pipeline bits | KLY_MATERIAL_SHADER_* */
    float alpha_cutoff;    /* constant cutoff of the output node (0.5 when wired) */
    /* The built-in PBR shader's factors while the shader is unavailable. */
    KlyVec4 fallback_color;
    float fallback_metallic, fallback_roughness;
    KlyVec3 fallback_emissive;
    uint32_t param_words;
    KlyMaterialParam *params;
    uint32_t param_count;
    uint32_t *spirv;       /* NULL = not compiled */
    size_t spirv_size;     /* bytes */
    char *source;          /* the generated Slang module (NULL = not kept) */
    uint64_t source_hash;  /* kly_hash_bytes of the generated source */
    /* The vertex offset's static part as a CPU program (shader_graph.h,
     * kly_shader_graph_static_offset); NULL = none. */
    uint32_t *offset_program;
    uint32_t offset_words;
} KlyMaterialShaderData;

/* Payload bytes of a cooked compiled shader (little-endian, versioned). */
void kly_material_shader_write(const KlyMaterialShaderData *d, KlyStrBuf *out);
bool kly_material_shader_read(const void *payload, size_t size, KlyMaterialShaderData *out);
/* A deep copy (out is overwritten). */
void kly_material_shader_copy(KlyMaterialShaderData *out, const KlyMaterialShaderData *src);
void kly_material_shader_free(KlyMaterialShaderData *d);
const KlyMaterialParam *kly_material_shader_param(const KlyMaterialShaderData *d, const char *name);
/* Tag identifying the compiled code (renderer swaps when it changes). */
uint64_t kly_material_shader_tag(const KlyMaterialShaderData *d);

/* ---- .kmat files ---- */

typedef struct KlyMaterialValue {
    char name[48];
    uint32_t count;        /* numbers given (1-4); 0 for textures */
    float value[4];
    uint64_t texture;      /* texture parameters */
    bool is_texture;
} KlyMaterialValue;
typedef KlyVec(KlyMaterialValue) KlyMaterialValueList;

typedef struct KlyMaterialFile {
    uint64_t shader;       /* asset GUID of the shader graph */
    KlyMaterialValueList values; /* sorted by name when written */
} KlyMaterialFile;

void kly_material_file_init(KlyMaterialFile *m);
void kly_material_file_free(KlyMaterialFile *m);
/* Replaces (or adds) a value by name. */
void kly_material_file_set(KlyMaterialFile *m, const char *name, const float *v, uint32_t count);
void kly_material_file_set_texture(KlyMaterialFile *m, const char *name, uint64_t image);
bool kly_material_file_remove(KlyMaterialFile *m, const char *name);
const KlyMaterialValue *kly_material_file_get(const KlyMaterialFile *m, const char *name);
/* Canonical text: values sorted by name, floats shortest round-trip. */
void kly_material_file_write(const KlyMaterialFile *m, KlyStrBuf *out);
bool kly_material_file_read(KlyMaterialFile *m, KlyStr text, KlyStrBuf *errors);

/* ---- parameter blocks ---- */

/* Resolves a texture parameter's image GUID (0 = unset) to a bindless index;
 * KLY_BINDLESS_NONE samples the parameter's default. */
typedef uint32_t (*KlyMaterialTextureFn)(void *user, uint64_t image, bool linear);

/* Fills words[0, sh->param_words): defaults, then the file's values by name
 * (values naming no parameter, or of the wrong kind, are ignored). `mat`
 * may be NULL (defaults only). */
void kly_material_params_pack(const KlyMaterialShaderData *sh, const KlyMaterialFile *mat, KlyMaterialTextureFn tex,
                              void *user, uint32_t *words);

/* The material's effective value of a parameter (file override or default). */
bool kly_material_param_value(const KlyMaterialShaderData *sh, const KlyMaterialFile *mat, const char *name, float out[4],
                              uint64_t *texture);

KLY_EXTERN_C_END

#endif
