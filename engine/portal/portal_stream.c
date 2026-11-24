/* Streaming inputs: destination zones of portals near a focus or visible
 * above a screen-size threshold are promoted to Full. */
#include "portal_internal.h"

#include <math.h>
#include <stdlib.h>

static int key_cmp(const void *x, const void *y) {
    KlyZoneKey a = *(const KlyZoneKey *)x, b = *(const KlyZoneKey *)y;
    return a < b ? -1 : (a > b ? 1 : 0);
}

/* Faces the camera, roughly inside its view cone, and covers at least
 * `fraction` of the screen height. */
static bool visible_enough(const KlyPortalFocus *f, const KlyPortalFrame *fr, KlyVec3 centre, float fraction) {
    KlyVec3 normal = kly_quat_rotate(fr->pose.rot, kly_v3(0, 0, -1));
    KlyVec3 d = kly_v3_sub(centre, f->camera);
    if (kly_v3_dot(d, normal) >= 0.0f) return false; /* camera behind the portal */
    float dist = kly_v3_len(d);
    if (dist <= 0.0f) return true;
    float fov = f->fov_y_rad > 0 ? f->fov_y_rad : 60.0f * KLY_DEG2RAD;
    float radius = sqrtf(fr->half_extents.x * fr->half_extents.x + fr->half_extents.y * fr->half_extents.y);
    KlyVec3 fwd = kly_quat_rotate(f->camera_rot, kly_v3(0, 0, -1));
    /* Half-angle allowance covers wide aspect ratios (up to about 2:1). */
    float cos_angle = kly_v3_dot(d, fwd) / dist;
    float half = fminf(fov * 0.5f * 2.0f + atanf(radius / dist), KLY_PI);
    if (cos_angle < cosf(half)) return false;
    float size = 2.0f * fmaxf(fr->half_extents.x, fr->half_extents.y) / dist;
    return size / (2.0f * tanf(fov * 0.5f)) >= fraction;
}

uint32_t kly_portal_promoted_zones(KlyPortalSystem *sys, const KlyPortalFocus *foci, uint32_t count, KlyZoneKey *out,
                                   uint32_t cap) {
    kly_vec_clear(&sys->promoted);
    float near2 = sys->desc.promote_distance_m * sys->desc.promote_distance_m;
    for (uint32_t fi = 0; fi < count; ++fi) {
        const KlyPortalFocus *f = &foci[fi];
        if (!f->world) continue;
        kly_vec_foreach(PortalRec, r, &sys->recs) {
            if (r->info.world != f->world || !r->has_face || !(r->info.flags & KLY_PORTAL_SOURCE)) continue;
            /* The partner may be unloaded: its zone comes from the link. */
            const KlyPortalLink *l = &sys->links.data[r->link];
            KlyZoneKey dest = l->a == r->info.guid ? l->zone_b : l->zone_a;
            KlyVec3 c = kly_v3_add(r->info.frame.pose.pos, portal_rebase(f->world, r->info.zone.anchor, f->zone.anchor));
            bool near = kly_v3_len2(kly_v3_sub(c, f->focus)) <= near2;
            if (near || (f->has_camera && visible_enough(f, &r->info.frame, c, sys->desc.promote_screen_fraction)))
                kly_vec_push(&sys->promoted, dest);
        }
    }
    if (sys->promoted.len > 1) qsort(sys->promoted.data, sys->promoted.len, sizeof(KlyZoneKey), key_cmp);
    uint32_t n = 0;
    for (uint32_t i = 0; i < sys->promoted.len; ++i)
        if (!n || sys->promoted.data[n - 1] != sys->promoted.data[i]) sys->promoted.data[n++] = sys->promoted.data[i];
    sys->promoted.len = n;
    for (uint32_t i = 0; i < n && i < cap; ++i) out[i] = sys->promoted.data[i];
    return n;
}

uint32_t kly_portal_update_streaming(KlyPortalSystem *sys, KlyStreamer *s, const KlyPortalFocus *foci, uint32_t count) {
    uint32_t n = kly_portal_promoted_zones(sys, foci, count, NULL, 0);
    kly_stream_set_portal_zones(s, sys->promoted.data, n);
    return n;
}
