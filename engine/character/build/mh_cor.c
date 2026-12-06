/* The KCB2 COR chunk's data: a rest centre of rotation for every body and
 * helper vertex (centre-of-rotation skinning, kly/anim_mesh.h).
 *
 * The centres come from the body's triangles alone (each quad split along
 * its first diagonal): a helper vertex (tights, skirt, hair) turns about
 * the centre the body's own skin of the same weights gives, inside the
 * limb it covers. kly_anim_compute_centers is deterministic (fixed
 * summation order, no libm transcendental), so the chunk's bytes are the
 * same on every platform. */
#include "mh_build.h"
#include "kly/anim_mesh.h"

#include <string.h>

void mh_cor_build(CharBase *b) {
    uint32_t nvh = b->nv + b->nh;
    kly_free(b->c0);
    b->c0 = kly_alloc(sizeof(KlyVec3) * (nvh ? nvh : 1));
    uint32_t *tri = kly_alloc(sizeof(uint32_t) * 6 * (b->nf ? b->nf : 1));
    for (uint32_t f = 0; f < b->nf; ++f) {
        const uint32_t *q = &b->quads[4 * f];
        uint32_t *t = &tri[6 * f];
        t[0] = q[0], t[1] = q[1], t[2] = q[2], t[3] = q[0], t[4] = q[2], t[5] = q[3];
    }
    KlyVertexSkin *skin = kly_alloc(sizeof(KlyVertexSkin) * (nvh ? nvh : 1));
    for (uint32_t v = 0; v < nvh; ++v)
        for (int k = 0; k < 4; ++k) skin[v].joints[k] = b->sj[v][k], skin[v].weights[k] = b->sw[v][k];
    if (!kly_anim_compute_centers(b->v0, nvh, tri, 6 * b->nf, skin, NULL, 0.0f, b->c0))
        memcpy(b->c0, b->v0, sizeof(KlyVec3) * nvh); /* (only for broken topology, which the build rejects earlier) */
    /* a vertex on one joint: exactly its own position (what the reader checks) */
    for (uint32_t v = 0; v < nvh; ++v)
        if (!(b->sw[v][1] > 0.0f)) b->c0[v] = b->v0[v];
    /* exactly mirrored, as the mesh and the weights are: the left side's
     * centres copied (the summation order differs between the sides) */
    for (uint32_t v = 0; v < b->nv; ++v) {
        uint32_t m = b->mirror[v];
        if (m == v) b->c0[v].x = 0.0f;
        else if (b->v0[v].x > 0) b->c0[m] = kly_v3(-b->c0[v].x, b->c0[v].y, b->c0[v].z);
    }
    kly_free(skin);
    kly_free(tri);
}
