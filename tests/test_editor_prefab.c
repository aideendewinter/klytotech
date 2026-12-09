/* Prefabs in the editor: Outliner > Create Prefab..., placing one from the
 * Assets panel, overrides with Revert in the Inspector, Apply, opening a
 * prefab to edit and save, instances synced when a zone loads, and the
 * cooked prefab. */
#include "editor/ed_internal.h"
#include "kly/assets.h"
#include "kly/ecs.h"
#include "kly/editor_undo.h"
#include "kly/prefab.h"
#include "kly/runtime.h"
#include "kly/world.h"
#include "test_editor_util.h"

static void right_click_anchor(EdT *t, const char *label) {
    KlyEditorRect r;
    if (!kly_editor_ui_find(t->ed, label, &r)) {
        fprintf(stderr, "    (no UI anchor '%s')\n", label);
        return;
    }
    float x = r.x + r.w * 0.5f, y = r.y + r.h * 0.5f;
    KlyEvent e = { .type = KLY_EVENT_MOUSE_MOTION };
    e.motion.x = x;
    e.motion.y = y;
    kly_editor_feed(t->ed, &e);
    KlyEvent d = { .type = KLY_EVENT_MOUSE_BUTTON_DOWN };
    d.button.button = KLY_MOUSE_RIGHT;
    d.button.x = x;
    d.button.y = y;
    d.button.clicks = 1;
    kly_editor_feed(t->ed, &d);
    d.type = KLY_EVENT_MOUSE_BUTTON_UP;
    kly_editor_feed(t->ed, &d);
}

static KlyId link_id(EdT *t) { return kly_component_lookup(kly_editor_ecs(t->ed), "KlyPrefabLink"); }

static const KlyPrefabLink *link_of(EdT *t, KlyEntity e) {
    KlyId id = link_id(t);
    return id && e ? kly_get_id(kly_editor_ecs(t->ed), e, id) : NULL;
}

/* The first child of e (ChildOf), 0 if none. */
static KlyEntity child_of(EdT *t, KlyEntity e) {
    KlyEcs *ecs = kly_editor_ecs(t->ed);
    KlyEntity out[4];
    uint32_t n = kly_prefab_members(ecs, e, out, 4);
    return n > 1 ? out[1] : 0;
}

static float intensity(EdT *t, KlyEntity e) {
    const KlyLight *l = kly_get(kly_editor_ecs(t->ed), e, KlyLight);
    return l ? l->intensity : -1.0f;
}

static float range(EdT *t, KlyEntity e) {
    const KlyLight *l = kly_get(kly_editor_ecs(t->ed), e, KlyLight);
    return l ? l->range : -1.0f;
}

static bool overrides_have(EdT *t, KlyEntity e, const char *line) {
    KlyStrBuf sb = { 0 };
    kly_editor_prefab_overrides(t->ed, e, &sb);
    char want[128];
    snprintf(want, sizeof want, "%s\n", line);
    bool has = sb.data && strstr(sb.data, want) != NULL;
    kly_sb_free(&sb);
    return has;
}

/* A lamp with a bulb (a light, intensity 4) under it. */
static KlyEntity make_lamp(EdT *t) {
    KlyEcs *ecs = kly_editor_ecs(t->ed);
    KlyUndoStack *u = kly_editor_undo_stack(t->ed);
    KlyEntity lamp = kly_editor_create_entity(t->ed, "Lamp", kly_v3(60, 0, 60));
    KlyEntity bulb = kly_editor_create_entity(t->ed, "Bulb", kly_v3(60, 2, 60));
    KLY_CHECK(lamp && bulb);
    kly_undo_add_component(u, bulb, kly_pair(KLY_ID(ChildOf), lamp), NULL);
    kly_undo_add_component(u, bulb, KLY_ID(KlyLight), &(KlyLight){ .color = { 1, 1, 1 }, .intensity = 4, .range = 5 });
    kly_get_mut(ecs, bulb, KlyTransform)->pos = kly_v3(0, 2, 0); /* under the lamp */
    return lamp;
}

KLY_TEST(editor_prefab_create_place_override_revert_apply) {
    EdT t;
    edt_init(&t, "prefab_flow", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Prefabs", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyUndoStack *u = kly_editor_undo_stack(t.ed);
    KlyEntity lamp = make_lamp(&t);
    KlyEntity bulb = child_of(&t, lamp);
    KLY_REQUIRE(bulb != 0);

    /* Outliner > Create Prefab...: the dialog, filled in, then Create */
    kly_editor_show_panel(t.ed, "Outliner", true);
    edt_frames(&t, 3);
    right_click_anchor(&t, "Lamp");
    edt_frames(&t, 4);
    KLY_REQUIRE(edt_click(&t, "outliner.create_prefab", false));
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "prefab.path", NULL));
    uint32_t depth = kly_undo_depth(u);
    KLY_REQUIRE(edt_click(&t, "prefab.create", false));
    edt_frames(&t, 3);
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "prefab.path", NULL)); /* closed */
    char path[800];
    snprintf(path, sizeof path, "%s/assets/prefabs/Lamp.kprefab", kly_editor_project_root(t.ed));
    KLY_REQUIRE(kly_fs_exists(path));
    KLY_EXPECT_EQ_INT(kly_undo_depth(u), depth + 1); /* the links: one step */
    kly_editor_assets_wait(t.ed);
    KlyAssetDb *db = kly_editor_assets(t.ed);
    uint64_t guid = kly_assets_find(db, "prefabs/Lamp.kprefab");
    KLY_REQUIRE(guid != 0);
    KLY_REQUIRE(link_of(&t, lamp) && link_of(&t, bulb));
    KLY_EXPECT_EQ_U64(link_of(&t, lamp)->prefab, guid);
    KLY_EXPECT_EQ_INT((int)link_of(&t, lamp)->node, 0);
    KLY_EXPECT_EQ_INT((int)link_of(&t, bulb)->node, 1);
    KLY_EXPECT_EQ_INT((int)kly_editor_prefab_overrides(t.ed, lamp, NULL), 0);
    KLY_EXPECT_EQ_U64(kly_editor_prefab_root(t.ed, bulb), lamp);
    /* a second Create Prefab on the same path is refused */
    KLY_EXPECT(!kly_editor_create_prefab(t.ed, lamp, "prefabs/Lamp", NULL));

    /* cooked: the canonical text, which parses */
    KlyMappedFile f;
    KLY_REQUIRE(kly_assets_map(db, guid, &f));
    KlyPrefab *cooked = kly_prefab_parse_cooked(f.data, f.size, NULL);
    kly_cooked_unmap(&f);
    KLY_REQUIRE(cooked != NULL);
    KLY_EXPECT_EQ_INT((int)kly_prefab_count(cooked), 2);
    KLY_EXPECT_EQ_INT(kly_prefab_parent(cooked, 1), 0);
    KLY_EXPECT(kly_prefab_component_node(cooked, 1, "KlyLight") != NULL);
    kly_prefab_free(cooked);

    /* place it: drag from the Assets panel into the viewport */
    kly_editor_show_panel(t.ed, "Assets", true);
    edt_frames(&t, 70);
    KlyEntity inst = 0;
    if (edt_click(&t, "assets.folder.prefabs", true)) {
        edt_frames(&t, 5);
        if (edt_drag(&t, "asset.prefabs/Lamp.kprefab", "viewport.image")) inst = kly_editor_selected(t.ed);
    }
    if (!inst || inst == lamp) inst = kly_editor_place_prefab(t.ed, guid, kly_v3(70, 0, 60));
    KLY_REQUIRE(inst != 0 && inst != lamp);
    KLY_EXPECT_STR(kly_entity_name(ecs, inst), "Lamp");
    KlyEntity ibulb = child_of(&t, inst);
    KLY_REQUIRE(ibulb != 0 && ibulb != bulb);
    KLY_EXPECT_NEAR(intensity(&t, ibulb), 4.0, 1e-6);
    KLY_EXPECT_NEAR(kly_get(ecs, ibulb, KlyTransform)->pos.y, 2.0, 1e-6);
    KLY_EXPECT(kly_entity_guid(ecs, inst) != kly_entity_guid(ecs, lamp));
    KLY_EXPECT_EQ_U64(link_of(&t, inst)->prefab, guid);
    /* undo takes the placement back, root and child */
    uint64_t inst_guid = kly_entity_guid(ecs, inst), ibulb_guid = kly_entity_guid(ecs, ibulb);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(!kly_entity_by_guid(ecs, inst_guid) && !kly_entity_by_guid(ecs, ibulb_guid));
    KLY_EXPECT(kly_editor_redo(t.ed));
    inst = kly_entity_by_guid(ecs, inst_guid);
    ibulb = kly_entity_by_guid(ecs, ibulb_guid);
    KLY_REQUIRE(inst && ibulb);

    /* an override: the instance's bulb brighter; moving the root isn't one */
    float bright = 8.0f;
    KLY_REQUIRE(kly_undo_set_field(u, ibulb, KLY_ID(KlyLight), "intensity", &bright));
    KlyVec3 moved = kly_v3(72, 0, 61);
    KLY_REQUIRE(kly_undo_set_field(u, inst, KLY_ID(KlyTransform), "pos", &moved));
    edt_frames(&t, 2);
    KLY_EXPECT(overrides_have(&t, ibulb, "KlyLight.intensity"));
    KLY_EXPECT_EQ_INT((int)kly_editor_prefab_overrides(t.ed, inst, NULL), 0);

    /* the Inspector: the prefab bar and the field's revert arrow */
    kly_editor_select(t.ed, ibulb);
    kly_editor_show_panel(t.ed, "Inspector", true);
    edt_frames(&t, 4);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "inspector.prefab", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "inspector.revert.KlyLight", NULL));
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "inspector.revert.KlyLight.range", NULL)); /* not overridden */

    /* Apply the original with a longer range: the other instance takes the
     * range and keeps its own intensity */
    float far = 9.0f;
    KLY_REQUIRE(kly_undo_set_field(u, bulb, KLY_ID(KlyLight), "range", &far));
    edt_frames(&t, 2);
    KLY_EXPECT(overrides_have(&t, bulb, "KlyLight.range"));
    KLY_REQUIRE(kly_editor_prefab_apply(t.ed, lamp));
    KLY_EXPECT_NEAR(range(&t, ibulb), 9.0, 1e-6);
    KLY_EXPECT_NEAR(intensity(&t, ibulb), 8.0, 1e-6);
    KLY_EXPECT_EQ_INT((int)kly_editor_prefab_overrides(t.ed, bulb, NULL), 0);
    size_t n = 0;
    char *text = kly_fs_read(path, &n);
    KLY_REQUIRE(text != NULL);
    KLY_EXPECT(strstr(text, "range=9.0") != NULL);
    kly_free(text);
    /* the instance's root stays where it was put */
    KLY_EXPECT_NEAR(kly_get(ecs, inst, KlyTransform)->pos.x, 72.0, 1e-6);

    /* Revert the field from the Inspector: one undo step */
    edt_frames(&t, 3);
    depth = kly_undo_depth(u);
    if (kly_editor_ui_find(t.ed, "inspector.revert.KlyLight.intensity", NULL)) {
        KLY_EXPECT(edt_click(&t, "inspector.revert.KlyLight.intensity", false));
        edt_frames(&t, 3);
    } else {
        kly_editor_prefab_revert(t.ed, ibulb, "KlyLight", "intensity");
    }
    KLY_EXPECT_NEAR(intensity(&t, ibulb), 4.0, 1e-6);
    KLY_EXPECT(!overrides_have(&t, ibulb, "KlyLight.intensity"));
    KLY_EXPECT_EQ_INT(kly_undo_depth(u), depth + 1);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_NEAR(intensity(&t, ibulb), 8.0, 1e-6);

    /* an added component and a removed child, then Revert All */
    KLY_REQUIRE(kly_undo_add_component(u, inst, KLY_ID(KlyLight), &(KlyLight){ .intensity = 1 }));
    KLY_REQUIRE(kly_undo_delete_entity(u, ibulb));
    edt_frames(&t, 2);
    KLY_EXPECT(overrides_have(&t, inst, "+KlyLight"));
    KLY_EXPECT(overrides_have(&t, inst, "-#1"));
    KLY_EXPECT(kly_editor_prefab_revert(t.ed, inst, NULL, NULL));
    KLY_EXPECT(!kly_has(ecs, inst, KlyLight));
    ibulb = child_of(&t, inst);
    KLY_REQUIRE(ibulb != 0);
    KLY_EXPECT_NEAR(intensity(&t, ibulb), 4.0, 1e-6);
    KLY_EXPECT_NEAR(range(&t, ibulb), 9.0, 1e-6);
    KLY_EXPECT_EQ_INT((int)kly_editor_prefab_overrides(t.ed, inst, NULL), 0);

    /* Unpack: plain entities (undoable) */
    KLY_EXPECT(kly_editor_prefab_unpack(t.ed, inst));
    KLY_EXPECT(link_of(&t, inst) == NULL);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(link_of(&t, inst) != NULL);
    edt_fini(&t);
}

/* Open a prefab, change it, Save Prefab, Close Prefab; a zone saved with an
 * instance loads it linked, and takes a change made to the prefab while it
 * wasn't loaded (keeping its overrides). */
KLY_TEST(editor_prefab_open_save_and_sync_on_load) {
    EdT t;
    edt_init(&t, "prefab_open", 1280, 800, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Prefabs", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyUndoStack *u = kly_editor_undo_stack(t.ed);
    KlyEntity lamp = make_lamp(&t);
    uint64_t guid = 0;
    KLY_REQUIRE(kly_editor_create_prefab(t.ed, lamp, "props/lamp", &guid));
    kly_editor_assets_wait(t.ed);
    KLY_REQUIRE(guid != 0);
    KLY_EXPECT_EQ_U64(kly_assets_find(kly_editor_assets(t.ed), "props/lamp.kprefab"), guid);
    KlyEntity bulb = child_of(&t, lamp);
    float dim = 2.0f;
    KLY_REQUIRE(kly_undo_set_field(u, bulb, KLY_ID(KlyLight), "intensity", &dim)); /* an override */
    edt_frames(&t, 2);
    uint64_t lamp_guid = kly_entity_guid(ecs, lamp);

    /* open it (as a double-click in Assets): an instance to edit */
    KLY_REQUIRE(ed_open_project_file(t.ed, "assets/props/lamp.kprefab"));
    KLY_EXPECT_EQ_U64(kly_editor_open_prefab_guid(t.ed), guid);
    KlyEntity open = kly_editor_selected(t.ed);
    KLY_REQUIRE(open != 0 && open != lamp);
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "inspector.prefab.save", NULL));
    KlyEntity obulb = child_of(&t, open);
    float far = 12.0f;
    KLY_REQUIRE(kly_undo_set_field(u, obulb, KLY_ID(KlyLight), "range", &far));
    KLY_REQUIRE(kly_undo_add_component(u, open, KLY_ID(KlyCamera), NULL));
    if (kly_editor_ui_find(t.ed, "inspector.prefab.save", NULL)) {
        edt_frames(&t, 2);
        KLY_EXPECT(edt_click(&t, "inspector.prefab.save", false));
        edt_frames(&t, 2);
    } else {
        KLY_EXPECT(kly_editor_save_prefab(t.ed));
    }
    /* the placed instance: the new range and the new component, its own intensity */
    KLY_EXPECT_NEAR(range(&t, bulb), 12.0, 1e-6);
    KLY_EXPECT_NEAR(intensity(&t, bulb), 2.0, 1e-6);
    KLY_EXPECT(kly_has(ecs, lamp, KlyCamera));
    kly_editor_close_prefab(t.ed);
    KLY_EXPECT_EQ_U64(kly_editor_open_prefab_guid(t.ed), 0);
    KLY_EXPECT(!kly_entity_alive(ecs, open));

    /* saved and opened again: linked, with its override */
    KLY_REQUIRE(kly_editor_save_all(t.ed));
    char root[700];
    snprintf(root, sizeof root, "%s", kly_editor_project_root(t.ed));
    /* the prefab changes while the project is closed */
    char path[800];
    snprintf(path, sizeof path, "%s/assets/props/lamp.kprefab", root);
    size_t n = 0;
    char *text = kly_fs_read(path, &n);
    KLY_REQUIRE(text != NULL);
    char *at = strstr(text, "range=12.0");
    KLY_REQUIRE(at != NULL);
    KlyStrBuf changed = { 0 };
    kly_sb_appendf(&changed, "%.*srange=15.0%s", (int)(at - text), text, at + strlen("range=12.0"));
    KLY_REQUIRE(kly_fs_write(path, changed.data, changed.len));
    kly_sb_free(&changed);
    kly_free(text);
    kly_editor_close_project(t.ed);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    kly_editor_assets_wait(t.ed);
    edt_frames(&t, 3);
    ecs = kly_editor_ecs(t.ed);
    lamp = kly_entity_by_guid(ecs, lamp_guid);
    KLY_REQUIRE(lamp != 0);
    KLY_REQUIRE(link_of(&t, lamp) != NULL);
    KLY_EXPECT_EQ_U64(link_of(&t, lamp)->prefab, guid);
    bulb = child_of(&t, lamp);
    KLY_REQUIRE(bulb != 0);
    KLY_EXPECT_NEAR(range(&t, bulb), 15.0, 1e-6);
    KLY_EXPECT_NEAR(intensity(&t, bulb), 2.0, 1e-6);
    KLY_EXPECT(overrides_have(&t, bulb, "KlyLight.intensity"));
    edt_fini(&t);
}

static char *read_asset(EdT *t, const char *rel) {
    char path[800];
    snprintf(path, sizeof path, "%s/assets/%s", kly_editor_project_root(t->ed), rel);
    size_t n = 0;
    return kly_fs_read(path, &n);
}

/* Replaces the number after `key` (the first one) in an asset file. */
static bool set_number(EdT *t, const char *rel, const char *key, const char *value) {
    char path[800];
    snprintf(path, sizeof path, "%s/assets/%s", kly_editor_project_root(t->ed), rel);
    size_t n = 0;
    char *text = kly_fs_read(path, &n);
    char *at = text ? strstr(text, key) : NULL;
    if (!at) {
        kly_free(text);
        return false;
    }
    char *end = at + strlen(key);
    while (*end && *end != ' ' && *end != '\n' && *end != ';') end++;
    KlyStrBuf sb = { 0 };
    kly_sb_appendf(&sb, "%.*s%s%s%s", (int)(at - text), text, key, value, end);
    bool ok = kly_fs_write(path, sb.data, sb.len);
    kly_sb_free(&sb);
    kly_free(text);
    return ok;
}

/* Nested prefabs: a post holding a lamp instance becomes a prefab itself.
 * The lamp's entities stay the lamp's; the post's file holds a reference
 * to the lamp, its place and the post's own override of it (the range),
 * nothing else of the lamp. The lamp changes: every lamp takes it, the
 * ones inside posts too, but in the fields the post overrides. Apply
 * writes the post (an override made on a nested lamp becomes the post's);
 * Apply to Lamp, from the dropdown, writes the lamp. A lamp edited on
 * disk reaches the posts the same way. */
KLY_TEST(editor_prefab_nested) {
    EdT t;
    edt_init(&t, "prefab_nested", 1280, 800, false);
    char *text = NULL;
    KLY_REQUIRE_OR_GOTO(kly_editor_new_project(t.ed, "Prefabs", t.dir, KLY_EDITOR_TEMPLATE_EMPTY), done);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyUndoStack *u = kly_editor_undo_stack(t.ed);
    KlyEntity lamp = make_lamp(&t);
    uint64_t lamp_guid = 0, post_guid = 0;
    KLY_REQUIRE_OR_GOTO(kly_editor_create_prefab(t.ed, lamp, "props/lamp", &lamp_guid), done);
    kly_editor_assets_wait(t.ed);
    KlyEntity bulb = child_of(&t, lamp);
    KLY_REQUIRE_OR_GOTO(bulb != 0, done);
    float r7 = 7.0f;
    KLY_REQUIRE_OR_GOTO(kly_undo_set_field(u, bulb, KLY_ID(KlyLight), "range", &r7), done);
    KlyEntity post = kly_editor_create_entity(t.ed, "Post", kly_v3(60, 0, 60));
    KLY_REQUIRE_OR_GOTO(post != 0, done);
    KLY_REQUIRE_OR_GOTO(kly_undo_add_component(u, lamp, kly_pair(KLY_ID(ChildOf), post), NULL), done);
    edt_frames(&t, 2);
    KLY_REQUIRE_OR_GOTO(kly_editor_create_prefab(t.ed, post, "props/post", &post_guid), done);
    kly_editor_assets_wait(t.ed);
    edt_frames(&t, 2);

    /* the lamp's entities are still the lamp's; the range is the post's override of it */
    const KlyPrefabLink *pl = link_of(&t, post), *ll = link_of(&t, lamp), *bl = link_of(&t, bulb);
    KLY_REQUIRE_OR_GOTO(pl && ll && bl, done);
    KLY_EXPECT_EQ_U64(pl->prefab, post_guid);
    KLY_EXPECT_EQ_U64(ll->prefab, lamp_guid);
    KLY_EXPECT_EQ_INT((int)ll->node, 0);
    KLY_EXPECT_EQ_INT((int)ll->nest, 1);
    KLY_EXPECT_EQ_U64(bl->prefab, lamp_guid);
    KLY_EXPECT_EQ_INT((int)bl->node, 1);
    KLY_EXPECT(overrides_have(&t, bulb, "KlyLight.range"));
    KLY_EXPECT(bl->held && strstr(bl->held, "KlyLight.range\n"));
    KLY_EXPECT_EQ_INT((int)kly_editor_prefab_levels(t.ed, bulb), 2);
    KLY_EXPECT_EQ_U64(kly_editor_prefab_level_root(t.ed, bulb, 0), post);
    KLY_EXPECT_EQ_U64(kly_editor_prefab_level_root(t.ed, bulb, 1), lamp);
    KLY_EXPECT_EQ_U64(kly_editor_prefab_root(t.ed, bulb), lamp);
    KLY_EXPECT_EQ_U64(kly_editor_prefab_root(t.ed, post), post);
    /* the post's file: a reference to the lamp with the post's override, nothing else of the lamp */
    text = read_asset(&t, "props/post.kprefab");
    KLY_REQUIRE_OR_GOTO(text != NULL, done);
    char want[64];
    snprintf(want, sizeof want, "prefab=%llu", (unsigned long long)lamp_guid);
    KLY_EXPECT(strstr(text, "nested ") && strstr(text, want) && strstr(text, "parent=1"));
    KLY_EXPECT(strstr(text, "KlyLight.range") && strstr(text, "range=7.0"));
    KLY_EXPECT(strstr(text, "KlyPrefabLink") == NULL && strstr(text, "Bulb") == NULL);
    kly_free(text);
    text = NULL;

    /* a second post: its lamp is the lamp's file with the post's range */
    KlyEntity post2 = kly_editor_place_prefab(t.ed, post_guid, kly_v3(70, 0, 60));
    KLY_REQUIRE_OR_GOTO(post2 != 0, done);
    KlyEntity lamp2 = child_of(&t, post2), bulb2 = lamp2 ? child_of(&t, lamp2) : 0;
    KLY_REQUIRE_OR_GOTO(lamp2 && bulb2, done);
    KLY_EXPECT_EQ_U64(link_of(&t, lamp2)->prefab, lamp_guid);
    KLY_EXPECT_EQ_INT((int)link_of(&t, lamp2)->nest, 1);
    KLY_EXPECT_NEAR(range(&t, bulb2), 7.0, 1e-6);
    KLY_EXPECT_NEAR(intensity(&t, bulb2), 4.0, 1e-6);
    float one = 1.0f;
    KLY_REQUIRE_OR_GOTO(kly_undo_set_field(u, bulb2, KLY_ID(KlyLight), "intensity", &one), done);
    edt_frames(&t, 2);
    KLY_EXPECT(overrides_have(&t, bulb2, "KlyLight.intensity"));

    /* the lamp changes (opened, edited, saved): every lamp takes it, but the post's range and the second's intensity */
    KLY_REQUIRE_OR_GOTO(ed_open_project_file(t.ed, "assets/props/lamp.kprefab"), done);
    KlyEntity open = kly_editor_selected(t.ed);
    KLY_REQUIRE_OR_GOTO(open != 0, done);
    KlyEntity obulb = child_of(&t, open);
    KLY_REQUIRE_OR_GOTO(obulb != 0, done);
    float six = 6.0f, twenty = 20.0f;
    KLY_REQUIRE_OR_GOTO(kly_undo_set_field(u, obulb, KLY_ID(KlyLight), "intensity", &six), done);
    KLY_REQUIRE_OR_GOTO(kly_undo_set_field(u, obulb, KLY_ID(KlyLight), "range", &twenty), done);
    KLY_REQUIRE_OR_GOTO(kly_undo_add_component(u, open, KLY_ID(KlyCamera), NULL), done);
    KLY_EXPECT(kly_editor_save_prefab(t.ed));
    kly_editor_close_prefab(t.ed);
    edt_frames(&t, 3);
    KLY_EXPECT_NEAR(intensity(&t, bulb), 6.0, 1e-6);
    KLY_EXPECT_NEAR(range(&t, bulb), 7.0, 1e-6);
    KLY_EXPECT(kly_has(ecs, lamp, KlyCamera));
    KLY_EXPECT_NEAR(intensity(&t, bulb2), 1.0, 1e-6);
    KLY_EXPECT_NEAR(range(&t, bulb2), 7.0, 1e-6);
    KLY_EXPECT(kly_has(ecs, lamp2, KlyCamera));
    /* the component went to the lamp, not to the post */
    KLY_EXPECT(!kly_has(ecs, post, KlyCamera) && !kly_has(ecs, post2, KlyCamera));
    text = read_asset(&t, "props/post.kprefab");
    KLY_REQUIRE_OR_GOTO(text != NULL, done);
    KLY_EXPECT(strstr(text, "KlyCamera") == NULL);
    kly_free(text);
    text = NULL;

    /* the Inspector's bar: Apply (the post), and a dropdown with both prefabs */
    kly_editor_show_panel(t.ed, "Inspector", true);
    kly_editor_select(t.ed, bulb2);
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "inspector.prefab.apply", NULL));
    KLY_EXPECT(edt_click(&t, "inspector.prefab.apply_menu", false));
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "inspector.prefab.apply.0", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "inspector.prefab.apply.1", NULL));
    edt_key(&t, KLY_KEY_ESCAPE, 0);
    edt_frames(&t, 2);
    /* Apply on a lamp entity writes the post: the intensity is the post's override now */
    KLY_EXPECT(kly_editor_prefab_apply(t.ed, bulb2));
    edt_frames(&t, 3);
    KLY_EXPECT_NEAR(intensity(&t, bulb), 1.0, 1e-6);
    KLY_EXPECT_NEAR(range(&t, bulb), 7.0, 1e-6);
    text = read_asset(&t, "props/post.kprefab");
    KLY_REQUIRE_OR_GOTO(text != NULL, done);
    KLY_EXPECT(strstr(text, "KlyLight.intensity") && strstr(text, "intensity=1.0"));
    kly_free(text);
    text = read_asset(&t, "props/lamp.kprefab");
    KLY_REQUIRE_OR_GOTO(text != NULL, done);
    KLY_EXPECT(strstr(text, "intensity=6.0") != NULL); /* the lamp itself unchanged */
    kly_free(text);
    text = NULL;

    /* Revert on a lamp entity in a post goes back to the post's value, not the lamp's */
    float five = 5.0f, nine = 9.0f;
    KLY_REQUIRE_OR_GOTO(kly_undo_set_field(u, bulb, KLY_ID(KlyLight), "intensity", &five), done);
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_prefab_revert(t.ed, bulb, "KlyLight", "intensity"));
    edt_frames(&t, 2);
    KLY_EXPECT_NEAR(intensity(&t, bulb), 1.0, 1e-6);

    /* Apply to Lamp writes the lamp; the post stops overriding what was applied */
    KLY_REQUIRE_OR_GOTO(kly_undo_set_field(u, bulb2, KLY_ID(KlyLight), "range", &nine), done);
    KLY_REQUIRE_OR_GOTO(kly_undo_set_field(u, bulb2, KLY_ID(KlyLight), "color", &(KlyVec3){ 1, 0.5f, 0.25f }), done);
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_prefab_apply_level(t.ed, bulb2, 1));
    edt_frames(&t, 3);
    text = read_asset(&t, "props/lamp.kprefab");
    KLY_REQUIRE_OR_GOTO(text != NULL, done);
    KLY_EXPECT(strstr(text, "0.25") != NULL && strstr(text, "range=9.0") != NULL);
    kly_free(text);
    text = read_asset(&t, "props/post.kprefab");
    KLY_REQUIRE_OR_GOTO(text != NULL, done);
    KLY_EXPECT(strstr(text, "KlyLight.range") == NULL && strstr(text, "KlyLight.intensity") == NULL);
    kly_free(text);
    text = NULL;
    KLY_EXPECT_NEAR(range(&t, bulb), 9.0, 1e-6); /* the first post shows the lamp's value now */
    const KlyLight *bl1 = kly_get(ecs, bulb, KlyLight);
    KLY_EXPECT(bl1 && bl1->color.z == 0.25f);   /* the first post's lamp took it */
    KLY_EXPECT_NEAR(intensity(&t, bulb), 1.0, 1e-6); /* the lamp's now (the second post's, applied) */


    /* Apply on the post writes the post: the nested lamp's new place reaches the first post */
    KLY_REQUIRE_OR_GOTO(kly_undo_set_field(u, lamp2, KLY_ID(KlyTransform), "pos", &(KlyVec3){ 0, 2.5f, 0 }), done);
    edt_frames(&t, 2);
    KLY_EXPECT(overrides_have(&t, post2, "~0"));
    KLY_EXPECT(kly_editor_prefab_apply(t.ed, post2));
    edt_frames(&t, 3);
    const KlyTransform *lt = kly_get(ecs, lamp, KlyTransform);
    KLY_EXPECT(lt && lt->pos.y == 2.5f);
    KLY_EXPECT_EQ_U64(link_of(&t, lamp)->prefab, lamp_guid); /* still the lamp's */
    KLY_EXPECT(!overrides_have(&t, post2, "~0"));

    /* the lamp edited on disk: the posts' lamps follow (the post overrides nothing of it now) */
    KLY_REQUIRE_OR_GOTO(set_number(&t, "props/lamp.kprefab", "intensity=", "3.0"), done);
    kly_assets_scan(kly_editor_assets(t.ed));
    kly_editor_assets_wait(t.ed);
    edt_frames(&t, 5);
    kly_editor_assets_wait(t.ed);
    edt_frames(&t, 3);
    KLY_EXPECT_NEAR(intensity(&t, bulb), 3.0, 1e-6);
    KLY_EXPECT_NEAR(range(&t, bulb), 9.0, 1e-6);
    KLY_EXPECT(kly_has(ecs, lamp, KlyCamera));
done:
    kly_free(text);
    edt_fini(&t);
}

/* Names of e's children in sibling order, "a,b,c". */
static void child_names(EdT *t, KlyEntity e, char *buf, size_t cap) {
    KlyEcs *ecs = kly_editor_ecs(t->ed);
    KlyEntity kids[8];
    uint32_t n = kly_children_of(ecs, e, kids, 8);
    buf[0] = 0;
    for (uint32_t i = 0; i < n && i < 8; i++) {
        const char *nm = kly_entity_name(ecs, kids[i]);
        size_t len = strlen(buf);
        snprintf(buf + len, cap - len, "%s%s", i ? "," : "", nm ? nm : "?");
    }
}

/* Sibling order: children in the order they were put under their parent,
 * reordered from the Outliner (one undo step), kept by a prefab and its
 * instances. */
KLY_TEST(editor_sibling_order) {
    EdT t;
    edt_init(&t, "sibling_order", 1280, 800, false);
    char names[128];
    KLY_REQUIRE_OR_GOTO(kly_editor_new_project(t.ed, "Siblings", t.dir, KLY_EDITOR_TEMPLATE_EMPTY), done);
    KlyUndoStack *u = kly_editor_undo_stack(t.ed);
    KlyEntity row = kly_editor_create_entity(t.ed, "row", kly_v3(60, 0, 60));
    /* made in an order their GUIDs (random) don't follow */
    KlyEntity c = kly_editor_create_entity(t.ed, "c", kly_v3(61, 0, 60));
    KlyEntity a = kly_editor_create_entity(t.ed, "a", kly_v3(62, 0, 60));
    KlyEntity b = kly_editor_create_entity(t.ed, "b", kly_v3(63, 0, 60));
    KLY_REQUIRE_OR_GOTO(row && a && b && c, done);
    KLY_REQUIRE_OR_GOTO(kly_editor_reparent(t.ed, a, row) && kly_editor_reparent(t.ed, b, row) && kly_editor_reparent(t.ed, c, row), done);
    child_names(&t, row, names, sizeof names);
    KLY_EXPECT_STR(names, "a,b,c");
    /* c dropped on a's top edge: before it */
    KLY_EXPECT(kly_editor_reorder(t.ed, c, a, false));
    child_names(&t, row, names, sizeof names);
    KLY_EXPECT_STR(names, "c,a,b");
    KLY_EXPECT(kly_undo_undo(u));
    child_names(&t, row, names, sizeof names);
    KLY_EXPECT_STR(names, "a,b,c");
    KLY_EXPECT(kly_undo_redo(u));
    child_names(&t, row, names, sizeof names);
    KLY_EXPECT_STR(names, "c,a,b");
    /* a after b */
    KLY_EXPECT(kly_editor_reorder(t.ed, a, b, true));
    child_names(&t, row, names, sizeof names);
    KLY_EXPECT_STR(names, "c,b,a");
    /* a prefab keeps it, and so do its instances */
    uint64_t guid = 0;
    KLY_REQUIRE_OR_GOTO(kly_editor_create_prefab(t.ed, row, "props/row", &guid), done);
    kly_editor_assets_wait(t.ed);
    KlyEntity row2 = kly_editor_place_prefab(t.ed, guid, kly_v3(70, 0, 60));
    KLY_REQUIRE_OR_GOTO(row2 != 0, done);
    child_names(&t, row2, names, sizeof names);
    KLY_EXPECT_STR(names, "c,b,a");
    /* reparenting puts it last */
    KlyEntity d = kly_editor_create_entity(t.ed, "d", kly_v3(64, 0, 60));
    KLY_REQUIRE_OR_GOTO(d && kly_editor_reparent(t.ed, d, row), done);
    child_names(&t, row, names, sizeof names);
    KLY_EXPECT_STR(names, "c,b,a,d");
    /* saved and opened again: the zone file keeps the order */
    uint64_t row_guid = kly_entity_guid(kly_editor_ecs(t.ed), row);
    KLY_REQUIRE_OR_GOTO(kly_editor_save_all(t.ed), done);
    char proj[600];
    snprintf(proj, sizeof proj, "%s", kly_editor_project_root(t.ed));
    kly_editor_close_project(t.ed);
    KLY_REQUIRE_OR_GOTO(kly_editor_open_project(t.ed, proj), done);
    edt_frames(&t, 3);
    KlyEntity again = kly_entity_by_guid(kly_editor_ecs(t.ed), row_guid);
    KLY_REQUIRE_OR_GOTO(again != 0, done);
    child_names(&t, again, names, sizeof names);
    KLY_EXPECT_STR(names, "c,b,a,d");
done:
    edt_fini(&t);
}
