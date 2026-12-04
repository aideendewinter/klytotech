/* Klytotech editor — animation graphs: .kgraph editing and live preview.
 *
 * Editing. The `animation` graph type (kly/anim_graph.h) is registered in
 * the editor's graph registry, so the Graph panel edits state machines,
 * blend trees, layers and transitions like any node graph (node props in
 * the Inspector, the graph's own undo). The Anim Graphs panel lists the
 * project's .kgraph files: Edit opens one in the Graph panel, Compile runs
 * kly_anim_graph_compile and lists its diagnostics (they also badge the
 * nodes), and on success the editor's library gets the new graph, so the
 * preview plays it at once; kly_editor_save writes the open graph.
 *
 * Preview. Evaluating a graph needs an animator, and the editor's own ECS is
 * simulation state that previews must not touch. So the preview runs in a
 * private world: its own ECS and KlyAnim (on the editor's library) holding
 * one entity with the selected entity's rig and animator. The shared
 * transport drives it (Play advances it by the frame time, otherwise
 * kly_anim_tick(anim, 0) refreshes it); parameters are sliders, states can
 * be jumped to (kly_animator_play) or cross-faded to, and the layers' states
 * and transitions are listed (kly_animator_inspect). Its pose replaces the
 * clip sample in the editor's preview, so the viewport (bones and the
 * GPU-skinned mesh) shows the graph, and kly_animator_debug feeds the Graph
 * panel's live debug: active states, transitions and motions glow,
 * parameter values and blend weights show on their nodes.
 *
 * UI anchors: agraph.edit.<file>, agraph.compile, agraph.preview,
 * agraph.param.<name>, agraph.state.<layer>.<state>, agraph.fade.<layer>.<state>. */
#include "ed_anim.h"
#include "ed_imgui.h"
#include "ed_types.h"
#include "kly/anim_graph.h"
#include "kly/assets.h"
#include "kly/ecs.h"
#include "kly/fs.h"
#include "kly/editor_ext.h"
#include "kly/graph.h"
#include "kly/log.h"

#include <float.h>
#include <math.h>
#include <stdio.h>

void ed_graph_view_set(KlyEditor *ed, KlyGraph *g, const char *type, const char *path);
const char *ed_graph_view_path(const KlyEditor *ed);
void ed_graph_view_set_debug(KlyEditor *ed, const KlyGraphDebug *d);

typedef struct EdGraphPreview {
    bool on;               /* the user asked for the graph to drive the preview */
    KlyEcs *ecs;
    KlyAnim *anim;
    KlyEntity src;         /* the editor entity it mirrors */
    KlyEntity ent;
    uint64_t graph, skeleton, lib_gen;
    KlyGraphDebug *debug;
    uint64_t frame;
    KlyVec(char *) files;  /* .kgraph paths under assets/ (relative) */
    uint64_t files_frame;
    KlyGraphDiagList diags;
    char status[200];
} EdGraphPreview;

static EdGraphPreview *gp(EdAnim *a) {
    if (!a->gp) {
        a->gp = KLY_NEW(EdGraphPreview);
        a->gp->debug = kly_graph_debug_create();
    }
    return a->gp;
}

static void world_free(EdGraphPreview *p) {
    if (p->anim) kly_anim_destroy(p->anim);
    if (p->ecs) kly_ecs_destroy(p->ecs);
    p->anim = NULL;
    p->ecs = NULL;
    p->ent = 0;
    p->src = 0;
}

void ed_anim_graph_preview_free(EdAnim *a) {
    EdGraphPreview *p = a->gp;
    if (!p) return;
    if (a->ed) ed_graph_view_set_debug(a->ed, NULL);
    world_free(p);
    kly_graph_debug_destroy(p->debug);
    kly_vec_foreach(char *, f, &p->files) kly_free(*f);
    kly_vec_free(&p->files);
    kly_vec_free(&p->diags);
    kly_free(p);
    a->gp = NULL;
}

/* (Re)builds the preview world for the edited entity's rig and animator. */
static bool world_sync(EdAnim *a) {
    EdGraphPreview *p = gp(a);
    KlyEcs *ecs = a->ed->ecs;
    KlyEntity e = a->entity;
    const KlyAnimator *an = e ? kly_get(ecs, e, KlyAnimator) : NULL;
    const KlyAnimRig *rig = e ? kly_get(ecs, e, KlyAnimRig) : NULL;
    if (!an || !rig || !kly_anim_library_graph(a->lib, an->graph)) {
        world_free(p);
        return false;
    }
    if (p->ecs && p->src == e && p->graph == an->graph && p->skeleton == rig->skeleton) return true;
    world_free(p);
    /* the editor's registration order: component ids (KLY_ID) are
     * process-wide, so this world must assign the same ones */
    p->ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    ed_register_types(p->ecs);
    p->anim = kly_anim_create(&(KlyAnimDesc){ .ecs = p->ecs, .library = a->lib, .no_system = true });
    p->ent = kly_entity_new(p->ecs);
    KlyAnimRig r = { rig->skeleton, rig->setup };
    kly_set_id(p->ecs, p->ent, KLY_ID(KlyAnimRig), &r);
    KlyAnimator pa = { .graph = an->graph, .speed = 1.0f, .playing = true, .root_bone = -1 };
    kly_set_id(p->ecs, p->ent, KLY_ID(KlyAnimator), &pa);
    kly_animator_init(p->anim, p->ent);
    kly_anim_tick(p->anim, 0.0f);
    p->src = e;
    p->graph = an->graph;
    p->skeleton = rig->skeleton;
    return true;
}

void ed_anim_graph_preview_update(KlyEditor *ed, float dt) {
    EdAnim *a = ed_anim(ed);
    if (!a || !a->gp || !a->gp->on) {
        if (a && a->gp) ed_graph_view_set_debug(ed, NULL);
        return;
    }
    EdGraphPreview *p = a->gp;
    if (!world_sync(a)) {
        ed_graph_view_set_debug(ed, NULL);
        return;
    }
    kly_anim_tick(p->anim, a->t.playing ? dt * a->t.speed : 0.0f);
    p->frame++;
    KlyGraphDebugReport reports[256];
    uint32_t n = kly_animator_debug(p->anim, p->ent, p->frame, reports, 256);
    for (uint32_t i = 0; i < n && i < 256; i++) kly_graph_debug_apply(p->debug, &reports[i]);
    ed_graph_view_set_debug(ed, p->debug);
    a->ovr.revision++; /* resample the editor preview */
}

bool ed_anim_graph_preview_pose(EdAnim *a, KlyPose *base, KlyRig *rig) {
    EdGraphPreview *p = a->gp;
    if (!p || !p->on || !p->ecs || p->src != a->entity) return false;
    const KlyPose *src = kly_anim_pose(p->anim, p->ent);
    const KlyRig *srig = kly_anim_rig(p->anim, p->ent);
    if (!src || !srig) return false;
    uint32_t nb = KLY_MIN(src->bone_count, base->bone_count);
    for (uint32_t b = 0; b < nb; b++) {
        base->local[b] = src->local[b];
        base->written[b] = 1;
    }
    for (uint32_t m = 0; m < base->morph_count; m++) {
        int32_t k = kly_rig_find_morph(srig, kly_rig_morph_name(rig, m));
        if (k >= 0 && (uint32_t)k < src->morph_count) {
            base->morphs[m] = src->morphs[k];
            base->written[base->bone_count + m] = 1;
        }
    }
    return true;
}

/* ---- files ---- */

static void scan(EdAnim *a, const char *dir, const char *rel, int depth) {
    EdGraphPreview *p = gp(a);
    KlyPathList names = { 0 };
    if (depth > 12 || !kly_fs_list(dir, &names)) return;
    kly_vec_foreach(char *, nm, &names) {
        KlyStrBuf full = { 0 }, r = { 0 };
        kly_path_join(&full, dir, *nm);
        if (rel[0]) kly_path_join(&r, rel, *nm);
        else kly_sb_append_c(&r, *nm);
        size_t len = strlen(*nm);
        if (kly_fs_is_dir(kly_sb_cstr(&full))) scan(a, kly_sb_cstr(&full), kly_sb_cstr(&r), depth + 1);
        else if (len > 7 && strcmp(*nm + len - 7, ".kgraph") == 0) kly_vec_push(&p->files, kly_strdup(kly_sb_cstr(&r)));
        kly_sb_free(&full);
        kly_sb_free(&r);
    }
    kly_fs_list_free(&names);
}

static void refresh_files(EdAnim *a) {
    EdGraphPreview *p = gp(a);
    if (p->files_frame && a->ed->frame_index - p->files_frame < 120) return;
    p->files_frame = a->ed->frame_index ? a->ed->frame_index : 1;
    kly_vec_foreach(char *, f, &p->files) kly_free(*f);
    kly_vec_clear(&p->files);
    KlyStrBuf dir = { 0 };
    kly_path_join(&dir, a->ed->root, "assets");
    scan(a, kly_sb_cstr(&dir), "", 0);
    kly_sb_free(&dir);
}

/* Library id of a .kgraph: its asset GUID, else the hashed path. */
static uint64_t graph_id(EdAnim *a, const char *abs_path) {
    size_t rl = strlen(a->ed->root);
    const char *rel = strncmp(abs_path, a->ed->root, rl) == 0 ? abs_path + rl + 1 : abs_path;
    if (strncmp(rel, "assets/", 7) == 0) rel += 7;
    KlyAssetDb *db = kly_editor_assets(a->ed);
    uint64_t id = db ? kly_assets_find(db, rel) : 0;
    return id ? id : kly_anim_asset_id(rel);
}

bool kly_editor_anim_graph_open(KlyEditor *ed, const char *rel_path) {
    EdAnim *a = ed_anim(ed);
    if (!a) return false;
    KlyStrBuf p = { 0 };
    kly_path_join(&p, ed->root, "assets");
    KlyStrBuf full = { 0 };
    kly_path_join(&full, kly_sb_cstr(&p), rel_path);
    KlyStrBuf err = { 0 };
    KlyGraph *g = kly_graph_load_file(ed->graphs, kly_sb_cstr(&full), &err);
    if (!g) {
        snprintf(gp(a)->status, sizeof gp(a)->status, "Could not open %s: %s", rel_path, kly_sb_cstr(&err));
    } else {
        ed_graph_view_set(ed, g, KLY_ANIM_GRAPH_TYPE, kly_sb_cstr(&full));
        snprintf(gp(a)->status, sizeof gp(a)->status, "Editing %s", rel_path);
    }
    kly_sb_free(&err);
    kly_sb_free(&full);
    kly_sb_free(&p);
    return g != NULL;
}

/* Compiles the open animation graph into the library; false (with
 * diagnostics) on errors. */
bool kly_editor_anim_graph_compile(KlyEditor *ed) {
    EdAnim *a = ed_anim(ed);
    KlyGraph *g = kly_editor_open_graph(ed);
    const char *path = ed_graph_view_path(ed);
    if (!a || !g || strcmp(kly_graph_type_name(kly_graph_get_type(g)), KLY_ANIM_GRAPH_TYPE) != 0) return false;
    EdGraphPreview *p = gp(a);
    kly_vec_clear(&p->diags);
    KlyAnimGraph *ag = kly_anim_graph_compile(g, &p->diags);
    if (!ag) {
        snprintf(p->status, sizeof p->status, "Compile failed: %u diagnostics", p->diags.len);
        return false;
    }
    uint64_t id = path && path[0] ? graph_id(a, path) : kly_anim_asset_id("unsaved.kgraph");
    kly_anim_library_add_graph(a->lib, id, ag);
    snprintf(p->status, sizeof p->status, "Compiled into graph %llu", (unsigned long long)id);
    world_free(p); /* rebuilt with the new graph */
    return true;
}

bool ed_anim_graphs_save(KlyEditor *ed) {
    KlyGraph *g = kly_editor_open_graph(ed);
    const char *path = ed_graph_view_path(ed);
    if (!g || !path || !path[0] || strcmp(kly_graph_type_name(kly_graph_get_type(g)), KLY_ANIM_GRAPH_TYPE) != 0) return true;
    if (!ed_graph_view_unsaved(ed, NULL)) return true; /* unchanged */
    if (ed_files_blocked(ed, path)) return false;  /* changed on disk: waits for the prompt */
    bool ok = kly_graph_save_file(g, path);
    if (ok) ed_graph_view_mark_saved(ed), ed_files_synced(ed, path);
    return ok;
}

void kly_editor_anim_graph_preview(KlyEditor *ed, bool on) {
    EdAnim *a = ed_anim(ed);
    if (!a) return;
    gp(a)->on = on;
    a->ovr.revision++;
}

bool kly_editor_anim_graph_param(KlyEditor *ed, const char *name, float value) {
    EdAnim *a = ed_anim(ed);
    if (!a || !a->gp || !world_sync(a)) return false;
    return kly_animator_set(a->gp->ecs, a->gp->ent, name, value);
}

bool kly_editor_anim_graph_play(KlyEditor *ed, uint32_t layer, const char *state, float fade_s) {
    EdAnim *a = ed_anim(ed);
    if (!a || !a->gp || !world_sync(a)) return false;
    return fade_s > 0 ? kly_animator_cross_fade(a->gp->anim, a->gp->ent, layer, state, fade_s, 0.0f)
                      : kly_animator_play(a->gp->anim, a->gp->ent, layer, state, 0.0f);
}

const char *kly_editor_anim_graph_state(const KlyEditor *ed, uint32_t layer) {
    EdAnim *a = ed_anim(ed);
    if (!a || !a->gp || !a->gp->ecs) return NULL;
    KlyAnimLayerInfo info[8];
    uint32_t n = kly_animator_inspect(a->gp->anim, a->gp->ent, info, 8);
    return layer < KLY_MIN(n, 8u) ? info[layer].state_name : NULL;
}

/* ---- panel ---- */

void ed_anim_graphs_panel(KlyEditor *ed, void *user) {
    (void)user;
    EdAnim *a = ed_anim(ed);
    if (!a) return;
    EdGraphPreview *p = gp(a);
    refresh_files(a);
    kui_heading("Animation graphs");
    kly_vec_foreach(char *, f, &p->files) {
        igPushID_Str(*f);
        if (kui_button("Edit")) kly_editor_anim_graph_open(ed, *f);
        char an[300];
        snprintf(an, sizeof an, "agraph.edit.%s", *f);
        ed_kui_anchor(an);
        igSameLine(0, 8);
        kui_text("%s", *f);
        igPopID();
    }
    if (!p->files.len) kui_text_dim("No .kgraph files under assets/.");
    KlyGraph *g = kly_editor_open_graph(ed);
    bool anim_graph = g && strcmp(kly_graph_type_name(kly_graph_get_type(g)), KLY_ANIM_GRAPH_TYPE) == 0;
    if (anim_graph) {
        if (kui_button_primary("Compile")) kly_editor_anim_graph_compile(ed);
        ed_kui_anchor("agraph.compile");
        kui_same_line();
        kui_text_dim("(saved with File > Save)");
    }
    if (p->status[0]) kui_text_dim("%s", p->status);
    kly_vec_foreach(KlyGraphDiag, d, &p->diags) kui_text_error("node %u: %s", d->node, d->msg);
    kui_separator();
    kui_heading("Preview");
    const KlyAnimator *an = a->entity ? kly_get(ed->ecs, a->entity, KlyAnimator) : NULL;
    if (!an) {
        kui_text_dim("Select an entity with a KlyAnimator to preview its graph.");
        return;
    }
    if (kui_checkbox("Drive the preview with the graph", &p->on)) a->ovr.revision++;
    ed_kui_anchor("agraph.preview");
    if (!p->on || !world_sync(a)) return;
    kui_text_dim("Play / pause with the Animation panel's transport.");
    /* parameters */
    const KlyAnimator *pa = kly_get(p->ecs, p->ent, KlyAnimator);
    const KlyAnimGraph *ag = kly_anim_library_graph(a->lib, p->graph);
    if (pa && kui_props_begin("aparams")) {
        for (uint32_t i = 0; i < pa->params.len; i++) {
            const KlyAnimParamValue *pv = &pa->params.data[i];
            const char *nm = pv->name ? pv->name : "";
            uint32_t pi = ag ? kly_anim_graph_find_param(ag, nm) : KLY_ANIM_NONE;
            uint32_t type = pi != KLY_ANIM_NONE ? ag->params.data[pi].type : KLY_ANIM_PARAM_FLOAT;
            char an2[160];
            snprintf(an2, sizeof an2, "agraph.param.%s", nm);
            if (type == KLY_ANIM_PARAM_BOOL || type == KLY_ANIM_PARAM_TRIGGER) {
                bool b = pv->value > 0.5f;
                if (type == KLY_ANIM_PARAM_TRIGGER) {
                    kui_prop_label(nm, NULL);
                    char bid[64];
                    snprintf(bid, sizeof bid, "Fire##%s", nm);
                    if (igButton(bid, ed_v2(0, 0))) kly_animator_set(p->ecs, p->ent, nm, 1.0f);
                } else if (kui_prop_bool(nm, &b)) {
                    kly_animator_set(p->ecs, p->ent, nm, b ? 1.0f : 0.0f);
                }
            } else {
                double v = pv->value;
                if (kui_prop_float(nm, &v, 0.01, 0, 0, NULL)) kly_animator_set(p->ecs, p->ent, nm, (float)v);
            }
            ed_kui_anchor(an2);
            pa = kly_get(p->ecs, p->ent, KlyAnimator);
        }
        kui_props_end();
    }
    /* layers: current state, transitions, jump / cross-fade */
    KlyAnimLayerInfo info[8];
    uint32_t nl = KLY_MIN(kly_animator_inspect(p->anim, p->ent, info, 8), 8u);
    for (uint32_t l = 0; l < nl; l++) {
        if (info[l].next_state != KLY_ANIM_NONE)
            kui_text("%s: %s -> %s (%.0f%%)", info[l].name ? info[l].name : "layer", info[l].state_name ? info[l].state_name : "?",
                     info[l].next_state_name ? info[l].next_state_name : "?", (double)(info[l].progress * 100.0f));
        else
            kui_text("%s: %s  t=%.2f", info[l].name ? info[l].name : "layer", info[l].state_name ? info[l].state_name : "?",
                     (double)info[l].time);
        if (!ag || l >= ag->layers.len) continue;
        for (uint32_t s = 0; s < ag->states.len; s++) {
            const KlyAnimState *st = &ag->states.data[s];
            if (st->layer != l) continue;
            igPushID_Int((int)(l * 1000 + s));
            char an2[160];
            if (igSmallButton(st->name ? st->name : "state")) kly_animator_play(p->anim, p->ent, l, st->name, 0.0f);
            snprintf(an2, sizeof an2, "agraph.state.%u.%s", l, st->name ? st->name : "");
            ed_kui_anchor(an2);
            igSameLine(0, 2);
            if (igSmallButton("fade")) kly_animator_cross_fade(p->anim, p->ent, l, st->name, 0.3f, 0.0f);
            snprintf(an2, sizeof an2, "agraph.fade.%u.%s", l, st->name ? st->name : "");
            ed_kui_anchor(an2);
            igSameLine(0, 10);
            igPopID();
        }
        igNewLine();
    }
}
