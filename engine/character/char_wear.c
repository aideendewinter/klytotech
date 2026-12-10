/* Authored wear files (wear/<id>.kwear, "KCW1"; docs/character-formats.md):
 * the whole item for the bake, as klyto-charbase converts it from a
 * MakeHuman .mhclo asset. The library (char_library.c) reads only the
 * header and META; this reads and validates the rest:
 *   VERT  u32 n; per vertex u32 a, b, c, f32 wa, wb, wc, f32x3 offset
 *         (BIND_MHCLO onto base vertices), f32 u, v
 *   SCAL  per axis u32 a, b, f32 d0 (the offsets' reference distances)
 *   TRIS  u32 count, then 3 * count vertex indices
 *   HIDE  the body faces the item hides, as index runs
 * in that order after META; unknown chunks are skipped. */
#include "character_internal.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/serial.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define TAG_(a, b, c, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 | (uint32_t)(d) << 24)
enum { W_VERT, W_SCAL, W_TRIS, W_HIDE, W_COUNT };
static const uint32_t g_wtags[W_COUNT] = { TAG_('V', 'E', 'R', 'T'), TAG_('S', 'C', 'A', 'L'), TAG_('T', 'R', 'I', 'S'),
                                           TAG_('H', 'I', 'D', 'E') };
#define WEAR_MAX_VERTS 1000000u
/* MakeHuman fits some items with weights well outside their triangle
 * (extrapolated: up to about 5 in the system package) */
#define WEAR_MAX_WEIGHT 64.0f

void char_wear_free(CharWear *w) {
    if (!w) return;
    kly_free(w->bind);
    kly_free(w->uv);
    kly_free(w->weld);
    kly_free(w->tri);
    kly_free(w->hide);
    kly_free(w);
}

/* ---- writing ---- */

static uint32_t chunk_begin(KlyBinWriter *w, int c) {
    kly_bin_u32(w, g_wtags[c]);
    return kly_bin_reserve_u32(w);
}

static void chunk_end(KlyBinWriter *w, uint32_t at) { kly_bin_patch_u32(w, at, w->bytes.len - at - 4); }

void char_wear_write(const CharWear *w, KlyStrBuf *out) {
    kly_char_wear_write_head(&w->desc, out);
    KlyBinWriter b = { 0 };
    uint32_t at = chunk_begin(&b, W_VERT);
    kly_bin_u32(&b, w->nv);
    for (uint32_t i = 0; i < w->nv; ++i) {
        const CharBind *bd = &w->bind[i];
        kly_bin_u32(&b, bd->a);
        kly_bin_u32(&b, bd->b);
        kly_bin_u32(&b, bd->c);
        kly_bin_f32(&b, bd->u);
        kly_bin_f32(&b, bd->v);
        kly_bin_f32(&b, bd->w);
        kly_bin_f32(&b, bd->off.x);
        kly_bin_f32(&b, bd->off.y);
        kly_bin_f32(&b, bd->off.z);
        kly_bin_f32(&b, w->uv[i].x);
        kly_bin_f32(&b, w->uv[i].y);
    }
    chunk_end(&b, at);
    at = chunk_begin(&b, W_SCAL);
    for (int k = 0; k < 3; ++k) {
        kly_bin_u32(&b, w->scale.a[k]);
        kly_bin_u32(&b, w->scale.b[k]);
        kly_bin_f32(&b, w->scale.d0[k]);
    }
    chunk_end(&b, at);
    at = chunk_begin(&b, W_TRIS);
    kly_bin_u32(&b, w->ntri);
    for (uint32_t i = 0; i < 3 * w->ntri; ++i) kly_bin_u32(&b, w->tri[i]);
    chunk_end(&b, at);
    at = chunk_begin(&b, W_HIDE);
    uint32_t runs = 0;
    for (uint32_t i = 0; i < w->nhide; ++i)
        if (i == 0 || w->hide[i] != w->hide[i - 1] + 1) runs++;
    kly_bin_u32(&b, runs);
    for (uint32_t i = 0; i < w->nhide;) {
        uint32_t s = i;
        while (i + 1 < w->nhide && w->hide[i + 1] == w->hide[i] + 1) i++;
        i++;
        kly_bin_u32(&b, w->hide[s]);
        kly_bin_u32(&b, i - s);
    }
    chunk_end(&b, at);
    kly_sb_append(out, (KlyStr){ (const char *)b.bytes.data, b.bytes.len });
    kly_bin_free(&b);
}

/* ---- reading ---- */

static bool fin(float x, float lim) { return isfinite(x) && fabsf(x) <= lim; }

static bool read_vert(CharWear *w, KlyBinReader *r, uint32_t nvh) {
    uint32_t n = kly_bin_read_u32(r);
    if (r->failed || n == 0 || n > WEAR_MAX_VERTS || (uint64_t)n * 44 != kly_bin_remaining(r)) return false;
    w->nv = n;
    w->bind = kly_calloc(n, sizeof(CharBind));
    w->uv = kly_alloc(sizeof(KlyVec2) * n);
    for (uint32_t i = 0; i < n; ++i) {
        CharBind *bd = &w->bind[i];
        bd->kind = BIND_MHCLO;
        bd->a = kly_bin_read_u32(r);
        bd->b = kly_bin_read_u32(r);
        bd->c = kly_bin_read_u32(r);
        bd->u = kly_bin_read_f32(r);
        bd->v = kly_bin_read_f32(r);
        bd->w = kly_bin_read_f32(r);
        bd->off.x = kly_bin_read_f32(r);
        bd->off.y = kly_bin_read_f32(r);
        bd->off.z = kly_bin_read_f32(r);
        w->uv[i].x = kly_bin_read_f32(r);
        w->uv[i].y = kly_bin_read_f32(r);
        if (r->failed || bd->a >= nvh || bd->b >= nvh || bd->c >= nvh || !fin(bd->u, WEAR_MAX_WEIGHT) || !fin(bd->v, WEAR_MAX_WEIGHT) || !fin(bd->w, WEAR_MAX_WEIGHT) ||
            !fin(bd->off.x, 1) || !fin(bd->off.y, 1) || !fin(bd->off.z, 1) || !fin(w->uv[i].x, 16) || !fin(w->uv[i].y, 16))
            return false;
    }
    return true;
}

static bool read_scal(CharWear *w, KlyBinReader *r, uint32_t nvh) {
    if (kly_bin_remaining(r) != 36) return false;
    for (int k = 0; k < 3; ++k) {
        w->scale.a[k] = kly_bin_read_u32(r);
        w->scale.b[k] = kly_bin_read_u32(r);
        w->scale.d0[k] = kly_bin_read_f32(r);
        if (w->scale.a[k] >= nvh || w->scale.b[k] >= nvh || !fin(w->scale.d0[k], 10) || w->scale.d0[k] < 0) return false;
    }
    return !r->failed;
}

static bool read_tris(CharWear *w, KlyBinReader *r) {
    uint32_t n = kly_bin_read_u32(r);
    if (r->failed || n == 0 || (uint64_t)n * 12 != kly_bin_remaining(r)) return false;
    w->ntri = n;
    w->tri = kly_alloc(sizeof(uint32_t) * 3 * n);
    for (uint32_t i = 0; i < 3 * n; ++i) {
        w->tri[i] = kly_bin_read_u32(r);
        if (w->tri[i] >= w->nv) return false;
    }
    return !r->failed;
}

static bool read_hide(CharWear *w, KlyBinReader *r, uint32_t nf) {
    uint32_t runs = kly_bin_read_u32(r);
    if (r->failed || runs > nf || (uint64_t)runs * 8 != kly_bin_remaining(r)) return false;
    U32Vec h = { 0 };
    uint64_t end = 0;
    for (uint32_t i = 0; i < runs; ++i) {
        uint32_t s = kly_bin_read_u32(r), n = kly_bin_read_u32(r);
        if (r->failed || n == 0 || (i && s <= end) || (uint64_t)s + n > nf) {
            kly_vec_free(&h);
            return false;
        }
        end = (uint64_t)s + n;
        for (uint32_t f = s; f < s + n; ++f) kly_vec_push(&h, f);
    }
    w->nhide = h.len;
    w->hide = h.data;
    return true;
}

typedef struct BindAt {
    CharBind bd;
    uint32_t i;
} BindAt;

static int cmp_bind_at(const void *pa, const void *pb) {
    const BindAt *a = pa, *b = pb;
    int c = memcmp(&a->bd, &b->bd, sizeof(CharBind));
    return c ? c : (a->i > b->i) - (a->i < b->i);
}

/* weld: vertices with the same binding (an OBJ vertex split at UV seams)
 * share the first's index. */
static void make_weld(CharWear *w) {
    w->weld = kly_alloc(sizeof(uint32_t) * w->nv);
    BindAt *o = kly_alloc(sizeof(BindAt) * w->nv);
    for (uint32_t i = 0; i < w->nv; ++i) o[i].bd = w->bind[i], o[i].i = i;
    qsort(o, w->nv, sizeof(BindAt), cmp_bind_at);
    for (uint32_t i = 0; i < w->nv;) {
        uint32_t s = i;
        while (i < w->nv && memcmp(&o[i].bd, &o[s].bd, sizeof(CharBind)) == 0) i++;
        for (uint32_t k = s; k < i; ++k) w->weld[o[k].i] = o[s].i; /* the lowest index: first after the sort */
    }
    kly_free(o);
}

CharWear *char_wear_load(const void *data, size_t size, uint64_t core_hash, uint32_t nvh, uint32_t nf, const char **why) {
    const char *dummy = NULL;
    if (!why) why = &dummy;
    *why = NULL;
    CharWear *w = KLY_NEW(CharWear);
    size_t body = 0;
    if (!char_wear_read_head(data, size, &w->desc, &body, why)) goto fail;
    if (core_hash && w->desc.core_hash != core_hash) {
        *why = "built for another core base";
        goto fail;
    }
    KlyBinReader r = kly_bin_reader((const uint8_t *)data + body, size - body);
    int last = -1;
    bool seen[W_COUNT] = { false, false, false, false };
    while (kly_bin_remaining(&r)) {
        uint32_t tag = kly_bin_read_u32(&r), n = kly_bin_read_u32(&r);
        if (r.failed || n > kly_bin_remaining(&r)) {
            *why = "truncated chunk";
            goto fail;
        }
        KlyBinReader c = kly_bin_reader(kly_bin_read_bytes(&r, n), n);
        int k = -1;
        for (int i = 0; i < W_COUNT; ++i)
            if (g_wtags[i] == tag) k = i;
        if (k < 0) continue;
        if (k <= last) {
            *why = "chunks out of order";
            goto fail;
        }
        last = k;
        seen[k] = true;
        bool ok = k == W_VERT ? read_vert(w, &c, nvh)
                : k == W_SCAL ? read_scal(w, &c, nvh)
                : k == W_TRIS ? w->nv && read_tris(w, &c)
                              : read_hide(w, &c, nf);
        if (!ok || c.failed || kly_bin_remaining(&c)) {
            *why = "bad geometry chunk";
            goto fail;
        }
    }
    if (!seen[W_VERT] || !seen[W_SCAL] || !seen[W_TRIS]) {
        *why = "missing geometry";
        goto fail;
    }
    make_weld(w);
    return w;
fail:
    if (!*why) *why = "invalid";
    char_wear_free(w);
    return NULL;
}

CharWear *char_wear_read(const char *path, uint64_t core_hash, uint32_t nvh, uint32_t nf) {
    size_t n = 0;
    char *d = kly_fs_read(path, &n);
    const char *why = "can't be read";
    CharWear *w = d ? char_wear_load(d, n, core_hash, nvh, nf, &why) : NULL;
    kly_free(d);
    if (!w) kly_log_warn("character wear: %s not loaded: %s", path, why);
    return w;
}

/* ---- skin ---- */

void char_wear_skin(const CharBase *b, const CharBind *bd, CharSkinW *out) {
    uint16_t j[12];
    float s[12];
    int m = 0;
    const uint32_t v[3] = { bd->a, bd->b, bd->c };
    const float wt[3] = { bd->u, bd->v, bd->w };
    for (int i = 0; i < 3; ++i)
        for (int k = 0; k < 4; ++k) {
            float x = b->sw[v[i]][k] * wt[i];
            if (!(x > 0)) continue;
            uint16_t jj = b->sj[v[i]][k];
            int at = -1;
            for (int q = 0; q < m; ++q)
                if (j[q] == jj) at = q;
            if (at < 0) j[m] = jj, s[m] = 0, at = m++;
            s[at] += x;
        }
    memset(out, 0, sizeof *out);
    float total = 0;
    for (int k = 0; k < 4; ++k) {
        int best = -1;
        for (int q = 0; q < m; ++q)
            if (s[q] > 0 && (best < 0 || s[q] > s[best] || (s[q] == s[best] && j[q] < j[best]))) best = q;
        if (best < 0) break;
        out->j[k] = j[best];
        out->w[k] = s[best];
        total += s[best];
        s[best] = -1;
    }
    if (total > 0)
        for (int k = 0; k < 4; ++k) out->w[k] /= total;
    else
        out->j[0] = (uint16_t)J_HEAD, out->w[0] = 1;
}
