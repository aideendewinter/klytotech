/* Centres of rotation of a bake (KlyCharBake.centers; skinning with
 * KLY_SKINNING_CENTER_OF_ROTATION, kly/anim_mesh.h).
 *
 * The base stores each vertex's rest centre c0 (its COR chunk, computed
 * once at build time from the default body). A bake moves it with the
 * joints the vertex is weighted to, as linear blending moves a point:
 *
 *   c = S * (c0 + sum_k w_k (J_k - J0_k))
 *
 * J the bake's summed joints (unscaled), J0 the base's, S the bake's
 * stature scale. O(4) per vertex, and exact for a limb that only moved
 * rigidly with its joints. Vertices on one joint, and everything after the
 * body's render vertices (eyes, hair, clothes, parts), turn about their
 * own position, which is linear blending's result. Presentation only. */
#include "character_internal.h"

bool char_bake_centers(const CharBase *b, const KlyVec3 *ju, float S, const KlyVec3 *pos, uint32_t out_nv, KlyVec3 *out) {
    if (!b || !b->c0 || !ju || !pos || !out || out_nv < b->nr) return false;
    KlyVec3 dj[J_COUNT];
    for (int j = 0; j < J_COUNT; ++j) dj[j] = kly_v3_sub(ju[j], b->j0[j]);
    for (uint32_t r = 0; r < b->nr; ++r) {
        uint32_t v = b->r_geo[r];
        if (!(b->sw[v][1] > 0.0f)) {
            out[r] = pos[r];
            continue;
        }
        KlyVec3 c = b->c0[v];
        for (int k = 0; k < 4; ++k) {
            float w = b->sw[v][k];
            if (w > 0.0f) c = kly_v3_add(c, kly_v3_scale(dj[b->sj[v][k]], w));
        }
        out[r] = kly_v3_scale(c, S);
    }
    for (uint32_t o = b->nr; o < out_nv; ++o) out[o] = pos[o];
    return true;
}

/* (here with the other per-base skin data the bake and parts read) */
ChartRect char_caps_rect(const CharBase *b) {
    if (b && b->chart_rect && b->chart_count > CH_CAPS) {
        ChartRect r = b->chart_rect[CH_CAPS];
        if (r.u1 > r.u0 && r.v1 > r.v0) return r;
    }
    return (ChartRect){ 0.885f, 0.665f, 0.995f, 0.835f }; /* (the old procedural atlas's strip) */
}
