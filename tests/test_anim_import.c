/* glTF skins, morph targets and animations: cooked sections (bounds-checked
 * reader, fuzzed), import into the animation library, sampling. The models
 * are the example's (examples/jac/gen_jac.c). */
#include "kly_test.h"
#include "kly/anim.h"
#include "kly/assets.h"
#include "kly/fs.h"

#include "../examples/jac/gen_jac.c"

#include <math.h>

static char g_dir[512];

typedef struct Cooked {
    KlyAssetDb *db;
    KlyMappedFile file;
    KlyModelView view;
    uint64_t guid;
} Cooked;

static bool cook(Cooked *c, const char *name, void (*gen)(KlyStrBuf *)) {
    memset(c, 0, sizeof *c);
    snprintf(g_dir, sizeof g_dir, "%s/anim_%s", kly_test_tmpdir(), name);
    kly_fs_remove_tree(g_dir);
    char p[700];
    snprintf(p, sizeof p, "%s/assets/%s.gltf", g_dir, name);
    KlyStrBuf sb = { 0 };
    gen(&sb);
    snprintf(p, sizeof p, "%s/assets", g_dir);
    kly_fs_mkdirs(p);
    snprintf(p, sizeof p, "%s/assets/%s.gltf", g_dir, name);
    kly_fs_write(p, sb.data, sb.len);
    kly_sb_free(&sb);
    c->db = kly_assets_open(&(KlyAssetDbDesc){ .project_dir = g_dir });
    kly_assets_cook(c->db);
    kly_assets_update(c->db);
    snprintf(p, sizeof p, "%s.gltf", name);
    c->guid = kly_assets_find(c->db, p);
    return c->guid && kly_assets_map(c->db, c->guid, &c->file) &&
           kly_cooked_model_view(c->file.data, c->file.size, &c->view);
}

static void cooked_free(Cooked *c) {
    kly_cooked_unmap(&c->file);
    kly_assets_close(c->db);
}

static float eval(const KlyClip *c, const char *path, uint32_t index, float t) {
    int32_t i = kly_clip_find_channel(c, path, index);
    return i < 0 ? NAN : kly_fcurve_eval(&c->channels.data[i].curve, t);
}

KLY_TEST(anim_import_greeter_sections) {
    Cooked c;
    KLY_REQUIRE(cook(&c, "greeter", greeter_gltf));
    const KlyModelView *v = &c.view;
    KLY_EXPECT_EQ_INT(v->header->version, KLY_COOKED_MODEL_VERSION);
    KLY_EXPECT_EQ_INT(v->skin_count, 1);
    KLY_EXPECT_EQ_INT(v->joint_count, 3);
    KLY_REQUIRE(v->node_anim != NULL);
    KLY_EXPECT_EQ_INT(v->node_anim[0].skin, 0);
    KLY_EXPECT_EQ_INT(v->morph_count, 1);
    KLY_EXPECT_STR(kly_cooked_str(v, v->morphs[0].name), "smile");
    KLY_EXPECT_EQ_INT(v->morphs[0].delta_count, 12); /* head vertices on its front plane (4 faces share it) */
    KLY_EXPECT_EQ_INT(v->anim_count, 1);
    KLY_EXPECT_EQ_INT(v->anim_channel_count, 3);
    KLY_EXPECT_NEAR(v->anims[0].duration, 2.0, 1e-6);
    /* joint 1 is the Shoulder node; its inverse bind undoes (0.25, 1.4, 0) */
    KLY_EXPECT_STR(kly_cooked_str(v, v->nodes[v->joints[1].node].name), "Shoulder");
    KLY_EXPECT_NEAR(v->joints[1].inverse_bind[13], -1.4, 1e-6);
    /* morph deltas point at vertices moved by the smile, after optimisation */
    for (uint32_t i = 0; i < v->morph_delta_count; i++) {
        const KlyCookedMorphDelta *d = &v->morph_deltas[i];
        KLY_EXPECT_NEAR(d->position[2], 0.03, 1e-6);
        KLY_EXPECT_NEAR(v->vertices[d->vertex].position[2], 0.12, 1e-5);
    }
    cooked_free(&c);
}

KLY_TEST(anim_import_greeter_library) {
    Cooked c;
    KLY_REQUIRE(cook(&c, "greeter", greeter_gltf));
    KlyAnimLibrary *lib = kly_anim_library_create();
    KLY_EXPECT_EQ_INT(kly_anim_library_import_model(lib, &c.view, c.guid), 1);
    const KlySkeleton *s = kly_anim_library_skeleton(lib, kly_anim_model_skeleton_id(c.guid));
    KLY_REQUIRE(s);
    KLY_EXPECT_EQ_INT(kly_skeleton_bone_count(s), 4);
    KLY_EXPECT_EQ_INT(kly_skeleton_find(s, "Forearm"), 3);
    const KlyAnimMesh *m = kly_anim_library_mesh(lib, kly_anim_mesh_id(c.guid, 0));
    KLY_REQUIRE(m);
    KLY_EXPECT_EQ_INT(kly_anim_mesh_joint_count(m), 3);
    KLY_EXPECT_EQ_INT(kly_anim_mesh_find_morph(m, "smile"), 0);
    const KlyClip *clip = kly_anim_library_clip(lib, kly_anim_model_clip_id(c.guid, 0));
    KLY_REQUIRE(clip);
    KLY_EXPECT_STR(clip->name, "wave");
    KLY_EXPECT(clip->flags & KLY_CLIP_READ_ONLY);
    KLY_EXPECT_NEAR(clip->end, 2.0, 1e-6);
    /* cubic spline with flat tangents at 0.5 (Hermite midpoint): z = 0.5 * sin(0.6),
     * w = 1 + 0.5 * (cos(0.6) - 1) per component */
    KLY_EXPECT_NEAR(eval(clip, "bone:Shoulder.rot", 2, 0.5f), 0.5 * 0.5646424734, 1e-5);
    KLY_EXPECT_NEAR(eval(clip, "bone:Shoulder.rot", 3, 0.5f), 1.0 + 0.5 * (0.8253356149 - 1.0), 1e-5);
    /* a quarter of the way: h01(0.25) = 3/16 - 2/64 = 0.15625 */
    KLY_EXPECT_NEAR(eval(clip, "bone:Shoulder.rot", 2, 0.25f), 0.15625 * 0.5646424734, 1e-5);
    /* linear forearm, step smile */
    KLY_EXPECT_NEAR(eval(clip, "bone:Forearm.rot", 2, 0.25f), 0.5 * 0.2474039593, 1e-6);
    KLY_EXPECT_NEAR(eval(clip, "morph:smile", 0, 0.49f), 0.0, 0);
    KLY_EXPECT_NEAR(eval(clip, "morph:smile", 0, 0.5f), 1.0, 0);
    KLY_EXPECT_NEAR(eval(clip, "morph:smile", 0, 1.6f), 0.0, 0);

    /* pose at 1.0 (shoulder at 1.2 rad, forearm at -0.3): skin the mesh */
    KlyRig *rig = kly_rig_create(&(KlyRigDesc){ s, NULL, 0 });
    KlyClipBinding *b = kly_clip_bind(clip, rig, NULL);
    KLY_EXPECT_EQ_INT(kly_clip_binding_unresolved(b), 0);
    KlyPose p;
    kly_pose_init(&p, rig);
    kly_clip_sample(b, 1.0f, &p, NULL);
    KlyMat4 model[4], pal[3];
    kly_pose_model(s, &p, model);
    uint32_t jb[3];
    KLY_EXPECT_EQ_INT(kly_anim_mesh_bind_joints(m, s, jb), 0);
    kly_anim_palette(m, jb, model, NULL, kly_mat4_identity(), pal);
    KlyMeshData g = kly_anim_mesh_geometry(m);
    KlyVec3 *out = KLY_NEW_ARRAY(KlyVec3, g.vertex_count);
    kly_anim_deform(m, NULL, pal, KLY_SKINNING_LINEAR, &(KlyDeformOut){ out, NULL, NULL });
    /* the forearm's far end: rotated about the shoulder by 1.2 and then about
     * the elbow by -0.3 */
    float a1 = 1.2f, a2 = 1.2f - 0.3f;
    KlyVec3 elbow = kly_v3(0.25f + 0.3f * cosf(a1), 1.4f + 0.3f * sinf(a1), 0);
    uint32_t checked = 0;
    for (uint32_t i = 0; i < g.vertex_count; i++) {
        KlyVec3 r = g.positions[i];
        if (r.x < 0.849f) continue;
        KlyVec3 d = kly_v3(r.x - 0.55f, r.y - 1.4f, r.z);
        KlyVec3 e = kly_v3(elbow.x + d.x * cosf(a2) - d.y * sinf(a2), elbow.y + d.x * sinf(a2) + d.y * cosf(a2), d.z);
        KLY_EXPECT(kly_v3_near(out[i], e, 1e-4f));
        checked++;
    }
    KLY_EXPECT(checked >= 4);
    kly_free(out);
    kly_pose_free(&p);
    kly_clip_binding_destroy(b);
    kly_rig_destroy(rig);
    kly_anim_library_destroy(lib);
    cooked_free(&c);
}

/* Eight influences from glTF (JOINTS_1 / WEIGHTS_1): one triangle bound to
 * eight sibling joints at the origin (identity inverse binds). Vertex 0
 * spreads over all eight (joint 7 gets 0.3 through the second set), the
 * others follow joint 0. */
static void eight_gltf(KlyStrBuf *out) {
    float pos[9] = { 0, 0, 0, 1, 0, 0, 0, 1, 0 };
    uint16_t j0[12] = { 0, 1, 2, 3, 0, 0, 0, 0, 0, 0, 0, 0 }, j1[12] = { 4, 5, 6, 7, 0, 0, 0, 0, 0, 0, 0, 0 };
    float w0[12] = { 0.1f, 0.1f, 0.1f, 0.1f, 1, 0, 0, 0, 1, 0, 0, 0 };
    float w1[12] = { 0.1f, 0.1f, 0.1f, 0.3f, 0, 0, 0, 0, 0, 0, 0, 0 };
    uint32_t idx[3] = { 0, 1, 2 };
    Gltf g = { 0 };
    uint32_t a_pos = gl_positions(&g, pos, 3);
    uint32_t a_j0 = gl_accessor(&g, j0, sizeof j0, 3, 5123, "VEC4", NULL), a_w0 = gl_floats(&g, w0, 3, 4);
    uint32_t a_j1 = gl_accessor(&g, j1, sizeof j1, 3, 5123, "VEC4", NULL), a_w1 = gl_floats(&g, w1, 3, 4);
    uint32_t a_idx = gl_accessor(&g, idx, sizeof idx, 3, 5125, "SCALAR", NULL);
    kly_sb_append_c(out, "{\n  \"asset\": {\"version\": \"2.0\"},\n  \"scene\": 0,\n  \"scenes\": [{\"nodes\": [0]}],\n");
    kly_sb_append_c(out, "  \"nodes\": [\n    {\"name\": \"Body\", \"mesh\": 0, \"skin\": 0, \"children\": [1, 2, 3, 4, 5, 6, 7, 8]}");
    for (int j = 0; j < 8; ++j) kly_sb_appendf(out, ",\n    {\"name\": \"J%d\"}", j);
    kly_sb_append_c(out, "\n  ],\n  \"skins\": [{\"joints\": [1, 2, 3, 4, 5, 6, 7, 8]}],\n");
    kly_sb_appendf(out,
                   "  \"meshes\": [{\"name\": \"Tri\", \"primitives\": [{\"attributes\": {\"POSITION\": %u, \"JOINTS_0\": %u, "
                   "\"WEIGHTS_0\": %u, \"JOINTS_1\": %u, \"WEIGHTS_1\": %u}, \"indices\": %u}]}],\n",
                   a_pos, a_j0, a_w0, a_j1, a_w1, a_idx);
    gl_finish(&g, out);
}

KLY_TEST(anim_import_eight_influences) {
    Cooked c;
    KLY_REQUIRE(cook(&c, "eight", eight_gltf));
    KLY_REQUIRE(c.view.skin2 != NULL);
    KlyAnimLibrary *lib = kly_anim_library_create();
    kly_anim_library_import_model(lib, &c.view, c.guid); /* (returns the clip count: none here) */
    const KlyAnimMesh *m = kly_anim_library_mesh(lib, kly_anim_mesh_id(c.guid, 0));
    KLY_REQUIRE(m);
    const KlyVertexSkin *s2 = kly_anim_mesh_skin2(m);
    KLY_REQUIRE(s2 != NULL);
    KlyMeshData g = kly_anim_mesh_geometry(m);
    uint32_t corner = UINT32_MAX;
    for (uint32_t i = 0; i < g.vertex_count; i++)
        if (kly_v3_len(g.positions[i]) < 1e-6f) corner = i;
    KLY_REQUIRE(corner != UINT32_MAX);
    float w7 = 0;
    for (int k = 0; k < 4; k++)
        if (s2[corner].joints[k] == 7) w7 += s2[corner].weights[k];
    KLY_EXPECT_NEAR(w7, 0.3, 1e-6);
    /* move joint 7 by +1 in x: the corner follows by its weight, 0.3 */
    const KlySkeleton *s = kly_anim_library_skeleton(lib, kly_anim_model_skeleton_id(c.guid));
    KLY_REQUIRE(s);
    KlyRig *rig = kly_rig_create(&(KlyRigDesc){ s, NULL, 0 });
    KlyPose p;
    kly_pose_init(&p, rig);
    int32_t b7 = kly_skeleton_find(s, "J7");
    KLY_REQUIRE(b7 >= 0);
    p.local[b7].pos.x += 1.0f;
    uint32_t bones = kly_skeleton_bone_count(s);
    KlyMat4 *model = KLY_NEW_ARRAY(KlyMat4, bones), pal[8];
    kly_pose_model(s, &p, model);
    uint32_t jb[8];
    KLY_EXPECT_EQ_INT(kly_anim_mesh_bind_joints(m, s, jb), 0);
    kly_anim_palette(m, jb, model, NULL, kly_mat4_identity(), pal);
    KlyVec3 *outp = KLY_NEW_ARRAY(KlyVec3, g.vertex_count);
    kly_anim_deform(m, NULL, pal, KLY_SKINNING_LINEAR, &(KlyDeformOut){ outp, NULL, NULL });
    for (uint32_t i = 0; i < g.vertex_count; i++) {
        KlyVec3 want = g.positions[i];
        if (i == corner) want.x += 0.3f;
        KLY_EXPECT(kly_v3_near(outp[i], want, 1e-5f));
    }
    kly_free(outp);
    kly_free(model);
    kly_pose_free(&p);
    kly_rig_destroy(rig);
    kly_anim_library_destroy(lib);
    cooked_free(&c);
}

KLY_TEST(anim_import_door_rigid) {
    Cooked c;
    KLY_REQUIRE(cook(&c, "door", door_gltf));
    KlyAnimLibrary *lib = kly_anim_library_create();
    KLY_EXPECT_EQ_INT(kly_anim_library_import_model(lib, &c.view, c.guid), 1);
    const KlySkeleton *s = kly_anim_library_skeleton(lib, kly_anim_model_skeleton_id(c.guid));
    const KlyAnimMesh *panel = kly_anim_library_mesh(lib, kly_anim_mesh_id(c.guid, 1));
    const KlyClip *open = kly_anim_library_clip(lib, kly_anim_model_clip_id(c.guid, 0));
    KLY_REQUIRE(s && panel && open);
    KLY_EXPECT_EQ_INT(kly_anim_mesh_joint_count(panel), 1);
    KLY_EXPECT_STR(kly_anim_mesh_joint_name(panel, 0), "Door");
    KLY_EXPECT(kly_anim_mesh_skin(panel) == NULL);
    KlyRig *rig = kly_rig_create(&(KlyRigDesc){ s, NULL, 0 });
    KlyClipBinding *b = kly_clip_bind(open, rig, NULL);
    KlyPose p;
    kly_pose_init(&p, rig);
    kly_clip_sample(b, 1.5f, &p, NULL); /* fully open: -90 degrees about Y */
    KlyMat4 model[2], pal[1];
    kly_pose_model(s, &p, model);
    uint32_t jb[1];
    kly_anim_mesh_bind_joints(panel, s, jb);
    kly_anim_palette(panel, jb, model, NULL, kly_mat4_identity(), pal);
    KlyMeshData g = kly_anim_mesh_geometry(panel);
    KlyVec3 *out = KLY_NEW_ARRAY(KlyVec3, g.vertex_count);
    kly_anim_deform(panel, NULL, pal, KLY_SKINNING_LINEAR, &(KlyDeformOut){ out, NULL, NULL });
    for (uint32_t i = 0; i < g.vertex_count; i++) {
        /* (x, y, z) about the hinge (-0.5, 0, 0) by -90 about Y: (z, y, -x)... */
        KlyVec3 r = g.positions[i];
        KlyVec3 e = kly_v3(-0.5f - r.z, r.y, r.x);
        KLY_EXPECT(kly_v3_near(out[i], e, 1e-4f));
    }
    kly_free(out);
    kly_pose_free(&p);
    kly_clip_binding_destroy(b);
    kly_rig_destroy(rig);
    kly_anim_library_destroy(lib);
    cooked_free(&c);
}

/* Whatever the reader accepts must import and sample without touching
 * memory outside the file (ASan checks the rest). */
KLY_TEST(anim_import_cooked_fuzz) {
    Cooked c;
    KLY_REQUIRE(cook(&c, "greeter", greeter_gltf));
    size_t n = c.file.size;
    uint64_t rng = 0x5eed5eedull;
    uint32_t accepted = 0;
    for (int iter = 0; iter < 1500; iter++) {
        uint8_t *b = (uint8_t *)kly_alloc_aligned(n, 16);
        memcpy(b, c.file.data, n);
        uint32_t edits = 1 + (uint32_t)(rng % 4);
        for (uint32_t e = 0; e < edits; e++) {
            rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17;
            size_t at = (size_t)(rng % n);
            switch ((rng >> 32) % 3) {
            case 0: b[at] ^= (uint8_t)(1u << ((rng >> 40) % 8)); break;
            case 1: b[at] = (uint8_t)(rng >> 48); break;
            default:
                at &= ~(size_t)3;
                if (at + 4 <= n) {
                    uint32_t w = (uint32_t)(rng >> 16);
                    memcpy(b + at, &w, 4);
                }
                break;
            }
        }
        KlyModelView v;
        if (kly_cooked_model_view(b, n, &v)) {
            accepted++;
            KlyAnimLibrary *lib = kly_anim_library_create();
            kly_anim_library_import_model(lib, &v, 1);
            for (uint32_t i = 0; i < kly_anim_library_clip_count(lib); i++) {
                const KlyClip *clip = kly_anim_library_clip_at(lib, i);
                for (uint32_t ch = 0; ch < clip->channels.len; ch++) (void)kly_fcurve_eval(&clip->channels.data[ch].curve, 0.3f);
            }
            kly_anim_library_destroy(lib);
        }
        kly_free_aligned(b);
    }
    KLY_EXPECT(accepted > 100);
    cooked_free(&c);
}

KLY_TEST(anim_import_layers_in_library) {
    Cooked c;
    KLY_REQUIRE(cook(&c, "door", door_gltf));
    KlyAnimLibrary *lib = kly_anim_library_create();
    /* the layer arrives before its source (project load order) */
    uint64_t id = kly_anim_model_clip_id(c.guid, 0);
    KlyClip layer;
    kly_clip_init(&layer, "open");
    layer.source = id;
    KlyChannel *ch = kly_clip_channel(&layer, "bone:Door.rot", 1);
    ch->value_offset = 0.0f;
    kly_fcurve_insert(&ch->curve, kly_keyframe_interp(0.75f, -0.1f, KLY_INTERP_LINEAR, KLY_EASE_AUTO));
    kly_anim_library_add_clip(lib, &layer);
    KLY_EXPECT(kly_anim_library_clip(lib, id) == NULL);
    uint64_t gen = kly_anim_library_generation(lib);
    kly_anim_library_import_model(lib, &c.view, c.guid);
    KLY_EXPECT(kly_anim_library_generation(lib) != gen);
    const KlyClip *eff = kly_anim_library_clip(lib, id);
    KLY_REQUIRE(eff);
    KLY_EXPECT_NEAR(eval(eff, "bone:Door.rot", 1, 0.75f), -0.1, 1e-6);
    KLY_EXPECT(kly_anim_library_clip_source(lib, id) != eff);
    /* re-import keeps the layer */
    kly_anim_library_import_model(lib, &c.view, c.guid);
    KLY_EXPECT_NEAR(eval(kly_anim_library_clip(lib, id), "bone:Door.rot", 1, 0.75f), -0.1, 1e-6);
    kly_clip_free(&layer);
    kly_anim_library_destroy(lib);
    cooked_free(&c);
}
