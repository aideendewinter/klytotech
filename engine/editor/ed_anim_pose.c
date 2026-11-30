/* Klytotech editor — pose mode and onion skinning in the viewport.
 *
 * Bones of the selected entity's preview pose are drawn over the scene,
 * octahedral (Blender's: a square base a tenth of the way along, tips at
 * head and tail) or as sticks, coloured by selection. In pose mode a click
 * selects a bone (Shift adds / toggles), the viewport's gizmo mode (W / E /
 * R) moves, rotates or scales the selected bones about their own heads in
 * local, parent or world space, and an IK handle on the active bone's tip
 * drags the chain: every frame the chain is solved from its pose at the
 * press with the animation core's IK constraint (kly_constraints_eval) for
 * the dragged target, and the result becomes the bones' pose. The rig
 * setup's own IK constraints get handles too; dragging one moves that
 * constraint's target in the preview. With auto-key, the end of a drag
 * records keys at the cursor (the transformed property, or the chain's
 * rotations) as one undo step together with the pose change.
 *
 * Onion skins: the clip sampled N frames before and after the cursor
 * (every `step` frames), drawn as tinted ghost bones — green before, blue
 * after (Blender's onion colours), fading with distance — or ghost boxes
 * for object animation.
 *
 * UI anchors: pose.bone.<name> (bone midpoints), pose.ik_handle,
 * pose.ik.<owner bone>, pose.gizmo.x|y|z. */
#include "ed_anim.h"
#include "ed_imgui.h"
#include "kly/ecs.h"
#include "kly/editor_tools.h"
#include "kly/world.h"

#include <float.h>
#include <math.h>
#include <stdio.h>

bool ed_anim_sample_ghost(EdAnim *a, float t, KlyMat4 *models, KlyTransform *transform);

static const EdTheme *th(const KlyEditor *ed) { return ed->light ? &ed->theme_light : &ed->theme_dark; }
static ImU32 tc(const KlyEditor *ed, EdColor c) { return ed_rgba(th(ed)->colors[c]); }

static KlyVec3 mat_pos(KlyMat4 m) { return kly_v3(m.m[12], m.m[13], m.m[14]); }
static KlyVec3 mat_axis(KlyMat4 m, int a) { return kly_v3_norm(kly_v3(m.m[a * 4], m.m[a * 4 + 1], m.m[a * 4 + 2])); }
static KlyVec3 axis_dir(int a) { return kly_v3(a == 0 ? 1.0f : 0.0f, a == 1 ? 1.0f : 0.0f, a == 2 ? 1.0f : 0.0f); }

static KlyVec3 cam_forward(const KlyEditor *ed) {
    const EdCamera *c = &ed->vp.cam;
    return kly_v3(-sinf(c->yaw) * cosf(c->pitch), sinf(c->pitch), -cosf(c->yaw) * cosf(c->pitch));
}

/* The entity's matrix in active-zone space (other zones are offset). */
static KlyMat4 entity_world(KlyEditor *ed, EdAnim *a, KlyEntity e) {
    KlyMat4 m = ed_anim_entity_matrix(a, e);
    KlyZoneKey z = ed_entity_zone(ed, e);
    if (z && z != ed->zones.active && ed->zones.world)
        m = kly_mat4_mul(kly_mat4_translate(ed_zone_offset(ed, kly_world_zone_anchor(ed->zones.world, z))), m);
    return m;
}

static bool posable(KlyEditor *ed, EdAnim *a, EdAnimPreview **out) {
    EdAnimPreview *p = ed_anim_preview(a);
    if (!p || !p->skel || !a->entity) return false;
    if (ed_entity_zone(ed, a->entity) != ed->zones.active) return false; /* locked */
    *out = p;
    return true;
}

bool ed_anim_pose_active(const KlyEditor *ed) {
    EdAnim *a = ed_anim(ed);
    if (!a || !a->pose_mode) return false;
    EdAnimPreview *p = ed_anim_preview(a);
    return p && p->skel;
}

bool ed_anim_delete_focused(KlyEditor *ed) {
    EdAnim *a = ed_anim(ed);
    if (!a || a->keys_focus_frame != ed->frame_index || !a->sel.keys.len) return false;
    return ed_anim_delete_keys(a);
}

/* ---- skinned meshes in the viewport ---- */

bool ed_anim_scene_skin(KlyEditor *ed, KlyEntity e, KlyMat4 object, uint32_t zone, bool selected, KlyAabb *bounds) {
    EdAnim *a = ed_anim(ed);
    const KlySkinnedMesh *sm = a ? kly_get(ed->ecs, e, KlySkinnedMesh) : NULL;
    const KlyAnimMesh *mesh = sm ? kly_anim_library_mesh(a->lib, sm->mesh) : NULL;
    if (!mesh) return false;
    KlyEntity rig_e = sm->rig ? (KlyEntity)sm->rig : e;
    const KlyAnimRig *rc = kly_get(ed->ecs, rig_e, KlyAnimRig);
    const KlySkeleton *skel = rc && rc->skeleton ? kly_anim_library_skeleton(a->lib, rc->skeleton) : NULL;
    EdAnimPreview *p = rig_e == a->entity ? ed_anim_preview(a) : NULL;
    if (p && p->skel != skel) p = NULL;
    uint32_t jc = kly_anim_mesh_joint_count(mesh), mc = kly_anim_mesh_morph_count(mesh);
    EdScene *s = &ed->scene;
    EdSceneSkin sk = { .key = e, .mesh = mesh, .mesh_gen = kly_anim_library_generation(a->lib) ^ (uint64_t)(uintptr_t)mesh,
                       .first_matrix = s->skin_matrices.len, .joint_count = KLY_MAX(jc, 1u), .zone = zone, .selected = selected,
                       .dual_quaternion = sm->dual_quaternion };
    uint64_t model = 0;
    kly_map_get(&a->mesh_model, sm->mesh, &model);
    sk.model = model;
    if (!jc || !skel) {
        kly_vec_push(&s->skin_matrices, object);
        sk.joint_count = 1;
    } else {
        uint32_t bc = kly_skeleton_bone_count(skel);
        uint32_t *jb = kly_alloc(sizeof(uint32_t) * jc);
        KlyMat4 *rest = kly_alloc(sizeof(KlyMat4) * bc), *inv = kly_alloc(sizeof(KlyMat4) * bc);
        for (uint32_t b = 0; b < bc; b++) {
            rest[b] = kly_skeleton_bone(skel, b)->rest_model;
            inv[b] = kly_skeleton_bone(skel, b)->rest_model_inverse;
        }
        kly_anim_mesh_bind_joints(mesh, skel, jb);
        for (uint32_t j = 0; j < jc; j++) kly_vec_push(&s->skin_matrices, kly_mat4_identity());
        kly_anim_palette(mesh, jb, p ? p->models : rest, inv, object, &s->skin_matrices.data[sk.first_matrix]);
        kly_free(jb);
        kly_free(rest);
        kly_free(inv);
    }
    if (p && mc) {
        sk.first_weight = s->skin_weights.len;
        sk.morph_count = mc;
        for (uint32_t m = 0; m < mc; m++) {
            int32_t r = kly_rig_find_morph(p->rig, kly_anim_mesh_morph(mesh, m)->name);
            kly_vec_push(&s->skin_weights, r >= 0 && p->pose.written[p->pose.bone_count + (uint32_t)r]
                                               ? p->pose.morphs[r]
                                               : kly_anim_mesh_morph(mesh, m)->default_weight);
        }
    }
    kly_vec_push(&s->skins, sk);
    if (bounds) *bounds = kly_anim_mesh_rest_bounds(mesh);
    return true;
}

/* ---- drawing ---- */

static void line(KlyEditor *ed, ImDrawList *dl, KlyVec3 a, KlyVec3 b, ImU32 c, float w) { ed_viewport_line(ed, dl, a, b, c, w); }

static void draw_bone(KlyEditor *ed, ImDrawList *dl, const KlyBone *bone, KlyMat4 w, ImU32 col, uint8_t display, float thick) {
    KlyVec3 head = mat_pos(w), tail = kly_mat4_mul_point(w, bone->tail);
    if (display == ED_BONE_STICK) {
        line(ed, dl, head, tail, col, thick + 2.0f);
        float sx, sy;
        if (ed_viewport_project(ed, head, &sx, &sy)) ImDrawList_AddCircleFilled(dl, ed_v2(sx, sy), thick + 1.5f, col, 10);
        if (ed_viewport_project(ed, tail, &sx, &sy)) ImDrawList_AddCircleFilled(dl, ed_v2(sx, sy), thick + 0.5f, col, 10);
        return;
    }
    KlyVec3 axis = kly_v3_sub(tail, head);
    float len = kly_v3_len(axis);
    if (len < 1e-5f) return;
    KlyVec3 y = kly_v3_scale(axis, 1.0f / len);
    KlyVec3 x = mat_axis(w, 0);
    x = kly_v3_sub(x, kly_v3_scale(y, kly_v3_dot(x, y)));
    if (kly_v3_len(x) < 1e-4f) x = fabsf(y.x) < 0.9f ? kly_v3(1, 0, 0) : kly_v3(0, 0, 1), x = kly_v3_sub(x, kly_v3_scale(y, kly_v3_dot(x, y)));
    x = kly_v3_norm(x);
    KlyVec3 z = kly_v3_cross(x, y);
    KlyVec3 base = kly_v3_add(head, kly_v3_scale(y, len * 0.1f));
    float r = len * 0.1f;
    KlyVec3 q[4] = { kly_v3_add(base, kly_v3_scale(x, r)), kly_v3_add(base, kly_v3_scale(z, r)), kly_v3_sub(base, kly_v3_scale(x, r)),
                     kly_v3_sub(base, kly_v3_scale(z, r)) };
    for (int i = 0; i < 4; i++) {
        line(ed, dl, head, q[i], col, thick);
        line(ed, dl, q[i], tail, col, thick);
        line(ed, dl, q[i], q[(i + 1) % 4], col, thick);
    }
}

/* Head and tail of a bone on screen. */
static bool bone_screen(KlyEditor *ed, const KlyBone *bone, KlyMat4 w, KlyVec2 *h, KlyVec2 *t) {
    KlyVec3 head = mat_pos(w), tail = kly_mat4_mul_point(w, bone->tail);
    return ed_viewport_project(ed, head, &h->x, &h->y) && ed_viewport_project(ed, tail, &t->x, &t->y);
}

static float gizmo_len(const KlyEditor *ed, KlyVec3 p) { return KLY_MAX(kly_v3_dist(ed->vp.cam.pos, p) * 0.15f, 0.25f); }

/* World axis `a` of the gizmo on a bone in the current space. */
static KlyVec3 space_axis(EdAnim *a, EdAnimPreview *p, KlyMat4 ew, uint32_t bone, int ax) {
    if (a->space == ED_SPACE_WORLD) return axis_dir(ax);
    const KlyBone *b = kly_skeleton_bone(p->skel, bone);
    KlyMat4 m = a->space == ED_SPACE_LOCAL || b->parent < 0 ? kly_mat4_mul(ew, p->base_models[bone])
                                                            : kly_mat4_mul(ew, p->base_models[b->parent]);
    if (a->space == ED_SPACE_PARENT && b->parent < 0) m = ew;
    return mat_axis(m, ax);
}

static void draw_gizmo(KlyEditor *ed, EdAnim *a, EdAnimPreview *p, ImDrawList *dl, KlyMat4 ew, uint32_t bone) {
    KlyVec3 o = mat_pos(kly_mat4_mul(ew, p->base_models[bone]));
    float len = gizmo_len(ed, o);
    static const EdColor cols[3] = { ED_COL_AXIS_X, ED_COL_AXIS_Y, ED_COL_AXIS_Z };
    static const char *names[3] = { "pose.gizmo.x", "pose.gizmo.y", "pose.gizmo.z" };
    for (int ax = 0; ax < 3; ax++) {
        KlyVec3 d = space_axis(a, p, ew, bone, ax);
        ImU32 col = (a->pose_dragging && a->pose_axis == ax) ? tc(ed, ED_COL_ACCENT_HOVER) : tc(ed, cols[ax]);
        KlyVec3 end = kly_v3_add(o, kly_v3_scale(d, len));
        if (ed->vp.gizmo == ED_GIZMO_ROTATE) {
            KlyVec3 u = kly_v3_norm(kly_v3_cross(d, fabsf(d.y) < 0.9f ? kly_v3(0, 1, 0) : kly_v3(1, 0, 0))), v = kly_v3_cross(d, u);
            for (int i = 0; i < 32; i++) {
                float t0 = (float)i / 32.0f * 2 * KLY_PI, t1 = (float)(i + 1) / 32.0f * 2 * KLY_PI;
                line(ed, dl, kly_v3_add(o, kly_v3_add(kly_v3_scale(u, cosf(t0) * len), kly_v3_scale(v, sinf(t0) * len))),
                     kly_v3_add(o, kly_v3_add(kly_v3_scale(u, cosf(t1) * len), kly_v3_scale(v, sinf(t1) * len))), col, 2.0f);
            }
        }
        line(ed, dl, o, end, col, 2.5f);
        float ex, ey;
        if (ed_viewport_project(ed, end, &ex, &ey)) {
            if (ed->vp.gizmo == ED_GIZMO_SCALE) ImDrawList_AddRectFilled(dl, ed_v2(ex - 5, ey - 5), ed_v2(ex + 5, ey + 5), col, 0, 0);
            else ImDrawList_AddCircleFilled(dl, ed_v2(ex, ey), 5.5f, col, 12);
            ed_kui_anchor_rect(names[ax], ex - 6, ey - 6, 12, 12);
        }
    }
}

static int gizmo_hit(KlyEditor *ed, EdAnim *a, EdAnimPreview *p, KlyMat4 ew, uint32_t bone, float mx, float my) {
    KlyVec3 o = mat_pos(kly_mat4_mul(ew, p->base_models[bone]));
    float len = gizmo_len(ed, o), sx, sy;
    if (!ed_viewport_project(ed, o, &sx, &sy)) return -1;
    int best = -1;
    float bd = 9.0f;
    for (int ax = 0; ax < 3; ax++) {
        float ex, ey;
        if (!ed_viewport_project(ed, kly_v3_add(o, kly_v3_scale(space_axis(a, p, ew, bone, ax), len)), &ex, &ey)) continue;
        float d = kly_point_segment_distance(kly_v2(mx, my), kly_v2(sx + (ex - sx) * 0.2f, sy + (ey - sy) * 0.2f), kly_v2(ex, ey));
        if (d < bd) bd = d, best = ax;
    }
    return best;
}

/* The point an IK handle sits on: the owner's tail in the pose. */
static KlyVec3 ik_handle_pos(EdAnim *a, EdAnimPreview *p, KlyMat4 ew, uint32_t owner, int32_t con) {
    if (con >= 0) {
        kly_vec_foreach(EdIkTarget, it, &a->ik_targets) if ((int32_t)it->con == con) return kly_mat4_mul_point(ew, it->point);
        const KlyConstraint *c = &p->setup->constraints.data[con];
        if (c->target.valid && c->target.bone < 0 && c->target.external < 0) return kly_mat4_mul_point(ew, c->target.point);
    }
    const KlyBone *b = kly_skeleton_bone(p->skel, owner);
    return kly_mat4_mul_point(kly_mat4_mul(ew, p->models[owner]), b->tail);
}

static void draw_ik(KlyEditor *ed, EdAnim *a, EdAnimPreview *p, ImDrawList *dl, KlyMat4 ew) {
    float sx, sy;
    if (a->ik_handle && a->sel.active_bone >= 0 && (uint32_t)a->sel.active_bone < p->bone_count) {
        KlyVec3 h = ik_handle_pos(a, p, ew, (uint32_t)a->sel.active_bone, -1);
        if (ed_viewport_project(ed, h, &sx, &sy)) {
            ImU32 c = a->ik_dragging && a->ik_con < 0 ? tc(ed, ED_COL_ACCENT_HOVER) : ed_rgba(0xf0c030ff);
            ImDrawList_AddCircle(dl, ed_v2(sx, sy), 8.0f, c, 16, 2.5f);
            ImDrawList_AddCircleFilled(dl, ed_v2(sx, sy), 3.0f, c, 8);
            ed_kui_anchor_rect("pose.ik_handle", sx - 8, sy - 8, 16, 16);
        }
    }
    if (!p->setup) return;
    for (uint32_t i = 0; i < p->setup->constraints.len; i++) {
        const KlyConstraint *c = &p->setup->constraints.data[i];
        if (c->type != KLY_CON_IK || c->owner >= p->bone_count) continue;
        KlyVec3 h = ik_handle_pos(a, p, ew, c->owner, (int32_t)i);
        if (!ed_viewport_project(ed, h, &sx, &sy)) continue;
        ImU32 col = a->ik_dragging && a->ik_con == (int32_t)i ? tc(ed, ED_COL_ACCENT_HOVER) : ed_rgba(0xe055c8ff);
        ImDrawList_AddRect(dl, ed_v2(sx - 6, sy - 6), ed_v2(sx + 6, sy + 6), col, 0, 2.5f, 0);
        char an[160];
        snprintf(an, sizeof an, "pose.ik.%s", kly_skeleton_bone(p->skel, c->owner)->name);
        ed_kui_anchor_rect(an, sx - 7, sy - 7, 14, 14);
    }
}

static uint32_t tint(uint32_t rgba, float alpha) { return (rgba & 0xffffff00u) | (uint32_t)(KLY_CLAMP(alpha, 0.0f, 1.0f) * 255.0f); }

static void draw_onion(KlyEditor *ed, EdAnim *a, EdAnimPreview *p, ImDrawList *dl) {
    a->onion_drawn = 0;
    if (!a->onion || !ed_anim_current_clip(a)) return;
    KlyMat4 *models = p->bone_count ? kly_alloc(sizeof(KlyMat4) * p->bone_count) : NULL;
    static const uint32_t before = 0x40e070ffu, after = 0x4090ffffu; /* green before, blue after */
    for (int side = 0; side < 2; side++) {
        uint32_t n = side == 0 ? a->onion_before : a->onion_after;
        for (uint32_t k = 1; k <= n; k++) {
            float t = a->t.time + (side == 0 ? -1.0f : 1.0f) * (float)(k * a->onion_step) / a->t.fps;
            KlyTransform tr;
            if (!ed_anim_sample_ghost(a, t, models, &tr)) continue;
            float alpha = 1.0f - 0.5f * (float)(k - 1) / (float)KLY_MAX(n, 1u);
            ImU32 col = ed_rgba(tint(side == 0 ? before : after, alpha));
            KlyMat4 ew = kly_transform_matrix(tr);
            KlyEntity parent = kly_target(ed->ecs, a->entity, KLY_ID(ChildOf), 0);
            for (int d = 0; parent && d < 16; d++) {
                const KlyTransform *pt = kly_get(ed->ecs, parent, KlyTransform);
                if (pt) ew = kly_mat4_mul(kly_transform_matrix(*pt), ew);
                parent = kly_target(ed->ecs, parent, KLY_ID(ChildOf), 0);
            }
            if (p->skel) {
                for (uint32_t b = 0; b < p->bone_count; b++)
                    draw_bone(ed, dl, kly_skeleton_bone(p->skel, b), kly_mat4_mul(ew, models[b]), col, ED_BONE_STICK, 2.0f);
            } else {
                KlyAabb box = ed_entity_box(ed, a->entity, &tr);
                KlyVec3 c[8];
                for (int i = 0; i < 8; i++)
                    c[i] = kly_v3((i & 1) ? box.max.x : box.min.x, (i & 2) ? box.max.y : box.min.y, (i & 4) ? box.max.z : box.min.z);
                static const int e[12][2] = { { 0, 1 }, { 2, 3 }, { 4, 5 }, { 6, 7 }, { 0, 2 }, { 1, 3 },
                                              { 4, 6 }, { 5, 7 }, { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 } };
                for (int i = 0; i < 12; i++) line(ed, dl, c[e[i][0]], c[e[i][1]], col, 2.0f);
            }
            a->onion_drawn++;
        }
    }
    kly_free(models);
}

void ed_anim_viewport_overlay(KlyEditor *ed, void *draw_list) {
    EdAnim *a = ed_anim(ed);
    ed_anim_camera_overlay(ed, draw_list);
    if (!a || !a->entity || (!a->pose_mode && !a->onion)) return;
    EdAnimPreview *p = ed_anim_preview(a);
    if (!p) return;
    ImDrawList *dl = draw_list;
    draw_onion(ed, a, p, dl);
    if (!a->pose_mode || !p->skel) return;
    KlyMat4 ew = entity_world(ed, a, a->entity);
    ImU32 normal = ed_rgba(0xb8b8c0ff), sel = tc(ed, ED_COL_ACCENT), active = tc(ed, ED_COL_ACCENT_HOVER);
    for (uint32_t b = 0; b < p->bone_count; b++) {
        const KlyBone *bone = kly_skeleton_bone(p->skel, b);
        KlyMat4 w = kly_mat4_mul(ew, p->models[b]);
        bool s = ed_anim_bone_selected(a, b);
        ImU32 c = (int32_t)b == a->sel.active_bone ? active : s ? sel : normal;
        draw_bone(ed, dl, bone, w, c, a->bone_display, s ? 2.0f : 1.3f);
        KlyVec2 h, t;
        if (bone_screen(ed, bone, w, &h, &t)) {
            char an[160];
            snprintf(an, sizeof an, "pose.bone.%s", bone->name);
            ed_kui_anchor_rect(an, (h.x + t.x) * 0.5f - 4, (h.y + t.y) * 0.5f - 4, 8, 8);
        }
    }
    if (ed_entity_zone(ed, a->entity) != ed->zones.active) return;
    if (a->sel.active_bone >= 0 && (uint32_t)a->sel.active_bone < p->bone_count && ed_anim_bone_selected(a, (uint32_t)a->sel.active_bone))
        draw_gizmo(ed, a, p, dl, ew, (uint32_t)a->sel.active_bone);
    draw_ik(ed, a, p, dl, ew);
}

/* ---- input ---- */

static void selected_sorted(EdAnim *a, EdAnimBoneVec *out) {
    kly_vec_clear(out);
    kly_vec_foreach(uint32_t, b, &a->sel.bones) kly_vec_push(out, *b);
    for (uint32_t i = 1; i < out->len; i++)
        for (uint32_t k = i; k > 0 && out->data[k] < out->data[k - 1]; k--) {
            uint32_t t = out->data[k];
            out->data[k] = out->data[k - 1];
            out->data[k - 1] = t;
        }
}

static void start_locals(EdAnim *a, EdAnimPreview *p) {
    kly_free(a->drag_start);
    a->drag_start = kly_alloc(sizeof(KlyTransform) * KLY_MAX(p->bone_count, 1u));
    memcpy(a->drag_start, p->base.local, sizeof(KlyTransform) * p->bone_count);
}

static void pose_drag_update(KlyEditor *ed, EdAnim *a, EdAnimPreview *p, KlyVec3 ro, KlyVec3 rd) {
    KlyMat4 ew = entity_world(ed, a, a->entity), inv = kly_mat4_inverse(ew);
    KlyPose tmp = p->base;
    KlyTransform *work = kly_alloc(sizeof(KlyTransform) * p->bone_count);
    memcpy(work, a->drag_start, sizeof(KlyTransform) * p->bone_count);
    tmp.local = work;
    KlyMat4 *models = kly_alloc(sizeof(KlyMat4) * p->bone_count);
    EdAnimBoneVec bones = { 0 };
    selected_sorted(a, &bones);
    int ax = a->pose_axis;
    float move = 0.0f;
    if (ed->vp.gizmo == ED_GIZMO_MOVE) {
        float s = 0;
        if (kly_ray_axis_closest(ro, rd, a->drag_origin, a->drag_plane_n, &s)) move = s - a->drag_grab.x;
        if (ed->vp.snap.grid) move = kly_snap_value(move, kly_snap_unit(ed->vp.snap.grid_unit, ed->vp.snap.tool_unit) * 0.1f);
    }
    float ang = a->pose_acc * 0.01f;
    if (ed->vp.snap.rotate) ang = kly_snap_angle(ang, ed->vp.snap.rotate_deg);
    kly_vec_foreach(uint32_t, b, &bones) {
        if (*b >= p->bone_count) continue;
        kly_pose_model(p->skel, &tmp, models);
        KlyMat4 m = models[*b];
        /* the gizmo axis of this bone, in model space */
        KlyVec3 wa;
        if (a->space == ED_SPACE_WORLD) {
            wa = axis_dir(ax);
        } else {
            const KlyBone *bd = kly_skeleton_bone(p->skel, *b);
            KlyMat4 sm = a->space == ED_SPACE_LOCAL ? m : bd->parent >= 0 ? models[bd->parent] : kly_mat4_identity();
            wa = mat_axis(kly_mat4_mul(ew, sm), ax);
        }
        KlyVec3 ma = kly_v3_norm(kly_mat4_mul_dir(inv, wa));
        if (ed->vp.gizmo == ED_GIZMO_ROTATE) {
            KlyVec3 h = mat_pos(m);
            KlyMat4 r = kly_mat4_from_quat(kly_quat_axis_angle(ma, ang));
            KlyMat4 nm = kly_mat4_mul(kly_mat4_translate(h), kly_mat4_mul(r, kly_mat4_mul(kly_mat4_translate(kly_v3_neg(h)), m)));
            kly_pose_set_model(p->skel, &tmp, models, *b, nm);
        } else if (ed->vp.gizmo == ED_GIZMO_MOVE) {
            KlyVec3 dmodel = kly_mat4_mul_dir(inv, kly_v3_scale(a->drag_plane_n, move));
            KlyMat4 nm = kly_mat4_mul(kly_mat4_translate(dmodel), m);
            kly_pose_set_model(p->skel, &tmp, models, *b, nm);
        } else {
            float f = KLY_MAX(1.0f + a->pose_acc * 0.01f, 0.01f);
            float *sc = &work[*b].scale.x;
            const float *s0 = &a->drag_start[*b].scale.x;
            sc[ax] = s0[ax] * f;
        }
    }
    kly_vec_foreach(uint32_t, b, &bones) if (*b < p->bone_count) ed_anim_override_bone(a, *b, work[*b]);
    kly_vec_free(&bones);
    kly_free(models);
    kly_free(work);
}

/* Bones of an IK chain: the owner and its parents (chain_length of them,
 * 0 = up to the root). */
static uint32_t chain_bones(EdAnimPreview *p, uint32_t owner, uint32_t length, uint32_t *out, uint32_t cap) {
    uint32_t n = 0;
    for (int32_t b = (int32_t)owner; b >= 0 && n < cap && (length == 0 || n < length); b = kly_skeleton_bone(p->skel, (uint32_t)b)->parent)
        out[n++] = (uint32_t)b;
    return n;
}

static void ik_drag_update(KlyEditor *ed, EdAnim *a, EdAnimPreview *p, KlyVec3 ro, KlyVec3 rd) {
    float t;
    if (!kly_ray_plane(ro, rd, a->drag_grab, a->drag_plane_n, &t)) return;
    KlyMat4 ew = entity_world(ed, a, a->entity);
    KlyVec3 target = kly_mat4_mul_point(kly_mat4_inverse(ew), kly_v3_add(ro, kly_v3_scale(rd, t)));
    if (a->ik_con >= 0) {
        /* the setup's constraint: move its preview target */
        bool found = false;
        kly_vec_foreach(EdIkTarget, it, &a->ik_targets) if ((int32_t)it->con == a->ik_con) it->point = target, found = true;
        if (!found) kly_vec_push(&a->ik_targets, ((EdIkTarget){ (uint32_t)a->ik_con, target }));
        a->ovr.revision++;
        return;
    }
    uint32_t owner = (uint32_t)a->sel.active_bone;
    KlyConstraint con = kly_constraint(KLY_CON_IK, owner);
    con.ik.chain_length = a->ik_chain;
    con.target = (KlyConTarget){ .bone = -1, .external = -1, .point = target, .valid = true };
    con.pole.valid = false;
    KlyPose tmp;
    kly_pose_init(&tmp, p->rig);
    kly_pose_copy(&tmp, &p->base);
    memcpy(tmp.local, a->drag_start, sizeof(KlyTransform) * p->bone_count);
    KlyMat4 *models = kly_alloc(sizeof(KlyMat4) * p->bone_count);
    kly_pose_model(p->skel, &tmp, models);
    KlyConstraintEnv env = { 0 };
    kly_constraints_eval(p->skel, &con, 1, &env, &tmp, models);
    uint32_t chain[64];
    uint32_t n = chain_bones(p, owner, a->ik_chain, chain, 64);
    for (uint32_t i = 0; i < n; i++) ed_anim_override_bone(a, chain[i], tmp.local[chain[i]]);
    kly_free(models);
    kly_pose_free(&tmp);
}

static void end_drag(EdAnim *a, EdAnimPreview *p, KlyEditor *ed) {
    if (a->auto_key && p) {
        if (a->ik_dragging && a->ik_con < 0 && a->sel.active_bone >= 0) {
            uint32_t chain[64];
            uint32_t n = chain_bones(p, (uint32_t)a->sel.active_bone, a->ik_chain, chain, 64);
            ed_anim_key_bones(a, chain, n, 2u);
        } else if (a->pose_dragging) {
            EdAnimBoneVec bones = { 0 };
            selected_sorted(a, &bones);
            uint32_t mask = ed->vp.gizmo == ED_GIZMO_MOVE ? 1u : ed->vp.gizmo == ED_GIZMO_ROTATE ? 2u : 4u;
            ed_anim_key_bones(a, bones.data, bones.len, mask);
            kly_vec_free(&bones);
        }
    }
    a->pose_dragging = a->ik_dragging = false;
    ed_anim_end(a);
}

bool ed_anim_viewport_input(KlyEditor *ed, KlyVec3 ro, KlyVec3 rd, float mx, float my) {
    EdAnim *a = ed_anim(ed);
    EdAnimPreview *p = NULL;
    if (!a || !a->pose_mode || !posable(ed, a, &p)) {
        if (a && (a->pose_dragging || a->ik_dragging)) end_drag(a, NULL, ed);
        return false;
    }
    ImGuiIO *io = igGetIO_Nil();
    if (a->pose_dragging || a->ik_dragging) {
        if (igIsMouseDown_Nil(ImGuiMouseButton_Left)) {
            a->pose_acc += io->MouseDelta.x;
            if (a->ik_dragging) ik_drag_update(ed, a, p, ro, rd);
            else pose_drag_update(ed, a, p, ro, rd);
        } else {
            end_drag(a, p, ed);
        }
        return true;
    }
    if (!igIsMouseClicked_Bool(ImGuiMouseButton_Left, false)) return false;
    KlyMat4 ew = entity_world(ed, a, a->entity);
    /* IK handles */
    float best_d = 10.0f;
    int32_t best_con = -2;
    if (a->ik_handle && a->sel.active_bone >= 0 && (uint32_t)a->sel.active_bone < p->bone_count) {
        float sx, sy;
        if (ed_viewport_project(ed, ik_handle_pos(a, p, ew, (uint32_t)a->sel.active_bone, -1), &sx, &sy)) {
            float d = hypotf(sx - mx, sy - my);
            if (d < best_d) best_d = d, best_con = -1;
        }
    }
    for (uint32_t i = 0; p->setup && i < p->setup->constraints.len; i++) {
        const KlyConstraint *c = &p->setup->constraints.data[i];
        float sx, sy;
        if (c->type != KLY_CON_IK || c->owner >= p->bone_count) continue;
        if (!ed_viewport_project(ed, ik_handle_pos(a, p, ew, c->owner, (int32_t)i), &sx, &sy)) continue;
        float d = hypotf(sx - mx, sy - my);
        if (d < best_d) best_d = d, best_con = (int32_t)i;
    }
    if (best_con >= -1) {
        uint32_t owner = best_con >= 0 ? p->setup->constraints.data[best_con].owner : (uint32_t)a->sel.active_bone;
        ed_anim_begin(a, "IK drag");
        a->ik_dragging = true;
        a->ik_con = best_con;
        a->pose_acc = 0;
        start_locals(a, p);
        a->drag_grab = ik_handle_pos(a, p, ew, owner, best_con);
        a->drag_plane_n = kly_v3_neg(cam_forward(ed));
        return true;
    }
    /* gizmo on the active bone */
    if (a->sel.active_bone >= 0 && (uint32_t)a->sel.active_bone < p->bone_count && ed_anim_bone_selected(a, (uint32_t)a->sel.active_bone)) {
        int ax = gizmo_hit(ed, a, p, ew, (uint32_t)a->sel.active_bone, mx, my);
        if (ax >= 0) {
            ed_anim_begin(a, ed->vp.gizmo == ED_GIZMO_MOVE ? "Move bones" : ed->vp.gizmo == ED_GIZMO_ROTATE ? "Rotate bones" : "Scale bones");
            a->pose_dragging = true;
            a->pose_axis = ax;
            a->pose_acc = 0;
            start_locals(a, p);
            KlyVec3 o = mat_pos(kly_mat4_mul(ew, p->base_models[a->sel.active_bone]));
            a->drag_origin = o;
            a->drag_plane_n = space_axis(a, p, ew, (uint32_t)a->sel.active_bone, ax); /* move: the axis */
            float s = 0;
            kly_ray_axis_closest(ro, rd, o, a->drag_plane_n, &s);
            a->drag_grab = kly_v3(s, 0, 0);
            return true;
        }
    }
    /* bone picking: within 9 px of a bone; where bones meet (a parent's tail
     * is its child's head) the one whose middle is nearer wins */
    int32_t hit = -1;
    float best = FLT_MAX;
    for (uint32_t b = 0; b < p->bone_count; b++) {
        KlyVec2 h, t;
        const KlyBone *bone = kly_skeleton_bone(p->skel, b);
        if (!bone_screen(ed, bone, kly_mat4_mul(ew, p->models[b]), &h, &t)) continue;
        float d = kly_point_segment_distance(kly_v2(mx, my), h, t);
        if (d > 9.0f) continue;
        float score = d + 0.25f * hypotf(mx - (h.x + t.x) * 0.5f, my - (h.y + t.y) * 0.5f);
        if (score < best) best = score, hit = (int32_t)b;
    }
    if (hit >= 0) {
        bool sel = ed_anim_bone_selected(a, (uint32_t)hit);
        if (!io->KeyShift) kly_vec_clear(&a->sel.bones);
        if (io->KeyShift && sel) {
            for (uint32_t i = 0; i < a->sel.bones.len; i++)
                if (a->sel.bones.data[i] == (uint32_t)hit) kly_vec_remove_at(&a->sel.bones, i);
            a->sel.active_bone = a->sel.bones.len ? (int32_t)kly_vec_last(&a->sel.bones) : -1;
        } else {
            if (!ed_anim_bone_selected(a, (uint32_t)hit)) kly_vec_push(&a->sel.bones, (uint32_t)hit);
            a->sel.active_bone = hit;
        }
    } else if (!io->KeyShift) {
        kly_vec_clear(&a->sel.bones);
        a->sel.active_bone = -1;
    }
    (void)rd;
    return true;
}
