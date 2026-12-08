/* The MakeHuman-based base files (docs/character-formats.md): the KCB2
 * core, KCA2 anatomy and KCY2 young-age files, their writer and validated
 * readers, and the macro corners' weights.
 *
 * A file is a header and tagged chunks (u32 tag, u32 size, the bytes), in
 * a fixed order; unknown tags are skipped. Targets store their deltas as
 * int16 triples with a power-of-two quantum per target, over runs of
 * vertex indices. Little-endian, fixed field order: the same base always
 * gives the same bytes; readers check every count, index and float, so a
 * truncated or corrupt file fails cleanly and leaves no partial base. */
#include "character_internal.h"
#include "kly/log.h"
#include "kly/serial.h"

#include <math.h>
#include <string.h>

#define HASH_SEED 0x6b63686172626173ull
#define TAG(a, b, c, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 | (uint32_t)(d) << 24)

/* Chunks in file order. */
enum { C_TOPO, C_UV, C_SKEL, C_SKIN, C_COR, C_RING, C_TGTS, C_FIELD, C_SYSM, C_STEX, C_MHMAP, C_BFIT, C_COUNT };
static const uint32_t g_tags[C_COUNT] = {
    TAG('T', 'O', 'P', 'O'), TAG('U', 'V', ' ', ' '), TAG('S', 'K', 'E', 'L'), TAG('S', 'K', 'I', 'N'),
    TAG('C', 'O', 'R', ' '), TAG('R', 'I', 'N', 'G'), TAG('T', 'G', 'T', 'S'), TAG('F', 'I', 'L', 'D'),
    TAG('S', 'Y', 'S', 'M'), TAG('S', 'T', 'E', 'X'), TAG('M', 'H', 'M', 'P'), TAG('B', 'F', 'I', 'T'),
};

#define MAX_VERTS 4000000u
#define MAX_TARGETS 4096u

/* ---- macro corners ---- */

uint32_t char_macro_corner_count(int axis) {
    static const uint8_t n[MACRO_AXES] = { 2, 4, 3, 3, 3, 3 };
    return axis >= 0 && axis < MACRO_AXES ? n[axis] : 0;
}

void char_macro_factors(int axis, float x, float out[4]) {
    out[0] = out[1] = out[2] = out[3] = 0;
    x = cm_saturate(x);
    if (axis == MACRO_GENDER) {
        out[MACRO_GENDER_FEMALE] = 1.0f - x;
        out[MACRO_GENDER_MALE] = x;
    } else if (axis == MACRO_AGE) {
        /* baby 0, child 0.1875, young 0.5, old 1 */
        if (x < 0.1875f) {
            out[MACRO_AGE_CHILD] = x / 0.1875f;
            out[MACRO_AGE_BABY] = 1.0f - out[MACRO_AGE_CHILD];
        } else if (x < 0.5f) {
            out[MACRO_AGE_YOUNG] = (x - 0.1875f) / 0.3125f;
            out[MACRO_AGE_CHILD] = 1.0f - out[MACRO_AGE_YOUNG];
        } else {
            out[MACRO_AGE_OLD] = (x - 0.5f) / 0.5f;
            out[MACRO_AGE_YOUNG] = 1.0f - out[MACRO_AGE_OLD];
        }
    } else if (axis > MACRO_AGE && axis < MACRO_AXES) {
        if (x < 0.5f) {
            out[MACRO_LEVEL_AVG] = x / 0.5f;
            out[MACRO_LEVEL_MIN] = 1.0f - out[MACRO_LEVEL_AVG];
        } else {
            out[MACRO_LEVEL_MAX] = (x - 0.5f) / 0.5f;
            out[MACRO_LEVEL_AVG] = 1.0f - out[MACRO_LEVEL_MAX];
        }
    }
}

float char_macro_weight(const CharTarget *t, const float f[MACRO_AXES][4]) {
    float w = 1.0f;
    for (int a = 0; a < MACRO_AXES; ++a)
        if (t->macro[a] != MACRO_ANY) w *= f[a][t->macro[a] & 3];
    return w;
}

/* ---- quantisation ---- */

int char_quant_k(const KlyVec3 *d, uint32_t n) {
    float m = 0;
    for (uint32_t i = 0; i < n; ++i) {
        float c[3] = { fabsf(d[i].x), fabsf(d[i].y), fabsf(d[i].z) };
        for (int k = 0; k < 3; ++k)
            if (c[k] > m) m = c[k];
    }
    if (!(m > 0)) return 0;
    for (int k = CHAR_QUANT_K_MAX; k > CHAR_QUANT_K_MIN; --k)
        if (rintf(ldexpf(m, k)) <= 32767.0f) return k;
    return CHAR_QUANT_K_MIN;
}

int16_t char_quant(float x, int k) {
    float q = rintf(ldexpf(x, k));
    return (int16_t)(q > 32767.0f ? 32767.0f : q < -32767.0f ? -32767.0f : q);
}

/* ---- rings ---- */

const char *const char_ring_names[RING_COUNT] = {
    "cut_arm_l_root", "cut_arm_l_mid", "cut_arm_l_dist", "cut_arm_r_root", "cut_arm_r_mid", "cut_arm_r_dist",
    "cut_leg_l_root", "cut_leg_l_mid", "cut_leg_l_dist", "cut_leg_r_root", "cut_leg_r_mid", "cut_leg_r_dist",
    "neck",           "shoulder_l",    "shoulder_r",     "wrist_l",        "wrist_r",       "waist",
    "hip_l",          "hip_r",         "knee_l",         "knee_r",         "ankle_l",       "ankle_r",
    "head_top",       "ear_l",         "ear_r",          "sacrum",
};

int char_ring_find(const char *name) {
    for (int r = 0; r < RING_COUNT; ++r)
        if (name && strcmp(name, char_ring_names[r]) == 0) return r;
    return -1;
}

int char_ring_mirror(int r) {
    if (r < CUT_COUNT) return r < CUT_ARM_R_ROOT ? r + 3 : r < CUT_LEG_L_ROOT ? r - 3 : r < CUT_LEG_R_ROOT ? r + 3 : r - 3;
    static const int8_t pairs[][2] = { { RING_SHOULDER_L, RING_SHOULDER_R }, { RING_WRIST_L, RING_WRIST_R }, { RING_HIP_L, RING_HIP_R },
                                       { RING_KNEE_L, RING_KNEE_R },         { RING_ANKLE_L, RING_ANKLE_R }, { RING_EAR_L, RING_EAR_R } };
    for (size_t i = 0; i < sizeof pairs / sizeof pairs[0]; ++i)
        if (r == pairs[i][0] || r == pairs[i][1]) return r == pairs[i][0] ? pairs[i][1] : pairs[i][0];
    return r;
}

/* ---- writing ---- */

static void put_v3(KlyBinWriter *w, KlyVec3 v) {
    kly_bin_f32(w, v.x);
    kly_bin_f32(w, v.y);
    kly_bin_f32(w, v.z);
}

static void put_u16(KlyBinWriter *w, uint16_t v) {
    kly_bin_u8(w, (uint8_t)v);
    kly_bin_u8(w, (uint8_t)(v >> 8));
}

static uint32_t chunk_begin(KlyBinWriter *w, int c) {
    kly_bin_u32(w, g_tags[c]);
    return kly_bin_reserve_u32(w);
}

static void chunk_end(KlyBinWriter *w, uint32_t at) { kly_bin_patch_u32(w, at, w->bytes.len - at - 4); }

static bool put_target(KlyBinWriter *w, const CharBase *b, const CharTarget *t) {
    size_t nl = strnlen(t->name, sizeof t->name);
    if (nl == 0 || nl >= sizeof t->name) return false;
    kly_bin_u8(w, (uint8_t)nl);
    kly_bin_bytes(w, t->name, nl);
    put_u16(w, (uint16_t)t->param);
    kly_bin_u8(w, (uint8_t)t->side);
    kly_bin_u8(w, t->kind);
    kly_bin_f32(w, t->at);
    for (int a = 0; a < MACRO_AXES; ++a) kly_bin_u8(w, t->macro[a]);
    kly_bin_f32(w, t->deye);
    kly_bin_f32(w, t->jaw_rot);
    put_v3(w, t->jaw_t);
    for (int j = 0; j < J_COUNT; ++j) put_v3(w, t->dj[j]);
    for (int l = 0; l < L_COUNT; ++l) put_v3(w, t->dl[l]);
    if (t->kind == TK_CORRECTIVE) {
        kly_bin_u8(w, t->drv_n);
        for (uint32_t k = 0; k < t->drv_n && k < 2; ++k) {
            kly_bin_u8(w, (uint8_t)t->drv[k]);
            kly_bin_f32(w, t->drv_lo[k]);
            kly_bin_f32(w, t->drv_peak[k]);
            kly_bin_f32(w, t->drv_hi[k]);
        }
    }
    const uint32_t *idx = &b->t_idx.data[t->first];
    const KlyVec3 *d = &b->t_d.data[t->first];
    int k = char_quant_k(d, t->count);
    float m = 0;
    for (uint32_t i = 0; i < t->count; ++i) m = fmaxf(m, fmaxf(fabsf(d[i].x), fmaxf(fabsf(d[i].y), fabsf(d[i].z))));
    if (!isfinite(m) || rintf(ldexpf(m, k)) > 32767.0f) return false;
    kly_bin_u8(w, (uint8_t)(int8_t)k);
    /* the vertices whose delta survives quantisation, as runs */
    KlyVec(int16_t) q = { 0 };
    U32Vec keep = { 0 };
    for (uint32_t i = 0; i < t->count; ++i) {
        int16_t c[3] = { char_quant(d[i].x, k), char_quant(d[i].y, k), char_quant(d[i].z, k) };
        if (!c[0] && !c[1] && !c[2]) continue;
        if (keep.len && idx[i] <= keep.data[keep.len - 1]) {
            kly_vec_free(&q);
            kly_vec_free(&keep);
            return false; /* indices must ascend */
        }
        kly_vec_push(&keep, idx[i]);
        for (int c3 = 0; c3 < 3; ++c3) kly_vec_push(&q, c[c3]);
    }
    uint32_t runs = 0;
    for (uint32_t i = 0; i < keep.len; ++i)
        if (i == 0 || keep.data[i] != keep.data[i - 1] + 1) runs++;
    kly_bin_u32(w, runs);
    for (uint32_t i = 0; i < keep.len;) {
        uint32_t s = i;
        while (i + 1 < keep.len && keep.data[i + 1] == keep.data[i] + 1) i++;
        i++;
        kly_bin_u32(w, keep.data[s]);
        kly_bin_u32(w, i - s);
    }
    for (uint32_t i = 0; i < q.len; ++i) put_u16(w, (uint16_t)q.data[i]);
    kly_vec_free(&q);
    kly_vec_free(&keep);
    return true;
}

static bool put_targets(KlyBinWriter *w, const CharBase *b, uint32_t first, uint32_t n) {
    uint32_t at = chunk_begin(w, C_TGTS);
    kly_bin_u32(w, n);
    for (uint32_t t = 0; t < n; ++t)
        if (!put_target(w, b, &b->targets[first + t])) return false;
    chunk_end(w, at);
    return true;
}

/* The RING chunk, if the base has rings: the rings that have a loop, in
 * ring order. */
static void put_rings(KlyBinWriter *w, const CharBase *b) {
    uint32_t n = 0;
    for (int r = 0; r < RING_COUNT; ++r) n += b->rings[r].loop.len ? 1 : 0;
    if (!n) return;
    uint32_t at = chunk_begin(w, C_RING);
    kly_bin_u32(w, n);
    for (int r = 0; r < RING_COUNT; ++r) {
        const CharRing *g = &b->rings[r];
        if (!g->loop.len) continue;
        size_t nl = strlen(char_ring_names[r]);
        kly_bin_u8(w, (uint8_t)nl);
        kly_bin_bytes(w, char_ring_names[r], nl);
        kly_bin_u32(w, g->loop.len);
        for (uint32_t i = 0; i < g->loop.len; ++i) kly_bin_u32(w, g->loop.data[i]);
        kly_bin_u32(w, g->far.len);
        for (uint32_t i = 0; i < g->far.len; ++i) kly_bin_u32(w, g->far.data[i]);
    }
    chunk_end(w, at);
}

/* ---- system meshes (SYSM) ---- */

#define SYS_MAX_VERTS 200000u

void char_sys_free(CharBase *b) {
    if (!b->sys) return;
    for (int i = 0; i < SYS_COUNT; ++i) {
        CharSysMesh *m = &b->sys[i];
        kly_free(m->bind);
        kly_free(m->uv);
        kly_free(m->tri);
        kly_free(m->rest);
        kly_free(m->png);
    }
    kly_free(b->sys);
    b->sys = NULL;
}

void char_sys_rest(CharBase *b) {
    for (int i = 0; b->sys && i < SYS_COUNT; ++i) {
        CharSysMesh *m = &b->sys[i];
        kly_free(m->rest);
        m->rest = m->nv ? kly_alloc(sizeof(KlyVec3) * m->nv) : NULL;
        for (uint32_t v = 0; v < m->nv; ++v) m->rest[v] = attach_mhclo_eval(&m->bind[v], &m->scale, b->v0);
    }
}

#define STEX_MAX_BYTES (8u << 20)

/* The system meshes' textures: u32 n, then per mesh u8 id and the PNG's
 * u32 length and bytes. */
static void put_stex(KlyBinWriter *w, const CharBase *b) {
    uint32_t n = 0;
    for (int i = 0; b->sys && i < SYS_COUNT; ++i) n += b->sys[i].nv > 0 && b->sys[i].png_len > 0;
    if (!n) return;
    uint32_t at = chunk_begin(w, C_STEX);
    kly_bin_u32(w, n);
    for (int i = 0; i < SYS_COUNT; ++i) {
        const CharSysMesh *m = &b->sys[i];
        if (!m->nv || !m->png_len) continue;
        kly_bin_u8(w, (uint8_t)i);
        kly_bin_u32(w, m->png_len);
        kly_bin_bytes(w, m->png, m->png_len);
    }
    chunk_end(w, at);
}

static void put_sysm(KlyBinWriter *w, const CharBase *b) {
    uint32_t n = 0;
    for (int i = 0; b->sys && i < SYS_COUNT; ++i) n += b->sys[i].nv > 0;
    if (!n) return;
    uint32_t at = chunk_begin(w, C_SYSM);
    kly_bin_u32(w, n);
    for (int i = 0; i < SYS_COUNT; ++i) {
        const CharSysMesh *m = &b->sys[i];
        if (!m->nv) continue;
        kly_bin_u8(w, (uint8_t)i);
        kly_bin_u8(w, m->part_kind);
        kly_bin_u8(w, m->material);
        kly_bin_u8(w, 0);
        put_u16(w, m->joint);
        for (int k = 0; k < 3; ++k) {
            kly_bin_u32(w, m->scale.a[k]);
            kly_bin_u32(w, m->scale.b[k]);
            kly_bin_f32(w, m->scale.d0[k]);
        }
        kly_bin_u32(w, m->nv);
        for (uint32_t v = 0; v < m->nv; ++v) {
            const CharBind *bd = &m->bind[v];
            kly_bin_u32(w, bd->a);
            kly_bin_u32(w, bd->b);
            kly_bin_u32(w, bd->c);
            kly_bin_f32(w, bd->u);
            kly_bin_f32(w, bd->v);
            kly_bin_f32(w, bd->w);
            put_v3(w, bd->off);
            kly_bin_f32(w, m->uv[v].x);
            kly_bin_f32(w, m->uv[v].y);
        }
        kly_bin_u32(w, m->ntri);
        for (uint32_t i3 = 0; i3 < 3 * m->ntri; ++i3) kly_bin_u32(w, m->tri[i3]);
    }
    chunk_end(w, at);
}

/* The MakeHuman vertex map, if the base has one: u32 n (base.obj's
 * vertices), then per original vertex i32 its index here (-1: dropped). */
static void put_mhmap(KlyBinWriter *w, const CharBase *b) {
    if (!b->mh_map || !b->mh_no) return;
    uint32_t at = chunk_begin(w, C_MHMAP);
    kly_bin_u32(w, b->mh_no);
    for (uint32_t i = 0; i < b->mh_no; ++i) kly_bin_u32(w, (uint32_t)b->mh_map[i]);
    chunk_end(w, at);
}

#define BFIT_MAX_CORNERS 256u

/* The limb bend correctives' fitted shapes, if the base has them: u32
 * corners, u32 bends (CHAR_BEND_COUNT), then per corner its four macro
 * corner indices (u8) and per bend four f32. */
static void put_bfit(KlyBinWriter *w, const CharBase *b) {
    if (!b->bfit_n) return;
    uint32_t at = chunk_begin(w, C_BFIT);
    kly_bin_u32(w, b->bfit_n);
    kly_bin_u32(w, CHAR_BEND_COUNT);
    for (uint32_t k = 0; k < b->bfit_n; ++k) {
        for (int a = 0; a < 4; ++a) kly_bin_u8(w, b->bfit_corner[k][a]);
        for (uint32_t c = 0; c < CHAR_BEND_COUNT; ++c)
            for (int i = 0; i < 4; ++i) kly_bin_f32(w, b->bfit[k * CHAR_BEND_COUNT + c][i]);
    }
    chunk_end(w, at);
}

/* The core's hash (what wear and parts files are made against): its
 * bytes before the BFIT chunk (the last; the bend table, which neither
 * binds to, changes with the bake's fitting, not with the mesh). */
static uint64_t core_hash(const uint8_t *data, size_t size, size_t hashed) {
    return kly_hash_bytes(data, hashed < size ? hashed : size, HASH_SEED);
}

static bool write_core(const CharBase *b, KlyBinWriter *w, size_t *hashed) {
    uint32_t nvh = b->nv + b->nh;
    kly_bin_u32(w, CHAR_KCB2_MAGIC);
    kly_bin_u32(w, KLY_CHAR_BASE_VERSION);
    kly_bin_u64(w, b->source_hash);
    uint32_t at = chunk_begin(w, C_TOPO);
    kly_bin_u32(w, b->nv);
    kly_bin_u32(w, b->nh);
    kly_bin_u32(w, b->nf);
    for (uint32_t v = 0; v < nvh; ++v) put_v3(w, b->v0[v]);
    for (uint32_t i = 0; i < 4 * b->nf; ++i) kly_bin_u32(w, b->quads[i]);
    for (uint32_t f = 0; f < b->nf; ++f) {
        kly_bin_u8(w, b->ftag[f].part);
        kly_bin_u8(w, b->ftag[f].band);
        kly_bin_u32(w, b->ftag[f].flags);
    }
    for (uint32_t v = 0; v < b->nv; ++v) kly_bin_u32(w, b->mirror[v]);
    chunk_end(w, at);
    at = chunk_begin(w, C_UV);
    kly_bin_u32(w, b->nr);
    for (uint32_t r = 0; r < b->nr; ++r) {
        kly_bin_u32(w, b->r_geo[r]);
        kly_bin_f32(w, b->r_uv[r].x);
        kly_bin_f32(w, b->r_uv[r].y);
    }
    for (uint32_t i = 0; i < 4 * b->nf; ++i) kly_bin_u32(w, b->corner_r[i]);
    for (uint32_t f = 0; f < b->nf; ++f) kly_bin_u8(w, b->f_chart[f]);
    kly_bin_u32(w, b->chart_count);
    for (uint32_t c = 0; c < b->chart_count; ++c) {
        kly_bin_f32(w, b->chart_rect[c].u0);
        kly_bin_f32(w, b->chart_rect[c].v0);
        kly_bin_f32(w, b->chart_rect[c].u1);
        kly_bin_f32(w, b->chart_rect[c].v1);
    }
    chunk_end(w, at);
    at = chunk_begin(w, C_SKEL);
    for (int j = 0; j < J_COUNT; ++j) {
        put_v3(w, b->j0[j]);
        put_v3(w, b->jt0[j]);
    }
    for (int l = 0; l < L_COUNT; ++l) put_v3(w, b->l0[l]);
    kly_bin_f32(w, b->eye_r0);
    chunk_end(w, at);
    at = chunk_begin(w, C_SKIN);
    for (uint32_t v = 0; v < nvh; ++v) {
        for (int k = 0; k < 4; ++k) put_u16(w, b->sj[v][k]);
        for (int k = 0; k < 4; ++k) kly_bin_f32(w, b->sw[v][k]);
    }
    chunk_end(w, at);
    if (b->c0) {
        at = chunk_begin(w, C_COR);
        for (uint32_t v = 0; v < nvh; ++v) put_v3(w, b->c0[v]);
        chunk_end(w, at);
    }
    put_rings(w, b);
    if (!put_targets(w, b, 0, b->nt)) return false;
    put_sysm(w, b);
    put_stex(w, b);
    put_mhmap(w, b);
    *hashed = w->bytes.len;
    put_bfit(w, b);
    return true;
}

static void take(KlyCharBytes *out, KlyBinWriter *w) {
    kly_vec_free(out);
    out->data = w->bytes.data, out->len = w->bytes.len, out->cap = w->bytes.cap;
}

bool char_base2_save(const CharBase *b, KlyCharBytes *core, KlyCharBytes *anatomy, KlyCharBytes *young) {
    if (!b || b->nt + b->nt_anatomy + b->nt_young > MAX_TARGETS) return false;
    KlyBinWriter w = { 0 };
    size_t hashed = 0;
    if (!write_core(b, &w, &hashed)) {
        kly_bin_free(&w);
        return false;
    }
    uint64_t hash = core_hash(w.bytes.data, w.bytes.len, hashed);
    if (core) take(core, &w);
    else kly_bin_free(&w);
    for (int f = 0; f < 2; ++f) {
        KlyCharBytes *out = f ? young : anatomy;
        if (!out) continue;
        KlyBinWriter x = { 0 };
        kly_bin_u32(&x, f ? CHAR_KCY2_MAGIC : CHAR_KCA2_MAGIC);
        kly_bin_u32(&x, KLY_CHAR_BASE_VERSION);
        kly_bin_u64(&x, hash);
        uint32_t first = b->nt + (f ? b->nt_anatomy : 0), n = f ? b->nt_young : b->nt_anatomy;
        if (!put_targets(&x, b, first, n)) {
            kly_bin_free(&x);
            return false;
        }
        take(out, &x);
    }
    return true;
}

/* ---- reading ---- */

typedef struct Span {
    const uint8_t *p;
    uint32_t size;
    bool present;
} Span;

static bool read_chunks(KlyBinReader *r, Span out[C_COUNT]) {
    int last = -1;
    memset(out, 0, sizeof(Span) * C_COUNT);
    while (kly_bin_remaining(r)) {
        uint32_t tag = kly_bin_read_u32(r), size = kly_bin_read_u32(r);
        if (r->failed || size > kly_bin_remaining(r)) return false;
        const uint8_t *p = kly_bin_read_bytes(r, size);
        int c = -1;
        for (int i = 0; i < C_COUNT; ++i)
            if (g_tags[i] == tag) c = i;
        if (c < 0) continue; /* a later format's chunk */
        if (c <= last) return false;
        last = c;
        out[c] = (Span){ p, size, true };
    }
    return !r->failed;
}

static bool fin(float x, float lim) { return isfinite(x) && fabsf(x) <= lim; }

static bool get_v3(KlyBinReader *r, KlyVec3 *v, float lim) {
    v->x = kly_bin_read_f32(r);
    v->y = kly_bin_read_f32(r);
    v->z = kly_bin_read_f32(r);
    return !r->failed && fin(v->x, lim) && fin(v->y, lim) && fin(v->z, lim);
}

static uint16_t get_u16(KlyBinReader *r) {
    uint16_t lo = kly_bin_read_u8(r);
    return (uint16_t)(lo | (uint16_t)kly_bin_read_u8(r) << 8);
}

/* A target record into t (deltas appended to b's t_idx and t_d). kinds: the TK_*
 * bits this file may hold. */
static bool get_target(KlyBinReader *r, uint32_t nvh, uint32_t kinds, CharTarget *t, CharBase *b) {
    memset(t, 0, sizeof *t);
    uint8_t nl = kly_bin_read_u8(r);
    const char *name = kly_bin_read_bytes(r, nl);
    if (r->failed || nl == 0 || nl >= sizeof t->name || memchr(name, 0, nl)) return false;
    memcpy(t->name, name, nl);
    t->param = (int16_t)get_u16(r);
    t->side = (int8_t)kly_bin_read_u8(r);
    t->kind = kly_bin_read_u8(r);
    t->at = kly_bin_read_f32(r);
    for (int a = 0; a < MACRO_AXES; ++a) t->macro[a] = kly_bin_read_u8(r);
    t->deye = kly_bin_read_f32(r);
    t->jaw_rot = kly_bin_read_f32(r);
    if (r->failed || t->param < -1 || t->param >= SP_COUNT || t->side < -1 || t->side > 1 || t->kind > 31 ||
        !(kinds & (1u << t->kind)) || !fin(t->at, 1e6f) || !fin(t->deye, 1.0f) || !fin(t->jaw_rot, 10.0f))
        return false;
    bool macro = t->kind == TK_MACRO || t->kind == TK_ANATOMY_MACRO;
    for (int a = 0; a < MACRO_AXES; ++a)
        if (t->macro[a] != MACRO_ANY && (!macro || t->macro[a] >= char_macro_corner_count(a))) return false;
    if (!get_v3(r, &t->jaw_t, 10.0f)) return false;
    for (int j = 0; j < J_COUNT; ++j)
        if (!get_v3(r, &t->dj[j], 100.0f)) return false;
    for (int l = 0; l < L_COUNT; ++l)
        if (!get_v3(r, &t->dl[l], 100.0f)) return false;
    if (t->kind == TK_CORRECTIVE) {
        t->drv_n = kly_bin_read_u8(r);
        if (r->failed || t->drv_n < 1 || t->drv_n > 2) return false;
        for (uint32_t k = 0; k < t->drv_n; ++k) {
            uint8_t e = kly_bin_read_u8(r);
            t->drv[k] = (int8_t)e;
            t->drv_lo[k] = kly_bin_read_f32(r);
            t->drv_peak[k] = kly_bin_read_f32(r);
            t->drv_hi[k] = kly_bin_read_f32(r);
            if (r->failed || e >= KLY_CHAR_EXPRESSION_COUNT || !fin(t->drv_lo[k], 1e3f) || !fin(t->drv_peak[k], 1e3f) ||
                !fin(t->drv_hi[k], 1e3f))
                return false;
        }
    }
    int k = (int8_t)kly_bin_read_u8(r);
    uint32_t runs = kly_bin_read_u32(r);
    if (r->failed || k < CHAR_QUANT_K_MIN || k > CHAR_QUANT_K_MAX || runs > nvh || (uint64_t)runs * 8 > kly_bin_remaining(r))
        return false;
    t->first = b->t_idx.len;
    uint64_t end = 0;
    for (uint32_t i = 0; i < runs; ++i) {
        uint32_t s = kly_bin_read_u32(r), n = kly_bin_read_u32(r);
        if (r->failed || n == 0 || (i > 0 && s <= end) || (uint64_t)s + n > nvh) return false;
        end = (uint64_t)s + n;
        if ((uint64_t)t->count + n > nvh) return false;
        t->count += n;
        for (uint32_t v = s; v < s + n; ++v) kly_vec_push(&b->t_idx, v);
        t->nb += s < b->nv ? KLY_MIN(n, b->nv - s) : 0;
    }
    if ((uint64_t)t->count * 6 > kly_bin_remaining(r)) return false;
    float q = ldexpf(1.0f, -k);
    for (uint32_t i = 0; i < t->count; ++i) {
        int16_t c[3];
        for (int a = 0; a < 3; ++a) c[a] = (int16_t)get_u16(r);
        kly_vec_push(&b->t_d, kly_v3((float)c[0] * q, (float)c[1] * q, (float)c[2] * q));
    }
    return !r->failed;
}

/* The TGTS chunk's targets appended to the base after its `before` targets
 * (those after them move up). */
static bool read_targets(CharBase *b, Span s, uint32_t kinds, uint32_t before, uint32_t *added) {
    KlyBinReader r = kly_bin_reader(s.p, s.size);
    uint32_t n = kly_bin_read_u32(&r);
    uint32_t total = b->nt + b->nt_anatomy + b->nt_young;
    if (r.failed || n > MAX_TARGETS || total + n > MAX_TARGETS) return false;
    uint32_t keep_idx = b->t_idx.len;
    CharTarget *tmp = kly_alloc(sizeof(CharTarget) * (n ? n : 1));
    for (uint32_t t = 0; t < n; ++t)
        if (!get_target(&r, b->nv + b->nh, kinds, &tmp[t], b)) goto fail;
    if (r.failed || kly_bin_remaining(&r) != 0) goto fail;
    b->targets = kly_realloc(b->targets, sizeof(CharTarget) * (total + n + 1));
    memmove(&b->targets[before + n], &b->targets[before], sizeof(CharTarget) * (total - before));
    memcpy(&b->targets[before], tmp, sizeof(CharTarget) * n);
    kly_free(tmp);
    *added = n;
    return true;
fail:
    kly_free(tmp);
    b->t_idx.len = keep_idx;
    b->t_d.len = keep_idx;
    return false;
}

static bool read_topo(CharBase *b, Span s) {
    KlyBinReader r = kly_bin_reader(s.p, s.size);
    b->nv = kly_bin_read_u32(&r);
    b->nh = kly_bin_read_u32(&r);
    b->nf = kly_bin_read_u32(&r);
    if (r.failed || !b->nv || !b->nf || b->nv > MAX_VERTS || b->nh > MAX_VERTS || b->nf > MAX_VERTS) return false;
    uint32_t nvh = b->nv + b->nh;
    if (12 + (uint64_t)nvh * 12 + (uint64_t)b->nf * 22 + (uint64_t)b->nv * 4 != s.size) return false;
    b->v0 = kly_alloc(sizeof(KlyVec3) * nvh);
    for (uint32_t v = 0; v < nvh; ++v)
        if (!get_v3(&r, &b->v0[v], 100.0f)) return false;
    b->quads = kly_alloc(sizeof(uint32_t) * 4 * b->nf);
    for (uint32_t f = 0; f < b->nf; ++f) {
        uint32_t *q = &b->quads[4 * f];
        for (int k = 0; k < 4; ++k) {
            q[k] = kly_bin_read_u32(&r);
            if (q[k] >= b->nv) return false;
        }
        if (q[0] == q[1] || q[0] == q[2] || q[0] == q[3] || q[1] == q[2] || q[1] == q[3] || q[2] == q[3]) return false;
    }
    b->ftag = kly_alloc(sizeof(FaceTag) * b->nf);
    for (uint32_t f = 0; f < b->nf; ++f) {
        b->ftag[f].part = kly_bin_read_u8(&r);
        b->ftag[f].band = kly_bin_read_u8(&r);
        uint32_t fl = kly_bin_read_u32(&r);
        if (b->ftag[f].part >= G_COUNT || fl > 0xffff) return false;
        b->ftag[f].flags = (uint16_t)fl;
    }
    b->mirror = kly_alloc(sizeof(uint32_t) * b->nv);
    for (uint32_t v = 0; v < b->nv; ++v) {
        b->mirror[v] = kly_bin_read_u32(&r);
        if (b->mirror[v] >= b->nv) return false;
    }
    for (uint32_t v = 0; v < b->nv; ++v) {
        uint32_t m = b->mirror[v];
        KlyVec3 a = b->v0[v], c = b->v0[m];
        if (b->mirror[m] != v || c.x != -a.x || c.y != a.y || c.z != a.z) return false;
    }
    return !r.failed && kly_bin_remaining(&r) == 0;
}

static bool read_uv(CharBase *b, Span s) {
    KlyBinReader r = kly_bin_reader(s.p, s.size);
    b->nr = kly_bin_read_u32(&r);
    if (r.failed || !b->nr || b->nr > 4 * b->nf) return false;
    uint64_t fixed = 4 + (uint64_t)b->nr * 12 + (uint64_t)b->nf * 17 + 4;
    if (fixed > s.size) return false;
    b->r_geo = kly_alloc(sizeof(uint32_t) * b->nr);
    b->r_uv = kly_alloc(sizeof(KlyVec2) * b->nr);
    for (uint32_t i = 0; i < b->nr; ++i) {
        b->r_geo[i] = kly_bin_read_u32(&r);
        b->r_uv[i].x = kly_bin_read_f32(&r);
        b->r_uv[i].y = kly_bin_read_f32(&r);
        if (b->r_geo[i] >= b->nv || !(b->r_uv[i].x >= 0 && b->r_uv[i].x <= 1 && b->r_uv[i].y >= 0 && b->r_uv[i].y <= 1))
            return false;
    }
    b->corner_r = kly_alloc(sizeof(uint32_t) * 4 * b->nf);
    for (uint32_t i = 0; i < 4 * b->nf; ++i) {
        b->corner_r[i] = kly_bin_read_u32(&r);
        if (b->corner_r[i] >= b->nr || b->r_geo[b->corner_r[i]] != b->quads[i]) return false;
    }
    b->f_chart = kly_alloc(b->nf);
    for (uint32_t f = 0; f < b->nf; ++f) b->f_chart[f] = kly_bin_read_u8(&r);
    b->chart_count = kly_bin_read_u32(&r);
    if (r.failed || !b->chart_count || b->chart_count > 256 || fixed + (uint64_t)b->chart_count * 16 != s.size) return false;
    for (uint32_t f = 0; f < b->nf; ++f)
        if (b->f_chart[f] >= b->chart_count) return false;
    b->chart_rect = kly_alloc(sizeof(ChartRect) * b->chart_count);
    for (uint32_t c = 0; c < b->chart_count; ++c) {
        ChartRect *cr = &b->chart_rect[c];
        cr->u0 = kly_bin_read_f32(&r);
        cr->v0 = kly_bin_read_f32(&r);
        cr->u1 = kly_bin_read_f32(&r);
        cr->v1 = kly_bin_read_f32(&r);
        if (!fin(cr->u0, 1) || !fin(cr->v0, 1) || !fin(cr->u1, 1) || !fin(cr->v1, 1) || cr->u1 < cr->u0 || cr->v1 < cr->v0)
            return false;
    }
    return !r.failed && kly_bin_remaining(&r) == 0;
}

static bool read_skel(CharBase *b, Span s) {
    KlyBinReader r = kly_bin_reader(s.p, s.size);
    if (s.size != (uint32_t)(J_COUNT * 24 + L_COUNT * 12 + 4)) return false;
    for (int j = 0; j < J_COUNT; ++j)
        if (!get_v3(&r, &b->j0[j], 100.0f) || !get_v3(&r, &b->jt0[j], 100.0f)) return false;
    for (int l = 0; l < L_COUNT; ++l)
        if (!get_v3(&r, &b->l0[l], 100.0f)) return false;
    b->eye_r0 = kly_bin_read_f32(&r);
    return !r.failed && b->eye_r0 > 0 && b->eye_r0 < 0.1f;
}

static bool read_skin(CharBase *b, Span s) {
    uint32_t nvh = b->nv + b->nh;
    if ((uint64_t)nvh * 24 != s.size) return false;
    KlyBinReader r = kly_bin_reader(s.p, s.size);
    b->sj = kly_alloc(sizeof(*b->sj) * nvh);
    b->sw = kly_alloc(sizeof(*b->sw) * nvh);
    for (uint32_t v = 0; v < nvh; ++v) {
        for (int k = 0; k < 4; ++k) {
            b->sj[v][k] = get_u16(&r);
            if (b->sj[v][k] >= J_COUNT) return false;
        }
        float sum = 0;
        for (int k = 0; k < 4; ++k) {
            float x = b->sw[v][k] = kly_bin_read_f32(&r);
            if (!(x >= 0 && x <= 1) || (k && x > b->sw[v][k - 1])) return false;
            sum += x;
        }
        if (fabsf(sum - 1.0f) > 1e-3f) return false;
    }
    return !r.failed;
}

/* Whether body vertices a and b share a quad edge (vs: vertex -> faces). */
static bool quad_edge(const CharBase *b, const uint32_t *vs, const uint32_t *vl, uint32_t a, uint32_t c) {
    for (uint32_t i = vs[a]; i < vs[a + 1]; ++i) {
        const uint32_t *q = &b->quads[4 * vl[i]];
        for (int k = 0; k < 4; ++k)
            if (q[k] == a && (q[(k + 1) & 3] == c || q[(k + 3) & 3] == c)) return true;
    }
    return false;
}

/* The RING chunk: rings of other names are skipped; a known one appears
 * at most once, its loop closed and simple along quad edges, its far side
 * ascending faces. The cut rings also give the limb cut loops. */
static bool read_rings(CharBase *b, Span s) {
    KlyBinReader r = kly_bin_reader(s.p, s.size);
    uint32_t n = kly_bin_read_u32(&r);
    if (r.failed || n > 4 * RING_COUNT) return false;
    uint32_t *vs = kly_calloc(b->nv + 1, sizeof(uint32_t)), *vl = kly_alloc(sizeof(uint32_t) * 4 * b->nf);
    uint32_t *fill = kly_calloc(b->nv + 1, sizeof(uint32_t));
    uint8_t *seen = kly_calloc(b->nv, 1);
    for (uint32_t i = 0; i < 4 * b->nf; ++i) vs[b->quads[i] + 1]++;
    for (uint32_t v = 0; v < b->nv; ++v) vs[v + 1] += vs[v];
    for (uint32_t i = 0; i < 4 * b->nf; ++i) vl[vs[b->quads[i]] + fill[b->quads[i]]++] = i / 4;
    bool ok = true;
    for (uint32_t k = 0; ok && k < n; ++k) {
        uint8_t nl = kly_bin_read_u8(&r);
        const char *nm = kly_bin_read_bytes(&r, nl);
        char name[CHAR_RING_NAME_MAX] = { 0 };
        if (r.failed || nl == 0 || nl >= CHAR_RING_NAME_MAX || memchr(nm, 0, nl)) {
            ok = false;
            break;
        }
        memcpy(name, nm, nl);
        int id = char_ring_find(name);
        uint32_t len = kly_bin_read_u32(&r);
        if (r.failed || len < 3 || len > b->nv || (uint64_t)len * 4 > kly_bin_remaining(&r) ||
            (id >= 0 && b->rings[id].loop.len)) {
            ok = false;
            break;
        }
        CharRing tmp = { 0 }, *g = id >= 0 ? &b->rings[id] : &tmp;
        for (uint32_t i = 0; ok && i < len; ++i) {
            uint32_t v = kly_bin_read_u32(&r);
            ok = v < b->nv && !seen[v];
            if (ok) {
                seen[v] = 1;
                kly_vec_push(&g->loop, v);
            }
        }
        for (uint32_t i = 0; i < g->loop.len; ++i) seen[g->loop.data[i]] = 0;
        for (uint32_t i = 0; ok && i < len; ++i) ok = quad_edge(b, vs, vl, g->loop.data[i], g->loop.data[(i + 1) % len]);
        uint32_t m = ok ? kly_bin_read_u32(&r) : 0;
        if (r.failed || m > b->nf || (uint64_t)m * 4 > kly_bin_remaining(&r)) ok = false;
        for (uint32_t i = 0; ok && i < m; ++i) {
            uint32_t f = kly_bin_read_u32(&r);
            ok = f < b->nf && (!i || f > g->far.data[i - 1]);
            if (ok) kly_vec_push(&g->far, f);
        }
        kly_vec_free(&tmp.loop);
        kly_vec_free(&tmp.far);
    }
    kly_free(vs);
    kly_free(vl);
    kly_free(fill);
    kly_free(seen);
    if (!ok || r.failed || kly_bin_remaining(&r)) return false;
    for (int c = 0; c < CUT_COUNT; ++c) {
        kly_vec_clear(&b->loops[c]);
        for (uint32_t i = 0; i < b->rings[c].loop.len; ++i) kly_vec_push(&b->loops[c], b->rings[c].loop.data[i]);
        b->cut_band[c] = (uint8_t)(1 + c % 3);
    }
    return true;
}

/* COR: a finite centre per body and helper vertex; one on a single joint
 * is its own position. */
static bool read_cor(CharBase *b, Span s) {
    uint32_t nvh = b->nv + b->nh;
    if ((uint64_t)nvh * 12 != s.size) return false;
    KlyBinReader r = kly_bin_reader(s.p, s.size);
    b->c0 = kly_alloc(sizeof(KlyVec3) * nvh);
    for (uint32_t v = 0; v < nvh; ++v) {
        if (!get_v3(&r, &b->c0[v], 100.0f)) return false;
        KlyVec3 c = b->c0[v], p = b->v0[v];
        if (!(b->sw[v][1] > 0) && (c.x != p.x || c.y != p.y || c.z != p.z)) return false;
    }
    return !r.failed;
}

static bool read_sysm(CharBase *b, Span s) {
    KlyBinReader r = kly_bin_reader(s.p, s.size);
    uint32_t nvh = b->nv + b->nh, n = kly_bin_read_u32(&r);
    if (r.failed || n == 0 || n > SYS_COUNT) return false;
    b->sys = kly_calloc(SYS_COUNT, sizeof(CharSysMesh));
    int last = -1;
    for (uint32_t i = 0; i < n; ++i) {
        int id = kly_bin_read_u8(&r);
        if (r.failed || id <= last || id >= SYS_COUNT) return false;
        last = id;
        CharSysMesh *m = &b->sys[id];
        m->part_kind = kly_bin_read_u8(&r);
        m->material = kly_bin_read_u8(&r);
        uint8_t pad = kly_bin_read_u8(&r);
        m->joint = get_u16(&r);
        if (r.failed || pad || m->part_kind > PART_TONGUE || m->material >= MAT_COUNT || m->joint >= J_COUNT) return false;
        for (int k = 0; k < 3; ++k) {
            m->scale.a[k] = kly_bin_read_u32(&r);
            m->scale.b[k] = kly_bin_read_u32(&r);
            m->scale.d0[k] = kly_bin_read_f32(&r);
            if (r.failed || m->scale.a[k] >= nvh || m->scale.b[k] >= nvh || !fin(m->scale.d0[k], 10.0f) || m->scale.d0[k] < 0)
                return false;
        }
        uint32_t nv = kly_bin_read_u32(&r);
        if (r.failed || nv == 0 || nv > SYS_MAX_VERTS || (uint64_t)nv * 44 > kly_bin_remaining(&r)) return false;
        m->bind = kly_alloc(sizeof(CharBind) * nv);
        m->uv = kly_alloc(sizeof(KlyVec2) * nv);
        m->nv = nv;
        for (uint32_t v = 0; v < nv; ++v) {
            CharBind *bd = &m->bind[v];
            memset(bd, 0, sizeof *bd);
            bd->kind = BIND_MHCLO;
            bd->a = kly_bin_read_u32(&r);
            bd->b = kly_bin_read_u32(&r);
            bd->c = kly_bin_read_u32(&r);
            bd->u = kly_bin_read_f32(&r);
            bd->v = kly_bin_read_f32(&r);
            bd->w = kly_bin_read_f32(&r);
            bool ok = get_v3(&r, &bd->off, 1.0f);
            m->uv[v].x = kly_bin_read_f32(&r);
            m->uv[v].y = kly_bin_read_f32(&r);
            if (!ok || r.failed || bd->a >= nvh || bd->b >= nvh || bd->c >= nvh || !fin(bd->u, 2.0f) || !fin(bd->v, 2.0f) ||
                !fin(bd->w, 2.0f) || !fin(m->uv[v].x, 16.0f) || !fin(m->uv[v].y, 16.0f))
                return false;
        }
        uint32_t nt = kly_bin_read_u32(&r);
        if (r.failed || nt == 0 || nt > 4 * SYS_MAX_VERTS || (uint64_t)nt * 12 > kly_bin_remaining(&r)) return false;
        m->tri = kly_alloc(sizeof(uint32_t) * 3 * nt);
        m->ntri = nt;
        for (uint32_t i3 = 0; i3 < 3 * nt; ++i3) {
            m->tri[i3] = kly_bin_read_u32(&r);
            if (r.failed || m->tri[i3] >= nv) return false;
        }
    }
    if (r.failed || kly_bin_remaining(&r) != 0) return false;
    char_sys_rest(b);
    return true;
}

static bool read_stex(CharBase *b, Span s) {
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
    KlyBinReader r = kly_bin_reader(s.p, s.size);
    uint32_t n = kly_bin_read_u32(&r);
    if (r.failed || n == 0 || n > SYS_COUNT || !b->sys) return false;
    int last = -1;
    for (uint32_t i = 0; i < n; ++i) {
        int id = kly_bin_read_u8(&r);
        uint32_t len = kly_bin_read_u32(&r);
        if (r.failed || id <= last || id >= SYS_COUNT || !b->sys[id].nv || len < 8 || len > STEX_MAX_BYTES) return false;
        last = id;
        const uint8_t *p = kly_bin_read_bytes(&r, len);
        if (r.failed || !p || memcmp(p, sig, 8) != 0) return false;
        CharSysMesh *m = &b->sys[id];
        m->png = kly_alloc(len);
        memcpy(m->png, p, len);
        m->png_len = len;
    }
    return !r.failed && kly_bin_remaining(&r) == 0;
}

/* The MHMAP chunk: every entry -1 or a body or helper vertex, each of
 * those named at most once. */
static bool read_mhmap(CharBase *b, Span s) {
    KlyBinReader r = kly_bin_reader(s.p, s.size);
    uint32_t n = kly_bin_read_u32(&r), nvh = b->nv + b->nh;
    if (r.failed || n == 0 || n > MAX_VERTS || kly_bin_remaining(&r) != (size_t)n * 4) return false;
    int32_t *map = kly_alloc(sizeof(int32_t) * n);
    uint8_t *used = kly_calloc(nvh ? nvh : 1, 1);
    bool ok = true;
    for (uint32_t i = 0; ok && i < n; ++i) {
        map[i] = (int32_t)kly_bin_read_u32(&r);
        ok = map[i] == -1 || (map[i] >= 0 && (uint32_t)map[i] < nvh && !used[map[i]]);
        if (ok && map[i] >= 0) used[map[i]] = 1;
    }
    kly_free(used);
    if (!ok || r.failed) {
        kly_free(map);
        return false;
    }
    b->mh_map = map, b->mh_no = n;
    return true;
}

/* A BFIT chunk: one for another bend table (its bend count not ours) is
 * left unread (the bakes fit their own). */
static bool read_bfit(CharBase *b, Span s) {
    static const int axis[4] = { MACRO_GENDER, MACRO_AGE, MACRO_MUSCLE, MACRO_WEIGHT };
    KlyBinReader r = kly_bin_reader(s.p, s.size);
    uint32_t n = kly_bin_read_u32(&r), nb = kly_bin_read_u32(&r);
    if (r.failed || n == 0 || n > BFIT_MAX_CORNERS) return false;
    if (nb != CHAR_BEND_COUNT) return true;
    if (kly_bin_remaining(&r) != (size_t)n * (4 + 16 * CHAR_BEND_COUNT)) return false;
    uint8_t (*corner)[4] = kly_alloc(sizeof *corner * n);
    float (*f)[4] = kly_alloc(sizeof *f * n * CHAR_BEND_COUNT);
    bool ok = true;
    for (uint32_t k = 0; ok && k < n; ++k) {
        for (int a = 0; a < 4; ++a) {
            corner[k][a] = kly_bin_read_u8(&r);
            ok = ok && corner[k][a] < char_macro_corner_count(axis[a]);
        }
        for (uint32_t c = 0; ok && c < CHAR_BEND_COUNT; ++c)
            for (int i = 0; i < 4; ++i) {
                float x = kly_bin_read_f32(&r);
                f[k * CHAR_BEND_COUNT + c][i] = x;
                ok = ok && fin(x, 1e6f) && x >= 0;
            }
    }
    if (!ok || r.failed) {
        kly_free(corner);
        kly_free(f);
        return false;
    }
    b->bfit_n = n, b->bfit_corner = corner, b->bfit = f;
    return true;
}

/* Derived data of a loaded KCB2 base. */
static void finish(CharBase *b, const void *data, size_t size, size_t hashed) {
    b->vf_start = kly_calloc(b->nv + 1, sizeof(uint32_t));
    for (uint32_t f = 0; f < b->nf; ++f)
        for (int k = 0; k < 4; ++k) b->vf_start[b->quads[4 * f + k] + 1]++;
    for (uint32_t v = 0; v < b->nv; ++v) b->vf_start[v + 1] += b->vf_start[v];
    b->vf_list = kly_alloc(sizeof(uint32_t) * (4 * b->nf + 1));
    uint32_t *fill = kly_calloc(b->nv + 1, sizeof(uint32_t));
    for (uint32_t f = 0; f < b->nf; ++f)
        for (int k = 0; k < 4; ++k) {
            uint32_t v = b->quads[4 * f + k];
            b->vf_list[b->vf_start[v] + fill[v]++] = f;
        }
    kly_free(fill);
    /* fixed: the vertices inside the analytic surfaces (all their faces
     * the eye sockets', the mouth's inside or the nostrils') */
    b->vfixed = kly_calloc(b->nv, 1);
    for (uint32_t v = 0; v < b->nv; ++v) {
        bool fixed = b->vf_start[v + 1] > b->vf_start[v];
        for (uint32_t i = b->vf_start[v]; fixed && i < b->vf_start[v + 1]; ++i)
            fixed = (b->ftag[b->vf_list[i]].flags & FL_ANALYTIC) != 0;
        b->vfixed[v] = fixed;
    }
    b->hash = core_hash(data, size, hashed);
    base_finish(b);
}

#define CORE_KINDS ((1u << TK_SHAPE) | (1u << TK_EXPRESSION) | (1u << TK_CORRECTIVE) | (1u << TK_MACRO))
#define ANAT_KINDS                                                                                                \
    ((1u << TK_ANATOMY_CHEST) | (1u << TK_ANATOMY_SHAPE) | (1u << TK_ANATOMY_DETAIL) | (1u << TK_ANATOMY_VULVA) | \
     (1u << TK_ANATOMY_MACRO))
#define YOUNG_KINDS (1u << TK_MACRO)

CharBase *char_base2_load(const void *data, size_t size) {
    if (!data) return NULL;
    CharBase *b = KLY_NEW(CharBase);
    KlyBinReader r = kly_bin_reader(data, size);
    Span c[C_COUNT];
    uint32_t added = 0;
    bool ok = kly_bin_read_u32(&r) == CHAR_KCB2_MAGIC && kly_bin_read_u32(&r) == KLY_CHAR_BASE_VERSION;
    b->source_hash = kly_bin_read_u64(&r);
    ok = ok && !r.failed && read_chunks(&r, c) && c[C_TOPO].present && c[C_UV].present && c[C_SKEL].present &&
         c[C_SKIN].present && c[C_TGTS].present;
    ok = ok && read_topo(b, c[C_TOPO]) && read_uv(b, c[C_UV]) && read_skel(b, c[C_SKEL]) && read_skin(b, c[C_SKIN]);
    ok = ok && (!c[C_COR].present || read_cor(b, c[C_COR]));
    ok = ok && (!c[C_RING].present || read_rings(b, c[C_RING]));
    ok = ok && (!c[C_SYSM].present || read_sysm(b, c[C_SYSM]));
    ok = ok && (!c[C_STEX].present || read_stex(b, c[C_STEX]));
    ok = ok && (!c[C_MHMAP].present || read_mhmap(b, c[C_MHMAP]));
    ok = ok && (!c[C_BFIT].present || read_bfit(b, c[C_BFIT]));
    /* FIELD: not written (the field is built from the body on load) */
    ok = ok && read_targets(b, c[C_TGTS], CORE_KINDS, 0, &added);
    if (!ok) {
        kly_log_warn("character base: invalid KCB2 core file");
        kly_char_base_free((KlyCharBase *)b);
        return NULL;
    }
    b->nt = added;
    /* (the hash stops at the BFIT chunk: its tag and size before it) */
    finish(b, data, size, c[C_BFIT].present ? (size_t)(c[C_BFIT].p - (const uint8_t *)data) - 8 : size);
    return b;
}

bool char_base2_load_extra(CharBase *b, const void *data, size_t size) {
    if (!b || !data) return false;
    KlyBinReader r = kly_bin_reader(data, size);
    uint32_t magic = kly_bin_read_u32(&r);
    bool young = magic == CHAR_KCY2_MAGIC;
    if ((magic != CHAR_KCA2_MAGIC && !young) || kly_bin_read_u32(&r) != KLY_CHAR_BASE_VERSION) return false;
    if (kly_bin_read_u64(&r) != b->hash || r.failed || (young ? b->has_young : b->has_anatomy)) return false;
    Span c[C_COUNT];
    if (!read_chunks(&r, c) || !c[C_TGTS].present) return false;
    for (int i = 0; i < C_COUNT; ++i)
        if (i != C_TGTS && c[i].present) return false;
    uint32_t added = 0;
    if (young) {
        if (!read_targets(b, c[C_TGTS], YOUNG_KINDS, b->nt + b->nt_anatomy + b->nt_young, &added)) return false;
        b->nt_young += added;
        b->has_young = true;
    } else {
        if (!read_targets(b, c[C_TGTS], ANAT_KINDS, b->nt + b->nt_anatomy, &added)) return false;
        b->nt_anatomy += added;
        b->has_anatomy = true;
    }
    base_transpose(b);
    return true;
}
