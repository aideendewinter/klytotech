/* The MakeHuman base mesh (base.obj): vertices, texture vertices, groups
 * and faces, and the KCB2 vertex numbering.
 *
 * Coordinates are decimetres, +Y up, +Z the body's front, +X its left:
 * the same axes as ours, so the import only converts the unit and moves
 * the lowest body vertex to the ground. Both happen in the decimal domain
 * (an exact integer shift, then one division), so mirrored vertices stay
 * exact mirrors. */
#include "mh_build.h"

typedef char GroupName[64];

#include <stdio.h>
#include <string.h>

typedef struct Line {
    const char *p, *end;
} Line;

static void skip_sp(Line *l) {
    while (l->p < l->end && (*l->p == ' ' || *l->p == '\t' || *l->p == '\r')) l->p++;
}

static bool word(Line *l, const char **w, size_t *n) {
    skip_sp(l);
    const char *s = l->p;
    while (l->p < l->end && *l->p != ' ' && *l->p != '\t' && *l->p != '\r') l->p++;
    *w = s;
    *n = (size_t)(l->p - s);
    return *n > 0;
}

static bool num(Line *l, MhNum *out) {
    skip_sp(l);
    return mh_parse_num(&l->p, l->end, out) && (l->p == l->end || *l->p == ' ' || *l->p == '\t' || *l->p == '\r');
}

static bool uint_field(const char **p, const char *end, uint32_t *out) {
    uint64_t v = 0;
    int d = 0;
    while (*p < end && **p >= '0' && **p <= '9') {
        v = v * 10 + (uint64_t)(**p - '0');
        (*p)++;
        if (v > 0xffffffffu) return false;
        d++;
    }
    *out = (uint32_t)v;
    return d > 0;
}

#define FAIL(...)                                         \
    do {                                                  \
        if (err) snprintf(err, errn, __VA_ARGS__);        \
        goto fail;                                        \
    } while (0)

bool mh_obj_parse(const char *text, size_t len, const char *ground_group, MhObj *o, char *err, size_t errn) {
    memset(o, 0, sizeof *o);
    KlyVec(MhNum) raw = { 0 };
    KlyVec(KlyVec2) uv = { 0 };
    KlyVec(GroupName) names = { 0 };
    int32_t cur = -1;
    const char *p = text, *end = text + len;
    uint32_t lineno = 0;
    kly_vec_push(&o->fstart, 0);
    while (p < end) {
        const char *e = memchr(p, '\n', (size_t)(end - p));
        if (!e) e = end;
        Line l = { p, e };
        p = e < end ? e + 1 : end;
        lineno++;
        const char *w;
        size_t wn;
        if (!word(&l, &w, &wn) || w[0] == '#') continue;
        if (wn == 1 && w[0] == 'v') {
            MhNum c[3];
            for (int k = 0; k < 3; ++k)
                if (!num(&l, &c[k])) FAIL("base.obj:%u: bad vertex", lineno);
            for (int k = 0; k < 3; ++k) kly_vec_push(&raw, c[k]);
        } else if (wn == 2 && w[0] == 'v' && w[1] == 't') {
            MhNum c[2];
            double d[2];
            for (int k = 0; k < 2; ++k)
                if (!num(&l, &c[k]) || !mh_num_scaled(c[k], 0, &d[k])) FAIL("base.obj:%u: bad texture vertex", lineno);
            kly_vec_push(&uv, kly_v2((float)d[0], (float)d[1]));
        } else if (wn == 1 && w[0] == 'g') {
            const char *g;
            size_t gn;
            if (!word(&l, &g, &gn) || gn >= 64) FAIL("base.obj:%u: bad group", lineno);
            cur = -1;
            for (uint32_t i = 0; i < names.len; ++i)
                if (strlen(names.data[i]) == gn && memcmp(names.data[i], g, gn) == 0) cur = (int32_t)i;
            if (cur < 0) {
                if (names.len >= 0xffff) FAIL("base.obj: too many groups");
                char *slot = *kly_vec_push_zero(&names);
                memcpy(slot, g, gn);
                cur = (int32_t)names.len - 1;
            }
        } else if (wn == 1 && w[0] == 'f') {
            if (cur < 0) FAIL("base.obj:%u: face outside a group", lineno);
            uint32_t n = 0;
            const char *c;
            size_t cn;
            while (word(&l, &c, &cn)) {
                const char *q = c, *qe = c + cn;
                uint32_t vi, ti = 0;
                if (!uint_field(&q, qe, &vi) || vi == 0) FAIL("base.obj:%u: bad face corner", lineno);
                if (q < qe && *q == '/') {
                    q++;
                    if (q < qe && *q != '/') {
                        if (!uint_field(&q, qe, &ti) || ti == 0) FAIL("base.obj:%u: bad face corner", lineno);
                    }
                    if (q < qe && *q == '/') {
                        uint32_t ni;
                        q++;
                        if (q < qe && !uint_field(&q, qe, &ni)) FAIL("base.obj:%u: bad face corner", lineno);
                    }
                }
                if (q != qe) FAIL("base.obj:%u: bad face corner", lineno);
                kly_vec_push(&o->fv, vi - 1);
                kly_vec_push(&o->fvt, ti ? ti - 1 : UINT32_MAX);
                n++;
            }
            if (n < 3) FAIL("base.obj:%u: face with %u corners", lineno, n);
            kly_vec_push(&o->fstart, o->fv.len);
            kly_vec_push(&o->fgroup, (uint16_t)cur);
        }
        /* o, s, usemtl, mtllib: nothing the base uses */
    }
    o->nv = raw.len / 3;
    o->nvt = uv.len;
    if (!o->nv) FAIL("base.obj: no vertices");
    for (uint32_t i = 0; i < o->fv.len; ++i) {
        if (o->fv.data[i] >= o->nv) FAIL("base.obj: face vertex %u out of range", o->fv.data[i] + 1);
        if (o->fvt.data[i] != UINT32_MAX && o->fvt.data[i] >= o->nvt) FAIL("base.obj: face texture vertex out of range");
    }
    o->ngroups = names.len;
    o->gname = (char(*)[64])names.data;
    names.data = NULL, names.len = names.cap = 0;
    o->vgroup = kly_alloc(sizeof(int32_t) * o->nv);
    for (uint32_t v = 0; v < o->nv; ++v) o->vgroup[v] = -1;
    for (uint32_t f = 0; f + 1 < o->fstart.len; ++f)
        for (uint32_t i = o->fstart.data[f]; i < o->fstart.data[f + 1]; ++i)
            if (o->vgroup[o->fv.data[i]] < 0) o->vgroup[o->fv.data[i]] = o->fgroup.data[f];
    /* one decimal exponent for every coordinate, so the shift is an exact
     * integer subtraction */
    int32_t emin = 0;
    for (uint32_t i = 0; i < raw.len; ++i)
        if (raw.data[i].mant != 0 && raw.data[i].exp10 < emin) emin = raw.data[i].exp10;
    if (emin < -12) FAIL("base.obj: too many decimals");
    int64_t *iv = kly_alloc(sizeof(int64_t) * raw.len);
    for (uint32_t i = 0; i < raw.len; ++i) {
        int64_t m = raw.data[i].mant;
        for (int32_t k = emin; k < raw.data[i].exp10 && m != 0; ++k) {
            if (m >= MH_MANT_LIMIT / 10 || m <= -MH_MANT_LIMIT / 10) {
                kly_free(iv);
                FAIL("base.obj: coordinate out of range");
            }
            m *= 10;
        }
        iv[i] = m;
    }
    int32_t gg = ground_group ? mh_obj_group(o, ground_group) : -1;
    int64_t ymin = 0;
    bool any = false;
    for (uint32_t v = 0; v < o->nv; ++v)
        if (gg >= 0 && o->vgroup[v] == gg && (!any || iv[3 * v + 1] < ymin)) ymin = iv[3 * v + 1], any = true;
    o->pos = kly_alloc(sizeof(KlyVec3) * o->nv);
    for (uint32_t v = 0; v < o->nv; ++v) {
        float c[3];
        for (int k = 0; k < 3; ++k) {
            MhNum n = { iv[3 * v + k] - (k == 1 ? ymin : 0), emin };
            double d;
            if (n.mant >= MH_MANT_LIMIT || n.mant <= -MH_MANT_LIMIT || !mh_num_scaled(n, 1, &d)) {
                kly_free(iv);
                FAIL("base.obj: coordinate out of range");
            }
            c[k] = (float)d;
        }
        o->pos[v] = kly_v3(c[0], c[1], c[2]);
    }
    kly_free(iv);
    o->uv = uv.data;
    uv.data = NULL;
    kly_vec_free(&raw);
    return true;
fail:
    kly_vec_free(&raw);
    kly_vec_free(&uv);
    kly_vec_free(&names);
    mh_obj_free(o);
    return false;
}

void mh_obj_free(MhObj *o) {
    kly_free(o->pos);
    kly_free(o->uv);
    kly_free(o->gname);
    kly_free(o->vgroup);
    kly_vec_free(&o->fstart);
    kly_vec_free(&o->fv);
    kly_vec_free(&o->fvt);
    kly_vec_free(&o->fgroup);
    memset(o, 0, sizeof *o);
}

int32_t mh_obj_group(const MhObj *o, const char *name) {
    for (uint32_t i = 0; i < o->ngroups; ++i)
        if (strcmp(o->gname[i], name) == 0) return (int32_t)i;
    return -1;
}

bool mh_reindex(const MhObj *o, int32_t *map, uint32_t *nv, uint32_t *nh) {
    int32_t body = mh_obj_group(o, "body");
    if (body < 0) return false;
    uint32_t n = 0;
    for (uint32_t v = 0; v < o->nv; ++v) {
        map[v] = -1;
        if (o->vgroup[v] == body) map[v] = (int32_t)n++;
    }
    *nv = n;
    for (uint32_t v = 0; v < o->nv; ++v) {
        int32_t g = o->vgroup[v];
        if (g < 0) return false;
        if (g == body) continue;
        const char *name = o->gname[g];
        if (strncmp(name, "helper-", 7) == 0) map[v] = (int32_t)n++;
        else if (strncmp(name, "joint-", 6) != 0) return false;
    }
    *nh = n - *nv;
    return true;
}
