/* Characters in the animation system: bakes as skeletons and deformable
 * meshes, expression morphs driven by clip channels, retargeting names and
 * rest poses, and the example's greeter wave playing on a baked character
 * through the ECS layer (CPU deformation reference). */
#include "kly_test.h"
#include "char_base.h"
#include "character_gallery.h"
#include "kly/anim.h"
#include "kly/anim_chain.h"
#include "kly/assets.h"
#include "kly/char_anim.h"
#include "kly/char_creator.h"
#include "kly/character.h"
#include "kly/fs.h"
#include "kly/mem.h"
#include "kly/serial.h"

#include "../examples/jac/gen_jac.c"

#include <math.h>
#include <stdio.h>
#include <string.h>

static const KlyCharBase *shared_base(void) { return test_char_base(); }

static KlyCharBaker *bake(const KlyCharacter *c) {
    KlyCharBaker *bk = kly_char_baker_create(shared_base());
    KlyCharBakeOptions o = { .gates = kly_char_gates_default(), .no_textures = true };
    o.gates.young_ages = true;
    kly_char_baker_update(bk, c, &o);
    return bk;
}

KLY_TEST(character_anim_bake_contract) {
    KlyCharacter c;
    gallery_character(1, &c);
    c.live_morphs = true;
    KlyCharBaker *bk = bake(&c);
    const KlyCharBake *b = kly_char_baker_result(bk);
    KLY_REQUIRE(b != NULL);
    KlySkeleton *s = kly_char_bake_skeleton(b);
    KLY_REQUIRE(s != NULL);
    /* the standard skeleton, then the long hair's strand rig */
    KLY_EXPECT_EQ_INT(kly_skeleton_bone_count(s), b->joint_count);
    KLY_EXPECT(b->joint_count > kly_char_joint_count() && b->strand_count > 0);
    /* rest model positions are the baked joint positions turned to face -Z;
     * the root carries the turn, the other rests are identity rotations */
    KlyQuat F = kly_char_facing();
    KLY_EXPECT(kly_v3_near(kly_quat_rotate(F, kly_v3(0, 0, 1)), kly_v3(0, 0, -1), 1e-6f));
    KLY_EXPECT(kly_v3_near(kly_quat_rotate(F, kly_v3(1, 0, 0)), kly_v3(-1, 0, 0), 1e-6f));
    for (uint32_t j = 0; j < kly_skeleton_bone_count(s); ++j) {
        const KlyBone *bone = kly_skeleton_bone(s, j);
        KLY_EXPECT_STR(bone->name, j < kly_char_joint_count() ? kly_char_joint_name(j) : b->joints_desc[j].name);
        KlyVec3 p = { bone->rest_model.m[12], bone->rest_model.m[13], bone->rest_model.m[14] };
        KLY_EXPECT(kly_v3_near(p, kly_quat_rotate(F, b->joints_desc[j].position), 1e-5f));
        KLY_EXPECT(fabsf(kly_quat_dot(bone->rest.rot, bone->parent < 0 ? F : kly_quat_identity())) > 1.0f - 1e-6f);
    }
    /* the face is in front of the head along -Z, the left arm at -X */
    KlyVec3 head = kly_mat4_mul_point(kly_skeleton_bone(s, (uint32_t)kly_skeleton_find(s, "Head"))->rest_model, kly_v3(0, 0, 0));
    KlyVec3 eye = kly_mat4_mul_point(kly_skeleton_bone(s, (uint32_t)kly_skeleton_find(s, "LeftEye"))->rest_model, kly_v3(0, 0, 0));
    KlyVec3 larm = kly_mat4_mul_point(kly_skeleton_bone(s, (uint32_t)kly_skeleton_find(s, "LeftArm"))->rest_model, kly_v3(0, 0, 0));
    KLY_EXPECT(eye.z < head.z - 0.03f && larm.x < -0.1f);
    KlyAnimMesh *m = kly_char_bake_anim_mesh(b, "c1", 0xc1);
    KLY_REQUIRE(m != NULL);
    KLY_EXPECT_EQ_INT(kly_anim_mesh_morph_count(m), b->morph_count);
    KLY_EXPECT(b->morph_count > KLY_CHAR_EXPRESSION_COUNT); /* live shape targets too */
    for (uint32_t e = 0; e < KLY_CHAR_EXPRESSION_COUNT; ++e) KLY_EXPECT(kly_anim_mesh_find_morph(m, kly_char_expression_name(e)) >= 0);
    int32_t live = kly_anim_mesh_find_morph(m, "fat+");
    KLY_EXPECT(live < 0 || kly_anim_mesh_morph(m, (uint32_t)live)->default_weight >= 0);
    uint32_t joint_bones[KLY_CHAR_JOINT_MAX];
    KLY_EXPECT_EQ_INT(kly_anim_mesh_bind_joints(m, s, joint_bones), 0);
    /* at rest the skinned mesh with the live weights is the bake's own CPU
     * result (in the bake's +Z frame) turned by the facing */
    uint32_t nb = kly_skeleton_bone_count(s), nv = b->vertex_count;
    KlyMat4 *models = kly_alloc(sizeof(KlyMat4) * nb), *pal = kly_alloc(sizeof(KlyMat4) * nb);
    KlyMat4 *inv = kly_alloc(sizeof(KlyMat4) * nb);
    for (uint32_t j = 0; j < nb; ++j) {
        models[j] = kly_skeleton_bone(s, j)->rest_model;
        inv[j] = kly_skeleton_bone(s, j)->rest_model_inverse;
    }
    /* the mesh's own inverse binds win over a skeleton fallback (the editor
     * viewport passes the rest inverses), so the turn survives there too */
    kly_anim_palette(m, joint_bones, models, inv, kly_mat4_identity(), pal);
    kly_free(inv);
    float *w = kly_alloc(sizeof(float) * b->morph_count);
    kly_char_bake_morph_weights(b, w);
    KlyVec3 *out = kly_alloc(sizeof(KlyVec3) * nv), *ref = kly_alloc(sizeof(KlyVec3) * nv);
    kly_anim_deform(m, w, pal, KLY_SKINNING_LINEAR, &(KlyDeformOut){ out, NULL, NULL });
    kly_char_bake_apply_morphs(b, NULL, ref);
    float worst = 0;
    for (uint32_t v = 0; v < nv; ++v) worst = fmaxf(worst, kly_v3_dist(out[v], kly_quat_rotate(F, ref[v])));
    KLY_EXPECT(worst < 1e-4f);
    kly_free(models);
    kly_free(pal);
    kly_free(w);
    kly_free(out);
    kly_free(ref);
    kly_anim_mesh_destroy(m);
    kly_skeleton_destroy(s);
    kly_char_baker_destroy(bk);
    kly_char_fini(&c);
}

KLY_TEST(character_anim_retarget_names) {
    static const char *const cases[][2] = {
        { "mixamorig:LeftForeArm", "LeftForeArm" }, { "mixamorig:Hips", "Hips" }, { "lowerarm_l", "LeftForeArm" },
        { "thigh_r", "RightUpLeg" }, { "spine_02", "Spine1" }, { "LeftLowerArm", "LeftForeArm" },
        { "RightUpperLeg", "RightUpLeg" }, { "UpperChest", "Spine2" }, { "forearm.L", "LeftForeArm" },
        { "DEF-thigh.R", "RightUpLeg" }, { "upper_arm.L", "LeftArm" }, { "Bip01 L Forearm", "LeftForeArm" },
        { "Armature|RightHand", "RightHand" }, { "clavicle_l", "LeftShoulder" }, { "calf_r", "RightLeg" },
        { "ball_l", "LeftToeBase" }, { "index_02_r", "RightHandIndex2" }, { "LeftHandPinky3", "LeftHandPinky3" },
        { "LeftThumbProximal", "LeftHandThumb1" }, { "pelvis", "Hips" }, { "neck_01", "Neck" },
        { "upperarm_twist_01_l", NULL }, { "HeadTop_End", NULL }, { "Shoulder", NULL }, { "", NULL },
    };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(cases); ++i) {
        const char *got = kly_char_retarget_bone(cases[i][0]);
        if (cases[i][1]) {
            KLY_EXPECT(got != NULL);
            if (got) KLY_EXPECT_STR(got, cases[i][1]);
        } else {
            KLY_EXPECT(got == NULL);
        }
    }
    const char *m[2];
    KLY_EXPECT_EQ_INT(kly_char_retarget_morph("smile", m, 2), 2);
    KLY_EXPECT_STR(m[0], "mouthSmileLeft");
    KLY_EXPECT_EQ_INT(kly_char_retarget_morph("eye_blink_L", m, 2), 1);
    KLY_EXPECT_STR(m[0], "eyeBlinkLeft");
    KLY_EXPECT_EQ_INT(kly_char_retarget_morph("JawOpen", m, 2), 1);
    KLY_EXPECT_STR(m[0], "jawOpen");
    KLY_EXPECT_EQ_INT(kly_char_retarget_morph("nonsense", m, 2), 0);
}

/* A source skeleton with bone-aligned rests (each bone's +Y along it, as
 * Blender exports): a clip on it, retargeted, gives the target the same
 * model-space rotation changes. */
KLY_TEST(character_anim_retarget_rest_alignment) {
    KlyQuat down = kly_quat_axis_angle(kly_v3(0, 0, 1), -2.2f); /* +Y -> down-left (A-pose arm) */
    KlyQuat twist = kly_quat_axis_angle(kly_v3(0, 1, 0), 0.7f);
    KlyBoneDesc sb[3] = {
        { "pelvis", -1, { { 0, 0.95f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "upperarm_l", 0, { { 0.2f, 0.5f, 0 }, down, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "lowerarm_l", 1, { { 0, 0.28f, 0 }, twist, { 1, 1, 1 } }, { 0 }, 0, 0 },
    };
    KlySkeleton *src = kly_skeleton_create(sb, 3);
    KlyBoneDesc tb[3] = {
        { "Hips", -1, { { 0, 1.0f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "LeftArm", 0, { { 0.18f, 0.45f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "LeftForeArm", 1, { { 0.2f, -0.18f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
    };
    KlySkeleton *dst = kly_skeleton_create(tb, 3);
    /* the clip: rests times rotations about various axes, plus hips lift */
    KlyClip c;
    kly_clip_init(&c, "test");
    c.guid = 0x7e57;
    KlyQuat k1[3] = { kly_quat_identity(), kly_quat_axis_angle(kly_v3_norm(kly_v3(1, 0.3f, 0.2f)), 0.9f),
                      kly_quat_axis_angle(kly_v3(0, 0, 1), -0.5f) };
    for (int bone = 1; bone < 3; ++bone)
        for (int k = 0; k < 3; ++k) {
            KlyQuat q = kly_quat_mul(sb[bone].rest.rot, kly_quat_axis_angle(kly_v3(bone == 1, 0, bone == 2), 0.4f * (float)k));
            q = kly_quat_mul(q, k1[k]);
            float comp[4] = { q.x, q.y, q.z, q.w };
            for (uint32_t i = 0; i < 4; ++i) {
                char p[64];
                snprintf(p, sizeof p, "bone:%s.rot", sb[bone].name);
                kly_fcurve_insert(&kly_clip_channel(&c, p, i)->curve,
                                  kly_keyframe_interp((float)k * 0.5f, comp[i], KLY_INTERP_LINEAR, KLY_EASE_AUTO));
            }
        }
    kly_fcurve_insert(&kly_clip_channel(&c, "bone:pelvis.loc", 1)->curve, kly_keyframe_interp(0, 0.95f, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    kly_fcurve_insert(&kly_clip_channel(&c, "bone:pelvis.loc", 1)->curve, kly_keyframe_interp(1, 1.14f, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    kly_clip_finish(&c);
    for (int match = 0; match < 2; ++match) {
        KlyClip r;
        KlyCharRetargetReport rep;
        KLY_REQUIRE(kly_char_retarget_clip(&c, &(KlyCharRetargetDesc){ .source = src, .target = dst, .no_direction_match = !match }, &r, &rep));
        KLY_EXPECT_EQ_INT(rep.bones_mapped, 3);
        KLY_EXPECT_EQ_INT(rep.channels_resampled, 0);
        KlyRig *rs = kly_rig_create(&(KlyRigDesc){ src, NULL, 0 }), *rt = kly_rig_create(&(KlyRigDesc){ dst, NULL, 0 });
        KlyClipBinding *bs = kly_clip_bind(&c, rs, &(KlyBindDesc){ -1, 0 }), *bt = kly_clip_bind(&r, rt, &(KlyBindDesc){ -1, 0 });
        KLY_EXPECT_EQ_INT(kly_clip_binding_unresolved(bt), 0);
        KlyPose ps, pt;
        kly_pose_init(&ps, rs);
        kly_pose_init(&pt, rt);
        uint32_t cs[32] = { 0 }, ct[32] = { 0 };
        KlyMat4 ms[3], mt[3];
        for (int i = 0; i <= 4; ++i) {
            float t = 0.25f * (float)i;
            kly_pose_reset(&ps, rs);
            kly_pose_reset(&pt, rt);
            kly_clip_sample(bs, t, &ps, cs);
            kly_clip_sample(bt, t, &pt, ct);
            kly_pose_model(src, &ps, ms);
            kly_pose_model(dst, &pt, mt);
            for (uint32_t b = 1; b < 3 && !match; ++b) {
                /* rotations relative to each rest agree */
                KlyQuat ds = kly_quat_mul(kly_quat_from_mat4(ms[b]), kly_quat_conj(kly_quat_from_mat4(kly_skeleton_bone(src, b)->rest_model)));
                KlyQuat dt = kly_quat_from_mat4(mt[b]); /* target rests are identity */
                KLY_EXPECT(fabsf(kly_quat_dot(kly_quat_norm(ds), kly_quat_norm(dt))) > 0.9999f);
            }
            if (match) {
                /* the upper arm points where the source's does (its child gives the direction) */
                KlyVec3 a0 = { ms[1].m[12], ms[1].m[13], ms[1].m[14] }, a1 = { ms[2].m[12], ms[2].m[13], ms[2].m[14] };
                KlyVec3 b0 = { mt[1].m[12], mt[1].m[13], mt[1].m[14] }, b1 = { mt[2].m[12], mt[2].m[13], mt[2].m[14] };
                KLY_EXPECT(kly_v3_dot(kly_v3_norm(kly_v3_sub(a1, a0)), kly_v3_norm(kly_v3_sub(b1, b0))) > 0.9999f);
            }
            /* hips lift scaled by the hip-height ratio */
            float lift_s = ms[0].m[13] - 0.95f, lift_t = mt[0].m[13] - 1.0f;
            KLY_EXPECT_NEAR(lift_t, lift_s * (1.0f / 0.95f), 1e-4);
        }
        kly_pose_free(&ps);
        kly_pose_free(&pt);
        kly_clip_binding_destroy(bs);
        kly_clip_binding_destroy(bt);
        kly_rig_destroy(rs);
        kly_rig_destroy(rt);
        kly_clip_free(&r);
    }
    kly_clip_free(&c);
    kly_skeleton_destroy(src);
    kly_skeleton_destroy(dst);
}

/* ---- the greeter's wave on a character ---- */

typedef struct Stage {
    KlyEcs *ecs;
    KlyAnimLibrary *lib;
    KlyAnim *anim;
    KlyEntity e;
} Stage;

static void stage_free(Stage *s) {
    kly_anim_destroy(s->anim);
    kly_ecs_destroy(s->ecs);
    kly_anim_library_destroy(s->lib);
}

static uint64_t import_greeter(KlyAnimLibrary *lib) {
    char dir[512], p[700];
    snprintf(dir, sizeof dir, "%s/char_greeter", kly_test_tmpdir());
    kly_fs_remove_tree(dir);
    snprintf(p, sizeof p, "%s/assets", dir);
    kly_fs_mkdirs(p);
    KlyStrBuf sb = { 0 };
    greeter_gltf(&sb);
    snprintf(p, sizeof p, "%s/assets/greeter.gltf", dir);
    kly_fs_write(p, sb.data, sb.len);
    kly_sb_free(&sb);
    KlyAssetDb *db = kly_assets_open(&(KlyAssetDbDesc){ .project_dir = dir });
    kly_assets_cook(db);
    kly_assets_update(db);
    uint64_t guid = kly_assets_find(db, "greeter.gltf");
    KlyMappedFile f;
    KlyModelView v;
    bool ok = guid && kly_assets_map(db, guid, &f) && kly_cooked_model_view(f.data, f.size, &v);
    if (ok) {
        kly_anim_library_import_model(lib, &v, guid);
        kly_cooked_unmap(&f);
    }
    kly_assets_close(db);
    return ok ? guid : 0;
}

KLY_TEST(character_anim_plays_the_greeter_wave) {
    Stage st = { 0 };
    st.ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    st.lib = kly_anim_library_create();
    uint64_t greeter = import_greeter(st.lib);
    KLY_REQUIRE(greeter != 0);
    const KlyClip *wave = kly_anim_library_clip(st.lib, kly_anim_model_clip_id(greeter, 0));
    KLY_REQUIRE(wave != NULL);
    /* the greeter's arm points along +X like the character's left arm */
    static const char *const pairs[][2] = { { "Shoulder", "LeftArm" }, { "Forearm", "LeftForeArm" } };
    const KlySkeleton *gs = kly_anim_library_skeleton(st.lib, kly_anim_model_skeleton_id(greeter));
    KlyCharacter c;
    gallery_character(0, &c);
    KlyCharBaker *bk = bake(&c);
    const KlyCharBake *b = kly_char_baker_result(bk);
    KlySkeleton *cs = kly_char_bake_skeleton(b);
    KlyClip r;
    KlyCharRetargetReport rep;
    KLY_REQUIRE(kly_char_retarget_clip(wave, &(KlyCharRetargetDesc){ .source = gs, .target = cs, .pairs = pairs, .pair_count = 2,
                                                                      .guid = 0x3a7e },
                                       &r, &rep));
    KLY_EXPECT_EQ_INT(rep.bones_mapped, 2);
    KLY_EXPECT_EQ_INT(rep.morphs_mapped, 1);
    KLY_EXPECT(kly_clip_find_channel(&r, "morph:mouthSmileLeft", 0) >= 0 && kly_clip_find_channel(&r, "morph:mouthSmileRight", 0) >= 0);
    kly_anim_library_add_clip(st.lib, &r);
    kly_clip_free(&r);
    kly_anim_library_add_skeleton(st.lib, 0xc5, cs);
    kly_anim_library_add_mesh(st.lib, 0xc6, kly_char_bake_anim_mesh(b, "character", 0xc6));
    st.anim = kly_anim_create(&(KlyAnimDesc){ .ecs = st.ecs, .library = st.lib });
    st.e = kly_entity_new(st.ecs);
    kly_set(st.ecs, st.e, KlyTransform, { { 0, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } });
    kly_set(st.ecs, st.e, KlyAnimRig, { 0xc5, 0 });
    KlyAnimPlayer *pl = kly_ensure(st.ecs, st.e, KlyAnimPlayer);
    pl->clip = 0x3a7e, pl->speed = 1, pl->playing = true, pl->loop = true;
    kly_set(st.ecs, st.e, KlySkinnedMesh, { 0xc6, 0, false });
    const KlyAnimMesh *mesh = kly_anim_library_mesh(st.lib, 0xc6);
    int32_t hand = kly_skeleton_find(cs, "LeftHand");
    float rest_y = kly_skeleton_bone(cs, (uint32_t)hand)->rest_model.m[13];
    /* tip of the left middle finger (highest-weighted vertices of the hand) */
    uint32_t nv = kly_anim_mesh_geometry(mesh).vertex_count;
    KlyVec3 *out = kly_alloc(sizeof(KlyVec3) * nv);
    float peak_hand = -1, peak_mesh = -1, smile = 0;
    for (int tick = 1; tick <= 120; ++tick) {
        kly_ecs_progress(st.ecs, 1.0f / 60.0f);
        if (tick % 15) continue;
        kly_anim_present(st.anim, 1.0f);
        uint32_t n;
        const KlyMat4 *models = kly_anim_present_models(st.anim, st.e, &n);
        KLY_REQUIRE(models && n == kly_skeleton_bone_count(cs)); /* the standard joints and the hair's guides */
        peak_hand = fmaxf(peak_hand, models[hand].m[13]);
        const KlyMat4 *pal = kly_anim_palette_of(st.anim, st.e, &n);
        const float *w = kly_anim_morphs_of(st.anim, st.e, &n);
        KLY_REQUIRE(pal && w);
        int32_t sm = kly_anim_mesh_find_morph(mesh, "mouthSmileLeft");
        smile = fmaxf(smile, w[sm]);
        kly_anim_deform(mesh, w, pal, KLY_SKINNING_LINEAR, &(KlyDeformOut){ out, NULL, NULL });
        float top = -1;
        for (uint32_t v = 0; v < nv; ++v) top = fmaxf(top, out[v].y);
        peak_mesh = fmaxf(peak_mesh, top);
    }
    /* the wave lifts the hand above the shoulder line, the smile shows */
    float shoulder_y = kly_skeleton_bone(cs, (uint32_t)kly_skeleton_find(cs, "LeftArm"))->rest_model.m[13];
    fprintf(stderr, "    note: hand rest %.2f m, peak %.2f m (shoulder %.2f m), smile %.2f\n", (double)rest_y, (double)peak_hand,
            (double)shoulder_y, (double)smile);
    KLY_EXPECT(peak_hand > shoulder_y + 0.15f);
    KLY_EXPECT(smile > 0.99f);
    KLY_EXPECT(peak_mesh > b->bounds.max.y - 0.01f);
    kly_free(out);
    stage_free(&st);
    kly_char_baker_destroy(bk);
    kly_char_fini(&c);
}

/* A `morph:jawOpen` channel opens the jaw: the chin moves down. */
KLY_TEST(character_anim_expression_channels) {
    KlyCharacter c;
    kly_char_init(&c);
    c.hair.style = KLY_CHAR_HAIR_BALD;
    KlyCharBaker *bk = bake(&c);
    const KlyCharBake *b = kly_char_baker_result(bk);
    KlyAnimMesh *m = kly_char_bake_anim_mesh(b, "c", 1);
    KlySkeleton *s = kly_char_bake_skeleton(b);
    KlyClip clip;
    kly_clip_init(&clip, "talk");
    kly_fcurve_insert(&kly_clip_channel(&clip, "morph:jawOpen", 0)->curve, kly_keyframe_interp(0, 0, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    kly_fcurve_insert(&kly_clip_channel(&clip, "morph:jawOpen", 0)->curve, kly_keyframe_interp(1, 1, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    static const char *names[KLY_ANIM_MAX_MORPHS];
    uint32_t mc = kly_anim_mesh_morph_count(m);
    for (uint32_t i = 0; i < mc; ++i) names[i] = kly_anim_mesh_morph(m, i)->name;
    KlyRig *rig = kly_rig_create(&(KlyRigDesc){ s, names, mc });
    KlyClipBinding *bd = kly_clip_bind(&clip, rig, &(KlyBindDesc){ -1, 0 });
    KLY_EXPECT_EQ_INT(kly_clip_binding_unresolved(bd), 0);
    KlyPose p;
    kly_pose_init(&p, rig);
    uint32_t cur[4] = { 0 };
    kly_clip_sample(bd, 1.0f, &p, cur);
    int32_t jaw = kly_rig_find_morph(rig, "jawOpen");
    KLY_EXPECT_NEAR(p.morphs[jaw], 1.0, 1e-6);
    uint32_t nv = b->vertex_count;
    KlyVec3 *out = kly_alloc(sizeof(KlyVec3) * nv);
    kly_anim_deform(m, p.morphs, NULL, KLY_SKINNING_LINEAR, &(KlyDeformOut){ out, NULL, NULL });
    float moved = 0;
    for (uint32_t v = 0; v < nv; ++v) moved = fmaxf(moved, b->positions[v].y - out[v].y);
    KLY_EXPECT(moved > 0.01f);
    kly_free(out);
    kly_pose_free(&p);
    kly_clip_binding_destroy(bd);
    kly_rig_destroy(rig);
    kly_clip_free(&clip);
    kly_skeleton_destroy(s);
    kly_anim_mesh_destroy(m);
    kly_char_baker_destroy(bk);
    kly_char_fini(&c);
}

/* ---- facing: characters face -Z like cameras and controllers ---- */

static void key_quat(KlyClip *c, const char *path, float t, KlyQuat q) {
    float v[4] = { q.x, q.y, q.z, q.w };
    for (uint32_t i = 0; i < 4; ++i)
        kly_fcurve_insert(&kly_clip_channel(c, path, i)->curve, kly_keyframe_interp(t, v[i], KLY_INTERP_LINEAR, KLY_EASE_AUTO));
}

static KlyVec3 joint_at(const KlySkeleton *s, const KlyMat4 *m, const char *name) {
    return kly_mat4_mul_point(m[kly_skeleton_find(s, name)], kly_v3(0, 0, 0));
}

/* A clip of a +Z-facing (glTF) source: the hips walk forward, the spine
 * leans forward, the left arm swings forward. On the character (which faces
 * -Z) each of those goes along -Z, the left arm stays at -X, and root
 * motion taken from the hips moves the entity along its forward (-Z). A
 * character's own clip retargeted onto a character is unchanged. */
KLY_TEST(character_anim_retarget_keeps_the_facing) {
    KlyBoneDesc sb[5] = {
        { "mixamorig:Hips", -1, { { 0, 1.0f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "mixamorig:Spine", 0, { { 0, 0.2f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "mixamorig:Head", 1, { { 0, 0.5f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "mixamorig:LeftArm", 1, { { 0.2f, 0.3f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "mixamorig:LeftForeArm", 3, { { 0.3f, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
    };
    KlySkeleton *src = kly_skeleton_create(sb, 5);
    KlyCharacter c;
    gallery_character(0, &c);
    KlyCharBaker *bk = bake(&c);
    KlySkeleton *cs = kly_char_bake_skeleton(kly_char_baker_result(bk));
    KLY_REQUIRE(cs != NULL);
    KlyClip clip;
    kly_clip_init(&clip, "walk");
    clip.guid = 0xfacc;
    for (int k = 0; k <= 1; ++k) {
        float t = (float)k;
        kly_fcurve_insert(&kly_clip_channel(&clip, "bone:mixamorig:Hips.loc", 1)->curve,
                          kly_keyframe_interp(t, 1.0f, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
        kly_fcurve_insert(&kly_clip_channel(&clip, "bone:mixamorig:Hips.loc", 2)->curve,
                          kly_keyframe_interp(t, t, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
        key_quat(&clip, "bone:mixamorig:Spine.rot", t, kly_quat_axis_angle(kly_v3(1, 0, 0), 0.5f * t)); /* +Y towards +Z */
        key_quat(&clip, "bone:mixamorig:LeftArm.rot", t, kly_quat_axis_angle(kly_v3(0, 1, 0), -1.2f * t)); /* +X towards +Z */
    }
    kly_clip_finish(&clip);
    KlyClip r;
    KLY_REQUIRE(kly_char_retarget_clip(&clip, &(KlyCharRetargetDesc){ .source = src, .target = cs }, &r, NULL));
    KlyRig *rig = kly_rig_create(&(KlyRigDesc){ cs, NULL, 0 });
    int32_t hips = kly_skeleton_find(cs, "Hips");
    KlyClipBinding *bd = kly_clip_bind(&r, rig, &(KlyBindDesc){ -1, 0 });
    KlyPose p;
    kly_pose_init(&p, rig);
    uint32_t nb = kly_skeleton_bone_count(cs);
    KlyMat4 *m0 = kly_alloc(sizeof(KlyMat4) * nb), *m1 = kly_alloc(sizeof(KlyMat4) * nb);
    kly_pose_reset(&p, rig);
    kly_clip_sample(bd, 0, &p, NULL);
    kly_pose_model(cs, &p, m0);
    kly_pose_reset(&p, rig);
    kly_clip_sample(bd, 1, &p, NULL);
    kly_pose_model(cs, &p, m1);
    KlyVec3 h0 = joint_at(cs, m0, "Hips"), h1 = joint_at(cs, m1, "Hips");
    KLY_EXPECT(h1.z - h0.z < -0.5f && fabsf(h1.x - h0.x) < 1e-3f);
    KlyVec3 lean0 = kly_v3_sub(joint_at(cs, m0, "Neck"), joint_at(cs, m0, "Spine1"));
    KlyVec3 lean1 = kly_v3_sub(joint_at(cs, m1, "Neck"), joint_at(cs, m1, "Spine1"));
    KLY_EXPECT(lean1.z < lean0.z - 0.05f);
    KlyVec3 arm = joint_at(cs, m1, "LeftArm"), hand = joint_at(cs, m1, "LeftHand");
    KLY_EXPECT(arm.x < -0.1f);
    KLY_EXPECT(hand.z < arm.z - 0.2f);
    /* root motion from the hips: forward is -Z of the entity */
    KlyClipBinding *rm = kly_clip_bind(&r, rig, &(KlyBindDesc){ hips, KLY_ROOT_MOTION_XZ });
    KlyTransform d = kly_clip_root_motion(rm, 0, 1, 0);
    KLY_EXPECT(d.pos.z < -0.5f && fabsf(d.pos.x) < 1e-3f);
    kly_clip_binding_destroy(rm);
    kly_clip_binding_destroy(bd);

    /* character to character: the clip stays as it was, Root's turn too */
    KlyClip own, back;
    kly_clip_init(&own, "own");
    own.guid = 0x0e;
    for (int k = 0; k <= 1; ++k) {
        key_quat(&own, "bone:Root.rot", (float)k, kly_char_facing());
        key_quat(&own, "bone:Spine1.rot", (float)k, kly_quat_axis_angle(kly_v3_norm(kly_v3(1, 0.2f, 0)), 0.3f * (float)k));
    }
    kly_clip_finish(&own);
    KLY_REQUIRE(kly_char_retarget_clip(&own, &(KlyCharRetargetDesc){ .source = cs, .target = cs }, &back, NULL));
    KlyClipBinding *b0 = kly_clip_bind(&own, rig, &(KlyBindDesc){ -1, 0 }), *b1 = kly_clip_bind(&back, rig, &(KlyBindDesc){ -1, 0 });
    KlyPose q;
    kly_pose_init(&q, rig);
    for (int i = 0; i <= 2; ++i) {
        kly_pose_reset(&p, rig);
        kly_pose_reset(&q, rig);
        kly_clip_sample(b0, 0.5f * (float)i, &p, NULL);
        kly_clip_sample(b1, 0.5f * (float)i, &q, NULL);
        for (uint32_t j = 0; j < nb; ++j)
            KLY_EXPECT(fabsf(kly_quat_dot(kly_quat_norm(p.local[j].rot), kly_quat_norm(q.local[j].rot))) > 0.9999f);
    }
    kly_pose_free(&q);
    kly_clip_binding_destroy(b0);
    kly_clip_binding_destroy(b1);
    kly_clip_free(&own);
    kly_clip_free(&back);

    kly_free(m0);
    kly_free(m1);
    kly_pose_free(&p);
    kly_rig_destroy(rig);
    kly_clip_free(&r);
    kly_clip_free(&clip);
    kly_skeleton_destroy(cs);
    kly_skeleton_destroy(src);
    kly_char_baker_destroy(bk);
    kly_char_fini(&c);
}

/* ---- rest orientations ---- */

/* Samples clip c (bound to skeleton s) at t into model matrices. */
static void sample_models(const KlyClip *c, const KlySkeleton *s, float t, KlyMat4 *out) {
    KlyRig *rig = kly_rig_create(&(KlyRigDesc){ s, NULL, 0 });
    KlyClipBinding *bd = kly_clip_bind(c, rig, &(KlyBindDesc){ -1, 0 });
    KlyPose p;
    kly_pose_init(&p, rig);
    kly_clip_sample(bd, t, &p, NULL);
    kly_pose_model(s, &p, out);
    kly_pose_free(&p);
    kly_clip_binding_destroy(bd);
    kly_rig_destroy(rig);
}

static KlyVec3 col(KlyMat4 m, int c) { return kly_v3(m.m[c * 4], m.m[c * 4 + 1], m.m[c * 4 + 2]); }
static KlyVec3 p_of(KlyMat4 m) { return kly_v3(m.m[12], m.m[13], m.m[14]); }

/* Bone-aligned rests: +Y along every bone, mirrored rolls left and right,
 * the same joints and the same skinned mesh at rest, a twist about the
 * forearm's own +Y leaves the wrist in place, and the creator's (identity
 * rest) poses retargeted onto it put every joint where they do. */
KLY_TEST(character_anim_bone_aligned_rest) {
    KlyCharacter c;
    gallery_character(2, &c);
    KlyCharBaker *bk = bake(&c);
    const KlyCharBake *b = kly_char_baker_result(bk);
    KlySkeleton *si = kly_char_bake_skeleton(b), *sa = kly_char_bake_skeleton_ex(b, KLY_CHAR_REST_BONE_ALIGNED);
    KLY_REQUIRE(si && sa);
    uint32_t nb = kly_skeleton_bone_count(sa);
    for (uint32_t j = 0; j < nb; ++j) {
        const KlyBone *bi = kly_skeleton_bone(si, j), *ba = kly_skeleton_bone(sa, j);
        KLY_EXPECT(kly_v3_near(p_of(bi->rest_model), p_of(ba->rest_model), 1e-5f));
        /* the tail is the same point */
        KLY_EXPECT(kly_v3_near(kly_mat4_mul_point(bi->rest_model, bi->tail), kly_mat4_mul_point(ba->rest_model, ba->tail), 1e-5f));
        const char *n = ba->name;
        if (ba->parent < 0 || !strcmp(n, "LeftHand") || !strcmp(n, "RightHand") || !strcmp(n, "Head")) continue;
        /* +Y runs along the bone towards its tail */
        KlyVec3 along = kly_v3_sub(kly_mat4_mul_point(ba->rest_model, ba->tail), p_of(ba->rest_model));
        KLY_EXPECT(kly_v3_dot(kly_v3_norm(col(ba->rest_model, 1)), kly_v3_norm(along)) > 0.9999f);
    }
    /* mirrored rolls: the same local bend moves both arms mirror-wise */
    KlyVec3 xl = col(kly_skeleton_bone(sa, (uint32_t)kly_skeleton_find(sa, "LeftForeArm"))->rest_model, 0);
    KlyVec3 xr = col(kly_skeleton_bone(sa, (uint32_t)kly_skeleton_find(sa, "RightForeArm"))->rest_model, 0);
    KLY_EXPECT(kly_v3_near(xr, kly_v3(xl.x, -xl.y, -xl.z), 1e-4f));
    /* the same skinned mesh at rest */
    KlyAnimMesh *mi = kly_char_bake_anim_mesh(b, "i", 1), *ma = kly_char_bake_anim_mesh_ex(b, "a", 2, KLY_CHAR_REST_BONE_ALIGNED);
    uint32_t jb[KLY_CHAR_JOINT_MAX], nv = b->vertex_count;
    KlyMat4 *rest = kly_alloc(sizeof(KlyMat4) * nb), *pal = kly_alloc(sizeof(KlyMat4) * nb);
    KlyVec3 *vi = kly_alloc(sizeof(KlyVec3) * nv), *va = kly_alloc(sizeof(KlyVec3) * nv);
    for (int k = 0; k < 2; ++k) {
        const KlySkeleton *s = k ? sa : si;
        KlyAnimMesh *m = k ? ma : mi;
        for (uint32_t j = 0; j < nb; ++j) rest[j] = kly_skeleton_bone(s, j)->rest_model;
        KLY_EXPECT_EQ_INT(kly_anim_mesh_bind_joints(m, s, jb), 0);
        kly_anim_palette(m, jb, rest, NULL, kly_mat4_identity(), pal);
        kly_anim_deform(m, NULL, pal, KLY_SKINNING_LINEAR, &(KlyDeformOut){ k ? va : vi, NULL, NULL });
    }
    float worst = 0;
    for (uint32_t v = 0; v < nv; ++v) worst = fmaxf(worst, kly_v3_dist(vi[v], va[v]));
    KLY_EXPECT(worst < 1e-5f);
    /* a twist about the forearm's own +Y keeps the wrist (identity rests: it swings) */
    for (int k = 0; k < 2; ++k) {
        const KlySkeleton *s = k ? sa : si;
        int32_t fa = kly_skeleton_find(s, "LeftForeArm");
        KlyClip tw;
        kly_clip_init(&tw, "twist");
        key_quat(&tw, "bone:LeftForeArm.rot", 0,
                 kly_quat_mul(kly_skeleton_bone(s, (uint32_t)fa)->rest.rot, kly_quat_axis_angle(kly_v3(0, 1, 0), 1.0f)));
        kly_clip_finish(&tw);
        KlyMat4 *m = kly_alloc(sizeof(KlyMat4) * nb);
        sample_models(&tw, s, 0, m);
        KlyVec3 wrist = p_of(kly_skeleton_bone(s, (uint32_t)kly_skeleton_find(s, "LeftHand"))->rest_model);
        float moved = kly_v3_dist(joint_at(s, m, "LeftHand"), wrist);
        if (k) KLY_EXPECT(moved < 1e-4f);
        else KLY_EXPECT(moved > 0.01f);
        kly_free(m);
        kly_clip_free(&tw);
    }
    /* the creator's poses, converted: every joint where the identity rig puts it */
    for (int pose = 0; pose < KLY_CHAR_POSE_COUNT; ++pose) {
        KlyClip pc, r;
        kly_char_pose_clip((KlyCharPose)pose, &pc);
        KlyCharRetargetReport rep;
        KLY_REQUIRE(kly_char_retarget_clip(&pc, &(KlyCharRetargetDesc){ .source = si, .target = sa }, &r, &rep));
        KLY_EXPECT_EQ_INT(rep.bones_dropped, 0);
        KlyMat4 *m0 = kly_alloc(sizeof(KlyMat4) * nb), *m1 = kly_alloc(sizeof(KlyMat4) * nb);
        float err = 0;
        for (int i = 0; i <= 4; ++i) {
            float t = pc.start + (pc.end - pc.start) * 0.25f * (float)i;
            sample_models(&pc, si, t, m0);
            sample_models(&r, sa, t, m1);
            for (uint32_t j = 0; j < nb; ++j) err = fmaxf(err, kly_v3_dist(p_of(m0[j]), p_of(m1[j])));
        }
        KLY_EXPECT(err < 1e-4f);
        kly_free(m0);
        kly_free(m1);
        kly_clip_free(&pc);
        kly_clip_free(&r);
    }
    kly_free(rest);
    kly_free(pal);
    kly_free(vi);
    kly_free(va);
    kly_anim_mesh_destroy(mi);
    kly_anim_mesh_destroy(ma);
    kly_skeleton_destroy(si);
    kly_skeleton_destroy(sa);
    kly_char_baker_destroy(bk);
    kly_char_fini(&c);
}

/* Clips play on either rest with no conversion step: the creator's poses
 * (KLY_CLIP_IDENTITY_REST) bind to a bone-aligned rig and put every joint
 * where the identity rig does, root motion included; a clip retargeted
 * onto one body's aligned skeleton plays the same on another body's
 * identity and aligned skeletons; the flag survives the text format. */
static float joints_apart(const KlyClip *a, const KlySkeleton *sa, const KlyClip *b, const KlySkeleton *sb, float t0, float t1) {
    uint32_t nb = kly_skeleton_bone_count(sa);
    KlyMat4 *m0 = kly_alloc(sizeof(KlyMat4) * nb), *m1 = kly_alloc(sizeof(KlyMat4) * nb);
    float err = 0;
    for (int i = 0; i <= 8; ++i) {
        float t = t0 + (t1 - t0) * 0.125f * (float)i;
        sample_models(a, sa, t, m0);
        sample_models(b, sb, t, m1);
        for (uint32_t j = 0; j < nb; ++j) {
            float e = kly_v3_dist(p_of(m0[j]), p_of(m1[j]));
            if (e > err && e > 1e-4f) fprintf(stderr, "    %s off by %.4f m at %.2f\n", kly_skeleton_bone(sa, j)->name, (double)e, (double)t);
            err = fmaxf(err, e);
        }
    }
    kly_free(m0);
    kly_free(m1);
    return err;
}

KLY_TEST(character_anim_clips_play_on_either_rest) {
    KlyCharacter c, c2;
    gallery_character(2, &c);
    gallery_character(1, &c2);
    KlyCharBaker *bk = bake(&c), *bk2 = bake(&c2);
    const KlyCharBake *b = kly_char_baker_result(bk), *b2 = kly_char_baker_result(bk2);
    KlySkeleton *si = kly_char_bake_skeleton(b), *sa = kly_char_bake_skeleton_ex(b, KLY_CHAR_REST_BONE_ALIGNED);
    KlySkeleton *si2 = kly_char_bake_skeleton(b2), *sa2 = kly_char_bake_skeleton_ex(b2, KLY_CHAR_REST_BONE_ALIGNED);
    float worst_pose = 0;
    for (int pose = 0; pose < KLY_CHAR_POSE_COUNT; ++pose) {
        KlyClip pc;
        kly_char_pose_clip((KlyCharPose)pose, &pc);
        KLY_EXPECT(pc.flags & KLY_CLIP_IDENTITY_REST);
        worst_pose = fmaxf(worst_pose, joints_apart(&pc, si, &pc, sa, pc.start, pc.end));
        kly_clip_free(&pc);
    }
    KLY_EXPECT(worst_pose < 1e-4f);
    /* a walk-ish clip with hips motion, retargeted onto body 1's aligned rig */
    KlyClip walk;
    kly_clip_init(&walk, "walk");
    walk.guid = 0x3a1c;
    walk.fps = 30;
    for (int k = 0; k <= 8; ++k) {
        float t = 0.125f * (float)k, a = 0.5f * sinf(6.2831853f * t);
        key_quat(&walk, "bone:LeftUpLeg.rot", t, kly_quat_axis_angle(kly_v3(1, 0, 0), a));
        key_quat(&walk, "bone:RightUpLeg.rot", t, kly_quat_axis_angle(kly_v3(1, 0, 0), -a));
        key_quat(&walk, "bone:LeftLeg.rot", t, kly_quat_axis_angle(kly_v3(1, 0, 0), 0.4f + 0.3f * a));
        key_quat(&walk, "bone:Spine1.rot", t, kly_quat_axis_angle(kly_v3_norm(kly_v3(0.2f, 1, 0.1f)), 0.2f * a));
        key_quat(&walk, "bone:LeftArm.rot", t, kly_quat_axis_angle(kly_v3(0, 0, 1), -0.9f + 0.2f * a));
        float hip[3] = { 0.02f * a, 0.0f, 0.6f * t };
        for (uint32_t i = 0; i < 3; ++i)
            kly_fcurve_insert(&kly_clip_channel(&walk, "bone:Hips.loc", i)->curve,
                              kly_keyframe_interp(t, (&kly_skeleton_bone(si, (uint32_t)kly_skeleton_find(si, "Hips"))->rest.pos.x)[i] + hip[i],
                                                  KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    }
    kly_clip_finish(&walk);
    walk.flags |= KLY_CLIP_IDENTITY_REST; /* keyed in the character's own axes, whatever the rig's rests */
    KlyClip on_a, on_i;
    KLY_REQUIRE(kly_char_retarget_clip(&walk, &(KlyCharRetargetDesc){ .source = si, .target = sa }, &on_a, NULL));
    KLY_REQUIRE(kly_char_retarget_clip(&walk, &(KlyCharRetargetDesc){ .source = si, .target = si, .foot_ik = true }, &on_i, NULL));
    KLY_EXPECT((on_a.flags & KLY_CLIP_IDENTITY_REST) && (on_i.flags & KLY_CLIP_IDENTITY_REST));
    float same_body = joints_apart(&walk, si, &on_a, sa, 0, 1);
    float other_rest = joints_apart(&on_a, si2, &on_a, sa2, 0, 1);
    float sampled = joints_apart(&on_i, si2, &on_i, sa2, 0, 1);
    /* retargeting an identity-rest clip from an aligned source rig */
    KlyClip from_a;
    KLY_REQUIRE(kly_char_retarget_clip(&walk, &(KlyCharRetargetDesc){ .source = sa, .target = si2 }, &from_a, NULL));
    KlyClip ref;
    KLY_REQUIRE(kly_char_retarget_clip(&walk, &(KlyCharRetargetDesc){ .source = si, .target = si2 }, &ref, NULL));
    float from_aligned = joints_apart(&from_a, si2, &ref, si2, 0, 1);
    fprintf(stderr, "    note: identity-rest clips on aligned rigs: poses %.2g m, same body %.2g, other body %.2g, sampled %.2g, "
                    "from an aligned source %.2g\n",
            (double)worst_pose, (double)same_body, (double)other_rest, (double)sampled, (double)from_aligned);
    KLY_EXPECT(same_body < 1e-4f);
    KLY_EXPECT(other_rest < 1e-4f);
    KLY_EXPECT(sampled < 1e-4f);
    KLY_EXPECT(from_aligned < 1e-4f);
    /* root motion: the same on both rests */
    for (int k = 0; k < 2; ++k) {
        const KlySkeleton *s = k ? sa2 : si2;
        KlyRig *rig = kly_rig_create(&(KlyRigDesc){ s, NULL, 0 });
        KlyClipBinding *bd = kly_clip_bind(&on_a, rig, &(KlyBindDesc){ kly_skeleton_find(s, "Hips"), KLY_ROOT_MOTION_XZ | KLY_ROOT_MOTION_YAW });
        KlyTransform rm = kly_clip_root_motion(bd, 0.1f, 0.7f, 0);
        static KlyTransform first;
        if (!k) first = rm;
        else {
            KLY_EXPECT(kly_v3_near(rm.pos, first.pos, 1e-5f));
            KLY_EXPECT(fabsf(kly_quat_dot(rm.rot, first.rot)) > 1.0f - 1e-6f);
            KLY_EXPECT(kly_v3_len(first.pos) > 0.2f);
        }
        kly_clip_binding_destroy(bd);
        kly_rig_destroy(rig);
    }
    /* the text format keeps the flag */
    KlyStrBuf sb = { 0 };
    kly_clip_to_text(&on_a, &sb);
    KlyClip back;
    KLY_REQUIRE(kly_clip_from_text((KlyStr){ sb.data, sb.len }, &back, NULL));
    KLY_EXPECT(back.flags & KLY_CLIP_IDENTITY_REST);
    kly_sb_free(&sb);
    kly_clip_free(&back);
    kly_clip_free(&walk);
    kly_clip_free(&on_a);
    kly_clip_free(&on_i);
    kly_clip_free(&from_a);
    kly_clip_free(&ref);
    kly_skeleton_destroy(si);
    kly_skeleton_destroy(sa);
    kly_skeleton_destroy(si2);
    kly_skeleton_destroy(sa2);
    kly_char_baker_destroy(bk);
    kly_char_baker_destroy(bk2);
    kly_char_fini(&c);
    kly_char_fini(&c2);
}

/* ---- retargeting: folding, finger curl, legs ---- */

static KlyQuat model_rot(const KlyMat4 *m, const KlySkeleton *s, const char *name) {
    return kly_quat_norm(kly_quat_from_mat4(m[kly_skeleton_find(s, name)]));
}

/* An unmapped animated bone between Spine2 and Neck ("UpperBack") folds
 * into Spine2: the head and neck keep the source's orientation and the
 * neck lands where the source puts it. */
KLY_TEST(character_anim_retarget_folds_unmapped_bones) {
    KlyBoneDesc sb[6] = {
        { "Hips", -1, { { 0, 1.0f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "Spine", 0, { { 0, 0.1f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "Spine2", 1, { { 0, 0.15f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "UpperBack", 2, { { 0, 0.1f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "Neck", 3, { { 0, 0.1f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "Head", 4, { { 0, 0.1f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
    };
    KlyBoneDesc tb[5] = {
        { "Hips", -1, { { 0, 1.0f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "Spine", 0, { { 0, 0.1f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "Spine2", 1, { { 0, 0.15f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "Neck", 2, { { 0, 0.2f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "Head", 3, { { 0, 0.1f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
    };
    KlySkeleton *src = kly_skeleton_create(sb, 6), *dst = kly_skeleton_create(tb, 5);
    KlyClip c;
    kly_clip_init(&c, "bend");
    c.guid = 0xf01d;
    c.fps = 30;
    for (int k = 0; k <= 2; ++k) {
        float t = 0.5f * (float)k;
        key_quat(&c, "bone:Spine.rot", t, kly_quat_axis_angle(kly_v3(1, 0, 0), 0.2f * (float)k));
        key_quat(&c, "bone:UpperBack.rot", t, kly_quat_axis_angle(kly_v3_norm(kly_v3(1, 0, 0.5f)), 0.35f * (float)k));
        key_quat(&c, "bone:Neck.rot", t, kly_quat_axis_angle(kly_v3(0, 1, 0), -0.3f * (float)k));
    }
    kly_clip_finish(&c);
    KlyClip r, r2;
    KlyCharRetargetReport rep;
    KLY_REQUIRE(kly_char_retarget_clip(&c, &(KlyCharRetargetDesc){ .source = src, .target = dst }, &r, &rep));
    KLY_EXPECT_EQ_INT(rep.bones_folded, 1);
    KLY_EXPECT_EQ_INT(rep.bones_dropped, 1);
    KlyMat4 ms[6], mt[5];
    float worst = 0;
    for (int i = 0; i <= 4; ++i) {
        float t = 0.25f * (float)i;
        sample_models(&c, src, t, ms);
        sample_models(&r, dst, t, mt);
        KLY_EXPECT(fabsf(kly_quat_dot(model_rot(ms, src, "Head"), model_rot(mt, dst, "Head"))) > 0.9999f);
        KLY_EXPECT(fabsf(kly_quat_dot(model_rot(ms, src, "Neck"), model_rot(mt, dst, "Neck"))) > 0.9999f);
        /* the neck exactly on the source's chord point (Spine turns so the
         * straight Spine2 reaches it) */
        float e = kly_v3_dist(joint_at(src, ms, "Neck"), joint_at(dst, mt, "Neck"));
        worst = fmaxf(worst, e);
        KLY_EXPECT(e < 2e-4f);
    }
    fprintf(stderr, "    note: folded chain: neck %.3f mm from the source's\n", (double)worst * 1e3);
    /* a longer spine: the correction shared by the parent and the mapped
     * bones above it, none turning far from the source */
    {
        KlyBoneDesc sb7[7] = { sb[0], sb[1], { "Spine1", 1, { { 0, 0.1f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
                               { "Spine2", 2, { { 0, 0.1f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
                               { "UpperBack", 3, { { 0, 0.1f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
                               { "Neck", 4, { { 0, 0.1f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
                               { "Head", 5, { { 0, 0.1f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 } };
        KlyBoneDesc tb6[6] = { tb[0], tb[1], { "Spine1", 1, { { 0, 0.1f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
                               { "Spine2", 2, { { 0, 0.1f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
                               { "Neck", 3, { { 0, 0.2f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
                               { "Head", 4, { { 0, 0.1f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 } };
        KlySkeleton *s7 = kly_skeleton_create(sb7, 7), *t6 = kly_skeleton_create(tb6, 6);
        KlyClip c7, r7;
        kly_clip_init(&c7, "bend7");
        c7.fps = 30;
        for (int k = 0; k <= 2; ++k) {
            float t = 0.5f * (float)k;
            key_quat(&c7, "bone:Spine1.rot", t, kly_quat_axis_angle(kly_v3(1, 0, 0), 0.1f * (float)k));
            key_quat(&c7, "bone:UpperBack.rot", t, kly_quat_axis_angle(kly_v3_norm(kly_v3(1, 0, 0.5f)), 0.5f * (float)k));
        }
        kly_clip_finish(&c7);
        KLY_REQUIRE(kly_char_retarget_clip(&c7, &(KlyCharRetargetDesc){ .source = s7, .target = t6 }, &r7, &rep));
        KlyMat4 m7[7], n6[6];
        float land = 0, dev = 0, head = 0;
        for (int i = 0; i <= 4; ++i) {
            float t = 0.25f * (float)i;
            sample_models(&c7, s7, t, m7);
            sample_models(&r7, t6, t, n6);
            land = fmaxf(land, kly_v3_dist(joint_at(s7, m7, "Neck"), joint_at(t6, n6, "Neck")));
            head = fmaxf(head, 1.0f - fabsf(kly_quat_dot(model_rot(m7, s7, "Head"), model_rot(n6, t6, "Head"))));
            static const char *const above[2] = { "Spine", "Spine1" };
            for (int k = 0; k < 2; ++k) {
                float dq = fabsf(kly_quat_dot(model_rot(m7, s7, above[k]), model_rot(n6, t6, above[k])));
                dev = fmaxf(dev, 2.0f * acosf(fminf(dq, 1.0f)));
            }
        }
        fprintf(stderr, "    note: folded longer spine: neck %.3f mm from the source's, the bones above turn at most %.2f deg from it\n",
                (double)land * 1e3, (double)dev * 57.29578);
        KLY_EXPECT(land < 2e-4f);
        KLY_EXPECT(head < 1e-4f);
        kly_clip_free(&r7);
        kly_clip_free(&c7);
        kly_skeleton_destroy(s7);
        kly_skeleton_destroy(t6);
    }
    /* deterministic */
    KLY_REQUIRE(kly_char_retarget_clip(&c, &(KlyCharRetargetDesc){ .source = src, .target = dst }, &r2, NULL));
    KLY_EXPECT(kly_clip_hash(&r) == kly_clip_hash(&r2));
    kly_clip_free(&r);
    kly_clip_free(&r2);
    kly_clip_free(&c);
    kly_skeleton_destroy(src);
    kly_skeleton_destroy(dst);
}

/* The sampled conversion gives what the exact key transform gives. */
KLY_TEST(character_anim_retarget_sampled_matches_exact) {
    KlyCharacter ch;
    gallery_character(0, &ch);
    KlyCharBaker *bk = bake(&ch);
    KlySkeleton *cs = kly_char_bake_skeleton(kly_char_baker_result(bk));
    KlyBoneDesc sb[4] = {
        { "mixamorig:Hips", -1, { { 0, 0.9f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "mixamorig:Spine", 0, { { 0, 0.2f, 0 }, kly_quat_axis_angle(kly_v3(0, 0, 1), 0.1f), { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "mixamorig:LeftArm", 1, { { 0.2f, 0.3f, 0 }, kly_quat_axis_angle(kly_v3(0, 0, 1), -1.5f), { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "mixamorig:LeftForeArm", 2, { { 0, 0.3f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
    };
    KlySkeleton *src = kly_skeleton_create(sb, 4);
    KlyClip c;
    kly_clip_init(&c, "c");
    c.fps = 30;
    for (int k = 0; k <= 2; ++k) {
        float t = 0.5f * (float)k;
        key_quat(&c, "bone:mixamorig:Spine.rot", t, kly_quat_mul(sb[1].rest.rot, kly_quat_axis_angle(kly_v3(1, 0, 0), 0.3f * (float)k)));
        key_quat(&c, "bone:mixamorig:LeftArm.rot", t, kly_quat_mul(sb[2].rest.rot, kly_quat_axis_angle(kly_v3(0, 0, 1), 0.4f * (float)k)));
        key_quat(&c, "bone:mixamorig:LeftForeArm.rot", t, kly_quat_axis_angle(kly_v3(1, 0, 0), 0.6f * (float)k));
        kly_fcurve_insert(&kly_clip_channel(&c, "bone:mixamorig:Hips.loc", 2)->curve,
                          kly_keyframe_interp(t, 0.4f * t, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    }
    kly_clip_finish(&c);
    KlyClip ex, sa;
    KLY_REQUIRE(kly_char_retarget_clip(&c, &(KlyCharRetargetDesc){ .source = src, .target = cs }, &ex, NULL));
    KLY_REQUIRE(kly_char_retarget_clip(&c, &(KlyCharRetargetDesc){ .source = src, .target = cs, .bake = true }, &sa, NULL));
    uint32_t nb = kly_skeleton_bone_count(cs);
    KlyMat4 *m0 = kly_alloc(sizeof(KlyMat4) * nb), *m1 = kly_alloc(sizeof(KlyMat4) * nb);
    float err = 0;
    for (int i = 0; i <= 6; ++i) {
        float t = (float)i / 6.0f;
        sample_models(&ex, cs, t, m0);
        sample_models(&sa, cs, t, m1);
        for (uint32_t j = 0; j < nb; ++j) err = fmaxf(err, kly_v3_dist(p_of(m0[j]), p_of(m1[j])));
    }
    fprintf(stderr, "    note: sampled vs exact: %.2f mm\n", (double)err * 1000.0);
    KLY_EXPECT(err < 2e-3f); /* linear keys at 30 fps vs the exact curve */
    kly_free(m0);
    kly_free(m1);
    kly_clip_free(&ex);
    kly_clip_free(&sa);
    kly_clip_free(&c);
    kly_skeleton_destroy(src);
    kly_skeleton_destroy(cs);
    kly_char_baker_destroy(bk);
    kly_char_fini(&ch);
}

/* A source with one bone per finger: the character's middle and distal
 * segments curl with it (the distal one at two thirds). */
KLY_TEST(character_anim_retarget_finger_curl) {
    KlyCharacter ch;
    gallery_character(0, &ch);
    KlyCharBaker *bk = bake(&ch);
    KlySkeleton *cs = kly_char_bake_skeleton(kly_char_baker_result(bk));
    /* the character's own index finger, as a one-bone source */
    const KlyBone *ci = kly_skeleton_bone(cs, (uint32_t)kly_skeleton_find(cs, "LeftHandIndex1"));
    KlyBoneDesc sb[3] = {
        { "Hips", -1, { { 0, 1, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "LeftHand", 0, { { 0.6f, 0.3f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "LeftHandIndex1", 1, { ci->rest.pos, { 0, 0, 0, 1 }, { 1, 1, 1 } }, ci->tail, 0, 0 },
    };
    KlySkeleton *src = kly_skeleton_create(sb, 3);
    KlyVec3 axis = kly_v3_norm(kly_v3_cross(kly_v3_norm(ci->tail), kly_v3(0, 0, 1))); /* a bend across the finger */
    KlyClip c;
    kly_clip_init(&c, "curl");
    c.fps = 30;
    for (int k = 0; k <= 1; ++k) key_quat(&c, "bone:LeftHandIndex1.rot", (float)k, kly_quat_axis_angle(axis, 0.9f * (float)k));
    kly_clip_finish(&c);
    KlyClip r;
    KlyCharRetargetReport rep;
    KLY_REQUIRE(kly_char_retarget_clip(&c, &(KlyCharRetargetDesc){ .source = src, .target = cs, .no_direction_match = true }, &r, &rep));
    KLY_EXPECT_EQ_INT(rep.fingers_curled, 2);
    KlyRig *rig = kly_rig_create(&(KlyRigDesc){ cs, NULL, 0 });
    KlyClipBinding *bd = kly_clip_bind(&r, rig, &(KlyBindDesc){ -1, 0 });
    KlyPose p;
    kly_pose_init(&p, rig);
    kly_clip_sample(bd, 1.0f, &p, NULL);
    float a[3];
    for (int k = 0; k < 3; ++k) {
        char nm[32];
        snprintf(nm, sizeof nm, "LeftHandIndex%d", k + 1);
        KlyQuat q = kly_quat_norm(p.local[kly_skeleton_find(cs, nm)].rot);
        a[k] = 2.0f * acosf(fminf(fabsf(q.w), 1.0f));
        KLY_EXPECT(fabsf(kly_v3_dot(kly_v3_norm(kly_v3(q.x, q.y, q.z)), axis)) > 0.999f);
    }
    KLY_EXPECT_NEAR(a[0], 0.9f, 1e-3);
    KLY_EXPECT_NEAR(a[1], 0.9f, 1e-3);
    KLY_EXPECT_NEAR(a[2], 0.9f * 0.67f, 1e-3);
    kly_pose_free(&p);
    kly_clip_binding_destroy(bd);
    kly_rig_destroy(rig);
    /* a source with two segments per finger: the distal one curls in the
     * ratio of the source's own segment angles (0.4 / 0.8), not 0.67 */
    const KlyBone *ci2 = kly_skeleton_bone(cs, (uint32_t)kly_skeleton_find(cs, "LeftHandIndex2"));
    KlyBoneDesc sb2[4] = { sb[0], sb[1], sb[2], { "LeftHandIndex2", 2, { ci2->rest.pos, { 0, 0, 0, 1 }, { 1, 1, 1 } }, ci2->tail, 0, 0 } };
    KlySkeleton *src2 = kly_skeleton_create(sb2, 4);
    /* both segments bent about the finger's hinge: the body's fingers
     * rest a little curled, so a bend across the first segment would also
     * twist the second (the hinge: across both, where they aren't in line) */
    KlyVec3 hinge = kly_v3_cross(kly_v3_norm(ci->tail), kly_v3_norm(ci2->tail)), axis2 = axis;
    if (kly_v3_len(hinge) > 0.02f) axis2 = kly_v3_scale(kly_v3_norm(hinge), kly_v3_dot(hinge, axis) < 0 ? -1.0f : 1.0f);
    KlyClip c2, r3;
    kly_clip_init(&c2, "curl2");
    c2.fps = 30;
    for (int k = 0; k <= 1; ++k) {
        key_quat(&c2, "bone:LeftHandIndex1.rot", (float)k, kly_quat_axis_angle(axis2, 0.8f * (float)k));
        key_quat(&c2, "bone:LeftHandIndex2.rot", (float)k, kly_quat_axis_angle(axis2, 0.4f * (float)k));
    }
    kly_clip_finish(&c2);
    KLY_REQUIRE(kly_char_retarget_clip(&c2, &(KlyCharRetargetDesc){ .source = src2, .target = cs, .no_direction_match = true }, &r3, &rep));
    KLY_EXPECT_EQ_INT(rep.fingers_curled, 1);
    KLY_EXPECT_EQ_INT(rep.finger_shares_observed, 1);
    {
        KlyRig *rig2 = kly_rig_create(&(KlyRigDesc){ cs, NULL, 0 });
        KlyClipBinding *bd2 = kly_clip_bind(&r3, rig2, &(KlyBindDesc){ -1, 0 });
        KlyPose p2;
        kly_pose_init(&p2, rig2);
        kly_clip_sample(bd2, 1.0f, &p2, NULL);
        KlyQuat q = kly_quat_norm(p2.local[kly_skeleton_find(cs, "LeftHandIndex3")].rot);
        KLY_EXPECT_NEAR(2.0f * acosf(fminf(fabsf(q.w), 1.0f)), 0.2f, 3e-3);
        kly_clip_sample(bd2, 0.1f, &p2, NULL); /* small angles: the fixed share */
        q = kly_quat_norm(p2.local[kly_skeleton_find(cs, "LeftHandIndex3")].rot);
        KLY_EXPECT_NEAR(2.0f * acosf(fminf(fabsf(q.w), 1.0f)), 0.04f * 0.67f, 2e-3);
        kly_pose_free(&p2);
        kly_clip_binding_destroy(bd2);
        kly_rig_destroy(rig2);
    }
    kly_clip_free(&r3);
    kly_clip_free(&c2);
    /* a one-bone middle finger next to a two-bone index: its missing
     * segments take the index finger's ratio (0.8 : 0.4 : 0.2), not 1 : 1 : 0.67 */
    {
        const KlyBone *cm = kly_skeleton_bone(cs, (uint32_t)kly_skeleton_find(cs, "LeftHandMiddle1"));
        KlyBoneDesc sb3[5] = { sb2[0], sb2[1], sb2[2], sb2[3], { "LeftHandMiddle1", 1, { cm->rest.pos, { 0, 0, 0, 1 }, { 1, 1, 1 } }, cm->tail, 0, 0 } };
        KlySkeleton *src3 = kly_skeleton_create(sb3, 5);
        KlyVec3 maxis = kly_v3_norm(kly_v3_cross(kly_v3_norm(cm->tail), kly_v3(0, 0, 1)));
        KlyClip c3, r4;
        kly_clip_init(&c3, "curl3");
        c3.fps = 30;
        for (int k = 0; k <= 1; ++k) {
            key_quat(&c3, "bone:LeftHandIndex1.rot", (float)k, kly_quat_axis_angle(axis2, 0.8f * (float)k));
            key_quat(&c3, "bone:LeftHandIndex2.rot", (float)k, kly_quat_axis_angle(axis2, 0.4f * (float)k));
            key_quat(&c3, "bone:LeftHandMiddle1.rot", (float)k, kly_quat_axis_angle(maxis, 0.8f * (float)k));
        }
        kly_clip_finish(&c3);
        KLY_REQUIRE(kly_char_retarget_clip(&c3, &(KlyCharRetargetDesc){ .source = src3, .target = cs, .no_direction_match = true }, &r4, &rep));
        KLY_EXPECT(rep.finger_shares_borrowed >= 2);
        KlyRig *rig3 = kly_rig_create(&(KlyRigDesc){ cs, NULL, 0 });
        KlyClipBinding *bd3 = kly_clip_bind(&r4, rig3, &(KlyBindDesc){ -1, 0 });
        KlyPose p3;
        kly_pose_init(&p3, rig3);
        kly_clip_sample(bd3, 1.0f, &p3, NULL);
        float mid[3];
        for (int k = 0; k < 3; ++k) {
            char nm[32];
            snprintf(nm, sizeof nm, "LeftHandMiddle%d", k + 1);
            KlyQuat q = kly_quat_norm(p3.local[kly_skeleton_find(cs, nm)].rot);
            mid[k] = 2.0f * acosf(fminf(fabsf(q.w), 1.0f));
        }
        fprintf(stderr, "    note: one-bone middle finger beside a two-bone index: %.3f : %.3f : %.3f rad (%u shares borrowed)\n", mid[0],
                mid[1], mid[2], rep.finger_shares_borrowed);
        KLY_EXPECT_NEAR(mid[0], 0.8f, 2e-3);
        KLY_EXPECT_NEAR(mid[1], 0.4f, 3e-3);
        KLY_EXPECT_NEAR(mid[2], 0.2f, 3e-3);
        kly_pose_free(&p3);
        kly_clip_binding_destroy(bd3);
        kly_rig_destroy(rig3);
        kly_clip_free(&r4);
        kly_clip_free(&c3);
        kly_skeleton_destroy(src3);
    }
    kly_skeleton_destroy(src2);
    /* turned off: the missing segments stay at rest */
    KlyClip r2;
    KLY_REQUIRE(kly_char_retarget_clip(&c, &(KlyCharRetargetDesc){ .source = src, .target = cs, .no_finger_curl = true }, &r2, &rep));
    KLY_EXPECT(kly_clip_find_channel(&r2, "bone:LeftHandIndex2.rot", 0) < 0);
    kly_clip_free(&r2);
    kly_clip_free(&r);
    kly_clip_free(&c);
    kly_skeleton_destroy(src);
    kly_skeleton_destroy(cs);
    kly_char_baker_destroy(bk);
    kly_char_fini(&ch);
}

/* A squat whose foot slides 2 cm on the source, onto legs with another
 * thigh / shin split: with limb-length correction the ankle follows the
 * source's, with foot planting it holds still through the contact. */
KLY_TEST(character_anim_retarget_legs) {
    KlyBoneDesc sb[4] = {
        { "Hips", -1, { { 0, 0.9f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "LeftUpLeg", 0, { { 0.1f, -0.05f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "LeftLeg", 1, { { 0, -0.42f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "LeftFoot", 2, { { 0, -0.38f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0, -0.03f, 0.1f }, 0, 0 },
    };
    KlyBoneDesc tb[4] = {
        { "Hips", -1, { { 0, 0.9f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "LeftUpLeg", 0, { { 0.1f, -0.05f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "LeftLeg", 1, { { 0, -0.48f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "LeftFoot", 2, { { 0, -0.32f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0, -0.03f, 0.1f }, 0, 0 },
    };
    KlySkeleton *src = kly_skeleton_create(sb, 4), *dst = kly_skeleton_create(tb, 4);
    KlyClip c;
    kly_clip_init(&c, "squat");
    c.fps = 30;
    for (int k = 0; k <= 10; ++k) {
        float t = 0.1f * (float)k, a = 0.6f * sinf(3.14159265f * t);
        key_quat(&c, "bone:LeftUpLeg.rot", t, kly_quat_axis_angle(kly_v3(1, 0, 0), a));
        key_quat(&c, "bone:LeftLeg.rot", t, kly_quat_axis_angle(kly_v3(1, 0, 0), -2.0f * a));
        key_quat(&c, "bone:LeftFoot.rot", t, kly_quat_axis_angle(kly_v3(1, 0, 0), a));
        kly_fcurve_insert(&kly_clip_channel(&c, "bone:Hips.loc", 1)->curve,
                          kly_keyframe_interp(t, 0.1f + 0.8f * cosf(a), KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    }
    kly_clip_finish(&c);
    KlyClip fk, lim, plant;
    KlyCharRetargetReport rep;
    KLY_REQUIRE(kly_char_retarget_clip(&c, &(KlyCharRetargetDesc){ .source = src, .target = dst }, &fk, NULL));
    KLY_REQUIRE(kly_char_retarget_clip(&c, &(KlyCharRetargetDesc){ .source = src, .target = dst, .limb_length = true }, &lim, NULL));
    KLY_REQUIRE(kly_char_retarget_clip(&c, &(KlyCharRetargetDesc){ .source = src, .target = dst, .foot_ik = true }, &plant, &rep));
    KLY_EXPECT(rep.contact_samples > 20);
    KlyMat4 ms[4], m0[4], m1[4], m2[4];
    float fk_err = 0, lim_err = 0, src_slide = 0, plant_slide = 0, lim_hold = 0;
    KlyVec3 first_s = { 0 }, first_p = { 0 };
    for (int i = 0; i <= 10; ++i) { /* at the keys: between them the source hips and legs interpolate apart */
        float t = 0.1f * (float)i;
        sample_models(&c, src, t, ms);
        sample_models(&fk, dst, t, m0);
        sample_models(&lim, dst, t, m1);
        sample_models(&plant, dst, t, m2);
        KlyVec3 s = joint_at(src, ms, "LeftFoot"), p = joint_at(dst, m2, "LeftFoot");
        if (!i) first_s = s, first_p = p;
        fk_err = fmaxf(fk_err, kly_v3_dist(s, joint_at(dst, m0, "LeftFoot")));
        lim_err = fmaxf(lim_err, kly_v3_dist(s, joint_at(dst, m1, "LeftFoot")));
        src_slide = fmaxf(src_slide, kly_v3_dist(s, first_s));
        plant_slide = fmaxf(plant_slide, kly_v3_dist(p, first_p));
        /* the foot keeps the source's orientation */
        lim_hold = fmaxf(lim_hold, 1.0f - fabsf(kly_quat_dot(model_rot(ms, src, "LeftFoot"), model_rot(m1, dst, "LeftFoot"))));
    }
    float plant_mid = 0;
    for (int i = 0; i < 10; ++i) {
        sample_models(&plant, dst, 0.1f * (float)i + 0.05f, m2);
        plant_mid = fmaxf(plant_mid, kly_v3_dist(joint_at(dst, m2, "LeftFoot"), first_p));
    }
    fprintf(stderr, "    note: planted ankle between the clip's samples: %.2f mm\n", (double)plant_mid * 1e3);
    KLY_EXPECT(plant_mid < 2.5e-3f);
    fprintf(stderr, "    note: ankle vs source: FK %.1f mm, limb length %.2f mm; slide: source %.1f mm, planted %.2f mm\n",
            (double)fk_err * 1e3, (double)lim_err * 1e3, (double)src_slide * 1e3, (double)plant_slide * 1e3);
    KLY_EXPECT(fk_err > 0.02f);
    KLY_EXPECT(lim_err < 1e-3f);
    KLY_EXPECT(lim_hold < 1e-5f);
    KLY_EXPECT(src_slide > 0.01f);
    KLY_EXPECT(plant_slide < 2e-3f); /* the straight leg can't reach a mean ankle a mm below its rest */
    kly_clip_free(&fk);
    kly_clip_free(&lim);
    kly_clip_free(&plant);
    kly_clip_free(&c);
    kly_skeleton_destroy(src);
    kly_skeleton_destroy(dst);
}

/* Scene geometry for the hand contacts: a table top at g_table_y (+Y up),
 * or nothing at all. */
static float g_table_y;
static bool table_query(void *user, float time, KlyVec3 p, float reach, KlyVec3 *surface, KlyVec3 *normal) {
    KLY_UNUSED(time);
    if (user || fabsf(p.y - g_table_y) > reach) return false;
    *surface = kly_v3(p.x, g_table_y, p.z), *normal = kly_v3(0, 1, 0);
    return true;
}

/* An arm resting on a prop while the body shifts (the hand drifting 1.5 cm
 * on the source), then waving, onto an arm with another upper / lower
 * split: with limb-length correction the wrist follows the source's, with
 * hand planting it holds still through the rest, and a "contact:LeftHand"
 * channel holds it through part of the wave too. */
KLY_TEST(character_anim_retarget_hands) {
    KlyBoneDesc sb[4] = {
        { "Hips", -1, { { 0, 0.9f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "LeftArm", 0, { { 0.2f, 0.5f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "LeftForeArm", 1, { { 0.28f, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "LeftHand", 2, { { 0.25f, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0.08f, 0, 0 }, 0, 0 },
    };
    KlyBoneDesc tb[4] = {
        { "Hips", -1, { { 0, 0.9f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "LeftArm", 0, { { 0.2f, 0.5f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "LeftForeArm", 1, { { 0.32f, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "LeftHand", 2, { { 0.22f, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0.08f, 0, 0 }, 0, 0 },
    };
    KlySkeleton *src = kly_skeleton_create(sb, 4), *dst = kly_skeleton_create(tb, 4);
    KlyClip c;
    kly_clip_init(&c, "lean");
    c.fps = 30;
    for (int k = 0; k <= 15; ++k) {
        float t = 0.1f * (float)k;
        /* 0..0.7 s: a slow lean (the elbow bends, the hand drifts); then a wave */
        float slow = fminf(t, 0.7f), fast = fmaxf(t - 0.7f, 0.0f);
        float a = -0.5f - 0.05f * slow + 0.9f * sinf(6.0f * fast), b = -0.9f + 0.06f * slow + 0.8f * sinf(5.0f * fast);
        key_quat(&c, "bone:LeftArm.rot", t, kly_quat_axis_angle(kly_v3(0, 0, 1), a));
        key_quat(&c, "bone:LeftForeArm.rot", t, kly_quat_axis_angle(kly_v3(0, 1, 0), b));
        kly_fcurve_insert(&kly_clip_channel(&c, "bone:Hips.loc", 1)->curve,
                          kly_keyframe_interp(t, 0.9f - 0.02f * slow, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    }
    kly_clip_finish(&c);
    KlyClip fk, lim, plant, chan;
    KlyCharRetargetReport rep, rep2;
    KLY_REQUIRE(kly_char_retarget_clip(&c, &(KlyCharRetargetDesc){ .source = src, .target = dst }, &fk, NULL));
    KLY_REQUIRE(kly_char_retarget_clip(&c, &(KlyCharRetargetDesc){ .source = src, .target = dst, .limb_length = true }, &lim, NULL));
    KLY_REQUIRE(kly_char_retarget_clip(&c, &(KlyCharRetargetDesc){ .source = src, .target = dst, .hand_ik = true }, &plant, &rep));
    KLY_EXPECT(rep.hand_contact_samples > 15);
    KLY_EXPECT(rep.hand_contact_samples < 40);
    KLY_EXPECT_EQ_INT(rep.contact_samples, 0);
    KlyMat4 ms[4], m0[4], m1[4], m2[4];
    float fk_err = 0, lim_err = 0, src_slide = 0, plant_slide = 0, hold = 0;
    KlyVec3 first_s = { 0 }, first_p = { 0 };
    for (int i = 0; i <= 15; ++i) {
        float t = 0.1f * (float)i;
        sample_models(&c, src, t, ms);
        sample_models(&fk, dst, t, m0);
        sample_models(&lim, dst, t, m1);
        sample_models(&plant, dst, t, m2);
        KlyVec3 s = joint_at(src, ms, "LeftHand"), p = joint_at(dst, m2, "LeftHand");
        if (!i) first_s = s, first_p = p;
        fk_err = fmaxf(fk_err, kly_v3_dist(s, joint_at(dst, m0, "LeftHand")));
        lim_err = fmaxf(lim_err, kly_v3_dist(s, joint_at(dst, m1, "LeftHand")));
        hold = fmaxf(hold, 1.0f - fabsf(kly_quat_dot(model_rot(ms, src, "LeftHand"), model_rot(m1, dst, "LeftHand"))));
        if (t < 0.65f) {
            src_slide = fmaxf(src_slide, kly_v3_dist(s, first_s));
            plant_slide = fmaxf(plant_slide, kly_v3_dist(p, first_p));
        }
    }
    fprintf(stderr, "    note: wrist vs source: FK %.1f mm, limb length %.2f mm; slide: source %.1f mm, planted %.2f mm\n",
            (double)fk_err * 1e3, (double)lim_err * 1e3, (double)src_slide * 1e3, (double)plant_slide * 1e3);
    KLY_EXPECT(fk_err > 0.02f);
    KLY_EXPECT(lim_err < 1e-3f);
    KLY_EXPECT(hold < 1e-5f);
    KLY_EXPECT(src_slide > 0.01f);
    KLY_EXPECT(plant_slide < 1e-3f);
    /* between the keys too: where the hand is held the conversion keys
     * four times as often, so the wrist doesn't drift between samples */
    float mid_slide = 0;
    for (int i = 0; i <= 72; ++i) {
        float t = (float)i / 120.0f;
        sample_models(&plant, dst, t, m2);
        mid_slide = fmaxf(mid_slide, kly_v3_dist(joint_at(dst, m2, "LeftHand"), first_p));
    }
    fprintf(stderr, "    note: planted wrist between the clip's samples (120 Hz): %.3f mm\n", (double)mid_slide * 1e3);
    KLY_EXPECT(mid_slide < 1e-3f);
    /* scene geometry: nothing in reach, no contact (the slow lean in the air) */
    KlyClip air, table;
    KlyCharRetargetReport rep3;
    KLY_REQUIRE(kly_char_retarget_clip(&c, &(KlyCharRetargetDesc){ .source = src, .target = dst, .hand_ik = true,
                                                                   .contact_query = table_query, .contact_user = &rep3 },
                                       &air, &rep3));
    KLY_EXPECT_EQ_INT(rep3.hand_contact_samples, 0);
    /* without a query: a slow gesture that turns the hand (a slow sweep in
     * the air, the wrist as slow as the lean's) plants nothing; low speed
     * alone (the hand's turn ignored) would plant it */
    {
        KlyClip g, gr;
        kly_clip_init(&g, "gesture");
        g.fps = 30;
        for (int k = 0; k <= 15; ++k) {
            float t = 0.1f * (float)k;
            key_quat(&g, "bone:LeftArm.rot", t, kly_quat_axis_angle(kly_v3(0, 0, 1), -0.5f - 0.05f * t));
            key_quat(&g, "bone:LeftForeArm.rot", t, kly_quat_axis_angle(kly_v3(0, 1, 0), -0.9f + 0.05f * t));
            key_quat(&g, "bone:LeftHand.rot", t, kly_quat_axis_angle(kly_v3(1, 0, 0), 0.8f * t));
        }
        kly_clip_finish(&g);
        KlyCharRetargetReport rg, rs;
        KLY_REQUIRE(kly_char_retarget_clip(&g, &(KlyCharRetargetDesc){ .source = src, .target = dst, .hand_ik = true }, &gr, &rg));
        kly_clip_free(&gr);
        KLY_REQUIRE(kly_char_retarget_clip(&g, &(KlyCharRetargetDesc){ .source = src, .target = dst, .hand_ik = true, .contact_turn = 100.0f },
                                           &gr, &rs));
        fprintf(stderr, "    note: a slow gesture turning the hand: %u hand contact samples (by speed alone %u)\n", rg.hand_contact_samples,
                rs.hand_contact_samples);
        KLY_EXPECT_EQ_INT(rg.hand_contact_samples, 0);
        KLY_EXPECT(rs.hand_contact_samples > 5);
        kly_clip_free(&gr);
        kly_clip_free(&g);
    }
    /* a table under the source's hand: a smaller body (hips 11% lower) holds
     * its wrist on the table at the source's height above it, not scaled down */
    KlyBoneDesc tb2[4] = { tb[0], tb[1], tb[2], tb[3] };
    tb2[0].rest.pos.y = 0.8f;
    KlySkeleton *dst2 = kly_skeleton_create(tb2, 4);
    sample_models(&c, src, 0.0f, ms);
    float wrist_y = joint_at(src, ms, "LeftHand").y;
    g_table_y = wrist_y - 0.03f;
    KLY_REQUIRE(kly_char_retarget_clip(&c, &(KlyCharRetargetDesc){ .source = src, .target = dst2, .hand_ik = true, .contact_query = table_query },
                                       &table, &rep3));
    KLY_EXPECT(rep3.hand_contact_samples > 15);
    float above = 0, scaled = 0, mean_y = 0;
    for (int i = 0; i <= 6; ++i) {
        sample_models(&c, src, 0.1f * (float)i, ms);
        mean_y += joint_at(src, ms, "LeftHand").y / 7.0f;
    }
    for (int i = 0; i <= 6; ++i) {
        float t = 0.1f * (float)i;
        sample_models(&c, src, t, ms);
        sample_models(&table, dst2, t, m2);
        above = fmaxf(above, fabsf(joint_at(dst2, m2, "LeftHand").y - mean_y));
        scaled = fmaxf(scaled, fabsf(joint_at(src, ms, "LeftHand").y * (0.8f / 0.9f) - mean_y));
    }
    fprintf(stderr, "    note: hand on a table: the held wrist %.2f mm off the source's height above it (scaled: %.1f mm)\n",
            (double)above * 1e3, (double)scaled * 1e3);
    KLY_EXPECT(above < 0.003f);
    KLY_EXPECT(scaled > 0.05f);
    kly_clip_free(&air);
    kly_clip_free(&table);
    kly_skeleton_destroy(dst2);
    /* an authored contact through part of the wave holds the hand there */
    KlyClip c2;
    kly_clip_copy(&c2, &c);
    KlyFCurve *cc = &kly_clip_channel(&c2, "contact:LeftHand", 0)->curve;
    kly_fcurve_insert(cc, kly_keyframe_interp(0.0f, 0.0f, KLY_INTERP_CONSTANT, KLY_EASE_AUTO));
    kly_fcurve_insert(cc, kly_keyframe_interp(1.0f, 1.0f, KLY_INTERP_CONSTANT, KLY_EASE_AUTO));
    kly_fcurve_insert(cc, kly_keyframe_interp(1.3f, 0.0f, KLY_INTERP_CONSTANT, KLY_EASE_AUTO));
    kly_clip_finish(&c2);
    KLY_REQUIRE(kly_char_retarget_clip(&c2, &(KlyCharRetargetDesc){ .source = src, .target = dst, .hand_ik = true, .contact_channels = true }, &chan,
                                       &rep2));
    KLY_EXPECT(rep2.hand_contact_samples >= 9 && rep2.hand_contact_samples <= 11);
    /* the contacts as KlyCharContacts channels (contact IK at play time) */
    int32_t cch = kly_clip_find_channel(&chan, "KlyCharContacts.left_hand", 0);
    KLY_REQUIRE(cch >= 0);
    KLY_EXPECT(kly_fcurve_eval(&chan.channels.data[cch].curve, 1.1f) > 0.99f);
    KLY_EXPECT(kly_fcurve_eval(&chan.channels.data[cch].curve, 0.5f) < 0.01f);
    KLY_EXPECT(kly_clip_find_channel(&chan, "KlyCharContacts.left_foot", 0) < 0);
    float src_move = 0, held = 0;
    sample_models(&c2, src, 1.0f, ms);
    sample_models(&chan, dst, 1.0f, m2);
    KlyVec3 s0 = joint_at(src, ms, "LeftHand"), p0 = joint_at(dst, m2, "LeftHand");
    for (int i = 0; i <= 8; ++i) { /* at the samples (30 fps): between them the keys interpolate */
        float t = 1.0f + (float)i / 30.0f;
        sample_models(&c2, src, t, ms);
        sample_models(&chan, dst, t, m2);
        src_move = fmaxf(src_move, kly_v3_dist(joint_at(src, ms, "LeftHand"), s0));
        held = fmaxf(held, kly_v3_dist(joint_at(dst, m2, "LeftHand"), p0));
    }
    fprintf(stderr, "    note: authored hand contact: source moves %.1f mm, held %.2f mm\n", (double)src_move * 1e3, (double)held * 1e3);
    KLY_EXPECT(src_move > 0.05f);
    KLY_EXPECT(held < 1e-3f);
    kly_clip_free(&fk);
    kly_clip_free(&lim);
    kly_clip_free(&plant);
    kly_clip_free(&chan);
    kly_clip_free(&c2);
    kly_clip_free(&c);
    kly_skeleton_destroy(src);
    kly_skeleton_destroy(dst);
}

/* Heel-to-toe roll: the source stands, then lifts its heel about the toe
 * (which drifts 1.2 cm); on legs with another thigh / shin split the toe
 * holds still and the foot rolls onto it, the toe staying flat. */
KLY_TEST(character_anim_retarget_toe_roll) {
    KlyBoneDesc sb[5] = {
        { "Hips", -1, { { 0, 0.9f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "LeftUpLeg", 0, { { 0.1f, -0.05f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "LeftLeg", 1, { { 0, -0.42f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0 }, 0, 0 },
        { "LeftFoot", 2, { { 0, -0.38f, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0, -0.05f, 0.13f }, 0, 0 },
        { "LeftToeBase", 3, { { 0, -0.05f, 0.13f }, { 0, 0, 0, 1 }, { 1, 1, 1 } }, { 0, 0, 0.05f }, 0, 0 },
    };
    KlyBoneDesc tb[5];
    memcpy(tb, sb, sizeof sb);
    tb[2].rest.pos = kly_v3(0, -0.46f, 0);
    tb[3].rest.pos = kly_v3(0, -0.34f, 0);
    KlySkeleton *src = kly_skeleton_create(sb, 5), *dst = kly_skeleton_create(tb, 5);
    KlyClip c;
    kly_clip_init(&c, "rise");
    c.fps = 30;
    KlyVec3 toe_off = kly_v3(0, -0.05f, 0.13f);
    for (int k = 0; k <= 20; ++k) {
        float t = 0.05f * (float)k;
        float phi = t < 0.4f ? 0.0f : 0.6f * (t - 0.4f) / 0.6f, hz = -0.12f + 0.2f * t;
        KlyVec3 toe = kly_v3(0.1f, 0.0f, 0.13f + 0.012f * t);
        KlyQuat rf = kly_quat_axis_angle(kly_v3(1, 0, 0), phi);
        KlyVec3 ankle = kly_v3_sub(toe, kly_quat_rotate(rf, toe_off));
        KlyVec3 hip = kly_v3(0.1f, 0.8f + 0.5f * (ankle.y - 0.05f), hz);
        KlyVec3 mid = kly_v3_add(hip, kly_v3(0, -0.42f, 0)), tip = kly_v3_add(mid, kly_v3(0, -0.38f, 0));
        KlyVec3 pole = kly_v3_add(hip, kly_v3(0, -0.4f, 0.6f));
        kly_ik_two_bone(hip, &mid, &tip, ankle, &pole, 1.0f);
        KlyQuat q1 = kly_quat_from_to(kly_v3(0, -1, 0), kly_v3_sub(mid, hip));
        KlyQuat q2 = kly_quat_from_to(kly_v3(0, -1, 0), kly_v3_sub(tip, mid));
        key_quat(&c, "bone:LeftUpLeg.rot", t, q1);
        key_quat(&c, "bone:LeftLeg.rot", t, kly_quat_mul(kly_quat_conj(q1), q2));
        key_quat(&c, "bone:LeftFoot.rot", t, kly_quat_mul(kly_quat_conj(q2), rf));
        key_quat(&c, "bone:LeftToeBase.rot", t, kly_quat_conj(rf));
        float hl[3] = { 0, hip.y + 0.05f, hz };
        for (uint32_t a = 0; a < 3; ++a)
            kly_fcurve_insert(&kly_clip_channel(&c, "bone:Hips.loc", a)->curve, kly_keyframe_interp(t, hl[a], KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    }
    kly_clip_finish(&c);
    KlyClip plant;
    KlyCharRetargetReport rep;
    KLY_REQUIRE(kly_char_retarget_clip(&c, &(KlyCharRetargetDesc){ .source = src, .target = dst, .foot_ik = true }, &plant, &rep));
    KLY_EXPECT(rep.toe_contact_samples > 25);
    KLY_EXPECT(rep.contact_samples > 5);
    KlyMat4 ms[5], mt[5];
    float toe_spread = 0, src_spread = 0, flat = 0;
    KlyVec3 t0s = { 0 }, t0t = { 0 }, a0 = { 0 }, a1 = { 0 };
    for (int i = 0; i <= 30; ++i) {
        float t = (float)i / 30.0f;
        sample_models(&c, src, t, ms);
        sample_models(&plant, dst, t, mt);
        KlyVec3 ts = joint_at(src, ms, "LeftToeBase"), tt = joint_at(dst, mt, "LeftToeBase");
        if (!i) t0s = ts, t0t = tt, a0 = joint_at(dst, mt, "LeftFoot");
        if (i == 30) a1 = joint_at(dst, mt, "LeftFoot");
        src_spread = fmaxf(src_spread, kly_v3_dist(ts, t0s));
        toe_spread = fmaxf(toe_spread, kly_v3_dist(tt, t0t));
        flat = fmaxf(flat, 1.0f - fabsf(model_rot(mt, dst, "LeftToeBase").w));
    }
    fprintf(stderr, "    note: toe roll: source toe drifts %.1f mm, planted %.2f mm; heel lifts %.1f cm\n", (double)src_spread * 1e3,
            (double)toe_spread * 1e3, (double)(a1.y - a0.y) * 1e2);
    KLY_EXPECT(src_spread > 0.01f);
    KLY_EXPECT(toe_spread < 1.5e-3f);
    KLY_EXPECT(a1.y - a0.y > 0.04f);
    KLY_EXPECT(flat < 1e-4f);
    kly_clip_free(&plant);
    kly_clip_free(&c);
    kly_skeleton_destroy(src);
    kly_skeleton_destroy(dst);
}

/* ---- secondary motion: leg contact and hair strands ---- */

/* Model matrices of a skeleton with extra local rotations (by bone name). */
typedef struct BoneTurn {
    const char *bone;
    KlyVec3 axis;
    float angle;
} BoneTurn;

static void posed_models(const KlySkeleton *s, const BoneTurn *turns, int n, KlyMat4 *out) {
    for (uint32_t j = 0; j < kly_skeleton_bone_count(s); ++j) {
        const KlyBone *b = kly_skeleton_bone(s, j);
        KlyQuat r = b->rest.rot;
        for (int k = 0; k < n; ++k)
            if (!strcmp(b->name, turns[k].bone)) r = kly_quat_mul(r, kly_quat_axis_angle(kly_v3_norm(turns[k].axis), turns[k].angle));
        KlyMat4 local = kly_mat4_trs(b->rest.pos, r, b->rest.scale);
        out[j] = b->parent >= 0 ? kly_mat4_mul(out[b->parent], local) : local;
    }
}

/* Deepest point of one leg's skin inside the other's (CPU skinned): each
 * vertex mostly on the left leg against the nearest vertex of the right
 * leg, signed by that vertex's normal. */
static float leg_penetration(const KlyCharBake *b, const KlyAnimMesh *m, const KlySkeleton *s, const KlyMat4 *models) {
    uint32_t nv = b->vertex_count, nb = kly_skeleton_bone_count(s);
    uint32_t jb[KLY_CHAR_JOINT_MAX];
    kly_anim_mesh_bind_joints(m, s, jb);
    KlyMat4 *inv = kly_alloc(sizeof(KlyMat4) * nb), *pal = kly_alloc(sizeof(KlyMat4) * nb);
    for (uint32_t j = 0; j < nb; ++j) inv[j] = kly_skeleton_bone(s, j)->rest_model_inverse;
    kly_anim_palette(m, jb, models, inv, kly_mat4_identity(), pal);
    KlyVec3 *p = kly_alloc(sizeof(KlyVec3) * nv), *n = kly_alloc(sizeof(KlyVec3) * nv);
    kly_anim_deform(m, NULL, pal, KLY_SKINNING_LINEAR, &(KlyDeformOut){ p, n, NULL });
    int32_t skin = kly_char_bake_find_material(b, "skin");
    uint8_t *side = kly_calloc(nv, 1);
    int32_t upl = kly_char_joint_find("LeftUpLeg"), ll = kly_char_joint_find("LeftLeg"), upr = kly_char_joint_find("RightUpLeg"),
            lr = kly_char_joint_find("RightLeg"), utl = kly_char_joint_find("LeftUpLegTwist"), utr = kly_char_joint_find("RightUpLegTwist");
    for (uint32_t sm = 0; sm < b->submesh_count; ++sm) {
        if ((int32_t)b->submeshes[sm].material != skin) continue;
        for (uint32_t i = b->submeshes[sm].first_index; i < b->submeshes[sm].first_index + b->submeshes[sm].index_count; ++i) {
            uint32_t v = b->indices[i];
            float wl = 0, wr = 0;
            for (int k = 0; k < 4; ++k) {
                int j = b->joints[v][k];
                if (j == upl || j == ll || j == utl) wl += b->weights[v][k];
                if (j == upr || j == lr || j == utr) wr += b->weights[v][k];
            }
            side[v] = wl > 0.9f ? 1 : wr > 0.9f ? 2 : 0;
        }
    }
    float worst = 0;
    for (uint32_t v = 0; v < nv; ++v) {
        if (side[v] != 1) continue;
        float best = 1e9f;
        uint32_t bq = 0;
        for (uint32_t q = 0; q < nv; ++q) {
            if (side[q] != 2) continue;
            float d = kly_v3_len2(kly_v3_sub(p[v], p[q]));
            if (d < best) best = d, bq = q;
        }
        if (best > 0.06f * 0.06f) continue;
        float sd = kly_v3_dot(kly_v3_sub(p[v], p[bq]), n[bq]);
        worst = fmaxf(worst, -sd);
    }
    kly_free(inv);
    kly_free(pal);
    kly_free(p);
    kly_free(n);
    kly_free(side);
    return worst;
}

KLY_TEST(character_legs_stay_apart_when_crossed) {
    KlyCharacter c;
    kly_char_init(&c);
    c.hair.style = KLY_CHAR_HAIR_BUZZ; /* no strands: only the legs move */
    c.shape.fat_thighs = 0.5f;
    KlyCharBaker *bk = bake(&c);
    const KlyCharBake *b = kly_char_baker_result(bk);
    KlySkeleton *s = kly_char_bake_skeleton(b);
    KlyAnimMesh *m = kly_char_bake_anim_mesh(b, "legs", 0x1e95);
    KLY_REQUIRE(s && m);
    /* the pressed correctives by region: thigh above knee above shin, each
     * on its own leg's inner side */
    float region_y[KLY_CHAR_LEGS_PRESS_COUNT] = { 0 };
    for (uint32_t r = 0; r < KLY_CHAR_LEGS_PRESS_COUNT; ++r) {
        int32_t mi = kly_char_bake_find_morph(b, kly_char_legs_press_name(r));
        KLY_REQUIRE(mi >= 0);
        const KlyCharMorph *pm = &b->morphs[mi];
        KLY_EXPECT(pm->kind == KLY_CHAR_MORPH_POSE && pm->count > 0);
        double wy = 0, wsum = 0;
        uint32_t wrong_side = 0;
        for (uint32_t k = 0; k < pm->count; ++k) {
            KlyVec3 p = b->positions[pm->indices[k]];
            float d = kly_v3_len(pm->positions[k]);
            wy += (double)(p.y * d), wsum += (double)d;
            wrong_side += r < 3 ? p.x < 0 : p.x > 0; /* +X the character's left */
        }
        region_y[r] = wsum > 0 ? (float)(wy / wsum) : 0;
        KLY_EXPECT_EQ_INT(wrong_side, 0);
    }
    fprintf(stderr, "    note: legsPress regions at %.2f / %.2f / %.2f m (left), %.2f / %.2f / %.2f m (right)\n", region_y[0],
            region_y[1], region_y[2], region_y[3], region_y[4], region_y[5]);
    KLY_EXPECT(region_y[0] > region_y[1] && region_y[1] > region_y[2] && region_y[3] > region_y[4] && region_y[4] > region_y[5]);
    uint32_t nb = kly_skeleton_bone_count(s);
    KlyMat4 *rest = kly_alloc(sizeof(KlyMat4) * nb), *a = kly_alloc(sizeof(KlyMat4) * nb), *a2 = kly_alloc(sizeof(KlyMat4) * nb);
    posed_models(s, NULL, 0, rest);
    KlyCharSecondary *sec = kly_char_secondary_create(b, KLY_CHAR_REST_IDENTITY, NULL);
    KlyCharSecondary *sec2 = kly_char_secondary_create(b, KLY_CHAR_REST_IDENTITY, NULL);
    KLY_REQUIRE(sec && sec2);
    /* at rest the legs just touch: nothing to correct */
    memcpy(a, rest, sizeof(KlyMat4) * nb);
    KLY_EXPECT_EQ_INT(kly_char_secondary_step(sec, a, nb, kly_mat4_identity(), 1.0f / 60.0f), 0);
    KLY_EXPECT(memcmp(a, rest, sizeof(KlyMat4) * nb) == 0);
    memcpy(a2, rest, sizeof(KlyMat4) * nb);
    kly_char_secondary_step(sec2, a2, nb, kly_mat4_identity(), 1.0f / 60.0f); /* the same history */
    KLY_EXPECT(kly_char_leg_overlap(sec, rest, nb) == 0.0f);
    /* crossed: the left thigh across the right, the knees bent a little
     * (bone frames are the character's: +X its left, +Z its front) */
    static const BoneTurn crossed[] = {
        { "LeftUpLeg", { 0, 0, 1 }, -0.50f }, { "LeftUpLeg", { 1, 0, 0 }, -0.35f }, { "RightUpLeg", { 0, 0, 1 }, 0.18f },
        { "LeftLeg", { 1, 0, 0 }, 0.30f },     { "RightLeg", { 1, 0, 0 }, 0.15f },
    };
    posed_models(s, crossed, (int)KLY_ARRAY_COUNT(crossed), a);
    float cone_before = kly_char_leg_overlap(sec, a, nb), skin_before = leg_penetration(b, m, s, a);
    memcpy(a2, a, sizeof(KlyMat4) * nb);
    uint32_t moved = kly_char_secondary_step(sec, a, nb, kly_mat4_identity(), 1.0f / 60.0f);
    kly_char_secondary_step(sec2, a2, nb, kly_mat4_identity(), 1.0f / 60.0f);
    /* pressed where they meet: the left thigh across the right one */
    float press[KLY_CHAR_LEGS_PRESS_COUNT];
    KLY_EXPECT_EQ_INT(kly_char_secondary_press_weights(sec, press, KLY_CHAR_LEGS_PRESS_COUNT), KLY_CHAR_LEGS_PRESS_COUNT);
    fprintf(stderr, "    note: crossed legs press: left thigh %.2f knee %.2f shin %.2f, right %.2f %.2f %.2f\n", press[0], press[1],
            press[2], press[3], press[4], press[5]);
    KLY_EXPECT(press[0] > press[2] && fmaxf(press[3], press[4]) > press[5]);
    float cone_after = kly_char_leg_overlap(sec, a, nb), skin_after = leg_penetration(b, m, s, a);
    fprintf(stderr, "    note: crossed legs: cones overlap %.1f -> %.1f mm, skin %.1f -> %.1f mm deep\n", cone_before * 1e3,
            cone_after * 1e3, skin_before * 1e3, skin_after * 1e3);
    KLY_EXPECT(moved & KLY_CHAR_SECONDARY_LEGS);
    KLY_EXPECT(cone_before > 0.02f);
    KLY_EXPECT(cone_after < 0.003f);
    KLY_EXPECT(skin_before > 0.02f);
    KLY_EXPECT(skin_after < 0.001f); /* the cones are fitted to the skin */
    /* deterministic: the same pose gives the same bits */
    KLY_EXPECT(memcmp(a, a2, sizeof(KlyMat4) * nb) == 0);
    /* only the legs moved; the upper body and the hips are untouched */
    for (uint32_t j = 0; j < nb; ++j) {
        const char *nm = kly_skeleton_bone(s, j)->name;
        bool leg = strstr(nm, "Leg") || strstr(nm, "Foot") || strstr(nm, "Toe");
        if (!leg) KLY_EXPECT(memcmp(&a[j], &rest[j], sizeof(KlyMat4)) == 0);
    }
    /* crossed ankles: the shins and feet cross low, foot on foot */
    static const BoneTurn ankles[] = {
        { "LeftUpLeg", { 0, 0, 1 }, -0.16f }, { "RightUpLeg", { 0, 0, 1 }, 0.16f }, { "LeftUpLeg", { 1, 0, 0 }, -0.25f },
        { "LeftLeg", { 1, 0, 0 }, 0.25f },
    };
    posed_models(s, ankles, (int)KLY_ARRAY_COUNT(ankles), a);
    uint32_t fl = (uint32_t)kly_skeleton_find(s, "LeftFoot"), fr = (uint32_t)kly_skeleton_find(s, "RightFoot");
    KlyVec3 cl = p_of(a[fl]), cr = p_of(a[fr]);
    float feet_before = kly_char_leg_overlap(sec, a, nb);
    kly_char_secondary_reset(sec); /* a cut: the feet's speed is unknown */
    kly_char_secondary_step(sec, a, nb, kly_mat4_identity(), 1.0f / 60.0f);
    float feet_after = kly_char_leg_overlap(sec, a, nb);
    float ankles_slide = fmaxf(kly_v3_dist(p_of(a[fl]), cl), kly_v3_dist(p_of(a[fr]), cr));
    fprintf(stderr, "    note: crossed ankles: overlap %.1f -> %.1f mm, planted ankles moved %.2f mm\n", feet_before * 1e3,
            feet_after * 1e3, ankles_slide * 1e3);
    KLY_EXPECT(feet_before > 0.01f);
    KLY_EXPECT(feet_after < 0.003f);
    /* crossed shins over planted feet: the knees swing past each other, the ankles stay */
    static const BoneTurn shins[] = {
        { "LeftUpLeg", { 0, 0, 1 }, -0.13f }, { "LeftUpLeg", { 1, 0, 0 }, -0.22f }, { "LeftLeg", { 1, 0, 0 }, 0.22f },
        { "RightUpLeg", { 0, 0, 1 }, 0.10f }, { "RightUpLeg", { 1, 0, 0 }, 0.10f }, { "RightLeg", { 1, 0, 0 }, 0.12f },
    };
    posed_models(s, shins, (int)KLY_ARRAY_COUNT(shins), a);
    cl = p_of(a[fl]), cr = p_of(a[fr]);
    float shins_before = kly_char_leg_overlap(sec, a, nb);
    kly_char_secondary_reset(sec);
    kly_char_secondary_step(sec, a, nb, kly_mat4_identity(), 1.0f / 60.0f);
    float shins_after = kly_char_leg_overlap(sec, a, nb);
    float shins_slide = fmaxf(kly_v3_dist(p_of(a[fl]), cl), kly_v3_dist(p_of(a[fr]), cr));
    fprintf(stderr, "    note: crossed legs, one foot ahead: overlap %.1f -> %.1f mm, planted ankles moved %.3f mm\n", shins_before * 1e3,
            shins_after * 1e3, shins_slide * 1e3);
    KLY_EXPECT(shins_before > 0.005f);
    KLY_EXPECT(shins_after < 0.003f);
    KLY_EXPECT(shins_slide < 1e-3f);
    /* knees pressed together, feet planted apart: the thighs part at the
     * knees while each foot stays where it was */
    static const BoneTurn knees[] = {
        { "LeftUpLeg", { 0, 0, 1 }, -0.10f }, { "LeftLeg", { 0, 0, 1 }, 0.10f },
        { "RightUpLeg", { 0, 0, 1 }, 0.10f }, { "RightLeg", { 0, 0, 1 }, -0.10f },
    };
    posed_models(s, knees, (int)KLY_ARRAY_COUNT(knees), a);
    KlyVec3 al = p_of(a[fl]), ar = p_of(a[fr]);
    KlyQuat ql = kly_quat_norm(kly_quat_from_mat4(a[fl]));
    float knees_before = kly_char_leg_overlap(sec, a, nb);
    /* held for a tick first: still feet, so planted by their speed too */
    memcpy(a2, a, sizeof(KlyMat4) * nb);
    kly_char_secondary_step(sec, a2, nb, kly_mat4_identity(), 1.0f / 60.0f);
    kly_char_secondary_step(sec, a, nb, kly_mat4_identity(), 1.0f / 60.0f);
    kly_char_secondary_press_weights(sec, press, KLY_CHAR_LEGS_PRESS_COUNT);
    KLY_EXPECT(press[1] > press[0] && press[1] > press[2] && press[4] > press[3] && press[4] > press[5]); /* at the knees */
    float knees_after = kly_char_leg_overlap(sec, a, nb);
    float slide = fmaxf(kly_v3_dist(p_of(a[fl]), al), kly_v3_dist(p_of(a[fr]), ar));
    float turn = 1.0f - fabsf(kly_quat_dot(ql, kly_quat_norm(kly_quat_from_mat4(a[fl]))));
    fprintf(stderr, "    note: knees together: overlap %.1f -> %.1f mm, planted feet slide %.3f mm\n", knees_before * 1e3,
            knees_after * 1e3, slide * 1e3);
    KLY_EXPECT(knees_before > 0.01f);
    KLY_EXPECT(knees_after < 0.003f);
    KLY_EXPECT(slide < 1e-3f);
    KLY_EXPECT(turn < 1e-5f);
    /* the same pose on a body moving through the world (a jump, a slide):
     * the feet aren't planted, so they part with the knees */
    float moving_slide = 0;
    for (int k = 0; k < 3; ++k) {
        posed_models(s, knees, (int)KLY_ARRAY_COUNT(knees), a);
        kly_char_secondary_step(sec, a, nb, kly_mat4_translate(kly_v3(0, 0.05f * (float)(k + 1), 0)), 1.0f / 60.0f);
        moving_slide = fmaxf(kly_v3_dist(p_of(a[fl]), al), kly_v3_dist(p_of(a[fr]), ar));
    }
    fprintf(stderr, "    note: knees together on a moving body: feet part by %.1f mm\n", moving_slide * 1e3);
    KLY_EXPECT(moving_slide > 2e-3f);
    kly_char_secondary_destroy(sec);
    kly_char_secondary_destroy(sec2);
    kly_free(rest);
    kly_free(a);
    kly_free(a2);
    kly_anim_mesh_destroy(m);
    kly_skeleton_destroy(s);
    kly_char_baker_destroy(bk);
    kly_char_fini(&c);
}

/* Hair strands: lag behind the head's motion, settle back, keep their
 * lengths and stay out of the body, bit for bit the same on every run. */
static void run_hair_posed(const KlyCharBake *b, const KlySkeleton *s, const BoneTurn *turns, int nturns, KlyMat4 *out, float *lag,
                           float *settle, float *stretch, float *inside) {
    uint32_t nb = kly_skeleton_bone_count(s);
    KlyMat4 *rest = kly_alloc(sizeof(KlyMat4) * nb), *mm = kly_alloc(sizeof(KlyMat4) * nb);
    posed_models(s, turns, nturns, rest);
    KlyCharSecondary *sec = kly_char_secondary_create(b, KLY_CHAR_REST_IDENTITY, &(KlyCharSecondaryDesc){ .no_legs = true });
    const KlyCharStrand *st = &b->strands[b->strand_count / 2];
    uint32_t tip = st->first_joint + st->joint_count - 1;
    float x = 0;
    *lag = *settle = *stretch = *inside = 0;
    for (int t = 0; t < 360; ++t) {
        /* half a second running sideways, then standing */
        if (t < 30) x += 2.0f / 60.0f;
        KlyMat4 world = kly_mat4_translate(kly_v3(x, 0, 0));
        memcpy(mm, rest, sizeof(KlyMat4) * nb);
        kly_char_secondary_step(sec, mm, nb, world, 1.0f / 60.0f);
        KlyVec3 sim = kly_mat4_mul_point(mm[tip], kly_v3(0, 0, 0)), rigid = kly_mat4_mul_point(rest[tip], kly_v3(0, 0, 0));
        /* model space: moving +X, the hair trails towards -X; the strand
         * trailing most (a short guide pointing along the run, a knot on
         * the side of the head, can't trail along it: it swings across) */
        if (t == 29)
            for (uint32_t ss = 0; ss < b->strand_count; ++ss) {
                uint32_t tj = b->strands[ss].first_joint + b->strands[ss].joint_count - 1;
                *lag = fmaxf(*lag, kly_mat4_mul_point(rest[tj], kly_v3(0, 0, 0)).x - kly_mat4_mul_point(mm[tj], kly_v3(0, 0, 0)).x);
            }
        if (t == 359) *settle = kly_v3_dist(sim, rigid);
        for (uint32_t k = 1; k < st->joint_count; ++k) {
            uint32_t j = st->first_joint + k;
            float want = kly_v3_len(b->joints_desc[j - 1].tail);
            float got = kly_v3_dist(kly_mat4_mul_point(mm[j], kly_v3(0, 0, 0)), kly_mat4_mul_point(mm[j - 1], kly_v3(0, 0, 0)));
            *stretch = fmaxf(*stretch, fabsf(got - want) / want);
        }
        /* inside the hair colliders (model space: where the step leaves
         * their bones, the shoulder rhythm raising a raised arm's girdle:
         * the arm the hair rests on is the arm drawn) */
        for (uint32_t ss = 0; ss < b->strand_count; ++ss)
            for (uint32_t k = 1; k < b->strands[ss].joint_count; ++k) {
                uint32_t j = b->strands[ss].first_joint + k;
                KlyVec3 p = kly_mat4_mul_point(mm[j], kly_v3(0, 0, 0));
                for (uint32_t ci = 0; ci < b->collider_count; ++ci) {
                    const KlyCharCollider *cc = &b->colliders[ci];
                    if (cc->kind != KLY_CHAR_COLLIDER_HAIR && cc->kind != KLY_CHAR_COLLIDER_ARM) continue;
                    KlyMat4 bind = kly_mat4_mul(mm[cc->joint], b->joints_desc[cc->joint].inverse_bind);
                    KlyChainCollider kc = { kly_mat4_mul_point(bind, cc->a), kly_mat4_mul_point(bind, cc->b), cc->ra, cc->rb };
                    *inside = fmaxf(*inside, -kly_chain_collider_distance(&kc, p, NULL));
                }
            }
    }
    memcpy(out, mm, sizeof(KlyMat4) * nb);
    kly_char_secondary_destroy(sec);
    kly_free(rest);
    kly_free(mm);
}

static void run_hair(const KlyCharBake *b, const KlySkeleton *s, KlyMat4 *out, float *lag, float *settle, float *stretch,
                     float *inside) {
    run_hair_posed(b, s, NULL, 0, out, lag, settle, stretch, inside);
}

/* ---- bends and twists keep the limbs' volume ---- */

/* Area of the skin's section by the plane through c with normal a (unit),
 * within reach of c; the boundary runs counter-clockwise about a. */
static int top_joint(const KlyCharBake *r, uint32_t v) {
    int best = 0;
    for (int k = 1; k < 4; ++k)
        if (r->weights[v][k] > r->weights[v][best]) best = k;
    return r->joints[v][best];
}

/* (only triangles with a vertex whose strongest bone is one of `bones`,
 * -1 ended: the limb measured, not another one nearby) */
static float skin_section(const KlyCharBake *r, const KlyVec3 *pos, KlyVec3 c, KlyVec3 a, float reach, const int *bones) {
    int32_t skin = kly_char_bake_find_material(r, "skin");
    double area = 0;
    for (uint32_t s = 0; s < r->submesh_count; ++s) {
        if ((int32_t)r->submeshes[s].material != skin) continue;
        const uint32_t *ix = r->indices + r->submeshes[s].first_index;
        for (uint32_t t = 0; t + 2 < r->submeshes[s].index_count; t += 3) {
            KlyVec3 p[3];
            float d[3];
            for (int k = 0; k < 3; ++k) p[k] = pos[ix[t + k]], d[k] = kly_v3_dot(kly_v3_sub(p[k], c), a);
            KlyVec3 x[2];
            int n = 0;
            for (int k = 0; k < 3 && n < 2; ++k) {
                float d0 = d[k], d1 = d[(k + 1) % 3];
                if ((d0 < 0) == (d1 < 0)) continue;
                x[n++] = kly_v3_lerp(p[k], p[(k + 1) % 3], d0 / (d0 - d1));
            }
            if (n < 2 || kly_v3_dist(x[0], c) > reach || kly_v3_dist(x[1], c) > reach) continue;
            bool mine = false;
            for (int k = 0; k < 3 && !mine; ++k)
                for (const int *bb = bones; *bb >= 0 && !mine; ++bb) mine = top_joint(r, ix[t + k]) == *bb;
            if (!mine) continue;
            KlyVec3 nf = kly_v3_cross(kly_v3_sub(p[1], p[0]), kly_v3_sub(p[2], p[0]));
            KlyVec3 seg = kly_v3_sub(x[1], x[0]);
            if (kly_v3_dot(seg, kly_v3_cross(a, nf)) < 0) seg = kly_v3_neg(seg), x[0] = x[1];
            area += 0.5 * kly_v3_dot(a, kly_v3_cross(kly_v3_sub(x[0], c), seg));
        }
    }
    return (float)fabs(area); /* loops share one orientation (the winding's) */
}

/* The characters' skinning (their anim meshes carry centres of rotation:
 * the runtime draws them with it, and the bend correctives are made for
 * it). */
#define CHAR_SKINNING KLY_SKINNING_CENTER_OF_ROTATION

/* skin_posed leaves the axilla correctives out (its hollow measured
 * against the pose without it) */
static bool g_no_axilla;

/* The skin in a pose (CPU reference of the GPU skinning): the secondary
 * motion run once (twist bones, bend weights) unless `raw`, its pose
 * correctives set unless `raw`. */
static void skin_posed(const KlyCharBake *b, const KlyAnimMesh *m, const KlySkeleton *s, const BoneTurn *turns, int n, bool raw,
                       KlySkinningMode mode, KlyVec3 *out, KlyMat4 *models, float *bends, KlyVec3 *nout) {
    uint32_t nb = kly_skeleton_bone_count(s), jb[KLY_CHAR_JOINT_MAX];
    posed_models(s, turns, n, models);
    float *w = kly_calloc(b->morph_count + 1, sizeof(float));
    kly_char_bake_morph_weights(b, w);
    if (!raw) {
        KlyCharSecondary *sec = kly_char_secondary_create(b, KLY_CHAR_REST_IDENTITY, &(KlyCharSecondaryDesc){ .no_legs = true });
        kly_char_secondary_step(sec, models, nb, kly_mat4_identity(), 1.0f / 60.0f);
        float bw[KLY_CHAR_JOINT_BEND_COUNT];
        kly_char_secondary_bend_weights(sec, bw, KLY_CHAR_JOINT_BEND_COUNT);
        for (uint32_t r = 0; r < KLY_CHAR_JOINT_BEND_COUNT; ++r) {
            int32_t mi = kly_char_bake_find_morph(b, kly_char_joint_bend_name(r));
            if (g_no_axilla && strstr(kly_char_joint_bend_name(r), "axilla")) bw[r] = 0;
            if (mi >= 0) w[mi] = bw[r];
            if (bends) bends[r] = bw[r];
        }
        kly_char_secondary_destroy(sec);
    }
    kly_anim_mesh_bind_joints(m, s, jb);
    KlyMat4 *inv = kly_alloc(sizeof(KlyMat4) * nb), *pal = kly_alloc(sizeof(KlyMat4) * nb);
    for (uint32_t j = 0; j < nb; ++j) inv[j] = kly_skeleton_bone(s, j)->rest_model_inverse;
    kly_anim_palette(m, jb, models, inv, kly_mat4_identity(), pal);
    kly_anim_deform(m, w, pal, mode, &(KlyDeformOut){ out, nout, NULL });
    kly_free(inv);
    kly_free(pal);
    kly_free(w);
}

static KlyVec3 model_pos(const KlyMat4 *m, int32_t j) { return kly_v3(m[j].m[12], m[j].m[13], m[j].m[14]); }

/* The index of a bend corrective by name (-1 none). */
static int bend_index(const char *name) {
    for (uint32_t i = 0; i < KLY_CHAR_JOINT_BEND_COUNT; ++i)
        if (!strcmp(kly_char_joint_bend_name(i), name)) return (int)i;
    return -1;
}

/* Bent to each of their correctives' samples (45, 90, 112.5 and 135
 * degrees; each fitted to its body) and between them, the elbow's and the
 * knee's sections across
 * the bend (the plane bisecting the bones) keep their rest area, and so do
 * the limb's sections either side; at a sample its corrective alone is
 * driven, fully. A hand twisted 90 degrees about the forearm, and the
 * forearm itself twisted 90 degrees against the upper arm (a clip keying
 * pronation on the forearm bone), leave the forearm's and the wrist's
 * sections whole (no candy wrapper), and the forearm's skin turns evenly
 * along it (the elbow's end with the upper arm, the wrist's with the
 * hand). A thigh twisted 40 degrees keeps its sections, the inner thigh's
 * too. Measured on bodies across the extremes, against plain linear blend
 * skinning without twist bones or correctives. */
KLY_TEST(character_bends_and_twists_keep_volume) {
    static const struct { const char *p; float v; } bodies[][2] = {
        { { NULL, 0 } }, { { "fat", 1 }, { "fat_arms", 1 } }, { { "muscle", 1 }, { "presentation", 1 } }, { { "presentation", -1 }, { "fat", 0 } },
    };
    static const float angles[] = { 45, 68, 90, 101, 112.5f, 124, 135 };
    float worst_bend = 0, worst_between = 0, worst_twist = 0, lbs_bend = 0, lbs_twist = 0, worst_turn = 0;
    for (size_t bi = 0; bi < KLY_ARRAY_COUNT(bodies); ++bi) {
        KlyCharacter c;
        kly_char_init(&c);
        c.hair.style = KLY_CHAR_HAIR_BALD;
        KlyCharGates g = kly_char_gates_default();
        for (int k = 0; k < 2 && bodies[bi][k].p; ++k) kly_char_set(&c, (uint32_t)kly_char_param_find(bodies[bi][k].p), bodies[bi][k].v, &g);
        KlyCharBaker *bk = bake(&c);
        const KlyCharBake *b = kly_char_baker_result(bk);
        KlySkeleton *s = kly_char_bake_skeleton(b);
        KlyAnimMesh *m = kly_char_bake_anim_mesh(b, "c", 1);
        uint32_t nb = kly_skeleton_bone_count(s), nv = b->vertex_count;
        KlyVec3 *rest = kly_alloc(sizeof(KlyVec3) * nv), *pp = kly_alloc(sizeof(KlyVec3) * nv);
        KlyMat4 *mr = kly_alloc(sizeof(KlyMat4) * nb), *mp = kly_alloc(sizeof(KlyMat4) * nb);
        skin_posed(b, m, s, NULL, 0, false, CHAR_SKINNING, rest, mr, NULL, NULL);
        /* elbow and knee: (bone turned, its parent, its child), the bend's direction (bake frame) */
        /* (the twist bones of the bone above and the bone turned, "" none) */
        static const struct { const char *name, *bone, *up, *down, *up_twist, *twist, *twist2; KlyVec3 toward; float reach; } bends[] = {
            { "elbow", "LeftForeArm", "LeftArm", "LeftHand", "LeftArmTwist", "LeftForeArmTwist", "LeftElbowTwist", { 0, 0, 1 }, 0.11f },
            { "knee", "LeftLeg", "LeftUpLeg", "LeftFoot", "LeftUpLegTwist", "", "", { 0, 0, -1 }, 0.16f },
        };
        for (size_t k = 0; k < KLY_ARRAY_COUNT(bends); ++k) {
            int32_t jt = kly_char_joint_find(bends[k].bone), ju = kly_char_joint_find(bends[k].up), jd = kly_char_joint_find(bends[k].down);
            int ut = kly_char_joint_find(bends[k].up_twist), dt = kly_char_joint_find(bends[k].twist);
            int dt2 = kly_char_joint_find(bends[k].twist2);
            /* each section measures its own limb's skin (a bent limb's other
             * half crosses the plane further out) */
            const int bones[] = { jt, ju, ut, dt, dt2, -1 }, upper[] = { ju, ut, -1 }, lower[] = { jt, dt, dt2, -1 };
            KlyVec3 bj = b->joints_desc[jt].position, be = b->joints_desc[jd].position;
            KlyVec3 h = kly_v3_norm(kly_v3_cross(kly_v3_norm(kly_v3_sub(be, bj)), bends[k].toward));
            /* rest: the sections at the joint and a fifth of each bone away */
            KlyVec3 a0 = model_pos(mr, ju), j0 = model_pos(mr, jt), e0 = model_pos(mr, jd);
            KlyVec3 u0 = kly_v3_norm(kly_v3_sub(j0, a0)), w0 = kly_v3_norm(kly_v3_sub(e0, j0));
            float lu = kly_v3_dist(a0, j0), lw = kly_v3_dist(j0, e0);
            float r_j = skin_section(b, rest, j0, kly_v3_norm(kly_v3_add(u0, w0)), bends[k].reach, bones);
            float r_u = skin_section(b, rest, kly_v3_sub(j0, kly_v3_scale(u0, 0.2f * lu)), u0, bends[k].reach, upper);
            float r_d = skin_section(b, rest, kly_v3_add(j0, kly_v3_scale(w0, 0.2f * lw)), w0, bends[k].reach, lower);
            for (size_t ai = 0; ai < KLY_ARRAY_COUNT(angles); ++ai) {
                BoneTurn t = { bends[k].bone, h, angles[ai] * (KLY_PI / 180.0f) };
                char sname[64];
                snprintf(sname, sizeof sname, "jointBend.L.%s%d", bends[k].name, (int)angles[ai]);
                bool sample = bend_index(sname) >= 0;
                for (int mode = 0; mode < 2; ++mode) {
                    if (!mode && angles[ai] != 90) continue; /* linear blend alone: at 90 for comparison */
                    float bw[KLY_CHAR_JOINT_BEND_COUNT] = { 0 };
                    skin_posed(b, m, s, &t, 1, mode == 0, mode ? CHAR_SKINNING : KLY_SKINNING_LINEAR, pp, mp, bw, NULL);
                    KlyVec3 a1 = model_pos(mp, ju), j1 = model_pos(mp, jt), e1 = model_pos(mp, jd);
                    KlyVec3 u1 = kly_v3_norm(kly_v3_sub(j1, a1)), w1 = kly_v3_norm(kly_v3_sub(e1, j1));
                    float q_j = skin_section(b, pp, j1, kly_v3_norm(kly_v3_add(u1, w1)), bends[k].reach, bones) / r_j;
                    float q_u = skin_section(b, pp, kly_v3_sub(j1, kly_v3_scale(u1, 0.2f * lu)), u1, bends[k].reach, upper) / r_u;
                    float q_d = skin_section(b, pp, kly_v3_add(j1, kly_v3_scale(w1, 0.2f * lw)), w1, bends[k].reach, lower) / r_d;
                    float worst = fmaxf(fabsf(q_j - 1), fmaxf(fabsf(q_u - 1), fabsf(q_d - 1)));
                    fprintf(stderr, "    note: body %u %s at %.0f deg (%s): section across the bend %.3f of rest, either side %.3f / %.3f\n",
                            (unsigned)bi, bends[k].name, angles[ai], mode ? "centres of rotation, twist bones, correctives" : "linear blend alone",
                            q_j, q_u, q_d);
                    if (!mode) {
                        lbs_bend = fmaxf(lbs_bend, worst);
                        continue;
                    }
                    /* up to 112.5 degrees the sections keep their rest's (the
                     * one across the bend, the plane where the limb's halves
                     * meet, may grow a quarter as they press together); past
                     * it the halves are in contact (the forearm on the biceps,
                     * the calf under the thigh), flesh pressed flat and
                     * spread sideways: the measured worst on these bodies is
                     * across 0.80 to 1.43, either side 0.80 (docs/known-issues.md) */
                    bool deep = angles[ai] > 113.0f;
                    KLY_EXPECT(q_j > (deep ? 0.75f : 0.85f) && q_j < (deep ? 1.50f : 1.25f));
                    KLY_EXPECT(fminf(q_u, q_d) > (deep ? 0.75f : 0.90f) && fmaxf(q_u, q_d) < 1.10f);
                    if (sample) {
                        worst_bend = fmaxf(worst_bend, worst);
                        /* its own corrective alone, fully */
                        KLY_EXPECT(bw[bend_index(sname)] > 0.99f);
                        for (size_t o = 0; o < KLY_ARRAY_COUNT(angles); ++o) {
                            char name[64];
                            snprintf(name, sizeof name, "jointBend.L.%s%d", bends[k].name, (int)angles[o]);
                            if (o == ai || bend_index(name) < 0) continue;
                            KLY_EXPECT(bw[bend_index(name)] < 0.01f);
                        }
                    } else {
                        worst_between = fmaxf(worst_between, worst);
                    }
                }
            }
        }
        /* the forearm twisted 90 degrees: by the hand (its twist about the
         * forearm), or by the forearm bone itself against the upper arm */
        {
            int32_t ja = kly_char_joint_find("LeftArm"), jf = kly_char_joint_find("LeftForeArm"), jh = kly_char_joint_find("LeftHand");
            KlyVec3 ax = kly_v3_sub(b->joints_desc[jh].position, b->joints_desc[jf].position);
            KlyVec3 f0 = model_pos(mr, jf), h0 = model_pos(mr, jh), d = kly_v3_norm(kly_v3_sub(h0, f0));
            float len = kly_v3_dist(f0, h0);
            static const float at[4] = { 0.12f, 0.5f, 0.75f, 0.92f };
            const int bones[] = { jf, jh, kly_char_joint_find("LeftForeArmTwist"), kly_char_joint_find("LeftElbowTwist"), -1 };
            (void)ja;
            for (int by = 0; by < 2; ++by) {
                BoneTurn t = { by ? "LeftForeArm" : "LeftHand", ax, 0.5f * KLY_PI };
                for (int mode = 0; mode < 2; ++mode) {
                    skin_posed(b, m, s, &t, 1, mode == 0, mode ? CHAR_SKINNING : KLY_SKINNING_LINEAR, pp, mp, NULL, NULL);
                    float worst = 0, q[4];
                    for (int i = 0; i < 4; ++i) {
                        KlyVec3 c0 = kly_v3_add(f0, kly_v3_scale(d, at[i] * len));
                        q[i] = skin_section(b, pp, c0, d, 0.06f, bones) / skin_section(b, rest, c0, d, 0.06f, bones);
                        worst = fmaxf(worst, fabsf(q[i] - 1));
                    }
                    fprintf(stderr,
                            "    note: body %u %s twisted 90 deg (%s): forearm sections at 12 / 50 / 75 / 92%% %.3f / %.3f / %.3f / %.3f of rest\n",
                            (unsigned)bi, by ? "forearm" : "hand", mode ? "centres of rotation, twist bones" : "linear blend alone", q[0], q[1], q[2],
                            q[3]);
                    if (!mode) {
                        lbs_twist = fmaxf(lbs_twist, worst);
                        continue;
                    }
                    worst_twist = fmaxf(worst_twist, worst);
                    KLY_EXPECT(worst < 0.03f);
                    /* how far the skin turned about the forearm along it: the
                     * vertices at each place, their turn from rest about d
                     * (the forearm keeps its direction under a twist); the
                     * place 6% of the forearm either way (the MakeHuman
                     * forearm's rings lie 2-3 cm apart: on a short forearm
                     * none within 3% of its middle) */
                    float turn[3] = { 0 }, wsum[3] = { 0 };
                    static const float tat[3] = { 0.08f, 0.5f, 0.92f };
                    for (uint32_t v = 0; v < nv; ++v) {
                        KlyVec3 r0 = kly_v3_sub(rest[v], f0);
                        float tt = kly_v3_dot(r0, d) / len;
                        for (int i = 0; i < 3; ++i) {
                            if (fabsf(tt - tat[i]) > 0.06f) continue;
                            KlyVec3 x0 = kly_v3_sub(r0, kly_v3_scale(d, kly_v3_dot(r0, d)));
                            KlyVec3 r1 = kly_v3_sub(pp[v], f0), x1 = kly_v3_sub(r1, kly_v3_scale(d, kly_v3_dot(r1, d)));
                            if (kly_v3_len(x0) < 0.01f || kly_v3_len(x0) > 0.06f || kly_v3_len(x1) < 0.005f) continue;
                            turn[i] += atan2f(kly_v3_dot(kly_v3_cross(x0, x1), d), kly_v3_dot(x0, x1));
                            wsum[i] += 1;
                        }
                    }
                    for (int i = 0; i < 3; ++i) turn[i] = wsum[i] > 0 ? fabsf(turn[i] / wsum[i]) * (180.0f / KLY_PI) : -1;
                    fprintf(stderr, "    note: body %u %s twisted 90 deg: the skin turns %.0f / %.0f / %.0f deg at 8 / 50 / 92%%\n", (unsigned)bi,
                            by ? "forearm" : "hand", turn[0], turn[1], turn[2]);
                    KLY_EXPECT(turn[0] >= 0 && turn[0] < 25);
                    KLY_EXPECT(turn[1] > 30 && turn[1] < 60);
                    KLY_EXPECT(turn[2] > 65);
                    worst_turn = fmaxf(worst_turn, turn[0]);
                }
            }
        }
        /* the thigh twisted 40 degrees about itself: its sections whole
         * (within 14 cm of the bone: a fat thigh's outer skin by the
         * groin lies 12 cm from it) */
        {
            int32_t ju = kly_char_joint_find("LeftUpLeg"), jl = kly_char_joint_find("LeftLeg");
            KlyVec3 ax = kly_v3_sub(b->joints_desc[jl].position, b->joints_desc[ju].position);
            KlyVec3 u0 = model_pos(mr, ju), l0 = model_pos(mr, jl), d = kly_v3_norm(kly_v3_sub(l0, u0));
            float len = kly_v3_dist(u0, l0);
            const int bones[] = { ju, kly_char_joint_find("LeftUpLegTwist"), -1 };
            BoneTurn t = { "LeftUpLeg", ax, 40.0f * (KLY_PI / 180.0f) };
            skin_posed(b, m, s, &t, 1, false, CHAR_SKINNING, pp, mp, NULL, NULL);
            for (int i = 0; i < 3; ++i) {
                KlyVec3 c0 = kly_v3_add(u0, kly_v3_scale(d, (0.3f + 0.2f * (float)i) * len));
                float q = skin_section(b, pp, c0, d, 0.14f, bones) / skin_section(b, rest, c0, d, 0.14f, bones);
                fprintf(stderr, "    note: body %u thigh twisted 40 deg: section at %.0f%% %.3f of rest\n", (unsigned)bi, (30.0f + 20.0f * (float)i), q);
                KLY_EXPECT(fabsf(q - 1) < 0.03f);
            }
        }
        kly_free(rest);
        kly_free(pp);
        kly_free(mr);
        kly_free(mp);
        kly_anim_mesh_destroy(m);
        kly_skeleton_destroy(s);
        kly_char_baker_destroy(bk);
        kly_char_fini(&c);
    }
    fprintf(stderr,
            "    note: worst section change: bends at samples %.3f, between %.3f (linear blend alone at 90 %.3f), twist %.3f (%.3f); the "
            "elbow's end turns %.0f deg at most\n",
            worst_bend, worst_between, lbs_bend, worst_twist, lbs_twist, worst_turn);
}

/* The other bend directions: the arm back (45 degrees), the thigh forward
 * (45, 90, 135) and out to the side (45): each drives its own corrective
 * fully at its sample, and it moves the skin (the hip's on the torso's
 * side of the joint too: the buttock and the groin), leaving the other
 * leg alone. */
KLY_TEST(character_bend_directions_have_correctives) {
    KlyCharacter c;
    kly_char_init(&c);
    c.hair.style = KLY_CHAR_HAIR_BALD;
    c.garments.len = 0;
    KlyCharBaker *bk = bake(&c);
    const KlyCharBake *b = kly_char_baker_result(bk);
    KlySkeleton *s = kly_char_bake_skeleton(b);
    KlyAnimMesh *m = kly_char_bake_anim_mesh(b, "c", 1);
    uint32_t nb = kly_skeleton_bone_count(s), nv = b->vertex_count;
    KlyVec3 *pc = kly_alloc(sizeof(KlyVec3) * nv), *pr = kly_alloc(sizeof(KlyVec3) * nv);
    KlyMat4 *mp = kly_alloc(sizeof(KlyMat4) * nb);
    static const struct { const char *bone, *child, *name; KlyVec3 toward; float deg; } dirs[] = {
        { "LeftArm", "LeftForeArm", "jointBend.L.shoulderBack45", { 0, 0, -1 }, 45 },
        { "LeftUpLeg", "LeftLeg", "jointBend.L.hip45", { 0, 0, 1 }, 45 },
        { "LeftUpLeg", "LeftLeg", "jointBend.L.hip90", { 0, 0, 1 }, 90 },
        { "LeftUpLeg", "LeftLeg", "jointBend.L.hip135", { 0, 0, 1 }, 135 },
        { "LeftUpLeg", "LeftLeg", "jointBend.L.hipOut45", { 1, 0, 0 }, 45 },
    };
    int32_t jhip = kly_char_joint_find("LeftUpLeg"), jhips = kly_char_joint_find("Hips");
    for (size_t i = 0; i < KLY_ARRAY_COUNT(dirs); ++i) {
        int32_t j = kly_char_joint_find(dirs[i].bone), e = kly_char_joint_find(dirs[i].child);
        KLY_REQUIRE(kly_char_bake_find_morph(b, dirs[i].name) >= 0);
        KlyVec3 h = kly_v3_norm(kly_v3_cross(kly_v3_norm(kly_v3_sub(b->joints_desc[e].position, b->joints_desc[j].position)), dirs[i].toward));
        BoneTurn t = { dirs[i].bone, h, dirs[i].deg * (KLY_PI / 180.0f) };
        float bw[KLY_CHAR_JOINT_BEND_COUNT] = { 0 };
        skin_posed(b, m, s, &t, 1, false, CHAR_SKINNING, pc, mp, bw, NULL);
        skin_posed(b, m, s, &t, 1, true, CHAR_SKINNING, pr, mp, NULL, NULL);
        int idx = bend_index(dirs[i].name);
        KLY_REQUIRE(idx >= 0);
        /* the corrective's effect: the skin moved by it, the most on the
         * torso above the hip joint, and on the other leg */
        float most = 0, torso = 0, other = 0;
        uint32_t ov = UINT32_MAX;
        KlyVec3 hp = model_pos(mp, jhip);
        for (uint32_t v = 0; v < nv; ++v) {
            float dd = kly_v3_dist(pc[v], pr[v]);
            most = fmaxf(most, dd);
            if (j == jhip && pr[v].y > hp.y + 0.005f && fabsf(pr[v].x - hp.x) < 0.08f && top_joint(b, v) == jhips) torso = fmaxf(torso, dd);
            /* the other (right) leg by its rest place: the posed skin
             * faces -Z (the root's turn), the bent leg's own thigh on -X */
            KlyVec3 q = b->positions[v], hr = b->joints_desc[jhip].position;
            if (j == jhip && q.x < -0.03f && q.y < hr.y - 0.1f && dd > other) other = dd, ov = v;
        }
        /* (where the other leg's worst vertex is: at rest, posed with and
         * without the secondary motion, its strongest bone) */
        if (ov != UINT32_MAX && other >= 1e-4f) {
            KlyVec3 q0 = b->positions[ov];
            int tj = top_joint(b, ov);
            fprintf(stderr, "    note: %s: the other leg's worst vertex %u at rest (%.3f, %.3f, %.3f), raw (%.3f, %.3f, %.3f), with the secondary (%.3f, %.3f, %.3f), on %s\n",
                    dirs[i].name, (unsigned)ov, (double)q0.x, (double)q0.y, (double)q0.z, (double)pr[ov].x, (double)pr[ov].y, (double)pr[ov].z,
                    (double)pc[ov].x, (double)pc[ov].y, (double)pc[ov].z, b->joints_desc[tj].name);
        }
        fprintf(stderr, "    note: %s at %.0f deg: weight %.3f, the skin moved up to %.1f mm (the torso above the hip %.1f, the other leg %.2f)\n",
                dirs[i].name, dirs[i].deg, bw[idx], most * 1e3f, torso * 1e3f, other * 1e3f);
        KLY_EXPECT(bw[idx] > 0.99f);
        KLY_EXPECT(most > 0.001f);
        if (j == jhip) KLY_EXPECT(torso > 0.0005f && other < 1e-4f);
    }
    kly_free(pc);
    kly_free(pr);
    kly_free(mp);
    kly_anim_mesh_destroy(m);
    kly_skeleton_destroy(s);
    kly_char_baker_destroy(bk);
    kly_char_fini(&c);
}

/* ---- raised arms ---- */

/* Each skin vertex's region: 1 the left arm (most of its weight on the
 * upper arm and forearm), 2 the torso (hips, spine, neck), else 0. */
static void arm_torso_regions(const KlyCharBake *b, uint8_t *cls) {
    int32_t skin = kly_char_bake_find_material(b, "skin");
    const char *arm[] = { "LeftArm", "LeftArmTwist", "LeftForeArm", "LeftForeArmTwist", "LeftElbowTwist" };
    const char *torso[] = { "Hips", "Spine", "Spine1", "Spine2", "Neck" };
    int32_t ja[5], jt[5];
    for (int i = 0; i < 5; ++i) ja[i] = kly_char_joint_find(arm[i]);
    for (int i = 0; i < 5; ++i) jt[i] = kly_char_joint_find(torso[i]);
    memset(cls, 0, b->vertex_count);
    for (uint32_t sm = 0; sm < b->submesh_count; ++sm) {
        if ((int32_t)b->submeshes[sm].material != skin) continue;
        for (uint32_t i = b->submeshes[sm].first_index; i < b->submeshes[sm].first_index + b->submeshes[sm].index_count; ++i) {
            uint32_t v = b->indices[i];
            float wa = 0, wt = 0;
            for (int k = 0; k < 4; ++k) {
                int j = b->joints[v][k];
                for (int q = 0; q < 5; ++q) wa += j == ja[q] ? b->weights[v][k] : 0.0f;
                for (int q = 0; q < 5; ++q) wt += j == jt[q] ? b->weights[v][k] : 0.0f;
            }
            cls[v] = wa > 0.9f ? 1 : wt > 0.9f ? 2 : 0;
        }
    }
}

/* The torso skin's winding number about q (its triangles whose vertices
 * all lie on the torso, cls 2): about 1 inside the torso, 0 outside (the
 * arm, neck and leg openings make it fractional only near them). */
static float torso_winding(const KlyCharBake *b, const KlyVec3 *p, const uint8_t *cls, KlyVec3 q) {
    int32_t skin = kly_char_bake_find_material(b, "skin");
    double w = 0;
    for (uint32_t sm = 0; sm < b->submesh_count; ++sm) {
        if ((int32_t)b->submeshes[sm].material != skin) continue;
        const uint32_t *ix = b->indices + b->submeshes[sm].first_index;
        for (uint32_t t = 0; t + 2 < b->submeshes[sm].index_count; t += 3) {
            if (cls[ix[t]] != 2 || cls[ix[t + 1]] != 2 || cls[ix[t + 2]] != 2) continue;
            KlyVec3 a = kly_v3_sub(p[ix[t]], q), c = kly_v3_sub(p[ix[t + 1]], q), d = kly_v3_sub(p[ix[t + 2]], q);
            double la = kly_v3_len(a), lc = kly_v3_len(c), ld = kly_v3_len(d);
            double num = kly_v3_dot(a, kly_v3_cross(c, d));
            double den = la * lc * ld + kly_v3_dot(a, c) * ld + kly_v3_dot(c, d) * la + kly_v3_dot(d, a) * lc;
            w += 2.0 * atan2(num, den);
        }
    }
    return (float)(w / (4.0 * KLY_PI));
}

/* Deepest point of the arm's skin inside the torso's: each arm vertex
 * near the torso (within 6 cm of a torso vertex) that the torso's skin
 * winds round (a real inside test: the old one, signed by the nearest
 * torso vertex's normal, counted the inner arm under a child's chest's
 * curve as inside), by its distance to the nearest torso vertex. */
static float arm_penetration(const KlyCharBake *b, const KlyVec3 *p, const uint8_t *cls, uint32_t nv) {
    float worst = 0;
    for (uint32_t v = 0; v < nv; ++v) {
        if (cls[v] != 1) continue;
        float best = 0.06f * 0.06f;
        for (uint32_t q = 0; q < nv; ++q) {
            if (cls[q] != 2) continue;
            float d = kly_v3_len2(kly_v3_sub(p[v], p[q]));
            if (d < best) best = d;
        }
        if (best >= 0.06f * 0.06f) continue;
        if (fabsf(torso_winding(b, p, cls, p[v])) > 0.5f) worst = fmaxf(worst, sqrtf(best));
    }
    return worst;
}

/* Signed volume of the body's closed surface (the skin and the mouth's
 * interior) about o. */
static double body_volume(const KlyCharBake *b, const KlyVec3 *p, KlyVec3 o) {
    int32_t skin = kly_char_bake_find_material(b, "skin"), mouth = kly_char_bake_find_material(b, "mouth");
    double vol = 0;
    for (uint32_t sm = 0; sm < b->submesh_count; ++sm) {
        int32_t mt = (int32_t)b->submeshes[sm].material;
        if (mt != skin && mt != mouth) continue;
        const uint32_t *ix = b->indices + b->submeshes[sm].first_index;
        for (uint32_t t = 0; t + 2 < b->submeshes[sm].index_count; t += 3) {
            KlyVec3 a = kly_v3_sub(p[ix[t]], o), c = kly_v3_sub(p[ix[t + 1]], o), d = kly_v3_sub(p[ix[t + 2]], o);
            vol += kly_v3_dot(a, kly_v3_cross(c, d)) / 6.0;
        }
    }
    return vol;
}

/* An arm raised to the side (90 degrees), forward (90) and overhead (170)
 * on every gallery body and the extremes: the clavicle rises with it (the
 * shoulder rhythm: none at rest or lowered, some 8 degrees at 90, some 30
 * overhead), the arm keeps the direction the pose gave it, its skin stays
 * out of the torso's at the armpit, the body keeps its volume and the
 * upper arm its sections (no collapsing shoulder, no candy wrapper). The
 * armpit is a hollow between its folds, not the skinning's smooth web:
 * the axilla corrective draws its skin into the armpit (deepest at least
 * 3.5 mm at 90 degrees, 4 overhead, on a child too), and leaves the chest and the back
 * beyond the folds alone. */
KLY_TEST(character_raised_arms_keep_the_shoulder) {
    static const struct { const char *p; float v; } extremes[][2] = {
        { { "fat", 1 }, { "fat_arms", 1 } }, { { "muscle", 1 }, { "presentation", 1 } }, { { "presentation", -1 }, { "shoulder_width", 1 } },
    };
    static const struct { const char *name; KlyVec3 dir; float rise_lo, rise_hi; } poses[] = {
        { "side 90", { 1, 0, 0 }, 5, 15 },
        { "front 90", { 0, 0, 1 }, 5, 20 },
        { "overhead 170", { 0.17365f, 0.98481f, 0 }, 25, 40 },
    };
    float worst_pen = 0, worst_vol = 0, worst_sec = 0, worst_hollow = 1;
    int nbodies = GALLERY_COUNT + (int)KLY_ARRAY_COUNT(extremes);
    for (int bi = 0; bi < nbodies; ++bi) {
        KlyCharacter c;
        KlyCharGates g = kly_char_gates_default();
        if (bi < GALLERY_COUNT) {
            gallery_character(bi, &c);
        } else {
            kly_char_init(&c);
            for (int k = 0; k < 2; ++k)
                kly_char_set(&c, (uint32_t)kly_char_param_find(extremes[bi - GALLERY_COUNT][k].p), extremes[bi - GALLERY_COUNT][k].v, &g);
        }
        c.hair.style = KLY_CHAR_HAIR_BALD;
        c.hair.facial = KLY_CHAR_FACIAL_NONE;
        c.garments.len = 0;
        KlyCharBaker *bk = bake(&c);
        const KlyCharBake *b = kly_char_baker_result(bk);
        KlySkeleton *s = kly_char_bake_skeleton(b);
        KlyAnimMesh *m = kly_char_bake_anim_mesh(b, "c", 1);
        uint32_t nb = kly_skeleton_bone_count(s), nv = b->vertex_count;
        KlyVec3 *rest = kly_alloc(sizeof(KlyVec3) * nv), *pp = kly_alloc(sizeof(KlyVec3) * nv), *nn = kly_alloc(sizeof(KlyVec3) * nv);
        KlyMat4 *mr = kly_alloc(sizeof(KlyMat4) * nb), *mp = kly_alloc(sizeof(KlyMat4) * nb);
        uint8_t *cls = kly_alloc(nv);
        arm_torso_regions(b, cls);
        skin_posed(b, m, s, NULL, 0, false, CHAR_SKINNING, rest, mr, NULL, NULL);
        int32_t jsh = kly_char_joint_find("LeftShoulder"), jarm = kly_char_joint_find("LeftArm"), jfa = kly_char_joint_find("LeftForeArm");
        int32_t jtw = kly_char_joint_find("LeftArmTwist");
        KlyVec3 d0 = kly_v3_norm(kly_v3_sub(b->joints_desc[jfa].position, b->joints_desc[jarm].position));
        KlyVec3 c0 = kly_v3_sub(model_pos(mr, jarm), model_pos(mr, jsh));
        float el0 = atan2f(c0.y, sqrtf(c0.x * c0.x + c0.z * c0.z));
        double v0 = body_volume(b, rest, model_pos(mr, jarm));
        float ua = kly_v3_dist(model_pos(mr, jarm), model_pos(mr, jfa));
        const int upper[] = { jarm, jtw, -1 };
        float sec0[2];
        /* (the skeleton's model frame: the bake's turned by the root) */
        KlyVec3 d0m = kly_v3_norm(kly_mat4_mul_dir(mr[0], d0));
        for (int k = 0; k < 2; ++k)
            sec0[k] = skin_section(b, rest, kly_v3_add(model_pos(mr, jarm), kly_v3_scale(d0m, (0.25f + 0.25f * (float)k) * ua)), d0m, 0.1f, upper);
        /* lowered (the lineup's stance): the clavicle stays */
        {
            BoneTurn t = { "LeftArm", { 0, 0, 1 }, -0.62f };
            skin_posed(b, m, s, &t, 1, false, CHAR_SKINNING, pp, mp, NULL, NULL);
            KLY_EXPECT(memcmp(&mp[jsh], &mr[jsh], sizeof(KlyMat4)) == 0);
        }
        for (size_t pi = 0; pi < KLY_ARRAY_COUNT(poses); ++pi) {
            KlyVec3 d = kly_v3_norm(poses[pi].dir), ax = kly_v3_cross(d0, d);
            BoneTurn t = { "LeftArm", kly_v3_norm(ax), acosf(fminf(fmaxf(kly_v3_dot(d0, d), -1.0f), 1.0f)) };
            skin_posed(b, m, s, &t, 1, false, CHAR_SKINNING, pp, mp, NULL, nn);
            KlyVec3 c1 = kly_v3_sub(model_pos(mp, jarm), model_pos(mp, jsh));
            float rise = (atan2f(c1.y, sqrtf(c1.x * c1.x + c1.z * c1.z)) - el0) * (180.0f / KLY_PI);
            KlyVec3 d1 = kly_v3_norm(kly_v3_sub(model_pos(mp, jfa), model_pos(mp, jarm)));
            float pen = arm_penetration(b, pp, cls, nv);
            float vr = (float)(body_volume(b, pp, model_pos(mp, jarm)) / v0);
            float sec[2];
            for (int k = 0; k < 2; ++k)
                sec[k] = skin_section(b, pp, kly_v3_add(model_pos(mp, jarm), kly_v3_scale(d1, (0.25f + 0.25f * (float)k) * ua)), d1, 0.1f,
                                      upper) /
                         sec0[k];
            fprintf(stderr,
                    "    note: body %d arm %s: clavicle up %.1f deg, shoulder joint up %.1f mm; arm in the torso %.2f mm; volume %.4f of "
                    "rest; upper arm sections %.3f / %.3f\n",
                    bi, poses[pi].name, rise, (model_pos(mp, jarm).y - model_pos(mr, jarm).y) * 1e3f, pen * 1e3f, vr, sec[0], sec[1]);
            KLY_EXPECT(kly_v3_dot(d1, kly_v3_norm(kly_mat4_mul_dir(mr[0], d))) > 0.9999f);
            KLY_EXPECT(rise > poses[pi].rise_lo && rise < poses[pi].rise_hi);
            KLY_EXPECT(pen < 0.004f);
            KLY_EXPECT(fabsf(vr - 1.0f) < 0.03f);
            KLY_EXPECT(fabsf(sec[0] - 1.0f) < 0.15f && fabsf(sec[1] - 1.0f) < 0.15f);
            /* the hollow: how far the axilla corrective draws the skin in
             * (along the skin's normal without it), and how far from the
             * joint it reaches */
            {
                KlyVec3 *pw = kly_alloc(sizeof(KlyVec3) * nv), *nw = kly_alloc(sizeof(KlyVec3) * nv);
                g_no_axilla = true;
                skin_posed(b, m, s, &t, 1, false, CHAR_SKINNING, pw, mp, NULL, nw);
                g_no_axilla = false;
                KlyVec3 pj = model_pos(mp, jarm);
                float deep = 0, far = 0;
                for (uint32_t v = 0; v < nv; ++v) {
                    float in = kly_v3_dot(kly_v3_sub(pw[v], pp[v]), nw[v]);
                    if (in > deep) deep = in;
                    if (kly_v3_dist(pw[v], pp[v]) > 0.0005f) far = fmaxf(far, kly_v3_dist(pw[v], pj));
                }
                fprintf(stderr, "    note: body %d arm %s: the armpit's hollow %.1f mm deep, reaching %.0f mm from the joint\n", bi,
                        poses[pi].name, deep * 1e3f, far * 1e3f);
                KLY_EXPECT(deep > (pi == 2 ? 0.004f : 0.0035f));
                KLY_EXPECT(far < 0.26f);
                worst_hollow = fminf(worst_hollow, deep);
                kly_free(pw);
                kly_free(nw);
            }
            worst_pen = fmaxf(worst_pen, pen);
            worst_vol = fmaxf(worst_vol, fabsf(vr - 1.0f));
            worst_sec = fmaxf(worst_sec, fmaxf(fabsf(sec[0] - 1.0f), fabsf(sec[1] - 1.0f)));
        }
        kly_free(cls);
        kly_free(rest);
        kly_free(pp);
        kly_free(nn);
        kly_free(mr);
        kly_free(mp);
        kly_anim_mesh_destroy(m);
        kly_skeleton_destroy(s);
        kly_char_baker_destroy(bk);
        kly_char_fini(&c);
    }
    fprintf(stderr,
            "    note: raised arms, worst: arm in the torso %.2f mm, volume change %.2f%%, upper arm section change %.1f%%, the armpit's "
            "hollow %.1f mm\n",
            worst_pen * 1e3f, worst_vol * 100.0f, worst_sec * 100.0f, worst_hollow * 1e3f);
}

KLY_TEST(character_hair_strands_simulate) {
    KlyCharacter c;
    kly_char_init(&c);
    c.hair.style = KLY_CHAR_HAIR_LONG;
    c.hair.length = 1.0f;
    KlyCharBaker *bk = bake(&c);
    const KlyCharBake *b = kly_char_baker_result(bk);
    KLY_REQUIRE(b->strand_count > 0);
    KlySkeleton *s = kly_char_bake_skeleton(b);
    uint32_t nb = kly_skeleton_bone_count(s);
    KlyMat4 *r1 = kly_alloc(sizeof(KlyMat4) * nb), *r2 = kly_alloc(sizeof(KlyMat4) * nb);
    float lag, settle, stretch, inside, lag2, settle2, stretch2, inside2;
    run_hair(b, s, r1, &lag, &settle, &stretch, &inside);
    run_hair(b, s, r2, &lag2, &settle2, &stretch2, &inside2);
    fprintf(stderr, "    note: hair: %u strands, tip lag %.1f mm, settled %.1f mm off its style, stretch %.3f%%, %.1f mm into the body\n",
            b->strand_count, lag * 1e3, settle * 1e3, stretch * 100, inside * 1e3);
    KLY_EXPECT(lag > 0.01f);
    KLY_EXPECT(settle < 0.03f);
    KLY_EXPECT(stretch < 0.01f);
    KLY_EXPECT(inside < 0.004f);
    KLY_EXPECT(memcmp(r1, r2, sizeof(KlyMat4) * nb) == 0);
    /* an arm raised with the forearm behind the head, in the hair: the
     * strands rest on the arm's capsules instead of passing through */
    static const BoneTurn arm[] = { { "LeftArm", { 0, 0, 1 }, 1.6f }, { "LeftForeArm", { 1, 0, 0 }, -1.8f } };
    float lag3, settle3, stretch3, inside3;
    run_hair_posed(b, s, arm, 2, r1, &lag3, &settle3, &stretch3, &inside3);
    fprintf(stderr, "    note: hair over a raised arm: %.1f mm into the body or the arm\n", inside3 * 1e3);
    KLY_EXPECT(inside3 < 0.004f);
    kly_free(r1);
    kly_free(r2);
    kly_skeleton_destroy(s);
    kly_char_baker_destroy(bk);
    kly_char_fini(&c);
}

/* Shell styles spring: a bun swings on its guide, afro puffs and bantu
 * knots on theirs (one each) and a coily cap's outer layer lags, all
 * settling back. */
KLY_TEST(character_hair_shells_spring) {
    static const int styles[4] = { KLY_CHAR_HAIR_BUN, KLY_CHAR_HAIR_COILY, KLY_CHAR_HAIR_PUFFS, KLY_CHAR_HAIR_BANTU_KNOTS };
    static const char *const names[4] = { "bun", "coily", "afro puffs", "bantu knots" };
    for (int k = 0; k < 4; ++k) {
        KlyCharacter c;
        kly_char_init(&c);
        c.hair.style = styles[k];
        KlyCharBaker *bk = bake(&c);
        const KlyCharBake *b = kly_char_baker_result(bk);
        KLY_REQUIRE(b->strand_count > 0);
        KlySkeleton *s = kly_char_bake_skeleton(b);
        uint32_t nb = kly_skeleton_bone_count(s);
        KlyMat4 *r1 = kly_alloc(sizeof(KlyMat4) * nb);
        float lag, settle, stretch, inside;
        run_hair(b, s, r1, &lag, &settle, &stretch, &inside);
        fprintf(stderr, "    note: %s: %u guides, tip lag %.1f mm, settled %.1f mm off its style\n", names[k], b->strand_count,
                lag * 1e3, settle * 1e3);
        if (k == 2) KLY_EXPECT_EQ_INT(b->strand_count, 2);  /* a guide per puff */
        if (k == 3) KLY_EXPECT(b->strand_count >= 8u);       /* and per knot */
        if (k >= 2) {
            /* the puffs' and knots' vertices ride their guides (their bases
             * by the scalp stay on the head) */
            uint32_t on = 0, total = 0;
            for (uint32_t v = 0; v < b->vertex_count; ++v) {
                bool rig = false;
                for (int q = 0; q < 4; ++q) rig = rig || (b->weights[v][q] > 0 && b->joints[v][q] >= b->strands[0].first_joint);
                on += rig, total++;
            }
            fprintf(stderr, "    note: %s: %u vertices on the guides\n", names[k], on);
            KLY_EXPECT(on > 200u && on < total);
        }
        KLY_EXPECT(lag > 0.001f);
        KLY_EXPECT(settle < 0.01f);
        KLY_EXPECT(stretch < 0.01f);
        if (k == 1) {
            /* the sculpted mass's vertices blend the nearest guides:
             * neighbouring vertices' strand weights differ little (no seams
             * between the guides' patches, where one vertex rode one guide
             * fully and its neighbour another) */
            int32_t hair = kly_char_bake_find_material(b, "hair.locks");
            KLY_REQUIRE(hair >= 0);
            float worst = 0;
            uint32_t blended = 0, shell = 0;
            for (uint32_t sm = 0; sm < b->submesh_count; ++sm) {
                if ((int32_t)b->submeshes[sm].material != hair) continue;
                for (uint32_t i = b->submeshes[sm].first_index; i + 2 < b->submeshes[sm].first_index + b->submeshes[sm].index_count; i += 3)
                    for (int e = 0; e < 3; ++e) {
                        uint32_t va = b->indices[i + e], vb = b->indices[i + (e + 1) % 3];
                        /* per guide (a guide's bones together: moving along one
                         * guide from bone to bone is no seam) */
                        float wa[32] = { 0 }, wb[32] = { 0 };
                        for (int q = 0; q < 4; ++q) {
                            uint32_t jv[2] = { b->joints[va][q], b->joints[vb][q] };
                            for (int z = 0; z < 2; ++z)
                                for (uint32_t g = 0; g < b->strand_count && g < 32; ++g)
                                    if (jv[z] >= b->strands[g].first_joint && jv[z] < b->strands[g].first_joint + b->strands[g].joint_count)
                                        (z ? wb : wa)[g] += z ? b->weights[vb][q] : b->weights[va][q];
                        }
                        /* how the guides share each vertex (where both ride them) */
                        float sa = 0, sb = 0, d = 0;
                        uint32_t nza = 0;
                        for (uint32_t j = 0; j < 32; ++j) sa += wa[j], sb += wb[j], nza += wa[j] > 0.01f;
                        for (uint32_t j = 0; j < 32 && sa > 0.2f && sb > 0.2f; ++j) d += fabsf(wa[j] / sa - wb[j] / sb);
                        worst = fmaxf(worst, d);
                        if (e == 0) shell++, blended += nza >= 2;
                    }
            }
            fprintf(stderr, "    note: coily shell: %u of %u vertices blend two or more guides; neighbours' shares of the guides differ by %.2f at most (2: one guide each)\n",
                    blended, shell, (double)worst);
            KLY_EXPECT(blended > shell / 4);
            KLY_EXPECT(worst < 1.5f); /* riding one guide fully, the neighbour another: 2 */
        }
        kly_free(r1);
        kly_skeleton_destroy(s);
        kly_char_baker_destroy(bk);
        kly_char_fini(&c);
    }
}

/* A full beard's mass under the chin rests on the neck and chest: its
 * lowest vertices are skinned mostly to Neck and Spine2, not the jaw, so
 * an open jaw doesn't swing them off the throat. */
KLY_TEST(character_beard_hangs_from_the_neck) {
    KlyCharacter c;
    kly_char_init(&c);
    c.hair.facial = KLY_CHAR_FACIAL_FULL_BEARD;
    c.hair.style = KLY_CHAR_HAIR_BALD; /* (its locks the beard's only) */
    KlyCharBaker *bk = bake(&c);
    const KlyCharBake *b = kly_char_baker_result(bk);
    int32_t neck = -1, chest = -1, jaw = -1, head = -1;
    for (uint32_t j = 0; j < b->joint_count; ++j) {
        if (!strcmp(b->joints_desc[j].name, "Neck")) neck = (int32_t)j;
        if (!strcmp(b->joints_desc[j].name, "Spine2")) chest = (int32_t)j;
        if (!strcmp(b->joints_desc[j].name, "Jaw")) jaw = (int32_t)j;
        if (!strcmp(b->joints_desc[j].name, "Head")) head = (int32_t)j;
    }
    KLY_REQUIRE(neck >= 0 && chest >= 0 && jaw >= 0 && head >= 0);
    int32_t lm = kly_char_bake_find_material(b, "hair.locks");
    KLY_REQUIRE(lm >= 0);
    float chin_y = b->joints_desc[jaw].position.y; /* (below the jaw's pivot) */
    float lowest = 1e9f;
    for (uint32_t sm = 0; sm < b->submesh_count; ++sm) {
        if ((int32_t)b->submeshes[sm].material != lm) continue;
        for (uint32_t i = b->submeshes[sm].first_index; i < b->submeshes[sm].first_index + b->submeshes[sm].index_count; ++i)
            lowest = fminf(lowest, b->positions[b->indices[i]].y);
    }
    KLY_REQUIRE(lowest < chin_y);
    uint32_t low = 0, on_neck = 0;
    float worst_jaw = 0;
    for (uint32_t sm = 0; sm < b->submesh_count; ++sm) {
        if ((int32_t)b->submeshes[sm].material != lm) continue;
        for (uint32_t i = b->submeshes[sm].first_index; i < b->submeshes[sm].first_index + b->submeshes[sm].index_count; ++i) {
            uint32_t v = b->indices[i];
            if (b->positions[v].y > lowest + 0.006f) continue;
            float wn = 0, wj = 0;
            for (int q = 0; q < 4; ++q) {
                if (b->joints[v][q] == (uint16_t)neck || b->joints[v][q] == (uint16_t)chest) wn += b->weights[v][q];
                if (b->joints[v][q] == (uint16_t)jaw || b->joints[v][q] == (uint16_t)head) wj += b->weights[v][q];
            }
            low++, on_neck += wn > 0.6f;
            worst_jaw = fmaxf(worst_jaw, wj);
        }
    }
    fprintf(stderr, "    note: full beard: %u of its %u lowest corners mostly on the neck and chest, the jaw's and head's share %.2f at most\n", on_neck, low,
            (double)worst_jaw);
    KLY_EXPECT(low > 0 && on_neck * 10 >= low * 9);
    KLY_EXPECT(worst_jaw < 0.3f);
    kly_char_baker_destroy(bk);
    kly_char_fini(&c);
}

/* The hair's state carries over to the next bake (re-seated on its strand
 * lengths, not reset) and round-trips through its save bytes exactly. */
KLY_TEST(character_hair_state_carries_over_and_saves) {
    KlyCharacter c;
    kly_char_init(&c);
    c.hair.style = KLY_CHAR_HAIR_LONG;
    c.hair.length = 1.0f;
    KlyCharBaker *bk = bake(&c), *bk2;
    const KlyCharBake *b = kly_char_baker_result(bk);
    KlySkeleton *s = kly_char_bake_skeleton(b);
    uint32_t nb = kly_skeleton_bone_count(s);
    KlyMat4 *rest = kly_alloc(sizeof(KlyMat4) * nb), *m1 = kly_alloc(sizeof(KlyMat4) * nb), *m2 = kly_alloc(sizeof(KlyMat4) * nb);
    posed_models(s, NULL, 0, rest);
    KlyCharSecondary *a = kly_char_secondary_create(b, KLY_CHAR_REST_IDENTITY, &(KlyCharSecondaryDesc){ .no_legs = true });
    float x = 0;
    for (int t = 0; t < 20; ++t) {
        x += 2.0f / 60.0f;
        memcpy(m1, rest, sizeof(KlyMat4) * nb);
        kly_char_secondary_step(a, m1, nb, kly_mat4_translate(kly_v3(x, 0, 0)), 1.0f / 60.0f);
    }
    /* save bytes: a fresh secondary of the same bake continues bit for bit */
    KlyBinWriter w = { 0 };
    kly_char_secondary_save(a, &w);
    KlyCharSecondary *c2 = kly_char_secondary_create(b, KLY_CHAR_REST_IDENTITY, &(KlyCharSecondaryDesc){ .no_legs = true });
    KlyBinReader r = kly_bin_reader(w.bytes.data, w.bytes.len);
    KLY_EXPECT(kly_char_secondary_load(c2, &r));
    fprintf(stderr, "    note: hair state %u bytes for %u strands\n", w.bytes.len, b->strand_count);
    memcpy(m1, rest, sizeof(KlyMat4) * nb);
    memcpy(m2, rest, sizeof(KlyMat4) * nb);
    KlyMat4 world = kly_mat4_translate(kly_v3(x, 0, 0));
    kly_char_secondary_step(a, m1, nb, world, 1.0f / 60.0f);
    kly_char_secondary_step(c2, m2, nb, world, 1.0f / 60.0f);
    KLY_EXPECT(memcmp(m1, m2, sizeof(KlyMat4) * nb) == 0);
    kly_bin_free(&w);
    /* a re-bake (a skeletal slider below the head): the hair goes on from where it was */
    c.shape.hip_width = 0.6f;
    bk2 = bake(&c);
    const KlyCharBake *b2 = kly_char_baker_result(bk2);
    KLY_REQUIRE(b2->strand_count == b->strand_count);
    KlySkeleton *s2 = kly_char_bake_skeleton(b2);
    KlyMat4 *rest2 = kly_alloc(sizeof(KlyMat4) * nb), *m3 = kly_alloc(sizeof(KlyMat4) * nb), *m4 = kly_alloc(sizeof(KlyMat4) * nb);
    posed_models(s2, NULL, 0, rest2);
    KlyCharSecondary *d = kly_char_secondary_create(b2, KLY_CHAR_REST_IDENTITY, &(KlyCharSecondaryDesc){ .no_legs = true });
    KlyCharSecondary *e = kly_char_secondary_create(b2, KLY_CHAR_REST_IDENTITY, &(KlyCharSecondaryDesc){ .no_legs = true });
    KLY_EXPECT(kly_char_secondary_take_state(d, a));
    memcpy(m3, rest2, sizeof(KlyMat4) * nb);
    memcpy(m4, rest2, sizeof(KlyMat4) * nb);
    kly_char_secondary_step(d, m3, nb, world, 1.0f / 60.0f);
    kly_char_secondary_step(e, m4, nb, world, 1.0f / 60.0f); /* reset: at rest */
    const KlyCharStrand *st = &b->strands[b->strand_count / 2];
    uint32_t tip = st->first_joint + st->joint_count - 1, head = (uint32_t)kly_skeleton_find(s, "Head");
    /* against the old bake's own next step, relative to the head */
    memcpy(m2, rest, sizeof(KlyMat4) * nb);
    kly_char_secondary_step(a, m2, nb, world, 1.0f / 60.0f);
    KlyVec3 was = kly_v3_sub(p_of(m2[tip]), p_of(m2[head]));
    float carried = kly_v3_dist(kly_v3_sub(p_of(m3[tip]), p_of(m3[head])), was);
    float reset = kly_v3_dist(kly_v3_sub(p_of(m4[tip]), p_of(m4[head])), was);
    fprintf(stderr, "    note: re-bake: hair tip %.1f mm from where the old bake's hair goes (%.1f mm when reset)\n", carried * 1e3, reset * 1e3);
    KLY_EXPECT(carried < 0.5f * reset);
    /* a style with other strands doesn't take it */
    c.hair.style = KLY_CHAR_HAIR_BALD;
    KlyCharBaker *bk3 = bake(&c);
    KlyCharSecondary *f = kly_char_secondary_create(kly_char_baker_result(bk3), KLY_CHAR_REST_IDENTITY, NULL);
    KLY_EXPECT(!kly_char_secondary_take_state(f, a));
    kly_char_secondary_destroy(f);
    kly_char_baker_destroy(bk3);
    kly_char_secondary_destroy(a);
    kly_char_secondary_destroy(c2);
    kly_char_secondary_destroy(d);
    kly_char_secondary_destroy(e);
    kly_free(rest);
    kly_free(rest2);
    kly_free(m1);
    kly_free(m2);
    kly_free(m3);
    kly_free(m4);
    kly_skeleton_destroy(s);
    kly_skeleton_destroy(s2);
    kly_char_baker_destroy(bk);
    kly_char_baker_destroy(bk2);
    kly_char_fini(&c);
}

/* Live shape morphs and the hair: sliders that only change live weights
 * (a fuller body, thicker neck and arms, wider ribcage) move the strand
 * rig's rest, the strands' cards and the colliders with them, so hair
 * settled on the live body stays outside it and lands where a re-bake at
 * the same values puts it. The same secondary with its live weights at 0
 * (the colliders and styled shape of the bake alone, how live shapes used
 * to leave the hair) is measured for comparison. */
typedef struct HairRest {
    KlyVec3 p[KLY_CHAR_JOINT_MAX]; /* strand joints after settling, model space */
    float inside;                  /* deepest strand joint inside the re-bake's colliders */
} HairRest;

static void hair_settle(const KlyCharBake *b, const KlyCharBake *ref, bool unweighted, HairRest *out) {
    KlySkeleton *s = kly_char_bake_skeleton(b);
    uint32_t nb = kly_skeleton_bone_count(s);
    KlyMat4 *rest = kly_alloc(sizeof(KlyMat4) * nb), *mm = kly_alloc(sizeof(KlyMat4) * nb);
    posed_models(s, NULL, 0, rest);
    KlyCharSecondary *sec = kly_char_secondary_create(b, KLY_CHAR_REST_IDENTITY, &(KlyCharSecondaryDesc){ .no_legs = true });
    if (unweighted) {
        float *w = kly_calloc(b->morph_count + 1, sizeof(float));
        kly_char_secondary_set_morph_weights(sec, w, b->morph_count);
        kly_free(w);
    }
    for (int t = 0; t < 240; ++t) {
        memcpy(mm, rest, sizeof(KlyMat4) * nb);
        kly_char_secondary_step(sec, mm, nb, kly_mat4_identity(), 1.0f / 60.0f);
    }
    out->inside = 0;
    /* each joint where its skinning puts its rest (the live shapes' deltas
     * blended in: the rest the bones turn from and the strand vertices are
     * skinned with) */
    for (uint32_t j = 0; j < nb && j < KLY_CHAR_JOINT_MAX; ++j) {
        KlyVec3 q = b->joints_desc[j].position;
        for (uint32_t m = 0; !unweighted && m < b->morph_count; ++m)
            if (b->morphs[m].joint_deltas) q = kly_v3_add(q, kly_v3_scale(b->morphs[m].joint_deltas[j], b->morphs[m].weight));
        out->p[j] = kly_mat4_mul_point(kly_mat4_mul(mm[j], b->joints_desc[j].inverse_bind), q);
    }
    /* against the re-bake's body: its colliders at rest */
    KlySkeleton *rs = kly_char_bake_skeleton(ref);
    KlyMat4 *rr = kly_alloc(sizeof(KlyMat4) * kly_skeleton_bone_count(rs));
    posed_models(rs, NULL, 0, rr);
    for (uint32_t ss = 0; ss < b->strand_count; ++ss)
        for (uint32_t k = 1; k < b->strands[ss].joint_count; ++k) {
            KlyVec3 p = out->p[b->strands[ss].first_joint + k];
            for (uint32_t ci = 0; ci < ref->collider_count; ++ci) {
                const KlyCharCollider *cc = &ref->colliders[ci];
                if (cc->kind != KLY_CHAR_COLLIDER_HAIR && cc->kind != KLY_CHAR_COLLIDER_ARM) continue;
                KlyMat4 bind = kly_mat4_mul(rr[cc->joint], ref->joints_desc[cc->joint].inverse_bind);
                KlyChainCollider kc = { kly_mat4_mul_point(bind, cc->a), kly_mat4_mul_point(bind, cc->b), cc->ra, cc->rb };
                out->inside = fmaxf(out->inside, -kly_chain_collider_distance(&kc, p, NULL));
            }
        }
    kly_char_secondary_destroy(sec);
    kly_skeleton_destroy(s);
    kly_skeleton_destroy(rs);
    kly_free(rest);
    kly_free(mm);
    kly_free(rr);
}

/* Largest distance between the hair cards of a live bake (shape morphs at
 * their weights, or none) and of a re-bake, at rest. */
static float cards_off(const KlyCharBake *live, const KlyCharBake *ref, bool morphs) {
    if (live->vertex_count != ref->vertex_count) return 1e9f;
    KlyVec3 *p = kly_alloc(sizeof(KlyVec3) * live->vertex_count);
    memcpy(p, live->positions, sizeof(KlyVec3) * live->vertex_count);
    for (uint32_t m = 0; morphs && m < live->morph_count; ++m) {
        const KlyCharMorph *mo = &live->morphs[m];
        if (mo->kind != KLY_CHAR_MORPH_SHAPE || mo->weight == 0) continue;
        for (uint32_t i = 0; i < mo->count; ++i)
            p[mo->indices[i]] = kly_v3_add(p[mo->indices[i]], kly_v3_scale(mo->positions[i], mo->weight));
    }
    float worst = 0;
    for (uint32_t s = 0; s < live->submesh_count; ++s) {
        if (strcmp(live->materials[live->submeshes[s].material].name, "hair.hanging") != 0) continue;
        const KlySubmesh *sm = &live->submeshes[s];
        for (uint32_t i = 0; i < sm->index_count; ++i) {
            uint32_t v = live->indices[sm->first_index + i];
            worst = fmaxf(worst, kly_v3_dist(p[v], ref->positions[v]));
        }
    }
    kly_free(p);
    return worst;
}

static float strands_off(const KlyCharBake *b, const HairRest *x, const HairRest *y) {
    float off = 0;
    for (uint32_t ss = 0; ss < b->strand_count; ++ss)
        for (uint32_t k = 0; k < b->strands[ss].joint_count; ++k) {
            uint32_t j = b->strands[ss].first_joint + k;
            off = fmaxf(off, kly_v3_dist(x->p[j], y->p[j]));
        }
    return off;
}

/* Contact IK at play time (KlyCharContacts): a held foot stays where it
 * was in the world while the entity moves under it and the pose swings the
 * leg; a limb at weight 0 follows the pose; the weight's fall lets go.
 * Deterministic: the same ticks give the same bits. And the retargeter
 * writes the contacts as the component's channels. */
KLY_TEST(character_contact_ik_at_play_time) {
    KlyCharacter c;
    kly_char_init(&c);
    c.hair.style = KLY_CHAR_HAIR_BALD;
    KlyCharBaker *bk = bake(&c);
    const KlyCharBake *b = kly_char_baker_result(bk);
    KlySkeleton *s = kly_char_bake_skeleton(b);
    uint32_t nb = kly_skeleton_bone_count(s);
    KlyMat4 *rest = kly_alloc(sizeof(KlyMat4) * nb), *mm = kly_alloc(sizeof(KlyMat4) * nb), *m2 = kly_alloc(sizeof(KlyMat4) * nb);
    posed_models(s, NULL, 0, rest);
    KlyCharSecondary *sec = kly_char_secondary_create(b, KLY_CHAR_REST_IDENTITY, &(KlyCharSecondaryDesc){ .no_hair = true, .no_legs = true });
    int32_t lf = kly_skeleton_find(s, "LeftFoot"), rf = kly_skeleton_find(s, "RightFoot"), lt = kly_skeleton_find(s, "LeftToeBase");
    int32_t lu = kly_skeleton_find(s, "LeftUpLeg"), ll = kly_skeleton_find(s, "LeftLeg");
    KLY_REQUIRE(lf >= 0 && rf >= 0 && lt >= 0 && lu >= 0 && ll >= 0);
    /* a bent knee (a crouch), so the held ankle stays in reach */
    static const BoneTurn crouch[2] = { { "LeftUpLeg", { 1, 0, 0 }, -0.5f }, { "LeftLeg", { 1, 0, 0 }, 0.9f } };
    posed_models(s, crouch, 2, rest);
    float worst = 0, follow = 1e9f, toe = 0;
    uint64_t h[2] = { 0, 0 };
    for (int run = 0; run < 2; ++run) {
        KlyCharContacts cn = { 0 };
        cn.left_foot = 1.0f;
        KlyVec3 at0 = { 0 }, toe_rel0 = { 0 };
        for (int tick = 0; tick < 30; ++tick) {
            /* the entity slides and turns; the pose swings the left thigh */
            float t = (float)tick / 30.0f;
            KlyMat4 world = kly_mat4_trs(kly_v3(0.05f * t, 0, 0.03f * t), kly_quat_axis_angle(kly_v3(0, 1, 0), 0.1f * t), kly_v3(1, 1, 1));
            KlyQuat sw = kly_quat_axis_angle(kly_v3(1, 0, 0), 0.15f * t);
            memcpy(mm, rest, sizeof(KlyMat4) * nb);
            /* the swing about the hip, everything below it following */
            KlyVec3 hip = kly_v3(mm[lu].m[12], mm[lu].m[13], mm[lu].m[14]);
            KlyMat4 r = kly_mat4_mul(kly_mat4_translate(hip), kly_mat4_mul(kly_mat4_from_quat(sw), kly_mat4_translate(kly_v3_neg(hip))));
            for (uint32_t j = 0; j < nb; ++j)
                if (j == (uint32_t)lu || kly_skeleton_is_descendant(s, j, (uint32_t)lu)) mm[j] = kly_mat4_mul(r, mm[j]);
            memcpy(m2, mm, sizeof(KlyMat4) * nb);
            uint32_t moved = kly_char_secondary_contacts(sec, &cn, mm, nb, world);
            KlyVec3 at = kly_mat4_mul_point(world, kly_v3(mm[lf].m[12], mm[lf].m[13], mm[lf].m[14]));
            /* the toes in the foot's frame: as the pose had them */
            KlyVec3 toe_rel = kly_mat4_mul_point(kly_mat4_inverse(mm[lf]), kly_v3(mm[lt].m[12], mm[lt].m[13], mm[lt].m[14]));
            toe_rel0 = kly_mat4_mul_point(kly_mat4_inverse(m2[lf]), kly_v3(m2[lt].m[12], m2[lt].m[13], m2[lt].m[14]));
            if (!tick) at0 = at;
            else {
                KLY_EXPECT(moved == KLY_CHAR_SECONDARY_CONTACTS);
                worst = fmaxf(worst, kly_v3_dist(at, at0));
                toe = fmaxf(toe, kly_v3_dist(toe_rel, toe_rel0));
            }
            /* the other foot as the pose has it */
            follow = fminf(follow, -kly_v3_dist(kly_v3(mm[rf].m[12], mm[rf].m[13], mm[rf].m[14]), kly_v3(m2[rf].m[12], m2[rf].m[13], m2[rf].m[14])));
            h[run] = kly_hash_bytes(mm, sizeof(KlyMat4) * nb, h[run]);
        }
        /* let go */
        cn.left_foot = 0;
        memcpy(mm, rest, sizeof(KlyMat4) * nb);
        KLY_EXPECT_EQ_INT(kly_char_secondary_contacts(sec, &cn, mm, nb, kly_mat4_identity()), 0);
        KLY_EXPECT_EQ_INT(cn.holding, 0);
    }
    fprintf(stderr, "    note: contact IK at play time: held ankle %.3f mm from its place while the entity moves 6 cm and turns; toes ride along (%.4f mm)\n",
            (double)worst * 1e3, (double)toe * 1e3);
    KLY_EXPECT(worst < 1e-4f);
    KLY_EXPECT(toe < 1e-4f);
    KLY_EXPECT(-follow < 1e-7f);
    KLY_EXPECT(h[0] == h[1]);
    kly_char_secondary_destroy(sec);
    kly_free(rest);
    kly_free(mm);
    kly_free(m2);
    kly_skeleton_destroy(s);
    kly_char_baker_destroy(bk);
    kly_char_fini(&c);
}

/* A hand held by KlyCharContacts on a raised arm (to the side and
 * overhead) stays where it is held while the entity moves: the shoulder
 * rhythm runs before the contact IK (kly_char_secondary_step_contacts),
 * so the risen clavicle no longer carries the held hand off its place
 * (as the contact IK before the step did, by centimetres); the clavicle
 * still rises. */
KLY_TEST(character_held_hand_stays_with_the_shoulder_rhythm) {
    KlyCharacter c;
    kly_char_init(&c);
    c.hair.style = KLY_CHAR_HAIR_BALD;
    KlyCharBaker *bk = bake(&c);
    const KlyCharBake *b = kly_char_baker_result(bk);
    KlySkeleton *s = kly_char_bake_skeleton(b);
    uint32_t nb = kly_skeleton_bone_count(s);
    KlyMat4 *pose = kly_alloc(sizeof(KlyMat4) * nb), *mm = kly_alloc(sizeof(KlyMat4) * nb), *rest = kly_alloc(sizeof(KlyMat4) * nb);
    posed_models(s, NULL, 0, rest);
    int32_t jh = kly_char_joint_find("LeftHand"), jarm = kly_char_joint_find("LeftArm"), jfa = kly_char_joint_find("LeftForeArm");
    int32_t jsh = kly_char_joint_find("LeftShoulder");
    KlyVec3 d0 = kly_v3_norm(kly_v3_sub(b->joints_desc[jfa].position, b->joints_desc[jarm].position));
    static const KlyVec3 dirs[2] = { { 1, 0, 0 }, { 0.17365f, 0.98481f, 0 } };
    for (int pi = 0; pi < 2; ++pi) {
        KlyVec3 d = kly_v3_norm(dirs[pi]);
        /* (the elbow a little bent, so the held wrist stays in reach) */
        BoneTurn t[2] = { { "LeftArm", kly_v3_norm(kly_v3_cross(d0, d)), acosf(fminf(fmaxf(kly_v3_dot(d0, d), -1.0f), 1.0f)) },
                          { "LeftForeArm", kly_v3_norm(kly_v3_cross(d0, kly_v3(0, 0, 1))), 0.7f } };
        posed_models(s, t, 2, pose);
        float held = 0, old = 0, rise = 0;
        for (int order = 0; order < 2; ++order) {
            KlyCharSecondary *sec = kly_char_secondary_create(b, KLY_CHAR_REST_IDENTITY, &(KlyCharSecondaryDesc){ .no_hair = true, .no_legs = true });
            KlyCharContacts cn = { 0 };
            cn.left_hand = 1.0f;
            KlyVec3 at0 = { 0 };
            for (int tick = 0; tick < 20; ++tick) {
                float tt = (float)tick / 20.0f;
                KlyMat4 world = kly_mat4_trs(kly_v3(0.02f * tt, 0, -0.015f * tt), kly_quat_axis_angle(kly_v3(0, 1, 0), 0.05f * tt), kly_v3(1, 1, 1));
                memcpy(mm, pose, sizeof(KlyMat4) * nb);
                if (order == 0) {
                    kly_char_secondary_step_contacts(sec, &cn, mm, nb, world, 1.0f / 60.0f);
                } else { /* the old order: the contact IK, then the step (the rhythm after it) */
                    kly_char_secondary_contacts(sec, &cn, mm, nb, world);
                    kly_char_secondary_step(sec, mm, nb, world, 1.0f / 60.0f);
                }
                KlyVec3 at = kly_mat4_mul_point(world, kly_v3(mm[jh].m[12], mm[jh].m[13], mm[jh].m[14]));
                if (!tick) {
                    at0 = kly_mat4_mul_point(world, kly_v3(pose[jh].m[12], pose[jh].m[13], pose[jh].m[14]));
                    if (order == 0) at0 = at; /* held where the risen shoulder put it */
                }
                float off = kly_v3_dist(at, at0);
                if (order == 0) held = fmaxf(held, off);
                else old = fmaxf(old, off);
                if (order == 0 && tick == 19) {
                    KlyVec3 c0 = kly_v3_sub(kly_v3(rest[jarm].m[12], rest[jarm].m[13], rest[jarm].m[14]),
                                            kly_v3(rest[jsh].m[12], rest[jsh].m[13], rest[jsh].m[14]));
                    KlyVec3 c1 = kly_v3_sub(kly_v3(mm[jarm].m[12], mm[jarm].m[13], mm[jarm].m[14]), kly_v3(mm[jsh].m[12], mm[jsh].m[13], mm[jsh].m[14]));
                    rise = (atan2f(c1.y, sqrtf(c1.x * c1.x + c1.z * c1.z)) - atan2f(c0.y, sqrtf(c0.x * c0.x + c0.z * c0.z))) * (180.0f / KLY_PI);
                }
            }
            kly_char_secondary_destroy(sec);
        }
        fprintf(stderr,
                "    note: held hand, arm %s: %.3f mm off its place with the rhythm before the contact IK (the clavicle up %.1f deg), "
                "%.1f mm off the pose's with the contact IK first\n",
                pi ? "overhead 170" : "side 90", (double)held * 1e3, (double)rise, (double)old * 1e3);
        KLY_EXPECT(held < 1e-4f);
        KLY_EXPECT(rise > 5.0f);
        KLY_EXPECT(old > 0.005f); /* what it fixes */
    }
    kly_free(pose);
    kly_free(mm);
    kly_free(rest);
    kly_skeleton_destroy(s);
    kly_char_baker_destroy(bk);
    kly_char_fini(&c);
}

/* Pairs of live shapes that move the hair most (several push the same
 * strand off the same capsule: the neck, shoulders, upper back): the
 * shapes' rig deltas are each shape's own push, summed; the secondary
 * pushes the blended styled shape out of the blended colliders again (as
 * a bake pushes its guides), so the hair settles where a re-bake's does.
 * Each pair at full weights and at full and half. */
KLY_TEST_SLOW(character_hair_follows_live_shape_pairs) {
    KlyCharacter c;
    kly_char_init(&c);
    c.hair.style = KLY_CHAR_HAIR_LONG;
    c.hair.length = 1.0f;
    c.live_morphs = true;
    KlyCharBaker *bk = bake(&c);
    const KlyCharBake *b = kly_char_baker_result(bk);
    /* the shapes that move the hair most (one per parameter): their rig
     * deltas on the strands or on the hair's colliders (the strands settle
     * against them; with body fat, muscle and the head's width and length
     * skeletal, ear size is the one live shape that pushes the strands
     * themselves) */
    enum { TOP = 6 };
    int32_t top[TOP];
    float big[TOP];
    for (int i = 0; i < TOP; ++i) top[i] = -1, big[i] = 0;
    for (uint32_t m = 0; m < b->morph_count; ++m) {
        const KlyCharMorph *mo = &b->morphs[m];
        if (mo->kind != KLY_CHAR_MORPH_SHAPE || (!mo->joint_deltas && !mo->collider_deltas) || mo->param < 0) continue;
        float mx = 0;
        if (mo->joint_deltas)
            for (uint32_t j = b->strand_count ? b->strands[0].first_joint : b->joint_count; j < b->joint_count; ++j)
                mx = fmaxf(mx, kly_v3_len(mo->joint_deltas[j]));
        if (mo->collider_deltas)
            for (uint32_t ci = 0; ci < b->collider_count; ++ci) {
                const KlyCharCollider *d = &mo->collider_deltas[ci];
                if (b->colliders[ci].kind != KLY_CHAR_COLLIDER_HAIR) continue;
                mx = fmaxf(mx, fmaxf(fmaxf(kly_v3_len(d->a), kly_v3_len(d->b)), fmaxf(fabsf(d->ra), fabsf(d->rb))));
            }
        if (!(mx > 0)) continue;
        bool dup = false;
        for (int i = 0; i < TOP; ++i) dup = dup || (top[i] >= 0 && b->morphs[top[i]].param == mo->param);
        if (dup) continue;
        for (int i = 0; i < TOP; ++i)
            if (mx > big[i]) {
                for (int k = TOP - 1; k > i; --k) top[k] = top[k - 1], big[k] = big[k - 1];
                top[i] = (int32_t)m, big[i] = mx;
                break;
            }
    }
    float worst = 0, sum = 0, worst_rest = 0, worst_col = 0;
    uint32_t n = 0;
    for (int i = 0; i < TOP; ++i)
        for (int k = i + 1; k < TOP; ++k)
            for (int half = 0; half < 2; ++half) {
                if (top[i] < 0 || top[k] < 0) continue;
                KlyCharacter v;
                kly_char_init(&v);
                kly_char_copy(&v, &c);
                int32_t idx[2] = { top[i], top[k] };
                for (int q = 0; q < 2; ++q) {
                    const KlyCharMorph *mo = &b->morphs[idx[q]];
                    char pname[64];
                    size_t len = strlen(mo->name);
                    snprintf(pname, sizeof pname, "%.*s", (int)(len ? len - 1 : 0), mo->name);
                    int32_t pidx = kly_char_param_find(pname);
                    KLY_REQUIRE(pidx >= 0);
                    const KlyCharParamInfo *pi = kly_char_param_info((uint32_t)pidx);
                    bool up = len && mo->name[len - 1] == '+';
                    float f = q == 1 && half ? 0.5f : 1.0f;
                    float val = pi->def + f * ((up ? pi->max : pi->min) - pi->def);
                    KlyCharGates gt = kly_char_gates_default();
                    gt.young_ages = true;
                    kly_char_set(&v, (uint32_t)pidx, val, &gt);
                }
                KlyCharBakeOptions o = { .gates = kly_char_gates_default(), .no_textures = true };
                o.gates.young_ages = true;
                KLY_EXPECT_EQ_INT(kly_char_baker_update(bk, &v, &o) & ~(uint32_t)KLY_CHAR_DIRTY_CREASES, KLY_CHAR_DIRTY_MORPH_WEIGHTS);
                v.live_morphs = false;
                KlyCharBaker *rk = bake(&v);
                const KlyCharBake *r = kly_char_baker_result(rk);
                const KlyCharBake *l = kly_char_baker_result(bk);
                KLY_REQUIRE(r->joint_count == l->joint_count);
                HairRest *live = kly_alloc(sizeof(HairRest)), *re = kly_alloc(sizeof(HairRest));
                hair_settle(l, r, false, live);
                hair_settle(r, r, false, re);
                float off = strands_off(l, live, re);
                /* the summed rest (each shape's own push) against the re-bake's */
                float rest = 0;
                for (uint32_t j = l->strand_count ? l->strands[0].first_joint : l->joint_count; j < l->joint_count; ++j) {
                    KlyVec3 q = l->joints_desc[j].position;
                    for (uint32_t m = 0; m < l->morph_count; ++m)
                        if (l->morphs[m].joint_deltas) q = kly_v3_add(q, kly_v3_scale(l->morphs[m].joint_deltas[j], l->morphs[m].weight));
                    rest = fmaxf(rest, kly_v3_dist(q, r->joints_desc[j].position));
                }
                /* and the colliders, blended */
                float col = 0;
                for (uint32_t ci = 0; ci < l->collider_count; ++ci) {
                    KlyCharCollider q = l->colliders[ci];
                    for (uint32_t m = 0; m < l->morph_count; ++m)
                        if (l->morphs[m].collider_deltas) {
                            const KlyCharCollider *d = &l->morphs[m].collider_deltas[ci];
                            float w = l->morphs[m].weight;
                            q.a = kly_v3_add(q.a, kly_v3_scale(d->a, w)), q.b = kly_v3_add(q.b, kly_v3_scale(d->b, w));
                            q.ra += d->ra * w, q.rb += d->rb * w;
                        }
                    const KlyCharCollider *rc = &r->colliders[ci];
                    col = fmaxf(col, fmaxf(fmaxf(kly_v3_dist(q.a, rc->a), kly_v3_dist(q.b, rc->b)), fmaxf(fabsf(q.ra - rc->ra), fabsf(q.rb - rc->rb))));
                }
                worst_col = fmaxf(worst_col, col);
                worst = fmaxf(worst, off), worst_rest = fmaxf(worst_rest, rest), sum += off, n++;
                kly_free(live);
                kly_free(re);
                kly_char_baker_destroy(rk);
                kly_char_fini(&v);
            }
    fprintf(stderr,
            "    note: %u pairs of the hair's %d strongest live shapes: settled hair at most %.2f mm from a re-bake's (mean %.2f); "
            "the summed rest of the strand rig at most %.2f mm from the re-bake's, the blended colliders %.2f mm\n",
            n, TOP, (double)worst * 1e3, (double)(n ? sum / (float)n : 0) * 1e3, (double)worst_rest * 1e3, (double)worst_col * 1e3);
    KLY_EXPECT(n >= 20);
    KLY_EXPECT(worst < 1e-3f);
    kly_char_baker_destroy(bk);
    kly_char_fini(&c);
}

KLY_TEST(character_hair_follows_live_shapes) {
    /* long hair with the sliders at full; shorter hair with partial ones */
    static const float length[2] = { 1.0f, 0.7f };
    static const float slider[2][5] = { { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f }, { 0.7f, 0.8f, 0.6f, -0.5f, 0.9f } };
    for (int k = 0; k < 2; ++k) {
        KlyCharacter c;
        kly_char_init(&c);
        c.hair.style = KLY_CHAR_HAIR_LONG;
        c.hair.length = length[k];
        c.live_morphs = true;
        KlyCharBaker *bk = bake(&c);
        /* the sliders, live: only weights change */
        /* (live shapes only: body fat and muscle are skeletal) */
        c.shape.ear_size = slider[k][0];
        c.shape.fat_face = slider[k][1];
        c.shape.neck_width = slider[k][2];
        c.shape.chest_width = slider[k][3];
        c.shape.fat_arms = slider[k][4];
        KlyCharBakeOptions o = { .gates = kly_char_gates_default(), .no_textures = true };
        o.gates.young_ages = true;
        /* (the hair cap pushed out again at the new weights: KLY_CHAR_DIRTY_CREASES) */
        KLY_EXPECT_EQ_INT(kly_char_baker_update(bk, &c, &o), KLY_CHAR_DIRTY_MORPH_WEIGHTS | KLY_CHAR_DIRTY_CREASES);
        const KlyCharBake *b = kly_char_baker_result(bk);
        KLY_REQUIRE(b->strand_count > 0);
        uint32_t moving = 0;
        for (uint32_t m = 0; m < b->morph_count; ++m) moving += b->morphs[m].joint_deltas || b->morphs[m].collider_deltas;
        KLY_EXPECT(moving > 0);
        /* the same values re-baked */
        c.live_morphs = false;
        KlyCharBaker *rk = bake(&c);
        const KlyCharBake *r = kly_char_baker_result(rk);
        KLY_REQUIRE(r->strand_count == b->strand_count && r->joint_count == b->joint_count);
        HairRest *live = kly_alloc(sizeof(HairRest)), *still = kly_alloc(sizeof(HairRest)), *re = kly_alloc(sizeof(HairRest));
        hair_settle(b, r, false, live);
        hair_settle(b, r, true, still);
        hair_settle(r, r, false, re);
        float off = strands_off(b, live, re), off0 = strands_off(b, still, re);
        float cards = cards_off(b, r, true);
        fprintf(stderr,
                "    note: live shapes (hair %.1f): settled hair %.2f mm into the re-bake's body, %.2f mm from the re-bake's hair, "
                "cards at rest %.2f mm off (%u shapes move it; with their rig deltas at 0: %.1f mm in, %.1f mm off)\n",
                length[k], live->inside * 1e3, off * 1e3, cards * 1e3, moving, still->inside * 1e3, off0 * 1e3);
        KLY_EXPECT(re->inside < 1e-4f);
        KLY_EXPECT(live->inside < 0.5e-3f);
        KLY_EXPECT(off < 1e-3f);
        KLY_EXPECT(cards < 1e-3f);
        kly_free(live);
        kly_free(still);
        kly_free(re);
        kly_char_baker_destroy(bk);
        kly_char_baker_destroy(rk);
        kly_char_fini(&c);
    }
}
