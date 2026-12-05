/* Klytotech editor — projects: recent list, templates, open / new / save,
 * and the per-project dock layout.
 *
 * Recent projects live in <config_dir>/editor.kdl. The layout is stored in
 * <project>/.klyto/editor_layout.kdl: ImGui's ini text and which panels are
 * open, so every project reopens the way it was left. */
#include "kly/anim.h"
#include "kly/camera.h"
#include "kly/timeline.h"
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/character.h"
#include "ed_types.h"
#include "kly/ecs.h"
#include "kly/editor_undo.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/physics.h"
#include "kly/runtime.h"
#include "kly/save.h"
#include "kly/world.h"

#include <stdio.h>

/* ---- editor and template component types ---- */

KLY_COMPONENT_IMPL(KlyPlayerStart, KLY_PLAYER_START_FIELDS)
KLY_COMPONENT_IMPL(KlyCameraRig, KLY_CAMERA_RIG_FIELDS)
KLY_COMPONENT_IMPL(KlyEditorProxy, KLY_EDITOR_PROXY_FIELDS)

void ed_register_types(KlyEcs *ecs) {
    static const KlyEnumConst modes[] = { { "FirstPerson", KLY_CAMERA_FIRST_PERSON },
                                          { "ThirdPerson", KLY_CAMERA_THIRD_PERSON },
                                          { "Orbit", KLY_CAMERA_ORBIT } };
    KlyTypeDesc mode = { .name = "KlyCameraMode", .kind = KLY_KIND_ENUM, .size = sizeof(KlyCameraMode),
                         .align = _Alignof(KlyCameraMode), .constants = modes, .constant_count = 3,
                         .underlying = KLY_TYPE_I32 };
    if (!kly_types_find(kly_ecs_types(ecs), "KlyCameraMode")) kly_types_register(kly_ecs_types(ecs), &mode);
    /* Every runtime component (the runtime's own list), so zone files the
     * game reads open in the editor with every component (a runtime ECS
     * already has them). */
    kly_runtime_register_components(ecs);
    kly_register(ecs, KlyPlayerStart);
    kly_register(ecs, KlyCameraRig);
    kly_register(ecs, KlyEditorProxy);
}

/* ---- recent projects ---- */

static void recents_path(KlyEditor *ed, KlyStrBuf *out) { kly_path_join(out, ed->config_dir, "editor.kdl"); }

void ed_recents_free(KlyEditor *ed) {
    kly_vec_foreach(EdRecentEntry, r, &ed->recents) {
        kly_free(r->name);
        kly_free(r->path);
    }
    kly_vec_free(&ed->recents);
}

void ed_recents_load(KlyEditor *ed) {
    ed_recents_free(ed);
    KlyStrBuf p = { 0 };
    recents_path(ed, &p);
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    if (kly_fs_exists(kly_sb_cstr(&p)) && kly_kdl_parse_file(&doc, kly_sb_cstr(&p))) {
        kly_kdl_foreach_child(&doc.root, n) {
            if (strcmp(n->name, "recent") == 0) {
                const char *path = kly_kdl_as_str(kly_kdl_get_prop(n, "path"), NULL);
                if (!path) continue;
                EdRecentEntry r = { kly_strdup(kly_kdl_as_str(kly_kdl_get_arg(n, 0), "")), kly_strdup(path),
                                    kly_kdl_as_uint(kly_kdl_get_prop(n, "opened"), 0) };
                kly_vec_push(&ed->recents, r);
                ed->recent_stamp = KLY_MAX(ed->recent_stamp, r.opened);
            } else if (strcmp(n->name, "theme") == 0) {
                ed->light = strcmp(kly_kdl_as_str(kly_kdl_get_arg(n, 0), "dark"), "light") == 0;
            } else if (strcmp(n->name, "code-editor") == 0) {
                /* "built-in", or "external" with the command to run */
                bool ext = strcmp(kly_kdl_as_str(kly_kdl_get_arg(n, 0), "built-in"), "external") == 0;
                snprintf(ed->code_external, sizeof ed->code_external, "%s",
                         ext ? kly_kdl_as_str(kly_kdl_get_prop(n, "command"), "") : "");
            }
        }
    }
    kly_kdl_free(&doc);
    kly_sb_free(&p);
    /* most recent first */
    for (uint32_t i = 1; i < ed->recents.len; i++)
        for (uint32_t k = i; k > 0 && ed->recents.data[k].opened > ed->recents.data[k - 1].opened; k--) {
            EdRecentEntry t = ed->recents.data[k];
            ed->recents.data[k] = ed->recents.data[k - 1];
            ed->recents.data[k - 1] = t;
        }
}

void ed_recents_save(KlyEditor *ed) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    kly_vec_foreach(EdRecentEntry, r, &ed->recents) {
        KlyKdlNode *n = kly_kdl_add(&doc, &doc.root, "recent");
        kly_kdl_arg(&doc, n, kly_kdl_str(&doc, r->name));
        kly_kdl_prop(&doc, n, "path", kly_kdl_str(&doc, r->path));
        kly_kdl_prop(&doc, n, "opened", kly_kdl_uint(r->opened));
    }
    KlyKdlNode *t = kly_kdl_add(&doc, &doc.root, "theme");
    kly_kdl_arg(&doc, t, kly_kdl_str(&doc, ed->light ? "light" : "dark"));
    KlyKdlNode *ce = kly_kdl_add(&doc, &doc.root, "code-editor");
    kly_kdl_arg(&doc, ce, kly_kdl_str(&doc, ed->code_external[0] ? "external" : "built-in"));
    if (ed->code_external[0]) kly_kdl_prop(&doc, ce, "command", kly_kdl_str(&doc, ed->code_external));
    KlyStrBuf p = { 0 };
    recents_path(ed, &p);
    kly_kdl_write_file(&doc, kly_sb_cstr(&p));
    kly_sb_free(&p);
    kly_kdl_free(&doc);
}

void ed_recents_touch(KlyEditor *ed, const char *name, const char *path) {
    for (uint32_t i = 0; i < ed->recents.len; i++) {
        if (strcmp(ed->recents.data[i].path, path) == 0) {
            kly_free(ed->recents.data[i].name);
            kly_free(ed->recents.data[i].path);
            kly_vec_remove_at(&ed->recents, i);
            break;
        }
    }
    EdRecentEntry r = { kly_strdup(name), kly_strdup(path), ++ed->recent_stamp };
    kly_vec_insert_at(&ed->recents, 0, r);
    while (ed->recents.len > 12) {
        EdRecentEntry *last = &kly_vec_last(&ed->recents);
        kly_free(last->name);
        kly_free(last->path);
        ed->recents.len--;
    }
    ed_recents_save(ed);
}

uint32_t kly_editor_recent_count(const KlyEditor *ed) { return ed->recents.len; }
KlyEditorRecent kly_editor_recent(const KlyEditor *ed, uint32_t i) {
    KlyEditorRecent r = { 0 };
    if (i < ed->recents.len) r = (KlyEditorRecent){ ed->recents.data[i].name, ed->recents.data[i].path, ed->recents.data[i].opened };
    return r;
}

/* ---- layout ---- */

static void layout_load(KlyEditor *ed) {
    ed->layout_loaded = false;
    ed->layout_built = false;
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    if (kly_fs_exists(ed->layout_path) && kly_kdl_parse_file(&doc, ed->layout_path)) {
        kly_kdl_foreach_child(&doc.root, n) {
            if (strcmp(n->name, "imgui") == 0) {
                const char *ini = kly_kdl_as_str(kly_kdl_get_arg(n, 0), NULL);
                if (ini) {
                    igLoadIniSettingsFromMemory(ini, strlen(ini));
                    ed->layout_loaded = true;
                }
            } else if (strcmp(n->name, "panel") == 0) {
                EdPanel *p = ed_find_panel(ed, kly_kdl_as_str(kly_kdl_get_arg(n, 0), ""));
                if (p) p->open = kly_kdl_as_bool(kly_kdl_get_prop(n, "open"), true);
            }
        }
    }
    kly_kdl_free(&doc);
}

void ed_layout_save(KlyEditor *ed) {
    if (!ed->project || !ed->layout_path[0] || !ed->layout_built) return;
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    kly_vec_foreach(EdPanel, p, &ed->panels) {
        KlyKdlNode *n = kly_kdl_add(&doc, &doc.root, "panel");
        kly_kdl_arg(&doc, n, kly_kdl_str(&doc, p->name));
        kly_kdl_prop(&doc, n, "open", kly_kdl_bool(p->open));
    }
    size_t sz = 0;
    const char *ini = igSaveIniSettingsToMemory(&sz);
    kly_kdl_arg(&doc, kly_kdl_add(&doc, &doc.root, "imgui"), kly_kdl_str(&doc, ini ? ini : ""));
    KlyStr dir = kly_path_dirname(kly_str(ed->layout_path));
    char d[600];
    snprintf(d, sizeof d, "%.*s", KLY_STR_ARG(dir));
    kly_fs_mkdirs(d);
    kly_kdl_write_file(&doc, ed->layout_path);
    kly_kdl_free(&doc);
}

/* ---- templates ---- */

static KlyEntity spawn(KlyEditor *ed, KlyEntity zone_ent, const char *name, KlyVec3 pos, KlyVec3 scale) {
    KlyEcs *ecs = ed->ecs;
    KlyEntity e = kly_entity_new(ecs);
    kly_entity_set_guid(ecs, e, kly_guid_random()); // determinism: authoring GUID
    kly_entity_set_name(ecs, e, name);
    KlyTransform *t = kly_ensure(ecs, e, KlyTransform);
    t->pos = pos;
    t->scale = scale;
    kly_add_id(ecs, e, kly_pair(KLY_ID(InZone), zone_ent));
    return e;
}

static void apply_template(KlyEditor *ed, KlyEditorTemplate tpl) {
    KlyWorld *w = kly_project_world(ed->project, "Main");
    KlyZoneKey z = kly_project_start_zone(ed->project);
    KlyEntity ze = kly_world_zone_entity(w, z);
    KlyEcs *ecs = ed->ecs;
    if (tpl == KLY_EDITOR_TEMPLATE_EMPTY) return;
    KlyEntity floor = spawn(ed, ze, "Floor", kly_v3(64, 0.25f, 64), kly_v3(24, 0.5f, 24));
    KlyCollider *col = kly_ensure(ecs, floor, KlyCollider);
    col->type = 0;
    col->half_extents = kly_v3(0.5f, 0.5f, 0.5f);
    KlyEntity player = spawn(ed, ze, "Player", kly_v3(64, 1.4f, 64), kly_v3(0.8f, 1.8f, 0.8f));
    KlyPlayerStart *ps = kly_ensure(ecs, player, KlyPlayerStart);
    ps->move_speed = tpl == KLY_EDITOR_TEMPLATE_FIRST_PERSON ? 5.0f : 4.0f;
    ps->jump_height = 1.2f;
    ps->tint = kly_v4(0.95f, 0.55f, 0.2f, 1);
    KlyRigidBody *rb = kly_ensure(ecs, player, KlyRigidBody);
    rb->motion = 2;
    rb->mass = 80;
    rb->friction = 0.5f;
    rb->gravity_factor = 1;
    KlyEntity cam = spawn(ed, ze, "Camera", tpl == KLY_EDITOR_TEMPLATE_FIRST_PERSON ? kly_v3(0, 0.35f, 0) : kly_v3(0, 0.8f, 3.5f),
                          kly_v3(0.3f, 0.3f, 0.3f));
    kly_add_id(ecs, cam, kly_pair(KLY_ID(ChildOf), player));
    KlyCameraRig *rig = kly_ensure(ecs, cam, KlyCameraRig);
    rig->mode = tpl == KLY_EDITOR_TEMPLATE_FIRST_PERSON ? KLY_CAMERA_FIRST_PERSON : KLY_CAMERA_THIRD_PERSON;
    rig->fov = tpl == KLY_EDITOR_TEMPLATE_FIRST_PERSON ? 75.0f : 60.0f;
    rig->distance = tpl == KLY_EDITOR_TEMPLATE_FIRST_PERSON ? 0.0f : 3.5f;
    rig->target = player;
    kly_get_mut(ecs, player, KlyPlayerStart)->camera = cam; /* re-fetched: adds moved the entity */
    for (int i = 0; i < 3; i++) {
        char nm[32];
        snprintf(nm, sizeof nm, "Crate %d", i + 1);
        spawn(ed, ze, nm, kly_v3(58.0f + 4.0f * (float)i, 0.5f + 0.5f, 70.0f), kly_v3(1, 1, 1));
    }
    /* A sample component script (scripts/, kly/script.h): Add Component
     * lists it under Scripts once the editor has built it. */
    static const char *spinner =
        "/* A component script: add it to an entity (Add Component > Scripts) and\n"
        " * press Play. Edit and save: it rebuilds and reloads, keeping its values.\n"
        " * Callbacks and the API: docs/scripting.md, kly/script.h. */\n"
        "#include \"kly/script.h\"\n\n"
        "#define SPINNER_FIELDS(F)                                \\\n"
        "    F(float, degrees_per_second, KLY_NONE)               \\\n"
        "    F(float, bob_height, KLY_NONE)                       \\\n"
        "    F(float, base_y, KLY_HIDDEN)\n"
        "KLY_SCRIPT(Spinner, SPINNER_FIELDS, on_start, on_update)\n"
        "KLY_DEFAULTS(Spinner, .degrees_per_second = 90.0f, .bob_height = 0.25f)\n\n"
        "static void Spinner_on_start(KlyScript *s, Spinner *self) {\n"
        "    self->base_y = kly_transform(s)->pos.y;\n"
        "    kly_print(s, \"spinning at %.0f degrees per second\", self->degrees_per_second);\n"
        "}\n\n"
        "static void Spinner_on_update(KlyScript *s, Spinner *self, float dt) {\n"
        "    KlyTransform *t = kly_transform(s);\n"
        "    float turn = self->degrees_per_second * dt * 0.0174533f;\n"
        "    t->rot = kly_quat_norm(kly_quat_mul(kly_quat_axis_angle(kly_v3(0, 1, 0), turn), t->rot));\n"
        "    t->pos.y = self->base_y + self->bob_height * sinf((float)s->time * 2.0f);\n"
        "}\n";
    KlyStrBuf p = { 0 };
    kly_path_join(&p, ed->root, "scripts");
    kly_fs_mkdirs(kly_sb_cstr(&p));
    kly_sb_append_c(&p, "/Spinner.c");
    kly_fs_write(kly_sb_cstr(&p), spinner, strlen(spinner));
    kly_sb_free(&p);
}

/* ---- open / new / save / close ---- */

static void begin_project(KlyEditor *ed, const char *root) {
    snprintf(ed->root, sizeof ed->root, "%s", root);
    snprintf(ed->layout_path, sizeof ed->layout_path, "%s/.klyto/editor_layout.kdl", root);
    ed->undo = kly_undo_create(ed->ecs);
    ed->screen = ED_SCREEN_PROJECT;
    ed->selected = 0;
    ed_viewport_init(ed);
    ed_zones_init(ed);
    ed->build = ed_build_create(ed);
    ed->terrain = ed_terrain_create(ed);
    ed->assets = ed_asset_db_open(ed);
    ed->anim = ed_anim_create(ed);
    layout_load(ed);
    ed_recents_touch(ed, kly_project_name(ed->project), root);
    ed->modules = ed_modules_create(ed); /* built in the background; zones keep their data meanwhile */
    ed_input_open(ed); /* before the ledger: input.kdl is one of the editor's files */
    ed_files_open(ed); /* the baseline zones are loaded against (ed_files.c) */
    KlyZoneKey start = kly_project_start_zone(ed->project);
    KlyWorld *w = NULL;
    if (start && kly_project_zone_resolve(ed->project, start, &w) && w) {
        kly_editor_set_active_zone(ed, kly_world_key(w), kly_world_zone_anchor(w, start));
    } else if (kly_project_world_count(ed->project)) {
        KlyWorld *w0 = kly_project_world_at(ed->project, 0);
        kly_editor_set_active_zone(ed, kly_world_key(w0), kly_iv3(0, 0, 0));
    }
}

static KlyEcs *new_ecs(void) {
    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ .editor = true });
    ed_register_types(ecs);
    return ecs;
}

bool kly_editor_new_project(KlyEditor *ed, const char *name, const char *location, KlyEditorTemplate tpl) {
    if (!name || !name[0] || !location || !location[0]) {
        snprintf(ed->welcome_error, sizeof ed->welcome_error, "Name and location are required");
        return false;
    }
    for (const char *c = name; *c; c++) {
        if (*c == '/' || *c == '\\' || *c == ':') {
            snprintf(ed->welcome_error, sizeof ed->welcome_error, "The name can't contain '%c'", *c);
            return false;
        }
    }
    KlyStrBuf root = { 0 };
    kly_path_join(&root, location, name);
    KlyStrBuf kproj = { 0 };
    kly_path_join(&kproj, kly_sb_cstr(&root), "project.kproj");
    if (kly_fs_exists(kly_sb_cstr(&kproj))) {
        snprintf(ed->welcome_error, sizeof ed->welcome_error, "A project already exists at %s", kly_sb_cstr(&root));
        kly_sb_free(&root);
        kly_sb_free(&kproj);
        return false;
    }
    kly_sb_free(&kproj);
    kly_editor_close_project(ed);
    kly_fs_mkdirs(kly_sb_cstr(&root));
    ed->ecs = new_ecs();
    ed->project = kly_project_scaffold(name, kly_sb_cstr(&root), ed->ecs);
    if (!ed->project) {
        snprintf(ed->welcome_error, sizeof ed->welcome_error, "Could not create the project at %s", kly_sb_cstr(&root));
        kly_ecs_destroy(ed->ecs);
        ed->ecs = NULL;
        kly_sb_free(&root);
        return false;
    }
    snprintf(ed->root, sizeof ed->root, "%s", kly_sb_cstr(&root));
    /* only folders something reads (effects live under assets/, agents in code) */
    static const char *dirs[] = { "assets", "tilesets", "ui", "shaders", ".klyto" };
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(dirs); i++) {
        KlyStrBuf d = { 0 };
        kly_path_join(&d, kly_sb_cstr(&root), dirs[i]);
        kly_fs_mkdirs(kly_sb_cstr(&d));
        kly_sb_free(&d);
    }
    apply_template(ed, tpl);
    /* The editor's local state stays out of version control; the input
     * map starts as the walkthrough's (move, jump, look). */
    static const char gitignore[] = "# editor state and per-user settings\n.klyto/\nsettings.user\n";
    KlyStrBuf gi = { 0 };
    kly_path_join(&gi, kly_sb_cstr(&root), ".gitignore");
    if (!kly_fs_exists(kly_sb_cstr(&gi))) kly_fs_write(kly_sb_cstr(&gi), gitignore, strlen(gitignore));
    kly_sb_clear(&gi);
    kly_path_join(&gi, kly_sb_cstr(&root), "input.kdl");
    if (!kly_fs_exists(kly_sb_cstr(&gi))) kly_fs_write(kly_sb_cstr(&gi), ed_input_default_text(), strlen(ed_input_default_text()));
    kly_sb_free(&gi);
    /* Template content goes straight into the start zone's file. */
    KlyWorld *w = kly_project_world(ed->project, "Main");
    KlyZoneKey z = kly_project_start_zone(ed->project);
    KlyStrBuf text = { 0 }, path = { 0 };
    if (tpl != KLY_EDITOR_TEMPLATE_EMPTY && kly_zone_write(w, z, &text)) {
        kly_project_zone_path(w, kly_world_zone_anchor(w, z), kly_sb_cstr(&root), &path);
        KlyStr dir = kly_path_dirname(kly_sb_str(&path));
        char dbuf[600];
        snprintf(dbuf, sizeof dbuf, "%.*s", KLY_STR_ARG(dir));
        kly_fs_mkdirs(dbuf);
        kly_fs_write(kly_sb_cstr(&path), text.data, text.len);
    }
    kly_zone_despawn(w, z);
    kly_project_save(ed->project, kly_sb_cstr(&root));
    kly_sb_free(&text);
    kly_sb_free(&path);
    ed->welcome_error[0] = 0;
    begin_project(ed, kly_sb_cstr(&root));
    ed_toast(ed, "Created project %s (%s)", name, kly_editor_template_name(tpl));
    kly_sb_free(&root);
    return true;
}

bool kly_editor_open_project(KlyEditor *ed, const char *root) {
    KlyStrBuf err = { 0 };
    KlyEcs *ecs = new_ecs();
    KlyProject *p = kly_project_load(root, ecs, &err);
    if (!p) {
        snprintf(ed->welcome_error, sizeof ed->welcome_error, "Could not open %s: %s", root, kly_sb_cstr(&err));
        kly_sb_free(&err);
        kly_ecs_destroy(ecs);
        return false;
    }
    kly_sb_free(&err);
    kly_editor_close_project(ed);
    ed->ecs = ecs;
    ed->project = p;
    ed->welcome_error[0] = 0;
    begin_project(ed, root);
    return true;
}

/* kly_editor_save is in ed_prompt.c (only what changed is written). */

void ed_project_reload(KlyEditor *ed) {
    if (!ed->project) return;
    char root[512], world[64] = "";
    snprintf(root, sizeof root, "%s", ed->root);
    KlyIVec3 anchor = ed->zones.anchor;
    if (ed->zones.world) snprintf(world, sizeof world, "%s", kly_world_key(ed->zones.world));
    EdCamera cam = ed->vp.cam;
    uint64_t sel = ed->selected && ed->ecs && kly_entity_alive(ed->ecs, ed->selected) ? kly_entity_guid(ed->ecs, ed->selected) : 0;
    KlyStrBuf err = { 0 };
    KlyEcs *ecs = new_ecs();
    KlyProject *p = kly_project_load(root, ecs, &err);
    if (!p) { /* broken on disk: keep what the editor has */
        ed_toast(ed, "Could not reload: %s", kly_sb_cstr(&err));
        kly_sb_free(&err);
        kly_ecs_destroy(ecs);
        if (ed->files) ed_files_adopt_all(ed);
        return;
    }
    kly_sb_free(&err);
    ed->code_keep_tabs = true;
    kly_editor_close_project(ed);
    ed->code_keep_tabs = false;
    ed->ecs = ecs;
    ed->project = p;
    begin_project(ed, root);
    if (world[0] && kly_project_world(ed->project, world)) kly_editor_set_active_zone(ed, world, anchor);
    ed->vp.cam = cam;
    if (sel) {
        KlyEntity e = kly_entity_by_guid(ed->ecs, sel);
        if (e) ed->selected = e;
    }
}

void kly_editor_close_project(KlyEditor *ed) {
    if (!ed->project) return;
    ed_layout_save(ed);
    if (!ed->code_keep_tabs) ed_code_close_all(ed); /* a reload keeps them (their files are still there) */
    ed_files_close(ed);
    ed_gamebuild_free(ed); /* stops a game build in flight */
    ed_modules_destroy(ed->modules); /* joins a build in flight */
    ed->modules = NULL;
    ed_build_destroy(ed->build);
    ed->build = NULL;
    ed_zones_fini(ed);
    kly_undo_destroy(ed->undo);
    ed->undo = NULL;
    ed_anim_destroy(ed->anim); /* after the undo history (its commands point at it) */
    ed->anim = NULL;
    ed_terrain_destroy(ed->terrain);
    ed->terrain = NULL;
    ed_char_free(ed);
    ed_portals_free(ed);
    ed_fields_free(ed);
    ed_fx_free(ed);
    ed_tileset_free(ed);
    ed_settings_free(ed); /* after the undo history (deleted worlds' commands) */
    ed_input_close(ed);
    ed_material_close(ed);
    ed_ui_close(ed);
    ed_gpu_set_assets(ed->gpu, NULL, 0); /* the renderer's zones go before the database */
    ed_asset_db_close(ed->assets);
    ed->assets = NULL;
    ed_assets_free(ed); /* picker lists */
    ed->asset_scan_frame = 0;
    kly_project_destroy(ed->project);
    ed->project = NULL;
    kly_ecs_destroy(ed->ecs);
    ed->ecs = NULL;
    ed->root[0] = 0;
    ed->layout_path[0] = 0;
    ed->selected = 0;
    ed->screen = ED_SCREEN_WELCOME;
}

bool kly_editor_has_project(const KlyEditor *ed) { return ed->project != NULL; }
const char *kly_editor_project_root(const KlyEditor *ed) { return ed->project ? ed->root : NULL; }
KlyProject *kly_editor_project(const KlyEditor *ed) { return ed->project; }
KlyEcs *kly_editor_ecs(const KlyEditor *ed) { return ed->ecs; }
KlyUndoStack *kly_editor_undo_stack(const KlyEditor *ed) { return ed->undo; }

/* ---- PNG ---- */

#include <stb_image_write.h>

typedef struct PngBuf {
    KlyVec(uint8_t) bytes;
} PngBuf;
static void png_write(void *ctx, void *data, int size) {
    PngBuf *b = ctx;
    for (int i = 0; i < size; i++) kly_vec_push(&b->bytes, ((uint8_t *)data)[i]);
}

bool kly_editor_write_png(const char *path, const uint8_t *rgba, uint32_t width, uint32_t height) {
    PngBuf b = { 0 };
    bool ok = stbi_write_png_to_func(png_write, &b, (int)width, (int)height, 4, rgba, (int)width * 4) != 0;
    ok = ok && kly_fs_write(path, b.bytes.data, b.bytes.len);
    kly_vec_free(&b.bytes);
    return ok;
}
