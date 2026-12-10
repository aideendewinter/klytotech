/* Klytotech editor — virtual cameras: viewport gizmos and previews.
 *
 * Every virtual camera (kly/camera.h) of the loaded zones gets a gizmo: its
 * frustum from the camera's transform, field of view and aspect, a line to
 * its look-at target and follow target, and for dolly cameras the dolly
 * track (the spline from the library) with the camera's place on it. The
 * timeline's live camera (the camera track's camera at the shared cursor)
 * is drawn in the accent colour, the selected one highlighted. A camera
 * with a deoccluder shows its sphere cast from the target (the tested
 * span, the radius, the minimum distance) and the probe positions of its
 * strategy, labelled, and whether the scene's colliders occlude the target
 * now (the blocked part of the cast in red, blocked probes red); a
 * group-framing camera shows its group's bounds.
 *
 * Look through: the viewport camera takes a virtual camera's view (its
 * position, aim and field of view; for a dolly camera its point on the
 * track, the dolly position animated by the open timeline's property track
 * at the cursor) until released, when the free camera comes back. With the
 * Timeline editor's "Preview cameras", the viewport follows the camera
 * track: scrubbing the cursor cuts between shots. The camera system itself
 * (bodies, aims, damping, blends) runs only in play mode: previews never
 * write the ECS.
 *
 * Creating cameras (the Cameras panel's "+ Camera", Edit > Create ...
 * Camera): one undo step each, in the active zone in front of the view,
 * with the walkthrough's defaults:
 *   brain         main_camera: KlyCamera + KlyCameraBrain (ease in-out,
 *                 1 s), dynamic, portal traveller, saved globally
 *   third person  player_camera: priority 10, follows the player (the
 *                 runtime's player GUID), over the right shoulder, turned
 *                 by the look_x action, colliding; dynamic, portal
 *                 traveller, saved globally
 *   dolly         dolly_camera: disabled (a timeline's shot), on the open
 *                 spline (else the first), aimed with a hard look-at at the
 *                 selected entity, 50 degrees
 *   look at       look_at_camera: disabled, fixed where it is made, a hard
 *                 look-at at the selected entity
 *
 * UI anchors: cam.gizmo.<name>, cam.look.<name>, cam.release, cam.gizmos,
 * cam.create, cam.create.<brain|third_person|dolly|look_at>. */
#include "ed_anim.h"
#include "ed_imgui.h"
#include "kly/assets.h"
#include "kly/camera.h"
#include "kly/physics.h"
#include "kly/ecs.h"
#include "kly/editor_undo.h"
#include "kly/portal.h"
#include "kly/runtime.h"
#include "kly/save.h"
#include "kly/terrain.h"
#include "kly/world.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static const EdTheme *th(const KlyEditor *ed) { return ed->light ? &ed->theme_light : &ed->theme_dark; }
static ImU32 tc(const KlyEditor *ed, EdColor c) { return ed_rgba(th(ed)->colors[c]); }

/* An entity's position in active-zone space. */
static KlyMat4 world_of(KlyEditor *ed, EdAnim *a, KlyEntity e) {
    KlyMat4 m = ed_anim_entity_matrix(a, e);
    KlyZoneKey z = ed_entity_zone(ed, e);
    if (z && z != ed->zones.active && ed->zones.world)
        m = kly_mat4_mul(kly_mat4_translate(ed_zone_offset(ed, kly_world_zone_anchor(ed->zones.world, z))), m);
    return m;
}

static KlyVec3 zone_offset_of(KlyEditor *ed, KlyEntity e) {
    KlyZoneKey z = ed_entity_zone(ed, e);
    if (z && z != ed->zones.active && ed->zones.world) return ed_zone_offset(ed, kly_world_zone_anchor(ed->zones.world, z));
    return kly_v3(0, 0, 0);
}

/* The open timeline's property-track value of a camera field at the cursor. */
static bool timeline_value(EdAnim *a, uint64_t guid, const char *path, float *out) {
    EdTimelineDoc *d = a->tl.open ? ed_anim_timeline_doc(a, a->tl.open) : NULL;
    if (!d) return false;
    kly_vec_foreach(KlyTimelineTrack, tr, &d->tl.tracks) {
        if (tr->type != KLY_TRACK_PROPERTY || tr->muted || tr->guid != guid) continue;
        int32_t ci = kly_clip_find_channel(&tr->curves, path, 0);
        if (ci < 0) continue;
        *out = kly_fcurve_eval(&tr->curves.channels.data[ci].curve, a->t.time);
        return true;
    }
    return false;
}

/* Where a virtual camera is and looks, as the editor previews it. */
typedef struct CamView {
    KlyVec3 pos, fwd, up;
    float fov_deg;
    bool on_track;
} CamView;

static CamView cam_view(KlyEditor *ed, EdAnim *a, KlyEntity e) {
    KlyEcs *ecs = ed->ecs;
    KlyMat4 m = world_of(ed, a, e);
    CamView v = { kly_v3(m.m[12], m.m[13], m.m[14]), kly_v3_norm(kly_v3(-m.m[8], -m.m[9], -m.m[10])),
                  kly_v3_norm(kly_v3(m.m[4], m.m[5], m.m[6])), 60.0f, false };
    const KlyVirtualCamera *vc = kly_get(ecs, e, KlyVirtualCamera);
    if (vc && vc->fov_deg > 1.0f) v.fov_deg = vc->fov_deg;
    const KlyCamDolly *dolly = kly_get(ecs, e, KlyCamDolly);
    const KlySpline *sp = dolly ? kly_anim_library_spline(a->lib, dolly->path) : NULL;
    if (sp) {
        float u = dolly->position;
        timeline_value(a, kly_entity_guid(ecs, e), "KlyCamDolly.position", &u);
        KlyVec3 p, t, up;
        kly_spline_eval(sp, KLY_CLAMP(u, 0.0f, 1.0f), &p, &t, &up);
        v.pos = kly_v3_add(kly_v3_add(p, dolly->offset), zone_offset_of(ed, e));
        v.on_track = true;
    }
    KlyEntity look = vc && vc->look_at ? kly_entity_by_guid(ecs, vc->look_at) : 0;
    if (look) {
        KlyMat4 lm = world_of(ed, a, look);
        KlyVec3 target = kly_v3_add(kly_v3(lm.m[12], lm.m[13], lm.m[14]), kly_v3(0, 1.2f, 0)); /* about chest height */
        KlyVec3 d = kly_v3_sub(target, v.pos);
        if (kly_v3_len(d) > 1e-3f) {
            v.fwd = kly_v3_norm(d);
            v.up = kly_v3(0, 1, 0);
        }
    }
    return v;
}

static void line(KlyEditor *ed, ImDrawList *dl, KlyVec3 a, KlyVec3 b, ImU32 c, float w) { ed_viewport_line(ed, dl, a, b, c, w); }

static void dot(KlyEditor *ed, ImDrawList *dl, KlyVec3 p, float r, ImU32 c) {
    float sx, sy;
    if (ed_viewport_project(ed, p, &sx, &sy)) ImDrawList_AddCircleFilled(dl, ed_v2(sx, sy), r, c, 8);
}

/* ---- occlusion, for display ----
 * The editor runs no physics world (play mode does, in its own process),
 * so a deoccluder gizmo tests the scene's colliders directly with the
 * camera system's rules (camera.c, clear_to): the bodies a runtime would
 * make (KlyRigidBody + KlyCollider, sensors and other layers left out),
 * the cast from min_target_distance out to distance_limit, the target's
 * own body and entities with the ignore tag skipped, shapes the cast
 * starts inside ignored. The cast is a sphere of the deoccluder's radius
 * against primitive colliders: exact for spheres and capsules, the box
 * grown by the radius for boxes (corners count a little early), cylinders
 * as their capsule. Asset colliders (mesh, hull, heightfield, compound)
 * are tested against their model's collision triangles
 * (kly_cooked_model_triangles, what physics builds them from) through a
 * BVH kept per asset and cook: exact for mesh colliders; a hull or a
 * compound of hulls doesn't occlude where it fills a concavity, a
 * heightfield (the model's highest surface) where the model overhangs.
 * The terrain is tested against its height samples' triangles near the
 * cast (the static surface physics collides with: split along the cells'
 * (0,0)-(1,1) diagonal, holes left out). Triangles count from their front
 * only, as physics casts do, and one the cast starts touching is skipped.
 * It only colours the gizmo: nothing here touches the simulation. */

typedef struct OcclTri {
    KlyVec3 a, b, c;
} OcclTri;

/* A BVH node: a leaf holds tris [first, first + count), an inner node
 * (count 0) its children at left and left + 1. */
typedef struct OcclNode {
    KlyAabb box;
    uint32_t first, count, left;
} OcclNode;

typedef struct OcclMesh {
    uint64_t guid, cook_key;
    KlyVec(OcclTri) tris;   /* the model's collision triangles, model space */
    KlyVec(OcclNode) nodes; /* [0] = the root */
    bool used;
} OcclMesh;

struct EdOcclCache {
    KlyVec(OcclMesh *) meshes;
};

typedef struct OcclShape {
    KlyEntity e;
    uint32_t type, layer;
    KlyVec3 pos;
    KlyQuat rot;
    KlyVec3 half;   /* boxes */
    float radius, half_height;
    const OcclMesh *mesh; /* asset colliders */
} OcclShape;
typedef KlyVec(OcclShape) OcclShapeVec;

static void occl_mesh_free(OcclMesh *m) {
    kly_vec_free(&m->tris);
    kly_vec_free(&m->nodes);
    kly_free(m);
}

void ed_anim_camera_free(EdAnim *a) {
    EdOcclCache *c = a->cam.occl;
    if (!c) return;
    kly_vec_foreach(OcclMesh *, m, &c->meshes) occl_mesh_free(*m);
    kly_vec_free(&c->meshes);
    kly_free(c);
    a->cam.occl = NULL;
}

static KlyAabb tri_box(const OcclTri *t) {
    return (KlyAabb){ kly_v3_min(t->a, kly_v3_min(t->b, t->c)), kly_v3_max(t->a, kly_v3_max(t->b, t->c)) };
}

typedef struct OcclKey {
    float key;
    uint32_t i;
} OcclKey;

static int cmp_occl_key(const void *x, const void *y) {
    const OcclKey *p = x, *q = y;
    if (p->key != q->key) return p->key < q->key ? -1 : 1;
    return p->i < q->i ? -1 : p->i > q->i;
}

/* Builds node `at` over tris [first, first + count) (reordering them):
 * split at the median of the widest axis of their centres, leaves of four. */
static void occl_build(OcclMesh *m, uint32_t at, uint32_t first, uint32_t count, OcclKey *keys, OcclTri *tmp) {
    KlyAabb box = tri_box(&m->tris.data[first]);
    KlyAabb cb = { kly_v3(FLT_MAX, FLT_MAX, FLT_MAX), kly_v3(-FLT_MAX, -FLT_MAX, -FLT_MAX) };
    for (uint32_t i = first; i < first + count; i++) {
        KlyAabb b = tri_box(&m->tris.data[i]);
        box.min = kly_v3_min(box.min, b.min);
        box.max = kly_v3_max(box.max, b.max);
        KlyVec3 c = kly_v3_scale(kly_v3_add(b.min, b.max), 0.5f);
        cb.min = kly_v3_min(cb.min, c);
        cb.max = kly_v3_max(cb.max, c);
    }
    m->nodes.data[at] = (OcclNode){ box, first, count, 0 };
    if (count <= 4) return;
    KlyVec3 ext = kly_v3_sub(cb.max, cb.min);
    int axis = ext.x >= ext.y && ext.x >= ext.z ? 0 : ext.y >= ext.z ? 1 : 2;
    for (uint32_t i = 0; i < count; i++) {
        KlyAabb b = tri_box(&m->tris.data[first + i]);
        keys[i] = (OcclKey){ (&b.min.x)[axis] + (&b.max.x)[axis], first + i };
    }
    qsort(keys, count, sizeof *keys, cmp_occl_key);
    for (uint32_t i = 0; i < count; i++) tmp[i] = m->tris.data[keys[i].i];
    memcpy(&m->tris.data[first], tmp, sizeof *tmp * count);
    uint32_t half = count / 2, left = m->nodes.len;
    kly_vec_push(&m->nodes, ((OcclNode){ { { 0 } }, 0, 0, 0 }));
    kly_vec_push(&m->nodes, ((OcclNode){ { { 0 } }, 0, 0, 0 }));
    m->nodes.data[at].count = 0;
    m->nodes.data[at].left = left;
    occl_build(m, left, first, half, keys, tmp);
    occl_build(m, left + 1, first + half, count - half, keys, tmp);
}

/* The collision triangles of an asset collider's model and their BVH,
 * cached by GUID and cook key; NULL while it isn't cooked. */
static const OcclMesh *occl_mesh(KlyEditor *ed, EdAnim *a, uint64_t guid) {
    KlyAssetDb *db = kly_editor_assets(ed);
    KlyAssetInfo info;
    if (!db || !guid || !kly_assets_info(db, guid, &info) || !info.cook_key) return NULL;
    if (!a->cam.occl) a->cam.occl = KLY_NEW(EdOcclCache);
    EdOcclCache *c = a->cam.occl;
    kly_vec_foreach(OcclMesh *, mp, &c->meshes) if ((*mp)->guid == guid && (*mp)->cook_key == info.cook_key) {
        (*mp)->used = true;
        return (*mp)->tris.len ? *mp : NULL;
    }
    OcclMesh *m = KLY_NEW(OcclMesh);
    m->guid = guid, m->cook_key = info.cook_key, m->used = true;
    KlyMappedFile f;
    KlyModelView v;
    if (kly_assets_map(db, guid, &f)) {
        if (kly_cooked_model_view(f.data, f.size, &v)) {
            KlyModelPoints pts = { 0 };
            KlyModelIndices idx = { 0 };
            kly_cooked_model_triangles(&v, kly_mat4_identity(), false, &pts, &idx);
            for (uint32_t i = 0; i + 2 < idx.len; i += 3)
                kly_vec_push(&m->tris, ((OcclTri){ pts.data[idx.data[i]], pts.data[idx.data[i + 1]], pts.data[idx.data[i + 2]] }));
            kly_vec_free(&pts);
            kly_vec_free(&idx);
        }
        kly_cooked_unmap(&f);
    }
    if (m->tris.len) {
        OcclKey *keys = KLY_NEW_ARRAY(OcclKey, m->tris.len);
        OcclTri *tmp = KLY_NEW_ARRAY(OcclTri, m->tris.len);
        kly_vec_push(&m->nodes, ((OcclNode){ { { 0 } }, 0, 0, 0 }));
        occl_build(m, 0, 0, m->tris.len, keys, tmp);
        kly_free(keys);
        kly_free(tmp);
    }
    /* an older cook of the same asset goes */
    for (uint32_t i = 0; i < c->meshes.len; i++)
        if (c->meshes.data[i]->guid == guid) {
            occl_mesh_free(c->meshes.data[i]);
            kly_vec_swap_remove(&c->meshes, i);
            break;
        }
    kly_vec_push(&c->meshes, m);
    return m->tris.len ? m : NULL;
}

/* Earliest t in [0, len] where the ray o + t d (d unit) enters the sphere
 * (c, r); <0 when it misses or starts inside. */
static float ray_sphere(KlyVec3 o, KlyVec3 d, float len, KlyVec3 c, float r) {
    KlyVec3 m = kly_v3_sub(o, c);
    float b = kly_v3_dot(m, d), cc = kly_v3_dot(m, m) - r * r;
    if (cc <= 0) return -2.0f; /* inside */
    float disc = b * b - cc;
    if (b > 0 || disc < 0) return -1.0f;
    float t = -b - sqrtf(disc);
    return t <= len ? t : -1.0f;
}

/* The ray against the capsule (segment p0-p1, radius r). */
static float ray_capsule(KlyVec3 o, KlyVec3 d, float len, KlyVec3 p0, KlyVec3 p1, float r) {
    KlyVec3 ax = kly_v3_sub(p1, p0);
    float al = kly_v3_len(ax);
    if (al < 1e-6f) return ray_sphere(o, d, len, p0, r);
    KlyVec3 u = kly_v3_scale(ax, 1.0f / al);
    /* inside? the closest point of the segment to o */
    KlyVec3 m = kly_v3_sub(o, p0);
    float h = KLY_CLAMP(kly_v3_dot(m, u), 0.0f, al);
    if (kly_v3_len2(kly_v3_sub(o, kly_v3_add(p0, kly_v3_scale(u, h)))) <= r * r) return -2.0f;
    float best = -1.0f;
    /* the side: the ray against the infinite cylinder, within the segment */
    KlyVec3 dp = kly_v3_sub(d, kly_v3_scale(u, kly_v3_dot(d, u))), mp = kly_v3_sub(m, kly_v3_scale(u, kly_v3_dot(m, u)));
    float A = kly_v3_dot(dp, dp), B = kly_v3_dot(dp, mp), C = kly_v3_dot(mp, mp) - r * r;
    if (A > 1e-12f) {
        float disc = B * B - A * C;
        if (disc >= 0) {
            float t = (-B - sqrtf(disc)) / A;
            float y = kly_v3_dot(kly_v3_add(m, kly_v3_scale(d, t)), u);
            if (t >= 0 && t <= len && y >= 0 && y <= al) best = t;
        }
    }
    float t0 = ray_sphere(o, d, len, p0, r), t1 = ray_sphere(o, d, len, p1, r);
    if (t0 >= 0 && (best < 0 || t0 < best)) best = t0;
    if (t1 >= 0 && (best < 0 || t1 < best)) best = t1;
    return best;
}

/* The ray against the box (centre c, rotation q, half extents h). */
static float ray_box(KlyVec3 o, KlyVec3 d, float len, KlyVec3 c, KlyQuat q, KlyVec3 h) {
    KlyQuat iq = kly_quat_conj(q);
    KlyVec3 lo = kly_quat_rotate(iq, kly_v3_sub(o, c)), ld = kly_quat_rotate(iq, d);
    const float *po = &lo.x, *pd = &ld.x, *ph = &h.x;
    if (fabsf(lo.x) <= h.x && fabsf(lo.y) <= h.y && fabsf(lo.z) <= h.z) return -2.0f;
    float tmin = 0.0f, tmax = len;
    for (int k = 0; k < 3; k++) {
        if (fabsf(pd[k]) < 1e-9f) {
            if (po[k] < -ph[k] || po[k] > ph[k]) return -1.0f;
            continue;
        }
        float a = (-ph[k] - po[k]) / pd[k], b = (ph[k] - po[k]) / pd[k];
        if (a > b) {
            float tmp = a;
            a = b, b = tmp;
        }
        if (a > tmin) tmin = a;
        if (b < tmax) tmax = b;
        if (tmin > tmax) return -1.0f;
    }
    return tmin;
}

/* The point of triangle abc closest to p (Ericson, Real-Time Collision
 * Detection 5.1.5). */
static KlyVec3 closest_on_tri(KlyVec3 p, KlyVec3 a, KlyVec3 b, KlyVec3 c) {
    KlyVec3 ab = kly_v3_sub(b, a), ac = kly_v3_sub(c, a), ap = kly_v3_sub(p, a);
    float d1 = kly_v3_dot(ab, ap), d2 = kly_v3_dot(ac, ap);
    if (d1 <= 0 && d2 <= 0) return a;
    KlyVec3 bp = kly_v3_sub(p, b);
    float d3 = kly_v3_dot(ab, bp), d4 = kly_v3_dot(ac, bp);
    if (d3 >= 0 && d4 <= d3) return b;
    float vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) return kly_v3_add(a, kly_v3_scale(ab, d1 / (d1 - d3)));
    KlyVec3 cp = kly_v3_sub(p, c);
    float d5 = kly_v3_dot(ab, cp), d6 = kly_v3_dot(ac, cp);
    if (d6 >= 0 && d5 <= d6) return c;
    float vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) return kly_v3_add(a, kly_v3_scale(ac, d2 / (d2 - d6)));
    float va = d3 * d6 - d5 * d4;
    if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0)
        return kly_v3_add(b, kly_v3_scale(kly_v3_sub(c, b), (d4 - d3) / ((d4 - d3) + (d5 - d6))));
    float den = 1.0f / (va + vb + vc);
    return kly_v3_add(a, kly_v3_add(kly_v3_scale(ab, vb * den), kly_v3_scale(ac, vc * den)));
}

/* Earliest t in [0, len] where a sphere of radius r moving along o + t d
 * (d unit) touches triangle abc from its front (counter-clockwise) side;
 * -1 when it doesn't, -2 when it starts touching (the cast skips it). */
static float sweep_tri(KlyVec3 o, KlyVec3 d, float len, KlyVec3 a, KlyVec3 b, KlyVec3 c, float r) {
    KlyVec3 n = kly_v3_cross(kly_v3_sub(b, a), kly_v3_sub(c, a));
    float nl = kly_v3_len(n);
    if (nl < 1e-12f) return -1.0f;
    n = kly_v3_scale(n, 1.0f / nl);
    float dn = kly_v3_dot(d, n);
    if (dn >= 0) return -1.0f; /* a back face, or along the plane: physics casts ignore it */
    KlyVec3 q = closest_on_tri(o, a, b, c);
    if (kly_v3_len2(kly_v3_sub(o, q)) <= r * r) return -2.0f;
    float dist = kly_v3_dot(kly_v3_sub(o, a), n);
    if (dist < -r) return -1.0f; /* behind it, moving away */
    if (dist >= r) { /* the face first, where the sphere's lowest point lands inside */
        float t = (dist - r) / -dn;
        if (t > len) return -1.0f;
        KlyVec3 p = kly_v3_sub(kly_v3_add(o, kly_v3_scale(d, t)), kly_v3_scale(n, r));
        KlyVec3 cq = closest_on_tri(p, a, b, c);
        if (kly_v3_len2(kly_v3_sub(p, cq)) <= 1e-10f * (1.0f + kly_v3_len2(p))) return t;
    }
    if (!(r > 0)) return -1.0f;
    /* else an edge or a corner: the edges' capsules */
    float best = -1.0f;
    const KlyVec3 e0[3] = { a, b, c }, e1[3] = { b, c, a };
    for (int k = 0; k < 3; k++) {
        float t = ray_capsule(o, d, len, e0[k], e1[k], r);
        if (t >= 0 && (best < 0 || t < best)) best = t;
    }
    return best;
}

/* Does the segment o + t d, t in [0, len], come within r of the box? */
static bool seg_box(KlyVec3 o, KlyVec3 d, float len, KlyAabb b, float r) {
    float tmin = 0.0f, tmax = len;
    const float *po = &o.x, *pd = &d.x, *lo = &b.min.x, *hi = &b.max.x;
    for (int k = 0; k < 3; k++) {
        float l = lo[k] - r, h = hi[k] + r;
        if (fabsf(pd[k]) < 1e-12f) {
            if (po[k] < l || po[k] > h) return false;
            continue;
        }
        float t0 = (l - po[k]) / pd[k], t1 = (h - po[k]) / pd[k];
        if (t0 > t1) {
            float tmp = t0;
            t0 = t1, t1 = tmp;
        }
        if (t0 > tmin) tmin = t0;
        if (t1 < tmax) tmax = t1;
        if (tmin > tmax) return false;
    }
    return true;
}

/* The earliest hit of the sphere cast against a mesh (its model space):
 * the BVH's nodes the cast passes near, their triangles. */
static float sweep_mesh(const OcclMesh *m, KlyVec3 o, KlyVec3 d, float len, float r) {
    uint32_t stack[64], sp = 0;
    float best = -1.0f;
    stack[sp++] = 0;
    while (sp) {
        const OcclNode *nd = &m->nodes.data[stack[--sp]];
        if (!seg_box(o, d, best >= 0 ? best : len, nd->box, r)) continue;
        if (nd->count) {
            for (uint32_t i = nd->first; i < nd->first + nd->count; i++) {
                const OcclTri *t = &m->tris.data[i];
                float h = sweep_tri(o, d, best >= 0 ? best : len, t->a, t->b, t->c, r);
                if (h >= 0 && (best < 0 || h < best)) best = h;
            }
        } else if (sp + 2 <= KLY_ARRAY_COUNT(stack)) {
            stack[sp++] = nd->left;
            stack[sp++] = nd->left + 1;
        }
    }
    return best;
}

/* The sphere cast against the terrain (positions in the active zone's
 * frame): every cell of height samples within reach of the segment, its
 * two triangles as physics' heightfield splits them, none with a hole. */
#define OCCL_TERRAIN_MAX_CELLS 65536u
static float sweep_terrain(KlyEditor *ed, KlyVec3 o, KlyVec3 d, float len, float r) {
    KlyTerrain *t = ed_terrain_current(ed);
    if (!t) return -1.0f;
    KlyDVec3 org = ed_active_origin(ed);
    KlyVec3 e = kly_v3_add(o, kly_v3_scale(d, len));
    KlyVec2 sp = kly_terrain_spacing(t);
    double pad = (double)r + (double)KLY_MAX(sp.x, sp.y);
    double x0 = org.x + KLY_MIN(o.x, e.x) - pad, x1 = org.x + KLY_MAX(o.x, e.x) + pad;
    double z0 = org.z + KLY_MIN(o.z, e.z) - pad, z1 = org.z + KLY_MAX(o.z, e.z) + pad;
    int64_t gx0, gz0, gx1, gz1;
    kly_terrain_sample_of(t, x0, z0, &gx0, &gz0);
    kly_terrain_sample_of(t, x1, z1, &gx1, &gz1);
    if (gx1 < gx0 || gz1 < gz0 || (uint64_t)(gx1 - gx0 + 1) * (uint64_t)(gz1 - gz0 + 1) > OCCL_TERRAIN_MAX_CELLS) return -1.0f;
    float best = -1.0f;
    for (int64_t gz = gz0; gz < gz1; gz++)
        for (int64_t gx = gx0; gx < gx1; gx++) {
            KlyVec3 v[4];
            bool ok = true;
            for (int k = 0; k < 4 && ok; k++) {
                int64_t sx = gx + (k & 1), sz = gz + (k >> 1);
                bool hole = false;
                float h = 0;
                double wx = kly_terrain_sample_x(t, sx), wz = kly_terrain_sample_z(t, sz);
                ok = kly_terrain_get_hole(t, sx, sz, &hole) && !hole && kly_terrain_height_at(t, wx, wz, &h);
                v[k] = kly_v3((float)(wx - org.x), (float)((double)h - org.y), (float)(wz - org.z));
            }
            if (!ok) continue; /* off the terrain, or a hole sample: no triangle touching it */
            /* v[0] = (x, z), v[1] = (x+1, z), v[2] = (x, z+1), v[3] = (x+1, z+1); fronts up */
            float h0 = sweep_tri(o, d, best >= 0 ? best : len, v[0], v[2], v[3], r);
            float h1 = sweep_tri(o, d, best >= 0 ? best : len, v[0], v[3], v[1], r);
            if (h0 >= 0 && (best < 0 || h0 < best)) best = h0;
            if (h1 >= 0 && (best < 0 || h1 < best)) best = h1;
        }
    return best;
}

/* The scene's bodies as the runtime would make them (positions in the
 * active zone's frame, like the gizmos). */
static void occl_gather(KlyEditor *ed, EdAnim *a, OcclShapeVec *out) {
    KlyQuery *q = kly_query_new(ed->ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(KlyRigidBody), KLY_ACCESS_READ },
                                                                     { KLY_ID(KlyCollider), KLY_ACCESS_READ },
                                                                     { KLY_ID(KlyTransform), KLY_ACCESS_READ } } });
    for (KlyIter it = kly_query_iter(ed->ecs, q); kly_query_next(&it);) {
        const KlyRigidBody *rb = kly_field(&it, KlyRigidBody, 0);
        const KlyCollider *col = kly_field(&it, KlyCollider, 1);
        for (uint32_t i = 0; i < it.count; i++) {
            if (rb[i].sensor || col[i].type >= KLY_SHAPE_TYPE_COUNT) continue;
            const OcclMesh *mesh = col[i].type > KLY_SHAPE_CYLINDER ? occl_mesh(ed, a, col[i].asset) : NULL;
            if (col[i].type > KLY_SHAPE_CYLINDER && !mesh) continue; /* not cooked (yet) */
            uint32_t layer = rb[i].layer ? rb[i].layer
                             : rb[i].motion == KLY_MOTION_STATIC    ? KLY_LAYER_STATIC
                             : rb[i].motion == KLY_MOTION_KINEMATIC ? KLY_LAYER_KINEMATIC
                                                                     : KLY_LAYER_DYNAMIC;
            KlyMat4 m = world_of(ed, a, it.entities[i]);
            const KlyTransform *t = kly_get(ed->ecs, it.entities[i], KlyTransform);
            /* sized as physics sizes them: the entity's scale (absolute, at
             * least a tiny size) per axis for a box, the largest axis for a
             * sphere's radius, X/Z for a capsule's radius and Y for its height */
            KlyVec3 sc = t ? kly_v3(KLY_MAX(fabsf(t->scale.x), 1e-4f), KLY_MAX(fabsf(t->scale.y), 1e-4f),
                                    KLY_MAX(fabsf(t->scale.z), 1e-4f))
                           : kly_v3(1, 1, 1);
            float radial = KLY_MAX(sc.x, sc.z);
            float rs = col[i].type == KLY_SHAPE_SPHERE ? KLY_MAX(radial, sc.y) : radial;
            OcclShape s = { .e = it.entities[i], .type = col[i].type, .layer = layer, .pos = kly_v3(m.m[12], m.m[13], m.m[14]),
                            .rot = t ? t->rot : kly_quat_identity(),
                            .half = kly_v3(col[i].half_extents.x * sc.x, col[i].half_extents.y * sc.y,
                                           col[i].half_extents.z * sc.z),
                            .radius = col[i].radius * rs, .half_height = col[i].half_height * sc.y, .mesh = mesh };
            kly_vec_push(out, s);
        }
    }
    kly_query_free(ed->ecs, q);
}

/* Fraction of target -> p the deoccluder sees clear (1 = clear), by
 * camera.c's clear_to rules against the gathered shapes and the terrain. */
static float occl_clear(KlyEditor *ed, const OcclShapeVec *shapes, KlyEntity ignore, KlyVec3 tgt, KlyVec3 p,
                        const KlyCamDeoccluder *d) {
    KlyVec3 dir = kly_v3_sub(p, tgt);
    float len = kly_v3_len(dir);
    if (len < 1e-5f) return 1.0f;
    dir = kly_v3_scale(dir, 1.0f / len);
    float s0 = KLY_CLAMP(d->min_target_distance, 0.0f, len), s1 = d->distance_limit > 0 ? KLY_MIN(d->distance_limit, len) : len;
    if (!(s1 > s0 + 1e-5f)) return 1.0f;
    uint32_t mask = d->layers ? d->layers
                              : KLY_LAYER_BIT(KLY_LAYER_STATIC) | KLY_LAYER_BIT(KLY_LAYER_DYNAMIC) | KLY_LAYER_BIT(KLY_LAYER_KINEMATIC);
    mask &= ~d->ignore_layers;
    if (!mask) return 1.0f;
    KlyId tag = d->ignore_tag && d->ignore_tag[0] ? kly_component_lookup(ed->ecs, d->ignore_tag) : 0;
    KlyVec3 o = kly_v3_add(tgt, kly_v3_scale(dir, s0));
    float seg = s1 - s0, r = d->radius > 0 ? d->radius : 0.0f, best = -1.0f;
    for (uint32_t i = 0; i < shapes->len; i++) {
        const OcclShape *s = &shapes->data[i];
        if (s->e == ignore || !(mask & KLY_LAYER_BIT(s->layer)) || (tag && kly_has_id(ed->ecs, s->e, tag))) continue;
        float t = -1.0f;
        KlyVec3 up = kly_quat_rotate(s->rot, kly_v3(0, s->half_height, 0));
        if (s->mesh) { /* the cast in the body's frame (unscaled: an approximation for scaled asset colliders) */
            KlyQuat iq = kly_quat_conj(s->rot);
            t = sweep_mesh(s->mesh, kly_quat_rotate(iq, kly_v3_sub(o, s->pos)), kly_quat_rotate(iq, dir), seg, r);
        } else {
            switch (s->type) {
            case KLY_SHAPE_SPHERE: t = ray_sphere(o, dir, seg, s->pos, s->radius + r); break;
            case KLY_SHAPE_BOX:
                t = ray_box(o, dir, seg, s->pos, s->rot, kly_v3_add(s->half, kly_v3(r, r, r)));
                break;
            default: t = ray_capsule(o, dir, seg, kly_v3_sub(s->pos, up), kly_v3_add(s->pos, up), s->radius + r); break;
            }
        }
        if (t >= 0 && (best < 0 || t < best)) best = t;
    }
    if (mask & KLY_LAYER_BIT(KLY_LAYER_STATIC)) { /* the terrain's bodies are static */
        float t = sweep_terrain(ed, o, dir, best >= 0 ? best : seg, r);
        if (t >= 0 && (best < 0 || t < best)) best = t;
    }
    if (best < 0) return 1.0f;
    return (s0 + best) / len;
}

float ed_anim_camera_clearance(KlyEditor *ed, EdAnim *a, KlyEntity ignore, KlyVec3 target, KlyVec3 p,
                               const struct KlyCamDeoccluder *d) {
    OcclShapeVec shapes = { 0 };
    occl_gather(ed, a, &shapes);
    float f = occl_clear(ed, &shapes, ignore, target, p, d);
    kly_vec_free(&shapes);
    return f;
}

static const char *const strategy_names[3] = { "pull forward", "around, same height", "around, same distance" };

/* The deoccluder (kly/camera.h) as the camera system would run it: the
 * sphere cast from the target towards the camera over the part it tests
 * (min_target_distance out to distance_limit), the camera radius, the
 * minimum distance, and the probe positions its strategy tries (yaw steps
 * each way around the target, then rising pitch steps for "same
 * distance"). The cast and each probe are tested against the scene's
 * colliders (occl_clear): the blocked part of the cast is drawn red up to
 * the camera with the hit marked, probes the strategy could move to are
 * green, blocked ones red. Returns the probes drawn. */
static uint32_t deoccluder_gizmo(KlyEditor *ed, EdAnim *a, ImDrawList *dl, const KlyCamDeoccluder *d, const OcclShapeVec *shapes,
                                 KlyEntity target, KlyVec3 tgt, KlyVec3 cam) {
    KlyVec3 off = kly_v3_sub(cam, tgt);
    float dist = kly_v3_len(off);
    if (dist < 1e-4f) return 0;
    KlyVec3 dir = kly_v3_scale(off, 1.0f / dist);
    ImU32 dc = ed_rgba(0xf0a040ff);
    float s0 = KLY_CLAMP(d->min_target_distance, 0.0f, dist), s1 = d->distance_limit > 0 ? KLY_MIN(d->distance_limit, dist) : dist;
    if (s0 > 0) line(ed, dl, tgt, kly_v3_add(tgt, kly_v3_scale(dir, s0)), ed_alpha(dc, 0.35f), 1.0f); /* ignored near the target */
    float clear = occl_clear(ed, shapes, target, tgt, cam, d), hit = clear * dist;
    ImU32 blocked_c = ed_rgba(0xe04848ff), free_c = ed_rgba(0x58c070ff);
    if (clear < 1.0f) {
        a->cam.deo_blocked++;
        if (hit > s0) line(ed, dl, kly_v3_add(tgt, kly_v3_scale(dir, s0)), kly_v3_add(tgt, kly_v3_scale(dir, hit)), dc, 2.5f);
        line(ed, dl, kly_v3_add(tgt, kly_v3_scale(dir, hit)), cam, blocked_c, 3.0f);
        dot(ed, dl, kly_v3_add(tgt, kly_v3_scale(dir, hit)), 5.0f, blocked_c);
    } else if (s1 > s0) {
        line(ed, dl, kly_v3_add(tgt, kly_v3_scale(dir, s0)), kly_v3_add(tgt, kly_v3_scale(dir, s1)), dc, 2.5f);
    }
    /* the cast sphere at the camera end, and the minimum distance */
    KlyVec3 side = kly_v3_len2(kly_v3_cross(dir, kly_v3(0, 1, 0))) > 1e-6f ? kly_v3_norm(kly_v3_cross(dir, kly_v3(0, 1, 0))) : kly_v3(1, 0, 0);
    KlyVec3 upv = kly_v3_cross(side, dir), end = kly_v3_add(tgt, kly_v3_scale(dir, s1)), prev = { 0 };
    float r = d->radius > 0 ? d->radius : 0.05f;
    for (int k = 0; k <= 16; k++) {
        float an = (float)k / 16.0f * 2.0f * KLY_PI;
        KlyVec3 p = kly_v3_add(end, kly_v3_add(kly_v3_scale(side, cosf(an) * r), kly_v3_scale(upv, sinf(an) * r)));
        if (k) line(ed, dl, prev, p, dc, 1.5f);
        prev = p;
    }
    if (d->min_distance > 0 && d->min_distance < dist) dot(ed, dl, kly_v3_add(tgt, kly_v3_scale(dir, d->min_distance)), 4.0f, dc);
    uint32_t probes = 0;
    if (d->strategy != KLY_CAM_DEOCCLUDE_PULL_FORWARD) {
        uint32_t n = KLY_MIN(d->attempts, 32u);
        float step = (d->angle_step > 0 ? d->angle_step : 15.0f) * KLY_DEG2RAD;
        for (uint32_t k = 1; k <= n; k++)
            for (int sgn = 0; sgn < 2; sgn++) {
                KlyQuat q = kly_quat_axis_angle(kly_v3(0, 1, 0), (sgn ? -1.0f : 1.0f) * step * (float)k);
                KlyVec3 pp = kly_v3_add(tgt, kly_quat_rotate(q, off));
                bool ok = occl_clear(ed, shapes, target, tgt, pp, d) >= 1.0f;
                a->cam.deo_probes_clear += ok;
                dot(ed, dl, pp, 3.0f, ed_alpha(ok ? free_c : blocked_c, 0.9f));
                probes++;
            }
        if (d->strategy == KLY_CAM_DEOCCLUDE_PRESERVE_DISTANCE) {
            KlyVec3 h = kly_v3(off.x, 0, off.z);
            KlyVec3 right = kly_v3_len2(h) > 1e-8f ? kly_v3_norm(kly_v3_cross(kly_v3(0, 1, 0), h)) : kly_v3(1, 0, 0);
            for (uint32_t k = 1; k <= n; k++) {
                KlyVec3 p = kly_v3_add(tgt, kly_quat_rotate(kly_quat_axis_angle(right, -step * (float)k), off));
                if (p.y < cam.y) continue;
                bool ok = occl_clear(ed, shapes, target, tgt, p, d) >= 1.0f;
                a->cam.deo_probes_clear += ok;
                dot(ed, dl, p, 3.0f, ed_alpha(ok ? ed_rgba(0x60c0f0ff) : blocked_c, 0.9f));
                probes++;
            }
        }
    }
    float sx, sy;
    if (ed_viewport_project(ed, cam, &sx, &sy)) {
        char label[96];
        int len = snprintf(label, sizeof label, "%s, deocclude: %s", clear < 1.0f ? "occluded" : "clear",
                           strategy_names[d->strategy < 3 ? d->strategy : 0]);
        if (d->min_occlusion_time > 0 && len > 0 && (size_t)len < sizeof label)
            snprintf(label + len, sizeof label - (size_t)len, ", after %.2f s", (double)d->min_occlusion_time);
        ImDrawList_AddText_Vec2(dl, ed_v2(sx + 8, sy + 6), dc, label, NULL);
    }
    return probes;
}

/* Group framing: the bounds of the target group (members' positions grown
 * by their radii, weight > 0) the camera frames, and their centre. */
static bool group_gizmo(KlyEditor *ed, EdAnim *a, ImDrawList *dl, KlyEntity group, ImU32 col) {
    const KlyCamTargetGroup *tg = kly_get(ed->ecs, group, KlyCamTargetGroup);
    if (!tg) return false;
    KlyAabb b = kly_aabb_empty();
    kly_vec_foreach(const KlyCamGroupMember, m, &tg->members) {
        KlyEntity me = m->guid ? kly_entity_by_guid(ed->ecs, m->guid) : 0;
        if (!me || !(m->weight > 0)) continue;
        KlyMat4 mm = world_of(ed, a, me);
        KlyVec3 p = kly_v3(mm.m[12], mm.m[13], mm.m[14]), rr = kly_v3(m->radius, m->radius, m->radius);
        kly_aabb_expand(&b, kly_v3_sub(p, rr));
        kly_aabb_expand(&b, kly_v3_add(p, rr));
    }
    if (b.min.x > b.max.x) return false;
    KlyVec3 c[8];
    for (int k = 0; k < 8; k++) c[k] = kly_v3(k & 1 ? b.max.x : b.min.x, k & 2 ? b.max.y : b.min.y, k & 4 ? b.max.z : b.min.z);
    static const int edges[12][2] = { { 0, 1 }, { 2, 3 }, { 4, 5 }, { 6, 7 }, { 0, 2 }, { 1, 3 },
                                      { 4, 6 }, { 5, 7 }, { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 } };
    for (int k = 0; k < 12; k++) line(ed, dl, c[edges[k][0]], c[edges[k][1]], ed_alpha(col, 0.85f), 1.5f);
    KlyVec3 mid = kly_v3_scale(kly_v3_add(b.min, b.max), 0.5f);
    float s = 0.15f;
    line(ed, dl, kly_v3_sub(mid, kly_v3(s, 0, 0)), kly_v3_add(mid, kly_v3(s, 0, 0)), col, 2.0f);
    line(ed, dl, kly_v3_sub(mid, kly_v3(0, s, 0)), kly_v3_add(mid, kly_v3(0, s, 0)), col, 2.0f);
    line(ed, dl, kly_v3_sub(mid, kly_v3(0, 0, s)), kly_v3_add(mid, kly_v3(0, 0, s)), col, 2.0f);
    return true;
}

void ed_anim_camera_overlay(KlyEditor *ed, void *draw_list) {
    EdAnim *a = ed_anim(ed);
    if (!a || !ed->ecs) return;
    a->cam.drawn = 0;
    a->cam.deo_probes = a->cam.deoccluders = a->cam.group_boxes = 0;
    a->cam.deo_blocked = a->cam.deo_probes_clear = 0;
    OcclShapeVec shapes = { 0 };
    bool shapes_ready = false;
    if (!a->cam.show_gizmos) return;
    ImDrawList *dl = draw_list;
    uint64_t live = ed_anim_timeline_camera(a);
    KlyQuery *q = kly_query_new(ed->ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(KlyVirtualCamera), KLY_ACCESS_READ },
                                                                     { KLY_ID(KlyTransform), KLY_ACCESS_READ } } });
    for (KlyIter it = kly_query_iter(ed->ecs, q); kly_query_next(&it);) {
        const KlyVirtualCamera *vc = kly_field(&it, KlyVirtualCamera, 0);
        for (uint32_t i = 0; i < it.count; i++) {
            KlyEntity e = it.entities[i];
            if (e == a->cam.look_through) continue; /* we are inside it */
            CamView v = cam_view(ed, a, e);
            uint64_t g = kly_entity_guid(ed->ecs, e);
            ImU32 col = g == live ? tc(ed, ED_COL_ACCENT) : e == ed->selected ? tc(ed, ED_COL_ACCENT_HOVER) : ed_rgba(0xb56cd9ff);
            if (!vc[i].enabled && g != live) col = ed_alpha(col, 0.5f);
            /* frustum: 1 m deep */
            KlyVec3 r = kly_v3_norm(kly_v3_cross(v.fwd, v.up)), u = kly_v3_cross(r, v.fwd);
            float aspect = vc[i].aspect > 0 ? vc[i].aspect : 16.0f / 9.0f;
            float hh = tanf(v.fov_deg * 0.5f * KLY_DEG2RAD), hw = hh * aspect, depth = 1.0f;
            KlyVec3 c = kly_v3_add(v.pos, kly_v3_scale(v.fwd, depth)), q4[4];
            for (int k = 0; k < 4; k++) {
                float sx = (k == 1 || k == 2) ? 1.0f : -1.0f, sy = k >= 2 ? 1.0f : -1.0f;
                q4[k] = kly_v3_add(c, kly_v3_add(kly_v3_scale(r, sx * hw * depth), kly_v3_scale(u, sy * hh * depth)));
            }
            for (int k = 0; k < 4; k++) {
                line(ed, dl, v.pos, q4[k], col, 1.5f);
                line(ed, dl, q4[k], q4[(k + 1) % 4], col, 2.0f);
            }
            /* "up" tick */
            KlyVec3 top = kly_v3_add(c, kly_v3_scale(u, hh * depth * 1.4f));
            line(ed, dl, kly_v3_add(c, kly_v3_scale(u, hh * depth)), top, col, 2.0f);
            KlyEntity look = vc[i].look_at ? kly_entity_by_guid(ed->ecs, vc[i].look_at) : 0;
            if (look) {
                KlyMat4 lm = world_of(ed, a, look);
                line(ed, dl, v.pos, kly_v3(lm.m[12], lm.m[13] + 1.2f, lm.m[14]), ed_alpha(col, 0.5f), 1.0f);
            }
            KlyEntity follow = vc[i].follow ? kly_entity_by_guid(ed->ecs, vc[i].follow) : 0;
            if (follow) {
                KlyMat4 fm = world_of(ed, a, follow);
                line(ed, dl, v.pos, kly_v3(fm.m[12], fm.m[13], fm.m[14]), ed_alpha(tc(ed, ED_COL_TEXT_DIM), 0.6f), 1.0f);
            }
            /* deoccluder: what it casts and probes, around the look-at target (else the follow target) */
            const KlyCamDeoccluder *deo = kly_get(ed->ecs, e, KlyCamDeoccluder);
            KlyEntity dt = look ? look : follow;
            if (deo && dt) {
                KlyMat4 tm = world_of(ed, a, dt);
                KlyVec3 tp = kly_v3(tm.m[12], tm.m[13] + (look ? 1.2f : 0.0f), tm.m[14]);
                if (!shapes_ready) occl_gather(ed, a, &shapes), shapes_ready = true;
                a->cam.deo_probes += deoccluder_gizmo(ed, a, dl, deo, &shapes, dt, tp, v.pos);
                a->cam.deoccluders++;
            }
            /* group framing: the group's bounds */
            if (look && kly_has(ed->ecs, e, KlyCamGroupFraming) && group_gizmo(ed, a, dl, look, col)) a->cam.group_boxes++;
            /* dolly track */
            const KlyCamDolly *dolly = kly_get(ed->ecs, e, KlyCamDolly);
            const KlySpline *sp = dolly ? kly_anim_library_spline(a->lib, dolly->path) : NULL;
            if (sp) {
                KlyVec3 off = kly_v3_add(dolly->offset, zone_offset_of(ed, e)), prev = { 0 };
                for (int k = 0; k <= 48; k++) {
                    KlyVec3 p, tg, upv;
                    kly_spline_eval(sp, (float)k / 48.0f, &p, &tg, &upv);
                    p = kly_v3_add(p, off);
                    if (k) line(ed, dl, prev, p, ed_alpha(col, 0.8f), 2.0f);
                    prev = p;
                }
            }
            float sx, sy;
            if (ed_viewport_project(ed, v.pos, &sx, &sy)) {
                ImDrawList_AddCircleFilled(dl, ed_v2(sx, sy), 5.0f, col, 12);
                const char *nm = kly_entity_name(ed->ecs, e);
                ImDrawList_AddText_Vec2(dl, ed_v2(sx + 8, sy - 8), col, nm ? nm : "camera", NULL);
                char an[160];
                snprintf(an, sizeof an, "cam.gizmo.%s", nm ? nm : "camera");
                ed_kui_anchor_rect(an, sx - 6, sy - 6, 12, 12);
            }
            a->cam.drawn++;
        }
    }
    kly_query_free(ed->ecs, q);
    kly_vec_free(&shapes);
}

/* ---- look through ---- */

static void restore(KlyEditor *ed, EdAnim *a) {
    if (!a->cam.saved) return;
    ed->vp.cam.pos = a->cam.saved_pos;
    ed->vp.cam.yaw = a->cam.saved_yaw;
    ed->vp.cam.pitch = a->cam.saved_pitch;
    ed->vp.cam.fov_y = a->cam.saved_fov;
    a->cam.saved = false;
}

void ed_anim_camera_update(KlyEditor *ed) {
    EdAnim *a = ed_anim(ed);
    if (!a || !ed->ecs) return;
    KlyEntity e = a->cam.look_through;
    if (a->tl.preview_cameras) {
        uint64_t g = ed_anim_timeline_camera(a);
        KlyEntity te = g ? kly_entity_by_guid(ed->ecs, g) : 0;
        if (te) e = te;
    }
    if (e && (!kly_entity_alive(ed->ecs, e) || !kly_has(ed->ecs, e, KlyVirtualCamera))) e = 0;
    if (!e) {
        restore(ed, a);
        return;
    }
    if (!a->cam.saved) {
        a->cam.saved_pos = ed->vp.cam.pos;
        a->cam.saved_yaw = ed->vp.cam.yaw;
        a->cam.saved_pitch = ed->vp.cam.pitch;
        a->cam.saved_fov = ed->vp.cam.fov_y;
        a->cam.saved = true;
    }
    CamView v = cam_view(ed, a, e);
    ed->vp.cam.pos = v.pos;
    ed->vp.cam.pitch = asinf(KLY_CLAMP(v.fwd.y, -1.0f, 1.0f));
    ed->vp.cam.yaw = atan2f(-v.fwd.x, -v.fwd.z);
    ed->vp.cam.fov_y = v.fov_deg * KLY_DEG2RAD;
}

bool kly_editor_anim_look_through(KlyEditor *ed, uint64_t camera_guid) {
    EdAnim *a = ed_anim(ed);
    if (!a) return false;
    KlyEntity e = camera_guid ? kly_entity_by_guid(ed->ecs, camera_guid) : 0;
    if (camera_guid && (!e || !kly_has(ed->ecs, e, KlyVirtualCamera))) return false;
    a->cam.look_through = e;
    ed_anim_camera_update(ed);
    return true;
}

/* ---- creating cameras ---- */

static const char *const kind_names[4] = { "brain", "third_person", "dolly", "look_at" };
static const char *const kind_labels[4] = { "Camera brain (main camera)", "Third-person camera", "Dolly camera",
                                            "Look-at camera" };
static const char *const kind_entity[4] = { "main_camera", "player_camera", "dolly_camera", "look_at_camera" };

static bool name_used(KlyEcs *ecs, const char *name) {
    bool used = false;
    KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(KlyName), KLY_ACCESS_READ } } });
    for (KlyIter it = kly_query_iter(ecs, q); kly_query_next(&it) && !used;) {
        const KlyName *n = kly_field(&it, KlyName, 0);
        for (uint32_t i = 0; i < it.count; i++)
            if (n[i].name && strcmp(n[i].name, name) == 0) used = true;
    }
    kly_query_free(ecs, q);
    return used;
}

KlyEntity ed_anim_create_camera(KlyEditor *ed, int kind, uint64_t path);
KlyEntity ed_anim_create_camera(KlyEditor *ed, int kind, uint64_t path) {
    EdAnim *a = ed_anim(ed);
    if (!a || !ed->project || !ed->undo || kind < 0 || kind > 3) return 0;
    KlyZoneKey z = ed_zones_materialize_active(ed);
    if (!z) return 0;
    KlyEcs *ecs = ed->ecs;
    /* the aim: the selected entity (when it isn't a camera) */
    KlyEntity sel = ed->selected && kly_entity_alive(ecs, ed->selected) ? ed->selected : 0;
    uint64_t target = sel && !kly_has(ecs, sel, KlyVirtualCamera) && !kly_has(ecs, sel, KlyCamera) ? kly_entity_guid(ecs, sel) : 0;
    /* the dolly's track: the given spline, the open one, else the first */
    const KlySpline *sp = NULL;
    if (kind == 2) {
        if (!path) path = a->spl.open;
        if (!path && a->spl.docs.len) path = a->spl.docs.data[0].guid;
        sp = path ? kly_anim_library_spline(a->lib, path) : NULL;
    }
    char name[64];
    snprintf(name, sizeof name, "%s", kind_entity[kind]);
    for (int i = 2; i < 100 && name_used(ecs, name); i++) snprintf(name, sizeof name, "%s_%d", kind_entity[kind], i);
    const EdCamera *vc = &ed->vp.cam;
    KlyVec3 fwd = kly_v3(-sinf(vc->yaw) * cosf(vc->pitch), sinf(vc->pitch), -cosf(vc->yaw) * cosf(vc->pitch));
    KlyVec3 pos = kly_v3_add(vc->pos, kly_v3_scale(fwd, 3.0f));
    if (sp) kly_spline_eval(sp, 0.0f, &pos, NULL, NULL);
    KlyEntity zent = kly_world_zone_entity(ed->zones.world, z);
    KlyEntity e = kly_entity_new(ecs);
    kly_entity_set_guid(ecs, e, kly_guid_random()); // determinism: editor authoring GUID
    kly_entity_set_name(ecs, e, name);
    KlyTransform *t = kly_ensure(ecs, e, KlyTransform);
    t->pos = pos;
    t->rot = kly_quat_identity();
    t->scale = kly_v3(1, 1, 1);
    if (kind == 0) {
        KlyCamera *c = kly_ensure(ecs, e, KlyCamera);
        c->fov_deg = 60.0f, c->near_m = 0.1f, c->far_m = 4000.0f;
        KlyCameraBrain *b = kly_ensure(ecs, e, KlyCameraBrain);
        b->default_style = KLY_CAM_BLEND_EASE_IN_OUT;
        b->default_time = 1.0f;
    } else {
        KlyVirtualCamera *v = kly_ensure(ecs, e, KlyVirtualCamera);
        if (kind == 1) {
            v->priority = 10;
            v->follow = KLY_RUNTIME_PLAYER_GUID;
            KlyCamThirdPerson *tp = kly_ensure(ecs, e, KlyCamThirdPerson);
            tp->distance = 4.0f;
            tp->radius = 0.25f;
            tp->damping_out = 0.6f;
            tp->speed_x = 120.0f;
            kly_free(tp->input_x);
            tp->input_x = kly_strdup("look_x");
        } else {
            v->enabled = false;
            v->look_at = target;
            v->fov_deg = kind == 2 ? 50.0f : 60.0f;
            if (kind == 2) kly_ensure(ecs, e, KlyCamDolly)->path = path;
            kly_ensure(ecs, e, KlyCamHardLookAt);
        }
    }
    if (kind <= 1) {
        kly_add(ecs, e, KlyDynamic);
        kly_ensure(ecs, e, KlyPortalTraveller);
        kly_save_set_profile(ecs, e, KLY_SAVE_GLOBAL);
    }
    kly_add_id(ecs, e, kly_pair(KLY_ID(InZone), zent));
    kly_undo_record_created(ed->undo, e);
    ed_zones_mark_dirty(ed, z);
    ed->selected = e;
    ed_toast(ed, "Created %s", name);
    return e;
}

KlyEntity kly_editor_create_camera(KlyEditor *ed, KlyEditorCameraKind kind) { return ed_anim_create_camera(ed, (int)kind, 0); }

static bool cmd_create_camera(KlyEditor *ed, void *u) { return ed_anim_create_camera(ed, (int)(intptr_t)u, 0) != 0; }

void ed_anim_camera_commands(KlyEditor *ed);
void ed_anim_camera_commands(KlyEditor *ed) {
    static const char *const cmd[4] = { "edit.create_camera_brain", "edit.create_third_person_camera",
                                        "edit.create_dolly_camera", "edit.create_look_at_camera" };
    static const char *const label[4] = { KUI_ICON_PLUS "  Create Camera Brain", KUI_ICON_PLUS "  Create Third-Person Camera",
                                          KUI_ICON_PLUS "  Create Dolly Camera", KUI_ICON_PLUS "  Create Look-At Camera" };
    for (int i = 0; i < 4; i++) {
        EdCommand c = { 0 };
        snprintf(c.name, sizeof c.name, "%s", cmd[i]);
        snprintf(c.label, sizeof c.label, "%s", label[i]);
        snprintf(c.menu, sizeof c.menu, "Edit");
        c.fn = cmd_create_camera;
        c.user = (void *)(intptr_t)i;
        ed_register_command(ed, &c);
    }
}

void ed_anim_cameras_panel(KlyEditor *ed, void *user) {
    (void)user;
    EdAnim *a = ed_anim(ed);
    if (!a || !ed->ecs) return;
    igSetNextItemWidth(130);
    if (igBeginCombo("##newcam", KUI_ICON_PLUS " Camera", 0)) {
        for (int i = 0; i < 4; i++) {
            if (igSelectable_Bool(kind_labels[i], false, 0, ed_v2(0, 0))) ed_anim_create_camera(ed, i, 0);
            char an[48];
            snprintf(an, sizeof an, "cam.create.%s", kind_names[i]);
            ed_kui_anchor(an);
        }
        igEndCombo();
    }
    ed_kui_anchor("cam.create");
    kui_tooltip("Brain: the camera a view renders; third person: follows the player; dolly and look-at: cutscene shots "
                "(disabled until a timeline's camera track uses them), aimed at the selected entity");
    kui_same_line();
    kui_checkbox("Show camera gizmos", &a->cam.show_gizmos);
    ed_kui_anchor("cam.gizmos");
    kui_same_line();
    if (kui_button("Free camera")) {
        a->cam.look_through = 0;
        a->tl.preview_cameras = false;
    }
    ed_kui_anchor("cam.release");
    uint64_t live = ed_anim_timeline_camera(a);
    KlyQuery *q = kly_query_new(ed->ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(KlyVirtualCamera), KLY_ACCESS_READ } } });
    if (kui_props_begin("cams")) {
        for (KlyIter it = kly_query_iter(ed->ecs, q); kly_query_next(&it);) {
            const KlyVirtualCamera *vc = kly_field(&it, KlyVirtualCamera, 0);
            for (uint32_t i = 0; i < it.count; i++) {
                KlyEntity e = it.entities[i];
                const char *nm = kly_entity_name(ed->ecs, e);
                char label[160];
                snprintf(label, sizeof label, "%s%s", nm ? nm : "camera", kly_entity_guid(ed->ecs, e) == live ? "  (timeline)" : "");
                kui_prop_label(label, NULL);
                igPushID_Int((int)i + (int)(e & 0xffff) * 64);
                bool on = a->cam.look_through == e;
                char bl[64];
                snprintf(bl, sizeof bl, "%s##look", on ? "Release" : "Look through");
                if (igSmallButton(bl)) a->cam.look_through = on ? 0 : e;
                char an[200];
                snprintf(an, sizeof an, "cam.look.%s", nm ? nm : "camera");
                ed_kui_anchor(an);
                igSameLine(0, 8);
                kui_text_dim("prio %d  fov %.0f%s", vc[i].priority, (double)vc[i].fov_deg, vc[i].enabled ? "" : "  disabled");
                igPopID();
            }
        }
        kui_props_end();
    }
    kly_query_free(ed->ecs, q);
}
