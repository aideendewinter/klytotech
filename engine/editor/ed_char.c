/* Klytotech editor — the Character panel: the character creator for a
 * selected entity's KlyCharacter.
 *
 * The same metadata the in-game creator reads (kly/character.h) generates
 * the panel: a collapsible section per group, sliders labelled by the
 * geometry they change with both end labels, choices, toggles and colours,
 * gated exactly like the game's (anatomy only on adult bodies; nudity
 * controls only where the project allows nudity: the editor acts as a
 * player who opted in). Edits go through the undo stack as one step per
 * gesture, like the inspector's. Randomize (kly_char_randomize) is one
 * step; "Save as preset" writes the description as a .kchar asset under
 * assets/characters/, and the presets there load back (one step).
 *
 * Preview: the viewport draws every character entity as its real skinned
 * mesh (ed_char_scene_skin): baked through the runtime's path with live
 * shape morphs (the project's cooked base, else $KLY_CHAR_BASE_DIR, else
 * the install's share/klytotech/character), with the bake's skin, eye and hair textures, lit by the
 * engine renderer, in the animation preview's pose when the entity is the
 * one being animated, the hair and leg contact simulated on that pose
 * every editor frame (kly_char_secondary_step), so edits in this panel and
 * the pose show there in the same frame. The Character panel's front view
 * is the same bake and simulation drawn by the viewport's scene renderer
 * as a second view (ed_gpu_panel_scene_texture): the viewport's GPU
 * instance of the character seen from the panel's camera, or an instance
 * of the panel's own while the viewport doesn't draw it; without a device
 * it falls back to a small software view (z-buffered, lit). Under it the
 * Expression preview shows one expression shape at a strength on the
 * preview and the viewport: editor-only state, never an edit or saved. */
#include "ed_anim.h"
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/char_anim.h"
#include "kly/character.h"
#include "kly/ecs.h"
#include "kly/module.h"
#include "kly/editor_undo.h"
#include "kly/fs.h"
#include "kly/job.h"
#include "kly/log.h"
#include "kly/world.h"
#include "character/build/mh_build.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define PREVIEW_W 220
#define PREVIEW_H 360

/* A .kchar asset as KlyCharacterAsset entities without a KlyCharacter of
 * their own show it (the game fills one in from the asset). */
typedef struct EdCharAssetDesc {
    uint64_t guid, gen; /* the asset; the asset generation it was read at (+1) */
    bool ok;
    KlyCharacter ch;
} EdCharAssetDesc;

/* A character entity's viewport bake. */
typedef struct EdCharView {
    KlyEntity e;
    uint64_t hash;
    KlyCharBaker *baker;
    KlyAnimMesh *mesh;
    KlySkeleton *skel;
    KlyMaterialDesc mats[32];
    int8_t mat_texture[32][3];
    uint64_t lod_hide[3]; /* the hair's levels of detail: materials left out at each */
    EdSceneSkinTexture tex[KLY_CHAR_MAX_TEXTURES];
    uint32_t mat_count, tex_count;
    uint64_t gen;          /* of the mesh's GPU instance (a new mesh, or new materials) */
    uint64_t bake_gen;     /* of the bake the mesh, skeleton and hair are of */
    uint64_t baked_frame;  /* the editor frame of the last bake (+1) */
    uint64_t polled_frame; /* the editor frame its refinement was last polled in (+1) */
    double bake_ms, mesh_ms; /* the last update's bake (or landed refinement) and mesh and skeleton */
    bool seen;
    /* secondary motion preview: fixed 1/60 s steps by the editor's real
     * elapsed time (an accumulator), on the pose */
    KlyCharSecondary *sec;
    uint64_t sec_gen, sim_frame;
    double sim_acc;        /* seconds not stepped yet */
    uint64_t sim_steps;    /* steps so far (tests) */
    bool sim_shown;        /* `shown` holds the last step's pose */
    KlyMat4 *shown;
    /* the animation preview's bones by name (its skeleton -> this one's) */
    int32_t *pmap;
    const KlySkeleton *pmap_from, *pmap_to;
    uint32_t pmap_n;
    KlyMat4 *models;       /* the posed (and simulated) bone models of the last step */
    uint32_t model_count;
    uint8_t rest;          /* KlyCharRest of skel and mesh */
    uint8_t mesh_rest;     /* the rest the mesh (and its GPU instance) was made for */
    uint32_t in_place;     /* re-bakes assigned to the existing mesh (statistics, tests) */
    uint32_t creases;      /* weight edits that re-pushed garments in creases (statistics, tests) */
} EdCharView;

struct EdChar {
    KlyCharBase *base;
    KlyVec(EdCharView *) views;
    KlyVec(EdCharAssetDesc) asset_chars; /* .kchar assets entities name (KlyCharacterAsset) */
    bool base_failed;
    KlyCharBaker *baker;
    uint64_t baked_hash, baked_frame;
    uint64_t raster_expr;  /* the Expression preview the software view was drawn with */
    uint8_t *px;
    uint64_t gen;
    char preset_name[64];
    char status[160];
    EdScene pscene;        /* the panel's front view (a second view of the viewport's renderer) */
    /* meshes and skeletons replaced this frame: scenes built earlier in the
     * frame still draw them, so they go at the next frame's start */
    KlyVec(KlyAnimMesh *) old_meshes;
    KlyVec(KlySkeleton *) old_skels;
    uint64_t rand_count;
    bool started, finished, changed;
    KlyJobSystem *jobs;    /* the bakes' workers (slider drags re-bake on the UI thread) */
    /* a .kchar asset open in the panel: a zoneless entity holds it */
    KlyEntity doc;
    uint64_t doc_guid, doc_saved;  /* the asset; the hash of its text on disk */
    char doc_path[700], doc_rel[256];
    char new_name[64];
    KlyCharLibrary *lib;   /* installed parts and wear (loaded with the panel) */
    /* the Expression preview: editor-only (never saved in the .kchar), an
     * expression shape (-1 none) at a strength on the panel's character */
    KlyEntity expr_entity;
    int32_t expr;
    float expr_strength;
};

static void retired_free(EdChar *c);
const KlyCharBake *ed_char_view_bake(const KlyEditor *ed, KlyEntity e, bool *pending, double *bake_ms, double *mesh_ms);

void ed_char_free(KlyEditor *ed) {
    EdChar *c = ed->chr;
    if (!c) return;
    kly_vec_foreach(EdCharView *, vp, &c->views) {
        kly_char_baker_destroy((*vp)->baker);
        kly_anim_mesh_destroy((*vp)->mesh);
        kly_skeleton_destroy((*vp)->skel);
        kly_char_secondary_destroy((*vp)->sec);
        kly_free((*vp)->models);
        kly_free((*vp)->shown);
        kly_free((*vp)->pmap);
        kly_free(*vp);
    }
    kly_vec_free(&c->views);
    kly_vec_foreach(EdCharAssetDesc, a, &c->asset_chars) kly_char_fini(&a->ch);
    kly_vec_free(&c->asset_chars);
    kly_vec_free(&c->pscene.zones);
    kly_vec_free(&c->pscene.skins);
    kly_vec_free(&c->pscene.skin_matrices);
    kly_vec_free(&c->pscene.skin_weights);
    kly_vec_free(&c->pscene.boxes);
    kly_vec_free(&c->pscene.meshes);
    retired_free(c);
    kly_vec_free(&c->old_meshes);
    kly_vec_free(&c->old_skels);
    kly_char_baker_destroy(c->baker);
    kly_jobs_destroy(c->jobs);
    kly_char_base_free(c->base);
    kly_char_library_close(c->lib);
    kly_free(c->px);
    kly_free(c);
    ed->chr = NULL;
}

static EdChar *state_of(KlyEditor *ed) {
    if (!ed->chr) {
        ed->chr = KLY_NEW(EdChar);
        ed->chr->expr = -1;
        ed->chr->expr_strength = 1.0f;
    }
    return ed->chr;
}

/* The Expression preview's weight on entity e's bake b: sets the chosen
 * expression's morph in weights (b->morph_count entries) when e is the
 * entity it was chosen for. */
static void expr_preview(const EdChar *c, KlyEntity e, const KlyCharBake *b, float *weights) {
    if (!c || c->expr < 0 || !e || e != c->expr_entity || !b) return;
    int32_t m = kly_char_bake_find_morph(b, kly_char_expression_name((uint32_t)c->expr));
    if (m >= 0 && (uint32_t)m < b->morph_count) weights[m] = c->expr_strength;
}

bool ed_char_set_expression_preview(KlyEditor *ed, KlyEntity e, const char *name, float strength) {
    EdChar *c = state_of(ed);
    int32_t i = name && name[0] ? kly_char_expression_find(name) : -1;
    if (name && name[0] && i < 0) return false;
    c->expr = i;
    c->expr_entity = i >= 0 ? e : 0;
    c->expr_strength = fminf(fmaxf(strength, 0.0f), 1.0f);
    return true;
}

float ed_char_preview_morph_weight(const KlyEditor *ed, KlyEntity e, const char *morph) {
    const KlyCharBake *b = ed_char_view_bake(ed, e, NULL, NULL, NULL);
    if (!b && ed->chr && ed->chr->baker) b = kly_char_baker_result(ed->chr->baker);
    int32_t m = b ? kly_char_bake_find_morph(b, morph) : -1;
    if (m < 0) return NAN;
    float *w = kly_alloc(sizeof(float) * b->morph_count);
    kly_char_bake_morph_weights(b, w);
    expr_preview(ed->chr, e, b, w);
    float r = w[m];
    kly_free(w);
    return r;
}

static KlyCharBaker *new_baker(EdChar *c) {
    if (!c->jobs) c->jobs = kly_jobs_create(&(KlyJobSystemDesc){ .name = "editor-char-bake" });
    KlyCharBaker *bk = kly_char_baker_create(c->base);
    kly_char_baker_set_jobs(bk, c->jobs);
    if (c->lib) kly_char_baker_set_library(bk, c->lib);
    return bk;
}

static KlyCharGates gates_of(const KlyEditor *ed) {
    KlyCharGates g = kly_char_gates_default();
    KlyProjectContent pc = ed->project ? kly_project_content(ed->project) : (KlyProjectContent){ 0 };
    g.project_nudity = pc.nudity;
    g.player_nudity = pc.nudity; /* the designer sees what an opted-in player would */
    g.young_ages = pc.young_ages;
    g.cover = pc.underwear ? KLY_CHAR_COVER_UNDERWEAR : KLY_CHAR_COVER_SMOOTH; /* as the runtime bakes it */
    return g;
}

/* ---- the base and the preview ---- */

static KlyCharBase *load_base(KlyEditor *ed, EdChar *c) {
    if (c->base || c->base_failed) return c->base;
    char dir[1024], installed[700], path[1200];
    const char *inst = kly_module_install_path("share/klytotech/character", true, installed, sizeof installed) ? installed : NULL;
    if (kly_char_base_find(ed->root, inst, dir, sizeof dir)) {
        snprintf(path, sizeof path, "%s/%s", dir, kly_char_base_file_names[0]);
        c->base = kly_char_base_read(path);
    }
    if (c->base) {
        /* the editor shows every body the project allows: the extra files too */
        for (int i = 1; i < 3; ++i) {
            snprintf(path, sizeof path, "%s/%s", dir, kly_char_base_file_names[i]);
            size_t n = 0;
            char *d = kly_fs_read(path, &n);
            if (d) (void)(i == 1 ? kly_char_base_load_anatomy(c->base, d, n) : kly_char_base_load_young(c->base, d, n));
            kly_free(d);
        }
    } else {
        kly_log_error("editor: no character base (.klyto/cooked/character, $KLY_CHAR_BASE_DIR or the install's "
                      "share/klytotech/character); run klyto-charbase");
    }
    c->base_failed = c->base == NULL;
    return c->base;
}

static uint8_t to8(float v) { return (uint8_t)lroundf(fminf(fmaxf(v, 0.0f), 1.0f) * 255.0f); }
static float srgb_of(float l) { return l <= 0.0031308f ? l * 12.92f : 1.055f * powf(l, 1.0f / 2.4f) - 0.055f; }

/* A front view of the bake: orthographic, z-buffered, lit from the front
 * left; colours from the materials (and textures at the vertices). */
static void raster(EdChar *c, const KlyCharBake *b, KlyEntity e) {
    if (!c->px) c->px = kly_alloc(PREVIEW_W * PREVIEW_H * 4);
    float *zb = kly_alloc(sizeof(float) * PREVIEW_W * PREVIEW_H);
    for (uint32_t i = 0; i < PREVIEW_W * PREVIEW_H; ++i) {
        zb[i] = -1e30f;
        uint32_t y = i / PREVIEW_W;
        float t = (float)y / PREVIEW_H;
        c->px[i * 4 + 0] = (uint8_t)(34 + 14 * t), c->px[i * 4 + 1] = (uint8_t)(38 + 14 * t), c->px[i * 4 + 2] = (uint8_t)(48 + 16 * t);
        c->px[i * 4 + 3] = 255;
    }
    uint32_t nv = b->vertex_count;
    KlyVec3 *p = kly_alloc(sizeof(KlyVec3) * nv), *col = kly_alloc(sizeof(KlyVec3) * nv);
    float *mw = NULL;
    if (c->expr >= 0 && b->morph_count) { /* the Expression preview */
        mw = kly_alloc(sizeof(float) * b->morph_count);
        kly_char_bake_morph_weights(b, mw);
        expr_preview(c, e, b, mw);
    }
    kly_char_bake_apply_morphs(b, mw, p);
    kly_free(mw);
    for (uint32_t s = 0; s < b->submesh_count; ++s) {
        const KlyCharMaterial *m = &b->materials[b->submeshes[s].material];
        for (uint32_t k = b->submeshes[s].first_index; k < b->submeshes[s].first_index + b->submeshes[s].index_count; ++k) {
            uint32_t v = b->indices[k];
            KlyVec3 cc = kly_v3(srgb_of(m->desc.base_color.x), srgb_of(m->desc.base_color.y), srgb_of(m->desc.base_color.z));
            if (m->texture >= 0 && (uint32_t)m->texture < b->texture_count && !(m->desc.flags & KLY_RENDER_MATERIAL_ALPHA_MASK)) {
                const KlyCharTexture *t = &b->textures[m->texture];
                uint32_t x = (uint32_t)fminf(fmaxf(b->uvs[v].x, 0) * (float)t->width, (float)t->width - 1);
                uint32_t y = (uint32_t)fminf(fmaxf(b->uvs[v].y, 0) * (float)t->height, (float)t->height - 1);
                const uint8_t *px = &t->pixels[((size_t)y * t->width + x) * 4];
                cc = kly_v3(px[0] / 255.0f, px[1] / 255.0f, px[2] / 255.0f);
            }
            col[v] = cc;
        }
    }
    float h = b->bounds.max.y - b->bounds.min.y, w = b->bounds.max.x - b->bounds.min.x;
    float scale = fminf((PREVIEW_H - 16) / fmaxf(h, 0.1f), (PREVIEW_W - 16) / fmaxf(w, 0.1f));
    float cx = 0.5f * (b->bounds.min.x + b->bounds.max.x);
    KlyVec3 light = kly_v3_norm(kly_v3(-0.4f, 0.5f, 0.75f));
    uint32_t sub = 0;
    for (uint32_t i = 0; i + 2 < b->index_count; i += 3) {
        while (sub + 1 < b->submesh_count && i >= b->submeshes[sub].first_index + b->submeshes[sub].index_count) sub++;
        /* alpha-tested materials (hair cards): the texture's alpha per pixel */
        const KlyCharMaterial *mat = b->submesh_count ? &b->materials[b->submeshes[sub].material] : NULL;
        const KlyCharTexture *mask = mat && (mat->desc.flags & KLY_RENDER_MATERIAL_ALPHA_MASK) && mat->texture >= 0 &&
                                             (uint32_t)mat->texture < b->texture_count
                                         ? &b->textures[mat->texture]
                                         : NULL;
        uint32_t ia = b->indices[i], ib = b->indices[i + 1], ic = b->indices[i + 2];
        KlyVec3 A = p[ia], B = p[ib], C = p[ic];
        KlyVec3 n = kly_v3_cross(kly_v3_sub(B, A), kly_v3_sub(C, A));
        if (n.z <= 0 && !mask) continue; /* back-facing (the view looks down -Z at the front); cards are two-sided */
        if (n.z <= 0) n = kly_v3_neg(n);
        n = kly_v3_norm(n);
        float lit = 0.35f + 0.65f * fmaxf(kly_v3_dot(n, light), 0.0f);
        float sx[3], sy[3];
        KlyVec3 v3[3] = { A, B, C };
        for (int k = 0; k < 3; ++k) {
            sx[k] = PREVIEW_W * 0.5f + (v3[k].x - cx) * scale;
            sy[k] = PREVIEW_H - 8 - (v3[k].y - b->bounds.min.y) * scale;
        }
        float area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]);
        if (fabsf(area) < 1e-8f) continue;
        int x0 = (int)fmaxf(floorf(fminf(sx[0], fminf(sx[1], sx[2]))), 0), x1 = (int)fminf(ceilf(fmaxf(sx[0], fmaxf(sx[1], sx[2]))), PREVIEW_W - 1);
        int y0 = (int)fmaxf(floorf(fminf(sy[0], fminf(sy[1], sy[2]))), 0), y1 = (int)fminf(ceilf(fmaxf(sy[0], fmaxf(sy[1], sy[2]))), PREVIEW_H - 1);
        KlyVec3 ca = col[ia], cb = col[ib], cc2 = col[ic];
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                float px = (float)x + 0.5f, py = (float)y + 0.5f;
                float w0 = ((sx[1] - px) * (sy[2] - py) - (sx[2] - px) * (sy[1] - py)) / area;
                float w1 = ((sx[2] - px) * (sy[0] - py) - (sx[0] - px) * (sy[2] - py)) / area;
                float w2 = 1.0f - w0 - w1;
                if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                float z = w0 * A.z + w1 * B.z + w2 * C.z;
                uint32_t at = (uint32_t)y * PREVIEW_W + (uint32_t)x;
                if (z <= zb[at]) continue;
                float shade = 1.0f;
                if (mask) {
                    float u = w0 * b->uvs[ia].x + w1 * b->uvs[ib].x + w2 * b->uvs[ic].x;
                    float vv = w0 * b->uvs[ia].y + w1 * b->uvs[ib].y + w2 * b->uvs[ic].y;
                    uint32_t tx = (uint32_t)fminf(fmaxf(u, 0) * (float)mask->width, (float)mask->width - 1);
                    uint32_t ty = (uint32_t)fminf(fmaxf(vv, 0) * (float)mask->height, (float)mask->height - 1);
                    const uint8_t *tp = &mask->pixels[((size_t)ty * mask->width + tx) * 4];
                    float cut = mat->desc.alpha_cutoff > 0 ? mat->desc.alpha_cutoff : 0.5f;
                    if ((float)tp[3] / 255.0f < cut) continue;
                    shade = (float)tp[0] / 255.0f;
                }
                zb[at] = z;
                uint8_t *o = &c->px[at * 4];
                o[0] = to8((w0 * ca.x + w1 * cb.x + w2 * cc2.x) * lit * shade);
                o[1] = to8((w0 * ca.y + w1 * cb.y + w2 * cc2.y) * lit * shade);
                o[2] = to8((w0 * ca.z + w1 * cb.z + w2 * cc2.z) * lit * shade);
            }
    }
    kly_free(p);
    kly_free(col);
    kly_free(zb);
    c->gen++;
}

static void update_preview(KlyEditor *ed, EdChar *c, KlyEntity e, const KlyCharacter *ch) {
    KlyCharGates g = gates_of(ed);
    uint64_t h = kly_hash_combine(kly_char_hash(ch), kly_hash_bytes(&g, sizeof g, 1));
    float ex[2] = { (float)(e == c->expr_entity ? c->expr : -1), c->expr_strength };
    uint64_t hx = kly_hash_bytes(ex, sizeof ex, 3);
    if (h == c->baked_hash && hx != c->raster_expr) { /* only the Expression preview changed */
        const KlyCharBake *b = c->baker ? kly_char_baker_result(c->baker) : NULL;
        if (b) raster(c, b, e);
    }
    c->raster_expr = hx;
    if (h == c->baked_hash) {
        /* an unchanged frame after an interactive bake: its refinement, in
         * the background */
        if (c->baker && c->baked_frame != ed->frame_index + 1 && kly_char_baker_refine(c->baker, false)) {
            const KlyCharBake *b = kly_char_baker_result(c->baker);
            if (b) raster(c, b, e);
        }
        return;
    }
    if (!load_base(ed, c)) return;
    if (!c->baker) c->baker = new_baker(c);
    KlyCharacter tmp;
    kly_char_init(&tmp);
    kly_char_copy(&tmp, ch);
    tmp.live_morphs = true; /* slider drags only move weights */
    KlyCharBakeOptions o = { .gates = g, .texture_size = 256, .interactive = true };
    kly_char_baker_update(c->baker, &tmp, &o);
    kly_char_fini(&tmp);
    const KlyCharBake *b = kly_char_baker_result(c->baker);
    if (b) raster(c, b, e);
    c->baked_hash = h;
    c->baked_frame = ed->frame_index + 1;
}

/* ---- the viewport ---- */

static void view_free(EdCharView *v) {
    kly_char_baker_destroy(v->baker);
    kly_anim_mesh_destroy(v->mesh);
    kly_skeleton_destroy(v->skel);
    kly_char_secondary_destroy(v->sec);
    kly_free(v->models);
    kly_free(v->shown);
    kly_free(v->pmap);
    kly_free(v);
}

static void retired_free(EdChar *c) {
    kly_vec_foreach(KlyAnimMesh *, m, &c->old_meshes) kly_anim_mesh_destroy(*m);
    kly_vec_foreach(KlySkeleton *, k, &c->old_skels) kly_skeleton_destroy(*k);
    kly_vec_clear(&c->old_meshes);
    kly_vec_clear(&c->old_skels);
}

void ed_char_scene_begin(KlyEditor *ed) {
    EdChar *c = ed->chr;
    if (!c) return;
    retired_free(c);
    uint32_t n = 0;
    for (uint32_t i = 0; i < c->views.len; ++i) {
        EdCharView *v = c->views.data[i];
        if (v->seen && kly_entity_alive(ed->ecs, v->e)) {
            v->seen = false;
            c->views.data[n++] = v;
        } else {
            view_free(v);
        }
    }
    c->views.len = n;
}

/* The description of a .kchar asset (NULL: not one, or unreadable), read
 * again when the assets change. */
static const KlyCharacter *asset_char(KlyEditor *ed, EdChar *c, uint64_t guid) {
    EdCharAssetDesc *a = NULL;
    kly_vec_foreach(EdCharAssetDesc, it, &c->asset_chars) if (it->guid == guid) a = it;
    if (!a) {
        kly_vec_push(&c->asset_chars, ((EdCharAssetDesc){ .guid = guid }));
        a = &c->asset_chars.data[c->asset_chars.len - 1];
        kly_char_init(&a->ch);
    }
    uint64_t gen = ed_asset_generation(ed) + 1;
    if (a->gen != gen) {
        a->gen = gen;
        a->ok = false;
        KlyAssetDb *db = ed->project ? kly_editor_assets(ed) : NULL;
        KlyAssetInfo info;
        if (db && kly_assets_info(db, guid, &info) && kly_str_eq_c(kly_path_extension(kly_str(info.path)), "kchar")) {
            char path[700];
            snprintf(path, sizeof path, "%s/assets/%s", ed->root, info.path);
            KlyCharGates g = gates_of(ed);
            kly_char_fini(&a->ch);
            kly_char_init(&a->ch);
            a->ok = kly_char_load(&a->ch, path, &g, NULL);
        }
    }
    return a->ok ? &a->ch : NULL;
}

/* The entity's viewport bake, updated to its description (NULL: no
 * character or no base): its KlyCharacter, else the .kchar its
 * KlyCharacterAsset names (what the game gives it). */
static EdCharView *view_update(KlyEditor *ed, KlyEntity e) {
    const KlyCharacter *ch = kly_get(ed->ecs, e, KlyCharacter);
    const KlyCharacterAsset *ca = ch ? NULL : kly_get(ed->ecs, e, KlyCharacterAsset);
    if (!ch && !(ca && ca->asset)) return NULL;
    EdChar *c = state_of(ed);
    if (!ch && !(ch = asset_char(ed, c, ca->asset))) return NULL;
    if (!load_base(ed, c)) return NULL;
    EdCharView *v = NULL;
    kly_vec_foreach(EdCharView *, vp, &c->views) if ((*vp)->e == e) v = *vp;
    if (!v) {
        v = KLY_NEW(EdCharView);
        v->e = e;
        v->baker = new_baker(c);
        kly_vec_push(&c->views, v);
    }
    v->seen = true;
    KlyCharGates g = gates_of(ed);
    uint64_t h = kly_hash_combine(kly_char_hash(ch), kly_hash_bytes(&g, sizeof g, 2));
    uint32_t refined = 0;
    /* a frame that changes nothing after an interactive bake (a slider let
     * go or held still) refines it in the background; it lands a few
     * frames later (the next edit drops it) */
    uint64_t t0 = kly_time_ns(); // determinism: editor statistics only
    /* (polled once per frame: the scenes of a frame all see one mesh) */
    if (h == v->hash && v->mesh && v->baked_frame != ed->frame_index + 1 && v->polled_frame != ed->frame_index + 1) {
        v->polled_frame = ed->frame_index + 1;
        refined = kly_char_baker_refine(v->baker, false);
    }
    if (h != v->hash || !v->mesh || refined) {
        uint32_t dirty = refined;
        if (!refined) {
            KlyCharacter tmp;
            kly_char_init(&tmp);
            kly_char_copy(&tmp, ch);
            tmp.live_morphs = true; /* slider drags only move weights */
            /* interactive: a skeletal slider's drag re-bakes every frame */
            KlyCharBakeOptions o = { .gates = g, .texture_size = 512, .interactive = true };
            dirty = kly_char_baker_update(v->baker, &tmp, &o);
            kly_char_fini(&tmp);
            v->baked_frame = ed->frame_index + 1;
        }
        const KlyCharBake *b = kly_char_baker_result(v->baker);
        if (!b) return NULL;
        uint64_t t1 = kly_time_ns(); // determinism: editor statistics only
        v->bake_ms = (double)(t1 - t0) / 1e6, v->mesh_ms = 0;
        KlyCharRest rest = ch->aligned_rest ? KLY_CHAR_REST_BONE_ALIGNED : KLY_CHAR_REST_IDENTITY;
        v->rest = (uint8_t)rest;
        const uint32_t weights_only = KLY_CHAR_DIRTY_MORPH_WEIGHTS | KLY_CHAR_DIRTY_CREASES;
        /* a weight edit: the garments in creases where a re-bake puts them
         * (the mesh's rest positions in place) */
        if (v->mesh && !(dirty & ~weights_only) && (dirty & KLY_CHAR_DIRTY_CREASES) && kly_char_bake_apply_creases(b, v->mesh))
            v->creases++;
        if (!v->mesh || (dirty & ~weights_only) || h != v->hash) {
            if (!v->mesh || (dirty & ~weights_only)) {
                /* the same topology (a slider, a landed refinement): the mesh
                 * is re-baked in place and its GPU instance uploads only what
                 * changed; else a new mesh (and instance) */
                KlyAnimMesh *nm = kly_char_bake_anim_mesh_lod(b, "character", kly_hash_u64(e), rest);
                bool rebuilt = (dirty & (KLY_CHAR_DIRTY_MATERIALS | KLY_CHAR_DIRTY_TEXTURES)) || v->rest != v->mesh_rest;
                if (nm && v->mesh && !rebuilt && kly_anim_mesh_assign(v->mesh, nm) != UINT32_MAX) {
                    nm = NULL;
                    v->in_place++;
                } else if (nm) {
                    if (v->mesh) kly_vec_push(&c->old_meshes, v->mesh);
                    v->mesh = nm;
                    v->mesh_rest = v->rest;
                    v->gen++;
                }
                if (!v->skel || (dirty & KLY_CHAR_DIRTY_SKELETON) || rebuilt) {
                    if (v->skel) kly_vec_push(&c->old_skels, v->skel);
                    v->skel = kly_char_bake_skeleton_ex(b, rest);
                }
                v->bake_gen++;
                v->mesh_ms = (double)(kly_time_ns() - t1) / 1e6; // determinism: editor statistics only
            }
            v->mat_count = b->material_count < 32 ? b->material_count : 32;
            for (uint32_t m = 0; m < v->mat_count; ++m) {
                v->mats[m] = b->materials[m].desc;
                const KlyCharMaterial *cm = &b->materials[m];
                int32_t t3[3] = { cm->texture, cm->normal_texture, cm->orm_texture };
                for (int k = 0; k < 3; ++k) v->mat_texture[m][k] = (int8_t)(t3[k] < KLY_CHAR_MAX_TEXTURES ? t3[k] : -1);
            }
            /* the hair's levels of detail (kly_char_bake_anim_mesh_lod):
             * each its material's, drawn as the runtime does */
            uint32_t base_mats = v->mat_count;
            for (uint32_t i = 0; i < b->lod_submesh_count && v->mat_count < 32; ++i) {
                uint32_t src = b->lod_submeshes[i].submesh.material;
                if (src >= base_mats) continue;
                v->mats[v->mat_count] = v->mats[src];
                memcpy(v->mat_texture[v->mat_count], v->mat_texture[src], sizeof v->mat_texture[0]);
                v->mat_count++;
            }
            for (uint32_t l = 0; l < 3; ++l) v->lod_hide[l] = v->mat_count == base_mats + b->lod_submesh_count ? kly_char_bake_lod_hidden(b, l) : 0;
            /* the baked textures (skin, eyes, hair), uploaded with the instance */
            v->tex_count = b->texture_count < KLY_CHAR_MAX_TEXTURES ? b->texture_count : KLY_CHAR_MAX_TEXTURES;
            for (uint32_t t = 0; t < v->tex_count; ++t) {
                const KlyCharTexture *tx = &b->textures[t];
                v->tex[t] = (EdSceneSkinTexture){ kly_hash_combine(kly_hash_combine(kly_hash_u64(e), tx->hash), t) | 1u, tx->pixels,
                                                  tx->width, tx->height, tx->mip_count, tx->linear };
            }
        }
        v->hash = h;
    }
    const KlyCharBake *b = kly_char_baker_result(v->baker);
    if (!v->mesh || !v->skel || !b) return NULL;
    return v;
}
/* The entity's viewport bake, whether its refinement is still to land and
 * what the last re-bake took (the bake or the landed refinement, then the
 * mesh and skeleton; tests and statistics). */
const KlyCharBake *ed_char_view_bake(const KlyEditor *ed, KlyEntity e, bool *pending, double *bake_ms, double *mesh_ms) {
    if (!ed->chr) return NULL;
    kly_vec_foreach(EdCharView *, vp, &ed->chr->views) if ((*vp)->e == e) {
        if (pending) *pending = kly_char_baker_pending((*vp)->baker);
        if (bake_ms) *bake_ms = (*vp)->bake_ms;
        if (mesh_ms) *mesh_ms = (*vp)->mesh_ms;
        return kly_char_baker_result((*vp)->baker);
    }
    return NULL;
}

/* The view's simulation steps so far and re-bakes assigned in place (tests). */
uint64_t ed_char_view_stats(const KlyEditor *ed, KlyEntity e, uint32_t *in_place);
uint64_t ed_char_view_stats(const KlyEditor *ed, KlyEntity e, uint32_t *in_place) {
    if (!ed->chr) return 0;
    kly_vec_foreach(EdCharView *, vp, &ed->chr->views) if ((*vp)->e == e) {
        if (in_place) *in_place = (*vp)->in_place;
        return (*vp)->sim_steps;
    }
    return 0;
}

/* The pose of a view this frame: the animation preview's when it poses
 * this entity (mapped by bone name: the preview's skeleton may be an older
 * bake's, with other strand joints; bones it lacks follow their parent at
 * rest), else the rest; then the hair and the legs simulated on it, in
 * the entity's world, by the editor's real elapsed time in fixed 1/60 s
 * steps (each step the same whatever the frame rate; a frame between two
 * steps shows the last one's pose; after a hitch at most a few steps run,
 * the rest is dropped). */
#define ED_CHAR_SIM_STEP (1.0 / 60.0)
#define ED_CHAR_SIM_MAX_STEPS 4u
static const KlyMat4 *view_pose(KlyEditor *ed, EdCharView *v, KlyMat4 object) {
    const KlyCharBake *b = kly_char_baker_result(v->baker);
    uint32_t bc = kly_skeleton_bone_count(v->skel);
    if (v->model_count != bc) {
        kly_free(v->models);
        kly_free(v->shown);
        v->models = kly_alloc(sizeof(KlyMat4) * (bc ? bc : 1));
        v->shown = kly_alloc(sizeof(KlyMat4) * (bc ? bc : 1));
        v->model_count = bc;
        v->sim_frame = 0;
        v->sim_shown = false;
    }
    if (v->sim_frame && v->sim_frame == ed->frame_index + 1) return v->models;
    EdAnimPreview *p = ed->anim ? ed_anim_preview(ed->anim) : NULL;
    bool posed = p && p->valid && p->entity == v->e && p->models && p->skel;
    if (posed && (v->pmap_from != p->skel || v->pmap_to != v->skel || v->pmap_n != bc)) {
        kly_free(v->pmap);
        v->pmap = kly_alloc(sizeof(int32_t) * (bc ? bc : 1));
        for (uint32_t i = 0; i < bc; ++i) {
            int32_t j = kly_skeleton_find(p->skel, kly_skeleton_bone(v->skel, i)->name);
            v->pmap[i] = j >= 0 && (uint32_t)j < p->bone_count ? j : -1;
        }
        v->pmap_from = p->skel, v->pmap_to = v->skel, v->pmap_n = bc;
    }
    for (uint32_t i = 0; i < bc; ++i) {
        const KlyBone *bone = kly_skeleton_bone(v->skel, i);
        if (!posed) v->models[i] = bone->rest_model;
        else if (v->pmap[i] >= 0) v->models[i] = p->models[v->pmap[i]];
        else if (bone->parent >= 0) /* not in the preview's skeleton: at rest on its parent */
            v->models[i] = kly_mat4_mul(v->models[bone->parent],
                                        kly_mat4_mul(kly_skeleton_bone(v->skel, (uint32_t)bone->parent)->rest_model_inverse, bone->rest_model));
        else v->models[i] = bone->rest_model;
    }
    if (v->sec_gen != v->bake_gen || !v->sec) {
        KlyCharSecondary *old = v->sec;
        v->sec = kly_char_secondary_create(b, (KlyCharRest)v->rest, NULL);
        if (v->sec && old) kly_char_secondary_take_state(v->sec, old);
        kly_char_secondary_destroy(old);
        v->sec_gen = v->bake_gen;
        v->sim_shown = false; /* a new bake shows at once */
    }
    if (v->sec && b && b->morph_count) { /* live shapes move the hair's rest and the colliders */
        float *w = kly_alloc(sizeof(float) * b->morph_count);
        kly_char_bake_morph_weights(b, w);
        kly_char_secondary_set_morph_weights(v->sec, w, b->morph_count);
        kly_free(w);
    }
    if (v->sec) {
        v->sim_acc += ed->frame_dt > 0 ? (double)ed->frame_dt : ED_CHAR_SIM_STEP;
        uint32_t steps = (uint32_t)(v->sim_acc / ED_CHAR_SIM_STEP + 1e-6);
        v->sim_acc -= steps * ED_CHAR_SIM_STEP;
        if (v->sim_acc < 0) v->sim_acc = 0;
        if (steps > ED_CHAR_SIM_MAX_STEPS) steps = ED_CHAR_SIM_MAX_STEPS, v->sim_acc = 0;
        if (!v->sim_shown && !steps) steps = 1; /* nothing shown yet */
        if (steps) {
            memcpy(v->shown, v->models, sizeof(KlyMat4) * bc); /* the pose, for each step */
            for (uint32_t k = 0; k < steps; ++k) {
                if (k) memcpy(v->models, v->shown, sizeof(KlyMat4) * bc);
                kly_char_secondary_step(v->sec, v->models, bc, object, (float)ED_CHAR_SIM_STEP);
            }
            v->sim_steps += steps;
            v->sim_shown = true;
            memcpy(v->shown, v->models, sizeof(KlyMat4) * bc);
        } else {
            memcpy(v->models, v->shown, sizeof(KlyMat4) * bc);
        }
    }
    v->sim_frame = ed->frame_index + 1;
    return v->models;
}

/* One skinned instance of a view into a scene. */
static void push_skin(KlyEditor *ed, EdScene *s, EdCharView *v, uint64_t key, KlyMat4 object, uint32_t zone, bool selected) {
    const KlyCharBake *b = kly_char_baker_result(v->baker);
    uint32_t jc = kly_anim_mesh_joint_count(v->mesh), mc = kly_anim_mesh_morph_count(v->mesh);
    uint32_t bc = kly_skeleton_bone_count(v->skel);
    EdSceneSkin sk = { .key = key, .mesh = v->mesh, .mesh_gen = v->gen, .first_matrix = s->skin_matrices.len,
                       .joint_count = jc, .zone = zone, .selected = selected, .mats = v->mats, .mat_count = v->mat_count,
                       .textures = v->tex, .texture_count = v->tex_count, .mat_texture = v->mat_texture, .object = object,
                       .lod_hide = { v->lod_hide[0], v->lod_hide[1], v->lod_hide[2] }, .lod_size = 0.25f,
                       .lod_screen = { 0.05f, 0.02f } };
    uint32_t jb[KLY_CHAR_JOINT_MAX];
    KlyMat4 inv[KLY_CHAR_JOINT_MAX];
    for (uint32_t i = 0; i < bc && i < KLY_CHAR_JOINT_MAX; ++i) inv[i] = kly_skeleton_bone(v->skel, i)->rest_model_inverse;
    const KlyMat4 *models = view_pose(ed, v, object);
    kly_anim_mesh_bind_joints(v->mesh, v->skel, jb);
    for (uint32_t j = 0; j < jc; j++) kly_vec_push(&s->skin_matrices, kly_mat4_identity());
    kly_anim_palette(v->mesh, jb, models, inv, object, &s->skin_matrices.data[sk.first_matrix]);
    /* the live shape weights (expressions at 0, but the panel's Expression
     * preview on its character) */
    sk.first_weight = s->skin_weights.len;
    sk.morph_count = mc;
    for (uint32_t m = 0; m < mc; ++m) kly_vec_push(&s->skin_weights, 0.0f);
    kly_char_bake_morph_weights(b, &s->skin_weights.data[sk.first_weight]);
    if (mc == b->morph_count) expr_preview(ed->chr, v->e, b, &s->skin_weights.data[sk.first_weight]);
    /* the pose correctives the secondary motion drives (as the runtime does) */
    if (v->sec) {
        float pw[KLY_CHAR_LEGS_PRESS_COUNT + KLY_CHAR_JOINT_BEND_COUNT];
        kly_char_secondary_press_weights(v->sec, pw, KLY_CHAR_LEGS_PRESS_COUNT);
        kly_char_secondary_bend_weights(v->sec, pw + KLY_CHAR_LEGS_PRESS_COUNT, KLY_CHAR_JOINT_BEND_COUNT);
        for (uint32_t r = 0; r < KLY_CHAR_LEGS_PRESS_COUNT + KLY_CHAR_JOINT_BEND_COUNT; ++r) {
            const char *name = r < KLY_CHAR_LEGS_PRESS_COUNT ? kly_char_legs_press_name(r) : kly_char_joint_bend_name(r - KLY_CHAR_LEGS_PRESS_COUNT);
            int32_t m = kly_char_bake_find_morph(b, name);
            if (m >= 0 && (uint32_t)m < mc) s->skin_weights.data[sk.first_weight + (uint32_t)m] = pw[r];
        }
    }
    sk.dual_quaternion = true;
    kly_vec_push(&s->skins, sk);
}

bool ed_char_scene_skin(KlyEditor *ed, KlyEntity e, KlyMat4 object, uint32_t zone, bool selected, KlyAabb *bounds) {
    EdCharView *v = view_update(ed, e);
    if (!v) return false;
    push_skin(ed, &ed->scene, v, kly_hash_combine(e, 0xc4a7), object, zone, selected);
    if (bounds) *bounds = kly_anim_mesh_rest_bounds(v->mesh);
    return true;
}

const EdScene *ed_char_panel_scene(const KlyEditor *ed) {
    return ed->chr && ed->chr->pscene.skins.len ? &ed->chr->pscene : NULL;
}

const KlyMat4 *ed_char_view_models(const KlyEditor *ed, KlyEntity e, uint32_t *count) {
    if (!ed->chr) return NULL;
    kly_vec_foreach(EdCharView *, vp, &ed->chr->views) if ((*vp)->e == e && (*vp)->models) {
        *count = (*vp)->model_count;
        return (*vp)->models;
    }
    return NULL;
}

/* The panel's front view: the entity's bake, simulated, alone in a scene of
 * its own, framed from the front (the character faces -Z). 0 without a GPU. */
static uint64_t panel_scene(KlyEditor *ed, EdChar *c, KlyEntity e) {
    if (!ed->gpu) return 0;
    EdCharView *v = view_update(ed, e);
    if (!v) return 0;
    EdScene *s = &c->pscene;
    kly_vec_clear(&s->zones);
    kly_vec_clear(&s->boxes);
    kly_vec_clear(&s->meshes);
    kly_vec_clear(&s->skins);
    kly_vec_clear(&s->skin_matrices);
    kly_vec_clear(&s->skin_weights);
    KlyAabb bb = kly_anim_mesh_rest_bounds(v->mesh);
    KlyVec3 ctr = kly_v3_scale(kly_v3_add(bb.min, bb.max), 0.5f);
    float h = fmaxf(bb.max.y - bb.min.y, 0.2f);
    float fov = 0.5f, aspect = (float)PREVIEW_W / (float)PREVIEW_H;
    float dist = 0.62f * h / tanf(0.5f * fov) + 0.3f;
    KlyVec3 eye = kly_v3(ctr.x, ctr.y + 0.05f * h, ctr.z - dist);
    kly_vec_push(&s->zones, ((EdSceneZone){ .key = 0x70616e656cull, .core = bb }));
    s->view = kly_mat4_look_at(eye, ctr, kly_v3(0, 1, 0));
    s->proj = kly_mat4_perspective(fov, aspect, 0.05f, 50.0f);
    s->cam_pos = eye;
    s->width = PREVIEW_W, s->height = PREVIEW_H;
    s->clear = ed->scene.clear ? ed->scene.clear : 0x2a2f38ffu;
    s->accent = 0;
    s->terrain = NULL;
    /* the viewport's instance of the character when it draws one this
     * frame (seen from this camera in the entity's space), else this
     * scene's own skin */
    s->share_key = kly_hash_combine(e, 0xc4a7);
    s->share_eye = eye, s->share_target = ctr, s->share_up = kly_v3(0, 1, 0);
    push_skin(ed, s, v, kly_hash_combine(e, 0x70616e), kly_mat4_identity(), 0, false);
    return ed_gpu_panel_scene_texture(ed->gpu, s);
}

/* The parts and wear library: the project's own items (compiled from its
 * assets by ed_charsrc.c), then its cooked files, then the generated ones
 * (KLY_CHAR_BASE_DIR or the editor install's share). */
static KlyCharLibrary *open_library(KlyEditor *ed) {
    char project[760], cooked[700], installed[700];
    snprintf(cooked, sizeof cooked, "%s/.klyto/cooked/character", ed->root);
    snprintf(project, sizeof project, "%s/" KLY_CHAR_PROJECT_ITEMS_DIR, cooked);
    const char *env = getenv("KLY_CHAR_BASE_DIR");
    if ((!env || !env[0]) && kly_module_install_path("share/klytotech/character", true, installed, sizeof installed))
        env = installed;
    const char *dirs[3] = { project, cooked, env && env[0] ? env : NULL };
    return kly_char_library_open(dirs, dirs[2] ? 3u : 2u, 0);
}

/* Every baker draws from c->lib from now on (and re-bakes: the same ids
 * may name other files). */
static void library_to_bakers(EdChar *c) {
    if (c->baker) kly_char_baker_set_library(c->baker, c->lib);
    kly_vec_foreach(EdCharView *, vp, &c->views) if ((*vp)->baker) kly_char_baker_set_library((*vp)->baker, c->lib);
}

static const KlyCharLibrary *load_library(KlyEditor *ed, EdChar *c) {
    if (c->lib) return c->lib;
    c->lib = open_library(ed);
    /* the bakers made before it draw its wear from now on */
    library_to_bakers(c);
    return c->lib;
}

const KlyCharLibrary *ed_char_library(KlyEditor *ed) { return load_library(ed, state_of(ed)); }

void ed_char_library_reload(KlyEditor *ed) {
    EdChar *c = ed->chr;
    if (!c || !c->lib) return; /* opened when first used */
    KlyCharLibrary *old = c->lib;
    c->lib = open_library(ed);
    library_to_bakers(c); /* (stops their refinements, which read the old one) */
    kly_char_library_close(old);
    /* every character bakes again at its next update */
    c->baked_hash = 0;
    kly_vec_foreach(EdCharView *, vp, &c->views) (*vp)->hash = 0;
}

KlyCharBase *ed_char_base(KlyEditor *ed) { return load_base(ed, state_of(ed)); }

/* ---- widgets ---- */

static void track(EdChar *c) {
    c->started |= kui_edit_started();
    c->finished |= kui_edit_finished();
}

static void format_value(const KlyCharParamInfo *in, char *fmt, size_t cap) {
    if (in->flags & KLY_CHAR_PARAM_AGE) snprintf(fmt, cap, "%%.0f years");
    else if (!strcmp(in->id, "height")) snprintf(fmt, cap, "%%.2f m");
    else snprintf(fmt, cap, "%%.2f");
}

static bool draw_param(EdChar *c, KlyCharacter *ch, uint32_t i, const KlyCharGates *g) {
    const KlyCharParamInfo *in = kly_char_param_info(i);
    float lo, hi, v = kly_char_get(ch, i);
    kly_char_param_range(i, g, &lo, &hi);
    char tip[160], fmt[32], id[64];
    snprintf(tip, sizeof tip, "%s  <  %s  >  %s", in->label_min, in->label, in->label_max);
    kui_prop_label(in->label, tip);
    format_value(in, fmt, sizeof fmt);
    snprintf(id, sizeof id, "##%s", in->id);
    bool changed = igSliderFloat(id, &v, lo, hi, fmt, ImGuiSliderFlags_AlwaysClamp);
    c->started |= igIsItemActivated();
    c->finished |= igIsItemDeactivatedAfterEdit();
    ed_kui_anchor(in->label);
    /* the ends, small, under the slider */
    igPushStyleVar_Float(ImGuiStyleVar_Alpha, 0.65f);
    igTextUnformatted(in->label_min, NULL);
    igSameLine(fmaxf(igGetContentRegionAvail().x - igCalcTextSize(in->label_max, NULL, false, -1).x, 60.0f), 0);
    igTextUnformatted(in->label_max, NULL);
    igPopStyleVar(1);
    if (changed) kly_char_set(ch, i, v, g);
    return changed;
}

static bool draw_choice(EdChar *c, KlyCharacter *ch, uint32_t i, const KlyCharGates *g) {
    const KlyCharChoiceInfo *in = kly_char_choice_info(i);
    const char *names[16];
    int64_t vals[16];
    uint32_t n = in->option_count < 16 ? in->option_count : 16;
    for (uint32_t k = 0; k < n; ++k) names[k] = in->options[k].label, vals[k] = (int64_t)k;
    int64_t v = kly_char_get_choice(ch, i);
    bool changed = kui_prop_enum(in->label, &v, names, vals, n);
    track(c);
    if (changed) kly_char_set_choice(ch, i, (int32_t)v, g);
    return changed;
}

static bool toggle_shown(const KlyCharacter *ch, const KlyCharToggleInfo *in, const KlyCharGates *g) {
    if (!strcmp(in->id, "nudity")) return kly_char_is_adult(ch) && g->project_nudity && g->player_nudity;
    if (!strcmp(in->id, "live_morphs")) return true;
    /* the underwear's top: where the project draws underwear on a body without anatomy */
    if (!strcmp(in->id, "cover_top")) return g->cover == KLY_CHAR_COVER_UNDERWEAR && !kly_char_nudity_allowed(ch, g);
    return true;
}

static bool draw_toggle(EdChar *c, KlyCharacter *ch, uint32_t i, const KlyCharGates *g) {
    const KlyCharToggleInfo *in = kly_char_toggle_info(i);
    bool v = kly_char_get_toggle(ch, i);
    bool changed = kui_prop_bool(in->label, &v);
    track(c);
    if (changed) kly_char_set_toggle(ch, i, v, g);
    return changed;
}

static bool draw_color(EdChar *c, KlyCharacter *ch, uint32_t i) {
    const KlyCharColorInfo *in = kly_char_color_info(i);
    KlyVec3 *v = (KlyVec3 *)(void *)((char *)ch + in->offset);
    float rgba[4] = { v->x, v->y, v->z, 1 };
    bool changed = kui_prop_color(in->label, rgba, false);
    track(c);
    if (changed) *v = kly_v3(rgba[0], rgba[1], rgba[2]);
    return changed;
}

static bool draw_garments(EdChar *c, KlyCharacter *ch) {
    bool changed = false;
    for (int k = 0; k < KLY_CHAR_GARMENT_COUNT; ++k) {
        if (kly_char_garment_layer((KlyCharGarmentKind)k) == 0) continue;
        int32_t at = -1;
        for (uint32_t i = 0; i < ch->garments.len; ++i)
            if (ch->garments.data[i].kind == k) at = (int32_t)i;
        bool on = at >= 0;
        igPushID_Int(k);
        if (kui_prop_bool(kly_char_garment_label((KlyCharGarmentKind)k), &on)) {
            changed = true;
            if (on) kly_char_add_garment(ch, (KlyCharGarmentKind)k, kly_v3(0.4f, 0.45f, 0.55f));
            else {
                memmove(&ch->garments.data[at], &ch->garments.data[at + 1], sizeof(KlyCharGarment) * (ch->garments.len - (uint32_t)at - 1));
                ch->garments.len--;
                at = -1;
            }
        }
        track(c);
        if (at >= 0 && at < (int32_t)ch->garments.len) {
            char label[64];
            snprintf(label, sizeof label, "%s colour", kly_char_garment_label((KlyCharGarmentKind)k));
            KlyVec3 *v = &ch->garments.data[at].color;
            float rgba[4] = { v->x, v->y, v->z, 1 };
            if (kui_prop_color(label, rgba, false)) {
                *v = kly_v3(rgba[0], rgba[1], rgba[2]);
                changed = true;
            }
            track(c);
            /* the cloth it is painted as (Default: the garment's own) */
            static const char *const fabrics[KLY_CHAR_FABRIC_COUNT] = { "Default", "Knit", "Weave", "Denim", "Leather", "Linen" };
            static const int64_t fabric_values[KLY_CHAR_FABRIC_COUNT] = { 0, 1, 2, 3, 4, 5 };
            snprintf(label, sizeof label, "%s fabric", kly_char_garment_label((KlyCharGarmentKind)k));
            int64_t f = ch->garments.data[at].fabric;
            if (kui_prop_enum(label, &f, fabrics, fabric_values, KLY_CHAR_FABRIC_COUNT)) {
                ch->garments.data[at].fabric = (int32_t)f;
                changed = true;
            }
            track(c);
        }
        igPopID();
    }
    return changed;
}

/* What a part or wear item is: "Add-on", "Replaces ear l", "Hair". */
static void item_kind(const KlyCharPartDesc *p, const KlyCharWearDesc *w, char *buf, size_t cap) {
    static const char *const wk[KLY_CHAR_WEAR_KIND_COUNT] = { "Clothing", "Hair", "Eyebrows", "Eyelashes" };
    if (w) {
        snprintf(buf, cap, "%s", w->kind < KLY_CHAR_WEAR_KIND_COUNT ? wk[w->kind] : "Wear");
        return;
    }
    if (p->kind == KLY_CHAR_PART_ADDON || !p->ring_count) {
        snprintf(buf, cap, "Add-on");
        return;
    }
    size_t n = (size_t)snprintf(buf, cap, "Replaces ");
    for (uint32_t r = 0; r < p->ring_count && n < cap; ++r) {
        int k = snprintf(buf + n, cap - n, "%s%s", r ? ", " : "", p->rings[r]);
        if (k > 0) n += (size_t)k;
    }
    for (char *q = buf; *q; ++q)
        if (*q == '_') *q = ' ';
}

/* What putting on the part or wear item would take off ("Takes off
 * Horns, Boots"), or "". */
static void part_note(const KlyCharLibrary *lib, const KlyCharacter *ch, const char *id, char *buf, size_t cap) {
    buf[0] = 0;
    size_t n = 0;
    for (uint32_t pass = 0; pass < 2; ++pass) {
        uint32_t count = pass ? ch->wear.len : ch->parts.len;
        for (uint32_t i = 0; i < count && n < cap; ++i) {
            const char *other = pass ? ch->wear.data[i].id : ch->parts.data[i].id;
            if (!strcmp(other, id) || !kly_char_library_conflict(lib, id, other)) continue;
            const char *label = other;
            const KlyCharWearDesc *w = pass ? kly_char_library_find_wear(lib, other) : NULL;
            const KlyCharPartDesc *p = pass ? NULL : kly_char_library_find_part(lib, other);
            if (w && w->label[0]) label = w->label;
            if (p && p->label[0]) label = p->label;
            int k = snprintf(buf + n, cap - n, "%s%s", n ? ", " : "Takes off ", label);
            if (k > 0) n += (size_t)k;
        }
    }
}

/* Parts: a checkbox per installed part with its kind (greyed, with the
 * reason, while putting it on would take something off), a slider per
 * declared parameter and its colour (parts with their own material)
 * while it is on. */
static bool draw_parts(EdChar *c, KlyCharacter *ch, const KlyCharLibrary *lib) {
    bool changed = false;
    for (uint32_t i = 0; i < kly_char_library_part_count(lib); ++i) {
        const KlyCharPartDesc *d = kly_char_library_part(lib, i);
        const char *label = d->label[0] ? d->label : d->id;
        int32_t at = kly_char_find_part(ch, d->id);
        bool on = at >= 0;
        igPushID_Str(d->id);
        /* greyed while it conflicts with what is on, with the reason */
        char note[160], kind[96];
        part_note(lib, ch, d->id, note, sizeof note);
        item_kind(d, NULL, kind, sizeof kind);
        bool grey = !on && note[0];
        if (grey) igPushStyleColor_Vec4(ImGuiCol_Text, igGetStyle()->Colors[ImGuiCol_TextDisabled]);
        if (kui_prop_bool(label, &on)) {
            changed = true;
            if (on) kly_char_add_part(ch, lib, d->id);
            else kly_char_remove_part(ch, d->id);
            at = kly_char_find_part(ch, d->id);
        }
        if (grey) igPopStyleColor(1);
        track(c);
        kui_same_line();
        char why[300];
        if (grey) snprintf(why, sizeof why, "%s. %s", kind, note);
        else snprintf(why, sizeof why, "%s", kind);
        kui_text_dim("%s", why);
        char anchor[400];
        snprintf(anchor, sizeof anchor, "%s: %s", label, why);
        ed_kui_anchor(anchor);
        for (uint32_t k = 0; at >= 0 && k < d->param_count; ++k) {
            char row[128], id[48];
            snprintf(row, sizeof row, "%s %s", label, d->params[k].name);
            for (char *q = row + strlen(label); *q; ++q)
                if (*q == '_') *q = ' ';
            kui_prop_label(row, NULL);
            snprintf(id, sizeof id, "##p%u", k);
            float v = ch->parts.data[at].params[k];
            if (igSliderFloat(id, &v, d->params[k].min, d->params[k].max, "%.2f", ImGuiSliderFlags_AlwaysClamp)) {
                ch->parts.data[at].params[k] = fminf(fmaxf(v, d->params[k].min), d->params[k].max);
                changed = true;
            }
            c->started |= igIsItemActivated();
            c->finished |= igIsItemDeactivatedAfterEdit();
            ed_kui_anchor(row);
        }
        if (at >= 0 && d->material) {
            char row[96];
            snprintf(row, sizeof row, "%s colour", label);
            KlyVec3 *v = &ch->parts.data[at].color;
            float rgba[4] = { v->x, v->y, v->z, 1 };
            if (kui_prop_color(row, rgba, false)) {
                *v = kly_v3(rgba[0], rgba[1], rgba[2]);
                changed = true;
            }
            track(c);
        }
        igPopID();
    }
    /* parts the description names that aren't installed: kept, not drawn */
    for (uint32_t i = 0; i < ch->parts.len; ++i)
        if (!kly_char_library_find_part(lib, ch->parts.data[i].id)) kui_prop_readonly(ch->parts.data[i].id, "Not installed");
    return changed;
}

/* Wear: a checkbox per installed item with its kind (greyed, with the
 * reason, while putting it on would take a part off) and its tint while
 * it is on. */
static bool draw_wear(EdChar *c, KlyCharacter *ch, const KlyCharLibrary *lib) {
    bool changed = false;
    for (uint32_t i = 0; i < kly_char_library_wear_count(lib); ++i) {
        const KlyCharWearDesc *d = kly_char_library_wear(lib, i);
        const char *label = d->label[0] ? d->label : d->id;
        int32_t at = kly_char_find_wear(ch, d->id);
        bool on = at >= 0;
        igPushID_Str(d->id);
        char note[160], kind[96];
        part_note(lib, ch, d->id, note, sizeof note);
        item_kind(NULL, d, kind, sizeof kind);
        bool grey = !on && note[0];
        if (grey) igPushStyleColor_Vec4(ImGuiCol_Text, igGetStyle()->Colors[ImGuiCol_TextDisabled]);
        if (kui_prop_bool(label, &on)) {
            changed = true;
            if (on) kly_char_add_wear(ch, lib, d->id);
            else kly_char_remove_wear(ch, d->id);
            at = kly_char_find_wear(ch, d->id);
        }
        if (grey) igPopStyleColor(1);
        track(c);
        kui_same_line();
        char why[300];
        if (grey) snprintf(why, sizeof why, "%s. %s", kind, note);
        else snprintf(why, sizeof why, "%s", kind);
        kui_text_dim("%s", why);
        char anchor[400];
        snprintf(anchor, sizeof anchor, "%s: %s", label, why);
        ed_kui_anchor(anchor);
        if (at >= 0) {
            char row[96];
            snprintf(row, sizeof row, "%s tint", label);
            KlyVec3 *v = &ch->wear.data[at].tint;
            float rgba[4] = { v->x, v->y, v->z, 1 };
            if (kui_prop_color(row, rgba, false)) {
                *v = kly_v3(rgba[0], rgba[1], rgba[2]);
                changed = true;
            }
            track(c);
        }
        igPopID();
    }
    for (uint32_t i = 0; i < ch->wear.len; ++i)
        if (!kly_char_library_find_wear(lib, ch->wear.data[i].id)) kui_prop_readonly(ch->wear.data[i].id, "Not installed");
    return changed;
}

/* ---- character documents ---- */

/* The entity the panel edits: the open .kchar, else the selection. */
static KlyEntity target(KlyEditor *ed) {
    EdChar *c = ed->chr;
    if (c && c->doc && ed->ecs && kly_entity_alive(ed->ecs, c->doc)) return c->doc;
    return ed->selected;
}

static uint64_t char_hash(const KlyCharacter *ch) {
    KlyStrBuf t = { 0 };
    kly_char_write_kdl(ch, &t);
    uint64_t h = ed_files_text_hash(&t);
    kly_sb_free(&t);
    return h;
}

static const KlyCharacter *doc_char(KlyEditor *ed) {
    EdChar *c = ed->chr;
    if (!c || !c->doc || !ed->ecs || !kly_entity_alive(ed->ecs, c->doc)) return NULL;
    return kly_get(ed->ecs, c->doc, KlyCharacter);
}

/* The entity stays (the undo history may point at it) and is reused when
 * the asset opens again. */
static void doc_close(KlyEditor *ed, EdChar *c) {
    (void)ed;
    c->doc = 0;
    c->doc_guid = 0;
    c->doc_path[0] = c->doc_rel[0] = 0;
}

bool kly_editor_character_open(KlyEditor *ed, uint64_t guid) {
    EdChar *c = state_of(ed);
    if (!guid) {
        if (c->doc && ed_char_doc_unsaved(ed, NULL)) ed_char_doc_save(ed);
        doc_close(ed, c);
        return true;
    }
    KlyAssetDb *db = ed->project ? kly_editor_assets(ed) : NULL;
    KlyAssetInfo info;
    if (!db || !kly_assets_info(db, guid, &info) || !kly_str_eq_c(kly_path_extension(kly_str(info.path)), "kchar")) {
        snprintf(c->status, sizeof c->status, "Not a character asset");
        return false;
    }
    if (c->doc_guid == guid && doc_char(ed)) return true;
    if (c->doc && ed_char_doc_unsaved(ed, NULL)) ed_char_doc_save(ed);
    doc_close(ed, c);
    char path[700];
    snprintf(path, sizeof path, "%s/assets/%s", ed->root, info.path);
    KlyCharacter tmp;
    kly_char_init(&tmp);
    KlyCharGates g = gates_of(ed);
    if (!kly_char_load(&tmp, path, &g, NULL)) {
        kly_char_fini(&tmp);
        snprintf(c->status, sizeof c->status, "Could not read assets/%s", info.path);
        return false;
    }
    /* A zoneless entity: in no zone file, the outliner or the play
     * snapshot; its GUID follows from the asset's so undo finds it. */
    uint64_t eg = kly_hash_combine(guid, 0x6b63686172ull);
    KlyEntity e = kly_entity_by_guid(ed->ecs, eg);
    if (!e) {
        e = kly_entity_new(ed->ecs);
        kly_entity_set_guid(ed->ecs, e, eg);
        kly_entity_set_name(ed->ecs, e, info.path);
    }
    KlyCharacter *ch = kly_ensure(ed->ecs, e, KlyCharacter);
    kly_char_copy(ch, &tmp);
    kly_char_fini(&tmp);
    c->doc = e;
    c->doc_guid = guid;
    c->doc_saved = char_hash(ch);
    snprintf(c->doc_path, sizeof c->doc_path, "%s", path);
    snprintf(c->doc_rel, sizeof c->doc_rel, "assets/%s", info.path);
    c->status[0] = 0;
    kly_editor_show_panel(ed, "Character", true);
    return true;
}

uint64_t kly_editor_character_asset(const KlyEditor *ed) {
    return ed->chr && ed->chr->doc && ed->ecs && kly_entity_alive(ed->ecs, ed->chr->doc) ? ed->chr->doc_guid : 0;
}

static bool valid_name(const char *s);
static void preset_dir(KlyEditor *ed, char *buf, size_t cap);

uint64_t kly_editor_new_character(KlyEditor *ed, const char *name) {
    EdChar *c = state_of(ed);
    if (!ed->project) return 0;
    if (!valid_name(name)) {
        snprintf(c->status, sizeof c->status, "Character names use letters, digits, spaces, - and _");
        return 0;
    }
    char dir[600], path[700], rel[200];
    preset_dir(ed, dir, sizeof dir);
    snprintf(path, sizeof path, "%s/%s.kchar", dir, name);
    snprintf(rel, sizeof rel, "characters/%s.kchar", name);
    if (kly_fs_exists(path)) {
        snprintf(c->status, sizeof c->status, "assets/%s already exists", rel);
        return 0;
    }
    kly_fs_mkdirs(dir);
    KlyCharacter def;
    kly_char_init(&def);
    def.seed = kly_hash_str(kly_str(name)) & 0xffffffull; /* a seed of its own, from the name: the same name gives the same details */
    bool ok = kly_char_save(&def, path);
    kly_char_fini(&def);
    if (!ok) {
        snprintf(c->status, sizeof c->status, "Could not write assets/%s", rel);
        return 0;
    }
    ed_files_synced(ed, path);
    kly_editor_assets_poll(ed);
    uint64_t guid = kly_assets_find(kly_editor_assets(ed), rel);
    if (!guid) {
        snprintf(c->status, sizeof c->status, "Wrote assets/%s (the asset database hasn't listed it yet)", rel);
        return 0;
    }
    kly_editor_character_open(ed, guid);
    snprintf(c->status, sizeof c->status, "New character assets/%s", rel);
    return guid;
}

uint32_t ed_char_doc_unsaved(KlyEditor *ed, KlyStrBuf *names) {
    const KlyCharacter *ch = doc_char(ed);
    if (!ch || char_hash(ch) == ed->chr->doc_saved) return 0;
    if (names) {
        if (names->len) kly_sb_append_char(names, '\n');
        kly_sb_append_c(names, ed->chr->doc_rel);
    }
    return 1;
}

bool ed_char_doc_save(KlyEditor *ed) {
    const KlyCharacter *ch = doc_char(ed);
    if (!ch || char_hash(ch) == ed->chr->doc_saved) return true;
    KlyStrBuf t = { 0 };
    kly_char_write_kdl(ch, &t);
    bool blocked = false;
    bool ok = ed_files_write(ed, ed->chr->doc_path, t.data, t.len, &blocked);
    if (ok) ed->chr->doc_saved = ed_files_text_hash(&t);
    kly_sb_free(&t);
    return ok;
}

bool ed_char_doc_holds(KlyEditor *ed, const char *abs, bool *dirty) {
    if (!doc_char(ed) || strcmp(abs, ed->chr->doc_path) != 0) return false;
    if (dirty) *dirty = ed_char_doc_unsaved(ed, NULL) != 0;
    return true;
}

bool ed_char_doc_reload(KlyEditor *ed, const char *abs) {
    if (!doc_char(ed) || strcmp(abs, ed->chr->doc_path) != 0) return false;
    KlyCharacter tmp;
    kly_char_init(&tmp);
    KlyCharGates g = gates_of(ed);
    bool ok = kly_char_load(&tmp, abs, &g, NULL);
    if (ok) {
        KlyCharacter *ch = kly_get_mut(ed->ecs, ed->chr->doc, KlyCharacter);
        kly_char_copy(ch, &tmp);
        ed->chr->doc_saved = char_hash(ch);
    }
    kly_char_fini(&tmp);
    return ok;
}

bool kly_editor_character_set_seed(KlyEditor *ed, uint64_t seed) {
    KlyEntity e = target(ed);
    KlyCharacter *ch = e && ed->ecs && kly_entity_alive(ed->ecs, e) ? kly_get_mut(ed->ecs, e, KlyCharacter) : NULL;
    if (!ch) return false;
    if (ch->seed == seed) return true;
    kly_undo_capture(ed->undo, e, KLY_ID(KlyCharacter));
    kly_get_mut(ed->ecs, e, KlyCharacter)->seed = seed;
    kly_undo_commit(ed->undo, e, KLY_ID(KlyCharacter), "Character seed");
    ed_zones_mark_dirty(ed, ed_entity_zone(ed, e));
    return true;
}

/* ---- presets ---- */

static void preset_dir(KlyEditor *ed, char *buf, size_t cap) { snprintf(buf, cap, "%s/assets/characters", ed->root); }

static bool valid_name(const char *s) {
    if (!s || !s[0] || strlen(s) > 60) return false;
    for (; *s; ++s)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == ' ' || *s == '-' || *s == '_'))
            return false;
    return true;
}

bool kly_editor_character_save_preset(KlyEditor *ed, const char *name) {
    KlyEntity e = target(ed);
    const KlyCharacter *ch = e && ed->ecs ? kly_get(ed->ecs, e, KlyCharacter) : NULL;
    EdChar *c = state_of(ed);
    if (!ch || !valid_name(name)) {
        snprintf(c->status, sizeof c->status, "Preset names use letters, digits, spaces, - and _");
        return false;
    }
    char dir[600], path[700];
    preset_dir(ed, dir, sizeof dir);
    kly_fs_mkdirs(dir);
    snprintf(path, sizeof path, "%s/%s.kchar", dir, name);
    bool ok = kly_char_save(ch, path);
    if (ok) ed_files_synced(ed, path);
    snprintf(c->status, sizeof c->status, ok ? "Saved assets/characters/%s.kchar" : "Could not write %s.kchar", name);
    if (ok) kly_editor_assets_poll(ed);
    return ok;
}

static bool load_preset(KlyEditor *ed, KlyEntity e, const char *file) {
    char dir[600], path[1200];
    preset_dir(ed, dir, sizeof dir);
    snprintf(path, sizeof path, "%s/%s", dir, file);
    KlyCharacter tmp;
    kly_char_init(&tmp);
    KlyCharGates g = gates_of(ed);
    bool ok = kly_char_load(&tmp, path, &g, NULL);
    if (ok) {
        kly_undo_capture(ed->undo, e, KLY_ID(KlyCharacter));
        kly_char_copy(kly_get_mut(ed->ecs, e, KlyCharacter), &tmp);
        kly_undo_commit(ed->undo, e, KLY_ID(KlyCharacter), "Load character preset");
        ed_zones_mark_dirty(ed, ed_entity_zone(ed, e));
    }
    kly_char_fini(&tmp);
    return ok;
}

bool kly_editor_character_randomize(KlyEditor *ed) {
    KlyEntity e = target(ed);
    KlyCharacter *ch = e && ed->ecs ? kly_get_mut(ed->ecs, e, KlyCharacter) : NULL;
    if (!ch) return false;
    EdChar *c = state_of(ed);
    KlyCharGates g = gates_of(ed);
    kly_undo_capture(ed->undo, e, KLY_ID(KlyCharacter));
    kly_char_randomize(ch, &g, kly_hash_combine(kly_entity_guid(ed->ecs, e), ++c->rand_count), KLY_CHAR_RANDOM_ALL);
    kly_undo_commit(ed->undo, e, KLY_ID(KlyCharacter), "Randomize character");
    ed_zones_mark_dirty(ed, ed_entity_zone(ed, e));
    return true;
}

/* ---- the panel ---- */

/* The Expression preview under the preview: an expression shape and its
 * strength on this character's preview and viewport bake. Editor-only
 * state: not an edit, not saved in the .kchar. */
static void expression_section(EdChar *c, KlyEntity e) {
    if (!kui_props_begin("charexpr")) return;
    static const char *names[KLY_CHAR_EXPRESSION_COUNT + 1];
    static int64_t values[KLY_CHAR_EXPRESSION_COUNT + 1];
    names[0] = "None", values[0] = -1;
    for (uint32_t i = 0; i < KLY_CHAR_EXPRESSION_COUNT; ++i) names[i + 1] = kly_char_expression_name(i), values[i + 1] = (int64_t)i;
    int64_t v = e == c->expr_entity ? c->expr : -1;
    if (kui_prop_enum("Expression", &v, names, values, KLY_CHAR_EXPRESSION_COUNT + 1)) {
        c->expr = (int32_t)v;
        c->expr_entity = v >= 0 ? e : 0;
    }
    kui_prop_label("Expression strength", "How far the preview shows the expression (preview only, not saved)");
    float s = c->expr_strength;
    if (igSliderFloat("##exprstrength", &s, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp)) c->expr_strength = s;
    ed_kui_anchor("Expression strength");
    kui_props_end();
}

/* ---- retargeting ---- */

uint64_t kly_editor_character_retarget(KlyEditor *ed, uint64_t model, uint32_t anim, const char *name, uint32_t options) {
    EdChar *c = ed->chr;
    EdAnim *a = ed_anim(ed);
    KlyEntity e = target(ed);
    const KlyCharacter *ch = e ? kly_get(ed->ecs, e, KlyCharacter) : NULL;
    if (!c || !a || !ch || !name || !name[0]) return 0;
    /* the panel's bake: the viewport's (the GPU preview's), else the software preview's */
    const KlyCharBake *b = ed_char_view_bake(ed, e, NULL, NULL, NULL);
    if (!b && c->baker) b = kly_char_baker_result(c->baker);
    const KlyClip *src = kly_anim_library_clip(a->lib, kly_anim_model_clip_id(model, anim));
    const KlySkeleton *from = kly_anim_library_skeleton(a->lib, kly_anim_model_skeleton_id(model));
    if (!b || !src) {
        snprintf(c->status, sizeof c->status, !b ? "The preview isn't baked yet: try again in a moment" : "No such clip");
        return 0;
    }
    KlySkeleton *to = kly_char_bake_skeleton_ex(b, ch->aligned_rest ? KLY_CHAR_REST_BONE_ALIGNED : KLY_CHAR_REST_IDENTITY);
    KlyCharRetargetDesc d = { .source = from, .target = to,
                              .limb_length = (options & KLY_EDITOR_RETARGET_LIMB_LENGTH) != 0,
                              .foot_ik = (options & KLY_EDITOR_RETARGET_FEET) != 0,
                              .hand_ik = (options & KLY_EDITOR_RETARGET_HANDS) != 0 };
    KlyClip out;
    KlyCharRetargetReport rep = { 0 };
    bool ok = kly_char_retarget_clip(src, &d, &out, &rep);
    uint64_t id = 0;
    if (ok) {
        out.flags &= ~(uint32_t)KLY_CLIP_READ_ONLY;
        out.source = 0;
        kly_free(out.name);
        out.name = kly_strdup(name); /* the library's copy carries the new name */
        id = ed_anim_add_clip(a, name, &out);
        snprintf(c->status, sizeof c->status, "Retargeted %s: %u bones mapped, %u dropped", name, rep.bones_mapped, rep.bones_dropped);
    } else {
        snprintf(c->status, sizeof c->status, "Retargeting %s failed", src->name ? src->name : "the clip");
    }
    kly_clip_free(&out);
    kly_skeleton_destroy(to);
    return id;
}

/* Pick a skinned model's clip, options, a name, Retarget. */
static void retarget_section(KlyEditor *ed, EdChar *c) {
    EdAnim *a = ed_anim(ed);
    if (!a || !kui_component_header("Retarget a clip", NULL, NULL)) return;
    static uint64_t model;
    static uint32_t anim;
    static bool limbs = true, feet = true, hands;
    static char name[64];
    const KlyClip *cur = model ? kly_anim_library_clip(a->lib, kly_anim_model_clip_id(model, anim)) : NULL;
    kui_text_dim("Plays a model's clip on this character: the bones are matched by name.");
    igSetNextItemWidth(-FLT_MIN);
    if (igBeginCombo("##retarget_src", cur && cur->name ? cur->name : "Pick a clip...", 0)) {
        kly_vec_foreach(uint64_t, m, &a->models) {
            if (!kly_anim_library_skeleton(a->lib, kly_anim_model_skeleton_id(*m))) continue;
            for (uint32_t i = 0; i < 256; i++) {
                const KlyClip *cl = kly_anim_library_clip(a->lib, kly_anim_model_clip_id(*m, i));
                if (!cl) break;
                char l[200];
                snprintf(l, sizeof l, "%s##%llx.%u", cl->name ? cl->name : "clip", (unsigned long long)*m, i);
                if (igSelectable_Bool(l, *m == model && i == anim, 0, ed_v2(0, 0))) {
                    model = *m;
                    anim = i;
                    snprintf(name, sizeof name, "%s_retargeted", cl->name ? cl->name : "clip");
                }
                char an[160];
                snprintf(an, sizeof an, "char.retarget.clip.%s", cl->name ? cl->name : "clip");
                ed_kui_anchor(an);
            }
        }
        igEndCombo();
    }
    ed_kui_anchor("char.retarget.clip");
    igCheckbox("Fit limb lengths", &limbs);
    ed_kui_anchor("char.retarget.limbs");
    kui_same_line();
    igCheckbox("Plant feet", &feet);
    ed_kui_anchor("char.retarget.feet");
    kui_same_line();
    igCheckbox("Plant hands", &hands);
    ed_kui_anchor("char.retarget.hands");
    igSetNextItemWidth(200);
    igInputTextWithHint("##retarget_name", "new clip name", name, sizeof name, 0, NULL, NULL);
    ed_kui_anchor("char.retarget.name");
    kui_same_line();
    igBeginDisabled(!cur || !name[0]);
    if (kui_button(KUI_ICON_PLUS " Retarget")) {
        uint32_t o = (limbs ? KLY_EDITOR_RETARGET_LIMB_LENGTH : 0) | (feet ? KLY_EDITOR_RETARGET_FEET : 0) |
                     (hands ? KLY_EDITOR_RETARGET_HANDS : 0);
        if (kly_editor_character_retarget(ed, model, anim, name, o)) ed_toast(ed, "%s", c->status);
    }
    igEndDisabled();
    ed_kui_anchor("char.retarget");
}

void ed_char_panel(KlyEditor *ed, void *user) {
    KLY_UNUSED(user);
    EdChar *c = state_of(ed);
    KlyEntity e = target(ed);
    /* the character assets: open one, or make a new one */
    if (ed->project) {
        static const char *const kchar[] = { "kchar" };
        if (kui_props_begin("chardoc")) {
            uint64_t cur = kly_editor_character_asset(ed);
            if (ed_settings_asset_field(ed, "Character asset", &cur, kchar, 1)) kly_editor_character_open(ed, cur);
            kui_props_end();
        }
        igSetNextItemWidth(160);
        igInputTextWithHint("##newchar", "new character name", c->new_name, sizeof c->new_name, 0, NULL, NULL);
        ed_kui_anchor("New character name");
        kui_same_line();
        if (kui_button(KUI_ICON_PLUS " New Character") && kly_editor_new_character(ed, c->new_name)) c->new_name[0] = 0;
        ed_kui_anchor("New Character");
        if (c->doc && e == c->doc) {
            kui_same_line();
            if (kui_button("Close")) {
                kly_editor_character_open(ed, 0);
                e = target(ed);
            }
            ed_kui_anchor("Close character");
            if (e == c->doc) kui_text_dim("Editing %s%s (saved with the documents, Ctrl+Shift+S)", c->doc_rel, ed_char_doc_unsaved(ed, NULL) ? " *" : "");
        }
        kui_separator();
    }
    if (!ed->ecs || !e || !kly_entity_alive(ed->ecs, e)) {
        kui_text_dim("Select an entity, or open a character asset, to edit its character.");
        return;
    }
    KlyCharacter *ch = kly_get_mut(ed->ecs, e, KlyCharacter);
    if (!ch) {
        kui_text_dim("The selected entity has no character.");
        if (kui_button_primary("Add character")) {
            KlyCharacter def;
            kly_char_init(&def); /* the constant defaults */
            kly_undo_add_component(ed->undo, e, KLY_ID(KlyCharacter), &def);
            kly_char_fini(&def);
            ed_zones_mark_dirty(ed, ed_entity_zone(ed, e));
        }
        ed_kui_anchor("Add character");
        return;
    }
    KlyCharGates g = gates_of(ed);
    /* toolbar */
    if (kui_button(KUI_ICON_DICE " Randomize")) kly_editor_character_randomize(ed);
    ed_kui_anchor("Randomize");
    ch = kly_get_mut(ed->ecs, e, KlyCharacter);
    kui_same_line();
    igSetNextItemWidth(160);
    igInputTextWithHint("##preset", "preset name", c->preset_name, sizeof c->preset_name, 0, NULL, NULL);
    kui_same_line();
    if (kui_button(KUI_ICON_SAVE " Save as preset")) kly_editor_character_save_preset(ed, c->preset_name);
    ed_kui_anchor("Save as preset");
    if (c->status[0]) kui_text_dim("%s", c->status);
    /* presets in assets/characters */
    char dir[600];
    preset_dir(ed, dir, sizeof dir);
    KlyPathList files = { 0 };
    if (kly_fs_is_dir(dir)) kly_fs_list(dir, &files);
    bool any = false;
    for (uint32_t i = 0; i < files.len; ++i) {
        size_t n = strlen(files.data[i]);
        if (n <= 6 || strcmp(files.data[i] + n - 6, ".kchar") != 0) continue;
        if (!any) kui_text_dim("Presets:");
        any = true;
        char label[96];
        snprintf(label, sizeof label, "%.*s", (int)(n - 6), files.data[i]);
        kui_same_line();
        if (kui_button(label)) load_preset(ed, e, files.data[i]);
        ed_kui_anchor(label);
    }
    kly_fs_list_free(&files);
    ch = kly_get_mut(ed->ecs, e, KlyCharacter);
    kui_separator();
    /* preview: the engine renderer's (lit, textured, simulated); the
     * software view only without a device */
    uint64_t tex = panel_scene(ed, c, e);
    if (!tex) {
        update_preview(ed, c, e, ch);
        tex = c->px ? ed_gpu_cpu_texture(ed->gpu, 3, c->px, PREVIEW_W, PREVIEW_H, c->gen) : 0;
    }
    if (tex) {
        ImTextureRef_c ref = { NULL, tex };
        igImage(ref, ed_v2(PREVIEW_W, PREVIEW_H), ed_v2(0, 0), ed_v2(1, 1));
        ed_kui_anchor("Character preview");
    } else if (c->px) {
        igDummy(ed_v2(PREVIEW_W, PREVIEW_H));
        ed_kui_anchor("Character preview");
    }
    expression_section(c, e);
    /* the controls, a section per group; undo as the inspector does it */
    KlyCharacter before;
    kly_char_init(&before);
    kly_char_copy(&before, ch);
    c->started = c->finished = c->changed = false;
    /* the seed: where the small random details (freckles, pores) fall */
    if (kui_props_begin("charseed")) {
        int64_t seed = (int64_t)(ch->seed & 0x7fffffffffffffffull);
        if (kui_prop_int("Seed", &seed, 0, INT64_MAX, NULL)) {
            ch->seed = (uint64_t)seed;
            c->changed = true;
        }
        track(c);
        kui_props_end();
    }
    for (uint32_t grp = 0; grp < KLY_CHAR_GROUP_COUNT; ++grp) {
        bool shown = false;
        for (uint32_t i = 0; i < kly_char_param_count() && !shown; ++i)
            shown = kly_char_param_info(i)->group == grp && kly_char_param_available(ch, i, &g);
        for (uint32_t i = 0; i < kly_char_choice_count() && !shown; ++i)
            shown = kly_char_choice_info(i)->group == grp && kly_char_choice_available(ch, i, &g);
        for (uint32_t i = 0; i < kly_char_toggle_count() && !shown; ++i)
            shown = kly_char_toggle_info(i)->group == grp && toggle_shown(ch, kly_char_toggle_info(i), &g);
        for (uint32_t i = 0; i < kly_char_color_count() && !shown; ++i) shown = kly_char_color_info(i)->group == grp;
        shown = shown || grp == KLY_CHAR_GROUP_CLOTHING;
        if (!shown) continue;
        igPushID_Int((int)grp);
        if (kui_component_header(kly_char_group_label((KlyCharGroup)grp), NULL, NULL)) {
            if (kui_props_begin("rows")) {
                for (uint32_t i = 0; i < kly_char_param_count(); ++i)
                    if (kly_char_param_info(i)->group == grp && kly_char_param_available(ch, i, &g)) c->changed |= draw_param(c, ch, i, &g);
                for (uint32_t i = 0; i < kly_char_choice_count(); ++i)
                    if (kly_char_choice_info(i)->group == grp && kly_char_choice_available(ch, i, &g))
                        c->changed |= draw_choice(c, ch, i, &g);
                for (uint32_t i = 0; i < kly_char_toggle_count(); ++i)
                    if (kly_char_toggle_info(i)->group == grp && toggle_shown(ch, kly_char_toggle_info(i), &g))
                        c->changed |= draw_toggle(c, ch, i, &g);
                for (uint32_t i = 0; i < kly_char_color_count(); ++i)
                    if (kly_char_color_info(i)->group == grp) c->changed |= draw_color(c, ch, i);
                if (grp == KLY_CHAR_GROUP_CLOTHING) c->changed |= draw_garments(c, ch);
                kui_props_end();
            }
        }
        igPopID();
    }
    /* parts and wear from the installed library */
    const KlyCharLibrary *lib = load_library(ed, c);
    igPushID_Str("parts");
    if (kui_component_header("Parts", NULL, NULL)) {
        /* what a modeller builds a part from in Blender (tools/blender/parts) */
        if (kui_button(KUI_ICON_FILE "  Export Part Guide...")) ed_dialog_request(ed, ED_DIALOG_PART_GUIDE);
        ed_kui_anchor("character.export_part_guide");
        if (!kly_char_library_part_count(lib) && !ch->parts.len) kui_text_dim("No parts installed");
        else if (kui_props_begin("rows")) {
            c->changed |= draw_parts(c, ch, lib);
            kui_props_end();
        }
    }
    igPopID();
    igPushID_Str("wear");
    if (kui_component_header("Wear", NULL, NULL)) {
        if (!kly_char_library_wear_count(lib) && !ch->wear.len) kui_text_dim("No wear installed");
        else if (kui_props_begin("rows")) {
            c->changed |= draw_wear(c, ch, lib);
            kui_props_end();
        }
    }
    igPopID();
    bool capturing = kly_undo_capturing(ed->undo, e, KLY_ID(KlyCharacter));
    if (!capturing && (c->started || c->changed || c->finished)) {
        kly_undo_capture_value(ed->undo, e, KLY_ID(KlyCharacter), &before);
        capturing = true;
    }
    if (capturing && (c->finished || (c->changed && !igIsAnyItemActive()))) {
        if (kly_undo_commit(ed->undo, e, KLY_ID(KlyCharacter), "Edit character")) ed_zones_mark_dirty(ed, ed_entity_zone(ed, e));
    }
    kly_char_fini(&before);
    retarget_section(ed, c);
}

/* ---- the part guide (Character panel > Parts > Export Part Guide...) ---- */

void ed_char_part_guide_path(const KlyEditor *ed, char *out, size_t cap) {
    snprintf(out, cap, "%s/characters/part_guide.json", ed->root);
}

bool ed_char_export_part_guide(KlyEditor *ed, const char *path) {
    if (!ed->project) return false;
    const KlyCharBase *b = ed_char_base(ed);
    if (!b) {
        kly_log_error("editor: no character base, so no part guide (.klyto/cooked/character, $KLY_CHAR_BASE_DIR or the "
                      "install's share/klytotech/character)");
        return false;
    }
    char def[1024];
    if (!path || !path[0]) {
        ed_char_part_guide_path(ed, def, sizeof def);
        path = def;
    }
    KlyStr dir = kly_path_dirname(kly_str(path));
    char *d = kly_strndup(dir.ptr, dir.len);
    if (d[0]) kly_fs_mkdirs(d);
    kly_free(d);
    KlyStrBuf text = { 0 };
    part_guide_write((const CharBase *)b, &text);
    bool ok = kly_fs_write(path, text.data, text.len);
    kly_sb_free(&text);
    if (ok)
        kly_log_info("editor: wrote the part guide for the character base %016llx to %s (build parts from it with "
                     "Blender and the scripts in Help > Open Blender Scripts Folder, parts/)",
                     (unsigned long long)kly_char_base_hash(b), path);
    else kly_log_error("editor: cannot write the part guide to %s", path);
    return ok;
}
