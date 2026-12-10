/* Klytotech assets — internals shared by the assets module's files. */
#ifndef KLY_ASSETS_INTERNAL_H
#define KLY_ASSETS_INTERNAL_H

#include "kly/assets.h"
#include "kly/kdl.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/thread.h"

#include <stdio.h>

/* Bump an importer's version whenever its output for the same input
 * changes; that invalidates every asset it cooked. */
#define IMPORTER_GLTF_VERSION 6u /* 2: skins, morphs, animations; 3: morph pairs (MPAR) too; 4: UVS1, COLR, MKMT; 5: SKN2;
                                    6: detail submeshes, emissive strength */
#define IMPORTER_IMAGE_VERSION 1u
#define IMPORTER_AUDIO_VERSION 1u
#define KMETA_VERSION 1

/* ---- database ---- */

typedef struct Asset {
    uint64_t guid;
    char *path;                /* relative to assets/ */
    KlyAssetType type;
    uint64_t content_hash;
    uint64_t mtime, size;
    uint64_t meta_mtime;       /* sidecar mtime when last read or written */
    uint64_t dir_stamp;        /* see kly_assets_scan */
    KlyKdlDoc meta;            /* settings live under meta.root */
    KlyKdlNode *settings;
    KlyCookState state;
    uint64_t cooked_key;       /* key of the cooked file on disk; 0 = unknown */
    uint64_t pending_key;      /* key of the cook in flight */
    uint32_t warnings;
    char *error;               /* why the last cook failed (owned), NULL after a success */
    bool cooking;
    bool seen;                 /* scan bookkeeping */
    bool salt_known;           /* salt read this session (KlyAssetImporter.salt) */
    uint64_t salt;
} Asset;

typedef struct CookResult {
    uint64_t guid;
    uint64_t key;
    uint32_t warnings;
    bool ok;
    char error[256];
} CookResult;

typedef KlyVec(Asset *) AssetPtrVec;

struct KlyAssetDb {
    char *project_dir;
    char *assets_dir;
    char *cooked_dir;
    KlyJobSystem *jobs;
    bool indexed;              /* opened from a cooked build's index: read-only */
    AssetPtrVec assets;        /* sorted by path */
    KlyMap by_guid;            /* guid -> Asset * (lookup only, never iterated) */
    KlyVec(KlyAssetEvent) events;
    uint32_t event_head;

    KlyMutex done_lock;
    KlyVec(CookResult) done;   /* written by cook jobs */
    KlyJobCounter counter;
};

/* ---- cooking (any thread) ---- */

typedef struct CookInput {
    KlyAssetType type;
    uint64_t guid;
    uint64_t key;
    const char *source_path;   /* absolute */
    const char *assets_dir;    /* for resolving referenced assets' sidecars */
    const KlyKdlNode *settings;/* may be NULL */
} CookInput;

typedef struct CookOutput {
    KlyVec(uint8_t) bytes;
    uint32_t warnings;
    char error[256];           /* set by COOK_ERROR when the cook fails */
} CookOutput;

/* A cook failure: logged, and kept as the asset's error text. */
#define COOK_ERROR(out, ...)                                           \
    do {                                                               \
        snprintf((out)->error, sizeof (out)->error, __VA_ARGS__);      \
        kly_log_error("%s", (out)->error);                             \
    } while (0)

bool cook_model(const CookInput *in, CookOutput *out);
/* Folds the hashes of a glTF's external buffer files into h. */
uint64_t model_dependency_hash(const char *path, const void *data, size_t size, uint64_t h);
bool cook_image(const CookInput *in, CookOutput *out);
bool cook_audio(const CookInput *in, CookOutput *out);

/* Settings with defaults. */
bool setting_bool(const KlyKdlNode *settings, const char *key, bool dflt);
double setting_float(const KlyKdlNode *settings, const char *key, double dflt);

/* The GUID of the asset at an absolute path under assets_dir ("." and ".."
 * segments resolved), 0 when outside it or without a sidecar. */
uint64_t assets_path_guid(const char *assets_dir, const char *abs_path);
/* Reads the GUID from <assets_dir>/<rel>.kmeta, 0 if missing. */
uint64_t assets_sidecar_guid(const char *assets_dir, const char *rel_path);

/* The cook key of a built-in asset (builtin.c), 0 for any other GUID. */
uint64_t builtin_cook_key(uint64_t guid);
/* A built-in asset's cooked bytes made afresh (malloc'd, the caller
 * frees them with free()); NULL for any other GUID. The process keeps
 * the first ones it makes (kly_builtin_asset_data). */
void *builtin_generate(uint64_t guid, size_t *size);

/* ---- cooked file writer ---- */

typedef struct CookWriter {
    uint32_t kind;
    uint64_t guid, key;
    KlyVec(KlyCookedSection) sections; /* offsets relative to payload start */
    KlyVec(uint8_t) payload;
    KlyStrBuf strings;
    bool has_strings;
} CookWriter;

void cw_init(CookWriter *w, uint32_t kind, uint64_t guid, uint64_t key);
void cw_free(CookWriter *w);
/* Appends a section (data copied, 16-byte aligned). */
void cw_section(CookWriter *w, uint32_t fourcc, uint32_t count, const void *data, size_t size);
/* Interns a string into STRS; returns its offset ("" -> 0). */
uint32_t cw_str(CookWriter *w, const char *s);
/* Lays out header + table + sections (+ STRS) into out. */
void cw_finish(CookWriter *w, CookOutput *out);

/* ---- portal geometry (portal.c) ---- */

typedef struct PortalFit {
    bool planar;
    float max_deviation;
    KlyVec3 normal, center, right, up;
    float d;                   /* plane: dot(normal, p) + d = 0 */
    float half_extents[2];
    float area;
} PortalFit;

/* Fits a portal to the triangles (indices into positions). tolerance is the
 * largest allowed distance from the plane. Returns false if degenerate. */
bool portal_fit(const KlyVec3 *positions, const uint32_t *indices, uint32_t index_count,
                float tolerance, PortalFit *out);

/* ---- KTX2 (ktx2.c) ---- */

typedef struct Ktx2Image {
    KlyPixelFormat format;
    uint32_t width, height, levels;
    struct { uint64_t offset, size; } level[16]; /* largest first, into the file */
} Ktx2Image;

/* Parses a KTX2 container with no supercompression and a format from
 * KlyPixelFormat. Sets *err to a static message on failure. */
bool ktx2_parse(const uint8_t *data, size_t size, Ktx2Image *out, const char **err);

#endif
