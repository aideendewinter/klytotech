/* The face groups, regions and flags of the MakeHuman base (KCB2's TOPO
 * tags), from three sources:
 *  - build_mesh's weight groups: the J_* group most of a face's skin
 *    weight belongs to; they decide the fingers within the hand, and
 *    nothing else;
 *  - the rings (mh_rings.c): a limb is its root ring's far side (the arm
 *    from the shoulder, the hand from the wrist, the leg from the hip, the
 *    foot from the ankle), an ear its ring's far side, the head and neck
 *    the neck ring's (the head inside the loop round the neck's top, under
 *    the jaw and round the skull's base); everything else is the torso. A limb face's region
 *    (FaceTag.band) is the number of its limb's cut rings it lies beyond,
 *    so the cut rings' cut_band are 1, 2 and 3;
 *  - mh_tags.inc's edge loops and nose (tools/blender/charbase/mh_tags.py
 *    found them): the lids lie between the crease and the lids' inner
 *    edge, the socket inside that; the lips' flags start at the skin just
 *    outside them, the vermilion inside the lip line, the mouth's inside
 *    (the inner lips first) inside the line where the lips meet; a
 *    nostril inside its opening.
 * Upper against lower: a lid face is upper above the line through its
 * eye's corners (the ends of the lids' inner edge), a lip face above the
 * mouth's corners (the ends of the lips' meeting line). Palms: hand and
 * finger faces facing the palm's side (the hand frame's normal); soles:
 * foot faces facing down; the scalp: head faces inside the hairline loop.
 *
 * Faces are tagged on the left and the mid-plane; a right face copies its
 * mirror face's tags (the group mirrored, FL_SIDE_R set), so the tags are
 * exactly symmetric. As on the procedural template, the analytic faces
 * take the group the field maps their flags to (the socket G_EYE, the
 * mouth's inside G_MOUTH, a nostril G_NOSE), and the breast's weight group
 * (G_CHEST) is torso: the masks that name G_TORSO mean the whole trunk. */
#include "mh_build.h"

#include <stdio.h>
#include <string.h>

enum {
    ML_EYE_CREASE, ML_EYE_MARGIN, ML_EYE_INNER, ML_LIP_SKIN, ML_LIP_BORDER, ML_LIP_MEET, ML_LIP_INNER_END, ML_NOSTRIL, ML_NECK_TOP,
    ML_HAIRLINE, ML_COUNT
};

typedef struct LoopDef {
    int id;
    uint32_t a, b, n;
} LoopDef;

static const LoopDef g_loops[] = {
#define MHL(id, a, b, n) { id, a, b, n },
#define MHN(...)
#include "mh_tags.inc"
#undef MHL
#undef MHN
};

/* the nose's faces as (first, count) runs */
static const uint32_t g_nose[] = {
#define MHL(id, a, b, n)
#define MHN(...) __VA_ARGS__
#include "mh_tags.inc"
#undef MHL
#undef MHN
};

#define FAIL(...)                                          \
    do {                                                   \
        if (err && errn) snprintf(err, errn, __VA_ARGS__); \
        goto done;                                         \
    } while (0)

static int group_mirror(int g) {
    if (g == G_EAR_L || g == G_EAR_R) return g == G_EAR_L ? G_EAR_R : G_EAR_L;
    if (g >= G_ARM_L && g <= G_PINKY_L) return g + (G_ARM_R - G_ARM_L);
    if (g >= G_ARM_R && g <= G_PINKY_R) return g - (G_ARM_R - G_ARM_L);
    if (g == G_LEG_L || g == G_FOOT_L) return g + 2;
    if (g == G_LEG_R || g == G_FOOT_R) return g - 2;
    return g;
}

static KlyVec3 centroid(const CharBase *b, uint32_t f) {
    const uint32_t *q = &b->quads[4 * f];
    KlyVec3 c = kly_v3_add(kly_v3_add(b->v0[q[0]], b->v0[q[1]]), kly_v3_add(b->v0[q[2]], b->v0[q[3]]));
    return kly_v3_scale(c, 0.25f);
}

/* The face's unit normal (the cross product of its diagonals). */
static KlyVec3 face_normal(const CharBase *b, uint32_t f) {
    const uint32_t *q = &b->quads[4 * f];
    return kly_v3_norm(kly_v3_cross(kly_v3_sub(b->v0[q[2]], b->v0[q[0]]), kly_v3_sub(b->v0[q[3]], b->v0[q[1]])));
}

/* Whether p lies above the line through a and c in the x-y plane. */
static bool above(KlyVec3 p, KlyVec3 a, KlyVec3 c) {
    if (a.x > c.x) {
        KlyVec3 t = a;
        a = c, c = t;
    }
    return (p.y - a.y) * (c.x - a.x) - (p.x - a.x) * (c.y - a.y) > 0;
}

/* The loop's vertices with the smallest and the largest x. */
static void ends(const CharBase *b, const U32Vec *loop, KlyVec3 *lo, KlyVec3 *hi) {
    *lo = *hi = b->v0[loop->data[0]];
    for (uint32_t i = 1; i < loop->len; ++i) {
        KlyVec3 p = b->v0[loop->data[i]];
        if (p.x < lo->x) *lo = p;
        if (p.x > hi->x) *hi = p;
    }
}

bool mh_face_tags(CharBase *b, const int32_t *map, uint32_t no, uint64_t *hash, char *err, size_t errn) {
    bool ok = false;
    MhTopo t;
    uint32_t nf = b->nf;
    uint32_t *ring = kly_calloc(nf, sizeof(uint32_t));
    uint8_t *in = kly_alloc(nf), *nose = kly_calloc(nf, 1);
    uint16_t *lp = kly_calloc(nf, sizeof(uint16_t));
    U32Vec loops[ML_COUNT] = { 0 };
    FaceTag *tag = kly_calloc(nf, sizeof(FaceTag));
    *hash = kly_hash_bytes(g_loops, sizeof g_loops, *hash);
    *hash = kly_hash_bytes(g_nose, sizeof g_nose, *hash);
    if (!mh_topo_init(&t, b)) FAIL("the body has a face without a mirror face");
    /* the rings' far sides */
    for (int r = 0; r < RING_COUNT; ++r) {
        if (!b->rings[r].loop.len) FAIL("no ring %s", char_ring_names[r]);
        for (uint32_t i = 0; i < b->rings[r].far.len; ++i) ring[b->rings[r].far.data[i]] |= 1u << r;
    }
    /* the loops' insides (the left eye's and nostril's, the mouth's) */
    if (sizeof g_loops / sizeof g_loops[0] != ML_COUNT) FAIL("mh_tags.inc: %d loops expected", ML_COUNT);
    for (int i = 0; i < ML_COUNT; ++i) {
        const LoopDef *d = &g_loops[i];
        if (d->id != i || d->a >= no || d->b >= no || map[d->a] < 0 || map[d->b] < 0) FAIL("mh_tags.inc: loop %d malformed", i);
        if (!mh_topo_walk(&t, (uint32_t)map[d->a], (uint32_t)map[d->b], d->n, &loops[i]) ||
            !mh_topo_inside(&t, loops[i].data, loops[i].len, in))
            FAIL("mh_tags.inc: loop %d (from %u through %u) is not a closed loop of %u vertices", i, d->a, d->b, d->n);
        for (uint32_t f = 0; f < nf; ++f) lp[f] |= (uint16_t)(in[f] << i);
    }
    /* nested as listed: the crease round the margin round the inner edge;
     * the lip skin round the border round the meeting line round the
     * inner lips' end */
    static const int8_t nest[][2] = { { ML_EYE_CREASE, ML_EYE_MARGIN }, { ML_EYE_MARGIN, ML_EYE_INNER }, { ML_LIP_SKIN, ML_LIP_BORDER },
                                      { ML_LIP_BORDER, ML_LIP_MEET }, { ML_LIP_MEET, ML_LIP_INNER_END } };
    for (size_t k = 0; k < sizeof nest / sizeof nest[0]; ++k)
        for (uint32_t f = 0; f < nf; ++f)
            if ((lp[f] >> nest[k][1] & 1) && !(lp[f] >> nest[k][0] & 1)) FAIL("mh_tags.inc: loop %d is not inside loop %d", nest[k][1], nest[k][0]);
    for (size_t i = 0; i + 1 < sizeof g_nose / sizeof g_nose[0]; i += 2)
        for (uint32_t k = 0; k < g_nose[i + 1]; ++k) {
            if (g_nose[i] + k >= nf) FAIL("mh_tags.inc: nose face %u out of range", g_nose[i] + k);
            nose[g_nose[i] + k] = 1;
        }
    /* the corners: the eye's (the ends of the lids' inner edge) and the
     * mouth's (the ends of the meeting line) */
    KlyVec3 eye_a, eye_c, mouth_a, mouth_c;
    ends(b, &loops[ML_EYE_INNER], &eye_a, &eye_c);
    ends(b, &loops[ML_LIP_MEET], &mouth_a, &mouth_c);
    /* the left palm's normal: the hand frame's (along the hand, across the
     * knuckles from the little finger to the index) */
    KlyVec3 palm = kly_v3_norm(kly_v3_cross(kly_v3_sub(b->j0[J_MIDDLE1_L], b->j0[J_HAND_L]), kly_v3_sub(b->j0[J_INDEX1_L], b->j0[J_PINKY1_L])));
    uint32_t count[16] = { 0 };
    for (uint32_t f = 0; f < nf; ++f) {
        uint32_t m = t.fmir[f];
        KlyVec3 c = centroid(b, f);
        if (m != f && c.x < 0) continue; /* the right side: below */
        int p0 = b->ftag[f].part;
        uint32_t R = ring[f];
        int g;
        uint8_t band = 0;
#define IN_(r) ((R >> (r)) & 1u)
        if (IN_(RING_WRIST_L)) g = p0 >= G_THUMB_L && p0 <= G_PINKY_L ? p0 : G_HAND_L;
        else if (IN_(RING_SHOULDER_L)) g = G_ARM_L;
        else if (IN_(RING_ANKLE_L)) g = G_FOOT_L;
        else if (IN_(RING_HIP_L)) g = G_LEG_L;
        else if (IN_(RING_EAR_L)) g = G_EAR_L;
        else if (IN_(RING_NECK)) g = (lp[f] >> ML_NECK_TOP & 1) ? G_HEAD : G_NECK;
        else g = G_TORSO;
        if (g == G_HEAD && nose[f]) g = G_NOSE;
        if (g == G_ARM_L || (g >= G_HAND_L && g <= G_PINKY_L))
            band = (uint8_t)(IN_(CUT_ARM_L_ROOT) + IN_(CUT_ARM_L_MID) + IN_(CUT_ARM_L_DIST));
        if (g == G_LEG_L || g == G_FOOT_L) band = (uint8_t)(IN_(CUT_LEG_L_ROOT) + IN_(CUT_LEG_L_MID) + IN_(CUT_LEG_L_DIST));
        uint16_t fl = 0;
#define L_(i) ((lp[f] >> (i)) & 1u)
        if (L_(ML_EYE_INNER)) fl = FL_EYE_SOCKET, g = G_EYE;
        else if (L_(ML_EYE_CREASE)) fl = (uint16_t)((above(c, eye_a, eye_c) ? FL_LID_UPPER : FL_LID_LOWER) | (L_(ML_EYE_MARGIN) ? FL_EYE_RIM : 0));
        uint16_t lip = above(c, mouth_a, mouth_c) ? FL_LIP_UPPER : FL_LIP_LOWER;
        if (L_(ML_LIP_INNER_END)) fl = FL_MOUTH_IN, g = G_MOUTH;
        else if (L_(ML_LIP_MEET)) fl = (uint16_t)(FL_MOUTH_IN | FL_LIP_INNER | lip), g = G_MOUTH;
        else if (L_(ML_LIP_BORDER)) fl = (uint16_t)(FL_VERMILION | lip);
        else if (L_(ML_LIP_SKIN)) fl = lip;
        if (L_(ML_NOSTRIL)) fl = FL_NOSTRIL, g = G_NOSE;
        if (g >= G_HAND_L && g <= G_PINKY_L && kly_v3_dot(face_normal(b, f), palm) > 0.35f) fl |= FL_PALM;
        if (g == G_FOOT_L && face_normal(b, f).y < -0.5f) fl |= FL_SOLE;
        if (g == G_HEAD && L_(ML_HAIRLINE)) fl |= FL_SCALP;
#undef IN_
#undef L_
        tag[f] = (FaceTag){ (uint8_t)g, band, fl };
        for (int k = 0; k < 14; ++k) count[k] += (fl >> k) & 1u;
    }
    for (uint32_t f = 0; f < nf; ++f) {
        uint32_t m = t.fmir[f];
        if (m == f || centroid(b, f).x >= 0) continue;
        if (m == UINT32_MAX || centroid(b, m).x < 0) FAIL("face %u and its mirror face both lie on the right", f);
        tag[f] = tag[m];
        tag[f].part = (uint8_t)group_mirror(tag[m].part);
        tag[f].flags |= FL_SIDE_R;
    }
    /* every flag the code reads is on some face */
    static const uint16_t need[] = { FL_EYE_SOCKET, FL_MOUTH_IN, FL_LID_UPPER, FL_LID_LOWER, FL_LIP_UPPER, FL_LIP_LOWER, FL_SOLE, FL_PALM,
                                     FL_SCALP, FL_EYE_RIM, FL_LIP_INNER, FL_VERMILION, FL_NOSTRIL };
    for (size_t k = 0; k < sizeof need / sizeof need[0]; ++k) {
        int bit = 0;
        while (!(need[k] >> bit & 1)) bit++;
        if (!count[bit]) FAIL("no face has flag %#x", need[k]);
    }
    memcpy(b->ftag, tag, sizeof(FaceTag) * nf);
    ok = true;
done:
    mh_topo_free(&t);
    for (int i = 0; i < ML_COUNT; ++i) kly_vec_free(&loops[i]);
    kly_free(ring);
    kly_free(in);
    kly_free(lp);
    kly_free(nose);
    kly_free(tag);
    return ok;
}
