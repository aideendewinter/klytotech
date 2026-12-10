/* The editor's Character panel: the creator's controls for the selected
 * entity's KlyCharacter, one undo step per edit, gated like the game's,
 * randomize, presets saved as .kchar assets, and the baked preview.
 * Screenshots (KLY_EDITOR_SCREENSHOTS) of the panel. */
#include "test_editor_util.h"
#include "char_base.h"
#include "char_parts_stub.h"
#include "editor/ed_internal.h"
#include "character/build/mh_build.h"
#include "kly/anim.h"
#include "kly/assets.h"
#include "kly/char_anim.h"
#include "kly/character.h"
#include "kly/editor_anim.h"
#include "kly/editor_undo.h"
#include "kly/ecs.h"
#include "kly/world.h"

#include <math.h>

static char g_base_dir[512];

/* ed_char.c: the entity's viewport bake (its baker's result), whether its
 * refinement is still to land, the last re-bake's times. */
const KlyCharBake *ed_char_view_bake(const KlyEditor *ed, KlyEntity e, bool *pending, double *bake_ms, double *mesh_ms);
/* its hair simulation's steps so far and the re-bakes assigned to its mesh in place */
uint64_t ed_char_view_stats(const KlyEditor *ed, KlyEntity e, uint32_t *in_place);

/* One generated base for the process (tests/char_base.h), installed as the
 * project's cooked base. */
static void shared_base(void) {
    if (!g_base_dir[0]) snprintf(g_base_dir, sizeof g_base_dir, "%s", test_char_base_dir());
}

/* The shared base as the project's cooked base files (what a shipped game reads). */
static void install_base(const char *root) {
    shared_base();
    for (int i = 0; i < 3; ++i) {
        char src[700], dst[900];
        snprintf(src, sizeof src, "%s/%s", g_base_dir, kly_char_base_file_names[i]);
        snprintf(dst, sizeof dst, "%s/.klyto/cooked/character", root);
        kly_fs_mkdirs(dst);
        snprintf(dst, sizeof dst, "%s/.klyto/cooked/character/%s", root, kly_char_base_file_names[i]);
        size_t n = 0;
        char *d = kly_fs_read(src, &n);
        KLY_CHECK(d && kly_fs_write(dst, d, n));
        kly_free(d);
    }
}

KLY_TEST(editor_char_panel_edits_with_undo) {
    EdT t;
    edt_init(&t, "char_panel", 1400, 1100, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Chars", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    install_base(kly_editor_project_root(t.ed));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity e = kly_editor_create_entity(t.ed, "Villager", kly_v3(4, 0, 4));
    KLY_REQUIRE(e);
    kly_editor_select(t.ed, e);
    KLY_REQUIRE(kly_editor_show_panel(t.ed, "Character", true));
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "Add character", false));
    edt_frames(&t, 3);
    const KlyCharacter *c = kly_get(ecs, e, KlyCharacter);
    KLY_REQUIRE(c != NULL);
    KlyCharacter def;
    kly_char_init(&def);
    KLY_EXPECT(kly_char_equal(c, &def));
    edt_frames(&t, 2);
    /* generated controls, labelled by geometry */
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Presentation", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Hip width", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Skin tone", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Hair style", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Character preview", NULL));
    /* with a device the preview is the engine renderer's (its own scene) */
    if (t.ed->gpu) {
        const EdScene *ps = ed_char_panel_scene(t.ed);
        KLY_EXPECT(ps != NULL && ps->skins.len == 1);
    }
    /* the project allows no nudity: no such controls */
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "May appear unclothed", NULL));
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "Genitals", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Chest size", NULL)); /* chest form: adult bodies */
    if (t.px) edt_shot(&t, "character_panel");
    /* randomize is one undo step */
    uint32_t depth = kly_undo_depth(kly_editor_undo_stack(t.ed));
    KLY_REQUIRE(edt_click(&t, "Randomize", false));
    edt_frames(&t, 3);
    c = kly_get(ecs, e, KlyCharacter);
    KLY_EXPECT(!kly_char_equal(c, &def));
    KLY_EXPECT_EQ_INT(kly_undo_depth(kly_editor_undo_stack(t.ed)), depth + 1);
    KlyCharacter rnd;
    kly_char_init(&rnd);
    kly_char_copy(&rnd, c);
    if (t.px) edt_shot(&t, "character_panel_random");
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(kly_char_equal(kly_get(ecs, e, KlyCharacter), &def));
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT(kly_char_equal(kly_get(ecs, e, KlyCharacter), &rnd));
    /* save as preset: a character asset */
    KLY_EXPECT(kly_editor_character_save_preset(t.ed, "villager"));
    KLY_EXPECT(!kly_editor_character_save_preset(t.ed, "../oops"));
    char path[800];
    snprintf(path, sizeof path, "%s/assets/characters/villager.kchar", kly_editor_project_root(t.ed));
    KLY_EXPECT(kly_fs_exists(path));
    kly_editor_assets_wait(t.ed);
    KLY_EXPECT(kly_assets_find(kly_editor_assets(t.ed), "characters/villager.kchar") != 0);
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "villager", NULL));
    /* back to the defaults, then the preset button restores it (one step) */
    KLY_EXPECT(kly_editor_undo(t.ed));
    edt_frames(&t, 2);
    KlyEditorRect vr;
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "villager", &vr));
    fprintf(stderr, "    villager at %.0f %.0f %.0f %.0f\n", (double)vr.x, (double)vr.y, (double)vr.w, (double)vr.h);
    KLY_REQUIRE(edt_click(&t, "villager", false));
    edt_frames(&t, 2);
    KLY_REQUIRE(kly_char_equal(kly_get(ecs, e, KlyCharacter), &rnd));
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(kly_char_equal(kly_get(ecs, e, KlyCharacter), &def));
    /* a younger body (the project allows it here) loses its chest controls */
    KlyProject *p = kly_editor_project(t.ed);
    kly_project_set_content(p, (KlyProjectContent){ .nudity = true, .young_ages = true });
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "May appear unclothed", NULL));
    KlyCharacter *m = kly_get_mut(ecs, e, KlyCharacter);
    kly_char_set(m, (uint32_t)kly_char_param_find("age"), 10.0f, &(KlyCharGates){ .young_ages = true });
    edt_frames(&t, 2);
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "Chest size", NULL));
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "May appear unclothed", NULL));
    kly_char_fini(&def);
    kly_char_fini(&rnd);
    edt_fini(&t);
}

/* A garment's fabric is in the Character panel: a combo beside its colour,
 * one undo step. */
KLY_TEST(editor_char_panel_garment_fabric) {
    EdT t;
    edt_init(&t, "char_fabric", 1400, 2400, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Chars", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    install_base(kly_editor_project_root(t.ed));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity e = kly_editor_create_entity(t.ed, "Villager", kly_v3(4, 0, 4));
    KLY_REQUIRE(e);
    kly_editor_select(t.ed, e);
    KLY_REQUIRE(kly_editor_show_panel(t.ed, "Character", true));
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "Add character", false));
    edt_frames(&t, 3);
    KlyCharacter *m = kly_get_mut(ecs, e, KlyCharacter);
    KLY_REQUIRE(m);
    kly_vec_clear(&m->garments);
    kly_char_add_garment(m, KLY_CHAR_GARMENT_TSHIRT, kly_v3(0.25f, 0.45f, 0.7f));
    edt_frames(&t, 3);
    char label[96];
    snprintf(label, sizeof label, "%s fabric", kly_char_garment_label(KLY_CHAR_GARMENT_TSHIRT));
    KLY_REQUIRE(edt_scroll_to(&t, label));
    uint32_t depth = kly_undo_depth(kly_editor_undo_stack(t.ed));
    KLY_REQUIRE(edt_click(&t, label, false));
    edt_frames(&t, 4); /* past the popup's hidden first frame */
    KlyEditorRect dr;
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "Denim", &dr));
    fprintf(stderr, "    Denim at %.0f %.0f %.0f %.0f (window %u)\n", (double)dr.x, (double)dr.y, (double)dr.w, (double)dr.h, t.h);
    KLY_REQUIRE(edt_click(&t, "Denim", false));
    edt_frames(&t, 3);
    const KlyCharacter *c = kly_get(ecs, e, KlyCharacter);
    KLY_REQUIRE(c && c->garments.len == 1);
    KLY_EXPECT_EQ_INT(c->garments.data[0].fabric, KLY_CHAR_FABRIC_DENIM);
    KLY_EXPECT_EQ_INT(kly_undo_depth(kly_editor_undo_stack(t.ed)), depth + 1);
    KLY_EXPECT(kly_editor_undo(t.ed));
    c = kly_get(ecs, e, KlyCharacter);
    KLY_EXPECT(c && c->garments.len == 1 && c->garments.data[0].fabric == KLY_CHAR_FABRIC_DEFAULT);
    edt_fini(&t);
}

/* The viewport draws a character entity as its skinned mesh (no proxy
 * box) with its baked textures: baked through the runtime's path, re-baked by a skeletal edit,
 * only re-weighted by a live shape edit made in the panel. */
KLY_TEST(editor_char_viewport_draws_the_mesh) {
    EdT t;
    edt_init(&t, "char_viewport", 1400, 900, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Chars", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    install_base(kly_editor_project_root(t.ed));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity e = kly_editor_create_entity(t.ed, "Villager", kly_v3(4, 0, 4));
    KLY_REQUIRE(e);
    KlyCharacter c;
    kly_char_init(&c);
    c.hair.style = KLY_CHAR_HAIR_LONG;
    kly_char_add_garment(&c, KLY_CHAR_GARMENT_TSHIRT, kly_v3(0.25f, 0.45f, 0.7f));
    kly_char_add_garment(&c, KLY_CHAR_GARMENT_PANTS, kly_v3(0.2f, 0.2f, 0.25f));
    kly_char_copy(kly_ensure(ecs, e, KlyCharacter), &c);
    kly_editor_select(t.ed, e);
    KLY_REQUIRE(kly_editor_show_panel(t.ed, "Character", true));
    KlyEditor *ed = t.ed;
    ed->vp.cam.pos = kly_v3(4, 1.0f, 7.2f);
    ed->vp.cam.yaw = 0;
    ed->vp.cam.pitch = 0;
    edt_frames(&t, 3);
    /* the first bake is interactive: its refinement lands a few frames later */
    bool pending = true;
    for (int f = 0; f < 400 && pending; ++f) {
        KLY_REQUIRE(ed_char_view_bake(ed, e, &pending, NULL, NULL));
        if (pending) edt_frames(&t, 1);
    }
    KLY_EXPECT(!pending);
    const EdSceneSkin *sk = NULL;
    kly_vec_foreach(EdSceneSkin, s, &ed->scene.skins) if (s->mat_count) sk = s;
    KLY_REQUIRE(sk != NULL);
    KLY_EXPECT(kly_anim_mesh_morph_count(sk->mesh) > 52); /* the expressions and the live shape targets */
    /* the baked textures go with the materials: skin and eyes (with normal
     * and ORM maps), the clothes, the hair's strands and the cards' */
    KLY_EXPECT(sk->texture_count >= 8 && sk->mat_texture != NULL);
    uint32_t textured = 0, mapped = 0, linear = 0;
    for (uint32_t m = 0; sk->mat_texture && m < sk->mat_count; ++m) {
        textured += sk->mat_texture[m][0] >= 0;
        mapped += sk->mat_texture[m][1] >= 0 && sk->mat_texture[m][2] >= 0;
    }
    for (uint32_t ti = 0; ti < sk->texture_count; ++ti) linear += sk->textures[ti].linear;
    KLY_EXPECT(textured >= 3 && mapped >= 2 && linear >= 4);
    uint64_t gen = sk->mesh_gen;
    bool boxed = false;
    kly_vec_foreach(EdSceneBox, b, &ed->scene.boxes) boxed = boxed || b->selected;
    KLY_EXPECT(!boxed);
    if (ed->gpu && ed_gpu_scene(ed->gpu)) {
        EdSceneGpuStats gs = ed_scene_gpu_stats(ed_gpu_scene(ed->gpu));
        KLY_EXPECT(gs.skinned >= 1);
        /* the Character panel's preview is the viewport's instance seen
         * from the panel's camera (one renderer, one instance) */
        KLY_EXPECT(gs.panel_shared);
        KLY_EXPECT_EQ_INT(gs.skin_instances, 1);
    }
    if (t.px) edt_shot(&t, "character_viewport");
    /* the hair is simulated in the viewport: moving the entity, the strand
     * tips trail the head */
    {
        uint32_t n = 0, head = (uint32_t)kly_char_joint_find("Head"), tip = kly_char_joint_count() + 3;
        const KlyMat4 *m = ed_char_view_models(ed, e, &n);
        KLY_REQUIRE(m && n > tip);
        KlyMat4 rel0 = kly_mat4_mul(kly_mat4_inverse(m[head]), m[tip]);
        for (int f = 0; f < 4; ++f) {
            kly_get_mut(ecs, e, KlyTransform)->pos.x += 0.08f;
            edt_frames(&t, 1);
        }
        m = ed_char_view_models(ed, e, &n);
        KlyMat4 rel1 = kly_mat4_mul(kly_mat4_inverse(m[head]), m[tip]);
        float lag = kly_v3_dist(kly_v3(rel0.m[12], rel0.m[13], rel0.m[14]), kly_v3(rel1.m[12], rel1.m[13], rel1.m[14]));
        fprintf(stderr, "    note: viewport hair preview: strand tip %.1f mm off its rest while moving\n", lag * 1e3);
        KLY_EXPECT(lag > 0.002f);
    }
    /* a live shape edit: the same mesh, new weights */
    kly_get_mut(ecs, e, KlyCharacter)->shape.fat_thighs = 0.8f;
    edt_frames(&t, 2);
    sk = NULL;
    kly_vec_foreach(EdSceneSkin, s, &ed->scene.skins) if (s->mat_count) sk = s;
    KLY_REQUIRE(sk != NULL);
    KLY_EXPECT(sk->mesh_gen == gen);
    /* a skeletal edit: the same topology, so the mesh is re-baked in place
     * (the same GPU instance, only what changed uploaded) */
    uint64_t mesh_hash = kly_anim_mesh_hash(sk->mesh);
    uint32_t in_place0 = 0, in_place1 = 0;
    ed_char_view_stats(ed, e, &in_place0);
    uint64_t up0 = ed->gpu && ed_gpu_scene(ed->gpu) ? ed_scene_gpu_stats(ed_gpu_scene(ed->gpu)).rebake_bytes : 0;
    kly_get_mut(ecs, e, KlyCharacter)->shape.hip_width = 0.8f;
    edt_frames(&t, 2);
    sk = NULL;
    kly_vec_foreach(EdSceneSkin, s, &ed->scene.skins) if (s->mat_count) sk = s;
    KLY_REQUIRE(sk != NULL);
    KLY_EXPECT(sk->mesh_gen == gen);
    KLY_EXPECT(kly_anim_mesh_hash(sk->mesh) != mesh_hash);
    ed_char_view_stats(ed, e, &in_place1);
    KLY_EXPECT(in_place1 > in_place0);
    if (ed->gpu && ed_gpu_scene(ed->gpu)) {
        EdSceneGpuStats gs = ed_scene_gpu_stats(ed_gpu_scene(ed->gpu));
        KLY_EXPECT(gs.rebake_bytes > up0);
        KLY_EXPECT_EQ_INT(gs.skin_instances, 1);
    }
    /* a new outfit: another topology, a new mesh */
    kly_char_add_garment(kly_get_mut(ecs, e, KlyCharacter), KLY_CHAR_GARMENT_SHOES, kly_v3(0.1f, 0.1f, 0.1f));
    edt_frames(&t, 2);
    sk = NULL;
    kly_vec_foreach(EdSceneSkin, s, &ed->scene.skins) if (s->mat_count) sk = s;
    KLY_REQUIRE(sk != NULL);
    KLY_EXPECT(sk->mesh_gen != gen);
    if (t.px) edt_shot(&t, "character_viewport_edited");
    /* without the character: back to a box */
    kly_remove(ecs, e, KlyCharacter);
    edt_frames(&t, 2);
    uint32_t chars = 0;
    kly_vec_foreach(EdSceneSkin, s, &ed->scene.skins) chars += s->mat_count != 0;
    KLY_EXPECT_EQ_INT(chars, 0);
    kly_char_fini(&c);
    edt_fini(&t);
}

/* The viewport's hair preview steps by the editor's real elapsed time in
 * fixed 1/60 s steps: frames at 144 Hz step about every 2.4 frames, at
 * 30 Hz twice a frame, after a hitch at most four times; and the animation
 * preview's pose shows on a character whose skeleton has other bones than
 * the preview's (bones found by name; the strand joints the preview's
 * skeleton lacks ride their parent). */
KLY_TEST(editor_char_preview_steps_by_time_and_maps_the_pose) {
    EdT t;
    edt_init(&t, "char_preview_time", 1200, 800, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Chars", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    install_base(kly_editor_project_root(t.ed));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity e = kly_editor_create_entity(t.ed, "Villager", kly_v3(4, 0, 4));
    KLY_REQUIRE(e);
    KlyCharacter c;
    kly_char_init(&c);
    c.hair.style = KLY_CHAR_HAIR_LONG;
    c.hair.length = 1.0f;
    kly_char_copy(kly_ensure(ecs, e, KlyCharacter), &c);
    KlyEditor *ed = t.ed;
    ed->vp.cam.pos = kly_v3(4, 1.0f, 7.2f);
    ed->vp.cam.yaw = 0;
    ed->vp.cam.pitch = 0;
    edt_frames(&t, 3);
    KLY_REQUIRE(ed_char_view_bake(ed, e, NULL, NULL, NULL));
    struct { float dt; int frames; uint64_t lo, hi; } rates[3] = { { 1.0f / 144.0f, 144, 59, 61 }, { 1.0f / 30.0f, 30, 59, 61 }, { 1.0f, 3, 12, 12 } };
    for (int r = 0; r < 3; ++r) {
        uint64_t s0 = ed_char_view_stats(ed, e, NULL);
        for (int f = 0; f < rates[r].frames; ++f) kly_editor_frame(ed, rates[r].dt, t.w, t.h);
        uint64_t steps = ed_char_view_stats(ed, e, NULL) - s0;
        fprintf(stderr, "    note: hair preview: %d frames of %.1f ms took %llu steps\n", rates[r].frames, rates[r].dt * 1e3, (unsigned long long)steps);
        KLY_EXPECT(steps >= rates[r].lo && steps <= rates[r].hi);
    }
    /* a preview skeleton with other strand joints (an older bake's, short
     * hair: more and shorter strands), its head turned by a clip */
    KlyCharacter shorter;
    kly_char_init(&shorter);
    kly_char_copy(&shorter, &c);
    shorter.hair.style = KLY_CHAR_HAIR_SHORT;
    char core[600], anat[600];
    snprintf(core, sizeof core, "%s/humanoid.kcbase", g_base_dir);
    snprintf(anat, sizeof anat, "%s/humanoid_anatomy.kcbase", g_base_dir);
    KlyCharBase *base = kly_char_base_read(core);
    KLY_REQUIRE(base);
    KlyCharBaker *bk = kly_char_baker_create(base);
    KlyCharBakeOptions o = { .gates = kly_char_gates_default(), .no_textures = true };
    kly_char_baker_update(bk, &shorter, &o);
    KlySkeleton *ps = kly_char_bake_skeleton(kly_char_baker_result(bk));
    KLY_REQUIRE(ps);
    uint32_t pc = kly_skeleton_bone_count(ps);
    kly_char_baker_destroy(bk);
    kly_char_base_free(base);
    uint64_t skel = 0x5c4e1e7011u;
    kly_anim_library_add_skeleton(kly_editor_anim_library(ed), skel, ps);
    KlyAnimRig rig = { skel, 0 };
    KLY_REQUIRE(kly_undo_add_component(kly_editor_undo_stack(ed), e, KLY_ID(KlyAnimRig), &rig));
    kly_editor_select(ed, e);
    KLY_REQUIRE(kly_editor_anim_new_clip(ed, "look"));
    KlyQuat q = kly_quat_axis_angle(kly_v3(0, 1, 0), 0.8f);
    const float qv[4] = { q.x, q.y, q.z, q.w };
    for (uint32_t i = 0; i < 4; i++) KLY_REQUIRE(kly_editor_anim_insert_key(ed, "bone:Head.rot", i, qv[i]));
    edt_frames(&t, 3);
    uint32_t n = 0;
    const KlyMat4 *m = ed_char_view_models(ed, e, &n);
    KLY_REQUIRE(m && n != pc);
    uint32_t head = (uint32_t)kly_char_joint_find("Head");
    /* the head turned as the preview poses it (its forward axis turned about Y) */
    KlyVec3 fwd = kly_v3_norm(kly_v3(m[head].m[8], m[head].m[9], m[head].m[10]));
    fprintf(stderr, "    note: preview pose on %u bones from a %u-bone skeleton: head forward (%.2f %.2f %.2f)\n", n, pc, fwd.x, fwd.y, fwd.z);
    KLY_EXPECT(fabsf(fwd.x) > 0.3f);
    kly_char_fini(&shorter);
    kly_char_fini(&c);
    edt_fini(&t);
}

/* A skeletal slider dragged with live shape morphs on (a designed body and
 * face, long hair, a t-shirt and pants): every frame of the drag re-bakes
 * interactively (a new mesh each frame), the frame after the drag starts
 * the refinement in the background and it lands a few frames later, byte
 * for byte the full bake of the final description. Notes the bake, mesh
 * and frame times (frames include drawing; the idle frames' for scale). */
KLY_TEST(editor_char_skeletal_drag_rebakes_interactively) {
    EdT t;
    edt_init(&t, "char_drag", 1400, 900, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Chars", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    install_base(kly_editor_project_root(t.ed));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity e = kly_editor_create_entity(t.ed, "Villager", kly_v3(4, 0, 4));
    KLY_REQUIRE(e);
    KlyCharacter c;
    kly_char_init(&c);
    c.hair.style = KLY_CHAR_HAIR_LONG;
    c.hair.length = 1.0f;
    c.shape.muscle = 0.5f, c.shape.fat = 0.4f, c.shape.fat_thighs = 0.3f, c.shape.nose_width = 0.4f;
    kly_char_add_garment(&c, KLY_CHAR_GARMENT_TSHIRT, kly_v3(0.25f, 0.45f, 0.7f));
    kly_char_add_garment(&c, KLY_CHAR_GARMENT_PANTS, kly_v3(0.2f, 0.2f, 0.25f));
    kly_char_copy(kly_ensure(ecs, e, KlyCharacter), &c);
    kly_editor_select(t.ed, e);
    KLY_REQUIRE(kly_editor_show_panel(t.ed, "Character", true));
    KlyEditor *ed = t.ed;
    ed->vp.cam.pos = kly_v3(4, 1.0f, 7.2f);
    ed->vp.cam.yaw = 0;
    ed->vp.cam.pitch = 0;
    bool pending = true;
    for (int f = 0; f < 400 && pending; ++f) {
        edt_frames(&t, 1);
        KLY_REQUIRE(ed_char_view_bake(ed, e, &pending, NULL, NULL));
    }
    KLY_REQUIRE(!pending);
    /* idle frames */
    double idle = 0;
    for (int f = 0; f < 4; ++f) {
        uint64_t a = kly_time_ns(); // determinism: test timing only
        edt_frames(&t, 1);
        idle += (double)(kly_time_ns() - a) / 1e6 / 4; // determinism: test timing only
    }
    /* the drag: hip width a little further each frame */
    int32_t hip = kly_char_param_find("hip_width");
    double frame = 0, worst = 0, bake = 0, bake_worst = 0, mesh = 0;
    const int n = 12;
    uint32_t pendings = 0;
    for (int f = 0; f < n; ++f) {
        kly_char_set(kly_get_mut(ecs, e, KlyCharacter), (uint32_t)hip, -0.3f + 0.05f * (float)f, &(KlyCharGates){ 0 });
        uint64_t a = kly_time_ns(); // determinism: test timing only
        edt_frames(&t, 1);
        double ms = (double)(kly_time_ns() - a) / 1e6; // determinism: test timing only
        double bk = 0, mk = 0;
        KLY_REQUIRE(ed_char_view_bake(ed, e, &pending, &bk, &mk));
        pendings += pending;
        frame += ms / n, worst = ms > worst ? ms : worst;
        bake += bk / n, bake_worst = bk > bake_worst ? bk : bake_worst, mesh += mk / n;
    }
    KLY_EXPECT_EQ_INT(pendings, n); /* each frame's bake was interactive */
    /* let go: the refinement lands within a few frames */
    uint64_t a = kly_time_ns(); // determinism: test timing only
    int frames = 0;
    for (; frames < 400 && pending; ++frames) {
        edt_frames(&t, 1);
        KLY_REQUIRE(ed_char_view_bake(ed, e, &pending, NULL, NULL));
    }
    double land = (double)(kly_time_ns() - a) / 1e6; // determinism: test timing only
    KLY_EXPECT(!pending);
    /* the full bake's bytes */
    KlyCharacter fin;
    kly_char_init(&fin);
    kly_char_copy(&fin, kly_get(ecs, e, KlyCharacter));
    fin.live_morphs = true;
    char core[600], anat[600];
    snprintf(core, sizeof core, "%s/humanoid.kcbase", g_base_dir);
    snprintf(anat, sizeof anat, "%s/humanoid_anatomy.kcbase", g_base_dir);
    KlyCharBase *base = kly_char_base_read(core);
    KLY_REQUIRE(base);
    size_t sz = 0;
    char *ad = kly_fs_read(anat, &sz);
    KLY_REQUIRE(ad && kly_char_base_load_anatomy(base, ad, sz));
    kly_free(ad);
    KlyCharBaker *fresh = kly_char_baker_create(base);
    KlyCharBakeOptions o = { .gates = kly_char_gates_default(), .texture_size = 512 };
    kly_char_baker_update(fresh, &fin, &o);
    const KlyCharBake *got = ed_char_view_bake(ed, e, NULL, NULL, NULL);
    KLY_REQUIRE(got);
    KLY_EXPECT_EQ_U64(kly_char_bake_hash(got), kly_char_bake_hash(kly_char_baker_result(fresh)));
    kly_char_baker_destroy(fresh);
    kly_char_base_free(base);
    fprintf(stderr,
            "    note: editor skeletal drag (live shapes, long hair, t-shirt and pants): bake %.2f ms (worst %.2f), mesh and skeleton "
            "%.2f ms, frame %.1f ms (worst %.1f; idle frames %.1f ms); refinement landed after %d frames (%.0f ms)\n",
            bake, bake_worst, mesh, frame, worst, idle, frames, land);
    kly_char_fini(&fin);
    kly_char_fini(&c);
    edt_fini(&t);
}

/* A .kchar asset open on its own previews in the Character panel, and an
 * entity with only a KlyCharacterAsset shows that character in the
 * viewport (the game fills its KlyCharacter from the asset). */
KLY_TEST(editor_char_asset_preview_and_asset_entities) {
    EdT t;
    edt_init(&t, "char_asset", 1400, 900, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Chars", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    install_base(kly_editor_project_root(t.ed));
    kly_editor_assets_wait(t.ed);
    KlyEditor *ed = t.ed;
    uint64_t guid = kly_editor_new_character(ed, "ada");
    KLY_REQUIRE(guid);
    KLY_REQUIRE(kly_editor_show_panel(ed, "Character", true));
    edt_frames(&t, 4);
    KLY_EXPECT(kly_editor_ui_find(ed, "Character preview", NULL));
    if (ed->gpu && ed_gpu_scene(ed->gpu)) {
        EdSceneGpuStats gs = ed_scene_gpu_stats(ed_gpu_scene(ed->gpu));
        KLY_EXPECT(gs.panel_shared || gs.panel_skinned >= 1);
    }
    KLY_REQUIRE(kly_editor_character_open(ed, 0)); /* closed */
    KlyEcs *ecs = kly_editor_ecs(ed);
    KlyEntity e = kly_editor_create_entity(ed, "Ada", kly_v3(4, 0, 4));
    KLY_REQUIRE(e);
    kly_set(ecs, e, KlyCharacterAsset, { .asset = guid });
    KLY_EXPECT(!kly_has(ecs, e, KlyCharacter));
    ed->vp.cam.pos = kly_v3(4, 1.0f, 7.2f);
    ed->vp.cam.yaw = 0;
    ed->vp.cam.pitch = 0;
    edt_frames(&t, 3);
    KLY_EXPECT(ed_char_view_bake(ed, e, NULL, NULL, NULL) != NULL);
    bool skinned = false;
    kly_vec_foreach(EdSceneSkin, s, &ed->scene.skins) skinned = skinned || s->mat_count;
    KLY_EXPECT(skinned);
    KLY_EXPECT(!kly_has(ecs, e, KlyCharacter)); /* the asset stays the source */
    edt_fini(&t);
}

/* A .kchar opened on its own (a fresh editor, no world open, the viewport
 * hidden, from the Assets panel's double-click) draws its figure in the
 * Character panel's preview. */
KLY_TEST(editor_char_asset_preview_alone) {
    EdT t;
    edt_init(&t, "char_alone", 1400, 1200, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Chars", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    install_base(kly_editor_project_root(t.ed));
    kly_editor_assets_wait(t.ed);
    KLY_REQUIRE(kly_editor_new_character(t.ed, "solo"));
    char root[700];
    snprintf(root, sizeof root, "%s", kly_editor_project_root(t.ed));
    edt_fini(&t);
    /* a fresh editor on the project; nothing but the panel */
    edt_init(&t, "char_alone2", 1400, 1200, true);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    kly_editor_assets_wait(t.ed);
    kly_editor_show_panel(t.ed, "Viewport", false);
    edt_frames(&t, 2);
    KLY_REQUIRE(ed_open_project_file(t.ed, "assets/characters/solo.kchar"));
    KlyEditorRect r = { 0 };
    for (int i = 0; i < 40; i++) { /* the bake lands within a few frames */
        edt_frames(&t, 1);
        if (kly_editor_ui_find(t.ed, "Character preview", &r) && t.px && edt_ink(&t, r.x, r.y, r.w, r.h, 12) > (uint32_t)(r.w * r.h * 0.03f)) break;
    }
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "Character preview", &r));
    if (t.px) {
        uint32_t ink = edt_ink(&t, r.x, r.y, r.w, r.h, 12);
        fprintf(stderr, "    preview %.0fx%.0f: %u figure pixels\n", (double)r.w, (double)r.h, ink);
        KLY_EXPECT(ink > (uint32_t)(r.w * r.h * 0.03f));
        edt_shot(&t, "character_asset_alone");
    }
    edt_fini(&t);
}

/* Retargeting in the Character panel: a model's clip becomes a project
 * clip for the character's skeleton, one undo step. */
KLY_TEST(editor_char_retarget_a_clip) {
    EdT t;
    edt_init(&t, "char_retarget", 1400, 2400, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Chars", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    install_base(kly_editor_project_root(t.ed));
    KlyStr tests = kly_path_dirname(kly_str(__FILE__));
    KlyStr repo = kly_path_dirname(tests);
    char greeter[700];
    snprintf(greeter, sizeof greeter, "%.*s%sexamples/jac/assets/kit/greeter.gltf", (int)repo.len, repo.ptr, repo.len ? "/" : "");
    const char *one[1] = { greeter };
    KLY_REQUIRE(kly_editor_import_assets(t.ed, one, 1, "kit") == 1);
    kly_editor_assets_wait(t.ed);
    KlyEntity e = kly_editor_create_entity(t.ed, "Villager", kly_v3(4, 0, 4));
    KLY_REQUIRE(e);
    kly_editor_select(t.ed, e);
    KLY_REQUIRE(kly_editor_show_panel(t.ed, "Character", true));
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "Add character", false));
    for (int i = 0; i < 40 && !ed_char_view_bake(t.ed, e, NULL, NULL, NULL); i++) edt_frames(&t, 1);
    KLY_REQUIRE(ed_char_view_bake(t.ed, e, NULL, NULL, NULL));
    edt_frames(&t, 2);
    if (t.rhi) {
        KLY_EXPECT(kly_editor_ui_find(t.ed, "char.retarget.clip", NULL));
        KLY_EXPECT(kly_editor_ui_find(t.ed, "char.retarget", NULL));
    }
    uint64_t model = kly_assets_find(kly_editor_assets(t.ed), "kit/greeter/greeter.gltf");
    KLY_REQUIRE(model);
    KlyAnimLibrary *lib = kly_editor_anim_library(t.ed);
    KLY_REQUIRE(lib);
    for (int i = 0; i < 20 && !kly_anim_library_clip(lib, kly_anim_model_clip_id(model, 0)); i++) edt_frames(&t, 1);
    KLY_REQUIRE(kly_anim_library_clip(lib, kly_anim_model_clip_id(model, 0)));
    KLY_EXPECT(!kly_editor_character_retarget(t.ed, model, 99, "nope", 0)); /* no such clip */
    uint32_t depth = kly_undo_depth(kly_editor_undo_stack(t.ed));
    uint64_t id = kly_editor_character_retarget(t.ed, model, 0, "wave_villager",
                                                KLY_EDITOR_RETARGET_LIMB_LENGTH | KLY_EDITOR_RETARGET_FEET);
    KLY_REQUIRE(id);
    KLY_EXPECT_EQ_INT(kly_undo_depth(kly_editor_undo_stack(t.ed)), depth + 1);
    const KlyClip *c = kly_anim_library_clip(kly_editor_anim_library(t.ed), id);
    KLY_REQUIRE(c);
    KLY_EXPECT_STR(c->name, "wave_villager");
    KLY_EXPECT(c->channels.len > 0);
    KLY_EXPECT(!(c->flags & KLY_CLIP_READ_ONLY));
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(kly_anim_library_clip(kly_editor_anim_library(t.ed), id) == NULL);
    edt_fini(&t);
}

/* The Parts and Wear sections list the project's cooked parts and wear:
 * a part's checkbox adds it with its declared defaults (one undo step),
 * its parameters show as sliders while it is on, a part that would
 * replace another says so. */
KLY_TEST(editor_char_panel_parts_and_wear) {
    EdT t;
    edt_init(&t, "char_parts", 1400, 2400, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Chars", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    const char *root = kly_editor_project_root(t.ed);
    install_base(root);
    /* the library, cooked into the project before the panel first shows */
    char dir[900], path[1000];
    snprintf(dir, sizeof dir, "%s/.klyto/cooked/character", root);
    KlyStrBuf sb = { 0 };
    KlyCharPartDesc horns = { .id = "horns", .label = "Horns", .kind = KLY_CHAR_PART_ADDON, .material = 1, .param_count = 2 };
    horns.params[0] = (KlyCharPartParam){ "length", 0, 1, 0.4f };
    horns.params[1] = (KlyCharPartParam){ "curl", -1, 1, 0 };
    kly_char_part_write_head(&horns, &sb);
    snprintf(path, sizeof path, "%s/parts", dir);
    kly_fs_mkdirs(path);
    snprintf(path, sizeof path, "%s/parts/horns.kpb", dir);
    KLY_CHECK(kly_fs_write(path, sb.data, sb.len));
    kly_sb_clear(&sb);
    KlyCharPartDesc tail = { .id = "tail", .label = "Tail", .param_count = 1, .conflict_count = 1 };
    tail.params[0] = (KlyCharPartParam){ "length", 0.2f, 1.5f, 1.0f };
    snprintf(tail.conflicts[0], sizeof tail.conflicts[0], "horns");
    kly_char_part_write_head(&tail, &sb);
    snprintf(path, sizeof path, "%s/parts/tail.kpb", dir);
    KLY_CHECK(kly_fs_write(path, sb.data, sb.len));
    kly_sb_clear(&sb);
    KlyCharWearDesc boots = { .id = "boots01", .label = "Boots" };
    kly_char_wear_write_head(&boots, &sb);
    snprintf(path, sizeof path, "%s/wear", dir);
    kly_fs_mkdirs(path);
    snprintf(path, sizeof path, "%s/wear/boots01.kwear", dir);
    KLY_CHECK(kly_fs_write(path, sb.data, sb.len));
    kly_sb_free(&sb);

    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity e = kly_editor_create_entity(t.ed, "Villager", kly_v3(4, 0, 4));
    KLY_REQUIRE(e);
    kly_editor_select(t.ed, e);
    KLY_REQUIRE(kly_editor_show_panel(t.ed, "Character", true));
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "Add character", false));
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_scroll_to(&t, "Horns"));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Tail", NULL));
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "Horns length", NULL));
    uint32_t depth = kly_undo_depth(kly_editor_undo_stack(t.ed));
    KLY_REQUIRE(edt_click(&t, "Horns", false));
    edt_frames(&t, 3);
    const KlyCharacter *c = kly_get(ecs, e, KlyCharacter);
    KLY_REQUIRE(c && c->parts.len == 1);
    KLY_EXPECT_STR(c->parts.data[0].id, "horns");
    KLY_EXPECT(c->parts.data[0].params[0] == 0.4f);
    KLY_EXPECT_EQ_INT(kly_undo_depth(kly_editor_undo_stack(t.ed)), depth + 1);
    KLY_EXPECT(edt_scroll_to(&t, "Horns length"));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Horns curl", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Horns colour", NULL));
    /* the wear section lists the boots */
    KLY_EXPECT(edt_scroll_to(&t, "Boots"));
    /* undo takes the horns off again */
    KLY_EXPECT(kly_editor_undo(t.ed));
    edt_frames(&t, 2);
    c = kly_get(ecs, e, KlyCharacter);
    KLY_EXPECT(c && c->parts.len == 0);
    edt_fini(&t);
}

/* The stub library (tests/char_parts_stub.h) cooked into the project: the
 * panel lists its horn, crest and cap with their kinds. Dragging the
 * horn's live "length" slider moves morph weights only (the same mesh, no
 * re-bake in place), as one undo step. With the cap on, the crest is
 * greyed and says it would take the cap off. The cap's tint, undo and
 * redo, and a preset saved as a .kchar keep the parts and wear. */
KLY_TEST(editor_char_parts_and_wear_end_to_end) {
    EdT t;
    edt_init(&t, "char_parts_e2e", 1400, 2400, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Chars", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    const char *root = kly_editor_project_root(t.ed);
    install_base(root);
    char dir[900];
    snprintf(dir, sizeof dir, "%s/.klyto/cooked/character", root);
    KLY_REQUIRE(test_parts_stub_write(test_char_base(), dir));
    KlyEditor *ed = t.ed;
    KlyEcs *ecs = kly_editor_ecs(ed);
    KlyEntity e = kly_editor_create_entity(ed, "Villager", kly_v3(4, 0, 4));
    KLY_REQUIRE(e);
    kly_editor_select(ed, e);
    KLY_REQUIRE(kly_editor_show_panel(ed, "Character", true));
    ed->vp.cam.pos = kly_v3(4, 1.0f, 7.2f);
    ed->vp.cam.yaw = 0;
    ed->vp.cam.pitch = 0;
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "Add character", false));
    edt_frames(&t, 3);
    /* listed with their kinds, nothing greyed yet */
    KLY_REQUIRE(edt_scroll_to(&t, "Test horn"));
    KLY_EXPECT(kly_editor_ui_find(ed, "Test horn: Add-on", NULL));
    KLY_EXPECT(kly_editor_ui_find(ed, "Test crest: Add-on", NULL));
    KLY_EXPECT(kly_editor_ui_find(ed, "Test cap: Clothing", NULL));
    /* the horn on: its defaults, its slider and colour */
    uint32_t depth = kly_undo_depth(kly_editor_undo_stack(ed));
    KLY_REQUIRE(edt_click(&t, "Test horn", false));
    edt_frames(&t, 3);
    const KlyCharacter *c = kly_get(ecs, e, KlyCharacter);
    KLY_REQUIRE(c && c->parts.len == 1);
    KLY_EXPECT(c->parts.data[0].params[0] == 0.3f);
    KLY_EXPECT_EQ_INT(kly_undo_depth(kly_editor_undo_stack(ed)), depth + 1);
    KLY_EXPECT(kly_editor_ui_find(ed, "Test horn colour", NULL));
    /* the bake has the horn and its live morph */
    bool pending = true;
    for (int f = 0; f < 400 && pending; ++f) {
        edt_frames(&t, 1);
        KLY_REQUIRE(ed_char_view_bake(ed, e, &pending, NULL, NULL));
    }
    KLY_EXPECT(!pending);
    const KlyCharBake *b = ed_char_view_bake(ed, e, NULL, NULL, NULL);
    KLY_REQUIRE(b);
    KLY_EXPECT(kly_char_bake_find_material(b, "part.test_horn") >= 0);
    KLY_EXPECT(kly_char_bake_find_morph(b, "part.test_horn.length") >= 0);
    /* a drag on the live slider: weights only, one undo step */
    KLY_REQUIRE(edt_scroll_to(&t, "Test horn length"));
    edt_frames(&t, 2);
    KlyEditorRect r;
    KLY_REQUIRE(kly_editor_ui_find(ed, "Test horn length", &r));
    const EdSceneSkin *sk = NULL;
    kly_vec_foreach(EdSceneSkin, s, &ed->scene.skins) if (s->mat_count) sk = s;
    KLY_REQUIRE(sk != NULL);
    uint64_t gen = sk->mesh_gen, mesh_hash = kly_anim_mesh_hash(sk->mesh);
    uint32_t in_place0 = 0, in_place1 = 0;
    ed_char_view_stats(ed, e, &in_place0);
    depth = kly_undo_depth(kly_editor_undo_stack(ed));
    float y = r.y + r.h * 0.5f, x0 = r.x + r.w * 0.3f, x1 = r.x + r.w * 0.9f;
    KlyEvent mv = { .type = KLY_EVENT_MOUSE_MOTION };
    mv.motion.x = x0, mv.motion.y = y;
    kly_editor_feed(ed, &mv);
    edt_frames(&t, 1);
    KlyEvent bt = { .type = KLY_EVENT_MOUSE_BUTTON_DOWN };
    bt.button.button = KLY_MOUSE_LEFT, bt.button.x = x0, bt.button.y = y, bt.button.clicks = 1;
    kly_editor_feed(ed, &bt);
    edt_frames(&t, 1);
    for (int i = 1; i <= 6; ++i) {
        mv.motion.x = x0 + (x1 - x0) * (float)i / 6;
        kly_editor_feed(ed, &mv);
        edt_frames(&t, 1);
    }
    /* (checked while held: a refinement may land after the release) */
    float held = kly_get(ecs, e, KlyCharacter)->parts.data[0].params[0];
    KLY_EXPECT(held > 0.6f);
    sk = NULL;
    kly_vec_foreach(EdSceneSkin, s, &ed->scene.skins) if (s->mat_count) sk = s;
    KLY_REQUIRE(sk != NULL);
    KLY_EXPECT(sk->mesh_gen == gen);
    KLY_EXPECT_EQ_U64(kly_anim_mesh_hash(sk->mesh), mesh_hash);
    ed_char_view_stats(ed, e, &in_place1);
    KLY_EXPECT_EQ_INT(in_place1, in_place0);
    bt.type = KLY_EVENT_MOUSE_BUTTON_UP, bt.button.x = x1;
    kly_editor_feed(ed, &bt);
    edt_frames(&t, 2);
    KLY_EXPECT_EQ_INT(kly_undo_depth(kly_editor_undo_stack(ed)), depth + 1);
    KlyCharacter horned;
    kly_char_init(&horned);
    kly_char_copy(&horned, kly_get(ecs, e, KlyCharacter));
    /* the cap (one step), its tint; the crest now greyed with the reason */
    KLY_REQUIRE(edt_scroll_to(&t, "Test cap"));
    KLY_REQUIRE(edt_click(&t, "Test cap", false));
    edt_frames(&t, 3);
    c = kly_get(ecs, e, KlyCharacter);
    KLY_REQUIRE(c->wear.len == 1 && c->parts.len == 1);
    KLY_EXPECT(kly_editor_ui_find(ed, "Test cap tint", NULL));
    KLY_EXPECT(kly_editor_ui_find(ed, "Test crest: Add-on. Takes off Test cap", NULL));
    KLY_EXPECT(!kly_editor_ui_find(ed, "Test crest: Add-on", NULL));
    kly_get_mut(ecs, e, KlyCharacter)->wear.data[0].tint = kly_v3(0.2f, 0.4f, 0.6f);
    KlyCharacter capped;
    kly_char_init(&capped);
    kly_char_copy(&capped, kly_get(ecs, e, KlyCharacter));
    /* undo and redo */
    KLY_EXPECT(kly_editor_undo(ed));
    edt_frames(&t, 2);
    KLY_EXPECT(kly_char_equal(kly_get(ecs, e, KlyCharacter), &horned));
    KLY_EXPECT(kly_editor_redo(ed));
    edt_frames(&t, 2);
    c = kly_get(ecs, e, KlyCharacter);
    KLY_REQUIRE(c->wear.len == 1 && c->parts.len == 1);
    KLY_EXPECT_STR(c->wear.data[0].id, "test_cap");
    kly_char_copy(kly_get_mut(ecs, e, KlyCharacter), &capped);
    edt_frames(&t, 2);
    /* a preset: the .kchar has the horn, its length, the cap and its tint;
     * back to the horn alone, then the preset button puts the cap on again */
    KLY_EXPECT(kly_editor_character_save_preset(ed, "capped"));
    char path[1000];
    snprintf(path, sizeof path, "%s/assets/characters/capped.kchar", root);
    KlyCharacter back;
    kly_char_init(&back);
    KLY_REQUIRE(kly_char_load(&back, path, &(KlyCharGates){ 0 }, NULL));
    KLY_REQUIRE(back.wear.len == 1 && back.parts.len == 1);
    KLY_EXPECT_STR(back.wear.data[0].id, "test_cap");
    KLY_EXPECT(back.wear.data[0].tint.x == 0.2f && back.wear.data[0].tint.z == 0.6f);
    KLY_EXPECT_STR(back.parts.data[0].id, "test_horn");
    KLY_EXPECT(back.parts.data[0].params[0] == horned.parts.data[0].params[0]);
    kly_char_fini(&back);
    kly_editor_assets_wait(ed);
    kly_char_copy(kly_get_mut(ecs, e, KlyCharacter), &horned);
    edt_frames(&t, 3);
    /* (the presets are at the panel's top: the wheel over the panel) */
    KLY_REQUIRE(edt_scroll_to_over(&t, "capped", "Test cap"));
    KLY_REQUIRE(edt_click(&t, "capped", false));
    edt_frames(&t, 2);
    KLY_EXPECT(kly_char_equal(kly_get(ecs, e, KlyCharacter), &capped));
    kly_char_fini(&horned);
    kly_char_fini(&capped);
    edt_fini(&t);
}

/* ---- a project's own parts and wear, compiled on import ---- */

static void copy_tree(const char *src, const char *dst) {
    kly_fs_mkdirs(dst);
    KlyPathList names = { 0 };
    if (!kly_fs_list(src, &names)) return;
    kly_vec_foreach(char *, n, &names) {
        KlyStrBuf s = { 0 }, d = { 0 };
        kly_path_join(&s, src, *n);
        kly_path_join(&d, dst, *n);
        if (kly_fs_is_dir(kly_sb_cstr(&s))) {
            copy_tree(kly_sb_cstr(&s), kly_sb_cstr(&d));
        } else {
            size_t size;
            char *data = kly_fs_read(kly_sb_cstr(&s), &size);
            if (data) KLY_CHECK(kly_fs_write(kly_sb_cstr(&d), data, size));
            kly_free(data);
        }
        kly_sb_free(&s);
        kly_sb_free(&d);
    }
    kly_fs_list_free(&names);
}

static void repo_dir(const char *rel, char *out, size_t cap) {
    KlyStr tests = kly_path_dirname(kly_str(__FILE__));
    KlyStr repo = kly_path_dirname(tests);
    snprintf(out, cap, "%.*s%s%s", (int)repo.len, repo.ptr, repo.len ? "/" : "", rel);
}

/* Appends a line to a file. */
static void append_line(const char *path, const char *line) {
    size_t n = 0;
    char *d = kly_fs_read(path, &n);
    KLY_REQUIRE(d);
    KlyStrBuf sb = { 0 };
    kly_sb_append(&sb, (KlyStr){ d, n });
    kly_sb_appendf(&sb, "%s\n", line);
    KLY_CHECK(kly_fs_write(path, sb.data, sb.len));
    kly_sb_free(&sb);
    kly_free(d);
}

/* Waits for the character source compiles out: they run on a cook
 * worker, and an editor frame takes a finished batch (the library swaps
 * then). */
static void settle(EdT *t) {
    EdCharSrc *cs = ed_asset_charsrc(t->ed);
    for (int i = 0; i < 30000 && ed_charsrc_busy(cs); ++i) {
        edt_frames(t, 1);
        if (ed_charsrc_busy(cs)) kly_thread_sleep_ms(2);
    }
    KLY_EXPECT(!ed_charsrc_busy(cs));
}

/* Reimports the asset at rel (relative to assets/): what a changed file
 * gets at the next poll, whatever the file system's mtime resolution;
 * then waits for its compile. */
static void reimport(EdT *t, const char *rel) {
    uint64_t guid = kly_assets_find(kly_editor_assets(t->ed), rel);
    KLY_REQUIRE(guid);
    KLY_EXPECT(kly_editor_asset_reimport(t->ed, guid));
    settle(t);
}

/* A part source folder (the engine's horns, with a licence line) dropped
 * into a project's assets compiles against the project's base after the
 * next poll, on a cook worker (the source shows as compiling and the panel
 * keeps its library meanwhile), into .klyto/cooked/character/project; when
 * the batch is in it shows in the Character panel's Parts (no restart)
 * with the label its .kpart gives, and
 * its licence lands in the project's licences and credits. Changing the
 * source compiles it again and the panel follows; a broken source reports
 * its error (the asset's status and the console) and keeps the last good
 * part; a removed source takes its part away. With the MakeHuman system
 * package (--system=), a starter clothing item copied in with a licence
 * file shows under Wear the same way. */
KLY_TEST(editor_char_imports_part_and_wear_sources) {
    EdT t;
    edt_init(&t, "char_import", 1400, 2400, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Chars", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyEditor *ed = t.ed;
    const char *root = kly_editor_project_root(ed);
    install_base(root);
    char src[700], dst[900], kpart[1000], out[1000];
    repo_dir("assets/character/parts/horns", src, sizeof src);
    KLY_REQUIRE(kly_fs_is_dir(src));
    snprintf(dst, sizeof dst, "%s/assets/characters/parts/horns", root);
    copy_tree(src, dst);
    snprintf(kpart, sizeof kpart, "%s/part.kpart", dst);
    append_line(kpart, "licence \"CC0 1.0\" author=\"Test Author\"");
    kly_editor_assets_poll(ed);
    EdCharSrc *cs = ed_asset_charsrc(ed);
    KLY_REQUIRE(cs);
    EdCharSrcStatus st;
    /* compiling on a worker: the source says so, the panel keeps its
     * library (no horns yet) until the batch is taken */
    KLY_REQUIRE(ed_charsrc_status(cs, "characters/parts/horns/part.kpart", &st));
    KLY_EXPECT(st.compiling && ed_charsrc_busy(cs));
    KLY_EXPECT(kly_char_library_find_part(ed_char_library(ed), "horns") == NULL);
    settle(&t);
    KLY_REQUIRE(ed_charsrc_status(cs, "characters/parts/horns/part.kpart", &st));
    KLY_EXPECT(!st.compiling);
    if (st.error) kly_log_info("horns: %s", st.error);
    KLY_EXPECT(st.compiled && !st.wear && st.error == NULL && st.note == NULL);
    KLY_EXPECT_STR(st.id, "horns");
    snprintf(out, sizeof out, "%s/.klyto/cooked/character/project/parts/horns.kpb", root);
    KLY_EXPECT(kly_fs_exists(out));
    /* the library: the project's own part, read from where it compiled to */
    const KlyCharLibrary *lib = ed_char_library(ed);
    const KlyCharPartDesc *d = kly_char_library_find_part(lib, "horns");
    KLY_REQUIRE(d);
    KLY_EXPECT(strstr(d->path, "/project/parts/horns.kpb") != NULL);
    KLY_EXPECT(d->core_hash == kly_char_base_hash(ed_char_base(ed)));
    /* its licence and credit line */
    char lic[1000];
    snprintf(lic, sizeof lic, "%s/.klyto/cooked/character/project/" KLY_CHAR_PROJECT_LICENCES_FILE, root);
    size_t n = 0;
    char *text = kly_fs_read(lic, &n);
    KLY_REQUIRE(text);
    KLY_EXPECT(strstr(text, "Horns (part): horns") && strstr(text, "Test Author") && strstr(text, "CC0 1.0"));
    kly_free(text);
    /* in the panel at once */
    KlyEntity e = kly_editor_create_entity(ed, "Villager", kly_v3(4, 0, 4));
    KLY_REQUIRE(e);
    kly_editor_select(ed, e);
    KLY_REQUIRE(kly_editor_show_panel(ed, "Character", true));
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "Add character", false));
    edt_frames(&t, 3);
    KLY_EXPECT(edt_scroll_to(&t, "Horns"));
    KLY_REQUIRE(edt_click(&t, "Horns", false));
    edt_frames(&t, 3);
    const KlyCharacter *c = kly_get(kly_editor_ecs(ed), e, KlyCharacter);
    KLY_REQUIRE(c && c->parts.len == 1);
    KLY_EXPECT_STR(c->parts.data[0].id, "horns");
    uint32_t failures0 = 0;
    uint32_t compiles0 = ed_charsrc_stats(cs, &failures0, NULL);
    /* a nothing-changed poll compiles nothing */
    kly_editor_assets_poll(ed);
    KLY_EXPECT(!ed_charsrc_busy(cs));
    KLY_EXPECT_EQ_U64(ed_charsrc_stats(cs, NULL, NULL), compiles0);
    /* the source changed: it compiles again and the panel shows the new label */
    size_t kn = 0;
    char *orig = kly_fs_read(kpart, &kn);
    KLY_REQUIRE(orig);
    KlyStrBuf ed_text = { 0 };
    kly_sb_append(&ed_text, (KlyStr){ orig, kn });
    char *at = strstr(ed_text.data, "label=\"Horns\"");
    KLY_REQUIRE(at);
    memcpy(at, "label=\"Hornz\"", 13);
    KLY_CHECK(kly_fs_write(kpart, ed_text.data, ed_text.len));
    kly_sb_free(&ed_text);
    reimport(&t, "characters/parts/horns/part.kpart");
    KLY_EXPECT(ed_charsrc_stats(cs, NULL, NULL) == compiles0 + 1);
    lib = ed_char_library(ed);
    d = kly_char_library_find_part(lib, "horns");
    KLY_REQUIRE(d);
    KLY_EXPECT_STR(d->label, "Hornz");
    edt_frames(&t, 3);
    KLY_EXPECT(edt_scroll_to(&t, "Hornz"));
    /* the character wearing it re-bakes with the new file (its view is the new library's) */
    KLY_EXPECT(ed_char_view_bake(ed, e, NULL, NULL, NULL) != NULL);
    /* broken: an unknown node; the error shows, the last good part stays */
    append_line(kpart, "wings 2");
    reimport(&t, "characters/parts/horns/part.kpart");
    KLY_REQUIRE(ed_charsrc_status(cs, "characters/parts/horns/part.kpart", &st));
    KLY_EXPECT(!st.compiled && st.has_output && st.error && strstr(st.error, "unknown node"));
    uint32_t failures = 0;
    ed_charsrc_stats(cs, &failures, NULL);
    KLY_EXPECT_EQ_U64(failures, failures0 + 1);
    KLY_EXPECT(kly_fs_exists(out));
    KLY_EXPECT(kly_char_library_find_part(ed_char_library(ed), "horns") != NULL);
    /* the asset's details say why */
    kly_editor_show_panel(ed, "Assets", true);
    edt_frames(&t, 2);
    /* a replace part whose ring doesn't exist: an error naming the ring node */
    KLY_CHECK(kly_fs_write(kpart, orig, kn));
    append_line(kpart, "ring \"tail_tip\"");
    reimport(&t, "characters/parts/horns/part.kpart");
    KLY_REQUIRE(ed_charsrc_status(cs, "characters/parts/horns/part.kpart", &st));
    KLY_EXPECT(!st.compiled && st.error && strstr(st.error, "ring"));
    /* fixed again, then removed: its part goes */
    KLY_CHECK(kly_fs_write(kpart, orig, kn));
    kly_free(orig);
    reimport(&t, "characters/parts/horns/part.kpart");
    KLY_REQUIRE(ed_charsrc_status(cs, "characters/parts/horns/part.kpart", &st));
    KLY_EXPECT(st.compiled && !st.error);
    KLY_EXPECT(kly_fs_remove_tree(dst));
    kly_editor_assets_poll(ed);
    settle(&t);
    KLY_EXPECT(!ed_charsrc_status(cs, "characters/parts/horns/part.kpart", &st));
    KLY_EXPECT(!kly_fs_exists(out));
    KLY_EXPECT(kly_char_library_find_part(ed_char_library(ed), "horns") == NULL);
    edt_frames(&t, 3);
    /* a starter clothing item as the project's own (needs the system package) */
    const char *sys = getenv("KLY_TEST_MH_SYSTEM");
    if (sys && sys[0]) {
        char clo[700], wdst[900], file[1000];
        snprintf(clo, sizeof clo, "%s/assets/clothes/shoes02", sys);
        if (!kly_fs_is_dir(clo)) snprintf(clo, sizeof clo, "%s/clothes/shoes02", sys);
        KLY_REQUIRE(kly_fs_is_dir(clo));
        snprintf(wdst, sizeof wdst, "%s/assets/characters/wear/test_shoes", root);
        copy_tree(clo, wdst);
        /* the item's id is its .mhclo's name */
        snprintf(file, sizeof file, "%s/shoes02.mhclo", wdst);
        char to[1000];
        snprintf(to, sizeof to, "%s/test_shoes.mhclo", wdst);
        KLY_REQUIRE(kly_fs_rename(file, to));
        snprintf(file, sizeof file, "%s/licence", wdst);
        static const char licence[] = "label: Test shoes\nauthor: core-assets\nlicence: CC0\n";
        KLY_CHECK(kly_fs_write(file, licence, sizeof licence - 1));
        kly_editor_assets_poll(ed);
        settle(&t);
        KLY_REQUIRE(ed_charsrc_status(cs, "characters/wear/test_shoes/test_shoes.mhclo", &st));
        if (st.error) kly_log_info("test_shoes: %s", st.error);
        KLY_EXPECT(st.compiled && st.wear && !st.note);
        const KlyCharWearDesc *w = kly_char_library_find_wear(ed_char_library(ed), "test_shoes");
        KLY_REQUIRE(w);
        KLY_EXPECT_STR(w->label, "Test shoes");
        KLY_EXPECT(w->kind == KLY_CHAR_WEAR_CLOTHING && w->diffuse[0]);
        KLY_EXPECT(strstr(w->path, "/project/wear/test_shoes.kwear") != NULL);
        edt_frames(&t, 3);
        KLY_EXPECT(edt_scroll_to(&t, "Test shoes"));
    }
    edt_fini(&t);
}

/* Character panel > Parts > Export Part Guide... (and Tools > Export Part
 * Guide...): the project's base's guide, the same JSON klyto-charbase
 * --emit-part-guide writes; by default to <project>/characters/
 * part_guide.json. Without a native dialog the command asks for a typed
 * path, offering that default. */
KLY_TEST(editor_char_exports_the_part_guide) {
    EdT t;
    edt_init(&t, "char_guide", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Guide", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyEditor *ed = t.ed;
    install_base(kly_editor_project_root(ed));
    char path[1000];
    ed_char_part_guide_path(ed, path, sizeof path);
    KLY_EXPECT(strstr(path, "/characters/part_guide.json") != NULL);
    KLY_REQUIRE(ed_char_export_part_guide(ed, NULL));
    size_t n = 0;
    char *text = kly_fs_read(path, &n);
    KLY_REQUIRE(text && n > 1000);
    KLY_EXPECT(text[0] == '{');
    /* the same bytes as the base's guide written directly */
    KlyStrBuf want = { 0 };
    part_guide_write((const CharBase *)ed_char_base(ed), &want);
    KLY_EXPECT(want.len == n && !memcmp(want.data, text, n));
    kly_sb_free(&want);
    kly_free(text);
    /* elsewhere */
    char other[1000];
    snprintf(other, sizeof other, "%s/out/guide.json", t.dir);
    KLY_EXPECT(ed_char_export_part_guide(ed, other) && kly_fs_exists(other));
    /* the command asks where */
    KLY_EXPECT(kly_editor_run_command(ed, "character.export_part_guide"));
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_prompt(ed) == KLY_EDITOR_PROMPT_PATH);
    edt_fini(&t);
}

/* The project's Underwear on bodies option: bodies without anatomy wear
 * briefs, and the Underwear top toggle (shown only with the option on)
 * adds the top; a project setting that saves with the project. */
KLY_TEST(editor_char_project_underwear) {
    EdT t;
    edt_init(&t, "char_underwear", 1400, 900, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Chars", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    install_base(kly_editor_project_root(t.ed));
    KlyEditor *ed = t.ed;
    KlyEcs *ecs = kly_editor_ecs(ed);
    KlyEntity e = kly_editor_create_entity(ed, "Ada", kly_v3(4, 0, 4));
    KLY_REQUIRE(e);
    KlyCharacter c;
    kly_char_init(&c);
    c.cover_top = true;
    kly_char_copy(kly_ensure(ecs, e, KlyCharacter), &c);
    kly_editor_select(ed, e);
    KLY_REQUIRE(kly_editor_show_panel(ed, "Character", true));
    for (int on = 0; on < 2; ++on) {
        KLY_EXPECT(kly_editor_set_project_underwear(ed, on != 0));
        KLY_EXPECT(kly_project_content(kly_editor_project(ed)).underwear == (on != 0));
        bool pending = true;
        const KlyCharBake *b = NULL;
        for (int f = 0; f < 400 && (pending || !b); ++f) {
            edt_frames(&t, 1);
            b = ed_char_view_bake(ed, e, &pending, NULL, NULL);
        }
        KLY_REQUIRE(b != NULL);
        KLY_EXPECT((kly_char_bake_find_material(b, "garment.briefs") >= 0) == (on != 0));
        KLY_EXPECT((kly_char_bake_find_material(b, "garment.top") >= 0) == (on != 0));
        KLY_EXPECT(kly_editor_ui_find(ed, "Underwear top", NULL) == (on != 0));
    }
    KLY_EXPECT(kly_editor_save(ed));
    char path[900];
    snprintf(path, sizeof path, "%s/project.kproj", kly_editor_project_root(ed));
    size_t n = 0;
    char *text = kly_fs_read(path, &n);
    KLY_REQUIRE(text);
    KLY_EXPECT(strstr(text, "underwear=#true") != NULL);
    kly_free(text);
    kly_char_fini(&c);
    edt_fini(&t);
}

/* The Character panel's expression preview: the chosen face shape at its
 * strength on the panel's front view and the viewport's character, never
 * in the .kchar or the undo history; unknown names refused, none clears. */
KLY_TEST(editor_char_expression_preview) {
    EdT t;
    edt_init(&t, "char_expression", 1400, 900, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Chars", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    install_base(kly_editor_project_root(t.ed));
    KlyEditor *ed = t.ed;
    KlyEcs *ecs = kly_editor_ecs(ed);
    KlyEntity e = kly_editor_create_entity(ed, "Ada", kly_v3(4, 0, 4));
    KLY_REQUIRE(e);
    KlyCharacter c;
    kly_char_init(&c);
    kly_char_copy(kly_ensure(ecs, e, KlyCharacter), &c);
    kly_editor_select(ed, e);
    KLY_REQUIRE(kly_editor_show_panel(ed, "Character", true));
    bool pending = true;
    for (int f = 0; f < 400 && pending; ++f) {
        edt_frames(&t, 1);
        if (!ed_char_view_bake(ed, e, &pending, NULL, NULL)) pending = true;
    }
    KLY_EXPECT(kly_editor_ui_find(ed, "Expression", NULL) && kly_editor_ui_find(ed, "Expression strength", NULL));
    float w0 = ed_char_preview_morph_weight(ed, e, "jawOpen");
    KLY_EXPECT(w0 == w0 && w0 < 0.01f);
    uint32_t undo0 = kly_undo_depth(kly_editor_undo_stack(ed));
    KLY_EXPECT(!ed_char_set_expression_preview(ed, e, "noSuchShape", 1.0f));
    KLY_EXPECT(ed_char_set_expression_preview(ed, e, "jawOpen", 0.6f));
    edt_frames(&t, 2);
    KLY_EXPECT_NEAR(ed_char_preview_morph_weight(ed, e, "jawOpen"), 0.6f, 1e-5);
    KLY_EXPECT(ed_char_preview_morph_weight(ed, e, "eyeBlinkLeft") < 0.01f);
    KLY_EXPECT(ed_char_set_expression_preview(ed, e, "jawOpen", 4.0f)); /* clamped */
    KLY_EXPECT_NEAR(ed_char_preview_morph_weight(ed, e, "jawOpen"), 1.0f, 1e-5);
    /* only a preview: not on the character, not an undo step */
    KLY_EXPECT(kly_char_equal(kly_get(ecs, e, KlyCharacter), &c));
    KLY_EXPECT_EQ_INT(kly_undo_depth(kly_editor_undo_stack(ed)), undo0);
    KLY_EXPECT(ed_char_set_expression_preview(ed, e, NULL, 1.0f));
    edt_frames(&t, 2);
    KLY_EXPECT(ed_char_preview_morph_weight(ed, e, "jawOpen") < 0.01f);
    kly_char_fini(&c);
    edt_fini(&t);
}
