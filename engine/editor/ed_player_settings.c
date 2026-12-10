/* Klytotech editor — the game's default player settings (settings.default).
 *
 * Project Settings > Default player settings edits the project's
 * settings.default: the preset and the values a game starts its players
 * on (kly/runtime.h, KLY_SETTINGS_DEFAULT_FILE). The editor holds them in a
 * settings registry of its own, with the engine's settings (and the
 * character's when the project allows them) registered as the runtime
 * registers them and every capability granted, so every setting can be
 * chosen whatever the editor's GPU. Nodes the registry doesn't know (the
 * interface language, which the runtime registers from the project's
 * strings) are kept as they are and written after the known ones.
 *
 * The file is one of the editor's own serializations (ed_files.c):
 * unsaved while the text differs, written on save. A project without one
 * gets one at its first edit. Each change is one undo step (the text
 * before and after). Play hands the editor's text to the game, so unsaved
 * defaults play; an edit drops the options an earlier Play kept
 * (.klyto/settings.user), which would otherwise hide the new defaults. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/character.h"
#include "kly/editor_undo.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/runtime.h"
#include "kly/settings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct EdPlayerSettings {
    KlySettings *s;
    char *extras;     /* the file's nodes the registry doesn't know (text), or NULL */
    bool has_file;    /* settings.default exists (or an edit made it) */
    char error[256];
    /* a drag in progress: changes apply live, one undo step at the end */
    bool dragging;
    char *drag_before;
    bool nudity;      /* the project allowed nudity when the registry was made */
};

static void file_path(const KlyEditor *ed, KlyStrBuf *out) {
    kly_sb_clear(out);
    kly_path_join(out, ed->root, KLY_SETTINGS_DEFAULT_FILE);
}

static EdPlayerSettings *state(KlyEditor *ed) {
    if (!ed->player_settings) {
        EdPlayerSettings *ps = KLY_NEW(EdPlayerSettings);
        ps->s = kly_settings_create();
        kly_settings_register_engine_defaults(ps->s);
        ps->nudity = ed->project && kly_project_content(ed->project).nudity;
        if (ps->nudity) kly_char_register_settings(ps->s);
        /* every capability: the defaults are the game's, not this machine's */
        static const KlySettingCap caps[] = {
            { "gpu.upscaler", 1 },         { "gpu.upscaler.fsr", 1 },   { "gpu.upscaler.temporal", 1 },
            { "gpu.upscaler.plugin", 1 },  { "display.hdr", 1 },        { "display.max_width", 7680 },
            { "display.max_height", 4320 }, { "gpu.max_anisotropy", 16 },
        };
        kly_settings_set_caps(ps->s, caps, KLY_ARRAY_COUNT(caps));
        ed->player_settings = ps;
    }
    return ed->player_settings;
}

/* Reads text into the registry and the unknown nodes; false (the old state
 * kept) if it isn't KDL. */
static bool parse_into(EdPlayerSettings *ps, KlyStr text) {
    KlyKdlDoc d;
    kly_kdl_init(&d);
    if (!kly_kdl_parse(&d, text)) {
        snprintf(ps->error, sizeof ps->error, KLY_SETTINGS_DEFAULT_FILE ":%u: %s", d.error_line, d.error);
        kly_kdl_free(&d);
        return false;
    }
    KlyStrBuf ex = { 0 };
    kly_kdl_foreach_child(&d.root, n) {
        if (strcmp(n->name, "settings") == 0 || kly_settings_find(ps->s, n->name) >= 0) continue;
        KlyKdlNode one = *n, root = { 0 };
        one.next = NULL;
        root.first_child = root.last_child = &one;
        root.child_count = 1;
        kly_kdl_write(&root, &ex);
    }
    kly_settings_read_kdl(ps->s, text, NULL); /* unknown nodes warn: they are the extras */
    for (int c = 0; c < KLY_APPLY_COUNT; ++c) kly_settings_apply_pending(ps->s, (KlySettingApply)c);
    kly_free(ps->extras);
    ps->extras = ex.len ? kly_strdup(kly_sb_cstr(&ex)) : NULL;
    kly_sb_free(&ex);
    kly_kdl_free(&d);
    return true;
}

/* Project Settings > Allow nudity changed (or its undo): the registry is
 * made again with (or without) the character's settings, keeping the
 * values, so the Nudity setting appears or goes at once. */
static void sync_content(KlyEditor *ed) {
    EdPlayerSettings *ps = ed->player_settings;
    if (!ps || !ed->project || ps->nudity == kly_project_content(ed->project).nudity) return;
    bool had = ps->has_file;
    KlyStrBuf t = { 0 };
    kly_settings_write_kdl(ps->s, &t);
    if (ps->extras) kly_sb_append_c(&t, ps->extras);
    ed_player_settings_close(ed);
    ps = state(ed);
    parse_into(ps, kly_sb_str(&t));
    ps->has_file = had;
    kly_sb_free(&t);
}

bool ed_player_settings_text(KlyEditor *ed, KlyStrBuf *out) {
    sync_content(ed);
    EdPlayerSettings *ps = ed->player_settings;
    if (!ps || !ps->has_file) return false;
    kly_settings_write_kdl(ps->s, out);
    if (ps->extras) kly_sb_append_c(out, ps->extras);
    return true;
}

void ed_player_settings_open(KlyEditor *ed) {
    ed_player_settings_close(ed);
    EdPlayerSettings *ps = state(ed);
    KlyStrBuf p = { 0 };
    file_path(ed, &p);
    size_t n = 0;
    char *text = kly_fs_read(kly_sb_cstr(&p), &n);
    if (text) {
        ps->has_file = true;
        if (!parse_into(ps, (KlyStr){ text, n }))
            kly_log_warn("editor: %s (Default player settings shows the engine's until it reads)", ps->error);
    }
    kly_free(text);
    kly_sb_free(&p);
}

void ed_player_settings_close(KlyEditor *ed) {
    EdPlayerSettings *ps = ed->player_settings;
    if (!ps) return;
    kly_settings_destroy(ps->s);
    kly_free(ps->extras);
    kly_free(ps->drag_before);
    kly_free(ps);
    ed->player_settings = NULL;
}

/* ---- undo: the file's text before and after ---- */

typedef struct PsCmd {
    KlyEditor *ed;
    char *before, *after;      /* NULL = no file */
} PsCmd;

static void put_text(KlyEditor *ed, const char *text) {
    EdPlayerSettings *ps = state(ed);
    ps->has_file = text != NULL;
    if (text) {
        parse_into(ps, kly_str(text));
    } else {
        kly_settings_reset(ps->s);
        kly_free(ps->extras);
        ps->extras = NULL;
    }
}
static void ps_undo(void *d) { PsCmd *c = d; put_text(c->ed, c->before); }
static void ps_redo(void *d) { PsCmd *c = d; put_text(c->ed, c->after); }
static void ps_free(void *d) {
    PsCmd *c = d;
    kly_free(c->before);
    kly_free(c->after);
    kly_free(c);
}

static char *current_text(KlyEditor *ed) {
    KlyStrBuf t = { 0 };
    char *s = ed_player_settings_text(ed, &t) ? kly_strdup(kly_sb_cstr(&t)) : NULL;
    kly_sb_free(&t);
    return s;
}

/* Play's kept options start from the defaults again (not while a session
 * runs: it writes them). */
static void forget_play_settings(KlyEditor *ed) {
    if (ed_play_running(ed)) return;
    char p[700];
    ed_play_settings_path(ed, p, sizeof p);
    if (kly_fs_exists(p)) kly_fs_remove(p);
}

static void edit_end(KlyEditor *ed, char *before, const char *label) {
    char *after = current_text(ed);
    if ((!before && !after) || (before && after && !strcmp(before, after))) {
        kly_free(before);
        kly_free(after);
        return;
    }
    PsCmd *c = KLY_NEW(PsCmd);
    *c = (PsCmd){ ed, before, after };
    if (ed->undo) kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = label, .redo = ps_redo, .undo = ps_undo, .free = ps_free, .data = c });
    else ps_free(c);
    state(ed)->error[0] = 0;
    forget_play_settings(ed);
}

/* ---- API ---- */

KlySettings *kly_editor_default_settings(KlyEditor *ed) {
    if (!ed->project) return NULL;
    sync_content(ed);
    return state(ed)->s;
}

bool kly_editor_set_default_setting(KlyEditor *ed, const char *key, const char *value) {
    if (!ed->project || !key || !value) return false;
    sync_content(ed);
    EdPlayerSettings *ps = state(ed);
    int32_t i = kly_settings_find(ps->s, key);
    KlySettingInfo info;
    if (i < 0 || !kly_settings_info(ps->s, (uint32_t)i, &info)) {
        ed_settings_fail(ed, "Unknown setting %s", key);
        return false;
    }
    char *before = current_text(ed);
    ps->has_file = true;
    bool ok;
    if (info.type == KLY_SETTING_ENUM) {
        ok = kly_setting_set_enum(ps->s, key, value);
    } else if (info.type == KLY_SETTING_BOOL) {
        bool on = !strcmp(value, "true") || !strcmp(value, "#true") || !strcmp(value, "1") || !strcmp(value, "on");
        bool off = !strcmp(value, "false") || !strcmp(value, "#false") || !strcmp(value, "0") || !strcmp(value, "off");
        ok = (on || off) && kly_setting_set_bool(ps->s, key, on);
    } else {
        char *end = NULL;
        double v = strtod(value, &end);
        ok = end && end != value && !*end && kly_setting_set(ps->s, key, v);
    }
    for (int c = 0; c < KLY_APPLY_COUNT; ++c) kly_settings_apply_pending(ps->s, (KlySettingApply)c);
    if (!ok) {
        if (!before) ps->has_file = false;
        kly_free(before);
        ed_settings_fail(ed, "%s can't be %s", info.label, value);
        return false;
    }
    edit_end(ed, before, "Default player setting");
    return true;
}

bool kly_editor_set_default_preset(KlyEditor *ed, const char *preset) {
    if (!ed->project) return false;
    EdPlayerSettings *ps = state(ed);
    KlyPreset p;
    if (!preset || !kly_preset_from_name(preset, &p)) {
        ed_settings_fail(ed, "Unknown preset %s", preset ? preset : "");
        return false;
    }
    char *before = current_text(ed);
    ps->has_file = true;
    kly_settings_apply_preset(ps->s, preset);
    for (int c = 0; c < KLY_APPLY_COUNT; ++c) kly_settings_apply_pending(ps->s, (KlySettingApply)c);
    edit_end(ed, before, "Default player preset");
    return true;
}

bool kly_editor_reset_default_settings(KlyEditor *ed) {
    if (!ed->project) return false;
    EdPlayerSettings *ps = state(ed);
    char *before = current_text(ed);
    ps->has_file = true;
    kly_settings_reset(ps->s);
    for (int c = 0; c < KLY_APPLY_COUNT; ++c) kly_settings_apply_pending(ps->s, (KlySettingApply)c);
    edit_end(ed, before, "Reset default player settings");
    return true;
}

/* ---- panel (Project Settings) ---- */

static const char *const k_presets[] = { "Low", "Medium", "High", "Ultra", "Custom" };
static const char *const k_preset_keys[] = { "low", "medium", "high", "ultra", "custom" };

/* A number dragged or typed: live while the widget is held, one undo step
 * when it lets go. */
static void number_edit(KlyEditor *ed, EdPlayerSettings *ps, const char *key, bool changed, double v) {
    if (igIsItemActivated() && !ps->dragging) {
        ps->dragging = true;
        kly_free(ps->drag_before);
        ps->drag_before = current_text(ed);
    }
    if (changed) {
        ps->has_file = true;
        kly_setting_set(ps->s, key, v);
        for (int c = 0; c < KLY_APPLY_COUNT; ++c) kly_settings_apply_pending(ps->s, (KlySettingApply)c);
    }
    if (igIsItemDeactivated() && ps->dragging) {
        ps->dragging = false;
        char *before = ps->drag_before;
        ps->drag_before = NULL;
        edit_end(ed, before, "Default player setting");
    }
}

static void setting_row(KlyEditor *ed, EdPlayerSettings *ps, uint32_t idx) {
    KlySettings *s = ps->s;
    KlySettingInfo info;
    if (!kly_settings_info(s, idx, &info)) return;
    igPushID_Str(info.key);
    char v[64] = { 0 };
    switch (info.type) {
    case KLY_SETTING_BOOL: {
        bool b = kly_setting_get_bool(s, info.key);
        if (kui_prop_bool(info.label, &b)) snprintf(v, sizeof v, "%s", b ? "true" : "false");
        break;
    }
    case KLY_SETTING_INT: {
        int64_t i = kly_setting_get_int(s, info.key);
        bool ch = kui_prop_int(info.label, &i, (int64_t)info.min, (int64_t)info.max, info.units);
        number_edit(ed, ps, info.key, ch, (double)i);
        break;
    }
    case KLY_SETTING_FLOAT: {
        double f = kly_setting_get_float(s, info.key);
        double speed = info.step > 0 ? info.step : (info.max - info.min) / 200.0;
        bool ch = kui_prop_float(info.label, &f, speed, info.min, info.max, info.units);
        number_edit(ed, ps, info.key, ch, f);
        break;
    }
    case KLY_SETTING_ENUM: {
        const char *names[32];
        int64_t vals[32];
        uint32_t n = 0;
        for (uint32_t o = 0; o < info.option_count && n < 32; o++) {
            KlySettingOptionInfo oi;
            if (!kly_settings_option(s, idx, o, &oi) || !oi.supported) continue;
            names[n] = oi.label ? oi.label : oi.name;
            vals[n++] = (int64_t)o;
        }
        double cur = 0;
        kly_setting_get(s, info.key, &cur);
        int64_t sel = (int64_t)cur;
        if (kui_prop_enum(info.label, &sel, names, vals, n)) {
            KlySettingOptionInfo oi;
            if (kly_settings_option(s, idx, (uint32_t)sel, &oi)) snprintf(v, sizeof v, "%s", oi.name);
        }
        break;
    }
    }
    if (info.description && info.description[0]) kui_tooltip(info.description);
    ed_kui_anchor(info.key);
    if (v[0]) kly_editor_set_default_setting(ed, info.key, v);
    igPopID();
}

void ed_player_settings_section(KlyEditor *ed) {
    sync_content(ed);
    EdPlayerSettings *ps = state(ed);
    KlySettings *s = ps->s;
    kui_text_dim(ps->has_file ? "The settings your game starts players on (settings.default)."
                              : "Your game starts players on the engine's settings. Change one to give it its own.");
    if (ps->error[0]) kui_text("%s", ps->error);
    if (kui_props_begin("player_defaults")) {
        static const int64_t pv[] = { 0, 1, 2, 3, 4 };
        int64_t p = (int64_t)kly_settings_preset(s);
        if (kui_prop_enum("Preset", &p, k_presets, pv, 5) && p >= 0 && p <= 4) kly_editor_set_default_preset(ed, k_preset_keys[p]);
        kui_tooltip("A quality level sets many settings at once; changing one of them makes it Custom");
        ed_kui_anchor("Default preset");
        kui_props_end();
    }
    for (uint32_t c = 0; c < kly_settings_category_count(s); c++) {
        uint32_t idx[128];
        uint32_t n = kly_settings_visible(s, c, idx, KLY_ARRAY_COUNT(idx));
        if (!n) continue;
        igPushID_Int((int)c);
        if (igTreeNodeEx_Str(kly_settings_category(s, c), 0)) {
            if (kui_props_begin("cat")) {
                for (uint32_t i = 0; i < n && i < KLY_ARRAY_COUNT(idx); i++) setting_row(ed, ps, idx[i]);
                kui_props_end();
            }
            igTreePop();
        }
        igPopID();
    }
    if (kui_button(KUI_ICON_UNDO " Reset to engine defaults")) kly_editor_reset_default_settings(ed);
    ed_kui_anchor("Reset default settings");
}
