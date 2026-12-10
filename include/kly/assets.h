/* Klytotech — asset database, importers and cooked formats.
 *
 * Source assets live under <project>/assets/. Each source file gets a KDL
 * sidecar, <file>.kmeta, holding a stable 64-bit GUID, importer settings and
 * the source content hash:
 *
 *   kmeta version=1
 *   guid 0x5c1e3a0f9b2d4e71
 *   importer "gltf" version=1
 *   hash 0x8f0d2c4b1a397e65
 *   settings { optimize #true; portal_tolerance 0.001 }
 *
 * References between assets use GUIDs, so files can move: a sidecar moved
 * with its file keeps the GUID, and a file that turns up without a sidecar
 * adopts the GUID of a vanished asset with the same content hash.
 *
 * Importers turn sources into cooked binaries under <project>/.klyto/cooked/
 * (see "Cooked formats" below). Cooking runs on a KlyJobSystem in the
 * background; the main thread only schedules jobs and collects results in
 * kly_assets_update, so no decoding happens on it. Cook output is a pure
 * function of (source bytes, importer version, settings): identical inputs
 * give identical bytes, and an asset whose inputs are unchanged is skipped.
 *
 * Hot reload is mtime polling driven by the caller (kly_assets_poll), so
 * change detection happens at points the caller chooses and results are
 * reported in path order. Database calls are main-thread only; the cooked
 * format parsers and kly_cooked_map are thread-safe. */
#ifndef KLY_ASSETS_H
#define KLY_ASSETS_H

#include "base.h"
#include "fs.h"
#include "job.h"
#include "kdl.h"
#include "math.h"
#include "reflect.h"

KLY_EXTERN_C_BEGIN

typedef struct KlyAssetDb KlyAssetDb;

/* Assets are referenced by KlyAssetRef (reflect.h): the asset's 64-bit
 * GUID, 0 = none. Components store it in fields tagged KLY_ASSET_REF. */

typedef enum KlyAssetType {
    KLY_ASSET_UNKNOWN,  /* no importer: tracked (GUID, moves) but not cooked */
    KLY_ASSET_MODEL,    /* .gltf, .glb: meshes, materials, nodes, portals */
    KLY_ASSET_IMAGE,    /* .png, .jpg, .jpeg, .tga, .hdr, .ktx2 */
    KLY_ASSET_AUDIO,    /* .wav, .ogg, .flac, .mp3 */
    KLY_ASSET_REGISTERED = 16, /* first type of kly_assets_register_importer */
} KlyAssetType;

/* ---- registered importers ----
 * Modules that sit above the asset database (the character creator's
 * .kchar files, say) add importers for their own text formats. A cook
 * turns the source bytes into a payload, deterministically and on any
 * thread; the database writes it as a cooked file of the importer's kind
 * with one section 'DATA' (read back with kly_cooked_data_view). Register
 * before opening a database (process-wide, main thread); registering the
 * same extension again returns the existing type. Bump `version` whenever
 * the payload for the same input changes. */
typedef bool (*KlyAssetCookFn)(const void *source, size_t size, const KlyKdlNode *settings, KlyStrBuf *payload,
                               char *error, size_t error_cap);
/* Optional: an input of the cook outside the source and its settings
 * (shader graphs: whether their module's SPIR-V is in a cache), hashed
 * into the cook key. Read once per session and asset, and again after
 * kly_assets_reimport, so a reimport after that input changed cooks again
 * (and later sessions find that cook). */
typedef uint64_t (*KlyAssetSaltFn)(const void *source, size_t size);
typedef struct KlyAssetImporter {
    const char *extension;   /* without the dot, lowercase: "kchar" */
    const char *type_name;   /* in sidecars: "character" */
    uint32_t version;
    uint32_t kind;           /* cooked header kind (KLY_FOURCC) */
    KlyAssetCookFn cook;
    KlyAssetSaltFn salt;
} KlyAssetImporter;
#define KLY_ASSET_MAX_IMPORTERS 16u
KlyAssetType kly_assets_register_importer(const KlyAssetImporter *imp);
/* The registered type of an extension or type name, KLY_ASSET_UNKNOWN if none. */
KlyAssetType kly_assets_registered_type(const char *extension);
const char *kly_asset_type_name(KlyAssetType t);

typedef enum KlyCookState {
    KLY_COOK_NONE,      /* never cooked (or no importer) */
    KLY_COOK_QUEUED,
    KLY_COOK_READY,     /* cooked file is current */
    KLY_COOK_FAILED,
} KlyCookState;

typedef struct KlyAssetDbDesc {
    const char *project_dir;   /* holds assets/ and .klyto/ */
    KlyJobSystem *jobs;        /* background cooking; NULL = cook on the calling thread */
    /* A cooked build (kly/gamebuild.h): the assets are the ones this index
     * lists (kly_assets_write_index), their cooked files are in cooked_dir
     * and nothing is scanned, cooked or written: no source file, sidecar or
     * importer is needed. Opening fails (NULL, logged) when the index can't
     * be read or names a cooked file that isn't there. */
    const char *index_path;
    const char *cooked_dir;    /* NULL = <project_dir>/.klyto/cooked */
} KlyAssetDbDesc;

/* Opens the database and runs an initial scan (creating missing sidecars). */
KlyAssetDb *kly_assets_open(const KlyAssetDbDesc *desc);
/* Waits for in-flight cooks, then frees everything. */
void kly_assets_close(KlyAssetDb *db);

/* The database kly_asset() resolves against (the last one opened). */
void kly_assets_set_current(KlyAssetDb *db);
KlyAssetDb *kly_assets_current(void);

/* Path relative to assets/, with '/' separators: "props/chair.glb". */
KlyAssetRef kly_assets_find(const KlyAssetDb *db, const char *path);
static inline KlyAssetRef kly_asset(const char *path) {
    KlyAssetDb *db = kly_assets_current();
    return db ? kly_assets_find(db, path) : 0;
}
/* Returns guid if an asset with that GUID exists, else 0. */
KlyAssetRef kly_assets_by_guid(const KlyAssetDb *db, uint64_t guid);

typedef struct KlyAssetInfo {
    KlyAssetRef ref;
    KlyAssetType type;
    const char *path;          /* relative to assets/; valid until the next scan */
    uint64_t content_hash;
    KlyCookState cook_state;
    uint32_t warnings;         /* importer warnings from the last cook */
    uint64_t cook_key;         /* key of the current cooked file (0 = never cooked); a
                                * recook with new inputs changes it, so caches of cooked
                                * data (GPU textures, thumbnails) can key on it */
    const char *error;         /* why the last cook failed (KLY_COOK_FAILED), else NULL;
                                * valid until the next kly_assets_update */
} KlyAssetInfo;

bool kly_assets_info(const KlyAssetDb *db, KlyAssetRef ref, KlyAssetInfo *out);
uint32_t kly_assets_count(const KlyAssetDb *db);
/* i-th asset in path order (0 <= i < count). */
bool kly_assets_at(const KlyAssetDb *db, uint32_t i, KlyAssetInfo *out);

/* Importer settings from the sidecar's `settings` block (NULL if none).
 * Change them with kly_assets_set_setting; the sidecar is rewritten and
 * the asset recooked on the next kly_assets_cook. */
const KlyKdlNode *kly_assets_settings(const KlyAssetDb *db, KlyAssetRef ref);
bool kly_assets_set_setting(KlyAssetDb *db, KlyAssetRef ref, const char *key, KlyKdlValue value);

/* ---- scanning, cooking, events ---- */

typedef enum KlyAssetEventType {
    KLY_ASSET_ADDED,
    KLY_ASSET_CHANGED,         /* source content changed */
    KLY_ASSET_MOVED,           /* same GUID, new path */
    KLY_ASSET_REMOVED,
    KLY_ASSET_COOKED,          /* a fresh cooked file is ready (hot-reload hook) */
    KLY_ASSET_COOK_FAILED,
} KlyAssetEventType;

typedef struct KlyAssetEvent {
    KlyAssetEventType type;
    KlyAssetRef ref;
} KlyAssetEvent;

/* Rescans assets/ (sorted, recursive): new files, moves, removals and, for
 * files whose mtime changed, content changes. Queues events. Returns the
 * number of events queued. */
uint32_t kly_assets_scan(KlyAssetDb *db);
/* Schedules background cooks for every asset whose cooked file is missing
 * or stale. Returns the number of cooks scheduled. */
uint32_t kly_assets_cook(KlyAssetDb *db);
/* Collects finished cooks (in GUID order) and queues their events. */
void kly_assets_update(KlyAssetDb *db);
/* Blocks until no cooks are in flight, then runs kly_assets_update. */
void kly_assets_wait(KlyAssetDb *db);
/* Hot reload: scan + cook + update. Call at a fixed cadence (e.g. every
 * 30 ticks in the editor); events arrive in a deterministic order. */
uint32_t kly_assets_poll(KlyAssetDb *db);
bool kly_assets_next_event(KlyAssetDb *db, KlyAssetEvent *out);
/* Cooks scheduled and not yet collected by kly_assets_update. */
uint32_t kly_assets_cooking(const KlyAssetDb *db);
/* Reimport (editor): the next scan re-reads the source and its sidecar
 * whatever their mtimes, and a failed cook is retried by the next
 * kly_assets_cook. Unchanged inputs still cook to the same file, so this
 * never invalidates mappings of a current cooked file. */
bool kly_assets_reimport(KlyAssetDb *db, KlyAssetRef ref);

/* The asset index of a cooked build: every asset with its GUID, type,
 * path and current cook key, in path order, as KDL:
 *
 *   kidx version=1
 *   asset 0x5c1e3a0f9b2d4e71 type="model" path="props/chair.glb" key=0x... hash=0x...
 *
 * Assets without an importer have key 0 (their files ship as they are).
 * False (with the reason in err, may be NULL) when an asset with an
 * importer it lists isn't cooked (call kly_assets_cook and kly_assets_wait first)
 * or the file can't be written. */
typedef bool (*KlyAssetFilterFn)(void *user, const KlyAssetInfo *info);
/* keep (may be NULL: every asset) picks the assets to list. */
bool kly_assets_write_index(const KlyAssetDb *db, const char *path, KlyAssetFilterFn keep, void *user, KlyStrBuf *err);
/* Whether the database was opened from an index (KlyAssetDbDesc.index_path). */
bool kly_assets_indexed(const KlyAssetDb *db);
/* The directory cooked files are in. */
const char *kly_assets_cooked_dir(const KlyAssetDb *db);

/* Path of an asset's latest successfully cooked file (appended to sb),
 * named <guid>-<cook key>.kc; false if it was never cooked. While a recook
 * is queued or after it failed, this is still the last good file. A recook
 * writes a new file, so existing mappings stay valid until unmapped. */
bool kly_assets_cooked_path(const KlyAssetDb *db, KlyAssetRef ref, KlyStrBuf *sb);

/* Files a .gltf source names by relative URI (external buffers and
 * images), decoded and relative to the .gltf's folder, in file order
 * without duplicates; data:, scheme and absolute URIs are left out.
 * Appends to out (kly_fs_list_free). Returns how many were added: 0 for a
 * .glb or a file that doesn't parse. Moving a model moves these too. */
uint32_t kly_assets_model_references(const char *gltf_path, KlyPathList *out);

/* ======================================================================
 * Cooked formats
 * ======================================================================
 * Every cooked file is little-endian and memory-mappable: a 48-byte header,
 * a section table, then sections at 16-byte aligned offsets. All offsets
 * are from the start of the file; strings are offsets into the STRS section
 * (NUL-terminated UTF-8); padding is zero. Readers check magic, kind and
 * version, and that every section lies inside the file.
 *
 *   KlyCookedHeader   magic "KLYC", kind fourcc, format version, section count,
 *                     source GUID, cook key (hash of inputs)
 *   KlyCookedSection  fourcc, item count, offset, size  (x section_count)
 *
 * Mesh files (kind 'MODL'):
 *   VERT  KlyCookedVertex[vertex_count]      position, normal, tangent, uv0
 *   SKIN  KlyCookedSkin[vertex_count]        optional: joints + weights
 *   INDX  uint32_t[index_count]              triangle lists, relative to the
 *                                            submesh's base vertex
 *   SUBM  KlyCookedSubmesh[]                 one per glTF primitive
 *   MESH  KlyCookedMesh[]                    one per glTF mesh: submesh range
 *   MATL  KlyCookedMaterial[]
 *   NODE  KlyCookedNode[]                    hierarchy in glTF order
 *   PRTL  KlyCookedPortal[]                  portal faces
 *   NANM  KlyCookedNodeAnim[node_count]      optional: per node skin and morph weights
 *   SKNS  KlyCookedSkinInfo[]                optional: glTF skins (joint ranges)
 *   JNTS  KlyCookedJoint[]                   optional: joint nodes + inverse binds
 *   MTGT  KlyCookedMorph[]                   optional: morph targets per mesh
 *   MDLT  KlyCookedMorphDelta[]              optional: sparse deltas, absolute vertex
 *   MWTS  float[]                            optional: default morph weights pool
 *   ANIM  KlyCookedAnim[]                    optional: glTF animations
 *   ACHN  KlyCookedAnimChannel[]             optional: sampler channels
 *   AKEY  float[]                            optional: key times and values pool
 *   SKN2  KlyCookedSkin[vertex_count]        optional: influences 5-8 (JOINTS_1 / WEIGHTS_1),
 *                                            parallel to SKIN (zero weights where a
 *                                            primitive has four or fewer)
 *   UVS1  float[2][vertex_count]             optional: second UV set (TEXCOORD_1)
 *   COLR  float[4][vertex_count]             optional: vertex colours (COLOR_0, linear RGBA)
 *   MKMT  uint64_t[material_count]           optional: per material, the .kmat asset its
 *                                            extras name ("kly_material"), 0 = none
 *   STRS  char[]                             string table; offset 0 is ""
 * Model files are format version 4 (KLY_COOKED_MODEL_VERSION; version 3
 * had no SKN2 section and version 2 no UVS1, COLR or MKMT sections, both
 * still read; version 1 had no skin, morph or animation sections). Vertices of submeshes without a
 * second UV set or colours hold their first UV set and white when another
 * submesh has them (KLY_SUBMESH_HAS_UV1 / _HAS_COLOR say which). The
 * reader rejects any index or range outside its section, so consumers
 * index without checks.
 *
 * glTF materials can draw with a shader-graph material: extras
 * `"kly_material": "<path>.kmat"` (relative to the .gltf's folder, or to
 * assets/ with a leading '/') resolve to the material asset's GUID at
 * import (MKMT); the renderer draws that material's shader on the
 * primitives using it (render_assets.h).
 * Image files (kind 'IMAG'):
 *   IMGI  KlyCookedImageInfo[1]
 *   MIPS  KlyCookedMip[mip_count]            largest first
 *   PIXL  pixel data, tightly packed per mip (rows, or 4x4 block rows)
 * Audio files (kind 'AUDI'):
 *   AUDI  KlyCookedAudioInfo[1]
 *   DATA  int16 interleaved PCM, or the encoded source file (streamed)
 * ====================================================================== */

#define KLY_FOURCC(a, b, c, d) \
    ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
#define KLY_COOKED_MAGIC KLY_FOURCC('K', 'L', 'Y', 'C')
#define KLY_COOKED_MODEL KLY_FOURCC('M', 'O', 'D', 'L')
#define KLY_COOKED_IMAGE KLY_FOURCC('I', 'M', 'A', 'G')
#define KLY_COOKED_AUDIO KLY_FOURCC('A', 'U', 'D', 'I')
#define KLY_COOKED_FORMAT_VERSION 1u /* image and audio files */
#define KLY_COOKED_MODEL_VERSION 4u

typedef struct KlyCookedHeader {
    uint32_t magic;
    uint32_t kind;
    uint32_t version;
    uint32_t section_count;
    uint64_t source_guid;
    uint64_t cook_key;
    uint64_t file_size;
    uint64_t reserved;
} KlyCookedHeader;

typedef struct KlyCookedSection {
    uint32_t fourcc;
    uint32_t count;            /* number of items */
    uint64_t offset;
    uint64_t size;             /* bytes */
} KlyCookedSection;

/* ---- model ---- */

typedef struct KlyCookedVertex {
    float position[3];
    float normal[3];
    float tangent[4];          /* xyz + handedness in w */
    float uv[2];
} KlyCookedVertex;              /* 48 bytes */

typedef struct KlyCookedSkin {
    uint16_t joints[4];
    float weights[4];
} KlyCookedSkin;                /* 24 bytes */

typedef struct KlyCookedSubmesh {
    uint32_t first_index;
    uint32_t index_count;
    uint32_t base_vertex;
    uint32_t vertex_count;
    int32_t material;          /* -1 = default material */
    uint32_t flags;            /* KLY_SUBMESH_* */
    float aabb_min[3];
    float aabb_max[3];
} KlyCookedSubmesh;             /* 48 bytes */

enum {
    KLY_SUBMESH_HAS_UV = 1u << 0,
    KLY_SUBMESH_HAS_TANGENTS = 1u << 1,  /* from the source, else generated */
    KLY_SUBMESH_SKINNED = 1u << 2,
    KLY_SUBMESH_PORTAL = 1u << 3,        /* this primitive is a portal face */
    KLY_SUBMESH_HAS_UV1 = 1u << 4,       /* TEXCOORD_1 (UVS1) */
    KLY_SUBMESH_HAS_COLOR = 1u << 5,     /* COLOR_0 (COLR) */
    KLY_SUBMESH_DETAIL = 1u << 6,        /* extras kly_detail: drawn, no collision */
};

typedef struct KlyCookedMesh {
    uint32_t name;             /* string offset */
    uint32_t first_submesh;
    uint32_t submesh_count;
    uint32_t extras;           /* glTF extras as JSON text (string offset, 0 = none) */
} KlyCookedMesh;

typedef struct KlyCookedTexRef {
    uint64_t image_guid;       /* GUID of the image asset, 0 = none */
    uint32_t texcoord;
    float scale;               /* normal scale / occlusion strength */
} KlyCookedTexRef;

enum { KLY_ALPHA_OPAQUE, KLY_ALPHA_MASK, KLY_ALPHA_BLEND };

typedef struct KlyCookedMaterial {
    uint32_t name;
    uint32_t alpha_mode;       /* KLY_ALPHA_* */
    float alpha_cutoff;
    uint32_t flags;            /* KLY_MATERIAL_* */
    float base_color[4];
    float emissive[3];
    float metallic;
    float roughness;
    uint32_t extras;
    KlyCookedTexRef base_color_tex;
    KlyCookedTexRef metallic_roughness_tex;
    KlyCookedTexRef normal_tex;
    KlyCookedTexRef occlusion_tex;
    KlyCookedTexRef emissive_tex;
} KlyCookedMaterial;            /* 136 bytes */

enum {
    KLY_MATERIAL_DOUBLE_SIDED = 1u << 0,
    KLY_MATERIAL_PORTAL = 1u << 1,       /* named KLY_PORTAL or extras kly_portal */
    KLY_MATERIAL_UNLIT = 1u << 2,
};

typedef struct KlyCookedNode {
    uint32_t name;
    int32_t parent;            /* -1 for roots */
    int32_t mesh;              /* index into MESH, -1 = none */
    uint32_t extras;
    float local[16];           /* column-major local transform */
} KlyCookedNode;                /* 80 bytes */

/* A planar portal face, in mesh space. right x up = normal; `up` is the
 * rectangle axis closest to +Y (or -Z for horizontal portals). */
typedef struct KlyCookedPortal {
    uint32_t mesh;
    uint32_t submesh;          /* absolute index into SUBM */
    uint32_t triangle_count;
    float max_deviation;       /* largest distance of a vertex from the plane */
    float plane[4];            /* normal xyz, d: dot(n, p) + d = 0 */
    float center[3];           /* rectangle centre */
    float right[3];
    float up[3];
    float half_extents[2];     /* along right, up */
    uint32_t reserved;
} KlyCookedPortal;              /* 80 bytes */

/* Per node: its glTF skin (-1 = none) and default morph weights (node
 * weights, else its mesh's), as a range of MWTS. */
typedef struct KlyCookedNodeAnim {
    int32_t skin;
    uint32_t first_weight;
    uint32_t weight_count;
    uint32_t reserved;
} KlyCookedNodeAnim;            /* 16 bytes */

typedef struct KlyCookedSkinInfo {
    uint32_t name;
    uint32_t first_joint;      /* into JNTS */
    uint32_t joint_count;
    int32_t skeleton;          /* glTF skeleton root node, -1 = none */
} KlyCookedSkinInfo;            /* 16 bytes */

typedef struct KlyCookedJoint {
    uint32_t node;             /* into NODE */
    uint32_t skin;
    float inverse_bind[16];    /* column-major; identity when the skin had none */
} KlyCookedJoint;               /* 72 bytes */

enum { KLY_MORPH_HAS_NORMALS = 1u << 0, KLY_MORPH_HAS_TANGENTS = 1u << 1 };

typedef struct KlyCookedMorph {
    uint32_t mesh;             /* into MESH; target index = order among the mesh's morphs */
    uint32_t name;             /* mesh extras targetNames, or 0 */
    uint32_t first_delta;      /* into MDLT, sorted by vertex */
    uint32_t delta_count;
    float default_weight;      /* the mesh's weights[] */
    uint32_t flags;            /* KLY_MORPH_* */
} KlyCookedMorph;               /* 24 bytes */

typedef struct KlyCookedMorphDelta {
    uint32_t vertex;           /* absolute into VERT */
    float position[3], normal[3], tangent[3];
} KlyCookedMorphDelta;          /* 40 bytes */

enum { KLY_ANIM_PATH_TRANSLATION, KLY_ANIM_PATH_ROTATION, KLY_ANIM_PATH_SCALE, KLY_ANIM_PATH_WEIGHTS };
enum { KLY_ANIM_INTERP_STEP, KLY_ANIM_INTERP_LINEAR, KLY_ANIM_INTERP_CUBIC };

typedef struct KlyCookedAnim {
    uint32_t name;
    uint32_t first_channel;    /* into ACHN */
    uint32_t channel_count;
    float duration;            /* last key time, seconds */
} KlyCookedAnim;                /* 16 bytes */

/* Times are key_count floats at AKEY[times]; values key_count * components
 * floats at AKEY[values] (x3 for cubic: in-tangent, value, out-tangent per
 * key, as glTF stores them). Rotations are x y z w. */
typedef struct KlyCookedAnimChannel {
    uint32_t node;             /* into NODE */
    uint32_t path;             /* KLY_ANIM_PATH_* */
    uint32_t interp;           /* KLY_ANIM_INTERP_* */
    uint32_t components;       /* 3, 4, or the morph target count */
    uint32_t key_count;
    uint32_t times;
    uint32_t values;
    uint32_t reserved;
} KlyCookedAnimChannel;         /* 32 bytes */

typedef struct KlyModelView {
    const KlyCookedHeader *header;
    const KlyCookedVertex *vertices;
    const KlyCookedSkin *skin;          /* NULL if no submesh is skinned */
    const KlyCookedSkin *skin2;         /* influences 5-8 (SKN2), parallel to skin; NULL if none */
    const uint32_t *indices;
    const KlyCookedSubmesh *submeshes;
    const KlyCookedMesh *meshes;
    const KlyCookedMaterial *materials;
    const KlyCookedNode *nodes;
    const KlyCookedPortal *portals;
    /* Per mesh: the mesh it morphs into during a world shift (glTF extras
     * "kly_morph_pair", verified at import), UINT32_MAX = none; NULL when no
     * mesh of the model is paired. */
    const uint32_t *morph_pairs;
    const char *strings;
    uint32_t vertex_count, index_count, submesh_count, mesh_count, material_count, node_count,
        portal_count, strings_size;
    /* skins, morph targets, animations (NULL / 0 when absent) */
    const KlyCookedNodeAnim *node_anim; /* node_count entries or NULL */
    const KlyCookedSkinInfo *skins;
    const KlyCookedJoint *joints;
    const KlyCookedMorph *morphs;
    const KlyCookedMorphDelta *morph_deltas;
    const float *morph_weights;
    const KlyCookedAnim *anims;
    const KlyCookedAnimChannel *anim_channels;
    const float *anim_floats;
    uint32_t skin_count, joint_count, morph_count, morph_delta_count, morph_weight_count, anim_count,
        anim_channel_count, anim_float_count;
    /* second UV set (2 floats per vertex) and vertex colours (4 floats per
     * vertex, linear); NULL when no submesh has them */
    const float *uv1;
    const float *colors;
    /* per material: the shader-graph material (.kmat GUID) its extras name, 0 = none; NULL when none does */
    const uint64_t *material_kmat;
} KlyModelView;

/* ---- image ---- */

typedef enum KlyPixelFormat {
    KLY_PIXEL_UNKNOWN,
    KLY_PIXEL_RGBA8_UNORM,
    KLY_PIXEL_RGBA8_SRGB,
    KLY_PIXEL_RGBA16_FLOAT,
    KLY_PIXEL_RGBA32_FLOAT,
    KLY_PIXEL_BC1_UNORM,
    KLY_PIXEL_BC1_SRGB,
    KLY_PIXEL_BC3_UNORM,
    KLY_PIXEL_BC3_SRGB,
    KLY_PIXEL_BC4_UNORM,
    KLY_PIXEL_BC5_UNORM,
    KLY_PIXEL_BC6H_UFLOAT,
    KLY_PIXEL_BC7_UNORM,
    KLY_PIXEL_BC7_SRGB,
} KlyPixelFormat;

typedef struct KlyCookedImageInfo {
    uint32_t width, height;
    uint32_t mip_count;
    uint32_t format;           /* KlyPixelFormat */
    uint32_t flags;            /* KLY_IMAGE_* */
    uint32_t reserved[3];
} KlyCookedImageInfo;

enum { KLY_IMAGE_HAS_ALPHA = 1u << 0, KLY_IMAGE_FROM_KTX2 = 1u << 1 };

typedef struct KlyCookedMip {
    uint32_t width, height;
    uint64_t offset;           /* from the start of the PIXL section */
    uint64_t size;
} KlyCookedMip;

typedef struct KlyImageView {
    const KlyCookedHeader *header;
    const KlyCookedImageInfo *info;
    const KlyCookedMip *mips;
    const uint8_t *pixels;     /* PIXL section; mips[i].offset is relative to it */
    uint64_t pixels_size;
} KlyImageView;

/* Bytes per block (4x4) for BCn formats, per pixel otherwise. */
uint32_t kly_pixel_format_block_bytes(KlyPixelFormat f);
bool kly_pixel_format_is_compressed(KlyPixelFormat f);

/* ---- audio ---- */

typedef enum KlyAudioEncoding {
    KLY_AUDIO_PCM_S16,         /* decoded at cook time (short sounds) */
    KLY_AUDIO_ENCODED,         /* source file bytes, decoded while streaming (music) */
} KlyAudioEncoding;

typedef struct KlyCookedAudioInfo {
    uint32_t sample_rate;
    uint32_t channels;
    uint64_t frame_count;
    uint32_t encoding;         /* KlyAudioEncoding */
    uint32_t reserved[3];
} KlyCookedAudioInfo;

typedef struct KlyAudioView {
    const KlyCookedHeader *header;
    const KlyCookedAudioInfo *info;
    const void *data;
    uint64_t data_size;
} KlyAudioView;

/* ---- parsing and mapping (any thread) ---- */

bool kly_cooked_model_view(const void *data, size_t size, KlyModelView *out);
bool kly_cooked_image_view(const void *data, size_t size, KlyImageView *out);
bool kly_cooked_audio_view(const void *data, size_t size, KlyAudioView *out);
/* A cooked model's collision triangles, the ones physics makes mesh,
 * hull and heightfield colliders of (the runtime) and the editor tests
 * camera occlusion against: a mesh's submeshes (portal faces left out: a
 * portal is a hole, not a wall; detail submeshes too: dressing, not walls) placed by `xf` (winding flipped with
 * `flip`), appended to verts and indices (three per triangle,
 * counter-clockwise fronts); a whole model's meshes placed by its nodes
 * (meshes as they are when it has no nodes). kly_cooked_node_world is a
 * node's model-space matrix. */
typedef KlyVec(KlyVec3) KlyModelPoints;
typedef KlyVec(uint32_t) KlyModelIndices;
KlyMat4 kly_cooked_node_world(const KlyModelView *v, int32_t node);
void kly_cooked_mesh_triangles(const KlyModelView *v, uint32_t mesh, KlyMat4 xf, bool flip, KlyModelPoints *verts,
                               KlyModelIndices *indices);
void kly_cooked_model_triangles(const KlyModelView *v, KlyMat4 xf, bool flip, KlyModelPoints *verts,
                                KlyModelIndices *indices);
/* A mesh's local bounds: its submeshes' boxes, portal faces left out.
 * False for a mesh out of range or with no such submesh. */
bool kly_cooked_mesh_bounds(const KlyModelView *v, uint32_t mesh, KlyAabb *out);
/* The DATA payload of a registered importer's cooked file of `kind`. */
bool kly_cooked_data_view(const void *data, size_t size, uint32_t kind, const void **payload, size_t *payload_size);
/* Foliage models (KlyFoliageType.mesh): its variants are its top-level
 * nodes named "variant..." (any case), returned in node order (up to
 * `max`; 0 = none: the whole model is one); a node's level of detail is
 * the n of a "_LODn" ending of its name or its nearest ancestor's (0
 * without: Unity's naming). kly_cooked_node_under: whether `node` is
 * `root` or below it. */
uint32_t kly_cooked_foliage_variants(const KlyModelView *v, int32_t *roots, uint32_t max);
uint32_t kly_cooked_node_lod(const KlyModelView *v, int32_t node);
bool kly_cooked_node_under(const KlyModelView *v, int32_t node, int32_t root);
static inline const char *kly_cooked_str(const KlyModelView *v, uint32_t offset) {
    return offset < v->strings_size ? v->strings + offset : "";
}

/* A read-only memory map of a cooked file. */
typedef struct KlyMappedFile {
    const void *data;
    size_t size;
    void *handle_;
} KlyMappedFile;

bool kly_cooked_map(const char *path, KlyMappedFile *out);
void kly_cooked_unmap(KlyMappedFile *f);
/* Maps an asset's latest cooked file (see kly_assets_cooked_path); a
 * built-in asset's generated bytes (db may then be NULL; unmapping it is
 * a no-op). */
bool kly_assets_map(const KlyAssetDb *db, KlyAssetRef ref, KlyMappedFile *out);

/* ---- built-in models ----
 * Grey-box shapes every project has without a file: each is a model with
 * a reserved GUID (below), generated in memory the first time it is
 * needed and the same, byte for byte, on every machine. Wherever a model
 * GUID is resolved (kly_assets_by_guid, kly_assets_info, kly_assets_map:
 * rendering, physics colliders, the editor, HLODs, the game build) a
 * built-in GUID resolves to its generated cooked model, so components
 * reference them like any model (KlyStaticMesh.asset, KlyCollider.asset)
 * and a built game ships no file for them. They are not listed by
 * kly_assets_count / kly_assets_at (they are no files of the project);
 * their info has the path "Built-in: <Name>", cook state READY and a cook
 * key that changes only with the generator. kly_assets_cooked_path is
 * false for them (there is no file).
 *
 * Sizes, centred on the origin, metres:
 *   Cube      1 x 1 x 1
 *   Sphere    1 diameter (32 segments, 16 rings)
 *   Cylinder  1 diameter, 1 tall (Y axis; 32 segments)
 *   Capsule   1 diameter, 2 tall: a 1 m cylinder between two half spheres
 *   Plane     1 x 1 in XZ, facing +Y, one-sided
 *   Ramp      a 1 x 1 x 1 wedge: the bottom and the back (-Z) faces are
 *             squares, the slope rises from the front bottom edge (+Z)
 *             to the back top edge, so walking forward (-Z) climbs it
 * Normals: flat on the cube, plane, ramp and the cylinder's caps, smooth
 * on the sphere, the capsule and the cylinder's side. UVs are in metres
 * (one unit = 1 m on the unscaled shape, from a corner of each flat face;
 * arc length on curved surfaces), tangents follow U. Each has one mesh,
 * one node and one material, "Grey-box": the built-in grid image (a
 * light grey 1 m grid with a faint 0.5 m checker) on a rough dielectric.
 * The renderer rescales a built-in shape's UVs by its instance's scale
 * (kly_builtin_model_uv), so the grid stays 1 m on a scaled shape. */
typedef enum KlyBuiltinShape {
    KLY_BUILTIN_NONE,
    KLY_BUILTIN_CUBE,
    KLY_BUILTIN_SPHERE,
    KLY_BUILTIN_CYLINDER,
    KLY_BUILTIN_CAPSULE,
    KLY_BUILTIN_PLANE,
    KLY_BUILTIN_RAMP,
    KLY_BUILTIN_SHAPE_COUNT,
} KlyBuiltinShape;

/* The reserved range: GUIDs KLY_BUILTIN_GUID_BASE + 1 .. + 0xff. New
 * assets never get one. */
#define KLY_BUILTIN_GUID_BASE 0x6b6c796275696c00ull
#define KLY_BUILTIN_MODEL_CUBE 0x6b6c796275696c01ull
#define KLY_BUILTIN_MODEL_SPHERE 0x6b6c796275696c02ull
#define KLY_BUILTIN_MODEL_CYLINDER 0x6b6c796275696c03ull
#define KLY_BUILTIN_MODEL_CAPSULE 0x6b6c796275696c04ull
#define KLY_BUILTIN_MODEL_PLANE 0x6b6c796275696c05ull
#define KLY_BUILTIN_MODEL_RAMP 0x6b6c796275696c06ull
/* The grid image the shapes' material uses. */
#define KLY_BUILTIN_IMAGE_GRID 0x6b6c796275696c80ull

/* Whether a GUID is in the reserved range (whether or not anything has it). */
static inline bool kly_builtin_guid(uint64_t guid) {
    return (guid & ~0xffull) == KLY_BUILTIN_GUID_BASE && (guid & 0xffull) != 0;
}
/* A shape's model GUID (0 for KLY_BUILTIN_NONE or out of range). */
static inline uint64_t kly_builtin_model(KlyBuiltinShape shape) {
    return shape > KLY_BUILTIN_NONE && shape < KLY_BUILTIN_SHAPE_COUNT ? KLY_BUILTIN_GUID_BASE + (uint64_t)shape : 0;
}
/* The shape of a built-in model GUID, KLY_BUILTIN_NONE for any other GUID. */
static inline KlyBuiltinShape kly_builtin_model_shape(uint64_t guid) {
    uint64_t i = guid - KLY_BUILTIN_GUID_BASE;
    return kly_builtin_guid(guid) && i < KLY_BUILTIN_SHAPE_COUNT ? (KlyBuiltinShape)i : KLY_BUILTIN_NONE;
}
/* "Cube", "Sphere", ... ("" for KLY_BUILTIN_NONE). */
const char *kly_builtin_shape_name(KlyBuiltinShape shape);
/* The cooked bytes of a built-in asset (a model or the grid image), held
 * for the life of the process; false for any other GUID. Any thread. */
bool kly_builtin_asset_data(uint64_t guid, const void **data, size_t *size);
/* A built-in model's vertex UV for an instance scaled by `scale` (its
 * transform's axis lengths): flat faces keep 1 UV unit per metre along
 * their tangent and bitangent; curved surfaces scale U by the mean of the
 * X and Z scales and V by the Y scale. The vertex's own UV for other
 * models. */
KlyVec2 kly_builtin_model_uv(uint64_t model, const KlyCookedVertex *v, KlyVec3 scale);

/* ---- glTF extras as KDL ----
 * Converts JSON (as stored in the `extras` strings) into KDL nodes under
 * parent, for consumers such as tile kits: object members become child
 * nodes, scalars become a single argument, arrays of scalars become several
 * arguments and arrays of objects become repeated "-" children.
 *
 *   {"kly_socket": "wall", "layer": 1, "size": [2, 3]}
 *   ->  kly_socket "wall"; layer 1; size 2 3                              */
bool kly_assets_json_to_kdl(const char *json, KlyKdlDoc *doc, KlyKdlNode *parent);

KLY_EXTERN_C_END

#endif
