/* Stub parts and wear for tests (never shipped): small generated items
 * bound to the character base, written as a library's parts/ and wear/
 * folders, so the suites that bake (the editor, the runtime, the screenshot
 * checks) can run the real parts and wear paths without authored assets.
 *
 * - test_horn: an addon on the top of the head with a material of its own
 *   and a live "length" parameter (a target that moves its tip).
 * - test_crest: a smaller one behind it that can't be worn with test_cap.
 * - test_cap: a clothing item, a patch over the top of the head. */
#ifndef KLY_TEST_CHAR_PARTS_STUB_H
#define KLY_TEST_CHAR_PARTS_STUB_H

#include "character/character_internal.h"
#include "kly/character.h"
#include "kly/fs.h"
#include "kly/mem.h"

#include <stdio.h>
#include <string.h>

/* The closest point to p on triangle abc: b's and c's weights. */
static inline KlyVec3 test_part_tri_closest(KlyVec3 p, KlyVec3 a, KlyVec3 b, KlyVec3 c, float *u, float *v) {
    KlyVec3 ab = kly_v3_sub(b, a), ac = kly_v3_sub(c, a), ap = kly_v3_sub(p, a);
    float d1 = kly_v3_dot(ab, ap), d2 = kly_v3_dot(ac, ap);
    if (d1 <= 0 && d2 <= 0) return *u = 0, *v = 0, a;
    KlyVec3 bp = kly_v3_sub(p, b);
    float d3 = kly_v3_dot(ab, bp), d4 = kly_v3_dot(ac, bp);
    if (d3 >= 0 && d4 <= d3) return *u = 1, *v = 0, b;
    float vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) {
        float t = d1 / (d1 - d3);
        return *u = t, *v = 0, kly_v3_add(a, kly_v3_scale(ab, t));
    }
    KlyVec3 cp = kly_v3_sub(p, c);
    float d5 = kly_v3_dot(ab, cp), d6 = kly_v3_dot(ac, cp);
    if (d6 >= 0 && d5 <= d6) return *u = 0, *v = 1, c;
    float vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) {
        float t = d2 / (d2 - d6);
        return *u = 0, *v = t, kly_v3_add(a, kly_v3_scale(ac, t));
    }
    float va = d3 * d6 - d5 * d4;
    if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0) {
        float t = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        return *u = 1 - t, *v = t, kly_v3_add(b, kly_v3_scale(kly_v3_sub(c, b), t));
    }
    float den = 1.0f / (va + vb + vc);
    *u = vb * den, *v = vc * den;
    return kly_v3_add(a, kly_v3_add(kly_v3_scale(ab, *u), kly_v3_scale(ac, *v)));
}

/* p bound to the nearest body triangle of the template (as klyto-charbase
 * binds a part's vertices): BIND_TRIANGLE with its frame offset. */
static inline CharBind test_part_bind_nearest(const CharBase *b, KlyVec3 p) {
    float best = 1e30f;
    CharBind bd = { .kind = BIND_TRIANGLE };
    for (uint32_t f = 0; f < b->nf; ++f) {
        const uint32_t *q = &b->quads[4 * f];
        for (int t = 0; t < 2; ++t) {
            uint32_t ia = q[0], ib = q[t + 1], ic = q[t + 2];
            float u, v;
            KlyVec3 c = test_part_tri_closest(p, b->v0[ia], b->v0[ib], b->v0[ic], &u, &v);
            float d = kly_v3_dist(p, c);
            if (d >= best) continue;
            best = d;
            KlyVec3 pa = b->v0[ia], pb = b->v0[ib], pc = b->v0[ic];
            KlyVec3 n = kly_v3_norm(kly_v3_cross(kly_v3_sub(pb, pa), kly_v3_sub(pc, pa)));
            KlyVec3 t1 = kly_v3_norm(kly_v3_sub(pb, pa)), t2 = kly_v3_cross(n, t1);
            KlyVec3 dd = kly_v3_sub(p, c);
            bd.a = ia, bd.b = ib, bd.c = ic, bd.u = u, bd.v = v;
            bd.off = kly_v3(kly_v3_dot(dd, n), kly_v3_dot(dd, t1), kly_v3_dot(dd, t2));
        }
    }
    return bd;
}

/* An addon tetrahedron h tall standing at p, its tip moved 2 cm out by a
 * live "length" parameter, written as <dir>/parts/<id>.kpb. */
static inline bool test_parts_stub_addon(const CharBase *b, const char *dir, const char *id, const char *label, KlyVec3 p, float h,
                                         const char *conflict) {
    float r = 0.012f;
    KlyVec3 hp[4] = { kly_v3_add(p, kly_v3(r, 0, 0)), kly_v3_add(p, kly_v3(-0.5f * r, 0, 0.866f * r)),
                      kly_v3_add(p, kly_v3(-0.5f * r, 0, -0.866f * r)), kly_v3_add(p, kly_v3(0, h, 0)) };
    CharPartFile part = { 0 };
    KlyCharPartDesc *d = &part.desc;
    snprintf(d->id, sizeof d->id, "%s", id);
    snprintf(d->label, sizeof d->label, "%s", label);
    d->kind = KLY_CHAR_PART_ADDON;
    d->material = 1;
    d->param_count = 1;
    d->params[0] = (KlyCharPartParam){ "length", 0.0f, 1.0f, 0.3f };
    if (conflict) {
        d->conflict_count = 1;
        snprintf(d->conflicts[0], sizeof d->conflicts[0], "%s", conflict);
    }
    d->core_hash = b->hash;
    CharBind bd[4];
    KlyVec2 uv[4] = { { 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 1 } };
    CharSkinW sw[4];
    for (int i = 0; i < 4; ++i) {
        bd[i] = test_part_bind_nearest(b, hp[i]);
        sw[i] = (CharSkinW){ { J_HEAD, 0, 0, 0 }, { 1, 0, 0, 0 } };
    }
    uint32_t tri[12] = { 0, 1, 2, 1, 0, 3, 2, 1, 3, 0, 2, 3 };
    uint32_t tidx[1] = { 3 };
    KlyVec3 td[1] = { { 0.02f, 0, 0 } };
    CharPartTarget tg = { .param = 0, .n = 1, .idx = tidx, .d = td };
    part.nv = 4, part.ntri = 4, part.ntgt = 1;
    part.bind = bd, part.uv = uv, part.skin = sw, part.tri = tri, part.tgt = &tg;
    KlyStrBuf bytes = { 0 };
    char_part_write(&part, &bytes);
    char sub[700], path[800];
    snprintf(sub, sizeof sub, "%s/parts", dir);
    bool ok = kly_fs_mkdirs(sub);
    snprintf(path, sizeof path, "%s/%s.kpb", sub, id);
    ok = ok && kly_fs_write(path, bytes.data, bytes.len);
    kly_sb_free(&bytes);
    return ok;
}

/* Writes test_horn, test_crest (parts/) and test_cap (wear/) under dir,
 * built for base. */
static inline bool test_parts_stub_write(const KlyCharBase *base, const char *dir) {
    const CharBase *b = (const CharBase *)base;
    uint32_t top = 0;
    for (uint32_t v = 1; v < b->nv; ++v)
        if (b->v0[v].y > b->v0[top].y) top = v;
    char sub[700], path[800];
    KlyVec3 hc = kly_v3_add(b->v0[top], kly_v3(0, 0.005f, 0));
    bool ok = test_parts_stub_addon(b, dir, "test_horn", "Test horn", hc, 0.05f, NULL);
    ok = ok && test_parts_stub_addon(b, dir, "test_crest", "Test crest", kly_v3_add(hc, kly_v3(0, -0.02f, -0.06f)), 0.03f, "test_cap");
    KlyStrBuf bytes = { 0 };

    /* the cap: the top face's corners lifted 4 mm */
    uint32_t face = 0;
    for (uint32_t f = 0; f < b->nf; ++f)
        for (int k = 0; k < 4; ++k)
            if (b->quads[4 * f + k] == top) face = f;
    CharWear cap = { 0 };
    snprintf(cap.desc.id, sizeof cap.desc.id, "test_cap");
    snprintf(cap.desc.label, sizeof cap.desc.label, "Test cap");
    cap.desc.kind = KLY_CHAR_WEAR_CLOTHING;
    cap.desc.layer = 1;
    cap.desc.core_hash = b->hash;
    CharBind cb[4];
    KlyVec2 cuv[4] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
    uint32_t weld[4] = { 0, 1, 2, 3 };
    for (int k = 0; k < 4; ++k) {
        uint32_t v = b->quads[4 * face + k];
        cb[k] = (CharBind){ .kind = BIND_MHCLO, .a = v, .b = v, .c = v, .u = 1, .v = 0, .w = 0, .off = { 0, 0.004f, 0 } };
    }
    uint32_t ctri[6] = { 0, 1, 2, 0, 2, 3 };
    cap.nv = 4, cap.ntri = 2;
    cap.bind = cb, cap.uv = cuv, cap.weld = weld, cap.tri = ctri;
    char_wear_write(&cap, &bytes);
    snprintf(sub, sizeof sub, "%s/wear", dir);
    ok = ok && kly_fs_mkdirs(sub);
    snprintf(path, sizeof path, "%s/test_cap.kwear", sub);
    ok = ok && kly_fs_write(path, bytes.data, bytes.len);
    kly_sb_free(&bytes);
    return ok;
}

#endif
