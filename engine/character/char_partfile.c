/* Compiled part files (parts/<id>.kpb, "KCP2"; docs/character-formats.md):
 * the whole part for the bake. The library (char_library.c) reads only the
 * header and META; this reads and validates the rest:
 *   VERT  u32 n; per vertex u8 type: 0 a seam alias (u32 body vertex),
 *         1 a binding, 2 two bindings and f32 the second's weight (the
 *         vertex at their mix, the weight in (0, 1)); then f32 u, v
 *   TRIS  u32 count, then 3 * count part vertex indices
 *   SKIN  per vertex u16 joint[4], f32 weight[4] (optional)
 *   BONE  u32 n; per bone its name, i16 parent, head and tail bindings,
 *         u8 chain (optional)
 *   JOVR  u32 n; per override u16 joint, head and tail bindings (optional)
 *   TGTS  u8 count; per target u8 parameter, u32 n, then n times u32
 *         vertex and f32x3 delta (optional)
 * in that order after META; unknown chunks are skipped. A binding is
 * u32 a, b, c (body vertices), f32 u, v (b's and c's weights) and f32x3
 * offset (along the triangle's normal, its first edge and their cross
 * product, template metres). */
#include "character_internal.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/serial.h"

#include <math.h>
#include <string.h>

#define TAG_(a, b, c, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 | (uint32_t)(d) << 24)
enum { P_VERT, P_TRIS, P_SKIN, P_BONE, P_JOVR, P_TGTS, P_TOWN, P_COUNT };
static const uint32_t g_ptags[P_COUNT] = { TAG_('V', 'E', 'R', 'T'), TAG_('T', 'R', 'I', 'S'), TAG_('S', 'K', 'I', 'N'),
                                           TAG_('B', 'O', 'N', 'E'), TAG_('J', 'O', 'V', 'R'), TAG_('T', 'G', 'T', 'S'),
                                           TAG_('T', 'O', 'W', 'N') };
#define PART_MAX_VERTS 1000000u
#define PART_MAX_WEIGHT 64.0f
#define PART_MAX_OFFSET 1.0f
#define BIND_BYTES 32u

void char_part_free(CharPartFile *p) {
    if (!p) return;
    kly_free(p->bind);
    kly_free(p->bind2);
    kly_free(p->blend);
    kly_free(p->uv);
    kly_free(p->weld);
    kly_free(p->tri);
    kly_free(p->skin);
    kly_free(p->bone);
    kly_free(p->jovr);
    for (uint32_t i = 0; p->tgt && i < p->ntgt; ++i) {
        kly_free(p->tgt[i].idx);
        kly_free(p->tgt[i].d);
    }
    kly_free(p->tgt);
    kly_free(p);
}

/* ---- writing ---- */

static uint32_t chunk_begin(KlyBinWriter *w, int c) {
    kly_bin_u32(w, g_ptags[c]);
    return kly_bin_reserve_u32(w);
}

static void chunk_end(KlyBinWriter *w, uint32_t at) { kly_bin_patch_u32(w, at, w->bytes.len - at - 4); }

static void put_u16(KlyBinWriter *w, uint16_t v) {
    kly_bin_u8(w, (uint8_t)(v & 0xff));
    kly_bin_u8(w, (uint8_t)(v >> 8));
}

static void put_bind(KlyBinWriter *w, const CharBind *bd) {
    kly_bin_u32(w, bd->a);
    kly_bin_u32(w, bd->b);
    kly_bin_u32(w, bd->c);
    kly_bin_f32(w, bd->u);
    kly_bin_f32(w, bd->v);
    kly_bin_f32(w, bd->off.x);
    kly_bin_f32(w, bd->off.y);
    kly_bin_f32(w, bd->off.z);
}

static void put_name(KlyBinWriter *w, const char *s) {
    size_t n = strnlen(s, CHAR_PART_BONE_NAME_MAX - 1);
    kly_bin_u8(w, (uint8_t)n);
    kly_bin_bytes(w, s, n);
}

void char_part_write(const CharPartFile *p, KlyStrBuf *out) {
    kly_char_part_write_head(&p->desc, out);
    KlyBinWriter b = { 0 };
    uint32_t at = chunk_begin(&b, P_VERT);
    kly_bin_u32(&b, p->nv);
    for (uint32_t i = 0; i < p->nv; ++i) {
        const CharBind *bd = &p->bind[i];
        if (bd->kind == BIND_VERTEX) {
            kly_bin_u8(&b, 0);
            kly_bin_u32(&b, bd->a);
        } else if (p->blend && p->blend[i] > 0) {
            kly_bin_u8(&b, 2);
            put_bind(&b, bd);
            put_bind(&b, &p->bind2[i]);
            kly_bin_f32(&b, p->blend[i]);
        } else {
            kly_bin_u8(&b, 1);
            put_bind(&b, bd);
        }
        kly_bin_f32(&b, p->uv[i].x);
        kly_bin_f32(&b, p->uv[i].y);
    }
    chunk_end(&b, at);
    at = chunk_begin(&b, P_TRIS);
    kly_bin_u32(&b, p->ntri);
    for (uint32_t i = 0; i < 3 * p->ntri; ++i) kly_bin_u32(&b, p->tri[i]);
    chunk_end(&b, at);
    if (p->skin) {
        at = chunk_begin(&b, P_SKIN);
        for (uint32_t i = 0; i < p->nv; ++i) {
            for (int k = 0; k < 4; ++k) put_u16(&b, p->skin[i].j[k]);
            for (int k = 0; k < 4; ++k) kly_bin_f32(&b, p->skin[i].w[k]);
        }
        chunk_end(&b, at);
    }
    if (p->nbone) {
        at = chunk_begin(&b, P_BONE);
        kly_bin_u32(&b, p->nbone);
        for (uint32_t i = 0; i < p->nbone; ++i) {
            const CharPartBone *bn = &p->bone[i];
            put_name(&b, bn->name);
            put_u16(&b, (uint16_t)(int16_t)bn->parent);
            put_bind(&b, &bn->head);
            put_bind(&b, &bn->tail);
            kly_bin_u8(&b, bn->chain);
        }
        chunk_end(&b, at);
    }
    if (p->njovr) {
        at = chunk_begin(&b, P_JOVR);
        kly_bin_u32(&b, p->njovr);
        for (uint32_t i = 0; i < p->njovr; ++i) {
            put_u16(&b, p->jovr[i].joint);
            put_bind(&b, &p->jovr[i].head);
            put_bind(&b, &p->jovr[i].tail);
        }
        chunk_end(&b, at);
    }
    if (p->ntgt) {
        at = chunk_begin(&b, P_TGTS);
        kly_bin_u8(&b, (uint8_t)p->ntgt);
        for (uint32_t i = 0; i < p->ntgt; ++i) {
            const CharPartTarget *t = &p->tgt[i];
            kly_bin_u8(&b, t->param);
            kly_bin_u32(&b, t->n);
            for (uint32_t k = 0; k < t->n; ++k) {
                kly_bin_u32(&b, t->idx[k]);
                kly_bin_f32(&b, t->d[k].x);
                kly_bin_f32(&b, t->d[k].y);
                kly_bin_f32(&b, t->d[k].z);
            }
        }
        chunk_end(&b, at);
    }
    if (p->own_n && p->own_n < p->ntri) {
        at = chunk_begin(&b, P_TOWN);
        kly_bin_u32(&b, p->ntri - p->own_n);
        chunk_end(&b, at);
    }
    kly_sb_append(out, (KlyStr){ (const char *)b.bytes.data, b.bytes.len });
    kly_bin_free(&b);
}

/* ---- reading ---- */

static bool fin(float x, float lim) { return isfinite(x) && fabsf(x) <= lim; }

static uint16_t get_u16(KlyBinReader *r) {
    uint16_t lo = kly_bin_read_u8(r), hi = kly_bin_read_u8(r);
    return (uint16_t)(lo | hi << 8);
}

static bool get_bind(KlyBinReader *r, CharBind *bd, uint32_t nv) {
    memset(bd, 0, sizeof *bd);
    bd->kind = BIND_TRIANGLE;
    bd->a = kly_bin_read_u32(r);
    bd->b = kly_bin_read_u32(r);
    bd->c = kly_bin_read_u32(r);
    bd->u = kly_bin_read_f32(r);
    bd->v = kly_bin_read_f32(r);
    bd->off.x = kly_bin_read_f32(r);
    bd->off.y = kly_bin_read_f32(r);
    bd->off.z = kly_bin_read_f32(r);
    return !r->failed && bd->a < nv && bd->b < nv && bd->c < nv && bd->a != bd->b && bd->b != bd->c && bd->a != bd->c &&
           fin(bd->u, PART_MAX_WEIGHT) && fin(bd->v, PART_MAX_WEIGHT) && fin(bd->off.x, PART_MAX_OFFSET) &&
           fin(bd->off.y, PART_MAX_OFFSET) && fin(bd->off.z, PART_MAX_OFFSET);
}

static bool read_vert(CharPartFile *p, KlyBinReader *r, uint32_t nv) {
    uint32_t n = kly_bin_read_u32(r);
    /* (at least 13 bytes a vertex) */
    if (r->failed || n == 0 || n > PART_MAX_VERTS || (uint64_t)n * 13 > kly_bin_remaining(r)) return false;
    p->nv = n;
    p->bind = kly_calloc(n, sizeof(CharBind));
    p->uv = kly_alloc(sizeof(KlyVec2) * n);
    for (uint32_t i = 0; i < n; ++i) {
        CharBind *bd = &p->bind[i];
        uint8_t type = kly_bin_read_u8(r);
        if (type == 0) {
            bd->kind = BIND_VERTEX;
            bd->a = kly_bin_read_u32(r);
            if (r->failed || bd->a >= nv) return false;
        } else if (type == 2) {
            if (!p->bind2) p->bind2 = kly_calloc(n, sizeof(CharBind)), p->blend = kly_calloc(n, sizeof(float));
            if (!get_bind(r, bd, nv) || !get_bind(r, &p->bind2[i], nv)) return false;
            p->blend[i] = kly_bin_read_f32(r);
            if (r->failed || !(p->blend[i] > 0 && p->blend[i] < 1)) return false;
        } else if (type != 1 || !get_bind(r, bd, nv))
            return false;
        p->uv[i].x = kly_bin_read_f32(r);
        p->uv[i].y = kly_bin_read_f32(r);
        if (r->failed || !fin(p->uv[i].x, 16) || !fin(p->uv[i].y, 16)) return false;
    }
    return true;
}

static bool read_town(CharPartFile *p, KlyBinReader *r) {
    uint32_t first = kly_bin_read_u32(r);
    if (r->failed || first == 0 || first >= p->ntri) return false;
    p->own_n = p->ntri - first;
    return true;
}

static bool read_tris(CharPartFile *p, KlyBinReader *r) {
    uint32_t n = kly_bin_read_u32(r);
    if (r->failed || n == 0 || (uint64_t)n * 12 != kly_bin_remaining(r)) return false;
    p->ntri = n;
    p->tri = kly_alloc(sizeof(uint32_t) * 3 * n);
    for (uint32_t i = 0; i < 3 * n; ++i) {
        p->tri[i] = kly_bin_read_u32(r);
        if (p->tri[i] >= p->nv) return false;
    }
    for (uint32_t t = 0; t < n; ++t) {
        const uint32_t *q = &p->tri[3 * t];
        if (q[0] == q[1] || q[1] == q[2] || q[0] == q[2]) return false;
    }
    return !r->failed;
}

static bool read_skin(CharPartFile *p, KlyBinReader *r) {
    if ((uint64_t)p->nv * 24 != kly_bin_remaining(r)) return false;
    p->skin = kly_calloc(p->nv, sizeof(CharSkinW));
    for (uint32_t i = 0; i < p->nv; ++i) {
        CharSkinW *s = &p->skin[i];
        float sum = 0;
        for (int k = 0; k < 4; ++k) s->j[k] = get_u16(r);
        for (int k = 0; k < 4; ++k) {
            s->w[k] = kly_bin_read_f32(r);
            if (!fin(s->w[k], 1) || s->w[k] < 0) return false;
            sum += s->w[k];
        }
        if (!(sum > 0)) return false;
        for (int k = 0; k < 4; ++k) s->w[k] /= sum;
    }
    return !r->failed;
}

static bool read_name(KlyBinReader *r, char *dst) {
    uint8_t n = kly_bin_read_u8(r);
    const char *s = kly_bin_read_bytes(r, n);
    if (r->failed || !s || n == 0 || n >= CHAR_PART_BONE_NAME_MAX) return false;
    for (uint8_t i = 0; i < n; ++i)
        if ((unsigned char)s[i] <= ' ' || (unsigned char)s[i] >= 0x7f) return false;
    memcpy(dst, s, n);
    memset(dst + n, 0, CHAR_PART_BONE_NAME_MAX - n);
    return true;
}

static bool read_bone(CharPartFile *p, KlyBinReader *r, uint32_t nv) {
    uint32_t n = kly_bin_read_u32(r);
    if (r->failed || n == 0 || n > CHAR_PART_BONES_MAX) return false;
    p->nbone = n;
    p->bone = kly_calloc(n, sizeof(CharPartBone));
    for (uint32_t i = 0; i < n; ++i) {
        CharPartBone *bn = &p->bone[i];
        if (!read_name(r, bn->name)) return false;
        for (uint32_t k = 0; k < i; ++k)
            if (!strcmp(p->bone[k].name, bn->name)) return false;
        for (int j = 0; j < J_COUNT; ++j)
            if (!strcmp(char_joint_names[j], bn->name)) return false;
        bn->parent = (int16_t)get_u16(r);
        if (bn->parent < 0 || bn->parent >= J_COUNT + (int32_t)i) return false;
        if (!get_bind(r, &bn->head, nv) || !get_bind(r, &bn->tail, nv)) return false;
        bn->chain = kly_bin_read_u8(r);
        if (r->failed) return false;
    }
    /* a chain: its bones one after another, each the next one's parent,
     * one run per id, at most CHAR_PART_CHAIN_BONES long */
    for (uint32_t i = 0; i < n; ++i) {
        uint8_t ch = p->bone[i].chain;
        if (ch == CHAR_PART_NO_CHAIN) continue;
        bool first = i == 0 || p->bone[i - 1].chain != ch;
        if (first) {
            for (uint32_t k = 0; k < i; ++k)
                if (p->bone[k].chain == ch) return false;
            uint32_t len = 0;
            while (i + len < n && p->bone[i + len].chain == ch) len++;
            if (len > CHAR_PART_CHAIN_BONES) return false;
        } else if (p->bone[i].parent != J_COUNT + (int32_t)i - 1)
            return false;
    }
    return true;
}

static bool read_jovr(CharPartFile *p, KlyBinReader *r, uint32_t nv) {
    uint32_t n = kly_bin_read_u32(r);
    if (r->failed || n == 0 || n > CHAR_PART_JOVR_MAX) return false;
    p->njovr = n;
    p->jovr = kly_calloc(n, sizeof(CharPartJovr));
    for (uint32_t i = 0; i < n; ++i) {
        CharPartJovr *o = &p->jovr[i];
        o->joint = get_u16(r);
        if (r->failed || o->joint >= J_COUNT) return false;
        for (uint32_t k = 0; k < i; ++k)
            if (p->jovr[k].joint == o->joint) return false;
        if (!get_bind(r, &o->head, nv) || !get_bind(r, &o->tail, nv)) return false;
    }
    return true;
}

static bool read_tgts(CharPartFile *p, KlyBinReader *r) {
    uint32_t n = kly_bin_read_u8(r);
    if (r->failed || n == 0 || n > KLY_CHAR_PART_PARAMS) return false;
    p->ntgt = n;
    p->tgt = kly_calloc(n, sizeof(CharPartTarget));
    for (uint32_t i = 0; i < n; ++i) {
        CharPartTarget *t = &p->tgt[i];
        t->param = kly_bin_read_u8(r);
        t->n = kly_bin_read_u32(r);
        if (r->failed || t->param >= p->desc.param_count || t->n > p->nv || (uint64_t)t->n * 16 > kly_bin_remaining(r)) return false;
        for (uint32_t k = 0; k < i; ++k)
            if (p->tgt[k].param == t->param) return false;
        t->idx = kly_alloc(sizeof(uint32_t) * (t->n ? t->n : 1));
        t->d = kly_alloc(sizeof(KlyVec3) * (t->n ? t->n : 1));
        for (uint32_t k = 0; k < t->n; ++k) {
            t->idx[k] = kly_bin_read_u32(r);
            t->d[k].x = kly_bin_read_f32(r);
            t->d[k].y = kly_bin_read_f32(r);
            t->d[k].z = kly_bin_read_f32(r);
            if (r->failed || t->idx[k] >= p->nv || (k && t->idx[k] <= t->idx[k - 1]) || p->bind[t->idx[k]].kind != BIND_TRIANGLE ||
                (p->blend && p->blend[t->idx[k]] > 0) ||
                !fin(t->d[k].x, PART_MAX_OFFSET) || !fin(t->d[k].y, PART_MAX_OFFSET) || !fin(t->d[k].z, PART_MAX_OFFSET))
                return false;
        }
    }
    return true;
}

/* Whether part vertices i and j are copies: the same bindings and skin. */
static bool part_same(const CharPartFile *p, uint32_t i, uint32_t j) {
    if (memcmp(&p->bind[i], &p->bind[j], sizeof(CharBind))) return false;
    if (p->bind2 && memcmp(&p->bind2[i], &p->bind2[j], sizeof(CharBind))) return false;
    if (p->blend && memcmp(&p->blend[i], &p->blend[j], sizeof(float))) return false;
    return !p->skin || !memcmp(&p->skin[i], &p->skin[j], sizeof(CharSkinW));
}

/* p->weld: each vertex's first copy (NULL when it has none), by a hash of
 * its bindings and skin. */
static void part_weld(CharPartFile *p) {
    uint32_t cap = 16;
    while (cap < 2 * p->nv) cap *= 2;
    uint32_t *slot = kly_alloc(sizeof(uint32_t) * cap);
    for (uint32_t i = 0; i < cap; ++i) slot[i] = UINT32_MAX;
    bool any = false;
    p->weld = kly_alloc(sizeof(uint32_t) * (p->nv ? p->nv : 1));
    for (uint32_t v = 0; v < p->nv; ++v) {
        uint64_t h = 1469598103934665603ull;
        const uint8_t *by = (const uint8_t *)&p->bind[v];
        for (size_t k = 0; k < sizeof(CharBind); ++k) h = (h ^ by[k]) * 1099511628211ull;
        uint32_t at = (uint32_t)(h ^ (h >> 32)) & (cap - 1);
        p->weld[v] = v;
        for (;; at = (at + 1) & (cap - 1)) {
            if (slot[at] == UINT32_MAX) {
                slot[at] = v;
                break;
            }
            if (part_same(p, slot[at], v)) {
                p->weld[v] = slot[at];
                any = true;
                break;
            }
        }
    }
    kly_free(slot);
    if (!any) {
        kly_free(p->weld);
        p->weld = NULL;
    }
}

CharPartFile *char_part_load(const void *data, size_t size, uint64_t core_hash, uint32_t nv, const char **why) {
    const char *dummy = NULL;
    if (!why) why = &dummy;
    *why = NULL;
    CharPartFile *p = KLY_NEW(CharPartFile);
    size_t body = 0;
    if (!char_part_read_head(data, size, &p->desc, &body, why)) goto fail;
    if (core_hash && p->desc.core_hash != core_hash) {
        *why = "built for another core base";
        goto fail;
    }
    KlyBinReader r = kly_bin_reader((const uint8_t *)data + body, size - body);
    int last = -1;
    bool seen[P_COUNT] = { false };
    while (kly_bin_remaining(&r)) {
        uint32_t tag = kly_bin_read_u32(&r), n = kly_bin_read_u32(&r);
        if (r.failed || n > kly_bin_remaining(&r)) {
            *why = "truncated chunk";
            goto fail;
        }
        KlyBinReader c = kly_bin_reader(kly_bin_read_bytes(&r, n), n);
        int k = -1;
        for (int i = 0; i < P_COUNT; ++i)
            if (g_ptags[i] == tag) k = i;
        if (k < 0) continue;
        if (k <= last || (k > P_VERT && !seen[P_VERT])) {
            *why = "chunks out of order";
            goto fail;
        }
        last = k;
        seen[k] = true;
        bool ok = k == P_VERT ? read_vert(p, &c, nv)
                : k == P_TRIS ? read_tris(p, &c)
                : k == P_SKIN ? read_skin(p, &c)
                : k == P_BONE ? read_bone(p, &c, nv)
                : k == P_JOVR ? read_jovr(p, &c, nv)
                : k == P_TOWN ? read_town(p, &c)
                              : read_tgts(p, &c);
        if (!ok || c.failed || kly_bin_remaining(&c)) {
            *why = "bad geometry chunk";
            goto fail;
        }
    }
    if (!seen[P_VERT] || !seen[P_TRIS]) {
        *why = "missing geometry";
        goto fail;
    }
    /* skin joints: the standard skeleton's and the part's bones */
    for (uint32_t i = 0; p->skin && i < p->nv; ++i)
        for (int k = 0; k < 4; ++k)
            if (p->skin[i].w[k] > 0 && p->skin[i].j[k] >= J_COUNT + p->nbone) {
                *why = "skin on a missing bone";
                goto fail;
            }
    part_weld(p);
    return p;
fail:
    if (!*why) *why = "invalid";
    char_part_free(p);
    return NULL;
}

CharPartFile *char_part_read(const char *path, uint64_t core_hash, uint32_t nv) {
    size_t n = 0;
    char *d = kly_fs_read(path, &n);
    const char *why = "can't be read";
    CharPartFile *p = d ? char_part_load(d, n, core_hash, nv, &why) : NULL;
    kly_free(d);
    if (!p) kly_log_warn("character part: %s not loaded: %s", path, why);
    return p;
}
