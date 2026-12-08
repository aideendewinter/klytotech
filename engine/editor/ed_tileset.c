/* Klytotech editor — the Tileset panel: a project's .ktiles, edited.
 *
 * One tileset is open at a time. The panel edits a draft copy of its
 * definition with the usual widgets (grid, tags, sockets, compatible pairs,
 * and per tile: mesh, material, layer, weight, rotations, mirror, faces,
 * tags, flags, corner and connection rules, height band, count, needs and
 * host rules, and the spawn block). When a gesture ends (no widget active
 * any more) the draft is committed through ed_build_tileset_commit: one
 * undo step, the worlds that solve with the tileset follow live, and a
 * draft that doesn't compile is refused with the compiler's message.
 *
 * Spawns (KlyTileDef.spawn, the entity a tile brings: a door's collision
 * box and door component) are KDL kept as text. Their components are
 * edited with the Inspector's reflected widgets (ed_reflect_fields); a
 * component no loaded type reads (a game module that isn't built) is kept
 * exactly as written. Only the component that changed is rewritten (fields
 * that differ from its defaults).
 *
 * Files: New Tileset writes tilesets/<name>.ktiles (empty, or the built-in
 * interior kit) and Import copies a .ktiles in; both load it at once. Saved
 * with the scene and Save All when the definition changed (ed_build.c). */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/assets.h"
#include "kly/ecs.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/reflect.h"
#include "kly/serial.h"
#include "kly/tiles.h"

#include <ctype.h>
#include <stdio.h>

struct EdTsPanel {
    char open[128];          /* the open tileset's name */
    int32_t sel;             /* selected tile */
    KlyTileset draft;
    bool has_draft, dirty;
    uint64_t draft_of;       /* hash of the definition the draft was copied from */
    char error[300];
    char new_name[64];
    bool new_kit;
    char new_tag[64], new_socket[64];
    int32_t pair_a, pair_b;
    bool scroll_to_sel;
};

static EdTsPanel *panel(KlyEditor *ed) {
    if (!ed->tsp) {
        ed->tsp = KLY_NEW(EdTsPanel);
        snprintf(ed->tsp->new_name, sizeof ed->tsp->new_name, "interior");
        ed->tsp->new_kit = true;
    }
    return ed->tsp;
}

static void drop_draft(EdTsPanel *p) {
    if (p->has_draft) kly_tileset_free(&p->draft);
    p->has_draft = p->dirty = false;
}

void ed_tileset_free(KlyEditor *ed) {
    if (!ed->tsp) return;
    drop_draft(ed->tsp);
    kly_free(ed->tsp);
    ed->tsp = NULL;
}

static uint64_t def_hash(const KlyTileset *ts) {
    KlyStrBuf t = { 0 };
    kly_tileset_write(ts, &t);
    uint64_t h = kly_hash_bytes(t.data ? t.data : "", t.len, 0x6b74696cull);
    kly_sb_free(&t);
    return h;
}

/* ---- API ---- */

uint32_t kly_editor_tileset_count(KlyEditor *ed) { return ed_build_tileset_count(ed); }

const char *kly_editor_tileset_name(KlyEditor *ed, uint32_t i) {
    const KlyTileset *t = ed_build_tileset_at(ed, i, NULL);
    return t ? t->name : NULL;
}

bool kly_editor_open_tileset(KlyEditor *ed, const char *name) {
    if (!ed->project || !ed_build_tileset_named(ed, name, NULL)) return false;
    EdTsPanel *p = panel(ed);
    if (strcmp(p->open, name) != 0) p->sel = 0;
    snprintf(p->open, sizeof p->open, "%s", name);
    drop_draft(p);
    p->error[0] = 0;
    return true;
}

const KlyTileset *kly_editor_tileset(KlyEditor *ed) {
    return ed->tsp && ed->tsp->open[0] ? ed_build_tileset_named(ed, ed->tsp->open, NULL) : NULL;
}

const char *kly_editor_tileset_error(KlyEditor *ed) { return ed->tsp ? ed->tsp->error : ""; }

bool kly_editor_tileset_set(KlyEditor *ed, const KlyTileset *def) {
    EdTsPanel *p = panel(ed);
    if (!p->open[0] || !ed->undo) return false;
    drop_draft(p);
    p->error[0] = 0;
    return ed_build_tileset_commit(ed, p->open, def, "Edit tileset", p->error, sizeof p->error);
}

bool kly_editor_tileset_unsaved(KlyEditor *ed) { return ed_build_tilesets_unsaved(ed, NULL) != 0; }
bool kly_editor_tileset_save(KlyEditor *ed) { return ed_build_tilesets_save(ed); }

bool kly_editor_tileset_select_tile(KlyEditor *ed, const char *tile) {
    const KlyTileset *ts = kly_editor_tileset(ed);
    int32_t i = ts && tile ? kly_tileset_find_tile(ts, tile) : -1;
    if (i < 0) return false;
    ed->tsp->sel = i;
    ed->tsp->scroll_to_sel = true;
    return true;
}

static bool clean_name(const char *name, char *out, size_t cap) {
    size_t n = 0;
    for (const char *s = name; s && *s && n + 1 < cap; s++)
        out[n++] = isalnum((unsigned char)*s) || *s == '-' || *s == '_' ? *s : '_';
    out[n] = 0;
    return n > 0;
}

/* tilesets/<rel name> written and loaded, then opened. */
static bool add_file(KlyEditor *ed, const char *file, const char *text, size_t len) {
    char rel[300], err[300];
    snprintf(rel, sizeof rel, "tilesets/%s", file);
    KlyStrBuf abs = { 0 };
    kly_path_join(&abs, ed->root, rel);
    bool ok = !kly_fs_exists(kly_sb_cstr(&abs));
    if (!ok) ed_toast(ed, "%s already exists", rel);
    if (ok) ok = ed_files_write(ed, kly_sb_cstr(&abs), text, len, NULL);
    if (ok && !ed_build_tileset_added(ed, rel, err, sizeof err)) {
        ed_toast(ed, "%s: %s", rel, err);
        kly_fs_remove(kly_sb_cstr(&abs));
        ok = false;
    }
    if (ok) {
        KlyTileset t;
        KlyTilesetError e;
        if (kly_tileset_parse(&t, (KlyStr){ text, len }, &e)) kly_editor_open_tileset(ed, t.name);
        kly_tileset_free(&t);
        ed_toast(ed, "Added %s", rel);
    }
    kly_sb_free(&abs);
    return ok;
}

/* The built-in kit's meshes name .glb files: where the project has the
 * same mesh as .gltf (an exported kit), that one. */
static void kit_meshes(KlyEditor *ed, KlyTileset *ts) {
    kly_vec_foreach(KlyTileDef, d, &ts->tiles) {
        if (!d->mesh) continue;
        KlyStr ext = kly_path_extension(kly_str(d->mesh));
        if (!kly_str_eq_c(ext, "glb")) continue;
        char alt[300], abs[900];
        snprintf(alt, sizeof alt, "%.*sgltf", (int)(strlen(d->mesh) - 3), d->mesh);
        snprintf(abs, sizeof abs, "%s/assets/%s", ed->root, alt);
        char glb[900];
        snprintf(glb, sizeof glb, "%s/assets/%s", ed->root, d->mesh);
        if (!kly_fs_exists(glb) && kly_fs_exists(abs)) {
            kly_free(d->mesh);
            d->mesh = kly_strdup(alt);
        }
    }
}

bool kly_editor_new_tileset(KlyEditor *ed, const char *name, bool interior_kit) {
    char clean[64];
    if (!ed->project || !clean_name(name, clean, sizeof clean)) return false;
    if (ed_build_tileset_named(ed, clean, NULL)) {
        ed_toast(ed, "A tileset named \"%s\" exists", clean);
        return false;
    }
    KlyTileset ts;
    KlyTilesetError e;
    bool ok;
    if (interior_kit) {
        ok = kly_tileset_load_example(&ts);
        if (ok) {
            kly_free(ts.name);
            ts.name = kly_strdup(clean);
            kit_meshes(ed, &ts);
        }
    } else {
        char text[1024];
        snprintf(text, sizeof text,
                 "tileset \"%s\" version=1 {\n"
                 "    grid 2.0 2.0 2.0\n"
                 "    tags \"wall\" \"doorway\" \"floor\" \"ceiling\" \"air\" \"outside\"\n"
                 "    socket \"A\"\n"
                 "    socket \"v\" vertical=#true\n"
                 "    tile \"air\" layer=\"structure\" weight=10 {\n"
                 "        faces sides=\"A\" top=\"v\" bottom=\"v\"\n"
                 "        tags \"air\" \"outside\"\n"
                 "        empty\n"
                 "    }\n"
                 "}\n",
                 clean);
        ok = kly_tileset_parse(&ts, kly_str(text), &e);
    }
    if (ok) {
        KlyStrBuf t = { 0 };
        kly_tileset_write(&ts, &t);
        char file[96];
        snprintf(file, sizeof file, "%s.ktiles", clean);
        ok = add_file(ed, file, t.data, t.len);
        kly_sb_free(&t);
    }
    kly_tileset_free(&ts);
    return ok;
}

bool kly_editor_import_tileset(KlyEditor *ed, const char *path) {
    if (!ed->project || !path) return false;
    size_t n = 0;
    char *text = kly_fs_read(path, &n);
    if (!text) {
        ed_toast(ed, "Could not read %s", path);
        return false;
    }
    KlyStr fname = kly_path_filename(kly_str(path));
    char file[256];
    snprintf(file, sizeof file, "%.*s", KLY_STR_ARG(fname));
    bool ok = add_file(ed, file, text, n);
    kly_free(text);
    return ok;
}

/* ---- draft edits that renumber ---- */

static void list_remove_index(KlyTileIndexList *l, uint32_t i) {
    uint32_t w = 0;
    for (uint32_t k = 0; k < l->len; k++) {
        if (l->data[k] == i) continue;
        l->data[w++] = l->data[k] > i ? l->data[k] - 1 : l->data[k];
    }
    l->len = w;
}

static void list_swap_index(KlyTileIndexList *l, uint32_t a, uint32_t b) {
    for (uint32_t k = 0; k < l->len; k++) l->data[k] = l->data[k] == a ? b : l->data[k] == b ? a : l->data[k];
}

static void tile_free(KlyTileDef *d) {
    kly_free(d->name);
    kly_free(d->mesh);
    kly_free(d->material);
    kly_free(d->spawn);
    kly_vec_free(&d->needs);
    kly_vec_free(&d->host);
    kly_vec_free(&d->not_host);
}

static void remove_tile(KlyTileset *ts, uint32_t i) {
    tile_free(&ts->tiles.data[i]);
    for (uint32_t k = i + 1; k < ts->tiles.len; k++) ts->tiles.data[k - 1] = ts->tiles.data[k];
    ts->tiles.len--;
    kly_vec_foreach(KlyTileDef, d, &ts->tiles) {
        list_remove_index(&d->needs, i);
        list_remove_index(&d->host, i);
        list_remove_index(&d->not_host, i);
    }
}

static void swap_tiles(KlyTileset *ts, uint32_t a, uint32_t b) {
    KlyTileDef t = ts->tiles.data[a];
    ts->tiles.data[a] = ts->tiles.data[b];
    ts->tiles.data[b] = t;
    kly_vec_foreach(KlyTileDef, d, &ts->tiles) {
        list_swap_index(&d->needs, a, b);
        list_swap_index(&d->host, a, b);
        list_swap_index(&d->not_host, a, b);
    }
}

static void copy_list(KlyTileIndexList *dst, const KlyTileIndexList *src) {
    memset(dst, 0, sizeof *dst);
    for (uint32_t i = 0; i < src->len; i++) kly_vec_push(dst, src->data[i]);
}

static void unique_name(const KlyTileset *ts, const char *base, char *out, size_t cap) {
    snprintf(out, cap, "%s", base);
    for (int n = 2; kly_tileset_find_tile(ts, out) >= 0 && n < 1000; n++) snprintf(out, cap, "%s_%d", base, n);
}

static void duplicate_tile(KlyTileset *ts, uint32_t i) {
    KlyTileDef d = ts->tiles.data[i];
    char nm[128];
    unique_name(ts, d.name, nm, sizeof nm);
    d.name = kly_strdup(nm);
    d.mesh = d.mesh ? kly_strdup(d.mesh) : NULL;
    d.material = d.material ? kly_strdup(d.material) : NULL;
    d.spawn = d.spawn ? kly_strdup(d.spawn) : NULL;
    KlyTileIndexList n, h, x;
    copy_list(&n, &ts->tiles.data[i].needs);
    copy_list(&h, &ts->tiles.data[i].host);
    copy_list(&x, &ts->tiles.data[i].not_host);
    d.needs = n, d.host = h, d.not_host = x;
    d.line = 0;
    kly_vec_push(&ts->tiles, d);
}

static int32_t first_socket(const KlyTileset *ts, bool vertical) {
    for (uint32_t i = 0; i < ts->sockets.len; i++)
        if (ts->sockets.data[i].vertical == vertical) return (int32_t)i;
    return -1;
}

static void add_tile(KlyTileset *ts, uint32_t layer) {
    char nm[128];
    unique_name(ts, "tile", nm, sizeof nm);
    KlyTileDef *d = kly_tileset_add_tile(ts, nm, layer);
    d->weight = 10;
    int32_t h = first_socket(ts, false), v = first_socket(ts, true);
    for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT; f++) {
        int32_t s = kly_face_is_vertical(f) ? v : h;
        d->faces[f].socket = s >= 0 ? (uint16_t)s : 0xFFFF;
    }
}

static bool remove_socket(KlyTileset *ts, uint32_t i, char *err, size_t cap) {
    kly_vec_foreach(KlyTileDef, d, &ts->tiles)
        for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT; f++)
            if (d->faces[f].socket == i) {
                snprintf(err, cap, "Socket \"%s\" is on tile \"%s\": change its faces first", ts->sockets.data[i].name, d->name);
                return false;
            }
    kly_free(ts->sockets.data[i].name);
    for (uint32_t k = i + 1; k < ts->sockets.len; k++) ts->sockets.data[k - 1] = ts->sockets.data[k];
    ts->sockets.len--;
    kly_vec_foreach(KlyTileDef, d, &ts->tiles)
        for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT; f++)
            if (d->faces[f].socket != 0xFFFF && d->faces[f].socket > i) d->faces[f].socket--;
    uint32_t w = 0;
    for (uint32_t k = 0; k < ts->compat.len; k++) {
        KlySocketPair q = ts->compat.data[k];
        if (q.a == i || q.b == i) continue;
        if (q.a > i) q.a--;
        if (q.b > i) q.b--;
        ts->compat.data[w++] = q;
    }
    ts->compat.len = w;
    return true;
}

static void remove_tag(KlyTileset *ts, uint32_t i) {
    kly_free(ts->tags[i]);
    for (uint32_t k = i + 1; k < ts->tag_count; k++) ts->tags[k - 1] = ts->tags[k];
    ts->tags[--ts->tag_count] = NULL;
    uint32_t low = (1u << i) - 1u;
    kly_vec_foreach(KlyTileDef, d, &ts->tiles) d->tags = (d->tags & low) | ((d->tags >> 1) & ~low);
}

/* ---- the spawn block ---- */

static const char *face_names[KLY_TILE_FACE_COUNT] = { "+X", "-X", "+Y (top)", "-Y (bottom)", "+Z", "-Z" };

/* Rewrites spawn text: name and offset, then every component node, with
 * `edited` (a node in doc) in place of component index `at`, `drop` left
 * out, `add` appended. */
typedef struct SpawnEdit {
    const char *name;
    float offset[3];
    int32_t at, drop;
    const KlyKdlNode *edited;
    const char *add;
} SpawnEdit;

static char *spawn_rebuild(const KlyKdlNode *src, const SpawnEdit *e) {
    KlyKdlDoc out;
    kly_kdl_init(&out);
    KlyKdlNode *n = kly_kdl_add(&out, NULL, "spawn");
    if (e->name && e->name[0]) kly_kdl_prop(&out, n, "name", kly_kdl_str(&out, e->name));
    KlyKdlNode *off = kly_kdl_add(&out, n, "offset");
    for (int i = 0; i < 3; i++) kly_kdl_arg(&out, off, kly_kdl_float(e->offset[i]));
    int32_t k = 0;
    kly_kdl_foreach_child(src, c) {
        if (strcmp(c->name, "offset") == 0) continue;
        if (k == e->drop) {
            k++;
            continue;
        }
        kly_kdl_copy_node(&out, n, k == e->at && e->edited ? e->edited : c);
        k++;
    }
    if (e->add) kly_kdl_add(&out, n, e->add);
    KlyStrBuf sb = { 0 };
    kly_kdl_write(&out.root, &sb);
    char *s = kly_strdup(kly_sb_cstr(&sb));
    kly_sb_free(&sb);
    kly_kdl_free(&out);
    return s;
}

static bool spawn_add_menu(KlyEditor *ed, const KlyKdlNode *spawn, const char **pick) {
    *pick = NULL;
    if (kui_button(KUI_ICON_PLUS " Add Component")) igOpenPopup_Str("spawn_add", 0);
    ed_kui_anchor("tileset.spawn.add");
    if (!igBeginPopup("spawn_add", 0)) return false;
    KlyTypeRegistry *reg = kly_ecs_types(ed->ecs);
    for (uint32_t i = 0; i < kly_types_count(reg); i++) {
        const KlyTypeDesc *t = kly_types_get(reg, (KlyTypeId)i);
        if (!t || t->kind != KLY_KIND_STRUCT) continue;
        KlyId id = kly_component_lookup(ed->ecs, t->name);
        if (!id || id == KLY_ID(KlyGuid) || id == KLY_ID(KlyName) || !strcmp(t->name, "KlyZoneRaw")) continue; /* kept zone data */
        if (kly_kdl_child(spawn, t->name)) continue;
        if (igMenuItem_Bool(t->name, NULL, false, true)) *pick = t->name;
        char an[160];
        snprintf(an, sizeof an, "tileset.spawn.add.%s", t->name);
        ed_kui_anchor(an);
    }
    igEndPopup();
    return *pick != NULL;
}

/* The selected tile's spawn; true when d->spawn changed. */
static bool spawn_editor(KlyEditor *ed, KlyTileDef *d) {
    if (!d->spawn) {
        kui_text_dim("No spawn: placed tiles bring no entity.");
        if (kui_button(KUI_ICON_PLUS " Add Spawn")) {
            char t[256];
            snprintf(t, sizeof t, "spawn name=\"%s\" {\n    offset 0.0 0.0 0.0\n}\n", d->name);
            d->spawn = kly_strdup(t);
            return true;
        }
        ed_kui_anchor("tileset.spawn.create");
        return false;
    }
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    if (!kly_kdl_parse(&doc, kly_str(d->spawn)) || !doc.root.first_child) {
        kui_text_error("The spawn doesn't parse: %s", doc.error);
        kly_kdl_free(&doc);
        return false;
    }
    const KlyKdlNode *n = doc.root.first_child;
    SpawnEdit e = { .at = -1, .drop = -1 };
    char name[96];
    snprintf(name, sizeof name, "%s", kly_kdl_as_str(kly_kdl_get_prop(n, "name"), ""));
    const KlyKdlNode *on = kly_kdl_child(n, "offset");
    for (int i = 0; i < 3; i++) e.offset[i] = on ? (float)kly_kdl_as_float(kly_kdl_get_arg(on, i), 0) : 0.0f;
    bool changed = false, remove_all = false;
    if (kui_props_begin("spawn")) {
        changed |= kui_prop_text("Entity name", name, sizeof name);
        changed |= kui_prop_vec("Offset", e.offset, 3, 0.05f, -1000, 1000, "m");
        kui_props_end();
    }
    e.name = name;
    KlyTypeRegistry *reg = kly_ecs_types(ed->ecs);
    KlySerialCtx ctx = kly_serial_ctx(reg);
    KlyKdlDoc edited;
    kly_kdl_init(&edited);
    int32_t k = 0;
    kly_kdl_foreach_child(n, c) {
        if (strcmp(c->name, "offset") == 0) continue;
        KlyId id = kly_component_lookup(ed->ecs, c->name);
        const KlyTypeDesc *t = id ? kly_component_type(ed->ecs, id) : NULL;
        igPushID_Int(k);
        KuiHeaderAction act = KUI_HEADER_NONE;
        char title[160];
        snprintf(title, sizeof title, t ? "%s" : "%s (unknown, kept)", c->name);
        bool open = kui_component_header(title, t ? NULL : KUI_ICON_WARNING, &act);
        if (act == KUI_HEADER_REMOVE) e.drop = k, changed = true;
        if (act == KUI_HEADER_RESET && t && e.at < 0 && e.drop != k) {
            /* every field back to its default: the component with no fields written */
            e.edited = kly_kdl_add(&edited, NULL, c->name);
            e.at = k;
            changed = true;
        }
        if (open && !t) {
            KlyKdlDoc one;
            kly_kdl_init(&one);
            kly_kdl_copy_node(&one, NULL, c);
            KlyStrBuf sb = { 0 };
            kly_kdl_write(&one.root, &sb);
            kui_text_dim("No loaded type reads it (is its game module built?). It is kept as written:");
            kui_text_mono("%s", kly_sb_cstr(&sb));
            kly_sb_free(&sb);
            kly_kdl_free(&one);
        } else if (open && t && t->size && e.at != k) {
            void *v = kly_alloc_aligned(t->size, t->align);
            void *base = kly_alloc_aligned(t->size, t->align);
            kly_value_init(reg, t->id, v, 1);
            kly_value_init(reg, t->id, base, 1);
            kly_serial_read_kdl(&ctx, t->id, v, c);
            bool done = false;
            char scope[160];
            snprintf(scope, sizeof scope, "spawn.%s", c->name);
            if (kui_props_begin("fields")) {
                if (ed_reflect_fields(ed, scope, t->id, v, &done) && e.at < 0) {
                    KlyKdlNode *nn = kly_kdl_add(&edited, NULL, c->name);
                    kly_serial_write_kdl(&ctx, t->id, v, base, &edited, nn);
                    e.at = k;
                    e.edited = nn;
                    changed = true;
                }
                kui_props_end();
            }
            kly_value_fini(reg, t->id, v, 1);
            kly_value_fini(reg, t->id, base, 1);
            kly_free_aligned(v);
            kly_free_aligned(base);
        } else if (open) {
            kui_text_dim("A tag component: no fields.");
        }
        igPopID();
        k++;
    }
    const char *pick = NULL;
    if (spawn_add_menu(ed, n, &pick)) e.add = pick, changed = true;
    igSameLine(0, -1);
    if (kui_button(KUI_ICON_TRASH " Remove Spawn")) remove_all = true;
    ed_kui_anchor("tileset.spawn.remove");
    if (remove_all) {
        kly_free(d->spawn);
        d->spawn = NULL;
        changed = true;
    } else if (changed) {
        char *s = spawn_rebuild(n, &e);
        kly_free(d->spawn);
        d->spawn = s;
    }
    kly_kdl_free(&edited);
    kly_kdl_free(&doc);
    return changed;
}

/* ---- tile properties ---- */

static bool asset_path_field(KlyEditor *ed, const char *label, const char *kinds, char **path, bool material) {
    KlyAssetDb *db = kly_editor_assets(ed);
    uint64_t guid = *path && db ? kly_assets_find(db, *path) : 0;
    uint64_t before = guid;
    bool ch = material ? ed_material_slot_field(ed, "tileset", label, &guid) : ed_ref_asset_field(ed, "tileset", label, kinds, &guid);
    if (!ch || guid == before) return false;
    KlyAssetInfo info;
    kly_free(*path);
    *path = guid && db && kly_assets_info(db, guid, &info) ? kly_strdup(info.path) : NULL;
    return true;
}

static bool socket_combo(const KlyTileset *ts, const char *label, uint32_t face, KlySocketRef *ref) {
    bool vertical = kly_face_is_vertical(face);
    const char *cur = ref->socket < ts->sockets.len ? ts->sockets.data[ref->socket].name : "(none)";
    bool ch = false;
    kui_prop_label(label, NULL);
    igSetNextItemWidth(igGetContentRegionAvail().x * 0.6f);
    char id[32];
    snprintf(id, sizeof id, "##face%u", face);
    if (igBeginCombo(id, cur, 0)) {
        for (uint32_t i = 0; i < ts->sockets.len; i++) {
            if (ts->sockets.data[i].vertical != vertical) continue;
            if (igSelectable_Bool(ts->sockets.data[i].name, ref->socket == i, 0, ed_v2(0, 0)) && ref->socket != i)
                ref->socket = (uint16_t)i, ref->orient = 0, ch = true;
        }
        igEndCombo();
    }
    char an[64];
    snprintf(an, sizeof an, "tileset.face.%u", face);
    ed_kui_anchor(an);
    /* Clear: every face needs a socket (the format requires one), so the
     * face goes back to what a new tile has, the first socket of its kind. */
    int32_t def = first_socket(ts, vertical);
    if (def >= 0 && (ref->socket != (uint16_t)def || ref->orient)) {
        igSameLine(0, 4);
        igPushID_Int((int)face);
        if (kui_icon_button(KUI_ICON_ERASER, "Clear the face: back to the first socket of its kind, as a new tile has", false))
            ref->socket = (uint16_t)def, ref->orient = 0, ch = true;
        igPopID();
        snprintf(an, sizeof an, "tileset.face.%u.clear", face);
        ed_kui_anchor(an);
    }
    if (ref->socket < ts->sockets.len) {
        const KlySocketDef *s = &ts->sockets.data[ref->socket];
        igSameLine(0, 6);
        if (!vertical && s->symmetry == KLY_SOCKET_ASYMMETRIC) {
            bool m = ref->orient & 1;
            snprintf(id, sizeof id, "mirrored##m%u", face);
            if (igCheckbox(id, &m)) ref->orient = m ? 1 : 0, ch = true;
        } else if (vertical && s->symmetry != KLY_SOCKET_SYM_ALL) {
            int o = ref->orient;
            igSetNextItemWidth(60);
            snprintf(id, sizeof id, "##o%u", face);
            if (igInputInt(id, &o, 1, 1, 0)) ref->orient = (uint8_t)KLY_CLAMP(o, 0, 7), ch = true;
            kui_tooltip("Orientation of the pattern: quarter turns, +4 mirrored");
        }
    }
    return ch;
}

static bool tile_list_field(const KlyTileset *ts, const char *label, KlyTileIndexList *l, int32_t layer) {
    char cur[256] = "";
    for (uint32_t i = 0; i < l->len && l->data[i] < ts->tiles.len; i++)
        snprintf(cur + strlen(cur), sizeof cur - strlen(cur), "%s%s", i ? ", " : "", ts->tiles.data[l->data[i]].name);
    kui_prop_label(label, NULL);
    igSetNextItemWidth(-1);
    bool ch = false;
    char id[64];
    snprintf(id, sizeof id, "##%s", label);
    if (igBeginCombo(id, cur[0] ? cur : "(none)", 0)) {
        for (uint32_t t = 0; t < ts->tiles.len; t++) {
            if (layer >= 0 && ts->tiles.data[t].layer != (uint32_t)layer) continue;
            bool in = false;
            uint32_t at = 0;
            for (uint32_t i = 0; i < l->len; i++)
                if (l->data[i] == t) in = true, at = i;
            if (igCheckbox(ts->tiles.data[t].name, &in)) {
                if (in) kly_vec_push(l, t);
                else {
                    for (uint32_t i = at + 1; i < l->len; i++) l->data[i - 1] = l->data[i];
                    l->len--;
                }
                ch = true;
            }
        }
        igEndCombo();
    }
    return ch;
}

static bool mask_row(const char *label, uint8_t *mask, const char *const *names, uint32_t n) {
    kui_prop_label(label, NULL);
    bool ch = false;
    for (uint32_t i = 0; i < n; i++) {
        bool b = (*mask >> i) & 1u;
        if (i) igSameLine(0, 4);
        char id[48];
        snprintf(id, sizeof id, "%s##%s%u", names[i], label, i);
        if (igCheckbox(id, &b)) *mask = (uint8_t)(b ? *mask | (1u << i) : *mask & ~(1u << i)), ch = true;
    }
    return ch;
}

static bool tile_props(KlyEditor *ed, KlyTileset *ts, KlyTileDef *d) {
    bool ch = false;
    char name[128];
    snprintf(name, sizeof name, "%s", d->name);
    if (!kui_props_begin("tile")) return false;
    if (kui_prop_text("Name", name, sizeof name) && name[0]) {
        kly_free(d->name);
        d->name = kly_strdup(name);
        ch = true;
    }
    ed_kui_anchor("tileset.tile.name");
    static const char *layers[] = { "Structure", "Opening", "Trim", "Decor" };
    static const int64_t lv[] = { 0, 1, 2, 3 };
    int64_t layer = d->layer;
    if (kui_prop_enum("Layer", &layer, layers, lv, 4)) d->layer = (uint8_t)layer, ch = true;
    ch |= asset_path_field(ed, "Mesh", "model", &d->mesh, false);
    ch |= asset_path_field(ed, "Material", "kmat", &d->material, true);
    int64_t w = d->weight;
    if (kui_prop_int("Weight", &w, 0, 100000, NULL)) d->weight = (uint32_t)w, ch = true;
    ed_kui_anchor("tileset.tile.weight");
    static const char *rots[] = { "1", "2", "4" };
    static const int64_t rv[] = { 1, 2, 4 };
    int64_t r = d->rotations;
    if (kui_prop_enum("Rotations", &r, rots, rv, 3)) d->rotations = (uint8_t)r, ch = true;
    ch |= kui_prop_bool("Mirror", &d->mirror);
    kui_props_end();
    if (kui_component_header("Spawn", KUI_ICON_CUBE, NULL)) ch |= spawn_editor(ed, d);
    if (kui_component_header("Faces", NULL, NULL) && kui_props_begin("faces")) {
        for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT; f++) ch |= socket_combo(ts, face_names[f], f, &d->faces[f]);
        kui_props_end();
    }
    if (kui_component_header("Tags and rules", NULL, NULL) && kui_props_begin("rules")) {
        kui_prop_label("Tags", "What the tile is for: the Room tool asks for wall, doorway, floor, ceiling, air, outside");
        for (uint32_t t = 0; t < ts->tag_count; t++) {
            bool on = (d->tags >> t) & 1u;
            if (t) igSameLine(0, 6);
            if (igCheckbox(ts->tags[t], &on)) d->tags = on ? d->tags | (1u << t) : d->tags & ~(1u << t), ch = true;
        }
        bool g = d->flags & KLY_TILE_GROUNDED, x = d->flags & KLY_TILE_EXTERIOR_ONLY, e = d->flags & KLY_TILE_EMPTY;
        if (kui_prop_bool("Grounded", &g)) d->flags = g ? d->flags | KLY_TILE_GROUNDED : d->flags & ~KLY_TILE_GROUNDED, ch = true;
        if (kui_prop_bool("Exterior only", &x))
            d->flags = x ? d->flags | KLY_TILE_EXTERIOR_ONLY : d->flags & ~KLY_TILE_EXTERIOR_ONLY, ch = true;
        if (kui_prop_bool("Empty (air)", &e)) d->flags = e ? d->flags | KLY_TILE_EMPTY : d->flags & ~KLY_TILE_EMPTY, ch = true;
        static const char *cr[] = { "None", "Mask", "Any" };
        static const int64_t crv[] = { 0, 1, 2 };
        int64_t rule = d->corner_rule;
        if (kui_prop_enum("Corners", &rule, cr, crv, 3)) d->corner_rule = (uint8_t)rule, ch = true;
        if (d->corner_rule == KLY_CORNERS_MASK) {
            static const char *cn[] = { "b0", "b1", "b2", "b3", "t0", "t1", "t2", "t3" };
            ch |= mask_row("Corner mask", &d->corners, cn, 8);
        }
        if (kui_prop_bool("Line piece", &d->has_connects)) ch = true;
        if (d->has_connects) {
            static const char *cn[] = { "px", "pxnz", "nz", "nxnz", "nx", "nxpz", "pz", "pxpz" };
            ch |= mask_row("Connects", &d->connects, cn, 8);
        }
        if (kui_prop_bool("Height band", &d->has_height)) ch = true;
        if (d->has_height) {
            int64_t lo = d->height_min, hi = d->height_max;
            if (kui_prop_int("Height min", &lo, -1024, 1024, NULL)) d->height_min = (int32_t)lo, ch = true;
            if (kui_prop_int("Height max", &hi, -1024, 1024, NULL)) d->height_max = (int32_t)hi, ch = true;
        }
        int64_t mc = d->max_count;
        if (kui_prop_int("Max count", &mc, 0, 100000, NULL)) d->max_count = (uint32_t)mc, ch = true;
        ch |= tile_list_field(ts, "Needs", &d->needs, d->layer);
        if (d->needs.len) {
            static const char *fn[] = { "px", "nx", "py", "ny", "pz", "nz" };
            ch |= mask_row("Needs faces", &d->needs_faces, fn, 6);
        }
        static const char *hl[] = { "(none)", "Structure", "Opening", "Trim", "Decor" };
        static const int64_t hv[] = { -1, 0, 1, 2, 3 };
        int64_t host = d->host_layer;
        if (kui_prop_enum("On layer", &host, hl, hv, 5)) d->host_layer = (int8_t)host, ch = true;
        if (d->host_layer >= 0) {
            ch |= tile_list_field(ts, "On tiles", &d->host, d->host_layer);
            ch |= tile_list_field(ts, "Not on tiles", &d->not_host, d->host_layer);
            ch |= kui_prop_bool("Aligned", &d->host_align);
        }
        kui_props_end();
    }
    return ch;
}

/* ---- the panel ---- */

static void file_row(KlyEditor *ed, EdTsPanel *p) {
    const char *rel = NULL;
    igSetNextItemWidth(200);
    if (igBeginCombo("##open", p->open[0] ? p->open : "(open a tileset)", 0)) {
        for (uint32_t i = 0; i < ed_build_tileset_count(ed); i++) {
            const KlyTileset *t = ed_build_tileset_at(ed, i, &rel);
            char lab[300];
            snprintf(lab, sizeof lab, "%s  (%s)", t->name, rel);
            if (igSelectable_Bool(lab, !strcmp(t->name, p->open), 0, ed_v2(0, 0))) kly_editor_open_tileset(ed, t->name);
        }
        igEndCombo();
    }
    ed_kui_anchor("tileset.open");
    igSameLine(0, 4);
    if (kui_button(KUI_ICON_PLUS " New")) igOpenPopup_Str("ts_new", 0);
    ed_kui_anchor("tileset.new");
    if (igBeginPopup("ts_new", 0)) {
        igSetNextItemWidth(180);
        igInputText("Name##tsnew", p->new_name, sizeof p->new_name, 0, NULL, NULL);
        ed_kui_anchor("tileset.new.name");
        if (kui_radio("Empty", !p->new_kit)) p->new_kit = false;
        igSameLine(0, -1);
        if (kui_radio("Interior kit", p->new_kit)) p->new_kit = true;
        kui_tooltip("The built-in interior kit: walls, corners, windows, doors, floors and the Room tool's tags");
        if (kui_button_primary("Create")) {
            if (kly_editor_new_tileset(ed, p->new_name, p->new_kit)) igCloseCurrentPopup();
        }
        ed_kui_anchor("tileset.new.create");
        igEndPopup();
    }
    igSameLine(0, 4);
    if (kui_button(KUI_ICON_FOLDER_OPEN " Import...")) ed_dialog_request(ed, ED_DIALOG_IMPORT_ASSETS);
    kui_tooltip("Copy .ktiles files into tilesets/ (Import Assets takes them too)");
    igSameLine(0, 4);
    bool unsaved = p->open[0] && ed_build_tileset_unsaved(ed, p->open);
    igBeginDisabled(!unsaved);
    if (kui_button(KUI_ICON_SAVE " Save")) ed_build_tilesets_save(ed);
    igEndDisabled();
    if (p->open[0] && ed_build_tileset_named(ed, p->open, &rel)) {
        igSameLine(0, 8);
        kui_text_dim("%s%s", rel, unsaved ? " *" : "");
    }
}

static void grid_and_tags(KlyEditor *ed, EdTsPanel *p, KlyTileset *ts) {
    if (kui_props_begin("grid")) {
        float g[3] = { (float)ts->grid[0], (float)ts->grid[1], (float)ts->grid[2] };
        if (kui_prop_vec("Grid", g, 3, 0.05f, 0.01f, 1024.0f, "m")) {
            for (int i = 0; i < 3; i++) ts->grid[i] = g[i];
            p->dirty = true;
        }
        ed_kui_anchor("tileset.grid");
        KlyWorld *w = kly_editor_world(ed);
        if (w) {
            double cs[3];
            ed_world_cell_size_of(w, cs);
            KlyTilesetError e = { 0 };
            if (!kly_tileset_check_grid(ts, cs, &e)) kui_text_error(KUI_ICON_WARNING " Doesn't fit %s's cells: %s", ed_world_key_of(w), e.msg);
        }
        kui_prop_label("Tags", "Names tiles carry; the Room tool asks for wall, doorway, floor, ceiling, air and outside");
        for (uint32_t t = 0; t < ts->tag_count; t++) {
            igPushID_Int((int)t);
            if (t) igSameLine(0, 6);
            igTextUnformatted(ts->tags[t], NULL);
            igSameLine(0, 2);
            if (igSmallButton("x")) {
                remove_tag(ts, t);
                p->dirty = true;
                igPopID();
                break;
            }
            igPopID();
        }
        kui_prop_label("Add tag", NULL);
        igSetNextItemWidth(140);
        bool enter = igInputText("##newtag", p->new_tag, sizeof p->new_tag, ImGuiInputTextFlags_EnterReturnsTrue, NULL, NULL);
        igSameLine(0, 4);
        if ((kui_button("Add##tag") || enter) && p->new_tag[0]) {
            if (kly_tileset_tag(ts, p->new_tag) < 0) snprintf(p->error, sizeof p->error, "At most %d tags", KLY_TILE_MAX_TAGS);
            p->new_tag[0] = 0;
            p->dirty = true;
        }
        kui_props_end();
    }
}

static void sockets(EdTsPanel *p, KlyTileset *ts) {
    static const char *hs[] = { "symmetric", "asymmetric" };
    static const int64_t hv[] = { KLY_SOCKET_SYMMETRIC, KLY_SOCKET_ASYMMETRIC };
    static const char *vs[] = { "all", "rot2", "mirror", "axis", "none" };
    static const int64_t vv[] = { KLY_SOCKET_SYM_ALL, KLY_SOCKET_SYM_ROT2, KLY_SOCKET_SYM_MIRROR, KLY_SOCKET_SYM_AXIS, KLY_SOCKET_SYM_NONE };
    ImGuiTableFlags tf = ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV;
    if (igBeginTable("sockets", 6, tf, ed_v2(0, 0), 0)) {
        igTableSetupColumn("Socket", 0, 2.0f, 0);
        igTableSetupColumn("Vertical", 0, 1.0f, 0);
        igTableSetupColumn("Symmetry", 0, 2.0f, 0);
        igTableSetupColumn("Self", 0, 0.8f, 0);
        igTableSetupColumn("Any", 0, 0.8f, 0);
        igTableSetupColumn("", 0, 0.6f, 0);
        igTableHeadersRow();
        for (uint32_t i = 0; i < ts->sockets.len; i++) {
            KlySocketDef *s = &ts->sockets.data[i];
            igPushID_Int((int)i);
            igTableNextRow(0, 0);
            igTableNextColumn();
            char nm[64];
            snprintf(nm, sizeof nm, "%s", s->name);
            igSetNextItemWidth(-1);
            if (igInputText("##name", nm, sizeof nm, 0, NULL, NULL) && nm[0]) {
                kly_free(s->name);
                s->name = kly_strdup(nm);
                p->dirty = true;
            }
            igTableNextColumn();
            bool vert = s->vertical;
            if (igCheckbox("##vert", &vert)) {
                s->vertical = vert;
                s->symmetry = vert ? KLY_SOCKET_SYM_ALL : KLY_SOCKET_SYMMETRIC;
                p->dirty = true;
            }
            igTableNextColumn();
            const char *const *names = vert ? vs : hs;
            const int64_t *vals = vert ? vv : hv;
            uint32_t n = vert ? 5 : 2;
            const char *cur = "";
            for (uint32_t k = 0; k < n; k++)
                if (vals[k] == s->symmetry) cur = names[k];
            igSetNextItemWidth(-1);
            if (igBeginCombo("##sym", cur, 0)) {
                for (uint32_t k = 0; k < n; k++)
                    if (igSelectable_Bool(names[k], vals[k] == s->symmetry, 0, ed_v2(0, 0))) s->symmetry = (uint8_t)vals[k], p->dirty = true;
                igEndCombo();
            }
            igTableNextColumn();
            p->dirty |= igCheckbox("##self", &s->self);
            igTableNextColumn();
            p->dirty |= igCheckbox("##any", &s->any);
            igTableNextColumn();
            bool removed = false;
            if (kui_icon_button(KUI_ICON_TRASH, "Remove the socket (not while a tile uses it)", false)) {
                if (remove_socket(ts, i, p->error, sizeof p->error)) p->dirty = true;
                removed = true;
            }
            igPopID();
            if (removed) break;
        }
        igEndTable();
    }
    igSetNextItemWidth(140);
    igInputText("##newsocket", p->new_socket, sizeof p->new_socket, 0, NULL, NULL);
    igSameLine(0, 4);
    if (kui_button("Add socket") && p->new_socket[0]) {
        kly_tileset_add_socket(ts, p->new_socket, false, KLY_SOCKET_SYMMETRIC);
        p->new_socket[0] = 0;
        p->dirty = true;
    }
    kui_text_dim("Compatible pairs (different sockets that may touch):");
    for (uint32_t i = 0; i < ts->compat.len; i++) {
        KlySocketPair q = ts->compat.data[i];
        if (q.a >= ts->sockets.len || q.b >= ts->sockets.len) continue;
        igPushID_Int((int)i + 4096);
        kui_text("%s  -  %s", ts->sockets.data[q.a].name, ts->sockets.data[q.b].name);
        igSameLine(0, 6);
        if (igSmallButton("x")) {
            for (uint32_t k = i + 1; k < ts->compat.len; k++) ts->compat.data[k - 1] = ts->compat.data[k];
            ts->compat.len--;
            p->dirty = true;
            igPopID();
            break;
        }
        igPopID();
    }
    for (int side = 0; side < 2; side++) {
        int32_t *v = side ? &p->pair_b : &p->pair_a;
        if (*v >= (int32_t)ts->sockets.len) *v = 0;
        if (side) igSameLine(0, 4);
        igSetNextItemWidth(110);
        char id[16];
        snprintf(id, sizeof id, "##pair%d", side);
        if (igBeginCombo(id, ts->sockets.len ? ts->sockets.data[*v].name : "", 0)) {
            for (uint32_t i = 0; i < ts->sockets.len; i++)
                if (igSelectable_Bool(ts->sockets.data[i].name, *v == (int32_t)i, 0, ed_v2(0, 0))) *v = (int32_t)i;
            igEndCombo();
        }
    }
    igSameLine(0, 4);
    if (kui_button("Add pair") && ts->sockets.len && p->pair_a != p->pair_b) {
        kly_tileset_add_compat(ts, (uint32_t)p->pair_a, (uint32_t)p->pair_b);
        p->dirty = true;
    }
}

static void tiles(KlyEditor *ed, EdTsPanel *p, KlyTileset *ts) {
    if (p->sel >= (int32_t)ts->tiles.len) p->sel = (int32_t)ts->tiles.len - 1;
    /* the list above (resizable), the selected tile's properties below */
    float row = igGetTextLineHeightWithSpacing();
    igBeginChild_Str("##tilelist", ed_v2(0, KLY_MIN(row * (float)(ts->tiles.len + 1), row * 9.0f)),
                     ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeY, 0);
    static const char *ln[] = { "S", "O", "T", "D" };
    for (uint32_t i = 0; i < ts->tiles.len; i++) {
        char lab[160];
        snprintf(lab, sizeof lab, "%s  %s##t%u", ln[ts->tiles.data[i].layer & 3], ts->tiles.data[i].name, i);
        if (kui_selectable(lab, p->sel == (int32_t)i)) p->sel = (int32_t)i;
        if (p->scroll_to_sel && p->sel == (int32_t)i) {
            igSetScrollHereY(0.5f);
            p->scroll_to_sel = false;
        }
        char an[160];
        snprintf(an, sizeof an, "tileset.tile.%s", ts->tiles.data[i].name);
        ed_kui_anchor(an);
    }
    igEndChild();
    if (kui_icon_button(KUI_ICON_PLUS, "Add a tile", false)) {
        add_tile(ts, p->sel >= 0 ? ts->tiles.data[p->sel].layer : 0);
        p->sel = (int32_t)ts->tiles.len - 1;
        p->dirty = true;
    }
    igSameLine(0, 2);
    if (kui_icon_button(KUI_ICON_COPY, "Duplicate the tile", false) && p->sel >= 0) {
        duplicate_tile(ts, (uint32_t)p->sel);
        p->sel = (int32_t)ts->tiles.len - 1;
        p->dirty = true;
    }
    igSameLine(0, 2);
    if (kui_icon_button(KUI_ICON_ARROW_UP, "Move up", false) && p->sel > 0) {
        swap_tiles(ts, (uint32_t)p->sel, (uint32_t)p->sel - 1);
        p->sel--;
        p->dirty = true;
    }
    igSameLine(0, 2);
    if (kui_icon_button(KUI_ICON_ARROW_DOWN, "Move down", false) && p->sel >= 0 && p->sel + 1 < (int32_t)ts->tiles.len) {
        swap_tiles(ts, (uint32_t)p->sel, (uint32_t)p->sel + 1);
        p->sel++;
        p->dirty = true;
    }
    igSameLine(0, 2);
    if (kui_icon_button(KUI_ICON_TRASH, "Remove the tile (placed ones are kept aside)", false) && p->sel >= 0 && ts->tiles.len > 1) {
        remove_tile(ts, (uint32_t)p->sel);
        p->sel = KLY_MIN(p->sel, (int32_t)ts->tiles.len - 1);
        p->dirty = true;
    }
    kui_separator();
    igBeginChild_Str("##tileprops", ed_v2(0, 0), 0, 0);
    if (p->sel >= 0 && (uint32_t)p->sel < ts->tiles.len) {
        igPushID_Int(p->sel);
        p->dirty |= tile_props(ed, ts, &ts->tiles.data[p->sel]);
        igPopID();
    }
    igEndChild();
}

void ed_tileset_panel(KlyEditor *ed, void *user) {
    (void)user;
    if (!ed->project) return;
    EdTsPanel *p = panel(ed);
    if (!p->open[0]) { /* the active world's, else the first */
        KlyEditorBuildStatus s = kly_editor_build_status(ed);
        if (!kly_editor_open_tileset(ed, s.tileset) && ed_build_tileset_count(ed))
            kly_editor_open_tileset(ed, ed_build_tileset_at(ed, 0, NULL)->name);
    }
    file_row(ed, p);
    const KlyTileset *cur = p->open[0] ? ed_build_tileset_named(ed, p->open, NULL) : NULL;
    if (!cur) {
        kui_text_dim("No tileset open: New makes one in tilesets/, Import copies one in.");
        return;
    }
    /* The draft follows the definition (undo, redo, another edit). */
    uint64_t h = def_hash(cur);
    if (!p->has_draft || (!p->dirty && h != p->draft_of)) {
        drop_draft(p);
        kly_tileset_copy(&p->draft, cur);
        p->has_draft = true;
        p->draft_of = h;
    }
    if (p->error[0]) kui_text_error(KUI_ICON_WARNING " %s", p->error);
    igBeginChild_Str("##tsbody", ed_v2(0, 0), 0, 0);
    if (igBeginTabBar("##tstabs", 0)) {
        if (igBeginTabItem("Tiles", NULL, 0)) {
            tiles(ed, p, &p->draft);
            igEndTabItem();
        }
        ed_kui_anchor("tileset.tab.tiles");
        if (igBeginTabItem("Sockets", NULL, 0)) {
            sockets(p, &p->draft);
            igEndTabItem();
        }
        ed_kui_anchor("tileset.tab.sockets");
        if (igBeginTabItem("Grid and tags", NULL, 0)) {
            grid_and_tags(ed, p, &p->draft);
            igEndTabItem();
        }
        ed_kui_anchor("tileset.tab.grid");
        igEndTabBar();
    }
    igEndChild();
    /* A gesture ended: commit the draft as one step. */
    if (p->dirty && !igIsAnyItemActive()) {
        char err[300] = "";
        KlyTileset d = p->draft;
        p->has_draft = false; /* the commit copies; the draft is rebuilt from the result */
        p->dirty = false;
        if (!ed_build_tileset_commit(ed, p->open, &d, "Edit tileset", err, sizeof err)) snprintf(p->error, sizeof p->error, "%s", err);
        else p->error[0] = 0;
        kly_tileset_free(&d);
    }
}
