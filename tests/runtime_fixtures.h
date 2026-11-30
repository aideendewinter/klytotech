/* Shared fixtures for the runtime suites: small projects written to the
 * test temp directory, input helpers and an agent type. Header-only. */
#ifndef KLY_TEST_RUNTIME_FIXTURES_H
#define KLY_TEST_RUNTIME_FIXTURES_H

#include "kly_test.h"
#include "char_base.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/runtime.h"

#include <stdio.h>

/* Writes `size` bytes (binary safe: terrain tiles are .kterr files). */
static inline void rf_write_n(const char *root, const char *rel, const void *data, size_t size) {
    KlyStrBuf p = { 0 };
    kly_path_join(&p, root, rel);
    KlyStr dir = kly_path_dirname(kly_sb_str(&p));
    char *d = kly_strndup(dir.ptr, dir.len);
    kly_fs_mkdirs(d);
    kly_free(d);
    KLY_CHECK(kly_fs_write(kly_sb_cstr(&p), data, size));
    kly_sb_free(&p);
}

static inline void rf_write(const char *root, const char *rel, const char *text) {
    rf_write_n(root, rel, text, strlen(text));
}

static inline const char *rf_dir(const char *name, char *buf, size_t cap) {
    snprintf(buf, cap, "%s/%s", kly_test_tmpdir(), name);
    kly_fs_remove_tree(buf);
    kly_fs_mkdirs(buf);
    return buf;
}

/* GUIDs of the line project's zone content. */
static inline uint64_t rf_floor_guid(int zone) { return 1000u * (uint64_t)(zone + 1) + 1; }
static inline uint64_t rf_crate_guid(int zone) { return 1000u * (uint64_t)(zone + 1) + 2; }

#define RF_LINE_ZONES 4
#define RF_FAR_ZONE 10

/* World "Main" (128 x 64 x 128 m cells, seed 42) with zones x = 0..3 in a
 * row and one far away at x = 10. Each zone has a static floor and a
 * zone-local dynamic crate resting on it. Zone 0 is "Entrance Hall". */
static inline void rf_line_project(const char *root) {
    KlyProject *p = kly_project_create(&(KlyProjectDesc){ .name = "Line" });
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main", .seed = 42 });
    int xs[] = { 0, 1, 2, 3, RF_FAR_ZONE };
    for (int i = 0; i < 5; ++i) {
        KlyIVec3 c = kly_iv3(xs[i], 0, 0);
        KlyZoneKey k = 0;
        KLY_CHECK(kly_world_zone_create(w, &c, 1, i == 0 ? "Entrance Hall" : NULL, &k));
        if (i == 0) kly_project_set_start_zone(p, k);
        char text[2048], rel[128];
        snprintf(text, sizeof text,
                 "zone \"x+%04d.y+0000.z+0000\" world=\"Main\"\n"
                 "entity %llu {\n"
                 "    KlyTransform { pos 64.0 -0.5 64.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
                 "    KlyRigidBody motion=0 friction=0.5 gravity_factor=1.0 allow_sleeping=#true\n"
                 "    KlyCollider type=1 { half_extents 64.0 0.5 64.0 }\n"
                 "}\n"
                 "entity %llu {\n"
                 "    KlyTransform { pos 70.0 0.5 40.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n"
                 "    KlyRigidBody motion=2 friction=0.5 linear_damping=0.05 angular_damping=0.05 gravity_factor=1.0 allow_sleeping=#true\n"
                 "    KlyCollider type=1 { half_extents 0.5 0.5 0.5 }\n"
                 "    SaveProfile kind=\"ZoneLocal\"\n"
                 "}\n",
                 xs[i], (unsigned long long)rf_floor_guid(xs[i]), (unsigned long long)rf_crate_guid(xs[i]));
        snprintf(rel, sizeof rel, "worlds/Main/zones/x+%04d.y+0000.z+0000.kzone", xs[i]);
        rf_write(root, rel, text);
    }
    KLY_CHECK(kly_project_save(p, root));
    kly_project_destroy(p);
}

static inline KlyZoneKey rf_zone(int x) { return kly_zone_key("Main", kly_iv3(x, 0, 0)); }

static inline void rf_key(KlyRuntime *rt, KlyKey key, bool down) {
    KlyEvent e = { .type = down ? KLY_EVENT_KEY_DOWN : KLY_EVENT_KEY_UP };
    e.key.key = key;
    kly_runtime_feed_event(rt, &e);
}

/* Scripted input as a pure function of the tick: hold D (move +x) during
 * [0, 400), then S (move +z) during [430, 470), then nothing. */
typedef struct RfInput {
    bool d, s;
} RfInput;

static inline void rf_drive(KlyRuntime *rt, RfInput *st) {
    uint64_t t = kly_runtime_tick_index(rt);
    bool d = t < 400, s = t >= 430 && t < 470;
    if (d != st->d) rf_key(rt, KLY_KEY_D, d);
    if (s != st->s) rf_key(rt, KLY_KEY_S, s);
    st->d = d;
    st->s = s;
}

/* ---- an agent type: walks between route nodes offscreen ---- */

#define WALKER_FIELDS(F) F(int32_t, steps, KLY_NONE) F(int32_t, target, KLY_NONE)
KLY_COMPONENT(Walker, WALKER_FIELDS)
KLY_COMPONENT_IMPL(Walker, WALKER_FIELDS)

static void walker_offline(KlyAgentCtx *ctx) {
    Walker *w = ctx->state;
    w->steps++;
    kly_agent_sleep(ctx, 0.5);
}

static KlyEntity walker_materialize(KlyEcs *ecs, const KlyAgentPlacement *at, const void *state, void *user) {
    KLY_UNUSED(state);
    KlyWorld *w = user;
    KlyEntity e = kly_entity_new(ecs);
    KlyGlobalPos g = kly_world_pos_from_d(w, at->pos);
    KlyIVec3 anchor = kly_world_zone_anchor(w, at->zone_key);
    kly_ensure(ecs, e, KlyTransform)->pos = kly_world_global_to_zone(w, anchor, g);
    kly_add_id(ecs, e, kly_pair(KLY_ID(InZone), kly_world_zone_entity(w, at->zone_key)));
    kly_add(ecs, e, KlyDynamic);
    return e;
}

static void walker_dematerialize(KlyEcs *ecs, KlyEntity e, void *state, KlyAgentPlacement *at, void *user) {
    KLY_UNUSED(state), KLY_UNUSED(user), KLY_UNUSED(ecs), KLY_UNUSED(e), KLY_UNUSED(at);
}

/* One route node at the centre of each line zone, linked in a row. */
static inline KlyRouteGraph *rf_routes(void) {
    KlyRouteGraph *g = kly_route_graph_create();
    int xs[] = { 0, 1, 2, 3, RF_FAR_ZONE };
    for (int i = 0; i < 5; ++i)
        kly_route_add_node(g, rf_zone(xs[i]), kly_dv3(xs[i] * 128.0 + 64.0, 1.0, 64.0), 0);
    for (uint32_t i = 0; i + 1 < 4; ++i) kly_route_add_link(g, i, i + 1, 10.0, 0);
    return g;
}

#define RF_AGENT_GUID 0xa9e0000000000001ull

static inline uint32_t rf_register_walker(KlyRuntime *rt) {
    KlyAgents *a = kly_runtime_agents(rt);
    uint32_t type = kly_agent_type_find(a, "Walker");
    if (!type)
        type = kly_agent_type_register(a, &(KlyAgentTypeDesc){
            .name = "Walker", .state_type = Walker__kly_desc(), .offline_update = walker_offline, .offline_tick = 0.5f,
            .materialize = walker_materialize, .dematerialize = walker_dematerialize,
            .user = kly_runtime_world(rt, "Main") });
    return type;
}

/* Registers the walker type and adds one agent at route node `node`. */
static inline void rf_add_walker(KlyRuntime *rt, uint32_t node) {
    uint32_t type = rf_register_walker(rt);
    KLY_CHECK(type && kly_agents_add(kly_runtime_agents(rt), type, RF_AGENT_GUID, NULL, node));
}

static inline KlyEntity rf_by_guid(KlyRuntime *rt, uint64_t g) { return kly_entity_by_guid(kly_runtime_ecs(rt), g); }

/* ---- the example project (examples/jac) ---- */

/* examples/jac next to this file's tests/ directory. */
static inline void rf_example_dir(char *buf, size_t cap) {
    KlyStr tests = kly_path_dirname(kly_str(__FILE__));
    KlyStr root = kly_path_dirname(tests);
    snprintf(buf, cap, "%.*s%sexamples/jac", (int)root.len, root.ptr, root.len ? "/" : "");
}

typedef KlyVec(char *) RfNameList;

/* Relative paths of every file under dir (sorted walk), skipping .klyto. */
static inline void rf_list_files(const char *dir, const char *rel, RfNameList *out) {
    KlyStrBuf full = { 0 };
    kly_path_join(&full, dir, rel);
    KlyPathList names = { 0 };
    if (kly_fs_list(kly_sb_cstr(&full), &names)) {
        kly_vec_foreach(char *, n, &names) {
            if (strcmp(*n, ".klyto") == 0) continue;
            KlyStrBuf r = { 0 }, f = { 0 };
            if (rel[0]) kly_path_join(&r, rel, *n);
            else kly_sb_append_c(&r, *n);
            kly_path_join(&f, dir, kly_sb_cstr(&r));
            if (kly_fs_is_dir(kly_sb_cstr(&f))) rf_list_files(dir, kly_sb_cstr(&r), out);
            else kly_vec_push(out, kly_strdup(kly_sb_cstr(&r)));
            kly_sb_free(&r);
            kly_sb_free(&f);
        }
    }
    kly_fs_list_free(&names);
    kly_sb_free(&full);
}

static inline void rf_free_list(RfNameList *l) {
    kly_vec_foreach(char *, n, l) kly_free(*n);
    kly_vec_free(l);
}

static inline char *rf_read_rel(const char *dir, const char *rel, size_t *size) {
    KlyStrBuf p = { 0 };
    kly_path_join(&p, dir, rel);
    char *d = kly_fs_read(kly_sb_cstr(&p), size);
    kly_sb_free(&p);
    return d;
}

/* The example's art packs (`zig build example-assets -Dfetch-art`) are
 * left out of copies unless asked for: the example runs without them, and
 * cooking them in every test that copies it would be slow. */
#define RF_EXAMPLE_ART "assets/thirdparty/"

static inline void rf_copy_example_with(const char *dst, bool art) {
    char src[512];
    rf_example_dir(src, sizeof src);
    RfNameList files = { 0 };
    rf_list_files(src, "", &files);
    KLY_CHECK(files.len > 0);
    kly_vec_foreach(char *, f, &files) {
        if (!art && strncmp(*f, RF_EXAMPLE_ART, strlen(RF_EXAMPLE_ART)) == 0) continue;
        size_t n;
        char *d = rf_read_rel(src, *f, &n);
        KLY_CHECK(d);
        rf_write_n(dst, *f, d, n);
        kly_free(d);
    }
    rf_free_list(&files);
    /* The build's generated character base as the copy's cooked base (what a
     * shipped game reads), so each runtime doesn't generate it again for the
     * example's characters (tens of seconds in Debug). Without one the
     * runtime generates it, as before; runtime_char tests that path. */
    const char *base = test_char_base_prebuilt();
    if (base) {
        static const char *const names[2] = { "humanoid.kcbase", "humanoid_anatomy.kcbase" };
        for (int i = 0; i < 2; ++i) {
            char from[700], to[160];
            snprintf(from, sizeof from, "%s/%s", base, names[i]);
            snprintf(to, sizeof to, ".klyto/cooked/character/%s", names[i]);
            size_t n = 0;
            char *d = kly_fs_read(from, &n);
            KLY_CHECK(d);
            rf_write_n(dst, to, d, n);
            kly_free(d);
        }
    }
}

static inline void rf_copy_example(const char *dst) { rf_copy_example_with(dst, false); }

/* Whether the art packs are installed in examples/jac. */
static inline bool rf_example_has_art(void) {
    char src[512];
    rf_example_dir(src, sizeof src);
    KlyStrBuf p = { 0 };
    kly_path_join(&p, src, RF_EXAMPLE_ART);
    bool ok = kly_fs_is_dir(kly_sb_cstr(&p));
    kly_sb_free(&p);
    return ok;
}


#endif
