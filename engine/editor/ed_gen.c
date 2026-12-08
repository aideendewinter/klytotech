/* Klytotech editor — zone generators.
 *
 * A generator is game-module code (kly/zonegen.h, registered through the
 * module API), so the editor never runs it itself: a child process (this
 * executable with --generate-child, or the host's play child with its
 * generate arguments) opens the project as a game would, builds and loads
 * its modules, runs the generators of one zone's cells exactly as the
 * game's streaming does (kly_runtime_generate_zone) and writes what they
 * made to a file. The editor then bakes it into the zone as one undo
 * step: the spawned objects become entities (their GUIDs, names and
 * poses), the tiles manual tiles of the Build panel. Baking again replaces
 * what an earlier bake of the zone put there (the same spawn GUIDs).
 *
 * The world's generator settings are its `generator` nodes, one per
 * generator the world uses (each registered for the whole world or a
 * region of cells; the runtime picks one per cell and reads the node with
 * its name): the name, the parameters the generator reads, and
 * `new-zones` (bake every zone the editor creates). Zone Settings marks a
 * zone as generated in the game (the zone's `generator` entry in the world
 * file) and bakes it.
 *
 * When a game module that registers generators reloads, the zones loaded
 * in the editor that hold a bake are baked again, one after another in the
 * background (ed_gen_modules_reloaded), each its own undo step. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "ed_ipc.h"
#include "kly/ecs.h"
#include "kly/editor_undo.h"
#include "kly/fs.h"
#include "kly/kdl.h"
#include "kly/log.h"
#include "kly/module.h"
#include "kly/runtime.h"
#include "kly/tiles.h"
#include "kly/world.h"
#include "kly/zonegen.h"

#include <stdio.h>
#include <stdlib.h>

#define GEN_SPAWN_SCAN_BLOCK 4096u /* spawn numbers an earlier bake may have used: scanned in blocks */
#define GEN_ROWS 16u         /* generators World Settings edits per world */

struct EdGen {
    EdProc *proc;
    char request[700], result[700];
    char world[KLY_WORLD_KEY_MAX + 1];
    KlyZoneKey zone;
    uint32_t version;     /* of the last bake */
    char params[GEN_ROWS][512]; /* World Settings' fields, per generator */
    char name[GEN_ROWS][64];
    char error[GEN_ROWS][160];  /* a refused row keeps its typed text, with why, until fixed */
    const KlyWorld *shown;
    uint32_t shown_count;
    /* zones to bake again (a generator module reloaded), in this world */
    EdZoneKeyVec rebake;
    char rebake_world[KLY_WORLD_KEY_MAX + 1];
    bool quiet;           /* the running bake is a rebake: no toast unless it fails */
};

static EdGen *gen_state(KlyEditor *ed) {
    if (!ed->gen) ed->gen = KLY_NEW(EdGen);
    return ed->gen;
}

void ed_gen_free(KlyEditor *ed) {
    EdGen *g = ed->gen;
    if (!g) return;
    if (g->proc) {
        ed_proc_kill(g->proc);
        ed_proc_free(g->proc);
    }
    kly_vec_free(&g->rebake);
    kly_free(g);
    ed->gen = NULL;
}

/* ---- the world's generator node ---- */

static const KlyKdlNode *gen_node(KlyWorld *w) { return w ? kly_kdl_child(&kly_world_extras(w)->root, "generator") : NULL; }

/* The world's i-th generator node (world-file order), NULL past the last. */
static const KlyKdlNode *gen_node_at(KlyWorld *w, uint32_t i) {
    if (!w) return NULL;
    kly_kdl_foreach_child(&kly_world_extras(w)->root, c) {
        if (strcmp(c->name, "generator") != 0) continue;
        if (i-- == 0) return c;
    }
    return NULL;
}

static uint32_t gen_count(KlyWorld *w) {
    uint32_t n = 0;
    while (gen_node_at(w, n)) n++;
    return n;
}

/* "a=1 b=#true c=\"x\"" from the node's properties other than name and new-zones. */
static void params_text(const KlyKdlNode *n, char *out, size_t cap) {
    out[0] = 0;
    if (!n) return;
    KlyKdlDoc d;
    kly_kdl_init(&d);
    KlyKdlNode *c = kly_kdl_add(&d, NULL, "p");
    for (const KlyKdlEntry *e = n->entries; e; e = e->next) {
        if (!e->key || !strcmp(e->key, "name") || !strcmp(e->key, "new-zones")) continue;
        KlyKdlValue v = e->value;
        if (v.type == KLY_KDL_STRING) v = kly_kdl_str(&d, v.s);
        kly_kdl_prop(&d, c, e->key, v);
    }
    KlyStrBuf sb = { 0 };
    kly_kdl_write(&d.root, &sb);
    const char *t = kly_sb_cstr(&sb);
    if (!strncmp(t, "p", 1)) t++;
    while (*t == ' ') t++;
    snprintf(out, cap, "%s", t);
    size_t l = strlen(out);
    while (l && (out[l - 1] == '\n' || out[l - 1] == ' ')) out[--l] = 0;
    kly_sb_free(&sb);
    kly_kdl_free(&d);
}

typedef struct NodeCmd {
    KlyEditor *ed;
    char world[KLY_WORLD_KEY_MAX + 1];
    char *before, *after; /* every generator node's text, NULL = none */
} NodeCmd;

/* Replaces the world's generator nodes by those of text (NULL: none), in
 * the place of the first one (else last). */
static void node_put(KlyEditor *ed, const char *world, const char *text) {
    KlyWorld *w = ed->project ? kly_project_world(ed->project, world) : NULL;
    if (!w) return;
    KlyKdlDoc d;
    kly_kdl_init(&d);
    if (text && !kly_kdl_parse(&d, kly_str(text))) {
        kly_kdl_free(&d);
        return;
    }
    kly_project_write_lock(ed->project);
    KlyKdlDoc *x = kly_world_extras(w), fresh;
    kly_kdl_init(&fresh);
    bool placed = false;
    kly_kdl_foreach_child(&x->root, c) {
        if (strcmp(c->name, "generator") != 0) {
            kly_kdl_copy_node(&fresh, NULL, c);
            continue;
        }
        if (!placed) kly_kdl_foreach_child(&d.root, n) kly_kdl_copy_node(&fresh, NULL, n);
        placed = true;
    }
    if (!placed) kly_kdl_foreach_child(&d.root, n) kly_kdl_copy_node(&fresh, NULL, n);
    kly_kdl_free(x);
    *x = fresh;
    kly_project_write_unlock(ed->project);
    kly_kdl_free(&d);
}

static void node_redo(void *data) {
    NodeCmd *c = data;
    node_put(c->ed, c->world, c->after);
}
static void node_undo(void *data) {
    NodeCmd *c = data;
    node_put(c->ed, c->world, c->before);
}
static void node_free(void *data) {
    NodeCmd *c = data;
    kly_free(c->before);
    kly_free(c->after);
    kly_free(c);
}

static char *node_text(const KlyKdlNode *n) {
    if (!n) return NULL;
    KlyKdlDoc d;
    kly_kdl_init(&d);
    kly_kdl_copy_node(&d, NULL, n);
    KlyStrBuf sb = { 0 };
    kly_kdl_write(&d.root, &sb);
    char *t = kly_strdup(kly_sb_cstr(&sb));
    kly_sb_free(&sb);
    kly_kdl_free(&d);
    return t;
}

/* Every generator node of the world as text, NULL when it has none. */
static char *nodes_text(KlyWorld *w) {
    if (!gen_node(w)) return NULL;
    KlyKdlDoc d;
    kly_kdl_init(&d);
    for (uint32_t i = 0; gen_node_at(w, i); i++) kly_kdl_copy_node(&d, NULL, gen_node_at(w, i));
    KlyStrBuf sb = { 0 };
    kly_kdl_write(&d.root, &sb);
    char *t = kly_strdup(kly_sb_cstr(&sb));
    kly_sb_free(&sb);
    kly_kdl_free(&d);
    return t;
}

/* Why the last change of a row was refused, kept for World Settings. */
static void refuse(KlyEditor *ed, char *why, size_t cap, const char *msg) {
    ed_toast(ed, "%s", msg);
    if (why) snprintf(why, cap, "%s", msg);
}

/* The generator node text for a row, NULL with an empty name; false
 * when the parameters don't parse. */
static bool row_text(KlyEditor *ed, const char *name, const char *params, bool new_zones, char **out, char *why,
                     size_t cap) {
    *out = NULL;
    if (name && name[0]) {
        KlyStrBuf sb = { 0 };
        kly_sb_appendf(&sb, "generator name=\"%s\"%s%s%s\n", name, new_zones ? " new-zones=#true" : "",
                       params && params[0] ? " " : "", params ? params : "");
        KlyKdlDoc d;
        kly_kdl_init(&d);
        bool ok = kly_kdl_parse(&d, kly_sb_str(&sb)) && kly_kdl_child(&d.root, "generator") &&
                  !kly_kdl_child(&d.root, "generator")->child_count && !kly_kdl_child(&d.root, "generator")->arg_count &&
                  !kly_kdl_child(&d.root, "generator")->next;
        kly_kdl_free(&d);
        if (!ok) {
            refuse(ed, why, cap, "Generator parameters must be name=value pairs, like pillars=12 size=32.0");
            kly_sb_free(&sb);
            return false;
        }
        *out = kly_strdup(kly_sb_cstr(&sb));
        kly_sb_free(&sb);
    }
    return true;
}

static bool push_nodes(KlyEditor *ed, KlyWorld *w, char *after) {
    NodeCmd *c = KLY_NEW(NodeCmd);
    c->ed = ed;
    snprintf(c->world, sizeof c->world, "%s", kly_world_key(w));
    c->before = nodes_text(w);
    c->after = after;
    if ((!c->before && !c->after) || (c->before && c->after && !strcmp(c->before, c->after))) {
        node_free(c);
        return true;
    }
    node_redo(c);
    kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = "Zone generator settings", .redo = node_redo, .undo = node_undo,
                                                   .free = node_free, .data = c });
    return true;
}

static bool set_generator_at(KlyEditor *ed, const char *world_key, uint32_t index, const char *name, const char *params,
                             bool new_zones, char *why, size_t cap) {
    KlyWorld *w = ed->project ? kly_project_world(ed->project, world_key) : NULL;
    uint32_t n = gen_count(w);
    if (!w || !ed->undo || index > n) return false;
    char *row = NULL;
    if (!row_text(ed, name, params, new_zones, &row, why, cap)) return false;
    for (uint32_t i = 0; row && i < n; i++) {
        const char *other = kly_kdl_as_str(kly_kdl_get_prop(gen_node_at(w, i), "name"), "");
        if (i != index && !strcmp(other, name)) {
            char msg[160];
            snprintf(msg, sizeof msg, "This world already has a generator named %s", name);
            refuse(ed, why, cap, msg);
            kly_free(row);
            return false;
        }
    }
    /* the nodes with this row replaced, added (index == count) or removed */
    KlyStrBuf sb = { 0 };
    for (uint32_t i = 0; i <= n; i++) {
        if (i == index) {
            if (row) kly_sb_append(&sb, kly_str(row));
            continue;
        }
        if (i == n) break;
        char *t = node_text(gen_node_at(w, i));
        kly_sb_append(&sb, kly_str(t));
        kly_free(t);
    }
    kly_free(row);
    char *after = sb.len ? kly_strdup(kly_sb_cstr(&sb)) : NULL;
    kly_sb_free(&sb);
    return push_nodes(ed, w, after);
}

bool kly_editor_world_set_generator_at(KlyEditor *ed, const char *world_key, uint32_t index, const char *name,
                                       const char *params, bool new_zones) {
    return set_generator_at(ed, world_key, index, name, params, new_zones, NULL, 0);
}

bool kly_editor_world_set_generator(KlyEditor *ed, const char *world_key, const char *name, const char *params, bool new_zones) {
    KlyWorld *w = ed->project ? kly_project_world(ed->project, world_key) : NULL;
    if (!w || !ed->undo) return false;
    if (!name || !name[0]) return push_nodes(ed, w, NULL); /* removes them all */
    uint32_t n = gen_count(w), at = n;
    for (uint32_t i = 0; i < n; i++)
        if (!strcmp(kly_kdl_as_str(kly_kdl_get_prop(gen_node_at(w, i), "name"), ""), name)) at = i;
    return kly_editor_world_set_generator_at(ed, world_key, at, name, params, new_zones);
}

uint32_t kly_editor_world_generator_count(KlyEditor *ed, const char *world_key) {
    return gen_count(ed->project ? kly_project_world(ed->project, world_key) : NULL);
}

/* ---- marking a zone generated ---- */

typedef struct MarkCmd {
    KlyEditor *ed;
    char world[KLY_WORLD_KEY_MAX + 1];
    KlyZoneKey zone;
    KlyZoneGenerator before, after;
} MarkCmd;

static void mark_apply(MarkCmd *c, KlyZoneGenerator g) {
    KlyWorld *w = c->ed->project ? kly_project_world(c->ed->project, c->world) : NULL;
    if (!w) return;
    kly_world_zone_set_generator(w, c->zone, g);
    ed_zones_mark_dirty(c->ed, c->zone);
}
static void mark_redo(void *d) { mark_apply(d, ((MarkCmd *)d)->after); }
static void mark_undo(void *d) { mark_apply(d, ((MarkCmd *)d)->before); }

bool kly_editor_zone_set_generated(KlyEditor *ed, KlyZoneKey zone, bool generated) {
    KlyWorld *w = ed->zones.world;
    KlyZoneKey k = w ? kly_world_zone_resolve(w, zone) : 0;
    if (!k || !ed->undo) return false;
    MarkCmd *c = KLY_NEW(MarkCmd);
    c->ed = ed;
    snprintf(c->world, sizeof c->world, "%s", kly_world_key(w));
    c->zone = k;
    c->before = kly_world_zone_generator(w, k);
    c->after = generated ? (KlyZoneGenerator){ true, kly_world_zone_seed(w, k), ed->gen ? ed->gen->version : 0 }
                         : (KlyZoneGenerator){ 0 };
    if (c->before.generated == c->after.generated) {
        kly_free(c);
        return true;
    }
    mark_redo(c);
    kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = generated ? "Generate zone in the game" : "Stop generating zone",
                                                   .redo = mark_redo, .undo = mark_undo, .free = kly_free, .data = c });
    return true;
}

/* ---- running a generator (the child) ---- */

static const KlyStaticModule *g_child_static;
static uint32_t g_child_static_count;

void kly_editor_gen_child_static_modules(const KlyStaticModule *mods, uint32_t count) {
    g_child_static = mods;
    g_child_static_count = count;
}

typedef struct TileOut {
    const KlyTileset *ts;
    KlyStrBuf *sb;
    uint32_t layer;
} TileOut;

static void tile_out(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell c) {
    TileOut *o = user;
    if (c.tile == KLY_TILE_NONE || !o->ts || c.tile >= o->ts->tiles.len) return;
    kly_sb_appendf(o->sb, "tile %d %d %d layer=%u name=\"%s\" xform=%u\n", x, y, z, layer, o->ts->tiles.data[c.tile].name,
                   (unsigned)c.xform);
}

int kly_editor_gen_child_main(const char *request_path) {
    KlyKdlDoc req;
    kly_kdl_init(&req);
    if (!kly_kdl_parse_file(&req, request_path)) {
        fprintf(stderr, "generate: can't read %s\n", request_path);
        return 2;
    }
    const KlyKdlNode *n = kly_kdl_child(&req.root, "generate");
    const char *project = n ? kly_kdl_as_str(kly_kdl_get_prop(n, "project"), NULL) : NULL;
    const char *world_key = n ? kly_kdl_as_str(kly_kdl_get_prop(n, "world"), NULL) : NULL;
    const char *out = n ? kly_kdl_as_str(kly_kdl_get_prop(n, "out"), NULL) : NULL;
    KlyZoneKey zone = n ? kly_kdl_as_uint(kly_kdl_get_prop(n, "zone"), 0) : 0;
    if (!project || !world_key || !out || !zone) {
        kly_kdl_free(&req);
        return 2;
    }
    KlyStrBuf sb = { 0 };
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = project, .workers = KLY_RUNTIME_NO_THREADS,
                                                          .settings_path = "", .build_modules = true,
                                                          .static_modules = g_child_static,
                                                          .static_module_count = g_child_static_count });
    /* linked-in modules the project doesn't list (tests) */
    for (uint32_t i = 0; rt && i < g_child_static_count; i++)
        if (!kly_module_host_find(kly_runtime_modules(rt), g_child_static[i].name))
            kly_module_host_open_static(kly_runtime_modules(rt), g_child_static[i].name, g_child_static[i].load,
                                        g_child_static[i].unload);
    int code = 1;
    KlyWorld *w = rt ? kly_runtime_world(rt, world_key) : NULL;
    if (w) {
        KlyTileGrid *grid = kly_tile_grid_create();
        KlyZoneSink sink;
        kly_zone_sink_init(&sink, grid);
        uint32_t version = 0;
        bool ok = kly_runtime_generate_zone(rt, w, zone, &sink, &version);
        const KlyKdlNode *tn = kly_kdl_child(&kly_world_extras(w)->root, "tileset");
        const char *tsn = tn ? kly_kdl_as_str(kly_kdl_get_arg(tn, 0), NULL) : NULL;
        const KlyTileset *ts = kly_runtime_tileset(rt, tsn ? tsn : "");
        kly_sb_appendf(&sb, "result ok=%s version=%u\n", ok ? "#true" : "#false", version);
        kly_vec_foreach(KlyZoneSpawn, sp, &sink.spawns) {
            kly_sb_appendf(&sb, "spawn id=%llu type=\"%s\" pos=\"%.9g %.9g %.9g\" rot=\"%.9g %.9g %.9g %.9g\"\n",
                           (unsigned long long)sp->id, sp->type ? sp->type : "", (double)sp->pos.x, (double)sp->pos.y,
                           (double)sp->pos.z, (double)sp->rot.x, (double)sp->rot.y, (double)sp->rot.z, (double)sp->rot.w);
        }
        KlyCellBox box;
        if (kly_tile_grid_bounds(grid, &box)) {
            TileOut to = { ts, &sb, 0 };
            kly_tile_grid_visit(grid, box, tile_out, &to);
        }
        kly_zone_sink_free(&sink);
        kly_tile_grid_destroy(grid);
        code = ok ? 0 : 3;
    } else {
        kly_sb_appendf(&sb, "result ok=#false error=\"%s\"\n", rt ? "no such world" : "the project didn't open");
    }
    kly_fs_write(out, kly_sb_cstr(&sb), sb.len);
    kly_sb_free(&sb);
    if (rt) kly_runtime_destroy(rt);
    kly_kdl_free(&req);
    return code;
}

/* ---- the editor's side ---- */

bool kly_editor_zone_generate(KlyEditor *ed, KlyZoneKey zone) {
    KlyWorld *w = ed->zones.world;
    KlyZoneKey k = w ? kly_world_zone_resolve(w, zone) : 0;
    if (!ed->project || !k) return false;
    EdGen *g = gen_state(ed);
    if (g->proc) {
        ed_toast(ed, "A generator is already running");
        return false;
    }
    const KlyKdlNode *gn = gen_node(w);
    if (!gn) {
        ed_toast(ed, "This world has no generator (World Settings > Generator)");
        return false;
    }
    KlyStrBuf dir = { 0 };
    kly_path_join(&dir, ed->root, ".klyto/generate");
    kly_fs_mkdirs(kly_sb_cstr(&dir));
    snprintf(g->request, sizeof g->request, "%s/request.kdl", kly_sb_cstr(&dir));
    snprintf(g->result, sizeof g->result, "%s/result.kdl", kly_sb_cstr(&dir));
    kly_sb_free(&dir);
    kly_fs_remove(g->result);
    KlyKdlDoc d;
    kly_kdl_init(&d);
    KlyKdlNode *n = kly_kdl_add(&d, NULL, "generate");
    kly_kdl_prop(&d, n, "project", kly_kdl_str(&d, ed->root));
    kly_kdl_prop(&d, n, "world", kly_kdl_str(&d, kly_world_key(w)));
    kly_kdl_prop(&d, n, "zone", kly_kdl_uint(k));
    kly_kdl_prop(&d, n, "out", kly_kdl_str(&d, g->result));
    bool wrote = kly_kdl_write_file(&d, g->request);
    kly_kdl_free(&d);
    /* the zone's unsaved edits: the child reads the files, so the whole
     * project is saved first (and the toast says so) */
    bool had_unsaved = ed_unsaved(ed, NULL, false) != 0;
    if (!wrote || !kly_editor_save(ed)) {
        ed_toast(ed, "Couldn't save the project for the generator");
        return false;
    }
    char exe[1024];
    if (ed->desc.play_child_exe) snprintf(exe, sizeof exe, "%s", ed->desc.play_child_exe);
    else if (!ed_self_exe(exe, sizeof exe)) exe[0] = 0;
    const char *argv[16];
    uint32_t na = 0;
    argv[na++] = exe;
    if (ed->desc.gen_child_arg_count) {
        for (uint32_t i = 0; i < ed->desc.gen_child_arg_count && na < 14; i++) argv[na++] = ed->desc.gen_child_args[i];
    } else {
        argv[na++] = "--generate-child";
        argv[na++] = g->request;
    }
    argv[na] = NULL;
    g->proc = exe[0] ? ed_proc_spawn(exe, argv, "KLY_GEN_REQUEST", g->request) : NULL;
    if (!g->proc) {
        ed_toast(ed, "Couldn't start the generator process");
        return false;
    }
    snprintf(g->world, sizeof g->world, "%s", kly_world_key(w));
    g->zone = k;
    if (had_unsaved)
        ed_toast(ed, KUI_ICON_GEAR " Saved the project for the generator; generating %s...", kly_world_zone_display_name(w, k));
    else if (!g->quiet)
        ed_toast(ed, KUI_ICON_GEAR " Generating %s...", kly_world_zone_display_name(w, k));
    return true;
}

bool kly_editor_generate_busy(const KlyEditor *ed) { return ed->gen && ed->gen->proc; }

/* The GUIDs of a zone's entities. */
static uint32_t zone_guids(KlyEditor *ed, KlyWorld *w, KlyZoneKey k, KlyMap *out) {
    uint32_t n = 0;
    KlyQueryDesc qd = { 0 };
    qd.terms[0] = (KlyTerm){ kly_pair(KLY_ID(InZone), kly_world_zone_entity(w, k)), KLY_ACCESS_NONE, KLY_OPER_AND };
    KlyQuery *q = kly_query_new(ed->ecs, &qd);
    for (KlyIter it = kly_query_iter(ed->ecs, q); kly_query_next(&it);)
        for (uint32_t i = 0; i < it.count; i++, n++) kly_map_set(out, kly_entity_guid(ed->ecs, it.entities[i]), 1);
    kly_query_free(ed->ecs, q);
    return n;
}

/* The GUIDs an earlier bake of the zone may have given its entities: spawn
 * numbers from 0, a block of GEN_SPAWN_SCAN_BLOCK at a time, at least
 * `count` of them (the zone's entities plus the new result's spawns), and
 * on past that while a block still matches an entity of the zone. A bake
 * that made N objects numbered them below N, so every one still in the
 * zone is found, however many the generator makes: there is no fixed
 * limit. */
static void ids_of(KlyEditor *ed, KlyWorld *w, KlyZoneKey k, uint64_t count, KlyMap *out) {
    KlyMap have = { 0 };
    count += zone_guids(ed, w, k, &have);
    uint64_t seed = kly_wfc_zone_seed(kly_world_seed(w), k);
    bool hit = true;
    for (uint64_t i = 0; i < count || hit;) {
        hit = false;
        for (uint64_t end = i + GEN_SPAWN_SCAN_BLOCK; i < end; i++) {
            uint64_t id = kly_zone_spawn_id(seed, i);
            kly_map_set(out, id, 1);
            hit |= kly_map_has(&have, id);
        }
    }
    kly_map_free(&have);
}

static bool apply_result(KlyEditor *ed, EdGen *g) {
    KlyWorld *w = ed->project ? kly_project_world(ed->project, g->world) : NULL;
    KlyZoneKey k = w ? kly_world_zone_resolve(w, g->zone) : 0;
    KlyKdlDoc d;
    kly_kdl_init(&d);
    if (!w || !k || !kly_kdl_parse_file(&d, g->result)) {
        kly_kdl_free(&d);
        ed_toast(ed, "The generator wrote no result (see the log)");
        return false;
    }
    const KlyKdlNode *r = kly_kdl_child(&d.root, "result");
    if (!r || !kly_kdl_as_bool(kly_kdl_get_prop(r, "ok"), false)) {
        const char *e = r ? kly_kdl_as_str(kly_kdl_get_prop(r, "error"), NULL) : NULL;
        ed_toast(ed, "The generator failed%s%s (or none is registered for this world)", e ? ": " : "", e ? e : "");
        kly_kdl_free(&d);
        return false;
    }
    g->version = (uint32_t)kly_kdl_as_int(kly_kdl_get_prop(r, "version"), 0);
    if (w != ed->zones.world) {
        ed_toast(ed, "Open the zone's world to bake what the generator made");
        kly_kdl_free(&d);
        return false;
    }
    ed_zones_hold(ed, k);
    KlyEcs *ecs = ed->ecs;
    KlyEntity zone_e = kly_world_zone_entity(w, k);
    KlyMap old = { 0 };
    uint64_t spawns = 0;
    kly_kdl_foreach_child(&d.root, n) {
        if (strcmp(n->name, "spawn") != 0) continue;
        uint64_t id = kly_kdl_as_uint(kly_kdl_get_prop(n, "id"), 0);
        if (id) kly_map_set(&old, id, 1); /* the same spawn, baked before */
        spawns++;
    }
    ids_of(ed, w, k, spawns, &old);
    kly_undo_begin(ed->undo, "Generate zone");
    /* what an earlier bake put here */
    KlyVec(KlyEntity) gone = { 0 };
    KlyQueryDesc qd = { 0 };
    qd.terms[0] = (KlyTerm){ kly_pair(KLY_ID(InZone), zone_e), KLY_ACCESS_NONE, KLY_OPER_AND };
    KlyQuery *q = kly_query_new(ecs, &qd);
    for (KlyIter it = kly_query_iter(ecs, q); kly_query_next(&it);)
        for (uint32_t i = 0; i < it.count; i++)
            if (kly_map_has(&old, kly_entity_guid(ecs, it.entities[i]))) kly_vec_push(&gone, it.entities[i]);
    kly_query_free(ecs, q);
    kly_vec_foreach(KlyEntity, e, &gone) if (kly_entity_alive(ecs, *e)) kly_undo_delete_entity(ed->undo, *e);
    kly_vec_free(&gone);
    kly_map_free(&old);
    uint32_t spawned = 0, tiles = 0;
    KlyTileGrid *grid = kly_tile_grid_create();
    const KlyTileset *ts = ed_build_tileset(ed, w);
    kly_kdl_foreach_child(&d.root, n) {
        if (!strcmp(n->name, "spawn")) {
            uint64_t id = kly_kdl_as_uint(kly_kdl_get_prop(n, "id"), 0);
            if (!id || kly_entity_by_guid(ecs, id)) continue;
            float p[3] = { 0 }, rq[4] = { 0, 0, 0, 1 };
            sscanf(kly_kdl_as_str(kly_kdl_get_prop(n, "pos"), ""), "%f %f %f", &p[0], &p[1], &p[2]);
            sscanf(kly_kdl_as_str(kly_kdl_get_prop(n, "rot"), ""), "%f %f %f %f", &rq[0], &rq[1], &rq[2], &rq[3]);
            KlyEntity e = kly_entity_new(ecs);
            kly_entity_set_guid(ecs, e, id);
            const char *type = kly_kdl_as_str(kly_kdl_get_prop(n, "type"), "");
            if (type[0]) kly_entity_set_name(ecs, e, type);
            kly_set(ecs, e, KlyTransform, { .pos = kly_v3(p[0], p[1], p[2]), .rot = { rq[0], rq[1], rq[2], rq[3] }, .scale = kly_v3(1, 1, 1) });
            kly_add_id(ecs, e, kly_pair(KLY_ID(InZone), zone_e));
            kly_undo_record_created(ed->undo, e);
            spawned++;
        } else if (!strcmp(n->name, "tile") && ts) {
            int32_t t = kly_tileset_find_tile(ts, kly_kdl_as_str(kly_kdl_get_prop(n, "name"), ""));
            if (t < 0) continue;
            int32_t x = (int32_t)kly_kdl_as_int(kly_kdl_get_arg(n, 0), 0), y = (int32_t)kly_kdl_as_int(kly_kdl_get_arg(n, 1), 0),
                    z = (int32_t)kly_kdl_as_int(kly_kdl_get_arg(n, 2), 0);
            uint32_t layer = (uint32_t)kly_kdl_as_int(kly_kdl_get_prop(n, "layer"), 0);
            kly_tile_grid_set(grid, x, y, z, layer,
                              kly_tile_cell((uint16_t)t, (uint8_t)kly_kdl_as_int(kly_kdl_get_prop(n, "xform"), 0)));
            tiles++;
        }
    }
    if (tiles) ed_build_place_grid(ed, w, grid);
    kly_tile_grid_destroy(grid);
    kly_undo_end(ed->undo);
    kly_kdl_free(&d);
    ed_zones_mark_dirty(ed, k);
    if (!g->quiet)
        ed_toast(ed, KUI_ICON_GEAR " Generated %u object%s and %u tile%s in %s", spawned, spawned == 1 ? "" : "s", tiles,
                 tiles == 1 ? "" : "s", kly_world_zone_display_name(w, k));
    return true;
}

static bool gen_finish(KlyEditor *ed, int code) {
    EdGen *g = ed->gen;
    ed_proc_free(g->proc);
    g->proc = NULL;
    if (code != 0 && code != 3) kly_log_warn("editor: the generator process exited with %d", code);
    bool ok = apply_result(ed, g);
    if (g->quiet && !g->rebake.len && ok) ed_toast(ed, KUI_ICON_GEAR " Generated zones baked again");
    g->quiet = false;
    return ok;
}

/* Does the loaded zone hold what a bake put there? */
static bool holds_bake(KlyEditor *ed, KlyWorld *w, KlyZoneKey k) {
    KlyMap ids = { 0 };
    ids_of(ed, w, k, 0, &ids);
    bool found = false;
    KlyQueryDesc qd = { 0 };
    qd.terms[0] = (KlyTerm){ kly_pair(KLY_ID(InZone), kly_world_zone_entity(w, k)), KLY_ACCESS_NONE, KLY_OPER_AND };
    KlyQuery *q = kly_query_new(ed->ecs, &qd);
    for (KlyIter it = kly_query_iter(ed->ecs, q); !found && kly_query_next(&it);)
        for (uint32_t i = 0; i < it.count && !found; i++) found = kly_map_has(&ids, kly_entity_guid(ed->ecs, it.entities[i]));
    kly_query_free(ed->ecs, q);
    kly_map_free(&ids);
    return found;
}

void ed_gen_modules_reloaded(KlyEditor *ed) {
    KlyWorld *w = ed->zones.world;
    if (!ed->project || !w || !gen_node(w)) return;
    EdGen *g = gen_state(ed);
    if (strcmp(g->rebake_world, kly_world_key(w)) != 0) kly_vec_clear(&g->rebake);
    snprintf(g->rebake_world, sizeof g->rebake_world, "%s", kly_world_key(w));
    /* the zone being edited first, then the others in key order */
    EdZoneKeyVec keys = { 0 };
    if (ed_zones_find(ed, ed->zones.active)) kly_vec_push(&keys, ed->zones.active);
    kly_vec_foreach(EdResident, r, &ed->zones.resident)
        if (r->key != ed->zones.active && !r->foreign) kly_vec_push(&keys, r->key);
    kly_vec_foreach(KlyZoneKey, k, &keys) {
        EdResident *r = ed_zones_find(ed, *k);
        if (!r || !r->loaded || r->foreign || !holds_bake(ed, w, *k)) continue;
        bool have = false;
        kly_vec_foreach(KlyZoneKey, q, &g->rebake) have |= *q == *k;
        if (!have) kly_vec_push(&g->rebake, *k);
    }
    kly_vec_free(&keys);
    if (g->rebake.len) ed_toast(ed, KUI_ICON_GEAR " A zone generator changed: baking %u zone%s again (saves the project)",
                                g->rebake.len, g->rebake.len == 1 ? "" : "s");
}

uint32_t kly_editor_generate_queued(const KlyEditor *ed) { return ed->gen ? ed->gen->rebake.len : 0; }

void ed_gen_update(KlyEditor *ed) {
    EdGen *g = ed->gen;
    int code = 0;
    if (g && g->proc && ed_proc_poll(g->proc, &code)) gen_finish(ed, code);
    /* the next zone to bake again, in the world it was queued for */
    if (g && !g->proc && g->rebake.len && !ed_play_running(ed)) {
        KlyZoneKey k = g->rebake.data[0];
        kly_vec_remove_at(&g->rebake, 0);
        if (!ed->zones.world || strcmp(g->rebake_world, kly_world_key(ed->zones.world)) != 0) {
            kly_vec_clear(&g->rebake);
            return;
        }
        g->quiet = true;
        if (!kly_editor_zone_generate(ed, k)) g->quiet = false;
    }
}

bool kly_editor_generate_wait(KlyEditor *ed, uint32_t timeout_ms) {
    EdGen *g = ed->gen;
    int code = 0;
    if (!g || !g->proc) return false;
    if (!ed_proc_wait(g->proc, timeout_ms, &code)) return false;
    return gen_finish(ed, code);
}

/* A zone the editor just created, in a world whose generator bakes new zones. */
void ed_gen_zone_created(KlyEditor *ed, KlyZoneKey zone) {
    bool any = false;
    for (uint32_t i = 0; gen_node_at(ed->zones.world, i); i++)
        any |= kly_kdl_as_bool(kly_kdl_get_prop(gen_node_at(ed->zones.world, i), "new-zones"), false);
    if (any && !kly_editor_generate_busy(ed)) kly_editor_zone_generate(ed, zone);
}

/* ---- panels ---- */

void ed_gen_world_settings(KlyEditor *ed, KlyWorld *w) {
    if (!kui_component_header("Generators", KUI_ICON_GEAR, NULL)) return;
    EdGen *g = gen_state(ed);
    uint32_t n = gen_count(w);
    if (g->shown != w || g->shown_count != n) memset(g->error, 0, sizeof g->error); /* rows moved */
    if (g->shown != w || g->shown_count != n || !igIsAnyItemActive()) {
        for (uint32_t i = 0; i < GEN_ROWS; i++) {
            if (g->error[i][0]) continue; /* keeps what was typed */
            const KlyKdlNode *gn = gen_node_at(w, i);
            snprintf(g->name[i], sizeof g->name[i], "%s", gn ? kly_kdl_as_str(kly_kdl_get_prop(gn, "name"), "") : "");
            params_text(gn, g->params[i], sizeof g->params[i]);
        }
        g->shown = w;
        g->shown_count = n;
    }
    kui_text_dim("Game modules' zone generators: the game runs the one registered for a zone's cells when the zone is "
                 "marked generated; Generate in Zone Settings bakes a zone. One entry per generator the world uses.");
    /* one row per generator, and an empty one to add the next */
    for (uint32_t i = 0; i <= n && i < GEN_ROWS; i++) {
        const KlyKdlNode *gn = gen_node_at(w, i);
        bool new_zones = gn && kly_kdl_as_bool(kly_kdl_get_prop(gn, "new-zones"), false);
        igPushID_Int((int)i);
        if (kui_props_begin("generator")) {
            kui_prop_text(gn ? "Name" : "Add generator", g->name[i], sizeof g->name[i]);
            bool done = igIsItemDeactivatedAfterEdit();
            if (!i) ed_kui_anchor("generator.name");
            bool nz = new_zones;
            if (gn) {
                kui_prop_text("Parameters", g->params[i], sizeof g->params[i]);
                done |= igIsItemDeactivatedAfterEdit();
                if (!i) ed_kui_anchor("generator.params");
                if (kui_prop_bool("Generate new zones", &nz)) done = true;
            }
            kui_props_end();
            if (done && (gn || g->name[i][0])) {
                if (set_generator_at(ed, kly_world_key(w), i, g->name[i], gn ? g->params[i] : "", nz, g->error[i],
                                     sizeof g->error[i]))
                    g->error[i][0] = 0;
            }
            if (g->error[i][0]) {
                igPushTextWrapPos(0);
                kui_text_error(KUI_ICON_ERROR " %s", g->error[i]);
                igPopTextWrapPos();
                if (!i) ed_kui_anchor("generator.error");
                if (kui_button(KUI_ICON_UNDO " Revert")) g->error[i][0] = 0; /* back to the world's values */
                if (!i) ed_kui_anchor("generator.revert");
            }
        }
        if (gn && kui_button(KUI_ICON_TRASH " Remove")) kly_editor_world_set_generator_at(ed, kly_world_key(w), i, "", "", false);
        igPopID();
        if (gn) igSeparator();
    }
    const KlyModuleHost *mh = ed_modules_host(ed);
    uint32_t nreg = mh ? kly_module_host_generator_count(mh) : 0;
    if (nreg) {
        KlyStrBuf sb = { 0 };
        for (uint32_t i = 0; i < nreg; i++) kly_sb_appendf(&sb, "%s%s", i ? ", " : "", kly_module_host_generator_name(mh, i));
        kui_text_dim("The game modules register: %s", kly_sb_cstr(&sb));
        kly_sb_free(&sb);
    }
}

const char *ed_gen_params_text(const KlyEditor *ed, uint32_t row) {
    return ed->gen && row < GEN_ROWS ? ed->gen->params[row] : "";
}

void ed_gen_zone_settings(KlyEditor *ed) {
    KlyWorld *w = ed->zones.world;
    KlyZoneKey z = ed->zones.active;
    if (!w || ed->zones.implicit || !gen_node(w)) return;
    bool generated = kly_world_zone_generator(w, z).generated;
    if (kui_props_begin("zonegen")) {
        if (kui_prop_bool("Generated in the game", &generated)) kly_editor_zone_set_generated(ed, z, generated);
        kui_props_end();
    }
    ed_kui_anchor("zone.generated");
    bool busy = kly_editor_generate_busy(ed);
    if (busy) igBeginDisabled(true);
    if (kui_button(KUI_ICON_GEAR " Generate")) kly_editor_zone_generate(ed, z);
    if (busy) igEndDisabled();
    ed_kui_anchor("zone.generate");
    if (igIsItemHovered(0))
        igSetTooltip("Saves the whole project, then runs the world's generator for this zone and bakes what it makes into "
                     "the zone (one undo step)");
    kui_text_dim("Generate saves the project first: the generator reads the saved files.");
}
