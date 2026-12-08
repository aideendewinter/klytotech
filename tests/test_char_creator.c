/* The embeddable character creator on headless kgui: the screen generated
 * from the metadata (layout, labels), gamepad navigation, gating of
 * anatomy and nudity controls, randomize independence, undo / redo,
 * presets, restyling, and the preview it drives (character, pose clip,
 * camera) through a plain ECS and the animation system. */
#include "kly_test.h"
#include "character_gallery.h"
#include "kly/anim.h"
#include "kly/char_creator.h"
#include "kly/fs.h"
#include "kly/kgui.h"

#include <math.h>
#include <stdio.h>

typedef struct Fx {
    KlyEcs *ecs;
    KlyGuiCtx *gui;
    KlyCharCreator *cc;
} Fx;

static Fx fx_open(const KlyCharGates *g, const KlyCharacter *initial, const char *presets) {
    Fx f = { 0 };
    f.ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    f.gui = kly_gui_create(&(KlyGuiDesc){ .ecs = f.ecs });
    kly_gui_set_viewport(f.gui, 1600, 900, (KlyGuiInsets){ 0 });
    f.cc = kly_char_creator_open(&(KlyCharCreatorDesc){ .gui = f.gui, .gates = g ? *g : kly_char_gates_default(),
                                                        .initial = initial, .preset_dir = presets, .seed = 7 });
    kly_gui_update(f.gui, 0);
    return f;
}

static void fx_close(Fx *f) {
    kly_char_creator_close(f->cc);
    kly_gui_destroy(f->gui);
    kly_ecs_destroy(f->ecs);
}

/* Feeds every pending kgui event to the creator; returns how many it took. */
static uint32_t pump(Fx *f) {
    uint32_t n = 0;
    KlyGuiEvent ev;
    while (kly_gui_poll(f->gui, &ev)) n += kly_char_creator_event(f->cc, &ev);
    kly_char_creator_update(f->cc, 1.0f / 60);
    kly_gui_update(f->gui, 1.0f / 60);
    return n;
}

static KlyEntity node(Fx *f, const char *id) { return kly_char_creator_node(f->cc, id); }

static bool visible(Fx *f, KlyEntity e) {
    for (KlyEntity n = e; n; n = kly_gui_parent(f->gui, n))
        if (kly_gui_flags(f->gui, n) & KLY_GUI_HIDDEN) return false;
    return e != 0;
}

static void click(Fx *f, KlyEntity e) {
    kly_gui_focus(f->gui, e); /* scrolls it into view */
    kly_gui_update(f->gui, 0);
    KlyGuiRect r = kly_gui_rect(f->gui, e);
    float x = r.x + r.w * 0.5f, y = r.y + r.h * 0.5f;
    kly_gui_input(f->gui, &(KlyGuiInput){ .type = KLY_GUI_IN_POINTER_DOWN, .x = x, .y = y });
    kly_gui_input(f->gui, &(KlyGuiInput){ .type = KLY_GUI_IN_POINTER_UP, .x = x, .y = y });
    pump(f);
}

static void pad(Fx *f, KlyGuiPad b) {
    kly_gui_input(f->gui, &(KlyGuiInput){ .type = KLY_GUI_IN_GAMEPAD, .button = b });
    pump(f);
}

static bool has_word(const char *text, const char *word) {
    char low[256];
    size_t n = strlen(text);
    if (n >= sizeof low) n = sizeof low - 1;
    for (size_t i = 0; i < n; ++i) low[i] = (char)((text[i] >= 'A' && text[i] <= 'Z') ? text[i] + 32 : text[i]);
    low[n] = 0;
    size_t w = strlen(word);
    for (const char *h = strstr(low, word); h; h = strstr(h + 1, word)) {
        bool start = h == low || !((h[-1] >= 'a' && h[-1] <= 'z'));
        bool end = !((h[w] >= 'a' && h[w] <= 'z'));
        if (start && end) return true;
    }
    return false;
}

typedef KlyVec(const char *) TextVec;

static void collect_texts(Fx *f, KlyEntity n, TextVec *out) {
    if (kly_gui_node_kind(f->gui, n) == KLY_GUI_TEXT && visible(f, n)) kly_vec_push(out, kly_gui_text(f->gui, n));
    for (uint32_t i = 0; i < kly_gui_child_count(f->gui, n); ++i) collect_texts(f, kly_gui_child(f->gui, n, i), out);
}

KLY_TEST(char_creator_layout_from_metadata) {
    Fx f = fx_open(NULL, NULL, NULL);
    KLY_REQUIRE(f.cc != NULL);
    KlyEntity root = kly_char_creator_root(f.cc);
    KlyGuiRect rr = kly_gui_rect(f.gui, root), panel = kly_gui_rect(f.gui, node(&f, "cc-panel"));
    KLY_EXPECT_NEAR(rr.w, 1600, 0.5);
    KLY_EXPECT_NEAR(rr.h, 900, 0.5);
    KLY_EXPECT(panel.w >= 500 && panel.w <= 700);
    KlyGuiRect pv = kly_gui_rect(f.gui, node(&f, "cc-preview"));
    KLY_EXPECT(pv.x >= panel.x + panel.w - 1 && pv.w > 400 && pv.h > 300); /* the preview area right of the panel */
    /* every tab's rows: label, slider spanning the row, both end labels, no overlaps */
    for (uint32_t t = 0; t < kly_char_creator_tab_count(); ++t) {
        if (!kly_char_creator_tab_visible(f.cc, t)) continue;
        kly_char_creator_select_tab(f.cc, t);
        kly_gui_update(f.gui, 0);
        float last_bottom = -1;
        /* in the page's order: sections per group, rows in metadata order */
        for (uint32_t k = 0; k < (uint32_t)KLY_CHAR_GROUP_COUNT * kly_char_param_count(); ++k) {
            uint32_t i = k % kly_char_param_count();
            const KlyCharParamInfo *in = kly_char_param_info(i);
            if ((uint32_t)in->group != k / kly_char_param_count()) continue;
            char id[96];
            snprintf(id, sizeof id, "cc-row-%s", in->id);
            KlyEntity row = node(&f, id);
            KLY_REQUIRE(row != 0);
            if (!visible(&f, row)) continue;
            KlyGuiRect r = kly_gui_rect(f.gui, row);
            KLY_EXPECT(r.x >= panel.x && r.x + r.w <= panel.x + panel.w + 0.5f);
            KLY_EXPECT(r.y >= last_bottom - 0.5f);
            last_bottom = r.y + r.h;
            snprintf(id, sizeof id, "cc-p-%s", in->id);
            KlyGuiRect s = kly_gui_rect(f.gui, node(&f, id));
            KLY_EXPECT(s.w > r.w * 0.8f && s.h >= 20);
        }
    }
    /* the labels say geometry; only presentation's ends read as gendered */
    kly_char_creator_select_tab(f.cc, 0);
    kly_gui_update(f.gui, 0);
    TextVec texts = { 0 };
    for (uint32_t t = 0; t < kly_char_creator_tab_count(); ++t) {
        kly_char_creator_select_tab(f.cc, t);
        kly_gui_update(f.gui, 0);
        collect_texts(&f, root, &texts);
    }
    static const char *const banned[] = { "male", "female", "man", "woman", "boy", "girl", "gender", "sex", "pronoun", "voice", "he", "she" };
    uint32_t feminine = 0;
    kly_vec_foreach(const char *, tp, &texts) {
        for (size_t b = 0; b < KLY_ARRAY_COUNT(banned); ++b) KLY_EXPECT(!has_word(*tp, banned[b]));
        feminine += has_word(*tp, "feminine") || has_word(*tp, "masculine");
    }
    KLY_EXPECT_EQ_INT(feminine, 2); /* the presentation slider's two ends, nothing else */
    kly_vec_free(&texts);
    /* readable: every text at least 16 px */
    kly_char_creator_select_tab(f.cc, 1);
    kly_gui_update(f.gui, 0);
    KlyEntity lbl = kly_gui_child(f.gui, kly_gui_child(f.gui, node(&f, "cc-row-eye_size"), 0), 0);
    KLY_EXPECT(kly_gui_computed(f.gui, lbl)->font_size >= 16);
    KLY_EXPECT(kly_gui_computed(f.gui, kly_gui_child(f.gui, node(&f, "cc-row-eye_size"), 2))->font_size >= 16);
    fx_close(&f);
}

KLY_TEST(char_creator_gamepad_navigation) {
    Fx f = fx_open(NULL, NULL, NULL);
    /* nothing focused: the first control takes focus; down walks the rows */
    pad(&f, KLY_GUI_PAD_DOWN);
    KlyEntity first = kly_gui_focused(f.gui);
    KLY_EXPECT(first != 0);
    uint32_t sliders = 0, steps = 0;
    KlyEntity hip = node(&f, "cc-p-hip_width");
    while (kly_gui_focused(f.gui) != hip && steps++ < 80) {
        pad(&f, KLY_GUI_PAD_DOWN);
        sliders += kly_gui_node_kind(f.gui, kly_gui_focused(f.gui)) == KLY_GUI_SLIDER;
    }
    KLY_REQUIRE(kly_gui_focused(f.gui) == hip);
    KLY_EXPECT(sliders > 5);
    /* the focused row scrolled into view */
    KlyGuiRect sc = kly_gui_rect(f.gui, node(&f, "cc-scroll")), hr = kly_gui_rect(f.gui, hip);
    KLY_EXPECT(hr.y >= sc.y - 1 && hr.y + hr.h <= sc.y + sc.h + 1);
    /* left / right adjust it; that is one undo step */
    float before = kly_char_creator_character(f.cc)->shape.hip_width;
    pad(&f, KLY_GUI_PAD_RIGHT);
    pad(&f, KLY_GUI_PAD_RIGHT);
    float after = kly_char_creator_character(f.cc)->shape.hip_width;
    KLY_EXPECT(after > before);
    KLY_EXPECT_EQ_INT(kly_char_creator_character(f.cc)->shape.presentation, 0); /* nothing else moved */
    KLY_EXPECT(kly_char_creator_undo(f.cc));
    KLY_EXPECT(kly_char_creator_character(f.cc)->shape.hip_width == before);
    KLY_EXPECT(!kly_char_creator_can_undo(f.cc));
    KLY_EXPECT(kly_char_creator_redo(f.cc));
    KLY_EXPECT(kly_char_creator_character(f.cc)->shape.hip_width == after);
    /* accept on a tab switches pages; back cancels */
    kly_gui_focus(f.gui, node(&f, "cc-tab-3"));
    pad(&f, KLY_GUI_PAD_ACCEPT);
    KLY_EXPECT_EQ_INT(kly_char_creator_tab(f.cc), 3);
    KLY_EXPECT(visible(&f, node(&f, "cc-row-hair_style")) && !visible(&f, node(&f, "cc-row-hip_width")));
    /* a choice by gamepad: accept on an option */
    kly_gui_focus(f.gui, node(&f, "cc-c-hair_style-6"));
    pad(&f, KLY_GUI_PAD_ACCEPT);
    KLY_EXPECT_EQ_INT(kly_char_creator_character(f.cc)->hair.style, 6);
    kly_gui_update(f.gui, 0);
    KLY_EXPECT(kly_gui_state(f.gui, node(&f, "cc-c-hair_style-6")) & KLY_GUI_STATE_CHECKED);
    /* the checked option is marked by a thicker outline, not by colour alone */
    float w_on = kly_gui_computed(f.gui, node(&f, "cc-c-hair_style-6"))->border_width;
    float w_off = kly_gui_computed(f.gui, node(&f, "cc-c-hair_style-5"))->border_width;
    KLY_EXPECT(w_on >= w_off + 1);
    KLY_EXPECT_EQ_INT(kly_char_creator_state(f.cc), KLY_CHAR_CREATOR_EDITING);
    pad(&f, KLY_GUI_PAD_BACK);
    KLY_EXPECT_EQ_INT(kly_char_creator_state(f.cc), KLY_CHAR_CREATOR_CANCELLED);
    fx_close(&f);
}

KLY_TEST(char_creator_gating_visibility) {
    for (int mask = 0; mask < 8; ++mask) {
        KlyCharGates g = kly_char_gates_default();
        g.project_nudity = mask & 1;
        g.player_nudity = (mask >> 1) & 1;
        g.young_ages = true;
        bool may = g.project_nudity && g.player_nudity;
        KlyCharacter c;
        kly_char_init(&c);
        c.nudity = (mask >> 2) & 1;
        Fx f = fx_open(&g, &c, NULL);
        /* the character's own permission shows only where nudity can happen */
        kly_char_creator_select_tab(f.cc, 4);
        kly_gui_update(f.gui, 0);
        KLY_EXPECT(visible(&f, node(&f, "cc-row-nudity")) == may);
        /* chest form: adult bodies; genitals: nudity allowed for this character */
        bool genitals = may && c.nudity;
        KLY_EXPECT(kly_char_creator_tab_visible(f.cc, 6));
        kly_char_creator_select_tab(f.cc, 6);
        kly_gui_update(f.gui, 0);
        KLY_EXPECT(visible(&f, node(&f, "cc-row-chest_size")));
        KLY_EXPECT(visible(&f, node(&f, "cc-row-genitals")) == genitals);
        KLY_EXPECT(visible(&f, node(&f, "cc-row-genital_size")) == genitals);
        /* a younger age hides every anatomy control at once, and the tab */
        kly_char_creator_select_tab(f.cc, 0);
        kly_gui_update(f.gui, 0);
        KlyEntity age = node(&f, "cc-p-age");
        kly_gui_set_value(f.gui, age, 12);
        KlyGuiEvent ev = { .type = KLY_GUI_EV_CHANGED, .node = age, .value = 12 };
        KLY_EXPECT(kly_char_creator_event(f.cc, &ev));
        kly_gui_update(f.gui, 0);
        KLY_EXPECT(!kly_char_creator_tab_visible(f.cc, 6));
        KLY_EXPECT(!visible(&f, node(&f, "cc-tab-6")));
        KLY_EXPECT(!visible(&f, node(&f, "cc-row-chest_size")) && !visible(&f, node(&f, "cc-row-nudity")));
        const KlyCharacter *r = kly_char_creator_character(f.cc);
        KLY_EXPECT(r->anatomy.chest_size == 0 && r->anatomy.genitals == 0 && !r->nudity);
        kly_char_fini(&c);
        fx_close(&f);
    }
}

/* Randomize draws every value on its own: no value correlates with
 * presentation, gates hold, and the same seed gives the same character. */
KLY_TEST(char_creator_randomize_is_independent) {
    enum { N = 3000 };
    uint32_t np = kly_char_param_count();
    int32_t pres = kly_char_param_find("presentation");
    double *x = kly_alloc(sizeof(double) * N), *y = kly_alloc(sizeof(double) * N * (np + 8));
    KlyCharGates g = kly_char_gates_default(); /* no nudity */
    for (int i = 0; i < N; ++i) {
        KlyCharacter c;
        kly_char_init(&c);
        kly_char_randomize(&c, &g, 1000 + (uint64_t)i, KLY_CHAR_RANDOM_ALL);
        x[i] = c.shape.presentation;
        for (uint32_t p = 0; p < np; ++p) y[(size_t)i * (np + 8) + p] = kly_char_get(&c, p);
        y[(size_t)i * (np + 8) + np] = c.hair.style;
        y[(size_t)i * (np + 8) + np + 1] = c.hair.facial;
        bool skirt = false;
        for (uint32_t k = 0; k < c.garments.len; ++k) skirt = skirt || c.garments.data[k].kind == KLY_CHAR_GARMENT_SKIRT;
        y[(size_t)i * (np + 8) + np + 2] = skirt;
        y[(size_t)i * (np + 8) + np + 3] = c.anatomy.chest_size > 0;
        KLY_EXPECT(c.anatomy.genitals == 0 && c.shape.age >= KLY_CHAR_ADULT_AGE);
        kly_char_fini(&c);
    }
    double worst = 0;
    for (uint32_t p = 0; p < np + 4; ++p) {
        if ((int32_t)p == pres) continue;
        double mx = 0, my = 0;
        for (int i = 0; i < N; ++i) mx += x[i], my += y[(size_t)i * (np + 8) + p];
        mx /= N, my /= N;
        double sxy = 0, sxx = 0, syy = 0;
        for (int i = 0; i < N; ++i) {
            double dx = x[i] - mx, dy = y[(size_t)i * (np + 8) + p] - my;
            sxy += dx * dy, sxx += dx * dx, syy += dy * dy;
        }
        double r = syy > 0 ? sxy / sqrt(sxx * syy) : 0;
        if (fabs(r) > worst) worst = fabs(r);
        KLY_EXPECT(fabs(r) < 0.08);
    }
    fprintf(stderr, "    note: largest |correlation| with presentation over %d characters: %.3f\n", N, worst);
    /* presentation covers the whole axis */
    double lo = 1, hi = -1;
    for (int i = 0; i < N; ++i) lo = fmin(lo, x[i]), hi = fmax(hi, x[i]);
    KLY_EXPECT(lo < -0.95 && hi > 0.95);
    /* each value has its own stream: drawing only the body group keeps the rest */
    KlyCharacter a, b;
    kly_char_init(&a);
    kly_char_init(&b);
    kly_char_randomize(&a, &g, 42, KLY_CHAR_RANDOM_ALL);
    kly_char_copy(&b, &a);
    kly_char_randomize(&b, &g, 43, 1u << KLY_CHAR_GROUP_BODY);
    KLY_EXPECT(a.hair.style == b.hair.style && a.skin.tone == b.skin.tone && a.shape.nose_width == b.shape.nose_width);
    kly_char_randomize(&b, &g, 42, KLY_CHAR_RANDOM_ALL);
    KLY_EXPECT(kly_char_equal(&a, &b));
    /* with nudity allowed, detail is drawn only where the character allows it */
    KlyCharGates open = g;
    open.project_nudity = open.player_nudity = true;
    a.nudity = false;
    kly_char_randomize(&a, &open, 5, KLY_CHAR_RANDOM_ALL);
    KLY_EXPECT(a.anatomy.genitals == 0 && !a.nudity);
    kly_char_fini(&a);
    kly_char_fini(&b);
    kly_free(x);
    kly_free(y);
    /* the button does it too, and is one undo step */
    Fx f = fx_open(NULL, NULL, NULL);
    KlyCharacter before;
    kly_char_init(&before);
    kly_char_copy(&before, kly_char_creator_character(f.cc));
    click(&f, node(&f, "cc-random"));
    KLY_EXPECT(!kly_char_equal(&before, kly_char_creator_character(f.cc)));
    click(&f, node(&f, "cc-undo"));
    KLY_EXPECT(kly_char_equal(&before, kly_char_creator_character(f.cc)));
    kly_char_fini(&before);
    fx_close(&f);
}

KLY_TEST(char_creator_presets_and_sliders) {
    char dir[512];
    snprintf(dir, sizeof dir, "%s/cc_presets", kly_test_tmpdir());
    kly_fs_remove_tree(dir);
    KlyCharacter c;
    gallery_character(0, &c);
    Fx f = fx_open(NULL, &c, dir);
    KLY_EXPECT_EQ_INT(kly_char_creator_preset_count(f.cc), 0);
    KLY_EXPECT(kly_char_creator_save_preset(f.cc, "Wanderer 1"));
    KLY_EXPECT(!kly_char_creator_save_preset(f.cc, "../escape"));
    KLY_EXPECT_EQ_INT(kly_char_creator_preset_count(f.cc), 1);
    kly_gui_update(f.gui, 0);
    KLY_EXPECT(visible(&f, node(&f, "cc-preset-0")));
    /* a slider by pointer: down, drag, up = one undo step */
    KlyEntity s = node(&f, "cc-p-presentation");
    KlyGuiRect r = kly_gui_rect(f.gui, s);
    kly_gui_input(f.gui, &(KlyGuiInput){ .type = KLY_GUI_IN_POINTER_DOWN, .x = r.x + r.w * 0.5f, .y = r.y + r.h * 0.5f });
    kly_gui_input(f.gui, &(KlyGuiInput){ .type = KLY_GUI_IN_POINTER_MOVE, .x = r.x + r.w * 0.7f, .y = r.y + r.h * 0.5f });
    kly_gui_input(f.gui, &(KlyGuiInput){ .type = KLY_GUI_IN_POINTER_MOVE, .x = r.x + r.w * 0.9f, .y = r.y + r.h * 0.5f });
    kly_gui_input(f.gui, &(KlyGuiInput){ .type = KLY_GUI_IN_POINTER_UP, .x = r.x + r.w * 0.9f, .y = r.y + r.h * 0.5f });
    pump(&f);
    KLY_EXPECT_NEAR(kly_char_creator_character(f.cc)->shape.presentation, 0.8, 0.02);
    /* the value text follows */
    KLY_EXPECT_STR(kly_gui_text(f.gui, node(&f, "cc-v-presentation")), "+80");
    KLY_EXPECT(kly_char_creator_undo(f.cc));
    KLY_EXPECT(!kly_char_creator_can_undo(f.cc));
    /* the preset restores the saved look */
    click(&f, node(&f, "cc-random"));
    KLY_EXPECT(!kly_char_equal(&c, kly_char_creator_character(f.cc)));
    click(&f, node(&f, "cc-preset-0"));
    KLY_EXPECT(kly_char_equal(&c, kly_char_creator_character(f.cc)));
    /* skin tone swatches walk the tone scale; undertone keeps the tone */
    kly_char_creator_select_tab(f.cc, 2);
    kly_gui_update(f.gui, 0);
    click(&f, node(&f, "cc-tone-13"));
    KLY_EXPECT_NEAR(kly_char_creator_character(f.cc)->skin.tone, 1.0, 1e-6);
    click(&f, node(&f, "cc-c-undertone-3"));
    KLY_EXPECT_EQ_INT(kly_char_creator_character(f.cc)->skin.undertone, KLY_CHAR_UNDERTONE_OLIVE);
    KLY_EXPECT_NEAR(kly_char_creator_character(f.cc)->skin.tone, 1.0, 1e-6);
    kly_gui_update(f.gui, 0);
    KLY_EXPECT(kly_gui_state(f.gui, node(&f, "cc-tone-13")) & KLY_GUI_STATE_CHECKED);
    /* garments: toggle on, pick a colour */
    kly_char_creator_select_tab(f.cc, 4);
    kly_gui_update(f.gui, 0);
    KLY_EXPECT(visible(&f, node(&f, "cc-gc-pants-0"))); /* worn: its colours show */
    KLY_EXPECT(!visible(&f, node(&f, "cc-gc-coat-0")));
    click(&f, node(&f, "cc-g-coat"));
    KLY_EXPECT(visible(&f, node(&f, "cc-gc-coat-0")));
    click(&f, node(&f, "cc-gc-coat-3"));
    bool coat = false;
    const KlyCharacter *cur = kly_char_creator_character(f.cc);
    for (uint32_t i = 0; i < cur->garments.len; ++i) coat = coat || cur->garments.data[i].kind == KLY_CHAR_GARMENT_COAT;
    KLY_EXPECT(coat);
    click(&f, node(&f, "cc-done"));
    KLY_EXPECT_EQ_INT(kly_char_creator_state(f.cc), KLY_CHAR_CREATOR_ACCEPTED);
    kly_char_fini(&c);
    fx_close(&f);
}

/* Presets from several directories (game-provided, project, the
 * player's), each listed under its label; saving goes to the writable one. */
KLY_TEST(char_creator_preset_directories) {
    char game[512], proj[512], user[512], p[700];
    snprintf(game, sizeof game, "%s/cc_game", kly_test_tmpdir());
    snprintf(proj, sizeof proj, "%s/cc_project", kly_test_tmpdir());
    snprintf(user, sizeof user, "%s/cc_user", kly_test_tmpdir());
    kly_fs_remove_tree(game);
    kly_fs_remove_tree(proj);
    kly_fs_remove_tree(user);
    kly_fs_mkdirs(game);
    kly_fs_mkdirs(proj);
    KlyCharacter a, b;
    gallery_character(1, &a);
    gallery_character(2, &b);
    snprintf(p, sizeof p, "%s/Ranger.kchar", game);
    KLY_REQUIRE(kly_char_save(&a, p));
    snprintf(p, sizeof p, "%s/Archivist.kchar", game);
    KLY_REQUIRE(kly_char_save(&b, p));
    snprintf(p, sizeof p, "%s/Townsfolk.kchar", proj);
    KLY_REQUIRE(kly_char_save(&a, p));
    const KlyCharPresetDir dirs[3] = { { game, "Game", false }, { proj, "Project", false }, { user, "Yours", true } };
    Fx f = { 0 };
    f.ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    f.gui = kly_gui_create(&(KlyGuiDesc){ .ecs = f.ecs });
    kly_gui_set_viewport(f.gui, 1600, 900, (KlyGuiInsets){ 0 });
    f.cc = kly_char_creator_open(&(KlyCharCreatorDesc){ .gui = f.gui, .gates = kly_char_gates_default(), .preset_dirs = dirs,
                                                        .preset_dir_count = 3, .seed = 7 });
    kly_gui_update(f.gui, 0);
    KLY_REQUIRE(kly_char_creator_preset_count(f.cc) == 3);
    KLY_EXPECT_STR(kly_char_creator_preset_name(f.cc, 0), "Archivist");
    KLY_EXPECT_STR(kly_char_creator_preset_label(f.cc, 0), "Game");
    KLY_EXPECT_STR(kly_char_creator_preset_name(f.cc, 1), "Ranger");
    KLY_EXPECT_STR(kly_char_creator_preset_label(f.cc, 2), "Project");
    KLY_EXPECT_STR(kly_gui_text(f.gui, node(&f, "cc-preset-dir-0")), "Game");
    KLY_EXPECT_STR(kly_gui_text(f.gui, node(&f, "cc-preset-dir-1")), "Project");
    KLY_EXPECT(!node(&f, "cc-preset-dir-2")); /* nothing saved yet */
    click(&f, node(&f, "cc-preset-1"));
    KLY_EXPECT(kly_char_equal(&a, kly_char_creator_character(f.cc)));
    /* saving: into the player's directory, listed under its label */
    KLY_EXPECT(kly_char_creator_save_preset(f.cc, "Mine"));
    KLY_REQUIRE(kly_char_creator_preset_count(f.cc) == 4);
    KLY_EXPECT_STR(kly_char_creator_preset_name(f.cc, 3), "Mine");
    KLY_EXPECT_STR(kly_char_creator_preset_label(f.cc, 3), "Yours");
    snprintf(p, sizeof p, "%s/Mine.kchar", user);
    KLY_EXPECT(kly_fs_exists(p));
    snprintf(p, sizeof p, "%s/Mine.kchar", game);
    KLY_EXPECT(!kly_fs_exists(p));
    kly_gui_update(f.gui, 0);
    KLY_EXPECT_STR(kly_gui_text(f.gui, node(&f, "cc-preset-dir-2")), "Yours");
    fx_close(&f);
    /* read-only directories alone: no save controls */
    f.ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    f.gui = kly_gui_create(&(KlyGuiDesc){ .ecs = f.ecs });
    f.cc = kly_char_creator_open(&(KlyCharCreatorDesc){ .gui = f.gui, .gates = kly_char_gates_default(), .preset_dirs = dirs,
                                                        .preset_dir_count = 2 });
    KLY_EXPECT(!node(&f, "cc-preset-save") && !kly_char_creator_save_preset(f.cc, "Nope"));
    KLY_EXPECT_EQ_INT(kly_char_creator_preset_count(f.cc), 3);
    fx_close(&f);
    kly_char_fini(&a);
    kly_char_fini(&b);
}

KLY_TEST(char_creator_restyle) {
    Fx f = { 0 };
    f.ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    f.gui = kly_gui_create(&(KlyGuiDesc){ .ecs = f.ecs });
    kly_gui_set_viewport(f.gui, 1280, 720, (KlyGuiInsets){ 0 });
    f.cc = kly_char_creator_open(&(KlyCharCreatorDesc){
        .gui = f.gui, .gates = kly_char_gates_default(),
        .style = "style \"#cc-panel\" { width 420; background \"#203040\" }\nstyle \".cc-label\" { font-size 22 }" });
    kly_gui_update(f.gui, 0);
    KLY_EXPECT_NEAR(kly_gui_rect(f.gui, node(&f, "cc-panel")).w, 420, 0.5);
    KLY_EXPECT_EQ_U64(kly_gui_computed(f.gui, node(&f, "cc-panel"))->background, 0x203040FFu);
    KlyEntity lbl = kly_gui_child(f.gui, kly_gui_child(f.gui, node(&f, "cc-row-height"), 0), 0);
    KLY_EXPECT_NEAR(kly_gui_computed(f.gui, lbl)->font_size, 22, 0);
    fx_close(&f);
}

/* The preview: the creator writes the character (with live shape morphs)
 * into the preview entity, plays the pose clip and aims the camera. */
KLY_TEST(char_creator_drives_the_preview) {
    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    kly_char_register(ecs);
    KlyAnimLibrary *lib = kly_anim_library_create();
    KlyAnim *anim = kly_anim_create(&(KlyAnimDesc){ .ecs = ecs, .library = lib });
    KlyEntity man = kly_entity_new(ecs), cam = kly_entity_new(ecs);
    kly_set(ecs, man, KlyTransform, { { 0, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } });
    kly_set(ecs, cam, KlyTransform, { { 0, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } });
    KlyEcs *uecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    KlyGuiCtx *gui = kly_gui_create(&(KlyGuiDesc){ .ecs = uecs });
    kly_gui_set_viewport(gui, 1600, 900, (KlyGuiInsets){ 0 });
    KlyCharCreator *cc = kly_char_creator_open(&(KlyCharCreatorDesc){ .gui = gui, .gates = kly_char_gates_default(),
                                                                       .preview_ecs = ecs, .preview_entity = man,
                                                                       .camera_entity = cam, .anim = anim });
    kly_gui_update(gui, 0);
    kly_char_creator_update(cc, 0);
    const KlyCharacter *pc = kly_get(ecs, man, KlyCharacter);
    KLY_REQUIRE(pc != NULL);
    KLY_EXPECT(pc->live_morphs && !kly_char_creator_character(cc)->live_morphs);
    const KlyAnimPlayer *pl = kly_get(ecs, man, KlyAnimPlayer);
    KLY_REQUIRE(pl != NULL);
    KLY_EXPECT_EQ_U64(pl->clip, kly_char_pose_clip_id(KLY_CHAR_POSE_IDLE));
    KLY_EXPECT(kly_anim_library_clip(lib, pl->clip) != NULL);
    /* the camera looks at the character from the front (it faces -Z),
     * turned so it shows right of the panel */
    const KlyTransform *ct = kly_get(ecs, cam, KlyTransform);
    KLY_EXPECT(ct->pos.z < -1.5f && ct->pos.y > 0.5f);
    /* the character's middle projects into the preview area */
    KlyVec3 mid = kly_v3(0, 0.52f * kly_char_creator_character(cc)->shape.height, 0);
    KlyVec3 v = kly_quat_rotate(kly_quat_conj(ct->rot), kly_v3_sub(mid, ct->pos)); /* view space, -Z ahead */
    KLY_REQUIRE(v.z < 0);
    float t = tanf(35.0f * 3.14159265f / 180.0f), aspect = 1600.0f / 900.0f;
    float sx = (0.5f + 0.5f * (v.x / -v.z) / (t * aspect)) * 1600.0f, sy = (0.5f - 0.5f * (v.y / -v.z) / t) * 900.0f;
    KlyGuiRect area = kly_gui_rect(gui, kly_char_creator_node(cc, "cc-preview"));
    KLY_EXPECT(sx > area.x + area.w * 0.3f && sx < area.x + area.w * 0.7f);
    KLY_EXPECT(sy > area.y + area.h * 0.3f && sy < area.y + area.h * 0.7f);
    /* the mouse wheel over the preview zooms in (away from the user) and out */
    float d0 = kly_v3_len(kly_v3_sub(ct->pos, mid));
    KlyGuiEvent ev;
    kly_gui_input(gui, &(KlyGuiInput){ .type = KLY_GUI_IN_WHEEL, .x = area.x + area.w * 0.5f, .y = area.y + area.h * 0.5f,
                                       .wheel_y = 3 });
    uint32_t took = 0;
    while (kly_gui_poll(gui, &ev)) took += ev.type == KLY_GUI_EV_WHEEL && kly_char_creator_event(cc, &ev);
    kly_char_creator_update(cc, 0);
    float d1 = kly_v3_len(kly_v3_sub(kly_get(ecs, cam, KlyTransform)->pos, mid));
    KLY_EXPECT_EQ_INT(took, 1);
    KLY_EXPECT(d1 < d0 * 0.8f);
    kly_gui_input(gui, &(KlyGuiInput){ .type = KLY_GUI_IN_WHEEL, .x = area.x + area.w * 0.5f, .y = area.y + area.h * 0.5f,
                                       .wheel_y = -3 });
    while (kly_gui_poll(gui, &ev)) kly_char_creator_event(cc, &ev);
    kly_char_creator_update(cc, 0);
    KLY_EXPECT(kly_v3_len(kly_v3_sub(kly_get(ecs, cam, KlyTransform)->pos, mid)) > d1);
    /* the wheel over the panel still scrolls it, never zooms */
    KlyGuiRect panel = kly_gui_rect(gui, kly_char_creator_node(cc, "cc-panel"));
    kly_gui_input(gui, &(KlyGuiInput){ .type = KLY_GUI_IN_WHEEL, .x = panel.x + 20, .y = panel.y + panel.h * 0.5f, .wheel_y = 3 });
    took = 0;
    while (kly_gui_poll(gui, &ev)) took += ev.type == KLY_GUI_EV_WHEEL;
    KLY_EXPECT_EQ_INT(took, 0);
    kly_char_creator_orbit(cc, 0, 0, 1.0f); /* back to the whole body */
    /* orbiting moves the eye around it, to its left (-X) */
    kly_char_creator_orbit(cc, 1.5707963f, 0, 0);
    kly_char_creator_update(cc, 0);
    KLY_EXPECT(kly_get(ecs, cam, KlyTransform)->pos.x < -1.5f);
    /* a parameter change reaches the preview entity in the same frame */
    KlyCharacter c;
    kly_char_init(&c);
    kly_char_copy(&c, kly_char_creator_character(cc));
    c.shape.fat = 0.8f;
    kly_char_creator_set_character(cc, &c);
    kly_char_creator_update(cc, 0);
    KLY_EXPECT_NEAR(kly_get(ecs, man, KlyCharacter)->shape.fat, 0.8, 1e-6);
    kly_char_creator_set_pose(cc, KLY_CHAR_POSE_WAVE);
    kly_char_creator_update(cc, 0);
    KLY_EXPECT_EQ_U64(kly_get(ecs, man, KlyAnimPlayer)->clip, kly_char_pose_clip_id(KLY_CHAR_POSE_WAVE));
    kly_char_fini(&c);
    kly_char_creator_close(cc);
    KLY_EXPECT(kly_anim_library_clip(lib, kly_char_pose_clip_id(KLY_CHAR_POSE_WAVE)) == NULL);
    kly_gui_destroy(gui);
    kly_ecs_destroy(uecs);
    kly_anim_destroy(anim);
    kly_ecs_destroy(ecs);
    kly_anim_library_destroy(lib);
}

/* ---- parts and wear ---- */

static void cc_put(const char *dir, const char *sub, const char *name, const KlyStrBuf *sb) {
    char path[700];
    snprintf(path, sizeof path, "%s/%s", dir, sub);
    kly_fs_mkdirs(path);
    snprintf(path, sizeof path, "%s/%s/%s", dir, sub, name);
    KLY_CHECK(kly_fs_write(path, sb->data, sb->len));
}

/* Horns (two parameters, their own colour), a tail that lists the horns,
 * and boots. */
static KlyCharLibrary *cc_library(const char *dir) {
    kly_fs_remove_tree(dir);
    KlyStrBuf sb = { 0 };
    KlyCharPartDesc horns = { .id = "horns", .label = "Horns", .kind = KLY_CHAR_PART_ADDON, .material = 1, .param_count = 2 };
    horns.params[0] = (KlyCharPartParam){ "length", 0, 1, 0.4f };
    horns.params[1] = (KlyCharPartParam){ "curl", -1, 1, 0 };
    kly_char_part_write_head(&horns, &sb);
    cc_put(dir, "parts", "horns.kpb", &sb);
    kly_sb_clear(&sb);
    KlyCharPartDesc tail = { .id = "tail", .label = "Tail", .param_count = 1, .conflict_count = 1 };
    tail.params[0] = (KlyCharPartParam){ "length", 0.2f, 1.5f, 1.0f };
    snprintf(tail.conflicts[0], sizeof tail.conflicts[0], "horns");
    kly_char_part_write_head(&tail, &sb);
    cc_put(dir, "parts", "tail.kpb", &sb);
    kly_sb_clear(&sb);
    KlyCharWearDesc boots = { .id = "boots01", .label = "Boots" };
    kly_char_wear_write_head(&boots, &sb);
    cc_put(dir, "wear", "boots01.kwear", &sb);
    kly_sb_free(&sb);
    const char *dirs[1] = { dir };
    return kly_char_library_open(dirs, 1, 0);
}

/* The Body tab lists the installed parts and the Clothing tab the wear,
 * each with its kind: a part's toggle adds it with its defaults, its
 * parameter sliders show while it is on, a part that would take another
 * off is greyed and says so, and wear toggles and tints. Without a library
 * both say nothing is installed. */
KLY_TEST(char_creator_parts_and_wear) {
    Fx f = fx_open(NULL, NULL, NULL);
    kly_char_creator_select_tab(f.cc, 0);
    kly_gui_update(f.gui, 0);
    KLY_EXPECT(visible(&f, node(&f, "cc-parts-none")));
    KLY_EXPECT_STR(kly_gui_text(f.gui, node(&f, "cc-parts-none")), "No parts installed");
    kly_char_creator_select_tab(f.cc, 4);
    kly_gui_update(f.gui, 0);
    KLY_EXPECT(visible(&f, node(&f, "cc-wear-none")));
    fx_close(&f);

    char dir[512];
    snprintf(dir, sizeof dir, "%s/cc_library", kly_test_tmpdir());
    KlyCharLibrary *lib = cc_library(dir);
    KLY_REQUIRE(kly_char_library_part_count(lib) == 2 && kly_char_library_wear_count(lib) == 1);
    f.ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    f.gui = kly_gui_create(&(KlyGuiDesc){ .ecs = f.ecs });
    kly_gui_set_viewport(f.gui, 1600, 900, (KlyGuiInsets){ 0 });
    f.cc = kly_char_creator_open(&(KlyCharCreatorDesc){ .gui = f.gui, .gates = kly_char_gates_default(), .seed = 7, .library = lib });
    kly_gui_update(f.gui, 0);
    kly_char_creator_select_tab(f.cc, 0);
    kly_gui_update(f.gui, 0);
    KLY_EXPECT(node(&f, "cc-parts-none") == 0);
    KLY_EXPECT(visible(&f, node(&f, "cc-part-horns")) && visible(&f, node(&f, "cc-part-tail")));
    KLY_EXPECT(!visible(&f, node(&f, "cc-row-pp-horns-0"))); /* off: no sliders */
    KLY_EXPECT(!visible(&f, node(&f, "cc-pc-horns-0")));
    /* on: the declared defaults, sliders and colours */
    click(&f, node(&f, "cc-part-horns"));
    const KlyCharacter *c = kly_char_creator_character(f.cc);
    KLY_REQUIRE(c->parts.len == 1);
    KLY_EXPECT_STR(c->parts.data[0].id, "horns");
    KLY_EXPECT(c->parts.data[0].params[0] == 0.4f);
    KLY_EXPECT(visible(&f, node(&f, "cc-row-pp-horns-0")) && visible(&f, node(&f, "cc-row-pp-horns-1")));
    KLY_EXPECT_STR(kly_gui_text(f.gui, node(&f, "cc-pv-horns-0")), "40%");
    KLY_EXPECT(visible(&f, node(&f, "cc-pc-horns-0")));
    KLY_EXPECT(kly_gui_state(f.gui, node(&f, "cc-pc-horns-0")) & KLY_GUI_STATE_CHECKED); /* the default colour */
    click(&f, node(&f, "cc-pc-horns-3"));
    KLY_EXPECT(kly_char_creator_character(f.cc)->parts.data[0].color.x == 0.30f);
    /* a parameter slider: clamped, one undo step per drag */
    KlyEntity s = node(&f, "cc-pp-horns-1");
    kly_gui_set_value(f.gui, s, 0.5);
    KlyGuiEvent ev = { .type = KLY_GUI_EV_CHANGED, .node = s, .value = 0.5 };
    KLY_EXPECT(kly_char_creator_event(f.cc, &ev));
    ev.value = 7.0;
    KLY_EXPECT(kly_char_creator_event(f.cc, &ev));
    KLY_EXPECT(kly_char_creator_character(f.cc)->parts.data[0].params[1] == 1.0f);
    KLY_EXPECT(kly_char_creator_undo(f.cc));
    KLY_EXPECT(kly_char_creator_character(f.cc)->parts.data[0].params[1] == 0.0f);
    /* the tail would replace the horns, and says so */
    kly_gui_update(f.gui, 0);
    KlyEntity note = node(&f, "cc-part-note-tail");
    KLY_EXPECT(visible(&f, note));
    KLY_EXPECT_STR(kly_gui_text(f.gui, note), "Takes off Horns");
    KLY_EXPECT(kly_gui_displayed_opacity(f.gui, node(&f, "cc-part-tail")) < 0.6f); /* greyed */
    KLY_EXPECT(!visible(&f, node(&f, "cc-part-note-horns")));
    KLY_EXPECT(kly_gui_displayed_opacity(f.gui, node(&f, "cc-part-horns")) > 0.99f);
    KLY_EXPECT_STR(kly_gui_text(f.gui, node(&f, "cc-part-kind-horns")), "Add-on");
    click(&f, node(&f, "cc-part-tail"));
    c = kly_char_creator_character(f.cc);
    KLY_REQUIRE(c->parts.len == 1);
    KLY_EXPECT_STR(c->parts.data[0].id, "tail");
    KLY_EXPECT(!visible(&f, node(&f, "cc-row-pp-horns-0")));
    KLY_EXPECT(visible(&f, node(&f, "cc-row-pp-tail-0")));
    KLY_EXPECT_STR(kly_gui_text(f.gui, node(&f, "cc-pv-tail-0")), "1.00");
    KLY_EXPECT(kly_char_creator_undo(f.cc));
    KLY_EXPECT_STR(kly_char_creator_character(f.cc)->parts.data[0].id, "horns");
    /* wear: on, tinted, off */
    kly_char_creator_select_tab(f.cc, 4);
    kly_gui_update(f.gui, 0);
    KLY_EXPECT(node(&f, "cc-wear-none") == 0);
    KLY_EXPECT(!visible(&f, node(&f, "cc-wt-boots01-0")));
    click(&f, node(&f, "cc-wear-boots01"));
    c = kly_char_creator_character(f.cc);
    KLY_REQUIRE(c->wear.len == 1);
    KLY_EXPECT(c->wear.data[0].tint.x == 1.0f);
    KLY_EXPECT(visible(&f, node(&f, "cc-wt-boots01-0")));
    click(&f, node(&f, "cc-wt-boots01-2"));
    KLY_EXPECT(kly_char_creator_character(f.cc)->wear.data[0].tint.x == 0.15f);
    click(&f, node(&f, "cc-wear-boots01"));
    KLY_EXPECT(kly_char_creator_character(f.cc)->wear.len == 0);
    fx_close(&f);
    kly_char_library_close(lib);
    kly_fs_remove_tree(dir);
}

/* The recipe flow with parts and wear: a recipe given to the creator
 * keeps its parts, the wear an addon can't be worn with is greyed with the
 * reason and putting it on takes the addon off, undo and redo step
 * through both, and a preset saved and loaded again (a .kchar) is the same
 * recipe. */
KLY_TEST(char_creator_parts_and_wear_recipes) {
    char dir[512], user[512];
    snprintf(dir, sizeof dir, "%s/cc_recipe_library", kly_test_tmpdir());
    snprintf(user, sizeof user, "%s/cc_recipe_user", kly_test_tmpdir());
    kly_fs_remove_tree(user);
    /* the library: cc_library's, with a cap the horns can't be worn with */
    KlyCharLibrary *lib0 = cc_library(dir);
    kly_char_library_close(lib0);
    KlyStrBuf sb = { 0 };
    KlyCharPartDesc horns = { .id = "horns", .label = "Horns", .kind = KLY_CHAR_PART_ADDON, .material = 1, .param_count = 2,
                              .conflict_count = 1 };
    horns.params[0] = (KlyCharPartParam){ "length", 0, 1, 0.4f };
    horns.params[1] = (KlyCharPartParam){ "curl", -1, 1, 0 };
    snprintf(horns.conflicts[0], sizeof horns.conflicts[0], "cap01");
    kly_char_part_write_head(&horns, &sb);
    cc_put(dir, "parts", "horns.kpb", &sb);
    kly_sb_clear(&sb);
    KlyCharWearDesc cap = { .id = "cap01", .label = "Cap", .kind = KLY_CHAR_WEAR_CLOTHING };
    kly_char_wear_write_head(&cap, &sb);
    cc_put(dir, "wear", "cap01.kwear", &sb);
    kly_sb_free(&sb);
    const char *dirs1[1] = { dir };
    KlyCharLibrary *lib = kly_char_library_open(dirs1, 1, 0);
    KLY_REQUIRE(lib && kly_char_library_wear_count(lib) == 2);

    /* the recipe: horns at a length of their own, boots */
    KlyCharacter recipe;
    kly_char_init(&recipe);
    KLY_REQUIRE(kly_char_add_part(&recipe, lib, "horns"));
    recipe.parts.data[0].params[0] = 0.7f;
    KLY_REQUIRE(kly_char_add_wear(&recipe, lib, "boots01"));
    recipe.wear.data[0].tint = kly_v3(0.15f, 0.15f, 0.15f);
    const KlyCharPresetDir pdirs[1] = { { user, "Yours", true } };
    Fx f = { 0 };
    f.ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    f.gui = kly_gui_create(&(KlyGuiDesc){ .ecs = f.ecs });
    kly_gui_set_viewport(f.gui, 1600, 900, (KlyGuiInsets){ 0 });
    f.cc = kly_char_creator_open(&(KlyCharCreatorDesc){ .gui = f.gui, .gates = kly_char_gates_default(), .initial = &recipe,
                                                        .preset_dirs = pdirs, .preset_dir_count = 1, .seed = 7, .library = lib });
    kly_gui_update(f.gui, 0);
    const KlyCharacter *c = kly_char_creator_character(f.cc);
    KLY_REQUIRE(c->parts.len == 1 && c->wear.len == 1);
    KLY_EXPECT(c->parts.data[0].params[0] == 0.7f);
    kly_char_creator_select_tab(f.cc, 0);
    kly_gui_update(f.gui, 0);
    KLY_EXPECT_STR(kly_gui_text(f.gui, node(&f, "cc-pv-horns-0")), "70%");
    /* the cap: greyed, why, and its kind */
    kly_char_creator_select_tab(f.cc, 4);
    kly_gui_update(f.gui, 0);
    KLY_EXPECT_STR(kly_gui_text(f.gui, node(&f, "cc-wear-kind-cap01")), "Clothing");
    KLY_EXPECT(visible(&f, node(&f, "cc-wear-note-cap01")));
    KLY_EXPECT_STR(kly_gui_text(f.gui, node(&f, "cc-wear-note-cap01")), "Takes off Horns");
    KLY_EXPECT(kly_gui_displayed_opacity(f.gui, node(&f, "cc-wear-cap01")) < 0.6f);
    KLY_EXPECT(!visible(&f, node(&f, "cc-wear-note-boots01")));
    /* on: the horns come off; undo and redo */
    click(&f, node(&f, "cc-wear-cap01"));
    c = kly_char_creator_character(f.cc);
    KLY_EXPECT(c->parts.len == 0 && c->wear.len == 2);
    KLY_EXPECT(kly_gui_displayed_opacity(f.gui, node(&f, "cc-wear-cap01")) > 0.99f);
    KLY_EXPECT(kly_char_creator_undo(f.cc));
    KLY_EXPECT(kly_char_equal(kly_char_creator_character(f.cc), &recipe));
    KLY_EXPECT(kly_char_creator_redo(f.cc));
    c = kly_char_creator_character(f.cc);
    KLY_EXPECT(c->parts.len == 0 && c->wear.len == 2);
    KLY_EXPECT(kly_char_creator_undo(f.cc));
    /* a preset: saved, the look changed, loaded again */
    KLY_REQUIRE(kly_char_creator_save_preset(f.cc, "Horned"));
    KlyCharacter plain;
    kly_char_init(&plain);
    kly_char_creator_set_character(f.cc, &plain);
    KLY_EXPECT(kly_char_creator_character(f.cc)->parts.len == 0);
    KLY_REQUIRE(kly_char_creator_preset_count(f.cc) == 1);
    KLY_REQUIRE(kly_char_creator_load_preset(f.cc, 0));
    KLY_EXPECT(kly_char_equal(kly_char_creator_character(f.cc), &recipe));
    kly_char_fini(&plain);
    kly_char_fini(&recipe);
    fx_close(&f);
    kly_char_library_close(lib);
    kly_fs_remove_tree(dir);
    kly_fs_remove_tree(user);
}

/* What the creator shows, for hosts that play it themselves (the runtime's
 * preview of a script-opened creator): the chosen pose and expression,
 * and each expression's face shapes (NaN: not set, the clips' own). */
KLY_TEST(char_creator_pose_and_expression_for_hosts) {
    const char *names[16];
    float w[16];
    uint32_t n = kly_char_creator_expression_weights(KLY_CHAR_EXPR_NEUTRAL, names, w, 16);
    KLY_REQUIRE(n > 0 && n <= 16);
    for (uint32_t i = 0; i < n; ++i) KLY_EXPECT(w[i] != w[i] && kly_char_expression_find(names[i]) >= 0);
    static const KlyCharExpression ex[3] = { KLY_CHAR_EXPR_SMILE, KLY_CHAR_EXPR_SURPRISE, KLY_CHAR_EXPR_BLINK };
    for (int k = 0; k < 3; ++k) {
        KLY_EXPECT_EQ_INT(kly_char_creator_expression_weights(ex[k], names, w, 16), n);
        uint32_t set = 0;
        for (uint32_t i = 0; i < n; ++i)
            if (w[i] == w[i]) {
                set++;
                KLY_EXPECT(w[i] > 0.0f && w[i] <= 1.0f);
            }
        KLY_EXPECT(set > 0);
    }
    /* a short buffer: only what fits, the count all the same */
    float w2[2] = { 7, 7 };
    KLY_EXPECT_EQ_INT(kly_char_creator_expression_weights(KLY_CHAR_EXPR_BLINK, NULL, w2, 2), n);
    KLY_EXPECT(w2[0] != 7 && w2[1] != 7);
    KLY_EXPECT_EQ_INT(kly_char_creator_pose(NULL), KLY_CHAR_POSE_REST);
    KLY_EXPECT_EQ_INT(kly_char_creator_expression(NULL), KLY_CHAR_EXPR_NEUTRAL);
    KlyEcs *uecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    KlyGuiCtx *gui = kly_gui_create(&(KlyGuiDesc){ .ecs = uecs });
    kly_gui_set_viewport(gui, 1600, 900, (KlyGuiInsets){ 0 });
    KlyCharCreator *cc = kly_char_creator_open(&(KlyCharCreatorDesc){ .gui = gui, .gates = kly_char_gates_default() });
    KLY_REQUIRE(cc != NULL);
    kly_char_creator_set_pose(cc, KLY_CHAR_POSE_WAVE);
    kly_char_creator_set_expression(cc, KLY_CHAR_EXPR_SURPRISE);
    KLY_EXPECT_EQ_INT(kly_char_creator_pose(cc), KLY_CHAR_POSE_WAVE);
    KLY_EXPECT_EQ_INT(kly_char_creator_expression(cc), KLY_CHAR_EXPR_SURPRISE);
    kly_char_creator_close(cc);
    kly_gui_destroy(gui);
    kly_ecs_destroy(uecs);
}
