/* The walkthrough, "Jac's First Session" (docs/manual/walkthrough/), done
 * in the editor from start to end: a new project with the bundled starter
 * content, then every chapter's steps through the editor's API (what its
 * panels, menus and buttons call), in chapter order, saving as the reader
 * does. The result is compared with examples/jac, the project the
 * walkthrough promises to rebuild, then played for a few ticks and built
 * for this system with Build Game, and the built game is run headless.
 *
 * What is compared:
 *   - byte for byte: project.kproj, input.kdl, .gitignore, the three
 *     .kworld files (grid, tileset, environment, terrain layers and foliage
 *     types, zones and their names), the Main zones' tiles (the rooms),
 *     jac.kchar, ui/hud.kui and the scripts;
 *   - parsed, with new GUIDs mapped to the example's: every entity the
 *     walkthrough makes (it must be in the example's zone with the same
 *     components and values), links.klinks, the effect, the clips, the
 *     spline, the timeline, the materials and the two graphs the
 *     walkthrough builds node by node (node types, settings and links;
 *     ids and canvas positions aside).
 * Intended differences (the walkthrough says so too): the terrain's
 * heights and paint and the scattered foliage are the reader's own; the
 * example has more furniture (and the art packs' props), a swing door, and
 * and asset and entity GUIDs are new.
 *
 * Play and Build Game run this executable again as their child process
 * (the entries "play_child_entry" and "build_child_entry"). */
#include "test_editor_util.h"
#include "runtime_fixtures.h"

#include "../engine/editor/ed_internal.h"
#include "kly/anim.h"
#include "kly/anim_graph.h"
#include "kly/assets.h"
#include "kly/camera.h"
#include "kly/character.h"
#include "kly/ecs.h"
#include "kly/editor_anim.h"
#include "kly/editor_code.h"
#include "kly/editor_ext.h"
#include "kly/editor_links.h"
#include "kly/editor_modules.h"
#include "kly/editor_play.h"
#include "kly/editor_shader.h"
#include "kly/editor_ui.h"
#include "kly/editor_undo.h"
#include "kly/gamebuild.h"
#include "kly/graph.h"
#include "kly/kdl.h"
#include "kly/module.h"
#include "kly/physics.h"
#include "kly/portal.h"
#include "kly/reflect.h"
#include "kly/render.h"
#include "kly/serial.h"
#include "kly/shift_fx.h"
#include "kly/terrain.h"
#include "kly/timeline.h"
#include "kly/world.h"

#include "kly/thread.h"

#include <math.h>
#include <stdlib.h>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

#define REQUIRE0(cond)                                                    \
    do {                                                                  \
        if (!(cond)) {                                                    \
            kly_test_fail(__FILE__, __LINE__, "required: %s", #cond);     \
            return 0;                                                     \
        }                                                                 \
    } while (0)

static double now_s(void) { return (double)kly_time_ns() / 1e9; }

/* ---- the child processes of Play and Build Game ---- */

KLY_TEST(play_child_entry) {
    const char *shm = getenv("KLY_PLAY_SHM");
    if (!shm) return; /* not a child */
    int code = kly_editor_play_child_main(shm);
    fflush(stderr);
    _exit(code);
}

KLY_TEST(build_child_entry) {
    const char *env = getenv("KLY_BUILD_ARGS");
    if (!env) return; /* not a child */
    char *copy = kly_strdup(env);
    char *argv[32] = { "klyto-build" };
    int argc = 1;
    for (char *s = copy; s && *s && argc < 31;) {
        char *nl = strchr(s, '\n');
        if (nl) *nl = 0;
        argv[argc++] = s;
        s = nl ? nl + 1 : NULL;
    }
    int code = kly_game_build_main(argc, argv);
    fflush(stdout);
    fflush(stderr);
    _exit(code);
}

/* ---- the session ---- */

#define MAX_MAP 64
#define MODULE_WAIT_MS 600000u
#define PLAY_WAIT_MS 300000u

typedef struct Tut {
    EdT t;
    KlyEcs *ecs;
    char root[700], ex[600], packs[700];
    /* new GUIDs (assets and entities) and the example's for them */
    uint64_t mine[MAX_MAP], theirs[MAX_MAP];
    uint32_t nmap;
    uint64_t greeter, main_camera, intro_camera, portal_hall, portal_meadow, death_zone, pond;
} Tut;

static char *read_rel(const char *root, const char *rel) {
    size_t n;
    return rf_read_rel(root, rel, &n);
}

static void map_guid(Tut *u, uint64_t mine, uint64_t theirs) {
    KLY_CHECK(u->nmap < MAX_MAP);
    KLY_EXPECT(mine != 0 && theirs != 0);
    u->mine[u->nmap] = mine;
    u->theirs[u->nmap++] = theirs;
}

static uint64_t mapped(const Tut *u, uint64_t g) {
    for (uint32_t i = 0; i < u->nmap; i++)
        if (u->mine[i] == g) return u->theirs[i];
    return g;
}

/* An asset's GUID in the example (from its .kmeta) and in the project. */
static uint64_t example_asset(const Tut *u, const char *rel) {
    char meta[300];
    snprintf(meta, sizeof meta, "assets/%s.kmeta", rel);
    char *s = read_rel(u->ex, meta);
    const char *g = s ? strstr(s, "guid=") : NULL;
    uint64_t v = g ? strtoull(g + 5, NULL, 10) : 0;
    kly_free(s);
    return v;
}

static uint64_t asset(Tut *u, const char *rel) {
    kly_editor_assets_wait(u->t.ed);
    return kly_assets_find(kly_editor_assets(u->t.ed), rel);
}

static void map_asset(Tut *u, const char *rel) {
    uint64_t mine = asset(u, rel), theirs = example_asset(u, rel);
    if (!mine || !theirs) fprintf(stderr, "    no GUID for %s (mine %llu, example %llu)\n", rel, (unsigned long long)mine,
                                  (unsigned long long)theirs);
    map_guid(u, mine, theirs);
}

/* An entity's GUID in an example zone file, by name. */
static uint64_t example_entity(const Tut *u, const char *zone_rel, const char *name) {
    char *s = read_rel(u->ex, zone_rel);
    char want[160];
    snprintf(want, sizeof want, "KlyName name=\"%s\"", name);
    const char *p = s ? strstr(s, want) : NULL;
    uint64_t g = 0;
    if (p) {
        const char *e = p;
        while (e > s && strncmp(e, "entity ", 7) != 0) e--;
        g = strtoull(e + 7, NULL, 10);
    }
    kly_free(s);
    return g;
}

static uint64_t guid_of(Tut *u, KlyEntity e) { return kly_entity_guid(u->ecs, e); }

/* ---- editor actions the panels do ---- */

static void frames(Tut *u, int n) { edt_frames(&u->t, n); }

/* The Inspector's name field. */
static void rename_entity(Tut *u, KlyEntity e, const char *name) {
    const char *now = kly_entity_name(u->ecs, e);
    if (now && strcmp(now, name) == 0) return; /* the model's name already */
    KlyUndoStack *undo = kly_editor_undo_stack(u->t.ed);
    if (!kly_has(u->ecs, e, KlyName)) kly_entity_set_name(u->ecs, e, "");
    kly_undo_capture(undo, e, KLY_ID(KlyName));
    kly_entity_set_name(u->ecs, e, name);
    KLY_EXPECT(kly_undo_commit(undo, e, KLY_ID(KlyName), "Rename"));
}

/* The Inspector on one component: Add Component when the entity lacks it,
 * then its fields as written in a zone file ("KlyLight type=0 ... { color
 * ...; }"), each one as typed into its field (one undo step). */
static void inspect(Tut *u, KlyEntity e, const char *kdl) {
    KlyKdlDoc d;
    kly_kdl_init(&d);
    KLY_REQUIRE(kly_kdl_parse(&d, kly_str(kdl)));
    const KlyKdlNode *n = d.root.first_child;
    KLY_REQUIRE(n);
    KlyId id = kly_component_lookup(u->ecs, n->name);
    if (!id) fprintf(stderr, "    no component %s\n", n->name);
    KLY_REQUIRE(id);
    KlyUndoStack *undo = kly_editor_undo_stack(u->t.ed);
    if (!kly_has_id(u->ecs, e, id)) KLY_REQUIRE(kly_undo_add_component(undo, e, id, NULL));
    KLY_REQUIRE(kly_undo_capture(undo, e, id));
    KlySerialCtx ctx = kly_serial_ctx(kly_ecs_types(u->ecs));
    KLY_EXPECT(kly_serial_read_kdl(&ctx, (KlyTypeId)id, kly_get_mut_id(u->ecs, e, id), n));
    kly_undo_commit(undo, e, id, "Edit component");
    ed_zones_mark_dirty(u->t.ed, ed_entity_zone(u->t.ed, e));
    kly_kdl_free(&d);
}

static void transform(Tut *u, KlyEntity e, KlyVec3 pos, float yaw_deg, float scale) {
    char kdl[300];
    KlyQuat q = kly_quat_axis_angle(kly_v3(0, 1, 0), yaw_deg * KLY_PI / 180.0f);
    snprintf(kdl, sizeof kdl, "KlyTransform { pos %.4f %.4f %.4f; rot %.8f %.8f %.8f %.8f; scale %.4f %.4f %.4f; }", pos.x,
             pos.y, pos.z, q.x, q.y, q.z, q.w, scale, scale, scale);
    inspect(u, e, kdl);
}

/* Drag a model from the Assets panel into the viewport, then set its
 * Transform in the Inspector. */
static KlyEntity drop(Tut *u, const char *model, const char *name, KlyVec3 pos, float yaw_deg, float scale) {
    uint64_t g = asset(u, model);
    if (!g) fprintf(stderr, "    no asset %s\n", model);
    REQUIRE0(g);
    KlyEntity e = kly_editor_place_asset(u->t.ed, g, pos);
    REQUIRE0(e);
    if (name) rename_entity(u, e, name);
    transform(u, e, pos, yaw_deg, scale);
    return e;
}

/* Zone Map: double-click a cell; Zone Settings: Create zone, Display name. */
static void zone(Tut *u, const char *world, int x, int z, const char *name) {
    KLY_REQUIRE(kly_editor_set_active_zone(u->t.ed, world, kly_iv3(x, 0, z)));
    KlyZoneKey key = ed_zones_materialize_active(u->t.ed);
    if (!key) key = u->t.ed->zones.active;
    KLY_REQUIRE(key);
    if (name) {
        kly_world_zone_set_display_name(kly_editor_world(u->t.ed), key, name);
        ed_zones_mark_dirty(u->t.ed, key);
    }
}

static KlyEditorWorldDesc world_desc(const char *key, uint64_t seed, KlyIVec3 cell, float overlap, const char *tileset) {
    KlyEditorWorldDesc d;
    kly_editor_world_desc_default(&d);
    d.key = key;
    d.name = key;
    d.seed = seed;
    d.cell_size = cell;
    d.overlap_m = overlap;
    d.tileset = tileset;
    return d;
}

/* The Environment panel's fields (the afternoon of both Main and Outdoors). */
static KlyEnvironmentDesc afternoon(float exposure, KlyVec3 ground) {
    KlyEnvironmentDesc e;
    kly_environment_default(&e);
    e.exposure = exposure;
    e.sky.time_of_day = 16.0f;
    e.sky.sun_azimuth = 20.0f;
    e.sky.sun_elevation = 55.0f;
    e.sky.turbidity = 2.8f;
    e.sky.sun_intensity = 1.0f;
    e.sky.ambient = 0.7f;
    e.sky.sun_direction = kly_v3(0.35f, 1.0f, 0.55f);
    e.sky.sun_tint = e.sky.zenith_tint = e.sky.horizon_tint = kly_v3(1, 1, 1);
    e.sky.ground_albedo = ground;
    e.sky.cloud_coverage = 0.32f;
    e.sky.cloud_scale = 0.75f;
    e.sky.cloud_speed = 6.0f;
    e.sky.cloud_direction = 30.0f;
    e.grading = true;
    e.grade.saturation = 1.06f;
    e.grade.contrast = 0.9f;
    e.grade.temperature = 0.12f;
    e.grade.tint = 0.02f;
    e.grade.lut_strength = 1.0f;
    e.grade.lift = kly_v3(0.012f, 0.01f, 0.016f);
    e.grade.gamma = kly_v3(1, 1, 1);
    e.grade.gain = kly_v3(1.0f, 0.99f, 0.97f);
    return e;
}

/* Graph panel: the Inspector on a node's settings, as the file writes them. */
static void node_props(Tut *u, KlyGraph *g, KlyGraphId id, const char *kdl) {
    KlyGraphNode n;
    KLY_REQUIRE(kly_graph_node(g, id, &n));
    KLY_REQUIRE(n.props_type);
    KlyTypeRegistry *types = u->t.ed->graph_types;
    const KlyTypeDesc *td = kly_types_get(types, n.props_type);
    KLY_REQUIRE(td);
    void *buf = kly_alloc(td->size ? td->size : 1);
    memset(buf, 0, td->size ? td->size : 1);
    kly_value_init(types, n.props_type, buf, 1);
    kly_value_copy(types, n.props_type, buf, n.props, 1);
    KlyKdlDoc d;
    kly_kdl_init(&d);
    KLY_REQUIRE(kly_kdl_parse(&d, kly_str(kdl)));
    KlySerialCtx ctx = kly_serial_ctx(types);
    KLY_EXPECT(kly_serial_read_kdl(&ctx, n.props_type, buf, d.root.first_child));
    KLY_EXPECT(kly_graph_set_props(g, id, buf));
    kly_kdl_free(&d);
    kly_value_fini(types, n.props_type, buf, 1);
    kly_free(buf);
}

/* Add node search (right-click the canvas), then its settings. */
static KlyGraphId add_node(Tut *u, KlyGraph *g, const char *type, float x, float y, const char *props) {
    KlyGraphId id = kly_graph_add_node(g, type, kly_v2(x, y));
    if (!id) fprintf(stderr, "    no node type %s\n", type);
    REQUIRE0(id);
    if (props) node_props(u, g, id, props);
    return id;
}

/* Drag from an output pin to an input pin. */
static void wire(KlyGraph *g, KlyGraphId from, const char *out, KlyGraphId to, const char *in) {
    KlyGraphConnectResult r = kly_graph_connect(g, from, out, to, in, NULL);
    if (r != KLY_GRAPH_CONNECTED) fprintf(stderr, "    %u.%s -> %u.%s: %d\n", from, out, to, in, (int)r);
    KLY_EXPECT(r == KLY_GRAPH_CONNECTED);
}

/* ---- comparisons ---- */

static bool same_file(Tut *u, const char *rel) {
    char *a = read_rel(u->root, rel), *b = read_rel(u->ex, rel);
    bool same = a && b && strcmp(a, b) == 0;
    if (!same) {
        /* the first line that differs */
        const char *x = a ? a : "", *y = b ? b : "";
        int line = 1;
        while (*x && *x == *y) line += *x == '\n', x++, y++;
        while (x > (a ? a : "") && x[-1] != '\n') x--, y--;
        fprintf(stderr, "    %s differs from the example's at line %d:%s\n    mine:    %.*s\n    example: %.*s\n", rel, line,
                a ? "" : " (mine is missing)", (int)strcspn(x, "\n"), x, (int)strcspn(y, "\n"), y);
    }
    kly_free(a);
    kly_free(b);
    return same;
}

static bool value_eq(const Tut *u, const KlyKdlValue *a, const KlyKdlValue *b) {
    if (kly_kdl_is_number(a) && kly_kdl_is_number(b)) {
        if (a->type == KLY_KDL_INT && b->type == KLY_KDL_INT) {
            uint64_t x = (uint64_t)a->i, y = (uint64_t)b->i;
            if (x > 0xffffffffull || y > 0xffffffffull) return mapped(u, x) == y;
        }
        double x = kly_kdl_as_float(a, 0), y = kly_kdl_as_float(b, 0);
        return fabs(x - y) <= 1e-4 * (1.0 + fabs(y));
    }
    if (a->type != b->type) return false;
    if (a->type == KLY_KDL_STRING) return strcmp(kly_kdl_as_str(a, ""), kly_kdl_as_str(b, "")) == 0;
    if (a->type == KLY_KDL_BOOL) return a->b == b->b;
    return true;
}

/* Same node: name, arguments, properties (any order) and children, values
 * as above. `skip` names children left out on both sides. */
static bool node_eq(const Tut *u, const KlyKdlNode *a, const KlyKdlNode *b, const char *skip) {
    if (strcmp(a->name, b->name) != 0 || a->arg_count != b->arg_count || a->prop_count != b->prop_count) return false;
    for (uint32_t i = 0; i < a->arg_count; i++)
        if (!value_eq(u, kly_kdl_get_arg(a, i), kly_kdl_get_arg(b, i))) return false;
    for (const KlyKdlEntry *e = a->entries; e; e = e->next) {
        if (!e->key) continue;
        const KlyKdlValue *o = kly_kdl_get_prop(b, e->key);
        if (!o || !value_eq(u, &e->value, o)) return false;
    }
    const KlyKdlNode *x = a->first_child, *y = b->first_child;
    for (;;) {
        while (x && skip && strcmp(x->name, skip) == 0) x = x->next;
        while (y && skip && strcmp(y->name, skip) == 0) y = y->next;
        if (!x || !y) return !x && !y;
        if (!node_eq(u, x, y, skip)) return false;
        x = x->next, y = y->next;
    }
}

static void print_node(const KlyKdlNode *n) {
    KlyKdlNode root = { 0 };
    KlyKdlNode copy = *n;
    copy.next = NULL;
    root.first_child = root.last_child = &copy;
    KlyStrBuf s = { 0 };
    kly_kdl_write(&root, &s);
    fprintf(stderr, "%s", kly_sb_cstr(&s));
    kly_sb_free(&s);
}

/* An entity as its components' values (each read into a fresh value and
 * written back with only what differs from it, in name order), its name
 * left out: the example's floor slabs and pillars are unnamed, and files
 * written by hand leave out fields at their zero values. */
static int cmp_node_name(const void *a, const void *b) {
    return strcmp((*(const KlyKdlNode *const *)a)->name, (*(const KlyKdlNode *const *)b)->name);
}

static KlyKdlNode *canon_entity(Tut *u, const KlyKdlNode *e, KlyKdlDoc *doc) {
    KlyKdlNode *out = kly_kdl_add(doc, NULL, "entity");
    const KlyKdlNode *comps[64];
    uint32_t n = 0;
    for (const KlyKdlNode *c = e->first_child; c && n < 64; c = c->next)
        if (strcmp(c->name, "KlyName") != 0) comps[n++] = c;
    qsort(comps, n, sizeof *comps, cmp_node_name);
    const KlyTypeRegistry *types = kly_ecs_types(u->ecs);
    KlySerialCtx ctx = kly_serial_ctx(types);
    for (uint32_t i = 0; i < n; i++) {
        KlyKdlNode *dst = kly_kdl_add(doc, out, comps[i]->name);
        KlyId id = kly_component_lookup(u->ecs, comps[i]->name);
        const KlyTypeDesc *td = id ? kly_types_get(types, (KlyTypeId)id) : NULL;
        if (!td) {
            fprintf(stderr, "    unknown component %s (compared by name)\n", comps[i]->name);
            continue;
        }
        size_t size = td->size ? td->size : 1;
        void *v = kly_alloc(size), *base = kly_alloc(size);
        memset(v, 0, size);
        memset(base, 0, size);
        kly_value_init(types, (KlyTypeId)id, v, 1);
        kly_value_init(types, (KlyTypeId)id, base, 1);
        kly_serial_read_kdl(&ctx, (KlyTypeId)id, v, comps[i]);
        kly_serial_write_kdl(&ctx, (KlyTypeId)id, v, base, doc, dst);
        kly_value_fini(types, (KlyTypeId)id, v, 1);
        kly_value_fini(types, (KlyTypeId)id, base, 1);
        kly_free(v);
        kly_free(base);
    }
    return out;
}

/* Every entity of my zone file is one of the example's in the same zone. */
static void entities_in_example(Tut *u, const char *zone_rel, uint32_t want) {
    KlyKdlDoc a, b, ca, cb;
    kly_kdl_init(&a);
    kly_kdl_init(&b);
    kly_kdl_init(&ca);
    kly_kdl_init(&cb);
    char pa[900], pb[900];
    snprintf(pa, sizeof pa, "%s/%s", u->root, zone_rel);
    snprintf(pb, sizeof pb, "%s/%s", u->ex, zone_rel);
    KLY_REQUIRE(kly_kdl_parse_file(&a, pa));
    KLY_REQUIRE(kly_kdl_parse_file(&b, pb));
    KlyKdlNode *theirs[1024];
    bool used[1024] = { 0 };
    uint32_t nt = 0;
    for (const KlyKdlNode *f = b.root.first_child; f && nt < 1024; f = f->next)
        if (strcmp(f->name, "entity") == 0) theirs[nt++] = canon_entity(u, f, &cb);
    uint32_t mine = 0, matched = 0;
    for (const KlyKdlNode *e = a.root.first_child; e; e = e->next) {
        if (strcmp(e->name, "entity") != 0) continue;
        mine++;
        KlyKdlNode *m = canon_entity(u, e, &ca);
        bool found = false;
        for (uint32_t i = 0; i < nt && !found; i++)
            if (!used[i] && node_eq(u, m, theirs[i], NULL)) found = used[i] = true;
        if (found) matched++;
        else {
            const KlyKdlNode *nm = kly_kdl_child(e, "KlyName");
            const char *name = nm ? kly_kdl_as_str(kly_kdl_get_prop(nm, "name"), "") : "";
            fprintf(stderr, "    %s: no entity like \"%s\" in the example's zone:\n", zone_rel, name);
            print_node(m);
            /* the example's entity of that name, if any */
            uint32_t i = 0;
            for (const KlyKdlNode *f = b.root.first_child; f; f = f->next) {
                if (strcmp(f->name, "entity") != 0) continue;
                const KlyKdlNode *fn = kly_kdl_child(f, "KlyName");
                if (name[0] && fn && !strcmp(kly_kdl_as_str(kly_kdl_get_prop(fn, "name"), ""), name) && i < nt) {
                    fprintf(stderr, "    the example's:\n");
                    print_node(theirs[i]);
                    break;
                }
                i++;
            }
        }
    }
    KLY_EXPECT_EQ_INT(matched, mine);
    KLY_EXPECT_EQ_INT(mine, want);
    kly_kdl_free(&a);
    kly_kdl_free(&b);
    kly_kdl_free(&ca);
    kly_kdl_free(&cb);
}

/* The GUID a file names itself with (guid= on its first node), mapped. */
static void map_file_guid(Tut *u, const char *rel) {
    uint64_t g[2] = { 0, 0 };
    for (int i = 0; i < 2; i++) {
        char *t = read_rel(i ? u->ex : u->root, rel);
        const char *p = t ? strstr(t, " guid=") : NULL;
        g[i] = p ? strtoull(p + 6, NULL, 10) : 0;
        kly_free(t);
    }
    if (g[0] && g[1] && mapped(u, g[0]) != g[1]) map_guid(u, g[0], g[1]);
}

static bool same_node_file(Tut *u, const char *rel, const char *skip) {
    map_file_guid(u, rel);
    KlyKdlDoc a, b;
    kly_kdl_init(&a);
    kly_kdl_init(&b);
    char pa[900], pb[900];
    snprintf(pa, sizeof pa, "%s/%s", u->root, rel);
    snprintf(pb, sizeof pb, "%s/%s", u->ex, rel);
    bool ok = kly_kdl_parse_file(&a, pa) && kly_kdl_parse_file(&b, pb);
    const KlyKdlNode *x = a.root.first_child, *y = b.root.first_child;
    for (; ok && x && y; x = x->next, y = y->next) {
        if (!node_eq(u, x, y, skip)) {
            fprintf(stderr, "    %s differs from the example's:\n", rel);
            print_node(x);
            print_node(y);
            ok = false;
        }
    }
    ok = ok && !x && !y;
    if (!ok) {
        char *ta = read_rel(u->root, rel), *tb = read_rel(u->ex, rel);
        fprintf(stderr, "    %s: not the example's\n--- mine\n%.3000s\n--- example\n%.3000s\n", rel, ta ? ta : "(missing)",
                tb ? tb : "(missing)");
        kly_free(ta);
        kly_free(tb);
    }
    kly_kdl_free(&a);
    kly_kdl_free(&b);
    return ok;
}

/* links.klinks: the same links, each pair in either order. */
static bool same_links(Tut *u) {
    KlyKdlDoc a, b;
    kly_kdl_init(&a);
    kly_kdl_init(&b);
    char pa[900], pb[900];
    snprintf(pa, sizeof pa, "%s/links.klinks", u->root);
    snprintf(pb, sizeof pb, "%s/links.klinks", u->ex);
    bool ok = kly_kdl_parse_file(&a, pa) && kly_kdl_parse_file(&b, pb);
    uint32_t na = 0, nb = 0;
    for (const KlyKdlNode *y = b.root.first_child; ok && y; y = y->next) nb++;
    for (const KlyKdlNode *x = a.root.first_child; ok && x; x = x->next) {
        na++;
        uint64_t xa = mapped(u, (uint64_t)kly_kdl_as_int(kly_kdl_get_prop(x, "a"), 0));
        uint64_t xb = mapped(u, (uint64_t)kly_kdl_as_int(kly_kdl_get_prop(x, "b"), 0));
        const char *za = kly_kdl_as_str(kly_kdl_get_prop(x, "zone-a"), ""), *zb = kly_kdl_as_str(kly_kdl_get_prop(x, "zone-b"), "");
        bool found = false;
        for (const KlyKdlNode *y = b.root.first_child; y && !found; y = y->next) {
            uint64_t ya = (uint64_t)kly_kdl_as_int(kly_kdl_get_prop(y, "a"), 0), yb = (uint64_t)kly_kdl_as_int(kly_kdl_get_prop(y, "b"), 0);
            const char *wa = kly_kdl_as_str(kly_kdl_get_prop(y, "zone-a"), ""), *wb = kly_kdl_as_str(kly_kdl_get_prop(y, "zone-b"), "");
            found = strcmp(x->name, y->name) == 0 &&
                    ((xa == ya && xb == yb && !strcmp(za, wa) && !strcmp(zb, wb)) ||
                     (xa == yb && xb == ya && !strcmp(za, wb) && !strcmp(zb, wa)));
        }
        if (!found) {
            fprintf(stderr, "    links.klinks: this link isn't the example's:\n");
            print_node(x);
            ok = false;
        }
    }
    ok = ok && na == nb;
    kly_kdl_free(&a);
    kly_kdl_free(&b);
    return ok;
}

/* A graph as sorted lines: each node's type and settings, each link by the
 * nodes and pins it joins; ids and canvas positions left out. */
static void node_desc(const Tut *u, const KlyKdlNode *graph, uint32_t id, KlyStrBuf *out) {
    for (const KlyKdlNode *n = graph->first_child; n; n = n->next) {
        if (strcmp(n->name, "node") != 0 || (uint32_t)kly_kdl_as_int(kly_kdl_get_arg(n, 0), 0) != id) continue;
        kly_sb_append_c(out, kly_kdl_as_str(kly_kdl_get_arg(n, 1), "?"));
        const KlyKdlNode *p = kly_kdl_child(n, "props");
        if (p && strcmp(kly_kdl_as_str(kly_kdl_get_arg(n, 1), ""), "graph.subgraph") != 0) {
            KlyKdlNode root = { 0 }, copy = *p;
            copy.next = NULL;
            root.first_child = root.last_child = &copy;
            KlyStrBuf s = { 0 };
            kly_kdl_write(&root, &s);
            /* new GUIDs (clips) as the example's */
            const char *t = kly_sb_cstr(&s);
            for (const char *c = t; *c;) {
                if (*c >= '0' && *c <= '9' && (c == t || c[-1] == '=' || c[-1] == ' ')) {
                    char *end;
                    unsigned long long v = strtoull(c, &end, 10);
                    if (v > 0xffffffffull && (*end == ' ' || *end == '\n' || *end == ';' || *end == 0)) {
                        kly_sb_appendf(out, "%llu", (unsigned long long)mapped(u, v));
                        c = end;
                        continue;
                    }
                }
                kly_sb_append(out, (KlyStr){ c, 1 });
                c++;
            }
            kly_sb_free(&s);
        }
        /* a subgraph instance: by the subgraph's name */
        if (!strcmp(kly_kdl_as_str(kly_kdl_get_arg(n, 1), ""), "graph.subgraph") && p) {
            uint32_t sid = (uint32_t)kly_kdl_as_int(kly_kdl_get_prop(p, "subgraph"), 0);
            for (const KlyKdlNode *s = graph->first_child; s; s = s->next)
                if (!strcmp(s->name, "subgraph") && (uint32_t)kly_kdl_as_int(kly_kdl_get_arg(s, 0), 0) == sid)
                    kly_sb_appendf(out, " -> %s", kly_kdl_as_str(kly_kdl_get_arg(s, 1), "?"));
        }
        return;
    }
    kly_sb_append_c(out, "?");
}

static int cmp_line(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void graph_lines(const Tut *u, const KlyKdlNode *graph, KlyStrBuf *out) {
    KlyVec(char *) lines = { 0 };
    for (const KlyKdlNode *n = graph->first_child; n; n = n->next) {
        KlyStrBuf l = { 0 };
        if (!strcmp(n->name, "node")) {
            const char *type = kly_kdl_as_str(kly_kdl_get_arg(n, 1), "");
            if (!strcmp(type, "graph.subgraph")) {
                kly_sb_free(&l);
                continue; /* described by the links that reach it */
            }
            kly_sb_append_c(&l, "node ");
            node_desc(u, graph, (uint32_t)kly_kdl_as_int(kly_kdl_get_arg(n, 0), 0), &l);
        } else if (!strcmp(n->name, "link")) {
            kly_sb_append_c(&l, "link ");
            node_desc(u, graph, (uint32_t)kly_kdl_as_int(kly_kdl_get_prop(n, "from"), 0), &l);
            kly_sb_appendf(&l, " .%s => ", kly_kdl_as_str(kly_kdl_get_prop(n, "out"), "?"));
            node_desc(u, graph, (uint32_t)kly_kdl_as_int(kly_kdl_get_prop(n, "to"), 0), &l);
            kly_sb_appendf(&l, " .%s", kly_kdl_as_str(kly_kdl_get_prop(n, "in"), "?"));
        } else if (!strcmp(n->name, "subgraph")) {
            kly_sb_appendf(&l, "subgraph %s {\n", kly_kdl_as_str(kly_kdl_get_arg(n, 1), "?"));
            graph_lines(u, n, &l);
            kly_sb_append_c(&l, "}");
        } else {
            kly_sb_free(&l);
            continue;
        }
        kly_vec_push(&lines, kly_strdup(kly_sb_cstr(&l)));
        kly_sb_free(&l);
    }
    if (lines.len) qsort(lines.data, lines.len, sizeof *lines.data, cmp_line);
    kly_vec_foreach(char *, s, &lines) {
        kly_sb_appendf(out, "%s\n", *s);
        kly_free(*s);
    }
    kly_vec_free(&lines);
}

static bool same_graph(Tut *u, const char *rel) {
    KlyKdlDoc a, b;
    kly_kdl_init(&a);
    kly_kdl_init(&b);
    char pa[900], pb[900];
    snprintf(pa, sizeof pa, "%s/%s", u->root, rel);
    snprintf(pb, sizeof pb, "%s/%s", u->ex, rel);
    KlyStrBuf la = { 0 }, lb = { 0 };
    bool ok = kly_kdl_parse_file(&a, pa) && kly_kdl_parse_file(&b, pb);
    if (ok) {
        graph_lines(u, kly_kdl_child(&a.root, "graph"), &la);
        graph_lines(u, kly_kdl_child(&b.root, "graph"), &lb);
        ok = strcmp(kly_sb_cstr(&la), kly_sb_cstr(&lb)) == 0;
        if (!ok) fprintf(stderr, "    %s differs from the example's:\n--- mine\n%s--- example\n%s", rel, kly_sb_cstr(&la), kly_sb_cstr(&lb));
    }
    kly_sb_free(&la);
    kly_sb_free(&lb);
    kly_kdl_free(&a);
    kly_kdl_free(&b);
    return ok;
}

/* The `section "tiles"` block of a zone file. */
static char *tiles_block(const char *text) {
    const char *s = text ? strstr(text, "section \"tiles\"") : NULL;
    if (!s) return kly_strdup("");
    const char *e = strstr(s + 1, "\nsection ");
    size_t n = e ? (size_t)(e - s) + 1 : strlen(s);
    char *out = kly_alloc(n + 1);
    memcpy(out, s, n);
    out[n] = 0;
    return out;
}

static bool same_tiles(Tut *u, const char *rel) {
    char *a = read_rel(u->root, rel), *b = read_rel(u->ex, rel);
    char *x = tiles_block(a), *y = tiles_block(b);
    bool same = x[0] && strcmp(x, y) == 0;
    if (!same) fprintf(stderr, "    %s: the rooms' tiles differ from the example's\n", rel);
    kly_free(x);
    kly_free(y);
    kly_free(a);
    kly_free(b);
    return same;
}

/* ---- starter content: what an installed editor ships (build.zig, dist) ---- */

static void copy_tree(const char *src, const char *dst) {
    RfNameList files = { 0 };
    rf_list_files(src, "", &files);
    kly_vec_foreach(char *, f, &files) {
        size_t n;
        char *d = rf_read_rel(src, *f, &n);
        KLY_CHECK(d);
        rf_write_n(dst, *f, d, n);
        kly_free(d);
    }
    rf_free_list(&files);
}

static void install_packs(Tut *u) {
    char kit[800], from[800], to[900];
    snprintf(kit, sizeof kit, "%s/kit", u->packs);
    rf_write(kit, "pack.kdl",
             "pack \"kit\" title=\"Klytotech architecture kit\" author=\"The Klytotech authors\" license=\"GPL-3.0-or-later\" {\n"
             "    description \"The example's interior kit with the interior and terrain tilesets.\"\n"
             "    credit \"Architecture kit (assets/kit/, tilesets/): Klytotech example kit\"\n"
             "}\n");
    snprintf(from, sizeof from, "%s/assets/kit", u->ex);
    snprintf(to, sizeof to, "%s/assets/kit", kit);
    copy_tree(from, to);
    for (int i = 0; i < 2; i++) {
        const char *ts = i ? "tilesets/terrain.ktiles" : "tilesets/interior.ktiles";
        size_t n;
        char *d = rf_read_rel(u->ex, ts, &n);
        KLY_CHECK(d);
        rf_write_n(kit, ts, d, n);
        kly_free(d);
    }
#if defined(_WIN32)
    _putenv_s("KLY_PACKS_DIR", u->packs);
#else
    setenv("KLY_PACKS_DIR", u->packs, 1);
#endif
}

static const char *engine_headers(void) {
    static char inc[700];
    KlyStr tests = kly_path_dirname(kly_str(__FILE__));
    KlyStr root = kly_path_dirname(tests);
    snprintf(inc, sizeof inc, "%.*s%sinclude", (int)root.len, root.ptr, root.len ? "/" : "");
#if defined(_WIN32)
    _putenv_s("KLY_INCLUDE_DIR", inc);
#else
    setenv("KLY_INCLUDE_DIR", inc, 1);
#endif
    return inc;
}

static bool can_build(void) {
    const char *z = getenv("ZIG"), *p = getenv("KLY_PLAYERS_DIR"), *l = getenv("KLY_LICENSES_DIR");
    return z && *z && kly_fs_exists(z) && p && *p && l && *l;
}

/* The editor as installed: game modules (scripts) hosted, Play and Build
 * Game in child processes (this executable). */
static void open_editor(Tut *u) {
    static char exe[1024];
    static const char *play_args[1] = { "play_child_entry" }, *build_args[1] = { "build_child_entry" };
    KlyEditorDesc d;
    memset(&d, 0, sizeof d);
    edt_init_desc(&u->t, "tutorial", 1600, 1000, false, &d);
    d.no_game_modules = false;
    KLY_CHECK(kly_editor_self_exe(exe, sizeof exe));
    d.play_child_exe = exe;
    d.play_child_args = play_args;
    d.play_child_arg_count = 1;
    d.build_child_exe = exe;
    d.build_child_args = build_args;
    d.build_child_arg_count = 1;
    engine_headers();
    snprintf(u->packs, sizeof u->packs, "%s/packs", u->t.dir);
    rf_example_dir(u->ex, sizeof u->ex);
    install_packs(u);
    u->t.ed = kly_editor_create(&d);
}

/* ==== 1. The project ==== */

static void ch1_project(Tut *u) {
    KlyEditor *ed = u->t.ed;
    /* Welcome screen: New Project "jac", Empty, starter content ticked
     * (the form lists the installed packs) */
    KLY_REQUIRE(kly_editor_pack_count(ed) == 1);
    KLY_REQUIRE(kly_editor_new_project(ed, "jac", u->t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    ed_dist_after_new_project(ed);
    snprintf(u->root, sizeof u->root, "%s", kly_editor_project_root(ed));
    u->ecs = kly_editor_ecs(ed);
    char *ts = read_rel(u->root, "tilesets/interior.ktiles"), *frame = read_rel(u->root, "assets/kit/portal.gltf");
    KLY_EXPECT(ts && frame); /* the starter content */
    kly_free(ts);
    kly_free(frame);
    /* Project Settings: the title and version */
    KLY_EXPECT(kly_editor_set_project_title(ed, "Jac's First Session"));
    KLY_EXPECT(kly_editor_set_project_version(ed, "0.1.0"));
    /* World Settings: Main's seed, grid, overlap and tileset */
    KlyEditorWorldDesc m = world_desc("Main", 1, kly_iv3(32, 16, 32), 4.0f, "interior");
    KLY_EXPECT(kly_editor_set_world(ed, "Main", &m));
    /* Environment: the afternoon */
    KlyEnvironmentDesc env = afternoon(1.0f, kly_v3(0.22f, 0.2f, 0.17f));
    KLY_EXPECT(kly_editor_set_environment(ed, "Main", &env));
    /* Zone Map and Zone Settings: three named zones */
    zone(u, "Main", 0, 0, "Entrance Hall");
    zone(u, "Main", 1, 0, "Gallery");
    zone(u, "Main", 2, 0, "Library");
    KLY_REQUIRE(kly_editor_set_active_zone(ed, "Main", kly_iv3(0, 0, 0)));
    KLY_EXPECT(kly_editor_save(ed));
    KLY_EXPECT(same_file(u, "input.kdl")); /* New Project's default input map is the example's */
}

/* ==== 2. Rooms from a tileset ==== */

static KlyEntity lamp(Tut *u, const char *name, KlyVec3 pos, float intensity, float range, bool shadows) {
    KlyEntity e = drop(u, "kit/lamp.gltf", name, pos, 0, 1);
    char kdl[200];
    snprintf(kdl, sizeof kdl, "KlyLight type=0 intensity=%.1f range=%.1f shadows=%s { color 1.0 0.7 0.42; }", intensity, range,
             shadows ? "#true" : "#false");
    inspect(u, e, kdl);
    return e;
}

/* Create Entity, then a static box under the zone's floor. The rigid
 * body's gravity_factor 1 and allow_sleeping are what Add Component
 * starts one with; the walkthrough sets motion and friction only. */
static void floor_slab(Tut *u) {
    KlyEntity e = kly_editor_create_entity(u->t.ed, "floor", kly_v3(16, -0.3f, 16));
    KLY_REQUIRE(e);
    inspect(u, e, "KlyRigidBody motion=0 friction=0.6 gravity_factor=1.0 allow_sleeping=#true");
    inspect(u, e, "KlyCollider type=1 { half_extents 16.0 0.5 16.0; }");
}

static void ch2_rooms(Tut *u) {
    KlyEditor *ed = u->t.ed;
    /* Build panel: Room tool, one storey; four drags */
    KLY_REQUIRE(kly_editor_set_active_zone(ed, "Main", kly_iv3(0, 0, 0)));
    KlyEditorBuildStatus s = kly_editor_build_status(ed);
    KLY_EXPECT_STR(s.tileset, "interior");
    kly_editor_build_set_room_height(ed, 1);
    KLY_REQUIRE(kly_editor_build_apply(ed, KLY_BUILD_ROOM, kly_iv3(2, 0, 2), kly_iv3(11, 0, 13)));  /* Entrance Hall */
    KLY_REQUIRE(kly_editor_build_apply(ed, KLY_BUILD_ROOM, kly_iv3(11, 0, 5), kly_iv3(22, 0, 11))); /* Gallery */
    KLY_REQUIRE(kly_editor_set_active_zone(ed, "Main", kly_iv3(1, 0, 0)));
    KLY_REQUIRE(kly_editor_build_apply(ed, KLY_BUILD_ROOM, kly_iv3(22, 0, 7), kly_iv3(30, 0, 9)));  /* passage */
    KLY_REQUIRE(kly_editor_build_apply(ed, KLY_BUILD_ROOM, kly_iv3(30, 0, 5), kly_iv3(39, 0, 11))); /* Library */
    s = kly_editor_build_status(ed);
    KLY_EXPECT_EQ_INT(s.rooms, 4);
    KLY_EXPECT_EQ_INT(s.failures, 0);
    /* a floor to stand on in each Main zone */
    for (int x = 0; x < 3; x++) {
        KLY_REQUIRE(kly_editor_set_active_zone(ed, "Main", kly_iv3(x, 0, 0)));
        floor_slab(u);
    }
    /* the start, the furniture, the pushable crate and the lamps of the hall */
    KLY_REQUIRE(kly_editor_set_active_zone(ed, "Main", kly_iv3(0, 0, 0)));
    KlyEntity start = kly_editor_create_entity(ed, "player_start", kly_v3(17, 0.2f, 17));
    KLY_REQUIRE(start);
    transform(u, start, kly_v3(17, 0.2f, 17), 0, 1);
    drop(u, "kit/screen.gltf", "screen", kly_v3(18, 0.2f, 20.6f), 0, 1);
    drop(u, "kit/screen.gltf", "screen", kly_v3(20, 0.2f, 20.6f), 0, 1);
    drop(u, "kit/screen.gltf", "screen", kly_v3(22, 0.2f, 20.6f), 0, 1);
    drop(u, "kit/bookcase.gltf", "bookcase", kly_v3(15.7f, 0.2f, 26.78f), 180, 1);
    drop(u, "kit/bench.gltf", "bench", kly_v3(8.6f, 0.2f, 26.2f), 180, 1);
    drop(u, "kit/plinth.gltf", "plinth", kly_v3(6.2f, 0.2f, 6.2f), 0, 1);
    drop(u, "kit/painting_hills.gltf", "painting_hills", kly_v3(17, 2.2f, 5.2f), 0, 1.2f);
    drop(u, "kit/painting_sea.gltf", "painting_sea", kly_v3(17, 2.2f, 26.8f), 180, 1.2f);
    KlyEntity crate = drop(u, "kit/crate.gltf", "crate", kly_v3(10, 0.7f, 10), 0, 1);
    /* gravity and sleeping as Add Component starts a rigid body */
    inspect(u, crate, "KlyRigidBody motion=2 friction=0.5 linear_damping=0.05 angular_damping=0.05 gravity_factor=1.0 allow_sleeping=#true");
    inspect(u, crate, "KlyCollider type=1 { half_extents 0.5 0.5 0.5; }");
    inspect(u, crate, "SaveProfile kind=\"ZoneLocal\"");
    lamp(u, "hall_lamp_0", kly_v3(9, 2.9f, 10), 10, 10, false);
    lamp(u, "hall_lamp_1", kly_v3(17, 2.9f, 9), 9, 9, false);
    lamp(u, "hall_lamp_2", kly_v3(19.5f, 2.9f, 23.6f), 14, 10, true);
    lamp(u, "gallery_lamp_0", kly_v3(27, 2.9f, 17), 9, 9, false);
    KLY_REQUIRE(kly_editor_set_active_zone(ed, "Main", kly_iv3(1, 0, 0)));
    lamp(u, "gallery_lamp_1", kly_v3(2, 2.9f, 17), 9, 9, false);
    lamp(u, "gallery_lamp_2", kly_v3(9, 2.9f, 17), 9, 9, false);
    lamp(u, "passage_lamp", kly_v3(21, 2.9f, 17), 8, 8, false);
    KLY_REQUIRE(kly_editor_set_active_zone(ed, "Main", kly_iv3(2, 0, 0)));
    lamp(u, "library_lamp_0", kly_v3(2, 2.9f, 15), 10, 10, false);
    lamp(u, "library_lamp_1", kly_v3(10, 2.9f, 19), 10, 10, false);
    KLY_REQUIRE(kly_editor_set_active_zone(ed, "Main", kly_iv3(0, 0, 0)));
    KLY_EXPECT(kly_editor_save(ed));
}

/* ==== 3. The Meadow outdoors ==== */

static KlyTerrainLayer layer(const char *name, float r, float g, float b, float detail, KlyTerrainStyle style) {
    KlyTerrainLayer l = { .color = { r, g, b, 1.0f }, .detail = detail, .style = (uint32_t)style };
    snprintf(l.name, sizeof l.name, "%s", name);
    return l;
}

/* A type as the Foliage panel's Add type makes it, then its fields set. */
static KlyFoliageType plant(const char *name, KlyFoliageShape shape, uint32_t lay, float density, float max_slope, float min_height,
                            float size, float r, float g, float b, bool hlod) {
    KlyFoliageType f = { .layer = lay, .density = density, .max_slope_deg = max_slope, .min_height = min_height,
                         .max_height = 96.0f, .min_scale = 0.75f, .max_scale = 1.3f, .size = size, .shape = (uint32_t)shape,
                         .color = { r, g, b, 1.0f }, .hlod = hlod,
                         .clearance = shape == KLY_FOLIAGE_GRASS || shape == KLY_FOLIAGE_FLOWER || shape == KLY_FOLIAGE_REED ? 0.0f : 6.0f };
    snprintf(f.name, sizeof f.name, "%s", name);
    return f;
}

static void stroke(Tut *u, KlyTerrainBrush b, const KlyVec2 *pts, uint32_t n) {
    uint32_t blocked = 0;
    KLY_EXPECT(kly_editor_terrain_stroke(u->t.ed, &b, pts, n, &blocked) > 0);
}

static void ch3_outdoors(Tut *u) {
    KlyEditor *ed = u->t.ed;
    /* File > New World */
    KlyEditorWorldDesc o = world_desc("Outdoors", 8, kly_iv3(64, 32, 64), 16.0f, "terrain");
    KLY_REQUIRE(kly_editor_new_world(ed, &o));
    KlyEnvironmentDesc env = afternoon(1.0f, kly_v3(0.16f, 0.21f, 0.1f));
    env.fog = (KlyRenderFog){ .density = 0.002f, .height_falloff = 0.05f, .base_height = 0.0f, .anisotropy = 0.6f, .distance = 160.0f,
                              .albedo = env.fog.albedo, .color = env.fog.color };
    KLY_EXPECT(kly_editor_set_environment(ed, "Outdoors", &env));
    /* nine zones, the Meadow in the middle */
    for (int z = -1; z <= 1; z++)
        for (int x = -1; x <= 1; x++)
            if (x || z) zone(u, "Outdoors", x, z, NULL);
    zone(u, "Outdoors", 0, 0, "Meadow");
    /* World Settings (terrain), the Terrain panel's layers, the Foliage panel's types */
    KlyTerrainSettings ts;
    KLY_REQUIRE(kly_editor_terrain_settings(ed, "Outdoors", &ts));
    ts.resolution = 65, ts.height_min = -32, ts.height_max = 96;
    ts.layers[0] = layer("grass", 0.22f, 0.40f, 0.11f, 0.35f, KLY_TERRAIN_STYLE_GRASS);
    ts.layers[1] = layer("dirt", 0.40f, 0.30f, 0.18f, 0.30f, KLY_TERRAIN_STYLE_DIRT);
    ts.layers[2] = layer("rock", 0.45f, 0.44f, 0.42f, 0.50f, KLY_TERRAIN_STYLE_ROCK);
    ts.layers[3] = layer("meadow", 0.36f, 0.47f, 0.15f, 0.40f, KLY_TERRAIN_STYLE_GRASS);
    KLY_EXPECT(kly_editor_set_terrain_settings(ed, "Outdoors", &ts));
    KlyTerrainLayer mud = layer("mud", 0.33f, 0.2f, 0.09f, 0.30f, KLY_TERRAIN_STYLE_DIRT);
    KLY_EXPECT_EQ_INT(kly_editor_terrain_add_layer(ed, "Outdoors", &mud), 4);
    kly_editor_foliage_set_auto_scatter(ed, false); /* scattered once the ground is made */
    const float dry = -0.1f;
    KlyFoliageType f[15];
    f[0] = plant("tuft", KLY_FOLIAGE_GRASS, 0, 0.3f, 30, dry, 0.55f, 0.27f, 0.50f, 0.13f, false);
    f[1] = plant("flower", KLY_FOLIAGE_FLOWER, 3, 0.2f, 25, dry, 0.5f, 0.95f, 0.78f, 0.22f, false);
    f[2] = plant("bush", KLY_FOLIAGE_BUSH, 0, 0.002f, 25, dry, 1.3f, 0.20f, 0.40f, 0.13f, true);
    f[3] = plant("pine", KLY_FOLIAGE_PINE, 0, 0.0009f, 35, 5, 10.0f, 0.12f, 0.27f, 0.12f, true);
    f[3].min_scale = 0.5f, f[3].max_scale = 1.2f;
    f[4] = plant("boulder", KLY_FOLIAGE_ROCK, 2, 0.004f, 60, dry, 1.2f, 0.52f, 0.50f, 0.47f, true);
    f[5] = plant("oak", KLY_FOLIAGE_TREE, 0, 0.0007f, 25, 2, 8.5f, 0.22f, 0.42f, 0.12f, true);
    f[5].min_scale = 0.55f, f[5].max_scale = 1.25f;
    f[6] = plant("meadow grass", KLY_FOLIAGE_GRASS, 3, 0.4f, 25, dry, 0.45f, 0.36f, 0.54f, 0.14f, false);
    f[7] = plant("bluebell", KLY_FOLIAGE_FLOWER, 3, 0.08f, 25, dry, 0.4f, 0.45f, 0.48f, 0.95f, false);
    f[8] = plant("spruce", KLY_FOLIAGE_SPRUCE, 0, 0.0006f, 30, 8, 11.0f, 0.09f, 0.22f, 0.13f, true);
    f[8].min_scale = 0.5f, f[8].max_scale = 1.2f;
    f[9] = plant("kaykit stone", KLY_FOLIAGE_ROCK, 2, 0.002f, 60, dry, 6.0f, 1, 1, 1, true);
    f[9].mesh = 15045886345244223577ull; /* the art pack's rock, picked in the Model field (nothing drawn without the pack) */
    f[10] = plant("reed", KLY_FOLIAGE_REED, 4, 1.4f, 40, -0.5f, 1.2f, 0.36f, 0.43f, 0.15f, false);
    f[10].max_height = -0.04f, f[10].min_scale = 0.6f;
    f[11] = plant("marsh marigold", KLY_FOLIAGE_FLOWER, 4, 0.12f, 40, -0.2f, 0.4f, 0.98f, 0.8f, 0.12f, false);
    f[11].max_height = 0.02f;
    f[12] = plant("birch", KLY_FOLIAGE_BIRCH, 0, 0.00025f, 25, 1, 10.0f, 0.36f, 0.54f, 0.16f, true);
    f[12].min_scale = 0.6f, f[12].max_scale = 1.2f;
    f[13] = plant("hawthorn", KLY_FOLIAGE_ROUND_TREE, 0, 0.00025f, 25, 1, 5.0f, 0.25f, 0.44f, 0.12f, true);
    f[13].min_scale = 0.6f, f[13].max_scale = 1.2f;
    f[14] = plant("snag", KLY_FOLIAGE_DEAD_TREE, 0, 0.00008f, 30, 3, 7.0f, 0.4f, 0.36f, 0.3f, true);
    f[14].min_scale = 0.7f, f[14].max_scale = 1.1f;
    for (uint32_t i = 0; i < 15; ++i) KLY_EXPECT_EQ_INT(kly_editor_foliage_add_type(ed, "Outdoors", &f[i]), i);
    /* the Terrain panel: hills, a bowl, a level meadow and a pond */
    KlyTerrainBrush noise = { .tool = KLY_TERRAIN_NOISE, .falloff = KLY_FALLOFF_SMOOTH, .radius = 20, .strength = 1, .hardness = 0.3f,
                              .noise_scale = 22, .seed = 8 };
    KlyVec2 hills[4] = { { -40, -30 }, { 100, -30 }, { 100, 100 }, { -40, 100 } };
    stroke(u, noise, hills, 4);
    KlyTerrainBrush raise = { .tool = KLY_TERRAIN_RAISE, .falloff = KLY_FALLOFF_SMOOTH, .radius = 20, .strength = 0.6f, .hardness = 0.2f };
    KlyVec2 ring[5] = { { -20, -20 }, { 84, -20 }, { 84, 84 }, { -20, 84 }, { -20, -20 } };
    stroke(u, raise, ring, 5);
    KlyTerrainBrush flat = { .tool = KLY_TERRAIN_FLATTEN, .falloff = KLY_FALLOFF_SMOOTH, .radius = 13, .strength = 0.8f, .hardness = 0.5f,
                             .target_height = 0 };
    KlyVec2 meadow[3] = { { 32, 32 }, { 32, 46 }, { 32, 60 } };
    stroke(u, flat, meadow, 3);
    KlyTerrainBrush smooth = { .tool = KLY_TERRAIN_SMOOTH, .falloff = KLY_FALLOFF_LINEAR, .radius = 15, .strength = 0.6f };
    stroke(u, smooth, hills, 4);
    KlyTerrainBrush lower = { .tool = KLY_TERRAIN_LOWER, .falloff = KLY_FALLOFF_SMOOTH, .radius = 3, .strength = 0.5f, .hardness = 0.4f };
    KlyVec2 pond[5] = { { 32, 52 }, { 29, 54 }, { 35, 50 }, { 34, 56 }, { 30, 50 } };
    stroke(u, lower, pond, 5);
    KlyTerrainBrush paint = { .tool = KLY_TERRAIN_PAINT, .falloff = KLY_FALLOFF_SMOOTH, .radius = 9, .strength = 0.85f, .hardness = 0.4f,
                              .layer = 3 };
    stroke(u, paint, meadow, 3);
    KlyTerrainBrush path = { .tool = KLY_TERRAIN_PAINT, .falloff = KLY_FALLOFF_SMOOTH, .radius = 1.25f, .strength = 0.9f, .hardness = 0.5f,
                             .layer = 1 };
    KlyVec2 trail[4] = { { 32, 32 }, { 56, 40 }, { 84, 46 }, { 112, 60 } };
    stroke(u, path, trail, 4);
    KlyTerrainBrush banks = { .tool = KLY_TERRAIN_PAINT, .falloff = KLY_FALLOFF_SMOOTH, .radius = 3.25f, .strength = 0.9f, .hardness = 0.4f,
                              .layer = 4 };
    KlyVec2 shore[1] = { { 32, 52.5f } };
    stroke(u, banks, shore, 1);
    /* the Terrain panel's Scatter foliage, then groves planted by hand */
    KLY_EXPECT(kly_editor_terrain_scatter(ed) > 0);
    KLY_EXPECT(kly_editor_foliage_place(ed, 5, kly_v3(21.5f, 0, 55), 0.4f, 1.05f));  /* oaks of the copse */
    KLY_EXPECT(kly_editor_foliage_place(ed, 5, kly_v3(39, 0, 32.5f), 1.3f, 1.0f));   /* the oak behind the portal */
    KLY_EXPECT(kly_editor_foliage_place(ed, 12, kly_v3(42, 0, 30), 2.1f, 1.0f));     /* a birch */
    /* the pond's water: a shader graph (Shader Graph panel, New) and its material */
    KLY_REQUIRE(kly_editor_shader_graph_new(ed, "materials/pond_water.kgraph"));
    KlyGraph *g = kly_editor_open_graph(ed);
    KLY_REQUIRE(g);
    for (uint32_t i = kly_graph_node_count(g); i-- > 0;) { /* the starting colour parameter goes */
        KlyGraphNode n = kly_graph_node_at(g, i);
        if (strcmp(n.type, "output.pbr") != 0) kly_graph_remove(g, n.id);
    }
    KlyGraphId out = kly_graph_node_at(g, 0).id;
    node_props(u, g, out, "props roughness=0.06 blend=\"transparent\" offset_space=\"world\"");
    KlyGraphId deep = add_node(u, g, "param.color", 0, 0, "props name=\"deep_color\" group=\"Water\" { value 0.02 0.1 0.14 1.0; }");
    KlyGraphId shallow = add_node(u, g, "param.color", 0, 120, "props name=\"shallow_color\" group=\"Water\" { value 0.12 0.42 0.46 1.0; }");
    KlyGraphId fres = add_node(u, g, "util.fresnel", 200, 60, "props power=3.0");
    KlyGraphId mix = add_node(u, g, "math.lerp", 400, 40, NULL);
    KlyGraphId remap = add_node(u, g, "math.remap", 400, 160, "props { out_min 0.7 0.7 0.7 0.7; out_max 0.95 0.95 0.95 0.95; }");
    wire(g, deep, "out", mix, "a");
    wire(g, shallow, "out", mix, "b");
    wire(g, fres, "out", mix, "t");
    wire(g, mix, "out", out, "base_color");
    wire(g, fres, "out", remap, "in");
    wire(g, remap, "out", out, "alpha");
    KLY_EXPECT(kly_editor_save(ed));
    uint64_t water = kly_editor_material_new(ed, "materials/pond_water.kmat");
    KLY_REQUIRE(water);
    /* the pond: a water volume whose top is at -0.2 (Add Component > Water) */
    KlyEntity pool = kly_editor_create_entity(ed, "pond_water", kly_v3(32, -0.95f, 52));
    KLY_REQUIRE(pool);
    transform(u, pool, kly_v3(32, -0.95f, 52), 0, 1);
    inspect(u, pool,
            "KlyWater clarity=1.5 shore_foam=0.12 ripples=0.35 { half_extents 7.0 0.75 7.0; shallow_color 0.16 0.24 0.12; "
            "deep_color 0.012 0.03 0.022; }");
    u->pond = guid_of(u, pool);
    KLY_EXPECT(kly_editor_save(ed));
    map_asset(u, "materials/pond_water.kgraph");
    map_asset(u, "materials/pond_water.kmat");
}

/* ==== 4. A portal between worlds ==== */

static void ch4_portal(Tut *u) {
    KlyEditor *ed = u->t.ed;
    uint64_t frame = asset(u, "kit/portal.gltf");
    KLY_REQUIRE(frame);
    KLY_EXPECT_EQ_INT(kly_editor_model_portal_faces(ed, frame), 1);
    KLY_REQUIRE(kly_editor_set_active_zone(ed, "Main", kly_iv3(0, 0, 0)));
    KlyEntity a = kly_editor_add_portal(ed, frame, 0, kly_v3(10, 0.2f, 20)); /* Edit > Add Portal... */
    KLY_REQUIRE(a);
    rename_entity(u, a, "portal_to_meadow");
    transform(u, a, kly_v3(10, 0.2f, 20), 0, 1);
    KLY_REQUIRE(kly_editor_set_active_zone(ed, "Outdoors", kly_iv3(0, 0, 0)));
    KlyEntity b = kly_editor_add_portal(ed, frame, 0, kly_v3(32, 0, 40));
    KLY_REQUIRE(b);
    rename_entity(u, b, "portal_to_hall");
    transform(u, b, kly_v3(32, 0, 40), 0, 1);
    u->portal_hall = kly_portal_guid(u->ecs, a);
    u->portal_meadow = kly_portal_guid(u->ecs, b);
    /* the Links panel: Portal A the hall's frame, Portal B the Meadow's, Link portals */
    KLY_EXPECT(kly_editor_link_portals(ed, u->portal_hall, u->portal_meadow, false));
    KLY_EXPECT_EQ_INT(kly_editor_portal_link_count(ed), 1);
    KLY_EXPECT(kly_editor_save(ed));
    map_guid(u, u->portal_hall, example_entity(u, "worlds/Main/zones/x+0000.y+0000.z+0000.kzone", "portal_to_meadow"));
    map_guid(u, u->portal_meadow, example_entity(u, "worlds/Outdoors/zones/x+0000.y+0000.z+0000.kzone", "portal_to_hall"));
}

/* ==== 5. Death and the Spirit world ==== */

static void ch5_spirit(Tut *u) {
    KlyEditor *ed = u->t.ed;
    KlyEditorWorldDesc s = world_desc("Spirit", 3, kly_iv3(32, 16, 32), 4.0f, NULL);
    KLY_REQUIRE(kly_editor_new_world(ed, &s));
    KLY_EXPECT(kly_editor_pair_worlds(ed, "Main", "Spirit", false));
    static const char *names[3] = { "Spirit Hall", "Spirit Gallery", "Spirit Library" };
    for (int x = 0; x < 3; x++) {
        zone(u, "Spirit", x, 0, names[x]);
        floor_slab(u);
        static const float at[4][2] = { { 8, 8 }, { 24, 8 }, { 8, 24 }, { 24, 24 } };
        for (int i = 0; i < 4; i++) drop(u, "kit/pillar.gltf", "pillar", kly_v3(at[i][0], 0.2f, at[i][1]), 0, 1);
    }
    /* the Effects panel: New Effect, then its settings */
    uint64_t fx = 0;
    KLY_REQUIRE(kly_editor_new_effect(ed, "shift_death", &fx));
    KLY_REQUIRE(kly_editor_open_effect(ed, fx, NULL));
    KlyShiftFx e = *kly_editor_effect(ed, NULL);
    snprintf(e.composite, sizeof e.composite, "dissolve");
    e.builtin = KLY_FX_DISSOLVE;
    e.duration_s = 1.5f;
    KlyCurve t = { .name = "t", .key_count = 2 };
    t.keys[0] = (KlyCurveKey){ 0, 0, KLY_CURVE_SMOOTH };
    t.keys[1] = (KlyCurveKey){ 1, 1, KLY_CURVE_LINEAR };
    KLY_EXPECT(kly_shift_fx_set_curve(&e, &t));
    e.post_count = 1;
    e.post[0] = (KlyFxPost){ .world = "Spirit", .desaturate = 0.6f, .distortion = 0.1f, .tint = { 0.6f, 0.7f, 1.0f } };
    e.cue_count = 1;
    memset(&e.cues[0], 0, sizeof e.cues[0]);
    snprintf(e.cues[0].name, sizeof e.cues[0].name, "sfx/shift_whoosh");
    e.cues[0].at = 0;
    KLY_EXPECT(kly_editor_effect_set(ed, &e));
    KLY_EXPECT(kly_editor_effect_save(ed));
    map_asset(u, "fx/shift_death.kfx");
    /* the death zone's place in the Meadow (its script arrives in chapter 11) */
    KLY_REQUIRE(kly_editor_set_active_zone(ed, "Outdoors", kly_iv3(0, 0, 0)));
    KlyEntity d = kly_editor_create_entity(ed, "death_by_the_pond", kly_v3(32, 0, 52));
    KLY_REQUIRE(d);
    transform(u, d, kly_v3(32, 0, 52), 0, 1);
    u->death_zone = guid_of(u, d);
    KLY_EXPECT(kly_editor_save(ed));
}

/* ==== 6. Jac's character ==== */

static void ch6_character(Tut *u) {
    KlyEditor *ed = u->t.ed;
    uint64_t jac = kly_editor_new_character(ed, "jac"); /* Assets panel: New > Character */
    KLY_REQUIRE(jac);
    KLY_EXPECT(kly_editor_character_set_seed(ed, 4866371));
    /* the Character panel's sliders, pickers and garments */
    KlyEntity doc = kly_entity_by_guid(u->ecs, kly_hash_combine(jac, 0x6b63686172ull));
    KLY_REQUIRE(doc && kly_has(u->ecs, doc, KlyCharacter));
    KlyUndoStack *undo = kly_editor_undo_stack(ed);
    KLY_REQUIRE(kly_undo_capture(undo, doc, KLY_ID(KlyCharacter)));
    KlyCharacter *c = kly_get_mut(u->ecs, doc, KlyCharacter);
    c->shape.presentation = 0.25f;
    c->shape.height = 1.65f;
    c->shape.muscle = 0.4f;
    c->shape.shoulder_width = 0.1f;
    c->shape.hip_width = -0.3f;
    c->shape.leg_length = 0.2f;
    c->shape.arm_length = 0.15f;
    c->shape.neck_length = 0.35f;
    c->shape.neck_width = -0.2f;
    c->shape.fat_hips = -0.2f;
    c->shape.fat_thighs = -0.3f;
    c->shape.fat_face = 0.3f;
    c->shape.face_width = 0.25f;
    c->shape.face_breadth = 0.4f;
    c->shape.midface_projection = -0.3f;
    c->shape.eye_size = 0.8f;
    c->shape.eye_spacing = 0.3f;
    c->shape.nose_width = 0.5f;
    c->shape.nose_bridge = 0.2f;
    c->shape.mouth_width = -0.2f;
    c->shape.lip_upper = -0.3f;
    c->shape.lip_lower = -0.2f;
    c->shape.chin_length = 0.2f;
    c->shape.chin_width = 0.3f;
    c->eyes.gaze = 0.15f;
    c->skin.tone = 0.62f;
    c->skin.undertone = KLY_CHAR_UNDERTONE_WARM;
    c->skin.freckles = 0.25f;
    c->hair.style = KLY_CHAR_HAIR_CURLY;
    c->hair.length = 0.3f;
    c->hair.volume = 0.35f;
    c->hair.fringe = 0.0f;
    c->hair.brows = 0.3f;
    c->hair.melanin = 0.95f;
    c->hair.redness = 0.1f;
    /* colours as the Character panel shows them (0 to 255): the values
     * the walkthrough has the reader type, exactly */
    c->eyes.iris = kly_v3(92.0f / 255.0f, 61.0f / 255.0f, 31.0f / 255.0f);
    kly_char_add_garment(c, KLY_CHAR_GARMENT_TSHIRT, kly_v3(56.0f / 255.0f, 115.0f / 255.0f, 158.0f / 255.0f));
    kly_char_add_garment(c, KLY_CHAR_GARMENT_PANTS, kly_v3(64.0f / 255.0f, 56.0f / 255.0f, 51.0f / 255.0f));
    kly_char_add_garment(c, KLY_CHAR_GARMENT_SHOES, kly_v3(217.0f / 255.0f, 209.0f / 255.0f, 191.0f / 255.0f));
    KLY_EXPECT(kly_undo_commit(undo, doc, KLY_ID(KlyCharacter), "Edit character"));
    KLY_EXPECT(kly_editor_save(ed));
    KLY_EXPECT(same_file(u, "assets/characters/jac.kchar"));
}

/* ==== 7. A greeter that waves ==== */

static void keys(Tut *u, const char *path, const float *t, const float *v, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        kly_editor_anim_set_time(u->t.ed, t[i]);
        KLY_EXPECT(kly_editor_anim_insert_key(u->t.ed, path, 2, v[i]));
    }
}

static void ch7_greeter(Tut *u) {
    KlyEditor *ed = u->t.ed;
    KLY_REQUIRE(kly_editor_set_active_zone(ed, "Main", kly_iv3(0, 0, 0)));
    /* the skinned figure dropped in: a rig, a skinned mesh, an animator */
    KlyEntity g = drop(u, "kit/greeter.gltf", "greeter", kly_v3(14, 0.2f, 14), 0, 1);
    KLY_REQUIRE(kly_has(u->ecs, g, KlySkinnedMesh) && kly_has(u->ecs, g, KlyAnimRig));
    u->greeter = guid_of(u, g);
    kly_editor_select(ed, g);
    /* Animation panel: New Clip, keys on the Shoulder and the Forearm */
    KLY_REQUIRE(kly_editor_anim_new_clip(ed, "greeter_idle"));
    static const float t3[3] = { 0, 1, 2 }, idle[3] = { 0, 0.08f, 0 }, wave[3] = { 0, 0.6f, 0 };
    keys(u, "bone:Shoulder.euler", t3, idle, 3);
    KLY_REQUIRE(kly_editor_anim_new_clip(ed, "greeter_wave_small"));
    keys(u, "bone:Shoulder.euler", t3, wave, 3);
    static const float t5[5] = { 0, 0.5f, 1, 1.5f, 2 }, fore[5] = { 0, 0.3f, -0.2f, 0.3f, 0 };
    keys(u, "bone:Forearm.euler", t5, fore, 5);
    /* Events: wave_peak at 1 s (added at the cursor, its value set after) */
    kly_editor_anim_set_time(ed, 1.0f);
    int32_t peak = kly_editor_anim_add_event(ed, -1.0f, "wave_peak", NULL, 0.0f);
    KLY_EXPECT(peak >= 0);
    if (peak >= 0) KLY_EXPECT(kly_editor_anim_set_event(ed, (uint32_t)peak, 1.0f, "wave_peak", NULL, 0.5f) >= 0);
    KLY_EXPECT(kly_editor_save(ed));
    map_asset(u, "anim/greeter_idle.kanim");
    map_asset(u, "anim/greeter_wave_small.kanim");
    /* Anim Graphs panel: New, named greeter: the greeter plays it (an
     * animator in place of its clip player) */
    kly_editor_select(ed, g);
    KLY_REQUIRE(kly_editor_anim_graph_new(ed, "greeter"));
    KLY_EXPECT(!kly_has(u->ecs, g, KlyAnimPlayer));
    KLY_REQUIRE(kly_has(u->ecs, g, KlyAnimator));
    KLY_EXPECT(kly_get(u->ecs, g, KlyAnimator)->graph == asset(u, "anim/greeter.kgraph"));
    KlyGraph *gr = kly_editor_open_graph(ed);
    KLY_REQUIRE(gr);
    char props[200];
    KlyGraphId near = add_node(u, gr, "anim.parameter", -400, -200, "props name=\"near\" type=\"bool\"");
    add_node(u, gr, "anim.parameter", -400, -100, "props name=\"distance\" value=10.0");
    KlyGraphId base = add_node(u, gr, "anim.layer", -200, -200, "props name=\"Base\"");
    KlyGraphId sidle = add_node(u, gr, "anim.state", 0, -100, "props name=\"idle\" is_default=#true");
    KlyGraphId swave = add_node(u, gr, "anim.state", 0, 100, "props name=\"wave\"");
    snprintf(props, sizeof props, "props clip=%llu", (unsigned long long)asset(u, "anim/greeter_idle.kanim"));
    KlyGraphId cidle = add_node(u, gr, "anim.clip", -200, -20, props);
    KlyGraphId tree = add_node(u, gr, "anim.blend1d", -200, 120, "props param=\"distance\" { thresholds 2.0 6.0; }");
    uint64_t model = asset(u, "kit/greeter.gltf");
    snprintf(props, sizeof props, "props clip=%llu", (unsigned long long)kly_anim_model_clip_id(model, 0));
    KlyGraphId cfull = add_node(u, gr, "anim.clip", -400, 100, props);
    snprintf(props, sizeof props, "props clip=%llu", (unsigned long long)asset(u, "anim/greeter_wave_small.kanim"));
    KlyGraphId csmall = add_node(u, gr, "anim.clip", -400, 200, props);
    KlyGraphId to_wave = add_node(u, gr, "anim.transition", 200, 0, "props duration=0.3 fixed_duration=#true conditions=\"near\"");
    KlyGraphId to_idle = add_node(u, gr, "anim.transition", 200, 100,
                                  "props duration=0.4 fixed_duration=#true has_exit_time=#true exit_time=0.9 conditions=\"!near\"");
    (void)near;
    wire(gr, base, "states", sidle, "parent");
    wire(gr, base, "states", swave, "parent");
    wire(gr, cidle, "motion", sidle, "motion");
    wire(gr, cfull, "motion", tree, "child0");
    wire(gr, csmall, "motion", tree, "child1");
    wire(gr, tree, "motion", swave, "motion");
    wire(gr, sidle, "exit", to_wave, "from");
    wire(gr, to_wave, "to", swave, "enter");
    wire(gr, swave, "exit", to_idle, "from");
    wire(gr, to_idle, "to", sidle, "enter");
    KLY_EXPECT(kly_editor_anim_graph_compile(ed));
    KLY_EXPECT(kly_editor_save(ed));
    map_asset(u, "anim/greeter.kgraph");
    map_guid(u, u->greeter, example_entity(u, "worlds/Main/zones/x+0000.y+0000.z+0000.kzone", "greeter"));
}

/* ==== 8. The intro cutscene ==== */

typedef struct Points {
    KlyVec3 p[3];
} Points;

static bool set_points(KlySplineData *s, void *user) {
    const Points *sp = user;
    kly_vec_clear(&s->points);
    for (uint32_t i = 0; i < 3; i++) {
        KlySplinePoint p = { .pos = sp->p[i], .in = sp->p[i], .out = sp->p[i], .handle = KLY_SPLINE_HANDLE_AUTO };
        kly_vec_push(&s->points, p);
    }
    return true;
}

typedef struct Intro {
    uint64_t camera, greeter_model;
} Intro;

/* The Timeline panel: Add Track (camera, property, animation, signal),
 * their clips, keys and signals, each set in the panel's inspector. */
static bool intro_tracks(KlyTimeline *tl, void *user) {
    const Intro *in = user;
    uint32_t shots = kly_timeline_add_track(tl, KLY_TRACK_CAMERA, "Shots");
    tl->tracks.data[shots].role = kly_strdup("brain");
    KlyTimelineClip dolly = { .name = "dolly", .start = 0, .duration = 5, .camera = in->camera, .ease_out = 1.5f,
                              .ease_out_curve = KLY_TL_EASE_SMOOTH };
    kly_timeline_add_clip(tl, shots, &dolly);
    uint32_t prop = kly_timeline_add_track(tl, KLY_TRACK_PROPERTY, "Dolly");
    tl->tracks.data[prop].guid = in->camera;
    KlyChannel *ch = kly_clip_channel(&tl->tracks.data[prop].curves, "KlyCamDolly.position", 0);
    kly_fcurve_insert(&ch->curve, kly_keyframe(0.0f, 0.0f));
    kly_fcurve_insert(&ch->curve, kly_keyframe(4.0f, 1.0f));
    uint32_t anim = kly_timeline_add_track(tl, KLY_TRACK_ANIMATION, "Greeter");
    tl->tracks.data[anim].role = kly_strdup("greeter");
    KlyTimelineClip w = { .name = "wave", .start = 0.5f, .duration = 3, .asset = kly_anim_model_clip_id(in->greeter_model, 0),
                          .ease_in = 0.3f, .ease_out = 0.3f, .ease_in_curve = KLY_TL_EASE_SMOOTH, .ease_out_curve = KLY_TL_EASE_SMOOTH,
                          .loop = true };
    kly_timeline_add_clip(tl, anim, &w);
    uint32_t story = kly_timeline_add_track(tl, KLY_TRACK_SIGNAL, "Story");
    kly_timeline_add_signal(tl, story, 1.0f, "greet", "Welcome, Jac", 0, false);
    kly_timeline_add_signal(tl, story, 5.0f, "intro_done", NULL, 0, true);
    return true;
}

static void ch8_cutscene(Tut *u) {
    KlyEditor *ed = u->t.ed;
    KlyEcs *ecs = u->ecs;
    KLY_REQUIRE(kly_editor_set_active_zone(ed, "Main", kly_iv3(0, 0, 0)));
    /* Cameras panel: Create > Camera Brain, Third-Person Camera */
    KlyEntity brain = kly_editor_create_camera(ed, KLY_EDITOR_CAMERA_BRAIN);
    KLY_REQUIRE(brain);
    rename_entity(u, brain, "main_camera");
    transform(u, brain, kly_v3(17.4f, 1.95f, 21), 0, 1);
    inspect(u, brain, "SaveProfile kind=\"Global\"");
    KlyEntity third = kly_editor_create_camera(ed, KLY_EDITOR_CAMERA_THIRD_PERSON);
    KLY_REQUIRE(third);
    rename_entity(u, third, "player_camera");
    transform(u, third, kly_v3(17.4f, 1.95f, 21), 0, 1);
    inspect(u, third, "KlyCamThirdPerson arm=0.25 distance=4.0 collide=#true radius=0.25 damping_out=0.6 speed_x=120.0 "
                      "{ shoulder 0.4 1.5 0.0; damping 0.1 0.25 0.1; }");
    inspect(u, third, "SaveProfile kind=\"Global\"");
    u->main_camera = guid_of(u, brain);
    /* Splines panel: New Spline, three points */
    uint64_t spline = kly_editor_spline_new(ed, "intro_dolly");
    KLY_REQUIRE(spline);
    Points pts = { { kly_v3(21.0f, 2.6f, 22.0f), kly_v3(19.0f, 2.2f, 19.5f), kly_v3(16.8f, 1.9f, 17.2f) } };
    KLY_REQUIRE(kly_editor_spline_edit(ed, "Set points", set_points, &pts));
    /* Create Dolly Camera, aimed at the selected greeter */
    kly_editor_select(ed, kly_entity_by_guid(ecs, u->greeter));
    KlyEntity dolly = kly_editor_create_camera(ed, KLY_EDITOR_CAMERA_DOLLY);
    KLY_REQUIRE(dolly);
    rename_entity(u, dolly, "intro_camera");
    transform(u, dolly, kly_v3(21, 2.6f, 22), 0, 1);
    inspect(u, dolly, "KlyVirtualCamera fov_deg=50.0");
    u->intro_camera = guid_of(u, dolly);
    /* Timeline panel: New, with a director */
    uint64_t tl = kly_editor_timeline_new(ed, "intro", true);
    KLY_REQUIRE(tl);
    KlyEntity director = kly_editor_selected(ed);
    KLY_REQUIRE(director && kly_has(ecs, director, KlyDirector));
    Intro in = { u->intro_camera, asset(u, "kit/greeter.gltf") };
    KLY_REQUIRE(kly_editor_timeline_edit(ed, "Intro tracks", intro_tracks, &in));
    KLY_EXPECT(kly_editor_timeline_bind(ed, "greeter", u->greeter));
    KLY_EXPECT(kly_editor_timeline_bind(ed, "brain", u->main_camera));
    KLY_EXPECT(kly_editor_save(ed));
    map_asset(u, "anim/intro_dolly.kspline");
    map_asset(u, "cutscenes/intro.ktimeline");
    const char *hall = "worlds/Main/zones/x+0000.y+0000.z+0000.kzone";
    map_guid(u, u->main_camera, example_entity(u, hall, "main_camera"));
    map_guid(u, u->intro_camera, example_entity(u, hall, "intro_camera"));
}

/* ==== 9. A glowing portal material ==== */

static void ch9_glow(Tut *u) {
    KlyEditor *ed = u->t.ed;
    KLY_REQUIRE(kly_editor_shader_graph_new(ed, "materials/portal_glow.kgraph"));
    KlyGraph *g = kly_editor_open_graph(ed);
    KLY_REQUIRE(g);
    for (uint32_t i = kly_graph_node_count(g); i-- > 0;) {
        KlyGraphNode n = kly_graph_node_at(g, i);
        if (strcmp(n.type, "output.pbr") != 0) kly_graph_remove(g, n.id);
    }
    KlyGraphId out = kly_graph_node_at(g, 0).id;
    node_props(u, g, out, "props roughness=0.8 { base_color 0.16 0.15 0.2 1.0; }");
    KlyGraphId glow = add_node(u, g, "param.color", 0, 0, "props name=\"glow\" { value 0.5 0.9 3.0 1.0; }");
    KlyGraphId rate = add_node(u, g, "param.float", 0, 100, "props name=\"pulse_rate\" value=2.0 max=10.0");
    KlyGraphId time = add_node(u, g, "input.time", 0, 220, NULL);
    KlyGraphId pos = add_node(u, g, "input.position", 0, 340, "props space=\"object\"");
    /* the pulse, then Collapse to Subgraph "pulse" */
    KlyGraphId mul = add_node(u, g, "math.multiply", 200, 220, NULL);
    KlyGraphId sinn = add_node(u, g, "math.sin", 320, 220, NULL);
    KlyGraphId remap = add_node(u, g, "math.remap", 440, 220, "props { in_min -1.0 -1.0 -1.0 -1.0; out_min 0.4 0.4 0.4 0.4; }");
    wire(g, time, "time", mul, "a");
    wire(g, rate, "out", mul, "b");
    wire(g, mul, "out", sinn, "in");
    wire(g, sinn, "out", remap, "in");
    /* the bands: a Custom Slang node */
    KlyGraphId bands = add_node(u, g, "custom.slang", 200, 360,
                                "props inputs=\"float3 pos, float t\" outputs=\"float bands\" "
                                "code=\"// bright bands climbing the frame (object-space height, metres)\\n"
                                "float f = frac(pos.y * 1.2 - t * 0.5);\\n"
                                "bands = smoothstep(0.0, 0.15, f) * (1.0 - smoothstep(0.4, 0.7, f));\"");
    wire(g, pos, "position", bands, "pos");
    wire(g, time, "time", bands, "t");
    KlyGraphId m1 = add_node(u, g, "math.multiply", 650, 220, NULL);
    KlyGraphId m2 = add_node(u, g, "math.multiply", 800, 100, NULL);
    wire(g, remap, "out", m1, "a");
    wire(g, bands, "bands", m1, "b");
    wire(g, glow, "out", m2, "a");
    wire(g, m1, "out", m2, "b");
    wire(g, m2, "out", out, "emissive");
    KlyGraphId sel[3] = { mul, sinn, remap };
    kly_editor_graph_select(ed, sel, 3);
    KLY_EXPECT(kly_editor_graph_collapse(ed, "pulse") != 0);
    /* double-click it; its inputs named t and rate */
    KlyGraph *pulse = kly_graph_subgraph_count(g) ? kly_graph_subgraph_at(g, 0) : NULL;
    KLY_REQUIRE(pulse);
    for (uint32_t i = 0; i < kly_graph_node_count(pulse); i++) {
        KlyGraphNode n = kly_graph_node_at(pulse, i);
        if (strcmp(n.type, "graph.input") != 0) continue;
        const char *name = ((const KlyGraphPort *)n.props)->name;
        if (!strcmp(name, "time")) node_props(u, pulse, n.id, "props name=\"t\"");
        else node_props(u, pulse, n.id, "props name=\"rate\"");
    }
    /* back up: the pins read t and rate, still wired */
    KlyGraphId inst = 0;
    for (uint32_t i = 0; i < kly_graph_node_count(g); i++)
        if (!strcmp(kly_graph_node_at(g, i).type, "graph.subgraph")) inst = kly_graph_node_at(g, i).id;
    KLY_REQUIRE(inst);
    KLY_EXPECT_EQ_U64(kly_graph_input_source(g, inst, "t", NULL), time);
    KLY_EXPECT_EQ_U64(kly_graph_input_source(g, inst, "rate", NULL), rate);
    KLY_EXPECT(kly_editor_save(ed));
    /* New material, its glow, on both frames */
    uint64_t mat = kly_editor_material_new(ed, "materials/portal_glow.kmat");
    KLY_REQUIRE(mat);
    static const float glow_v[4] = { 0.6f, 0.95f, 2.6f, 1.0f };
    KLY_EXPECT(kly_editor_material_set(ed, mat, "glow", glow_v, 4));
    KLY_REQUIRE(kly_editor_set_active_zone(ed, "Main", kly_iv3(0, 0, 0)));
    KLY_EXPECT(kly_editor_assign_material(ed, kly_entity_by_guid(u->ecs, u->portal_hall), mat));
    KLY_REQUIRE(kly_editor_set_active_zone(ed, "Outdoors", kly_iv3(0, 0, 0)));
    KLY_EXPECT(kly_editor_assign_material(ed, kly_entity_by_guid(u->ecs, u->portal_meadow), mat));
    KLY_EXPECT(kly_editor_save(ed));
    map_asset(u, "materials/portal_glow.kgraph");
    map_asset(u, "materials/portal_glow.kmat");
}

/* ==== 10. The HUD ==== */

static void ch10_hud(Tut *u) {
    KlyEditor *ed = u->t.ed;
    KLY_REQUIRE(kly_editor_ui_new_layout(ed, "ui/hud.kui"));
    uint32_t box = kly_editor_layout_by_id(ed, "hud");
    KLY_REQUIRE(box);
    KLY_EXPECT(kly_editor_layout_set(ed, box, "position", "\"absolute\""));
    KLY_EXPECT(kly_editor_layout_set(ed, box, "left", "16"));
    KLY_EXPECT(kly_editor_layout_set(ed, box, "top", "16"));
    KLY_EXPECT(kly_editor_layout_set(ed, box, "padding", "8"));
    KLY_EXPECT(kly_editor_layout_set(ed, box, "gap", "4"));
    KLY_EXPECT(kly_editor_layout_set(ed, box, "direction", "column"));
    uint32_t health = kly_editor_layout_add(ed, box, "text", UINT32_MAX);
    KLY_EXPECT(kly_editor_layout_set(ed, health, "id", "health"));
    KLY_EXPECT(kly_editor_layout_bind(ed, health, "player.JacVitals.health", "Health {0:.0}"));
    uint32_t deaths = kly_editor_layout_add(ed, box, "text", UINT32_MAX);
    KLY_EXPECT(kly_editor_layout_set(ed, deaths, "id", "deaths"));
    KLY_EXPECT(kly_editor_layout_bind(ed, deaths, "player.JacVitals.deaths", "Deaths {0}"));
    uint32_t credits = kly_editor_layout_add(ed, box, "text", UINT32_MAX);
    KLY_EXPECT(kly_editor_layout_set(ed, credits, "id", "credits"));
    KLY_EXPECT(kly_editor_layout_set(ed, credits, "font-size", "11"));
    KLY_EXPECT(kly_editor_layout_set(ed, credits, "color", "#e8e0d0b0"));
    KLY_EXPECT(kly_editor_layout_set_text(ed, credits, "Furniture and props: KayKit by Kay Lousberg (CC0), see CREDITS.md"));
    KLY_EXPECT(kly_editor_save(ed));
    KLY_EXPECT(same_file(u, "ui/hud.kui"));
}

/* ==== 11. The gameplay scripts ==== */

static bool scripts_loaded(Tut *u, const char *component) {
    for (int i = 0; i < 6000 && !kly_component_lookup(u->ecs, component); i++) {
        frames(u, 1);
        kly_editor_modules_wait(u->t.ed, 1000);
    }
    return kly_component_lookup(u->ecs, component) != 0;
}

/* The Code panel: the file opened, its text replaced by the example's (as
 * pasted), saved. */
static void type_script(Tut *u, const char *name) {
    char rel[200], path[900];
    snprintf(rel, sizeof rel, "scripts/%s", name);
    snprintf(path, sizeof path, "%s/%s", u->root, rel);
    KLY_REQUIRE(kly_editor_code_open(u->t.ed, path, 1));
    char *text = read_rel(u->ex, rel);
    KLY_REQUIRE(text);
    /* select all (Ctrl+A) and paste */
    KLY_EXPECT(kly_editor_code_select_all(u->t.ed));
    KLY_EXPECT(kly_editor_code_insert(u->t.ed, text));
    KLY_EXPECT(kly_editor_code_save(u->t.ed));
    kly_free(text);
}

/* Add Component > New Script... on `on`; File > New Script... (attached to
 * nothing) without one. */
static void new_script(Tut *u, const char *name, KlyEntity on) {
    char why[200];
    if (!kly_editor_new_script(u->t.ed, name, on, why, sizeof why)) fprintf(stderr, "    New Script %s: %s\n", name, why);
    KLY_REQUIRE(scripts_loaded(u, name));
    frames(u, 3);
    char file[200];
    snprintf(file, sizeof file, "%s.c", name);
    type_script(u, file);
}

static void ch11_gameplay(Tut *u) {
    KlyEditor *ed = u->t.ed;
    KLY_REQUIRE(kly_editor_set_active_zone(ed, "Main", kly_iv3(0, 0, 0)));
    /* the shared header: File > New Script..., Header, named jac */
    char why[200];
    if (!kly_editor_new_header(ed, "jac", why, sizeof why)) fprintf(stderr, "    New Header jac: %s\n", why);
    type_script(u, "jac.h");
    /* the player's scripts, then the greeter's, the doors' and the death zone's */
    new_script(u, "JacVitals", 0);
    new_script(u, "JacController", 0);
    KlyEntity greeter = kly_entity_by_guid(u->ecs, u->greeter);
    new_script(u, "JacGreeter", greeter);
    new_script(u, "JacDoor", 0);
    KLY_REQUIRE(kly_editor_set_active_zone(ed, "Outdoors", kly_iv3(0, 0, 0)));
    new_script(u, "JacDeathZone", kly_entity_by_guid(u->ecs, u->death_zone));
    kly_editor_modules_wait(ed, MODULE_WAIT_MS);
    for (int i = 0; i < 600 && kly_editor_modules_busy(ed); i++) {
        frames(u, 1);
        kly_editor_modules_wait(ed, 1000);
    }
    uint32_t errors = 0;
    KLY_EXPECT_EQ_INT(kly_editor_problem_count(ed, &errors), 0);
    /* the Inspector on the scripts' fields */
    greeter = kly_entity_by_guid(u->ecs, u->greeter);
    KLY_REQUIRE(greeter);
    inspect(u, greeter, "JacGreeter radius=4.0");
    KlyEntity d = kly_entity_by_guid(u->ecs, u->death_zone);
    KLY_REQUIRE(d);
    char kdl[300];
    KlyZoneKey spirit_hall = kly_zone_key("Spirit", kly_iv3(0, 0, 0));
    snprintf(kdl, sizeof kdl, "JacDeathZone respawn_zone=%llu effect=%llu duration=1.5 { half_extents 3.0 2.0 3.0; respawn_pos 17.0 0.2 17.0; }",
             (unsigned long long)spirit_hall, (unsigned long long)asset(u, "fx/shift_death.kfx"));
    inspect(u, d, kdl);
    KLY_EXPECT(kly_editor_save(ed));
    map_guid(u, u->death_zone, example_entity(u, "worlds/Outdoors/zones/x+0000.y+0000.z+0000.kzone", "death_by_the_pond"));
}

/* ==== the comparison ==== */

static void compare(Tut *u) {
    KLY_EXPECT(same_file(u, "project.kproj"));
    KLY_EXPECT(same_file(u, "input.kdl"));
    KLY_EXPECT(same_file(u, "worlds/Main/Main.kworld"));
    KLY_EXPECT(same_file(u, "worlds/Outdoors/Outdoors.kworld"));
    KLY_EXPECT(same_file(u, "worlds/Spirit/Spirit.kworld"));
    KLY_EXPECT(same_file(u, "tilesets/interior.ktiles"));
    KLY_EXPECT(same_file(u, "tilesets/terrain.ktiles"));
    for (int x = 0; x < 3; x++) {
        char rel[100];
        snprintf(rel, sizeof rel, "worlds/Main/zones/x+%04d.y+0000.z+0000.kzone", x);
        KLY_EXPECT(same_tiles(u, rel));
    }
    /* the entities: (zone, how many the walkthrough makes there) */
    entities_in_example(u, "worlds/Main/zones/x+0000.y+0000.z+0000.kzone", 21);
    entities_in_example(u, "worlds/Main/zones/x+0001.y+0000.z+0000.kzone", 4);
    entities_in_example(u, "worlds/Main/zones/x+0002.y+0000.z+0000.kzone", 3);
    entities_in_example(u, "worlds/Outdoors/zones/x+0000.y+0000.z+0000.kzone", 3);
    for (int x = 0; x < 3; x++) {
        char rel[100];
        snprintf(rel, sizeof rel, "worlds/Spirit/zones/x+%04d.y+0000.z+0000.kzone", x);
        entities_in_example(u, rel, 5);
    }
    KLY_EXPECT(same_links(u));
    KLY_EXPECT(same_node_file(u, "assets/fx/shift_death.kfx", NULL));
    KLY_EXPECT(same_node_file(u, "assets/anim/greeter_idle.kanim", NULL));
    KLY_EXPECT(same_node_file(u, "assets/anim/greeter_wave_small.kanim", NULL));
    KLY_EXPECT(same_node_file(u, "assets/anim/intro_dolly.kspline", NULL));
    KLY_EXPECT(same_node_file(u, "assets/cutscenes/intro.ktimeline", NULL));
    KLY_EXPECT(same_node_file(u, "assets/materials/portal_glow.kmat", NULL));
    KLY_EXPECT(same_graph(u, "assets/anim/greeter.kgraph"));
    KLY_EXPECT(same_graph(u, "assets/materials/portal_glow.kgraph"));
    KLY_EXPECT(same_file(u, "assets/characters/jac.kchar"));
    KLY_EXPECT(same_file(u, "ui/hud.kui"));
    static const char *scripts[] = { "jac.h", "JacController.c", "JacDeathZone.c", "JacDoor.c", "JacGreeter.c", "JacVitals.c" };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(scripts); i++) {
        char rel[100];
        snprintf(rel, sizeof rel, "scripts/%s", scripts[i]);
        KLY_EXPECT(same_file(u, rel));
    }
}

/* ==== Play, Build Game ==== */

static bool running_or_done(const KlyEditor *ed) {
    KlyPlayState s = kly_editor_play_state(ed);
    return (s == KLY_PLAY_RUNNING && kly_editor_play_ticks(ed) > 30) || s == KLY_PLAY_FAILED || s == KLY_PLAY_CRASHED ||
           s == KLY_PLAY_STOPPED;
}

static void play(Tut *u) {
    KlyEditor *ed = u->t.ed;
    KLY_REQUIRE(kly_editor_set_active_zone(ed, "Main", kly_iv3(0, 0, 0)));
    KLY_REQUIRE(kly_editor_play_start(ed));
    bool ok = kly_editor_play_wait(ed, running_or_done, PLAY_WAIT_MS) && kly_editor_play_state(ed) == KLY_PLAY_RUNNING;
    if (!ok)
        fprintf(stderr, "    play: %s, %s%s\n", kly_play_state_name(kly_editor_play_state(ed)), kly_editor_play_error(ed),
                kly_editor_play_crash_report(ed));
    KLY_EXPECT(ok);
    kly_editor_play_stop(ed);
}

static void build_game(Tut *u) {
    KlyEditor *ed = u->t.ed;
    if (!can_build()) {
        fprintf(stderr, "    Build Game skipped: no zig (ZIG) or no players (--players=, --licenses=)\n");
        return;
    }
    char out[900];
    snprintf(out, sizeof out, "%s/builds", u->t.dir);
    KLY_EXPECT(kly_editor_run_command(ed, "file.build_game"));
    kly_editor_set_game_build_settings(ed, &(KlyEditorGameBuildSettings){ .target = kly_build_target_host(), .config = KLY_BUILD_RELEASE,
                                                                          .output_dir = out });
    KLY_REQUIRE(kly_editor_build_game(ed));
    for (int i = 0; i < 1800 && !kly_editor_game_build_wait(ed, 1000); i++) frames(u, 1);
    KlyEditorGameBuildStatus s = kly_editor_game_build_status(ed);
    if (s.state != KLY_EDITOR_GAME_BUILD_SUCCEEDED) fprintf(stderr, "    build log:\n%s\n", s.log);
    KLY_REQUIRE(s.state == KLY_EDITOR_GAME_BUILD_SUCCEEDED);
    KLY_EXPECT_EQ_INT(s.errors, 0);
    const char *argv[] = { s.executable, "--headless", "--ticks", "120", "--quiet", NULL };
    KlyStrBuf o = { 0 };
    int code = -1;
    KLY_EXPECT(kly_module_run_process(argv, &o, &code));
    if (code != 0) fprintf(stderr, "    the built game:\n%s\n", kly_sb_cstr(&o));
    KLY_EXPECT_EQ_INT(code, 0);
    kly_sb_free(&o);
}

KLY_TEST_SLOW(tutorial_recreates_the_example_in_the_editor) {
    Tut u;
    memset(&u, 0, sizeof u);
    open_editor(&u);
    double t0 = now_s();
    ch1_project(&u);
    ch2_rooms(&u);
    ch3_outdoors(&u);
    ch4_portal(&u);
    ch5_spirit(&u);
    ch6_character(&u);
    ch7_greeter(&u);
    ch8_cutscene(&u);
    ch9_glow(&u);
    ch10_hud(&u);
    ch11_gameplay(&u);
    double t1 = now_s();
    compare(&u);
    play(&u);
    double t2 = now_s();
    build_game(&u);
    fprintf(stderr, "    chapters %.1f s, play %.1f s, build %.1f s\n", t1 - t0, t2 - t1, now_s() - t2);
    edt_fini(&u.t);
}
