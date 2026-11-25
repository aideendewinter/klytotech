/* Characters in the animation system: bakes as skeletons and deformable
 * meshes, expression morphs driven by clip channels, retargeting names and
 * rest poses, and the example's greeter wave playing on a baked character
 * through the ECS layer (CPU deformation reference). */
#include "kly_test.h"
#include "character_gallery.h"
#include "kly/anim.h"
#include "kly/assets.h"
#include "kly/char_anim.h"
#include "kly/character.h"
#include "kly/fs.h"
#include "kly/mem.h"

#include "../examples/jac/gen_jac.c"

#include <math.h>
#include <stdio.h>

static KlyCharBase *g_base;

static const KlyCharBase *shared_base(void) {
    kly_test_allow_leaks();
    if (!g_base) g_base = kly_char_base_generate(&(KlyCharBaseDesc){ .anatomy = true });
    return g_base;
}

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
    KLY_EXPECT_EQ_INT(kly_skeleton_bone_count(s), kly_char_joint_count());
    /* rest model positions are the baked joint positions turned to face -Z;
     * the root carries the turn, the other rests are identity rotations */
    KlyQuat F = kly_char_facing();
    KLY_EXPECT(kly_v3_near(kly_quat_rotate(F, kly_v3(0, 0, 1)), kly_v3(0, 0, -1), 1e-6f));
    KLY_EXPECT(kly_v3_near(kly_quat_rotate(F, kly_v3(1, 0, 0)), kly_v3(-1, 0, 0), 1e-6f));
    for (uint32_t j = 0; j < kly_skeleton_bone_count(s); ++j) {
        const KlyBone *bone = kly_skeleton_bone(s, j);
        KLY_EXPECT_STR(bone->name, kly_char_joint_name(j));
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
        KLY_REQUIRE(models && n == kly_char_joint_count());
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
    const char *names[KLY_ANIM_MAX_MORPHS];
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
