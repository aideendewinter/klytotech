/* Klytotech editor — saving, the prompts that keep work from being lost,
 * native dialogs and the File menu's extras.
 *
 * Saving. Save All writes every unsaved change; File > Save writes what
 * the focused panel edits (the open graph, the timeline, clips and rigs)
 * or, anywhere else, the scene (zones, worlds, links, the project and
 * terrain). Either way only files whose content changed are written, and
 * external changes are checked first (ed_files.c).
 *
 * Prompts (modal, one at a time, in this order):
 *   - a project file changed on disk while the editor has unsaved changes
 *     (Reload / Keep Mine / Show Both, or Save Then Reload);
 *   - unsaved changes before quitting, closing the window, closing the
 *     project or opening / creating another one (Save / Discard / Cancel);
 *   - a typed path, when there is no native dialog.
 *
 * Dialogs. The host shows the OS's dialogs (KlyEditorHost.show_dialog) and
 * answers with kly_editor_dialog_result; the editor waits for one at a
 * time and matches answers by id. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/editor_ui.h"
#include "kly/editor_links.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/platform.h"
#include "kly/world.h"

#include <cgltf.h>
#include <cgltf_write.h>

#include <stdio.h>
#include <stdlib.h>

typedef enum Act { ACT_NONE, ACT_QUIT, ACT_CLOSE, ACT_OPEN, ACT_OPEN_DIALOG, ACT_NEW, ACT_CLOSE_CODE, ACT_OPEN_EFFECT } Act;

typedef struct EdPrompt {
    /* unsaved changes */
    bool unsaved;
    Act act;
    char arg[512];
    KlyStrBuf names;
    char error[256];
    /* the dialog being waited for */
    uint32_t next_id, dialog_id;
    EdDialogPurpose dialog;
    /* typed path */
    EdDialogPurpose path_purpose;
    char path[512];
    /* external change: side by side */
    bool show_both;
} EdPrompt;

static EdPrompt *pr(KlyEditor *ed) {
    if (!ed->prompt) ed->prompt = KLY_NEW(EdPrompt);
    return ed->prompt;
}

void ed_prompt_free(KlyEditor *ed) {
    if (!ed->prompt) return;
    kly_sb_free(&ed->prompt->names);
    kly_free(ed->prompt);
    ed->prompt = NULL;
}

/* ---- saving ---- */

static bool focused(const KlyEditor *ed, const char *panel) { return strcmp(ed->focused_panel, panel) == 0; }

uint32_t ed_save_scope_focused(KlyEditor *ed) {
    /* a cutscene's timeline, splines and cameras go with the zone its
     * director and cameras live in: both are written */
    if (focused(ed, "Timeline") || focused(ed, "Splines") || focused(ed, "Cameras")) return ED_SAVE_ALL;
    if (focused(ed, "Graph") || focused(ed, "Shader Graph") || focused(ed, "Anim Graphs") ||
        focused(ed, "Animation") || focused(ed, "Dope Sheet") || focused(ed, "Graph Editor") || focused(ed, "Rig Setup") ||
        focused(ed, "Shape Keys") || focused(ed, "Character") || focused(ed, "Effects") || focused(ed, "Tileset"))
        return ED_SAVE_DOCS;
    return ED_SAVE_SCENE;
}

bool ed_save(KlyEditor *ed, uint32_t scope) {
    if (!ed->project) return false;
    ed_files_poll(ed, true); /* changes on disk are handled before anything is written */
    if (!ed->project) return false;
    bool ok = true;
    if (scope & ED_SAVE_SCENE) {
        if (ed_files_blocked_ext(ed, "kterr")) ok = false;
        else ok &= ed_terrain_save(ed);
        ok &= ed_build_tilesets_save(ed); /* before the zones: their tiles name its tiles */
        ok &= ed_zones_save_all(ed);
        ok &= ed_files_save_project(ed, NULL, NULL);
    }
    if (scope & ED_SAVE_DOCS) {
        ok &= ed_anim_save(ed);
        ok &= ed_shader_save(ed);
        ok &= ed_fx_save(ed);
        ok &= ed_char_doc_save(ed);
        ok &= ed_build_tilesets_save(ed);
        ok &= ed_code_save_all(ed);
    }
    ed_layout_save(ed);
    ed_files_adopt_all(ed); /* what was just written is the new baseline */
    uint32_t left = ed_unsaved(ed, NULL, false);
    ed->dirty = left != 0;
    ed->dirty_frame = ed->frame_index;
    uint32_t blocked = ed_files_conflict_count(ed);
    if (blocked) ed_toast(ed, "Saved, except %u file%s changed on disk (see the prompt)", blocked, blocked == 1 ? "" : "s");
    else if (!ok) ed_toast(ed, "Save failed (see the console)");
    else if (left && scope != ED_SAVE_ALL) ed_toast(ed, "Saved %s (other unsaved changes: Save All)", scope == ED_SAVE_DOCS ? "documents" : "the scene");
    else ed_toast(ed, "Saved %s", kly_project_name(ed->project));
    return ok && !blocked;
}

bool kly_editor_save(KlyEditor *ed) { return ed_save(ed, ED_SAVE_ALL); }
bool kly_editor_save_all(KlyEditor *ed) { return ed_save(ed, ED_SAVE_ALL); }

uint32_t kly_editor_unsaved(KlyEditor *ed, KlyStrBuf *names) { return ed_unsaved(ed, names, true); }
bool kly_editor_dirty(const KlyEditor *ed) { return ed->dirty; }
const char *kly_editor_window_title(const KlyEditor *ed) { return ed->title[0] ? ed->title : "Klytotech"; }

void ed_title_update(KlyEditor *ed) {
    if (ed->project && (ed->frame_index - ed->dirty_frame >= 15 || ed->frame_index < ed->dirty_frame)) {
        ed->dirty = ed_unsaved(ed, NULL, false) != 0;
        ed->dirty_frame = ed->frame_index;
    }
    if (!ed->project) ed->dirty = false;
    if (ed->project) snprintf(ed->title, sizeof ed->title, "%s%s - Klytotech", kly_project_name(ed->project), ed->dirty ? "*" : "");
    else snprintf(ed->title, sizeof ed->title, "Klytotech");
}

uint32_t kly_editor_files_poll(KlyEditor *ed) { return ed_files_poll(ed, true); }

/* ---- guarded actions ---- */

static void perform(KlyEditor *ed, Act act, const char *arg) {
    switch (act) {
    case ACT_QUIT: ed->quit = true; break;
    case ACT_CLOSE: kly_editor_close_project(ed); break;
    case ACT_OPEN: {
        char path[512];
        snprintf(path, sizeof path, "%s", arg);
        if (!kly_editor_open_project(ed, path)) ed_toast(ed, "%s", ed->welcome_error);
        break;
    }
    case ACT_OPEN_DIALOG: ed_dialog_request(ed, ED_DIALOG_OPEN_PROJECT); break;
    case ACT_NEW:
        kly_editor_close_project(ed);
        ed->screen = ED_SCREEN_WELCOME;
        break;
    case ACT_CLOSE_CODE: ed_code_close_file(ed, arg); break;
    case ACT_OPEN_EFFECT: ed_fx_open_replacing(ed, arg); break;
    default: break;
    }
}

static bool guard(KlyEditor *ed, Act act, const char *arg) {
    EdPrompt *p = pr(ed);
    if (!ed->project) {
        perform(ed, act, arg ? arg : "");
        return true;
    }
    kly_sb_clear(&p->names);
    if (!ed_unsaved(ed, &p->names, true)) {
        perform(ed, act, arg ? arg : "");
        return true;
    }
    p->unsaved = true;
    p->act = act;
    snprintf(p->arg, sizeof p->arg, "%s", arg ? arg : "");
    p->error[0] = 0;
    return false;
}

bool kly_editor_request_quit(KlyEditor *ed) { return guard(ed, ACT_QUIT, NULL); }

/* A code tab with unsaved text being closed: Save writes that file only. */
void ed_prompt_close_code(KlyEditor *ed, const char *abs) {
    EdPrompt *p = pr(ed);
    kly_sb_clear(&p->names);
    kly_sb_append_c(&p->names, ed_files_rel(ed, abs));
    p->unsaved = true;
    p->act = ACT_CLOSE_CODE;
    snprintf(p->arg, sizeof p->arg, "%s", abs);
    p->error[0] = 0;
}
/* Another effect opened while the open one has unsaved changes: Save
 * writes that effect only, Discard drops its changes. */
void ed_prompt_open_effect(KlyEditor *ed, const char *rel) {
    EdPrompt *p = pr(ed);
    kly_sb_clear(&p->names);
    ed_fx_unsaved(ed, &p->names);
    p->unsaved = true;
    p->act = ACT_OPEN_EFFECT;
    snprintf(p->arg, sizeof p->arg, "%s", rel);
    p->error[0] = 0;
}
bool kly_editor_request_close_project(KlyEditor *ed) { return ed->project ? guard(ed, ACT_CLOSE, NULL) : false; }
bool kly_editor_request_open_project(KlyEditor *ed, const char *root) {
    return guard(ed, root && root[0] ? ACT_OPEN : ACT_OPEN_DIALOG, root);
}
bool kly_editor_request_new_project(KlyEditor *ed) { return guard(ed, ACT_NEW, NULL); }

KlyEditorPrompt kly_editor_prompt(const KlyEditor *ed) {
    if (ed_files_conflict_count(ed)) return KLY_EDITOR_PROMPT_FILE_CHANGED;
    if (ed->prompt && ed->prompt->unsaved) return KLY_EDITOR_PROMPT_UNSAVED;
    if (ed->prompt && ed->prompt->path_purpose) return KLY_EDITOR_PROMPT_PATH;
    return KLY_EDITOR_PROMPT_NONE;
}

bool ed_prompt_open(const KlyEditor *ed) { return kly_editor_prompt(ed) != KLY_EDITOR_PROMPT_NONE; }

const char *kly_editor_prompt_subject(const KlyEditor *ed) {
    const EdConflict *c = ed_files_conflict(ed);
    return c ? c->rel : "";
}

static void path_done(KlyEditor *ed, EdDialogPurpose purpose, const char *path);

bool kly_editor_prompt_choose(KlyEditor *ed, KlyEditorChoice choice) {
    EdPrompt *p = pr(ed);
    switch (kly_editor_prompt(ed)) {
    case KLY_EDITOR_PROMPT_FILE_CHANGED:
        switch (choice) {
        case KLY_EDITOR_CHOICE_RELOAD: p->show_both = false; return ed_files_resolve(ed, ED_RESOLVE_RELOAD);
        case KLY_EDITOR_CHOICE_KEEP_MINE: p->show_both = false; return ed_files_resolve(ed, ED_RESOLVE_KEEP_MINE);
        case KLY_EDITOR_CHOICE_SAVE_THEN_RELOAD: p->show_both = false; return ed_files_resolve(ed, ED_RESOLVE_SAVE_THEN_RELOAD);
        case KLY_EDITOR_CHOICE_SHOW_BOTH: p->show_both = true; return ed_files_resolve(ed, ED_RESOLVE_SHOW_BOTH);
        default: return false;
        }
    case KLY_EDITOR_PROMPT_UNSAVED: {
        Act act = p->act;
        char arg[512];
        snprintf(arg, sizeof arg, "%s", p->arg);
        if (choice == KLY_EDITOR_CHOICE_CANCEL) {
            p->unsaved = false;
            p->act = ACT_NONE;
            return true;
        }
        if (choice == KLY_EDITOR_CHOICE_SAVE && act == ACT_CLOSE_CODE) {
            if (!ed_code_save_file(ed, arg)) {
                snprintf(p->error, sizeof p->error, "%s could not be saved; it stays open.", ed_files_rel(ed, arg));
                return false;
            }
        } else if (choice == KLY_EDITOR_CHOICE_SAVE && act == ACT_OPEN_EFFECT) {
            if (!kly_editor_effect_save(ed)) {
                snprintf(p->error, sizeof p->error, "The effect could not be saved; it stays open.");
                return false;
            }
        } else if (choice == KLY_EDITOR_CHOICE_SAVE) {
            if (!kly_editor_save(ed) || ed_unsaved(ed, NULL, true)) {
                snprintf(p->error, sizeof p->error, "Not everything could be saved; nothing was closed.");
                return false;
            }
        } else if (choice != KLY_EDITOR_CHOICE_DISCARD) {
            return false;
        }
        p->unsaved = false;
        p->act = ACT_NONE;
        perform(ed, act, arg);
        return true;
    }
    case KLY_EDITOR_PROMPT_PATH:
        if (choice == KLY_EDITOR_CHOICE_CANCEL) {
            p->path_purpose = ED_DIALOG_NONE;
            return true;
        }
        if (choice == KLY_EDITOR_CHOICE_SAVE && p->path[0]) {
            EdDialogPurpose purpose = p->path_purpose;
            p->path_purpose = ED_DIALOG_NONE;
            char path[512];
            snprintf(path, sizeof path, "%s", p->path);
            path_done(ed, purpose, path);
            return true;
        }
        return false;
    default: return false;
    }
}

/* ---- dialogs ---- */

const char *ed_projects_dir(KlyEditor *ed) {
    if (ed->projects_dir[0]) return ed->projects_dir;
    if (ed->desc.projects_dir && ed->desc.projects_dir[0]) {
        snprintf(ed->projects_dir, sizeof ed->projects_dir, "%s", ed->desc.projects_dir);
    } else {
        char base[400];
        if (kly_platform_user_folder(KLY_USER_FOLDER_DOCUMENTS, base, sizeof base) ||
            kly_platform_user_folder(KLY_USER_FOLDER_HOME, base, sizeof base))
            snprintf(ed->projects_dir, sizeof ed->projects_dir, "%s/Klytotech Projects", base);
        else snprintf(ed->projects_dir, sizeof ed->projects_dir, "%s/projects", ed->config_dir);
    }
    return ed->projects_dir;
}

static const char *purpose_name(EdDialogPurpose p) {
    switch (p) {
    case ED_DIALOG_OPEN_PROJECT: return "open_project";
    case ED_DIALOG_NEW_LOCATION: return "new_project_location";
    case ED_DIALOG_IMPORT_ASSETS: return "import_assets";
    case ED_DIALOG_HEIGHTMAP: return "terrain_heightmap";
    case ED_DIALOG_BUILD_OUTPUT: return "build_output";
    case ED_DIALOG_UI_FONT: return "ui_font";
    case ED_DIALOG_PART_GUIDE: return "part_guide";
    default: return "";
    }
}

static void open_path_prompt(KlyEditor *ed, EdDialogPurpose purpose, const char *initial) {
    EdPrompt *p = pr(ed);
    p->path_purpose = purpose;
    snprintf(p->path, sizeof p->path, "%s", initial ? initial : "");
}

void ed_dialog_request(KlyEditor *ed, EdDialogPurpose purpose) {
    EdPrompt *p = pr(ed);
    static const KlyEditorDialogFilter import_filters[] = {
        { "Models, images, audio and tilesets", "gltf;glb;blend;png;jpg;jpeg;tga;hdr;ktx2;wav;ogg;flac;mp3;ktiles" },
        { "glTF models", "gltf;glb" },
        { "Blender files", "blend" },
        { "Images", "png;jpg;jpeg;tga;hdr;ktx2" },
        { "Audio", "wav;ogg;flac;mp3" },
        { "Tilesets", "ktiles" },
        { "All files", "*" },
    };
    static const KlyEditorDialogFilter font_filters[] = {
        { "Fonts (TrueType, OpenType)", "ttf;otf" },
        { "All files", "*" },
    };
    static const KlyEditorDialogFilter guide_filters[] = {
        { "Part guide (JSON)", "json" },
        { "All files", "*" },
    };
    static const KlyEditorDialogFilter heightmap_filters[] = {
        { "Heightmaps (16-bit PNG, RAW)", "png;raw;r16" },
        { "All files", "*" },
    };
    char loc[600];
    KlyEditorDialogRequest req = { .purpose = purpose_name(purpose), .default_location = loc };
    switch (purpose) {
    case ED_DIALOG_OPEN_PROJECT: {
        req.kind = KLY_EDITOR_DIALOG_OPEN_FOLDER;
        req.title = "Open Project";
        if (ed->recents.len) {
            KlyStr d = kly_path_dirname(kly_str(ed->recents.data[0].path));
            snprintf(loc, sizeof loc, "%.*s", KLY_STR_ARG(d));
        } else {
            snprintf(loc, sizeof loc, "%s", ed_projects_dir(ed));
        }
        break;
    }
    case ED_DIALOG_NEW_LOCATION:
        req.kind = KLY_EDITOR_DIALOG_OPEN_FOLDER;
        req.title = "Choose where to create the project";
        snprintf(loc, sizeof loc, "%s", ed->new_location[0] ? ed->new_location : ed_projects_dir(ed));
        if (!kly_fs_is_dir(loc)) kly_fs_mkdirs(loc);
        break;
    case ED_DIALOG_IMPORT_ASSETS:
        if (!ed->project) return;
        req.kind = KLY_EDITOR_DIALOG_OPEN_FILE;
        req.title = "Import Assets";
        req.allow_many = true;
        req.filters = import_filters;
        req.filter_count = KLY_ARRAY_COUNT(import_filters);
        loc[0] = 0;
        break;
    case ED_DIALOG_HEIGHTMAP:
        if (!ed->project) return;
        req.kind = KLY_EDITOR_DIALOG_OPEN_FILE;
        req.title = "Import Heightmap";
        req.filters = heightmap_filters;
        req.filter_count = KLY_ARRAY_COUNT(heightmap_filters);
        snprintf(loc, sizeof loc, "%s", ed->root);
        break;
    case ED_DIALOG_UI_FONT:
        if (!ed->project) return;
        req.kind = KLY_EDITOR_DIALOG_OPEN_FILE;
        req.title = "Add a UI font";
        req.allow_many = true;
        req.filters = font_filters;
        req.filter_count = KLY_ARRAY_COUNT(font_filters);
        loc[0] = 0;
        break;
    case ED_DIALOG_PART_GUIDE:
        if (!ed->project) return;
        req.kind = KLY_EDITOR_DIALOG_SAVE_FILE;
        req.title = "Export Part Guide";
        req.filters = guide_filters;
        req.filter_count = KLY_ARRAY_COUNT(guide_filters);
        ed_char_part_guide_path(ed, loc, sizeof loc);
        break;
    case ED_DIALOG_BUILD_OUTPUT:
        if (!ed->project) return;
        req.kind = KLY_EDITOR_DIALOG_OPEN_FOLDER;
        req.title = "Build Output Folder";
        snprintf(loc, sizeof loc, "%s", ed_gamebuild_output(ed));
        break;
    default: return;
    }
    p->dialog = purpose;
    p->dialog_id = ++p->next_id;
    req.id = p->dialog_id;
    if (!ed->host.show_dialog || !ed->host.show_dialog(ed->host.user, ed, &req)) {
        p->dialog_id = 0;
        p->dialog = ED_DIALOG_NONE;
        open_path_prompt(ed, purpose, purpose == ED_DIALOG_IMPORT_ASSETS || purpose == ED_DIALOG_HEIGHTMAP || purpose == ED_DIALOG_UI_FONT ? "" : loc);
    }
}

uint32_t kly_editor_dialog_pending(const KlyEditor *ed, const char **purpose) {
    if (purpose) *purpose = ed->prompt ? purpose_name(ed->prompt->dialog) : "";
    return ed->prompt ? ed->prompt->dialog_id : 0;
}

static void path_done(KlyEditor *ed, EdDialogPurpose purpose, const char *path) {
    switch (purpose) {
    case ED_DIALOG_OPEN_PROJECT: {
        /* A project.kproj picked instead of its folder. */
        char root[512];
        snprintf(root, sizeof root, "%s", path);
        if (kly_str_eq_c(kly_path_filename(kly_str(root)), "project.kproj")) {
            KlyStr d = kly_path_dirname(kly_str(path));
            snprintf(root, sizeof root, "%.*s", KLY_STR_ARG(d));
        }
        snprintf(ed->open_path, sizeof ed->open_path, "%s", root);
        if (!ed->project) {
            if (!kly_editor_open_project(ed, root)) ed_toast(ed, "%s", ed->welcome_error);
        } else {
            /* The unsaved-changes question was asked before the dialog. */
            if (!kly_editor_open_project(ed, root)) ed_toast(ed, "%s", ed->welcome_error);
        }
        break;
    }
    case ED_DIALOG_NEW_LOCATION: snprintf(ed->new_location, sizeof ed->new_location, "%s", path); break;
    case ED_DIALOG_HEIGHTMAP: ed_terrain_heightmap_picked(ed, path); break;
    case ED_DIALOG_BUILD_OUTPUT: ed_gamebuild_output_picked(ed, path); break;
    case ED_DIALOG_PART_GUIDE:
        if (ed_char_export_part_guide(ed, path)) ed_toast(ed, "Wrote the part guide to %s", path);
        else ed_toast(ed, "Could not write the part guide (see the Console)");
        break;
    case ED_DIALOG_UI_FONT:
        if (kly_editor_ui_add_font(ed, path)) ed_toast(ed, "Added the font to ui/fonts/");
        else ed_toast(ed, "Could not add %s", path);
        break;
    case ED_DIALOG_IMPORT_ASSETS: {
        const char *one[1] = { path };
        uint32_t n = ed_import_assets(ed, one, 1, NULL);
        ed_toast(ed, n ? "Imported %u file%s" : "Nothing imported", n, n == 1 ? "" : "s");
        break;
    }
    default: break;
    }
}

void kly_editor_dialog_result(KlyEditor *ed, uint32_t id, const char *const *paths, uint32_t count, const char *error) {
    EdPrompt *p = pr(ed);
    if (!id || id != p->dialog_id) return; /* stale */
    EdDialogPurpose purpose = p->dialog;
    p->dialog_id = 0;
    p->dialog = ED_DIALOG_NONE;
    KlyEditor *prev = ed_current;
    ed_current = ed;
    if (error) {
        kly_log_warn("editor: no native dialog (%s); asking for a typed path", error);
        open_path_prompt(ed, purpose, purpose == ED_DIALOG_NEW_LOCATION ? ed->new_location : "");
    } else if (count && purpose == ED_DIALOG_UI_FONT) {
        uint32_t n = 0;
        for (uint32_t i = 0; i < count; i++) n += kly_editor_ui_add_font(ed, paths[i]);
        ed_toast(ed, n ? "Added %u font%s to ui/fonts/" : "No font added", n, n == 1 ? "" : "s");
    } else if (count && purpose == ED_DIALOG_IMPORT_ASSETS) {
        uint32_t n = ed_import_assets(ed, paths, count, NULL);
        ed_toast(ed, n ? "Imported %u file%s" : "Nothing imported", n, n == 1 ? "" : "s");
    } else if (count) {
        path_done(ed, purpose, paths[0]);
    }
    ed_current = prev;
}

/* ---- import ---- */

static bool copy_file(const char *from, const char *to) {
    size_t n = 0;
    char *data = kly_fs_read(from, &n);
    if (!data) return false;
    KlyStr dir = kly_path_dirname(kly_str(to));
    char *d = kly_strndup(dir.ptr, dir.len);
    kly_fs_mkdirs(d);
    kly_free(d);
    bool ok = kly_fs_write(to, data, n);
    kly_free(data);
    return ok;
}

/* A free name in dir for file name (name_2.ext, name_3.ext ...). */
static void free_name(const char *dir, const char *name, KlyStrBuf *out) {
    KlyStr stem = kly_path_stem(kly_str(name)), ext = kly_path_extension(kly_str(name));
    for (int i = 1; i < 1000; i++) {
        kly_sb_clear(out);
        if (i == 1) kly_sb_appendf(out, "%s/%s", dir, name);
        else kly_sb_appendf(out, "%s/%.*s_%d%s%.*s", dir, KLY_STR_ARG(stem), i, ext.len ? "." : "", KLY_STR_ARG(ext));
        if (!kly_fs_exists(kly_sb_cstr(out))) return;
    }
}

/* Relative files a .gltf names ("uri": "..."), not data: URIs. */
static void gltf_uris(const char *json, KlyVec(char *) *out) {
    for (const char *s = strstr(json, "\"uri\""); s; s = strstr(s + 5, "\"uri\"")) {
        const char *q = strchr(s + 5, '"');
        if (!q) break;
        const char *e = strchr(q + 1, '"');
        if (!e) break;
        size_t n = (size_t)(e - q - 1);
        if (n && strncmp(q + 1, "data:", 5) != 0 && !memchr(q + 1, ':', n) && q[1] != '/') kly_vec_push(out, kly_strndup(q + 1, n));
    }
}

/* An image's file name in an unpacked model: its name (or the model's
 * stem and its index), kept to letters, digits, '-' and '_', with the
 * extension its MIME type gives; one no other image of the model has. */
static void image_file(const cgltf_data *d, cgltf_size i, const char *stem, char *out, size_t cap) {
    const cgltf_image *img = &d->images[i];
    const char *ext = img->mime_type && strstr(img->mime_type, "jpeg") ? "jpg" : "png";
    if (img->uri && !strncmp(img->uri, "data:image/jpeg", 15)) ext = "jpg";
    char base[96];
    size_t n = 0;
    for (const char *c = img->name ? img->name : ""; *c && n + 1 < sizeof base; c++)
        if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '-' || *c == '_')
            base[n++] = *c;
    base[n] = 0;
    if (!n) snprintf(base, sizeof base, "%s_image%u", stem, (unsigned)i);
    snprintf(out, cap, "%s.%s", base, ext);
    for (cgltf_size k = 0; k < i; k++) { /* an earlier image took the name */
        char other[160];
        image_file(d, k, stem, other, sizeof other);
        if (!strcmp(other, out)) {
            snprintf(out, cap, "%s_%u.%s", base, (unsigned)i, ext);
            break;
        }
    }
}

/* A model whose images are embedded (a .glb, or a .gltf with data: URIs)
 * written into dir as <stem>.gltf, its buffers as <stem>.bin (and
 * <stem>_N.bin) and its images as files: the importer reads a model's
 * images as image assets beside it. False (nothing written) when no
 * image is embedded, or the file doesn't read. */
static bool unpack_gltf(const char *src, const char *dir, const char *stem, KlyStrBuf *out_gltf) {
    cgltf_options opt = { 0 };
    cgltf_data *d = NULL;
    if (cgltf_parse_file(&opt, src, &d) != cgltf_result_success) return false;
    bool embedded = false;
    for (cgltf_size i = 0; i < d->images_count; i++)
        if (d->images[i].buffer_view || (d->images[i].uri && !strncmp(d->images[i].uri, "data:", 5))) embedded = true;
    if (!embedded || cgltf_load_buffers(&opt, d, src) != cgltf_result_success) {
        cgltf_free(d);
        return false;
    }
    kly_fs_mkdirs(dir);
    bool ok = true;
    /* what cgltf owns, put back before it frees them */
    char **buf_uri = KLY_NEW_ARRAY(char *, d->buffers_count + 1);
    char **img_uri = KLY_NEW_ARRAY(char *, d->images_count + 1);
    cgltf_buffer_view **img_view = KLY_NEW_ARRAY(cgltf_buffer_view *, d->images_count + 1);
    for (cgltf_size i = 0; i < d->buffers_count; i++) buf_uri[i] = d->buffers[i].uri;
    for (cgltf_size i = 0; i < d->images_count; i++) img_uri[i] = d->images[i].uri, img_view[i] = d->images[i].buffer_view;
    KlyVec(char *) names = { 0 };
    for (cgltf_size i = 0; i < d->buffers_count && ok; i++) {
        cgltf_buffer *b = &d->buffers[i];
        char name[160], path[1200];
        if (i) snprintf(name, sizeof name, "%s_%u.bin", stem, (unsigned)i);
        else snprintf(name, sizeof name, "%s.bin", stem);
        snprintf(path, sizeof path, "%s/%s", dir, name);
        ok = b->data && kly_fs_write(path, b->data, b->size);
        char *u = kly_strdup(name);
        kly_vec_push(&names, u);
        b->uri = u;
    }
    for (cgltf_size i = 0; i < d->images_count && ok; i++) {
        cgltf_image *img = &d->images[i];
        const void *bytes = NULL;
        size_t size = 0;
        void *decoded = NULL;
        if (img->buffer_view && img->buffer_view->buffer->data) {
            bytes = (const uint8_t *)img->buffer_view->buffer->data + img->buffer_view->offset;
            size = img->buffer_view->size;
        } else if (img->uri && !strncmp(img->uri, "data:", 5)) {
            const char *comma = strchr(img->uri, ',');
            if (comma) {
                size_t len = strlen(comma + 1);
                size = len / 4 * 3;
                if (len && comma[len] == '=') size--;
                if (len > 1 && comma[len - 1] == '=') size--;
                if (cgltf_load_buffer_base64(&opt, size, comma + 1, &decoded) == cgltf_result_success) bytes = decoded;
            }
        } else {
            continue; /* a file already */
        }
        char name[160], path[1200];
        image_file(d, i, stem, name, sizeof name);
        snprintf(path, sizeof path, "%s/%s", dir, name);
        ok = bytes && kly_fs_write(path, bytes, size);
        free(decoded); /* cgltf's default allocator */
        char *u = kly_strdup(name);
        kly_vec_push(&names, u);
        img->uri = u;
        img->buffer_view = NULL;
    }
    kly_sb_clear(out_gltf);
    kly_sb_appendf(out_gltf, "%s/%s.gltf", dir, stem);
    if (ok) ok = cgltf_write_file(&opt, kly_sb_cstr(out_gltf), d) == cgltf_result_success;
    for (cgltf_size i = 0; i < d->buffers_count; i++)
        d->buffers[i].uri = buf_uri[i];
    for (cgltf_size i = 0; i < d->images_count; i++) d->images[i].uri = img_uri[i], d->images[i].buffer_view = img_view[i];
    cgltf_free(d);
    kly_vec_foreach(char *, n, &names) kly_free(*n);
    kly_vec_free(&names);
    kly_free(buf_uri);
    kly_free(img_uri);
    kly_free(img_view);
    if (!ok) kly_log_warn("editor: import: could not unpack the images of %s", src);
    return ok;
}

uint32_t ed_import_assets(KlyEditor *ed, const char *const *paths, uint32_t count, const char *subdir) {
    return ed_import_assets_to(ed, paths, count, subdir, NULL);
}

uint32_t ed_import_assets_to(KlyEditor *ed, const char *const *paths, uint32_t count, const char *subdir, KlyPathList *rel) {
    if (!ed->project) return 0;
    KlyStrBuf dir = { 0 };
    kly_path_join(&dir, ed->root, "assets");
    if (subdir && subdir[0]) kly_sb_appendf(&dir, "/%s", subdir);
    kly_fs_mkdirs(kly_sb_cstr(&dir));
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (kly_str_eq_c(kly_path_extension(kly_str(paths[i])), "ktiles")) { /* tilesets go to tilesets/ */
            n += kly_editor_import_tileset(ed, paths[i]);
            continue;
        }
        KlyStr fx = kly_path_extension(kly_str(paths[i]));
        if (kly_str_eq_c(fx, "ttf") || kly_str_eq_c(fx, "otf")) { /* fonts go to ui/fonts/ (the game UI's) */
            n += kly_editor_ui_add_font(ed, paths[i]);
            continue;
        }
        KlyStr name = kly_path_filename(kly_str(paths[i]));
        char nm[256];
        snprintf(nm, sizeof nm, "%.*s", KLY_STR_ARG(name));
        KlyStrBuf to = { 0 };
        bool gltf = kly_str_eq_c(kly_path_extension(name), "gltf");
        KlyStr mext = kly_path_extension(name);
        if (gltf || kly_str_eq_c(mext, "glb")) {
            /* embedded images: unpacked into the model's own folder as a
             * .gltf, its .bin and image files, which become image assets */
            KlyStr stem = kly_path_stem(name);
            char sub[256];
            snprintf(sub, sizeof sub, "%.*s", KLY_STR_ARG(stem));
            KlyStrBuf gdir = { 0 };
            free_name(kly_sb_cstr(&dir), sub, &gdir);
            bool unpacked = unpack_gltf(paths[i], kly_sb_cstr(&gdir), sub, &to);
            kly_sb_free(&gdir);
            if (unpacked) {
                n++;
                if (rel) {
                    size_t skip = strlen(ed->root) + strlen("/assets/");
                    kly_vec_push(rel, kly_strdup(to.len > skip ? kly_sb_cstr(&to) + skip : ""));
                }
                kly_sb_free(&to);
                continue;
            }
            kly_sb_clear(&to);
        }
        if (gltf) {
            /* its own folder, so the files it names keep their relative paths */
            KlyStr stem = kly_path_stem(name);
            char sub[256];
            snprintf(sub, sizeof sub, "%.*s", KLY_STR_ARG(stem));
            KlyStrBuf gdir = { 0 };
            free_name(kly_sb_cstr(&dir), sub, &gdir);
            kly_sb_appendf(&to, "%s/%s", kly_sb_cstr(&gdir), nm);
            kly_sb_free(&gdir);
        } else {
            free_name(kly_sb_cstr(&dir), nm, &to);
        }
        if (!copy_file(paths[i], kly_sb_cstr(&to))) {
            ed_toast(ed, "Could not import %s", paths[i]);
            kly_sb_free(&to);
            continue;
        }
        n++;
        if (rel) { /* relative to assets/ */
            size_t skip = strlen(ed->root) + strlen("/assets/");
            kly_vec_push(rel, kly_strdup(to.len > skip ? kly_sb_cstr(&to) + skip : ""));
        }
        if (gltf) {
            char *json = kly_fs_read(paths[i], NULL);
            KlyVec(char *) uris = { 0 };
            if (json) gltf_uris(json, (void *)&uris);
            KlyStr src_dir = kly_path_dirname(kly_str(paths[i]));
            KlyStr dst_dir = kly_path_dirname(kly_sb_str(&to));
            kly_vec_foreach(char *, u, &uris) {
                char from[1024], dst[1024];
                snprintf(from, sizeof from, "%.*s/%s", KLY_STR_ARG(src_dir), *u);
                snprintf(dst, sizeof dst, "%.*s/%s", KLY_STR_ARG(dst_dir), *u);
                if (strstr(*u, "..")) continue; /* stays inside its folder */
                if (!kly_fs_exists(dst) && !copy_file(from, dst)) kly_log_warn("editor: import: %s names %s, not found", paths[i], *u);
                kly_free(*u);
            }
            kly_vec_free(&uris);
            kly_free(json);
        }
        kly_sb_free(&to);
    }
    kly_sb_free(&dir);
    if (n && kly_editor_assets(ed)) kly_editor_assets_poll(ed);
    ed->asset_scan_frame = 0;
    return n;
}

bool kly_editor_ui_add_font(KlyEditor *ed, const char *path) {
    KlyStr x = kly_path_extension(kly_str(path ? path : ""));
    if (!ed->project || (!kly_str_eq_c(x, "ttf") && !kly_str_eq_c(x, "otf")) || !kly_fs_exists(path)) return false;
    KlyStrBuf dir = { 0 }, to = { 0 };
    kly_path_join(&dir, ed->root, "ui/fonts");
    kly_fs_mkdirs(kly_sb_cstr(&dir));
    KlyStr name = kly_path_filename(kly_str(path));
    char nm[256];
    snprintf(nm, sizeof nm, "%.*s", KLY_STR_ARG(name));
    free_name(kly_sb_cstr(&dir), nm, &to);
    bool ok = copy_file(path, kly_sb_cstr(&to));
    kly_sb_free(&dir);
    kly_sb_free(&to);
    return ok;
}

uint32_t kly_editor_import_assets(KlyEditor *ed, const char *const *paths, uint32_t count, const char *subdir) {
    return ed_import_assets(ed, paths, count, subdir);
}

/* ---- clipboard ---- */

void ed_copy_text(KlyEditor *ed, const char *text) {
    igSetClipboardText(text); /* through the platform hooks (ed_platform.c) */
    ed_toast(ed, "Copied %s", text);
}

const char *kly_editor_clipboard(const KlyEditor *ed) { return kly_sb_cstr(&ed->clipboard); }

/* ---- File menu extras ---- */

void ed_file_menu_extra(KlyEditor *ed, const char *after) {
    if (strcmp(after, "file.open_project") != 0) return;
    if (igBeginMenu(KUI_ICON_FOLDER_OPEN "  Open Recent", ed->recents.len > 0)) {
        ed_kui_anchor("Open Recent");
        for (uint32_t i = 0; i < ed->recents.len; i++) {
            char label[700];
            snprintf(label, sizeof label, "%s  (%s)##recent%u", ed->recents.data[i].name, ed->recents.data[i].path, i);
            bool cur = ed->project && strcmp(ed->root, ed->recents.data[i].path) == 0;
            if (igMenuItem_Bool(label, NULL, cur, !cur)) {
                char path[512];
                snprintf(path, sizeof path, "%s", ed->recents.data[i].path);
                kly_editor_request_open_project(ed, path);
                break;
            }
            char an[64];
            snprintf(an, sizeof an, "recent.%u", i);
            ed_kui_anchor(an);
        }
        igEndMenu();
    } else {
        ed_kui_anchor("Open Recent");
    }
}

/* ---- drawing ---- */

static void centre_next(void) {
    ImGuiViewport *vp = igGetMainViewport();
    igSetNextWindowPos(ed_v2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f), ImGuiCond_Always, ed_v2(0.5f, 0.5f));
}

static bool button(const char *label, const char *anchor, bool primary) {
    bool r = primary ? kui_button_primary(label) : kui_button(label);
    ed_kui_anchor(anchor);
    return r;
}

static void draw_conflict(KlyEditor *ed) {
    EdPrompt *p = pr(ed);
    const EdConflict *c = ed_files_conflict(ed);
    const char *id = "File changed on disk##prompt";
    if (!igIsPopupOpen_Str(id, 0)) igOpenPopup_Str(id, 0);
    centre_next();
    if (p->show_both) igSetNextWindowSize(ed_v2(igGetMainViewport()->Size.x * 0.8f, igGetMainViewport()->Size.y * 0.75f), ImGuiCond_Always);
    if (!igBeginPopupModal(id, NULL, p->show_both ? 0 : ImGuiWindowFlags_AlwaysAutoResize)) return;
    ed_kui_anchor("prompt.file_changed");
    kui_text_accent(KUI_ICON_WARNING "  %s changed on disk", c->rel);
    if (c->dirty) {
        kui_text("The editor has unsaved changes to this file too.");
        kui_text_dim("Reload drops the editor's changes to it; Keep Mine keeps them and the next save writes over the file.");
    } else {
        kui_text("The editor has unsaved changes elsewhere, and reloading this file reopens the project.");
        kui_text_dim("Save Then Reload saves those changes first; Reload drops them; Keep Mine ignores the change on disk.");
    }
    if (c->kind == ED_CONFLICT_PROJECT || c->kind == ED_CONFLICT_TERRAIN) {
        KlyStrBuf names = { 0 };
        if (ed_unsaved(ed, &names, true)) {
            kui_text_dim("Unsaved:");
            igTextUnformatted(kly_sb_cstr(&names), NULL);
        }
        kly_sb_free(&names);
    }
    igSpacing();
    if (!c->dirty && button(KUI_ICON_SAVE " Save Then Reload", "prompt.save_then_reload", true)) {
        kly_editor_prompt_choose(ed, KLY_EDITOR_CHOICE_SAVE_THEN_RELOAD);
        igCloseCurrentPopup();
    } else if (!c->dirty) {
        igSameLine(0, -1);
    }
    if (ed_files_conflict(ed) && button(KUI_ICON_REDO " Reload", "prompt.reload", c->dirty)) {
        kly_editor_prompt_choose(ed, KLY_EDITOR_CHOICE_RELOAD);
        igCloseCurrentPopup();
    }
    if (ed_files_conflict(ed)) {
        igSameLine(0, -1);
        if (button(KUI_ICON_LOCK " Keep Mine", "prompt.keep_mine", false)) {
            kly_editor_prompt_choose(ed, KLY_EDITOR_CHOICE_KEEP_MINE);
            igCloseCurrentPopup();
        }
    }
    if (ed_files_conflict(ed)) {
        igSameLine(0, -1);
        if (button(KUI_ICON_EYE " Show Both", "prompt.show_both", false)) kly_editor_prompt_choose(ed, KLY_EDITOR_CHOICE_SHOW_BOTH);
    }
    const char *disk = NULL, *mine = NULL;
    if (p->show_both && ed_files_conflict(ed) && ed_files_show_both(ed, &disk, &mine)) {
        igSeparator();
        float w = (igGetContentRegionAvail().x - 8) * 0.5f, h = igGetContentRegionAvail().y;
        if (ed->font_mono) igPushFont(ed->font_mono, 0.0f);
        igBeginChild_Str("##disk", ed_v2(w, h), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
        kui_text_accent("On disk");
        igTextUnformatted(disk, NULL);
        igEndChild();
        ed_kui_anchor("prompt.both.disk");
        igSameLine(0, 8);
        igBeginChild_Str("##mine", ed_v2(w, h), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
        kui_text_accent("In the editor");
        igTextUnformatted(mine, NULL);
        igEndChild();
        ed_kui_anchor("prompt.both.mine");
        if (ed->font_mono) igPopFont();
    }
    if (!ed_files_conflict(ed)) p->show_both = false;
    igEndPopup();
}

static void draw_unsaved(KlyEditor *ed) {
    EdPrompt *p = pr(ed);
    const char *id = "Unsaved changes##prompt";
    if (!igIsPopupOpen_Str(id, 0)) igOpenPopup_Str(id, 0);
    centre_next();
    if (!igBeginPopupModal(id, NULL, ImGuiWindowFlags_AlwaysAutoResize)) return;
    ed_kui_anchor("prompt.unsaved");
    static const char *what[] = { "", "quitting", "closing the project", "opening another project", "opening another project",
                                  "creating a new project", "closing it", "opening another effect" };
    if (p->act == ACT_CLOSE_CODE || p->act == ACT_OPEN_EFFECT)
        kui_text_accent(KUI_ICON_SAVE "  Save changes to %s before %s?", kly_sb_cstr(&p->names), what[p->act]);
    else
        kui_text_accent(KUI_ICON_SAVE "  Save changes to %s before %s?",
                        ed->project ? kly_project_name(ed->project) : "the project", what[p->act]);
    kui_text_dim("Unsaved:");
    igBeginChild_Str("##names", ed_v2(520, KLY_MIN(igGetTextLineHeightWithSpacing() * 8, 200.0f)), ImGuiChildFlags_Borders, 0);
    igTextUnformatted(kly_sb_cstr(&p->names), NULL);
    igEndChild();
    if (p->error[0]) kui_text_error(KUI_ICON_ERROR " %s", p->error);
    igSpacing();
    if (button(KUI_ICON_SAVE " Save", "prompt.save", true)) {
        if (kly_editor_prompt_choose(ed, KLY_EDITOR_CHOICE_SAVE)) igCloseCurrentPopup();
    }
    igSameLine(0, -1);
    if (button(KUI_ICON_TRASH " Discard", "prompt.discard", false)) {
        kly_editor_prompt_choose(ed, KLY_EDITOR_CHOICE_DISCARD);
        igCloseCurrentPopup();
    }
    igSameLine(0, -1);
    if (button("Cancel", "prompt.cancel", false) || igIsKeyPressed_Bool(ImGuiKey_Escape, false)) {
        kly_editor_prompt_choose(ed, KLY_EDITOR_CHOICE_CANCEL);
        igCloseCurrentPopup();
    }
    igEndPopup();
}

static void draw_path(KlyEditor *ed) {
    EdPrompt *p = pr(ed);
    const char *id = "Choose a path##prompt";
    if (!igIsPopupOpen_Str(id, 0)) igOpenPopup_Str(id, 0);
    centre_next();
    if (!igBeginPopupModal(id, NULL, ImGuiWindowFlags_AlwaysAutoResize)) return;
    ed_kui_anchor("prompt.path");
    static const char *what[] = { "", "Project folder to open", "Folder to create the project in", "File to import", "Heightmap to import",
                                  "Folder to build the game in", "Font to add", "Folder to export the part guide to" };
    _Static_assert(sizeof what / sizeof what[0] == ED_DIALOG_COUNT, "a label per path dialog");
    kui_text_accent(KUI_ICON_FOLDER_OPEN "  %s", what[p->path_purpose]);
    kui_text_dim("No system file dialog is available here: type or paste the path.");
    igSetNextItemWidth(520);
    if (igIsWindowAppearing()) igSetKeyboardFocusHere(0);
    bool enter = igInputText("##path", p->path, sizeof p->path, ImGuiInputTextFlags_EnterReturnsTrue, NULL, NULL);
    ed_kui_anchor("prompt.path.text");
    ed_kui_anchor_value("prompt.path.text", "%s", p->path);
    if (button("OK", "prompt.path.ok", true) || enter) {
        if (kly_editor_prompt_choose(ed, KLY_EDITOR_CHOICE_SAVE)) igCloseCurrentPopup();
    }
    igSameLine(0, -1);
    if (button("Cancel", "prompt.path.cancel", false)) {
        kly_editor_prompt_choose(ed, KLY_EDITOR_CHOICE_CANCEL);
        igCloseCurrentPopup();
    }
    igEndPopup();
}

void ed_prompt_draw(KlyEditor *ed) {
    switch (kly_editor_prompt(ed)) {
    case KLY_EDITOR_PROMPT_FILE_CHANGED: draw_conflict(ed); break;
    case KLY_EDITOR_PROMPT_UNSAVED: draw_unsaved(ed); break;
    case KLY_EDITOR_PROMPT_PATH: draw_path(ed); break;
    default: break;
    }
}
