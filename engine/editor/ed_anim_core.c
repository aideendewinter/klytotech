/* Klytotech editor — animation tools: shared state, clip documents, undo,
 * the pose preview and the public API (kly/editor_anim.h). See ed_anim.h
 * for how the pieces fit.
 *
 * The library. The editor keeps its own KlyAnimLibrary, filled like the
 * runtime's: every cooked model with skins, morphs or animations (re-imported
 * whenever the asset database recooks something, so layers are re-applied
 * to fresh sources), and every .kanim under assets/ (project clips and the
 * override layers of imported clips). New clips are written to
 * assets/anim/<name>.kanim, layers to assets/anim/overrides/, by
 * kly_editor_save.
 *
 * Undo. Documents are small, so a command stores whole snapshots (the
 * clip or the layer before and after) rather than per-key deltas: a drag
 * restores the snapshot and re-applies its total delta every frame, and
 * the history gets one entry per gesture. Documents are never freed while
 * the project is open (an undone creation is only marked removed), so a
 * command finds its document by id however the history is replayed. */
#include "ed_anim.h"
#include "ed_imgui.h"
#include "kly/anim_graph.h"
#include "kly/assets.h"
#include "kly/ecs.h"
#include "kly/editor_undo.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/runtime.h"

#include <float.h>
#include <math.h>
#include <stdio.h>

#define KEY_EPS 1e-4f

/* ---- small helpers ---- */

uint64_t ed_anim_chan_id(const char *path, uint32_t index) { return kly_hash_combine(kly_hash_cstr(path), index + 1); }

const KlyChannel *ed_anim_find_channel(const KlyClip *c, uint64_t chan) {
    if (!c) return NULL;
    for (uint32_t i = 0; i < c->channels.len; i++)
        if (ed_anim_chan_id(c->channels.data[i].path, c->channels.data[i].index) == chan) return &c->channels.data[i];
    return NULL;
}

static void path_join(KlyEditor *ed, const char *rel, KlyStrBuf *out) { kly_path_join(out, ed->root, rel); }

/* File-name friendly copy of a clip name. */
static void sanitize(const char *name, char *out, size_t cap) {
    size_t n = 0;
    for (const char *c = name && name[0] ? name : "clip"; *c && n + 1 < cap; c++) {
        char ch = *c;
        bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
        out[n++] = ok ? ch : '_';
    }
    out[n] = 0;
}

/* ---- library ---- */

static bool model_animated(const KlyModelView *v) { return v->skin_count || v->anim_count || v->morph_count; }

static void import_models(EdAnim *a) {
    KlyAssetDb *db = kly_editor_assets(a->ed);
    if (!db) return;
    kly_vec_clear(&a->models);
    for (uint32_t i = 0, n = kly_assets_count(db); i < n; i++) {
        KlyAssetInfo info;
        if (!kly_assets_at(db, i, &info) || info.type != KLY_ASSET_MODEL) continue;
        KlyMappedFile f;
        if (!kly_assets_map(db, info.ref, &f)) continue;
        KlyModelView v;
        if (kly_cooked_model_view(f.data, f.size, &v) && model_animated(&v)) {
            kly_anim_library_import_model(a->lib, &v, info.ref);
            kly_map_set(&a->skel_model, kly_anim_model_skeleton_id(info.ref), info.ref);
            for (uint32_t m = 0; m < v.mesh_count; m++) kly_map_set(&a->mesh_model, kly_anim_mesh_id(info.ref, m), info.ref);
            kly_vec_push(&a->models, info.ref);
        }
        kly_cooked_unmap(&f);
    }
}

static EdAnimDoc *doc_push(EdAnim *a, uint64_t id, bool layer, const char *path) {
    EdAnimDoc *d = kly_vec_push_zero(&a->docs);
    d->id = id;
    d->layer = layer;
    d->path = kly_strdup(path);
    kly_clip_init(&d->data, "");
    return d;
}

static void load_docs(EdAnim *a, const char *dir, int depth) {
    KlyPathList names = { 0 };
    if (depth > 16 || !kly_fs_list(dir, &names)) return;
    kly_vec_foreach(char *, nm, &names) {
        KlyStrBuf p = { 0 };
        kly_path_join(&p, dir, *nm);
        size_t len = strlen(*nm);
        if (kly_fs_is_dir(kly_sb_cstr(&p))) {
            load_docs(a, kly_sb_cstr(&p), depth + 1);
        } else if (len > 6 && strcmp(*nm + len - 6, ".kanim") == 0) {
            KlyClip c;
            if (kly_clip_load(kly_sb_cstr(&p), &c)) {
                EdAnimDoc *d = doc_push(a, c.source ? c.source : c.guid, c.source != 0, kly_sb_cstr(&p));
                kly_clip_free(&d->data);
                d->data = c;
                d->on_disk = true;
                kly_anim_library_add_clip(a->lib, &d->data);
            }
        }
        kly_sb_free(&p);
    }
    kly_fs_list_free(&names);
}

static void settings_path(EdAnim *a, KlyStrBuf *out) { path_join(a->ed, ".klyto/anim_editor.kdl", out); }

static void settings_load(EdAnim *a) {
    KlyStrBuf p = { 0 };
    settings_path(a, &p);
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    if (kly_fs_exists(kly_sb_cstr(&p)) && kly_kdl_parse_file(&doc, kly_sb_cstr(&p))) {
        const KlyKdlNode *n = kly_kdl_child(&doc.root, "anim");
        if (n) {
            float fps = (float)kly_kdl_as_float(kly_kdl_get_prop(n, "fps"), 30.0);
            if (fps >= 1.0f && fps <= 1000.0f) a->t.fps = fps;
            a->auto_key = kly_kdl_as_bool(kly_kdl_get_prop(n, "auto_key"), false);
            a->bone_display = (uint8_t)kly_kdl_as_int(kly_kdl_get_prop(n, "bones"), 0) & 1;
        }
    }
    kly_kdl_free(&doc);
    kly_sb_free(&p);
}

static void settings_save(EdAnim *a) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *n = kly_kdl_add(&doc, &doc.root, "anim");
    kly_kdl_prop(&doc, n, "fps", kly_kdl_float(a->t.fps));
    kly_kdl_prop(&doc, n, "auto_key", kly_kdl_bool(a->auto_key));
    kly_kdl_prop(&doc, n, "bones", kly_kdl_int(a->bone_display));
    KlyStrBuf p = { 0 };
    settings_path(a, &p);
    kly_kdl_write_file(&doc, kly_sb_cstr(&p));
    kly_sb_free(&p);
    kly_kdl_free(&doc);
}

EdAnim *ed_anim_create(KlyEditor *ed) {
    EdAnim *a = KLY_NEW(EdAnim);
    a->ed = ed;
    a->lib = kly_anim_library_create();
    a->t.fps = 30.0f;
    a->t.speed = 1.0f;
    a->t.loop = true;
    a->sel.active_bone = -1;
    a->ik_chain = 2;
    a->ik_handle = true;
    a->ik_con = -1;
    a->onion_before = a->onion_after = 2;
    a->onion_step = 5;
    a->dope.show_bones = a->dope.show_morphs = a->dope.show_object = a->dope.show_props = true;
    a->dope.snap = a->graph.snap = true;
    a->dope.tv.px_per_s = 120.0f;
    a->dope.tv.t0 = -0.25f; /* frame 0 off the edge */
    a->graph.view.tv.px_per_s = 120.0f;
    a->graph.view.px_per_v = 60.0f;
    a->graph.view.v0 = -1.5f;
    a->graph.fit_pending = true;
    snprintf(a->new_name, sizeof a->new_name, "clip");
    settings_load(a);
    a->asset_gen = ed_asset_generation(ed);
    import_models(a);
    KlyStrBuf dir = { 0 };
    path_join(ed, "assets", &dir);
    kly_anim_library_load_dir(a->lib, kly_sb_cstr(&dir)); /* graphs, splines, rig setups */
    load_docs(a, kly_sb_cstr(&dir), 0);
    kly_sb_free(&dir);
    ed_anim_timeline_load(a);
    ed_anim_spline_load(a);
    a->cam.show_gizmos = true;
    return a;
}

static void overrides_free(EdAnimOverrides *o) {
    kly_free(o->local);
    kly_free(o->bone_set);
    kly_free(o->morph);
    kly_free(o->morph_set);
    uint64_t rev = o->revision;
    memset(o, 0, sizeof *o);
    o->revision = rev + 1;
}

static void overrides_copy(EdAnimOverrides *dst, const EdAnimOverrides *src) {
    overrides_free(dst);
    uint64_t rev = dst->revision;
    *dst = *src;
    dst->revision = rev;
    dst->local = src->bone_count ? kly_alloc(sizeof(KlyTransform) * src->bone_count) : NULL;
    dst->bone_set = src->bone_count ? kly_alloc(src->bone_count) : NULL;
    dst->morph = src->morph_count ? kly_alloc(sizeof(float) * src->morph_count) : NULL;
    dst->morph_set = src->morph_count ? kly_alloc(src->morph_count) : NULL;
    if (src->bone_count) {
        memcpy(dst->local, src->local, sizeof(KlyTransform) * src->bone_count);
        memcpy(dst->bone_set, src->bone_set, src->bone_count);
    }
    if (src->morph_count) {
        memcpy(dst->morph, src->morph, sizeof(float) * src->morph_count);
        memcpy(dst->morph_set, src->morph_set, src->morph_count);
    }
}

static bool overrides_equal(const EdAnimOverrides *a, const EdAnimOverrides *b) {
    if (a->entity != b->entity || a->bone_count != b->bone_count || a->morph_count != b->morph_count) return false;
    for (uint32_t i = 0; i < a->bone_count; i++) {
        if (a->bone_set[i] != b->bone_set[i]) return false;
        if (a->bone_set[i] && memcmp(&a->local[i], &b->local[i], sizeof(KlyTransform)) != 0) return false;
    }
    for (uint32_t i = 0; i < a->morph_count; i++) {
        if (a->morph_set[i] != b->morph_set[i]) return false;
        if (a->morph_set[i] && a->morph[i] != b->morph[i]) return false;
    }
    return true;
}

static void preview_free(EdAnimPreview *p) {
    kly_clip_binding_destroy(p->bind);
    kly_rig_destroy(p->rig);
    if (p->rig) {
        kly_pose_free(&p->base);
        kly_pose_free(&p->pose);
    }
    kly_free(p->base_models);
    kly_free(p->models);
    kly_rig_setup_inputs_free(&p->inputs);
    memset(p, 0, sizeof *p);
}

void ed_anim_destroy(EdAnim *a) {
    if (!a) return;
    ed_anim_camera_free(a);
    ed_anim_graph_preview_free(a);
    ed_anim_timeline_free(a);
    ed_anim_spline_free(a);
    ed_anim_rig_free(a);
    preview_free(&a->pv);
    overrides_free(&a->ovr);
    overrides_free(&a->g.pose);
    kly_vec_foreach(EdAnimSnap, s, &a->g.snaps) kly_clip_free(&s->clip);
    kly_vec_free(&a->g.snaps);
    kly_vec_foreach(EdAnimDoc, d, &a->docs) {
        kly_clip_free(&d->data);
        kly_free(d->path);
    }
    kly_vec_free(&a->docs);
    kly_vec_foreach(EdAnimClipKey, k, &a->clipboard) kly_free(k->path);
    kly_vec_free(&a->clipboard);
    kly_vec_free(&a->cands);
    kly_vec_free(&a->sel.keys);
    kly_vec_free(&a->sel.channels);
    kly_vec_free(&a->sel.bones);
    kly_vec_free(&a->models);
    kly_vec_free(&a->dope.drag.orig);
    kly_vec_free(&a->dope.drag.lasso);
    kly_vec_free(&a->graph.drag.orig);
    kly_vec_free(&a->graph.drag.lasso);
    kly_vec_free(&a->graph.prefs);
    kly_vec_free(&a->ik_targets);
    kly_vec_foreach(char *, s, &a->ref_names) kly_free(*s);
    kly_vec_free(&a->ref_names);
    kly_vec_free(&a->ref_ids);
    kly_map_free(&a->dope.collapsed);
    kly_map_free(&a->skel_model);
    kly_map_free(&a->mesh_model);
    kly_free(a->drag_start);
    kly_anim_library_destroy(a->lib);
    kly_free(a);
}

bool ed_anim_save(KlyEditor *ed) {
    EdAnim *a = ed_anim(ed);
    if (!a) return true;
    bool ok = true;
    kly_vec_foreach(EdAnimDoc, d, &a->docs) {
        if (!d->dirty) continue;
        if (ed_files_blocked(ed, d->path)) { /* changed on disk: waits for the prompt */
            ok = false;
            continue;
        }
        if (d->removed) {
            if (d->on_disk) kly_fs_remove(d->path);
            d->on_disk = false;
        } else {
            KlyStr dir = kly_path_dirname(kly_str(d->path));
            char *ds = kly_strndup(dir.ptr, dir.len);
            kly_fs_mkdirs(ds);
            kly_free(ds);
            if (kly_clip_save(&d->data, d->path)) {
                d->on_disk = true;
                ed_files_synced(ed, d->path);
            } else {
                kly_log_error("editor: could not write %s", d->path);
                ok = false;
                continue;
            }
        }
        d->dirty = false;
    }
    ok &= ed_anim_timeline_save(a);
    ok &= ed_anim_spline_save(a);
    ok &= ed_anim_graphs_save(a->ed);
    ok &= ed_anim_rig_save(a);
    settings_save(a);
    return ok;
}

/* ---- time ---- */

void ed_anim_set_time(EdAnim *a, float t) {
    if (!isfinite(t) || t == a->t.time) return;
    a->t.time = t;
    a->t.revision++;
    /* Pose changes that weren't keyed are held (on top of the sampled pose,
     * at every frame) until they are keyed, discarded, or the clip or the
     * entity changes: moving the cursor doesn't lose them. The Animation
     * panel says how many there are (ed_anim_unkeyed_count). */
}

float ed_anim_snap_time(const EdAnim *a, float t) {
    float fps = a->t.fps > 0 ? a->t.fps : 30.0f;
    return roundf(t * fps) / fps;
}

int32_t ed_anim_frame_of(const EdAnim *a, float t) { return (int32_t)lroundf(t * (a->t.fps > 0 ? a->t.fps : 30.0f)); }

void ed_anim_play_range(const EdAnim *a, float *start, float *end) {
    if (a->t.range_end > a->t.range_start) {
        *start = a->t.range_start;
        *end = a->t.range_end;
        return;
    }
    const KlyClip *c = ed_anim_current_clip(a);
    *start = c ? c->start : 0.0f;
    *end = c && c->end > c->start ? c->end : *start + 2.0f;
}

/* ---- documents ---- */

EdAnimDoc *ed_anim_doc(EdAnim *a, uint64_t id) {
    kly_vec_foreach(EdAnimDoc, d, &a->docs) if (d->id == id) return d;
    return NULL;
}

EdAnimDoc *ed_anim_current_doc(EdAnim *a) {
    EdAnimDoc *d = a->clip ? ed_anim_doc(a, a->clip) : NULL;
    return d && !d->removed ? d : NULL;
}

const KlyClip *ed_anim_current_clip(const EdAnim *a) { return a->clip ? kly_anim_library_clip(a->lib, a->clip) : NULL; }

static void push_library(EdAnim *a, EdAnimDoc *d) {
    if (d->layer) {
        const KlyClip *src = kly_anim_library_clip_source(a->lib, d->id);
        if (!d->removed) {
            kly_anim_library_add_clip(a->lib, &d->data);
        } else if (src) {
            KlyClip empty;
            kly_clip_layer_init(&empty, src);
            kly_anim_library_add_clip(a->lib, &empty);
            kly_clip_free(&empty);
        }
    } else if (d->removed) {
        kly_anim_library_remove_clip(a->lib, d->id);
    } else {
        kly_anim_library_add_clip(a->lib, &d->data);
    }
    d->revision++;
}

static void touch(EdAnim *a, EdAnimDoc *d) {
    if (!a->g.depth) return;
    kly_vec_foreach(EdAnimSnap, s, &a->g.snaps) if (s->doc == d->id && s->layer == d->layer) return;
    EdAnimSnap *s = kly_vec_push_zero(&a->g.snaps);
    s->doc = d->id;
    s->layer = d->layer;
    s->removed = d->removed;
    kly_clip_copy(&s->clip, &d->data);
}

static bool unique_path(EdAnim *a, const char *dir_rel, const char *stem, KlyStrBuf *out) {
    char base[96];
    sanitize(stem, base, sizeof base);
    for (int i = 1; i < 1000; i++) {
        char rel[200];
        if (i == 1) snprintf(rel, sizeof rel, "%s/%s.kanim", dir_rel, base);
        else snprintf(rel, sizeof rel, "%s/%s_%d.kanim", dir_rel, base, i);
        kly_sb_clear(out);
        path_join(a->ed, rel, out);
        bool used = kly_fs_exists(kly_sb_cstr(out));
        kly_vec_foreach(EdAnimDoc, d, &a->docs) if (strcmp(d->path, kly_sb_cstr(out)) == 0) used = true;
        if (!used) return true;
    }
    return false;
}

/* The layer document of a read-only clip, created (and recorded as a
 * creation in the open gesture) on the first edit. */
static EdAnimDoc *layer_doc(EdAnim *a, uint64_t id) {
    const KlyClip *src = kly_anim_library_clip_source(a->lib, id);
    if (!src) return NULL;
    EdAnimDoc *d = ed_anim_doc(a, id);
    if (!d) {
        char stem[128], hex[24];
        sanitize(src->name, stem, sizeof stem);
        snprintf(hex, sizeof hex, "-%016llx", (unsigned long long)id);
        strncat(stem, hex, sizeof stem - strlen(stem) - 1);
        KlyStrBuf p = { 0 };
        unique_path(a, "assets/anim/overrides", stem, &p);
        d = doc_push(a, id, true, kly_sb_cstr(&p));
        kly_sb_free(&p);
        d->removed = true;
        const KlyClip *existing = kly_anim_library_clip_layer(a->lib, id);
        kly_clip_free(&d->data);
        if (existing) kly_clip_copy(&d->data, existing);
        else kly_clip_layer_init(&d->data, src);
    }
    if (d->removed) {
        touch(a, d);
        d->removed = false;
        d->dirty = true;
    }
    return d;
}

KlyClipEdit *ed_anim_edit_open(EdAnim *a) {
    if (!a->clip) return NULL;
    const KlyClip *src = kly_anim_library_clip_source(a->lib, a->clip);
    EdAnimDoc *d = ed_anim_doc(a, a->clip);
    if (src && (src->flags & KLY_CLIP_READ_ONLY)) {
        d = layer_doc(a, a->clip);
        if (!d) return NULL;
        touch(a, d);
        return kly_clip_edit_layer(kly_anim_library_clip_source(a->lib, a->clip), &d->data);
    }
    if (!d || d->removed) return NULL;
    touch(a, d);
    return kly_clip_edit_clip(&d->data);
}

void ed_anim_edit_close(EdAnim *a, KlyClipEdit *e) {
    if (!e) return;
    kly_clip_edit_end(e);
    EdAnimDoc *d = ed_anim_doc(a, a->clip);
    if (!d) return;
    d->dirty = true;
    push_library(a, d);
}

bool ed_anim_key_is_layer(EdAnim *a, uint64_t chan, float time) {
    EdAnimDoc *d = ed_anim_current_doc(a);
    const KlyClip *src = kly_anim_library_clip_source(a->lib, a->clip);
    if (!src || !(src->flags & KLY_CLIP_READ_ONLY)) return true; /* an editable clip: all its own */
    if (!d || !d->layer) return false;
    const KlyChannel *lc = ed_anim_find_channel(&d->data, chan);
    if (!lc) return false;
    if (lc->mode == KLY_CHANNEL_REPLACE) return true;
    return kly_fcurve_find(&lc->curve, time, KEY_EPS) >= 0;
}

/* ---- undo ---- */

typedef struct CmdDoc {
    uint64_t id;
    bool layer;
    bool removed[2];
    KlyClip clip[2];
} CmdDoc;

typedef struct AnimCmd {
    EdAnim *a;
    KlyVec(CmdDoc) docs;
    bool has_pose;
    EdAnimOverrides pose[2];
    EdAnimKeySelVec sel[2];
    uint64_t clip[2];
    bool explicit_clip[2];
} AnimCmd;

static void cmd_apply(AnimCmd *c, int side) {
    EdAnim *a = c->a;
    kly_vec_foreach(CmdDoc, cd, &c->docs) {
        EdAnimDoc *d = ed_anim_doc(a, cd->id);
        if (!d) continue;
        kly_clip_free(&d->data);
        kly_clip_copy(&d->data, &cd->clip[side]);
        d->removed = cd->removed[side];
        d->dirty = true;
        push_library(a, d);
    }
    if (c->has_pose && c->pose[side].entity == a->ovr.entity) {
        uint64_t rev = a->ovr.revision;
        overrides_copy(&a->ovr, &c->pose[side]);
        a->ovr.revision = rev + 1;
    }
    kly_vec_clear(&a->sel.keys);
    kly_vec_foreach(EdAnimKeySel, k, &c->sel[side]) kly_vec_push(&a->sel.keys, *k);
    a->clip = c->clip[side];
    a->clip_explicit = c->explicit_clip[side];
}

static void cmd_undo(void *data) { cmd_apply(data, 0); }
static void cmd_redo(void *data) { cmd_apply(data, 1); }
static void cmd_free(void *data) {
    AnimCmd *c = data;
    kly_vec_foreach(CmdDoc, cd, &c->docs) {
        kly_clip_free(&cd->clip[0]);
        kly_clip_free(&cd->clip[1]);
    }
    kly_vec_free(&c->docs);
    overrides_free(&c->pose[0]);
    overrides_free(&c->pose[1]);
    kly_vec_free(&c->sel[0]);
    kly_vec_free(&c->sel[1]);
    kly_free(c);
}

static EdAnimKeySelVec g_sel_before; /* selection at the outermost begin */
static uint64_t g_clip_before;
static bool g_explicit_before;

void ed_anim_begin(EdAnim *a, const char *label) {
    if (a->g.depth++ > 0) return;
    snprintf(a->g.label, sizeof a->g.label, "%s", label ? label : "Edit animation");
    if (a->ed->undo) kly_undo_begin(a->ed->undo, a->g.label);
    overrides_copy(&a->g.pose, &a->ovr);
    a->g.has_pose = true;
    kly_vec_clear(&g_sel_before);
    kly_vec_foreach(EdAnimKeySel, k, &a->sel.keys) kly_vec_push(&g_sel_before, *k);
    g_clip_before = a->clip;
    g_explicit_before = a->clip_explicit;
}

void ed_anim_gesture_restore(EdAnim *a) {
    if (!a->g.depth) return;
    kly_vec_foreach(EdAnimSnap, s, &a->g.snaps) {
        EdAnimDoc *d = ed_anim_doc(a, s->doc);
        if (!d) continue;
        kly_clip_free(&d->data);
        kly_clip_copy(&d->data, &s->clip);
        d->removed = s->removed;
        push_library(a, d);
    }
    if (a->g.has_pose && a->g.pose.entity == a->ovr.entity) {
        uint64_t rev = a->ovr.revision;
        overrides_copy(&a->ovr, &a->g.pose);
        a->ovr.revision = rev + 1;
    }
    kly_vec_clear(&a->sel.keys);
    kly_vec_foreach(EdAnimKeySel, k, &g_sel_before) kly_vec_push(&a->sel.keys, *k);
}

void ed_anim_end(EdAnim *a) {
    if (a->g.depth <= 0) return;
    if (--a->g.depth > 0) return;
    AnimCmd *c = KLY_NEW(AnimCmd);
    c->a = a;
    kly_vec_foreach(EdAnimSnap, s, &a->g.snaps) {
        EdAnimDoc *d = ed_anim_doc(a, s->doc);
        if (!d) continue;
        bool same = d->removed == s->removed && kly_clip_hash(&d->data) == kly_clip_hash(&s->clip);
        if (same) {
            kly_clip_free(&s->clip);
            continue;
        }
        CmdDoc cd = { .id = s->doc, .layer = s->layer, .removed = { s->removed, d->removed } };
        cd.clip[0] = s->clip; /* moved */
        kly_clip_copy(&cd.clip[1], &d->data);
        kly_vec_push(&c->docs, cd);
    }
    kly_vec_clear(&a->g.snaps);
    bool pose_changed = a->g.has_pose && !overrides_equal(&a->g.pose, &a->ovr);
    if (pose_changed) {
        c->has_pose = true;
        overrides_copy(&c->pose[0], &a->g.pose);
        overrides_copy(&c->pose[1], &a->ovr);
    }
    overrides_free(&a->g.pose);
    a->g.has_pose = false;
    if (!c->docs.len && !pose_changed) {
        cmd_free(c);
    } else {
        kly_vec_foreach(EdAnimKeySel, k, &g_sel_before) kly_vec_push(&c->sel[0], *k);
        kly_vec_foreach(EdAnimKeySel, k, &a->sel.keys) kly_vec_push(&c->sel[1], *k);
        c->clip[0] = g_clip_before;
        c->clip[1] = a->clip;
        c->explicit_clip[0] = g_explicit_before;
        c->explicit_clip[1] = a->clip_explicit;
        if (a->ed->undo) {
            kly_undo_push(a->ed->undo, &(KlyUndoCommandDesc){ .label = a->g.label, .redo = cmd_redo, .undo = cmd_undo,
                                                               .free = cmd_free, .data = c });
        } else {
            cmd_free(c);
        }
    }
    kly_vec_free(&g_sel_before);
    if (a->ed->undo) kly_undo_end(a->ed->undo);
}

/* ---- selection ---- */

bool ed_anim_key_selected(const EdAnim *a, uint64_t chan, float time) {
    kly_vec_foreach(EdAnimKeySel, k, &a->sel.keys) if (k->chan == chan && fabsf(k->time - time) <= KEY_EPS) return true;
    return false;
}

void ed_anim_select_key(EdAnim *a, uint64_t chan, float time, bool add, bool toggle) {
    if (!add) kly_vec_clear(&a->sel.keys);
    for (uint32_t i = 0; i < a->sel.keys.len; i++) {
        if (a->sel.keys.data[i].chan == chan && fabsf(a->sel.keys.data[i].time - time) <= KEY_EPS) {
            if (toggle) kly_vec_remove_at(&a->sel.keys, i);
            return;
        }
    }
    kly_vec_push(&a->sel.keys, ((EdAnimKeySel){ chan, time }));
    a->sel.active_channel = chan;
}

void ed_anim_select_clear(EdAnim *a) { kly_vec_clear(&a->sel.keys); }

void ed_anim_selected_origins(EdAnim *a, EdKeyOrigVec *out) {
    kly_vec_clear(out);
    const KlyClip *c = ed_anim_current_clip(a);
    kly_vec_foreach(EdAnimKeySel, k, &a->sel.keys) {
        const KlyChannel *ch = ed_anim_find_channel(c, k->chan);
        if (!ch) continue;
        int32_t ki = kly_fcurve_find(&ch->curve, k->time, KEY_EPS);
        if (ki < 0) continue;
        kly_vec_push(out, ((EdKeyOrig){ k->chan, ch->curve.keys[ki].time, ch->curve.keys[ki].value }));
    }
}

bool ed_anim_bone_selected(const EdAnim *a, uint32_t bone) {
    kly_vec_foreach(uint32_t, b, &a->sel.bones) if (*b == bone) return true;
    return false;
}

/* ---- editing ---- */

/* The document's own channel (the layer's for layered clips). */
static KlyChannel *doc_channel(EdAnim *a, const char *path, uint32_t index) {
    EdAnimDoc *d = ed_anim_current_doc(a);
    if (!d) return NULL;
    int32_t i = kly_clip_find_channel(&d->data, path, index);
    return i >= 0 ? &d->data.channels.data[i] : NULL;
}

enum { KEYF_DISCRETE = 1u << 0 };

static int32_t set_key(EdAnim *a, KlyClipEdit *e, const char *path, uint32_t index, float time, float value,
                       uint32_t flags, uint32_t rotation_mode) {
    const KlyClip *r = kly_clip_edit_result(e);
    int32_t ci = kly_clip_find_channel(r, path, index);
    bool fresh = ci < 0;
    int32_t ki = -1;
    if (!fresh) {
        int32_t k = kly_fcurve_find(&r->channels.data[ci].curve, time, KEY_EPS);
        if (k >= 0) {
            KlyKeyframe key = r->channels.data[ci].curve.keys[k];
            float dv = value - key.value;
            key.value = value;
            key.left_value += dv, key.right_value += dv;
            ki = kly_clip_edit_set_key(e, path, index, key);
            return ki;
        }
    }
    KlyKeyframe key = (flags & KEYF_DISCRETE) ? kly_keyframe_interp(time, value, KLY_INTERP_CONSTANT, KLY_EASE_AUTO)
                                              : kly_keyframe(time, value);
    ki = kly_clip_edit_set_key(e, path, index, key);
    if (fresh && ki >= 0) {
        KlyChannel *ch = doc_channel(a, path, index);
        if (ch) {
            if (flags & KEYF_DISCRETE) ch->curve.flags |= KLY_FCURVE_DISCRETE;
            ch->rotation_mode = rotation_mode;
        }
    }
    return ki;
}

bool ed_anim_set_key_value(EdAnim *a, const char *path, uint32_t index, float time, float value, uint32_t flags) {
    ed_anim_begin(a, "Insert keyframe");
    KlyClipEdit *e = ed_anim_edit_open(a);
    bool ok = e && set_key(a, e, path, index, time, value, flags, 0) >= 0;
    ed_anim_edit_close(a, e);
    ed_anim_end(a);
    return ok;
}

bool ed_anim_delete_keys(EdAnim *a) {
    if (!a->sel.keys.len) return false;
    ed_anim_begin(a, "Delete keyframes");
    KlyClipEdit *e = ed_anim_edit_open(a);
    bool any = false;
    if (e) {
        EdAnimKeySelVec keys = { 0 };
        kly_vec_foreach(EdAnimKeySel, k, &a->sel.keys) kly_vec_push(&keys, *k);
        kly_vec_foreach(EdAnimKeySel, k, &keys) {
            const KlyChannel *ch = ed_anim_find_channel(kly_clip_edit_result(e), k->chan);
            if (!ch) continue;
            char *path = kly_strdup(ch->path);
            any |= kly_clip_edit_delete_key(e, path, ch->index, k->time);
            kly_free(path);
        }
        kly_vec_free(&keys);
    }
    ed_anim_edit_close(a, e);
    kly_vec_clear(&a->sel.keys);
    ed_anim_end(a);
    return any;
}

typedef struct MovedKey {
    char *path;
    uint32_t index;
    KlyKeyframe key;
} MovedKey;

bool ed_anim_transform_keys(EdAnim *a, const EdKeyOrigVec *orig, float dt, float dv, float scale, float pivot, bool snap) {
    if (!orig->len || (dt == 0.0f && dv == 0.0f && scale == 1.0f)) return false;
    ed_anim_begin(a, "Transform keyframes");
    KlyClipEdit *e = ed_anim_edit_open(a);
    if (!e) {
        ed_anim_end(a);
        return false;
    }
    KlyVec(MovedKey) moved = { 0 };
    const KlyClip *r = kly_clip_edit_result(e);
    kly_vec_foreach(EdKeyOrig, o, orig) {
        const KlyChannel *ch = ed_anim_find_channel(r, o->chan);
        if (!ch) continue;
        int32_t ki = kly_fcurve_find(&ch->curve, o->time, KEY_EPS);
        if (ki < 0) continue;
        kly_vec_push(&moved, ((MovedKey){ kly_strdup(ch->path), ch->index, ch->curve.keys[ki] }));
    }
    kly_vec_foreach(MovedKey, m, &moved) {
        kly_clip_edit_delete_key(e, m->path, m->index, m->key.time);
        uint64_t id = ed_anim_chan_id(m->path, m->index);
        for (uint32_t i = 0; i < a->sel.keys.len; i++)
            if (a->sel.keys.data[i].chan == id && fabsf(a->sel.keys.data[i].time - m->key.time) <= KEY_EPS) {
                kly_vec_remove_at(&a->sel.keys, i);
                break;
            }
    }
    kly_vec_foreach(MovedKey, m, &moved) {
        KlyKeyframe k = m->key;
        float nt = pivot + (k.time - pivot) * scale + dt;
        if (snap) nt = ed_anim_snap_time(a, nt);
        k.left_time = nt + (k.left_time - k.time) * fabsf(scale);
        k.right_time = nt + (k.right_time - k.time) * fabsf(scale);
        k.time = nt;
        k.value += dv, k.left_value += dv, k.right_value += dv;
        if (kly_clip_edit_set_key(e, m->path, m->index, k) >= 0)
            kly_vec_push(&a->sel.keys, ((EdAnimKeySel){ ed_anim_chan_id(m->path, m->index), nt }));
        kly_free(m->path);
    }
    kly_vec_free(&moved);
    ed_anim_edit_close(a, e);
    ed_anim_end(a);
    return true;
}

void ed_anim_copy_keys(EdAnim *a) {
    kly_vec_foreach(EdAnimClipKey, k, &a->clipboard) kly_free(k->path);
    kly_vec_clear(&a->clipboard);
    const KlyClip *c = ed_anim_current_clip(a);
    float t0 = FLT_MAX;
    kly_vec_foreach(EdAnimKeySel, k, &a->sel.keys) t0 = KLY_MIN(t0, k->time);
    kly_vec_foreach(EdAnimKeySel, k, &a->sel.keys) {
        const KlyChannel *ch = ed_anim_find_channel(c, k->chan);
        int32_t ki = ch ? kly_fcurve_find(&ch->curve, k->time, KEY_EPS) : -1;
        if (ki < 0) continue;
        KlyKeyframe key = ch->curve.keys[ki];
        key.time -= t0, key.left_time -= t0, key.right_time -= t0;
        kly_vec_push(&a->clipboard, ((EdAnimClipKey){ kly_strdup(ch->path), ch->index, key }));
    }
    snprintf(a->status, sizeof a->status, "Copied %u keyframes", a->clipboard.len);
}

/* Mirror across X (Blender's flipped paste): loc.x, and the rotation
 * components that change sign under the mirror. */
static float mirror_sign(const char *path, uint32_t index) {
    KlyPathInfo pi;
    if (!kly_anim_path_parse(path, &pi) || pi.kind != KLY_PATH_BONE) return 1.0f;
    switch (pi.bone_prop) {
    case KLY_BONE_LOC: return index == 0 ? -1.0f : 1.0f;
    case KLY_BONE_ROT: return index == 1 || index == 2 ? -1.0f : 1.0f; /* x y z w */
    case KLY_BONE_EULER: return index == 1 || index == 2 ? -1.0f : 1.0f;
    case KLY_BONE_AXIS_ANGLE: return index == 2 || index == 3 ? -1.0f : 1.0f; /* angle x y z */
    default: return 1.0f;
    }
}

static void flip_path(const char *path, char *out, size_t cap) {
    KlyPathInfo pi;
    if (!kly_anim_path_parse(path, &pi) || pi.kind != KLY_PATH_BONE) {
        snprintf(out, cap, "%s", path);
        return;
    }
    char name[128], flipped[128];
    snprintf(name, sizeof name, "%.*s", (int)pi.name.len, pi.name.ptr);
    kly_bone_name_flip(name, flipped, sizeof flipped);
    const char *prop = pi.name.ptr + pi.name.len; /* ".rot" */
    snprintf(out, cap, "bone:%s%s", flipped, prop);
}

bool ed_anim_paste_keys(EdAnim *a, bool flipped) {
    if (!a->clipboard.len) return false;
    ed_anim_begin(a, flipped ? "Paste flipped" : "Paste keyframes");
    KlyClipEdit *e = ed_anim_edit_open(a);
    bool any = false;
    if (e) {
        kly_vec_clear(&a->sel.keys);
        float t = a->t.time;
        kly_vec_foreach(EdAnimClipKey, ck, &a->clipboard) {
            char path[ED_ANIM_PATH_MAX];
            if (flipped) flip_path(ck->path, path, sizeof path);
            else snprintf(path, sizeof path, "%s", ck->path);
            KlyKeyframe k = ck->key;
            float s = flipped ? mirror_sign(ck->path, ck->index) : 1.0f;
            k.time += t, k.left_time += t, k.right_time += t;
            k.value *= s, k.left_value *= s, k.right_value *= s;
            if (kly_clip_edit_set_key(e, path, ck->index, k) >= 0) {
                any = true;
                kly_vec_push(&a->sel.keys, ((EdAnimKeySel){ ed_anim_chan_id(path, ck->index), k.time }));
            }
        }
    }
    ed_anim_edit_close(a, e);
    ed_anim_end(a);
    return any;
}

typedef bool (*KeyOpFn)(EdAnim *a, KlyClipEdit *e, const char *path, uint32_t index, KlyKeyframe key, const void *arg);

static bool for_selected(EdAnim *a, const char *label, KeyOpFn fn, const void *arg) {
    if (!a->sel.keys.len) return false;
    ed_anim_begin(a, label);
    KlyClipEdit *e = ed_anim_edit_open(a);
    bool any = false;
    if (e) {
        EdAnimKeySelVec keys = { 0 };
        kly_vec_foreach(EdAnimKeySel, k, &a->sel.keys) kly_vec_push(&keys, *k);
        kly_vec_foreach(EdAnimKeySel, k, &keys) {
            const KlyChannel *ch = ed_anim_find_channel(kly_clip_edit_result(e), k->chan);
            int32_t ki = ch ? kly_fcurve_find(&ch->curve, k->time, KEY_EPS) : -1;
            if (ki < 0) continue;
            char *path = kly_strdup(ch->path);
            any |= fn(a, e, path, ch->index, ch->curve.keys[ki], arg);
            kly_free(path);
        }
        kly_vec_free(&keys);
    }
    ed_anim_edit_close(a, e);
    ed_anim_end(a);
    return any;
}

static bool op_interp(EdAnim *a, KlyClipEdit *e, const char *path, uint32_t index, KlyKeyframe key, const void *arg) {
    (void)a;
    const int *v = arg;
    KlyInterp i = v[0] >= 0 ? (KlyInterp)v[0] : (KlyInterp)key.interp;
    KlyEasing es = v[1] >= 0 ? (KlyEasing)v[1] : (KlyEasing)key.easing;
    return kly_clip_edit_set_interp(e, path, index, key.time, i, es);
}
bool ed_anim_set_interp(EdAnim *a, int interp, int easing) {
    int v[2] = { interp, easing };
    return for_selected(a, "Set interpolation", op_interp, v);
}

static bool op_handle(EdAnim *a, KlyClipEdit *e, const char *path, uint32_t index, KlyKeyframe key, const void *arg) {
    (void)a;
    const int *v = arg;
    bool ok = true;
    if (v[0] <= 0) ok &= kly_clip_edit_set_handle(e, path, index, key.time, 0, (KlyHandleType)v[1], NAN, NAN);
    if (v[0] != 0) ok &= kly_clip_edit_set_handle(e, path, index, key.time, 1, (KlyHandleType)v[1], NAN, NAN);
    return ok;
}
bool ed_anim_set_handle_type(EdAnim *a, int side, KlyHandleType h) {
    int v[2] = { side, (int)h };
    return for_selected(a, "Set handle type", op_handle, v);
}

static bool op_type(EdAnim *a, KlyClipEdit *e, const char *path, uint32_t index, KlyKeyframe key, const void *arg) {
    (void)a;
    key.type = (uint8_t)*(const KlyKeyType *)arg;
    return kly_clip_edit_set_key(e, path, index, key) >= 0;
}
bool ed_anim_set_key_type(EdAnim *a, KlyKeyType t) { return for_selected(a, "Set keyframe type", op_type, &t); }

bool ed_anim_set_extrapolation(EdAnim *a, uint64_t chan, KlyExtrapolation x) {
    const KlyChannel *ch = ed_anim_find_channel(ed_anim_current_clip(a), chan);
    if (!ch) return false;
    char *path = kly_strdup(ch->path);
    uint32_t index = ch->index;
    ed_anim_begin(a, "Set extrapolation");
    KlyClipEdit *e = ed_anim_edit_open(a);
    bool ok = e && kly_clip_edit_set_extrapolation(e, path, index, x);
    ed_anim_edit_close(a, e);
    ed_anim_end(a);
    kly_free(path);
    return ok;
}

bool ed_anim_set_mods(EdAnim *a, uint64_t chan, const KlyFCurveMod *mods, uint32_t count) {
    const KlyChannel *ch = ed_anim_find_channel(ed_anim_current_clip(a), chan);
    if (!ch) return false;
    char *path = kly_strdup(ch->path);
    uint32_t index = ch->index;
    ed_anim_begin(a, "Edit modifiers");
    KlyClipEdit *e = ed_anim_edit_open(a);
    bool ok = e && kly_clip_edit_set_mods(e, path, index, mods, count);
    ed_anim_edit_close(a, e);
    ed_anim_end(a);
    kly_free(path);
    return ok;
}

bool ed_anim_insert_on_channels(EdAnim *a, const EdAnimIdVec *chans) {
    if (!chans->len) return false;
    ed_anim_begin(a, "Insert keyframes");
    KlyClipEdit *e = ed_anim_edit_open(a);
    bool any = false;
    if (e) {
        kly_vec_foreach(uint64_t, c, chans) {
            const KlyChannel *ch = ed_anim_find_channel(kly_clip_edit_result(e), *c);
            if (!ch) continue;
            char *path = kly_strdup(ch->path);
            uint32_t index = ch->index;
            float v = kly_fcurve_eval(&ch->curve, a->t.time);
            any |= set_key(a, e, path, index, a->t.time, v, 0, ch->rotation_mode) >= 0;
            kly_free(path);
        }
    }
    ed_anim_edit_close(a, e);
    ed_anim_end(a);
    return any;
}

/* ---- clips of the entity ---- */

static uint64_t entity_model(EdAnim *a, KlyEntity e) {
    KlyEcs *ecs = a->ed->ecs;
    uint64_t m = 0;
    const KlyAnimRig *rig = kly_get(ecs, e, KlyAnimRig);
    if (rig && kly_map_get(&a->skel_model, rig->skeleton, &m)) return m;
    const KlySkinnedMesh *sm = kly_get(ecs, e, KlySkinnedMesh);
    if (sm && kly_map_get(&a->mesh_model, sm->mesh, &m)) return m;
    const KlyStaticMesh *st = kly_get(ecs, e, KlyStaticMesh);
    return st ? st->asset : 0;
}

static void push_cand(EdAnim *a, uint64_t id, KlyEditorAnimClipKind kind) {
    kly_vec_foreach(KlyEditorAnimClipInfo, c, &a->cands) if (c->id == id) return;
    const KlyClip *src = kly_anim_library_clip_source(a->lib, id);
    if (!src) return;
    KlyEditorAnimClipInfo info = { id, src->name, kind, (src->flags & KLY_CLIP_READ_ONLY) != 0,
                                   kly_anim_library_clip_layer(a->lib, id) != NULL };
    kly_vec_push(&a->cands, info);
}

static void build_cands(EdAnim *a) {
    kly_vec_clear(&a->cands);
    KlyEntity e = a->ed->selected;
    if (!e || !a->ed->ecs || !kly_entity_alive(a->ed->ecs, e)) return;
    const KlyAnimPlayer *p = kly_get(a->ed->ecs, e, KlyAnimPlayer);
    if (p && p->clip) push_cand(a, p->clip, KLY_EDITOR_CLIP_PLAYER);
    uint64_t model = entity_model(a, e);
    for (uint32_t i = 0; model && i < 256; i++) {
        uint64_t id = kly_anim_model_clip_id(model, i);
        if (!kly_anim_library_clip_source(a->lib, id)) break;
        push_cand(a, id, KLY_EDITOR_CLIP_IMPORTED);
    }
    kly_vec_foreach(EdAnimDoc, d, &a->docs) if (!d->layer && !d->removed) push_cand(a, d->id, KLY_EDITOR_CLIP_PROJECT);
}

/* Follows the selection: a new entity gets its player's clip (else its
 * first imported one); bones and overrides belong to the old entity. */
static void sync_entity(EdAnim *a) {
    KlyEditor *ed = a->ed;
    KlyEntity e = ed->selected && ed->ecs && kly_entity_alive(ed->ecs, ed->selected) ? ed->selected : 0;
    if (e != a->entity) {
        a->entity = e;
        a->clip_explicit = false;
        kly_vec_clear(&a->sel.bones);
        a->sel.active_bone = -1;
        kly_vec_clear(&a->sel.keys);
        kly_vec_clear(&a->ik_targets);
        ed_anim_overrides_clear(a);
        a->graph.fit_pending = true;
        a->dope.fit_pending = true;
    }
    if (a->clip_explicit && a->clip && kly_anim_library_clip_source(a->lib, a->clip)) return;
    uint64_t want = 0;
    if (e) {
        build_cands(a);
        if (a->cands.len) want = a->cands.data[0].id;
        if (a->cands.len && a->cands.data[0].kind == KLY_EDITOR_CLIP_PROJECT) want = 0; /* not this entity's */
    }
    if (want != a->clip) {
        a->clip = want;
        kly_vec_clear(&a->sel.keys);
        ed_anim_overrides_clear(a);
        a->graph.fit_pending = true;
        a->dope.fit_pending = true;
    }
}

bool ed_anim_open(EdAnim *a, uint64_t clip) {
    if (clip && !kly_anim_library_clip_source(a->lib, clip)) return false;
    if (clip != a->clip) {
        kly_vec_clear(&a->sel.keys);
        ed_anim_overrides_clear(a); /* held pose changes belong to the old clip */
        a->graph.fit_pending = true;
        a->dope.fit_pending = true;
    }
    a->clip = clip;
    a->clip_explicit = clip != 0;
    return true;
}

static uint64_t fresh_guid(EdAnim *a, const char *path) {
    uint64_t g = kly_hash_combine(kly_hash_cstr(path), kly_hash_cstr(a->ed->root)) | 1u;
    while (kly_anim_library_clip_source(a->lib, g) || ed_anim_doc(a, g)) g = kly_hash_u64(g) | 1u;
    return g;
}

/* Points the entity's player at `clip` (adding a rig and a player when
 * missing), through the ECS undo path. */
static void assign_player(EdAnim *a, KlyEntity e, uint64_t clip) {
    KlyEditor *ed = a->ed;
    /* an animation graph drives this rig: the clip is wired in the graph,
     * not played by a player that would fight it */
    if (kly_has(ed->ecs, e, KlyAnimator) && !kly_has(ed->ecs, e, KlyAnimPlayer)) return;
    if (!kly_has(ed->ecs, e, KlyAnimRig)) {
        KlyAnimRig r = { 0, 0 };
        kly_undo_add_component(ed->undo, e, KLY_ID(KlyAnimRig), &r);
    }
    if (kly_has(ed->ecs, e, KlyAnimPlayer)) {
        kly_undo_set_field(ed->undo, e, KLY_ID(KlyAnimPlayer), "clip", &clip);
    } else {
        KlyAnimPlayer p = { .clip = clip, .speed = 1.0f, .playing = true, .loop = true, .root_bone = -1 };
        kly_undo_add_component(ed->undo, e, KLY_ID(KlyAnimPlayer), &p);
    }
    ed_zones_mark_dirty(ed, ed_entity_zone(ed, e));
}

static EdAnimDoc *new_doc(EdAnim *a, const char *name, const KlyClip *content) {
    KlyStrBuf p = { 0 };
    if (!unique_path(a, "assets/anim", name, &p)) {
        kly_sb_free(&p);
        return NULL;
    }
    uint64_t guid = fresh_guid(a, kly_sb_cstr(&p));
    EdAnimDoc *d = doc_push(a, guid, false, kly_sb_cstr(&p));
    kly_sb_free(&p);
    d->removed = true;
    touch(a, d);
    kly_clip_free(&d->data);
    if (content) {
        kly_clip_copy(&d->data, content);
    } else {
        kly_clip_init(&d->data, name);
        d->data.fps = a->t.fps;
        d->data.start = 0.0f;
        d->data.end = 60.0f / a->t.fps;
        d->data.flags = KLY_CLIP_LOOP;
    }
    d->data.guid = guid;
    d->data.source = 0;
    d->removed = false;
    d->dirty = true;
    push_library(a, d);
    return d;
}

static uint64_t new_clip_for_entity(EdAnim *a, const char *name) {
    KlyEditor *ed = a->ed;
    KlyEntity e = ed->selected;
    if (!e || !kly_entity_alive(ed->ecs, e) || !ed->undo) return 0;
    if (ed_entity_zone(ed, e) != ed->zones.active) return 0; /* locked */
    char nm[64];
    if (name && name[0]) {
        snprintf(nm, sizeof nm, "%s", name);
    } else {
        const char *en = kly_entity_name(ed->ecs, e);
        snprintf(nm, sizeof nm, "%s_action", en && en[0] ? en : "entity");
    }
    ed_anim_begin(a, "New clip");
    EdAnimDoc *d = new_doc(a, nm, NULL);
    uint64_t id = d ? d->id : 0;
    if (id) {
        assign_player(a, e, id);
        a->clip = id;
        a->clip_explicit = true;
        kly_vec_clear(&a->sel.keys);
        ed_anim_overrides_clear(a); /* unkeyed changes belong to the clip they were made on */
        a->entity = e;
    }
    ed_anim_end(a);
    return id;
}

EdAnimDoc *ed_anim_ensure_clip(EdAnim *a) {
    sync_entity(a);
    if (a->clip) {
        const KlyClip *src = kly_anim_library_clip_source(a->lib, a->clip);
        if (src) return ed_anim_current_doc(a) ? ed_anim_current_doc(a) : layer_doc(a, a->clip);
    }
    return new_clip_for_entity(a, NULL) ? ed_anim_current_doc(a) : NULL;
}

static uint64_t make_editable(EdAnim *a) {
    const KlyClip *src = kly_anim_library_clip_source(a->lib, a->clip);
    if (!src || !(src->flags & KLY_CLIP_READ_ONLY)) return 0;
    KlyEditor *ed = a->ed;
    KlyClip baked;
    kly_clip_bake(src, kly_anim_library_clip_layer(a->lib, a->clip), 0, &baked);
    ed_anim_begin(a, "Make editable");
    EdAnimDoc *d = new_doc(a, src->name, &baked);
    kly_clip_free(&baked);
    uint64_t id = d ? d->id : 0;
    if (id) {
        KlyEntity e = ed->selected;
        if (e && kly_entity_alive(ed->ecs, e) && ed_entity_zone(ed, e) == ed->zones.active) assign_player(a, e, id);
        a->clip = id;
        a->clip_explicit = true;
        kly_vec_clear(&a->sel.keys);
        ed_anim_overrides_clear(a);
    }
    ed_anim_end(a);
    return id;
}

/* ---- per frame ---- */

void ed_anim_update(KlyEditor *ed, float dt) {
    EdAnim *a = ed_anim(ed);
    if (!a) return;
    uint64_t gen = ed_asset_generation(ed);
    if (gen != a->asset_gen) {
        a->asset_gen = gen;
        import_models(a); /* layers are re-applied to the fresh sources */
    }
    sync_entity(a);
    if (a->t.playing && dt > 0) {
        float s, e;
        ed_anim_play_range(a, &s, &e);
        float t = a->t.time + dt * a->t.speed;
        if (t > e || t < s) {
            if (a->t.loop && e > s) t = s + fmodf(fmodf(t - s, e - s) + (e - s), e - s);
            else {
                t = KLY_CLAMP(t, s, e);
                a->t.playing = false;
            }
        }
        ed_anim_set_time(a, t);
    }
    ed_anim_graph_preview_update(ed, dt);
    ed_anim_camera_update(ed);
}

/* ---- reflected fields ---- */

static const KlyFieldDesc *find_field(const KlyTypeDesc *t, const char *name, size_t len) {
    for (uint32_t i = 0; t && i < t->field_count; i++)
        if (strlen(t->fields[i].name) == len && strncmp(t->fields[i].name, name, len) == 0) return &t->fields[i];
    return NULL;
}

uint32_t ed_anim_read_field(KlyEditor *ed, KlyEntity e, const char *comp, const char *field, float *out, uint32_t cap,
                            bool *discrete) {
    if (discrete) *discrete = false;
    KlyId id = kly_component_lookup(ed->ecs, comp);
    const uint8_t *base = id ? kly_get_id(ed->ecs, e, id) : NULL;
    const KlyTypeDesc *t = id ? kly_component_type(ed->ecs, id) : NULL;
    if (!base || !t) return 0;
    const KlyTypeRegistry *reg = kly_ecs_types(ed->ecs);
    const KlyFieldDesc *f = NULL;
    for (const char *p = field; p && *p;) {
        const char *dot = strchr(p, '.');
        size_t n = dot ? (size_t)(dot - p) : strlen(p);
        f = find_field(t, p, n);
        if (!f) return 0;
        base += f->offset;
        t = kly_types_get(reg, f->type);
        p = dot ? dot + 1 : NULL;
    }
    if (!f || f->asset_ref || f->entity_ref) return 0;
    uint32_t n = 0;
    uint32_t count = f->count > 1 ? f->count : 1;
    switch (f->type) {
    case KLY_TYPE_BOOL:
        for (uint32_t i = 0; i < count && n < cap; i++) out[n++] = ((const bool *)base)[i] ? 1.0f : 0.0f;
        if (discrete) *discrete = true;
        return n;
    case KLY_TYPE_I8: case KLY_TYPE_U8: case KLY_TYPE_I16: case KLY_TYPE_U16:
    case KLY_TYPE_I32: case KLY_TYPE_U32: case KLY_TYPE_I64: case KLY_TYPE_U64: {
        uint32_t sz = kly_prim_size(f->type);
        for (uint32_t i = 0; i < count && n < cap; i++) out[n++] = (float)kly_prim_get_i64(f->type, base + sz * i);
        if (discrete) *discrete = true;
        return n;
    }
    case KLY_TYPE_F32: case KLY_TYPE_F64: {
        uint32_t sz = kly_prim_size(f->type);
        for (uint32_t i = 0; i < count && n < cap; i++) out[n++] = (float)kly_prim_get_f64(f->type, base + sz * i);
        return n;
    }
    case KLY_TYPE_VEC2: case KLY_TYPE_VEC3: case KLY_TYPE_VEC4: case KLY_TYPE_QUAT: {
        uint32_t c = f->type == KLY_TYPE_VEC2 ? 2 : f->type == KLY_TYPE_VEC3 ? 3 : 4;
        if (count > 1) return 0;
        for (uint32_t i = 0; i < c && n < cap; i++) out[n++] = ((const float *)base)[i];
        return n;
    }
    default:
        if (t && t->kind == KLY_KIND_ENUM && count == 1) {
            out[0] = (float)kly_prim_get_i64(t->underlying ? t->underlying : KLY_TYPE_I32, base);
            if (discrete) *discrete = true;
            return 1;
        }
        return 0;
    }
}

/* The clip channel path of a reflected field (transform fields use the
 * object transform paths). */
static void field_path(const char *comp, const char *field, char *out, size_t cap) {
    if (strcmp(comp, "KlyTransform") == 0) {
        if (strcmp(field, "pos") == 0) { snprintf(out, cap, "loc"); return; }
        if (strcmp(field, "rot") == 0) { snprintf(out, cap, "rot"); return; }
        if (strcmp(field, "scale") == 0) { snprintf(out, cap, "scale"); return; }
    }
    snprintf(out, cap, "%s.%s", comp, field);
}

int ed_anim_field_state(KlyEditor *ed, KlyEntity e, const char *comp, const char *field) {
    EdAnim *a = ed_anim(ed);
    if (!a || e != a->entity) return 0;
    const KlyClip *c = ed_anim_current_clip(a);
    if (!c) return 0;
    char path[ED_ANIM_PATH_MAX];
    field_path(comp, field, path, sizeof path);
    int state = 0;
    kly_vec_foreach(KlyChannel, ch, &c->channels) {
        if (strcmp(ch->path, path) != 0) continue;
        state = KLY_MAX(state, 1);
        if (kly_fcurve_find(&ch->curve, a->t.time, KEY_EPS) >= 0) state = 2;
    }
    return state;
}

/* Quaternion keys stay on the hemisphere of the curve's current value, so
 * interpolation takes the short way. */
static void quat_continuity(const KlyClip *c, const char *path, float q[4], float t) {
    float cur[4] = { 0, 0, 0, 1 };
    bool any = false;
    for (uint32_t i = 0; i < 4; i++) {
        int32_t ci = c ? kly_clip_find_channel(c, path, i) : -1;
        if (ci >= 0 && c->channels.data[ci].curve.key_count) {
            cur[i] = kly_fcurve_eval(&c->channels.data[ci].curve, t);
            any = true;
        }
    }
    if (!any) return;
    float d = cur[0] * q[0] + cur[1] * q[1] + cur[2] * q[2] + cur[3] * q[3];
    if (d < 0)
        for (int i = 0; i < 4; i++) q[i] = -q[i];
}

bool ed_anim_key_field(KlyEditor *ed, KlyEntity e, const char *comp, const char *field) {
    EdAnim *a = ed_anim(ed);
    if (!a || !e) return false;
    float v[16];
    bool discrete = false;
    uint32_t n = ed_anim_read_field(ed, e, comp, field, v, 16, &discrete);
    if (!n) return false;
    if (ed->selected != e) kly_editor_select(ed, e);
    char path[ED_ANIM_PATH_MAX];
    field_path(comp, field, path, sizeof path);
    char label[96];
    snprintf(label, sizeof label, "Key %s.%s", comp, field);
    ed_anim_begin(a, label);
    bool ok = false;
    if (ed_anim_ensure_clip(a)) {
        KlyClipEdit *ce = ed_anim_edit_open(a);
        if (ce) {
            if (strcmp(path, "rot") == 0 && n == 4) quat_continuity(kly_clip_edit_result(ce), path, v, a->t.time);
            ok = true;
            for (uint32_t i = 0; i < n; i++)
                ok &= set_key(a, ce, path, i, a->t.time, v[i], discrete ? KEYF_DISCRETE : 0, 0) >= 0;
        }
        ed_anim_edit_close(a, ce);
    }
    ed_anim_end(a);
    if (ok) snprintf(a->status, sizeof a->status, "Keyed %s at frame %d", path, ed_anim_frame_of(a, a->t.time));
    return ok;
}

/* ---- inspector pickers ---- */

static uint32_t ref_count(void *u) { return ((EdAnim *)u)->ref_ids.len; }
static const char *ref_name(void *u, uint32_t i) { return ((EdAnim *)u)->ref_names.data[i]; }
static uint64_t ref_id(void *u, uint32_t i) { return ((EdAnim *)u)->ref_ids.data[i]; }

static void ref_push(EdAnim *a, uint64_t id, const char *fmt, const char *s1, uint32_t n) {
    char buf[300];
    snprintf(buf, sizeof buf, fmt, s1, n);
    kly_vec_push(&a->ref_names, kly_strdup(buf));
    kly_vec_push(&a->ref_ids, id);
}

static const char *model_path(EdAnim *a, uint64_t model) {
    KlyAssetInfo info;
    KlyAssetDb *db = kly_editor_assets(a->ed);
    return db && kly_assets_info(db, model, &info) ? info.path : "?";
}

bool ed_anim_ref_source(KlyEditor *ed, const char *comp, const char *field, KuiPickSource *out) {
    EdAnim *a = ed_anim(ed);
    if (!a) return false;
    int kind = strcmp(comp, "KlyAnimPlayer") == 0 && strcmp(field, "clip") == 0       ? 0
               : strcmp(comp, "KlyAnimRig") == 0 && strcmp(field, "skeleton") == 0    ? 1
               : strcmp(comp, "KlySkinnedMesh") == 0 && strcmp(field, "mesh") == 0   ? 2
                                                                                      : -1;
    if (kind < 0) return false;
    kly_vec_foreach(char *, s, &a->ref_names) kly_free(*s);
    kly_vec_clear(&a->ref_names);
    kly_vec_clear(&a->ref_ids);
    if (kind == 0) {
        for (uint32_t i = 0; i < kly_anim_library_clip_count(a->lib); i++) {
            const KlyClip *c = kly_anim_library_clip_at(a->lib, i);
            if (!c || c->source) continue;
            ref_push(a, c->guid, (c->flags & KLY_CLIP_READ_ONLY) ? "%s (imported)" : "%s", c->name && c->name[0] ? c->name : "clip", 0);
        }
    } else {
        kly_vec_foreach(uint64_t, m, &a->models) {
            if (kind == 1) {
                ref_push(a, kly_anim_model_skeleton_id(*m), "%s skeleton", model_path(a, *m), 0);
            } else {
                for (uint32_t k = 0; k < 256 && kly_anim_library_mesh(a->lib, kly_anim_mesh_id(*m, k)); k++)
                    ref_push(a, kly_anim_mesh_id(*m, k), "%s mesh %u", model_path(a, *m), k);
            }
        }
    }
    *out = (KuiPickSource){ ref_count, ref_name, ref_id, a };
    return true;
}

/* ---- overrides ---- */

static void overrides_fit(EdAnim *a, KlyEntity e, uint32_t bones, uint32_t morphs) {
    EdAnimOverrides *o = &a->ovr;
    if (o->entity == e && o->bone_count == bones && o->morph_count == morphs && (o->local || !bones) && (o->morph || !morphs))
        return;
    overrides_free(o);
    o->entity = e;
    o->bone_count = bones;
    o->morph_count = morphs;
    if (bones) {
        o->local = kly_alloc(sizeof(KlyTransform) * bones);
        o->bone_set = kly_alloc(bones);
        memset(o->bone_set, 0, bones);
    }
    if (morphs) {
        o->morph = kly_alloc(sizeof(float) * morphs);
        o->morph_set = kly_alloc(morphs);
        memset(o->morph_set, 0, morphs);
    }
}

void ed_anim_overrides_clear(EdAnim *a) {
    EdAnimOverrides *o = &a->ovr;
    bool any = false;
    for (uint32_t i = 0; i < o->bone_count; i++) any |= o->bone_set[i] != 0;
    for (uint32_t i = 0; i < o->morph_count; i++) any |= o->morph_set[i] != 0;
    if (!any) return;
    if (o->bone_count) memset(o->bone_set, 0, o->bone_count);
    if (o->morph_count) memset(o->morph_set, 0, o->morph_count);
    o->revision++;
}

uint32_t ed_anim_unkeyed_count(const EdAnim *a) {
    const EdAnimOverrides *o = &a->ovr;
    uint32_t n = 0;
    for (uint32_t i = 0; i < o->bone_count; i++) n += o->bone_set[i] != 0;
    for (uint32_t i = 0; i < o->morph_count; i++) n += o->morph_set[i] != 0;
    return n;
}

bool ed_anim_key_unkeyed(EdAnim *a) {
    EdAnimOverrides *o = &a->ovr;
    if (!ed_anim_unkeyed_count(a)) return false;
    EdAnimBoneVec bones = { 0 };
    for (uint32_t i = 0; i < o->bone_count; i++)
        if (o->bone_set[i]) kly_vec_push(&bones, i);
    ed_anim_begin(a, "Key unkeyed pose");
    bool ok = !bones.len || ed_anim_key_bones(a, bones.data, bones.len, 7);
    for (uint32_t m = 0; m < o->morph_count; m++)
        if (o->morph_set[m]) ok &= ed_anim_key_morph(a, m);
    ed_anim_end(a);
    kly_vec_free(&bones);
    return ok;
}

void ed_anim_override_bone(EdAnim *a, uint32_t bone, KlyTransform local) {
    if (bone >= a->ovr.bone_count) return;
    a->ovr.local[bone] = local;
    a->ovr.bone_set[bone] = 1;
    a->ovr.revision++;
}

void ed_anim_override_morph(EdAnim *a, uint32_t morph, float w) {
    if (morph >= a->ovr.morph_count) return;
    a->ovr.morph[morph] = w;
    a->ovr.morph_set[morph] = 1;
    a->ovr.revision++;
}

/* ---- preview ---- */

static void set_rest(EdAnimPreview *p, KlyEditor *ed, KlyEntity e) {
    uint32_t n = kly_rig_slot_count(p->rig);
    const KlyTransform *t = kly_get(ed->ecs, e, KlyTransform);
    for (uint32_t i = 0; i < n; i++) {
        const KlySlot *s = kly_rig_slot(p->rig, i);
        if (s->entity_path[0]) continue; /* descendants: their own transform isn't previewed */
        float v[16];
        uint32_t cnt = 0;
        if (s->kind == KLY_SLOT_TRANSFORM && t) {
            float tv[10] = { t->pos.x, t->pos.y, t->pos.z, t->rot.x, t->rot.y, t->rot.z, t->rot.w, t->scale.x, t->scale.y, t->scale.z };
            kly_rig_set_prop_rest(p->rig, s->first, tv, 10);
            continue;
        }
        if (s->kind == KLY_SLOT_EULER && t) {
            KlyVec3 eu = kly_quat_to_euler(t->rot, (KlyRotationMode)(s->rotation_mode ? s->rotation_mode : KLY_ROT_XYZ));
            float ev[3] = { eu.x, eu.y, eu.z };
            kly_rig_set_prop_rest(p->rig, s->first, ev, 3);
            continue;
        }
        if (s->kind == KLY_SLOT_PROPERTY) {
            const char *dot = strchr(s->property, '.');
            if (!dot) continue;
            char comp[96];
            snprintf(comp, sizeof comp, "%.*s", (int)(dot - s->property), s->property);
            cnt = ed_anim_read_field(ed, e, comp, dot + 1, v, 16, NULL);
            if (s->index < cnt) kly_rig_set_prop_rest(p->rig, s->first, &v[s->index], 1);
        }
    }
}

static void preview_build(EdAnim *a, KlyEntity e, const KlyClip *clip) {
    KlyEditor *ed = a->ed;
    EdAnimPreview *p = &a->pv;
    preview_free(p);
    p->entity = e;
    p->clip = a->clip;
    p->lib_gen = kly_anim_library_generation(a->lib);
    if (!e) return;
    const KlyAnimRig *rc = kly_get(ed->ecs, e, KlyAnimRig);
    p->skel_id = rc ? rc->skeleton : 0;
    p->skel = rc && rc->skeleton ? kly_anim_library_skeleton(a->lib, rc->skeleton) : NULL;
    p->setup = rc && rc->setup ? kly_anim_library_setup(a->lib, rc->setup) : NULL;
    const char *names[64];
    uint32_t mc = 0;
    const KlySkinnedMesh *sm = kly_get(ed->ecs, e, KlySkinnedMesh);
    const KlyAnimMesh *mesh = sm ? kly_anim_library_mesh(a->lib, sm->mesh) : NULL;
    for (uint32_t i = 0; mesh && i < kly_anim_mesh_morph_count(mesh) && mc < 64; i++) names[mc++] = kly_anim_mesh_morph(mesh, i)->name;
    if (!p->skel && !clip && !mc && !p->setup) return;
    p->rig = kly_rig_create(&(KlyRigDesc){ .skeleton = p->skel, .morph_names = names, .morph_count = mc });
    if (!p->rig) return;
    if (clip) p->bind = kly_clip_bind(clip, p->rig, &(KlyBindDesc){ .root_bone = -1 });
    /* what the setup's drivers drive besides bones (as Anim.tick binds them) */
    if (p->setup)
        kly_vec_foreach(const KlyDriver, d, &p->setup->drivers) {
            KlyPathInfo pi;
            if (!kly_anim_path_parse(d->path, &pi)) continue;
            if (pi.kind == KLY_PATH_MORPH) {
                char nm[256];
                snprintf(nm, sizeof nm, "%.*s", (int)pi.name.len, pi.name.ptr);
                kly_rig_add_morph(p->rig, nm);
            } else if (pi.kind != KLY_PATH_BONE) {
                kly_rig_slot_for(p->rig, d->path, d->index, 0);
            }
        }
    set_rest(p, ed, e);
    kly_pose_init(&p->base, p->rig);
    kly_pose_init(&p->pose, p->rig);
    p->bone_count = p->skel ? kly_skeleton_bone_count(p->skel) : 0;
    if (p->bone_count) {
        p->base_models = kly_alloc(sizeof(KlyMat4) * p->bone_count);
        p->models = kly_alloc(sizeof(KlyMat4) * p->bone_count);
    }
    overrides_fit(a, e, p->bone_count, kly_rig_morph_count(p->rig));
    p->valid = true;
}

static void sample_into(EdAnim *a, EdAnimPreview *p, float t, KlyPose *base, KlyMat4 *base_models, KlyPose *pose,
                        KlyMat4 *models, bool overrides) {
    kly_pose_reset(base, p->rig);
    /* the animation-graph preview drives the pose when it runs (not ghosts) */
    if (!overrides || !ed_anim_graph_preview_pose(a, base, p->rig))
        if (p->bind) kly_clip_sample(p->bind, t, base, NULL);
    if (overrides && a->ovr.entity == p->entity) {
        for (uint32_t b = 0; b < a->ovr.bone_count && b < base->bone_count; b++)
            if (a->ovr.bone_set[b]) base->local[b] = a->ovr.local[b], base->written[b] = 1;
        for (uint32_t m = 0; m < a->ovr.morph_count && m < base->morph_count; m++)
            if (a->ovr.morph_set[m]) base->morphs[m] = a->ovr.morph[m], base->written[base->bone_count + m] = 1;
    }
    if (p->skel) kly_pose_model(p->skel, base, base_models);
    kly_pose_copy(pose, base);
    if (p->bone_count) memcpy(models, base_models, sizeof(KlyMat4) * p->bone_count);
    if (p->setup) {
        /* the rig setup as Anim.tick evaluates it: drivers with their
         * entity inputs, constraints with the entity's world matrix, its
         * follow-path splines and captures (kly_rig_setup_inputs) */
        kly_rig_setup_inputs(a->ed->ecs, a->lib, p->entity, p->setup, &p->inputs);
        KlyRigSetupEnv env = kly_rig_setup_inputs_env(&p->inputs);
        if (!a->ik_targets.len || !p->skel) {
            kly_rig_setup_eval(p->setup, p->skel, p->rig, &env, pose, models);
        } else {
            /* dragged IK handles: the preview solves for the dragged target */
            uint32_t n = p->setup->constraints.len;
            KlyConstraint *cons = kly_alloc(sizeof(KlyConstraint) * (n ? n : 1));
            if (n) memcpy(cons, p->setup->constraints.data, sizeof(KlyConstraint) * n);
            kly_vec_foreach(EdIkTarget, it, &a->ik_targets) if (it->con < n) {
                cons[it->con].target = (KlyConTarget){ .bone = -1, .external = -1, .point = it->point, .valid = true };
            }
            KlyRigSetup tmp = *p->setup; /* shares the drivers; constraints replaced */
            tmp.constraints.data = cons;
            kly_rig_setup_eval(&tmp, p->skel, p->rig, &env, pose, models);
            kly_free(cons);
        }
    }
}

/* The entity's own transform channels in a sampled pose. */
static bool pose_transform(const EdAnimPreview *p, const KlyPose *pose, KlyTransform *out) {
    bool any = false;
    uint32_t n = kly_rig_slot_count(p->rig);
    for (uint32_t i = 0; i < n; i++) {
        const KlySlot *s = kly_rig_slot(p->rig, i);
        if (s->entity_path[0]) continue;
        const uint8_t *w = &pose->written[pose->bone_count + pose->morph_count + s->first];
        const float *v = &pose->props[s->first];
        if (s->kind == KLY_SLOT_TRANSFORM) {
            bool wr = false;
            for (uint32_t k = 0; k < 10; k++) wr |= w[k] != 0;
            if (!wr) continue;
            out->pos = kly_v3(v[0], v[1], v[2]);
            out->rot = kly_quat_norm((KlyQuat){ v[3], v[4], v[5], v[6] });
            out->scale = kly_v3(v[7], v[8], v[9]);
            any = true;
        } else if (s->kind == KLY_SLOT_EULER) {
            if (!w[0] && !w[1] && !w[2]) continue;
            out->rot = kly_quat_from_euler(kly_v3(v[0], v[1], v[2]),
                                           (KlyRotationMode)(s->rotation_mode ? s->rotation_mode : KLY_ROT_XYZ));
            any = true;
        }
    }
    return any;
}

EdAnimPreview *ed_anim_preview(EdAnim *a) {
    KlyEditor *ed = a->ed;
    if (!ed->ecs) return NULL;
    sync_entity(a);
    KlyEntity e = a->entity;
    const KlyClip *clip = ed_anim_current_clip(a);
    EdAnimPreview *p = &a->pv;
    uint64_t gen = kly_anim_library_generation(a->lib);
    bool rebuild = p->entity != e || p->clip != a->clip || p->lib_gen != gen || (!p->valid && e);
    if (!rebuild && p->valid && p->skel_id) {
        const KlyAnimRig *rc = kly_get(ed->ecs, e, KlyAnimRig);
        rebuild = !rc || rc->skeleton != p->skel_id;
    }
    if (rebuild) {
        preview_build(a, e, clip);
        p->time_rev = p->ovr_rev = p->frame = UINT64_MAX;
    }
    if (!p->valid) return NULL;
    if (p->time_rev != a->t.revision || p->ovr_rev != a->ovr.revision || p->frame != ed->frame_index) {
        sample_into(a, p, a->t.time, &p->base, p->base_models, &p->pose, p->models, true);
        const KlyTransform *et = kly_get(ed->ecs, e, KlyTransform);
        p->transform = et ? *et : kly_transform_identity();
        p->has_transform = pose_transform(p, &p->pose, &p->transform);
        p->time_rev = a->t.revision;
        p->ovr_rev = a->ovr.revision;
        p->frame = ed->frame_index;
    }
    return p;
}

/* A pose at another time (onion skins): models only, no overrides. */
bool ed_anim_sample_ghost(EdAnim *a, float t, KlyMat4 *models, KlyTransform *transform);
bool ed_anim_sample_ghost(EdAnim *a, float t, KlyMat4 *models, KlyTransform *transform) {
    EdAnimPreview *p = ed_anim_preview(a);
    if (!p) return false;
    KlyPose base, pose;
    kly_pose_init(&base, p->rig);
    kly_pose_init(&pose, p->rig);
    KlyMat4 *bm = p->bone_count ? kly_alloc(sizeof(KlyMat4) * p->bone_count) : NULL;
    sample_into(a, p, t, &base, bm, &pose, models, false);
    const KlyTransform *et = kly_get(a->ed->ecs, p->entity, KlyTransform);
    *transform = et ? *et : kly_transform_identity();
    pose_transform(p, &pose, transform);
    kly_free(bm);
    kly_pose_free(&base);
    kly_pose_free(&pose);
    return true;
}

bool ed_anim_preview_transform(KlyEditor *ed, KlyEntity e, KlyTransform *t) {
    EdAnim *a = ed_anim(ed);
    if (!a || !e || e != a->entity) return false;
    EdAnimPreview *p = ed_anim_preview(a);
    if (!p || !p->has_transform) return false;
    *t = p->transform;
    return true;
}

KlyMat4 ed_anim_entity_matrix(EdAnim *a, KlyEntity e) {
    KlyEcs *ecs = a->ed->ecs;
    const KlyTransform *t = kly_get(ecs, e, KlyTransform);
    KlyTransform own = t ? *t : kly_transform_identity();
    ed_anim_preview_transform(a->ed, e, &own);
    KlyMat4 m = kly_transform_matrix(own);
    KlyEntity parent = kly_target(ecs, e, KLY_ID(ChildOf), 0);
    for (int d = 0; parent && d < 16; d++) {
        const KlyTransform *pt = kly_get(ecs, parent, KlyTransform);
        if (pt) m = kly_mat4_mul(kly_transform_matrix(*pt), m);
        parent = kly_target(ecs, parent, KLY_ID(ChildOf), 0);
    }
    return m;
}

/* ---- keying bones and morphs ---- */

/* Rotation channels of a bone in its rotation mode. */
static uint32_t rot_values(const KlyBone *b, KlyQuat q, const char **prop, float *v) {
    switch (b->rotation_mode) {
    case KLY_ROT_QUAT:
        *prop = "rot";
        v[0] = q.x, v[1] = q.y, v[2] = q.z, v[3] = q.w;
        return 4;
    case KLY_ROT_AXIS_ANGLE: {
        *prop = "axis_angle";
        float w = KLY_CLAMP(q.w, -1.0f, 1.0f), s = sqrtf(KLY_MAX(1.0f - w * w, 0.0f));
        v[0] = 2.0f * acosf(w);
        if (s < 1e-6f) v[1] = 0, v[2] = 1, v[3] = 0;
        else v[1] = q.x / s, v[2] = q.y / s, v[3] = q.z / s;
        return 4;
    }
    default: {
        *prop = "euler";
        KlyVec3 e = kly_quat_to_euler(q, (KlyRotationMode)b->rotation_mode);
        v[0] = e.x, v[1] = e.y, v[2] = e.z;
        return 3;
    }
    }
}

bool ed_anim_key_bones(EdAnim *a, const uint32_t *bones, uint32_t count, uint32_t mask) {
    EdAnimPreview *p = ed_anim_preview(a);
    if (!p || !p->skel || !count) return false;
    ed_anim_begin(a, "Insert pose keys");
    bool ok = false;
    if (ed_anim_ensure_clip(a)) {
        p = ed_anim_preview(a);
        KlyClipEdit *e = p ? ed_anim_edit_open(a) : NULL;
        if (e) {
            /* values from the pose before any rebinding the edits cause */
            KlyTransform *locals = kly_alloc(sizeof(KlyTransform) * count);
            for (uint32_t i = 0; i < count; i++) locals[i] = bones[i] < p->bone_count ? p->base.local[bones[i]] : kly_transform_identity();
            ok = true;
            for (uint32_t i = 0; i < count; i++) {
                if (bones[i] >= p->bone_count) continue;
                const KlyBone *b = kly_skeleton_bone(p->skel, bones[i]);
                KlyTransform l = locals[i];
                char path[ED_ANIM_PATH_MAX];
                if (mask & 1u) {
                    snprintf(path, sizeof path, "bone:%s.loc", b->name);
                    const float v[3] = { l.pos.x, l.pos.y, l.pos.z };
                    for (uint32_t k = 0; k < 3; k++) ok &= set_key(a, e, path, k, a->t.time, v[k], 0, 0) >= 0;
                }
                if (mask & 2u) {
                    const char *prop;
                    float v[4];
                    uint32_t n = rot_values(b, l.rot, &prop, v);
                    snprintf(path, sizeof path, "bone:%s.%s", b->name, prop);
                    if (n == 4 && b->rotation_mode == KLY_ROT_QUAT) quat_continuity(kly_clip_edit_result(e), path, v, a->t.time);
                    for (uint32_t k = 0; k < n; k++)
                        ok &= set_key(a, e, path, k, a->t.time, v[k], 0, b->rotation_mode) >= 0;
                }
                if (mask & 4u) {
                    snprintf(path, sizeof path, "bone:%s.scale", b->name);
                    const float v[3] = { l.scale.x, l.scale.y, l.scale.z };
                    for (uint32_t k = 0; k < 3; k++) ok &= set_key(a, e, path, k, a->t.time, v[k], 0, 0) >= 0;
                }
                if (bones[i] < a->ovr.bone_count && a->ovr.bone_set[bones[i]]) {
                    a->ovr.bone_set[bones[i]] = 0; /* in the clip now */
                    a->ovr.revision++;
                }
            }
            kly_free(locals);
        }
        ed_anim_edit_close(a, e);
    }
    ed_anim_end(a);
    return ok;
}

bool ed_anim_key_morph(EdAnim *a, uint32_t morph) {
    EdAnimPreview *p = ed_anim_preview(a);
    if (!p || morph >= kly_rig_morph_count(p->rig)) return false;
    float w = p->base.morphs[morph];
    char path[ED_ANIM_PATH_MAX];
    snprintf(path, sizeof path, "morph:%s", kly_rig_morph_name(p->rig, morph));
    ed_anim_begin(a, "Key shape key");
    bool ok = false;
    if (ed_anim_ensure_clip(a)) {
        KlyClipEdit *e = ed_anim_edit_open(a);
        ok = e && set_key(a, e, path, 0, a->t.time, w, 0, 0) >= 0;
        ed_anim_edit_close(a, e);
        if (ok && morph < a->ovr.morph_count && a->ovr.morph_set[morph]) {
            a->ovr.morph_set[morph] = 0;
            a->ovr.revision++;
        }
    }
    ed_anim_end(a);
    return ok;
}

/* ---- public API ---- */

KlyAnimLibrary *kly_editor_anim_library(const KlyEditor *ed) { return ed_anim(ed) ? ed_anim(ed)->lib : NULL; }

void kly_editor_anim_set_time(KlyEditor *ed, float seconds) {
    if (ed_anim(ed)) ed_anim_set_time(ed_anim(ed), seconds);
}
float kly_editor_anim_time(const KlyEditor *ed) { return ed_anim(ed) ? ed_anim(ed)->t.time : 0.0f; }
int32_t kly_editor_anim_frame(const KlyEditor *ed) { return ed_anim(ed) ? ed_anim_frame_of(ed_anim(ed), ed_anim(ed)->t.time) : 0; }
void kly_editor_anim_set_frame(KlyEditor *ed, int32_t frame) {
    EdAnim *a = ed_anim(ed);
    if (a) ed_anim_set_time(a, (float)frame / a->t.fps);
}
float kly_editor_anim_fps(const KlyEditor *ed) { return ed_anim(ed) ? ed_anim(ed)->t.fps : 30.0f; }
void kly_editor_anim_set_fps(KlyEditor *ed, float fps) {
    if (ed_anim(ed) && fps >= 1.0f && fps <= 1000.0f) ed_anim(ed)->t.fps = fps;
}
void kly_editor_anim_play(KlyEditor *ed, bool playing) {
    if (ed_anim(ed)) ed_anim(ed)->t.playing = playing;
}
bool kly_editor_anim_playing(const KlyEditor *ed) { return ed_anim(ed) && ed_anim(ed)->t.playing; }
void kly_editor_anim_set_loop(KlyEditor *ed, bool loop) {
    if (ed_anim(ed)) ed_anim(ed)->t.loop = loop;
}
void kly_editor_anim_set_range(KlyEditor *ed, float start, float end) {
    EdAnim *a = ed_anim(ed);
    if (!a) return;
    a->t.range_start = start;
    a->t.range_end = end;
}

uint32_t kly_editor_anim_clip_count(const KlyEditor *ed) {
    EdAnim *a = ed_anim(ed);
    if (!a) return 0;
    build_cands(a);
    return a->cands.len;
}

bool kly_editor_anim_clip_info(const KlyEditor *ed, uint32_t i, KlyEditorAnimClipInfo *out) {
    EdAnim *a = ed_anim(ed);
    if (!a || i >= a->cands.len) return false;
    *out = a->cands.data[i];
    return true;
}

bool kly_editor_anim_open_clip(KlyEditor *ed, uint64_t clip) {
    EdAnim *a = ed_anim(ed);
    if (!a) return false;
    sync_entity(a);
    return ed_anim_open(a, clip);
}

uint64_t kly_editor_anim_current_clip(const KlyEditor *ed) {
    EdAnim *a = ed_anim(ed);
    if (!a) return 0;
    sync_entity(a);
    return a->clip;
}

const KlyClip *kly_editor_anim_clip(const KlyEditor *ed) {
    EdAnim *a = ed_anim(ed);
    if (!a) return NULL;
    sync_entity(a);
    return ed_anim_current_clip(a);
}

const KlyClip *kly_editor_anim_layer(const KlyEditor *ed) {
    EdAnim *a = ed_anim(ed);
    if (!a || !a->clip) return NULL;
    EdAnimDoc *d = ed_anim_current_doc(a);
    return d && d->layer ? &d->data : NULL;
}

uint64_t kly_editor_anim_new_clip(KlyEditor *ed, const char *name) {
    EdAnim *a = ed_anim(ed);
    if (!a) return 0;
    sync_entity(a);
    return new_clip_for_entity(a, name);
}

uint64_t kly_editor_anim_make_editable(KlyEditor *ed) {
    EdAnim *a = ed_anim(ed);
    if (!a) return 0;
    sync_entity(a);
    return make_editable(a);
}

uint64_t ed_anim_make_editable(EdAnim *a);
uint64_t ed_anim_make_editable(EdAnim *a) { return make_editable(a); }
uint64_t ed_anim_new_clip(EdAnim *a, const char *name);
uint64_t ed_anim_new_clip(EdAnim *a, const char *name) { return new_clip_for_entity(a, name); }

uint64_t ed_anim_add_clip(EdAnim *a, const char *name, const KlyClip *content) {
    if (!a || !content) return 0;
    ed_anim_begin(a, "New clip");
    EdAnimDoc *d = new_doc(a, name, content);
    uint64_t id = d ? d->id : 0;
    if (d) {
        kly_free(d->data.name);
        d->data.name = kly_strdup(name);
    }
    ed_anim_end(a);
    return id;
}

bool kly_editor_anim_key_in_layer(const KlyEditor *ed, const char *path, uint32_t index, float time) {
    EdAnim *a = ed_anim(ed);
    return a && ed_anim_key_is_layer(a, ed_anim_chan_id(path, index), time);
}

void kly_editor_anim_select_key(KlyEditor *ed, const char *path, uint32_t index, float time, bool add) {
    EdAnim *a = ed_anim(ed);
    if (a) ed_anim_select_key(a, ed_anim_chan_id(path, index), time, add, false);
}

void kly_editor_anim_select_none(KlyEditor *ed) {
    EdAnim *a = ed_anim(ed);
    if (a) ed_anim_select_clear(a);
}

uint32_t kly_editor_anim_selected_keys(const KlyEditor *ed, KlyEditorAnimKey *out, uint32_t cap) {
    EdAnim *a = ed_anim(ed);
    if (!a) return 0;
    const KlyClip *c = ed_anim_current_clip(a);
    for (uint32_t i = 0; i < a->sel.keys.len && i < cap; i++) {
        const KlyChannel *ch = ed_anim_find_channel(c, a->sel.keys.data[i].chan);
        out[i] = (KlyEditorAnimKey){ ch ? ch->path : "", ch ? ch->index : 0, a->sel.keys.data[i].time };
    }
    return a->sel.keys.len;
}

bool kly_editor_anim_select_bone(KlyEditor *ed, const char *bone, bool add) {
    EdAnim *a = ed_anim(ed);
    EdAnimPreview *p = a ? ed_anim_preview(a) : NULL;
    if (!p || !p->skel) return false;
    int32_t b = kly_skeleton_find(p->skel, bone);
    if (b < 0) return false;
    if (!add) kly_vec_clear(&a->sel.bones);
    if (!ed_anim_bone_selected(a, (uint32_t)b)) kly_vec_push(&a->sel.bones, (uint32_t)b);
    a->sel.active_bone = b;
    return true;
}

const char *kly_editor_anim_active_bone(const KlyEditor *ed) {
    EdAnim *a = ed_anim(ed);
    EdAnimPreview *p = a ? ed_anim_preview(a) : NULL;
    if (!p || !p->skel || a->sel.active_bone < 0 || (uint32_t)a->sel.active_bone >= p->bone_count) return NULL;
    return kly_skeleton_bone(p->skel, (uint32_t)a->sel.active_bone)->name;
}

bool kly_editor_anim_insert_key(KlyEditor *ed, const char *path, uint32_t index, float value) {
    EdAnim *a = ed_anim(ed);
    if (!a) return false;
    sync_entity(a);
    ed_anim_begin(a, "Insert keyframe");
    bool ok = ed_anim_ensure_clip(a) && ed_anim_set_key_value(a, path, index, a->t.time, value, 0);
    ed_anim_end(a);
    return ok;
}

int32_t kly_editor_anim_add_event(KlyEditor *ed, float time, const char *name, const char *payload, float value) {
    EdAnim *a = ed_anim(ed);
    if (!a || !name || !name[0]) return -1;
    sync_entity(a);
    if (time < 0) time = a->t.time;
    ed_anim_begin(a, "Add event");
    int32_t at = -1;
    if (ed_anim_ensure_clip(a)) {
        KlyClipEdit *e = ed_anim_edit_open(a);
        if (e) {
            kly_clip_edit_add_event(e, time, name, payload && payload[0] ? payload : NULL, value);
            const KlyClip *r = kly_clip_edit_result(e);
            for (uint32_t i = r->events.len; i-- > 0 && at < 0;) /* the last of equal ones: the new one */
                if (r->events.data[i].time == time && !strcmp(r->events.data[i].name, name) && kly_clip_edit_event_own(e, i))
                    at = (int32_t)i;
        }
        ed_anim_edit_close(a, e);
    }
    ed_anim_end(a);
    return at;
}

int32_t kly_editor_anim_set_event(KlyEditor *ed, uint32_t event, float time, const char *name, const char *payload, float value) {
    EdAnim *a = ed_anim(ed);
    if (!a || !name || !name[0]) return -1;
    ed_anim_begin(a, "Edit event");
    KlyClipEdit *e = ed_anim_edit_open(a);
    int32_t at = e ? kly_clip_edit_set_event(e, event, time, name, payload, value) : -1;
    ed_anim_edit_close(a, e);
    ed_anim_end(a);
    return at;
}

bool kly_editor_anim_remove_event(KlyEditor *ed, uint32_t event) {
    EdAnim *a = ed_anim(ed);
    if (!a) return false;
    ed_anim_begin(a, "Delete event");
    KlyClipEdit *e = ed_anim_edit_open(a);
    bool ok = e && kly_clip_edit_remove_event(e, event);
    ed_anim_edit_close(a, e);
    ed_anim_end(a);
    return ok;
}

bool ed_anim_event_editable(EdAnim *a, uint32_t event) {
    if (!a || !a->clip) return false;
    const KlyClip *src = kly_anim_library_clip_source(a->lib, a->clip);
    if (!src || !(src->flags & KLY_CLIP_READ_ONLY)) return true;
    const KlyClip *layer = kly_anim_library_clip_layer(a->lib, a->clip);
    if (!layer) return false;
    KlyClip copy;
    kly_clip_copy(&copy, layer);
    KlyClipEdit *e = kly_clip_edit_layer(src, &copy);
    bool own = kly_clip_edit_event_own(e, event);
    kly_clip_edit_end(e);
    kly_clip_free(&copy);
    return own;
}

bool kly_editor_anim_delete_selected(KlyEditor *ed) { return ed_anim(ed) && ed_anim_delete_keys(ed_anim(ed)); }

bool kly_editor_anim_transform_selected(KlyEditor *ed, float dt, float scale) {
    EdAnim *a = ed_anim(ed);
    if (!a) return false;
    EdKeyOrigVec orig = { 0 };
    ed_anim_selected_origins(a, &orig);
    bool ok = ed_anim_transform_keys(a, &orig, dt, 0.0f, scale, a->t.time, a->dope.snap);
    kly_vec_free(&orig);
    return ok;
}

void kly_editor_anim_copy(KlyEditor *ed) {
    if (ed_anim(ed)) ed_anim_copy_keys(ed_anim(ed));
}
bool kly_editor_anim_paste(KlyEditor *ed, bool flipped) { return ed_anim(ed) && ed_anim_paste_keys(ed_anim(ed), flipped); }
bool kly_editor_anim_set_interp(KlyEditor *ed, KlyInterp interp, KlyEasing easing) {
    return ed_anim(ed) && ed_anim_set_interp(ed_anim(ed), (int)interp, (int)easing);
}
bool kly_editor_anim_set_key_type(KlyEditor *ed, KlyKeyType type) { return ed_anim(ed) && ed_anim_set_key_type(ed_anim(ed), type); }

void kly_editor_anim_set_pose_mode(KlyEditor *ed, bool on) {
    if (ed_anim(ed)) ed_anim(ed)->pose_mode = on;
}
bool kly_editor_anim_pose_mode(const KlyEditor *ed) { return ed_anim(ed) && ed_anim(ed)->pose_mode; }
void kly_editor_anim_set_auto_key(KlyEditor *ed, bool on) {
    if (ed_anim(ed)) ed_anim(ed)->auto_key = on;
}

bool kly_editor_anim_key_selected_bones(KlyEditor *ed, const char *what) {
    EdAnim *a = ed_anim(ed);
    if (!a || !a->sel.bones.len) return false;
    uint32_t mask = 7;
    if (what && strcmp(what, "loc") == 0) mask = 1;
    else if (what && strcmp(what, "rot") == 0) mask = 2;
    else if (what && strcmp(what, "scale") == 0) mask = 4;
    EdAnimBoneVec bones = { 0 };
    kly_vec_foreach(uint32_t, b, &a->sel.bones) kly_vec_push(&bones, *b);
    bool ok = ed_anim_key_bones(a, bones.data, bones.len, mask);
    kly_vec_free(&bones);
    return ok;
}

bool kly_editor_anim_bone_model(const KlyEditor *ed, const char *bone, KlyMat4 *out) {
    EdAnim *a = ed_anim(ed);
    EdAnimPreview *p = a ? ed_anim_preview(a) : NULL;
    if (!p || !p->skel) return false;
    int32_t b = kly_skeleton_find(p->skel, bone);
    if (b < 0) return false;
    *out = p->models[b];
    return true;
}

void kly_editor_anim_set_onion(KlyEditor *ed, bool on, uint32_t before, uint32_t after, uint32_t step_frames) {
    EdAnim *a = ed_anim(ed);
    if (!a) return;
    a->onion = on;
    a->onion_before = KLY_MIN(before, 8u);
    a->onion_after = KLY_MIN(after, 8u);
    a->onion_step = KLY_MAX(step_frames, 1u);
}

float kly_editor_anim_morph(const KlyEditor *ed, const char *name) {
    EdAnim *a = ed_anim(ed);
    EdAnimPreview *p = a ? ed_anim_preview(a) : NULL;
    if (!p) return 0.0f;
    int32_t m = kly_rig_find_morph(p->rig, name);
    return m >= 0 ? p->base.morphs[m] : 0.0f;
}

bool kly_editor_anim_set_morph(KlyEditor *ed, const char *name, float weight) {
    EdAnim *a = ed_anim(ed);
    EdAnimPreview *p = a ? ed_anim_preview(a) : NULL;
    if (!p) return false;
    int32_t m = kly_rig_find_morph(p->rig, name);
    if (m < 0) return false;
    ed_anim_begin(a, "Set shape key");
    ed_anim_override_morph(a, (uint32_t)m, weight);
    if (a->auto_key) ed_anim_key_morph(a, (uint32_t)m);
    ed_anim_end(a);
    return true;
}

/* ---- unsaved documents and external changes (ed_files.c) ---- */

static void unsaved_name(KlyEditor *ed, KlyStrBuf *names, const char *path) {
    if (!names) return;
    if (names->len) kly_sb_append_char(names, '\n');
    kly_sb_append_c(names, ed_files_rel(ed, path));
}

uint32_t ed_anim_unsaved(KlyEditor *ed, KlyStrBuf *names) {
    EdAnim *a = ed_anim(ed);
    if (!a) return 0;
    uint32_t n = 0;
    kly_vec_foreach(EdAnimDoc, d, &a->docs) {
        if (!d->dirty || (d->removed && !d->on_disk)) continue;
        unsaved_name(ed, names, d->path);
        n++;
    }
    kly_vec_foreach(EdTimelineDoc, d, &a->tl.docs) {
        if (!d->dirty) continue;
        unsaved_name(ed, names, d->path);
        n++;
    }
    n += ed_anim_spline_unsaved(a, unsaved_name, names);
    if (a->rig.dirty.len) {
        if (names) {
            if (names->len) kly_sb_append_char(names, '\n');
            kly_sb_appendf(names, "Rig setups (%u)", a->rig.dirty.len);
        }
        n++;
    }
    return n;
}

static bool same_path(const char *a, const char *b) { return a && b && strcmp(a, b) == 0; }

bool ed_anim_holds(KlyEditor *ed, const char *abs, bool *dirty) {
    EdAnim *a = ed_anim(ed);
    if (!a) return false;
    kly_vec_foreach(EdAnimDoc, d, &a->docs) {
        if (!same_path(d->path, abs)) continue;
        if (dirty) *dirty = d->dirty;
        return true;
    }
    kly_vec_foreach(EdTimelineDoc, d, &a->tl.docs) {
        if (!same_path(d->path, abs)) continue;
        if (dirty) *dirty = d->dirty;
        return true;
    }
    return ed_anim_spline_holds(a, abs, dirty);
}

bool ed_anim_reload_file(KlyEditor *ed, const char *abs) {
    EdAnim *a = ed_anim(ed);
    if (!a) return false;
    kly_vec_foreach(EdAnimDoc, d, &a->docs) {
        if (!same_path(d->path, abs)) continue;
        KlyClip c;
        if (!kly_clip_load(abs, &c)) return false;
        kly_clip_free(&d->data);
        d->data = c;
        d->dirty = false;
        d->removed = false;
        d->on_disk = true;
        d->revision++;
        kly_anim_library_add_clip(a->lib, &d->data);
        return true;
    }
    kly_vec_foreach(EdTimelineDoc, d, &a->tl.docs) {
        if (!same_path(d->path, abs)) continue;
        KlyTimeline t = { 0 };
        if (!kly_timeline_load(abs, &t)) {
            kly_timeline_free(&t);
            return false;
        }
        kly_timeline_free(&d->tl);
        d->tl = t;
        d->dirty = false;
        a->tl.sel_track = a->tl.sel_clip = a->tl.sel_signal = a->tl.sel_channel = -1;
        return true;
    }
    return ed_anim_spline_reload(a, abs);
}

void ed_anim_mark_unsaved(KlyEditor *ed, const char *abs) {
    EdAnim *a = ed_anim(ed);
    if (!a) return;
    kly_vec_foreach(EdAnimDoc, d, &a->docs) if (same_path(d->path, abs)) d->dirty = true;
    kly_vec_foreach(EdTimelineDoc, d, &a->tl.docs) if (same_path(d->path, abs)) d->dirty = true;
    ed_anim_spline_mark_unsaved(a, abs);
}
