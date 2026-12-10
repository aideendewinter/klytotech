/* Klytotech editor — lifetime, frame loop and the docking shell.
 *
 * A frame: queued test events and fed platform events go to ImGui, then the
 * shell draws the menu bar, the toolbar with the active-zone breadcrumb, the
 * dock space with every open panel, and the status bar. The dock layout is
 * stored per project in .klyto/editor_layout.kdl (ImGui's ini text plus
 * which panels are open); without one the default layout is built with the
 * dock builder. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/ecs.h"
#include "kly/editor_play.h"
#include "kly/editor_undo.h"
#include "kly/fs.h"
#include "kly/anim_graph.h"
#include "kly/graph.h"
#include "kly/log.h"
#include "kly/shader_graph.h"
#include "kly/thread.h"
#include "kly/world.h"

#include <stdarg.h>
#include <stdio.h>

bool ed_platform_feed(KlyEditor *ed, const KlyEvent *ev);
void ed_platform_init(KlyEditor *ed);
int ed_imgui_key(int kly_key);
void ed_gpu_release_imgui_textures(EdGpu *g, ImDrawData *dd);
void ed_builtin_commands(KlyEditor *ed);

static void *im_alloc(size_t sz, void *user) {
    (void)user;
    return kly_alloc(sz);
}
static void im_free(void *p, void *user) {
    (void)user;
    kly_free(p);
}

const char *kly_editor_template_name(KlyEditorTemplate t) {
    switch (t) {
    case KLY_EDITOR_TEMPLATE_EMPTY: return "Empty";
    case KLY_EDITOR_TEMPLATE_FIRST_PERSON: return "First Person";
    case KLY_EDITOR_TEMPLATE_THIRD_PERSON: return "Third Person";
    default: return "?";
    }
}

/* ---- panels and commands ---- */

void ed_register_panel(KlyEditor *ed, const char *name, const char *icon, EdPanelFn fn, void *user, uint32_t owner) {
    EdPanel *p = ed_find_panel(ed, name);
    if (!p) {
        p = kly_vec_push_zero(&ed->panels);
        p->open = true;
    } else if (p->owner != owner) {
        EdPanel keep = *p;
        keep.shadowed_by = owner;
        kly_vec_push(&ed->shadowed_panels, keep);
        p = ed_find_panel(ed, name);
    }
    snprintf(p->name, sizeof p->name, "%s", name);
    snprintf(p->icon, sizeof p->icon, "%s", icon ? icon : "");
    p->draw = fn;
    p->user = user;
    p->owner = owner;
}

EdPanel *ed_find_panel(KlyEditor *ed, const char *name) {
    kly_vec_foreach(EdPanel, p, &ed->panels) if (strcmp(p->name, name) == 0) return p;
    return NULL;
}

void ed_register_command(KlyEditor *ed, const EdCommand *cmd) {
    kly_vec_foreach(EdCommand, c, &ed->commands) {
        if (strcmp(c->name, cmd->name) == 0) {
            if (c->owner != cmd->owner) {
                EdCommand keep = *c;
                keep.shadowed_by = cmd->owner;
                kly_vec_push(&ed->shadowed_commands, keep);
            }
            *c = *cmd;
            c->shadowed_by = 0;
            return;
        }
    }
    kly_vec_push(&ed->commands, *cmd);
    kly_vec_last(&ed->commands).shadowed_by = 0;
}

/* The most recent registration that `owner` replaced under this name. */
static int shadow_panel(KlyEditor *ed, const char *name, uint32_t owner) {
    for (uint32_t i = ed->shadowed_panels.len; i-- > 0;)
        if (ed->shadowed_panels.data[i].shadowed_by == owner && strcmp(ed->shadowed_panels.data[i].name, name) == 0)
            return (int)i;
    return -1;
}
static int shadow_command(KlyEditor *ed, const char *name, uint32_t owner) {
    for (uint32_t i = ed->shadowed_commands.len; i-- > 0;)
        if (ed->shadowed_commands.data[i].shadowed_by == owner && strcmp(ed->shadowed_commands.data[i].name, name) == 0)
            return (int)i;
    return -1;
}

void ed_remove_owner(KlyEditor *ed, uint32_t owner) {
    /* Replacements of the owner's own registrations die with it; a later
     * owner that replaced one of them now restores to what it replaced. */
    for (uint32_t i = 0; i < ed->shadowed_panels.len;) {
        if (ed->shadowed_panels.data[i].owner == owner) {
            uint32_t by = ed->shadowed_panels.data[i].shadowed_by;
            char name[64];
            snprintf(name, sizeof name, "%s", ed->shadowed_panels.data[i].name);
            kly_vec_remove_at(&ed->shadowed_panels, i);
            kly_vec_foreach(EdPanel, s, &ed->shadowed_panels) if (s->shadowed_by == owner && strcmp(s->name, name) == 0) s->shadowed_by = by;
        } else {
            i++;
        }
    }
    for (uint32_t i = 0; i < ed->shadowed_commands.len;) {
        if (ed->shadowed_commands.data[i].owner == owner) {
            uint32_t by = ed->shadowed_commands.data[i].shadowed_by;
            char name[64];
            snprintf(name, sizeof name, "%s", ed->shadowed_commands.data[i].name);
            kly_vec_remove_at(&ed->shadowed_commands, i);
            kly_vec_foreach(EdCommand, s, &ed->shadowed_commands) if (s->shadowed_by == owner && strcmp(s->name, name) == 0) s->shadowed_by = by;
        } else {
            i++;
        }
    }
    for (uint32_t i = 0; i < ed->panels.len;) {
        EdPanel *p = &ed->panels.data[i];
        if (p->owner != owner) {
            i++;
            continue;
        }
        int k = shadow_panel(ed, p->name, owner);
        if (k < 0) {
            kly_vec_remove_at(&ed->panels, i);
            continue;
        }
        /* Bring back what it replaced, keeping the window's state. */
        EdPanel back = ed->shadowed_panels.data[k];
        kly_vec_remove_at(&ed->shadowed_panels, (uint32_t)k);
        back.open = p->open;
        back.focus = p->focus;
        back.shadowed_by = 0;
        *p = back;
        i++;
    }
    for (uint32_t i = 0; i < ed->commands.len;) {
        EdCommand *c = &ed->commands.data[i];
        if (c->owner != owner) {
            i++;
            continue;
        }
        int k = shadow_command(ed, c->name, owner);
        if (k < 0) {
            kly_vec_remove_at(&ed->commands, i);
            continue;
        }
        *c = ed->shadowed_commands.data[k];
        c->shadowed_by = 0;
        kly_vec_remove_at(&ed->shadowed_commands, (uint32_t)k);
        i++;
    }
}

bool kly_editor_run_command(KlyEditor *ed, const char *name) {
    kly_vec_foreach(EdCommand, c, &ed->commands) {
        if (strcmp(c->name, name) == 0) {
            KlyEditor *prev = ed_current;
            ed_current = ed;
            bool r = c->fn ? c->fn(ed, c->user) : false;
            ed_current = prev;
            return r;
        }
    }
    kly_log_warn("editor: unknown command '%s'", name);
    return false;
}

bool kly_editor_has_command(const KlyEditor *ed, const char *name) {
    kly_vec_foreach(EdCommand, c, &ed->commands) if (strcmp(c->name, name) == 0) return true;
    return false;
}

bool kly_editor_show_panel(KlyEditor *ed, const char *name, bool open) {
    EdPanel *p = ed_find_panel(ed, name);
    if (!p) return false;
    p->open = open;
    p->focus = open ? 3 : 0;
    return true;
}

bool kly_editor_panel_open(const KlyEditor *ed, const char *name) {
    kly_vec_foreach(EdPanel, p, &ed->panels) if (strcmp(p->name, name) == 0) return p->open;
    return false;
}

void ed_toast(KlyEditor *ed, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(ed->toast, sizeof ed->toast, fmt, ap);
    va_end(ap);
    ed->toast_time = 4.0f;
    ed_console_add(ed, KLY_LOG_INFO, ed->toast);
}

/* ---- lifetime ---- */

static void copy_strings(KlyVec(char *) *dst, const char *const *src, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) kly_vec_push(dst, kly_strdup(src[i]));
}

KlyEditor *kly_editor_create(const KlyEditorDesc *desc) {
    if (!desc || !desc->config_dir) {
        kly_log_error("editor: config_dir is required");
        return NULL;
    }
    KlyEditor *ed = KLY_NEW(KlyEditor);
    ed->desc = *desc;
    snprintf(ed->config_dir, sizeof ed->config_dir, "%s", desc->config_dir);
    ed->desc.config_dir = ed->config_dir;
    ed->desc.theme_path = NULL; /* ed->theme_path holds the theme in use */
    copy_strings((void *)&ed->play_args, desc->play_child_args, desc->play_child_arg_count);
    copy_strings((void *)&ed->ext_dirs, desc->extension_dirs, desc->extension_dir_count);
    ed->desc.play_child_exe = desc->play_child_exe ? kly_strdup(desc->play_child_exe) : NULL;
    if (desc->host) ed->host = *desc->host;
    ed->desc.host = NULL;
    if (desc->projects_dir) snprintf(ed->projects_dir, sizeof ed->projects_dir, "%s", desc->projects_dir);
    ed->desc.projects_dir = NULL;
    ed->light = desc->light_theme && !desc->dark_theme;
    ed->theme_forced = desc->light_theme || desc->dark_theme;
    ed->scale = desc->ui_scale > 0 ? desc->ui_scale : 1.0f;
    ed->first_frame = true;
    ed->zone_map_zoom = 1.0f;
    kly_fs_mkdirs(ed->config_dir);

    igSetAllocatorFunctions(im_alloc, im_free, NULL);
    ed->imgui = igCreateContext(NULL);
    igSetCurrentContext(ed->imgui);
    ImGuiIO *io = igGetIO_Nil();
    io->IniFilename = NULL;
    io->LogFilename = NULL;
    io->ConfigFlags |= ImGuiConfigFlags_DockingEnable | ImGuiConfigFlags_NavEnableKeyboard;
    io->ConfigWindowsMoveFromTitleBarOnly = true;
    ed_platform_init(ed);
    ed_recents_load(ed); /* the saved theme choice and file, before the fonts and style are built from them */
    /* Theme: the embedded default, overridden by --theme, else by the file
     * Preferences saved. */
    ed_theme_load_file(ed, desc->theme_path ? desc->theme_path : ed->theme_saved_file[0] ? ed->theme_saved_file : NULL);
    ed_fonts_load(ed);
    ed_theme_apply(ed);

    ed->gpu = ed_gpu_create(desc->rhi);
    ed_console_init(ed);

    ed_register_panel(ed, "Viewport", KUI_ICON_CUBE, ed_viewport_panel, NULL, 0);
    ed_register_panel(ed, "Outliner", KUI_ICON_LAYERS, ed_outliner_panel, NULL, 0);
    ed_register_panel(ed, "Inspector", KUI_ICON_GEAR, ed_inspector_panel, NULL, 0);
    ed_register_panel(ed, "Zone Map", KUI_ICON_MAP, ed_zonemap_panel, NULL, 0);
    ed_register_panel(ed, "Zone Settings", KUI_ICON_TAG, ed_zone_settings_panel, NULL, 0);
    ed_register_panel(ed, "Build", KUI_ICON_HAMMER, ed_build_panel, NULL, 0);
    ed_register_panel(ed, "Build Game", KUI_ICON_CUBES, ed_gamebuild_panel, NULL, 0);
    ed_register_panel(ed, "Tileset", KUI_ICON_LAYERS, ed_tileset_panel, NULL, 0);
    ed_register_panel(ed, "Terrain", KUI_ICON_GLOBE, ed_terrain_panel, NULL, 0);
    ed_register_panel(ed, "Foliage", KUI_ICON_PIN, ed_foliage_panel, NULL, 0);
    ed_register_panel(ed, "Console", KUI_ICON_TERMINAL, ed_console_panel, NULL, 0);
    ed_register_panel(ed, "Problems", KUI_ICON_WARNING, ed_problems_panel, NULL, 0);
    ed_register_panel(ed, "Play", KUI_ICON_PLAY, ed_play_panel, NULL, 0);
    ed_register_panel(ed, "Extensions", KUI_ICON_PLUG, ed_extensions_panel, NULL, 0);
    ed_register_panel(ed, "Graph", KUI_ICON_GRAPH, ed_graph_panel, NULL, 0);
    ed_register_panel(ed, "Assets", KUI_ICON_FOLDER_OPEN, ed_asset_browser_panel, NULL, 0);
    ed_register_panel(ed, "Animation", "\xef\x95\x94", ed_anim_panel, NULL, 0);          /* person-walking */
    ed_register_panel(ed, "Shape Keys", "\xef\x87\x9e", ed_anim_shapes_panel, NULL, 0);    /* sliders */
    ed_register_panel(ed, "Timeline", "\xef\x80\x88", ed_anim_timeline_panel, NULL, 0);    /* film */
    ed_register_panel(ed, "Anim Graphs", KUI_ICON_GRAPH, ed_anim_graphs_panel, NULL, 0);
    ed_register_panel(ed, "Cameras", "\xef\x80\xb0", ed_anim_cameras_panel, NULL, 0);       /* camera */
    ed_register_panel(ed, "Splines", "\xef\x8c\x98", ed_anim_splines_panel, NULL, 0);    /* bezier-curve */
    ed_register_panel(ed, "Rig Setup", KUI_ICON_GEAR, ed_anim_rig_panel, NULL, 0);
    ed_register_panel(ed, "Dope Sheet", "\xef\x88\x99", ed_anim_dope_panel, NULL, 0);    /* diamond */
    ed_register_panel(ed, "Graph Editor", KUI_ICON_CHART, ed_anim_graph_panel, NULL, 0);
    ed_register_panel(ed, "Character", KUI_ICON_HAND, ed_char_panel, NULL, 0);
    ed_register_panel(ed, "Shader Graph", KUI_ICON_BRUSH, ed_shader_panel, NULL, 0);
    ed_register_panel(ed, "Links", KUI_ICON_LINK, ed_links_panel, NULL, 0);
    ed_register_panel(ed, "History", KUI_ICON_UNDO, ed_history_panel, NULL, 0);
    ed_register_panel(ed, "Preferences", KUI_ICON_GEAR, ed_prefs_panel, NULL, 0);
    ed_register_panel(ed, "Effects", "\xef\x83\x90", ed_fx_panel, NULL, 0); /* wand-magic */
    ed_register_panel(ed, "Project Settings", KUI_ICON_GEAR, ed_settings_panel, NULL, 0);
    ed_register_panel(ed, "World Settings", KUI_ICON_GLOBE, ed_world_settings_panel, NULL, 0);
    ed_register_panel(ed, "Environment", KUI_ICON_EYE, ed_environment_panel, NULL, 0);
    ed_register_panel(ed, "Input Map", KUI_ICON_HAND, ed_input_panel, NULL, 0);
    ed_register_panel(ed, "Material", KUI_ICON_PALETTE, ed_material_panel, NULL, 0);
    ed_register_panel(ed, "UI Layout", KUI_ICON_LAYOUT, ed_ui_panel, NULL, 0);
    ed_register_panel(ed, "UI Preview", KUI_ICON_EYE, ed_ui_preview_panel, NULL, 0);
    ed_register_panel(ed, "Code", KUI_ICON_CODE, ed_code_panel, NULL, 0);
    ed_find_panel(ed, "Viewport")->no_padding = true;
    /* opened from the File and View menus and the world breadcrumb */
    ed_find_panel(ed, "Project Settings")->open = false;
    ed_find_panel(ed, "World Settings")->open = false;
    ed_find_panel(ed, "Environment")->open = false;
    ed_find_panel(ed, "Foliage")->open = false;
    ed_find_panel(ed, "Input Map")->open = false;
    ed_find_panel(ed, "Material")->open = false;
    ed_find_panel(ed, "UI Layout")->open = false;
    ed_find_panel(ed, "UI Preview")->open = false;
    ed_find_panel(ed, "Graph")->open = false;
    ed_find_panel(ed, "Character")->open = false; /* opened from the View menu or kly_editor_show_panel */
    ed_find_panel(ed, "Shader Graph")->open = false;
    ed_find_panel(ed, "History")->open = false; /* Edit > Undo History..., View > History */
    ed_find_panel(ed, "Links")->open = false;   /* opened from the View menu, Edit > Link Portals... */
    ed_find_panel(ed, "Effects")->open = false;
    ed_find_panel(ed, "Tileset")->open = false; /* the Build panel's pen, View > Tileset */
    ed_find_panel(ed, "Code")->open = false; /* opens with the first script */
    ed->open_source = ed_code_open_source;   /* kly_editor_set_source_opener replaces it */
    ed_find_panel(ed, "Build Game")->open = false; /* File > Build Game... */
    ed_find_panel(ed, "Preferences")->open = false; /* Tools > Preferences... */
    ed_builtin_commands(ed);

    ed->graph_types = kly_types_create();
    ed->graphs = kly_graph_registry_create(ed->graph_types);
    kly_anim_graph_type_register(ed->graphs); /* .kgraph state machines and blend trees */
    ed_graph_add_reroute(kly_shader_graph_register(ed->graphs)); /* .kgraph materials (ed_shader.c); reroutes before any graph loads */
    ed->graph_view = ed_graph_view_create(ed);
    ed_shader_init(ed);
    ed->play = ed_play_create(ed);
    ed->ext = ed_ext_create(ed);
    return ed;
}

void kly_editor_destroy(KlyEditor *ed) {
    if (!ed) return;
    igSetCurrentContext(ed->imgui);
    ed_current = ed;
    ed_play_destroy(ed->play);
    ed_inspector_live_free(ed);
    ed->play = NULL;
    kly_editor_close_project(ed);
    ed_prompt_free(ed);
    ed_dist_free(ed);
    ed_code_free(ed);
    kly_fs_list_free(&ed->script_names);
    ed_ext_destroy(ed->ext);
    ed->ext = NULL;
    ed_shader_free(ed);
    ed_material_free(ed);
    ed_ui_free(ed);
    ed_graph_view_destroy(ed->graph_view);
    kly_graph_registry_destroy(ed->graphs);
    kly_types_destroy(ed->graph_types);
    if (ed->gpu) {
        ed_gpu_release_imgui_textures(ed->gpu, igGetDrawData());
        /* Textures ImGui never handed to a draw list yet. */
        ImGuiPlatformIO *pio = igGetPlatformIO_Nil();
        for (int i = 0; i < pio->Textures.Size; i++) {
            ImTextureData *t = pio->Textures.Data[i];
            if (t->TexID) {
                ImDrawData fake = { 0 };
                ImVector_ImTextureDataPtr one = { 1, 1, &t };
                fake.Textures = &one;
                ed_gpu_release_imgui_textures(ed->gpu, &fake);
            }
        }
    }
    ed_gpu_destroy(ed->gpu);
    igDestroyContext(ed->imgui);
    ed_prefs_free(ed);
    ed_console_fini(ed);
    ed_recents_free(ed);
    kly_vec_foreach(char *, s, &ed->play_args) kly_free(*s);
    kly_vec_foreach(char *, s, &ed->ext_dirs) kly_free(*s);
    kly_vec_free(&ed->play_args);
    kly_vec_free(&ed->ext_dirs);
    kly_fs_list_free(&ed->ext_disabled);
    kly_free((void *)ed->desc.play_child_exe);
    kly_vec_free(&ed->panels);
    kly_vec_free(&ed->commands);
    kly_vec_free(&ed->shadowed_panels);
    kly_vec_free(&ed->shadowed_commands);
    kly_map_free(&ed->anchors);
    kly_map_free(&ed->kgraph_types);
    kly_vec_free(&ed->anchor_rects);
    kly_vec_free(&ed->anchor_name_at);
    kly_vec_free(&ed->anchor_value_at);
    kly_vec_free(&ed->anchor_clip);
    kly_sb_free(&ed->anchor_text);
    kly_vec_free(&ed->queued);
    kly_vec_free(&ed->vp.pick);
    kly_vec_free(&ed->scene.zones);
    kly_vec_free(&ed->scene.boxes);
    kly_vec_free(&ed->scene.meshes);
    kly_vec_free(&ed->scene.skins);
    kly_vec_free(&ed->scene.lights);
    kly_vec_free(&ed->scene.water_bodies);
    kly_vec_free(&ed->scene.probes);
    kly_vec_free(&ed->scene.portals);
    kly_vec_free(&ed->scene.skin_matrices);
    kly_vec_free(&ed->scene.skin_weights);
    kly_sb_free(&ed->clipboard);
    if (ed_current == ed) ed_current = NULL;
    kly_free(ed);
}

/* ---- input ---- */

void kly_editor_feed(KlyEditor *ed, const KlyEvent *ev) { kly_vec_push(&ed->queued, *ev); }

void kly_editor_ui_click(KlyEditor *ed, float x, float y, bool double_click) {
    KlyEvent e = { .type = KLY_EVENT_MOUSE_MOTION };
    e.motion.x = x;
    e.motion.y = y;
    kly_vec_push(&ed->queued, e);
    for (int i = 0; i < (double_click ? 2 : 1); i++) {
        KlyEvent d = { .type = KLY_EVENT_MOUSE_BUTTON_DOWN };
        d.button.button = KLY_MOUSE_LEFT;
        d.button.x = x;
        d.button.y = y;
        d.button.clicks = (uint8_t)(i + 1);
        kly_vec_push(&ed->queued, d);
        d.type = KLY_EVENT_MOUSE_BUTTON_UP;
        kly_vec_push(&ed->queued, d);
    }
}

void kly_editor_ui_type(KlyEditor *ed, const char *utf8) {
    size_t n = strlen(utf8);
    for (size_t i = 0; i < n;) {
        KlyEvent e = { .type = KLY_EVENT_TEXT_INPUT };
        size_t k = KLY_MIN(n - i, (size_t)KLY_EVENT_TEXT_CAP - 1);
        while (k > 0 && i + k < n && ((unsigned char)utf8[i + k] & 0xc0) == 0x80) k--; /* UTF-8 boundary */
        memcpy(e.text.text, utf8 + i, k);
        kly_vec_push(&ed->queued, e);
        i += k;
    }
}

const char *kly_editor_ui_tooltip(const KlyEditor *ed) { return ed->tooltip; }
const char *kly_editor_ui_message(const KlyEditor *ed) {
    return ed->message[0] ? ed->message : ed->toast_time > 0.0f ? ed->toast : ""; /* the prompt, else the toast shown */
}

/* ---- shell ---- */

static const EdTheme *cur_theme(const KlyEditor *ed) { return ed->light ? &ed->theme_light : &ed->theme_dark; }

static ImU32 theme_u32(const KlyEditor *ed, EdColor c) { return ed_rgba(cur_theme(ed)->colors[c]); }

static void menu_bar(KlyEditor *ed) {
    if (!igBeginMainMenuBar()) return;
    static const char *menus[] = { "File", "Edit", "View", "Zone", "Play", "Tools", "Help" };
    for (uint32_t m = 0; m < KLY_ARRAY_COUNT(menus); m++) {
        bool any = false;
        kly_vec_foreach(EdCommand, c, &ed->commands) if (strcmp(c->menu, menus[m]) == 0) any = true;
        if (!any && strcmp(menus[m], "View") != 0) continue;
        if (igBeginMenu(menus[m], true)) {
            ed_kui_anchor(menus[m]);
            if (strcmp(menus[m], "View") == 0) {
                kly_vec_foreach(EdPanel, p, &ed->panels) {
                    char label[96];
                    snprintf(label, sizeof label, "%s  %s", p->icon, p->name);
                    /* shows it, in front (also a tab behind another);
                     * its tab's x closes it */
                    if (igMenuItem_Bool(label, NULL, p->open, true)) kly_editor_show_panel(ed, p->name, true);
                    char an[96];
                    snprintf(an, sizeof an, "view.panel.%s", p->name);
                    ed_kui_anchor(an); /* the panel's toggle */
                }
                igSeparator();
            }
            bool shapes_done = false, ran = false;
            for (uint32_t i = 0; i < ed->commands.len && !ran; i++) {
                EdCommand *c = &ed->commands.data[i];
                if (strcmp(c->menu, menus[m]) != 0) continue;
                if (!strncmp(c->name, "shape.", 6)) {
                    /* the shape.* commands: one submenu, where the first of them is */
                    if (shapes_done) continue;
                    shapes_done = true;
                    bool open = igBeginMenu(KUI_ICON_CUBE "  Shape", ed->project != NULL);
                    ed_kui_anchor("Shape");
                    ed_kui_anchor("edit.shape");
                    if (!open) continue;
                    for (uint32_t k = i; k < ed->commands.len; k++) {
                        EdCommand *sc = &ed->commands.data[k];
                        if (strcmp(sc->menu, menus[m]) != 0 || strncmp(sc->name, "shape.", 6) != 0) continue;
                        if (igMenuItem_Bool(sc->label, NULL, false, true)) {
                            char name[64];
                            snprintf(name, sizeof name, "%s", sc->name);
                            kly_editor_run_command(ed, name);
                            ran = true; /* the command list may have changed */
                            break;
                        }
                        ed_kui_anchor(sc->label);
                        ed_kui_anchor(sc->name);
                    }
                    igEndMenu();
                    continue;
                }
                bool enabled = ed->project || strncmp(c->name, "file.", 5) != 0 || !strcmp(c->name, "file.new_project") ||
                               !strcmp(c->name, "file.open_project") || !strcmp(c->name, "file.quit");
                if (igMenuItem_Bool(c->label, c->shortcut[0] ? c->shortcut : NULL, false, enabled)) {
                    char name[64];
                    snprintf(name, sizeof name, "%s", c->name);
                    kly_editor_run_command(ed, name);
                    break; /* the command list may have changed */
                }
                ed_kui_anchor(c->label);
                ed_kui_anchor(c->name); /* "file.save": found by command name too */
                if (strcmp(menus[m], "File") == 0) ed_file_menu_extra(ed, c->name);
                if (!strcmp(c->name, "file.save_all") || !strcmp(c->name, "file.import_assets") ||
                    !strcmp(c->name, "file.close_project"))
                    igSeparator();
            }
            igEndMenu();
        } else {
            ed_kui_anchor(menus[m]);
        }
    }
    igEndMainMenuBar();
}

static void crumb_sep(void) {
    igSameLine(0, 4);
    igTextDisabled(KUI_ICON_CHEVRON);
    igSameLine(0, 4);
}

static void toolbar(KlyEditor *ed, float y, float w, float h) {
    igSetNextWindowPos(ed_v2(0, y), ImGuiCond_Always, ed_v2(0, 0));
    igSetNextWindowSize(ed_v2(w, h), ImGuiCond_Always);
    ImGuiWindowFlags f = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;
    igPushStyleVar_Vec2(ImGuiStyleVar_WindowPadding, ed_v2(8, 5));
    igPushStyleColor_U32(ImGuiCol_WindowBg, theme_u32(ed, ED_COL_PANEL));
    igBegin("##toolbar", NULL, f);
    igPopStyleColor(1);
    igPopStyleVar(1);
    /* Breadcrumb: Project > World > Display name (location id). */
    KlyWorld *w0 = ed->zones.world;
    igPushStyleColor_U32(ImGuiCol_Button, 0);
    if (igButton(kly_project_name(ed->project), ed_v2(0, 0))) igOpenPopup_Str("crumb_project", 0);
    ed_kui_anchor("crumb.project");
    crumb_sep();
    if (igButton(w0 ? kly_world_display_name(w0) : "-", ed_v2(0, 0))) igOpenPopup_Str("crumb_world", 0);
    ed_kui_anchor("crumb.world");
    crumb_sep();
    char id[KLY_ZONE_ID_MAX], label[200];
    kly_zone_id_format(ed->zones.anchor, id, sizeof id);
    const char *dn = !ed->zones.implicit && w0 ? kly_world_zone_display_name(w0, ed->zones.active) : NULL;
    snprintf(label, sizeof label, "%s (%s)##crumbzone", dn && dn[0] ? dn : (ed->zones.implicit ? "Empty cell" : "Unnamed zone"), id);
    igPushStyleColor_U32(ImGuiCol_Text, theme_u32(ed, ED_COL_ACCENT));
    if (ed->font_bold) igPushFont(ed->font_bold, 0.0f);
    if (igButton(label, ed_v2(0, 0))) igOpenPopup_Str("crumb_zone", 0);
    if (ed->font_bold) igPopFont();
    igPopStyleColor(1);
    ed_kui_anchor("crumb.zone");
    igPopStyleColor(1);
    if (igBeginPopup("crumb_project", 0)) {
        if (igMenuItem_Bool(KUI_ICON_SAVE "  Save All", "Ctrl+Shift+S", false, true)) kly_editor_save(ed);
        if (igMenuItem_Bool(KUI_ICON_FOLDER "  Close project", NULL, false, true)) kly_editor_run_command(ed, "file.close_project");
        igEndPopup();
    }
    if (igBeginPopup("crumb_world", 0)) {
        for (uint32_t i = 0; i < kly_project_world_count(ed->project); i++) {
            KlyWorld *wi = kly_project_world_at(ed->project, i);
            char wl[96];
            snprintf(wl, sizeof wl, "%s  %s##w%u", KUI_ICON_GLOBE, kly_world_display_name(wi), i);
            if (igMenuItem_Bool(wl, NULL, wi == w0, true) && wi != w0) {
                KlyIVec3 cell = kly_world_zone_count(wi) ? kly_world_zone_anchor(wi, kly_world_zone_at(wi, 0)) : kly_iv3(0, 0, 0);
                kly_editor_set_active_zone(ed, kly_world_key(wi), cell);
            }
        }
        igSeparator();
        if (igMenuItem_Bool(KUI_ICON_PLUS "  New World...", NULL, false, true)) kly_editor_run_command(ed, "file.new_world");
        ed_kui_anchor("crumb.new_world");
        if (igMenuItem_Bool(KUI_ICON_GEAR "  World Settings", NULL, false, true)) kly_editor_show_panel(ed, "World Settings", true);
        ed_kui_anchor("crumb.world_settings");
        if (igMenuItem_Bool(KUI_ICON_EYE "  Environment", NULL, false, true)) kly_editor_show_panel(ed, "Environment", true);
        ed_kui_anchor("crumb.environment");
        igEndPopup();
    }
    if (igBeginPopup("crumb_zone", 0)) {
        for (uint32_t i = 0; w0 && i < kly_world_zone_count(w0); i++) {
            KlyZoneKey z = kly_world_zone_at(w0, i);
            char zid[KLY_ZONE_ID_MAX], zl[200];
            kly_zone_id_format(kly_world_zone_anchor(w0, z), zid, sizeof zid);
            const char *zn = kly_world_zone_display_name(w0, z);
            snprintf(zl, sizeof zl, "%s (%s)##z%u", zn && zn[0] ? zn : zid, zid, i);
            if (igMenuItem_Bool(zl, NULL, z == ed->zones.active, true))
                kly_editor_set_active_zone(ed, kly_world_key(w0), kly_world_zone_anchor(w0, z));
        }
        igEndPopup();
    }
    /* Tools on the right of the breadcrumb. */
    igSameLine(0, 24);
    if (kui_icon_button(KUI_ICON_UNDO, "Undo", false)) kly_editor_undo(ed);
    igSameLine(0, 2);
    if (kui_icon_button(KUI_ICON_REDO, "Redo", false)) kly_editor_redo(ed);
    igSameLine(0, 12);
    if (kui_icon_button(KUI_ICON_MOVE, "Move (W)", ed->vp.gizmo == ED_GIZMO_MOVE)) ed->vp.gizmo = ED_GIZMO_MOVE;
    igSameLine(0, 2);
    if (kui_icon_button(KUI_ICON_ROTATE, "Rotate (E)", ed->vp.gizmo == ED_GIZMO_ROTATE)) ed->vp.gizmo = ED_GIZMO_ROTATE;
    igSameLine(0, 2);
    if (kui_icon_button(KUI_ICON_SCALE, "Scale (R)", ed->vp.gizmo == ED_GIZMO_SCALE)) ed->vp.gizmo = ED_GIZMO_SCALE;
    igSameLine(0, 2);
    if (kui_icon_button(KUI_ICON_MAGNET, "Grid snapping", ed->vp.snap.grid)) ed->vp.snap.grid = !ed->vp.snap.grid;
    igSameLine(0, 12);
    bool playing = ed_play_running(ed);
    if (kui_icon_button(playing ? KUI_ICON_STOP : KUI_ICON_PLAY, playing ? "Stop" : "Play", playing))
        kly_editor_run_command(ed, playing ? "play.stop" : "play.start");
    igEnd();
}

static void format_bytes(char *buf, size_t cap, uint64_t b) {
    if (b >= (1u << 20)) snprintf(buf, cap, "%.1f MB", (double)b / (1024.0 * 1024.0));
    else if (b >= 1024) snprintf(buf, cap, "%.1f KB", (double)b / 1024.0);
    else snprintf(buf, cap, "%llu B", (unsigned long long)b);
}

/* Memory per tier: bytes of component data of loaded entities by the tier
 * of their zone (Active, Full); LOD zones hold no entities, only HLODs. */
static void tier_memory(KlyEditor *ed, uint64_t out[4]) {
    memset(out, 0, sizeof(uint64_t) * 4);
    if (!ed->ecs) return;
    KlyQuery *q = kly_query_new(ed->ecs, &(KlyQueryDesc){ .terms = { { kly_pair_wildcard(KLY_ID(InZone)), KLY_ACCESS_NONE } } });
    for (KlyIter it = kly_query_iter(ed->ecs, q); kly_query_next(&it);) {
        KlyEntity zent = kly_entity_from_index(ed->ecs, kly_pair_target_index(it.ids[0]));
        uint64_t guid = kly_entity_guid(ed->ecs, zent);
        EdResident *r = ed_zones_find(ed, guid);
        uint32_t tier = r ? r->tier : KLY_EDITOR_TIER_NONE;
        out[tier] += 64u * it.count; /* entity record and indexes (estimate) */
    }
    kly_query_free(ed->ecs, q);
    /* Component payloads. */
    KlyQuery *qt = kly_query_new(ed->ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(KlyTransform), KLY_ACCESS_READ },
                                                                     { kly_pair_wildcard(KLY_ID(InZone)), KLY_ACCESS_NONE } } });
    for (KlyIter it = kly_query_iter(ed->ecs, qt); kly_query_next(&it);) {
        KlyEntity zent = kly_entity_from_index(ed->ecs, kly_pair_target_index(it.ids[1]));
        EdResident *r = ed_zones_find(ed, kly_entity_guid(ed->ecs, zent));
        out[r ? r->tier : 0] += sizeof(KlyTransform) * it.count;
    }
    kly_query_free(ed->ecs, qt);
}

static void status_bar(KlyEditor *ed, float y, float w, float h) {
    igSetNextWindowPos(ed_v2(0, y), ImGuiCond_Always, ed_v2(0, 0));
    igSetNextWindowSize(ed_v2(w, h), ImGuiCond_Always);
    ImGuiWindowFlags f = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;
    igPushStyleVar_Vec2(ImGuiStyleVar_WindowPadding, ed_v2(8, 3));
    igPushStyleColor_U32(ImGuiCol_WindowBg, theme_u32(ed, ED_COL_PANEL));
    igBegin("##statusbar", NULL, f);
    igPopStyleColor(1);
    igPopStyleVar(1);
    char fq[KLY_ZONE_FQID_MAX];
    if (ed->zones.world) kly_zone_fqid_format(kly_world_key(ed->zones.world), ed->zones.anchor, fq, sizeof fq);
    else snprintf(fq, sizeof fq, "-");
    igPushStyleColor_U32(ImGuiCol_Text, theme_u32(ed, ED_COL_ACCENT));
    igText(KUI_ICON_CUBE " %s%s", fq, ed->zones.implicit ? " (empty)" : "");
    igPopStyleColor(1);
    ed_kui_anchor("status.zone");
    uint32_t full = 0, lod = 0;
    kly_vec_foreach(EdResident, r, &ed->zones.resident) {
        if (r->tier == KLY_EDITOR_TIER_FULL) full++;
        if (r->tier == KLY_EDITOR_TIER_LOD) lod++;
    }
    uint64_t mem[4];
    tier_memory(ed, mem);
    char ma[32], mf[32], ml[32];
    format_bytes(ma, sizeof ma, mem[KLY_EDITOR_TIER_ACTIVE]);
    format_bytes(mf, sizeof mf, mem[KLY_EDITOR_TIER_FULL]);
    format_bytes(ml, sizeof ml, mem[KLY_EDITOR_TIER_LOD]);
    igSameLine(0, 18);
    igText("Resident %u (1 active, %u full, %u LOD)", kly_editor_resident_count(ed), full, lod);
    ed_kui_anchor("status.resident");
    igSameLine(0, 18);
    igTextDisabled("Memory  active %s  full %s  LOD %s", ma, mf, ml);
    ed_kui_anchor("status.memory");
    igSameLine(0, 18);
    if (ed->zones.hlod_queue) igText(KUI_ICON_WARNING " HLOD bake queue %u", ed->zones.hlod_queue);
    else igTextDisabled("HLOD bake queue 0");
    ed_kui_anchor("status.hlod");
    igSameLine(0, 18);
    igTextDisabled("%.2f ms", ed->stats.build_ms + ed->stats.render_ms);
    igEnd();
}

static void build_default_layout(KlyEditor *ed, ImGuiID dock, float w, float h) {
    igDockBuilderRemoveNode(dock);
    igDockBuilderAddNode(dock, ImGuiDockNodeFlags_DockSpace);
    igDockBuilderSetNodeSize(dock, ed_v2(w, h));
    ImGuiID left, center, right, bottom, left_bottom;
    igDockBuilderSplitNode(dock, ImGuiDir_Left, 0.2f, &left, &center);
    igDockBuilderSplitNode(center, ImGuiDir_Right, 0.27f, &right, &center);
    igDockBuilderSplitNode(center, ImGuiDir_Down, 0.3f, &bottom, &center);
    igDockBuilderSplitNode(left, ImGuiDir_Down, 0.5f, &left_bottom, &left);
    igDockBuilderDockWindow("Viewport", center);
    igDockBuilderDockWindow("Graph", center);
    igDockBuilderDockWindow("Code", center);
    igDockBuilderDockWindow("Outliner", left);
    igDockBuilderDockWindow("Zone Settings", left_bottom);
    igDockBuilderDockWindow("Zone Map", left_bottom);
    igDockBuilderDockWindow("Inspector", right);
    igDockBuilderDockWindow("Character", right);
    igDockBuilderDockWindow("Console", bottom);
    igDockBuilderDockWindow("Problems", bottom);
    igDockBuilderDockWindow("Play", bottom);
    igDockBuilderDockWindow("Extensions", bottom);
    igDockBuilderDockWindow("Build", bottom);
    igDockBuilderDockWindow("Terrain", bottom);
    igDockBuilderDockWindow("Assets", bottom);
    igDockBuilderDockWindow("Dope Sheet", bottom);
    igDockBuilderDockWindow("Graph Editor", bottom);
    igDockBuilderDockWindow("Animation", bottom);
    igDockBuilderDockWindow("Shape Keys", bottom);
    igDockBuilderDockWindow("Timeline", bottom);
    igDockBuilderDockWindow("Anim Graphs", bottom);
    igDockBuilderDockWindow("Shader Graph", right);
    igDockBuilderDockWindow("Rig Setup", right);
    igDockBuilderDockWindow("Preferences", right);
    igDockBuilderDockWindow("History", right); /* docked: floating, it fits the list it first shows and clips longer ones */
    igDockBuilderDockWindow("Project Settings", right);
    igDockBuilderDockWindow("Build Game", right);
    igDockBuilderDockWindow("World Settings", right);
    igDockBuilderDockWindow("Foliage", right);
    igDockBuilderDockWindow("Tileset", right);
    igDockBuilderDockWindow("Environment", right);
    igDockBuilderDockWindow("Input Map", right);
    igDockBuilderDockWindow("Material", right);
    igDockBuilderDockWindow("UI Layout", right);
    igDockBuilderDockWindow("UI Preview", center);
    igDockBuilderDockWindow("Splines", right);
    igDockBuilderDockWindow("Cameras", bottom);
    kly_vec_foreach(EdPanel, p, &ed->panels) if (p->owner) igDockBuilderDockWindow(p->name, bottom);
    igDockBuilderFinish(dock);
    /* the tab shown first in each node (later panels would otherwise win) */
    static const char *front[] = { "Build" };
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(front); i++) {
        EdPanel *b = ed_find_panel(ed, front[i]);
        if (b) b->focus = 2;
    }
}

static void draw_panels(KlyEditor *ed) {
    bool clicked_focus = false; /* a right/middle click this frame named the panel */
    for (uint32_t i = 0; i < ed->panels.len; i++) {
        EdPanel *p = &ed->panels.data[i];
        if (!p->open) continue;
        char title[96];
        snprintf(title, sizeof title, "%s", p->name);
        if (p->no_padding) igPushStyleVar_Vec2(ImGuiStyleVar_WindowPadding, ed_v2(0, 0));
        if (p->focus && !ed->message[0]) { /* focusing would close the modal */
            igSetNextWindowFocus();
            p->focus--;
        }
        bool vis = igBegin(title, &p->open, ImGuiWindowFlags_NoCollapse);
        if (p->no_padding) igPopStyleVar(1);
        /* focused, or right/middle-clicked (ImGui focuses a window on a left
         * click only; a context menu's edit belongs to the panel too) */
        bool clicked_in = igIsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows) &&
                          (igIsMouseClicked_Bool(ImGuiMouseButton_Right, false) || igIsMouseClicked_Bool(ImGuiMouseButton_Middle, false));
        if (clicked_in || (!clicked_focus && igIsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)))
            snprintf(ed->focused_panel, sizeof ed->focused_panel, "%s", p->name);
        clicked_focus |= clicked_in;
        ImVec2 pos = igGetWindowPos(), sz = igGetWindowSize();
        char an[96];
        snprintf(an, sizeof an, "panel.%s", p->name);
        ed_kui_anchor_rect(an, pos.x, pos.y, sz.x, sz.y);
        if (vis && p->draw) p->draw(ed, p->user);
        igEnd();
        p = &ed->panels.data[i]; /* a panel may register others */
    }
}

static void shortcuts(KlyEditor *ed) {
    ImGuiIO *io = igGetIO_Nil();
    if (io->WantTextInput || ed->code_keys) return; /* a text field or the code editor has the keys */
    /* While the right button flies the viewport camera, W A S D E Q move
     * it: plain letter keys don't also switch the gizmo. */
    bool flying = igIsMouseDown_Nil(ImGuiMouseButton_Right);
    for (uint32_t i = 0; i < ed->commands.len; i++) {
        EdCommand *c = &ed->commands.data[i];
        if (!c->key) continue;
        if (flying && !c->mods && c->key >= ImGuiKey_A && c->key <= ImGuiKey_Z) continue;
        if (igIsKeyChordPressed_Nil((ImGuiKeyChord)(c->key | (int)c->mods))) {
            char name[64];
            snprintf(name, sizeof name, "%s", c->name);
            kly_editor_run_command(ed, name);
            break;
        }
    }
}

static void toast_and_message(KlyEditor *ed, float dt, float w, float h) {
    if (ed->toast_time > 0) {
        ed->toast_time -= dt;
        ImDrawList *dl = igGetForegroundDrawList_ViewportPtr(igGetMainViewport());
        ImVec2 ts = igCalcTextSize(ed->toast, NULL, false, -1);
        ImVec2 a = ed_v2(w - ts.x - 32, h - ts.y - 60), b = ed_v2(w - 12, h - 40);
        ImDrawList_AddRectFilled(dl, a, b, theme_u32(ed, ED_COL_PANEL_ALT), 6, 0);
        ImDrawList_AddRect(dl, a, b, theme_u32(ed, ED_COL_ACCENT), 6, 1.5f, 0);
        ImDrawList_AddText_Vec2(dl, ed_v2(a.x + 10, a.y + 6), theme_u32(ed, ED_COL_TEXT), ed->toast, NULL);
    }
}

static void project_shell(KlyEditor *ed, float dt, float w, float h) {
    menu_bar(ed);
    ImGuiViewport *vp = igGetMainViewport();
    float top = vp->WorkPos.y;
    float tb_h = igGetFrameHeight() + 10;
    float sb_h = igGetFrameHeight() + 4;
    toolbar(ed, top, w, tb_h);
    status_bar(ed, h - sb_h, w, sb_h);
    float dock_y = top + tb_h, dock_h = h - sb_h - dock_y;
    igSetNextWindowPos(ed_v2(0, dock_y), ImGuiCond_Always, ed_v2(0, 0));
    igSetNextWindowSize(ed_v2(w, dock_h), ImGuiCond_Always);
    igPushStyleVar_Vec2(ImGuiStyleVar_WindowPadding, ed_v2(0, 0));
    igPushStyleVar_Float(ImGuiStyleVar_WindowBorderSize, 0);
    igBegin("##dockhost", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking |
                                    ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoSavedSettings |
                                    ImGuiWindowFlags_NoNavFocus);
    igPopStyleVar(2);
    ImGuiID dock = igGetID_Str("KlyDock");
    if (!ed->layout_built) {
        if (!ed->layout_loaded || !igDockBuilderGetNode(dock)) build_default_layout(ed, dock, w, dock_h);
        ed->layout_built = true;
    }
    igDockSpace(dock, ed_v2(0, 0), 0, NULL);
    igEnd();
    draw_panels(ed);
    if (ed->message[0]) {
        if (!igIsPopupOpen_Str("Editor##message", 0)) igOpenPopup_Str("Editor##message", 0);
        if (igBeginPopupModal("Editor##message", NULL, ImGuiWindowFlags_AlwaysAutoResize)) {
            igTextUnformatted(ed->message, NULL);
            if (ed->vp.locked_zone && kui_button_primary("Make this zone active")) {
                KlyWorld *wz = ed->zones.world;
                KlyIVec3 anchor = kly_world_zone_anchor(wz, ed->vp.locked_zone);
                ed->message[0] = 0;
                KlyEntity sel = ed->vp.locked_click;
                ed->vp.locked_zone = 0;
                kly_editor_set_active_zone(ed, kly_world_key(wz), anchor);
                kly_editor_select(ed, sel);
                igCloseCurrentPopup();
            }
            if (kly_editor_play_state(ed) == KLY_PLAY_CRASHED && kui_button_primary(KUI_ICON_REDO " Restart")) {
                ed->message[0] = 0;
                igCloseCurrentPopup();
                kly_editor_play_start(ed);
            }
            igSameLine(0, -1);
            if (kui_button("Close")) {
                ed->message[0] = 0;
                ed->vp.locked_zone = 0;
                igCloseCurrentPopup();
            }
            igEndPopup();
        }
    }
    ed_portals_frame(ed); /* the Add Portal dialog */
    ed_new_source_draw(ed);
    ed_prefab_draw(ed);
    ed_prompt_draw(ed);
    ed_prefs_draw(ed);
    ed_palette_draw(ed);
    toast_and_message(ed, dt, w, h);
    if (!ed_prompt_open(ed)) shortcuts(ed);
}

bool kly_editor_frame(KlyEditor *ed, float dt, uint32_t width, uint32_t height) {
    uint64_t t0 = kly_time_ns(); // determinism: editor frame timing (presentation only)
    igSetCurrentContext(ed->imgui);
    ed_current = ed;
    ImGuiIO *io = igGetIO_Nil();
    io->DisplaySize = ed_v2((float)width, (float)height);
    io->DeltaTime = dt > 0 ? dt : 1.0f / 60.0f;
    ed->frame_dt = io->DeltaTime;
    ed->width = width;
    ed->height = height;
    bool close_asked = false;
    for (uint32_t i = 0; i < ed->queued.len; i++) {
        if (ed->queued.data[i].type == KLY_EVENT_WINDOW_FOCUS_GAINED) ed_files_poll_soon(ed); /* back from another app */
        if (ed_platform_feed(ed, &ed->queued.data[i])) close_asked = true;
    }
    if (close_asked && !ed_prompt_open(ed)) kly_editor_request_quit(ed); /* asks first when anything is unsaved */
    ed->tooltip[0] = 0;
    ed_code_frame_begin(ed);

    ed_ext_update(ed);
    ed_play_update(ed);          /* forwards this frame's input to the game while its viewport has the mouse */
    kly_vec_clear(&ed->queued); /* after the play session has seen them */
    ed_modules_update(ed);
    ed_gamebuild_update(ed);
    if (ed->project) ed_gen_update(ed);
    if (ed->project) ed_zones_update(ed);
    if (ed->project && !ed_prompt_open(ed)) ed_files_update(ed);
    if (ed->project) ed_asset_db_update(ed);
    if (ed->project) ed_prefab_update(ed);
    if (ed->project) ed_anim_update(ed, io->DeltaTime);
    ed_shader_update(ed);
    if (ed->project) ed_fx_update(ed, io->DeltaTime);

    if (ed->gpu) ed_gpu_frame_begin(ed->gpu);
    igNewFrame();
    ed_kui_begin_frame(ed);
    if (ed->screen == ED_SCREEN_WELCOME || !ed->project) {
        ed_welcome_draw(ed);
        ed_prompt_draw(ed);
        ed_prefs_draw(ed);
        toast_and_message(ed, io->DeltaTime, (float)width, (float)height);
    } else {
        project_shell(ed, io->DeltaTime, (float)width, (float)height);
    }
    ed_dist_draw(ed);
    ed_title_update(ed);
    igRender();
    ed->draw_data = igGetDrawData();
    if (!ed->gpu && ed->draw_data && ed->draw_data->Textures) {
        /* No renderer: acknowledge texture requests so ImGui doesn't wait. */
        for (int i = 0; i < ed->draw_data->Textures->Size; i++) {
            ImTextureData *t = ed->draw_data->Textures->Data[i];
            if (t->Status == ImTextureStatus_WantCreate || t->Status == ImTextureStatus_WantUpdates) {
                t->TexID = 0xffff;
                ImTextureData_SetStatus(t, ImTextureStatus_OK);
            } else if (t->Status == ImTextureStatus_WantDestroy) {
                t->TexID = 0;
                ImTextureData_SetStatus(t, ImTextureStatus_Destroyed);
            }
        }
    }
    ed->first_frame = false;
    ed->frame_index++;
    ed->stats.build_ms = (double)(kly_time_ns() - t0) / 1e6; // determinism: presentation timing
    ed->stats.resident_zones = kly_editor_resident_count(ed);
    ed->stats.scene_instances = ed->scene.boxes.len + ed->scene.meshes.len;
    ed_current = NULL;
    return !ed->quit;
}

void kly_editor_wait_resident(KlyEditor *ed) {
    if (ed && ed->gpu) ed_scene_gpu_wait_resident(ed_gpu_scene(ed->gpu));
}

bool kly_editor_render_offscreen(KlyEditor *ed, uint8_t *rgba_out) {
    if (!ed->gpu || !ed->draw_data) return false;
    igSetCurrentContext(ed->imgui);
    ed_gpu_textures(ed->gpu, ed->draw_data);
    return ed_gpu_render_offscreen(ed->gpu, ed->draw_data, ed->width, ed->height, rgba_out, &ed->stats);
}

bool kly_editor_present(KlyEditor *ed, KlySwapchain *sc) {
    if (!ed->gpu || !ed->draw_data) return false;
    igSetCurrentContext(ed->imgui);
    ed_gpu_textures(ed->gpu, ed->draw_data);
    return ed_gpu_present(ed->gpu, ed->draw_data, sc, &ed->stats);
}

KlyEditorFrameStats kly_editor_frame_stats(const KlyEditor *ed) { return ed->stats; }

bool kly_editor_wants_text_input(const KlyEditor *ed) {
    if (ed->code_keys) return true;
    ImGuiContext *prev = igGetCurrentContext();
    igSetCurrentContext(ed->imgui);
    bool want = igGetIO_Nil()->WantTextInput;
    igSetCurrentContext(prev);
    return want;
}
