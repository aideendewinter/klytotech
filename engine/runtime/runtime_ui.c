/* The game UI: kgui driven by the runtime (see "game UI" in runtime.h).
 *
 * UI nodes live in an ECS of their own, so creating, animating and destroying
 * them never touches simulation state, digests, saves or entity ids; data
 * bindings read the simulation ECS. The text backend is text.h (FreeType,
 * HarfBuzz, MSDF atlases) with the given fonts, else the project's
 * ui/fonts, else the engine's default face (Inter, kly_text_default_font). Presentation only: nothing here feeds the simulation except the
 * input the UI leaves to the game and the settings the player changes, which
 * apply at frame boundaries.
 *
 * Drawing. The frame's draw list becomes GPU draw data (kly/render_ui.h)
 * through RtFrame.ui: the renderer draws it after post-processing as
 * batched quads with MSDF text, uploading the atlas pages' dirty
 * rectangles. The CPU rasteriser at the end (kly_runtime_ui_composite) is
 * the reference the GPU pass is tested against: rounded solid quads with
 * borders and MSDF glyphs shaded with kly_text_sdf_coverage, exactly what
 * the glyph shader computes. Image quads are GPU only (bindless textures);
 * the reference skips them. */
#include "runtime_internal.h"

#include "kly/char_creator.h"
#include "kly/kdl.h"
#include "kly/kgui.h"
#include "kly/render_assets.h"
#include "kly/render_ui.h"
#include "kly/text.h"

#include <math.h>

typedef struct RtSettingChange {
    char *key;
    double value;
} RtSettingChange;

struct RtUi {
    KlyRuntime *rt;
    KlyEcs *ecs;              /* UI nodes only */
    KlyText *text;            /* the given, the project's or the default font */
    KlyGuiCtx *gui;
    KlyGuiStrings *strings;
    char lang[32];            /* the string tables' language ("" = none) */
    KlyEntity hud, options, credits;
    uint32_t width, height;
    KlyVec(RtSettingChange) pending;
    /* the options screen's descriptions (strings owned by the settings) */
    KlyVec(KlyGuiSettingDesc) descs;
    KlyVec(const char *) enum_names;
    const KlyGuiDrawList *dl; /* of the last update */
    KlyRuntimeUiEventFn on_event;  /* the game's handler of the events the runtime leaves */
    KlyCharCreator *creator;       /* kly_runtime_char_creator: open for creator_guid */
    uint64_t creator_guid;
    /* the creator's stand: an ECS of its own (never the simulation's) with
     * a stand-in at the entity's place, where the creator writes the look
     * it shows, and the camera it aims; what it shows goes to the entity
     * as preview events (creator_preview) */
    KlyEcs *pecs;
    KlyEntity pchar, pcam;
    uint64_t preview_sent;         /* what the last preview event carried (hash) */
    char *creator_original;        /* the entity's look when it opened (KDL; NULL: it had none) */
    float creator_fov;             /* degrees: the view's while the creator aims it */
    char *creator_presets;         /* the project's assets/characters */
    KlyVec(char *) layout_names;   /* layouts scripts showed (ui/<name>.kui) and their roots */
    KlyVec(KlyEntity) layout_roots;
    KlyVec(uint64_t) image_keys;   /* textures image="path" nodes hold (released with the UI) */
    void *on_event_user;
    uint64_t updates;
    /* the project's content: its sheets, and a hash of the files (hot reload) */
    KlyVec(KlyGuiSheetId) sheets;
    uint64_t content_hash;
    float poll_time;
    uint32_t reloads;
    /* GPU draw data of the last rt_ui_draw */
    KlyVec(KlyUiQuad) gpu_quads;
    KlyVec(KlyUiBatch) gpu_batches;
};

/* The default look of the generated options screen; the project's own
 * .kstyle sheets (in ui/) load after it and win. */
static const char default_style[] =
    "style \"scroll.options\" { position \"absolute\"; left 120; top 60; width 720; height 520; padding 16;\n"
    "    background \"#141820e8\"; radius 8; gap 12 }\n"
    "style \".options-section\" { gap 6 }\n"
    "style \".options-header\" { color \"#f0d890\"; font-size 22 }\n"
    "style \".options-row\" { gap 12; padding 4 }\n"
    "style \".options-label\" { color \"#e8e8e8\"; font-size 16 }\n"
    "style \".options-control\" { min-width 140; padding 4; background \"#2a3040\"; radius 4 }\n"
    "style \".options-control:focus\" { border-color \"#f0d890\"; border-width 2 }\n"
    "style \"scroll.credits\" { position \"absolute\"; left 120; top 60; width 720; height 520; padding 16;\n"
    "    background \"#141820f0\"; radius 8; gap 10 }\n"
    "style \".credits-title\" { color \"#f0d890\"; font-size 26 }\n"
    "style \".credits-project\" { color \"#e8e8e8\"; font-size 20 }\n"
    "style \".credits-heading\" { color \"#f0d890\"; font-size 18 }\n"
    "style \".credits-body\" { color \"#d0d0d0\"; font-size 14; text-wrap #true }\n"
    "style \".credits-engine\" { color \"#a0a8b8\"; font-size 14 }\n"
    "style \".credits-close\" { padding 6; background \"#2a3040\"; radius 4 }\n"
    "style \".credits-close:focus\" { border-color \"#f0d890\"; border-width 2 }\n";

/* ---- creation ---- */

static void load_fonts(RtUi *ui, const KlyRuntimeFont *fonts, uint32_t count) {
    KlyVec(uint32_t) faces = { 0 };
    for (uint32_t i = 0; i < count; ++i) {
        if (!fonts[i].data || !fonts[i].size) continue;
        if (!ui->text) ui->text = kly_text_create(NULL);
        uint32_t f = kly_text_face_add(ui->text, fonts[i].data, fonts[i].size, 0);
        if (f != KLY_TEXT_INVALID) kly_vec_push(&faces, f);
        else kly_log_warn("runtime: UI font %s did not load", fonts[i].name ? fonts[i].name : "(unnamed)");
    }
    if (faces.len) kly_text_font_add(ui->text, "default", faces.data, faces.len); /* a fallback chain */
    kly_vec_free(&faces);
}

/* <project>/ui/fonts/ *.ttf|otf, sorted, when the runtime was given none. */
static void load_project_fonts(RtUi *ui, const char *project) {
    if (!project) return;
    KlyStrBuf dir = { 0 };
    kly_sb_appendf(&dir, "%s/ui/fonts", project);
    KlyPathList names = { 0 };
    KlyVec(KlyRuntimeFont) fonts = { 0 };
    KlyVec(char *) blobs = { 0 };
    if (kly_fs_list(kly_sb_cstr(&dir), &names)) {
        kly_vec_foreach(char *, n, &names) {
            KlyStr ext = kly_path_extension(kly_str(*n));
            if (!kly_str_eq_c(ext, "ttf") && !kly_str_eq_c(ext, "otf")) continue;
            KlyStrBuf p = { 0 };
            kly_path_join(&p, kly_sb_cstr(&dir), *n);
            size_t size = 0;
            char *data = kly_fs_read(kly_sb_cstr(&p), &size);
            if (data) {
                kly_vec_push(&blobs, data);
                kly_vec_push(&fonts, ((KlyRuntimeFont){ data, size, *n }));
            }
            kly_sb_free(&p);
        }
    }
    load_fonts(ui, fonts.data, fonts.len);
    kly_vec_foreach(char *, b, &blobs) kly_free(*b);
    kly_vec_free(&blobs);
    kly_vec_free(&fonts);
    kly_fs_list_free(&names);
    kly_sb_free(&dir);
}

/* ---- string tables ----
 * ui/strings/<lang>.kstrings: kly_gui_strings_load's KDL, one table per
 * language (`strings lang="fr" name="Français" { ... }`). The setting
 * interface.language picks one (default "en" if there is such a table,
 * else the first); keys it lacks come from the default language's table,
 * then show as the key. */

typedef struct RtLang {
    char code[32];
    char name[64];
    char path[600];
} RtLang;

/* The project's languages, sorted by code. */
static uint32_t project_langs(const char *project, RtLang *out, uint32_t cap) {
    if (!project) return 0;
    KlyStrBuf dir = { 0 };
    kly_sb_appendf(&dir, "%s/ui/strings", project);
    KlyPathList names = { 0 };
    uint32_t n = 0;
    if (kly_fs_list(kly_sb_cstr(&dir), &names)) {
        kly_vec_foreach(char *, nm, &names) {
            if (n >= cap || !kly_str_eq_c(kly_path_extension(kly_str(*nm)), "kstrings")) continue;
            RtLang *l = &out[n];
            KlyStr stem = kly_path_stem(kly_str(*nm));
            snprintf(l->code, sizeof l->code, "%.*s", KLY_STR_ARG(stem));
            snprintf(l->name, sizeof l->name, "%s", l->code);
            snprintf(l->path, sizeof l->path, "%s/%s", kly_sb_cstr(&dir), *nm);
            size_t size = 0;
            char *text = kly_fs_read(l->path, &size);
            KlyKdlDoc doc;
            kly_kdl_init(&doc);
            if (text && kly_kdl_parse(&doc, (KlyStr){ text, size }) && doc.root.first_child) {
                const KlyKdlNode *t = doc.root.first_child;
                const char *lang = kly_kdl_as_str(kly_kdl_get_prop(t, "lang"), NULL);
                const char *name = kly_kdl_as_str(kly_kdl_get_prop(t, "name"), NULL);
                if (lang && lang[0]) snprintf(l->code, sizeof l->code, "%s", lang);
                snprintf(l->name, sizeof l->name, "%s", name && name[0] ? name : l->code);
            }
            kly_kdl_free(&doc);
            kly_free(text);
            n++;
        }
    }
    kly_fs_list_free(&names);
    kly_sb_free(&dir);
    return n;
}

#define RT_MAX_LANGS 64

static uint32_t default_lang(const RtLang *langs, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i)
        if (!strcmp(langs[i].code, "en")) return i;
    return 0;
}

void rt_ui_register_language(KlyRuntime *rt) {
    RtLang langs[RT_MAX_LANGS];
    uint32_t n = project_langs(rt->project_path, langs, RT_MAX_LANGS);
    if (!n) return;
    KlySettingOption opts[RT_MAX_LANGS];
    for (uint32_t i = 0; i < n; ++i) opts[i] = (KlySettingOption){ langs[i].code, langs[i].name, NULL };
    kly_settings_register(rt->settings, &(KlySettingDesc){
        .key = KLY_RUNTIME_LANGUAGE_KEY, .label = "Language", .category = "Interface", .type = KLY_SETTING_ENUM,
        .options = opts, .option_count = n, .default_value = (double)default_lang(langs, n),
        .apply = KLY_APPLY_IMMEDIATE });
}

/* The built-in strings (the options screen's), then the default language's
 * table, then the chosen one's over it. */
static void load_strings(RtUi *ui) {
    KlyRuntime *rt = ui->rt;
    const char *want = rt->settings ? kly_setting_get_enum(rt->settings, KLY_RUNTIME_LANGUAGE_KEY) : NULL;
    KlyGuiStrings *s = kly_gui_strings_create("en", NULL);
    kly_gui_strings_set(s, "options.off", KLY_GUI_PLURAL_OTHER, "Off");
    kly_gui_strings_set(s, "options.on", KLY_GUI_PLURAL_OTHER, "On");
    kly_gui_strings_set(s, "options.preset", KLY_GUI_PLURAL_OTHER, "Quality preset");
    static const char *const presets[][2] = { { "options.preset.low", "Low" }, { "options.preset.medium", "Medium" },
                                              { "options.preset.high", "High" }, { "options.preset.ultra", "Ultra" },
                                              { "options.preset.custom", "Custom" }, { "credits.title", "Credits" },
                                              { "credits.open", "Credits" }, { "credits.close", "Back" } };
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(presets); ++i)
        kly_gui_strings_set(s, presets[i][0], KLY_GUI_PLURAL_OTHER, presets[i][1]);
    RtLang langs[RT_MAX_LANGS];
    uint32_t n = project_langs(rt->project_path, langs, RT_MAX_LANGS);
    ui->lang[0] = 0;
    if (n) {
        uint32_t d = default_lang(langs, n), c = d;
        for (uint32_t i = 0; i < n; ++i)
            if (want && !strcmp(langs[i].code, want)) c = i;
        uint32_t order[2] = { d, c };
        for (uint32_t k = 0; k < (c == d ? 1u : 2u); ++k) {
            size_t size = 0;
            char *text = kly_fs_read(langs[order[k]].path, &size);
            if (!text || !kly_gui_strings_load(s, (KlyStr){ text, size })) kly_log_warn("runtime: string table %s did not load", langs[order[k]].path);
            kly_free(text);
        }
        snprintf(ui->lang, sizeof ui->lang, "%s", langs[c].code);
    }
    kly_gui_set_strings(ui->gui, s);
    kly_gui_strings_destroy(ui->strings);
    ui->strings = s;
}

const char *kly_runtime_ui_language(const KlyRuntime *rt) { return rt->ui ? rt->ui->lang : ""; }

/* The project's UI files in load order: ui/ *.kstyle (sorted), then
 * ui/hud.kui (last; it may not exist). */
static void project_ui_files(const char *project, KlyPathList *out) {
    KlyStrBuf dir = { 0 };
    kly_sb_appendf(&dir, "%s/ui", project);
    KlyPathList names = { 0 };
    if (kly_fs_list(kly_sb_cstr(&dir), &names)) {
        kly_vec_foreach(char *, n, &names) {
            if (!kly_str_eq_c(kly_path_extension(kly_str(*n)), "kstyle")) continue;
            KlyStrBuf p = { 0 };
            kly_path_join(&p, kly_sb_cstr(&dir), *n);
            kly_vec_push(out, kly_strdup(kly_sb_cstr(&p)));
            kly_sb_free(&p);
        }
    }
    kly_fs_list_free(&names);
    RtLang langs[RT_MAX_LANGS];
    uint32_t nl = project_langs(project, langs, RT_MAX_LANGS);
    for (uint32_t i = 0; i < nl; ++i) kly_vec_push(out, kly_strdup(langs[i].path)); /* string tables: reloaded with them */
    kly_sb_appendf(&dir, "/hud.kui");
    kly_vec_push(out, kly_strdup(kly_sb_cstr(&dir)));
    kly_sb_free(&dir);
}

/* Hash of the names and bytes of the project's UI files. */
static uint64_t project_ui_hash(const char *project) {
    KlyPathList files = { 0 };
    project_ui_files(project, &files);
    uint64_t h = 0x6b75696bull;
    kly_vec_foreach(char *, f, &files) {
        size_t n = 0;
        char *text = kly_fs_read(*f, &n);
        h = kly_hash_bytes(*f, strlen(*f), h);
        h = text ? kly_hash_bytes(text, n, h) : h + 1;
        kly_free(text);
    }
    kly_fs_list_free(&files);
    return h;
}

static void load_project_ui(RtUi *ui, const char *project) {
    if (!project) return;
    KlyPathList files = { 0 };
    project_ui_files(project, &files);
    for (uint32_t i = 0; i + 1 < files.len; ++i) {
        if (!kly_str_eq_c(kly_path_extension(kly_str(files.data[i])), "kstyle")) continue;
        KlyGuiSheetId id = kly_gui_load_style_file(ui->gui, files.data[i]);
        if (id) kly_vec_push(&ui->sheets, id);
    }
    const char *hud = files.data[files.len - 1];
    if (kly_fs_exists(hud)) ui->hud = kly_gui_load_kui_file(ui->gui, KLY_ENTITY_NULL, hud);
    kly_fs_list_free(&files);
    ui->content_hash = project_ui_hash(project);
}

/* Loads the project's style sheets and HUD again (the options screen and
 * anything the game built stay). */
bool kly_runtime_ui_reload(KlyRuntime *rt) {
    RtUi *ui = rt->ui;
    if (!ui) return false;
    kly_vec_foreach(KlyGuiSheetId, id, &ui->sheets) kly_gui_unload_style(ui->gui, *id);
    kly_vec_clear(&ui->sheets);
    if (ui->hud) kly_gui_node_destroy(ui->gui, ui->hud);
    ui->hud = KLY_ENTITY_NULL;
    load_project_ui(ui, rt->project_path);
    load_strings(ui);
    ui->reloads++;
    return true;
}

uint32_t kly_runtime_ui_reloads(const KlyRuntime *rt) { return rt->ui ? rt->ui->reloads : 0; }


/* image="path": the cooked image's texture through the renderer (none
 * headless); its size from the cooked file's header. */
static bool resolve_image(void *user, const char *path, uint32_t *texture, float *w, float *h) {
    RtUi *ui = user;
    KlyRuntime *rt = ui->rt;
    uint64_t guid = rt->assets ? kly_assets_find(rt->assets, path) : 0;
    KlyRenderer *rr = kly_runtime_renderer(rt);
    if (!guid) {
        kly_log_warn("runtime: UI image %s is not an asset", path);
        return false;
    }
    KlyMappedFile f;
    if (kly_assets_map(rt->assets, guid, &f)) {
        KlyImageView v;
        if (kly_cooked_image_view(f.data, f.size, &v) && v.info) {
            *w = (float)v.info->width;
            *h = (float)v.info->height;
        }
        kly_cooked_unmap(&f);
    }
    if (!rr || !rt->render) return true; /* sized, not drawn */
    uint64_t key = 0;
    uint32_t idx = kly_scene_assets_texture(rt_render_scene(rt->render), rr, guid, false, &key);
    if (key) kly_vec_push(&ui->image_keys, key);
    *texture = idx == KLY_BINDLESS_NONE ? 0 : idx;
    return true;
}

RtUi *rt_ui_create(KlyRuntime *rt, const KlyRuntimeFont *fonts, uint32_t font_count) {
    RtUi *ui = KLY_NEW(RtUi);
    ui->rt = rt;
    ui->ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    if (font_count) load_fonts(ui, fonts, font_count);
    else load_project_fonts(ui, rt->project_path);
    /* none (or none that loaded): the engine's default face, so a new
     * project's HUD has readable text */
    if (!ui->text) ui->text = kly_text_create(NULL);
    if (kly_text_font_find(ui->text, NULL) == KLY_TEXT_INVALID) kly_text_add_default_font(ui->text);
    ui->gui = kly_gui_create(&(KlyGuiDesc){ .ecs = ui->ecs, .data_ecs = rt->ecs,
                                            .fonts = ui->text ? kly_text_backend(ui->text) : NULL });
    load_strings(ui);
    kly_gui_set_image_resolver(ui->gui, resolve_image, ui);
    ui->width = 1280;
    ui->height = 720;
    kly_gui_set_viewport(ui->gui, (float)ui->width, (float)ui->height, (KlyGuiInsets){ 0 });
    kly_gui_load_style(ui->gui, KLY_STR(default_style), "runtime");
    load_project_ui(ui, rt->project_path);
    return ui;
}

void rt_ui_destroy(RtUi *ui) {
    if (!ui) return;
    kly_vec_foreach(RtSettingChange, c, &ui->pending) kly_free(c->key);
    kly_vec_free(&ui->pending);
    kly_vec_free(&ui->descs);
    kly_vec_free(&ui->enum_names);
    kly_vec_free(&ui->gpu_quads);
    kly_vec_free(&ui->gpu_batches);
    kly_vec_free(&ui->sheets);
    if (ui->creator) kly_char_creator_close(ui->creator);
    kly_free(ui->creator_original);
    kly_free(ui->creator_presets);
    if (ui->pecs) kly_ecs_destroy(ui->pecs);
    kly_vec_foreach(char *, n, &ui->layout_names) kly_free(*n);
    kly_vec_free(&ui->layout_names);
    kly_vec_free(&ui->layout_roots);
    KlyRenderer *rr = kly_runtime_renderer(ui->rt);
    kly_vec_foreach(uint64_t, k, &ui->image_keys) if (rr) kly_renderer_texture_release(rr, *k);
    kly_vec_free(&ui->image_keys);
    kly_gui_destroy(ui->gui);
    kly_gui_strings_destroy(ui->strings);
    kly_ecs_destroy(ui->ecs);
    kly_text_destroy(ui->text);
    kly_free(ui);
}

/* ---- options screen ---- */

static KlyGuiSettingType setting_type(KlySettingType t) {
    switch (t) {
    case KLY_SETTING_BOOL: return KLY_GUI_SETTING_BOOL;
    case KLY_SETTING_INT: return KLY_GUI_SETTING_INT;
    case KLY_SETTING_FLOAT: return KLY_GUI_SETTING_FLOAT;
    default: return KLY_GUI_SETTING_ENUM;
    }
}

/* The options screen's first row: the quality preset (Custom once a
 * preset-controlled value is changed on its own). */
#define RT_PRESET_KEY "@preset"
static const char *const g_preset_labels[] = { "@options.preset.low", "@options.preset.medium", "@options.preset.high",
                                               "@options.preset.ultra", "@options.preset.custom" };

/* Every supported setting, by category in registration order, after the
 * preset in the first category. */
static void describe_settings(RtUi *ui) {
    KlySettings *s = ui->rt->settings;
    kly_vec_clear(&ui->descs);
    kly_vec_clear(&ui->enum_names);
    if (kly_settings_category_count(s))
        kly_vec_push(&ui->descs, ((KlyGuiSettingDesc){ .key = RT_PRESET_KEY, .label = "@options.preset",
                                                       .category = kly_settings_category(s, 0), .type = KLY_GUI_SETTING_ENUM,
                                                       .enum_names = g_preset_labels, .enum_count = 5,
                                                       .value = (double)kly_settings_preset(s) }));
    /* enum names are referenced by pointer into enum_names: size it first */
    uint32_t names = 0;
    for (uint32_t i = 0; i < kly_settings_count(s); ++i) {
        KlySettingInfo info;
        if (kly_settings_info(s, i, &info) && info.supported && info.type == KLY_SETTING_ENUM) names += info.option_count;
    }
    kly_vec_reserve(&ui->enum_names, names ? names : 1);
    uint32_t idx[256];
    for (uint32_t c = 0; c < kly_settings_category_count(s); ++c) {
        uint32_t n = KLY_MIN(kly_settings_visible(s, c, idx, 256), 256u);
        for (uint32_t k = 0; k < n; ++k) {
            KlySettingInfo info;
            if (!kly_settings_info(s, idx[k], &info)) continue;
            double v = info.default_value;
            kly_setting_get(s, info.key, &v);
            KlyGuiSettingDesc d = { .key = info.key, .label = info.label, .category = info.category,
                                    .type = setting_type(info.type), .min = info.min, .max = info.max,
                                    .step = info.step, .value = v };
            if (info.type == KLY_SETTING_ENUM) {
                d.enum_names = ui->enum_names.data + ui->enum_names.len;
                for (uint32_t o = 0; o < info.option_count; ++o) {
                    KlySettingOptionInfo oi;
                    kly_vec_push(&ui->enum_names, kly_settings_option(s, idx[k], o, &oi) ? oi.label : "?");
                }
                d.enum_count = info.option_count;
            }
            kly_vec_push(&ui->descs, d);
        }
    }
}

bool kly_runtime_ui_options(KlyRuntime *rt, bool open) {
    RtUi *ui = rt->ui;
    if (!ui) return false;
    if (open == (ui->options != KLY_ENTITY_NULL)) return true;
    if (open) {
        describe_settings(ui);
        ui->options = kly_gui_build_options(ui->gui, KLY_ENTITY_NULL, ui->descs.data, ui->descs.len);
        /* the credits screen's button, last */
        if (ui->options)
            kly_gui_load_kui(ui->gui, ui->options,
                             KLY_STR("button id=\"opt.credits\" class=\"options-control options-credits\" on-click=\"credits.open\" "
                                     "{ text loc=\"credits.open\" }"));
        /* gamepad and keyboard start on the first control */
        if (ui->descs.len) {
            char id[192];
            snprintf(id, sizeof id, "opt.%s", ui->descs.data[0].key);
            kly_gui_focus(ui->gui, kly_gui_find(ui->gui, ui->options, id));
        }
    } else {
        kly_runtime_ui_credits(rt, false);
        kly_gui_node_destroy(ui->gui, ui->options);
        ui->options = KLY_ENTITY_NULL;
    }
    return true;
}

bool kly_runtime_ui_options_open(const KlyRuntime *rt) { return rt->ui && rt->ui->options; }


/* ---- credits screen ----
 * Opened from the options screen's Credits button (or
 * kly_runtime_ui_credits). ui/credits.kui, when the project has one, is the
 * screen; else it is generated: the project's name, then each CREDITS*,
 * then LICENSE* and NOTICE* file of the project folder (a game build has
 * them in licenses/project/ beside data/), then the engine's line. Its
 * classes (.credits-title, -project, -heading, -body, -engine, -close) are
 * styled by the project's sheets like any. on-click="credits.close"
 * closes it, as do Escape and gamepad back. */

/* Licences whose terms ask for an acknowledgement in a product's
 * documentation (the others ask only for their notice beside it, which
 * Build Game's licenses/third-party/ ships): the FreeType License. */
static const char *const k_engine_credits[] = {
    "Portions of this software are copyright \xc2\xa9 2026 The FreeType Project (https://freetype.org). All rights reserved.",
};

const char *const *kly_engine_credit_lines(uint32_t *count) {
    if (count) *count = KLY_ARRAY_COUNT(k_engine_credits);
    return k_engine_credits;
}

static bool credits_name(const char *n) {
    return !strncmp(n, "CREDITS", 7) || !strncmp(n, "LICENSE", 7) || !strncmp(n, "LICENCE", 7) || !strncmp(n, "NOTICE", 6);
}

/* The files in a folder, CREDITS first, then the rest by name. */
static void credits_files(const char *dir, KlyPathList *out) {
    KlyPathList names = { 0 };
    if (!dir || !kly_fs_list(dir, &names)) return;
    for (int pass = 0; pass < 2; pass++)
        kly_vec_foreach(char *, n, &names) {
            if (!credits_name(*n) || (pass == 0) != !strncmp(*n, "CREDITS", 7)) continue;
            KlyStrBuf p = { 0 };
            kly_path_join(&p, dir, *n);
            if (!kly_fs_is_dir(kly_sb_cstr(&p))) kly_vec_push(out, kly_strdup(kly_sb_cstr(&p)));
            kly_sb_free(&p);
        }
    kly_fs_list_free(&names);
}

/* The generated screen's KDL. */
static void credits_kui(RtUi *ui, KlyStrBuf *out) {
    KlyRuntime *rt = ui->rt;
    KlyPathList files = { 0 };
    credits_files(rt->project_path, &files);
    if (!files.len && rt->project_path) { /* a game build: data/ -> licenses/project/ */
        KlyStrBuf d = { 0 };
        kly_sb_append(&d, kly_path_dirname(kly_str(rt->project_path)));
        kly_sb_appendf(&d, "/licenses/project");
        credits_files(kly_sb_cstr(&d), &files);
        kly_sb_free(&d);
    }
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *root = kly_kdl_add(&doc, NULL, "scroll");
    kly_kdl_prop(&doc, root, "id", kly_kdl_str(&doc, "credits"));
    kly_kdl_prop(&doc, root, "class", kly_kdl_str(&doc, "credits"));
    KlyKdlNode *n = kly_kdl_add(&doc, root, "text");
    kly_kdl_prop(&doc, n, "loc", kly_kdl_str(&doc, "credits.title"));
    kly_kdl_prop(&doc, n, "class", kly_kdl_str(&doc, "credits-title"));
    const char *name = rt->project ? kly_project_name(rt->project) : NULL;
    if (name && name[0]) {
        n = kly_kdl_add(&doc, root, "text");
        kly_kdl_arg(&doc, n, kly_kdl_str(&doc, name));
        kly_kdl_prop(&doc, n, "class", kly_kdl_str(&doc, "credits-project"));
    }
    bool engine_has[KLY_ARRAY_COUNT(k_engine_credits)] = { 0 };
    kly_vec_foreach(char *, f, &files) {
        size_t size = 0;
        char *text = kly_fs_read(*f, &size);
        if (!text) continue;
        for (uint32_t i = 0; i < KLY_ARRAY_COUNT(k_engine_credits); i++) engine_has[i] |= strstr(text, k_engine_credits[i]) != NULL;
        KlyStr fname = kly_path_filename(kly_str(*f));
        char heading[128];
        snprintf(heading, sizeof heading, "%.*s", KLY_STR_ARG(fname));
        n = kly_kdl_add(&doc, root, "text");
        kly_kdl_arg(&doc, n, kly_kdl_str(&doc, heading));
        kly_kdl_prop(&doc, n, "class", kly_kdl_str(&doc, "credits-heading"));
        /* one text per paragraph (kgui wraps each to the width) */
        for (char *p = text; p < text + size;) {
            char *end = strstr(p, "\n\n");
            if (!end) end = text + size;
            *end = 0;
            while (*p == '\n' || *p == '\r') p++;
            if (*p) {
                for (char *c = p; *c; c++)
                    if (*c == '\r' || (*c == '\n')) *c = ' ';
                n = kly_kdl_add(&doc, root, "text");
                kly_kdl_arg(&doc, n, kly_kdl_str(&doc, p));
                kly_kdl_prop(&doc, n, "class", kly_kdl_str(&doc, "credits-body"));
            }
            p = end + (end < text + size ? 2 : 0);
            if (end >= text + size) break;
        }
        kly_free(text);
    }
    /* the acknowledgements the engine's libraries ask for, unless a file
     * above carries them already (a game build's credits do) */
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(k_engine_credits); i++) {
        if (engine_has[i]) continue;
        n = kly_kdl_add(&doc, root, "text");
        kly_kdl_arg(&doc, n, kly_kdl_str(&doc, k_engine_credits[i]));
        kly_kdl_prop(&doc, n, "class", kly_kdl_str(&doc, "credits-body"));
    }
    n = kly_kdl_add(&doc, root, "text");
    kly_kdl_arg(&doc, n, kly_kdl_str(&doc, "Made with Klytotech"));
    kly_kdl_prop(&doc, n, "class", kly_kdl_str(&doc, "credits-engine"));
    n = kly_kdl_add(&doc, root, "button");
    kly_kdl_prop(&doc, n, "id", kly_kdl_str(&doc, "credits.close"));
    kly_kdl_prop(&doc, n, "class", kly_kdl_str(&doc, "credits-close"));
    kly_kdl_prop(&doc, n, "on-click", kly_kdl_str(&doc, "credits.close"));
    KlyKdlNode *t = kly_kdl_add(&doc, n, "text");
    kly_kdl_prop(&doc, t, "loc", kly_kdl_str(&doc, "credits.close"));
    kly_kdl_write(&doc.root, out);
    kly_kdl_free(&doc);
    kly_fs_list_free(&files);
}

bool kly_runtime_ui_credits(KlyRuntime *rt, bool open) {
    RtUi *ui = rt->ui;
    if (!ui) return false;
    if (open == (ui->credits != KLY_ENTITY_NULL)) return true;
    if (!open) {
        kly_gui_node_destroy(ui->gui, ui->credits);
        ui->credits = KLY_ENTITY_NULL;
        if (ui->options) kly_gui_focus(ui->gui, kly_gui_find(ui->gui, ui->options, "opt.credits"));
        return true;
    }
    KlyStrBuf custom = { 0 };
    if (rt->project_path) kly_sb_appendf(&custom, "%s/ui/credits.kui", rt->project_path);
    if (custom.len && kly_fs_exists(kly_sb_cstr(&custom))) {
        ui->credits = kly_gui_load_kui_file(ui->gui, KLY_ENTITY_NULL, kly_sb_cstr(&custom));
    } else {
        KlyStrBuf k = { 0 };
        credits_kui(ui, &k);
        ui->credits = kly_gui_load_kui(ui->gui, KLY_ENTITY_NULL, kly_sb_str(&k));
        kly_sb_free(&k);
    }
    kly_sb_free(&custom);
    KlyEntity close = ui->credits ? kly_gui_find(ui->gui, ui->credits, "credits.close") : KLY_ENTITY_NULL;
    if (close) kly_gui_focus(ui->gui, close);
    return ui->credits != KLY_ENTITY_NULL;
}

bool kly_runtime_ui_credits_open(const KlyRuntime *rt) { return rt->ui && rt->ui->credits; }

KlyEntity kly_runtime_ui_credits_root(const KlyRuntime *rt) { return rt->ui ? rt->ui->credits : KLY_ENTITY_NULL; }

/* ---- input ---- */

static int gui_key(KlyKey k) {
    switch (k) {
    case KLY_KEY_TAB: return KLY_GUI_KEY_TAB;
    case KLY_KEY_RETURN: case KLY_KEY_KP_ENTER: return KLY_GUI_KEY_ENTER;
    case KLY_KEY_ESCAPE: return KLY_GUI_KEY_ESCAPE;
    case KLY_KEY_SPACE: return KLY_GUI_KEY_SPACE;
    case KLY_KEY_LEFT: return KLY_GUI_KEY_LEFT;
    case KLY_KEY_RIGHT: return KLY_GUI_KEY_RIGHT;
    case KLY_KEY_UP: return KLY_GUI_KEY_UP;
    case KLY_KEY_DOWN: return KLY_GUI_KEY_DOWN;
    case KLY_KEY_BACKSPACE: return KLY_GUI_KEY_BACKSPACE;
    case KLY_KEY_DELETE: return KLY_GUI_KEY_DELETE;
    case KLY_KEY_HOME: return KLY_GUI_KEY_HOME;
    case KLY_KEY_END: return KLY_GUI_KEY_END;
    default: return -1;
    }
}

static int gui_pad(int32_t b) {
    switch (b) {
    case KLY_PAD_DPAD_UP: return KLY_GUI_PAD_UP;
    case KLY_PAD_DPAD_DOWN: return KLY_GUI_PAD_DOWN;
    case KLY_PAD_DPAD_LEFT: return KLY_GUI_PAD_LEFT;
    case KLY_PAD_DPAD_RIGHT: return KLY_GUI_PAD_RIGHT;
    case KLY_PAD_SOUTH: return KLY_GUI_PAD_ACCEPT;
    case KLY_PAD_EAST: return KLY_GUI_PAD_BACK;
    default: return -1;
    }
}

/* Routes a platform event to the UI. Returns true when the UI consumed it
 * (the game's input map does not see it). Escape and gamepad Start toggle
 * the options screen; while it is open it is modal: key, text, gamepad
 * button and mouse button presses are the UI's (releases still reach the
 * game, so nothing it held stays down). */
bool rt_ui_event(RtUi *ui, const KlyEvent *ev) {
    KlyRuntime *rt = ui->rt;
    bool modal = ui->options != KLY_ENTITY_NULL || ui->credits != KLY_ENTITY_NULL || ui->creator != NULL;
    switch (ev->type) {
    case KLY_EVENT_KEY_DOWN: {
        if (ev->key.key == KLY_KEY_ESCAPE && !ev->key.repeat && !(ui->creator && !ui->options)) {
            if (ui->credits) kly_runtime_ui_credits(rt, false); /* back to the options */
            else kly_runtime_ui_options(rt, !modal);
            return true;
        }
        int k = gui_key(ev->key.key);
        if (k >= 0)
            kly_gui_input(ui->gui, &(KlyGuiInput){ .type = KLY_GUI_IN_KEY_DOWN, .key = (uint32_t)k,
                                                    .mods = (ev->key.mods & KLY_MOD_SHIFT) ? KLY_GUI_MOD_SHIFT : 0u });
        return modal;
    }
    case KLY_EVENT_KEY_UP: {
        int k = gui_key(ev->key.key);
        if (k >= 0) kly_gui_input(ui->gui, &(KlyGuiInput){ .type = KLY_GUI_IN_KEY_UP, .key = (uint32_t)k });
        return false;
    }
    case KLY_EVENT_TEXT_INPUT:
        kly_gui_input(ui->gui, &(KlyGuiInput){ .type = KLY_GUI_IN_TEXT, .text = ev->text.text });
        return modal;
    case KLY_EVENT_TEXT_EDITING:
        kly_gui_input(ui->gui, &(KlyGuiInput){ .type = KLY_GUI_IN_COMPOSITION, .text = ev->text.text,
                                                .cursor = ev->text.start, .selection = ev->text.length });
        return modal;
    case KLY_EVENT_MOUSE_MOTION:
        kly_gui_input(ui->gui, &(KlyGuiInput){ .type = KLY_GUI_IN_POINTER_MOVE, .x = ev->motion.x, .y = ev->motion.y });
        return false;
    case KLY_EVENT_MOUSE_BUTTON_DOWN:
    case KLY_EVENT_MOUSE_BUTTON_UP: {
        bool down = ev->type == KLY_EVENT_MOUSE_BUTTON_DOWN;
        kly_gui_input(ui->gui, &(KlyGuiInput){ .type = down ? KLY_GUI_IN_POINTER_DOWN : KLY_GUI_IN_POINTER_UP,
                                                .x = ev->button.x, .y = ev->button.y, .button = (uint32_t)ev->button.button });
        /* presses on the UI (or anywhere while it is modal) are the UI's */
        return down && (modal || kly_gui_hit_test(ui->gui, 0, ev->button.x, ev->button.y) != KLY_ENTITY_NULL);
    }
    case KLY_EVENT_MOUSE_WHEEL:
        kly_gui_input(ui->gui, &(KlyGuiInput){ .type = KLY_GUI_IN_WHEEL, .wheel_x = ev->wheel.x, .wheel_y = ev->wheel.y });
        return modal;
    case KLY_EVENT_GAMEPAD_BUTTON_DOWN: {
        if (ev->gamepad.button == KLY_PAD_START && !(ui->creator && !ui->options)) {
            if (ui->credits && !ui->options) kly_runtime_ui_credits(rt, false);
            else kly_runtime_ui_options(rt, !modal);
            return true;
        }
        int b = gui_pad(ev->gamepad.button);
        if (b >= 0 && modal) kly_gui_input(ui->gui, &(KlyGuiInput){ .type = KLY_GUI_IN_GAMEPAD, .button = (uint32_t)b });
        return modal;
    }
    default:
        return false;
    }
}


/* ---- the UI as scripts see it ----
 * Events of the game's own widgets (not the options or credits screens)
 * queue at frame time and become the next tick's (rt_ui_tick_begin), in
 * the session's recording too; a replay delivers the recorded ones
 * instead. Scripts' reads come from ui_values: what ticks wrote and the
 * delivered events changed, never the UI's live state. */

static bool in_screen(RtUi *ui, KlyEntity node) {
    for (KlyEntity n = node; n; n = kly_gui_parent(ui->gui, n))
        if (n == ui->options || n == ui->credits) return true;
    return false;
}

void rt_ui_event_free(RtUiEvent *e) {
    kly_free(e->id);
    kly_free(e->action);
    kly_free(e->text);
}

static void queue_script_event(RtUi *ui, const KlyGuiEvent *e) {
    uint32_t type;
    switch (e->type) {
    case KLY_GUI_EV_CLICK: type = KLY_GAME_UI_CLICK; break;
    case KLY_GUI_EV_CHANGED: type = KLY_GAME_UI_CHANGED; break;
    case KLY_GUI_EV_SUBMIT: type = KLY_GAME_UI_SUBMIT; break;
    case KLY_GUI_EV_TEXT_CHANGED: type = KLY_GAME_UI_TEXT; break;
    default: return;
    }
    const char *id = e->node ? kly_gui_id(ui->gui, e->node) : NULL;
    const char *text = (type == KLY_GAME_UI_SUBMIT || type == KLY_GAME_UI_TEXT) && e->node ? kly_gui_text(ui->gui, e->node) : NULL;
    kly_vec_push(&ui->rt->ui_pending, ((RtUiEvent){ type, kly_strdup(id ? id : ""), kly_strdup(e->action ? e->action : ""),
                                                    kly_strdup(text ? text : ""), (float)e->value }));
}

static uint64_t value_key(const char *id, uint32_t prop) { return kly_hash_combine(kly_hash_cstr(id), prop + 1); }

static void value_set(KlyRuntime *rt, const char *id, uint32_t prop, float v) {
    uint32_t bits;
    memcpy(&bits, &v, 4);
    kly_map_set(&rt->ui_values, value_key(id, prop), bits);
}

void rt_ui_tick_begin(KlyRuntime *rt) {
    kly_vec_foreach(RtUiEvent, e, &rt->ui_tick) rt_ui_event_free(e);
    kly_vec_clear(&rt->ui_tick);
    if (rt_session_replaying(rt)) {
        /* the recorded events, not the live UI's */
        kly_vec_foreach(RtUiEvent, e, &rt->ui_pending) rt_ui_event_free(e);
        kly_vec_clear(&rt->ui_pending);
        rt_session_take_ui(rt, &rt->ui_tick);
    } else {
        kly_vec_foreach(RtUiEvent, e, &rt->ui_pending) {
            rt_session_record_ui(rt, e);
            kly_vec_push(&rt->ui_tick, *e);
        }
        kly_vec_clear(&rt->ui_pending);
    }
    kly_vec_foreach(RtUiEvent, e, &rt->ui_tick) {
        if (e->type == KLY_GAME_UI_CHARACTER_PREVIEW) /* the open creator's preview */
            rt_char_preview(rt, strtoull(e->id, NULL, 16), e->action, e->value, e->text);
        if (e->type == KLY_GAME_UI_CHARACTER && e->value != 0) /* the creator's Done */
            rt_char_apply_text(rt, strtoull(e->id, NULL, 16), e->text);
        if (e->type == KLY_GAME_UI_REBIND) rt_rebind_tick_event(rt, e->id, e->value, e->action, e->text); /* a listen's answer */
        if (e->type != KLY_GAME_UI_CHANGED || !e->id[0]) continue;
        value_set(rt, e->id, KLY_GAME_UI_PROP_VALUE, e->value);
        value_set(rt, e->id, KLY_GAME_UI_PROP_CHECKED, e->value != 0 ? 1.0f : 0.0f);
    }
}

void rt_ui_script_free(KlyRuntime *rt) {
    kly_vec_foreach(RtUiEvent, e, &rt->ui_tick) rt_ui_event_free(e);
    kly_vec_foreach(RtUiEvent, e, &rt->ui_pending) rt_ui_event_free(e);
    kly_vec_free(&rt->ui_tick);
    kly_vec_free(&rt->ui_pending);
    kly_map_free(&rt->ui_values);
}

static KlyEntity find_any(RtUi *ui, const char *id) {
    for (uint32_t i = 0; i < kly_gui_root_count(ui->gui); ++i) {
        KlyEntity n = kly_gui_find(ui->gui, kly_gui_root(ui->gui, i), id);
        if (n) return n;
    }
    return KLY_ENTITY_NULL;
}

static bool api_ui_show(KlyRuntime *rt, const char *layout, bool show) {
    if (!layout || !layout[0]) return false;
    for (const char *c = layout; *c; c++)
        if (*c == '/' || *c == '\\' || *c == '.') return false; /* a name in ui/ */
    RtUi *ui = rt->ui;
    if (!ui) return true; /* headless: nothing to show */
    KlyEntity root = KLY_ENTITY_NULL;
    if (!strcmp(layout, "hud")) root = ui->hud;
    for (uint32_t i = 0; !root && i < ui->layout_names.len; ++i)
        if (!strcmp(ui->layout_names.data[i], layout)) root = ui->layout_roots.data[i];
    if (!root && show) {
        KlyStrBuf p = { 0 };
        kly_sb_appendf(&p, "%s/ui/%s.kui", rt->project_path ? rt->project_path : ".", layout);
        if (kly_fs_exists(kly_sb_cstr(&p))) root = kly_gui_load_kui_file(ui->gui, KLY_ENTITY_NULL, kly_sb_cstr(&p));
        kly_sb_free(&p);
        if (!root) {
            kly_log_warn("runtime: ui_show: no layout ui/%s.kui", layout);
            return false;
        }
        kly_vec_push(&ui->layout_names, kly_strdup(layout));
        kly_vec_push(&ui->layout_roots, root);
    }
    if (root) kly_gui_set_flags(ui->gui, root, KLY_GUI_HIDDEN, !show);
    return true;
}

static bool api_ui_set(KlyRuntime *rt, const char *id, uint32_t prop, float value, const char *text) {
    if (!id || !id[0] || prop > KLY_GAME_UI_PROP_CHECKED) return false;
    if (prop >= KLY_GAME_UI_PROP_VALUE) value_set(rt, id, prop, value);
    RtUi *ui = rt->ui;
    if (!ui) return true;
    KlyEntity n = find_any(ui, id);
    if (!n) return false;
    switch (prop) {
    case KLY_GAME_UI_PROP_TEXT: kly_gui_set_text(ui->gui, n, text ? text : ""); break;
    case KLY_GAME_UI_PROP_LOC: kly_gui_set_loc(ui->gui, n, text ? text : ""); break;
    case KLY_GAME_UI_PROP_VALUE: kly_gui_set_value(ui->gui, n, value); break;
    case KLY_GAME_UI_PROP_VISIBLE: kly_gui_set_flags(ui->gui, n, KLY_GUI_HIDDEN, value == 0); break;
    case KLY_GAME_UI_PROP_ENABLED: kly_gui_set_flags(ui->gui, n, KLY_GUI_DISABLED, value == 0); break;
    case KLY_GAME_UI_PROP_CHECKED: kly_gui_set_flags(ui->gui, n, KLY_GUI_CHECKED, value != 0); break;
    default: break;
    }
    return true;
}

static bool api_ui_get(const KlyRuntime *rt, const char *id, uint32_t prop, float *value) {
    uint64_t bits;
    if (!id || prop < KLY_GAME_UI_PROP_VALUE || !kly_map_get(&rt->ui_values, value_key(id, prop), &bits)) return false;
    uint32_t b = (uint32_t)bits;
    if (value) memcpy(value, &b, 4);
    return true;
}

static bool api_ui_event(const KlyRuntime *rt, uint32_t i, KlyGameUiEvent *out) {
    if (i >= rt->ui_tick.len) return false;
    const RtUiEvent *e = &rt->ui_tick.data[i];
    if (out) *out = (KlyGameUiEvent){ e->type, e->id, e->action, e->value, e->text };
    return true;
}

void rt_ui_api_init(KlyGameApi *api) {
    api->ui_show = api_ui_show;
    api->ui_set = api_ui_set;
    api->ui_get = api_ui_get;
    api->ui_event = api_ui_event;
}

/* The in-game creator (kly_runtime_char_creator): the whole screen of
 * kly/char_creator.h with the runtime's parts and wear library (once the
 * character base is in), the project's characters (assets/characters, as
 * the editor's Character panel lists them) as presets, and a live preview.
 *
 * The preview is the entity itself, seen through view 0. The creator
 * edits a stand of its own (an ECS of the UI's, never the simulation's):
 * a stand-in kept at the entity's place, which gets the look it shows, and
 * a camera it aims. Each frame whose look, pose or expression differs from
 * the last sent becomes a preview event (KLY_GAME_UI_CHARACTER_PREVIEW)
 * that the next tick applies to the entity (rt_char_preview: the look,
 * the pose clip, the expression), recorded with a session like every UI
 * event, so ticks see the same in a replay. While it is open view 0 draws
 * from the creator's camera (presentation only: what the simulation reads
 * of the view doesn't change). Closing sends the end of the preview (the
 * entity's own pose and expressions back, and on Cancel its own look)
 * before the result. */
static void creator_stand(RtUi *ui) {
    if (!ui->pecs) {
        /* Registering sets the component's global type id to this ECS's;
         * ids are per ECS, so the simulation's stay the global ones (the
         * creator looks its own up). */
        KlyTypeId ch = KlyCharacter__kly_type, asset = KlyCharacterAsset__kly_type;
        ui->pecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
        kly_char_register(ui->pecs);
        KlyCharacter__kly_type = ch;
        KlyCharacterAsset__kly_type = asset;
    }
    if (!ui->pchar || !kly_entity_alive(ui->pecs, ui->pchar)) ui->pchar = kly_entity_new(ui->pecs);
    if (!ui->pcam || !kly_entity_alive(ui->pecs, ui->pcam)) ui->pcam = kly_entity_new(ui->pecs);
    KlyId pchar_id = kly_component_lookup(ui->pecs, "KlyCharacter");
    if (pchar_id) kly_remove_id(ui->pecs, ui->pchar, pchar_id);
    kly_set(ui->pecs, ui->pchar, KlyTransform, { { 0, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } });
    kly_set(ui->pecs, ui->pcam, KlyTransform, { { 0, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } });
}

/* The stand-in at the entity's place (zone-local), before the creator aims its camera. */
static void creator_follow(RtUi *ui) {
    KlyEntity e = kly_entity_by_guid(ui->rt->ecs, ui->creator_guid);
    const KlyTransform *t = e ? kly_get(ui->rt->ecs, e, KlyTransform) : NULL;
    KlyTransform *st = ui->pecs ? kly_get_mut(ui->pecs, ui->pchar, KlyTransform) : NULL;
    if (t && st) *st = *t;
}

static void creator_id(const RtUi *ui, char *id, size_t cap) { snprintf(id, cap, "%016llx", (unsigned long long)ui->creator_guid); }

/* What the creator shows, to the entity at the next tick when it changed. */
static void creator_preview(RtUi *ui) {
    /* the preview ECS's own KlyCharacter id (the global one is the simulation's) */
    KlyId pid = ui->pecs ? kly_component_lookup(ui->pecs, "KlyCharacter") : 0;
    const KlyCharacter *pc = pid ? kly_get_id(ui->pecs, ui->pchar, pid) : NULL;
    if (!pc) return;
    uint32_t pose = (uint32_t)kly_char_creator_pose(ui->creator), expr = (uint32_t)kly_char_creator_expression(ui->creator);
    uint64_t h = kly_hash_combine(kly_char_hash(pc), ((uint64_t)expr << 8 | pose) + 1) | 1u;
    if (h == ui->preview_sent) return;
    ui->preview_sent = h;
    char id[24];
    creator_id(ui, id, sizeof id);
    KlyStrBuf text = { 0 };
    kly_char_write_kdl(pc, &text);
    kly_runtime_ui_push_event(ui->rt, KLY_GAME_UI_CHARACTER_PREVIEW, id, "character.preview", (float)(expr * 8u + pose),
                              kly_sb_cstr(&text));
    kly_sb_free(&text);
}

bool kly_runtime_char_creator(KlyRuntime *rt, KlyEntity e) {
    RtUi *ui = rt->ui;
    uint64_t guid = e ? kly_entity_guid(rt->ecs, e) : 0;
    if (!ui || ui->creator || !guid) return false;
    KlyCharGates g = { 0 };
    kly_runtime_char_gates(rt, &g);
    const KlyCharacter *cur = kly_get(rt->ecs, e, KlyCharacter);
    kly_free(ui->creator_original);
    ui->creator_original = NULL;
    if (cur) {
        KlyStrBuf t = { 0 };
        kly_char_write_kdl(cur, &t);
        ui->creator_original = kly_strdup(kly_sb_cstr(&t));
        kly_sb_free(&t);
    }
    kly_free(ui->creator_presets);
    ui->creator_presets = NULL;
    if (rt->project_path) {
        KlyStrBuf d = { 0 };
        kly_path_join(&d, rt->project_path, "assets/characters");
        ui->creator_presets = kly_strdup(kly_sb_cstr(&d));
        kly_sb_free(&d);
    }
    const KlyCharPresetDir presets[1] = { { ui->creator_presets, "Characters", false } };
    double fov = kly_setting_get_float(rt->settings, "display.fov");
    ui->creator_fov = fov > 0 ? (float)fov : 70.0f;
    creator_stand(ui);
    ui->creator_guid = guid;
    creator_follow(ui);
    ui->preview_sent = 0;
    ui->creator = kly_char_creator_open(&(KlyCharCreatorDesc){
        .gui = ui->gui, .initial = cur, .gates = g, .seed = guid, .preview_ecs = ui->pecs, .preview_entity = ui->pchar,
        .camera_entity = ui->pcam, .fov_y_deg = ui->creator_fov, .library = rt_char_library_loaded(rt),
        .preset_dirs = presets, .preset_dir_count = ui->creator_presets ? 1u : 0u });
    if (!ui->creator) ui->creator_guid = 0;
    return ui->creator != NULL;
}

bool kly_runtime_char_creator_open(const KlyRuntime *rt) { return rt->ui && rt->ui->creator; }

bool rt_ui_creator_camera(const KlyRuntime *rt, uint32_t view, KlyEntity *e, KlyVec3 *pos, KlyQuat *rot, float *fov_deg) {
    const RtUi *ui = rt->ui;
    if (!ui || !ui->creator || view != 0 || !ui->pecs) return false;
    KlyEntity ent = kly_entity_by_guid(rt->ecs, ui->creator_guid);
    const KlyTransform *ct = kly_get(ui->pecs, ui->pcam, KlyTransform);
    if (!ent || !ct || !kly_get(rt->ecs, ent, KlyTransform)) return false;
    if (e) *e = ent;
    if (pos) *pos = ct->pos;
    if (rot) *rot = ct->rot;
    if (fov_deg) *fov_deg = ui->creator_fov;
    return true;
}

/* The creator closed: the end of its preview, then its result, go to the
 * next tick as events. */
static void creator_closed(RtUi *ui, bool accepted) {
    char id[24];
    creator_id(ui, id, sizeof id);
    if (ui->preview_sent) {
        /* the entity's own pose and expressions back; cancelled, its own look */
        const char *orig = !accepted && ui->creator_original ? ui->creator_original : "";
        const char *action = !accepted && !ui->creator_original ? "character.preview.remove" : "character.preview.end";
        kly_runtime_ui_push_event(ui->rt, KLY_GAME_UI_CHARACTER_PREVIEW, id, action, -1.0f, orig);
    }
    KlyStrBuf text = { 0 };
    if (accepted) kly_char_write_kdl(kly_char_creator_character(ui->creator), &text);
    kly_runtime_ui_push_event(ui->rt, KLY_GAME_UI_CHARACTER, id, accepted ? "character.done" : "character.cancel",
                              accepted ? 1.0f : 0.0f, accepted ? kly_sb_cstr(&text) : "");
    kly_sb_free(&text);
    kly_char_creator_close(ui->creator);
    ui->creator = NULL;
    ui->creator_guid = 0;
    ui->preview_sent = 0;
}

/* The game's UI events (tests, tools): as the next tick will see them. */
void kly_runtime_ui_push_event(KlyRuntime *rt, uint32_t type, const char *id, const char *action, float value, const char *text) {
    kly_vec_push(&rt->ui_pending, ((RtUiEvent){ type, kly_strdup(id ? id : ""), kly_strdup(action ? action : ""),
                                                kly_strdup(text ? text : ""), value }));
}

/* ---- per frame ---- */

void kly_runtime_ui_update(KlyRuntime *rt, float dt, uint32_t width, uint32_t height) {
    RtUi *ui = rt->ui;
    if (!ui) return;
    if (width && height && (width != ui->width || height != ui->height)) {
        ui->width = width;
        ui->height = height;
        kly_gui_set_viewport(ui->gui, (float)width, (float)height, (KlyGuiInsets){ 0 });
    }
    /* hot reload: the project's UI files are checked twice a second */
    if (rt->desc.hot_reload && rt->project_path && (ui->poll_time += dt) >= 0.5f) {
        ui->poll_time = 0;
        if (project_ui_hash(rt->project_path) != ui->content_hash) kly_runtime_ui_reload(rt);
    }
    kly_gui_update(ui->gui, dt);
    KlyGuiEvent e;
    while (kly_gui_poll(ui->gui, &e)) {
        if (ui->creator && kly_char_creator_event(ui->creator, &e)) continue; /* the creator's own */
        if (e.type == KLY_GUI_EV_SETTING && e.action)
            kly_vec_push(&ui->pending, ((RtSettingChange){ kly_strdup(e.action), e.value }));
        else if (e.type == KLY_GUI_EV_CLICK && e.action && !strcmp(e.action, "credits.open"))
            kly_runtime_ui_credits(rt, true);
        else if (e.type == KLY_GUI_EV_CLICK && e.action && !strcmp(e.action, "credits.close"))
            kly_runtime_ui_credits(rt, false);
        else if (e.type == KLY_GUI_EV_CANCEL && ui->credits)
            kly_runtime_ui_credits(rt, false);
        else if (e.type == KLY_GUI_EV_CANCEL && ui->options)
            kly_runtime_ui_options(rt, false);
        else {
            if (!in_screen(ui, e.node)) queue_script_event(ui, &e);
            if (ui->on_event) ui->on_event(ui->on_event_user, &e);
        }
    }
    if (ui->creator) {
        creator_follow(ui);
        KlyCharCreatorState s = kly_char_creator_update(ui->creator, dt);
        if (s == KLY_CHAR_CREATOR_EDITING) creator_preview(ui);
        else creator_closed(ui, s == KLY_CHAR_CREATOR_ACCEPTED);
    }
    ui->dl = kly_gui_draw(ui->gui);
    ui->updates++;
}

/* The open options screen shows the settings as they are now (a preset
 * changes many; a value of its own makes the preset Custom). */
static void options_sync(RtUi *ui) {
    KlySettings *s = ui->rt->settings;
    KlyEcs *ge = kly_gui_ecs(ui->gui);
    char id[192];
    kly_vec_foreach(KlyGuiSettingDesc, d, &ui->descs) {
        double v = d->value;
        if (strcmp(d->key, RT_PRESET_KEY) == 0) v = (double)kly_settings_preset(s);
        else kly_setting_get(s, d->key, &v);
        snprintf(id, sizeof id, "opt.%s", d->key);
        KlyEntity n = kly_gui_find(ui->gui, ui->options, id);
        KlyGuiSetting *st = n ? kly_get_mut_id(ge, n, KlyGuiSetting__kly_type) : NULL;
        if (!st || st->value == v) continue;
        st->value = v;
        if (d->type == KLY_GUI_SETTING_INT || d->type == KLY_GUI_SETTING_FLOAT) {
            kly_gui_set_value(ui->gui, n, (float)v);
        } else {
            if (d->type == KLY_GUI_SETTING_BOOL) kly_gui_set_flags(ui->gui, n, KLY_GUI_CHECKED, v != 0);
            for (uint32_t i = 0; i < kly_gui_child_count(ui->gui, n); ++i)
                kly_gui_set_flags(ui->gui, kly_gui_child(ui->gui, n, i), KLY_GUI_HIDDEN, i != (uint32_t)v);
        }
    }
}

/* Frame boundary: the options the player changed since the last one. */
void rt_ui_apply_settings(RtUi *ui) {
    bool any = ui->pending.len != 0;
    kly_vec_foreach(RtSettingChange, c, &ui->pending) {
        if (strcmp(c->key, RT_PRESET_KEY) == 0) {
            KlyPreset p = (KlyPreset)KLY_CLAMP((int)c->value, 0, (int)KLY_PRESET_CUSTOM);
            kly_settings_apply_preset(ui->rt->settings, kly_preset_name(p));
        } else if (!kly_setting_set(ui->rt->settings, c->key, c->value)) {
            kly_log_warn("runtime: setting %s refused %g", c->key, c->value);
        }
        kly_free(c->key);
    }
    kly_vec_clear(&ui->pending);
    if (any && ui->options) options_sync(ui);
    /* a new language (the options screen, a script, settings.user) */
    const char *lang = kly_setting_get_enum(ui->rt->settings, KLY_RUNTIME_LANGUAGE_KEY);
    if (lang && strcmp(lang, ui->lang) != 0) load_strings(ui);
}

void kly_runtime_ui_set_event_handler(KlyRuntime *rt, KlyRuntimeUiEventFn fn, void *user) {
    if (!rt->ui) return;
    rt->ui->on_event = fn;
    rt->ui->on_event_user = user;
}

KlyGuiCtx *kly_runtime_gui(const KlyRuntime *rt) { return rt->ui ? rt->ui->gui : NULL; }
KlyEntity kly_runtime_ui_hud(const KlyRuntime *rt) { return rt->ui ? rt->ui->hud : KLY_ENTITY_NULL; }
KlyText *kly_runtime_text(const KlyRuntime *rt) { return rt->ui ? rt->ui->text : NULL; }

const KlyGuiDrawList *kly_runtime_ui_draw_list(const KlyRuntime *rt) {
    return rt->ui ? rt->ui->dl : NULL;
}

/* ---- the reference rasteriser ---- */

static float sat(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

/* Signed distance to a rounded rectangle (negative inside). */
static float round_rect_sd(float px, float py, float cx, float cy, float hx, float hy, float r) {
    float qx = fabsf(px - cx) - (hx - r), qy = fabsf(py - cy) - (hy - r);
    float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
    float in = qx > qy ? qx : qy;
    return sqrtf(ox * ox + oy * oy) + (in < 0 ? in : 0) - r;
}

static void blend(uint8_t *p, uint32_t rgba, float cover, bool bgra) {
    float a = (float)(rgba & 0xFF) / 255.0f * cover;
    if (a <= 0) return;
    float c[3] = { (float)(rgba >> 24), (float)((rgba >> 16) & 0xFF), (float)((rgba >> 8) & 0xFF) };
    int o[3] = { bgra ? 2 : 0, 1, bgra ? 0 : 2 };
    for (int i = 0; i < 3; ++i) p[o[i]] = (uint8_t)lroundf(c[i] * a + (float)p[o[i]] * (1 - a));
    p[3] = (uint8_t)lroundf(255.0f * a + (float)p[3] * (1 - a));
}

static void raster_quad(RtUi *ui, const KlyGuiQuad *q, uint32_t texture, KlyGuiRect clip, uint8_t *px, uint32_t w,
                        uint32_t h, bool bgra) {
    float x0 = fmaxf(q->x0, clip.x), y0 = fmaxf(q->y0, clip.y);
    float x1 = fminf(q->x1, clip.x + clip.w), y1 = fminf(q->y1, clip.y + clip.h);
    int ix0 = (int)floorf(fmaxf(x0, 0)), iy0 = (int)floorf(fmaxf(y0, 0));
    int ix1 = (int)ceilf(fminf(x1, (float)w)), iy1 = (int)ceilf(fminf(y1, (float)h));
    if (ix1 <= ix0 || iy1 <= iy0) return;
    KlyTextAtlasPage page = { 0 };
    bool glyph = (q->flags & KLY_GUI_QUAD_GLYPH) && ui->text && texture >= KLY_TEXT_TEXTURE_BASE &&
                 kly_text_atlas_page(ui->text, texture - KLY_TEXT_TEXTURE_BASE, &page);
    if ((q->flags & KLY_GUI_QUAD_TEXTURED) && !(q->flags & KLY_GUI_QUAD_SOLID)) return; /* GPU images only */
    float qw = q->x1 - q->x0, qh = q->y1 - q->y0;
    float range = glyph ? kly_text_screen_px_range(ui->text, qh > 0 ? qh : 1) : 0;
    float cx = (q->x0 + q->x1) * 0.5f, cy = (q->y0 + q->y1) * 0.5f, hx = qw * 0.5f, hy = qh * 0.5f;
    float r = fminf(q->radius, fminf(hx, hy));
    for (int y = iy0; y < iy1; ++y)
        for (int x = ix0; x < ix1; ++x) {
            float sx = (float)x + 0.5f, sy = (float)y + 0.5f;
            if (sx < x0 || sx >= x1 || sy < y0 || sy >= y1) continue;
            uint8_t *p = &px[((size_t)y * w + (size_t)x) * 4];
            if (q->flags & KLY_GUI_QUAD_GLYPH) {
                if (!glyph) { /* the built-in font has no pixels: a solid cell */
                    blend(p, q->color, 0.6f, bgra);
                    continue;
                }
                float u = q->u0 + (q->u1 - q->u0) * (sx - q->x0) / qw, v = q->v0 + (q->v1 - q->v0) * (sy - q->y0) / qh;
                blend(p, q->color, kly_text_sdf_coverage(&page, u, v, range), bgra);
                continue;
            }
            float d = round_rect_sd(sx, sy, cx, cy, hx, hy, r);
            float cover = sat(0.5f - d);
            if (cover <= 0) continue;
            bool on_border = q->border > 0 && d > -q->border;
            blend(p, on_border ? q->border_color : q->color, cover, bgra);
        }
}

/* Composites the last draw list over pixels (RGBA8, or BGRA8). */
void kly_runtime_ui_composite(const KlyRuntime *rt, uint8_t *pixels, uint32_t width, uint32_t height, bool bgra) {
    RtUi *ui = rt->ui;
    if (!ui || !ui->dl || !pixels) return;
    const KlyGuiDrawList *dl = ui->dl;
    kly_vec_foreach(const KlyGuiBatch, b, &dl->batches) {
        if (b->surface != 0) continue; /* world-space panels draw elsewhere */
        for (uint32_t i = b->first; i < b->first + b->count; ++i)
            raster_quad(ui, &dl->quads.data[i], b->texture, b->clip, pixels, width, height, bgra);
    }
}

/* ---- the GPU pass's data ---- */

/* RtFrame.ui: atlas pages (whole when new to the renderer, then their dirty
 * rectangles) and the draw list as KlyUiQuad / KlyUiBatch arrays, glyph
 * ranges computed as the reference does. */
bool rt_ui_draw(void *user, KlyUiRenderer *u, KlyUiDraw *out) {
    const KlyRuntime *rt = user;
    RtUi *ui = rt->ui;
    if (!ui || !ui->dl || !u) return false;
    if (ui->text) {
        for (uint32_t i = 0, n = kly_text_atlas_page_count(ui->text); i < n; ++i) {
            KlyTextAtlasPage pg;
            if (!kly_text_atlas_page(ui->text, i, &pg)) continue;
            KlyRect dirty = { (int32_t)pg.dirty_x0, (int32_t)pg.dirty_y0, pg.dirty_x1 - pg.dirty_x0, pg.dirty_y1 - pg.dirty_y0 };
            if (pg.dirty_x1 <= pg.dirty_x0 || pg.dirty_y1 <= pg.dirty_y0) dirty = (KlyRect){ 0 };
            if (kly_ui_page_update(u, i, pg.width, pg.height, pg.texels, dirty)) kly_text_atlas_clean(ui->text, i);
        }
    }
    kly_vec_clear(&ui->gpu_quads);
    kly_vec_clear(&ui->gpu_batches);
    const KlyGuiDrawList *dl = ui->dl;
    kly_vec_foreach(const KlyGuiBatch, b, &dl->batches) {
        KlyUiBatch gb = { .surface = b->surface, .clip = { b->clip.x, b->clip.y, b->clip.w, b->clip.h },
                          .first = ui->gpu_quads.len };
        for (uint32_t i = b->first; i < b->first + b->count && i < dl->quads.len; ++i) {
            const KlyGuiQuad *q = &dl->quads.data[i];
            KlyUiQuad o = { q->x0, q->y0, q->x1, q->y1, q->u0, q->v0, q->u1, q->v1, q->color, q->border_color,
                            q->radius, q->border, KLY_UI_SOLID, KLY_BINDLESS_NONE, 0, 0 };
            if (q->flags & KLY_GUI_QUAD_GLYPH) {
                bool atlas = ui->text && b->texture >= KLY_TEXT_TEXTURE_BASE;
                o.flags = atlas ? KLY_UI_GLYPH : KLY_UI_GLYPH_CELL;
                o.texture = atlas ? KLY_UI_PAGE(b->texture - KLY_TEXT_TEXTURE_BASE) : KLY_BINDLESS_NONE;
                o.px_range = atlas ? kly_text_screen_px_range(ui->text, q->y1 - q->y0 > 0 ? q->y1 - q->y0 : 1) : 0;
            } else if ((q->flags & KLY_GUI_QUAD_TEXTURED) && !(q->flags & KLY_GUI_QUAD_SOLID)) {
                o.flags = KLY_UI_IMAGE; /* the image's renderer texture is its bindless index */
                o.texture = b->texture;
            }
            kly_vec_push(&ui->gpu_quads, o);
        }
        gb.count = ui->gpu_quads.len - gb.first;
        if (gb.count) kly_vec_push(&ui->gpu_batches, gb);
    }
    *out = (KlyUiDraw){ ui->gpu_quads.data, ui->gpu_quads.len, ui->gpu_batches.data, ui->gpu_batches.len };
    return true;
}
