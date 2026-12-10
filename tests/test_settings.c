#include "kly_test.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/settings.h"

#include <stdio.h>

static KlySettings *engine_settings(void) {
    KlySettings *s = kly_settings_create();
    kly_settings_register_engine_defaults(s);
    return s;
}

static const KlySettingCap g_full_caps[] = {
    { "display.hdr", 1 }, { "gpu.max_anisotropy", 16 }, { "gpu.upscaler", 1 }, { "gpu.upscaler.fsr", 1 },
    { "gpu.upscaler.temporal", 1 }, { "gpu.upscaler.plugin", 1 }, { "display.max_width", 7680 },
    { "display.max_height", 4320 },
};

KLY_TEST(settings_engine_table_is_complete) {
    KlySettings *s = engine_settings();
    static const char *cats[] = { "Display", "Anti-aliasing", "Detail", "Lighting", "Post-process", "Portals",
                                  "World shifts", "Audio" };
    KLY_REQUIRE(kly_settings_category_count(s) == KLY_ARRAY_COUNT(cats));
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(cats); ++i) KLY_EXPECT_STR(kly_settings_category(s, i), cats[i]);
    static const char *keys[] = {
        "display.window_mode", "display.width", "display.height", "display.render_scale", "display.vsync",
        "display.frame_cap", "display.hdr", "display.brightness", "display.fov", "render.aa.mode",
        "render.aa.sharpening", "render.aa.upscaler", "render.texture.quality", "render.anisotropy",
        "render.mesh_lod_bias", "render.hlod.distance", "render.view_distance", "render.foliage.density",
        "render.shadows.quality", "render.probes.budget", "render.shadows.cascades", "render.shadows.distance", "render.ao",
        "render.volumetric_fog", "render.post.bloom", "render.post.motion_blur", "render.post.auto_exposure",
        "render.post.depth_of_field",
        "render.post.chromatic_aberration", "render.post.film_grain", "render.post.grading", "render.portal.quality",
        "render.portal.recursion_depth", "render.portal.views_per_frame", "render.portal.resolution_scale",
        "render.shift.quality", "audio.master_volume",
    };
    KLY_EXPECT_EQ_INT(kly_settings_count(s), KLY_ARRAY_COUNT(keys));
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(keys); ++i) {
        int32_t idx = kly_settings_find(s, keys[i]);
        KLY_EXPECT(idx >= 0);
        KlySettingInfo info;
        KLY_REQUIRE(kly_settings_info(s, (uint32_t)idx, &info));
        KLY_EXPECT(info.label && info.label[0]);
        KLY_EXPECT(info.description && info.description[0]);
    }
    /* Portal quality: full or reduced, an enum backed by a reflected type. */
    KLY_EXPECT_STR(kly_setting_get_enum(s, "render.portal.quality"), "full");
    KlySettingInfo info;
    kly_settings_info(s, (uint32_t)kly_settings_find(s, "render.portal.quality"), &info);
    KLY_EXPECT_EQ_INT(info.option_count, 2);
    const KlyTypeDesc *t = kly_types_get(kly_settings_types(s), info.reflect_type);
    KLY_EXPECT_EQ_INT(t->kind, KLY_KIND_ENUM);
    KLY_EXPECT_STR(kly_enum_name(t, 1), "reduced");
    /* Defaults are the High preset. */
    KLY_EXPECT_EQ_INT(kly_settings_preset(s), KLY_PRESET_HIGH);
    /* The master volume: 0-100 %, full to start with, outside the presets. */
    KLY_EXPECT(kly_setting_get_float(s, "audio.master_volume") == 100.0);
    KLY_REQUIRE(kly_settings_apply_preset(s, "low"));
    KLY_EXPECT(kly_setting_get_float(s, "audio.master_volume") == 100.0);
    KLY_REQUIRE(kly_setting_set_float(s, "audio.master_volume", 150.0));
    KLY_EXPECT(kly_setting_get_float(s, "audio.master_volume") == 100.0); /* clamped */
    KLY_EXPECT_EQ_INT(kly_settings_preset(s), KLY_PRESET_LOW);            /* not a preset value */
    kly_settings_destroy(s);
}

KLY_TEST(settings_typed_values_are_clamped) {
    KlySettings *s = engine_settings();
    KLY_EXPECT(kly_setting_get_bool(s, "display.vsync"));
    KLY_EXPECT(kly_setting_set_bool(s, "display.vsync", false));
    KLY_EXPECT(!kly_setting_get_bool(s, "display.vsync"));
    KLY_EXPECT(kly_setting_set_int(s, "display.frame_cap", 1000));
    KLY_EXPECT_EQ_INT(kly_setting_get_int(s, "display.frame_cap"), 360);
    KLY_EXPECT(kly_setting_set_float(s, "display.frame_cap", 59.6));
    KLY_EXPECT_EQ_INT(kly_setting_get_int(s, "display.frame_cap"), 60);
    KLY_EXPECT(kly_setting_set_float(s, "display.render_scale", 0.93));
    KLY_EXPECT(kly_setting_get_float(s, "display.render_scale") == 0.95); /* snapped to 0.05 steps, exactly */
    KLY_EXPECT(kly_setting_set_float(s, "display.fov", -5));
    KLY_EXPECT_NEAR(kly_setting_get_float(s, "display.fov"), 60, 0);
    KLY_EXPECT(kly_setting_set_enum(s, "render.shadows.quality", "ultra"));
    KLY_EXPECT_STR(kly_setting_get_enum(s, "render.shadows.quality"), "ultra");
    kly_log_set_stderr(false);
    KLY_EXPECT(!kly_setting_set_enum(s, "render.shadows.quality", "insane"));
    KLY_EXPECT(!kly_setting_set(s, "render.shadows.quality", 17));
    KLY_EXPECT(!kly_setting_set(s, "no.such.key", 1));
    KLY_EXPECT(!kly_setting_set(s, "display.fov", NAN));
    KLY_EXPECT(!kly_setting_set_enum(s, "display.fov", "high"));
    kly_log_set_stderr(true);
    KLY_EXPECT(kly_setting_get_enum(s, "display.fov") == NULL);
    double v;
    KLY_EXPECT(!kly_setting_get(s, "no.such.key", &v));
    kly_settings_destroy(s);
}

KLY_TEST(settings_presets_and_custom) {
    KlySettings *s = engine_settings();
    KLY_REQUIRE(kly_settings_apply_preset(s, "low"));
    KLY_EXPECT_EQ_INT(kly_settings_preset(s), KLY_PRESET_LOW);
    KLY_EXPECT_STR(kly_setting_get_enum(s, "render.shadows.quality"), "low");
    KLY_EXPECT_STR(kly_setting_get_enum(s, "render.portal.quality"), "reduced");
    KLY_EXPECT_EQ_INT(kly_setting_get_int(s, "render.portal.views_per_frame"), 2);
    KLY_EXPECT_NEAR(kly_setting_get_float(s, "render.view_distance"), 1000, 0);
    /* Settings outside presets are untouched by them and don't break them. */
    kly_setting_set_float(s, "display.fov", 100);
    KLY_EXPECT_EQ_INT(kly_settings_preset(s), KLY_PRESET_LOW);
    KLY_REQUIRE(kly_settings_apply_preset(s, "ULTRA"));
    KLY_EXPECT_NEAR(kly_setting_get_float(s, "display.fov"), 100, 0);
    KLY_EXPECT_EQ_INT(kly_setting_get_int(s, "render.portal.recursion_depth"), 3);
    /* Setting a preset value to what it already is keeps the preset... */
    kly_setting_set_int(s, "render.shadows.cascades", 4);
    KLY_EXPECT_EQ_INT(kly_settings_preset(s), KLY_PRESET_ULTRA);
    /* ...switching one makes it Custom. */
    kly_setting_set_enum(s, "render.portal.quality", "reduced");
    KLY_EXPECT_EQ_INT(kly_settings_preset(s), KLY_PRESET_CUSTOM);
    KLY_EXPECT_STR(kly_preset_name(kly_settings_preset(s)), "custom");
    kly_log_set_stderr(false);
    KLY_EXPECT(!kly_settings_apply_preset(s, "epic"));
    kly_log_set_stderr(true);
    KLY_EXPECT(kly_settings_apply_preset(s, "Medium"));
    KLY_EXPECT_EQ_INT(kly_settings_preset(s), KLY_PRESET_MEDIUM);
    KLY_EXPECT(kly_settings_apply_preset(s, "custom"));
    KLY_EXPECT_EQ_INT(kly_settings_preset(s), KLY_PRESET_CUSTOM);
    KLY_EXPECT_STR(kly_setting_get_enum(s, "render.shadows.quality"), "medium");
    kly_settings_reset(s);
    KLY_EXPECT_EQ_INT(kly_settings_preset(s), KLY_PRESET_HIGH);
    KLY_EXPECT_NEAR(kly_setting_get_float(s, "display.fov"), 90, 0);
    kly_settings_destroy(s);
}

KLY_TEST(settings_capabilities_hide_and_clamp) {
    KlySettings *s = engine_settings();
    /* No capabilities: HDR and upscalers are hidden and can't be set. */
    int32_t hdr = kly_settings_find(s, "display.hdr");
    KlySettingInfo info;
    kly_settings_info(s, (uint32_t)hdr, &info);
    KLY_EXPECT(!info.supported);
    KLY_EXPECT(!kly_setting_set_bool(s, "display.hdr", true));
    KLY_EXPECT(!kly_setting_get_bool(s, "display.hdr"));
    uint32_t idx[64];
    uint32_t n = kly_settings_visible(s, 0, idx, 64);
    for (uint32_t i = 0; i < n; ++i) KLY_EXPECT(idx[i] != (uint32_t)hdr);
    /* A GPU limited to 4x anisotropy clamps the range and the value. */
    KlySettingCap caps[] = { { "gpu.max_anisotropy", 4 }, { "gpu.upscaler", 1 }, { "gpu.upscaler.fsr", 1 } };
    kly_settings_set_caps(s, caps, KLY_ARRAY_COUNT(caps));
    KLY_EXPECT_EQ_INT(kly_settings_cap(s, "gpu.max_anisotropy", 0), 4);
    KLY_EXPECT_EQ_INT(kly_setting_get_int(s, "render.anisotropy"), 4);
    kly_settings_info(s, (uint32_t)kly_settings_find(s, "render.anisotropy"), &info);
    KLY_EXPECT_NEAR(info.max, 4, 0);
    kly_setting_set_int(s, "render.anisotropy", 16);
    KLY_EXPECT_EQ_INT(kly_setting_get_int(s, "render.anisotropy"), 4);
    /* Only FSR is available: other upscaler options are hidden and rejected. */
    int32_t up = kly_settings_find(s, "render.aa.upscaler");
    kly_settings_info(s, (uint32_t)up, &info);
    KLY_EXPECT(info.supported);
    KlySettingOptionInfo o;
    uint32_t visible = 0;
    for (uint32_t i = 0; i < info.option_count; ++i) {
        KLY_REQUIRE(kly_settings_option(s, (uint32_t)up, i, &o));
        visible += o.supported;
    }
    KLY_EXPECT_EQ_INT(visible, 2);
    KLY_EXPECT(kly_setting_set_enum(s, "render.aa.upscaler", "fsr"));
    KLY_EXPECT(!kly_setting_set_enum(s, "render.aa.upscaler", "temporal"));
    /* Losing the capability falls back to a supported value. */
    kly_settings_set_caps(s, caps, 1);
    KLY_EXPECT_STR(kly_setting_get_enum(s, "render.aa.upscaler"), "off");
    kly_settings_set_caps(s, g_full_caps, KLY_ARRAY_COUNT(g_full_caps));
    KLY_EXPECT(kly_setting_set_bool(s, "display.hdr", true));
    KLY_EXPECT(kly_setting_set_int(s, "render.anisotropy", 16));
    KLY_EXPECT_EQ_INT(kly_setting_get_int(s, "render.anisotropy"), 16);
    kly_settings_destroy(s);
}

typedef struct Seen {
    int calls;
    char last_key[64];
    double last_old, last_new;
    uint32_t self_handle;
    KlySettings *s;
} Seen;

static void on_change(KlySettings *s, const char *key, double old_v, double new_v, void *user) {
    Seen *seen = user;
    seen->calls++;
    snprintf(seen->last_key, sizeof seen->last_key, "%s", key);
    seen->last_old = old_v;
    seen->last_new = new_v;
}

static void once(KlySettings *s, const char *key, double old_v, double new_v, void *user) {
    Seen *seen = user;
    seen->calls++;
    kly_settings_remove_callback(s, seen->self_handle);
}

KLY_TEST(settings_callbacks_and_pending_queues) {
    KlySettings *s = engine_settings();
    Seen all = { 0 }, portal = { 0 }, one = { 0 };
    uint32_t h_all = kly_settings_on_change(s, NULL, on_change, &all);
    kly_settings_on_change(s, "render.portal.", on_change, &portal);
    one.self_handle = kly_settings_on_change(s, "", once, &one);
    /* Immediate: applied and announced on set. */
    kly_setting_set_float(s, "display.fov", 75);
    KLY_EXPECT_EQ_INT(all.calls, 1);
    KLY_EXPECT_STR(all.last_key, "display.fov");
    KLY_EXPECT_NEAR(all.last_old, 90, 0);
    KLY_EXPECT_NEAR(all.last_new, 75, 0);
    KLY_EXPECT_EQ_INT(portal.calls, 0);
    KLY_EXPECT_EQ_INT(one.calls, 1);
    /* Next-frame: queued until the renderer applies it. */
    kly_setting_set_enum(s, "render.portal.quality", "reduced");
    kly_setting_set_enum(s, "render.shadows.quality", "low");
    KLY_EXPECT_EQ_INT(all.calls, 1);
    KLY_EXPECT_EQ_INT(kly_settings_pending_count(s, KLY_APPLY_NEXT_FRAME), 2);
    KLY_EXPECT_STR(kly_settings_pending_key(s, KLY_APPLY_NEXT_FRAME, 0), "render.portal.quality");
    double applied;
    kly_setting_applied(s, "render.portal.quality", &applied);
    KLY_EXPECT_NEAR(applied, 0, 0);
    KLY_EXPECT_STR(kly_setting_get_enum(s, "render.portal.quality"), "reduced");
    /* Changing one back cancels it. */
    kly_setting_set_enum(s, "render.shadows.quality", "high");
    KLY_EXPECT_EQ_INT(kly_settings_pending_count(s, KLY_APPLY_NEXT_FRAME), 1);
    KLY_EXPECT_EQ_INT(kly_settings_apply_pending(s, KLY_APPLY_NEXT_FRAME), 1);
    KLY_EXPECT_EQ_INT(kly_settings_pending_count(s, KLY_APPLY_NEXT_FRAME), 0);
    KLY_EXPECT_EQ_INT(portal.calls, 1);
    KLY_EXPECT_EQ_INT(all.calls, 2);
    kly_setting_applied(s, "render.portal.quality", &applied);
    KLY_EXPECT_NEAR(applied, 1, 0);
    /* Restart-cost settings wait for the next start. */
    kly_setting_set_enum(s, "render.texture.quality", "ultra");
    KLY_EXPECT_EQ_INT(kly_settings_pending_count(s, KLY_APPLY_RESTART), 1);
    KLY_EXPECT_EQ_INT(kly_settings_apply_pending(s, KLY_APPLY_NEXT_FRAME), 0);
    KLY_EXPECT_EQ_INT(kly_settings_pending_count(s, KLY_APPLY_RESTART), 1);
    KLY_EXPECT_EQ_INT(kly_settings_apply_pending(s, KLY_APPLY_RESTART), 1);
    KLY_EXPECT_EQ_INT(all.calls, 3);
    /* A preset change applies every immediate value at once and queues the rest. */
    kly_settings_remove_callback(s, h_all);
    kly_settings_apply_preset(s, "low");
    KLY_EXPECT_EQ_INT(all.calls, 3);
    KLY_EXPECT(kly_settings_pending_count(s, KLY_APPLY_NEXT_FRAME) > 5);
    KLY_EXPECT_EQ_INT(one.calls, 1);
    kly_settings_destroy(s);
}

KLY_TEST(settings_user_file_roundtrip) {
    KlySettings *s = engine_settings();
    kly_settings_set_caps(s, g_full_caps, KLY_ARRAY_COUNT(g_full_caps));
    kly_settings_apply_preset(s, "medium");
    kly_setting_set_float(s, "display.fov", 105);
    kly_setting_set_bool(s, "display.hdr", true);
    kly_setting_set_float(s, "display.brightness", 1.37);
    kly_setting_set_enum(s, "render.aa.upscaler", "temporal");
    KlyStrBuf a = { 0 }, b = { 0 };
    kly_settings_write_kdl(s, &a);
    kly_settings_write_kdl(s, &b);
    KLY_EXPECT_STR(kly_sb_cstr(&a), kly_sb_cstr(&b));
    const char *text = kly_sb_cstr(&a);
    KLY_EXPECT(strstr(text, "preset=\"medium\"") != NULL);
    KLY_EXPECT(strstr(text, "display.fov 105.0") != NULL);
    KLY_EXPECT(strstr(text, "display.brightness 1.37\n") != NULL);
    KLY_EXPECT(strstr(text, "render.aa.upscaler \"temporal\"") != NULL);
    KLY_EXPECT(strstr(text, "render.shadows.quality") == NULL); /* follows the preset: not stored */
    /* Sorted by key. */
    KLY_EXPECT(strstr(text, "display.brightness") < strstr(text, "display.fov"));
    KLY_EXPECT(strstr(text, "display.fov") < strstr(text, "display.hdr"));

    char path[512];
    snprintf(path, sizeof path, "%s/settings.user", kly_test_tmpdir());
    KLY_REQUIRE(kly_settings_save_user(s, path));
    KlySettings *t = engine_settings();
    kly_settings_set_caps(t, g_full_caps, KLY_ARRAY_COUNT(g_full_caps));
    KlyStrBuf warn = { 0 };
    KLY_REQUIRE(kly_settings_load_user(t, path, &warn));
    KLY_EXPECT_EQ_INT(warn.len, 0);
    KLY_EXPECT_EQ_INT(kly_settings_preset(t), KLY_PRESET_MEDIUM);
    for (uint32_t i = 0; i < kly_settings_count(s); ++i) {
        KlySettingInfo info;
        kly_settings_info(s, i, &info);
        double x, y;
        kly_setting_get(s, info.key, &x);
        kly_setting_get(t, info.key, &y);
        if (x != y) fprintf(stderr, "    mismatch %s: %g vs %g\n", info.key, x, y);
        KLY_EXPECT(x == y);
    }
    KlyStrBuf c = { 0 };
    kly_settings_write_kdl(t, &c);
    KLY_EXPECT_STR(kly_sb_cstr(&c), kly_sb_cstr(&a));
    /* Loading queues restart and next-frame changes like any other change. */
    KLY_EXPECT(kly_settings_pending_count(t, KLY_APPLY_RESTART) >= 1);
    /* Hand-edited files: unknown keys and bad values are skipped with warnings. */
    kly_sb_clear(&warn);
    KLY_REQUIRE(kly_settings_read_kdl(t, KLY_STR("settings version=1 preset=custom\n"
                                                 "display.fov \"wide\"\n"
                                                 "render.shadows.quality ultra\n"
                                                 "render.raytracing #true\n"
                                                 "render.ao insane\n"),
                                      &warn));
    KLY_EXPECT(strstr(kly_sb_cstr(&warn), "unknown setting 'render.raytracing'") != NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&warn), "bad value for 'display.fov'") != NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&warn), "bad value for 'render.ao'") != NULL);
    KLY_EXPECT_STR(kly_setting_get_enum(t, "render.shadows.quality"), "ultra");
    KLY_EXPECT_NEAR(kly_setting_get_float(t, "display.fov"), 90, 0);
    KLY_EXPECT_EQ_INT(kly_settings_preset(t), KLY_PRESET_CUSTOM);
    kly_sb_clear(&warn);
    KLY_EXPECT(!kly_settings_read_kdl(t, KLY_STR("settings {"), &warn));
    KLY_EXPECT(warn.len > 0);
    KLY_EXPECT(!kly_settings_load_user(t, "/nonexistent/settings.user", NULL));
    kly_sb_free(&a);
    kly_sb_free(&b);
    kly_sb_free(&c);
    kly_sb_free(&warn);
    kly_settings_destroy(t);
    kly_settings_destroy(s);
}

KLY_TEST(settings_describe_for_options_screen) {
    KlySettings *s = engine_settings();
    uint32_t total = 0;
    for (uint32_t c = 0; c < kly_settings_category_count(s); ++c) {
        uint32_t idx[64];
        uint32_t n = kly_settings_visible(s, c, idx, 64);
        for (uint32_t i = 1; i < n; ++i) KLY_EXPECT(idx[i] > idx[i - 1]); /* registration order */
        total += n;
    }
    KLY_EXPECT_EQ_INT(total, kly_settings_count(s) - 2); /* HDR and upscaler need capabilities */
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    kly_settings_describe(s, &doc);
    KlyStrBuf a = { 0 };
    kly_kdl_write(&doc.root, &a);
    KLY_EXPECT(strstr(kly_sb_cstr(&a), "category \"Portals\"") != NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&a), "render.portal.quality") != NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&a), "option \"reduced\" label=\"Reduced\"") != NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&a), "display.hdr") == NULL);
    const KlyKdlNode *first = kly_kdl_child(&doc.root, "category");
    KLY_REQUIRE(first);
    KLY_EXPECT_STR(kly_kdl_as_str(kly_kdl_get_arg(first, 0), NULL), "Display");
    kly_kdl_free(&doc);
    /* Same registry, same description. */
    kly_kdl_init(&doc);
    kly_settings_describe(s, &doc);
    KlyStrBuf b = { 0 };
    kly_kdl_write(&doc.root, &b);
    KLY_EXPECT_STR(kly_sb_cstr(&a), kly_sb_cstr(&b));
    /* The description parses back as KDL. */
    KlyKdlDoc back;
    kly_kdl_init(&back);
    KLY_EXPECT(kly_kdl_parse(&back, kly_sb_str(&a)));
    kly_kdl_free(&back);
    kly_kdl_free(&doc);
    kly_sb_free(&a);
    kly_sb_free(&b);
    kly_settings_destroy(s);
}

KLY_TEST(settings_registration_rules) {
    KlySettings *s = kly_settings_create();
    kly_log_set_stderr(false);
    KlySettingDesc d = { .key = "input.mouse.sensitivity", .label = "Mouse sensitivity", .category = "Controls",
                         .type = KLY_SETTING_FLOAT, .min = 0.1, .max = 10, .default_value = 1 };
    KLY_EXPECT(kly_settings_register(s, &d));
    KLY_EXPECT(!kly_settings_register(s, &d)); /* duplicate */
    KlySettingDesc e = { .key = "x.enum", .category = "X", .type = KLY_SETTING_ENUM };
    KLY_EXPECT(!kly_settings_register(s, &e)); /* no options */
    KlySettingDesc r = { .key = "x.range", .category = "X", .type = KLY_SETTING_INT, .min = 5, .max = 1 };
    KLY_EXPECT(!kly_settings_register(s, &r));
    KlySettingDesc nokey = { .category = "X" };
    KLY_EXPECT(!kly_settings_register(s, &nokey));
    /* Defaults outside the range are clamped at registration. */
    KlySettingDesc c = { .key = "x.clamped", .category = "X", .type = KLY_SETTING_INT, .min = 0, .max = 3,
                         .default_value = 9 };
    KLY_EXPECT(kly_settings_register(s, &c));
    KLY_EXPECT_EQ_INT(kly_setting_get_int(s, "x.clamped"), 3);
    kly_log_set_stderr(true);
    /* Games can register their own settings beside the engine's. */
    KLY_EXPECT(kly_setting_set_float(s, "input.mouse.sensitivity", 2.5));
    KLY_EXPECT_NEAR(kly_setting_get_float(s, "input.mouse.sensitivity"), 2.5, 0);
    KLY_EXPECT_EQ_INT(kly_settings_category_count(s), 2);
    kly_settings_destroy(s);
}

/* A change callback may register settings (a mod enabling its options), which
 * grows the settings table while the change is being dispatched. */
static int g_late_calls;
static void register_more(KlySettings *s, const char *key, double old_v, double new_v, void *user) {
    for (int i = 0; i < 64; ++i) {
        char k[32];
        snprintf(k, sizeof k, "mod.option%d", i);
        kly_settings_register(s, &(KlySettingDesc){ .key = k, .category = "Mod", .type = KLY_SETTING_BOOL });
    }
}
static void count_late(KlySettings *s, const char *key, double old_v, double new_v, void *user) {
    if (strcmp(key, "game.toggle") == 0) g_late_calls++;
}

KLY_TEST(settings_callback_may_register_settings) {
    KlySettings *s = kly_settings_create();
    kly_settings_register(s, &(KlySettingDesc){ .key = "game.toggle", .category = "Game", .type = KLY_SETTING_BOOL });
    g_late_calls = 0;
    kly_settings_on_change(s, "game.", register_more, NULL);
    kly_settings_on_change(s, "game.", count_late, NULL);
    KLY_EXPECT(kly_setting_set_bool(s, "game.toggle", true));
    KLY_EXPECT_EQ_INT(g_late_calls, 1);
    KLY_EXPECT_EQ_INT(kly_settings_count(s), 65);
    kly_settings_destroy(s);
}
