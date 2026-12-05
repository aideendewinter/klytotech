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

#include "kly/kgui.h"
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
    KlyEntity hud, options;
    uint32_t width, height;
    KlyVec(RtSettingChange) pending;
    /* the options screen's descriptions (strings owned by the settings) */
    KlyVec(KlyGuiSettingDesc) descs;
    KlyVec(const char *) enum_names;
    const KlyGuiDrawList *dl; /* of the last update */
    KlyRuntimeUiEventFn on_event;  /* the game's handler of the events the runtime leaves */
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
    "style \".options-control:focus\" { border-color \"#f0d890\"; border-width 2 }\n";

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
    ui->reloads++;
    return true;
}

uint32_t kly_runtime_ui_reloads(const KlyRuntime *rt) { return rt->ui ? rt->ui->reloads : 0; }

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
    ui->strings = kly_gui_strings_create("en", NULL);
    kly_gui_strings_set(ui->strings, "options.off", KLY_GUI_PLURAL_OTHER, "Off");
    kly_gui_strings_set(ui->strings, "options.on", KLY_GUI_PLURAL_OTHER, "On");
    kly_gui_strings_set(ui->strings, "options.preset", KLY_GUI_PLURAL_OTHER, "Quality preset");
    static const char *const presets[][2] = { { "options.preset.low", "Low" }, { "options.preset.medium", "Medium" },
                                              { "options.preset.high", "High" }, { "options.preset.ultra", "Ultra" },
                                              { "options.preset.custom", "Custom" } };
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(presets); ++i)
        kly_gui_strings_set(ui->strings, presets[i][0], KLY_GUI_PLURAL_OTHER, presets[i][1]);
    kly_gui_set_strings(ui->gui, ui->strings);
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
        /* gamepad and keyboard start on the first control */
        if (ui->descs.len) {
            char id[192];
            snprintf(id, sizeof id, "opt.%s", ui->descs.data[0].key);
            kly_gui_focus(ui->gui, kly_gui_find(ui->gui, ui->options, id));
        }
    } else {
        kly_gui_node_destroy(ui->gui, ui->options);
        ui->options = KLY_ENTITY_NULL;
    }
    return true;
}

bool kly_runtime_ui_options_open(const KlyRuntime *rt) { return rt->ui && rt->ui->options; }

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
    bool modal = ui->options != KLY_ENTITY_NULL;
    switch (ev->type) {
    case KLY_EVENT_KEY_DOWN: {
        if (ev->key.key == KLY_KEY_ESCAPE && !ev->key.repeat) {
            kly_runtime_ui_options(rt, !modal);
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
        if (ev->gamepad.button == KLY_PAD_START) {
            kly_runtime_ui_options(rt, !modal);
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
        if (e.type == KLY_GUI_EV_SETTING && e.action)
            kly_vec_push(&ui->pending, ((RtSettingChange){ kly_strdup(e.action), e.value }));
        else if (e.type == KLY_GUI_EV_CANCEL && ui->options)
            kly_runtime_ui_options(rt, false);
        else if (ui->on_event)
            ui->on_event(ui->on_event_user, &e);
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
