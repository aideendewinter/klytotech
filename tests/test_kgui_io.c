/* kgui: input, focus and navigation, IME, bindings, localization,
 * world-space panels, draw lists, the options screen and custom nodes. */
#include "kly_test.h"
#include "kly/kgui.h"
#include "kly/log.h"

#include <stdio.h>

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

static void ptr(Fixture *f, KlyGuiInputType t, float x, float y) {
    kly_gui_input(f->ui, &(KlyGuiInput){ .type = t, .x = x, .y = y });
}
static void touch(Fixture *f, KlyGuiInputType t, uint32_t id, float x, float y) {
    kly_gui_input(f->ui, &(KlyGuiInput){ .type = t, .pointer = id, .x = x, .y = y });
}
static void key(Fixture *f, KlyGuiKey k, uint32_t mods) {
    kly_gui_input(f->ui, &(KlyGuiInput){ .type = KLY_GUI_IN_KEY_DOWN, .key = k, .mods = mods });
}
static void pad(Fixture *f, KlyGuiPad b) { kly_gui_input(f->ui, &(KlyGuiInput){ .type = KLY_GUI_IN_GAMEPAD, .button = b }); }
static void text_in(Fixture *f, KlyGuiInputType t, const char *s) {
    kly_gui_input(f->ui, &(KlyGuiInput){ .type = t, .text = s });
}

#define MAX_EV 64
typedef struct Events {
    KlyGuiEvent ev[MAX_EV];
    uint32_t n;
} Events;

static Events drain(Fixture *f) {
    Events e = { .n = 0 };
    KlyGuiEvent x;
    while (kly_gui_poll(f->ui, &x))
        if (e.n < MAX_EV) e.ev[e.n++] = x;
    return e;
}

static const KlyGuiEvent *find_ev(const Events *e, KlyGuiEventType t) {
    for (uint32_t i = 0; i < e->n; ++i)
        if (e->ev[i].type == t) return &e->ev[i];
    return NULL;
}

/* ---- pointer ---- */

KLY_TEST(kgui_input_hover_press_click) {
    Fixture f = fx_make();
    KlyEntity r = kui(&f, "box align-items=\"start\" {\n"
                          " button id=\"a\" width=100 height=40 on-click=\"game.start\" { text \"A\" id=\"label\" }\n"
                          " button id=\"b\" width=100 height=40 disabled=#true\n"
                          " box id=\"cover\" position=\"absolute\" left=0 top=0 width=800 height=600 no-hit=#true }");
    KLY_REQUIRE(r);
    kly_gui_update(f.ui, 0);
    KlyEntity a = by_id(&f, r, "a"), b = by_id(&f, r, "b");
    KlyGuiRect lr = kly_gui_rect(f.ui, by_id(&f, r, "label"));
    KLY_EXPECT_NEAR(lr.x, 46, 1e-4); /* the label is centred in the button */
    ptr(&f, KLY_GUI_IN_POINTER_MOVE, 50, 20);
    KLY_EXPECT_EQ_U64(kly_gui_hovered(f.ui), by_id(&f, r, "label")); /* deepest node, through the no-hit cover */
    ptr(&f, KLY_GUI_IN_POINTER_MOVE, 10, 10);
    KLY_EXPECT_EQ_U64(kly_gui_hovered(f.ui), a);
    KLY_EXPECT(kly_gui_state(f.ui, a) & KLY_GUI_STATE_HOVER);         /* hover applies up the chain */
    KLY_EXPECT(kly_gui_state(f.ui, r) & KLY_GUI_STATE_HOVER);
    ptr(&f, KLY_GUI_IN_POINTER_DOWN, 10, 10);
    KLY_EXPECT(kly_gui_state(f.ui, a) & KLY_GUI_STATE_PRESSED);
    KLY_EXPECT_EQ_U64(kly_gui_focused(f.ui), a);
    ptr(&f, KLY_GUI_IN_POINTER_UP, 11, 11);
    Events e = drain(&f);
    KLY_REQUIRE(e.n == 2);
    KLY_EXPECT_EQ_INT(e.ev[0].type, KLY_GUI_EV_FOCUS);
    KLY_EXPECT_EQ_INT(e.ev[1].type, KLY_GUI_EV_CLICK);
    KLY_EXPECT_EQ_U64(e.ev[1].node, a);
    KLY_EXPECT_STR(e.ev[1].action, "game.start");
    KLY_EXPECT(!(kly_gui_state(f.ui, a) & KLY_GUI_STATE_PRESSED));

    /* Press, drag away, release: a drag, not a click. */
    ptr(&f, KLY_GUI_IN_POINTER_DOWN, 10, 10);
    ptr(&f, KLY_GUI_IN_POINTER_MOVE, 300, 300);
    ptr(&f, KLY_GUI_IN_POINTER_UP, 300, 300);
    e = drain(&f);
    KLY_EXPECT(find_ev(&e, KLY_GUI_EV_DRAG_START) && find_ev(&e, KLY_GUI_EV_DRAG) && find_ev(&e, KLY_GUI_EV_DRAG_END));
    KLY_EXPECT(!find_ev(&e, KLY_GUI_EV_CLICK));
    KLY_EXPECT(!(kly_gui_state(f.ui, a) & KLY_GUI_STATE_HOVER));

    /* Disabled nodes don't react. */
    ptr(&f, KLY_GUI_IN_POINTER_DOWN, 10, 50);
    ptr(&f, KLY_GUI_IN_POINTER_UP, 10, 50);
    e = drain(&f);
    KLY_EXPECT(!find_ev(&e, KLY_GUI_EV_CLICK));
    KLY_EXPECT(!(kly_gui_state(f.ui, b) & KLY_GUI_STATE_PRESSED));
    /* Clicking empty space clears focus. */
    KLY_EXPECT_EQ_U64(kly_gui_focused(f.ui), 0);
    /* Destroying the hovered node unwinds hover on its ancestors. */
    ptr(&f, KLY_GUI_IN_POINTER_MOVE, 50, 20);
    KLY_EXPECT(kly_gui_state(f.ui, r) & KLY_GUI_STATE_HOVER);
    kly_gui_node_destroy(f.ui, a);
    KLY_EXPECT(!(kly_gui_state(f.ui, r) & KLY_GUI_STATE_HOVER));
    KLY_EXPECT_EQ_U64(kly_gui_hovered(f.ui), 0);
    fx_free(&f);
}

/* Hover counts follow nodes that move: reparenting a hovered node, removing
 * a node whose children survive as roots, and rebuilding the mirror must
 * leave no ancestor stuck in :hover (or wrapped round from zero). */
KLY_TEST(kgui_hover_survives_reparent_and_sync) {
    Fixture f = fx_make();
    KlyEntity r = kui(&f, "box align-items=\"start\" {\n"
                          " box id=\"left\" width=200 height=100 { button id=\"a\" width=50 height=50 }\n"
                          " box id=\"right\" width=200 height=100 }");
    KLY_REQUIRE(r);
    kly_gui_update(f.ui, 0);
    KlyEntity left = by_id(&f, r, "left"), right = by_id(&f, r, "right"), a = by_id(&f, r, "a");
    ptr(&f, KLY_GUI_IN_POINTER_MOVE, 10, 10);
    KLY_REQUIRE(kly_gui_hovered(f.ui) == a);
    KLY_EXPECT(kly_gui_state(f.ui, left) & KLY_GUI_STATE_HOVER);

    /* Move the hovered button under `right`: hover moves with it. */
    KLY_REQUIRE(kly_gui_node_insert(f.ui, right, a, 0));
    KLY_EXPECT(!(kly_gui_state(f.ui, left) & KLY_GUI_STATE_HOVER));
    KLY_EXPECT(kly_gui_state(f.ui, right) & KLY_GUI_STATE_HOVER);
    kly_gui_update(f.ui, 0);
    ptr(&f, KLY_GUI_IN_POINTER_MOVE, 700, 500); /* only the root is under the pointer */
    KLY_EXPECT(!(kly_gui_state(f.ui, left) & KLY_GUI_STATE_HOVER));
    KLY_EXPECT(!(kly_gui_state(f.ui, right) & KLY_GUI_STATE_HOVER));
    KLY_EXPECT(!(kly_gui_state(f.ui, a) & KLY_GUI_STATE_HOVER));
    KLY_EXPECT(kly_gui_state(f.ui, r) & KLY_GUI_STATE_HOVER);

    /* Rebuild the mirror while `a` (now first in `right`, at y=100) is hovered and focused. */
    ptr(&f, KLY_GUI_IN_POINTER_MOVE, 10, 110);
    KLY_REQUIRE(kly_gui_hovered(f.ui) == a);
    kly_gui_focus(f.ui, a);
    kly_gui_sync_from_ecs(f.ui);
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_EQ_U64(kly_gui_hovered(f.ui), a);
    KLY_EXPECT_EQ_U64(kly_gui_focused(f.ui), a);
    KLY_EXPECT(kly_gui_state(f.ui, a) & KLY_GUI_STATE_HOVER);
    KLY_EXPECT(kly_gui_state(f.ui, right) & KLY_GUI_STATE_HOVER);
    ptr(&f, KLY_GUI_IN_POINTER_MOVE, 700, 500);
    KLY_EXPECT(!(kly_gui_state(f.ui, a) & KLY_GUI_STATE_HOVER));
    KLY_EXPECT(!(kly_gui_state(f.ui, right) & KLY_GUI_STATE_HOVER));

    /* Remove the node component of `right` while `a` is hovered: `a`
     * survives as a root and must not keep the pointer's count. */
    ptr(&f, KLY_GUI_IN_POINTER_MOVE, 10, 110);
    KLY_REQUIRE(kly_gui_hovered(f.ui) == a);
    kly_remove_id(f.ecs, right, KlyGuiNode__kly_type);
    KLY_EXPECT(kly_gui_is_node(f.ui, a));
    KLY_EXPECT_EQ_U64(kly_gui_hovered(f.ui), 0);
    KLY_EXPECT(!(kly_gui_state(f.ui, a) & KLY_GUI_STATE_HOVER));
    KLY_EXPECT(!(kly_gui_state(f.ui, r) & KLY_GUI_STATE_HOVER));
    drain(&f);
    fx_free(&f);
}

KLY_TEST(kgui_input_slider_and_list) {
    Fixture f = fx_make();
    KlyEntity r = kui(&f, "box align-items=\"start\" {\n"
                          " slider id=\"s\" width=200 min=0 max=1 value=0\n"
                          " slider id=\"q\" width=200 min=0 max=10 value=5 step=1\n"
                          " list id=\"l\" { text \"one\"; text \"two\"; text \"three\" } }");
    KLY_REQUIRE(r);
    kly_gui_update(f.ui, 0);
    KlyEntity s = by_id(&f, r, "s"), q = by_id(&f, r, "q"), l = by_id(&f, r, "l");
    ptr(&f, KLY_GUI_IN_POINTER_DOWN, 50, 10);
    KLY_EXPECT_NEAR(kly_gui_value(f.ui, s), 0.25, 1e-6);
    ptr(&f, KLY_GUI_IN_POINTER_MOVE, 150, 12);
    KLY_EXPECT_NEAR(kly_gui_value(f.ui, s), 0.75, 1e-6);
    ptr(&f, KLY_GUI_IN_POINTER_MOVE, 500, 12); /* clamps */
    KLY_EXPECT_NEAR(kly_gui_value(f.ui, s), 1, 1e-6);
    ptr(&f, KLY_GUI_IN_POINTER_UP, 500, 12);
    Events e = drain(&f);
    uint32_t changed = 0;
    for (uint32_t i = 0; i < e.n; ++i) changed += e.ev[i].type == KLY_GUI_EV_CHANGED;
    KLY_EXPECT_EQ_INT(changed, 3);
    KLY_EXPECT(!find_ev(&e, KLY_GUI_EV_CLICK));
    /* Keyboard and gamepad nudge by the step; the value is quantized. */
    kly_gui_focus(f.ui, q);
    key(&f, KLY_GUI_KEY_RIGHT, 0);
    KLY_EXPECT_NEAR(kly_gui_value(f.ui, q), 6, 1e-6);
    pad(&f, KLY_GUI_PAD_LEFT);
    pad(&f, KLY_GUI_PAD_LEFT);
    KLY_EXPECT_NEAR(kly_gui_value(f.ui, q), 4, 1e-6);
    kly_gui_set_value(f.ui, q, 7.4f);
    KLY_EXPECT_NEAR(kly_gui_value(f.ui, q), 7, 1e-6);
    drain(&f);
    /* List items select on click and get :selected. */
    KlyEntity two = kly_gui_child(f.ui, l, 1);
    KlyGuiRect rt = kly_gui_rect(f.ui, two);
    ptr(&f, KLY_GUI_IN_POINTER_DOWN, rt.x + 2, rt.y + 2);
    ptr(&f, KLY_GUI_IN_POINTER_UP, rt.x + 2, rt.y + 2);
    e = drain(&f);
    const KlyGuiEvent *ch = find_ev(&e, KLY_GUI_EV_CHANGED);
    KLY_REQUIRE(ch);
    KLY_EXPECT_EQ_U64(ch->node, l);
    KLY_EXPECT_NEAR(ch->value, 1, 0);
    KLY_EXPECT_EQ_INT(kly_gui_list_selected(f.ui, l), 1);
    kly_gui_update(f.ui, 0);
    KLY_EXPECT(kly_gui_state(f.ui, two) & KLY_GUI_STATE_SELECTED);
    /* Gamepad accept on a focused item selects it too. */
    kly_gui_focus(f.ui, kly_gui_child(f.ui, l, 2));
    pad(&f, KLY_GUI_PAD_ACCEPT);
    KLY_EXPECT_EQ_INT(kly_gui_list_selected(f.ui, l), 2);
    kly_gui_update(f.ui, 0);
    KLY_EXPECT(!(kly_gui_state(f.ui, two) & KLY_GUI_STATE_SELECTED));
    fx_free(&f);
}

/* 3x3 grid of 50px buttons with 10px gaps, ids bRC. */
static const char *GRID =
    "box align-items=\"start\" gap=10 {\n"
    " box direction=\"row\" gap=10 { button id=\"b00\" size=\"50 50\"; button id=\"b01\" size=\"50 50\"; button id=\"b02\" size=\"50 50\" }\n"
    " box direction=\"row\" gap=10 { button id=\"b10\" size=\"50 50\"; button id=\"b11\" size=\"50 50\"; button id=\"b12\" size=\"50 50\" }\n"
    " box direction=\"row\" gap=10 { button id=\"b20\" size=\"50 50\"; button id=\"b21\" size=\"50 50\"; button id=\"b22\" size=\"50 50\" }\n"
    "}";

KLY_TEST(kgui_focus_navigation) {
    Fixture f = fx_make();
    KlyEntity r = kui(&f, GRID);
    KLY_REQUIRE(r);
    kly_gui_update(f.ui, 0);
#define B(id) by_id(&f, r, id)
    KLY_EXPECT_EQ_U64(kly_gui_nav_target(f.ui, B("b11"), KLY_GUI_NAV_RIGHT), B("b12"));
    KLY_EXPECT_EQ_U64(kly_gui_nav_target(f.ui, B("b11"), KLY_GUI_NAV_LEFT), B("b10"));
    KLY_EXPECT_EQ_U64(kly_gui_nav_target(f.ui, B("b11"), KLY_GUI_NAV_UP), B("b01"));
    KLY_EXPECT_EQ_U64(kly_gui_nav_target(f.ui, B("b11"), KLY_GUI_NAV_DOWN), B("b21"));
    KLY_EXPECT_EQ_U64(kly_gui_nav_target(f.ui, B("b00"), KLY_GUI_NAV_LEFT), 0);
    KLY_EXPECT_EQ_U64(kly_gui_nav_target(f.ui, B("b02"), KLY_GUI_NAV_DOWN), B("b12"));
    /* Gamepad with nothing focused picks the first focusable, then moves. */
    pad(&f, KLY_GUI_PAD_DOWN);
    KLY_EXPECT_EQ_U64(kly_gui_focused(f.ui), B("b00"));
    pad(&f, KLY_GUI_PAD_RIGHT);
    pad(&f, KLY_GUI_PAD_DOWN);
    KLY_EXPECT_EQ_U64(kly_gui_focused(f.ui), B("b11"));
    kly_gui_update(f.ui, 0);
    KLY_EXPECT(kly_gui_state(f.ui, B("b11")) & KLY_GUI_STATE_FOCUS);
    /* Explicit overrides win; disabled nodes are skipped. */
    kly_gui_set_nav(f.ui, B("b11"), 0, 0, 0, B("b20"));
    KLY_EXPECT_EQ_U64(kly_gui_nav_target(f.ui, B("b11"), KLY_GUI_NAV_RIGHT), B("b20"));
    KLY_EXPECT_EQ_U64(kly_gui_nav_target(f.ui, B("b11"), KLY_GUI_NAV_DOWN), B("b21"));
    kly_gui_set_flags(f.ui, B("b21"), KLY_GUI_DISABLED, true);
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_EQ_U64(kly_gui_nav_target(f.ui, B("b11"), KLY_GUI_NAV_DOWN), B("b20")); /* b20 and b22 tie: tree order */
    /* Tab walks tree order and wraps; shift-tab goes back. */
    kly_gui_focus(f.ui, B("b22"));
    key(&f, KLY_GUI_KEY_TAB, 0);
    KLY_EXPECT_EQ_U64(kly_gui_focused(f.ui), B("b00"));
    key(&f, KLY_GUI_KEY_TAB, KLY_GUI_MOD_SHIFT);
    KLY_EXPECT_EQ_U64(kly_gui_focused(f.ui), B("b22"));
    key(&f, KLY_GUI_KEY_TAB, KLY_GUI_MOD_SHIFT);
    KLY_EXPECT_EQ_U64(kly_gui_focused(f.ui), B("b20")); /* b21 is disabled */
    /* Enter activates the focused node; Escape cancels. */
    drain(&f);
    key(&f, KLY_GUI_KEY_ENTER, 0);
    key(&f, KLY_GUI_KEY_ESCAPE, 0);
    Events e = drain(&f);
    KLY_REQUIRE(e.n == 2);
    KLY_EXPECT(e.ev[0].type == KLY_GUI_EV_CLICK && e.ev[0].node == B("b20"));
    KLY_EXPECT(e.ev[1].type == KLY_GUI_EV_CANCEL);
#undef B
    fx_free(&f);
}

KLY_TEST(kgui_focus_scoring_prefers_aligned_candidates) {
    Fixture f = fx_make();
    KlyEntity r = kui(&f, "box {\n"
                          " button id=\"cur\" position=\"absolute\" left=0 top=0 size=\"50 50\"\n"
                          " button id=\"far\" position=\"absolute\" left=300 top=0 size=\"50 50\"\n"
                          " button id=\"low\" position=\"absolute\" left=60 top=200 size=\"50 50\"\n"
                          " button id=\"behind\" position=\"absolute\" left=0 top=300 size=\"10 10\" }");
    KLY_REQUIRE(r);
    kly_gui_update(f.ui, 0);
    /* far: gap 250, aligned -> 250. low: gap 10, 150 off-axis -> 310. */
    KLY_EXPECT_EQ_U64(kly_gui_nav_target(f.ui, by_id(&f, r, "cur"), KLY_GUI_NAV_RIGHT), by_id(&f, r, "far"));
    /* Centres must lie strictly ahead: "behind" (centre x 5 < 25) is never right of cur. */
    KLY_EXPECT_EQ_U64(kly_gui_nav_target(f.ui, by_id(&f, r, "far"), KLY_GUI_NAV_LEFT), by_id(&f, r, "cur"));
    KLY_EXPECT_EQ_U64(kly_gui_nav_target(f.ui, by_id(&f, r, "cur"), KLY_GUI_NAV_DOWN), by_id(&f, r, "low"));
    fx_free(&f);
}

KLY_TEST(kgui_scroll_wheel_touch_and_focus_into_view) {
    Fixture f = fx_make();
    KlyGuiBuilder b;
    kly_gui_build_begin(&b, f.ui, KLY_ENTITY_NULL);
    kly_gui_b_open(&b, KLY_GUI_BOX, NULL);
    kly_gui_b_prop(&b, "align-items", "start");
    kly_gui_b_open(&b, KLY_GUI_SCROLL, "sv");
    kly_gui_b_prop(&b, "size", "200 100");
    char id[16];
    for (int i = 0; i < 10; ++i) {
        snprintf(id, sizeof id, "i%d", i);
        kly_gui_b_button(&b, id, NULL);
        kly_gui_b_prop(&b, "height", "40");
        kly_gui_b_close(&b);
    }
    kly_gui_b_close(&b);
    kly_gui_b_close(&b);
    KlyEntity r = kly_gui_build_end(&b);
    KLY_REQUIRE(r);
    kly_gui_update(f.ui, 0);
    KlyEntity sv = by_id(&f, r, "sv");
    kly_gui_input(f.ui, &(KlyGuiInput){ .type = KLY_GUI_IN_WHEEL, .x = 50, .y = 50, .wheel_y = -1 });
    KLY_EXPECT_NEAR(kly_gui_scroll(f.ui, sv).y, 40, 1e-4);
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_NEAR(kly_gui_rect(f.ui, by_id(&f, r, "i1")).y, 0, 1e-4);
    kly_gui_input(f.ui, &(KlyGuiInput){ .type = KLY_GUI_IN_WHEEL, .x = 50, .y = 50, .wheel_y = -100 });
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_NEAR(kly_gui_scroll(f.ui, sv).y, 300, 1e-4); /* clamped to content - view */
    /* Hit testing respects the clip: i0 is scrolled out above the view. */
    KLY_EXPECT_EQ_U64(kly_gui_hit_test(f.ui, 0, 50, 10), by_id(&f, r, "i7"));
    /* Focusing scrolls the node into view. */
    kly_gui_focus(f.ui, by_id(&f, r, "i0"));
    KLY_EXPECT_NEAR(kly_gui_scroll(f.ui, sv).y, 0, 1e-4);
    kly_gui_focus(f.ui, by_id(&f, r, "i4"));
    KLY_EXPECT_NEAR(kly_gui_scroll(f.ui, sv).y, 100, 1e-4);
    /* A touch drag scrolls (here starting on a button: drags never click). */
    kly_gui_update(f.ui, 0);
    touch(&f, KLY_GUI_IN_POINTER_DOWN, 7, 50, 80);
    touch(&f, KLY_GUI_IN_POINTER_MOVE, 7, 50, 60);
    touch(&f, KLY_GUI_IN_POINTER_MOVE, 7, 50, 40);
    touch(&f, KLY_GUI_IN_POINTER_UP, 7, 50, 40);
    KLY_EXPECT_NEAR(kly_gui_scroll(f.ui, sv).y, 140, 1e-4);
    Events e = drain(&f);
    KLY_EXPECT(!find_ev(&e, KLY_GUI_EV_CLICK));
    fx_free(&f);
}

KLY_TEST(kgui_edit_text_and_ime) {
    Fixture f = fx_make();
    KlyEntity r = kui(&f, "box align-items=\"start\" { edit id=\"e\" max-len=12; button id=\"other\" size=\"10 10\" }");
    KLY_REQUIRE(r);
    kly_gui_update(f.ui, 0);
    KlyEntity e = by_id(&f, r, "e");
    KlyGuiRect ime;
    KLY_EXPECT(!kly_gui_text_input_active(f.ui, &ime));
    ptr(&f, KLY_GUI_IN_POINTER_DOWN, 5, 5);
    ptr(&f, KLY_GUI_IN_POINTER_UP, 5, 5);
    KLY_EXPECT(kly_gui_text_input_active(f.ui, &ime));
    KLY_EXPECT_NEAR(ime.w, 160, 1e-4);
    text_in(&f, KLY_GUI_IN_TEXT, "h\xc3\xa9llo"); /* héllo: 6 bytes */
    KLY_EXPECT_STR(kly_gui_text(f.ui, e), "h\xc3\xa9llo");
    text_in(&f, KLY_GUI_IN_COMPOSITION, "ka");
    KLY_EXPECT_STR(kly_gui_composition(f.ui), "ka");
    const KlyGuiDrawList *dl = kly_gui_draw(f.ui);
    KLY_EXPECT(dl->runs.len >= 1);
    KLY_EXPECT(strstr(dl->text.data, "h\xc3\xa9llok") != NULL); /* pre-edit text shows at the cursor */
    text_in(&f, KLY_GUI_IN_TEXT, "\xe3\x81\x8b"); /* commit か */
    KLY_EXPECT_STR(kly_gui_composition(f.ui), "");
    KLY_EXPECT_STR(kly_gui_text(f.ui, e), "h\xc3\xa9llo\xe3\x81\x8b");
    key(&f, KLY_GUI_KEY_BACKSPACE, 0); /* removes the whole codepoint */
    KLY_EXPECT_STR(kly_gui_text(f.ui, e), "h\xc3\xa9llo");
    key(&f, KLY_GUI_KEY_HOME, 0);
    key(&f, KLY_GUI_KEY_RIGHT, 0);
    key(&f, KLY_GUI_KEY_DELETE, 0); /* é */
    KLY_EXPECT_STR(kly_gui_text(f.ui, e), "hllo");
    key(&f, KLY_GUI_KEY_END, 0);
    text_in(&f, KLY_GUI_IN_TEXT, " world and more");
    KLY_EXPECT_STR(kly_gui_text(f.ui, e), "hllo world a"); /* max-len 12 */
    drain(&f);
    key(&f, KLY_GUI_KEY_ENTER, 0);
    Events ev = drain(&f);
    KLY_EXPECT(ev.n == 1 && ev.ev[0].type == KLY_GUI_EV_SUBMIT);
    /* Arrow keys stay in the edit instead of navigating. */
    key(&f, KLY_GUI_KEY_LEFT, 0);
    KLY_EXPECT_EQ_U64(kly_gui_focused(f.ui), e);
    KLY_EXPECT_EQ_INT(kly_get(f.ecs, e, KlyGuiEdit)->cursor, 11);
    fx_free(&f);
}

/* ---- bindings ---- */

#define HEALTH_FIELDS(F) F(float, current, KLY_NONE) F(float, max, KLY_NONE) F(bool, alive, KLY_NONE)
KLY_COMPONENT(Health, HEALTH_FIELDS)
KLY_COMPONENT_IMPL(Health, HEALTH_FIELDS)
#define INNER_FIELDS(F) F(KlyVec3, pos, KLY_NONE) F(KlyString, title, KLY_NONE)
KLY_COMPONENT(Inner, INNER_FIELDS)
KLY_COMPONENT_IMPL(Inner, INNER_FIELDS)
#define OUTER_FIELDS(F) F(int32_t, level, KLY_NONE) F(Inner, inner, KLY_NONE)
KLY_COMPONENT(Outer, OUTER_FIELDS)
KLY_COMPONENT_IMPL(Outer, OUTER_FIELDS)

/* UI nodes in one ECS, bound to data in another (a game's simulation): the
 * data ECS sees no UI entities and the bindings still resolve by name. */
KLY_TEST(kgui_bindings_read_a_separate_data_ecs) {
    KlyEcs *data = kly_ecs_create(&(KlyEcsDesc){ 0 });
    KlyEcs *ui_ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    kly_register(data, Health);
    KlyEntity player = kly_entity_new(data);
    kly_entity_set_name(data, player, "player");
    kly_set(data, player, Health, { 42, 100, true });
    uint32_t before = kly_entity_count(data);
    KlyGuiCtx *ui = kly_gui_create(&(KlyGuiDesc){ .ecs = ui_ecs, .data_ecs = data });
    KlyEntity r = kly_gui_load_kui(ui, KLY_ENTITY_NULL, kly_str("box { text id=\"hp\" bind=\"player.Health.current\" }"));
    KLY_REQUIRE(r);
    kly_gui_update(ui, 0);
    KLY_EXPECT_STR(kly_gui_text(ui, kly_gui_find(ui, r, "hp")), "42");
    KLY_EXPECT_EQ_INT(kly_entity_count(data), before); /* no UI node in the data ECS */
    kly_get_mut(data, player, Health)->current = 7;
    kly_gui_update(ui, 0);
    KLY_EXPECT_STR(kly_gui_text(ui, kly_gui_find(ui, r, "hp")), "7");
    kly_gui_destroy(ui);
    kly_ecs_destroy(ui_ecs);
    kly_ecs_destroy(data);
}

KLY_TEST(kgui_bindings_update_only_on_change) {
    Fixture f = fx_make();
    kly_register(f.ecs, Health);
    kly_types_register(kly_ecs_types(f.ecs), Inner__kly_desc());
    kly_register(f.ecs, Outer);
    KlyEntity player = kly_entity_new(f.ecs);
    kly_entity_set_name(f.ecs, player, "player");
    kly_set(f.ecs, player, Health, { 50, 100, true });
    KlyEntity r = kui(&f, "box {\n"
                          " text id=\"hp\" bind=\"player.Health.current\" format=\"HP {0:.0}\"\n"
                          " slider id=\"y\" bind=\"player.Outer.inner.pos.y\" min=0 max=10\n"
                          " text id=\"title\" bind=\"player.Outer.inner.title\"\n"
                          " box id=\"alive\" bind=\"player.Health.alive\" bind-prop=\"visible\" height=5\n"
                          " text id=\"ghost\" bind=\"ghost.Health.max\" }");
    KLY_REQUIRE(r);
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_STR(kly_gui_text(f.ui, by_id(&f, r, "hp")), "HP 50");
    KLY_EXPECT_EQ_INT(kly_gui_stats(f.ui).bindings_applied, 2); /* Outer is missing on the player */
    /* Unchanged values touch nothing. */
    kly_gui_update(f.ui, 0);
    KlyGuiStats st = kly_gui_stats(f.ui);
    KLY_EXPECT_EQ_INT(st.bindings_applied, 0);
    KLY_EXPECT_EQ_INT(st.layout_computed, 0);
    KLY_EXPECT_EQ_INT(st.styles_computed, 0);
    /* A value change that formats to the same text applies the binding but
     * doesn't dirty layout. */
    kly_get_mut(f.ecs, player, Health)->current = 49.6f;
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_EQ_INT(kly_gui_stats(f.ui).bindings_applied, 1);
    KLY_EXPECT_EQ_INT(kly_gui_stats(f.ui).layout_computed, 0);
    kly_get_mut(f.ecs, player, Health)->current = 7;
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_STR(kly_gui_text(f.ui, by_id(&f, r, "hp")), "HP 7");
    KLY_EXPECT(kly_gui_stats(f.ui).layout_computed > 0);
    /* Nested struct fields, vector lanes and strings; resolves once added. */
    char title[] = "Knight";
    kly_set(f.ecs, player, Outer, { 3, { { 1, 4.5f, 2 }, title } });
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_NEAR(kly_gui_value(f.ui, by_id(&f, r, "y")), 4.5, 1e-6);
    KLY_EXPECT_STR(kly_gui_text(f.ui, by_id(&f, r, "title")), "Knight");
    /* Visibility binding. */
    kly_get_mut(f.ecs, player, Health)->alive = false;
    kly_gui_update(f.ui, 0);
    KLY_EXPECT(kly_gui_flags(f.ui, by_id(&f, r, "alive")) & KLY_GUI_HIDDEN);
    /* Unresolved paths resolve when the entity appears. */
    KLY_EXPECT_STR(kly_gui_text(f.ui, by_id(&f, r, "ghost")), "");
    KlyEntity ghost = kly_entity_new(f.ecs);
    kly_entity_set_name(f.ecs, ghost, "ghost");
    kly_set(f.ecs, ghost, Health, { 1, 3, true });
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_STR(kly_gui_text(f.ui, by_id(&f, r, "ghost")), "3");
    /* Hot reload: Health gets a new layout; the binding re-resolves the
     * field by name and keeps reading the migrated value. */
    typedef struct HealthV2 { float shield; double max; float current; bool alive; } HealthV2;
    KlyFieldDesc fields[] = {
        { .name = "shield", .type = KLY_TYPE_F32, .offset = offsetof(HealthV2, shield) },
        { .name = "max", .type = KLY_TYPE_F64, .offset = offsetof(HealthV2, max) },
        { .name = "current", .type = KLY_TYPE_F32, .offset = offsetof(HealthV2, current) },
        { .name = "alive", .type = KLY_TYPE_BOOL, .offset = offsetof(HealthV2, alive) },
    };
    KlyTypeDesc d2 = { .name = "Health", .kind = KLY_KIND_STRUCT, .size = sizeof(HealthV2), .align = _Alignof(HealthV2),
                       .version = 2, .fields = fields, .field_count = 4 };
    kly_log_set_stderr(false);
    kly_component_register(f.ecs, &(KlyComponentDesc){ .type = &d2 });
    kly_log_set_stderr(true);
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_STR(kly_gui_text(f.ui, by_id(&f, r, "hp")), "HP 7");
    ((HealthV2 *)kly_get_mut_id(f.ecs, player, KLY_ID(Health)))->current = 12;
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_STR(kly_gui_text(f.ui, by_id(&f, r, "hp")), "HP 12");
    /* Bindings die with their node. */
    kly_gui_node_destroy(f.ui, by_id(&f, r, "hp"));
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_EQ_INT(kly_gui_stats(f.ui).bindings_applied, 0);
    fx_free(&f);
}

/* ---- localization ---- */

KLY_TEST(kgui_format_and_plural_rules) {
    KlyStrBuf sb = { 0 };
    KlyGuiArg args[] = { kly_gui_arg_num(3), kly_gui_arg_str("apples"), kly_gui_arg_num(3.14159) };
    kly_gui_format(&sb, "{0} {1}, pi={2:.2}, {{lit}} {9} {x}", args, 3);
    KLY_EXPECT_STR(kly_sb_cstr(&sb), "3 apples, pi=3.14, {lit}  {x}");
    kly_sb_clear(&sb);
    kly_gui_format(&sb, "{0}", (KlyGuiArg[]){ kly_gui_arg_num(0.5) }, 1);
    KLY_EXPECT_STR(kly_sb_cstr(&sb), "0.5");
    kly_sb_free(&sb);

    KLY_EXPECT_EQ_INT(kly_gui_plural_en(1), KLY_GUI_PLURAL_ONE);
    KLY_EXPECT_EQ_INT(kly_gui_plural_en(0), KLY_GUI_PLURAL_OTHER);
    KLY_EXPECT_EQ_INT(kly_gui_plural_en(2), KLY_GUI_PLURAL_OTHER);
    KLY_EXPECT_EQ_INT(kly_gui_plural_fr(0), KLY_GUI_PLURAL_ONE);
    KLY_EXPECT_EQ_INT(kly_gui_plural_fr(1.5), KLY_GUI_PLURAL_ONE);
    KLY_EXPECT_EQ_INT(kly_gui_plural_fr(2), KLY_GUI_PLURAL_OTHER);
    int ru[][2] = { { 1, KLY_GUI_PLURAL_ONE }, { 2, KLY_GUI_PLURAL_FEW }, { 4, KLY_GUI_PLURAL_FEW },
                    { 5, KLY_GUI_PLURAL_MANY }, { 11, KLY_GUI_PLURAL_MANY }, { 12, KLY_GUI_PLURAL_MANY },
                    { 21, KLY_GUI_PLURAL_ONE }, { 22, KLY_GUI_PLURAL_FEW }, { 111, KLY_GUI_PLURAL_MANY } };
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(ru); ++i) KLY_EXPECT_EQ_INT(kly_gui_plural_ru(ru[i][0]), ru[i][1]);
    KLY_EXPECT_EQ_INT(kly_gui_plural_ru(1.5), KLY_GUI_PLURAL_OTHER);
    KLY_EXPECT_EQ_INT(kly_gui_plural_ja(1), KLY_GUI_PLURAL_OTHER);
    KLY_EXPECT(kly_gui_plural_rule("ru-RU") == kly_gui_plural_ru);
    KLY_EXPECT(kly_gui_plural_rule("pt_BR") == kly_gui_plural_fr);
    KLY_EXPECT(kly_gui_plural_rule("xx") == kly_gui_plural_en);
}

static KlyGuiStrings *load_strings(const char *text) {
    KlyGuiStrings *s = kly_gui_strings_create("en", NULL);
    KLY_EXPECT(kly_gui_strings_load(s, kly_str(text)));
    return s;
}

KLY_TEST(kgui_string_tables) {
    KlyGuiStrings *ru = load_strings("strings lang=\"ru\" {\n"
                                     "  \"items.count\" one=\"{0} предмет\" few=\"{0} предмета\" many=\"{0} предметов\" other=\"{0} предмета\"\n"
                                     "  \"menu.play\" \"Играть\"\n"
                                     "}");
    KLY_EXPECT_STR(kly_gui_strings_lang(ru), "ru");
    KlyStrBuf sb = { 0 };
    double counts[] = { 1, 3, 5, 21 };
    const char *want[] = { "1 предмет", "3 предмета", "5 предметов", "21 предмет" };
    for (int i = 0; i < 4; ++i) {
        kly_sb_clear(&sb);
        KlyGuiArg a = kly_gui_arg_num(counts[i]);
        kly_gui_tr(ru, &sb, "items.count", &a, 1);
        KLY_EXPECT_STR(kly_sb_cstr(&sb), want[i]);
    }
    kly_sb_clear(&sb);
    kly_gui_tr(ru, &sb, "menu.play", NULL, 0);
    KLY_EXPECT_STR(kly_sb_cstr(&sb), "Играть");
    kly_sb_clear(&sb);
    kly_gui_tr(ru, &sb, "missing.key", NULL, 0);
    KLY_EXPECT_STR(kly_sb_cstr(&sb), "missing.key");
    /* Later loads override entries; forms fall back to OTHER. */
    KLY_EXPECT(kly_gui_strings_load(ru, kly_str("strings { \"menu.play\" \"Старт\" }")));
    KLY_EXPECT_STR(kly_gui_strings_get(ru, "menu.play", KLY_GUI_PLURAL_FEW), "Старт");
    kly_log_set_stderr(false);
    KLY_EXPECT(!kly_gui_strings_load(ru, kly_str("strings { \"x\" several=\"y\" }")));
    KLY_EXPECT(!kly_gui_strings_load(ru, kly_str("table { }")));
    kly_log_set_stderr(true);
    kly_sb_free(&sb);
    kly_gui_strings_destroy(ru);
}

/* Setting a form from its own current text (strings_get) must not read freed memory. */
KLY_TEST(kgui_strings_set_from_own_text) {
    KlyGuiStrings *s = kly_gui_strings_create("en", NULL);
    kly_gui_strings_set(s, "k", KLY_GUI_PLURAL_ONE, "one apple");
    kly_gui_strings_set(s, "k", KLY_GUI_PLURAL_ONE, kly_gui_strings_get(s, "k", KLY_GUI_PLURAL_ONE));
    KLY_EXPECT_STR(kly_gui_strings_get(s, "k", KLY_GUI_PLURAL_ONE), "one apple");
    kly_gui_strings_set(s, "k", (KlyGuiPlural)99, "ignored"); /* out of range: ignored */
    KLY_EXPECT_STR(kly_gui_strings_get(s, "k", KLY_GUI_PLURAL_ONE), "one apple");
    kly_gui_strings_destroy(s);
}

KLY_TEST(kgui_localized_nodes_follow_the_table) {
    Fixture f = fx_make();
    KlyGuiStrings *en = load_strings("strings lang=\"en\" { \"menu.play\" \"Play\"; \"items\" one=\"{0} item\" other=\"{0} items\" }");
    KlyGuiStrings *fr = load_strings("strings lang=\"fr\" { \"menu.play\" \"Jouer\"; \"items\" one=\"{0} objet\" other=\"{0} objets\" }");
    KlyEcs *ecs = f.ecs;
    kly_register(ecs, Health);
    KlyEntity bag = kly_entity_new(ecs);
    kly_entity_set_name(ecs, bag, "bag");
    kly_set(ecs, bag, Health, { 1, 0, true });
    KlyEntity r = kui(&f, "box align-items=\"start\" { text loc=\"menu.play\" id=\"p\"\n"
                          " text id=\"n\" bind=\"bag.Health.current\" format=\"@items\" }");
    KLY_REQUIRE(r);
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_STR(kly_gui_text(f.ui, by_id(&f, r, "p")), "menu.play"); /* no table yet: the key */
    kly_gui_set_strings(f.ui, en);
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_STR(kly_gui_text(f.ui, by_id(&f, r, "p")), "Play");
    KLY_EXPECT_NEAR(kly_gui_rect(f.ui, by_id(&f, r, "p")).w, 32, 1e-4);
    KLY_EXPECT_STR(kly_gui_text(f.ui, by_id(&f, r, "n")), "1 item");
    kly_get_mut(ecs, bag, Health)->current = 0;
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_STR(kly_gui_text(f.ui, by_id(&f, r, "n")), "0 items");
    kly_gui_set_strings(f.ui, fr);
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_STR(kly_gui_text(f.ui, by_id(&f, r, "p")), "Jouer");
    KLY_EXPECT_NEAR(kly_gui_rect(f.ui, by_id(&f, r, "p")).w, 40, 1e-4);
    KLY_EXPECT_STR(kly_gui_text(f.ui, by_id(&f, r, "n")), "0 objet"); /* French: 0 is singular */
    fx_free(&f);
    kly_gui_strings_destroy(en);
    kly_gui_strings_destroy(fr);
}

/* ---- world-space panels ---- */

KLY_TEST(kgui_world_panel_raycast_routes_input) {
    Fixture f = fx_make();
    KlyEntity panel = kly_gui_panel_new(f.ui, 7, 200, 100);
    /* A 2 x 1 m quad in the z = 0 plane: pixel (0,0) at (0,1,0), x to +X, y to -Y. */
    kly_gui_panel_place(f.ui, panel, kly_v3(0, 1, 0), kly_v3(2, 0, 0), kly_v3(0, -1, 0));
    KlyEntity btn = kly_gui_load_kui(f.ui, panel, kly_str("button id=\"b\" grow=1 on-click=\"terminal.open\" { text \"Open\" }"));
    KLY_REQUIRE(btn);
    KlyEntity screen = kui(&f, "box");
    kly_gui_update(f.ui, 0);
    KlyGuiRect pr = kly_gui_rect(f.ui, panel);
    KLY_EXPECT_NEAR(pr.w, 200, 0);
    KLY_EXPECT_NEAR(kly_gui_rect(f.ui, btn).w, 200, 0); /* stretched across the panel */

    float t;
    KlyVec2 uv;
    KLY_EXPECT(kly_gui_panel_raycast(f.ui, panel, kly_v3(1, 0.5f, 5), kly_v3(0, 0, -1), &t, &uv));
    KLY_EXPECT_NEAR(t, 5, 1e-5);
    KLY_EXPECT_NEAR(uv.x, 0.5, 1e-6);
    KLY_EXPECT_NEAR(uv.y, 0.5, 1e-6);
    KLY_EXPECT(kly_gui_panel_raycast(f.ui, panel, kly_v3(0.2f, 0.9f, 3), kly_v3(0, 0, -1), &t, &uv));
    KLY_EXPECT_NEAR(uv.x, 0.1, 1e-6);
    KLY_EXPECT_NEAR(uv.y, 0.1, 1e-6);
    KLY_EXPECT(!kly_gui_panel_raycast(f.ui, panel, kly_v3(3, 0.5f, 5), kly_v3(0, 0, -1), &t, &uv)); /* outside */
    KLY_EXPECT(!kly_gui_panel_raycast(f.ui, panel, kly_v3(1, 0.5f, 5), kly_v3(0, 0, 1), &t, &uv));  /* behind */
    KLY_EXPECT(!kly_gui_panel_raycast(f.ui, panel, kly_v3(1, 0.5f, 5), kly_v3(1, 0, 0), &t, &uv));  /* parallel */

    /* Ray events are delivered in the panel's pixel space. */
    KLY_EXPECT_EQ_U64(kly_gui_input_ray(f.ui, kly_v3(1, 0.5f, 5), kly_v3(0, 0, -1), KLY_GUI_IN_POINTER_MOVE, 0, 0), panel);
    KLY_EXPECT(kly_gui_state(f.ui, btn) & KLY_GUI_STATE_HOVER);
    kly_gui_input_ray(f.ui, kly_v3(1, 0.5f, 5), kly_v3(0, 0, -1), KLY_GUI_IN_POINTER_DOWN, 0, 0);
    kly_gui_input_ray(f.ui, kly_v3(1, 0.5f, 5), kly_v3(0, 0, -1), KLY_GUI_IN_POINTER_UP, 0, 0);
    Events e = drain(&f);
    const KlyGuiEvent *click = find_ev(&e, KLY_GUI_EV_CLICK);
    KLY_REQUIRE(click);
    KLY_EXPECT_EQ_U64(click->node, btn);
    KLY_EXPECT_STR(click->action, "terminal.open");
    /* Missing every panel leaves the last one. */
    KLY_EXPECT_EQ_U64(kly_gui_input_ray(f.ui, kly_v3(9, 9, 5), kly_v3(0, 0, -1), KLY_GUI_IN_POINTER_MOVE, 0, 0), 0);
    KLY_EXPECT(!(kly_gui_state(f.ui, btn) & KLY_GUI_STATE_HOVER));
    /* Screen-space hit tests never see panel content. */
    KLY_EXPECT_EQ_U64(kly_gui_hit_test(f.ui, 0, 100, 50), screen);
    KLY_EXPECT_EQ_U64(kly_gui_hit_test(f.ui, 7, 100, 50), kly_gui_child(f.ui, btn, 0));
    fx_free(&f);
}

/* ---- draw lists ---- */

static uint32_t batches_on(const KlyGuiDrawList *dl, uint32_t surface) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < dl->batches.len; ++i) n += dl->batches.data[i].surface == surface;
    return n;
}

KLY_TEST(kgui_draw_list_batches) {
    Fixture f = fx_make();
    KLY_REQUIRE(kly_gui_load_style(f.ui, kly_str("style \"button\" { background \"#203040\"; radius 4; border-width 1; border-color \"#ffffff\"; padding 2 }"), "s"));
    KlyGuiBuilder b;
    kly_gui_build_begin(&b, f.ui, KLY_ENTITY_NULL);
    kly_gui_b_open(&b, KLY_GUI_BOX, "root");
    kly_gui_b_prop(&b, "direction", "row");
    kly_gui_b_prop(&b, "wrap", "wrap");
    for (int i = 0; i < 50; ++i) {
        kly_gui_b_button(&b, NULL, "Item");
        kly_gui_b_close(&b);
    }
    kly_gui_b_close(&b);
    KlyEntity root = kly_gui_build_end(&b);
    KLY_REQUIRE(root);
    kly_gui_update(f.ui, 0);
    const KlyGuiDrawList *dl = kly_gui_draw(f.ui);
    /* 50 panels + 200 glyphs, one batch: solid quads join the atlas batch. */
    KLY_EXPECT_EQ_INT(dl->quads.len, 250);
    KLY_EXPECT_EQ_INT(dl->batches.len, 1);
    KLY_EXPECT_EQ_INT(dl->batches.data[0].texture, KLY_GUI_BUILTIN_ATLAS);
    KLY_EXPECT_EQ_INT(dl->runs.len, 50);
    const KlyGuiQuad *q0 = &dl->quads.data[0];
    KLY_EXPECT(q0->flags & KLY_GUI_QUAD_SOLID);
    KLY_EXPECT_EQ_U64(q0->color, 0x203040ffu);
    KLY_EXPECT_NEAR(q0->radius, 4, 0);
    KLY_EXPECT(dl->quads.data[1].flags & KLY_GUI_QUAD_GLYPH);
    const KlyGuiTextRun *run = &dl->runs.data[0];
    KLY_EXPECT_EQ_INT(run->quad_count, 4);
    KLY_EXPECT(run->text_len == 4 && memcmp(dl->text.data + run->text_offset, "Item", 4) == 0);

    /* An image with its own texture splits the batch around it. */
    KlyEntity img = kly_gui_node_new(f.ui, KLY_GUI_IMAGE, root);
    kly_gui_set_image(f.ui, img, 9, 32, 32);
    kly_gui_node_insert(f.ui, root, img, 25);
    kly_gui_update(f.ui, 0);
    dl = kly_gui_draw(f.ui);
    KLY_EXPECT_EQ_INT(dl->batches.len, 3);
    KLY_EXPECT_EQ_INT(dl->batches.data[1].texture, 9);
    uint32_t total = 0;
    for (uint32_t i = 0; i < dl->batches.len; ++i) total += dl->batches.data[i].count;
    KLY_EXPECT_EQ_INT(total, dl->quads.len);

    /* Clipping containers get their own batch; fully clipped quads are culled. */
    kly_gui_node_destroy(f.ui, img);
    KlyEntity clip = kly_gui_load_kui(f.ui, root, kly_str("box overflow=\"clip\" size=\"40 20\" { text \"clipped text that overflows\" text-wrap=#false }"));
    KLY_REQUIRE(clip);
    kly_gui_update(f.ui, 0);
    dl = kly_gui_draw(f.ui);
    KLY_EXPECT_EQ_INT(dl->batches.len, 2);
    KLY_EXPECT_EQ_INT(dl->batches.data[1].count, 5); /* 40px shows 5 of 27 glyphs */
    KlyGuiRect cr = kly_gui_rect(f.ui, clip);
    KLY_EXPECT(dl->batches.data[1].clip.x == cr.x && dl->batches.data[1].clip.w == 40);

    /* Panels draw after the screen, in their own batches. */
    KlyEntity panel = kly_gui_panel_new(f.ui, 3, 64, 64);
    kly_gui_load_kui(f.ui, panel, kly_str("text \"hi\""));
    kly_gui_update(f.ui, 0);
    dl = kly_gui_draw(f.ui);
    KLY_EXPECT_EQ_INT(batches_on(dl, 3), 1);
    KLY_EXPECT_EQ_INT(kly_vec_last(&dl->batches).surface, 3);
    /* Hidden and fully transparent nodes draw nothing. */
    uint32_t before = dl->quads.len;
    kly_gui_set_flags(f.ui, panel, KLY_GUI_HIDDEN, true);
    kly_gui_set_float(f.ui, clip, KLY_GUI_P_OPACITY, 0);
    kly_gui_update(f.ui, 0);
    dl = kly_gui_draw(f.ui);
    KLY_EXPECT_EQ_INT(dl->quads.len, before - 2 - 5);
    fx_free(&f);
}

KLY_TEST(kgui_text_alignment_and_rtl) {
    Fixture f = fx_make();
    KlyEntity r = kui(&f, "box align-items=\"start\" {\n"
                          " box width=100 { text \"abcde\" id=\"ltr\" }\n"
                          " box width=100 { text \"abcde\" id=\"rtl\" rtl=#true }\n"
                          " box width=100 { text \"abc\" id=\"mid\" text-align=\"center\" }\n"
                          " box width=100 { text \"abc\" id=\"lft\" rtl=#true text-align=\"left\" } }");
    KLY_REQUIRE(r);
    kly_gui_update(f.ui, 0);
    const KlyGuiDrawList *dl = kly_gui_draw(f.ui);
    KLY_REQUIRE(dl->runs.len == 4);
    /* LTR start: pen at the left edge. RTL start: pen at the right edge and
     * glyphs advance leftwards, the first logical glyph rightmost. */
    KLY_EXPECT_NEAR(dl->runs.data[0].x, 0, 1e-4);
    KLY_EXPECT_NEAR(dl->quads.data[dl->runs.data[0].first_quad].x0, 0, 1e-4);
    KLY_EXPECT(dl->runs.data[1].rtl);
    KLY_EXPECT_NEAR(dl->runs.data[1].x, 100, 1e-4);
    KLY_EXPECT_NEAR(dl->quads.data[dl->runs.data[1].first_quad].x0, 92, 1e-4);
    KLY_EXPECT_NEAR(dl->quads.data[dl->runs.data[1].first_quad + 4].x0, 60, 1e-4);
    KLY_EXPECT_NEAR(dl->runs.data[2].x, 38, 1e-4);
    KLY_EXPECT_NEAR(dl->runs.data[3].x, 24, 1e-4); /* left is physical: RTL pen starts at its right end */
    /* Baseline: ascent 12.8 plus half the extra line height (19.2 - 16) / 2. */
    KLY_EXPECT_NEAR(dl->runs.data[0].y - kly_gui_rect(f.ui, by_id(&f, r, "ltr")).y, 14.4, 1e-4);
    fx_free(&f);
}

/* ---- options screen ---- */

KLY_TEST(kgui_generated_options_screen) {
    Fixture f = fx_make();
    static const char *const quality[] = { "Low", "Medium", "High" };
    KlyGuiSettingDesc s[] = {
        { .key = "graphics.vsync", .label = "VSync", .category = "Graphics", .type = KLY_GUI_SETTING_BOOL, .value = 1 },
        { .key = "audio.volume", .label = "@audio.volume", .category = "Audio", .type = KLY_GUI_SETTING_FLOAT,
          .min = 0, .max = 1, .step = 0.1, .value = 0.5 },
        { .key = "graphics.quality", .label = "Quality", .category = "Graphics", .type = KLY_GUI_SETTING_ENUM,
          .enum_names = quality, .enum_count = 3, .value = 1 },
        { .key = "graphics.fps", .label = "FPS cap", .category = "Graphics", .type = KLY_GUI_SETTING_INT,
          .min = 30, .max = 240, .value = 60 },
    };
    KlyEntity root = kly_gui_build_options(f.ui, KLY_ENTITY_NULL, s, 4);
    KLY_REQUIRE(root);
    KLY_EXPECT_STR(kly_gui_id(f.ui, root), "options");
    KLY_EXPECT_EQ_INT(kly_gui_child_count(f.ui, root), 2);
    KlyEntity gfx = kly_gui_child(f.ui, root, 0);
    KLY_EXPECT_STR(kly_gui_text(f.ui, kly_gui_child(f.ui, gfx, 0)), "Graphics");
    KLY_EXPECT_EQ_INT(kly_gui_child_count(f.ui, gfx), 4); /* header + 3 rows */
    KLY_EXPECT_STR(kly_gui_id(f.ui, kly_gui_child(f.ui, gfx, 2)), "row.graphics.quality");
    kly_gui_update(f.ui, 0);
    KlyEntity vs = by_id(&f, root, "opt.graphics.vsync"), q = by_id(&f, root, "opt.graphics.quality");
    KlyEntity vol = by_id(&f, root, "opt.audio.volume"), fps = by_id(&f, root, "opt.graphics.fps");
    KLY_EXPECT(kly_gui_has_class(f.ui, vs, "options-toggle"));
    KLY_EXPECT(kly_gui_state(f.ui, vs) & KLY_GUI_STATE_CHECKED);
    KLY_EXPECT_STR(kly_gui_text(f.ui, kly_gui_child(f.ui, kly_gui_child(f.ui, root, 1), 0)), "Audio");
    /* Rows lay out label then control. */
    KlyGuiRect lr = kly_gui_rect(f.ui, kly_gui_child(f.ui, kly_gui_child(f.ui, gfx, 1), 0)), vr = kly_gui_rect(f.ui, vs);
    KLY_EXPECT(vr.x > lr.x && fabs(vr.y - lr.y) < 20);
    KLY_EXPECT_NEAR(kly_gui_value(f.ui, fps), 60, 0);
    drain(&f);

    /* Toggle: click flips it and reports the setting. */
    kly_gui_focus(f.ui, vs);
    key(&f, KLY_GUI_KEY_ENTER, 0);
    Events e = drain(&f);
    const KlyGuiEvent *se = find_ev(&e, KLY_GUI_EV_SETTING);
    KLY_REQUIRE(se);
    KLY_EXPECT_STR(se->action, "graphics.vsync");
    KLY_EXPECT_NEAR(se->value, 0, 0);
    KLY_EXPECT(!(kly_gui_flags(f.ui, kly_gui_child(f.ui, vs, 0)) & KLY_GUI_HIDDEN)); /* "Off" shown */
    KLY_EXPECT(kly_gui_flags(f.ui, kly_gui_child(f.ui, vs, 1)) & KLY_GUI_HIDDEN);
    /* Enum cycles through its names and wraps. */
    kly_gui_focus(f.ui, q);
    pad(&f, KLY_GUI_PAD_ACCEPT);
    pad(&f, KLY_GUI_PAD_ACCEPT);
    e = drain(&f);
    double last = -1;
    for (uint32_t i = 0; i < e.n; ++i)
        if (e.ev[i].type == KLY_GUI_EV_SETTING) last = e.ev[i].value;
    KLY_EXPECT_NEAR(last, 0, 0);
    KLY_EXPECT(!(kly_gui_flags(f.ui, kly_gui_child(f.ui, q, 0)) & KLY_GUI_HIDDEN));
    KLY_EXPECT_STR(kly_gui_text(f.ui, kly_gui_child(f.ui, q, 0)), "Low");
    /* Sliders report through the same event. */
    kly_gui_focus(f.ui, vol);
    key(&f, KLY_GUI_KEY_RIGHT, 0);
    e = drain(&f);
    se = find_ev(&e, KLY_GUI_EV_SETTING);
    KLY_REQUIRE(se);
    KLY_EXPECT_STR(se->action, "audio.volume");
    KLY_EXPECT_NEAR(se->value, 0.6, 1e-6);
    KLY_EXPECT_NEAR(kly_get(f.ecs, vol, KlyGuiSetting)->value, 0.6, 1e-6);
    /* Int settings step by whole numbers. */
    kly_gui_focus(f.ui, fps);
    key(&f, KLY_GUI_KEY_RIGHT, 0);
    KLY_EXPECT_NEAR(kly_gui_value(f.ui, fps), 61, 0);
    fx_free(&f);
}

/* ---- custom nodes ---- */

static KlyVec2 mm_measure(void *user, KlyGuiCtx *ctx, KlyEntity node, float aw, float ah) {
    KLY_UNUSED(ctx);
    KLY_UNUSED(node);
    KLY_UNUSED(ah);
    if (*(float *)user == 0) *(float *)user = aw; /* the first request: the basis measure */
    return kly_v2(30, 20);
}

static void mm_draw(void *user, KlyGuiCtx *ctx, KlyEntity node, KlyGuiRect rect, KlyGuiDrawList *dl) {
    KLY_UNUSED(user);
    KLY_UNUSED(ctx);
    KLY_UNUSED(node);
    KlyGuiQuad q = { rect.x, rect.y, rect.x + rect.w, rect.y + rect.h, 0, 0, 1, 1, 0xffffffffu, 0, 0, 0, KLY_GUI_QUAD_TEXTURED };
    kly_gui_draw_quad(dl, &q, 99);
}

KLY_TEST(kgui_custom_nodes) {
    Fixture f = fx_make();
    float seen_aw = 0;
    kly_gui_register_custom(f.ui, "minimap", &(KlyGuiCustomType){ mm_measure, mm_draw, &seen_aw, .module = 5 });
    KlyEntity r = kui(&f, "box align-items=\"start\" padding=10 { custom type=\"minimap\" id=\"m\" padding=1 }");
    KLY_REQUIRE(r);
    kly_gui_update(f.ui, 0);
    KlyGuiRect m = kly_gui_rect(f.ui, by_id(&f, r, "m"));
    KLY_EXPECT_NEAR(m.w, 32, 0);
    KLY_EXPECT_NEAR(m.h, 22, 0);
    KLY_EXPECT_NEAR(seen_aw, 778, 0); /* 800 - 2 * 10 padding - 2 * 1 own padding */
    const KlyGuiDrawList *dl = kly_gui_draw(f.ui);
    KLY_REQUIRE(dl->quads.len == 1);
    KLY_EXPECT_NEAR(dl->quads.data[0].x0, 11, 0);
    KLY_EXPECT_EQ_INT(dl->batches.data[0].texture, 99);
    /* Unloading the owning module drops its callbacks. */
    kly_gui_remove_module(f.ui, 4);
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_NEAR(kly_gui_rect(f.ui, by_id(&f, r, "m")).w, 32, 0);
    kly_gui_remove_module(f.ui, 5);
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_NEAR(kly_gui_rect(f.ui, by_id(&f, r, "m")).w, 2, 0); /* padding only */
    KLY_EXPECT_EQ_INT(kly_gui_draw(f.ui)->quads.len, 0);
    fx_free(&f);
}

/* ---- randomized tree edits against the hover / focus invariants ---- */

static uint32_t rk_rand(uint64_t *s) {
    *s = *s * 6364136223846793005ull + 1442695040888963407ull;
    return (uint32_t)(*s >> 33);
}

/* With one pointer, a node is :hover exactly when it is the hovered node
 * or one of its ancestors. Edits, reparenting, mirror rebuilds and odd
 * sizes (zero, negative, percentages of nothing) must keep that true. */
KLY_TEST(kgui_random_edits_keep_hover_consistent) {
    for (uint64_t seed = 1; seed <= 40; seed++) {
        Fixture f = fx_make();
        uint64_t rng = seed;
        KlyEntity nodes[64];
        uint32_t n = 0;
        nodes[n++] = kly_gui_node_new(f.ui, KLY_GUI_BOX, KLY_ENTITY_NULL);
        for (uint32_t step = 0; step < 300; step++) {
            uint32_t op = rk_rand(&rng) % 12;
            KlyEntity pick = nodes[rk_rand(&rng) % n];
            bool live = kly_gui_is_node(f.ui, pick);
            if (op <= 2 && n < 64) {
                static const KlyGuiKind kinds[] = { KLY_GUI_BOX, KLY_GUI_BUTTON, KLY_GUI_TEXT, KLY_GUI_SCROLL, KLY_GUI_LIST };
                KlyEntity parent = live && rk_rand(&rng) % 8 ? pick : KLY_ENTITY_NULL;
                KlyEntity e = kly_gui_node_new(f.ui, kinds[rk_rand(&rng) % 5], parent);
                if (e) nodes[n++] = e;
            } else if (op == 3 && live) {
                kly_gui_node_destroy(f.ui, pick);
            } else if (op == 4 && live) {
                KlyEntity to = nodes[rk_rand(&rng) % n];
                kly_gui_node_insert(f.ui, kly_gui_is_node(f.ui, to) && rk_rand(&rng) % 6 ? to : KLY_ENTITY_NULL, pick,
                                    rk_rand(&rng) % 4);
            } else if (op == 5 && live) {
                static const float sizes[] = { 0, -20, 40, 120, 600, 1e7f };
                kly_gui_set_len(f.ui, pick, rk_rand(&rng) % 2 ? KLY_GUI_P_WIDTH : KLY_GUI_P_HEIGHT,
                                rk_rand(&rng) % 3 ? kly_gui_px(sizes[rk_rand(&rng) % 6])
                                                  : kly_gui_pct((float)(rk_rand(&rng) % 150)));
            } else if (op == 6 && live) {
                kly_gui_set_float(f.ui, pick, (KlyGuiProp)(KLY_GUI_P_PADDING_LEFT + rk_rand(&rng) % 9),
                                  (float)((int)(rk_rand(&rng) % 60) - 20));
                kly_gui_set_enum(f.ui, pick, KLY_GUI_P_DIRECTION, (int)(rk_rand(&rng) % 4));
                kly_gui_set_enum(f.ui, pick, KLY_GUI_P_WRAP, (int)(rk_rand(&rng) % 2));
                kly_gui_set_float(f.ui, pick, KLY_GUI_P_GROW, (float)(rk_rand(&rng) % 3));
            } else if (op == 7 && live) {
                kly_gui_set_flags(f.ui, pick, KLY_GUI_HIDDEN, rk_rand(&rng) % 3 == 0);
                kly_gui_set_enum(f.ui, pick, KLY_GUI_P_POSITION, (int)(rk_rand(&rng) % 4 == 0));
            } else if (op == 8 && live) {
                kly_gui_set_text(f.ui, pick, rk_rand(&rng) % 2 ? "" : "some words that wrap around");
                kly_gui_focus(f.ui, pick);
            } else if (op == 9) {
                kly_gui_sync_from_ecs(f.ui);
            } else {
                kly_gui_update(f.ui, 1.0f / 60.0f);
                ptr(&f, KLY_GUI_IN_POINTER_MOVE, (float)(rk_rand(&rng) % 800), (float)(rk_rand(&rng) % 600));
                if (rk_rand(&rng) % 4 == 0) ptr(&f, KLY_GUI_IN_POINTER_DOWN, 10, 10);
                if (rk_rand(&rng) % 4 == 0) ptr(&f, KLY_GUI_IN_POINTER_UP, 10, 10);
            }
            /* Invariants. */
            KlyEntity h = kly_gui_hovered(f.ui);
            KLY_REQUIRE(!h || kly_gui_is_node(f.ui, h));
            KlyEntity fo = kly_gui_focused(f.ui);
            KLY_REQUIRE(!fo || kly_gui_is_node(f.ui, fo));
            for (uint32_t i = 0; i < n; i++) {
                if (!kly_gui_is_node(f.ui, nodes[i])) continue;
                bool chain = false;
                for (KlyEntity a = h; a && !chain; a = kly_gui_parent(f.ui, a)) chain = a == nodes[i];
                bool hov = (kly_gui_state(f.ui, nodes[i]) & KLY_GUI_STATE_HOVER) != 0;
                if (hov != chain) {
                    kly_test_fail(__FILE__, __LINE__, "seed %llu step %u op %u: node %u hover %d, in chain %d",
                                  (unsigned long long)seed, step, op, i, hov, chain);
                    step = 1000;
                    break;
                }
            }
        }
        kly_gui_update(f.ui, 0);
        drain(&f);
        fx_free(&f);
    }
}

/* ---- fuzzing the .kui and .kstyle loaders ---- */

/* Byte mutations of valid sources: the loaders must fail cleanly (or build
 * something) and leave a context that still updates, lays out and draws. */
KLY_TEST(kgui_kui_and_kstyle_fuzz) {
    static const char *kui_src =
        "box id=\"root\" class=\"menu dark\" direction=\"row\" padding=8 {\n"
        "  text \"Hello\" id=\"t\" loc=\"menu.title\"\n"
        "  button id=\"b\" on-click=\"game.start\" width=\"50%\" { text \"Go\" }\n"
        "  slider id=\"s\" min=0 max=10 step=1 value=3\n"
        "  list id=\"l\" { text \"a\"; text \"b\" }\n"
        "  scroll height=100 { box height=400 }\n"
        "  edit id=\"e\" text=\"abc\"\n"
        "}\n";
    static const char *style_src =
        "style \"box.menu text\" color=\"#fff\"\n"
        "style \"button:hover\" { background \"#123456\"; transition \"background\" 0.2 \"ease-in\" }\n"
        "style \"#root text\" { padding 1 2 3 4; font-size 18; margin \"4px 50%\" }\n";
    char buf[1024];
    uint64_t rng = 0x1234567ull;
    kly_log_set_stderr(false);
    for (uint32_t iter = 0; iter < 400; iter++) {
        Fixture f = fx_make();
        const char *src = iter % 2 ? style_src : kui_src;
        size_t n = strlen(src);
        memcpy(buf, src, n + 1);
        uint32_t edits = 1 + rk_rand(&rng) % 4;
        for (uint32_t e = 0; e < edits; e++) {
            size_t at = rk_rand(&rng) % n;
            static const char pool[] = "{}\"=;#.:-0123456789 \n\\%";
            buf[at] = rk_rand(&rng) % 3 ? pool[rk_rand(&rng) % (sizeof pool - 1)] : (char)(rk_rand(&rng) % 256);
            if (!buf[at]) buf[at] = ' ';
        }
        if (iter % 2) {
            kui(&f, kui_src);
            kly_gui_load_style(f.ui, kly_str(buf), "fuzz.kstyle");
        } else {
            kly_gui_load_kui(f.ui, KLY_ENTITY_NULL, kly_str(buf));
        }
        kly_gui_update(f.ui, 0.1f);
        ptr(&f, KLY_GUI_IN_POINTER_MOVE, 20, 20);
        kly_gui_update(f.ui, 0.1f);
        (void)kly_gui_draw(f.ui);
        drain(&f);
        fx_free(&f);
    }
    kly_log_set_stderr(true);
}

/* ---- bidi caret and selection ---- */

/* A shaper with bidi levels and no font: Hebrew letters are right-to-left
 * (level 1, or 1 in an RTL paragraph), everything else takes the
 * paragraph's direction (0 in LTR; 2, embedded LTR, in RTL except spaces).
 * Every glyph is 10 px wide. */
static uint32_t bidi_shape(void *user, uint32_t font, float size, KlyStr text, bool rtl, KlyGuiGlyph *out,
                           uint32_t cap) {
    (void)user, (void)font, (void)size;
    uint32_t n = 0;
    for (size_t i = 0; i < text.len;) {
        size_t start = i;
        unsigned char c = (unsigned char)text.ptr[i];
        uint32_t cp = c;
        if (c >= 0xC0) {
            cp = ((uint32_t)(c & 0x1F) << 6) | ((unsigned char)text.ptr[i + 1] & 0x3F);
            i += 2;
        } else {
            i += 1;
        }
        bool hebrew = cp >= 0x5D0 && cp <= 0x5EA;
        uint8_t level = hebrew ? 1 : rtl ? (cp == ' ' ? 1 : 2) : 0;
        if (n < cap) out[n] = (KlyGuiGlyph){ .glyph = cp, .cluster = (uint32_t)start, .advance = 10, .level = level };
        n++;
    }
    return n;
}

typedef struct BidiFx {
    Fixture f;
    KlyEntity e;
    float left; /* x of the line start (the edit's content box) */
} BidiFx;

static BidiFx bidi_make(const char *text, bool rtl) {
    static KlyGuiFontBackend fonts;
    fonts = *kly_gui_builtin_font();
    fonts.shape = bidi_shape;
    BidiFx b;
    b.f.ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    b.f.ui = kly_gui_create(&(KlyGuiDesc){ .ecs = b.f.ecs, .fonts = &fonts });
    kly_gui_set_viewport(b.f.ui, 800, 600, (KlyGuiInsets){ 0 });
    KlyEntity r = kui(&b.f, "box align-items=\"start\" { edit id=\"e\" }");
    b.e = by_id(&b.f, r, "e");
    kly_gui_set_text(b.f.ui, b.e, text);
    kly_gui_set_rtl(b.f.ui, b.e, rtl);
    kly_gui_update(b.f.ui, 0);
    kly_gui_focus(b.f.ui, b.e);
    b.left = kly_gui_rect(b.f.ui, b.e).x;
    return b;
}

static uint32_t cursor_of(BidiFx *b) { return kly_get(b->f.ecs, b->e, KlyGuiEdit)->cursor; }

/* "ab" + Hebrew alef bet gimel + "cd" in a left-to-right paragraph shows as
 * a b GIMEL BET ALEF c d. Each visual boundary belongs to one logical
 * position; at the run edges the caret sits by the left-to-right run. */
KLY_TEST(kgui_edit_bidi_caret_ltr_paragraph) {
    BidiFx b = bidi_make("ab\xd7\x90\xd7\x91\xd7\x92" "cd", false);
    /* byte offsets 0 1 2 4 6 8 9 10 -> boundary x */
    static const uint32_t bytes[8] = { 0, 1, 2, 4, 6, 8, 9, 10 };
    static const float xs[8] = { 0, 10, 20, 40, 30, 50, 60, 70 };
    for (int i = 0; i < 8; ++i) KLY_EXPECT_NEAR(kly_gui_edit_caret_x(b.f.ui, b.e, bytes[i]) - b.left, xs[i], 1e-4);
    /* Right arrow walks the boundaries left to right: through the Hebrew
     * run it goes backwards in the text. */
    key(&b.f, KLY_GUI_KEY_HOME, 0);
    static const uint32_t right[8] = { 0, 1, 2, 6, 4, 8, 9, 10 };
    for (int i = 0; i < 8; ++i) {
        KLY_EXPECT_EQ_INT(cursor_of(&b), right[i]);
        key(&b.f, KLY_GUI_KEY_RIGHT, 0);
    }
    KLY_EXPECT_EQ_INT(cursor_of(&b), 10); /* stays at the right end */
    for (int i = 7; i >= 0; --i) {
        KLY_EXPECT_EQ_INT(cursor_of(&b), right[i]);
        key(&b.f, KLY_GUI_KEY_LEFT, 0);
    }
    /* A click lands on the nearest boundary. */
    ptr(&b.f, KLY_GUI_IN_POINTER_DOWN, b.left + 33, 5);
    ptr(&b.f, KLY_GUI_IN_POINTER_UP, b.left + 33, 5);
    KLY_EXPECT_EQ_INT(cursor_of(&b), 6);
    ptr(&b.f, KLY_GUI_IN_POINTER_DOWN, b.left + 44, 5);
    ptr(&b.f, KLY_GUI_IN_POINTER_UP, b.left + 44, 5);
    KLY_EXPECT_EQ_INT(cursor_of(&b), 4);
    fx_free(&b.f);
}

static uint32_t selection_quads(const KlyGuiDrawList *dl, float left, float *spans, uint32_t cap) {
    uint32_t n = 0;
    kly_vec_foreach(const KlyGuiQuad, q, &dl->quads) {
        if ((q->flags & KLY_GUI_QUAD_SOLID) && q->color == 0x4C8DFF60u && n < cap) {
            spans[2 * n] = q->x0 - left;
            spans[2 * n + 1] = q->x1 - left;
            n++;
        }
    }
    return n;
}

KLY_TEST(kgui_edit_bidi_selection) {
    BidiFx b = bidi_make("ab\xd7\x90\xd7\x91\xd7\x92" "cd", false);
    uint32_t s0, s1;
    KLY_EXPECT(!kly_gui_edit_selection(b.f.ui, b.e, &s0, &s1));
    /* Shift+Right from the start: a logical range growing to the right. */
    key(&b.f, KLY_GUI_KEY_HOME, 0);
    key(&b.f, KLY_GUI_KEY_RIGHT, KLY_GUI_MOD_SHIFT);
    key(&b.f, KLY_GUI_KEY_RIGHT, KLY_GUI_MOD_SHIFT);
    KLY_EXPECT(kly_gui_edit_selection(b.f.ui, b.e, &s0, &s1));
    KLY_EXPECT(s0 == 0 && s1 == 2);
    /* "b" plus alef (logical [1, 4)) shows as two separate spans. */
    kly_gui_edit_select(b.f.ui, b.e, 1, 4);
    KLY_EXPECT(kly_gui_edit_selection(b.f.ui, b.e, &s0, &s1));
    KLY_EXPECT(s0 == 1 && s1 == 4);
    float sp[8];
    uint32_t n = selection_quads(kly_gui_draw(b.f.ui), b.left, sp, 4);
    KLY_EXPECT_EQ_INT(n, 2);
    KLY_EXPECT(n == 2 && fabsf(sp[0] - 10) < 1e-4f && fabsf(sp[1] - 20) < 1e-4f);
    KLY_EXPECT(n == 2 && fabsf(sp[2] - 40) < 1e-4f && fabsf(sp[3] - 50) < 1e-4f);
    /* The whole Hebrew run is one span. */
    kly_gui_edit_select(b.f.ui, b.e, 2, 8);
    n = selection_quads(kly_gui_draw(b.f.ui), b.left, sp, 4);
    KLY_EXPECT(n == 1 && fabsf(sp[0] - 20) < 1e-4f && fabsf(sp[1] - 50) < 1e-4f);
    /* Left without Shift collapses to the selection's left side: byte 2. */
    key(&b.f, KLY_GUI_KEY_LEFT, 0);
    KLY_EXPECT(!kly_gui_edit_selection(b.f.ui, b.e, NULL, NULL));
    KLY_EXPECT_EQ_INT(cursor_of(&b), 2);
    /* Typing replaces a selection; Backspace deletes one. */
    kly_gui_edit_select(b.f.ui, b.e, 2, 8);
    text_in(&b.f, KLY_GUI_IN_TEXT, "X");
    KLY_EXPECT_STR(kly_gui_text(b.f.ui, b.e), "abXcd");
    KLY_EXPECT_EQ_INT(cursor_of(&b), 3);
    kly_gui_edit_select(b.f.ui, b.e, 4, 1);
    key(&b.f, KLY_GUI_KEY_BACKSPACE, 0);
    KLY_EXPECT_STR(kly_gui_text(b.f.ui, b.e), "ad");
    KLY_EXPECT_EQ_INT(cursor_of(&b), 1);
    /* Dragging selects from where the press landed. */
    kly_gui_set_text(b.f.ui, b.e, "abcdef");
    kly_gui_update(b.f.ui, 0);
    ptr(&b.f, KLY_GUI_IN_POINTER_DOWN, b.left + 11, 5);
    ptr(&b.f, KLY_GUI_IN_POINTER_MOVE, b.left + 39, 5);
    ptr(&b.f, KLY_GUI_IN_POINTER_UP, b.left + 39, 5);
    KLY_EXPECT(kly_gui_edit_selection(b.f.ui, b.e, &s0, &s1));
    KLY_EXPECT(s0 == 1 && s1 == 4);
    /* Moving the cursor from outside kgui drops the selection. */
    kly_get_mut(b.f.ecs, b.e, KlyGuiEdit)->cursor = 0;
    KLY_EXPECT(!kly_gui_edit_selection(b.f.ui, b.e, NULL, NULL));
    fx_free(&b.f);
}

/* Right-to-left paragraph ending in embedded Latin: alef bet "cd" shows as
 * c d BET ALEF, right-aligned. */
KLY_TEST(kgui_edit_bidi_caret_rtl_paragraph) {
    BidiFx b = bidi_make("\xd7\x90\xd7\x91" "cd", true);
    float line = kly_gui_rect(b.f.ui, b.e).x + kly_gui_rect(b.f.ui, b.e).w - 40; /* start aligns right */
    static const uint32_t bytes[5] = { 0, 2, 4, 5, 6 };
    static const float xs[5] = { 40, 30, 20, 10, 0 };
    for (int i = 0; i < 5; ++i) KLY_EXPECT_NEAR(kly_gui_edit_caret_x(b.f.ui, b.e, bytes[i]) - line, xs[i], 1e-4);
    key(&b.f, KLY_GUI_KEY_HOME, 0);
    key(&b.f, KLY_GUI_KEY_RIGHT, 0); /* already at the right end */
    KLY_EXPECT_EQ_INT(cursor_of(&b), 0);
    for (int i = 1; i < 5; ++i) {
        key(&b.f, KLY_GUI_KEY_LEFT, 0);
        KLY_EXPECT_EQ_INT(cursor_of(&b), bytes[i]);
    }
    fx_free(&b.f);
}

static bool fake_image(void *user, const char *path, uint32_t *texture, float *w, float *h) {
    (*(int *)user)++;
    if (strcmp(path, "ui/logo.png") != 0) return false;
    *texture = 42;
    *w = 64;
    *h = 32;
    return true;
}

/* image="path" goes through the host's resolver: its texture and natural
 * size lay the image out; an unknown path stays empty. */
KLY_TEST(kgui_image_path_resolver) {
    Fixture f = fx_make();
    int calls = 0;
    kly_gui_set_image_resolver(f.ui, fake_image, &calls);
    KlyEntity r = kui(&f, "box align-items=\"start\" {\n image id=\"logo\" image=\"ui/logo.png\"\n"
                          " image id=\"gone\" image=\"ui/none.png\" }");
    KLY_REQUIRE(r);
    kly_gui_update(f.ui, 0);
    KLY_EXPECT_EQ_INT(calls, 2);
    KlyGuiRect lr = kly_gui_rect(f.ui, by_id(&f, r, "logo"));
    KLY_EXPECT_NEAR(lr.w, 64, 1e-4);
    KLY_EXPECT_NEAR(lr.h, 32, 1e-4);
    KlyGuiRect gr = kly_gui_rect(f.ui, by_id(&f, r, "gone"));
    KLY_EXPECT_NEAR(gr.w, 0, 1e-4);
    fx_free(&f);
}
