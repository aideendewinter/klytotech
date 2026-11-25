/* kgui: tree in the ECS, .kui and builder, layout, styles. */
#include "kly_test.h"
#include "kly/kgui.h"
#include "kly/log.h"
#include "kly/serial.h"
#include "kly/thread.h"

#include <stdio.h>
#include <stdlib.h>

typedef struct Fixture {
    KlyEcs *ecs;
    KlyGuiCtx *ui;
} Fixture;

static Fixture fx_make(void) {
    Fixture f;
    f.ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    f.ui = kly_gui_create(&(KlyGuiDesc){ .ecs = f.ecs });
    kly_gui_set_viewport(f.ui, 800, 600, (KlyGuiInsets){ 0 });
    return f;
}

static void fx_free(Fixture *f) {
    kly_gui_destroy(f->ui);
    kly_ecs_destroy(f->ecs);
}

static KlyEntity kui(Fixture *f, const char *text) { return kly_gui_load_kui(f->ui, KLY_ENTITY_NULL, kly_str(text)); }
static KlyEntity by_id(Fixture *f, KlyEntity root, const char *id) { return kly_gui_find(f->ui, root, id); }
static KlyGuiRect rect_of(Fixture *f, KlyEntity root, const char *id) { return kly_gui_rect(f->ui, by_id(f, root, id)); }

#define EXPECT_RECT(r, X, Y, W, H)                \
    do {                                          \
        KlyGuiRect r_ = (r);                      \
        KLY_EXPECT_NEAR(r_.x, (X), 1e-3);         \
        KLY_EXPECT_NEAR(r_.y, (Y), 1e-3);         \
        KLY_EXPECT_NEAR(r_.w, (W), 1e-3);         \
        KLY_EXPECT_NEAR(r_.h, (H), 1e-3);         \
    } while (0)

/* ---- tree ---- */

KLY_TEST(kgui_tree_lives_in_the_ecs) {
    Fixture f = fx_make();
    KlyEntity root = kly_gui_node_new(f.ui, KLY_GUI_BOX, KLY_ENTITY_NULL);
    KlyEntity a = kly_gui_node_new(f.ui, KLY_GUI_TEXT, root);
    KlyEntity b = kly_gui_node_new(f.ui, KLY_GUI_BUTTON, root);
    KlyEntity c = kly_gui_node_new(f.ui, KLY_GUI_SLIDER, root);
    KLY_EXPECT_EQ_INT(kly_gui_child_count(f.ui, root), 3);
    KLY_EXPECT_EQ_U64(kly_gui_child(f.ui, root, 1), b);
    KLY_EXPECT_EQ_U64(kly_target(f.ecs, b, ChildOf__kly_type, 0), root);
    KLY_EXPECT_EQ_INT(kly_get(f.ecs, c, KlyGuiNode)->order, 2);
    KLY_EXPECT(kly_has(f.ecs, a, KlyGuiText) && kly_has(f.ecs, c, KlyGuiSlider));

    /* Reorder: c to the front. Orders follow. */
    KLY_EXPECT(kly_gui_node_insert(f.ui, root, c, 0));
    KLY_EXPECT_EQ_U64(kly_gui_child(f.ui, root, 0), c);
    KLY_EXPECT_EQ_INT(kly_get(f.ecs, c, KlyGuiNode)->order, 0);
    KLY_EXPECT_EQ_INT(kly_get(f.ecs, b, KlyGuiNode)->order, 2);
    /* Cycles are rejected. */
    KlyEntity inner = kly_gui_node_new(f.ui, KLY_GUI_BOX, b);
    KLY_EXPECT(!kly_gui_node_insert(f.ui, inner, root, 0));
    KLY_EXPECT(!kly_gui_node_insert(f.ui, inner, b, 0));
    /* Reparent to a root and back. */
    KLY_EXPECT(kly_gui_node_insert(f.ui, KLY_ENTITY_NULL, inner, UINT32_MAX));
    KLY_EXPECT_EQ_INT(kly_gui_root_count(f.ui), 2);
    KLY_EXPECT_EQ_U64(kly_target(f.ecs, inner, ChildOf__kly_type, 0), 0);
    KLY_EXPECT(kly_gui_node_insert(f.ui, b, inner, 0));
    KLY_EXPECT_EQ_INT(kly_gui_root_count(f.ui), 1);

    /* Deleting through the ECS (cascade) keeps the mirror in sync. */
    kly_entity_delete(f.ecs, b);
    KLY_EXPECT(!kly_gui_is_node(f.ui, b) && !kly_gui_is_node(f.ui, inner));
    KLY_EXPECT_EQ_INT(kly_gui_child_count(f.ui, root), 2);
    KLY_EXPECT_EQ_INT(kly_get(f.ecs, a, KlyGuiNode)->order, 1);
    KLY_EXPECT_EQ_INT(kly_gui_stats(f.ui).nodes, 0); /* stats refresh on update */
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_EQ_INT(kly_gui_stats(f.ui).nodes, 3);
    kly_gui_node_destroy(f.ui, root);
    KLY_EXPECT_EQ_INT(kly_gui_root_count(f.ui), 0);
    KLY_EXPECT_EQ_INT(kly_entity_count(f.ecs), 0);
    fx_free(&f);
}

KLY_TEST(kgui_components_are_reflected) {
    Fixture f = fx_make();
    KlyEntity root = kui(&f, "button id=\"play\" class=\"primary big\" padding=\"4 8\" background=\"#ff8000\" { text \"Play\" }");
    KLY_REQUIRE(root);
    KlySerialCtx sc = kly_serial_ctx(kly_ecs_types(f.ecs));
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *n = kly_kdl_add(&doc, &doc.root, "KlyGuiNode");
    kly_serial_write_kdl(&sc, KlyGuiNode__kly_type, kly_get(f.ecs, root, KlyGuiNode), NULL, &doc, n);
    KlyKdlNode *s = kly_kdl_add(&doc, &doc.root, "KlyGuiStyle");
    kly_serial_write_kdl(&sc, KlyGuiStyle__kly_type, kly_get(f.ecs, root, KlyGuiStyle), NULL, &doc, s);
    KlyStrBuf out = { 0 };
    kly_kdl_write(&doc.root, &out);
    KLY_EXPECT(strstr(kly_sb_cstr(&out), "id=\"play\""));
    KLY_EXPECT(strstr(kly_sb_cstr(&out), "classes=\"primary big\""));
    KLY_EXPECT(strstr(kly_sb_cstr(&out), "padding_left=8"));
    /* Enum fields serialize by name. */
    KLY_EXPECT(strstr(kly_sb_cstr(&out), "direction=\"column\""));
    /* And read back into a fresh value. */
    KlyGuiStyle back = { 0 };
    KLY_EXPECT(kly_serial_read_kdl(&sc, KlyGuiStyle__kly_type, &back, s));
    KLY_EXPECT(kly_value_equal(kly_ecs_types(f.ecs), KlyGuiStyle__kly_type, &back, kly_get(f.ecs, root, KlyGuiStyle)));
    kly_sb_free(&out);
    kly_kdl_free(&doc);
    fx_free(&f);
}

static const char *MENU_KUI =
    "box id=\"menu\" class=\"menu\" direction=\"column\" gap=8 padding=\"16 24\" {\n"
    "    text \"Klytotech\" id=\"title\" font-size=32\n"
    "    text loc=\"menu.subtitle\"\n"
    "    button id=\"play\" class=\"primary\" on-click=\"game.start\" nav-down=\"#options\" { text \"Play\" }\n"
    "    button \"Options\" id=\"options\" nav-up=\"#play\"\n"
    "    slider id=\"volume\" min=0 max=1 value=0.8 step=0.1\n"
    "    text bind=\"player.Health.current\" format=\"HP {0:.0}\"\n"
    "    scroll height=200 { list id=\"saves\" { text \"Slot 1\"; text \"Slot 2\" } }\n"
    "    image texture=12 width=64 height=64\n"
    "    edit \"name\" id=\"name\" max-len=16\n"
    "    custom type=\"minimap\" width=\"50%\" disabled=#true\n"
    "}\n";

static KlyEntity build_menu(KlyGuiCtx *ui) {
    KlyGuiBuilder b;
    kly_gui_build_begin(&b, ui, KLY_ENTITY_NULL);
    kly_gui_b_open(&b, KLY_GUI_BOX, "menu");
    kly_gui_b_class(&b, "menu");
    kly_gui_b_prop(&b, "direction", "column");
    kly_gui_b_propf(&b, KLY_GUI_P_GAP, 8);
    kly_gui_b_prop(&b, "padding", "16 24");
    kly_gui_b_text(&b, "Klytotech");
    kly_gui_b_id(&b, "title");
    kly_gui_b_prop(&b, "font-size", "32");
    kly_gui_b_text(&b, NULL);
    kly_gui_b_loc(&b, "menu.subtitle");
    kly_gui_b_open(&b, KLY_GUI_BUTTON, "play");
    kly_gui_b_class(&b, "primary");
    kly_gui_b_action(&b, "game.start");
    kly_gui_b_nav(&b, "down", "#options");
    kly_gui_b_text(&b, "Play");
    kly_gui_b_close(&b);
    kly_gui_b_button(&b, "options", "Options");
    kly_gui_b_nav(&b, "up", "play");
    kly_gui_b_close(&b);
    kly_gui_b_slider(&b, "volume", 0, 1, 0.8f, 0.1f);
    kly_gui_b_text(&b, NULL);
    kly_gui_b_bind(&b, "text", "player.Health.current", "HP {0:.0}");
    kly_gui_b_open(&b, KLY_GUI_SCROLL, NULL);
    kly_gui_b_propf(&b, KLY_GUI_P_HEIGHT, 200);
    kly_gui_b_open(&b, KLY_GUI_LIST, "saves");
    kly_gui_b_text(&b, "Slot 1");
    kly_gui_b_text(&b, "Slot 2");
    kly_gui_b_close(&b);
    kly_gui_b_close(&b);
    kly_gui_b_image(&b, 12, 0, 0);
    kly_gui_b_prop(&b, "width", "64");
    kly_gui_b_prop(&b, "height", "64px");
    kly_gui_b_leaf(&b, KLY_GUI_EDIT, "name");
    kly_gui_set_text(ui, b.last, "name");
    kly_gui_b_prop(&b, "max-len", "16");
    kly_gui_b_leaf(&b, KLY_GUI_CUSTOM, NULL);
    kly_gui_b_prop(&b, "type", "minimap");
    kly_gui_b_prop(&b, "width", "50%");
    kly_gui_b_flags(&b, KLY_GUI_DISABLED);
    kly_gui_b_close(&b);
    return kly_gui_build_end(&b);
}

KLY_TEST(kgui_kui_and_builder_build_the_same_tree) {
    Fixture f = fx_make();
    KlyEntity a = kui(&f, MENU_KUI);
    KLY_REQUIRE(a);
    KlyEntity b = build_menu(f.ui);
    KLY_REQUIRE(b);
    KLY_EXPECT(a != b);
    KLY_EXPECT_EQ_U64(kly_gui_tree_hash(f.ui, a), kly_gui_tree_hash(f.ui, b));
    /* Navigation ids resolve inside each tree. */
    KLY_EXPECT_EQ_U64(kly_get(f.ecs, by_id(&f, a, "play"), KlyGuiNav)->down, by_id(&f, a, "options"));
    KLY_EXPECT_EQ_U64(kly_get(f.ecs, by_id(&f, b, "options"), KlyGuiNav)->up, by_id(&f, b, "play"));
    KLY_EXPECT_STR(kly_gui_text(f.ui, kly_gui_child(f.ui, by_id(&f, a, "options"), 0)), "Options");
    KLY_EXPECT_NEAR(kly_gui_value(f.ui, by_id(&f, a, "volume")), 0.8, 1e-6);
    /* A difference anywhere changes the hash. */
    kly_gui_set_value(f.ui, by_id(&f, b, "volume"), 0.5f);
    KLY_EXPECT(kly_gui_tree_hash(f.ui, a) != kly_gui_tree_hash(f.ui, b));
    /* Both lay out identically. */
    kly_gui_set_value(f.ui, by_id(&f, b, "volume"), 0.8f);
    kly_gui_node_destroy(f.ui, a);
    kly_gui_update(f.ui, 0);
    uint64_t hb = kly_gui_layout_hash(f.ui, b);
    kly_gui_node_destroy(f.ui, b);
    a = kui(&f, MENU_KUI);
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_EQ_U64(kly_gui_layout_hash(f.ui, a), hb);
    fx_free(&f);
}

KLY_TEST(kgui_kui_errors_leave_nothing_behind) {
    Fixture f = fx_make();
    kly_log_set_stderr(false);
    KLY_EXPECT(!kui(&f, "box { blob }"));
    KLY_EXPECT(!kui(&f, "box { text \"a\" { text \"b\" } }"));
    KLY_EXPECT(!kui(&f, "box gap=\"wide\""));
    KLY_EXPECT(!kui(&f, "box width=\"12em\""));
    KLY_EXPECT(!kui(&f, "box { button nav-up=\"#nowhere\" }"));
    KLY_EXPECT(!kui(&f, "box bind-prop=\"text\""));
    KLY_EXPECT(!kui(&f, "box {"));
    kly_log_set_stderr(true);
    KLY_EXPECT_EQ_INT(kly_gui_root_count(f.ui), 0);
    KLY_EXPECT_EQ_INT(kly_entity_count(f.ecs), 0);
    fx_free(&f);
}

KLY_TEST(kgui_sync_rebuilds_mirror_from_ecs) {
    Fixture f = fx_make();
    KlyEntity a = kui(&f, MENU_KUI);
    KLY_REQUIRE(a);
    kly_gui_update(f.ui, 0);
    uint64_t lh = kly_gui_layout_hash(f.ui, a);
    /* A new context over the same ECS sees the same tree (bindings are
     * runtime wiring and not part of the ECS data). */
    kly_gui_destroy(f.ui);
    f.ui = kly_gui_create(&(KlyGuiDesc){ .ecs = f.ecs });
    kly_gui_set_viewport(f.ui, 800, 600, (KlyGuiInsets){ 0 });
    KLY_EXPECT_EQ_INT(kly_gui_root_count(f.ui), 1);
    KLY_EXPECT_EQ_INT(kly_gui_child_count(f.ui, a), 10);
    KLY_EXPECT_STR(kly_gui_id(f.ui, kly_gui_child(f.ui, a, 2)), "play");
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_EQ_U64(kly_gui_layout_hash(f.ui, a), lh);
    fx_free(&f);
}

/* ---- layout ---- */

KLY_TEST(kgui_layout_row_gap_padding_margin) {
    Fixture f = fx_make();
    KlyEntity r = kui(&f, "box { box id=\"row\" direction=\"row\" gap=10 padding=5 {"
                          "  box id=\"a\" width=100 height=50; box id=\"b\" width=50 height=20 margin-left=3 } }");
    KLY_REQUIRE(r);
    kly_gui_update(f.ui, 0);
    EXPECT_RECT(kly_gui_rect(f.ui, r), 0, 0, 800, 600);
    EXPECT_RECT(rect_of(&f, r, "row"), 0, 0, 800, 60);
    EXPECT_RECT(rect_of(&f, r, "a"), 5, 5, 100, 50);
    EXPECT_RECT(rect_of(&f, r, "b"), 118, 5, 50, 20);
    /* Local rects are relative to the parent. */
    KlyGuiRect lb = kly_gui_local_rect(f.ui, by_id(&f, r, "b"));
    KLY_EXPECT_NEAR(lb.x, 118, 1e-4);
    /* Reverse direction mirrors the main axis. */
    kly_gui_set_prop(f.ui, by_id(&f, r, "row"), "direction", "row-reverse");
    kly_gui_update(f.ui, 0);
    EXPECT_RECT(rect_of(&f, r, "a"), 695, 5, 100, 50);
    EXPECT_RECT(rect_of(&f, r, "b"), 632, 5, 50, 20);
    fx_free(&f);
}

KLY_TEST(kgui_layout_grow_shrink_and_limits) {
    Fixture f = fx_make();
    KlyEntity r = kui(&f, "box {"
                          "\nbox id=\"g\" direction=\"row\" width=300 { box id=\"a\" basis=0 grow=1; box id=\"b\" basis=0 grow=2; box id=\"c\" width=60 }"
                          "\nbox id=\"s\" direction=\"row\" width=100 { box id=\"d\" width=80; box id=\"e\" width=80 }"
                          "\nbox id=\"m\" direction=\"row\" width=100 { box id=\"f\" width=80 min-width=70; box id=\"h\" width=80 }"
                          "\nbox id=\"x\" direction=\"row\" width=300 { box id=\"i\" grow=1 max-width=50; box id=\"j\" grow=1 }"
                          "}");
    KLY_REQUIRE(r);
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_NEAR(rect_of(&f, r, "a").w, 80, 1e-3);
    KLY_EXPECT_NEAR(rect_of(&f, r, "b").w, 160, 1e-3);
    KLY_EXPECT_NEAR(rect_of(&f, r, "b").x, 80, 1e-3);
    KLY_EXPECT_NEAR(rect_of(&f, r, "c").x, 240, 1e-3);
    KLY_EXPECT_NEAR(rect_of(&f, r, "d").w, 50, 1e-3);
    KLY_EXPECT_NEAR(rect_of(&f, r, "e").w, 50, 1e-3);
    KLY_EXPECT_NEAR(rect_of(&f, r, "f").w, 70, 1e-3); /* frozen at its minimum */
    KLY_EXPECT_NEAR(rect_of(&f, r, "h").w, 30, 1e-3);
    KLY_EXPECT_NEAR(rect_of(&f, r, "i").w, 50, 1e-3); /* clamped, the rest goes to j */
    KLY_EXPECT_NEAR(rect_of(&f, r, "j").w, 250, 1e-3);
    fx_free(&f);
}

KLY_TEST(kgui_layout_justify_and_align) {
    Fixture f = fx_make();
    const char *t = "box { box id=\"row\" direction=\"row\" width=200 height=100 justify=\"%s\" align-items=\"%s\" {"
                    "\nbox id=\"a\" width=20 height=20; box id=\"b\" width=20; box id=\"c\" width=20 height=20 align-self=\"start\" } }";
    char buf[512];
    struct { const char *justify, *align; float ax, bx, cx, ay, bh; } cases[] = {
        { "start", "stretch", 0, 20, 40, 0, 100 },
        { "center", "center", 70, 90, 110, 40, 0 },
        { "end", "end", 140, 160, 180, 80, 0 },
        { "space-between", "start", 0, 90, 180, 0, 0 },
        { "space-around", "start", 70.0f / 3, 90, 180 - 70.0f / 3, 0, 0 },
        { "space-evenly", "start", 35, 90, 145, 0, 0 },
    };
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(cases); ++i) {
        snprintf(buf, sizeof buf, t, cases[i].justify, cases[i].align);
        KlyEntity r = kui(&f, buf);
        KLY_REQUIRE(r);
        kly_gui_update(f.ui, 0);
        KLY_EXPECT_NEAR(rect_of(&f, r, "a").x, cases[i].ax, 1e-3);
        KLY_EXPECT_NEAR(rect_of(&f, r, "b").x, cases[i].bx, 1e-3);
        KLY_EXPECT_NEAR(rect_of(&f, r, "c").x, cases[i].cx, 1e-3);
        KLY_EXPECT_NEAR(rect_of(&f, r, "a").y, cases[i].ay, 1e-3);
        KLY_EXPECT_NEAR(rect_of(&f, r, "c").y, 0, 1e-3); /* align-self wins */
        if (cases[i].bh > 0) KLY_EXPECT_NEAR(rect_of(&f, r, "b").h, cases[i].bh, 1e-3); /* stretched */
        else KLY_EXPECT_NEAR(rect_of(&f, r, "b").h, 0, 1e-3);
        kly_gui_node_destroy(f.ui, r);
    }
    fx_free(&f);
}

KLY_TEST(kgui_layout_wrap) {
    Fixture f = fx_make();
    KlyEntity r = kui(&f, "box align-items=\"start\" { box id=\"w\" direction=\"row\" wrap=\"wrap\" width=100 gap=10 {"
                          "\nbox id=\"a\" width=40 height=20; box id=\"b\" width=40 height=20;"
                          "\nbox id=\"c\" width=40 height=20; box id=\"d\" width=40 height=25 } }");
    KLY_REQUIRE(r);
    kly_gui_update(f.ui, 0);
    EXPECT_RECT(rect_of(&f, r, "b"), 50, 0, 40, 20);
    EXPECT_RECT(rect_of(&f, r, "c"), 0, 30, 40, 20);
    EXPECT_RECT(rect_of(&f, r, "d"), 50, 30, 40, 25);
    KLY_EXPECT_NEAR(rect_of(&f, r, "w").h, 55, 1e-3);
    fx_free(&f);
}

KLY_TEST(kgui_layout_text_wraps_and_measures) {
    Fixture f = fx_make();
    /* Built-in font at 16px: 8px per glyph, 19.2px lines. */
    KlyEntity r = kui(&f, "box align-items=\"start\" {"
                          "\nbox width=100 { text \"hello world foo\" id=\"t\" }"
                          "\nbox width=40 { text \"abcdefghij\" id=\"long\" }"
                          "\ntext \"a\\nbc\" id=\"nl\""
                          "\ntext \"short\" id=\"s\" padding=2"
                          "\nbox width=100 { text \"no wrapping here\" id=\"nw\" text-wrap=#false } }");
    KLY_REQUIRE(r);
    kly_gui_update(f.ui, 0);
    EXPECT_RECT(rect_of(&f, r, "t"), 0, 0, 100, 38.4f);
    KLY_EXPECT_NEAR(rect_of(&f, r, "long").h, 38.4, 1e-3);
    KlyGuiRect nl = rect_of(&f, r, "nl");
    KLY_EXPECT_NEAR(nl.w, 16, 1e-3);
    KLY_EXPECT_NEAR(nl.h, 38.4, 1e-3);
    KlyGuiRect s = rect_of(&f, r, "s");
    KLY_EXPECT_NEAR(s.w, 44, 1e-3);
    KLY_EXPECT_NEAR(s.h, 23.2, 1e-3);
    KLY_EXPECT_NEAR(rect_of(&f, r, "nw").h, 19.2, 1e-3);
    /* Changing the text re-measures. */
    kly_gui_set_text(f.ui, by_id(&f, r, "t"), "hi");
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_NEAR(rect_of(&f, r, "t").h, 19.2, 1e-3);
    fx_free(&f);
}

KLY_TEST(kgui_layout_absolute_anchors_percent_safe_area) {
    Fixture f = fx_make();
    KlyEntity r = kui(&f, "box {"
                          "\nbox id=\"br\" position=\"absolute\" right=10 bottom=20 width=100 height=50"
                          "\nbox id=\"mid\" position=\"absolute\" width=100 height=100 anchor-x=0.5 anchor-y=0.5"
                          "\nbox id=\"lr\" position=\"absolute\" left=10 right=10 top=\"10%\" height=10"
                          "\nbox id=\"half\" width=\"50%\" height=\"25%\" }");
    KLY_REQUIRE(r);
    kly_gui_update(f.ui, 0);
    EXPECT_RECT(rect_of(&f, r, "br"), 690, 530, 100, 50);
    EXPECT_RECT(rect_of(&f, r, "mid"), 350, 250, 100, 100);
    EXPECT_RECT(rect_of(&f, r, "lr"), 10, 60, 780, 10);
    EXPECT_RECT(rect_of(&f, r, "half"), 0, 0, 400, 150);
    kly_gui_node_destroy(f.ui, r);

    /* Safe area: the root's background fills the screen, content stays inside. */
    kly_gui_set_viewport(f.ui, 800, 600, (KlyGuiInsets){ 40, 30, 20, 10 });
    r = kui(&f, "box safe-area=#true { box id=\"c\" height=10 }");
    kly_gui_update(f.ui, 0);
    EXPECT_RECT(kly_gui_rect(f.ui, r), 0, 0, 800, 600);
    EXPECT_RECT(rect_of(&f, r, "c"), 40, 30, 740, 10);
    fx_free(&f);
}

/* A grid of rows x cols text items; returns the root. */
static KlyEntity build_grid(KlyGuiCtx *ui, uint32_t rows, uint32_t cols) {
    KlyGuiBuilder b;
    char buf[32];
    kly_gui_build_begin(&b, ui, KLY_ENTITY_NULL);
    kly_gui_b_open(&b, KLY_GUI_SCROLL, "grid");
    for (uint32_t r = 0; r < rows; ++r) {
        snprintf(buf, sizeof buf, "row%u", r);
        kly_gui_b_open(&b, KLY_GUI_BOX, buf);
        kly_gui_b_prop(&b, "direction", "row");
        kly_gui_b_prop(&b, "gap", "4");
        for (uint32_t c = 0; c < cols; ++c) {
            snprintf(buf, sizeof buf, "c%u.%u", r, c);
            kly_gui_b_text(&b, buf);
            kly_gui_b_id(&b, buf);
        }
        kly_gui_b_close(&b);
    }
    kly_gui_b_close(&b);
    return kly_gui_build_end(&b);
}

KLY_TEST(kgui_layout_is_incremental) {
    Fixture f = fx_make();
    const uint32_t rows = 200, cols = 15; /* 3201 nodes, rows fit the 800px width */
    KlyEntity g = build_grid(f.ui, rows, cols);
    uint64_t t0 = kly_time_ns();
    kly_gui_update(f.ui, 0);
    double full_ms = (double)(kly_time_ns() - t0) / 1e6;
    KlyGuiStats st = kly_gui_stats(f.ui);
    KLY_EXPECT_EQ_INT(st.nodes, 1 + rows + rows * cols);
    KLY_EXPECT(st.layout_computed >= st.nodes);

    /* Nothing changed: nothing is laid out, styled or shaped. */
    kly_gui_update(f.ui, 0);
    st = kly_gui_stats(f.ui);
    KLY_EXPECT_EQ_INT(st.layout_computed, 0);
    KLY_EXPECT_EQ_INT(st.styles_computed, 0);
    KLY_EXPECT_EQ_INT(st.text_shaped, 0);

    /* One leaf changes: only its ancestor chain recomputes; its siblings and
     * every other row answer from their caches. */
    KlyEntity leaf = kly_gui_find(f.ui, g, "c50.7");
    kly_gui_set_text(f.ui, leaf, "longer label");
    t0 = kly_time_ns();
    kly_gui_update(f.ui, 0);
    double incr_ms = (double)(kly_time_ns() - t0) / 1e6;
    st = kly_gui_stats(f.ui);
    KLY_EXPECT(st.layout_computed <= 12);
    KLY_EXPECT(st.layout_computed >= 3);
    KLY_EXPECT_EQ_INT(st.text_shaped, 1);
    KLY_EXPECT_EQ_INT(st.styles_computed, 1);
    if (getenv("KLY_TEST_VERBOSE"))
        fprintf(stderr, "    %u nodes: full layout %.2f ms, one-leaf relayout %.3f ms (%u computed, %u cached)\n",
                st.nodes, full_ms, incr_ms, st.layout_computed, st.layout_cached);

    /* The incremental result equals a from-scratch layout of the same tree. */
    uint64_t incremental = kly_gui_layout_hash(f.ui, g);
    Fixture f2 = fx_make();
    KlyEntity g2 = build_grid(f2.ui, rows, cols);
    kly_gui_set_text(f2.ui, kly_gui_find(f2.ui, g2, "c50.7"), "longer label");
    kly_gui_update(f2.ui, 0);
    KLY_EXPECT_EQ_U64(kly_gui_layout_hash(f2.ui, g2), incremental);
    fx_free(&f2);

    /* Paint-only changes never touch layout. */
    kly_gui_set_color(f.ui, leaf, KLY_GUI_P_BACKGROUND, 0xff0000ffu);
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_EQ_INT(kly_gui_stats(f.ui).layout_computed, 0);
    KLY_EXPECT_EQ_INT(kly_gui_stats(f.ui).styles_computed, 1);
    /* Scrolling moves things without layout. */
    kly_gui_set_scroll(f.ui, g, 0, 100);
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_EQ_INT(kly_gui_stats(f.ui).layout_computed, 0);
    KLY_EXPECT_NEAR(kly_gui_rect(f.ui, leaf).y, 50 * 19.2 - 100, 1e-2);
    fx_free(&f);
}

/* ---- styles ---- */

static const char *SHEET =
    "style \"*\" color=\"#cccccc\"\n"
    "style \"button\" { background \"#101010\"; padding 4; }\n"
    "style \".primary\" background=\"#202020\"\n"
    "style \"button.primary\" background=\"#303030\"\n"
    "style \"#play\" background=\"#404040\"\n"
    "style \".menu text\" font-size=20\n"
    "style \".menu .row text\" color=\"#00ff00\"\n"
    "style \"button:hover\" { border-color \"#ffffff\"; border-width 2 }\n"
    "style \"button:disabled\" opacity=0.5\n";

KLY_TEST(kgui_style_cascade) {
    Fixture f = fx_make();
    KLY_REQUIRE(kly_gui_load_style(f.ui, kly_str(SHEET), "test.kstyle"));
    KlyEntity r = kui(&f, "box class=\"menu\" {"
                          "\nbutton id=\"plain\" { text \"a\" id=\"ta\" }"
                          "\nbutton id=\"prim\" class=\"primary\""
                          "\nbutton id=\"play\" class=\"primary\""
                          "\nbutton id=\"inl\" class=\"primary\" background=\"#505050\""
                          "\nbox class=\"row\" { text \"b\" id=\"tb\" }"
                          "\ntext \"c\" id=\"tc\" }");
    KLY_REQUIRE(r);
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_EQ_U64(kly_gui_computed(f.ui, by_id(&f, r, "plain"))->background, 0x101010ffu);
    KLY_EXPECT_EQ_U64(kly_gui_computed(f.ui, by_id(&f, r, "prim"))->background, 0x303030ffu);
    KLY_EXPECT_EQ_U64(kly_gui_computed(f.ui, by_id(&f, r, "play"))->background, 0x404040ffu);
    KLY_EXPECT_EQ_U64(kly_gui_computed(f.ui, by_id(&f, r, "inl"))->background, 0x505050ffu);
    KLY_EXPECT_NEAR(kly_gui_computed(f.ui, by_id(&f, r, "plain"))->padding_left, 4, 0);
    /* Descendant selectors and inheritance. */
    KLY_EXPECT_NEAR(kly_gui_computed(f.ui, by_id(&f, r, "ta"))->font_size, 20, 0);
    KLY_EXPECT_EQ_U64(kly_gui_computed(f.ui, by_id(&f, r, "tb"))->color, 0x00ff00ffu);
    KLY_EXPECT_EQ_U64(kly_gui_computed(f.ui, by_id(&f, r, "tc"))->color, 0xccccccffu);
    /* Moving a node out of .menu drops the descendant rule. */
    KlyEntity tc = by_id(&f, r, "tc");
    kly_gui_node_insert(f.ui, KLY_ENTITY_NULL, tc, UINT32_MAX);
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_NEAR(kly_gui_computed(f.ui, tc)->font_size, 16, 0);
    /* Class changes restyle. */
    kly_gui_remove_class(f.ui, by_id(&f, r, "prim"), "primary");
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_EQ_U64(kly_gui_computed(f.ui, by_id(&f, r, "prim"))->background, 0x101010ffu);
    /* :disabled inherits down the tree. */
    kly_gui_set_flags(f.ui, r, KLY_GUI_DISABLED, true);
    kly_gui_update(f.ui, 0);
    KLY_EXPECT(kly_gui_state(f.ui, by_id(&f, r, "plain")) & KLY_GUI_STATE_DISABLED);
    KLY_EXPECT_NEAR(kly_gui_computed(f.ui, by_id(&f, r, "plain"))->opacity, 0.5, 1e-6);
    fx_free(&f);
}

KLY_TEST(kgui_style_sheet_order_reload_and_errors) {
    Fixture f = fx_make();
    KlyGuiSheetId a = kly_gui_load_style(f.ui, kly_str("style \"box\" background=\"#111111\""), "a");
    KlyGuiSheetId b = kly_gui_load_style(f.ui, kly_str("style \"box\" background=\"#222222\""), "b");
    KlyEntity r = kui(&f, "box");
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_EQ_U64(kly_gui_computed(f.ui, r)->background, 0x222222ffu); /* later sheet wins ties */
    /* Reloading keeps the cascade position: a stays below b. */
    KLY_EXPECT(kly_gui_reload_style(f.ui, a, kly_str("style \"box\" background=\"#333333\"; style \"box\" padding=3")));
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_EQ_U64(kly_gui_computed(f.ui, r)->background, 0x222222ffu);
    KLY_EXPECT_NEAR(kly_gui_computed(f.ui, r)->padding_top, 3, 0);
    kly_gui_unload_style(f.ui, b);
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_EQ_U64(kly_gui_computed(f.ui, r)->background, 0x333333ffu);
    kly_log_set_stderr(false);
    KLY_EXPECT(!kly_gui_load_style(f.ui, kly_str("style \"box:wobbly\" padding=1"), "bad"));
    KLY_EXPECT(!kly_gui_load_style(f.ui, kly_str("style \"widget\" padding=1"), "bad"));
    KLY_EXPECT(!kly_gui_load_style(f.ui, kly_str("style \"box\" paddingg=1"), "bad"));
    KLY_EXPECT(!kly_gui_load_style(f.ui, kly_str("rule \"box\""), "bad"));
    KLY_EXPECT(!kly_gui_reload_style(f.ui, a, kly_str("style \"box\" color=\"#zz\"")));
    kly_log_set_stderr(true);
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_EQ_U64(kly_gui_computed(f.ui, r)->background, 0x333333ffu); /* failed reload kept the old rules */
    fx_free(&f);
}

KLY_TEST(kgui_style_value_parsing) {
    KlyGuiStyle s = { 0 };
    KlyKdlValue v = { .type = KLY_KDL_STRING };
    char err[128];
    v.s = "#abc";
    KLY_EXPECT(kly_gui_style_parse(&s, "color", &v, 1, err, sizeof err));
    KLY_EXPECT_EQ_U64(s.color, 0xaabbccffu);
    v.s = "#11223344";
    KLY_EXPECT(kly_gui_style_parse(&s, "background", &v, 1, err, sizeof err));
    KLY_EXPECT_EQ_U64(s.background, 0x11223344u);
    v.s = "1 2 3 4";
    KLY_EXPECT(kly_gui_style_parse(&s, "margin", &v, 1, err, sizeof err));
    KLY_EXPECT(s.margin_top == 1 && s.margin_right == 2 && s.margin_bottom == 3 && s.margin_left == 4);
    v.s = "background color 0.25 ease-in-out";
    KLY_EXPECT(kly_gui_style_parse(&s, "transition", &v, 1, err, sizeof err));
    KLY_EXPECT_EQ_U64(s.transition, KLY_GUI_BIT(KLY_GUI_P_BACKGROUND) | KLY_GUI_BIT(KLY_GUI_P_COLOR));
    KLY_EXPECT_NEAR(s.transition_duration, 0.25, 1e-6);
    KLY_EXPECT_EQ_INT(s.transition_easing, KLY_GUI_EASE_IN_OUT);
    v.s = "width";
    KLY_EXPECT(!kly_gui_style_parse(&s, "transition", &v, 1, err, sizeof err)); /* layout props don't tween */
    v.s = "75%";
    KLY_EXPECT(kly_gui_style_parse(&s, "max-width", &v, 1, err, sizeof err));
    KLY_EXPECT(s.max_width.unit == KLY_GUI_PCT && s.max_width.value == 75);
    v.s = "sideways";
    KLY_EXPECT(!kly_gui_style_parse(&s, "direction", &v, 1, err, sizeof err));
    KLY_EXPECT(strstr(err, "sideways") != NULL);
    KlyKdlValue num = kly_kdl_int(7);
    KLY_EXPECT(kly_gui_style_parse(&s, "gap", &num, 1, err, sizeof err));
    KLY_EXPECT_NEAR(s.gap, 7, 0);
    KLY_EXPECT(s.set & KLY_GUI_BIT(KLY_GUI_P_GAP));
}

static void run_hover_transition(float *samples, uint32_t n) {
    Fixture f = fx_make();
    kly_gui_load_style(f.ui, kly_str("style \"button\" { background \"#000000\"; transition \"background\" 0.2 }\n"
                                     "style \"button:hover\" background=\"#ff0000\""), "t");
    KlyEntity r = kui(&f, "box { button id=\"b\" width=100 height=40 }");
    kly_gui_update(f.ui, 0);
    KlyEntity btn = by_id(&f, r, "b");
    kly_gui_input(f.ui, &(KlyGuiInput){ .type = KLY_GUI_IN_POINTER_MOVE, .x = 10, .y = 10 });
    KLY_EXPECT(kly_gui_state(f.ui, btn) & KLY_GUI_STATE_HOVER);
    for (uint32_t i = 0; i < n; ++i) {
        kly_gui_update(f.ui, 0.05f);
        samples[i] = (float)(kly_gui_displayed_color(f.ui, btn, KLY_GUI_P_BACKGROUND) >> 24);
    }
    KLY_EXPECT_EQ_U64(kly_gui_computed(f.ui, btn)->background, 0xff0000ffu);
    fx_free(&f);
}

KLY_TEST(kgui_style_states_and_transitions) {
    float a[6], b[6];
    run_hover_transition(a, 6);
    run_hover_transition(b, 6);
    /* The style switches at once; the displayed colour tweens linearly over
     * 0.2 s. The first update applies the new style (t = 0) and advances
     * 0.05 s, so red goes 64, 128, 191, 255. */
    KLY_EXPECT_NEAR(a[0], 64, 1);
    KLY_EXPECT_NEAR(a[1], 128, 1);
    KLY_EXPECT_NEAR(a[2], 191, 1);
    KLY_EXPECT_NEAR(a[3], 255, 0);
    KLY_EXPECT_NEAR(a[5], 255, 0);
    KLY_EXPECT(memcmp(a, b, sizeof a) == 0); /* same dt sequence, same result */
}

KLY_TEST(kgui_inline_setters_and_dirtiness) {
    Fixture f = fx_make();
    KlyEntity r = kui(&f, "box { box id=\"a\" height=10 }");
    kly_gui_update(f.ui, 0);
    KlyEntity a = by_id(&f, r, "a");
    kly_gui_set_len(f.ui, a, KLY_GUI_P_WIDTH, kly_gui_px(120));
    kly_gui_set_float(f.ui, a, KLY_GUI_P_MARGIN_LEFT, 5);
    kly_gui_set_enum(f.ui, a, KLY_GUI_P_ALIGN_SELF, KLY_GUI_ALIGN_START);
    kly_gui_update(f.ui, 0);
    EXPECT_RECT(kly_gui_rect(f.ui, a), 5, 0, 120, 10);
    KLY_EXPECT(kly_gui_stats(f.ui).layout_computed > 0);
    kly_gui_unset(f.ui, a, KLY_GUI_P_WIDTH);
    kly_gui_unset(f.ui, a, KLY_GUI_P_ALIGN_SELF);
    kly_gui_update(f.ui, 0);
    EXPECT_RECT(kly_gui_rect(f.ui, a), 5, 0, 795, 10);
    kly_gui_set_float(f.ui, a, KLY_GUI_P_OPACITY, 0.5f);
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_EQ_INT(kly_gui_stats(f.ui).layout_computed, 0);
    KLY_EXPECT_NEAR(kly_gui_displayed_opacity(f.ui, a), 0.5, 1e-6);
    kly_gui_set_flags(f.ui, a, KLY_GUI_HIDDEN, true);
    kly_gui_update(f.ui, 0);
    KLY_EXPECT(kly_gui_stats(f.ui).layout_computed > 0);
    fx_free(&f);
}

/* Every tree walk (style, layout, positions, drawing, hit testing, focus,
 * find, hashing) is iterative: a chain far deeper than the C stack allows
 * when recursing still updates, draws and answers queries. */
KLY_TEST(kgui_very_deep_tree_does_not_recurse) {
    enum { DEPTH = 100000 };
    Fixture f = fx_make();
    KlyEntity root = kly_gui_node_new(f.ui, KLY_GUI_BOX, KLY_ENTITY_NULL);
    KlyEntity n = root;
    for (int i = 1; i < DEPTH - 1; ++i) n = kly_gui_node_new(f.ui, KLY_GUI_BOX, n);
    KlyEntity leaf = kly_gui_node_new(f.ui, KLY_GUI_BUTTON, n);
    kly_gui_set_id(f.ui, leaf, "leaf");
    kly_gui_set_len(f.ui, leaf, KLY_GUI_P_HEIGHT, kly_gui_px(40));
    kly_gui_set_color(f.ui, leaf, KLY_GUI_P_BACKGROUND, 0xff0000ffu);
    kly_gui_update(f.ui, 0);
    EXPECT_RECT(kly_gui_rect(f.ui, root), 0, 0, 800, 600);
    EXPECT_RECT(kly_gui_rect(f.ui, leaf), 0, 0, 800, 40);
    KLY_EXPECT_EQ_U64(kly_gui_find(f.ui, root, "leaf"), leaf);
    KLY_EXPECT_EQ_U64(kly_gui_hit_test(f.ui, 0, 10, 10), leaf);
    KLY_EXPECT_EQ_U64(kly_gui_hit_test(f.ui, 0, 10, 100), root); /* the chain is 40 px tall */
    kly_gui_input(f.ui, &(KlyGuiInput){ .type = KLY_GUI_IN_KEY_DOWN, .key = KLY_GUI_KEY_TAB });
    KLY_EXPECT_EQ_U64(kly_gui_focused(f.ui), leaf);
    const KlyGuiDrawList *dl = kly_gui_draw(f.ui);
    KLY_EXPECT(dl->quads.len >= 1);
    uint64_t h = kly_gui_tree_hash(f.ui, root), lh = kly_gui_layout_hash(f.ui, root);
    KLY_EXPECT(h != 0 && lh != 0);
    /* Inherited style down the whole chain, then a relayout from the top. */
    kly_gui_set_color(f.ui, root, KLY_GUI_P_COLOR, 0x00ff00ffu);
    kly_gui_set_float(f.ui, root, KLY_GUI_P_PADDING_TOP, 4);
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_EQ_U64(kly_gui_computed(f.ui, leaf)->color, 0x00ff00ffu);
    EXPECT_RECT(kly_gui_rect(f.ui, leaf), 0, 4, 800, 40);
    KLY_EXPECT(kly_gui_layout_hash(f.ui, root) != lh);
    kly_gui_sync_from_ecs(f.ui);
    kly_gui_update(f.ui, 0);
    EXPECT_RECT(kly_gui_rect(f.ui, leaf), 0, 4, 800, 40);
    fx_free(&f);
}

/* A 100k-deep .kui loads (the loader and the KDL parser walk it with
 * explicit stacks, and the builder's open-container stack grows), and
 * descendant selectors on that chain resolve from per-node ancestor states
 * instead of walking up from every node (which was quadratic). */
KLY_TEST(kgui_kui_deep_nesting_and_descendant_selectors) {
    enum { DEPTH = 100000 };
    Fixture f = fx_make();
    KlyStrBuf src = { 0 };
    kly_sb_append_c(&src, "box id=\"top\" {");
    for (int i = 1; i < DEPTH - 1; ++i) kly_sb_append_c(&src, i == DEPTH / 2 ? "list {" : "box {");
    kly_sb_append_c(&src, "text \"deep\" id=\"leaf\"");
    for (int i = 1; i < DEPTH; ++i) kly_sb_append_c(&src, "}");
    KlyEntity root = kly_gui_load_kui(f.ui, KLY_ENTITY_NULL, kly_str(kly_sb_cstr(&src)));
    KLY_REQUIRE(root);
    KlyEntity leaf = kly_gui_find(f.ui, root, "leaf");
    KLY_REQUIRE(leaf);
    KlyEntity mid = leaf;
    for (int i = 0; i < DEPTH / 2 - 1; ++i) mid = kly_gui_parent(f.ui, mid);
    KlyGuiSheetId sheet = kly_gui_load_style(f.ui, kly_str("style \"#top list box text\" color=\"#ff0000\"\n"
                                                          "style \"scroll text\" color=\"#0000ff\"\n"
                                                          "style \"#top box box\" opacity=0.5\n"
                                                          "style \"list list\" opacity=0.25\n"),
                                             "deep");
    KLY_REQUIRE(sheet != 0);
    uint64_t t0 = kly_time_ns();
    kly_gui_update(f.ui, 0);
    double s1 = (double)(kly_time_ns() - t0) * 1e-9;
    KLY_EXPECT_EQ_U64(kly_gui_computed(f.ui, leaf)->color, 0xff0000ffu);  /* #top .. list .. box .. text */
    KLY_EXPECT_NEAR(kly_gui_computed(f.ui, leaf)->opacity, 1.0, 1e-6);    /* a text, not a box */
    KLY_EXPECT_NEAR(kly_gui_computed(f.ui, kly_gui_parent(f.ui, leaf))->opacity, 0.5, 1e-6);
    KLY_EXPECT_NEAR(kly_gui_computed(f.ui, root)->opacity, 1.0, 1e-6);    /* no box above it */
    KLY_EXPECT_NEAR(kly_gui_computed(f.ui, mid)->opacity, 1.0, 1e-6);     /* the only list */
    /* Ancestor changes reach the bottom: drop #top, then rename the list. */
    kly_gui_set_id(f.ui, root, "other");
    kly_gui_update(f.ui, 0);
    KLY_EXPECT(kly_gui_computed(f.ui, leaf)->color != 0xff0000ffu);
    KLY_EXPECT_NEAR(kly_gui_computed(f.ui, kly_gui_parent(f.ui, leaf))->opacity, 1.0, 1e-6);
    kly_gui_set_id(f.ui, root, "top");
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_EQ_U64(kly_gui_computed(f.ui, leaf)->color, 0xff0000ffu);
    /* Walking up from 100k nodes for each of four rules was ~10^10 steps;
     * the bound only catches that (it is minutes, not seconds). */
    KLY_EXPECT(s1 < 30.0);
    kly_sb_free(&src);
    fx_free(&f);
}

static char g_font_seen[4][64];
static uint32_t g_font_seen_count;
static uint32_t record_find(void *user, const char *name) {
    (void)user;
    if (name && g_font_seen_count < 4) snprintf(g_font_seen[g_font_seen_count++], 64, "%s", name);
    return name && strcmp(name, "Noto Sans") == 0 ? 7 : 0;
}

/* Font names with spaces: a quoted .kstyle value is one name, as is a
 * quoted part inside a longer value. */
KLY_TEST(kgui_style_values_with_spaces) {
    KlyGuiStyle s = { 0 };
    KlyKdlValue v = { .type = KLY_KDL_STRING };
    char err[128];
    v.s = "Noto Sans";
    KLY_EXPECT(kly_gui_style_parse(&s, "font", &v, 1, err, sizeof err));
    KLY_EXPECT_EQ_U64(s.font, (uint32_t)kly_hash_cstr("Noto Sans"));
    v.s = " 'Noto Sans' ";
    KlyGuiStyle s2 = { 0 };
    KLY_EXPECT(kly_gui_style_parse(&s2, "font", &v, 1, err, sizeof err));
    KLY_EXPECT_EQ_U64(s2.font, s.font);
    /* Quotes group a token in multi-value properties too. */
    v.s = "'background' \"color\" 0.5";
    KLY_EXPECT(kly_gui_style_parse(&s, "transition", &v, 1, err, sizeof err));
    KLY_EXPECT_EQ_U64(s.transition, KLY_GUI_BIT(KLY_GUI_P_BACKGROUND) | KLY_GUI_BIT(KLY_GUI_P_COLOR));
    v.s = "'two words'";
    KLY_EXPECT(!kly_gui_style_parse(&s, "direction", &v, 1, err, sizeof err));
    KLY_EXPECT(strstr(err, "two words") != NULL);

    /* Through a sheet, the backend is asked for the whole name. */
    KlyGuiFontBackend fonts = *kly_gui_builtin_font();
    fonts.find = record_find;
    g_font_seen_count = 0;
    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    KlyGuiCtx *ui = kly_gui_create(&(KlyGuiDesc){ .ecs = ecs, .fonts = &fonts });
    kly_gui_set_viewport(ui, 800, 600, (KlyGuiInsets){ 0 });
    KlyGuiSheetId sheet = kly_gui_load_style(ui, kly_str("style \"text\" font=\"Noto Sans\"\n"), "fonts");
    KLY_EXPECT(sheet != 0);
    KlyEntity r = kly_gui_load_kui(ui, KLY_ENTITY_NULL, kly_str("box { text \"hello\" id=\"t\" }"));
    KLY_REQUIRE(r);
    kly_gui_update(ui, 0);
    bool asked = false;
    for (uint32_t i = 0; i < g_font_seen_count; ++i) asked |= strcmp(g_font_seen[i], "Noto Sans") == 0;
    KLY_EXPECT(asked);
    KlyEntity t = kly_gui_find(ui, r, "t");
    KLY_EXPECT_EQ_U64(kly_gui_computed(ui, t)->font, (uint32_t)kly_hash_cstr("Noto Sans"));
    kly_gui_unload_style(ui, sheet);
    KLY_EXPECT(kly_gui_set_prop(ui, t, "font", "\"Noto Sans\""));
    kly_gui_update(ui, 0);
    KLY_EXPECT_EQ_U64(kly_gui_computed(ui, t)->font, (uint32_t)kly_hash_cstr("Noto Sans"));
    kly_gui_destroy(ui);
    kly_ecs_destroy(ecs);
}
