/* The face units (the faceunits01 package, CC0): 52 expression shapes on
 * the MakeHuman base, one TK_EXPRESSION target each, named as
 * char_expression_names (the files carry the same names).
 *
 * They move body vertices and hidden helpers (eyelashes, eyeballs, lower
 * teeth, tongue); the helpers keep their deltas, so whatever is bound to
 * them follows. An expression carries no joint, landmark or eyeball
 * delta: the face moves on top of the skeleton. The jaw's expressions
 * carry the jaw's rigid motion instead (mh_jaw_fit), which the lower
 * teeth and tongue follow in the bake. */
#include "mh_build.h"
#include "kly/fs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The jaw's motion under t: the rotation about the J_JAW hinge's +X axis
 * and the translation that best carry the set's rest positions onto their
 * moved ones (least squares). With the axis fixed, the rotation has a
 * closed form: the angle of the summed cross and dot products of the
 * positions about their means, and the translation then carries the rest
 * mean, turned about the hinge, onto the moved mean. The set is the lower
 * teeth's helper: the jaw's rigid part (the chin's skin slides over the
 * bone, and a fit to it misplaces the teeth by up to a centimetre). */
void mh_jaw_fit(const CharBase *b, const U32Vec *set, CharTarget *t) {
    t->jaw_rot = 0;
    t->jaw_t = kly_v3(0, 0, 0);
    if (!set->len) return;
    KlyVec3 h = b->j0[J_JAW];
    /* the target's deltas at the set (both ascending) */
    KlyVec3 *d = kly_calloc(set->len, sizeof(KlyVec3));
    uint32_t j = 0;
    bool any = false;
    for (uint32_t i = 0; i < set->len; ++i) {
        while (j < t->count && b->t_idx.data[t->first + j] < set->data[i]) j++;
        if (j < t->count && b->t_idx.data[t->first + j] == set->data[i]) d[i] = b->t_d.data[t->first + j], any = true;
    }
    if (!any) {
        kly_free(d);
        return;
    }
    double rm[3] = { 0, 0, 0 }, qm[3] = { 0, 0, 0 };
    for (uint32_t i = 0; i < set->len; ++i) {
        KlyVec3 r = kly_v3_sub(b->v0[set->data[i]], h);
        rm[0] += r.x, rm[1] += r.y, rm[2] += r.z;
        qm[0] += (double)r.x + d[i].x, qm[1] += (double)r.y + d[i].y, qm[2] += (double)r.z + d[i].z;
    }
    for (int k = 0; k < 3; ++k) rm[k] /= set->len, qm[k] /= set->len;
    double sc = 0, ss = 0;
    for (uint32_t i = 0; i < set->len; ++i) {
        KlyVec3 r = kly_v3_sub(b->v0[set->data[i]], h);
        double ry = r.y - rm[1], rz = r.z - rm[2];
        double qy = (double)r.y + d[i].y - qm[1], qz = (double)r.z + d[i].z - qm[2];
        sc += ry * qy + rz * qz;
        ss += ry * qz - rz * qy;
    }
    kly_free(d);
    float a = cm_atan2((float)ss, (float)sc), c = cm_cos(a), s = cm_sin(a);
    t->jaw_rot = a;
    t->jaw_t = kly_v3((float)(qm[0] - rm[0]), (float)(qm[1] - (c * rm[1] - s * rm[2])), (float)(qm[2] - (s * rm[1] + c * rm[2])));
}

static bool jaw_expression(int e) { return e == EXPR_JAW_OPEN || e == EXPR_JAW_FORWARD || e == EXPR_JAW_LEFT || e == EXPR_JAW_RIGHT; }

static int cmp_u32(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

#define FAIL(...)                                                \
    do {                                                         \
        if (s->err) snprintf(s->err, s->errn, __VA_ARGS__);       \
        goto fail;                                               \
    } while (0)

bool mh_face_units(const MhStage *s, const char *dir) {
    CharBase *b = s->b;
    KlyStrBuf root = { 0 }, path = { 0 };
    U32Vec teeth = { 0 };
    kly_path_join(&root, dir, "assets/faceunits01/targets/faceunits");
    if (!kly_fs_is_dir(kly_sb_cstr(&root))) {
        kly_sb_clear(&root);
        kly_sb_append(&root, kly_str(dir));
    }
    int32_t g = mh_obj_group(s->obj, "helper-lower-teeth");
    if (g < 0) FAIL("base.obj: no helper-lower-teeth group");
    for (uint32_t v = 0; v < s->no; ++v)
        if (s->obj->vgroup[v] == g && s->map[v] >= 0) kly_vec_push(&teeth, (uint32_t)s->map[v]);
    /* ascending in KCB2 numbering, as the targets' indices */
    if (teeth.len > 1) qsort(teeth.data, teeth.len, sizeof(uint32_t), cmp_u32);
    for (int e = 0; e < KLY_CHAR_EXPRESSION_COUNT; ++e) {
        char file[96];
        snprintf(file, sizeof file, "%s.target", char_expression_names[e]);
        kly_sb_clear(&path);
        kly_path_join(&path, kly_sb_cstr(&root), file);
        MhTarget t;
        if (!mh_target_read(kly_sb_cstr(&path), s->no, &t, s->hash)) FAIL("cannot read face unit %s", kly_sb_cstr(&path));
        memset(s->acc, 0, sizeof(double) * 3 * s->no);
        for (uint32_t i = 0; i < t.n; ++i) {
            double *a = &s->acc[3 * (size_t)t.idx[i]];
            a[0] += t.d[i].x, a[1] += t.d[i].y, a[2] += t.d[i].z;
        }
        mh_target_free(&t);
        /* an eye's unit moves its own side only: MakeHuman's also nudge
         * hidden vertices across the mid-plane (the other socket's inside,
         * the palate) by up to 9 mm */
        const char *nm = char_expression_names[e];
        size_t nl = strlen(nm);
        int side = strncmp(nm, "eye", 3) ? 0 : nl > 4 && !strcmp(nm + nl - 4, "Left") ? 1 : nl > 5 && !strcmp(nm + nl - 5, "Right") ? -1 : 0;
        for (uint32_t v = 0; side && v < s->no; ++v)
            if (s->map[v] >= 0 && !(side * b->v0[s->map[v]].x > 0)) memset(&s->acc[3 * (size_t)v], 0, 3 * sizeof(double));
        CharTarget *ct = s->emit(s->ctx, char_expression_names[e], TK_EXPRESSION);
        memset(ct->dj, 0, sizeof ct->dj);
        memset(ct->dl, 0, sizeof ct->dl);
        ct->deye = 0;
        if (!ct->count) FAIL("face unit %s moves nothing", char_expression_names[e]);
        if (jaw_expression(e)) mh_jaw_fit(b, &teeth, ct);
    }
    kly_sb_free(&root);
    kly_sb_free(&path);
    kly_vec_free(&teeth);
    return true;
fail:
    kly_sb_free(&root);
    kly_sb_free(&path);
    kly_vec_free(&teeth);
    return false;
}
