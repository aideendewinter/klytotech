/* The base: generation, the binary base files and their validated readers.
 *
 * Core file ("KCB1"): template mesh, UVs, skin weights, skeleton,
 * landmarks, limb cut loops and the shape and expression targets. Anatomy
 * file ("KCA1"): the anatomy targets, tied to one core by its hash, read
 * only when a bake needs them. Little-endian, fixed field order: the same
 * base always gives the same bytes. Readers check every count and index,
 * so a truncated or corrupt file fails cleanly. */
#include "character_internal.h"
#include "kly/fs.h"

#include <math.h>
#include "kly/log.h"
#include "kly/serial.h"

#define CORE_MAGIC 0x3142434bu /* "KCB1" */
#define ANAT_MAGIC 0x3141434bu /* "KCA1" */

static void base_clear(CharBase *b) {
    kly_free(b->v0);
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
    char_field_free(b->field0);
    b->field0 = NULL;
    kly_free(b->chart_rect);
    kly_free(b->c0);
    char_sys_free(b);
}

void kly_char_base_free(KlyCharBase *kb) {
    CharBase *b = (CharBase *)kb;
    if (!b) return;
    base_clear(b);
    kly_free(b);
}

/* ---- writing ---- */

static void put_v3s(KlyBinWriter *w, const KlyVec3 *v, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) {
        kly_bin_f32(w, v[i].x);
        kly_bin_f32(w, v[i].y);
        kly_bin_f32(w, v[i].z);
    }
}

static void put_target(KlyBinWriter *w, const CharBase *b, const CharTarget *t) {
    kly_bin_str(w, t->name);
    kly_bin_u32(w, (uint32_t)(int32_t)t->param);
    kly_bin_u8(w, (uint8_t)t->side);
    kly_bin_u8(w, t->kind);
    kly_bin_f32(w, t->at);
    kly_bin_f32(w, t->deye);
    if (t->kind == TK_CORRECTIVE) {
        kly_bin_u8(w, t->drv_n);
        for (uint32_t k = 0; k < t->drv_n; ++k) {
            kly_bin_u8(w, (uint8_t)t->drv[k]);
            kly_bin_f32(w, t->drv_lo[k]);
            kly_bin_f32(w, t->drv_peak[k]);
            kly_bin_f32(w, t->drv_hi[k]);
        }
    }
    put_v3s(w, t->dj, J_COUNT);
    put_v3s(w, t->dl, L_COUNT);
    kly_bin_u32(w, t->count);
    for (uint32_t i = 0; i < t->count; ++i) kly_bin_u32(w, b->t_idx.data[t->first + i]);
    put_v3s(w, &b->t_d.data[t->first], t->count);
}

static void write_core(const CharBase *b, KlyBinWriter *w) {
    kly_bin_u32(w, CORE_MAGIC);
    kly_bin_u32(w, KLY_CHAR_BASE_VERSION);
    kly_bin_u64(w, b->seed);
    kly_bin_f32(w, b->variation);
    kly_bin_u32(w, J_COUNT);
    kly_bin_u32(w, L_COUNT);
    kly_bin_u32(w, b->nv);
    kly_bin_u32(w, b->nf);
    kly_bin_u32(w, b->nr);
    put_v3s(w, b->v0, b->nv);
    for (uint32_t i = 0; i < 4 * b->nf; ++i) kly_bin_u32(w, b->quads[i]);
    for (uint32_t f = 0; f < b->nf; ++f) {
        kly_bin_u8(w, b->ftag[f].part);
        kly_bin_u8(w, b->ftag[f].band);
        kly_bin_u32(w, b->ftag[f].flags);
        kly_bin_u8(w, b->f_chart[f]);
    }
    for (uint32_t v = 0; v < b->nv; ++v) {
        for (int k = 0; k < 4; ++k) kly_bin_u8(w, (uint8_t)b->sj[v][k]);
        for (int k = 0; k < 4; ++k) kly_bin_f32(w, b->sw[v][k]);
        kly_bin_u32(w, b->mirror[v]);
        kly_bin_u8(w, b->vfixed[v]);
    }
    for (uint32_t r = 0; r < b->nr; ++r) {
        kly_bin_u32(w, b->r_geo[r]);
        kly_bin_f32(w, b->r_uv[r].x);
        kly_bin_f32(w, b->r_uv[r].y);
    }
    for (uint32_t i = 0; i < 4 * b->nf; ++i) kly_bin_u32(w, b->corner_r[i]);
    put_v3s(w, b->j0, J_COUNT);
    put_v3s(w, b->jt0, J_COUNT);
    put_v3s(w, b->l0, L_COUNT);
    kly_bin_f32(w, b->eye_r0);
    for (int l = 0; l < CUT_COUNT; ++l) {
        kly_bin_u8(w, b->cut_band[l]);
        kly_bin_u32(w, b->loops[l].len);
        for (uint32_t i = 0; i < b->loops[l].len; ++i) kly_bin_u32(w, b->loops[l].data[i]);
    }
    kly_bin_u32(w, b->nt);
    for (uint32_t t = 0; t < b->nt; ++t) put_target(w, b, &b->targets[t]);
}

static void write_anatomy(const CharBase *b, KlyBinWriter *w) {
    kly_bin_u32(w, ANAT_MAGIC);
    kly_bin_u32(w, KLY_CHAR_BASE_VERSION);
    kly_bin_u64(w, b->hash);
    kly_bin_u32(w, b->nt_anatomy);
    for (uint32_t t = 0; t < b->nt_anatomy; ++t) put_target(w, b, &b->targets[b->nt + t]);
}

bool kly_char_base_save(const KlyCharBase *kb, KlyCharBytes *core, KlyCharBytes *anatomy) {
    const CharBase *b = (const CharBase *)kb;
    if (!b) return false;
    if (core) {
        KlyBinWriter w = { 0 };
        write_core(b, &w);
        kly_vec_free(core);
        core->data = w.bytes.data, core->len = w.bytes.len, core->cap = w.bytes.cap;
    }
    if (anatomy) {
        kly_vec_free(anatomy);
        if (b->has_anatomy) {
            KlyBinWriter w = { 0 };
            write_anatomy(b, &w);
            anatomy->data = w.bytes.data, anatomy->len = w.bytes.len, anatomy->cap = w.bytes.cap;
        }
    }
    return true;
}

bool kly_char_base_write(const KlyCharBase *kb, const char *core_path, const char *anatomy_path) {
    KlyCharBytes core = { 0 }, anat = { 0 };
    if (!kly_char_base_save(kb, core_path ? &core : NULL, anatomy_path ? &anat : NULL)) return false;
    bool ok = true;
    if (core_path) ok = kly_fs_write(core_path, core.data, core.len) && ok;
    if (anatomy_path && anat.len) ok = kly_fs_write(anatomy_path, anat.data, anat.len) && ok;
    kly_vec_free(&core);
    kly_vec_free(&anat);
    return ok;
}

/* ---- derived data ---- */

void base_finish(CharBase *b) {
    kly_free(b->vf_start);
    kly_free(b->vf_list);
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
    float sp[SP_COUNT];
    body_default_params(sp);
    body_eval(sp, &b->body0);
    memcpy(b->rest0.joint, b->body0.joint, sizeof b->rest0.joint);
    memcpy(b->rest0.tail, b->body0.tail, sizeof b->rest0.tail);
    memcpy(b->rest0.land, b->body0.land, sizeof b->rest0.land);
    b->rest0.eye_radius = b->body0.eye_radius;
    uint8_t *group = kly_alloc(b->nf ? b->nf : 1);
    char_field_groups(b->ftag, b->nf, group);
    char_field_free(b->field0);
    b->field0 = char_field_build(b->v0, b->quads, b->nf, group);
    kly_free(group);
    KlyBinWriter w = { 0 };
    write_core(b, &w);
    b->hash = kly_hash_bytes(w.bytes.data, w.bytes.len, 0x6b63686172626173ull);
    kly_bin_free(&w);
}

KlyCharBase *kly_char_base_generate(const KlyCharBaseDesc *desc) {
    CharBase *b = KLY_NEW(CharBase);
    base_build_template(b, desc);
    base_build_targets(b);
    base_build_expressions(b);
    if (desc && desc->anatomy) base_build_anatomy_targets(b);
    base_apply_variation(b);
    base_finish(b);
    return (KlyCharBase *)b;
}

/* ---- reading ---- */

typedef struct Rd {
    KlyBinReader r;
} Rd;

static bool get_v3s(KlyBinReader *r, KlyVec3 *v, uint32_t n) {
    for (uint32_t i = 0; i < n && !r->failed; ++i) {
        v[i].x = kly_bin_read_f32(r);
        v[i].y = kly_bin_read_f32(r);
        v[i].z = kly_bin_read_f32(r);
        if (!isfinite(v[i].x) || !isfinite(v[i].y) || !isfinite(v[i].z)) r->failed = true;
    }
    return !r->failed;
}

static bool get_target(KlyBinReader *r, CharBase *b, bool anatomy) {
    CharTarget t;
    memset(&t, 0, sizeof t);
    KlyStr name = kly_bin_read_str(r);
    if (r->failed || name.len == 0 || name.len >= sizeof t.name) return false;
    memcpy(t.name, name.ptr, name.len);
    int32_t param = (int32_t)kly_bin_read_u32(r);
    t.side = (int8_t)kly_bin_read_u8(r);
    t.kind = kly_bin_read_u8(r);
    t.at = kly_bin_read_f32(r);
    t.deye = kly_bin_read_f32(r);
    if (r->failed || param < -1 || param >= SP_COUNT || t.kind > TK_CORRECTIVE || !isfinite(t.at) || !isfinite(t.deye))
        return false;
    if (TK_IS_ANATOMY(t.kind) != anatomy) return false;
    if (t.kind == TK_CORRECTIVE) {
        t.drv_n = kly_bin_read_u8(r);
        if (r->failed || t.drv_n < 1 || t.drv_n > 2) return false;
        for (uint32_t k = 0; k < t.drv_n; ++k) {
            uint8_t e = kly_bin_read_u8(r);
            t.drv[k] = (int8_t)e;
            t.drv_lo[k] = kly_bin_read_f32(r);
            t.drv_peak[k] = kly_bin_read_f32(r);
            t.drv_hi[k] = kly_bin_read_f32(r);
            if (r->failed || e >= KLY_CHAR_EXPRESSION_COUNT || !isfinite(t.drv_lo[k]) || !isfinite(t.drv_peak[k]) || !isfinite(t.drv_hi[k]))
                return false;
        }
    }
    if (t.side < -1 || t.side > 1) return false;
    t.param = (int16_t)param;
    if (!get_v3s(r, t.dj, J_COUNT) || !get_v3s(r, t.dl, L_COUNT)) return false;
    uint32_t count = kly_bin_read_u32(r);
    if (r->failed || count > b->nv || (uint64_t)count * 16 > kly_bin_remaining(r)) return false;
    t.first = b->t_idx.len;
    t.count = count;
    uint32_t prev = 0;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t v = kly_bin_read_u32(r);
        if (r->failed || v >= b->nv || (i && v <= prev)) return false;
        prev = v;
        kly_vec_push(&b->t_idx, v);
    }
    for (uint32_t i = 0; i < count; ++i) {
        KlyVec3 d;
        if (!get_v3s(r, &d, 1)) return false;
        kly_vec_push(&b->t_d, d);
    }
    uint32_t total = b->nt + b->nt_anatomy;
    b->targets = kly_realloc(b->targets, sizeof(CharTarget) * (total + 1));
    b->targets[total] = t;
    if (anatomy) b->nt_anatomy++;
    else b->nt++;
    return true;
}

static bool read_core(CharBase *b, KlyBinReader *r) {
    if (kly_bin_read_u32(r) != CORE_MAGIC || kly_bin_read_u32(r) != KLY_CHAR_BASE_VERSION) return false;
    b->seed = kly_bin_read_u64(r);
    b->variation = kly_bin_read_f32(r);
    if (kly_bin_read_u32(r) != J_COUNT || kly_bin_read_u32(r) != L_COUNT) return false;
    b->nv = kly_bin_read_u32(r);
    b->nf = kly_bin_read_u32(r);
    b->nr = kly_bin_read_u32(r);
    if (r->failed || !b->nv || !b->nf || b->nv > 4000000 || b->nf > 4000000 || b->nr < b->nv || b->nr > 4 * b->nf)
        return false;
    /* sizes must fit in what is left before allocating */
    uint64_t need = (uint64_t)b->nv * (12 + 4 + 16 + 4 + 1) + (uint64_t)b->nf * (16 + 7 + 16) + (uint64_t)b->nr * 12;
    if (need > kly_bin_remaining(r)) return false;
    b->v0 = kly_alloc(sizeof(KlyVec3) * b->nv);
    if (!get_v3s(r, b->v0, b->nv)) return false;
    b->quads = kly_alloc(sizeof(uint32_t) * 4 * b->nf);
    for (uint32_t i = 0; i < 4 * b->nf; ++i) {
        b->quads[i] = kly_bin_read_u32(r);
        if (b->quads[i] >= b->nv) return false;
    }
    b->ftag = kly_alloc(sizeof(FaceTag) * b->nf);
    b->f_chart = kly_alloc(b->nf);
    for (uint32_t f = 0; f < b->nf; ++f) {
        b->ftag[f].part = kly_bin_read_u8(r);
        b->ftag[f].band = kly_bin_read_u8(r);
        uint32_t fl = kly_bin_read_u32(r);
        b->ftag[f].flags = (uint16_t)fl;
        b->f_chart[f] = kly_bin_read_u8(r);
        if (b->ftag[f].part >= G_COUNT || fl > 0xffff || b->f_chart[f] >= CH_COUNT) return false;
    }
    b->sj = kly_alloc(sizeof(*b->sj) * b->nv);
    b->sw = kly_alloc(sizeof(*b->sw) * b->nv);
    b->mirror = kly_alloc(sizeof(uint32_t) * b->nv);
    b->vfixed = kly_alloc(b->nv);
    for (uint32_t v = 0; v < b->nv; ++v) {
        float sum = 0;
        for (int k = 0; k < 4; ++k) {
            b->sj[v][k] = kly_bin_read_u8(r);
            if (b->sj[v][k] >= J_COUNT) return false;
        }
        for (int k = 0; k < 4; ++k) {
            b->sw[v][k] = kly_bin_read_f32(r);
            if (!(b->sw[v][k] >= 0 && b->sw[v][k] <= 1)) return false;
            sum += b->sw[v][k];
        }
        if (fabsf(sum - 1.0f) > 1e-3f) return false;
        b->mirror[v] = kly_bin_read_u32(r);
        b->vfixed[v] = kly_bin_read_u8(r);
        if (b->mirror[v] >= b->nv || b->vfixed[v] > 1) return false;
    }
    b->r_geo = kly_alloc(sizeof(uint32_t) * b->nr);
    b->r_uv = kly_alloc(sizeof(KlyVec2) * b->nr);
    for (uint32_t i = 0; i < b->nr; ++i) {
        b->r_geo[i] = kly_bin_read_u32(r);
        b->r_uv[i].x = kly_bin_read_f32(r);
        b->r_uv[i].y = kly_bin_read_f32(r);
        if (b->r_geo[i] >= b->nv || !(b->r_uv[i].x >= 0 && b->r_uv[i].x <= 1 && b->r_uv[i].y >= 0 && b->r_uv[i].y <= 1))
            return false;
    }
    b->corner_r = kly_alloc(sizeof(uint32_t) * 4 * b->nf);
    for (uint32_t i = 0; i < 4 * b->nf; ++i) {
        b->corner_r[i] = kly_bin_read_u32(r);
        if (b->corner_r[i] >= b->nr || b->r_geo[b->corner_r[i]] != b->quads[i]) return false;
    }
    if (!get_v3s(r, b->j0, J_COUNT) || !get_v3s(r, b->jt0, J_COUNT) || !get_v3s(r, b->l0, L_COUNT)) return false;
    b->eye_r0 = kly_bin_read_f32(r);
    if (!(b->eye_r0 > 0 && b->eye_r0 < 0.1f)) return false;
    for (int l = 0; l < CUT_COUNT; ++l) {
        b->cut_band[l] = kly_bin_read_u8(r);
        uint32_t n = kly_bin_read_u32(r);
        if (r->failed || n > b->nv || (uint64_t)n * 4 > kly_bin_remaining(r)) return false;
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t v = kly_bin_read_u32(r);
            if (v >= b->nv) return false;
            kly_vec_push(&b->loops[l], v);
        }
    }
    uint32_t nt = kly_bin_read_u32(r);
    if (r->failed || nt > 4096) return false;
    for (uint32_t t = 0; t < nt; ++t)
        if (!get_target(r, b, false)) return false;
    return !r->failed && kly_bin_remaining(r) == 0;
}

KlyCharBase *kly_char_base_load(const void *data, size_t size) {
    if (!data) return NULL;
    CharBase *b = KLY_NEW(CharBase);
    KlyBinReader r = kly_bin_reader(data, size);
    if (!read_core(b, &r)) {
        kly_log_warn("character base: invalid core file");
        kly_char_base_free((KlyCharBase *)b);
        return NULL;
    }
    base_finish(b);
    return (KlyCharBase *)b;
}

KlyCharBase *kly_char_base_read(const char *path) {
    size_t size = 0;
    char *data = kly_fs_read(path, &size);
    if (!data) return NULL;
    KlyCharBase *b = kly_char_base_load(data, size);
    kly_free(data);
    return b;
}

bool kly_char_base_load_anatomy(KlyCharBase *kb, const void *data, size_t size) {
    CharBase *b = (CharBase *)kb;
    if (!b || !data || b->has_anatomy) return false;
    KlyBinReader r = kly_bin_reader(data, size);
    if (kly_bin_read_u32(&r) != ANAT_MAGIC || kly_bin_read_u32(&r) != KLY_CHAR_BASE_VERSION) return false;
    if (kly_bin_read_u64(&r) != b->hash) return false;
    uint32_t n = kly_bin_read_u32(&r);
    if (r.failed || n > 64) return false;
    uint32_t keep_idx = b->t_idx.len, keep_nt = b->nt_anatomy;
    for (uint32_t t = 0; t < n; ++t)
        if (!get_target(&r, b, true)) goto fail;
    if (r.failed || kly_bin_remaining(&r) != 0) goto fail;
    b->has_anatomy = true;
    return true;
fail:
    b->t_idx.len = keep_idx;
    b->t_d.len = keep_idx;
    b->nt_anatomy = keep_nt;
    return false;
}

bool kly_char_base_has_anatomy(const KlyCharBase *b) { return b && ((const CharBase *)b)->has_anatomy; }
uint64_t kly_char_base_hash(const KlyCharBase *b) { return b ? ((const CharBase *)b)->hash : 0; }

void kly_char_base_info(const KlyCharBase *kb, KlyCharBaseInfo *out) {
    const CharBase *b = (const CharBase *)kb;
    memset(out, 0, sizeof *out);
    if (!b) return;
    out->vertex_count = b->nv;
    out->face_count = b->nf;
    out->triangle_count = 2 * b->nf;
    out->joint_count = J_COUNT;
    out->target_count = b->nt;
    out->anatomy_target_count = b->nt_anatomy;
    out->seed = b->seed;
    out->version = KLY_CHAR_BASE_VERSION;
}
