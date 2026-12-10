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
#include "kly/module.h"
#include "kly/physics.h"
#include "kly/runtime.h"
#include "kly/save.h"
#include "kly/world.h"

#include <stdio.h>

/* ---- editor and template component types ---- */

KLY_COMPONENT_IMPL(KlyEditorProxy, KLY_EDITOR_PROXY_FIELDS)

void ed_register_types(KlyEcs *ecs) {
    /* Every runtime component (the runtime's own list, the player start
     * and camera rig included), so zone files the game reads open in the
     * editor with every component (a runtime ECS already has them). */
    kly_runtime_register_components(ecs);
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
                ed->theme_saved_light = strcmp(kly_kdl_as_str(kly_kdl_get_arg(n, 0), "dark"), "light") == 0;
                if (!ed->theme_forced) ed->light = ed->theme_saved_light;
            } else if (strcmp(n->name, "extensions-disabled") == 0) {
                kly_fs_list_free(&ed->ext_disabled);
                for (uint32_t a = 0; a < n->arg_count; a++)
                    kly_vec_push(&ed->ext_disabled, kly_strdup(kly_kdl_as_str(kly_kdl_get_arg(n, a), "")));
            } else if (strcmp(n->name, "console-lines") == 0) {
                ed->console_history = (uint32_t)kly_kdl_as_uint(kly_kdl_get_arg(n, 0), 0);
            } else if (strcmp(n->name, "theme-file") == 0) {
                snprintf(ed->theme_saved_file, sizeof ed->theme_saved_file, "%s", kly_kdl_as_str(kly_kdl_get_arg(n, 0), ""));
            } else if (strcmp(n->name, "blender") == 0) {
                snprintf(ed->blender, sizeof ed->blender, "%s", kly_kdl_as_str(kly_kdl_get_arg(n, 0), ""));
            } else if (strcmp(n->name, "code-editor") == 0) {
                /* "built-in", or "external" with the command to run */
                bool ext = strcmp(kly_kdl_as_str(kly_kdl_get_arg(n, 0), "built-in"), "external") == 0;
                snprintf(ed->code_external, sizeof ed->code_external, "%s",
                         ext ? kly_kdl_as_str(kly_kdl_get_prop(n, "command"), "") : "");
                ed->code_wrap = kly_kdl_as_bool(kly_kdl_get_prop(n, "wrap"), false);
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
    kly_kdl_arg(&doc, t, kly_kdl_str(&doc, ed->theme_saved_light ? "light" : "dark"));
    if (ed->ext_disabled.len) {
        KlyKdlNode *xd = kly_kdl_add(&doc, &doc.root, "extensions-disabled");
        kly_vec_foreach(char *, nm, &ed->ext_disabled) kly_kdl_arg(&doc, xd, kly_kdl_str(&doc, *nm));
    }
    if (ed->console_history && ed->console_history != ED_LOG_LINES_DEFAULT)
        kly_kdl_arg(&doc, kly_kdl_add(&doc, &doc.root, "console-lines"), kly_kdl_uint(ed->console_history));
    if (ed->theme_saved_file[0])
        kly_kdl_arg(&doc, kly_kdl_add(&doc, &doc.root, "theme-file"), kly_kdl_str(&doc, ed->theme_saved_file));
    KlyKdlNode *ce = kly_kdl_add(&doc, &doc.root, "code-editor");
    kly_kdl_arg(&doc, ce, kly_kdl_str(&doc, ed->code_external[0] ? "external" : "built-in"));
    if (ed->code_external[0]) kly_kdl_prop(&doc, ce, "command", kly_kdl_str(&doc, ed->code_external));
    if (ed->code_wrap) kly_kdl_prop(&doc, ce, "wrap", kly_kdl_bool(true));
    if (ed->blender[0]) kly_kdl_arg(&doc, kly_kdl_add(&doc, &doc.root, "blender"), kly_kdl_str(&doc, ed->blender));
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

/* ---- Blender's location (Tools > Blender Location) ---- */

void kly_editor_set_blender(KlyEditor *ed, const char *path) {
    snprintf(ed->blender, sizeof ed->blender, "%s", path ? path : "");
    ed_asset_set_blender(ed->assets, ed->blender);
    ed_recents_save(ed);
}

const char *kly_editor_blender(const KlyEditor *ed) { return ed->blender; }

void ed_prefs_draw(KlyEditor *ed) {
    static char path[512], found[512];
    static bool detected;
    const char *id = "Blender Location##prefs";
    if (!ed->blender_prefs) return;
    if (!igIsPopupOpen_Str(id, 0)) {
        igOpenPopup_Str(id, 0);
        snprintf(path, sizeof path, "%s", ed->blender);
        detected = kly_module_find_blender(found, sizeof found);
    }
    ImGuiViewport *vp = igGetMainViewport();
    igSetNextWindowPos(ed_v2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f), ImGuiCond_Always, ed_v2(0.5f, 0.5f));
    if (!igBeginPopupModal(id, NULL, ImGuiWindowFlags_AlwaysAutoResize)) return;
    ed_kui_anchor("prefs.blender");
    kui_text_dim(".blend files in assets/ are exported through Blender. Leave the path empty to find it.");
    igSetNextItemWidth(520);
    igInputTextWithHint("##blender", detected ? found : "not found: type its path", path, sizeof path, 0, NULL, NULL);
    ed_kui_anchor("prefs.blender.path");
    kui_same_line();
    if (kui_button("Detect")) {
        detected = kly_module_find_blender(found, sizeof found);
        if (detected) snprintf(path, sizeof path, "%s", found);
        else ed_toast(ed, "Blender not found: install it or type its path");
    }
    ed_kui_anchor("prefs.blender.detect");
    bool ok = !path[0] || kly_fs_exists(path);
    if (!ok) kui_text_dim("No file there");
    else if (!path[0]) kui_text_dim(detected ? "Using %s" : "Blender not found", found);
    igBeginDisabled(!ok);
    if (kui_button_primary("Save")) {
        kly_editor_set_blender(ed, path);
        ed->blender_prefs = false;
        igCloseCurrentPopup();
    }
    igEndDisabled();
    ed_kui_anchor("prefs.blender.ok");
    kui_same_line();
    if (kui_button("Cancel")) {
        ed->blender_prefs = false;
        igCloseCurrentPopup();
    }
    ed_kui_anchor("prefs.blender.cancel");
    igEndPopup();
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

/* The templates' shapes: boxes as glTF models (positions, normals, one
 * coloured material; the buffer inline as a data: URI) under
 * assets/shapes/, each with a .kmeta of a fixed GUID the template's
 * entities name. */
#define ED_SHAPE_BOX_GUID 0x6b6c7974706c0001ull    /* assets/shapes/box.gltf: 1 m cube, centred */
#define ED_SHAPE_CRATE_GUID 0x6b6c7974706c0002ull  /* assets/shapes/crate.gltf: 1 m cube, centred */
#define ED_SHAPE_PLAYER_GUID 0x6b6c7974706c0003ull /* assets/shapes/player.gltf: 0.8 x 1.8 x 0.8, feet at 0 */

static void base64(const uint8_t *in, size_t n, KlyStrBuf *out) {
    static const char tab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < n ? (uint32_t)in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
        char q[4] = { tab[v >> 18 & 63], tab[v >> 12 & 63], i + 1 < n ? tab[v >> 6 & 63] : '=', i + 2 < n ? tab[v & 63] : '=' };
        kly_sb_append(out, (KlyStr){ q, 4 });
    }
}

static void write_box_model(KlyEditor *ed, const char *name, KlyVec3 lo, KlyVec3 hi, KlyVec4 color, uint64_t guid) {
    static const float faces[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
    float pos[24][3], nrm[24][3];
    uint16_t idx[36];
    for (int f = 0; f < 6; f++) {
        int a = faces[f][0] != 0 ? 0 : faces[f][1] != 0 ? 1 : 2; /* the face's axis */
        int u = (a + 1) % 3, v = (a + 2) % 3;
        float side = faces[f][a];
        /* corners counter-clockwise seen from outside */
        static const float cu[4] = { 0, 1, 1, 0 }, cv[4] = { 0, 0, 1, 1 };
        for (int k = 0; k < 4; k++) {
            float c[3];
            const float *lo3 = &lo.x, *hi3 = &hi.x;
            c[a] = side > 0 ? hi3[a] : lo3[a];
            float tu = cu[k], tv = side > 0 ? cv[k] : 1.0f - cv[k];
            c[u] = lo3[u] + (hi3[u] - lo3[u]) * tu;
            c[v] = lo3[v] + (hi3[v] - lo3[v]) * tv;
            memcpy(pos[f * 4 + k], c, sizeof c);
            memcpy(nrm[f * 4 + k], faces[f], sizeof faces[f]);
        }
        static const uint16_t quad[6] = { 0, 1, 2, 0, 2, 3 };
        for (int k = 0; k < 6; k++) idx[f * 6 + k] = (uint16_t)(f * 4 + quad[k]);
    }
    uint8_t buf[sizeof pos + sizeof nrm + sizeof idx];
    memcpy(buf, pos, sizeof pos);
    memcpy(buf + sizeof pos, nrm, sizeof nrm);
    memcpy(buf + sizeof pos + sizeof nrm, idx, sizeof idx);
    KlyStrBuf b64 = { 0 }, json = { 0 }, path = { 0 };
    base64(buf, sizeof buf, &b64);
    kly_sb_appendf(&json,
                   "{\n  \"asset\": {\"version\": \"2.0\", \"generator\": \"klytotech new project\"},\n"
                   "  \"scene\": 0, \"scenes\": [{\"nodes\": [0]}], \"nodes\": [{\"name\": \"%s\", \"mesh\": 0}],\n"
                   "  \"meshes\": [{\"name\": \"%s\", \"primitives\": [{\"attributes\": {\"POSITION\": 0, \"NORMAL\": 1}, "
                   "\"indices\": 2, \"material\": 0}]}],\n"
                   "  \"materials\": [{\"name\": \"%s\", \"pbrMetallicRoughness\": {\"baseColorFactor\": [%.3f, %.3f, %.3f, 1.0], "
                   "\"metallicFactor\": 0.0, \"roughnessFactor\": 0.8}}],\n"
                   "  \"accessors\": [\n"
                   "    {\"bufferView\": 0, \"componentType\": 5126, \"count\": 24, \"type\": \"VEC3\", "
                   "\"min\": [%g, %g, %g], \"max\": [%g, %g, %g]},\n"
                   "    {\"bufferView\": 1, \"componentType\": 5126, \"count\": 24, \"type\": \"VEC3\"},\n"
                   "    {\"bufferView\": 2, \"componentType\": 5123, \"count\": 36, \"type\": \"SCALAR\"}\n  ],\n"
                   "  \"bufferViews\": [\n"
                   "    {\"buffer\": 0, \"byteOffset\": 0, \"byteLength\": %u, \"target\": 34962},\n"
                   "    {\"buffer\": 0, \"byteOffset\": %u, \"byteLength\": %u, \"target\": 34962},\n"
                   "    {\"buffer\": 0, \"byteOffset\": %u, \"byteLength\": %u, \"target\": 34963}\n  ],\n"
                   "  \"buffers\": [{\"byteLength\": %u, \"uri\": \"data:application/octet-stream;base64,%s\"}]\n}\n",
                   name, name, name, (double)color.x, (double)color.y, (double)color.z, (double)lo.x, (double)lo.y,
                   (double)lo.z, (double)hi.x, (double)hi.y, (double)hi.z, (unsigned)sizeof pos, (unsigned)sizeof pos,
                   (unsigned)sizeof nrm, (unsigned)(sizeof pos + sizeof nrm), (unsigned)sizeof idx, (unsigned)sizeof buf,
                   kly_sb_cstr(&b64));
    kly_path_join(&path, ed->root, "assets/shapes");
    kly_fs_mkdirs(kly_sb_cstr(&path));
    kly_sb_appendf(&path, "/%s.gltf", name);
    if (!kly_fs_exists(kly_sb_cstr(&path))) {
        kly_fs_write(kly_sb_cstr(&path), json.data, json.len);
        kly_sb_clear(&json);
        kly_sb_appendf(&json, "asset version=1 guid=%llu type=\"model\"\n", (unsigned long long)guid);
        kly_sb_append_c(&path, ".kmeta");
        kly_fs_write(kly_sb_cstr(&path), json.data, json.len);
    }
    kly_sb_free(&b64);
    kly_sb_free(&json);
    kly_sb_free(&path);
}

static void apply_template(KlyEditor *ed, KlyEditorTemplate tpl) {
    KlyWorld *w = kly_project_world(ed->project, "Main");
    KlyZoneKey z = kly_project_start_zone(ed->project);
    KlyEntity ze = kly_world_zone_entity(w, z);
    KlyEcs *ecs = ed->ecs;
    if (tpl == KLY_EDITOR_TEMPLATE_EMPTY) return;
    bool fps = tpl == KLY_EDITOR_TEMPLATE_FIRST_PERSON;
    write_box_model(ed, "box", kly_v3(-0.5f, -0.5f, -0.5f), kly_v3(0.5f, 0.5f, 0.5f), kly_v4(0.62f, 0.64f, 0.6f, 1), ED_SHAPE_BOX_GUID);
    write_box_model(ed, "crate", kly_v3(-0.5f, -0.5f, -0.5f), kly_v3(0.5f, 0.5f, 0.5f), kly_v4(0.72f, 0.5f, 0.3f, 1),
                    ED_SHAPE_CRATE_GUID);
    write_box_model(ed, "player", kly_v3(-0.4f, 0, -0.4f), kly_v3(0.4f, 1.8f, 0.4f), kly_v4(0.95f, 0.55f, 0.2f, 1),
                    ED_SHAPE_PLAYER_GUID);
    /* The floor: a 24 x 0.5 x 24 m slab, its top at y = 0.5, and a static
     * box collider of the same size (half extents in the entity's own
     * units: the transform's scale makes them 12 x 0.25 x 12 m). */
    KlyEntity floor = spawn(ed, ze, "Floor", kly_v3(64, 0.25f, 64), kly_v3(24, 0.5f, 24));
    kly_ensure(ecs, floor, KlyStaticMesh)->asset = ED_SHAPE_BOX_GUID;
    KlyRigidBody *frb = kly_ensure(ecs, floor, KlyRigidBody);
    frb->motion = KLY_MOTION_STATIC;
    frb->friction = 0.8f;
    KlyCollider *col = kly_ensure(ecs, floor, KlyCollider);
    col->type = KLY_SHAPE_BOX;
    col->half_extents = kly_v3(0.5f, 0.5f, 0.5f);
    /* Where the player starts (its box stands on the floor: the player's
     * feet go where its bottom is) and the camera rig that follows it. */
    KlyEntity player = spawn(ed, ze, "Player", kly_v3(64, 1.4f, 64), kly_v3(0.8f, 1.8f, 0.8f));
    KlyPlayerStart *ps = kly_ensure(ecs, player, KlyPlayerStart);
    ps->move_speed = fps ? 5.0f : 4.0f;
    ps->jump_height = 1.2f;
    ps->tint = kly_v4(0.95f, 0.55f, 0.2f, 1);
    ps->model = fps ? 0 : ED_SHAPE_PLAYER_GUID; /* first person: no body in front of the eyes */
    KlyEntity cam = spawn(ed, ze, "Camera", fps ? kly_v3(0, 0.35f, 0) : kly_v3(0, 0.8f, 3.5f), kly_v3(0.3f, 0.3f, 0.3f));
    kly_add_id(ecs, cam, kly_pair(KLY_ID(ChildOf), player));
    KlyCameraRig *rig = kly_ensure(ecs, cam, KlyCameraRig);
    rig->mode = fps ? KLY_CAMERA_FIRST_PERSON : KLY_CAMERA_THIRD_PERSON;
    rig->fov = fps ? 75.0f : 60.0f;
    rig->distance = fps ? 0.0f : 3.5f;
    rig->target = player;
    kly_get_mut(ecs, player, KlyPlayerStart)->camera = cam; /* re-fetched: adds moved the entity */
    /* Crates to push around: dynamic boxes resting on the floor, light
     * and slippery enough that walking into one pushes it: the player's
     * push is at most 100 N (KlyCharacterDesc.max_strength), the floor's
     * friction on 8 kg at friction 0.4 (combined with the floor's 0.8:
     * their geometric mean, 0.57) about 44 N. At 20 kg and 0.6 it was
     * 136 N, and the crates didn't move. */
    for (int i = 0; i < 3; i++) {
        char nm[32];
        snprintf(nm, sizeof nm, "Crate %d", i + 1);
        KlyEntity c = spawn(ed, ze, nm, kly_v3(58.0f + 4.0f * (float)i, 0.5f + 0.5f, 70.0f), kly_v3(1, 1, 1));
        kly_ensure(ecs, c, KlyStaticMesh)->asset = ED_SHAPE_CRATE_GUID;
        KlyRigidBody *rb = kly_ensure(ecs, c, KlyRigidBody);
        rb->motion = KLY_MOTION_DYNAMIC;
        rb->mass = 8;
        rb->friction = 0.4f;
        rb->gravity_factor = 1;
        rb->allow_sleeping = true;
        KlyCollider *cc = kly_ensure(ecs, c, KlyCollider);
        cc->type = KLY_SHAPE_BOX;
        cc->half_extents = kly_v3(0.5f, 0.5f, 0.5f);
    }
    /* The sample script on a box floating ahead of the player: the
     * component is kept as written until the editor has built the
     * scripts (then Add Component lists it too); KlyDynamic draws the
     * box where the script turns it every frame. */
    KlyEntity spin = spawn(ed, ze, "Spinner", kly_v3(64, 1.6f, 58), kly_v3(0.6f, 0.6f, 0.6f));
    kly_ensure(ecs, spin, KlyStaticMesh)->asset = ED_SHAPE_CRATE_GUID;
    kly_add(ecs, spin, KlyDynamic);
    KlyZoneRaw *raw = kly_ensure_id(ecs, spin, kly_zone_raw_component(ecs, true));
    kly_free(raw->kdl);
    raw->kdl = kly_strdup("Spinner\n");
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
    ed_player_settings_open(ed); /* settings.default, likewise */
    ed_files_open(ed); /* the baseline zones are loaded against (ed_files.c) */
    /* The viewport has focus to begin with, not whichever panel the layout
     * made last: Save (Ctrl+S) saves what the focused panel edits, and the
     * scene is what a freshly opened project is about. */
    ed->focused_panel[0] = 0;
    EdPanel *vp = ed_find_panel(ed, "Viewport");
    if (vp && vp->open) vp->focus = 2;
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
    ed_gen_free(ed);       /* and a generator */
    ed_asset_charsrc_finish(ed); /* character sources compiling against the base (freed below) */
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
    ed_prefab_free(ed);
    ed_fields_free(ed);
    ed_fx_free(ed);
    ed_tileset_free(ed);
    ed_settings_free(ed); /* after the undo history (deleted worlds' commands) */
    ed_input_close(ed);
    ed_player_settings_close(ed);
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
