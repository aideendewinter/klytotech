/* Runtime game UI: kgui driven by the runtime with the text.h backend (an
 * OFL font, Source Sans 3, fetched at build time), a HUD bound to a
 * component field, the options screen generated from the settings registry
 * (applied at frame boundaries), input routing, the draw list and its
 * composite over the frame (on lavapipe when there is a Vulkan device). */
#include "runtime_fixtures.h"
#include "kly/character.h"
#include "kly/kgui.h"
#include "kly/text.h"

#include <stdlib.h>

extern const unsigned char kly_test_font_latin[], kly_test_font_latin_end[];

static const char hud_kui[] =
    "box id=\"hud\" position=\"absolute\" left=16 top=16 padding=8 background=\"#000000a0\" {\n"
    "    text id=\"speed\" bind=\"player.KlyPlayer.speed\" format=\"Speed {0:.1}\" color=\"#ffffff\" font-size=24\n"
    "}\n";

static KlyRuntime *ui_runtime(const char *name, char *root, size_t cap, bool renderer) {
    rf_line_project(rf_dir(name, root, cap));
    rf_write(root, "ui/hud.kui", hud_kui);
    KlyRuntimeFont font = { kly_test_font_latin, (size_t)(kly_test_font_latin_end - kly_test_font_latin), "SourceSans3" };
    return kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "", .ui = true,
                                                 .fonts = &font, .font_count = 1, .renderer = renderer });
}

static uint32_t text_runs_with(const KlyGuiDrawList *dl, const char *text) {
    uint32_t n = 0;
    kly_vec_foreach(const KlyGuiTextRun, r, &dl->runs)
        if (r->text_len == strlen(text) && memcmp(dl->text.data + r->text_offset, text, r->text_len) == 0) n++;
    return n;
}

KLY_TEST(runtime_ui_hud_binds_to_a_component_field) {
    char root[512];
    KlyRuntime *rt = ui_runtime("ui-hud", root, sizeof root, false);
    KLY_REQUIRE(rt != NULL);
    KLY_REQUIRE(kly_runtime_text(rt) != NULL); /* the text.h backend with the given font */
    KlyEntity p = kly_runtime_new_game(rt);
    KLY_REQUIRE(p);
    kly_runtime_ui_update(rt, 1.0f / 60, 640, 360);
    KlyGuiCtx *gui = kly_runtime_gui(rt);
    KlyEntity hud = kly_runtime_ui_hud(rt);
    KLY_REQUIRE(gui && hud);
    KlyEntity speed = kly_gui_find(gui, hud, "speed");
    KLY_EXPECT_STR(kly_gui_text(gui, speed), "Speed 5.0");
    /* layout: inside the box's padding, at the absolute offset */
    KlyGuiRect r = kly_gui_rect(gui, speed);
    KLY_EXPECT(r.x >= 24 && r.y >= 24 && r.w > 40 && r.h >= 20);
    const KlyGuiDrawList *dl = kly_runtime_ui_draw_list(rt);
    KLY_REQUIRE(dl != NULL);
    KLY_EXPECT_EQ_INT(text_runs_with(dl, "Speed 5.0"), 1);
    KLY_EXPECT(dl->quads.len >= 9); /* the panel plus a glyph per letter (not the space) */
    /* glyphs come from the MSDF atlas, not the built-in font */
    bool atlas = false;
    kly_vec_foreach(const KlyGuiBatch, b, &dl->batches) atlas = atlas || b->texture >= KLY_TEXT_TEXTURE_BASE;
    KLY_EXPECT(atlas);
    /* the binding follows the field */
    kly_get_mut(kly_runtime_ecs(rt), p, KlyPlayer)->speed = 7.3f;
    kly_runtime_ui_update(rt, 1.0f / 60, 0, 0);
    KLY_EXPECT_STR(kly_gui_text(gui, speed), "Speed 7.3");
    /* composite over a black frame: the panel darkens nothing, the white
     * glyphs light some pixels inside the text's rect */
    enum { W = 640, H = 360 };
    uint8_t *px = kly_alloc(W * H * 4);
    memset(px, 0, W * H * 4);
    kly_runtime_ui_composite(rt, px, W, H, false);
    uint32_t lit = 0;
    for (int y = (int)r.y; y < (int)(r.y + r.h); ++y)
        for (int x = (int)r.x; x < (int)(r.x + r.w); ++x) lit += px[(y * W + x) * 4] > 128;
    KLY_EXPECT(lit > 30);
    KLY_EXPECT(px[(5 * W + 5) * 4 + 3] == 0); /* outside the HUD: untouched */
    kly_free(px);
    /* The UI is not simulation: its nodes are not in the simulation ECS. */
    KLY_EXPECT(kly_gui_ecs(gui) != kly_runtime_ecs(rt));
    kly_runtime_destroy(rt);
}

/* A project without fonts (none given, no ui/fonts) gets the engine's
 * default face: real glyphs from the MSDF atlas, not blank cells. */
KLY_TEST(runtime_ui_default_font_without_project_fonts) {
    char root[512];
    rf_line_project(rf_dir("ui-default-font", root, sizeof root));
    rf_write(root, "ui/hud.kui", hud_kui);
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "", .ui = true });
    KLY_REQUIRE(rt != NULL);
    KlyText *text = kly_runtime_text(rt);
    KLY_REQUIRE(text != NULL);
    KlyTextFaceInfo fi;
    KLY_REQUIRE(kly_text_face_info(text, 0, &fi));
    KLY_EXPECT_STR(fi.family, "Inter");
    KLY_REQUIRE(kly_runtime_new_game(rt));
    kly_runtime_ui_update(rt, 1.0f / 60, 640, 360);
    const KlyGuiDrawList *dl = kly_runtime_ui_draw_list(rt);
    KLY_REQUIRE(dl != NULL);
    KLY_EXPECT_EQ_INT(text_runs_with(dl, "Speed 5.0"), 1);
    bool atlas = false;
    kly_vec_foreach(const KlyGuiBatch, b, &dl->batches) atlas = atlas || b->texture >= KLY_TEXT_TEXTURE_BASE;
    KLY_EXPECT(atlas);
    /* the glyphs have shape: some pixels in the text's rect are lit, some not */
    KlyEntity speed = kly_gui_find(kly_runtime_gui(rt), kly_runtime_ui_hud(rt), "speed");
    KlyGuiRect r = kly_gui_rect(kly_runtime_gui(rt), speed);
    enum { W = 640, H = 360 };
    uint8_t *px = kly_alloc(W * H * 4);
    memset(px, 0, W * H * 4);
    kly_runtime_ui_composite(rt, px, W, H, false);
    uint32_t lit = 0, dark = 0;
    for (int y = (int)r.y; y < (int)(r.y + r.h); ++y)
        for (int x = (int)r.x; x < (int)(r.x + r.w); ++x) {
            uint8_t v = px[(y * W + x) * 4];
            lit += v > 200;
            dark += v < 40;
        }
    KLY_EXPECT(lit > 30 && dark > lit);
    kly_free(px);
    kly_runtime_destroy(rt);
}

static void key(KlyRuntime *rt, KlyKey k, bool down) { rf_key(rt, k, down); }

static KlyEntity find_any(KlyGuiCtx *gui, const char *id) {
    for (uint32_t i = 0; i < kly_gui_root_count(gui); ++i) {
        KlyEntity e = kly_gui_find(gui, kly_gui_root(gui, i), id);
        if (e) return e;
    }
    return KLY_ENTITY_NULL;
}

KLY_TEST(runtime_ui_options_screen_is_modal_and_applies_at_the_frame_boundary) {
    char root[512];
    KlyRuntime *rt = ui_runtime("ui-options", root, sizeof root, false);
    KLY_REQUIRE(rt != NULL);
    KlyEntity p = kly_runtime_new_game(rt);
    KLY_REQUIRE(p);
    KlySettings *s = kly_runtime_settings(rt);
    KLY_EXPECT(kly_setting_get_bool(s, "display.vsync"));
    /* Escape opens the generated screen; one row per visible setting */
    key(rt, KLY_KEY_ESCAPE, true);
    key(rt, KLY_KEY_ESCAPE, false);
    KLY_REQUIRE(kly_runtime_ui_options_open(rt));
    kly_runtime_ui_update(rt, 1.0f / 60, 1280, 720);
    KlyGuiCtx *gui = kly_runtime_gui(rt);
    KlyEntity vs = find_any(gui, "opt.display.vsync");
    KLY_EXPECT(vs != 0);
    KLY_EXPECT(kly_gui_rect(gui, vs).w > 0);
    const KlyGuiDrawList *dl = kly_runtime_ui_draw_list(rt);
    KLY_EXPECT_EQ_INT(text_runs_with(dl, "VSync"), 1);
    KLY_EXPECT(kly_gui_focused(gui) != 0); /* keyboard and gamepad start on a control */
    /* While it is open, the game gets no keys: the player stays put. */
    float x0 = kly_get(kly_runtime_ecs(rt), p, KlyTransform)->pos.x;
    key(rt, KLY_KEY_D, true);
    kly_runtime_run_ticks(rt, 10);
    KLY_EXPECT(kly_get(kly_runtime_ecs(rt), p, KlyTransform)->pos.x == x0);
    key(rt, KLY_KEY_D, false);
    /* Toggle VSync with Enter on its control. */
    kly_gui_focus(gui, vs);
    key(rt, KLY_KEY_RETURN, true);
    key(rt, KLY_KEY_RETURN, false);
    kly_runtime_ui_update(rt, 1.0f / 60, 0, 0);
    KLY_EXPECT(kly_setting_get_bool(s, "display.vsync")); /* not before the frame boundary */
    kly_runtime_frame_boundary(rt);
    KLY_EXPECT(!kly_setting_get_bool(s, "display.vsync"));
    /* Escape closes it; the game has its keys back. */
    key(rt, KLY_KEY_ESCAPE, true);
    key(rt, KLY_KEY_ESCAPE, false);
    KLY_EXPECT(!kly_runtime_ui_options_open(rt));
    key(rt, KLY_KEY_D, true);
    kly_runtime_run_ticks(rt, 10);
    key(rt, KLY_KEY_D, false);
    KLY_EXPECT(kly_get(kly_runtime_ecs(rt), p, KlyTransform)->pos.x > x0);
    kly_runtime_destroy(rt);
}

/* The player's settings persist: a project's settings.default gives the
 * game's defaults, the options screen's preset row applies a preset (its
 * rows follow), and settings.user is saved at the frame boundary and read
 * back by the next run. */
KLY_TEST(runtime_ui_settings_default_preset_row_and_saving) {
    char root[512], user[700];
    rf_line_project(rf_dir("ui-settings", root, sizeof root));
    rf_write(root, "ui/hud.kui", hud_kui);
    rf_write(root, KLY_SETTINGS_DEFAULT_FILE, "settings preset=\"low\"\ndisplay.fov 100.0\n");
    snprintf(user, sizeof user, "%s/player/settings.user", root);
    KlyRuntimeFont font = { kly_test_font_latin, (size_t)(kly_test_font_latin_end - kly_test_font_latin), "SourceSans3" };
    KlyRuntimeDesc desc = { .project_path = root, .workers = 2, .settings_path = user, .ui = true, .fonts = &font, .font_count = 1 };
    KlyRuntime *rt = kly_runtime_create(&desc);
    KLY_REQUIRE(rt != NULL);
    KlySettings *s = kly_runtime_settings(rt);
    KLY_EXPECT_EQ_INT(kly_settings_preset(s), KLY_PRESET_LOW);
    KLY_EXPECT_NEAR(kly_setting_get_float(s, "display.fov"), 100.0, 1e-9);
    kly_runtime_frame_boundary(rt);
    KLY_EXPECT(!kly_fs_exists(user)); /* nothing changed: nothing written */
    /* the preset row: Enter cycles Low -> Medium */
    KLY_REQUIRE(kly_runtime_ui_options(rt, true));
    kly_runtime_ui_update(rt, 1.0f / 60, 1280, 720);
    KlyGuiCtx *gui = kly_runtime_gui(rt);
    KlyEntity preset = find_any(gui, "opt.@preset");
    KlyEntity shadows = find_any(gui, "opt.render.shadows.quality");
    KLY_REQUIRE(preset && shadows);
    KLY_EXPECT(text_runs_with(kly_runtime_ui_draw_list(rt), "Quality preset") == 1);
    const char *low_shadows = kly_setting_get_enum(s, "render.shadows.quality");
    char low_name[64];
    snprintf(low_name, sizeof low_name, "%s", low_shadows ? low_shadows : "");
    kly_gui_focus(gui, preset);
    key(rt, KLY_KEY_RETURN, true);
    key(rt, KLY_KEY_RETURN, false);
    kly_runtime_ui_update(rt, 1.0f / 60, 0, 0);
    kly_runtime_frame_boundary(rt);
    KLY_EXPECT_EQ_INT(kly_settings_preset(s), KLY_PRESET_MEDIUM);
    KLY_EXPECT(strcmp(kly_setting_get_enum(s, "render.shadows.quality"), low_name) != 0);
    /* the shadow row shows the preset's value */
    double v = -1;
    kly_setting_get(s, "render.shadows.quality", &v);
    const KlyGuiSetting *gs = kly_get_id(kly_gui_ecs(gui), shadows, KlyGuiSetting__kly_type);
    KLY_EXPECT(gs && gs->value == v);
    const KlyGuiSetting *ps = kly_get_id(kly_gui_ecs(gui), preset, KlyGuiSetting__kly_type);
    KLY_EXPECT(ps && ps->value == (double)KLY_PRESET_MEDIUM);
    /* saved at that frame boundary */
    KLY_EXPECT(kly_fs_exists(user));
    /* a script's change is saved on exit */
    KLY_REQUIRE(kly_setting_set_float(s, "display.fov", 90.0));
    kly_runtime_destroy(rt);
    rt = kly_runtime_create(&desc);
    KLY_REQUIRE(rt != NULL);
    s = kly_runtime_settings(rt);
    KLY_EXPECT_EQ_INT(kly_settings_preset(s), KLY_PRESET_MEDIUM);
    KLY_EXPECT_NEAR(kly_setting_get_float(s, "display.fov"), 90.0, 1e-9);
    /* a game driven by ticks alone: ticks write nothing, saving is asked for */
    uint64_t mtime = kly_fs_mtime(user);
    size_t before_n = 0;
    char *before = kly_fs_read(user, &before_n);
    KLY_REQUIRE(kly_setting_set_float(s, "display.fov", 80.0));
    kly_runtime_run_ticks(rt, 3);
    size_t after_n = 0;
    char *after = kly_fs_read(user, &after_n);
    KLY_EXPECT(before && after && before_n == after_n && !memcmp(before, after, before_n));
    KLY_EXPECT_EQ_U64(kly_fs_mtime(user), mtime);
    kly_free(after);
    KLY_EXPECT(kly_runtime_save_settings(rt));
    after = kly_fs_read(user, &after_n);
    KLY_EXPECT(after && strstr(after, "80") != NULL);
    KLY_EXPECT(kly_runtime_save_settings(rt)); /* nothing changed: still true */
    kly_free(before);
    kly_free(after);
    kly_runtime_destroy(rt);
}

/* A UI frame through kly_runtime_frame never changes the simulation: the
 * same session with and without the UI gives the same digests (one runtime
 * at a time: there is one physics backend per process). */
#define UI_TICKS 120

static void ui_session(bool ui, uint64_t *hashes) {
    char root[512];
    KlyRuntime *rt;
    if (ui) {
        rt = ui_runtime("ui-digest", root, sizeof root, false);
    } else {
        rf_line_project(rf_dir("ui-digest-plain", root, sizeof root));
        rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "" });
    }
    KLY_REQUIRE(rt && kly_runtime_new_game(rt));
    KlyStateDigest d = { 0 };
    RfInput in = { 0 };
    for (int t = 0; t < UI_TICKS; ++t) {
        rf_drive(rt, &in);
        kly_runtime_frame(rt, 1.0 / 60); /* with ui: a UI update every frame */
        kly_runtime_digest(rt, KLY_DIGEST_PORTABLE, &d);
        hashes[t] = d.hash;
    }
    kly_digest_free(&d);
    kly_runtime_destroy(rt);
}

KLY_TEST(runtime_ui_does_not_touch_the_simulation) {
    static uint64_t with_ui[UI_TICKS], without[UI_TICKS];
    ui_session(true, with_ui);
    ui_session(false, without);
    int differ = 0;
    for (int t = 0; t < UI_TICKS; ++t) differ += with_ui[t] != without[t];
    KLY_EXPECT_EQ_INT(differ, 0);
}

KLY_TEST(runtime_ui_renders_as_the_last_pass) {
    char root[512];
    KlyRuntime *rt = ui_runtime("ui-render", root, sizeof root, true);
    KLY_REQUIRE(rt != NULL);
    if (!kly_runtime_renderer(rt)) {
        fprintf(stderr, "    note: no Vulkan device, UI render test skipped\n");
        kly_runtime_destroy(rt);
        return;
    }
    KLY_REQUIRE(kly_runtime_new_game(rt));
    enum { W = 320, H = 180 };
    uint8_t *plain = kly_alloc(W * H * 4), *menu = kly_alloc(W * H * 4);
    kly_runtime_ui_update(rt, 1.0f / 60, W, H);
    kly_runtime_wait_resident(rt); /* captures show what is loaded */
    KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, plain));
    kly_runtime_ui_options(rt, true);
    kly_runtime_ui_update(rt, 1.0f / 60, W, H);
    kly_runtime_wait_resident(rt); /* captures show what is loaded */
    KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, menu));
    /* The options panel (#141820, nearly opaque) covers the right of the
     * frame below its top-left corner at (120, 60); its text is on the left. */
    const uint8_t *c = &menu[((H - 10) * W + W - 20) * 4];
    KLY_EXPECT(c[0] < 60 && c[1] < 60 && c[2] < 70);
    uint32_t changed = 0;
    for (uint32_t i = 0; i < W * H; ++i) changed += memcmp(&plain[i * 4], &menu[i * 4], 3) != 0;
    KLY_EXPECT(changed > W * H / 4);
    kly_free(plain);
    kly_free(menu);
    kly_runtime_destroy(rt);
}

/* The GPU UI pass (batched quads and MSDF text sampled from the atlas
 * pages) matches the CPU reference rasteriser composited over the same
 * frame, within rounding at glyph edges. */
KLY_TEST(runtime_ui_gpu_pass_matches_the_cpu_reference) {
    char root[512];
    KlyRuntime *rt = ui_runtime("ui-gpu-ref", root, sizeof root, true);
    KLY_REQUIRE(rt != NULL);
    if (!kly_runtime_renderer(rt)) {
        fprintf(stderr, "    note: no Vulkan device, UI reference test skipped\n");
        kly_runtime_destroy(rt);
        return;
    }
    /* frames that repeat exactly: no temporal effects */
    KlySettings *s = kly_runtime_settings(rt);
    KLY_EXPECT(kly_setting_set_enum(s, "render.aa.mode", "off"));
    KLY_EXPECT(kly_setting_set_enum(s, "render.ao", "off")); /* the first capture applies them */
    KLY_REQUIRE(kly_runtime_new_game(rt));
    enum { W = 320, H = 180 };
    uint8_t *base = kly_alloc(W * H * 4), *gpu = kly_alloc(W * H * 4), *ref = kly_alloc(W * H * 4);
    kly_runtime_wait_resident(rt); /* captures show what is loaded */
    KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, base)); /* no UI frame yet: no UI pass */
    kly_runtime_ui_options(rt, true);                          /* panels, borders, text */
    kly_runtime_ui_update(rt, 1.0f / 60, W, H);
    kly_runtime_wait_resident(rt); /* captures show what is loaded */
    KLY_REQUIRE(kly_runtime_render_offscreen(rt, W, H, gpu));
    memcpy(ref, base, W * H * 4);
    kly_runtime_ui_composite(rt, ref, W, H, false);
    uint32_t drawn = 0, off3 = 0, off24 = 0;
    int worst = 0;
    for (uint32_t i = 0; i < W * H; ++i) {
        drawn += memcmp(&base[i * 4], &ref[i * 4], 3) != 0;
        int d = 0;
        for (int c = 0; c < 3; ++c) d = KLY_MAX(d, abs((int)gpu[i * 4 + c] - (int)ref[i * 4 + c]));
        off3 += d > 3;
        off24 += d > 24;
        worst = KLY_MAX(worst, d);
    }
    fprintf(stderr, "    GPU UI vs reference: %u pixels drawn, %u differ by more than 3, %u by more than 24 (worst %d)\n",
            drawn, off3, off24, worst);
    KLY_EXPECT(drawn > W * H / 10);
    KLY_EXPECT(off3 < drawn / 50);
    KLY_EXPECT(off24 < drawn / 500 + 1);
    kly_free(base);
    kly_free(gpu);
    kly_free(ref);
    kly_runtime_destroy(rt);
}

/* ---- string tables, credits, scripts, the character creator ---- */

static KlyRuntime *ui_runtime_files(const char *name, char *root, size_t cap, const char *const (*files)[2], uint32_t n) {
    rf_line_project(rf_dir(name, root, cap));
    rf_write(root, "ui/hud.kui", hud_kui);
    for (uint32_t i = 0; i < n; i++) rf_write(root, files[i][0], files[i][1]);
    KlyRuntimeFont font = { kly_test_font_latin, (size_t)(kly_test_font_latin_end - kly_test_font_latin), "SourceSans3" };
    return kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "", .ui = true,
                                                 .fonts = &font, .font_count = 1 });
}

/* ui/strings/<lang>.kstrings: loc keys show their text in the language the
 * Interface > Language setting picks, falling back to English, then to
 * the key; a change applies at the frame boundary. */
KLY_TEST(runtime_ui_string_tables_language_and_fallback) {
    static const char *const files[][2] = {
        { "ui/strings/en.kstrings", "strings lang=\"en\" name=\"English\" {\n  \"menu.play\" \"Play\"\n  \"menu.quit\" \"Quit\"\n}\n" },
        { "ui/strings/fr.kstrings", "strings lang=\"fr\" name=\"Français\" {\n  \"menu.play\" \"Jouer\"\n}\n" },
        { "ui/menu.kui", "box id=\"menu\" {\n  text id=\"play\" loc=\"menu.play\"\n  text id=\"quit\" loc=\"menu.quit\"\n"
                         "  text id=\"odd\" loc=\"menu.missing\"\n}\n" },
    };
    char root[512];
    KlyRuntime *rt = ui_runtime_files("ui-strings", root, sizeof root, files, 3);
    KLY_REQUIRE(rt);
    KlySettings *s = kly_runtime_settings(rt);
    KLY_EXPECT_STR(kly_setting_get_enum(s, KLY_RUNTIME_LANGUAGE_KEY), "en"); /* the default */
    KLY_EXPECT_STR(kly_runtime_ui_language(rt), "en");
    const KlyGameApi *g = kly_runtime_game_api(rt);
    KLY_REQUIRE(g->ui_show(rt, "menu", true));
    kly_runtime_ui_update(rt, 1.0f / 60, 1280, 720);
    KlyGuiCtx *gui = kly_runtime_gui(rt);
    KLY_EXPECT_STR(kly_gui_text(gui, find_any(gui, "play")), "Play");
    KLY_EXPECT_STR(kly_gui_text(gui, find_any(gui, "odd")), "menu.missing");
    /* the options screen lists the languages */
    KLY_REQUIRE(kly_runtime_ui_options(rt, true));
    kly_runtime_ui_update(rt, 1.0f / 60, 0, 0);
    KLY_EXPECT(find_any(gui, "opt." KLY_RUNTIME_LANGUAGE_KEY) != 0);
    kly_runtime_ui_options(rt, false);
    KLY_REQUIRE(kly_setting_set_enum(s, KLY_RUNTIME_LANGUAGE_KEY, "fr"));
    kly_runtime_ui_update(rt, 1.0f / 60, 0, 0);
    KLY_EXPECT_STR(kly_gui_text(gui, find_any(gui, "play")), "Play"); /* not before the boundary */
    kly_runtime_frame_boundary(rt);
    kly_runtime_ui_update(rt, 1.0f / 60, 0, 0);
    KLY_EXPECT_STR(kly_runtime_ui_language(rt), "fr");
    KLY_EXPECT_STR(kly_gui_text(gui, find_any(gui, "play")), "Jouer");
    KLY_EXPECT_STR(kly_gui_text(gui, find_any(gui, "quit")), "Quit"); /* English fallback */
    KLY_EXPECT_STR(kly_gui_text(gui, find_any(gui, "odd")), "menu.missing");
    kly_runtime_destroy(rt);
}

/* The credits screen: the options screen's Credits button opens one made
 * from the project's CREDITS and LICENSE files; Escape goes back to the
 * options; ui/credits.kui replaces it. */
KLY_TEST(runtime_ui_credits_screen) {
    static const char *const files[][2] = {
        { "CREDITS.md", "Design and code: Ada\n\nMusic: the River Band" },
        { "LICENSE", "Do what you like with it." },
    };
    char root[512];
    KlyRuntime *rt = ui_runtime_files("ui-credits", root, sizeof root, files, 2);
    KLY_REQUIRE(rt);
    KLY_REQUIRE(kly_runtime_ui_options(rt, true));
    kly_runtime_ui_update(rt, 1.0f / 60, 1280, 720);
    KlyGuiCtx *gui = kly_runtime_gui(rt);
    KlyEntity btn = find_any(gui, "opt.credits");
    KLY_REQUIRE(btn);
    kly_gui_focus(gui, btn);
    key(rt, KLY_KEY_RETURN, true);
    key(rt, KLY_KEY_RETURN, false);
    kly_runtime_ui_update(rt, 1.0f / 60, 0, 0);
    KLY_REQUIRE(kly_runtime_ui_credits_open(rt));
    kly_runtime_ui_update(rt, 1.0f / 60, 0, 0);
    const KlyGuiDrawList *dl = kly_runtime_ui_draw_list(rt);
    KLY_EXPECT(text_runs_with(dl, "Credits") >= 1); /* the title */
    KlyEntity root_node = kly_runtime_ui_credits_root(rt);
    bool music = false, licence = false, heading = false;
    for (uint32_t i = 0; i < kly_gui_child_count(gui, root_node); i++) {
        const char *t = kly_gui_text(gui, kly_gui_child(gui, root_node, i));
        music |= t && !strcmp(t, "Music: the River Band");
        licence |= t && !strcmp(t, "Do what you like with it.");
        heading |= t && !strcmp(t, "CREDITS.md");
    }
    KLY_EXPECT(music && licence && heading);
    /* then the acknowledgements the engine's libraries ask for */
    uint32_t ncredits = 0;
    const char *const *credit = kly_engine_credit_lines(&ncredits);
    KLY_EXPECT(ncredits >= 1);
    for (uint32_t k = 0; k < ncredits; k++) {
        bool shown = false;
        for (uint32_t i = 0; i < kly_gui_child_count(gui, root_node); i++) {
            const char *t = kly_gui_text(gui, kly_gui_child(gui, root_node, i));
            shown |= t && !strcmp(t, credit[k]);
        }
        KLY_EXPECT(shown);
    }
    key(rt, KLY_KEY_ESCAPE, true);
    key(rt, KLY_KEY_ESCAPE, false);
    KLY_EXPECT(!kly_runtime_ui_credits_open(rt));
    KLY_EXPECT(kly_runtime_ui_options_open(rt)); /* back to the options */
    kly_runtime_ui_options(rt, false);
    /* a project's own screen */
    rf_write(root, "ui/credits.kui", "box id=\"mine\" { text \"Thanks for playing\"\n"
                                     "  button id=\"credits.close\" on-click=\"credits.close\" { text \"OK\" } }\n");
    KLY_REQUIRE(kly_runtime_ui_credits(rt, true));
    KLY_EXPECT(kly_gui_id(gui, kly_runtime_ui_credits_root(rt)) && !strcmp(kly_gui_id(gui, kly_runtime_ui_credits_root(rt)), "mine"));
    kly_runtime_ui_update(rt, 1.0f / 60, 0, 0);
    kly_gui_focus(gui, find_any(gui, "credits.close"));
    key(rt, KLY_KEY_RETURN, true);
    key(rt, KLY_KEY_RETURN, false);
    kly_runtime_ui_update(rt, 1.0f / 60, 0, 0);
    KLY_EXPECT(!kly_runtime_ui_credits_open(rt));
    kly_runtime_destroy(rt);
}

/* Scripts and the UI: clicks and changes made between ticks are the next
 * tick's events (one tick only); ui_set writes widgets, ui_get reads what
 * ticks wrote and the delivered changes set; ui_show loads a layout. */
KLY_TEST(runtime_ui_script_api) {
    static const char *const files[][2] = {
        { "ui/pause.kui", "box id=\"pause\" {\n  button id=\"resume\" on-click=\"game.resume\" { text \"Resume\" }\n"
                          "  slider id=\"volume\" min=0 max=1 value=0.5\n  text id=\"score\" \"0\"\n}\n" },
    };
    char root[512];
    KlyRuntime *rt = ui_runtime_files("ui-script", root, sizeof root, files, 1);
    KLY_REQUIRE(rt && kly_runtime_new_game(rt));
    const KlyGameApi *g = kly_runtime_game_api(rt);
    KLY_REQUIRE(g->size >= sizeof(KlyGameApi) && g->ui_show && g->ui_event);
    KLY_EXPECT(!g->ui_show(rt, "../escape", true));
    KLY_EXPECT(!g->ui_show(rt, "nothere", true));
    KLY_REQUIRE(g->ui_show(rt, "pause", true));
    kly_runtime_ui_update(rt, 1.0f / 60, 1280, 720);
    KlyGuiCtx *gui = kly_runtime_gui(rt);
    KlyEntity resume = find_any(gui, "resume");
    KLY_REQUIRE(resume);
    /* a click (Enter on the focused button) is the next tick's event */
    kly_gui_focus(gui, resume);
    key(rt, KLY_KEY_RETURN, true);
    key(rt, KLY_KEY_RETURN, false);
    kly_runtime_ui_update(rt, 1.0f / 60, 0, 0);
    KlyGameUiEvent ev;
    KLY_EXPECT(!g->ui_event(rt, 0, &ev)); /* not before a tick */
    kly_runtime_tick(rt);
    KLY_REQUIRE(g->ui_event(rt, 0, &ev));
    KLY_EXPECT_EQ_INT(ev.type, KLY_GAME_UI_CLICK);
    KLY_EXPECT_STR(ev.id, "resume");
    KLY_EXPECT_STR(ev.action, "game.resume");
    KLY_EXPECT(!g->ui_event(rt, 1, &ev));
    kly_runtime_tick(rt);
    KLY_EXPECT(!g->ui_event(rt, 0, &ev)); /* one tick only */
    /* a change: delivered, and ui_get reads it */
    float v = -1;
    KLY_EXPECT(!g->ui_get(rt, "volume", KLY_GAME_UI_PROP_VALUE, &v));
    kly_runtime_ui_push_event(rt, KLY_GAME_UI_CHANGED, "volume", NULL, 0.25f, NULL);
    KLY_EXPECT(!g->ui_get(rt, "volume", KLY_GAME_UI_PROP_VALUE, &v)); /* not before the tick */
    kly_runtime_tick(rt);
    KLY_EXPECT(g->ui_get(rt, "volume", KLY_GAME_UI_PROP_VALUE, &v) && v == 0.25f);
    /* writes */
    KLY_EXPECT(g->ui_set(rt, "score", KLY_GAME_UI_PROP_TEXT, 0, "42"));
    KLY_EXPECT(g->ui_set(rt, "volume", KLY_GAME_UI_PROP_VALUE, 0.75f, NULL));
    KLY_EXPECT(g->ui_set(rt, "resume", KLY_GAME_UI_PROP_ENABLED, 0, NULL));
    KLY_EXPECT(!g->ui_set(rt, "nobody", KLY_GAME_UI_PROP_TEXT, 0, "x"));
    kly_runtime_ui_update(rt, 1.0f / 60, 0, 0);
    KLY_EXPECT_STR(kly_gui_text(gui, find_any(gui, "score")), "42");
    KLY_EXPECT(kly_gui_value(gui, find_any(gui, "volume")) == 0.75f);
    KLY_EXPECT(kly_gui_flags(gui, resume) & KLY_GUI_DISABLED);
    KLY_EXPECT(g->ui_get(rt, "volume", KLY_GAME_UI_PROP_VALUE, &v) && v == 0.75f);
    KLY_REQUIRE(g->ui_show(rt, "pause", false));
    KLY_EXPECT(kly_gui_flags(gui, find_any(gui, "pause")) & KLY_GUI_HIDDEN);
    kly_runtime_destroy(rt);
}

/* A recorded session replays the UI events the ticks saw, at the same
 * ticks, without the UI: the reads agree. */
KLY_TEST(runtime_ui_script_events_replay) {
    char root[512], session[700];
    KlyRuntime *rt = ui_runtime_files("ui-replay", root, sizeof root, NULL, 0);
    KLY_REQUIRE(rt && kly_runtime_new_game(rt));
    snprintf(session, sizeof session, "%s/session.krec", root);
    KLY_REQUIRE(kly_runtime_record_start(rt, session, KLY_DIGEST_PORTABLE));
    kly_runtime_run_ticks(rt, 3);
    kly_runtime_ui_push_event(rt, KLY_GAME_UI_CHANGED, "volume", NULL, 0.3f, NULL);
    kly_runtime_ui_push_event(rt, KLY_GAME_UI_SUBMIT, "name", NULL, 0, "Ada");
    kly_runtime_run_ticks(rt, 2);
    kly_runtime_ui_push_event(rt, KLY_GAME_UI_CLICK, "go", "game.go", 0, NULL);
    kly_runtime_run_ticks(rt, 2);
    KLY_REQUIRE(kly_runtime_record_stop(rt));
    kly_runtime_destroy(rt);
    /* headless, no UI: the events come from the recording */
    rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "" });
    KLY_REQUIRE(rt && kly_runtime_new_game(rt));
    KLY_REQUIRE(kly_runtime_replay_start(rt, session, true));
    const KlyGameApi *g = kly_runtime_game_api(rt);
    uint32_t seen[8] = { 0 };
    float v = 0;
    for (int t = 0; t < 7; t++) {
        kly_runtime_ui_push_event(rt, KLY_GAME_UI_CLICK, "live", "ignored", 0, NULL); /* a replay ignores the live UI */
        kly_runtime_tick(rt);
        KlyGameUiEvent ev;
        for (uint32_t i = 0; g->ui_event(rt, i, &ev); i++) {
            seen[t]++;
            KLY_EXPECT(strcmp(ev.id, "live") != 0);
            if (ev.type == KLY_GAME_UI_SUBMIT) KLY_EXPECT_STR(ev.text, "Ada");
        }
    }
    KLY_EXPECT_EQ_INT(seen[3], 2);
    KLY_EXPECT_EQ_INT(seen[5], 1);
    KLY_EXPECT_EQ_INT(seen[0] + seen[1] + seen[2] + seen[4] + seen[6], 0);
    KLY_EXPECT(g->ui_get(rt, "volume", KLY_GAME_UI_PROP_VALUE, &v) && v == 0.3f);
    KlyReplayResult r;
    kly_runtime_replay_result(rt, &r);
    KLY_EXPECT(!r.diverged);
    kly_runtime_destroy(rt);
}

/* The player character creator opened for an entity: Done gives the
 * entity the edited look at the next tick, which sees the event; copy_look
 * swaps one character's look for another's. */
KLY_TEST(runtime_ui_character_creator_and_look) {
    char root[512];
    KlyRuntime *rt = ui_runtime_files("ui-creator", root, sizeof root, NULL, 0);
    KLY_REQUIRE(rt);
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity a = kly_entity_new(ecs), b = kly_entity_new(ecs);
    kly_entity_set_guid(ecs, a, 0xa11ce);
    kly_entity_set_guid(ecs, b, 0xb0b);
    KlyCharacter c;
    kly_char_init(&c);
    kly_char_copy(kly_ensure(ecs, a, KlyCharacter), &c);
    c.seed = 77;
    kly_char_add_garment(&c, KLY_CHAR_GARMENT_TSHIRT, kly_v3(1, 0, 0));
    kly_char_copy(kly_ensure(ecs, b, KlyCharacter), &c);
    const KlyGameApi *g = kly_runtime_game_api(rt);
    KLY_EXPECT(g->char_copy_look(rt, a, b));
    KLY_EXPECT(kly_get(ecs, a, KlyCharacter) != NULL && kly_char_equal(kly_get(ecs, a, KlyCharacter), &c));
    KLY_EXPECT(!g->char_set_look(rt, a, 0));
    /* the creator */
    KLY_REQUIRE(g->char_creator(rt, b));
    KLY_EXPECT(kly_runtime_char_creator_open(rt));
    KLY_EXPECT(!g->char_creator(rt, a)); /* one at a time */
    kly_runtime_ui_update(rt, 1.0f / 60, 1280, 720);
    KlyGuiCtx *gui = kly_runtime_gui(rt);
    KlyEntity done = find_any(gui, "cc-done");
    KLY_REQUIRE(done);
    KlyEntity rnd = find_any(gui, "cc-random");
    KLY_REQUIRE(rnd);
    kly_gui_focus(gui, rnd);
    key(rt, KLY_KEY_RETURN, true);
    key(rt, KLY_KEY_RETURN, false);
    kly_runtime_ui_update(rt, 1.0f / 60, 0, 0);
    kly_gui_focus(gui, done);
    key(rt, KLY_KEY_RETURN, true);
    key(rt, KLY_KEY_RETURN, false);
    kly_runtime_ui_update(rt, 1.0f / 60, 0, 0);
    KLY_EXPECT(!kly_runtime_char_creator_open(rt));
    KLY_EXPECT(kly_get(ecs, b, KlyCharacter) != NULL && kly_char_equal(kly_get(ecs, b, KlyCharacter), &c)); /* not before a tick */
    kly_runtime_tick(rt);
    /* the tick sees the preview (the look shown while editing), its end,
     * then the result */
    KlyGameUiEvent ev;
    int32_t preview = -1, end = -1, result = -1;
    for (uint32_t i = 0; g->ui_event(rt, i, &ev); i++) {
        if (ev.type == KLY_GAME_UI_CHARACTER_PREVIEW && !strcmp(ev.action, "character.preview") && preview < 0) preview = (int32_t)i;
        if (ev.type == KLY_GAME_UI_CHARACTER_PREVIEW && !strcmp(ev.action, "character.preview.end")) end = (int32_t)i;
        if (ev.type == KLY_GAME_UI_CHARACTER) {
            result = (int32_t)i;
            KLY_EXPECT(ev.value == 1.0f);
        }
    }
    KLY_EXPECT(preview >= 0 && end > preview && result > end);
    KLY_EXPECT(kly_get(ecs, b, KlyCharacter) != NULL && !kly_char_equal(kly_get(ecs, b, KlyCharacter), &c)); /* randomized, then Done */
    /* while it is open the entity shows the look being edited, a tick at
     * a time; Cancel gives it its own look back */
    KlyCharacter before;
    kly_char_init(&before);
    kly_char_copy(&before, kly_get(ecs, b, KlyCharacter));
    KLY_REQUIRE(g->char_creator(rt, b));
    kly_runtime_ui_update(rt, 1.0f / 60, 0, 0);
    rnd = find_any(gui, "cc-random");
    KLY_REQUIRE(rnd);
    kly_gui_focus(gui, rnd);
    key(rt, KLY_KEY_RETURN, true);
    key(rt, KLY_KEY_RETURN, false);
    kly_runtime_ui_update(rt, 1.0f / 60, 0, 0);
    kly_runtime_tick(rt);
    KLY_EXPECT(kly_get(ecs, b, KlyCharacter) != NULL && !kly_char_equal(kly_get(ecs, b, KlyCharacter), &before)); /* the preview */
    KlyEntity cancel = find_any(gui, "cc-cancel");
    KLY_REQUIRE(cancel);
    kly_gui_focus(gui, cancel);
    key(rt, KLY_KEY_RETURN, true);
    key(rt, KLY_KEY_RETURN, false);
    kly_runtime_ui_update(rt, 1.0f / 60, 0, 0);
    KLY_EXPECT(!kly_runtime_char_creator_open(rt));
    kly_runtime_tick(rt);
    KLY_EXPECT(kly_get(ecs, b, KlyCharacter) != NULL && kly_char_equal(kly_get(ecs, b, KlyCharacter), &before));
    kly_char_fini(&before);
    /* an entity without a character: the preview's stand-in look goes again */
    KlyEntity d = kly_entity_new(ecs);
    kly_entity_set_guid(ecs, d, 0xd0d);
    KLY_REQUIRE(g->char_creator(rt, d));
    kly_runtime_ui_update(rt, 1.0f / 60, 0, 0);
    kly_runtime_tick(rt);
    KLY_EXPECT(kly_get(ecs, d, KlyCharacter) != NULL);
    kly_gui_focus(gui, find_any(gui, "cc-cancel"));
    key(rt, KLY_KEY_RETURN, true);
    key(rt, KLY_KEY_RETURN, false);
    kly_runtime_ui_update(rt, 1.0f / 60, 0, 0);
    kly_runtime_tick(rt);
    KLY_EXPECT(kly_get(ecs, d, KlyCharacter) == NULL);
    kly_char_fini(&c);
    kly_runtime_destroy(rt);
}
