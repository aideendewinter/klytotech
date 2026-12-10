/* Klytotech assets — asset database: scanning, sidecars, GUID stability,
 * background cooking and events.
 *
 * Determinism: directory listings are sorted, assets are processed in path
 * order, finished cooks are applied in GUID order, and change detection
 * happens only when the caller scans. GUIDs for brand-new assets come from
 * kly_guid_random (editor authoring, never simulation). */
#include "assets_internal.h"

#include "kly/ecs.h"
#include "kly/fs.h"
#include "kly/log.h"

#include <stdio.h>
#include <stdlib.h>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/stat.h>
#endif

static KlyAssetDb *g_current;

/* ---- small helpers ---- */

static char *path_join(const char *a, const char *b) {
    KlyStrBuf sb = { 0 };
    kly_path_join(&sb, a, b);
    return sb.data; /* ownership moves to the caller */
}

/* Size and modification time. On Windows this reads the 100 ns write time
 * directly (stat() only has whole seconds there), so quick successive
 * edits are still seen by hot reload. */
static bool file_stat(const char *path, uint64_t *mtime, uint64_t *size) {
#if defined(_WIN32)
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fa)) return false;
    *size = ((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
    *mtime = ((uint64_t)fa.ftLastWriteTime.dwHighDateTime << 32) | fa.ftLastWriteTime.dwLowDateTime;
    return true;
#else
    struct stat st;
    if (stat(path, &st) != 0) return false;
    *size = (uint64_t)st.st_size;
    *mtime = kly_fs_mtime(path);
    return true;
#endif
}

static uint64_t file_mtime(const char *path) {
    uint64_t m = 0, s = 0;
    return file_stat(path, &m, &s) ? m : 0;
}

static bool ext_eq(KlyStr e, const char *ext) {
    if (e.len != strlen(ext)) return false;
    for (size_t i = 0; i < e.len; ++i) {
        char c = e.ptr[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != ext[i]) return false;
    }
    return true;
}

/* ---- registered importers ---- */

static KlyAssetImporter g_importers[KLY_ASSET_MAX_IMPORTERS];
static char g_importer_ext[KLY_ASSET_MAX_IMPORTERS][16], g_importer_name[KLY_ASSET_MAX_IMPORTERS][32];
static uint32_t g_importer_count;

KlyAssetType kly_assets_register_importer(const KlyAssetImporter *imp) {
    if (!imp || !imp->extension || !imp->cook || strlen(imp->extension) >= 16) return KLY_ASSET_UNKNOWN;
    for (uint32_t i = 0; i < g_importer_count; ++i)
        if (strcmp(g_importer_ext[i], imp->extension) == 0) return (KlyAssetType)(KLY_ASSET_REGISTERED + i);
    if (g_importer_count >= KLY_ASSET_MAX_IMPORTERS) return KLY_ASSET_UNKNOWN;
    uint32_t i = g_importer_count++;
    g_importers[i] = *imp;
    snprintf(g_importer_ext[i], sizeof g_importer_ext[i], "%s", imp->extension);
    snprintf(g_importer_name[i], sizeof g_importer_name[i], "%s", imp->type_name ? imp->type_name : imp->extension);
    g_importers[i].extension = g_importer_ext[i];
    g_importers[i].type_name = g_importer_name[i];
    return (KlyAssetType)(KLY_ASSET_REGISTERED + i);
}

static const KlyAssetImporter *importer_of(KlyAssetType t) {
    uint32_t i = (uint32_t)t - KLY_ASSET_REGISTERED;
    return t >= KLY_ASSET_REGISTERED && i < g_importer_count ? &g_importers[i] : NULL;
}

KlyAssetType kly_assets_registered_type(const char *ext) {
    for (uint32_t i = 0; ext && i < g_importer_count; ++i)
        if (strcmp(g_importer_ext[i], ext) == 0 || strcmp(g_importer_name[i], ext) == 0)
            return (KlyAssetType)(KLY_ASSET_REGISTERED + i);
    return KLY_ASSET_UNKNOWN;
}

static KlyAssetType type_for(const char *path) {
    KlyStr e = kly_path_extension(kly_str(path));
    for (uint32_t i = 0; i < g_importer_count; ++i)
        if (ext_eq(e, g_importer_ext[i])) return (KlyAssetType)(KLY_ASSET_REGISTERED + i);
    if (ext_eq(e, "gltf") || ext_eq(e, "glb")) return KLY_ASSET_MODEL;
    if (ext_eq(e, "png") || ext_eq(e, "jpg") || ext_eq(e, "jpeg") || ext_eq(e, "tga") ||
        ext_eq(e, "hdr") || ext_eq(e, "ktx2"))
        return KLY_ASSET_IMAGE;
    if (ext_eq(e, "wav") || ext_eq(e, "ogg") || ext_eq(e, "flac") || ext_eq(e, "mp3")) return KLY_ASSET_AUDIO;
    return KLY_ASSET_UNKNOWN;
}

static const char *type_name(KlyAssetType t) {
    switch (t) {
    case KLY_ASSET_MODEL: return "model";
    case KLY_ASSET_IMAGE: return "image";
    case KLY_ASSET_AUDIO: return "audio";
    default: return importer_of(t) ? importer_of(t)->type_name : "unknown";
    }
}

const char *kly_asset_type_name(KlyAssetType t) { return type_name(t); }

static uint32_t importer_version(KlyAssetType t) {
    switch (t) {
    case KLY_ASSET_MODEL: return IMPORTER_GLTF_VERSION;
    case KLY_ASSET_IMAGE: return IMPORTER_IMAGE_VERSION;
    case KLY_ASSET_AUDIO: return IMPORTER_AUDIO_VERSION;
    default: return importer_of(t) ? importer_of(t)->version : 0;
    }
}

/* Content hash of a source file. A .gltf's hash also covers the external
 * buffers it references, so editing the .bin recooks the model. */
static bool hash_file(const char *path, uint64_t *out) {
    size_t size;
    char *data = kly_fs_read(path, &size);
    if (!data) return false;
    uint64_t h = kly_hash_bytes(data, size, 0x6b6d657461ull);
    if (type_for(path) == KLY_ASSET_MODEL) h = model_dependency_hash(path, data, size, h);
    *out = h;
    kly_free(data);
    return true;
}

/* ---- settings ---- */

static const KlyKdlValue *setting(const KlyKdlNode *s, const char *key) {
    if (!s) return NULL;
    const KlyKdlNode *n = kly_kdl_child(s, key);
    return n ? kly_kdl_get_arg(n, 0) : kly_kdl_get_prop(s, key);
}

bool setting_bool(const KlyKdlNode *s, const char *key, bool dflt) {
    return kly_kdl_as_bool(setting(s, key), dflt);
}

double setting_float(const KlyKdlNode *s, const char *key, double dflt) {
    return kly_kdl_as_float(setting(s, key), dflt);
}

static void set_child_value(KlyKdlDoc *doc, KlyKdlNode *parent, const char *key, KlyKdlValue v) {
    for (KlyKdlNode *c = parent->first_child; c; c = c->next) {
        if (strcmp(c->name, key) != 0) continue;
        if (c->entries && !c->entries->key) {
            c->entries->value = v;
            return;
        }
    }
    KlyKdlNode *n = kly_kdl_add(doc, parent, key);
    kly_kdl_arg(doc, n, v);
}

static bool looks_like_normal_map(const char *path) {
    KlyStr stem = kly_path_stem(kly_str(path));
    for (size_t i = 0; i + 6 <= stem.len; ++i) {
        const char *w = "normal";
        size_t k = 0;
        while (k < 6 && (stem.ptr[i + k] | 0x20) == w[k]) k++;
        if (k == 6) return true;
    }
    return stem.len >= 2 && stem.ptr[stem.len - 2] == '_' && (stem.ptr[stem.len - 1] | 0x20) == 'n';
}

static void default_settings(Asset *a) {
    KlyKdlDoc *d = &a->meta;
    switch (a->type) {
    case KLY_ASSET_MODEL:
        set_child_value(d, a->settings, "optimize", kly_kdl_bool(true));
        set_child_value(d, a->settings, "generate_tangents", kly_kdl_bool(true));
        set_child_value(d, a->settings, "portal_tolerance", kly_kdl_float(0.001));
        break;
    case KLY_ASSET_IMAGE:
        set_child_value(d, a->settings, "srgb", kly_kdl_bool(!looks_like_normal_map(a->path)));
        set_child_value(d, a->settings, "mips", kly_kdl_bool(true));
        break;
    case KLY_ASSET_AUDIO:
        set_child_value(d, a->settings, "stream_after_seconds", kly_kdl_float(10.0));
        break;
    default: break;
    }
}

static void settings_text(const Asset *a, KlyStrBuf *sb) {
    if (a->settings) kly_kdl_write(a->settings, sb);
}

static uint64_t cook_key(const Asset *a) {
    KlyStrBuf sb = { 0 };
    settings_text(a, &sb);
    uint64_t h = kly_hash_combine(a->content_hash, ((uint64_t)a->type << 32) | importer_version(a->type));
    if (a->salt) h = kly_hash_combine(h, a->salt);
    h = kly_hash_combine(h, KLY_COOKED_FORMAT_VERSION);
    h = kly_hash_combine(h, kly_hash_str(kly_sb_str(&sb)));
    kly_sb_free(&sb);
    return h ? h : 1;
}

/* ---- sidecars ----
 *
 *   asset version=1 guid=<u64> type="model" hash=<u64>
 *   settings { optimize #true; ... }
 *
 * Unknown nodes are preserved on rewrite. */

static char *sidecar_path(const KlyAssetDb *db, const char *rel) {
    KlyStrBuf sb = { 0 };
    kly_path_join(&sb, db->assets_dir, rel);
    kly_sb_append_c(&sb, ".kmeta");
    return sb.data;
}

static KlyKdlNode *meta_asset_node(Asset *a) {
    for (KlyKdlNode *c = a->meta.root.first_child; c; c = c->next)
        if (strcmp(c->name, "asset") == 0) return c;
    return kly_kdl_add(&a->meta, &a->meta.root, "asset");
}

static void bind_settings(Asset *a) {
    a->settings = NULL;
    for (KlyKdlNode *c = a->meta.root.first_child; c; c = c->next)
        if (strcmp(c->name, "settings") == 0) a->settings = c;
    if (!a->settings) a->settings = kly_kdl_add(&a->meta, &a->meta.root, "settings");
}

static bool write_sidecar(const KlyAssetDb *db, Asset *a) {
    KlyKdlNode *n = meta_asset_node(a);
    kly_kdl_prop(&a->meta, n, "version", kly_kdl_int(KMETA_VERSION));
    kly_kdl_prop(&a->meta, n, "guid", kly_kdl_uint(a->guid));
    kly_kdl_prop(&a->meta, n, "type", kly_kdl_str(&a->meta, type_name(a->type)));
    kly_kdl_prop(&a->meta, n, "hash", kly_kdl_uint(a->content_hash));
    char *p = sidecar_path(db, a->path);
    bool ok = kly_kdl_write_file(&a->meta, p);
    if (!ok) kly_log_error("assets: can't write %s", p);
    a->meta_mtime = file_mtime(p);
    kly_free(p);
    return ok;
}

/* Parses a sidecar into doc; returns false if missing or malformed. */
static bool read_sidecar(const char *path, KlyKdlDoc *doc, uint64_t *guid, uint64_t *hash) {
    kly_kdl_init(doc);
    doc->arena.block_size = 1024;
    if (!kly_fs_exists(path)) return false;
    if (!kly_kdl_parse_file(doc, path)) {
        kly_log_warn("assets: ignoring malformed sidecar %s: %s", path, doc->error);
        kly_kdl_free(doc);
        kly_kdl_init(doc);
        doc->arena.block_size = 1024;
        return false;
    }
    const KlyKdlNode *n = kly_kdl_child(&doc->root, "asset");
    *guid = n ? kly_kdl_as_uint(kly_kdl_get_prop(n, "guid"), 0) : 0;
    *hash = n ? kly_kdl_as_uint(kly_kdl_get_prop(n, "hash"), 0) : 0;
    return *guid != 0;
}

uint64_t assets_sidecar_guid(const char *assets_dir, const char *rel_path) {
    KlyStrBuf sb = { 0 };
    kly_path_join(&sb, assets_dir, rel_path);
    kly_sb_append_c(&sb, ".kmeta");
    KlyKdlDoc doc;
    uint64_t guid = 0, hash = 0;
    if (!read_sidecar(kly_sb_cstr(&sb), &doc, &guid, &hash)) guid = 0;
    kly_kdl_free(&doc);
    kly_sb_free(&sb);
    return guid;
}

/* ---- asset table ---- */

static Asset *asset_new(KlyAssetDb *db, const char *rel) {
    Asset *a = KLY_NEW(Asset);
    a->path = kly_strdup(rel);
    a->type = type_for(rel);
    kly_kdl_init(&a->meta);
    a->meta.arena.block_size = 1024;
    return a;
}

static void asset_free(Asset *a) {
    kly_kdl_free(&a->meta);
    kly_free(a->path);
    kly_free(a->error);
    kly_free(a);
}

static Asset *find_guid(const KlyAssetDb *db, uint64_t guid) {
    uint64_t p;
    return guid && kly_map_get(&db->by_guid, guid, &p) ? (Asset *)(uintptr_t)p : NULL;
}

static int32_t find_path_index(const KlyAssetDb *db, const char *rel) {
    uint32_t lo = 0, hi = db->assets.len;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        int c = strcmp(db->assets.data[mid]->path, rel);
        if (c == 0) return (int32_t)mid;
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return -1;
}

static int cmp_asset_path(const void *a, const void *b) {
    return strcmp((*(Asset *const *)a)->path, (*(Asset *const *)b)->path);
}

static void push_event(KlyAssetDb *db, KlyAssetEventType type, uint64_t guid) {
    kly_vec_push(&db->events, (KlyAssetEvent){ type, guid });
}

/* ---- open / close ---- */

static bool read_index(KlyAssetDb *db, const char *path);

KlyAssetDb *kly_assets_open(const KlyAssetDbDesc *desc) {
    if (!desc || !desc->project_dir) return NULL;
    KlyAssetDb *db = KLY_NEW(KlyAssetDb);
    db->project_dir = kly_strdup(desc->project_dir);
    db->assets_dir = path_join(desc->project_dir, "assets");
    if (desc->cooked_dir) {
        db->cooked_dir = kly_strdup(desc->cooked_dir);
    } else {
        KlyStrBuf sb = { 0 };
        kly_path_join(&sb, desc->project_dir, ".klyto/cooked");
        db->cooked_dir = sb.data;
    }
    db->jobs = desc->jobs;
    kly_mutex_init(&db->done_lock);
    if (desc->index_path) {
        db->indexed = true;
        if (!read_index(db, desc->index_path)) {
            kly_assets_close(db);
            return NULL;
        }
    } else {
        kly_fs_mkdirs(db->assets_dir);
        kly_fs_mkdirs(db->cooked_dir);
        kly_assets_scan(db);
    }
    g_current = db;
    return db;
}

void kly_assets_close(KlyAssetDb *db) {
    if (!db) return;
    if (db->jobs) kly_job_wait(db->jobs, &db->counter);
    if (g_current == db) g_current = NULL;
    kly_vec_foreach(Asset *, a, &db->assets) asset_free(*a);
    kly_vec_free(&db->assets);
    kly_map_free(&db->by_guid);
    kly_vec_free(&db->events);
    kly_vec_free(&db->done);
    kly_mutex_destroy(&db->done_lock);
    kly_free(db->project_dir);
    kly_free(db->assets_dir);
    kly_free(db->cooked_dir);
    kly_free(db);
}

void kly_assets_set_current(KlyAssetDb *db) { g_current = db; }
KlyAssetDb *kly_assets_current(void) { return g_current; }

/* ---- lookup ---- */

KlyAssetRef kly_assets_find(const KlyAssetDb *db, const char *path) {
    int32_t i = find_path_index(db, path);
    return i >= 0 ? db->assets.data[i]->guid : 0;
}

KlyAssetRef kly_assets_by_guid(const KlyAssetDb *db, uint64_t guid) {
    if (builtin_cook_key(guid)) return guid;
    return find_guid(db, guid) ? guid : 0;
}

/* A built-in asset's info (builtin.c): no file, always cooked. */
static bool builtin_info(uint64_t guid, KlyAssetInfo *out) {
    static const char *const paths[KLY_BUILTIN_SHAPE_COUNT] = { "", "Built-in: Cube", "Built-in: Sphere", "Built-in: Cylinder",
                                                                "Built-in: Capsule", "Built-in: Plane", "Built-in: Ramp" };
    uint64_t key = builtin_cook_key(guid);
    if (!key) return false;
    KlyBuiltinShape shape = kly_builtin_model_shape(guid);
    memset(out, 0, sizeof *out);
    out->ref = guid;
    out->type = shape ? KLY_ASSET_MODEL : KLY_ASSET_IMAGE;
    out->path = shape ? paths[shape] : "Built-in: Grid";
    out->content_hash = key;
    out->cook_state = KLY_COOK_READY;
    out->cook_key = key;
    return true;
}

static void fill_info(const Asset *a, KlyAssetInfo *out) {
    out->ref = a->guid;
    out->type = a->type;
    out->path = a->path;
    out->content_hash = a->content_hash;
    out->cook_state = a->state;
    out->warnings = a->warnings;
    out->cook_key = a->cooked_key;
    out->error = a->error;
}

bool kly_assets_info(const KlyAssetDb *db, KlyAssetRef ref, KlyAssetInfo *out) {
    if (builtin_info(ref, out)) return true;
    const Asset *a = find_guid(db, ref);
    if (!a) return false;
    fill_info(a, out);
    return true;
}

uint32_t kly_assets_count(const KlyAssetDb *db) { return db->assets.len; }

bool kly_assets_at(const KlyAssetDb *db, uint32_t i, KlyAssetInfo *out) {
    if (i >= db->assets.len) return false;
    fill_info(db->assets.data[i], out);
    return true;
}

const KlyKdlNode *kly_assets_settings(const KlyAssetDb *db, KlyAssetRef ref) {
    const Asset *a = find_guid(db, ref);
    return a ? a->settings : NULL;
}

bool kly_assets_set_setting(KlyAssetDb *db, KlyAssetRef ref, const char *key, KlyKdlValue value) {
    Asset *a = find_guid(db, ref);
    if (!a || db->indexed) return false;
    if (value.type == KLY_KDL_STRING) value = kly_kdl_str(&a->meta, value.s);
    set_child_value(&a->meta, a->settings, key, value);
    return write_sidecar(db, a);
}

/* Cooked files are named by GUID and cook key. A recook writes a new
 * file instead of replacing one a reader may have mapped (Windows can't
 * replace a mapped file), and a file whose name matches the current key
 * is current by construction, so incremental checks are a stat. */
static void cooked_file_path(const KlyAssetDb *db, uint64_t guid, uint64_t key, KlyStrBuf *sb) {
    char name[48];
    snprintf(name, sizeof name, "%016llx-%016llx.kc", (unsigned long long)guid, (unsigned long long)key);
    kly_path_join(sb, db->cooked_dir, name);
}

bool kly_assets_cooked_path(const KlyAssetDb *db, KlyAssetRef ref, KlyStrBuf *sb) {
    const Asset *a = find_guid(db, ref);
    if (!a || !a->cooked_key) return false;
    cooked_file_path(db, a->guid, a->cooked_key, sb);
    return true;
}

/* ---- scanning ---- */

typedef struct SourceFile {
    char *rel;
    bool has_sidecar;
    uint64_t dir_stamp;        /* hash of names, sizes and mtimes in its directory */
} SourceFile;

typedef KlyVec(SourceFile) SourceVec;
typedef KlyVec(char *) CStrVec;

static void list_tree(const char *abs, const char *rel, SourceVec *files, CStrVec *sidecars) {
    KlyPathList names = { 0 };
    if (!kly_fs_list(abs, &names)) return;
    for (uint32_t i = 0; i < names.len; ++i) {
        const char *name = names.data[i];
        if (name[0] == '.') continue; /* hidden files, editor temp files */
        char *child_abs = path_join(abs, name);
        char *child_rel = rel[0] ? path_join(rel, name) : kly_strdup(name);
        if (kly_fs_is_dir(child_abs)) {
            list_tree(child_abs, child_rel, files, sidecars);
            kly_free(child_rel);
        } else if (ext_eq(kly_path_extension(kly_str(name)), "kmeta")) {
            kly_vec_push(sidecars, child_rel);
        } else {
            kly_vec_push(files, (SourceFile){ child_rel, false, 0 });
        }
        kly_free(child_abs);
    }
    kly_fs_list_free(&names);
}

static int cmp_source(const void *a, const void *b) {
    return strcmp(((const SourceFile *)a)->rel, ((const SourceFile *)b)->rel);
}
static int cmp_cstr(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static bool cstr_sorted_has(const CStrVec *v, const char *s) {
    return v->len && bsearch(&s, v->data, v->len, sizeof(char *), cmp_cstr) != NULL;
}

/* An orphan sidecar: its source file is gone. A sidecar-less file with the
 * same content hash adopts its GUID and settings (a move without sidecar). */
typedef struct Orphan {
    char *source_rel;          /* path the sidecar describes */
    uint64_t guid, hash;
    bool claimed;
} Orphan;

static void install(KlyAssetDb *db, Asset *a) {
    kly_vec_push(&db->assets, a);
    kly_map_set(&db->by_guid, a->guid, (uint64_t)(uintptr_t)a);
}

static uint64_t fresh_guid(const KlyAssetDb *db) {
    uint64_t g;
    do g = kly_guid_random();
    while (find_guid(db, g) || kly_builtin_guid(g)); /* the built-ins' range is reserved */
    return g;
}

typedef struct PendingFile {
    SourceFile *f;
    KlyKdlDoc doc;
    bool have_doc;
    uint64_t guid, stored_hash;
    Asset *prev;               /* record from the previous scan, if any */
    uint64_t meta_mtime;
} PendingFile;

static int cmp_source_ptr(const void *a, const void *b) {
    return strcmp((*(SourceFile *const *)a)->rel, (*(SourceFile *const *)b)->rel);
}

static int32_t find_in(const AssetPtrVec *v, const char *rel) {
    uint32_t lo = 0, hi = v->len;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        int c = strcmp(v->data[mid]->path, rel);
        if (c == 0) return (int32_t)mid;
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return -1;
}

/* Installs a file whose sidecar named a GUID no other file holds. */
static void process_known(KlyAssetDb *db, PendingFile *pf) {
    SourceFile *f = pf->f;
    char *abs = path_join(db->assets_dir, f->rel);
    Asset *a = pf->prev;
    if (a) {
        a->seen = true;
        if (pf->have_doc) {
            kly_kdl_free(&a->meta);
            a->meta = pf->doc;
            bind_settings(a);
        }
        a->meta_mtime = pf->meta_mtime;
        if (strcmp(a->path, f->rel) != 0) {
            kly_free(a->path);
            a->path = kly_strdup(f->rel);
            a->type = type_for(f->rel);
            push_event(db, KLY_ASSET_MOVED, a->guid);
        }
        uint64_t mtime = 0, size = 0;
        file_stat(abs, &mtime, &size);
        bool deps_changed = a->type == KLY_ASSET_MODEL && a->dir_stamp != f->dir_stamp;
        a->dir_stamp = f->dir_stamp;
        if (mtime != a->mtime || size != a->size || deps_changed) {
            uint64_t h = a->content_hash;
            hash_file(abs, &h);
            a->mtime = mtime;
            a->size = size;
            if (h != a->content_hash) {
                a->content_hash = h;
                push_event(db, KLY_ASSET_CHANGED, a->guid);
                write_sidecar(db, a);
            }
        }
    } else {
        a = asset_new(db, f->rel);
        a->guid = pf->guid;
        kly_kdl_free(&a->meta);
        a->meta = pf->doc;
        bind_settings(a);
        file_stat(abs, &a->mtime, &a->size);
        hash_file(abs, &a->content_hash);
        a->meta_mtime = pf->meta_mtime;
        a->dir_stamp = f->dir_stamp;
        if (a->content_hash != pf->stored_hash) write_sidecar(db, a); /* edited while closed */
        push_event(db, KLY_ASSET_ADDED, a->guid);
    }
    install(db, a);
    kly_free(abs);
}

uint32_t kly_assets_scan(KlyAssetDb *db) {
    if (db->indexed) return 0; /* a cooked build: its index is all there is */
    uint32_t events_before = db->events.len;
    SourceVec files = { 0 };
    CStrVec sidecars = { 0 };
    list_tree(db->assets_dir, "", &files, &sidecars);
    if (files.len) qsort(files.data, files.len, sizeof(SourceFile), cmp_source);
    if (sidecars.len) qsort(sidecars.data, sidecars.len, sizeof(char *), cmp_cstr);

    /* Directory stamps: a model is rehashed when anything next to it
     * changes, since its external buffers live there. */
    KlyMap stamps = { 0 };
    kly_vec_foreach(SourceFile, f, &files) {
        char *abs = path_join(db->assets_dir, f->rel);
        uint64_t mtime = 0, size = 0;
        file_stat(abs, &mtime, &size);
        kly_free(abs);
        uint64_t dir = kly_hash_str(kly_path_dirname(kly_str(f->rel)));
        uint64_t st = kly_map_get_or(&stamps, dir, dir);
        st = kly_hash_combine(kly_hash_combine(st, kly_hash_cstr(f->rel)), kly_hash_combine(mtime, size));
        kly_map_set(&stamps, dir, st);
    }
    kly_vec_foreach(SourceFile, f, &files)
        f->dir_stamp = kly_map_get_or(&stamps, kly_hash_str(kly_path_dirname(kly_str(f->rel))), 0);
    kly_map_free(&stamps);

    KlyStrBuf tmp = { 0 };
    kly_vec_foreach(SourceFile, f, &files) {
        kly_sb_clear(&tmp);
        kly_sb_append_c(&tmp, f->rel);
        kly_sb_append_c(&tmp, ".kmeta");
        f->has_sidecar = cstr_sorted_has(&sidecars, kly_sb_cstr(&tmp));
    }

    /* Old table, by path; rebuilt below. */
    AssetPtrVec old = db->assets;
    memset(&db->assets, 0, sizeof db->assets);
    kly_map_clear(&db->by_guid);
    kly_vec_foreach(Asset *, a, &old)(*a)->seen = false;

    KlyVec(SourceFile *) pass2 = { 0 };

    /* Pass 1: files with sidecars (GUID known from the sidecar). Files whose
     * GUID and path both match the previous scan go first, so when a file
     * is copied together with its sidecar the original keeps the GUID and
     * the copy is treated as new. Unchanged sidecars aren't re-parsed. */
    KlyMap old_by_guid = { 0 };
    kly_vec_foreach(Asset *, a, &old) kly_map_set(&old_by_guid, (*a)->guid, (uint64_t)(uintptr_t)*a);
    KlyVec(PendingFile) deferred = { 0 };
    kly_vec_foreach(SourceFile, f, &files) {
        if (!f->has_sidecar) {
            kly_vec_push(&pass2, f);
            continue;
        }
        PendingFile pf = { .f = f };
        char *sc = sidecar_path(db, f->rel);
        pf.meta_mtime = file_mtime(sc);
        int32_t oi = find_in(&old, f->rel);
        Asset *same = oi >= 0 ? old.data[oi] : NULL;
        if (same && same->meta_mtime == pf.meta_mtime && pf.meta_mtime) {
            pf.guid = same->guid;
            pf.prev = same;
        } else if (read_sidecar(sc, &pf.doc, &pf.guid, &pf.stored_hash)) {
            pf.have_doc = true;
            uint64_t p;
            if (kly_map_get(&old_by_guid, pf.guid, &p)) pf.prev = (Asset *)(uintptr_t)p;
        } else {
            kly_kdl_free(&pf.doc);
            kly_vec_push(&pass2, f); /* malformed: re-import as new */
            kly_free(sc);
            continue;
        }
        kly_free(sc);
        if (pf.prev && strcmp(pf.prev->path, f->rel) == 0 && !find_guid(db, pf.guid)) process_known(db, &pf);
        else kly_vec_push(&deferred, pf);
    }
    kly_vec_foreach(PendingFile, pf, &deferred) {
        if (find_guid(db, pf->guid) || (pf->prev && pf->prev->seen)) {
            /* Another file already holds this GUID: a copy with its sidecar. */
            if (pf->have_doc) kly_kdl_free(&pf->doc);
            kly_vec_push(&pass2, pf->f);
            continue;
        }
        process_known(db, pf);
    }
    kly_vec_free(&deferred);
    kly_map_free(&old_by_guid);
    if (pass2.len > 1) qsort(pass2.data, pass2.len, sizeof(SourceFile *), cmp_source_ptr);

    /* Pass 2: files without (usable) sidecars. Candidates for adoption are
     * old assets that vanished and orphan sidecars on disk. */
    KlyVec(Orphan) orphans = { 0 };
    if (pass2.len) {
        kly_vec_foreach(char *, s, &sidecars) {
            KlyStr src = { *s, strlen(*s) - strlen(".kmeta") };
            char *src_rel = kly_strndup(src.ptr, src.len);
            SourceFile key = { src_rel, false, 0 };
            if (files.len && bsearch(&key, files.data, files.len, sizeof(SourceFile), cmp_source)) {
                kly_free(src_rel);
                continue;
            }
            char *sc = path_join(db->assets_dir, *s);
            KlyKdlDoc doc;
            uint64_t guid = 0, hash = 0;
            if (read_sidecar(sc, &doc, &guid, &hash) && !find_guid(db, guid))
                kly_vec_push(&orphans, (Orphan){ src_rel, guid, hash, false });
            else
                kly_free(src_rel);
            kly_kdl_free(&doc);
            kly_free(sc);
        }
    }
    for (uint32_t i = 0; i < pass2.len; ++i) {
        SourceFile *f = pass2.data[i];
        char *abs = path_join(db->assets_dir, f->rel);
        uint64_t hash = 0, mtime = 0, size = 0;
        hash_file(abs, &hash);
        file_stat(abs, &mtime, &size);
        kly_free(abs);

        Asset *a = NULL;
        /* A vanished asset with the same content (moved without sidecar
         * inside one session). */
        kly_vec_foreach(Asset *, o, &old) {
            if (a || (*o)->seen || (*o)->content_hash != hash || find_guid(db, (*o)->guid)) continue;
            a = *o;
        }
        if (a) {
            a->seen = true;
            if (strcmp(a->path, f->rel) != 0) {
                char *old_sc = sidecar_path(db, a->path);
                kly_fs_remove(old_sc);
                kly_free(old_sc);
                kly_free(a->path);
                a->path = kly_strdup(f->rel);
                a->type = type_for(f->rel);
                push_event(db, KLY_ASSET_MOVED, a->guid);
            }
            a->mtime = mtime;
            a->size = size;
            a->dir_stamp = f->dir_stamp;
            write_sidecar(db, a); /* recreates a deleted sidecar too */
            install(db, a);
            continue;
        }
        a = asset_new(db, f->rel);
        a->content_hash = hash;
        a->mtime = mtime;
        a->size = size;
        a->dir_stamp = f->dir_stamp;
        Orphan *adopt = NULL;
        kly_vec_foreach(Orphan, o, &orphans) {
            if (!adopt && !o->claimed && o->hash == hash && !find_guid(db, o->guid)) adopt = o;
        }
        if (adopt) {
            /* Keep the orphan's settings: move its sidecar along. */
            adopt->claimed = true;
            char *from = sidecar_path(db, adopt->source_rel);
            KlyKdlDoc doc;
            uint64_t g, h;
            if (read_sidecar(from, &doc, &g, &h)) {
                kly_kdl_free(&a->meta);
                a->meta = doc;
            } else {
                kly_kdl_free(&doc);
            }
            kly_fs_remove(from);
            kly_free(from);
            a->guid = adopt->guid;
            bind_settings(a);
            push_event(db, KLY_ASSET_MOVED, a->guid);
        } else {
            a->guid = fresh_guid(db);
            bind_settings(a);
            default_settings(a);
            push_event(db, KLY_ASSET_ADDED, a->guid);
        }
        write_sidecar(db, a);
        install(db, a);
    }

    /* Whatever is left of the old table was removed. */
    kly_vec_foreach(Asset *, o, &old) {
        if ((*o)->seen) continue;
        push_event(db, KLY_ASSET_REMOVED, (*o)->guid);
        asset_free(*o);
    }
    kly_vec_free(&old);
    if (db->assets.len) qsort(db->assets.data, db->assets.len, sizeof(Asset *), cmp_asset_path);

    kly_vec_foreach(Orphan, o, &orphans) kly_free(o->source_rel);
    kly_vec_free(&orphans);
    kly_vec_free(&pass2);
    kly_vec_foreach(SourceFile, f, &files) kly_free(f->rel);
    kly_vec_free(&files);
    kly_vec_foreach(char *, s, &sidecars) kly_free(*s);
    kly_vec_free(&sidecars);
    kly_sb_free(&tmp);
    return db->events.len - events_before;
}

/* ---- cooking ---- */

typedef struct CookJob {
    KlyAssetDb *db;
    CookInput in;
    char *source_path;
    char *cooked_path;
    KlyKdlDoc settings_doc;
} CookJob;

/* A registered importer: source bytes -> payload -> one DATA section. */
static bool cook_registered(const CookInput *in, CookOutput *out) {
    const KlyAssetImporter *imp = importer_of(in->type);
    if (!imp) return false;
    size_t size;
    char *src = kly_fs_read(in->source_path, &size);
    if (!src) {
        COOK_ERROR(out, "can't read %s", in->source_path);
        return false;
    }
    KlyStrBuf payload = { 0 };
    char err[200] = { 0 };
    bool ok = imp->cook(src, size, in->settings, &payload, err, sizeof err);
    kly_free(src);
    if (!ok) {
        COOK_ERROR(out, "%s: %s", in->source_path, err[0] ? err : "the importer failed");
        kly_sb_free(&payload);
        return false;
    }
    CookWriter w;
    cw_init(&w, imp->kind, in->guid, in->key);
    cw_section(&w, KLY_FOURCC('D', 'A', 'T', 'A'), (uint32_t)payload.len, payload.data, payload.len);
    cw_finish(&w, out);
    cw_free(&w);
    kly_sb_free(&payload);
    return true;
}

/* Stored cook errors name files relative to the project ("assets/a.png"),
 * so they read the same on every machine and in shared projects: every
 * occurrence of the project directory followed by a separator is cut. */
static void project_relative(char *text, const char *project_dir) {
    size_t n = strlen(project_dir);
    while (n > 1 && (project_dir[n - 1] == '/' || project_dir[n - 1] == '\\')) n--;
    if (!n) return;
    for (char *p = text; (p = strstr(p, project_dir)) != NULL;) {
        if (p[n] != '/' && p[n] != '\\') {
            p += n;
            continue;
        }
        memmove(p, p + n + 1, strlen(p + n + 1) + 1);
    }
}

static void run_cook(void *arg) {
    CookJob *job = (CookJob *)arg;
    CookOutput out = { 0 };
    bool ok;
    switch (job->in.type) {
    case KLY_ASSET_MODEL: ok = cook_model(&job->in, &out); break;
    case KLY_ASSET_IMAGE: ok = cook_image(&job->in, &out); break;
    case KLY_ASSET_AUDIO: ok = cook_audio(&job->in, &out); break;
    default: ok = cook_registered(&job->in, &out); break;
    }
    if (ok && !kly_fs_write(job->cooked_path, out.bytes.data, out.bytes.len)) {
        ok = false;
        COOK_ERROR(&out, "can't write the cooked file %s", job->cooked_path);
    }
    CookResult r = { job->in.guid, job->in.key, out.warnings, ok, { 0 } };
    if (!ok) {
        snprintf(r.error, sizeof r.error, "%s", out.error[0] ? out.error : "the importer failed");
        project_relative(r.error, job->db->project_dir);
    }
    kly_mutex_lock(&job->db->done_lock);
    kly_vec_push(&job->db->done, r);
    kly_mutex_unlock(&job->db->done_lock);
    kly_vec_free(&out.bytes);
    kly_kdl_free(&job->settings_doc);
    kly_free(job->source_path);
    kly_free(job->cooked_path);
    kly_free(job);
}

uint32_t kly_assets_cook(KlyAssetDb *db) {
    uint32_t scheduled = 0;
    if (db->indexed) return 0;
    KlyStrBuf sb = { 0 };
    kly_vec_foreach(Asset *, ap, &db->assets) {
        Asset *a = *ap;
        if (a->type == KLY_ASSET_UNKNOWN || a->cooking) continue;
        if (!a->salt_known) {
            a->salt_known = true;
            a->salt = 0;
            const KlyAssetImporter *imp = importer_of(a->type);
            if (imp && imp->salt) {
                KlyStrBuf p = { 0 };
                kly_path_join(&p, db->assets_dir, a->path);
                size_t n = 0;
                char *src = kly_fs_read(kly_sb_cstr(&p), &n);
                if (src) a->salt = imp->salt(src, n);
                kly_free(src);
                kly_sb_free(&p);
            }
        }
        uint64_t key = cook_key(a);
        if (a->state == KLY_COOK_READY && a->cooked_key == key) continue;
        if (a->state == KLY_COOK_FAILED && a->pending_key == key) continue; /* same inputs, same failure */
        kly_sb_clear(&sb);
        cooked_file_path(db, a->guid, key, &sb);
        if (kly_fs_exists(kly_sb_cstr(&sb))) {
            /* Cooked earlier (previous session, or the source went back to
             * an earlier version): current without recooking. */
            bool was_other = a->cooked_key && a->cooked_key != key;
            a->cooked_key = key;
            a->state = KLY_COOK_READY;
            if (was_other) push_event(db, KLY_ASSET_COOKED, a->guid);
            continue;
        }

        CookJob *job = KLY_NEW(CookJob);
        job->db = db;
        job->source_path = path_join(db->assets_dir, a->path);
        job->cooked_path = kly_strdup(kly_sb_cstr(&sb));
        /* The job gets its own copy of the settings so it never touches the
         * table while the main thread mutates it. */
        kly_kdl_init(&job->settings_doc);
        job->settings_doc.arena.block_size = 1024;
        KlyStrBuf st = { 0 };
        settings_text(a, &st);
        kly_kdl_parse(&job->settings_doc, kly_sb_str(&st));
        kly_sb_free(&st);
        job->in = (CookInput){ a->type, a->guid, key, job->source_path, db->assets_dir, &job->settings_doc.root };
        a->cooking = true;
        a->pending_key = key;
        a->state = KLY_COOK_QUEUED;
        scheduled++;
        if (db->jobs) kly_job_submit(db->jobs, run_cook, job, KLY_JOB_LOW, &db->counter);
        else run_cook(job);
    }
    kly_sb_free(&sb);
    return scheduled;
}

static int cmp_result(const void *a, const void *b) {
    uint64_t x = ((const CookResult *)a)->guid, y = ((const CookResult *)b)->guid;
    return x < y ? -1 : x > y;
}

void kly_assets_update(KlyAssetDb *db) {
    kly_mutex_lock(&db->done_lock);
    KlyVec(CookResult) done = { db->done.data, db->done.len, db->done.cap };
    memset(&db->done, 0, sizeof db->done);
    kly_mutex_unlock(&db->done_lock);
    if (done.len > 1) qsort(done.data, done.len, sizeof(CookResult), cmp_result);
    kly_vec_foreach(CookResult, r, &done) {
        Asset *a = find_guid(db, r->guid);
        if (!a) continue; /* removed while cooking */
        a->cooking = false;
        a->warnings = r->warnings;
        if (r->ok) {
            if (a->cooked_key && a->cooked_key != r->key) {
                /* Best effort: fails harmlessly while a reader maps it. */
                KlyStrBuf old = { 0 };
                cooked_file_path(db, a->guid, a->cooked_key, &old);
                kly_fs_remove(kly_sb_cstr(&old));
                kly_sb_free(&old);
            }
            a->cooked_key = r->key;
            a->state = KLY_COOK_READY;
            kly_free(a->error);
            a->error = NULL;
            push_event(db, KLY_ASSET_COOKED, a->guid);
        } else {
            /* cooked_key keeps naming the last good cook, which stays
             * mappable until the source is fixed. */
            a->state = KLY_COOK_FAILED;
            kly_free(a->error);
            a->error = kly_strdup(r->error);
            push_event(db, KLY_ASSET_COOK_FAILED, a->guid);
        }
    }
    kly_vec_free(&done);
}

void kly_assets_wait(KlyAssetDb *db) {
    if (db->jobs) kly_job_wait(db->jobs, &db->counter);
    kly_assets_update(db);
}

uint32_t kly_assets_poll(KlyAssetDb *db) {
    uint32_t before = db->events.len - db->event_head;
    kly_assets_scan(db);
    kly_assets_cook(db);
    kly_assets_update(db);
    return db->events.len - db->event_head - before;
}

bool kly_assets_next_event(KlyAssetDb *db, KlyAssetEvent *out) {
    if (db->event_head >= db->events.len) {
        kly_vec_clear(&db->events);
        db->event_head = 0;
        return false;
    }
    *out = db->events.data[db->event_head++];
    return true;
}

uint32_t kly_assets_cooking(const KlyAssetDb *db) {
    uint32_t n = 0;
    kly_vec_foreach(Asset *, a, &db->assets) n += (*a)->cooking;
    return n;
}

bool kly_assets_reimport(KlyAssetDb *db, KlyAssetRef ref) {
    Asset *a = find_guid(db, ref);
    if (!a || db->indexed) return false;
    a->mtime = 0; /* rehash on the next scan */
    a->size = UINT64_MAX;
    a->meta_mtime = 0; /* re-read the sidecar */
    a->salt_known = false; /* and the importer's salt */
    if (a->state == KLY_COOK_FAILED) a->pending_key = 0;
    return true;
}

bool kly_assets_map(const KlyAssetDb *db, KlyAssetRef ref, KlyMappedFile *out) {
    const void *data;
    size_t size;
    if (kly_builtin_asset_data(ref, &data, &size)) {
        *out = (KlyMappedFile){ data, size, NULL }; /* no handle: unmapping only clears it */
        return true;
    }
    if (!db) {
        memset(out, 0, sizeof *out);
        return false;
    }
    KlyStrBuf sb = { 0 };
    bool ok = kly_assets_cooked_path(db, ref, &sb) && kly_cooked_map(kly_sb_cstr(&sb), out);
    kly_sb_free(&sb);
    return ok;
}

/* ---- cooked builds: the asset index ---- */

#define KIDX_VERSION 1

static KlyAssetType type_from_name(const char *name) {
    if (strcmp(name, "model") == 0) return KLY_ASSET_MODEL;
    if (strcmp(name, "image") == 0) return KLY_ASSET_IMAGE;
    if (strcmp(name, "audio") == 0) return KLY_ASSET_AUDIO;
    return kly_assets_registered_type(name);
}

bool kly_assets_write_index(const KlyAssetDb *db, const char *path, KlyAssetFilterFn keep, void *user, KlyStrBuf *err) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *h = kly_kdl_add(&doc, &doc.root, "kidx");
    kly_kdl_prop(&doc, h, "version", kly_kdl_int(KIDX_VERSION));
    bool ok = true;
    kly_vec_foreach(Asset *, ap, &db->assets) {
        const Asset *a = *ap;
        if (keep) {
            KlyAssetInfo info;
            fill_info(a, &info);
            if (!keep(user, &info)) continue;
        }
        if (a->type != KLY_ASSET_UNKNOWN && (a->state != KLY_COOK_READY || !a->cooked_key)) {
            if (err) kly_sb_appendf(err, "%s is not cooked%s%s\n", a->path, a->error ? ": " : "", a->error ? a->error : "");
            ok = false;
            continue;
        }
        KlyKdlNode *n = kly_kdl_add(&doc, &doc.root, "asset");
        kly_kdl_arg(&doc, n, kly_kdl_uint(a->guid));
        kly_kdl_prop(&doc, n, "type", kly_kdl_str(&doc, type_name(a->type)));
        kly_kdl_prop(&doc, n, "path", kly_kdl_str(&doc, a->path));
        kly_kdl_prop(&doc, n, "key", kly_kdl_uint(a->type == KLY_ASSET_UNKNOWN ? 0 : a->cooked_key));
        kly_kdl_prop(&doc, n, "hash", kly_kdl_uint(a->content_hash));
    }
    if (ok && !kly_kdl_write_file(&doc, path)) {
        if (err) kly_sb_appendf(err, "can't write %s\n", path);
        ok = false;
    }
    kly_kdl_free(&doc);
    return ok;
}

static bool read_index(KlyAssetDb *db, const char *path) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    if (!kly_kdl_parse_file(&doc, path)) {
        kly_log_error("assets: can't read the asset index %s: %s", path, doc.error[0] ? doc.error : "missing");
        kly_kdl_free(&doc);
        return false;
    }
    const KlyKdlNode *h = kly_kdl_child(&doc.root, "kidx");
    int64_t version = h ? kly_kdl_as_int(kly_kdl_get_prop(h, "version"), 0) : 0;
    bool ok = version == KIDX_VERSION;
    if (!ok) kly_log_error("assets: %s is not an asset index this engine reads (version %lld)", path, (long long)version);
    KlyStrBuf cooked = { 0 };
    uint32_t missing = 0;
    kly_kdl_foreach_child(&doc.root, n) {
        if (!ok) break;
        if (strcmp(n->name, "asset") != 0) continue;
        uint64_t guid = kly_kdl_as_uint(kly_kdl_get_arg(n, 0), 0);
        const char *rel = kly_kdl_as_str(kly_kdl_get_prop(n, "path"), NULL);
        if (!guid || !rel || find_guid(db, guid)) {
            kly_log_error("assets: %s: line %u: a bad or repeated asset entry", path, n->line);
            ok = false;
            break;
        }
        Asset *a = asset_new(db, rel);
        a->guid = guid;
        a->type = type_from_name(kly_kdl_as_str(kly_kdl_get_prop(n, "type"), "unknown"));
        a->content_hash = kly_kdl_as_uint(kly_kdl_get_prop(n, "hash"), 0);
        a->cooked_key = kly_kdl_as_uint(kly_kdl_get_prop(n, "key"), 0);
        a->state = a->cooked_key ? KLY_COOK_READY : KLY_COOK_NONE;
        a->salt_known = true;
        bind_settings(a);
        if (a->cooked_key) {
            kly_sb_clear(&cooked);
            cooked_file_path(db, a->guid, a->cooked_key, &cooked);
            if (!kly_fs_exists(kly_sb_cstr(&cooked))) {
                if (missing++ < 8) kly_log_error("assets: %s: the cooked file of %s is missing", path, a->path);
            }
        }
        install(db, a);
    }
    kly_sb_free(&cooked);
    kly_kdl_free(&doc);
    if (missing) {
        kly_log_error("assets: %u cooked file(s) missing from %s", missing, db->cooked_dir);
        ok = false;
    }
    if (ok && db->assets.len > 1) qsort(db->assets.data, db->assets.len, sizeof(Asset *), cmp_asset_path);
    return ok;
}

bool kly_assets_indexed(const KlyAssetDb *db) { return db && db->indexed; }
const char *kly_assets_cooked_dir(const KlyAssetDb *db) { return db ? db->cooked_dir : NULL; }
