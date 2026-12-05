/* The streaming loader wired to the real modules: zone files (and
 * in-memory overrides), zone generators, the tiles zone section, saves,
 * agent handoff, physics zone offsets, render batches and HLOD bakes.
 *
 * Callbacks marked [job] run on the I/O job system. They read zone files,
 * compiled tilesets, the generator registry and the render model library,
 * which don't change while the game runs, and the project's worlds and
 * zones, which the main thread may edit (editor tools, implicit zones): those
 * reads happen under the world reader lock (kly_world_read_lock), taken
 * around the reads and released before cooking and baking. HLOD bakes are
 * shared through hlod_lock. */
#include "runtime_internal.h"
#include "kly/procgen.h"

#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>

/* ---- blobs ---- */

void rt_blob_free(RtBlob *b) {
    if (!b) return;
    kly_free(b->text);
    kly_vec_foreach(RtSpawn, sp, &b->spawns) kly_free(sp->type);
    kly_vec_free(&b->spawns);
    if (b->gen_tiles) kly_tile_grid_destroy(b->gen_tiles);
    rt_render_batch_free(b->batch);
    kly_terrain_zone_blob_free(&b->terrain);
    kly_free(b);
}

/* Zone source text: the override if any, else the zone file. [job] */
static char *zone_source(KlyRuntime *rt, KlyWorld *w, KlyZoneKey key, KlyIVec3 anchor, size_t *len) {
    char *text = NULL;
    kly_mutex_lock(&rt->override_lock);
    uint64_t v;
    if (kly_map_get(&rt->overrides, key, &v)) text = kly_strdup((const char *)(uintptr_t)v);
    kly_mutex_unlock(&rt->override_lock);
    if (text) {
        *len = strlen(text);
        return text;
    }
    if (!rt->project_path) return NULL;
    KlyStrBuf path = { 0 };
    kly_project_zone_path(w, anchor, rt->project_path, &path);
    text = kly_fs_read(kly_sb_cstr(&path), len);
    kly_sb_free(&path);
    return text;
}

/* ---- tiles ---- */

/* Tiles per world cell along each axis (the grid unit divides the cell). */
static bool tiles_per_cell(const KlyWorld *w, const KlyTileset *ts, int32_t out[3]) {
    return rt_tiles_per_cell(w, ts, out, NULL);
}

static KlyCellBox cell_tile_box(const int32_t per[3], KlyIVec3 c) {
    return kly_cell_box(c.x * per[0], c.y * per[1], c.z * per[2], (c.x + 1) * per[0], (c.y + 1) * per[1],
                        (c.z + 1) * per[2]);
}

typedef struct OwnerCtx {
    KlyWorld *w;
    int32_t per[3];
} OwnerCtx;

static int32_t floordiv(int32_t a, int32_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

static uint64_t tile_owner(void *user, int32_t x, int32_t y, int32_t z) {
    OwnerCtx *o = user;
    KlyIVec3 c = kly_iv3(floordiv(x, o->per[0]), floordiv(y, o->per[1]), floordiv(z, o->per[2]));
    return kly_world_zone_at_cell(o->w, c);
}

static const RtTileset *world_grid_tileset(KlyRuntime *rt, RtWorld *rw) {
    if (rw->tileset) return rw->tileset;
    return rt->tilesets.len ? rt->tilesets.data[0] : NULL;
}

static void tiles_write(void *user, KlyWorld *w, KlyZoneKey zone, KlyKdlDoc *doc, KlyKdlNode *node) {
    KlyRuntime *rt = user;
    RtWorld *rw = rt_world(rt, w);
    const RtTileset *t = rw ? world_grid_tileset(rt, rw) : NULL;
    OwnerCtx o = { w, { 0 } };
    if (!t || !kly_tile_grid_count(rw->tiles) || !tiles_per_cell(w, &t->ts, o.per)) return;
    uint32_t n;
    const KlyIVec3 *cells = kly_world_zone_cells(w, zone, &n);
    if (!n) return;
    KlyCellBox box = cell_tile_box(o.per, cells[0]);
    for (uint32_t i = 1; i < n; ++i) box = kly_cell_box_union(box, cell_tile_box(o.per, cells[i]));
    KlyTileSection s = { box, tile_owner, &o, zone };
    kly_tile_section_write_kdl(rw->tiles, &t->ts, &s, doc, node);
}

static bool tiles_read(void *user, KlyWorld *w, KlyZoneKey zone, const KlyKdlNode *node, KlyStrBuf *err) {
    KlyRuntime *rt = user;
    KLY_UNUSED(zone);
    RtWorld *rw = rt_world(rt, w);
    const KlyKdlNode *tn = kly_kdl_child(node, "tiles");
    if (!rw || !tn) return true;
    const char *name = kly_kdl_as_str(kly_kdl_get_prop(tn, "tileset"), NULL);
    const RtTileset *t = rt_tileset_find(rt, name);
    if (!t) {
        kly_log_warn("world %s: zone tiles use unknown tileset \"%s\"; skipped", kly_world_key(w), name ? name : "");
        return true;
    }
    if (t != world_grid_tileset(rt, rw)) kly_log_warn("world %s: zone tiles use tileset \"%s\", not the world's", kly_world_key(w), name);
    KlyTilesetError te;
    if (!kly_tile_section_read_kdl(rw->tiles, &t->ts, tn, &te)) {
        kly_sb_appendf(err, "tiles section, line %u: %s\n", te.line, te.msg);
        return false;
    }
    return true;
}

static void remove_zone_tiles(KlyRuntime *rt, RtWorld *rw, KlyZoneKey zone);

/* The zone read failed after its tiles were read: take them out again. */
static void tiles_discard(void *user, KlyWorld *w, KlyZoneKey zone) {
    KlyRuntime *rt = user;
    RtWorld *rw = rt_world(rt, w);
    if (rw) remove_zone_tiles(rt, rw, zone);
}

void rt_tiles_register_section(KlyRuntime *rt) {
    kly_project_register_zone_section(rt->project, &(KlyZoneSectionDesc){
        .name = "tiles", .write = tiles_write, .read = tiles_read, .user = rt, .discard = tiles_discard });
}

typedef struct TileList {
    KlyVec(KlyIVec3) cells;
    KlyVec(uint32_t) layers;
} TileList;

static void collect_tile(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell c) {
    KLY_UNUSED(c);
    TileList *l = user;
    kly_vec_push(&l->cells, kly_iv3(x, y, z));
    kly_vec_push(&l->layers, layer);
}

/* Removes the tiles a zone owns from its world's grid. */
static void remove_zone_tiles(KlyRuntime *rt, RtWorld *rw, KlyZoneKey zone) {
    const RtTileset *t = world_grid_tileset(rt, rw);
    int32_t per[3];
    if (!t || !kly_tile_grid_count(rw->tiles) || !tiles_per_cell(rw->world, &t->ts, per)) return;
    uint32_t n;
    const KlyIVec3 *cells = kly_world_zone_cells(rw->world, zone, &n);
    TileList l = { 0 };
    for (uint32_t i = 0; i < n; ++i) kly_tile_grid_visit(rw->tiles, cell_tile_box(per, cells[i]), collect_tile, &l);
    for (uint32_t i = 0; i < l.cells.len; ++i)
        kly_tile_grid_set(rw->tiles, l.cells.data[i].x, l.cells.data[i].y, l.cells.data[i].z, l.layers.data[i],
                          KLY_TILE_CELL_NONE);
    kly_vec_free(&l.cells);
    kly_vec_free(&l.layers);
}

/* ---- static mesh instances (pure; any thread) ---- */

static void read_floats(const KlyKdlNode *n, float *out, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) out[i] = (float)kly_kdl_as_float(kly_kdl_get_arg(n, i), out[i]);
}

typedef struct TileInstCtx {
    const RtTileset *t;
    KlyDVec3 origin;          /* zone origin (metres) */
    RtInstanceVec *out;
} TileInstCtx;

static void tile_instance(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell c) {
    KLY_UNUSED(layer);
    TileInstCtx *tc = user;
    if (c.tile >= tc->t->ts.tiles.len || !tc->t->mesh_models[c.tile]) return;
    const double *g = tc->t->ts.grid;
    /* Kit meshes sit on the cell's floor, centred in X and Z. */
    KlyVec3 pos = kly_v3((float)((x + 0.5) * g[0] - tc->origin.x), (float)(y * g[1] - tc->origin.y),
                         (float)((z + 0.5) * g[2] - tc->origin.z));
    uint8_t xf = c.xform & KLY_XFORM_MASK;
    KlyQuat rot = kly_quat_axis_angle(kly_v3(0, 1, 0), (float)(xf & KLY_XFORM_ROT_MASK) * (KLY_PI * 0.5f));
    KlyVec3 scale = kly_v3((xf & KLY_XFORM_MIRROR) ? -1.0f : 1.0f, 1, 1);
    kly_vec_push(tc->out, (RtStaticInstance){ tc->t->mesh_models[c.tile], 0, kly_mat4_trs(pos, rot, scale), 0,
                                              tc->t->mesh_materials ? tc->t->mesh_materials[c.tile] : 0 });
}

static void grid_instances(const RtTileset *t, const KlyTileGrid *g, KlyDVec3 origin, RtInstanceVec *out) {
    KlyCellBox box;
    if (!t || !g || !kly_tile_grid_bounds(g, &box)) return;
    TileInstCtx tc = { t, origin, out };
    kly_tile_grid_visit(g, box, tile_instance, &tc);
}

/* Entities of a zone that timeline activation tracks may hide, from its
 * directors: the GUIDs they bind to roles their timelines' activation
 * tracks use, and their own GUIDs when a track targets the director. */
static void zone_activation_targets(const KlyRuntime *rt, const KlyKdlDoc *doc, KlyMap *out) {
    kly_kdl_foreach_child(&doc->root, n) {
        if (strcmp(n->name, "entity") != 0) continue;
        const KlyKdlNode *d = kly_kdl_child(n, "KlyDirector");
        if (!d) continue;
        uint64_t tl = kly_kdl_as_uint(kly_kdl_get_prop(d, "timeline"), 0);
        if (rt_anim_activation_role(rt, tl, NULL)) kly_map_set(out, kly_kdl_as_uint(kly_kdl_get_arg(n, 0), 0), 1);
        const KlyKdlNode *bs = kly_kdl_child(d, "bindings");
        if (!bs) continue;
        kly_kdl_foreach_child(bs, b) {
            const char *role = kly_kdl_as_str(kly_kdl_get_prop(b, "role"), NULL);
            uint64_t guid = kly_kdl_as_uint(kly_kdl_get_prop(b, "guid"), 0);
            if (role && role[0] && guid && rt_anim_activation_role(rt, tl, role)) kly_map_set(out, guid, 1);
        }
    }
}

void rt_zone_static_instances(const KlyRuntime *rt, KlyWorld *w, KlyIVec3 anchor, const char *text, size_t len,
                              const KlyTileGrid *extra_tiles, RtInstanceVec *out) {
    KlyDVec3 origin = kly_world_cell_origin(w, anchor);
    RtWorld *rw = rt_world(rt, w);
    if (extra_tiles && rw) grid_instances(world_grid_tileset((KlyRuntime *)rt, rw), extra_tiles, origin, out);
    if (!text) return;
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    if (!kly_kdl_parse(&doc, (KlyStr){ text, len })) {
        kly_kdl_free(&doc);
        return;
    }
    KlyMap targets = { 0 };
    zone_activation_targets(rt, &doc, &targets);
    kly_kdl_foreach_child(&doc.root, n) {
        if (strcmp(n->name, "entity") == 0) {
            const KlyKdlNode *sm = kly_kdl_child(n, "KlyStaticMesh");
            /* animated and moving entities (KlyDynamic, a body that isn't
             * static) are drawn on their own, never batched (runtime_movers.c) */
            if (!sm || kly_kdl_child(n, "KlyAnimPlayer") || kly_kdl_child(n, "KlySkinnedMesh") || kly_kdl_child(n, "KlyDynamic"))
                continue;
            const KlyKdlNode *rb = kly_kdl_child(n, "KlyRigidBody");
            if (rb && kly_kdl_as_int(kly_kdl_get_prop(rb, "motion"), 0) != 0) continue;
            uint64_t model = kly_kdl_as_uint(kly_kdl_get_prop(sm, "asset"), 0);
            if (!model || !rt->render || !rt_render_has_model(rt->render, model)) continue;
            KlyTransform t = kly_transform_identity();
            const KlyKdlNode *tn = kly_kdl_child(n, "KlyTransform");
            if (tn) {
                const KlyKdlNode *c;
                if ((c = kly_kdl_child(tn, "pos"))) read_floats(c, &t.pos.x, 3);
                if ((c = kly_kdl_child(tn, "rot"))) read_floats(c, &t.rot.x, 4);
                if ((c = kly_kdl_child(tn, "scale"))) read_floats(c, &t.scale.x, 3);
            }
            uint32_t mesh = (uint32_t)kly_kdl_as_int(kly_kdl_get_prop(sm, "mesh"), 0);
            uint64_t material = kly_kdl_as_uint(kly_kdl_get_prop(sm, "material"), 0);
            uint64_t guid = kly_kdl_as_uint(kly_kdl_get_arg(n, 0), 0);
            /* what activation tracks may hide keeps an instance of its own:
             * an authored KlyVisibility, a track's GUID or a role a director
             * here binds (runtime_anim.c) */
            bool own = kly_kdl_child(n, "KlyVisibility") != NULL || kly_map_has(&targets, guid) ||
                       rt_anim_activation_guid(rt, guid);
            kly_vec_push(out, (RtStaticInstance){ model, mesh, kly_transform_matrix(t), guid, material, own });
        } else if (strcmp(n->name, "section") == 0 && rw) {
            const char *sname = kly_kdl_as_str(kly_kdl_get_arg(n, 0), "");
            const KlyKdlNode *tn = kly_kdl_child(n, "tiles");
            if (strcmp(sname, "tiles") != 0 || !tn) continue;
            const RtTileset *t = rt_tileset_find(rt, kly_kdl_as_str(kly_kdl_get_prop(tn, "tileset"), NULL));
            if (!t) continue;
            KlyTileGrid *g = kly_tile_grid_create();
            KlyTilesetError te;
            if (kly_tile_section_read_kdl(g, &t->ts, tn, &te)) grid_instances(t, g, origin, out);
            kly_tile_grid_destroy(g);
        }
    }
    kly_map_free(&targets);
    kly_kdl_free(&doc);
}

static RtBatch *cook_blob(KlyRuntime *rt, const KlyZoneRef *z, const RtBlob *b) {
    if (!rt->render) return NULL;
    RtInstanceVec inst = { 0 };
    rt_zone_static_instances(rt, z->world, z->anchor, b->text, b->text_len, b->gen_tiles, &inst);
    RtBatch *batch = inst.len ? rt_render_cook(rt->render, inst.data, inst.len) : NULL;
    kly_vec_free(&inst);
    return batch;
}

static size_t blob_size(const RtBlob *b) {
    return b->text_len + b->spawns.len * sizeof(RtSpawn) + (b->batch ? rt_render_batch_bytes(b->batch) : 0) +
           kly_terrain_zone_blob_bytes(&b->terrain);
}

/* ---- loader callbacks ---- */

/* Every real zone goes through the loader, so saves and agents see its
 * lifecycle even when it has no file (empty zones cost an empty read). */
static bool ld_has_content(void *user, const KlyZoneRef *z) {
    KLY_UNUSED(user);
    return !z->implicit;
}

static bool ld_read(void *user, const KlyZoneRef *z, KlyZoneBlob *out) { /* [job] */
    KlyRuntime *rt = user;
    RtBlob *b = KLY_NEW(RtBlob);
    b->text = zone_source(rt, z->world, z->key, z->anchor, &b->text_len);
    RtWorld *rw = rt_world(rt, z->world);
    kly_world_read_lock(z->world);
    b->generated = kly_world_zone_generator(z->world, z->key).generated;
    if (rw && rw->terrain) /* settings are immutable while the game runs */
        kly_terrain_read_zone(z->world, kly_terrain_settings(rw->terrain), rt->project_path, z->key, &b->terrain);
    kly_world_read_unlock(z->world);
    if (!b->generated) b->batch = cook_blob(rt, z, b);
    out->data = b;
    out->size = blob_size(b);
    return true;
}

static uint64_t lattice_key(void *user, int32_t bx, int32_t by, int32_t bz) {
    KlyWorld *w = user;
    KlyIVec3 c = kly_iv3(bx, by, bz);
    KlyZoneKey k = kly_world_zone_at_cell(w, c);
    return k ? k : kly_zone_key(kly_world_key(w), c);
}

/* The world file's `generator name="..."` node is the generator's parameters. */
static const KlyKdlNode *generator_params(KlyWorld *w, const char *name) {
    kly_kdl_foreach_child(&kly_world_extras(w)->root, n) {
        if (strcmp(n->name, "generator") != 0) continue;
        const char *gn = kly_kdl_as_str(kly_kdl_get_prop(n, "name"), NULL);
        if (gn && name && strcmp(gn, name) == 0) return n;
    }
    return NULL;
}

/* Runs the generators of a zone's cells into a sink (tiles into
 * sink->tiles). The caller holds the world's reader lock. */
static bool generate_cells(KlyRuntime *rt, KlyWorld *world, KlyZoneKey key, KlyZoneSink *sink, uint32_t *version,
                           uint32_t *ran) {
    RtWorld *rw = rt_world(rt, world);
    const RtTileset *t = rw ? world_grid_tileset(rt, rw) : NULL;
    int32_t per[3] = { 0, 0, 0 };
    bool tiled = t && tiles_per_cell(world, &t->ts, per) && per[0] >= 3 && per[1] >= 3 && per[2] >= 3;
    KlyWfcLattice lat = { 0 };
    if (tiled) {
        lat.ts = &t->ts;
        memcpy(lat.block_tiles, per, sizeof per);
        lat.world_seed = kly_world_seed(world);
        lat.key = lattice_key;
        lat.key_user = world;
    }
    uint32_t n;
    const KlyIVec3 *cells = kly_world_zone_cells(world, key, &n);
    bool ok = true;
    for (uint32_t i = 0; i < n && ok; ++i) {
        const char *wk = kly_world_key(world);
        KlyZoneGenId id = kly_zone_generator_find(rt->zonegen, wk, cells[i].x, cells[i].y, cells[i].z);
        /* copied: a module reload on the main thread may unregister it meanwhile */
        char gname[128];
        uint32_t gver = 0;
        if (!id || !kly_zone_generator_info(rt->zonegen, id, gname, sizeof gname, &gver)) continue; /* none here (yet) */
        KlyZoneGenRequest req = {
            .world_key = wk, .world_seed = kly_world_seed(world), .zone_key = key, .cell = cells[i],
            .tiles = tiled ? cell_tile_box(per, cells[i]) : kly_cell_box(0, 0, 0, 0, 0, 0),
            .seams = tiled ? &lat : NULL, .params = generator_params(world, gname) };
        ok = kly_zone_generate(rt->zonegen, &req, sink, NULL);
        if (version) *version = gver;
        if (ran) (*ran)++;
    }
    return ok;
}

bool kly_runtime_generate_zone(KlyRuntime *rt, KlyWorld *world, KlyZoneKey zone, KlyZoneSink *out, uint32_t *version) {
    uint32_t ran = 0;
    kly_world_read_lock(world);
    KlyZoneKey key = kly_world_zone_resolve(world, zone);
    bool ok = key && generate_cells(rt, world, key, out, version, &ran);
    kly_world_read_unlock(world);
    return ok && ran > 0;
}

/* Generation queries zones at arbitrary cells (seams), so it runs under the
 * reader lock throughout; edits on the main thread wait for it. */
static bool ld_generate(void *user, const KlyZoneRef *z, KlyZoneBlob *blob) { /* [job] */
    KlyRuntime *rt = user;
    kly_world_read_lock(z->world);
    RtBlob *b = blob->data;
    b->gen_tiles = kly_tile_grid_create();
    KlyZoneSink sink;
    kly_zone_sink_init(&sink, b->gen_tiles);
    bool ok = generate_cells(rt, z->world, z->key, &sink, NULL, NULL);
    kly_world_read_unlock(z->world);
    kly_vec_foreach(KlyZoneSpawn, sp, &sink.spawns)
        kly_vec_push(&b->spawns, (RtSpawn){ sp->id, kly_strdup(sp->type ? sp->type : ""), sp->pos, sp->rot });
    kly_zone_sink_free(&sink);
    b->batch = cook_blob(rt, z, b);
    blob->size = blob_size(b);
    return ok;
}

static void insert_sorted(RtKeyVec *v, KlyZoneKey k) {
    uint32_t i = 0;
    while (i < v->len && v->data[i] < k) ++i;
    if (i < v->len && v->data[i] == k) return;
    kly_vec_insert_at(v, i, k);
}

static void remove_sorted(RtKeyVec *v, KlyZoneKey k) {
    for (uint32_t i = 0; i < v->len; ++i)
        if (v->data[i] == k) {
            kly_vec_remove_at(v, i);
            return;
        }
}

static void spawn_generated(KlyRuntime *rt, RtWorld *rw, const KlyZoneRef *z, const RtBlob *b, KlyEntity zone_e) {
    KlyEcs *ecs = rt->ecs;
    kly_vec_foreach(const RtSpawn, sp, &b->spawns) {
        if (kly_entity_by_guid(ecs, sp->id)) continue; /* already live (moved here and kept) */
        KlyEntity e = kly_entity_new(ecs);
        kly_entity_set_guid(ecs, e, sp->id);
        KlyTransform *t = kly_ensure(ecs, e, KlyTransform);
        t->pos = sp->pos;
        t->rot = sp->rot;
        if (sp->type[0]) kly_entity_set_name(ecs, e, sp->type);
        kly_add_id(ecs, e, kly_pair(KLY_ID(InZone), zone_e));
        if (rw->entity) kly_add_id(ecs, e, kly_pair(KLY_ID(InWorld), rw->entity));
        if (rt->desc.hooks.spawn) rt->desc.hooks.spawn(rt->desc.hooks.user, rt, e, sp->type);
    }
    KlyCellBox box;
    if (b->gen_tiles && kly_tile_grid_bounds(b->gen_tiles, &box)) kly_tile_grid_copy_box(rw->tiles, b->gen_tiles, box);
    KLY_UNUSED(z);
}

/* ---- tile entities ----
 * A tile whose definition has a `spawn` (KlyTileDef.spawn: a door's
 * collision box and door component) brings an entity with it: made here
 * for every such tile of a zone as the zone is instantiated, placed like
 * the tile's mesh (the spawn's offset turned and mirrored with the tile),
 * in the zone like its authored entities, so it goes with the zone. Its
 * GUID comes from the world, the tile cell and the layer
 * (kly_tile_spawn_guid), so saves and replays find it again. Tiles are
 * visited in grid order, so entity ids are a function of the session. */

typedef struct TileSpawnCtx {
    KlyRuntime *rt;
    RtWorld *rw;
    const RtTileset *t;
    KlyDVec3 origin;          /* zone origin (metres) */
    KlyEntity zone_e;
    uint32_t count;
} TileSpawnCtx;

static void spawn_components(KlyRuntime *rt, KlyEntity e, const KlyKdlNode *n, const char *what) {
    KlyEcs *ecs = rt->ecs;
    KlySerialCtx ctx = kly_serial_ctx(kly_ecs_types(ecs));
    kly_kdl_foreach_child(n, c) {
        if (strcmp(c->name, "offset") == 0) continue;
        KlyId id = kly_component_lookup(ecs, c->name);
        const KlyTypeDesc *t = id ? kly_component_type(ecs, id) : NULL;
        if (!t) {
            kly_log_warn("runtime: %s: unknown component \"%s\" in its spawn (skipped)", what, c->name);
            continue;
        }
        if (!t->size) {
            kly_add_id(ecs, e, id);
            continue;
        }
        void *tmp = kly_alloc_aligned(t->size, t->align);
        kly_value_init(ctx.types, t->id, tmp, 1);
        if (kly_serial_read_kdl(&ctx, t->id, tmp, c)) kly_set_id(ecs, e, id, tmp);
        else kly_log_warn("runtime: %s: invalid %s in its spawn (skipped)", what, c->name);
        kly_value_fini(ctx.types, t->id, tmp, 1);
        kly_free_aligned(tmp);
    }
}

static void spawn_tile(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell c) {
    TileSpawnCtx *sc = user;
    if (c.tile >= sc->t->ts.tiles.len) return;
    const KlyTileDef *def = &sc->t->ts.tiles.data[c.tile];
    if (!def->spawn) return;
    KlyEcs *ecs = sc->rt->ecs;
    uint64_t guid = kly_tile_spawn_guid(kly_world_key(sc->rw->world), x, y, z, layer);
    if (kly_entity_by_guid(ecs, guid)) return; /* already live (moved here and kept) */
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    if (!kly_kdl_parse(&doc, kly_str(def->spawn)) || !doc.root.first_child) {
        kly_kdl_free(&doc);
        return;
    }
    const KlyKdlNode *n = doc.root.first_child;
    char what[160];
    snprintf(what, sizeof what, "tileset %s, tile %s", sc->t->name, def->name);
    /* Placed exactly like the tile's mesh (tile_instance). */
    const double *g = sc->t->ts.grid;
    KlyVec3 pos = kly_v3((float)((x + 0.5) * g[0] - sc->origin.x), (float)(y * g[1] - sc->origin.y),
                         (float)((z + 0.5) * g[2] - sc->origin.z));
    uint8_t xf = c.xform & KLY_XFORM_MASK;
    KlyQuat rot = kly_quat_axis_angle(kly_v3(0, 1, 0), (float)(xf & KLY_XFORM_ROT_MASK) * (KLY_PI * 0.5f));
    float off[3] = { 0, 0, 0 };
    const KlyKdlNode *on = kly_kdl_child(n, "offset");
    if (on) read_floats(on, off, 3);
    if (xf & KLY_XFORM_MIRROR) off[0] = -off[0];
    pos = kly_v3_add(pos, kly_quat_rotate(rot, kly_v3(off[0], off[1], off[2])));
    KlyEntity e = kly_entity_new(ecs);
    kly_entity_set_guid(ecs, e, guid);
    const char *name = kly_kdl_as_str(kly_kdl_get_prop(n, "name"), def->name);
    if (name && name[0]) kly_entity_set_name(ecs, e, name);
    spawn_components(sc->rt, e, n, what);
    KlyTransform *t = kly_ensure(ecs, e, KlyTransform);
    t->pos = pos;
    t->rot = kly_quat_norm(kly_quat_mul(rot, t->rot));
    kly_add_id(ecs, e, kly_pair(KLY_ID(InZone), sc->zone_e));
    if (sc->rw->entity) kly_add_id(ecs, e, kly_pair(KLY_ID(InWorld), sc->rw->entity));
    sc->count++;
    kly_kdl_free(&doc);
}

/* The spawns of the tiles a zone owns. */
static void spawn_tile_entities(KlyRuntime *rt, RtWorld *rw, const KlyZoneRef *z, KlyEntity zone_e) {
    const RtTileset *t = world_grid_tileset(rt, rw);
    int32_t per[3];
    if (!t || !kly_tile_grid_count(rw->tiles) || !tiles_per_cell(rw->world, &t->ts, per)) return;
    bool any = false;
    kly_vec_foreach(const KlyTileDef, d, &t->ts.tiles) any |= d->spawn != NULL;
    if (!any) return;
    TileSpawnCtx sc = { rt, rw, t, kly_world_cell_origin(rw->world, z->anchor), zone_e, 0 };
    uint32_t n;
    const KlyIVec3 *cells = kly_world_zone_cells(rw->world, z->key, &n);
    for (uint32_t i = 0; i < n; ++i) kly_tile_grid_visit(rw->tiles, cell_tile_box(per, cells[i]), spawn_tile, &sc);
    rt->tile_spawns += sc.count;
}

/* A zone file whose entities include one that is already live: a
 * zone-local entity that left this zone for a neighbour, which stayed
 * loaded while this zone was unloaded. The live entity wins (it carries the
 * newer state, and the save holds its tombstone here and its record in its
 * new zone): its authored record is dropped from this load, which keeps
 * every other entity. Depends only on which GUIDs are live, so it is
 * deterministic. Returns the filtered text (NULL if nothing was dropped). */
static char *drop_live_entities(KlyRuntime *rt, const char *text, size_t len, uint32_t *dropped) {
    *dropped = 0;
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    if (!kly_kdl_parse(&doc, (KlyStr){ text, len })) {
        kly_kdl_free(&doc);
        return NULL;
    }
    KlyKdlNode *prev = NULL;
    for (KlyKdlNode *n = doc.root.first_child; n;) {
        KlyKdlNode *next = n->next;
        const KlyKdlValue *gv = strcmp(n->name, "entity") == 0 ? kly_kdl_get_arg(n, 0) : NULL;
        uint64_t guid = gv && gv->type == KLY_KDL_INT ? kly_kdl_as_uint(gv, 0) : 0;
        if (guid && kly_entity_by_guid(rt->ecs, guid)) {
            if (prev) prev->next = next;
            else doc.root.first_child = next;
            if (doc.root.last_child == n) doc.root.last_child = prev;
            doc.root.child_count--;
            (*dropped)++;
            kly_log_info("runtime: zone entity %016llx is already live elsewhere; keeping the live one",
                         (unsigned long long)guid);
        } else {
            prev = n;
        }
        n = next;
    }
    char *out = NULL;
    if (*dropped) {
        KlyStrBuf sb = { 0 };
        kly_kdl_write(&doc.root, &sb);
        out = kly_strdup(kly_sb_cstr(&sb));
        kly_sb_free(&sb);
    }
    kly_kdl_free(&doc);
    return out;
}

static bool zone_read(KlyRuntime *rt, const KlyZoneRef *z, const char *text, size_t len) {
    char id[KLY_ZONE_FQID_MAX];
    kly_world_zone_fqid(z->world, z->key, id, sizeof id);
    KlyStrBuf err = { 0 };
    bool ok = kly_zone_read(z->world, z->key, (KlyStr){ text, len }, id, &err);
    if (!ok) {
        /* Nothing was created: retry without entities that are live already. */
        uint32_t dropped;
        char *filtered = drop_live_entities(rt, text, len, &dropped);
        if (filtered) {
            kly_sb_clear(&err);
            ok = kly_zone_read(z->world, z->key, kly_str(filtered), id, &err);
            kly_free(filtered);
        }
    }
    if (!ok) kly_log_error("runtime: zone %s failed to load: %s", id, kly_sb_cstr(&err));
    kly_sb_free(&err);
    return ok;
}

/* ---- hidden static meshes in HLODs ----
 * A zone's HLOD is baked from its file, where it isn't instantiated, so
 * its entities' KlyVisibility isn't there to consult. The static meshes
 * hidden when a zone unloads (KlyVisibility false on a KlyStaticMesh that
 * doesn't move) are kept per zone (sorted GUIDs) and left out of its
 * level-0 bake; a change marks the zone's HLODs stale at the next tick, so
 * they rebake in the background without them (or with them again). The
 * sets are saved with the game (RT_CHUNK_HIDDEN), so a loaded game's far
 * zones look as they did. Presentation only: nothing reads them back into
 * the simulation. */

typedef KlyVec(uint64_t) GuidVec;

static int cmp_guid(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

/* Replaces a zone's set (sorted, NULL / 0 = none); main thread. */
static void hidden_set(KlyRuntime *rt, uint64_t zone, const uint64_t *guids, uint32_t n) {
    kly_mutex_lock(&rt->hlod_lock);
    GuidVec *old = (GuidVec *)(uintptr_t)kly_map_get_or(&rt->hlod_hidden, zone, 0);
    bool same = old ? old->len == n && (!n || memcmp(old->data, guids, sizeof(uint64_t) * n) == 0) : n == 0;
    if (!same) {
        if (old) {
            kly_vec_free(old);
            kly_free(old);
            kly_map_remove(&rt->hlod_hidden, zone);
        }
        if (n) {
            GuidVec *v = KLY_NEW(GuidVec);
            for (uint32_t i = 0; i < n; i++) kly_vec_push(v, guids[i]);
            kly_map_set(&rt->hlod_hidden, zone, (uint64_t)(uintptr_t)v);
        }
    }
    kly_mutex_unlock(&rt->hlod_lock);
    if (!same) kly_vec_push(&rt->hlod_hidden_dirty, zone);
}

/* At unload: the zone's hidden static meshes. */
static void hidden_capture(KlyRuntime *rt, const KlyZoneRef *z) {
    KlyEntity zone_e = kly_world_zone_entity(z->world, z->key);
    GuidVec v = { 0 };
    if (!rt->q_hidden_static)
        rt->q_hidden_static = kly_query_new(rt->ecs, &(KlyQueryDesc){ .terms = {
            { KLY_ID(KlyStaticMesh), KLY_ACCESS_READ, KLY_OPER_AND }, { KLY_ID(KlyVisibility), KLY_ACCESS_READ, KLY_OPER_AND } } });
    KlyIter it = kly_query_iter(rt->ecs, rt->q_hidden_static);
    while (kly_query_next(&it)) {
        const KlyVisibility *vis = kly_field(&it, KlyVisibility, 1);
        for (uint32_t i = 0; i < it.count; ++i) {
            KlyEntity e = it.entities[i];
            if (vis[i].visible || kly_target(rt->ecs, e, KLY_ID(InZone), 0) != zone_e || rt_entity_moves(rt, e)) continue;
            uint64_t guid = kly_entity_guid(rt->ecs, e);
            if (guid) kly_vec_push(&v, guid);
        }
    }
    if (v.len > 1) qsort(v.data, v.len, sizeof(uint64_t), cmp_guid);
    hidden_set(rt, z->key, v.data, v.len);
    kly_vec_free(&v);
}

/* [job] Drops a zone's hidden static meshes from its bake's instances. */
static void hidden_filter(KlyRuntime *rt, uint64_t zone, RtInstanceVec *inst) {
    kly_mutex_lock(&rt->hlod_lock);
    const GuidVec *v = (const GuidVec *)(uintptr_t)kly_map_get_or(&rt->hlod_hidden, zone, 0);
    if (v && v->len) {
        uint32_t n = 0;
        for (uint32_t i = 0; i < inst->len; i++) {
            uint64_t g = inst->data[i].entity_guid;
            if (g && bsearch(&g, v->data, v->len, sizeof(uint64_t), cmp_guid)) continue;
            inst->data[n++] = inst->data[i];
        }
        inst->len = n;
    }
    kly_mutex_unlock(&rt->hlod_lock);
}

void rt_hlod_hidden_apply(KlyRuntime *rt) {
    if (!rt->hlod_hidden_dirty.len) return;
    kly_vec_foreach(uint64_t, k, &rt->hlod_hidden_dirty) {
        KlyWorld *w = NULL;
        KlyZoneKey key = kly_project_zone_resolve(rt->project, *k, &w);
        if (w && key && rt->stream) kly_stream_zone_changed(rt->stream, w, key);
    }
    kly_vec_clear(&rt->hlod_hidden_dirty);
}

static void hidden_clear(void *user) {
    KlyRuntime *rt = user;
    uint32_t n = rt->hlod_hidden.count;
    uint64_t *keys = KLY_NEW_ARRAY(uint64_t, n ? n : 1);
    if (n) memcpy(keys, rt->hlod_hidden.keys, sizeof(uint64_t) * n);
    for (uint32_t i = 0; i < n; i++) hidden_set(rt, keys[i], NULL, 0);
    kly_free(keys);
}

static void hidden_write(void *user, KlyBinWriter *w) {
    KlyRuntime *rt = user;
    /* zones in key order: the same bytes whatever order they unloaded in */
    uint32_t n = rt->hlod_hidden.count;
    uint64_t *keys = KLY_NEW_ARRAY(uint64_t, n ? n : 1);
    if (n) memcpy(keys, rt->hlod_hidden.keys, sizeof(uint64_t) * n);
    if (n > 1) qsort(keys, n, sizeof(uint64_t), cmp_guid);
    kly_bin_varu(w, 1); /* version */
    kly_bin_varu(w, n);
    for (uint32_t i = 0; i < n; i++) {
        const GuidVec *v = (const GuidVec *)(uintptr_t)kly_map_get_or(&rt->hlod_hidden, keys[i], 0);
        kly_bin_u64(w, keys[i]);
        kly_bin_varu(w, v->len);
        kly_vec_foreach(const uint64_t, g, v) kly_bin_u64(w, *g);
    }
    kly_free(keys);
}

static bool hidden_read(void *user, KlyBinReader *r, KlyStrBuf *warnings) {
    KlyRuntime *rt = user;
    uint64_t version = kly_bin_read_varu(r);
    if (version != 1) {
        kly_sb_appendf(warnings, "hidden statics chunk version %llu is not supported\n", (unsigned long long)version);
        return false;
    }
    hidden_clear(rt);
    uint64_t n = kly_bin_read_varu(r);
    GuidVec v = { 0 };
    for (uint64_t i = 0; i < n && !r->failed; i++) {
        uint64_t zone = kly_bin_read_u64(r), m = kly_bin_read_varu(r);
        kly_vec_clear(&v);
        for (uint64_t k = 0; k < m && !r->failed; k++) kly_vec_push(&v, kly_bin_read_u64(r));
        if (!r->failed) hidden_set(rt, zone, v.data, v.len);
    }
    kly_vec_free(&v);
    if (r->failed) kly_sb_appendf(warnings, "hidden statics chunk is truncated\n");
    return !r->failed;
}

uint32_t rt_hlod_hidden_count(const KlyRuntime *rt) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < rt->hlod_hidden.count; i++) n += ((const GuidVec *)(uintptr_t)rt->hlod_hidden.values[i])->len;
    return n;
}

void rt_hlod_hidden_init(KlyRuntime *rt) {
    kly_save_register_chunk(rt->save, &(KlySaveChunkDesc){ .id = RT_CHUNK_HIDDEN, .name = "hidden statics", .write = hidden_write,
                                                           .read = hidden_read, .clear = hidden_clear, .user = rt });
}

void rt_hlod_hidden_free(KlyRuntime *rt) {
    for (uint32_t i = 0; i < rt->hlod_hidden.count; i++) {
        GuidVec *v = (GuidVec *)(uintptr_t)rt->hlod_hidden.values[i];
        kly_vec_free(v);
        kly_free(v);
    }
    kly_map_free(&rt->hlod_hidden);
    kly_vec_free(&rt->hlod_hidden_dirty);
    if (rt->q_hidden_static) kly_query_free(rt->ecs, rt->q_hidden_static);
    rt->q_hidden_static = NULL;
}

static bool ld_instantiate(void *user, const KlyZoneRef *z, const KlyZoneBlob *blob) {
    KlyRuntime *rt = user;
    const RtBlob *b = blob->data;
    RtWorld *rw = rt_world(rt, z->world);
    KlyEntity zone_e = kly_world_zone_entity(z->world, z->key);
    rt_physics_ensure(rt, rw, z->anchor);
    if (b && b->text && !zone_read(rt, z, b->text, b->text_len)) return false;
    if (b && b->generated) spawn_generated(rt, rw, z, b, zone_e);
    rt_tiles_zone_loaded(rt, rw, z->key);
    spawn_tile_entities(rt, rw, z, zone_e);
    if (rw->terrain) kly_terrain_zone_loaded(rw->terrain, z->key, b ? &b->terrain : NULL);
    /* Authored state is the baseline; then the save's chunk and parked
     * globals, then agents that live here. */
    kly_save_zone_loaded(rt->save, z->key);
    rt_assign_worlds(rt);
    rt_physics_register_zone(rt, rw, zone_e, z->anchor);
    kly_agents_zone_full(rt->agents, z->key);
    if (b && b->batch && rt->render) {
        RtGpuZone *gz = rt_render_upload(rt->render, b->batch);
        if (gz) kly_map_set(&rt->render_zones, z->key, (uint64_t)(uintptr_t)gz);
        rt->zones_cooked++;
    }
    insert_sorted(&rt->instantiated, z->key);
    rw->instantiated++;
    return true;
}

static void ld_uninstantiate(void *user, const KlyZoneRef *z) {
    KlyRuntime *rt = user;
    RtWorld *rw = rt_world(rt, z->world);
    kly_agents_zone_unfull(rt->agents, z->key);
    hidden_capture(rt, z); /* before its entities go: what its HLODs leave out */
    kly_save_zone_unloading(rt->save, z->key);
    kly_zone_despawn(z->world, z->key);
    rt_tiles_zone_unloaded(rt, z->key);
    remove_zone_tiles(rt, rw, z->key);
    if (rw->terrain) kly_terrain_zone_unloaded(rw->terrain, z->key);
    uint64_t gz;
    if (kly_map_get(&rt->render_zones, z->key, &gz)) {
        rt_render_gpu_free(rt->render, (RtGpuZone *)(uintptr_t)gz);
        kly_map_remove(&rt->render_zones, z->key);
    }
    remove_sorted(&rt->instantiated, z->key);
    rw->instantiated--;
}

static void ld_free_blob(void *user, const KlyZoneRef *z, KlyZoneBlob *blob) {
    KLY_UNUSED(user), KLY_UNUSED(z);
    rt_blob_free(blob->data);
    blob->data = NULL;
}

/* ---- HLODs ---- */

typedef struct RtHlodHandle {
    RtBatch *batch;
    RtGpuZone *gpu;
} RtHlodHandle;

/* Cell whose minimum corner is the node's origin. */
static KlyIVec3 node_origin(KlyHlodKey k) {
    return kly_iv3(k.block.x * (1 << k.level), k.block.y * (1 << k.level), k.block.z * (1 << k.level));
}

static RtHlodMesh *baked(KlyRuntime *rt, uint64_t id) {
    kly_mutex_lock(&rt->hlod_lock);
    RtHlodMesh *m = (RtHlodMesh *)(uintptr_t)kly_map_get_or(&rt->hlod_baked, id, 0);
    kly_mutex_unlock(&rt->hlod_lock);
    return m;
}

/* Not baked yet loads as an empty node: the bake that follows makes the
 * streamer reload it. */
static bool ld_load_hlod(void *user, KlyHlodKey node, void **out, size_t *size) { /* [job] */
    KlyRuntime *rt = user;
    RtHlodHandle *h = KLY_NEW(RtHlodHandle);
    RtHlodMesh *m = baked(rt, kly_hlod_id(node));
    if (m) h->batch = rt_render_hlod_batch(rt->render, m);
    kly_mutex_lock(&rt->hlod_lock);
    kly_map_set(&rt->hlod_handles, kly_hlod_id(node), (uint64_t)(uintptr_t)h);
    kly_mutex_unlock(&rt->hlod_lock);
    *out = h;
    *size = h->batch ? rt_render_batch_bytes(h->batch) : 0;
    return true;
}

static void ld_unload_hlod(void *user, KlyHlodKey node, void *handle) {
    KlyRuntime *rt = user;
    RtHlodHandle *h = handle;
    if (!h) return;
    kly_mutex_lock(&rt->hlod_lock);
    if (kly_map_get_or(&rt->hlod_handles, kly_hlod_id(node), 0) == (uint64_t)(uintptr_t)h)
        kly_map_remove(&rt->hlod_handles, kly_hlod_id(node));
    kly_mutex_unlock(&rt->hlod_lock);
    if (h->gpu) rt_render_gpu_free(rt->render, h->gpu);
    rt_render_batch_free(h->batch);
    kly_free(h);
}

static bool ld_bake_hlod(void *user, KlyHlodKey node, uint64_t seed) { /* [job] */
    KlyRuntime *rt = user;
    KLY_UNUSED(seed);
    RtHlodMesh *mesh = NULL;
    if (node.level == 0) {
        /* Level-0 nodes are keyed by the zone's anchor (its location ID),
         * which stays the zone's even when the anchor cell was removed. */
        kly_world_read_lock(node.world);
        KlyZoneKey zk = kly_world_zone_at_anchor(node.world, node.block);
        if (!zk) kly_world_read_unlock(node.world);
        if (zk) {
            size_t len = 0;
            char *text = zone_source(rt, node.world, zk, node.block, &len);
            RtInstanceVec inst = { 0 };
            rt_zone_static_instances(rt, node.world, node.block, text, len, NULL, &inst);
            hidden_filter(rt, zk, &inst); /* static meshes hidden when the zone unloaded */
            /* terrain this zone carries and its foliage, simplified */
            RtWorld *rw = rt_world(rt, node.world);
            KlyTerrainHlod th;
            memset(&th, 0, sizeof th);
            RtMeshPart *parts = NULL;
            uint8_t *images[KLY_PROC_TEX_COUNT] = { 0 };
            uint32_t image_w[KLY_PROC_TEX_COUNT] = { 0 }, image_h[KLY_PROC_TEX_COUNT] = { 0 };
            uint32_t np = 0;
            bool terrain = rw && rw->terrain &&
                           kly_terrain_hlod_zone(node.world, kly_terrain_settings(rw->terrain), rt->project_path, zk,
                                                 text, len, kly_terrain_offsets(rw->terrain), &th);
            kly_world_read_unlock(node.world);
            if (terrain) {
                uint32_t L = kly_terrain_settings(rw->terrain)->layer_count;
                parts = KLY_NEW_ARRAY(RtMeshPart, L + th.foliage_parts.len + 1);
                for (uint32_t m = 0; m < L; ++m) {
                    const KlyTerrainMesh *tm = &th.terrain;
                    uint32_t first = tm->first_index[m], end = tm->first_index[m + 1];
                    if (end > first)
                        parts[np++] = (RtMeshPart){ tm->positions.data, tm->normals.data, tm->uvs.data, tm->positions.len,
                                                    tm->indices.data + first, end - first, th.colors[m] };
                }
                /* foliage by surface: cards with their painterly textures */
                kly_vec_foreach(KlyTerrainHlodPart, fp, &th.foliage_parts) {
                    RtMeshPart part = { th.foliage.positions.data, th.foliage.normals.data, th.foliage.uvs.data,
                                        th.foliage.positions.len, th.foliage.indices.data + fp->first, fp->count, fp->color };
                    if (fp->texture >= 0 && fp->texture < KLY_PROC_TEX_COUNT) {
                        uint32_t ti = (uint32_t)fp->texture;
                        if (!images[ti]) kly_terrain_hlod_part_image(fp, &images[ti], &image_w[ti], &image_h[ti]);
                        if (images[ti]) part.base = (KlyAtlasImage){ image_w[ti], image_h[ti], images[ti], 0 };
                        part.cutout = fp->cutout && images[ti];
                    }
                    parts[np++] = part;
                }
            }
            /* foliage drawn from models: the model's meshes placed by its nodes */
            if (terrain && th.models.len && rt->assets) {
                uint64_t mapped = 0;
                KlyMappedFile mf = { 0 };
                KlyModelView mv;
                bool ok = false;
                kly_vec_foreach(KlyTerrainHlodModel, hm, &th.models) {
                    if (hm->model != mapped) {
                        if (mapped) kly_cooked_unmap(&mf);
                        mapped = hm->model;
                        ok = kly_assets_map(rt->assets, hm->model, &mf) && kly_cooked_model_view(mf.data, mf.size, &mv);
                        if (!ok) memset(&mf, 0, sizeof mf);
                    }
                    if (!ok) continue;
                    /* the instance's variant (as the renderer picks it), its first level */
                    int32_t roots[KLY_FOLIAGE_VARIANTS];
                    uint32_t nvar = kly_cooked_foliage_variants(&mv, roots, KLY_FOLIAGE_VARIANTS);
                    int32_t vroot = nvar ? roots[hm->pick % nvar] : -1;
                    KlyMat4 to_root = kly_mat4_identity();
                    if (vroot >= 0) {
                        KlyMat4 vw = kly_cooked_node_world(&mv, vroot);
                        to_root = kly_mat4_translate(kly_v3(-vw.m[12], -vw.m[13], -vw.m[14]));
                    }
                    bool nodes = false;
                    for (uint32_t n = 0; n < mv.node_count; ++n)
                        if (mv.nodes[n].mesh >= 0 && kly_cooked_node_lod(&mv, (int32_t)n) == 0 &&
                            (vroot < 0 || kly_cooked_node_under(&mv, (int32_t)n, vroot))) {
                            KlyMat4 nw = kly_mat4_mul(to_root, kly_cooked_node_world(&mv, (int32_t)n));
                            kly_vec_push(&inst, (RtStaticInstance){ .model = hm->model, .mesh = (uint32_t)mv.nodes[n].mesh,
                                                                    .transform = kly_mat4_mul(hm->transform, nw) });
                            nodes = true;
                        }
                    for (uint32_t m = 0; !nodes && m < mv.mesh_count; ++m)
                        kly_vec_push(&inst, (RtStaticInstance){ .model = hm->model, .mesh = m, .transform = hm->transform });
                }
                if (mapped && mf.data) kly_cooked_unmap(&mf);
            }
            if (inst.len || np) mesh = rt_render_hlod_bake_parts(rt->render, inst.data, inst.len, parts, np);
            kly_terrain_hlod_free(&th);
            kly_free(parts);
            for (uint32_t i = 0; i < KLY_PROC_TEX_COUNT; ++i) kly_free(images[i]);
            kly_vec_free(&inst);
            kly_free(text);
        }
    } else {
        RtHlodMesh *children[8];
        KlyVec3 offsets[8];
        uint32_t n = 0;
        KlyIVec3 po = node_origin(node);
        for (int i = 0; i < 8; ++i) {
            KlyHlodKey c = { node.world, (uint8_t)(node.level - 1),
                             kly_iv3(node.block.x * 2 + (i & 1), node.block.y * 2 + ((i >> 1) & 1), node.block.z * 2 + (i >> 2)) };
            RtHlodMesh *m = baked(rt, kly_hlod_id(c));
            if (!m) continue;
            /* A child whose shader-graph triangles aren't GPU-baked yet:
             * not now (the bake is retried), so the parent always bakes
             * from final atlases, whatever order the GPU work ran in. */
            if (rt_render_hlod_gpu_pending(m)) return false;
            children[n] = m;
            offsets[n++] = kly_dv3_to_v3(kly_world_rebase_offset(node.world, node_origin(c), po));
        }
        if (n) mesh = rt_render_hlod_bake_parent(rt->render, children, offsets, n);
    }
    kly_mutex_lock(&rt->hlod_lock);
    uint64_t id = kly_hlod_id(node), old;
    if (kly_map_get(&rt->hlod_baked, id, &old) && old) kly_vec_push(&rt->hlod_retired, (RtHlodMesh *)(uintptr_t)old);
    if (mesh) kly_map_set(&rt->hlod_baked, id, (uint64_t)(uintptr_t)mesh);
    else kly_map_remove(&rt->hlod_baked, id);
    rt->hlod_bakes++;
    kly_mutex_unlock(&rt->hlod_lock);
    return true;
}

void rt_loader_init(KlyRuntime *rt, KlyStreamLoader *L) {
    *L = (KlyStreamLoader){
        .user = rt, .has_content = ld_has_content, .read_zone = ld_read, .generate = ld_generate,
        .instantiate = ld_instantiate, .uninstantiate = ld_uninstantiate, .free_blob = ld_free_blob };
    if (rt->render) {
        L->load_hlod = ld_load_hlod;
        L->unload_hlod = ld_unload_hlod;
        L->bake_hlod = ld_bake_hlod;
    }
}

/* GPU copy of a resident HLOD node, uploaded on first use (main thread). */
RtGpuZone *rt_hlod_gpu(KlyRuntime *rt, KlyHlodKey node) {
    kly_mutex_lock(&rt->hlod_lock);
    RtHlodHandle *h = (RtHlodHandle *)(uintptr_t)kly_map_get_or(&rt->hlod_handles, kly_hlod_id(node), 0);
    kly_mutex_unlock(&rt->hlod_lock);
    if (!h || !h->batch) return NULL;
    if (!h->gpu) h->gpu = rt_render_upload(rt->render, h->batch);
    return h->gpu;
}

void rt_hlod_gpu_bakes(KlyRuntime *rt) {
    if (!rt->render || rt_shaders_compiling(rt)) return; /* their shaders first */
    KlyVec(uint64_t) ids = { 0 };
    kly_mutex_lock(&rt->hlod_lock);
    for (uint32_t i = 0; i < rt->hlod_baked.count; i++) {
        RtHlodMesh *m = (RtHlodMesh *)(uintptr_t)rt->hlod_baked.values[i];
        if (m && rt_render_hlod_gpu_pending(m)) kly_vec_push(&ids, rt->hlod_baked.keys[i]);
    }
    kly_mutex_unlock(&rt->hlod_lock);
    kly_vec_foreach(uint64_t, id, &ids) {
        /* Bake jobs only add or replace nodes (never free them while jobs
         * may read): a node read here stays valid. */
        RtHlodMesh *m = baked(rt, *id);
        if (!m || !rt_render_hlod_gpu_pending(m)) continue;
        RtHlodMesh *done = rt_render_hlod_bake_gpu(rt->render, m);
        if (!done) continue;
        kly_mutex_lock(&rt->hlod_lock);
        if (kly_map_get_or(&rt->hlod_baked, *id, 0) == (uint64_t)(uintptr_t)m) {
            kly_map_set(&rt->hlod_baked, *id, (uint64_t)(uintptr_t)done);
            kly_vec_push(&rt->hlod_retired, m);
            rt->hlod_gpu_bakes++;
            done = NULL;
        }
        kly_mutex_unlock(&rt->hlod_lock);
        rt_render_hlod_free(done); /* rebaked meanwhile: the newer one wins */
    }
    kly_vec_free(&ids);
}

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

uint64_t rt_hlod_digest(const KlyRuntime *rt, uint32_t *pending) {
    uint32_t n = rt->hlod_baked.count;
    uint64_t *pairs = KLY_NEW_ARRAY(uint64_t, 2 * (size_t)(n ? n : 1));
    *pending = 0;
    for (uint32_t i = 0; i < n; i++) {
        const RtHlodMesh *m = (const RtHlodMesh *)(uintptr_t)rt->hlod_baked.values[i];
        pairs[i] = kly_hash_combine(rt->hlod_baked.keys[i], rt_render_hlod_hash(m));
        *pending += rt_render_hlod_gpu_pending(m);
    }
    qsort(pairs, n, sizeof *pairs, cmp_u64); /* map order is bake completion order */
    uint64_t h = 0x64696765ull;
    for (uint32_t i = 0; i < n; i++) h = kly_hash_combine(h, pairs[i]);
    kly_free(pairs);
    return h;
}

void rt_hlod_refresh_materials(KlyRuntime *rt) {
    kly_mutex_lock(&rt->hlod_lock);
    for (uint32_t i = 0; i < rt->hlod_handles.count; i++) {
        RtHlodHandle *h = (RtHlodHandle *)(uintptr_t)rt->hlod_handles.values[i];
        if (h && h->gpu) rt_render_zone_refresh(rt->render, h->gpu);
    }
    kly_mutex_unlock(&rt->hlod_lock);
}

/* ---- implicit zones ---- */

uint32_t rt_despawn_members(KlyRuntime *rt, KlyEntity zone_entity) {
    KlyEcs *ecs = rt->ecs;
    KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = {
        { kly_pair(KLY_ID(InZone), zone_entity), KLY_ACCESS_NONE, KLY_OPER_AND } } });
    kly_vec_clear(&rt->s_assign);
    for (KlyIter it = kly_query_iter(ecs, q); kly_query_next(&it);)
        for (uint32_t i = 0; i < it.count; ++i) kly_vec_push(&rt->s_assign, it.entities[i]);
    kly_query_free(ecs, q);
    kly_vec_foreach(KlyEntity, e, &rt->s_assign) if (kly_entity_alive(ecs, *e)) kly_entity_delete(ecs, *e);
    uint32_t n = rt->s_assign.len;
    kly_vec_clear(&rt->s_assign);
    return n;
}

void rt_implicit_load(KlyRuntime *rt, RtWorld *rw, KlyZoneRef ref) {
    KlyEntity ze = kly_world_zone_ensure_entity(rw->world, ref);
    kly_vec_push(&rt->implicit, (RtImplicit){ ref.key, rw, ref.anchor, ze, true });
    rw->implicit++;
    rt_physics_ensure(rt, rw, ref.anchor);
    rt_physics_register_zone(rt, rw, ze, ref.anchor);
    kly_save_zone_loaded(rt->save, ref.key);
    kly_agents_zone_full(rt->agents, ref.key);
}

void rt_implicit_unload(KlyRuntime *rt, uint32_t index) {
    RtImplicit im = rt->implicit.data[index];
    kly_vec_remove_at(&rt->implicit, index);
    kly_agents_zone_unfull(rt->agents, im.key);
    kly_save_zone_unloading(rt->save, im.key);
    rt_despawn_members(rt, im.entity);
    im.world->implicit--;
}
