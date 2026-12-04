/* Skeletons, meshes and the CPU deformer, poses, sampling, blending, root
 * motion, constraints and IK, drivers, splines. */
#include "kly_test.h"
#include "kly/anim.h"
#include "kly/anim_chain.h"

#include <math.h>
#include <string.h>

#define PI 3.14159265358979f

KLY_TEST(anim_bone_name_flip) {
    static const char *const cases[][2] = {
        { "Arm.L", "Arm.R" },         { "arm_r", "arm_l" },        { "L.Hand", "R.Hand" },       { "r-foot", "l-foot" },
        { "Arm.L.001", "Arm.R.001" }, { "LeftHand", "RightHand" }, { "hand_left", "hand_right" }, { "RIGHT_EYE", "LEFT_EYE" },
        { "Spine", "Spine" },         { "Spine.001", "Spine.001" }, { "L", "L" },
    };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(cases); i++) {
        char out[64], back[64];
        bool f = kly_bone_name_flip(cases[i][0], out, sizeof out);
        KLY_EXPECT_STR(out, cases[i][1]);
        KLY_EXPECT_EQ_INT(f, strcmp(cases[i][0], cases[i][1]) != 0);
        kly_bone_name_flip(out, back, sizeof back);
        KLY_EXPECT_STR(back, cases[i][0]);
    }
}

static bool v3_near(KlyVec3 a, KlyVec3 b, float eps) { return kly_v3_near(a, b, eps); }

KLY_TEST(anim_euler_orders) {
    KlyVec3 probes[3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0.3f, -0.2f, 0.9f } };
    KlyVec3 angles[4] = { { 0.3f, -0.7f, 1.1f }, { -1.2f, 0.4f, 0.2f }, { 0.01f, 0.02f, -0.03f }, { 1.4f, 1.3f, -1.4f } };
    for (int mode = KLY_ROT_XYZ; mode <= KLY_ROT_ZYX; mode++)
        for (int a = 0; a < 4; a++) {
            KlyQuat q = kly_quat_from_euler(angles[a], (KlyRotationMode)mode);
            KlyVec3 e = kly_quat_to_euler(q, (KlyRotationMode)mode);
            KlyQuat q2 = kly_quat_from_euler(e, (KlyRotationMode)mode);
            for (int p = 0; p < 3; p++) KLY_EXPECT(v3_near(kly_quat_rotate(q, probes[p]), kly_quat_rotate(q2, probes[p]), 1e-4f));
        }
    /* XYZ applies X first: rotating +Y by X 90 gives +Z, then Z 90 leaves +Z */
    KlyQuat q = kly_quat_from_euler(kly_v3(PI / 2, 0, PI / 2), KLY_ROT_XYZ);
    KLY_EXPECT(v3_near(kly_quat_rotate(q, kly_v3(0, 1, 0)), kly_v3(0, 0, 1), 1e-5f));
    /* ZYX applies Z first: +Y -> -X (Z 90), then X 90 leaves -X */
    q = kly_quat_from_euler(kly_v3(PI / 2, 0, PI / 2), KLY_ROT_ZYX);
    KLY_EXPECT(v3_near(kly_quat_rotate(q, kly_v3(0, 1, 0)), kly_v3(-1, 0, 0), 1e-5f));
    /* matrix decomposition */
    KlyTransform t = { { 1, 2, 3 }, kly_quat_from_euler(kly_v3(0.2f, 0.5f, -0.4f), KLY_ROT_XYZ), { 2, 0.5f, 1.5f } };
    KlyTransform d = kly_transform_from_mat4(kly_transform_matrix(t));
    KLY_EXPECT(v3_near(d.pos, t.pos, 1e-5f));
    KLY_EXPECT(v3_near(d.scale, t.scale, 1e-5f));
    KLY_EXPECT(fabsf(kly_quat_dot(d.rot, t.rot)) > 0.99999f);
}

/* root (0,0,0) -> upper (0,1,0) -> lower (0,1,0) -> hand (0,1,0): a vertical arm */
static KlySkeleton *arm_skeleton(void) {
    KlyBoneDesc b[4] = {
        { "root", -1, { { 0, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "upper", 0, { { 0, 1, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "lower", 1, { { 0, 1, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "hand", 2, { { 0, 1, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0, 0.5f, 0 }, KLY_ROT_XYZ, 0 },
    };
    return kly_skeleton_create(b, 4);
}

KLY_TEST(anim_skeleton_basics) {
    KlySkeleton *s = arm_skeleton();
    KLY_REQUIRE(s);
    KLY_EXPECT_EQ_INT(kly_skeleton_bone_count(s), 4);
    KLY_EXPECT_EQ_INT(kly_skeleton_find(s, "lower"), 2);
    KLY_EXPECT_EQ_INT(kly_skeleton_find(s, "nope"), -1);
    const KlyBone *up = kly_skeleton_bone(s, 1);
    KLY_EXPECT(v3_near(up->tail, kly_v3(0, 1, 0), 0)); /* derived: towards the child */
    KLY_EXPECT_NEAR(kly_skeleton_bone(s, 3)->length, 0.5, 1e-6);
    KLY_EXPECT_NEAR(kly_skeleton_bone(s, 3)->rest_model.m[13], 3.0, 1e-6);
    KLY_EXPECT(kly_skeleton_is_descendant(s, 3, 1));
    KLY_EXPECT(!kly_skeleton_is_descendant(s, 1, 3));
    KlyBoneDesc bad[2] = { { "a", 1, { { 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
                           { "b", -1, { { 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 } };
    KLY_EXPECT(kly_skeleton_create(bad, 2) == NULL);
    bad[0].parent = -1;
    bad[1].name = "a";
    KLY_EXPECT(kly_skeleton_create(bad, 2) == NULL);
    kly_skeleton_destroy(s);
}

/* A quad strip along +Y from 1 to 3: vertices at y = 1, 2, 3 (x = +-0.1),
 * the middle row blended 50/50 between upper and lower. */
static KlyAnimMesh *arm_mesh(void) {
    static const KlyVec3 pos[6] = { { -0.1f, 1, 0 }, { 0.1f, 1, 0 }, { -0.1f, 2, 0 }, { 0.1f, 2, 0 }, { -0.1f, 3, 0 }, { 0.1f, 3, 0 } };
    static const uint32_t idx[12] = { 0, 1, 3, 0, 3, 2, 2, 3, 5, 2, 5, 4 };
    static const KlyVertexSkin skin[6] = {
        { { 0, 0, 0, 0 }, { 1, 0, 0, 0 } }, { { 0, 0, 0, 0 }, { 2, 0, 0, 0 } }, /* unnormalised: 2 -> 1 */
        { { 0, 1, 0, 0 }, { 0.5f, 0.5f, 0, 0 } }, { { 0, 1, 0, 0 }, { 0.5f, 0.5f, 0, 0 } },
        { { 1, 0, 0, 0 }, { 1, 0, 0, 0 } }, { { 1, 0, 0, 0 }, { 1, 0, 0, 0 } },
    };
    static const char *joints[2] = { "upper", "lower" };
    static const uint32_t smile_idx[2] = { 4, 5 };
    static const KlyVec3 smile_d[2] = { { 0, 0, 1 }, { 0, 0, 1 } };
    static const KlyVec3 wide_d[6] = { { -1, 0, 0 }, { 1, 0, 0 }, { -1, 0, 0 }, { 1, 0, 0 }, { 0, 0, 2 }, { 0, 0, 2 } };
    KlyMorphTargetDesc morphs[2] = {
        { "smile", 2, smile_idx, smile_d, NULL, NULL, 0, 0, -1, 0 },
        /* relative to smile: the top row delta becomes (0,0,2) - (0,0,1) */
        { "wide", 0, NULL, wide_d, NULL, NULL, -1, 2, 0, 0 },
    };
    KlyAnimMeshDesc d = { 0 };
    d.name = "arm";
    d.id = 7;
    d.geometry = (KlyMeshData){ .positions = pos, .normals = NULL, .uvs = NULL, .tangents = NULL, .vertex_count = 6, .indices = idx, .index_count = 12, .submeshes = NULL, .submesh_count = 0 };
    d.skin = skin;
    d.joints = (KlySkinDesc){ 2, joints, NULL };
    d.morphs = morphs;
    d.morph_count = 2;
    return kly_anim_mesh_create(&d);
}

KLY_TEST(anim_mesh_deform_cpu) {
    KlySkeleton *s = arm_skeleton();
    KlyAnimMesh *m = arm_mesh();
    KLY_REQUIRE(s && m);
    KLY_EXPECT_NEAR(kly_anim_mesh_skin(m)[1].weights[0], 1.0, 1e-6);
    KLY_EXPECT_EQ_INT(kly_anim_mesh_morph_count(m), 2);
    /* relative key resolved: top row only (rows 0, 1 differ only in x) */
    const KlyMorphTarget *wide = kly_anim_mesh_morph(m, 1);
    KLY_EXPECT_EQ_INT(wide->count, 6);
    KLY_EXPECT(v3_near(wide->positions[4], kly_v3(0, 0, 1), 1e-6f));
    uint32_t jb[2];
    KLY_EXPECT_EQ_INT(kly_anim_mesh_bind_joints(m, s, jb), 0);
    KLY_EXPECT_EQ_INT(jb[1], 2);

    KlyRig *rig = kly_rig_create(&(KlyRigDesc){ s, NULL, 0 });
    KlyPose pose;
    kly_pose_init(&pose, rig);
    KlyMat4 model[4], fallback[4], pal[2];
    for (int i = 0; i < 4; i++) fallback[i] = kly_skeleton_bone(s, (uint32_t)i)->rest_model_inverse;
    kly_pose_model(s, &pose, model);
    kly_anim_palette(m, jb, model, fallback, kly_mat4_identity(), pal);
    KlyVec3 out[6], nrm[6];
    kly_anim_deform(m, NULL, pal, KLY_SKINNING_LINEAR, &(KlyDeformOut){ out, nrm, NULL });
    KLY_EXPECT(v3_near(out[3], kly_v3(0.1f, 2, 0), 1e-5f)); /* rest pose: unchanged */

    /* bend the elbow 90 degrees about Z: the lower bone points along -X */
    pose.local[2].rot = kly_quat_axis_angle(kly_v3(0, 0, 1), PI / 2);
    kly_pose_model(s, &pose, model);
    kly_anim_palette(m, jb, model, fallback, kly_mat4_identity(), pal);
    kly_anim_deform(m, NULL, pal, KLY_SKINNING_LINEAR, &(KlyDeformOut){ out, nrm, NULL });
    /* top row fully on the lower bone: (x, 3) about (0, 2) -> (-1, 2 + x) */
    KLY_EXPECT(v3_near(out[5], kly_v3(-1, 2.1f, 0), 1e-5f));
    /* middle row: half of identity and half of the rotation about (0,2) (a fixed point) */
    KLY_EXPECT(v3_near(out[3], kly_v3(0.05f, 2.05f, 0), 1e-5f));
    KlyVec3 lbs3 = out[3];
    /* dual quaternions rotate it instead: (0.1, 0) about the pivot by 45 degrees */
    kly_anim_deform(m, NULL, pal, KLY_SKINNING_DUAL_QUATERNION, &(KlyDeformOut){ out, NULL, NULL });
    float c45 = 0.1f * cosf(PI / 4);
    KLY_EXPECT(v3_near(out[3], kly_v3(c45, 2 + c45, 0), 1e-4f));
    KLY_EXPECT(kly_v3_dist(out[3], kly_v3(0, 2, 0)) > kly_v3_dist(lbs3, kly_v3(0, 2, 0)));
    KLY_EXPECT(v3_near(out[5], kly_v3(-1, 2.1f, 0), 1e-4f));

    /* morphs before skinning, clamped to the slider range */
    float w[2] = { 1.0f, 0.5f };
    kly_anim_deform(m, w, NULL, KLY_SKINNING_LINEAR, &(KlyDeformOut){ out, NULL, NULL });
    KLY_EXPECT(v3_near(out[4], kly_v3(-0.1f, 3, 1.5f), 1e-5f));
    KLY_EXPECT(v3_near(out[0], kly_v3(-0.6f, 1, 0), 1e-5f));
    w[0] = 5.0f; /* slider max 1 */
    kly_anim_deform(m, w, NULL, KLY_SKINNING_LINEAR, &(KlyDeformOut){ out, NULL, NULL });
    KLY_EXPECT_NEAR(out[4].z, 1.5, 1e-5);

    /* conservative bounds contain every deformed vertex */
    w[0] = 1.0f;
    kly_anim_deform(m, w, pal, KLY_SKINNING_LINEAR, &(KlyDeformOut){ out, NULL, NULL });
    KlyAabb bb = kly_anim_deformed_bounds(m, w, pal);
    for (int i = 0; i < 6; i++) {
        KlyAabb pt = { out[i], out[i] };
        KLY_EXPECT(kly_aabb_contains(bb, pt));
    }
    kly_pose_free(&pose);
    kly_rig_destroy(rig);
    kly_anim_mesh_destroy(m);
    kly_skeleton_destroy(s);
}

KLY_TEST(anim_mesh_rejects_bad_input) {
    static const KlyVec3 pos[3] = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 } };
    static const uint32_t idx[3] = { 0, 1, 3 };
    KlyAnimMeshDesc d = { 0 };
    d.geometry = (KlyMeshData){ .positions = pos, .normals = NULL, .uvs = NULL, .tangents = NULL, .vertex_count = 3, .indices = idx, .index_count = 3, .submeshes = NULL, .submesh_count = 0 };
    KLY_EXPECT(kly_anim_mesh_create(&d) == NULL);
    static const uint32_t idx2[3] = { 0, 1, 2 };
    d.geometry.indices = idx2;
    static const KlyVertexSkin skin[3] = { { { 5, 0, 0, 0 }, { 1, 0, 0, 0 } } };
    d.skin = skin;
    static const char *j[1] = { "a" };
    d.joints = (KlySkinDesc){ 1, j, NULL };
    KLY_EXPECT(kly_anim_mesh_create(&d) == NULL);
    d.skin = NULL;
    KlyAnimMesh *m = kly_anim_mesh_create(&d);
    KLY_REQUIRE(m);
    KLY_EXPECT(kly_anim_mesh_skin(m) == NULL);
    kly_anim_mesh_destroy(m);
}

static KlyClip arm_clip(void) {
    KlyClip c;
    kly_clip_init(&c, "wave");
    c.guid = 1;
    /* lower bone: euler Z 0 -> 90 degrees (linear) */
    KlyChannel *ch = kly_clip_channel(&c, "bone:lower.euler", 2);
    kly_fcurve_insert(&ch->curve, kly_keyframe_interp(0, 0, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    kly_fcurve_insert(&ch->curve, kly_keyframe_interp(1, PI / 2, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    /* root: walks +X 2 m per second */
    ch = kly_clip_channel(&c, "bone:root.loc", 0);
    kly_fcurve_insert(&ch->curve, kly_keyframe_interp(0, 0, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    kly_fcurve_insert(&ch->curve, kly_keyframe_interp(1, 2, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    ch = kly_clip_channel(&c, "morph:smile", 0);
    kly_fcurve_insert(&ch->curve, kly_keyframe_interp(0, 0, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    kly_fcurve_insert(&ch->curve, kly_keyframe_interp(1, 1, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    ch = kly_clip_channel(&c, "Light.color", 1);
    kly_fcurve_insert(&ch->curve, kly_keyframe_interp(0, 0.5f, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    ch = kly_clip_channel(&c, "Lamp:loc", 1);
    kly_fcurve_insert(&ch->curve, kly_keyframe_interp(0, 3, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    ch = kly_clip_channel(&c, "bone:missing.loc", 0);
    kly_fcurve_insert(&ch->curve, kly_keyframe(0, 1));
    c.start = 0, c.end = 1;
    return c;
}

KLY_TEST(anim_pose_sampling) {
    KlySkeleton *s = arm_skeleton();
    KlyRig *rig = kly_rig_create(&(KlyRigDesc){ s, NULL, 0 });
    KlyClip clip = arm_clip();
    KlyClipBinding *b = kly_clip_bind(&clip, rig, NULL);
    KLY_EXPECT_EQ_INT(kly_clip_binding_unresolved(b), 1);
    KLY_EXPECT_EQ_INT(kly_rig_morph_count(rig), 1);
    KLY_EXPECT_EQ_INT(kly_rig_slot_count(rig), 2); /* Light.color[1], Lamp transform */
    KlyPose p;
    kly_pose_init(&p, rig);
    uint32_t cursors[8] = { 0 };
    kly_clip_sample(b, 0.5f, &p, cursors);
    KlyQuat expect = kly_quat_axis_angle(kly_v3(0, 0, 1), PI / 4);
    KLY_EXPECT(fabsf(kly_quat_dot(p.local[2].rot, expect)) > 0.99999f);
    KLY_EXPECT_NEAR(p.local[0].pos.x, 1.0, 1e-6);
    KLY_EXPECT_NEAR(p.local[1].pos.y, 1.0, 1e-6); /* unanimated: rest */
    KLY_EXPECT_NEAR(p.morphs[0], 0.5, 1e-6);
    KLY_EXPECT(p.written[2] && !p.written[1]);
    float v;
    KLY_EXPECT(kly_pose_read_channel(rig, &p, "Light.color", 1, &v));
    KLY_EXPECT_NEAR(v, 0.5, 1e-6);
    KLY_EXPECT(kly_pose_read_channel(rig, &p, "Lamp:loc", 1, &v));
    KLY_EXPECT_NEAR(v, 3.0, 1e-6);
    KLY_EXPECT(kly_pose_read_channel(rig, &p, "Lamp:rot", 3, &v)); /* rest: identity w */
    KLY_EXPECT_NEAR(v, 1.0, 1e-6);
    KLY_EXPECT(kly_pose_read_channel(rig, &p, "bone:lower.euler", 2, &v));
    KLY_EXPECT_NEAR(v, PI / 4, 1e-5);
    /* cursor and plain sampling agree */
    KlyPose q;
    kly_pose_init(&q, rig);
    for (float t = 0; t < 1.0f; t += 0.1f) {
        kly_clip_sample(b, t, &p, cursors);
        kly_clip_sample(b, t, &q, NULL);
        KLY_EXPECT_EQ_U64(kly_pose_hash(&p, 1), kly_pose_hash(&q, 1));
    }
    /* model space: the hand's head at t = 1 (elbow bent 90): (-1, 2, 0) + root x 2 */
    kly_clip_sample(b, 1.0f, &p, NULL);
    KlyMat4 model[4];
    kly_pose_model(s, &p, model);
    KLY_EXPECT(v3_near(kly_v3(model[3].m[12], model[3].m[13], model[3].m[14]), kly_v3(1, 2, 0), 1e-5f));
    kly_pose_free(&q);
    kly_pose_free(&p);
    kly_clip_binding_destroy(b);
    kly_clip_free(&clip);
    kly_rig_destroy(rig);
    kly_skeleton_destroy(s);
}

KLY_TEST(anim_pose_blend_additive_mask) {
    KlySkeleton *s = arm_skeleton();
    KlyRig *rig = kly_rig_create(&(KlyRigDesc){ s, NULL, 0 });
    KlyPose a, b, out, ref, delta;
    kly_pose_init(&a, rig);
    kly_pose_init(&b, rig);
    kly_pose_init(&out, rig);
    kly_pose_init(&ref, rig);
    kly_pose_init(&delta, rig);
    b.local[2].rot = kly_quat_axis_angle(kly_v3(0, 0, 1), PI / 2);
    b.local[0].pos = kly_v3(4, 0, 0);
    kly_pose_blend(&out, &a, &b, 0.5f, NULL);
    KLY_EXPECT_NEAR(out.local[0].pos.x, 2.0, 1e-6);
    KLY_EXPECT(fabsf(kly_quat_dot(out.local[2].rot, kly_quat_axis_angle(kly_v3(0, 0, 1), PI / 4))) > 0.9999f);
    /* mask: only the arm from "lower" down */
    const char *names[1] = { "lower" };
    KlyPoseMaskData md;
    kly_pose_mask_bones(&md, s, names, 1, true, 1.0f);
    KLY_EXPECT_NEAR(md.bones[3], 1.0, 0);
    KLY_EXPECT_NEAR(md.bones[0], 0.0, 0);
    KlyPoseMask mask = kly_pose_mask_of(&md);
    kly_pose_blend(&out, &a, &b, 1.0f, &mask);
    KLY_EXPECT_NEAR(out.local[0].pos.x, 0.0, 1e-6);
    KLY_EXPECT(fabsf(kly_quat_dot(out.local[2].rot, b.local[2].rot)) > 0.99999f);
    /* additive: b relative to rest, added twice at half weight to a rotated base */
    kly_pose_make_additive(&delta, &b, &ref);
    KlyPose base;
    kly_pose_init(&base, rig);
    base.local[2].rot = kly_quat_axis_angle(kly_v3(0, 0, 1), -PI / 2);
    kly_pose_add(&out, &base, &delta, 1.0f, NULL);
    KLY_EXPECT(fabsf(kly_quat_dot(out.local[2].rot, kly_quat_identity())) > 0.99999f);
    KLY_EXPECT_NEAR(out.local[0].pos.x, 4.0, 1e-6);
    kly_pose_add(&out, &base, &delta, 0.5f, NULL);
    KLY_EXPECT(fabsf(kly_quat_dot(out.local[2].rot, kly_quat_axis_angle(kly_v3(0, 0, 1), -PI / 4))) > 0.9999f);
    kly_pose_mask_free(&md);
    kly_pose_free(&base);
    kly_pose_free(&a);
    kly_pose_free(&b);
    kly_pose_free(&out);
    kly_pose_free(&ref);
    kly_pose_free(&delta);
    kly_rig_destroy(rig);
    kly_skeleton_destroy(s);
}

KLY_TEST(anim_root_motion) {
    KlySkeleton *s = arm_skeleton();
    KlyRig *rig = kly_rig_create(&(KlyRigDesc){ s, NULL, 0 });
    KlyClip clip = arm_clip();
    /* a yaw on the root too: 0 -> 90 degrees about Y */
    KlyChannel *ch = kly_clip_channel(&clip, "bone:root.euler", 1);
    kly_fcurve_insert(&ch->curve, kly_keyframe_interp(0, 0, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    kly_fcurve_insert(&ch->curve, kly_keyframe_interp(1, PI / 2, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    KlyClipBinding *b = kly_clip_bind(&clip, rig, &(KlyBindDesc){ 0, KLY_ROOT_MOTION_XZ });
    KlyPose p;
    kly_pose_init(&p, rig);
    kly_clip_sample(b, 0.75f, &p, NULL);
    KLY_EXPECT_NEAR(p.local[0].pos.x, 0.0, 1e-6); /* in place */
    KlyTransform d = kly_clip_root_motion(b, 0.25f, 0.75f, 0);
    KLY_EXPECT(v3_near(d.pos, kly_v3(1, 0, 0), 1e-5f));
    /* looping: 0.75 -> 1 -> (0 -> 1) -> 0.5, two wraps: 0.5 + 2 + 1 */
    d = kly_clip_root_motion(b, 0.75f, 0.5f, 2);
    KLY_EXPECT(v3_near(d.pos, kly_v3(3.5f, 0, 0), 1e-4f));
    kly_clip_binding_destroy(b);
    /* with yaw: the in-place pose keeps the start yaw, the delta turns */
    b = kly_clip_bind(&clip, rig, &(KlyBindDesc){ 0, KLY_ROOT_MOTION_XZ | KLY_ROOT_MOTION_YAW });
    kly_clip_sample(b, 0.5f, &p, NULL);
    KLY_EXPECT(fabsf(kly_quat_dot(p.local[0].rot, kly_quat_identity())) > 0.99999f);
    d = kly_clip_root_motion(b, 0.0f, 1.0f, 0);
    KLY_EXPECT(fabsf(kly_quat_dot(d.rot, kly_quat_axis_angle(kly_v3(0, 1, 0), PI / 2))) > 0.9999f);
    KLY_EXPECT(v3_near(d.pos, kly_v3(2, 0, 0), 1e-4f));
    /* from 0.5: the entity has turned 45 degrees already, so +X motion in
     * the clip is seen rotated back by -45 in the entity's frame */
    d = kly_clip_root_motion(b, 0.5f, 1.0f, 0);
    KlyVec3 e = kly_quat_rotate(kly_quat_axis_angle(kly_v3(0, 1, 0), -PI / 4), kly_v3(1, 0, 0));
    KLY_EXPECT(v3_near(d.pos, e, 1e-4f));
    kly_pose_free(&p);
    kly_clip_binding_destroy(b);
    kly_clip_free(&clip);
    kly_rig_destroy(rig);
    kly_skeleton_destroy(s);
}

/* ---- constraints ---- */

typedef struct Rig {
    KlySkeleton *s;
    KlyRig *rig;
    KlyPose p;
    KlyMat4 model[8];
} Rig;

static void rig_init(Rig *r) {
    r->s = arm_skeleton();
    r->rig = kly_rig_create(&(KlyRigDesc){ r->s, NULL, 0 });
    kly_pose_init(&r->p, r->rig);
    kly_pose_model(r->s, &r->p, r->model);
}

static void rig_free(Rig *r) {
    kly_pose_free(&r->p);
    kly_rig_destroy(r->rig);
    kly_skeleton_destroy(r->s);
}

static KlyVec3 head(const Rig *r, int b) { return kly_v3(r->model[b].m[12], r->model[b].m[13], r->model[b].m[14]); }
static KlyVec3 tail(const Rig *r, int b) { return kly_mat4_mul_point(r->model[b], kly_skeleton_bone(r->s, (uint32_t)b)->tail); }

static void check_consistent(Rig *r) {
    KlyMat4 m[8];
    kly_pose_model(r->s, &r->p, m);
    for (int i = 0; i < 4; i++) KLY_EXPECT(kly_mat4_near(m[i], r->model[i], 1e-4f));
}

KLY_TEST(anim_ik_two_bone_and_pole) {
    KlyVec3 mid = kly_v3(0, 1, 0), tip = kly_v3(0, 2, 0);
    KlyVec3 pole = kly_v3(0, 1, 5);
    KLY_EXPECT(kly_ik_two_bone(kly_v3(0, 0, 0), &mid, &tip, kly_v3(1, 1, 0), &pole, 1.0f));
    KLY_EXPECT(v3_near(tip, kly_v3(1, 1, 0), 1e-5f));
    KLY_EXPECT_NEAR(kly_v3_len(mid), 1.0, 1e-5);
    KLY_EXPECT_NEAR(kly_v3_dist(mid, tip), 1.0, 1e-5);
    KLY_EXPECT(mid.z > 0.5f); /* bends towards the pole */
    /* out of reach: straight, lengths kept */
    KLY_EXPECT(!kly_ik_two_bone(kly_v3(0, 0, 0), &mid, &tip, kly_v3(5, 0, 0), NULL, 1.0f));
    KLY_EXPECT(v3_near(tip, kly_v3(2, 0, 0), 1e-5f));
    /* with stretch it reaches */
    KLY_EXPECT(kly_ik_two_bone(kly_v3(0, 0, 0), &mid, &tip, kly_v3(3, 0, 0), NULL, 2.0f));
    KLY_EXPECT(v3_near(tip, kly_v3(3, 0, 0), 1e-4f));

    /* on the skeleton: IK on "lower" (tail = hand head), chain 2, target point */
    Rig r;
    rig_init(&r);
    KlyConstraint c = kly_constraint(KLY_CON_IK, 2);
    c.target = (KlyConTarget){ -1, -1, 0, { 1.2f, 1.6f, 0 }, true };
    c.pole = (KlyConTarget){ -1, -1, 0, { 0, 2, 3 }, true };
    kly_constraints_eval(r.s, &c, 1, NULL, &r.p, r.model);
    KLY_EXPECT(v3_near(tail(&r, 2), kly_v3(1.2f, 1.6f, 0), 1e-4f));
    KLY_EXPECT(head(&r, 2).z > 0.1f);
    KLY_EXPECT(v3_near(head(&r, 1), kly_v3(0, 1, 0), 1e-5f)); /* chain root stays */
    check_consistent(&r);
    rig_free(&r);
}

KLY_TEST(anim_ik_solvers) {
    for (int solver = KLY_IK_CCD; solver <= KLY_IK_FABRIK; solver++) {
        Rig r;
        rig_init(&r);
        /* three bones (upper, lower, hand), target near the side */
        KlyConstraint c = kly_constraint(KLY_CON_IK, 3);
        c.ik.chain_length = 3;
        c.ik.solver = (uint32_t)solver;
        c.ik.iterations = 64;
        c.target = (KlyConTarget){ -1, -1, 0, { 1.0f, 2.5f, 0.5f }, true };
        kly_constraints_eval(r.s, &c, 1, NULL, &r.p, r.model);
        KLY_EXPECT(kly_v3_dist(tail(&r, 3), kly_v3(1.0f, 2.5f, 0.5f)) < 2e-3f);
        /* bone lengths are kept */
        KLY_EXPECT_NEAR(kly_v3_dist(head(&r, 1), head(&r, 2)), 1.0, 1e-4);
        KLY_EXPECT_NEAR(kly_v3_dist(head(&r, 2), head(&r, 3)), 1.0, 1e-4);
        check_consistent(&r);
        rig_free(&r);
    }
    /* stretch reaches beyond the chain; influence 0.5 lands in between */
    Rig r;
    rig_init(&r);
    KlyConstraint c = kly_constraint(KLY_CON_IK, 3);
    c.ik.chain_length = 3;
    c.flags |= KLY_CON_IK_STRETCH;
    c.ik.max_stretch = 3.0f;
    c.target = (KlyConTarget){ -1, -1, 0, { 4.0f, 1.0f, 0 }, true };
    kly_constraints_eval(r.s, &c, 1, NULL, &r.p, r.model);
    KLY_EXPECT(kly_v3_dist(tail(&r, 3), kly_v3(4.0f, 1.0f, 0)) < 1e-3f);
    rig_free(&r);
    rig_init(&r);
    c = kly_constraint(KLY_CON_IK, 2);
    c.influence = 0.5f;
    c.target = (KlyConTarget){ -1, -1, 0, { 1.4142f, 1.0f + 1.4142f, 0 }, true }; /* reachable straight at 45 deg */
    kly_constraints_eval(r.s, &c, 1, NULL, &r.p, r.model);
    KlyVec3 t = tail(&r, 2);
    KLY_EXPECT(t.x > 0.2f && t.x < 1.3f);
    check_consistent(&r);
    rig_free(&r);
}

KLY_TEST(anim_constraints_copy_limit_track) {
    Rig r;
    rig_init(&r);
    KlyMat4 ext = kly_mat4_trs(kly_v3(5, 6, 7), kly_quat_axis_angle(kly_v3(0, 1, 0), PI / 2), kly_v3(2, 2, 2));
    KlyConstraintEnv env = { .targets = &ext, .target_count = 1 };
    /* copy location x and z from the external target onto the hand */
    KlyConstraint c = kly_constraint(KLY_CON_COPY_LOCATION, 3);
    c.flags = KLY_CON_USE_X | KLY_CON_USE_Z | KLY_CON_INVERT_Z;
    c.target.external = 0;
    kly_constraints_eval(r.s, &c, 1, &env, &r.p, r.model);
    KLY_EXPECT(v3_near(head(&r, 3), kly_v3(5, 3, -7), 1e-5f));
    check_consistent(&r);
    /* copy rotation (all axes) and scale */
    c = kly_constraint(KLY_CON_COPY_ROTATION, 3);
    c.target.external = 0;
    KlyConstraint cs = kly_constraint(KLY_CON_COPY_SCALE, 3);
    cs.target.external = 0;
    KlyConstraint both[2] = { c, cs };
    kly_constraints_eval(r.s, both, 2, &env, &r.p, r.model);
    KlyTransform ht = kly_transform_from_mat4(r.model[3]);
    KLY_EXPECT(fabsf(kly_quat_dot(ht.rot, kly_quat_axis_angle(kly_v3(0, 1, 0), PI / 2))) > 0.9999f);
    KLY_EXPECT(v3_near(ht.scale, kly_v3(2, 2, 2), 1e-4f));
    rig_free(&r);

    /* limit rotation (local, Z in [-0.5, 0.5]) after bending the elbow 1.2 rad */
    rig_init(&r);
    r.p.local[2].rot = kly_quat_axis_angle(kly_v3(0, 0, 1), 1.2f);
    kly_pose_model(r.s, &r.p, r.model);
    c = kly_constraint(KLY_CON_LIMIT_ROTATION, 2);
    c.flags = KLY_CON_USE_Z;
    c.limit.min = kly_v3(0, 0, -0.5f), c.limit.max = kly_v3(0, 0, 0.5f);
    kly_constraints_eval(r.s, &c, 1, NULL, &r.p, r.model);
    KLY_EXPECT_NEAR(kly_quat_to_euler(r.p.local[2].rot, KLY_ROT_XYZ).z, 0.5, 1e-4);
    check_consistent(&r);
    /* limit location (world, y <= 2.5) on the hand */
    c = kly_constraint(KLY_CON_LIMIT_LOCATION, 3);
    c.flags = KLY_CON_USE_MAX_Y;
    c.limit.max = kly_v3(0, 2.5f, 0);
    kly_constraints_eval(r.s, &c, 1, NULL, &r.p, r.model);
    KLY_EXPECT(head(&r, 3).y <= 2.5001f);
    rig_free(&r);

    /* damped track: the upper bone's +Y (its tail) points at a target */
    rig_init(&r);
    c = kly_constraint(KLY_CON_DAMPED_TRACK, 1);
    c.target = (KlyConTarget){ -1, -1, 0, { 3, 1, 0 }, true };
    kly_constraints_eval(r.s, &c, 1, NULL, &r.p, r.model);
    KLY_EXPECT(v3_near(kly_v3_norm(kly_v3_sub(tail(&r, 1), head(&r, 1))), kly_v3(1, 0, 0), 1e-5f));
    check_consistent(&r);
    /* track to: +Y at the target with +Z up */
    c = kly_constraint(KLY_CON_TRACK_TO, 1);
    c.target = (KlyConTarget){ -1, -1, 0, { 0, 1, -3 }, true };
    kly_constraints_eval(r.s, &c, 1, NULL, &r.p, r.model);
    KLY_EXPECT(v3_near(kly_v3_norm(kly_v3_sub(tail(&r, 1), head(&r, 1))), kly_v3(0, 0, -1), 1e-5f));
    /* stretch to: reaches a point twice as far */
    rig_free(&r);
    rig_init(&r);
    c = kly_constraint(KLY_CON_STRETCH_TO, 1);
    c.target = (KlyConTarget){ -1, -1, 0, { 0, 3, 0 }, true };
    c.stretch.rest_length = 1.0f;
    kly_constraints_eval(r.s, &c, 1, NULL, &r.p, r.model);
    KLY_EXPECT(v3_near(tail(&r, 1), kly_v3(0, 3, 0), 1e-4f));
    /* volume preservation: the other axes shrink by 1/sqrt(2) */
    KlyVec3 xax = kly_mat4_mul_dir(r.model[1], kly_v3(1, 0, 0));
    KLY_EXPECT_NEAR(kly_v3_len(xax), 1.0 / sqrt(2.0), 1e-4);
    rig_free(&r);

    /* limit distance: keep the hand within 1 m of a point */
    rig_init(&r);
    c = kly_constraint(KLY_CON_LIMIT_DISTANCE, 3);
    c.target = (KlyConTarget){ -1, -1, 0, { 0, 0, 0 }, true };
    c.distance.distance = 1.0f;
    kly_constraints_eval(r.s, &c, 1, NULL, &r.p, r.model);
    KLY_EXPECT_NEAR(kly_v3_len(head(&r, 3)), 1.0, 1e-5);
    rig_free(&r);

    /* child of: the root follows an external transform (inverse = identity) */
    rig_init(&r);
    c = kly_constraint(KLY_CON_CHILD_OF, 0);
    c.target.external = 0;
    KlyMat4 mover = kly_mat4_translate(kly_v3(0, 0, 4));
    env = (KlyConstraintEnv){ .targets = &mover, .target_count = 1 };
    kly_constraints_eval(r.s, &c, 1, &env, &r.p, r.model);
    KLY_EXPECT(v3_near(head(&r, 3), kly_v3(0, 3, 4), 1e-5f));
    check_consistent(&r);
    rig_free(&r);
}

KLY_TEST(anim_spline_and_follow_path) {
    KlyVec3 pts[3] = { { 0, 0, 0 }, { 4, 0, 0 }, { 4, 0, -3 } };
    KlySpline *sp = kly_spline_create(&(KlySplineDesc){ KLY_SPLINE_POLYLINE, pts, 3, false, NULL });
    KLY_REQUIRE(sp);
    KLY_EXPECT_NEAR(kly_spline_length(sp), 7.0, 1e-4);
    KlyVec3 p, t, up;
    kly_spline_eval(sp, 2.0f / 7.0f, &p, &t, &up);
    KLY_EXPECT(v3_near(p, kly_v3(2, 0, 0), 1e-4f));
    KLY_EXPECT(v3_near(t, kly_v3(1, 0, 0), 1e-4f));
    KLY_EXPECT(v3_near(up, kly_v3(0, 1, 0), 1e-3f));
    kly_spline_eval(sp, 5.5f / 7.0f, &p, &t, NULL);
    KLY_EXPECT(v3_near(p, kly_v3(4, 0, -1.5f), 1e-4f));
    /* catmull-rom goes through its points */
    KlySpline *cr = kly_spline_create(&(KlySplineDesc){ KLY_SPLINE_CATMULL_ROM, pts, 3, false, NULL });
    kly_spline_eval(cr, 0.0f, &p, NULL, NULL);
    KLY_EXPECT(v3_near(p, pts[0], 1e-5f));
    kly_spline_eval(cr, 1.0f, &p, NULL, NULL);
    KLY_EXPECT(v3_near(p, pts[2], 1e-5f));
    /* follow path: the root bone sits on the path, -Z along it */
    Rig r;
    rig_init(&r);
    KlyConstraint c = kly_constraint(KLY_CON_FOLLOW_PATH, 0);
    c.flags |= KLY_CON_PATH_FOLLOW;
    c.path.offset = 2.0f / 7.0f;
    const KlySpline *splines[1] = { sp };
    KlyConstraintEnv env = { .splines = splines, .spline_count = 1 };
    kly_constraints_eval(r.s, &c, 1, &env, &r.p, r.model);
    KLY_EXPECT(v3_near(head(&r, 0), kly_v3(2, 0, 0), 1e-4f));
    KLY_EXPECT(v3_near(kly_mat4_mul_dir(r.model[0], kly_v3(0, 0, -1)), kly_v3(1, 0, 0), 1e-4f));
    rig_free(&r);
    kly_spline_destroy(cr);
    kly_spline_destroy(sp);
}

/* The editable form: .kspline text round trips (bezier handles, tilt,
 * handle modes, closed loops), builds the same curve as the reader, and auto
 * handles follow the neighbours. */
KLY_TEST(anim_spline_data_io_and_handles) {
    static const char *cr_text = "kspline version=1 guid=77 type=\"catmull_rom\" closed=#false {\n"
                                 "    point 21.0 2.6 22.0\n    point 19.0 2.2 19.5 tilt=0.1\n    point 16.8 1.9 17.2\n}\n";
    KlyKdlDoc d;
    kly_kdl_init(&d);
    KLY_REQUIRE(kly_kdl_parse(&d, kly_str(cr_text)));
    KlySplineData s;
    KLY_REQUIRE(kly_spline_data_read_kdl(kly_kdl_child(&d.root, "kspline"), &s, NULL));
    KLY_EXPECT_EQ_U64(s.guid, 77);
    KLY_EXPECT_EQ_INT(s.points.len, 3);
    KLY_EXPECT_NEAR(s.points.data[1].tilt, 0.1, 1e-6);
    KlyStrBuf out = { 0 };
    kly_spline_data_to_text(&s, &out);
    KLY_EXPECT_STR(kly_sb_cstr(&out), cr_text); /* the example's spline: same bytes */
    /* the curve equals the reader's */
    uint64_t g = 0;
    KlySpline *a = kly_spline_read_kdl(kly_kdl_child(&d.root, "kspline"), &g, NULL), *b = kly_spline_data_build(&s);
    KLY_REQUIRE(a && b);
    KLY_EXPECT_EQ_U64(g, 77);
    KLY_EXPECT_NEAR(kly_spline_length(a), kly_spline_length(b), 1e-6);
    KlyVec3 pa, pb;
    kly_spline_eval(a, 0.3f, &pa, NULL, NULL);
    kly_spline_eval(b, 0.3f, &pb, NULL, NULL);
    KLY_EXPECT(v3_near(pa, pb, 1e-6f));
    kly_spline_destroy(a);
    kly_spline_destroy(b);
    kly_kdl_free(&d);
    /* bezier: auto handles through the neighbours, closed loop round trips */
    kly_spline_data_free(&s);
    kly_spline_data_init(&s, KLY_SPLINE_BEZIER);
    s.guid = 5;
    KlyVec3 sq[4] = { { 0, 0, 0 }, { 4, 0, 0 }, { 4, 0, 4 }, { 0, 0, 4 } };
    for (int i = 0; i < 4; i++) kly_vec_push(&s.points, ((KlySplinePoint){ .pos = sq[i], .handle = KLY_SPLINE_HANDLE_AUTO }));
    kly_spline_data_update(&s);
    /* open: the middle anchor's handles lie along (next - prev) */
    KLY_EXPECT(v3_near(kly_v3_norm(s.points.data[1].out), kly_v3_norm(kly_v3(4, 0, 4)), 1e-5f));
    KLY_EXPECT(v3_near(kly_v3_add(s.points.data[1].out, s.points.data[1].in), kly_v3(0, 0, 0), 1e-5f));
    KLY_EXPECT_NEAR(kly_v3_len(s.points.data[1].out), 4.0 / 3.0, 1e-5);
    KLY_EXPECT(v3_near(kly_spline_data_eval_segment(&s, 1, 0.0f), sq[1], 1e-6f));
    KLY_EXPECT(v3_near(kly_spline_data_eval_segment(&s, 1, 1.0f), sq[2], 1e-6f));
    s.closed = true;
    s.points.data[2].handle = KLY_SPLINE_HANDLE_ALIGNED;
    s.points.data[2].out = kly_v3(0, 0, 2);
    s.points.data[2].in = kly_v3(1, 0, 0);
    s.points.data[3].handle = KLY_SPLINE_HANDLE_FREE;
    s.points.data[3].out = kly_v3(0, 1, 0);
    s.points.data[3].in = kly_v3(2, 0, 0);
    s.points.data[0].tilt = 0.25f;
    kly_spline_data_update(&s);
    KLY_EXPECT(v3_near(s.points.data[2].in, kly_v3(0, 0, -1), 1e-6f)); /* aligned: opposite, its own length */
    KLY_EXPECT(v3_near(s.points.data[3].in, kly_v3(2, 0, 0), 1e-6f));  /* free: untouched */
    KLY_EXPECT_EQ_INT(kly_spline_data_segments(&s), 4);
    kly_sb_clear(&out);
    kly_spline_data_to_text(&s, &out);
    kly_kdl_init(&d);
    KLY_REQUIRE(kly_kdl_parse(&d, kly_sb_str(&out)));
    KlySplineData back;
    KLY_REQUIRE(kly_spline_data_read_kdl(kly_kdl_child(&d.root, "kspline"), &back, NULL));
    KLY_EXPECT_EQ_INT(back.points.len, 4);
    KLY_EXPECT(back.closed);
    for (uint32_t i = 0; i < 4; i++) {
        KLY_EXPECT(v3_near(back.points.data[i].pos, s.points.data[i].pos, 1e-6f));
        KLY_EXPECT(v3_near(back.points.data[i].in, s.points.data[i].in, 1e-5f));
        KLY_EXPECT(v3_near(back.points.data[i].out, s.points.data[i].out, 1e-5f));
        KLY_EXPECT_EQ_INT(back.points.data[i].handle, s.points.data[i].handle);
    }
    KLY_EXPECT_NEAR(back.points.data[0].tilt, 0.25, 1e-6);
    /* the reader's curve has the anchor's tilt (per anchor, not per point) */
    KlySpline *c = kly_spline_read_kdl(kly_kdl_child(&d.root, "kspline"), NULL, NULL);
    KLY_REQUIRE(c);
    KlyVec3 up0;
    kly_spline_eval(c, 0.0f, NULL, NULL, &up0);
    KLY_EXPECT(fabsf(up0.y - 1.0f) > 1e-3f); /* tilted at anchor 0 */
    kly_spline_destroy(c);
    /* too few anchors build nothing */
    kly_vec_resize(&back.points, 1);
    KLY_EXPECT(kly_spline_data_build(&back) == NULL);
    kly_spline_data_free(&back);
    kly_spline_data_free(&s);
    kly_sb_free(&out);
    kly_kdl_free(&d);
}

/* ---- drivers ---- */

static double ev(const char *src) {
    KlyExpr e;
    const char *names[2] = { "a", "b" };
    KlyStrBuf err = { 0 };
    bool ok = kly_expr_compile(src, names, 2, &e, &err);
    kly_sb_free(&err);
    if (!ok) return NAN;
    double vars[2] = { 2.0, -3.0 };
    return kly_expr_eval(&e, vars);
}

KLY_TEST(anim_driver_expressions) {
    KLY_EXPECT_NEAR(ev("1 + 2 * 3"), 7, 1e-12);
    KLY_EXPECT_NEAR(ev("(1 + 2) * 3"), 9, 1e-12);
    KLY_EXPECT_NEAR(ev("-a ** 2"), -4, 1e-12); /* ** binds tighter than unary minus */
    KLY_EXPECT_NEAR(ev("2 ** 3 ** 2"), 512, 1e-9);
    KLY_EXPECT_NEAR(ev("a * b - b / a"), -4.5, 1e-12);
    KLY_EXPECT_NEAR(ev("-7 % 3"), 2, 1e-12); /* Python's modulo */
    KLY_EXPECT_NEAR(ev("1 / 0"), 0, 0);
    KLY_EXPECT_NEAR(ev("a if b > 0 else 10"), 10, 0);
    KLY_EXPECT_NEAR(ev("a if b < 0 else 10"), 2, 0);
    KLY_EXPECT_NEAR(ev("a > 1 and b > 1"), 0, 0);
    KLY_EXPECT_NEAR(ev("a > 1 or b > 1"), 1, 0);
    KLY_EXPECT_NEAR(ev("not a >= 2"), 0, 0);
    KLY_EXPECT_NEAR(ev("a != b"), 1, 0);
    KLY_EXPECT_NEAR(ev("clamp(b, -1, 1) + min(a, b) + max(a, b)"), -2, 1e-12);
    KLY_EXPECT_NEAR(ev("sin(pi / 2) + cos(0) + sqrt(16) + abs(b)"), 9, 1e-12);
    KLY_EXPECT_NEAR(ev("atan2(1, 1) * 4"), 3.14159265358979, 1e-12);
    KLY_EXPECT_NEAR(ev("lerp(0, 10, 0.25) + floor(2.7) + ceil(2.1) + round(2.5)"), 10.5, 1e-12);
    KLY_EXPECT_NEAR(ev("degrees(radians(90))"), 90, 1e-12);
    KLY_EXPECT_NEAR(ev("sign(b) + fmod(7, 3) + exp(0) + log(e)"), 2, 1e-12);
    const char *bad[] = { "", "1 +", "foo(1)", "sin(1, 2)", "c + 1", "(1", "1 if 2", "1 2", "a $ b" };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(bad); i++) KLY_EXPECT(isnan(ev(bad[i])));
    /* deep nesting is refused, not overflowed */
    KlyStrBuf deep = { 0 };
    for (int i = 0; i < 200; i++) kly_sb_append_c(&deep, "(");
    kly_sb_append_c(&deep, "1");
    for (int i = 0; i < 200; i++) kly_sb_append_c(&deep, ")");
    KLY_EXPECT(isnan(ev(kly_sb_cstr(&deep))));
    kly_sb_free(&deep);
}

KLY_TEST(anim_driver_pose_and_setup_io) {
    Rig r;
    rig_init(&r);
    kly_rig_add_morph(r.rig, "smile");
    kly_pose_resize(&r.p, r.rig);
    r.p.local[2].rot = kly_quat_axis_angle(kly_v3(0, 0, 1), 0.3f);
    kly_pose_model(r.s, &r.p, r.model);
    KlyDriver d;
    kly_driver_init(&d, "morph:smile", 0, "bend * 2 + dist");
    kly_driver_add_var(&d, "bend", KLY_DVAR_TRANSFORM, "bone:lower", NULL, 0, KLY_TC_ROT_Z);
    d.vars.data[0].space = KLY_SPACE_LOCAL;
    kly_driver_add_var(&d, "dist", KLY_DVAR_DISTANCE, "bone:root", "bone:upper", 0, 0);
    KLY_REQUIRE(kly_driver_compile(&d, NULL));
    double v;
    KLY_REQUIRE(kly_driver_eval_pose(&d, r.rig, &r.p, r.model, &v));
    KLY_EXPECT_NEAR(v, 1.6, 1e-5);
    KLY_EXPECT(kly_pose_write_channel(r.rig, &r.p, d.path, d.index, (float)v));
    KLY_EXPECT_NEAR(r.p.morphs[0], 1.6, 1e-5);

    /* rig setup round trip */
    KlyRigSetup setup;
    kly_rig_setup_init(&setup);
    kly_vec_push(&setup.targets, kly_strdup("HandTarget"));
    KlyConstraint ik = kly_constraint(KLY_CON_IK, 3);
    ik.target = (KlyConTarget){ -1, 0, 0, { 0 }, true };
    ik.pole = (KlyConTarget){ 1, -1, 1.0f, { 0 }, true };
    ik.ik.chain_length = 3;
    kly_vec_push(&setup.constraints, ik);
    KlyConstraint lim = kly_constraint(KLY_CON_LIMIT_ROTATION, 2);
    lim.flags = KLY_CON_USE_Z;
    lim.limit.max = kly_v3(0, 0, 1.5f);
    kly_vec_push(&setup.constraints, lim);
    kly_vec_push(&setup.drivers, d);
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    kly_rig_setup_write_kdl(&setup, r.s, &doc, &doc.root);
    KlyStrBuf a = { 0 }, b2 = { 0 }, err = { 0 };
    kly_kdl_write(&doc.root, &a);
    KlyRigSetup back;
    KLY_REQUIRE(kly_rig_setup_read_kdl(kly_kdl_child(&doc.root, "rig"), r.s, &back, &err));
    KLY_EXPECT_EQ_INT(back.constraints.len, 2);
    KLY_EXPECT_EQ_INT(back.constraints.data[0].target.external, 0);
    KLY_EXPECT_EQ_INT(back.constraints.data[0].pole.bone, 1);
    KLY_EXPECT_NEAR(back.constraints.data[1].limit.max.z, 1.5, 0);
    KLY_EXPECT(back.drivers.data[0].valid);
    KlyKdlDoc doc2;
    kly_kdl_init(&doc2);
    kly_rig_setup_write_kdl(&back, r.s, &doc2, &doc2.root);
    kly_kdl_write(&doc2.root, &b2);
    KLY_EXPECT_STR(kly_sb_cstr(&a), kly_sb_cstr(&b2));
    kly_kdl_free(&doc);
    kly_kdl_free(&doc2);
    kly_sb_free(&a);
    kly_sb_free(&b2);
    kly_sb_free(&err);
    kly_rig_setup_free(&back);
    kly_rig_setup_free(&setup);
    rig_free(&r);
}

/* ---- rest-relative channels, constraint spaces, first-evaluation capture ---- */

/* b0 at the origin; b1 one up, turned 90 degrees about Z, scaled 2. */
static KlySkeleton *rest_skeleton(void) {
    KlyBoneDesc b[2] = {
        { "b0", -1, { { 0, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "b1", 0, { { 0, 1, 0 }, { 0, 0, 0.70710678f, 0.70710678f }, { 2, 2, 2 } }, { 0 }, 0, 0 },
    };
    return kly_skeleton_create(b, 2);
}

static void lin(KlyFCurve *c, float t0, float v0, float t1, float v1) {
    kly_fcurve_insert(c, kly_keyframe_interp(t0, v0, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    kly_fcurve_insert(c, kly_keyframe_interp(t1, v1, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
}

static float ch_eval(const KlyClip *c, const char *path, uint32_t i, float t) {
    int32_t k = kly_clip_find_channel(c, path, i);
    return k < 0 ? NAN : kly_fcurve_eval(&c->channels.data[k].curve, t);
}

static KlyTransform group_at(const KlyClip *c, float t) {
    KlyTransform r;
    r.pos = kly_v3(ch_eval(c, "bone:b1.loc", 0, t), ch_eval(c, "bone:b1.loc", 1, t), ch_eval(c, "bone:b1.loc", 2, t));
    r.rot = kly_quat_norm((KlyQuat){ ch_eval(c, "bone:b1.rot", 0, t), ch_eval(c, "bone:b1.rot", 1, t),
                                     ch_eval(c, "bone:b1.rot", 2, t), ch_eval(c, "bone:b1.rot", 3, t) });
    r.scale = kly_v3(ch_eval(c, "bone:b1.scale", 0, t), ch_eval(c, "bone:b1.scale", 1, t), ch_eval(c, "bone:b1.scale", 2, t));
    return r;
}

static bool quat_near(KlyQuat a, KlyQuat b, float eps) { return fabsf(fabsf(kly_quat_dot(a, b)) - 1.0f) < eps; }

KLY_TEST(anim_rest_relative_channels_convert) {
    KlySkeleton *s = rest_skeleton();
    /* single transforms: local = rest * channel and back */
    KlyTransform ch = { { 0.5f, 0, 0 }, kly_quat_axis_angle(kly_v3(1, 0, 0), 0.4f), { 1, 1.5f, 1 } };
    KlyTransform loc = kly_bone_channel_to_local(s, 1, ch);
    KLY_EXPECT(v3_near(loc.pos, kly_v3(0, 2, 0), 1e-5f)); /* 0.5 along the rest's +X (turned to +Y), scaled 2 */
    KlyTransform back = kly_bone_local_to_channel(s, 1, loc);
    KLY_EXPECT(v3_near(back.pos, ch.pos, 1e-5f) && v3_near(back.scale, ch.scale, 1e-5f) && quat_near(back.rot, ch.rot, 1e-6f));
    /* a clip of rest-relative channels (some components unkeyed) */
    KlyClip c;
    kly_clip_init(&c, "blender");
    c.start = 0, c.end = 1;
    lin(&kly_clip_channel(&c, "bone:b1.loc", 0)->curve, 0, 0, 1, 1);
    lin(&kly_clip_channel(&c, "bone:b1.rot", 0)->curve, 0, 0, 1, 0.70710678f);
    lin(&kly_clip_channel(&c, "bone:b1.rot", 3)->curve, 0, 1, 1, 0.70710678f);
    lin(&kly_clip_channel(&c, "bone:b1.scale", 1)->curve, 0, 1.5f, 1, 1.5f);
    lin(&kly_clip_channel(&c, "bone:b1.euler", 2)->curve, 0, 0, 1, 1.0f);
    lin(&kly_clip_channel(&c, "bone:missing.loc", 0)->curve, 0, 0, 1, 1);
    KlyClip orig;
    kly_clip_copy(&orig, &c);
    uint32_t skipped = 0;
    KLY_EXPECT_EQ_INT(kly_clip_convert_rest(&c, s, true, 0, &skipped), 4);
    KLY_EXPECT_EQ_INT(skipped, 1);
    float ts[4] = { 0, 0.37f, 0.8f, 1 };
    for (int i = 0; i < 4; i++) {
        float t = ts[i];
        KlyTransform chan = { { ch_eval(&orig, "bone:b1.loc", 0, t), 0, 0 },
                              kly_quat_norm((KlyQuat){ ch_eval(&orig, "bone:b1.rot", 0, t), 0, 0, ch_eval(&orig, "bone:b1.rot", 3, t) }),
                              { 1, 1.5f, 1 } };
        KlyTransform want = kly_bone_channel_to_local(s, 1, chan), got = group_at(&c, t);
        /* linear keys stay exact between keys too */
        KLY_EXPECT(v3_near(got.pos, want.pos, 1e-5f));
        KLY_EXPECT(v3_near(got.scale, want.scale, 1e-5f));
        KLY_EXPECT(quat_near(got.rot, want.rot, 1e-5f));
    }
    /* euler (not linear in its angles): exact at the keys */
    for (int k = 0; k < 2; k++) {
        float t = (float)k;
        KlyQuat qc = kly_quat_from_euler(kly_v3(0, 0, ch_eval(&orig, "bone:b1.euler", 2, t)), KLY_ROT_XYZ);
        KlyQuat want = kly_quat_mul(kly_skeleton_bone(s, 1)->rest.rot, qc);
        KlyVec3 e = kly_v3(ch_eval(&c, "bone:b1.euler", 0, t), ch_eval(&c, "bone:b1.euler", 1, t), ch_eval(&c, "bone:b1.euler", 2, t));
        KLY_EXPECT(quat_near(kly_quat_from_euler(e, KLY_ROT_XYZ), want, 1e-5f));
    }
    KLY_EXPECT_EQ_INT(kly_clip_find_channel(&c, "bone:missing.loc", 1), -1); /* left alone */
    /* and back to rest-relative channels */
    KLY_EXPECT_EQ_INT(kly_clip_convert_rest(&c, s, false, 0, NULL), 4);
    for (int i = 0; i < 4; i++) {
        float t = ts[i];
        KLY_EXPECT_NEAR(ch_eval(&c, "bone:b1.loc", 0, t), ch_eval(&orig, "bone:b1.loc", 0, t), 1e-5);
        KLY_EXPECT_NEAR(ch_eval(&c, "bone:b1.loc", 1, t), 0.0, 1e-5);
        KLY_EXPECT_NEAR(ch_eval(&c, "bone:b1.scale", 1, t), 1.5, 1e-5);
        KLY_EXPECT_NEAR(ch_eval(&c, "bone:b1.rot", 3, t), ch_eval(&orig, "bone:b1.rot", 3, t), 1e-5);
    }
    KLY_EXPECT_NEAR(ch_eval(&c, "bone:b1.euler", 2, 1), 1.0, 1e-4);
    kly_clip_free(&orig);
    kly_clip_free(&c);
    kly_skeleton_destroy(s);
}

KLY_TEST(anim_constraint_spaces) {
    KlySkeleton *s = rest_skeleton();
    KlyRig *rig = kly_rig_create(&(KlyRigDesc){ s, NULL, 0 });
    KlyPose p;
    kly_pose_init(&p, rig);
    KlyMat4 model[2];
    /* b1 moved 0.5 up its parent: as a rest-relative channel 0.25 along x (rest turned 90 degrees, scaled 2) */
    KlyConstraint c = kly_constraint(KLY_CON_LIMIT_LOCATION, 1);
    c.flags = KLY_CON_USE_MAX_X;
    c.limit.max = kly_v3(0.1f, 0, 0);
    c.space = KLY_SPACE_REST_LOCAL;
    p.local[1].pos = kly_v3(0, 1.5f, 0);
    kly_pose_model(s, &p, model);
    kly_constraints_eval(s, &c, 1, NULL, &p, model);
    KLY_EXPECT(v3_near(p.local[1].pos, kly_v3(0, 1.2f, 0), 1e-5f));
    /* parent-relative local: x is already 0, nothing to limit */
    c.space = KLY_SPACE_LOCAL;
    p.local[1].pos = kly_v3(0, 1.5f, 0);
    kly_pose_model(s, &p, model);
    kly_constraints_eval(s, &c, 1, NULL, &p, model);
    KLY_EXPECT(v3_near(p.local[1].pos, kly_v3(0, 1.5f, 0), 1e-6f));
    /* world: the rig sits at x = 10 */
    KlyMat4 world = kly_mat4_translate(kly_v3(10, 0, 0));
    KlyConstraintEnv env = { .world = &world };
    c.space = KLY_SPACE_WORLD;
    c.limit.max = kly_v3(9.5f, 0, 0);
    kly_constraints_eval(s, &c, 1, &env, &p, model);
    KLY_EXPECT_NEAR(model[1].m[12], -0.5, 1e-5);
    /* pose (model) space ignores the world */
    p.local[1].pos = kly_v3(0, 1.5f, 0);
    kly_pose_model(s, &p, model);
    c.space = KLY_SPACE_POSE;
    kly_constraints_eval(s, &c, 1, &env, &p, model);
    KLY_EXPECT_NEAR(model[1].m[12], 0.0, 1e-6);
    /* custom: relative to a frame one metre along +X */
    c.space = KLY_SPACE_CUSTOM;
    c.space_target = (KlyConTarget){ -1, -1, 0, { 1, 0, 0 }, true };
    c.flags = KLY_CON_USE_MIN_X;
    c.limit.min = kly_v3(0, 0, 0);
    kly_constraints_eval(s, &c, 1, &env, &p, model);
    KLY_EXPECT_NEAR(model[1].m[12], 1.0, 1e-5);
    KlyMat4 check[2];
    kly_pose_model(s, &p, check);
    KLY_EXPECT(kly_mat4_near(check[1], model[1], 1e-5f));
    kly_pose_free(&p);
    kly_rig_destroy(rig);
    kly_skeleton_destroy(s);
}

KLY_TEST(anim_constraint_first_evaluation_capture) {
    KlySkeleton *s = rest_skeleton();
    KlyRig *rig = kly_rig_create(&(KlyRigDesc){ s, NULL, 0 });
    KlyPose p;
    kly_pose_init(&p, rig);
    KlyMat4 model[2];
    KlyConstraint c[2] = { kly_constraint(KLY_CON_LIMIT_DISTANCE, 1), kly_constraint(KLY_CON_STRETCH_TO, 1) };
    c[0].target = (KlyConTarget){ -1, -1, 0, { 0, 4, 0 }, true }; /* distance 0: capture */
    c[1].target = (KlyConTarget){ -1, -1, 0, { 0, 4, 0 }, true };
    c[1].influence = 0.0f; /* only captures when evaluated: off here */
    float cap[2] = { NAN, NAN };
    KlyConstraintEnv env = { .captured = cap, .captured_count = 2 };
    /* first evaluation: b1 at 2.0 (not its rest height 1) */
    p.local[1].pos = kly_v3(0, 2.0f, 0);
    kly_pose_model(s, &p, model);
    kly_constraints_eval(s, c, 2, &env, &p, model);
    KLY_EXPECT_NEAR(cap[0], 2.0, 1e-5);
    KLY_EXPECT(isnan(cap[1]));
    /* later: pulled back inside the captured distance */
    p.local[1].pos = kly_v3(0, 0.5f, 0);
    kly_pose_model(s, &p, model);
    kly_constraints_eval(s, c, 1, &env, &p, model);
    KLY_EXPECT_NEAR(model[1].m[13], 2.0, 1e-4);
    /* without a capture array: the rest pose's distance (3) */
    p.local[1].pos = kly_v3(0, 0.5f, 0);
    kly_pose_model(s, &p, model);
    kly_constraints_eval(s, c, 1, NULL, &p, model);
    KLY_EXPECT_NEAR(model[1].m[13], 1.0, 1e-4);
    /* stretch-to captures its length the same way */
    c[1].influence = 1.0f;
    p.local[1].pos = kly_v3(0, 1.5f, 0);
    kly_pose_model(s, &p, model);
    kly_constraints_eval(s, &c[1], 1, &(KlyConstraintEnv){ .captured = &cap[1], .captured_count = 1 }, &p, model);
    KLY_EXPECT_NEAR(cap[1], 2.5, 1e-5);
    kly_pose_free(&p);
    kly_rig_destroy(rig);
    kly_skeleton_destroy(s);
}

KLY_TEST(anim_rig_setup_spaces_and_splines_io) {
    KlySkeleton *s = rest_skeleton();
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    const char *text = "rig {\n"
                       "    spline 0x77\n"
                       "    constraint \"copy_location\" owner=\"b1\" space=\"custom\" space_target=\"bone:b0\" target=\"bone:b0\"\n"
                       "    constraint \"limit_scale\" owner=\"b1\" space=\"rest_local\" use_max=\"x\" { max 2.0 0.0 0.0; }\n"
                       "    constraint \"follow_path\" owner=\"b1\" spline=0 offset=0.5 path_space=\"zone\"\n"
                       "}\n";
    KLY_REQUIRE(kly_kdl_parse(&doc, kly_str(text)));
    KlyRigSetup st;
    KlyStrBuf err = { 0 };
    KLY_REQUIRE(kly_rig_setup_read_kdl(kly_kdl_child(&doc.root, "rig"), s, &st, &err));
    KLY_EXPECT_EQ_INT(st.splines.len, 1);
    KLY_EXPECT_EQ_U64(st.splines.data[0], 0x77);
    KLY_EXPECT_EQ_INT(st.constraints.data[0].space, KLY_SPACE_CUSTOM);
    KLY_EXPECT_EQ_INT(st.constraints.data[0].space_target.bone, 0);
    KLY_EXPECT_EQ_INT(st.constraints.data[1].space, KLY_SPACE_REST_LOCAL);
    KLY_EXPECT(st.constraints.data[2].flags & KLY_CON_PATH_ZONE);
    KlyKdlDoc out, out2;
    kly_kdl_init(&out);
    kly_kdl_init(&out2);
    kly_rig_setup_write_kdl(&st, s, &out, &out.root);
    KlyRigSetup back;
    KLY_REQUIRE(kly_rig_setup_read_kdl(kly_kdl_child(&out.root, "rig"), s, &back, &err));
    kly_rig_setup_write_kdl(&back, s, &out2, &out2.root);
    KlyStrBuf a = { 0 }, b = { 0 };
    kly_kdl_write(&out.root, &a);
    kly_kdl_write(&out2.root, &b);
    KLY_EXPECT_STR(kly_sb_cstr(&a), kly_sb_cstr(&b));
    /* an unknown space is an error */
    KlyKdlDoc bad;
    kly_kdl_init(&bad);
    KLY_REQUIRE(kly_kdl_parse(&bad, kly_str("rig { constraint \"copy_scale\" owner=\"b1\" space=\"sideways\"; }")));
    KlyRigSetup none;
    KLY_EXPECT(!kly_rig_setup_read_kdl(kly_kdl_child(&bad.root, "rig"), s, &none, NULL));
    kly_kdl_free(&bad);
    kly_sb_free(&a);
    kly_sb_free(&b);
    kly_sb_free(&err);
    kly_rig_setup_free(&back);
    kly_rig_setup_free(&st);
    kly_kdl_free(&out);
    kly_kdl_free(&out2);
    kly_kdl_free(&doc);
    kly_skeleton_destroy(s);
}

KLY_TEST(anim_shape_key_vertex_group_mask) {
    KlyVec3 pos[3] = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 } };
    uint32_t idx[3] = { 0, 1, 2 };
    KlyVec3 delta[3] = { { 0, 0, 1 }, { 0, 0, 1 }, { 0, 0, 1 } };
    KlyVec3 base[3] = { { 0, 0, 0.5f }, { 0, 0, 0.5f }, { 0, 0, 0.5f } };
    float group[3] = { 1.0f, 0.25f, 0.0f };
    KlyMorphTargetDesc mt[2] = {
        { .name = "base", .positions = base, .relative_to = -1 },
        { .name = "masked", .positions = delta, .relative_to = 0, .vertex_weights = group },
    };
    KlyAnimMesh *m = kly_anim_mesh_create(&(KlyAnimMeshDesc){
        .name = "tri", .id = 1, .geometry = { .positions = pos, .vertex_count = 3, .indices = idx, .index_count = 3 },
        .morphs = mt, .morph_count = 2 });
    KLY_REQUIRE(m != NULL);
    float w[2] = { 0, 1 };
    KlyVec3 out[3];
    kly_anim_deform(m, w, NULL, KLY_SKINNING_LINEAR, &(KlyDeformOut){ out, NULL, NULL });
    /* (delta - relative key) * group weight */
    KLY_EXPECT_NEAR(out[0].z, 0.5, 1e-6);
    KLY_EXPECT_NEAR(out[1].z, 0.125, 1e-6);
    KLY_EXPECT_NEAR(out[2].z, 0.0, 1e-6);
    KLY_EXPECT_EQ_INT(kly_anim_mesh_morph(m, 1)->count, 2); /* the masked-out vertex has no entry */
    kly_anim_mesh_destroy(m);
}

/* Driven (corrective) targets: a combination shape weighted by the product
 * of two targets' weights, an in-between hat peaking at 0.5; channels and
 * passed weights don't drive them. */
KLY_TEST(anim_mesh_driven_targets) {
    KlyVec3 pos[1] = { { 0, 0, 0 } };
    uint32_t idx[3] = { 0, 0, 0 };
    KlyVec3 dx[1] = { { 1, 0, 0 } }, dy[1] = { { 0, 1, 0 } }, dz[1] = { { 0, 0, 1 } }, dh[1] = { { 0, 0, 10 } };
    KlyMorphTargetDesc mt[4] = {
        { .name = "a", .positions = dx, .relative_to = -1 },
        { .name = "b", .positions = dy, .relative_to = -1 },
        { .name = "a_b", .positions = dz, .relative_to = -1, .driver_count = 2, .drivers = { { 0, 0, 0, 0 }, { 1, 0, 0, 0 } } },
        { .name = "a_half", .positions = dh, .relative_to = -1, .driver_count = 1, .drivers = { { 0, 0, 0.5f, 1 } } },
    };
    KlyAnimMeshDesc d = { .name = "pt", .id = 2, .geometry = { .positions = pos, .vertex_count = 1, .indices = idx, .index_count = 3 },
                          .morphs = mt, .morph_count = 4 };
    KlyAnimMesh *m = kly_anim_mesh_create(&d);
    KLY_REQUIRE(m != NULL);
    static const float cases[][3] = { { 0.5f, 0.5f, 0.25f * 1 + 1.0f * 10 }, { 1, 0.5f, 0.5f }, { 0.25f, 1, 0.25f + 0.5f * 10 }, { 0, 1, 0 } };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(cases); ++i) {
        float w[4] = { cases[i][0], cases[i][1], 7.0f, 7.0f }, r[4];
        KlyVec3 out[1];
        kly_anim_deform(m, w, NULL, KLY_SKINNING_LINEAR, &(KlyDeformOut){ out, NULL, NULL });
        KLY_EXPECT_NEAR(out[0].z, cases[i][2], 1e-5);
        kly_anim_mesh_resolve_weights(m, w, r);
        KLY_EXPECT_NEAR(r[2], cases[i][0] * cases[i][1], 1e-6);
    }
    /* a driver that is itself driven, or out of range, is rejected */
    mt[3].drivers[0].target = 2;
    KLY_EXPECT(kly_anim_mesh_create(&d) == NULL);
    mt[3].drivers[0].target = 9;
    KLY_EXPECT(kly_anim_mesh_create(&d) == NULL);
    kly_anim_mesh_destroy(m);
}

/* ---- verlet chains (kly/anim_chain.h) ---- */

KLY_TEST(anim_chain_hangs_and_collides) {
    enum { N = 6 };
    float len[N - 1];
    KlyVec3 p[N], prev[N], q[N], qprev[N], tgt[N];
    for (int i = 0; i < N; ++i) tgt[i] = kly_v3(0.1f * (float)i, 0, 0); /* starts out straight to the side */
    for (int i = 0; i + 1 < N; ++i) len[i] = 0.1f;
    /* a ball under the root, a little to the side: the chain drapes over it */
    KlyChainCollider ball = { { 0.12f, -0.2f, 0 }, { 0.12f, -0.2f, 0 }, 0.12f, 0.12f };
    KlyChainParams prm = { .damping = 0.1f, .radius = 0.005f };
    kly_chain_reset(p, prev, len, N, tgt, &prm, &ball, 1);
    kly_chain_reset(q, qprev, len, N, tgt, &prm, &ball, 1);
    KlyVec3 g = kly_v3(0, -9.81f / 3600.0f, 0);
    for (int t = 0; t < 600; ++t) {
        kly_chain_step(p, prev, len, N, kly_v3(0, 0, 0), NULL, g, &prm, &ball, 1);
        kly_chain_step(q, qprev, len, N, kly_v3(0, 0, 0), NULL, g, &prm, &ball, 1);
    }
    KLY_EXPECT(memcmp(p, q, sizeof p) == 0);
    KLY_EXPECT(kly_v3_near(p[0], kly_v3(0, 0, 0), 0));
    for (int i = 0; i + 1 < N; ++i) KLY_EXPECT(fabsf(kly_v3_dist(p[i], p[i + 1]) - 0.1f) < 1e-4f);
    for (int i = 1; i < N; ++i) KLY_EXPECT(kly_chain_collider_distance(&ball, p[i], NULL) > 0.004f);
    KLY_EXPECT(p[N - 1].y < -0.2f);  /* hanging down */
    KLY_EXPECT(p[N - 1].x > 0.24f);  /* over the far side of the ball */
    /* without the ball it hangs straight down; a stiffness pulls it back
     * towards a target pose */
    kly_chain_reset(p, prev, len, N, tgt, &prm, NULL, 0);
    for (int t = 0; t < 600; ++t) kly_chain_step(p, prev, len, N, kly_v3(0, 0, 0), NULL, g, &prm, NULL, 0);
    KLY_EXPECT(fabsf(p[N - 1].x) < 0.01f && p[N - 1].y < -0.49f);
    prm.stiffness = 0.3f;
    for (int t = 0; t < 600; ++t) kly_chain_step(p, prev, len, N, kly_v3(0, 0, 0), tgt, g, &prm, NULL, 0);
    KLY_EXPECT(p[N - 1].x > 0.3f);
}
