/* The animation library: skeletons, meshes, clips (with override layers),
 * rig setups and splines by id, and the import of cooked glTF models
 * (see anim.h). */
#include "anim_internal.h"

#include "kly/fs.h"

#include <math.h>
#include <stdio.h>

/* A rig setup kept as text until (and whenever) its skeleton is added. */
typedef struct SetupSource {
    uint64_t id, skeleton;
    char *text;              /* the rig node's children */
} SetupSource;

/* Where load_dir found a rig setup (editors write it back there). */
typedef struct SetupFile {
    uint64_t id;
    char *path;
    uint32_t ordinal;        /* the file's rig nodes in load order (top level, then inside kanim) */
} SetupFile;

typedef struct ClipEntry {
    uint64_t id;
    KlyClip source, layer, effective;
    bool has_source, has_layer, has_effective;
} ClipEntry;

struct KlyAnimLibrary {
    KlyMap skeletons, meshes, splines, setups; /* id -> pointer */
    KlyMap clip_index;                         /* id -> entry index + 1 */
    KlyVec(ClipEntry *) clips;                 /* insertion order */
    KlyMap graphs;                             /* id -> KlyAnimGraph * */
    KlyMap spline_names;                       /* id -> char * (owned): the .kspline's path under its dir */
    KlyVec(SetupSource) setup_sources;
    KlyVec(SetupFile) setup_files;
    uint64_t generation;
};

KlyAnimLibrary *kly_anim_library_create(void) { return KLY_NEW(KlyAnimLibrary); }

static void clip_entry_free(ClipEntry *e) {
    if (e->has_source) kly_clip_free(&e->source);
    if (e->has_layer) kly_clip_free(&e->layer);
    if (e->has_effective) kly_clip_free(&e->effective);
    kly_free(e);
}

void kly_anim_library_destroy(KlyAnimLibrary *lib) {
    if (!lib) return;
    for (uint32_t i = 0; i < lib->skeletons.count; i++) kly_skeleton_destroy((KlySkeleton *)(uintptr_t)lib->skeletons.values[i]);
    for (uint32_t i = 0; i < lib->meshes.count; i++) kly_anim_mesh_destroy((KlyAnimMesh *)(uintptr_t)lib->meshes.values[i]);
    for (uint32_t i = 0; i < lib->splines.count; i++) kly_spline_destroy((KlySpline *)(uintptr_t)lib->splines.values[i]);
    for (uint32_t i = 0; i < lib->setups.count; i++) {
        KlyRigSetup *s = (KlyRigSetup *)(uintptr_t)lib->setups.values[i];
        kly_rig_setup_free(s);
        kly_free(s);
    }
    kly_vec_foreach(ClipEntry *, e, &lib->clips) clip_entry_free(*e);
    for (uint32_t i = 0; i < lib->graphs.count; i++) kly_anim_graph_destroy((KlyAnimGraph *)(uintptr_t)lib->graphs.values[i]);
    kly_map_free(&lib->graphs);
    kly_vec_foreach(SetupSource, ss, &lib->setup_sources) kly_free(ss->text);
    kly_vec_free(&lib->setup_sources);
    kly_vec_foreach(SetupFile, sf, &lib->setup_files) kly_free(sf->path);
    kly_vec_free(&lib->setup_files);
    kly_vec_free(&lib->clips);
    kly_map_free(&lib->skeletons);
    kly_map_free(&lib->meshes);
    kly_map_free(&lib->splines);
    for (uint32_t i = 0; i < lib->spline_names.count; i++) kly_free((char *)(uintptr_t)lib->spline_names.values[i]);
    kly_map_free(&lib->spline_names);
    kly_map_free(&lib->setups);
    kly_map_free(&lib->clip_index);
    kly_free(lib);
}

uint64_t kly_anim_library_generation(const KlyAnimLibrary *lib) { return lib->generation; }

static void *get_ptr(const KlyMap *m, uint64_t id) {
    uint64_t v;
    return kly_map_get(m, id, &v) ? (void *)(uintptr_t)v : NULL;
}

static void put_setup(KlyAnimLibrary *lib, uint64_t id, KlyRigSetup *setup);

/* Resolves a setup source against its skeleton (false if it has none yet
 * or the text is invalid; err gets the reason). */
static bool resolve_source(KlyAnimLibrary *lib, const SetupSource *src, KlyStrBuf *err) {
    const KlySkeleton *skel = get_ptr(&lib->skeletons, src->skeleton);
    if (!skel) return false;
    KlyKdlDoc d;
    kly_kdl_init(&d);
    bool ok = kly_kdl_parse(&d, kly_str(src->text));
    if (ok) {
        KlyRigSetup setup;
        ok = kly_rig_setup_read_kdl(&d.root, skel, &setup, err);
        if (ok) put_setup(lib, src->id, &setup);
    } else if (err) {
        kly_sb_appendf(err, "line %u: %s", d.error_line, d.error);
    }
    kly_kdl_free(&d);
    return ok;
}

void kly_anim_library_add_skeleton(KlyAnimLibrary *lib, uint64_t id, KlySkeleton *s) {
    KlySkeleton *old = get_ptr(&lib->skeletons, id);
    if (old && old != s) kly_skeleton_destroy(old);
    kly_map_set(&lib->skeletons, id, (uint64_t)(uintptr_t)s);
    lib->generation++;
    /* setups written by bone name follow their skeleton (re-imports too) */
    kly_vec_foreach(SetupSource, ss, &lib->setup_sources) if (ss->skeleton == id) {
        KlyStrBuf err = { 0 };
        if (!resolve_source(lib, ss, &err) && err.len)
            kly_log_warn("anim: rig setup %016llx: %s", (unsigned long long)ss->id, kly_sb_cstr(&err));
        kly_sb_free(&err);
    }
}

void kly_anim_library_add_mesh(KlyAnimLibrary *lib, uint64_t id, KlyAnimMesh *m) {
    KlyAnimMesh *old = get_ptr(&lib->meshes, id);
    if (old && old != m) kly_anim_mesh_destroy(old);
    kly_map_set(&lib->meshes, id, (uint64_t)(uintptr_t)m);
    lib->generation++;
}

bool kly_anim_library_update_mesh(KlyAnimLibrary *lib, uint64_t id, KlyAnimMesh *m) {
    KlyAnimMesh *old = get_ptr(&lib->meshes, id);
    if (old && m && old != m && kly_anim_mesh_assign(old, m) != UINT32_MAX) return true;
    kly_anim_library_add_mesh(lib, id, m);
    return false;
}

void kly_anim_library_add_spline(KlyAnimLibrary *lib, uint64_t id, KlySpline *s) {
    KlySpline *old = get_ptr(&lib->splines, id);
    if (old && old != s) kly_spline_destroy(old);
    kly_map_set(&lib->splines, id, (uint64_t)(uintptr_t)s);
    lib->generation++;
}

bool kly_anim_library_add_setup_kdl(KlyAnimLibrary *lib, uint64_t id, uint64_t skeleton, const KlyKdlNode *rig,
                                    KlyStrBuf *err) {
    if (!rig) return false;
    KlyStrBuf text = { 0 };
    kly_kdl_write(rig, &text);
    SetupSource *src = NULL;
    kly_vec_foreach(SetupSource, ss, &lib->setup_sources) if (ss->id == id) src = ss;
    if (src) kly_free(src->text);
    else src = kly_vec_push_zero(&lib->setup_sources);
    src->id = id;
    src->skeleton = skeleton;
    src->text = kly_strdup(kly_sb_cstr(&text));
    kly_sb_free(&text);
    if (!get_ptr(&lib->skeletons, skeleton)) return true; /* resolved when the skeleton arrives */
    return resolve_source(lib, src, err);
}

void kly_anim_library_add_setup(KlyAnimLibrary *lib, uint64_t id, KlyRigSetup *setup) {
    for (uint32_t i = 0; i < lib->setup_sources.len; i++)
        if (lib->setup_sources.data[i].id == id) {
            kly_free(lib->setup_sources.data[i].text);
            kly_vec_remove_at(&lib->setup_sources, i);
            break;
        }
    put_setup(lib, id, setup);
}

static void put_setup(KlyAnimLibrary *lib, uint64_t id, KlyRigSetup *setup) {
    KlyRigSetup *old = get_ptr(&lib->setups, id);
    if (old) {
        kly_rig_setup_free(old);
        kly_free(old);
    }
    KlyRigSetup *s = KLY_NEW(KlyRigSetup);
    *s = *setup;
    memset(setup, 0, sizeof *setup);
    kly_map_set(&lib->setups, id, (uint64_t)(uintptr_t)s);
    lib->generation++;
}

const KlySkeleton *kly_anim_library_skeleton(const KlyAnimLibrary *lib, uint64_t id) { return get_ptr(&lib->skeletons, id); }
const KlyAnimMesh *kly_anim_library_mesh(const KlyAnimLibrary *lib, uint64_t id) { return get_ptr(&lib->meshes, id); }

bool kly_anim_library_set_mesh_positions(KlyAnimLibrary *lib, uint64_t id, const uint32_t *indices, const KlyVec3 *positions,
                                         uint32_t count) {
    KlyAnimMesh *m = lib ? (KlyAnimMesh *)get_ptr(&lib->meshes, id) : NULL;
    return m && kly_anim_mesh_set_positions(m, indices, positions, count);
}
const KlySpline *kly_anim_library_spline(const KlyAnimLibrary *lib, uint64_t id) { return get_ptr(&lib->splines, id); }
uint32_t kly_anim_library_spline_count(const KlyAnimLibrary *lib) { return lib->splines.count; }
uint64_t kly_anim_library_spline_id_at(const KlyAnimLibrary *lib, uint32_t i) {
    return i < lib->splines.count ? lib->splines.keys[i] : 0;
}
const char *kly_anim_library_spline_name(const KlyAnimLibrary *lib, uint64_t id) {
    return (const char *)(uintptr_t)kly_map_get_or(&lib->spline_names, id, 0);
}
const KlyRigSetup *kly_anim_library_setup(const KlyAnimLibrary *lib, uint64_t id) { return get_ptr(&lib->setups, id); }

static ClipEntry *clip_entry(KlyAnimLibrary *lib, uint64_t id, bool create) {
    uint64_t v;
    if (kly_map_get(&lib->clip_index, id, &v)) return lib->clips.data[v - 1];
    if (!create) return NULL;
    ClipEntry *e = KLY_NEW(ClipEntry);
    e->id = id;
    kly_vec_push(&lib->clips, e);
    kly_map_set(&lib->clip_index, id, lib->clips.len);
    return e;
}

static const ClipEntry *clip_entry_c(const KlyAnimLibrary *lib, uint64_t id) {
    uint64_t v;
    return kly_map_get(&lib->clip_index, id, &v) ? lib->clips.data[v - 1] : NULL;
}

static void rebuild(ClipEntry *e) {
    if (e->has_effective) kly_clip_free(&e->effective);
    e->has_effective = false;
    if (e->has_source && e->has_layer) {
        if (!kly_clip_apply_layer(&e->source, &e->layer, &e->effective))
            kly_log_warn("anim: layer of clip %016llx doesn't match its source", (unsigned long long)e->id);
        e->has_effective = true;
    }
}

void kly_anim_library_add_clip(KlyAnimLibrary *lib, const KlyClip *clip) {
    bool layer = clip->source != 0;
    ClipEntry *e = clip_entry(lib, layer ? clip->source : clip->guid, true);
    KlyClip *dst = layer ? &e->layer : &e->source;
    bool *has = layer ? &e->has_layer : &e->has_source;
    if (*has) kly_clip_free(dst);
    kly_clip_copy(dst, clip);
    *has = true;
    rebuild(e);
    lib->generation++;
}

bool kly_anim_library_remove_clip(KlyAnimLibrary *lib, uint64_t id) {
    uint64_t v;
    if (!kly_map_get(&lib->clip_index, id, &v)) return false;
    uint32_t at = (uint32_t)v - 1;
    clip_entry_free(lib->clips.data[at]);
    kly_vec_remove_at(&lib->clips, at);
    kly_map_clear(&lib->clip_index);
    for (uint32_t i = 0; i < lib->clips.len; i++) kly_map_set(&lib->clip_index, lib->clips.data[i]->id, i + 1);
    lib->generation++;
    return true;
}

const KlyClip *kly_anim_library_clip(const KlyAnimLibrary *lib, uint64_t id) {
    const ClipEntry *e = clip_entry_c(lib, id);
    if (!e) return NULL;
    if (e->has_effective) return &e->effective;
    return e->has_source ? &e->source : NULL;
}

const KlyClip *kly_anim_library_clip_source(const KlyAnimLibrary *lib, uint64_t id) {
    const ClipEntry *e = clip_entry_c(lib, id);
    return e && e->has_source ? &e->source : NULL;
}

const KlyClip *kly_anim_library_clip_layer(const KlyAnimLibrary *lib, uint64_t id) {
    const ClipEntry *e = clip_entry_c(lib, id);
    return e && e->has_layer ? &e->layer : NULL;
}

uint32_t kly_anim_library_clip_count(const KlyAnimLibrary *lib) { return lib->clips.len; }
const KlyClip *kly_anim_library_clip_at(const KlyAnimLibrary *lib, uint32_t i) {
    return i < lib->clips.len ? kly_anim_library_clip(lib, lib->clips.data[i]->id) : NULL;
}

static bool str_ends_kanim(const char *s) {
    size_t n = strlen(s);
    return n > 6 && strcmp(s + n - 6, ".kanim") == 0;
}

void kly_anim_library_add_graph(KlyAnimLibrary *lib, uint64_t id, KlyAnimGraph *g) {
    if (!g) return;
    KlyStrBuf err = { 0 };
    if (!g->finished && !kly_anim_graph_finish(g, &err))
        kly_log_warn("anim: graph %s: %s", g->name, kly_sb_cstr(&err));
    kly_sb_free(&err);
    KlyAnimGraph *old = get_ptr(&lib->graphs, id);
    if (old && old != g) kly_anim_graph_destroy(old);
    kly_map_set(&lib->graphs, id, (uint64_t)(uintptr_t)g);
    lib->generation++;
}

const KlyAnimGraph *kly_anim_library_graph(const KlyAnimLibrary *lib, uint64_t id) {
    const KlyAnimGraph *g = get_ptr(&lib->graphs, id);
    return g && g->finished ? g : NULL;
}

static bool str_ends(const char *s, const char *suffix) {
    size_t n = strlen(s), k = strlen(suffix);
    return n > k && strcmp(s + n - k, suffix) == 0;
}

/* Asset id of a file under the assets directory: its .kmeta GUID, else its
 * relative path hashed. */
static uint64_t asset_id_of(const char *path, const char *rel) {
    KlyStrBuf meta = { 0 };
    kly_sb_appendf(&meta, "%s.kmeta", path);
    uint64_t id = 0;
    KlyKdlDoc d;
    kly_kdl_init(&d);
    if (kly_fs_exists(kly_sb_cstr(&meta)) && kly_kdl_parse_file(&d, kly_sb_cstr(&meta))) {
        const KlyKdlNode *a = kly_kdl_child(&d.root, "asset");
        if (a) id = kly_kdl_as_uint(kly_kdl_get_prop(a, "guid"), 0);
    }
    kly_kdl_free(&d);
    kly_sb_free(&meta);
    return id ? id : kly_anim_asset_id(rel);
}

KlySpline *kly_spline_read_kdl(const KlyKdlNode *n, uint64_t *guid, KlyStrBuf *err) {
    if (!n->name || strcmp(n->name, "kspline") != 0 || kly_kdl_as_int(kly_kdl_get_prop(n, "version"), 1) != 1) {
        if (err) kly_sb_appendf(err, "line %u: expected a kspline version=1 node\n", n->line);
        return NULL;
    }
    const char *type = kly_kdl_as_str(kly_kdl_get_prop(n, "type"), "catmull_rom");
    uint32_t t = strcmp(type, "polyline") == 0 ? KLY_SPLINE_POLYLINE : strcmp(type, "bezier") == 0 ? KLY_SPLINE_BEZIER
                                                                                                  : KLY_SPLINE_CATMULL_ROM;
    if (strcmp(type, "polyline") && strcmp(type, "bezier") && strcmp(type, "catmull_rom")) {
        if (err) kly_sb_appendf(err, "line %u: unknown spline type %s\n", n->line, type);
        return NULL;
    }
    KlyVec(KlyVec3) pts = { 0 };
    KlyVec(float) tilt = { 0 };
    bool ok = true;
    kly_kdl_foreach_child(n, c) {
        if (strcmp(c->name, "point") != 0 || c->arg_count != 3 || pts.len >= 65536) {
            ok = false;
            break;
        }
        float v[3];
        for (uint32_t i = 0; i < 3; i++) {
            const KlyKdlValue *a = kly_kdl_get_arg(c, i);
            double d = kly_kdl_as_float(a, NAN);
            if (!kly_kdl_is_number(a) || !isfinite(d) || fabs(d) > 1e9) ok = false;
            v[i] = (float)d;
        }
        double tl = kly_kdl_as_float(kly_kdl_get_prop(c, "tilt"), 0);
        if (!isfinite(tl)) ok = false;
        kly_vec_push(&pts, kly_v3(v[0], v[1], v[2]));
        kly_vec_push(&tilt, (float)tl);
    }
    KlySpline *sp = NULL;
    if (!ok || pts.len < 2 || (t == KLY_SPLINE_BEZIER && pts.len % 3 != 1)) {
        if (err) kly_sb_appendf(err, "line %u: a spline needs 2+ finite points (bezier: 3n + 1)\n", n->line);
    } else {
        sp = kly_spline_create(&(KlySplineDesc){ .type = t, .points = pts.data, .point_count = pts.len,
                                                 .closed = kly_kdl_as_bool(kly_kdl_get_prop(n, "closed"), false),
                                                 .tilt = tilt.data });
        if (guid) *guid = kly_kdl_as_uint(kly_kdl_get_prop(n, "guid"), 0);
    }
    kly_vec_free(&pts);
    kly_vec_free(&tilt);
    return sp;
}

/* A .kanim: its clip (if any) and its rig setups (top level or inside kanim). */
static uint32_t load_kanim(KlyAnimLibrary *lib, const char *path, const char *rel) {
    KlyKdlDoc d;
    kly_kdl_init(&d);
    uint32_t n = 0;
    if (!kly_kdl_parse_file(&d, path)) {
        kly_log_error("anim: %s: line %u: %s", path, d.error_line, d.error);
        kly_kdl_free(&d);
        return 0;
    }
    const KlyKdlNode *kanim = kly_kdl_child(&d.root, "kanim");
    if (kanim) {
        KlyClip c;
        KlyStrBuf err = { 0 };
        if (kly_clip_read_kdl(kanim, &c, &err)) {
            kly_anim_library_add_clip(lib, &c);
            n++;
        } else {
            kly_log_error("anim: %s: %s", path, kly_sb_cstr(&err));
        }
        kly_clip_free(&c);
        kly_sb_free(&err);
    }
    uint64_t file_id = 0;
    uint32_t k = 0;
    for (int pass = 0; pass < 2; pass++) {
        const KlyKdlNode *parent = pass == 0 ? &d.root : kanim;
        if (!parent) continue;
        kly_kdl_foreach_child(parent, rn) {
            if (strcmp(rn->name, "rig") != 0) continue;
            uint64_t skel = kly_kdl_as_uint(kly_kdl_get_prop(rn, "skeleton"), 0);
            uint64_t id = kly_kdl_as_uint(kly_kdl_get_prop(rn, "id"), 0);
            if (!id) {
                if (!file_id) file_id = asset_id_of(path, rel);
                id = k ? kly_hash_combine(file_id, k) | 1u : file_id;
            }
            k++;
            if (!skel) {
                kly_log_warn("anim: %s: line %u: a rig setup needs skeleton=<id>", path, rn->line);
                continue;
            }
            KlyStrBuf err = { 0 };
            if (kly_anim_library_add_setup_kdl(lib, id, skel, rn, &err)) n++;
            else kly_log_warn("anim: %s: %s", path, kly_sb_cstr(&err));
            kly_sb_free(&err);
            SetupFile *sf = NULL;
            kly_vec_foreach(SetupFile, f, &lib->setup_files) if (f->id == id) sf = f;
            if (!sf) {
                sf = kly_vec_push_zero(&lib->setup_files);
                sf->id = id;
            }
            kly_free(sf->path);
            sf->path = kly_strdup(path);
            sf->ordinal = k - 1;
        }
    }
    kly_kdl_free(&d);
    return n;
}

static uint32_t load_dir(KlyAnimLibrary *lib, const char *dir, const char *rel, uint32_t depth, uint32_t skip) {
    KlyPathList names = { 0 };
    if (depth > 32 || !kly_fs_list(dir, &names)) return 0;
    uint32_t n = 0;
    for (uint32_t i = 0; i < names.len; i++) {
        KlyStrBuf p = { 0 }, r = { 0 };
        kly_path_join(&p, dir, names.data[i]);
        if (*rel) kly_sb_appendf(&r, "%s/%s", rel, names.data[i]);
        else kly_sb_append_c(&r, names.data[i]);
        if (kly_fs_is_dir(kly_sb_cstr(&p))) {
            n += load_dir(lib, kly_sb_cstr(&p), kly_sb_cstr(&r), depth + 1, skip);
        } else if (str_ends(names.data[i], ".kspline")) {
            KlyKdlDoc d;
            kly_kdl_init(&d);
            uint64_t id = 0;
            KlyStrBuf err = { 0 };
            const KlyKdlNode *sn = kly_kdl_parse_file(&d, kly_sb_cstr(&p)) ? kly_kdl_child(&d.root, "kspline") : NULL;
            KlySpline *sp = sn ? kly_spline_read_kdl(sn, &id, &err) : NULL;
            if (sp) {
                uint64_t sid = id ? id : asset_id_of(kly_sb_cstr(&p), kly_sb_cstr(&r));
                kly_anim_library_add_spline(lib, sid, sp);
                char *old = (char *)(uintptr_t)kly_map_get_or(&lib->spline_names, sid, 0);
                kly_free(old);
                kly_map_set(&lib->spline_names, sid, (uint64_t)(uintptr_t)kly_strdup(kly_sb_cstr(&r)));
                n++;
            } else {
                kly_log_warn("anim: %s: %s", kly_sb_cstr(&p), err.len ? kly_sb_cstr(&err) : "not a spline");
            }
            kly_sb_free(&err);
            kly_kdl_free(&d);
        } else if (str_ends(names.data[i], ".kgraph") && !(skip & KLY_ANIM_LOAD_SKIP_GRAPHS)) {
            size_t len = 0;
            char *text = kly_fs_read(kly_sb_cstr(&p), &len);
            KlyAnimGraph *g = text ? anim_library_compile_kgraph((KlyStr){ text, len }, kly_sb_cstr(&p)) : NULL;
            if (g) {
                kly_anim_library_add_graph(lib, asset_id_of(kly_sb_cstr(&p), kly_sb_cstr(&r)), g);
                n++;
            }
            kly_free(text);
        } else if (str_ends_kanim(names.data[i])) {
            n += load_kanim(lib, kly_sb_cstr(&p), kly_sb_cstr(&r));
        }
        kly_sb_free(&p);
        kly_sb_free(&r);
    }
    kly_fs_list_free(&names);
    return n;
}

uint32_t kly_anim_library_load_dir(KlyAnimLibrary *lib, const char *dir) { return load_dir(lib, dir, "", 0, 0); }
uint32_t kly_anim_library_load_dir_ex(KlyAnimLibrary *lib, const char *dir, uint32_t skip) {
    return load_dir(lib, dir, "", 0, skip);
}


/* ---- import of cooked models ---- */

uint64_t kly_anim_model_skeleton_id(uint64_t model_guid) { return kly_hash_combine(model_guid, 0x736b656cull) | 1u; }
uint64_t kly_anim_model_clip_id(uint64_t model_guid, uint32_t a) {
    return kly_hash_combine(kly_hash_combine(model_guid, 0x636c6970ull), a) | 1u;
}

/* Bone names: node names, made unique ("node.<index>" for empty or repeated). */
static const char *node_bone_name(const KlyModelView *v, uint32_t n, char *buf, size_t cap) {
    const char *name = kly_cooked_str(v, v->nodes[n].name);
    bool unique = name[0] != 0;
    for (uint32_t i = 0; unique && i < n; i++)
        if (strcmp(kly_cooked_str(v, v->nodes[i].name), name) == 0) unique = false;
    if (unique) return name;
    snprintf(buf, cap, "node.%u", n);
    return buf;
}

static KlyTransform node_local(const KlyCookedNode *n) {
    KlyMat4 m;
    memcpy(m.m, n->local, sizeof m.m);
    return kly_transform_from_mat4(m);
}

static void import_mesh(KlyAnimLibrary *lib, const KlyModelView *v, uint64_t guid, uint32_t mi, char (*names)[64],
                        const char **bone_names) {
    const KlyCookedMesh *cm = &v->meshes[mi];
    if (!cm->submesh_count) return;
    /* the first node using the mesh decides its skin and weights */
    int32_t node = -1;
    for (uint32_t n = 0; n < v->node_count && node < 0; n++)
        if (v->nodes[n].mesh == (int32_t)mi) node = (int32_t)n;
    const KlyCookedSubmesh *first = &v->submeshes[cm->first_submesh];
    uint32_t vbase = first->base_vertex, vend = vbase;
    uint32_t icount = 0;
    for (uint32_t s = 0; s < cm->submesh_count; s++) {
        const KlyCookedSubmesh *sm = &v->submeshes[cm->first_submesh + s];
        if (sm->base_vertex < vbase) vbase = sm->base_vertex;
        if (sm->base_vertex + sm->vertex_count > vend) vend = sm->base_vertex + sm->vertex_count;
        icount += sm->index_count;
    }
    uint32_t vc = vend - vbase;
    if (!vc || !icount) return;
    KlyVec3 *pos = KLY_NEW_ARRAY(KlyVec3, vc), *nrm = KLY_NEW_ARRAY(KlyVec3, vc);
    KlyVec4 *tan = KLY_NEW_ARRAY(KlyVec4, vc);
    KlyVec2 *uv = KLY_NEW_ARRAY(KlyVec2, vc);
    for (uint32_t i = 0; i < vc; i++) {
        const KlyCookedVertex *cv = &v->vertices[vbase + i];
        pos[i] = kly_v3(cv->position[0], cv->position[1], cv->position[2]);
        nrm[i] = kly_v3(cv->normal[0], cv->normal[1], cv->normal[2]);
        tan[i] = kly_v4(cv->tangent[0], cv->tangent[1], cv->tangent[2], cv->tangent[3]);
        uv[i] = kly_v2(cv->uv[0], cv->uv[1]);
    }
    /* second UV set and vertex colours (shader-graph materials read them) */
    KlyVec2 *uv1 = v->uv1 ? KLY_NEW_ARRAY(KlyVec2, vc) : NULL;
    KlyVec4 *col = v->colors ? KLY_NEW_ARRAY(KlyVec4, vc) : NULL;
    for (uint32_t i = 0; i < vc; i++) {
        const uint32_t vi = vbase + i;
        if (uv1) uv1[i] = kly_v2(v->uv1[vi * 2], v->uv1[vi * 2 + 1]);
        if (col) col[i] = kly_v4(v->colors[vi * 4], v->colors[vi * 4 + 1], v->colors[vi * 4 + 2], v->colors[vi * 4 + 3]);
    }
    uint32_t *idx = KLY_NEW_ARRAY(uint32_t, icount);
    KlySubmesh *subs = KLY_NEW_ARRAY(KlySubmesh, cm->submesh_count);
    uint32_t ic = 0;
    for (uint32_t s = 0; s < cm->submesh_count; s++) {
        const KlyCookedSubmesh *sm = &v->submeshes[cm->first_submesh + s];
        subs[s] = (KlySubmesh){ ic, sm->index_count, sm->material >= 0 ? (uint32_t)sm->material : 0 };
        for (uint32_t k = 0; k < sm->index_count; k++) {
            uint32_t ix = v->indices[sm->first_index + k] + sm->base_vertex - vbase;
            idx[ic++] = ix < vc ? ix : 0;
        }
    }
    KlyAnimMeshDesc d = { 0 };
    d.name = kly_cooked_str(v, cm->name);
    d.id = kly_anim_mesh_id(guid, mi);
    d.geometry = (KlyMeshData){ .positions = pos, .normals = nrm, .uvs = uv, .tangents = tan, .uvs1 = uv1, .colors = col,
                          .vertex_count = vc, .indices = idx, .index_count = icount, .submeshes = subs, .submesh_count = cm->submesh_count };
    int32_t skin = node >= 0 && v->node_anim ? v->node_anim[node].skin : -1;
    KlyVertexSkin *sk = NULL, *sk2 = NULL;
    const char **jn = NULL;
    KlyMat4 *ibm = NULL;
    if (skin >= 0 && v->skin) {
        const KlyCookedSkinInfo *si = &v->skins[skin];
        sk = KLY_NEW_ARRAY(KlyVertexSkin, vc);
        for (uint32_t i = 0; i < vc; i++) {
            const KlyCookedSkin *cs = &v->skin[vbase + i];
            for (int k = 0; k < 4; k++) {
                sk[i].joints[k] = cs->joints[k] < si->joint_count ? cs->joints[k] : 0;
                sk[i].weights[k] = cs->joints[k] < si->joint_count && isfinite(cs->weights[k]) ? cs->weights[k] : 0.0f;
            }
        }
        uint32_t jc = KLY_MIN(si->joint_count, KLY_ANIM_MAX_JOINTS);
        jn = (const char **)kly_alloc(sizeof(char *) * (jc ? jc : 1));
        ibm = KLY_NEW_ARRAY(KlyMat4, jc ? jc : 1);
        for (uint32_t j = 0; j < jc; j++) {
            const KlyCookedJoint *cj = &v->joints[si->first_joint + j];
            jn[j] = bone_names[cj->node];
            memcpy(ibm[j].m, cj->inverse_bind, sizeof ibm[j].m);
        }
        d.skin = sk;
        if (v->skin2) {
            /* influences 5-8 (glTF JOINTS_1 / WEIGHTS_1) */
            sk2 = KLY_NEW_ARRAY(KlyVertexSkin, vc);
            for (uint32_t i = 0; i < vc; i++) {
                const KlyCookedSkin *cs = &v->skin2[vbase + i];
                for (int k = 0; k < 4; k++) {
                    sk2[i].joints[k] = cs->joints[k] < si->joint_count ? cs->joints[k] : 0;
                    sk2[i].weights[k] = cs->joints[k] < si->joint_count && isfinite(cs->weights[k]) ? cs->weights[k] : 0.0f;
                }
            }
            d.skin2 = sk2;
        }
        d.joints = (KlySkinDesc){ jc, jn, ibm };
    } else if (node >= 0) {
        /* rigid: every vertex follows its node */
        jn = (const char **)kly_alloc(sizeof(char *));
        jn[0] = bone_names[node];
        ibm = KLY_NEW(KlyMat4);
        ibm[0] = kly_mat4_identity();
        d.joints = (KlySkinDesc){ 1, jn, ibm };
    }
    /* morph targets of this mesh, in order */
    uint32_t mc = 0;
    for (uint32_t t = 0; t < v->morph_count; t++) mc += v->morphs[t].mesh == mi;
    mc = KLY_MIN(mc, KLY_ANIM_MAX_MORPHS);
    KlyMorphTargetDesc *md = mc ? KLY_NEW_ARRAY(KlyMorphTargetDesc, mc) : NULL;
    uint32_t **mi_idx = mc ? KLY_NEW_ARRAY(uint32_t *, mc) : NULL;
    KlyVec3 **mi_d = mc ? KLY_NEW_ARRAY(KlyVec3 *, mc * 3) : NULL;
    uint32_t k = 0;
    for (uint32_t t = 0; t < v->morph_count && k < mc; t++) {
        const KlyCookedMorph *mo = &v->morphs[t];
        if (mo->mesh != mi) continue;
        uint32_t n = 0;
        mi_idx[k] = KLY_NEW_ARRAY(uint32_t, mo->delta_count ? mo->delta_count : 1);
        for (int c = 0; c < 3; c++) mi_d[k * 3 + c] = KLY_NEW_ARRAY(KlyVec3, mo->delta_count ? mo->delta_count : 1);
        for (uint32_t i = 0; i < mo->delta_count; i++) {
            const KlyCookedMorphDelta *dd = &v->morph_deltas[mo->first_delta + i];
            if (dd->vertex < vbase || dd->vertex >= vend) continue;
            /* repeated vertices would break the sparse contract: keep the first */
            if (n && mi_idx[k][n - 1] >= dd->vertex - vbase) continue;
            mi_idx[k][n] = dd->vertex - vbase;
            mi_d[k * 3][n] = kly_v3(dd->position[0], dd->position[1], dd->position[2]);
            mi_d[k * 3 + 1][n] = kly_v3(dd->normal[0], dd->normal[1], dd->normal[2]);
            mi_d[k * 3 + 2][n] = kly_v3(dd->tangent[0], dd->tangent[1], dd->tangent[2]);
            n++;
        }
        const char *nm = kly_cooked_str(v, mo->name);
        if (!nm[0]) {
            snprintf(names[k], 64, "morph.%u", k);
            nm = names[k];
        }
        float w = mo->default_weight;
        if (node >= 0 && v->node_anim && k < v->node_anim[node].weight_count)
            w = v->morph_weights[v->node_anim[node].first_weight + k];
        md[k] = (KlyMorphTargetDesc){ nm, n, mi_idx[k], mi_d[k * 3], (mo->flags & KLY_MORPH_HAS_NORMALS) ? mi_d[k * 3 + 1] : NULL,
                                      (mo->flags & KLY_MORPH_HAS_TANGENTS) ? mi_d[k * 3 + 2] : NULL, 0, 0, -1, isfinite(w) ? w : 0 };
        k++;
    }
    /* duplicate target names would be refused: make them unique */
    for (uint32_t a = 0; a < k; a++)
        for (uint32_t b2 = 0; b2 < a; b2++)
            if (strcmp(md[a].name, md[b2].name) == 0) {
                snprintf(names[a], 64, "morph.%u", a);
                md[a].name = names[a];
            }
    d.morphs = md;
    d.morph_count = k;
    KlyAnimMesh *m = kly_anim_mesh_create(&d);
    if (m) kly_anim_library_add_mesh(lib, d.id, m);
    for (uint32_t t = 0; t < k; t++) {
        kly_free(mi_idx[t]);
        for (int c = 0; c < 3; c++) kly_free(mi_d[t * 3 + c]);
    }
    kly_free(mi_idx);
    kly_free(mi_d);
    kly_free(md);
    kly_free(pos);
    kly_free(nrm);
    kly_free(tan);
    kly_free(uv);
    kly_free(uv1);
    kly_free(col);
    kly_free(idx);
    kly_free(subs);
    kly_free(sk);
    kly_free(sk2);
    kly_free(jn);
    kly_free(ibm);
}

/* glTF sampler -> curve keys. Cubic splines become bezier keys with free
 * handles a third of the way along each interval: exact for Hermite. */
static void import_channel(KlyClip *clip, const KlyModelView *v, const KlyCookedAnimChannel *ch, const char *path,
                           uint32_t comp, uint32_t stride) {
    const float *times = v->anim_floats + ch->times;
    const float *vals = v->anim_floats + ch->values;
    bool cubic = ch->interp == KLY_ANIM_INTERP_CUBIC;
    uint32_t per = ch->components * (cubic ? 3u : 1u);
    KlyChannel *c = kly_clip_channel(clip, path, comp);
    c->curve.smoothing = KLY_SMOOTH_NONE;
    for (uint32_t k = 0; k < ch->key_count; k++) {
        const float *kv = vals + (size_t)k * per;
        float value = cubic ? kv[ch->components + stride] : kv[stride];
        KlyInterp in = ch->interp == KLY_ANIM_INTERP_STEP ? KLY_INTERP_CONSTANT
                       : cubic                           ? KLY_INTERP_BEZIER
                                                         : KLY_INTERP_LINEAR;
        KlyKeyframe key = kly_keyframe_interp(times[k], value, in, KLY_EASE_AUTO);
        key.left_type = key.right_type = KLY_HANDLE_FREE;
        if (cubic) {
            float a = kv[stride], b = kv[2 * ch->components + stride]; /* in- and out-tangent */
            float dl = k > 0 ? times[k] - times[k - 1] : 0.0f;
            float dr = k + 1 < ch->key_count ? times[k + 1] - times[k] : 0.0f;
            key.left_time = times[k] - dl / 3.0f, key.left_value = value - a * dl / 3.0f;
            key.right_time = times[k] + dr / 3.0f, key.right_value = value + b * dr / 3.0f;
        }
        kly_fcurve_push(&c->curve, key);
    }
    /* keep the handles: free handles are left alone, sorting is a no-op */
    kly_fcurve_finish(&c->curve);
}

uint32_t kly_anim_library_import_model(KlyAnimLibrary *lib, const KlyModelView *v, uint64_t guid) {
    if (!v->node_count) return 0;
    uint32_t nc = KLY_MIN(v->node_count, KLY_SKELETON_MAX_BONES);
    char (*names)[64] = (char (*)[64])kly_calloc(KLY_MAX(nc, KLY_ANIM_MAX_MORPHS), 64);
    const char **bone_names = (const char **)kly_alloc(sizeof(char *) * v->node_count);
    KlyBoneDesc *bones = KLY_NEW_ARRAY(KlyBoneDesc, nc);
    for (uint32_t n = 0; n < v->node_count; n++) {
        const char *bn = node_bone_name(v, n, names[n % nc], 64);
        bone_names[n] = kly_intern_c(bn);
        if (n >= nc) continue;
        bones[n].name = bone_names[n];
        bones[n].parent = v->nodes[n].parent;
        bones[n].rest = node_local(&v->nodes[n]);
    }
    KlySkeleton *s = kly_skeleton_create(bones, nc);
    kly_free(bones);
    if (s) kly_anim_library_add_skeleton(lib, kly_anim_model_skeleton_id(guid), s);
    for (uint32_t mi = 0; mi < v->mesh_count; mi++) import_mesh(lib, v, guid, mi, names, bone_names);

    uint32_t clips = 0;
    for (uint32_t a = 0; a < v->anim_count; a++) {
        const KlyCookedAnim *ca = &v->anims[a];
        KlyClip clip;
        const char *an = kly_cooked_str(v, ca->name);
        char fallback[32];
        if (!an[0]) snprintf(fallback, sizeof fallback, "animation.%u", a), an = fallback;
        kly_clip_init(&clip, an);
        clip.guid = kly_anim_model_clip_id(guid, a);
        clip.flags = KLY_CLIP_READ_ONLY;
        clip.start = 0.0f;
        clip.end = ca->duration;
        for (uint32_t c = 0; c < ca->channel_count; c++) {
            const KlyCookedAnimChannel *ch = &v->anim_channels[ca->first_channel + c];
            char path[320];
            const char *bn = bone_names[ch->node];
            if (ch->path == KLY_ANIM_PATH_WEIGHTS) {
                /* morph names of the node's mesh */
                int32_t mesh = v->nodes[ch->node].mesh;
                const KlyAnimMesh *m = mesh >= 0 ? kly_anim_library_mesh(lib, kly_anim_mesh_id(guid, (uint32_t)mesh)) : NULL;
                for (uint32_t k = 0; k < ch->components && k < KLY_ANIM_MAX_MORPHS; k++) {
                    if (m && k < kly_anim_mesh_morph_count(m)) snprintf(path, sizeof path, "morph:%s", kly_anim_mesh_morph(m, k)->name);
                    else snprintf(path, sizeof path, "morph:morph.%u", k);
                    import_channel(&clip, v, ch, path, 0, k);
                }
                continue;
            }
            const char *prop = ch->path == KLY_ANIM_PATH_TRANSLATION ? "loc" : ch->path == KLY_ANIM_PATH_ROTATION ? "rot" : "scale";
            snprintf(path, sizeof path, "bone:%s.%s", bn, prop);
            for (uint32_t k = 0; k < ch->components; k++) import_channel(&clip, v, ch, path, k, k);
            if (ch->path == KLY_ANIM_PATH_ROTATION) {
                /* consecutive quaternions on the same hemisphere, so
                 * component-wise interpolation takes the short way */
                KlyChannel *q[4];
                for (uint32_t k = 0; k < 4; k++) q[k] = kly_clip_channel(&clip, path, k);
                for (uint32_t i = 1; i < q[0]->curve.key_count; i++) {
                    float dot = 0;
                    for (uint32_t k = 0; k < 4; k++) dot += q[k]->curve.keys[i].value * q[k]->curve.keys[i - 1].value;
                    if (dot >= 0 || ch->interp == KLY_ANIM_INTERP_CUBIC) continue;
                    for (uint32_t k = 0; k < 4; k++) {
                        KlyKeyframe *key = &q[k]->curve.keys[i];
                        key->value = -key->value, key->left_value = -key->left_value, key->right_value = -key->right_value;
                    }
                }
            }
        }
        kly_anim_library_add_clip(lib, &clip);
        kly_clip_free(&clip);
        clips++;
    }
    kly_free(names);
    kly_free(bone_names);
    return clips;
}

bool kly_anim_library_setup_file(const KlyAnimLibrary *lib, uint64_t id, const char **path, uint32_t *ordinal) {
    kly_vec_foreach(const SetupFile, f, &lib->setup_files) if (f->id == id) {
        if (path) *path = f->path;
        if (ordinal) *ordinal = f->ordinal;
        return true;
    }
    return false;
}
