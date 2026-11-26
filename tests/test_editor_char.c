/* The editor's Character panel: the creator's controls for the selected
 * entity's KlyCharacter, one undo step per edit, gated like the game's,
 * randomize, presets saved as .kchar assets, and the baked preview.
 * Screenshots (KLY_EDITOR_SCREENSHOTS) of the panel. */
#include "test_editor_util.h"
#include "editor/ed_internal.h"
#include "kly/anim.h"
#include "kly/assets.h"
#include "kly/character.h"
#include "kly/editor_undo.h"
#include "kly/ecs.h"
#include "kly/world.h"

static char g_base_dir[512];

/* One generated base for the process, installed as the project's cooked base. */
static void shared_base(void) {
    kly_test_allow_leaks();
    if (g_base_dir[0]) return;
    snprintf(g_base_dir, sizeof g_base_dir, "%s/ed_char_base", kly_test_tmpdir());
    kly_fs_mkdirs(g_base_dir);
    char core[600], anat[600];
    snprintf(core, sizeof core, "%s/humanoid.kcbase", g_base_dir);
    snprintf(anat, sizeof anat, "%s/humanoid_anatomy.kcbase", g_base_dir);
    KlyCharBase *b = kly_char_base_generate(&(KlyCharBaseDesc){ .anatomy = true });
    KLY_CHECK(b && kly_char_base_write(b, core, anat));
    kly_char_base_free(b);
}

/* The shared base as the project's cooked base files (what a shipped game reads). */
static void install_base(const char *root) {
    shared_base();
    static const char *const names[2] = { "humanoid.kcbase", "humanoid_anatomy.kcbase" };
    for (int i = 0; i < 2; ++i) {
        char src[700], dst[900];
        snprintf(src, sizeof src, "%s/%s", g_base_dir, names[i]);
        snprintf(dst, sizeof dst, "%s/.klyto/cooked/character", root);
        kly_fs_mkdirs(dst);
        snprintf(dst, sizeof dst, "%s/.klyto/cooked/character/%s", root, names[i]);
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
    const EdSceneSkin *sk = NULL;
    kly_vec_foreach(EdSceneSkin, s, &ed->scene.skins) if (s->mat_count) sk = s;
    KLY_REQUIRE(sk != NULL);
    KLY_EXPECT(kly_anim_mesh_morph_count(sk->mesh) > 52); /* the expressions and the live shape targets */
    /* the baked textures go with the materials: skin, eyes and the hair cards' strands */
    KLY_EXPECT(sk->texture_count == 3 && sk->mat_texture != NULL);
    uint32_t textured = 0;
    for (uint32_t m = 0; sk->mat_texture && m < sk->mat_count; ++m) textured += sk->mat_texture[m] >= 0;
    KLY_EXPECT(textured >= 3);
    uint64_t gen = sk->mesh_gen;
    bool boxed = false;
    kly_vec_foreach(EdSceneBox, b, &ed->scene.boxes) boxed = boxed || b->selected;
    KLY_EXPECT(!boxed);
    if (ed->gpu && ed_gpu_scene(ed->gpu)) KLY_EXPECT(ed_scene_gpu_stats(ed_gpu_scene(ed->gpu)).skinned >= 1);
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
    kly_get_mut(ecs, e, KlyCharacter)->shape.fat = 0.8f;
    edt_frames(&t, 2);
    sk = NULL;
    kly_vec_foreach(EdSceneSkin, s, &ed->scene.skins) if (s->mat_count) sk = s;
    KLY_REQUIRE(sk != NULL);
    KLY_EXPECT(sk->mesh_gen == gen);
    /* a skeletal edit: a new mesh */
    kly_get_mut(ecs, e, KlyCharacter)->shape.hip_width = 0.8f;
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
