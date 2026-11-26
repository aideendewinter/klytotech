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
 * strategy, labelled; a group-framing camera shows its group's bounds.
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
 * UI anchors: cam.gizmo.<name>, cam.look.<name>, cam.release, cam.gizmos. */
#include "ed_anim.h"
#include "ed_imgui.h"
#include "kly/camera.h"
#include "kly/ecs.h"
#include "kly/world.h"

#include <float.h>
#include <math.h>
#include <stdio.h>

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

static const char *const strategy_names[3] = { "pull forward", "around, same height", "around, same distance" };

/* The deoccluder (kly/camera.h) as the camera system would run it: the
 * sphere cast from the target towards the camera over the part it tests
 * (min_target_distance out to distance_limit), the camera radius, the
 * minimum distance, and the probe positions its strategy tries (yaw steps
 * each way around the target, then rising pitch steps for "same
 * distance"). Returns the probes drawn. */
static uint32_t deoccluder_gizmo(KlyEditor *ed, ImDrawList *dl, const KlyCamDeoccluder *d, KlyVec3 tgt, KlyVec3 cam) {
    KlyVec3 off = kly_v3_sub(cam, tgt);
    float dist = kly_v3_len(off);
    if (dist < 1e-4f) return 0;
    KlyVec3 dir = kly_v3_scale(off, 1.0f / dist);
    ImU32 dc = ed_rgba(0xf0a040ff);
    float s0 = KLY_CLAMP(d->min_target_distance, 0.0f, dist), s1 = d->distance_limit > 0 ? KLY_MIN(d->distance_limit, dist) : dist;
    if (s0 > 0) line(ed, dl, tgt, kly_v3_add(tgt, kly_v3_scale(dir, s0)), ed_alpha(dc, 0.35f), 1.0f); /* ignored near the target */
    if (s1 > s0) line(ed, dl, kly_v3_add(tgt, kly_v3_scale(dir, s0)), kly_v3_add(tgt, kly_v3_scale(dir, s1)), dc, 2.5f);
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
                dot(ed, dl, kly_v3_add(tgt, kly_quat_rotate(q, off)), 3.0f, ed_alpha(dc, 0.8f));
                probes++;
            }
        if (d->strategy == KLY_CAM_DEOCCLUDE_PRESERVE_DISTANCE) {
            KlyVec3 h = kly_v3(off.x, 0, off.z);
            KlyVec3 right = kly_v3_len2(h) > 1e-8f ? kly_v3_norm(kly_v3_cross(kly_v3(0, 1, 0), h)) : kly_v3(1, 0, 0);
            for (uint32_t k = 1; k <= n; k++) {
                KlyVec3 p = kly_v3_add(tgt, kly_quat_rotate(kly_quat_axis_angle(right, -step * (float)k), off));
                if (p.y < cam.y) continue;
                dot(ed, dl, p, 3.0f, ed_alpha(ed_rgba(0x60c0f0ff), 0.9f));
                probes++;
            }
        }
    }
    float sx, sy;
    if (ed_viewport_project(ed, cam, &sx, &sy)) {
        char label[96];
        int len = snprintf(label, sizeof label, "deocclude: %s", strategy_names[d->strategy < 3 ? d->strategy : 0]);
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
                a->cam.deo_probes += deoccluder_gizmo(ed, dl, deo, tp, v.pos);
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

void ed_anim_cameras_panel(KlyEditor *ed, void *user) {
    (void)user;
    EdAnim *a = ed_anim(ed);
    if (!a || !ed->ecs) return;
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
