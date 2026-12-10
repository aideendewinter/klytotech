/* The base: the public API over the KCB2 base files (char_base2.c) and the
 * data derived from a loaded base.
 *
 * Three files (docs/character-formats.md), compiled from the MakeHuman
 * assets by klyto-charbase: humanoid.kcbase (KCB2: mesh, UVs, skeleton,
 * skin and the core targets), humanoid_anatomy.kcbase (KCA2: the anatomy
 * targets, read only when a bake needs them) and humanoid_young.kcbase
 * (KCY2: the baby-age corners, read only when ages below 11 are on). The
 * engine only reads them; generating a base is a tool's job
 * (kly/char_build.h). */
#include "character_internal.h"
#include "kly/fs.h"
#include "kly/log.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *const kly_char_base_file_names[3] = { "humanoid.kcbase", "humanoid_anatomy.kcbase", "humanoid_young.kcbase" };

static void base_clear(CharBase *b) {
    kly_free(b->v0);
    kly_free(b->bfit);
    kly_free(b->bfit_corner);
    kly_free(b->quads);
    kly_free(b->ftag);
    kly_free(b->sj);
    kly_free(b->sw);
    kly_free(b->mirror);
    kly_free(b->vfixed);
    kly_free(b->r_geo);
    kly_free(b->r_uv);
    kly_free(b->corner_r);
    kly_free(b->f_chart);
    for (int i = 0; i < CUT_COUNT; ++i) kly_vec_free(&b->loops[i]);
    for (int i = 0; i < RING_COUNT; ++i) {
        kly_vec_free(&b->rings[i].loop);
        kly_vec_free(&b->rings[i].far);
    }
    kly_free(b->targets);
    kly_vec_free(&b->t_idx);
    kly_vec_free(&b->t_d);
    kly_free(b->vf_start);
    kly_free(b->vf_list);
    kly_free(b->vt_start);
    kly_free(b->vt_t);
    kly_free(b->vt_d);
    char_field_free(b->field0);
    b->field0 = NULL;
    char_base_derived_free(b);
    kly_free(b->chart_rect);
    kly_free(b->c0);
    kly_free(b->mh_map);
    char_sys_free(b);
}

void char_base_derived_free(CharBase *b) {
    char_shoe_template_free(b);
    kly_free(atomic_exchange(&b->helper_body, NULL));
    char_sculpt_scalp_free(b);
    char_sculpt_cache_free(b);
}

/* The nearest body vertex to p: the least squared distance, the first by
 * index among equals (each vertex's distance as a search of them all
 * reckons it). Cells of side `cell` from lo, n[3] of them, the vertices
 * of each in index order (start, list). */
typedef struct HelperGrid {
    KlyVec3 lo;
    float cell;
    int n[3];
    uint32_t *start, *list;
} HelperGrid;

static int helper_cell(const HelperGrid *g, float x, float lo, int k) {
    float f = floorf((x - lo) / g->cell);
    return f < 0 ? 0 : f >= (float)g->n[k] ? g->n[k] - 1 : (int)f;
}

static uint32_t helper_nearest(const CharBase *b, const HelperGrid *g, KlyVec3 p) {
    /* p's own cell (unclamped) and its distance to that cell's faces:
     * every vertex in a cell r rings out is at least r cells plus that
     * far */
    float fc[3] = { floorf((p.x - g->lo.x) / g->cell), floorf((p.y - g->lo.y) / g->cell), floorf((p.z - g->lo.z) / g->cell) };
    float pc[3] = { p.x, p.y, p.z }, lc[3] = { g->lo.x, g->lo.y, g->lo.z };
    float m0 = 1e30f;
    long c[3];
    for (int k = 0; k < 3; ++k) {
        float o = pc[k] - (lc[k] + fc[k] * g->cell);
        m0 = fminf(m0, fminf(o, g->cell - o));
        c[k] = (long)fc[k];
    }
    m0 = m0 > 0 ? m0 : 0;
    float best = 1e30f;
    uint32_t at = UINT32_MAX;
    long far = 0;
    for (int k = 0; k < 3; ++k) {
        long d = c[k] < 0 ? -c[k] + g->n[k] : c[k] >= g->n[k] ? c[k] + 1 : g->n[k];
        far = d > far ? d : far;
    }
    for (long ring = 0; ring <= far; ++ring) {
        for (long z = c[2] - ring; z <= c[2] + ring; ++z)
            for (long y = c[1] - ring; y <= c[1] + ring; ++y)
                for (long x = c[0] - ring; x <= c[0] + ring; ++x) {
                    if (ring && labs(x - c[0]) != ring && labs(y - c[1]) != ring && labs(z - c[2]) != ring) continue;
                    if (x < 0 || y < 0 || z < 0 || x >= g->n[0] || y >= g->n[1] || z >= g->n[2]) continue;
                    size_t ci = ((size_t)z * (size_t)g->n[1] + (size_t)y) * (size_t)g->n[0] + (size_t)x;
                    for (uint32_t e = g->start[ci]; e < g->start[ci + 1]; ++e) {
                        uint32_t v = g->list[e];
                        float d = kly_v3_len2(kly_v3_sub(b->v0[v], p));
                        if (d < best || (d == best && v < at)) best = d, at = v;
                    }
                }
        /* (nothing outside the rings searched can be as near: with a
         * margin for the rounding of the squares) */
        float out = (float)ring * g->cell + m0;
        if (at != UINT32_MAX && best < out * out * 0.999f) break;
    }
    return at == UINT32_MAX ? 0 : at;
}

static void helper_table(const CharBase *b, uint32_t *out) {
    /* (a template with numbers that aren't finite: a search of every
     * vertex) */
    bool finite = b->nv > 0;
    KlyVec3 lo = kly_v3(1e30f, 1e30f, 1e30f), hi = kly_v3(-1e30f, -1e30f, -1e30f);
    for (uint32_t v = 0; v < b->nv + b->nh && finite; ++v) {
        KlyVec3 p = b->v0[v];
        finite = isfinite(p.x) && isfinite(p.y) && isfinite(p.z);
        if (v < b->nv) lo = kly_v3_min(lo, p), hi = kly_v3_max(hi, p);
    }
    if (!finite) {
        for (uint32_t h = 0; h < b->nh; ++h) {
            KlyVec3 p = b->v0[b->nv + h];
            float best = 1e30f;
            uint32_t at = 0;
            for (uint32_t v = 0; v < b->nv; ++v) {
                float d = kly_v3_len2(kly_v3_sub(b->v0[v], p));
                if (d < best) best = d, at = v;
            }
            out[h] = at;
        }
        return;
    }
    HelperGrid g;
    g.lo = lo;
    KlyVec3 ext = kly_v3_sub(hi, lo);
    float span = fmaxf(fmaxf(ext.x, ext.y), fmaxf(ext.z, 1e-6f));
    g.cell = span / 48.0f;
    g.n[0] = (int)(ext.x / g.cell) + 1, g.n[1] = (int)(ext.y / g.cell) + 1, g.n[2] = (int)(ext.z / g.cell) + 1;
    size_t nc = (size_t)g.n[0] * (size_t)g.n[1] * (size_t)g.n[2];
    g.start = kly_calloc(nc + 1, sizeof(uint32_t));
    g.list = kly_alloc(sizeof(uint32_t) * b->nv);
    uint32_t *cell_of = kly_alloc(sizeof(uint32_t) * b->nv);
    for (uint32_t v = 0; v < b->nv; ++v) {
        KlyVec3 p = b->v0[v];
        size_t ci = ((size_t)helper_cell(&g, p.z, lo.z, 2) * (size_t)g.n[1] + (size_t)helper_cell(&g, p.y, lo.y, 1)) * (size_t)g.n[0] +
                    (size_t)helper_cell(&g, p.x, lo.x, 0);
        cell_of[v] = (uint32_t)ci;
        g.start[ci + 1]++;
    }
    for (size_t i = 0; i < nc; ++i) g.start[i + 1] += g.start[i];
    uint32_t *fill = kly_alloc(sizeof(uint32_t) * (nc ? nc : 1));
    memcpy(fill, g.start, sizeof(uint32_t) * nc);
    for (uint32_t v = 0; v < b->nv; ++v) g.list[fill[cell_of[v]]++] = v;
    kly_free(fill);
    kly_free(cell_of);
    for (uint32_t h = 0; h < b->nh; ++h) out[h] = helper_nearest(b, &g, b->v0[b->nv + h]);
#ifndef NDEBUG
    /* (every 16th against a search of every vertex) */
    for (uint32_t h = 0; h < b->nh; h += 16) {
        KlyVec3 p = b->v0[b->nv + h];
        float best = 1e30f;
        uint32_t at = 0;
        for (uint32_t v = 0; v < b->nv; ++v) {
            float d = kly_v3_len2(kly_v3_sub(b->v0[v], p));
            if (d < best) best = d, at = v;
        }
        KLY_ASSERT(out[h] == at);
    }
#endif
    kly_free(g.start);
    kly_free(g.list);
}

const uint32_t *char_helper_body(const CharBase *b) {
    CharBase *mb = (CharBase *)(uintptr_t)b;
    uint32_t *t = atomic_load(&mb->helper_body);
    if (t || !b->nh) return t;
    /* (made here; a bake on another thread asking meanwhile makes the
     * same and keeps whichever was first) */
    uint32_t *made = kly_alloc(sizeof(uint32_t) * b->nh);
    helper_table(b, made);
    uint32_t *none = NULL;
    if (!atomic_compare_exchange_strong(&mb->helper_body, &none, made)) {
        kly_free(made);
        made = none;
    }
    return made;
}

void kly_char_base_free(KlyCharBase *kb) {
    CharBase *b = (CharBase *)kb;
    if (!b) return;
    base_clear(b);
    kly_free(b);
}

/* ---- derived data ---- */

void base_transpose(CharBase *b) {
    kly_free(b->vt_start);
    kly_free(b->vt_t);
    kly_free(b->vt_d);
    uint32_t nvh = b->nv + b->nh, nt = b->nt + b->nt_anatomy + b->nt_young;
    b->ntt = nt;
    b->vt_start = kly_calloc(nvh + 1, sizeof(uint32_t));
    for (uint32_t t = 0; t < nt; ++t)
        for (uint32_t i = 0; i < b->targets[t].count; ++i) b->vt_start[b->t_idx.data[b->targets[t].first + i] + 1]++;
    for (uint32_t v = 0; v < nvh; ++v) b->vt_start[v + 1] += b->vt_start[v];
    uint32_t total = b->vt_start[nvh];
    b->vt_t = kly_alloc(sizeof(uint32_t) * (total ? total : 1));
    b->vt_d = kly_alloc(sizeof(KlyVec3) * (total ? total : 1));
    uint32_t *fill = kly_calloc(nvh + 1, sizeof(uint32_t));
    /* targets in order, so every vertex lists them in target order */
    for (uint32_t t = 0; t < nt; ++t)
        for (uint32_t i = 0; i < b->targets[t].count; ++i) {
            uint32_t v = b->t_idx.data[b->targets[t].first + i];
            uint32_t at = b->vt_start[v] + fill[v]++;
            b->vt_t[at] = t;
            b->vt_d[at] = b->t_d.data[b->targets[t].first + i];
        }
    kly_free(fill);
}

void base_finish(CharBase *b) {
    memcpy(b->rest0.joint, b->j0, sizeof b->rest0.joint);
    memcpy(b->rest0.tail, b->jt0, sizeof b->rest0.tail);
    memcpy(b->rest0.land, b->l0, sizeof b->rest0.land);
    b->rest0.eye_radius = b->eye_r0;
    uint8_t *group = kly_alloc(b->nf ? b->nf : 1);
    char_field_groups(b->ftag, b->nf, group);
    char_field_free(b->field0);
    b->field0 = char_field_build(b->v0, b->quads, b->nf, group);
    char_base_derived_free(b); /* (made again from this template when asked for) */
    kly_free(group);
    base_transpose(b);
}

float char_young_height(const CharBase *b, float gender) {
    static const float at[MACRO_AXES] = { 0, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f };
    float f[MACRO_AXES][4];
    for (int a = 0; a < MACRO_AXES; ++a) char_macro_factors(a, a == MACRO_GENDER ? gender : at[a], f[a]);
    float y = b->l0[L_HEAD_TOP].y;
    for (uint32_t t = 0; t < b->nt; ++t)
        if (b->targets[t].kind == TK_MACRO) y += char_macro_weight(&b->targets[t], (const float(*)[4])f) * b->targets[t].dl[L_HEAD_TOP].y;
    return y;
}

/* ---- files ---- */

bool kly_char_base_save(const KlyCharBase *kb, KlyCharBytes *core, KlyCharBytes *anatomy, KlyCharBytes *young) {
    const CharBase *b = (const CharBase *)kb;
    if (!b) return false;
    if (anatomy) kly_vec_free(anatomy);
    if (young) kly_vec_free(young);
    return char_base2_save(b, core, b->has_anatomy ? anatomy : NULL, b->has_young ? young : NULL);
}

bool kly_char_base_write(const KlyCharBase *kb, const char *core_path, const char *anatomy_path, const char *young_path) {
    KlyCharBytes core = { 0 }, anat = { 0 }, young = { 0 };
    if (!kly_char_base_save(kb, core_path ? &core : NULL, anatomy_path ? &anat : NULL, young_path ? &young : NULL)) return false;
    bool ok = true;
    if (core_path) ok = kly_fs_write(core_path, core.data, core.len) && ok;
    if (anatomy_path && anat.len) ok = kly_fs_write(anatomy_path, anat.data, anat.len) && ok;
    if (young_path && young.len) ok = kly_fs_write(young_path, young.data, young.len) && ok;
    kly_vec_free(&core);
    kly_vec_free(&anat);
    kly_vec_free(&young);
    return ok;
}

KlyCharBase *kly_char_base_load(const void *data, size_t size) { return (KlyCharBase *)char_base2_load(data, size); }

KlyCharBase *kly_char_base_read(const char *path) {
    size_t size = 0;
    char *data = kly_fs_read(path, &size);
    if (!data) return NULL;
    KlyCharBase *b = kly_char_base_load(data, size);
    kly_free(data);
    return b;
}

/* The extra file of one kind (its magic) for b. */
static bool load_extra(KlyCharBase *kb, const void *data, size_t size, uint32_t magic) {
    CharBase *b = (CharBase *)kb;
    if (!b || !data || size < 4) return false;
    uint32_t m;
    memcpy(&m, data, 4);
    return m == magic && char_base2_load_extra(b, data, size);
}

bool kly_char_base_load_anatomy(KlyCharBase *b, const void *data, size_t size) {
    return load_extra(b, data, size, CHAR_KCA2_MAGIC);
}

bool kly_char_base_load_young(KlyCharBase *b, const void *data, size_t size) {
    return load_extra(b, data, size, CHAR_KCY2_MAGIC);
}

bool kly_char_base_has_anatomy(const KlyCharBase *b) { return b && ((const CharBase *)b)->has_anatomy; }
bool kly_char_base_has_young(const KlyCharBase *b) { return b && ((const CharBase *)b)->has_young; }
uint64_t kly_char_base_hash(const KlyCharBase *b) { return b ? ((const CharBase *)b)->hash : 0; }

void kly_char_base_info(const KlyCharBase *kb, KlyCharBaseInfo *out) {
    const CharBase *b = (const CharBase *)kb;
    memset(out, 0, sizeof *out);
    if (!b) return;
    out->vertex_count = b->nv;
    out->helper_count = b->nh;
    out->face_count = b->nf;
    out->triangle_count = 2 * b->nf;
    out->joint_count = J_COUNT;
    out->target_count = b->nt;
    out->anatomy_target_count = b->nt_anatomy;
    out->young_target_count = b->nt_young;
    out->source_hash = b->source_hash;
    out->version = KLY_CHAR_BASE_VERSION;
}

/* ---- finding the files ---- */

bool kly_char_base_find(const char *project_root, const char *install_dir, char *dir, size_t cap) {
    char buf[1024];
    const char *cand[3] = { NULL, NULL, install_dir };
    if (project_root && project_root[0]) {
        snprintf(buf, sizeof buf, "%s/.klyto/cooked/character", project_root);
        cand[0] = buf;
    }
    const char *env = getenv("KLY_CHAR_BASE_DIR");
    if (env && env[0]) cand[1] = env;
    for (int i = 0; i < 3; ++i) {
        if (!cand[i] || !cand[i][0]) continue;
        KlyStrBuf p = { 0 };
        kly_path_join(&p, cand[i], kly_char_base_file_names[0]);
        bool ok = kly_fs_exists(kly_sb_cstr(&p));
        kly_sb_free(&p);
        if (ok) {
            snprintf(dir, cap, "%s", cand[i]);
            return true;
        }
    }
    return false;
}
