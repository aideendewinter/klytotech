/* Physics content the runtime builds itself:
 *
 *   asset colliders  KlyCollider.asset -> a convex hull (CONVEX_HULL, and
 *                    any moving body but a compound) or a triangle mesh
 *                    (MESH) of every non-portal submesh of the cooked model,
 *                    placed by its node hierarchy; a heightfield (HEIGHTFIELD,
 *                    static only) sampling the model's top surface on a
 *                    square grid over its XZ bounds, holes where nothing is
 *                    below; or a compound (COMPOUND) of one convex hull per
 *                    mesh node. Cached by (GUID, cook key, type).
 *   tile colliders   one static triangle-mesh body per chunk of 8 x 8 tile
 *                    columns of an instantiated zone, from the stored solve
 *                    in the world's tile grid (tile meshes placed exactly
 *                    like the render path does). Opening-layer tiles (doors,
 *                    windows) get no collider here: gameplay owns those (a
 *                    door tile's spawn brings its own moving box,
 *                    runtime_loader.c). Chunks
 *                    remember a hash of their tiles, so an edit rebuilds
 *                    only chunks whose content changed.
 *   characters       a KlyCharacter per entity with KlyCharacterBody, moved
 *                    by the world's physics step (PostUpdate pushes the
 *                    desired velocity and teleports, PreRender pulls the
 *                    position back).
 *
 * Everything is created in a fixed order (zone keys, chunk order, entity
 * GUIDs), so body and character ids are a function of the session. Every
 * body and character also has a key for saves (chunk: zone key and box;
 * character: entity GUID): a load that restores a world's physics state
 * makes them again right after its settle (rt_physics_restore_content), and
 * each takes its saved id and state. */
#include "runtime_internal.h"
#include "runtime_water.h"

#include <math.h>

#define TILE_CHUNK 8           /* tile columns per chunk side (X and Z) */
#define CHAR_PADDING 0.02f

KLY_COMPONENT_IMPL(KlyCharacterBody, KLY_CHARACTER_BODY_FIELDS)

/* ---- cooked models ---- */

typedef struct RtModel {
    KlyMappedFile file;
    KlyModelView view;
    bool mapped, ok;
} RtModel;

/* Mapped once per runtime (tile kits are few). NULL without the asset db. */
static const KlyModelView *model_view(KlyRuntime *rt, uint64_t guid) {
    if (!rt->assets || !guid) return NULL;
    uint64_t v;
    if (kly_map_get(&rt->phys_models, guid, &v)) {
        RtModel *m = (RtModel *)(uintptr_t)v;
        return m->ok ? &m->view : NULL;
    }
    RtModel *m = KLY_NEW(RtModel);
    m->mapped = kly_assets_map(rt->assets, guid, &m->file);
    m->ok = m->mapped && kly_cooked_model_view(m->file.data, m->file.size, &m->view);
    kly_map_set(&rt->phys_models, guid, (uint64_t)(uintptr_t)m);
    return m->ok ? &m->view : NULL;
}

static KlyMat4 node_world(const KlyModelView *v, int32_t i, uint32_t depth) {
    KLY_UNUSED(depth);
    return kly_cooked_node_world(v, i);
}

static void mesh_tris(const KlyModelView *v, uint32_t mesh, KlyMat4 xf, bool flip, RtVec3Vec *verts, RtU32Vec *idx) {
    kly_cooked_mesh_triangles(v, mesh, xf, flip, verts, idx);
}

static void model_tris(const KlyModelView *v, KlyMat4 xf, bool flip, RtVec3Vec *verts, RtU32Vec *idx) {
    kly_cooked_model_triangles(v, xf, flip, verts, idx);
}

/* ---- asset colliders ---- */

#define HF_MAX_SAMPLES 256 /* heightfield samples per side */

/* Highest surface of a triangle soup over each sample of a square grid that
 * spans its XZ bounds; samples no triangle covers are holes. Triangles are
 * rasterised onto the samples inside their XZ bounding box. */
static KlyShape *heightfield_from_tris(KlyPhysics *phys, const RtVec3Vec *v, const RtU32Vec *idx) {
    if (!v->len || idx->len < 3) return NULL;
    KlyVec3 lo = v->data[0], hi = v->data[0];
    for (uint32_t i = 1; i < v->len; ++i) {
        lo = kly_v3_min(lo, v->data[i]);
        hi = kly_v3_max(hi, v->data[i]);
    }
    double ex = (double)hi.x - lo.x, ez = (double)hi.z - lo.z;
    if (!(ex > 0) || !(ez > 0)) return NULL;
    /* About two samples per triangle, a power of two per side (Jolt pads
     * other counts with holes, which would widen the shape). */
    uint32_t n = 8;
    while (n < HF_MAX_SAMPLES && (uint64_t)n * n < (uint64_t)idx->len / 3 * 2) n *= 2;
    uint32_t cells = n - 1;
    double sx = ex / cells, sz = ez / cells;
    float *h = kly_alloc(sizeof(float) * n * n);
    for (uint32_t i = 0; i < n * n; ++i) h[i] = KLY_HEIGHTFIELD_HOLE;
    for (uint32_t t = 0; t + 2 < idx->len; t += 3) {
        KlyVec3 a = v->data[idx->data[t]], b = v->data[idx->data[t + 1]], c = v->data[idx->data[t + 2]];
        double d = ((double)b.z - c.z) * ((double)a.x - c.x) + ((double)c.x - b.x) * ((double)a.z - c.z);
        if (fabs(d) < 1e-12) continue; /* vertical in XZ: no top surface */
        double mnx = KLY_MIN(a.x, KLY_MIN(b.x, c.x)), mxx = KLY_MAX(a.x, KLY_MAX(b.x, c.x));
        double mnz = KLY_MIN(a.z, KLY_MIN(b.z, c.z)), mxz = KLY_MAX(a.z, KLY_MAX(b.z, c.z));
        int64_t i0 = (int64_t)ceil((mnx - lo.x) / sx - 1e-6), i1 = (int64_t)floor((mxx - lo.x) / sx + 1e-6);
        int64_t k0 = (int64_t)ceil((mnz - lo.z) / sz - 1e-6), k1 = (int64_t)floor((mxz - lo.z) / sz + 1e-6);
        i0 = KLY_MAX(i0, 0), k0 = KLY_MAX(k0, 0);
        i1 = KLY_MIN(i1, (int64_t)cells), k1 = KLY_MIN(k1, (int64_t)cells);
        for (int64_t k = k0; k <= k1; ++k)
            for (int64_t i = i0; i <= i1; ++i) {
                double px = lo.x + (double)i * sx, pz = lo.z + (double)k * sz;
                double wa = (((double)b.z - c.z) * (px - c.x) + ((double)c.x - b.x) * (pz - c.z)) / d;
                double wb = (((double)c.z - a.z) * (px - c.x) + ((double)a.x - c.x) * (pz - c.z)) / d;
                double wc = 1.0 - wa - wb;
                if (wa < -1e-6 || wb < -1e-6 || wc < -1e-6) continue;
                float y = (float)(wa * a.y + wb * b.y + wc * c.y);
                float *s = &h[k * n + i];
                if (*s == KLY_HEIGHTFIELD_HOLE || y > *s) *s = y;
            }
    }
    KlyShape *shape = kly_physics_shape_heightfield(phys, &(KlyHeightfieldDesc){
        h, n, kly_v3(lo.x, 0, lo.z), kly_v3((float)sx, 1, (float)sz) });
    kly_free(h);
    return shape;
}

/* One convex hull per mesh node (per mesh without nodes), in model space. */
static KlyShape *compound_from_model(KlyRuntime *rt, const KlyModelView *v) {
    KlyVec(KlyCompoundChild) kids = { 0 };
    uint32_t parts = v->node_count ? v->node_count : v->mesh_count;
    for (uint32_t p = 0; p < parts; ++p) {
        int32_t m = v->node_count ? v->nodes[p].mesh : (int32_t)p;
        if (m < 0 || (uint32_t)m >= v->mesh_count) continue;
        KlyMat4 xf = v->node_count ? node_world(v, (int32_t)p, 0) : kly_mat4_identity();
        kly_vec_clear(&rt->s_tri_v);
        kly_vec_clear(&rt->s_tri_i);
        mesh_tris(v, (uint32_t)m, xf, false, &rt->s_tri_v, &rt->s_tri_i);
        KlyShape *hull = NULL;
        if (rt->s_tri_v.len >= 4)
            hull = kly_physics_shape_convex_hull(rt->physics, rt->s_tri_v.data, rt->s_tri_v.len);
        if (hull) kly_vec_push(&kids, ((KlyCompoundChild){ hull, kly_v3(0, 0, 0), kly_quat_identity() }));
    }
    KlyShape *shape = kids.len ? kly_physics_shape_compound(rt->physics, kids.data, kids.len) : NULL;
    /* The compound holds its own references to the hulls. */
    kly_vec_foreach(KlyCompoundChild, k, &kids) kly_physics_shape_release((KlyShape *)k->shape);
    kly_vec_free(&kids);
    return shape;
}

KlyShape *rt_resolve_collider(void *user, const KlyCollider *c, uint32_t motion) {
    KlyRuntime *rt = user;
    if (!c->asset) return NULL;
    if (!rt->assets) {
        if (!rt->warned_no_assets) {
            rt->warned_no_assets = true;
            kly_log_warn("runtime: a collider is built from asset %016llx, but the asset database isn't open "
                         "(KlyRuntimeDesc.assets): it makes no body", (unsigned long long)c->asset);
        }
        return NULL;
    }
    uint32_t type = c->type;
    if (type != KLY_SHAPE_CONVEX_HULL && type != KLY_SHAPE_MESH && type != KLY_SHAPE_HEIGHTFIELD &&
        type != KLY_SHAPE_COMPOUND)
        return NULL;
    /* Moving bodies must be convex (a compound of hulls is). */
    if (motion != KLY_MOTION_STATIC && type != KLY_SHAPE_COMPOUND) type = KLY_SHAPE_CONVEX_HULL;
    KlyMappedFile f;
    KlyModelView v;
    if (!kly_assets_map(rt->assets, c->asset, &f)) return NULL;
    if (!kly_cooked_model_view(f.data, f.size, &v)) {
        kly_cooked_unmap(&f);
        return NULL;
    }
    uint64_t key = kly_hash_combine(kly_hash_combine(c->asset, v.header->cook_key), type);
    uint64_t cached;
    if (kly_map_get(&rt->asset_shapes, key, &cached)) {
        kly_cooked_unmap(&f);
        return (KlyShape *)(uintptr_t)cached;
    }
    KlyShape *shape = NULL;
    if (type == KLY_SHAPE_COMPOUND) {
        shape = compound_from_model(rt, &v);
        kly_cooked_unmap(&f);
        goto done;
    }
    kly_vec_clear(&rt->s_tri_v);
    kly_vec_clear(&rt->s_tri_i);
    model_tris(&v, kly_mat4_identity(), false, &rt->s_tri_v, &rt->s_tri_i);
    kly_cooked_unmap(&f);
    if (type == KLY_SHAPE_HEIGHTFIELD)
        shape = heightfield_from_tris(rt->physics, &rt->s_tri_v, &rt->s_tri_i);
    else if (type == KLY_SHAPE_MESH && rt->s_tri_i.len)
        shape = kly_physics_shape_mesh(rt->physics, &(KlyMeshShapeDesc){
            rt->s_tri_v.data, rt->s_tri_v.len, rt->s_tri_i.data, rt->s_tri_i.len / 3 });
    else if (type == KLY_SHAPE_CONVEX_HULL && rt->s_tri_v.len >= 4)
        shape = kly_physics_shape_convex_hull(rt->physics, rt->s_tri_v.data, rt->s_tri_v.len);
done:
    if (!shape) {
        kly_log_warn("runtime: asset %016llx has no collision geometry", (unsigned long long)c->asset);
        return NULL;
    }
    kly_map_set(&rt->asset_shapes, key, (uint64_t)(uintptr_t)shape); /* the cache keeps this reference */
    return shape;
}

/* ---- tile colliders ---- */

static bool tile_per_cell(const KlyWorld *w, const KlyTileset *ts, int32_t out[3]) {
    return rt_tiles_per_cell(w, ts, out, NULL);
}

static const RtTileset *grid_tileset(const KlyRuntime *rt, const RtWorld *rw) {
    if (rw->tileset) return rw->tileset;
    return rt->tilesets.len ? rt->tilesets.data[0] : NULL;
}

typedef struct ChunkCtx {
    KlyRuntime *rt;
    const RtTileset *t;
    KlyDVec3 origin;          /* zone origin (metres) */
    uint64_t hash;
    uint32_t count;
} ChunkCtx;

static void hash_tile(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell c) {
    ChunkCtx *cc = user;
    if (layer == KLY_TILE_LAYER_OPENING) return;
    uint64_t h = kly_hash_combine(kly_hash_combine((uint64_t)(uint32_t)x, (uint64_t)(uint32_t)y), (uint64_t)(uint32_t)z);
    h = kly_hash_combine(kly_hash_combine(h, layer), ((uint64_t)c.tile << 8) | (c.xform & KLY_XFORM_MASK));
    cc->hash = kly_hash_combine(cc->hash, h);
    cc->count++;
}

/* Same placement as the render path (rt_zone_static_instances). */
static void tile_tris(void *user, int32_t x, int32_t y, int32_t z, uint32_t layer, KlyTileCell c) {
    ChunkCtx *cc = user;
    if (layer == KLY_TILE_LAYER_OPENING || c.tile >= cc->t->ts.tiles.len) return;
    const KlyModelView *v = model_view(cc->rt, cc->t->mesh_models[c.tile]);
    if (!v) return;
    const double *g = cc->t->ts.grid;
    KlyVec3 pos = kly_v3((float)((x + 0.5) * g[0] - cc->origin.x), (float)(y * g[1] - cc->origin.y),
                         (float)((z + 0.5) * g[2] - cc->origin.z));
    uint8_t xf = c.xform & KLY_XFORM_MASK;
    bool mirror = (xf & KLY_XFORM_MIRROR) != 0;
    KlyQuat rot = kly_quat_axis_angle(kly_v3(0, 1, 0), (float)(xf & KLY_XFORM_ROT_MASK) * (KLY_PI * 0.5f));
    KlyMat4 m = kly_mat4_trs(pos, rot, kly_v3(mirror ? -1.0f : 1.0f, 1, 1));
    model_tris(v, m, mirror, &cc->rt->s_tri_v, &cc->rt->s_tri_i);
}

static uint64_t chunk_hash(KlyRuntime *rt, RtWorld *rw, const RtTileChunk *ch, uint32_t *count) {
    ChunkCtx cc = { rt, NULL, { 0, 0, 0 }, 0x74696c65, 0 };
    kly_tile_grid_visit(rw->tiles, ch->box, hash_tile, &cc);
    *count = cc.count;
    return cc.count ? cc.hash : 0;
}

static void chunk_destroy_body(RtTileChunk *ch) {
    if (ch->body && ch->rw->physics && kly_physics_body_valid(ch->rw->physics, ch->body))
        kly_physics_body_destroy(ch->rw->physics, ch->body);
    ch->body = KLY_BODY_NONE;
}

/* (Re)builds a chunk's body from the grid. The zone's frame is its anchor,
 * placed at its offset from the physics origin (exact: power-of-two cells). */
static void chunk_build(KlyRuntime *rt, RtTileChunk *ch) {
    RtWorld *rw = ch->rw;
    chunk_destroy_body(ch);
    uint32_t count;
    ch->hash = chunk_hash(rt, rw, ch, &count);
    const RtTileset *t = grid_tileset(rt, rw);
    if (!count || !t || !rw->physics) return;
    ChunkCtx cc = { rt, t, kly_world_cell_origin(rw->world, ch->anchor), 0, 0 };
    kly_vec_clear(&rt->s_tri_v);
    kly_vec_clear(&rt->s_tri_i);
    kly_tile_grid_visit(rw->tiles, ch->box, tile_tris, &cc);
    rt->tile_builds++;
    if (rt->s_tri_i.len < 3) return;
    KlyShape *shape = kly_physics_shape_mesh(rt->physics, &(KlyMeshShapeDesc){
        rt->s_tri_v.data, rt->s_tri_v.len, rt->s_tri_i.data, rt->s_tri_i.len / 3 });
    if (!shape) return;
    /* A rebase requested this tick must not move a body created for the
     * new origin: apply it first (we are between steps). */
    kly_physics_world_apply_rebase(rw->physics);
    KlyBodyDesc d = kly_physics_body_desc(shape, KLY_MOTION_STATIC);
    d.position = kly_dv3_to_v3(kly_world_rebase_offset(rw->world, ch->anchor, rw->origin));
    d.friction = 0.6f;
    d.user_data = 0;
    uint64_t key = kly_hash_combine(0x74696c656368756eull, ch->zone); /* "tilechun" */
    key = kly_hash_combine(key, ((uint64_t)(uint32_t)ch->box.min[0] << 32) | (uint32_t)ch->box.min[2]);
    d.key = kly_hash_combine(key, (uint64_t)(uint32_t)ch->box.min[1]);
    ch->body = kly_physics_body_create(rw->physics, &d);
    kly_physics_shape_release(shape);
}

void rt_tiles_zone_loaded(KlyRuntime *rt, RtWorld *rw, KlyZoneKey zone) {
    const RtTileset *t = grid_tileset(rt, rw);
    int32_t per[3];
    if (!t || !kly_tile_grid_count(rw->tiles) || !tile_per_cell(rw->world, &t->ts, per)) return;
    uint32_t n;
    const KlyIVec3 *cells = kly_world_zone_cells(rw->world, zone, &n);
    KlyIVec3 anchor = kly_world_zone_anchor(rw->world, zone);
    for (uint32_t i = 0; i < n; ++i) {
        KlyIVec3 c = cells[i];
        for (int32_t z0 = 0; z0 < per[2]; z0 += TILE_CHUNK)
            for (int32_t x0 = 0; x0 < per[0]; x0 += TILE_CHUNK) {
                RtTileChunk ch = { .zone = zone, .rw = rw, .anchor = anchor };
                ch.box = kly_cell_box(c.x * per[0] + x0, c.y * per[1], c.z * per[2] + z0,
                                      c.x * per[0] + KLY_MIN(x0 + TILE_CHUNK, per[0]), (c.y + 1) * per[1],
                                      c.z * per[2] + KLY_MIN(z0 + TILE_CHUNK, per[2]));
                chunk_build(rt, &ch);
                kly_vec_push(&rt->tile_chunks, ch);
            }
    }
}

void rt_tiles_zone_unloaded(KlyRuntime *rt, KlyZoneKey zone) {
    for (uint32_t i = 0; i < rt->tile_chunks.len;) {
        RtTileChunk *ch = &rt->tile_chunks.data[i];
        if (ch->zone != zone) {
            ++i;
            continue;
        }
        chunk_destroy_body(ch);
        kly_vec_remove_at(&rt->tile_chunks, i); /* keeps creation order */
    }
}

void kly_runtime_tiles_changed(KlyRuntime *rt, const KlyWorld *w, KlyCellBox box) {
    kly_vec_foreach(RtTileChunk, ch, &rt->tile_chunks)
        if (ch->rw->world == w && kly_cell_box_overlaps(ch->box, box)) {
            ch->dirty = true;
            rt->tiles_dirty = true;
        }
}

/* Start of a tick: dirty chunks whose content changed are rebuilt. */
void rt_tiles_update(KlyRuntime *rt) {
    if (!rt->tiles_dirty) return;
    rt->tiles_dirty = false;
    kly_vec_foreach(RtTileChunk, ch, &rt->tile_chunks) {
        if (!ch->dirty) continue;
        ch->dirty = false;
        uint32_t count;
        if (chunk_hash(rt, ch->rw, ch, &count) != ch->hash) chunk_build(rt, ch);
    }
}

/* ---- characters ---- */

/* Entities sharing a sort key (GUIDs that differ only in the lowest bit)
 * fall back to entity order, so the list is a total order. */
static int char_cmp(const void *a, const void *b) {
    const RtCharacter *x = a, *y = b;
    if (x->sort != y->sort) return x->sort < y->sort ? -1 : 1;
    return x->e < y->e ? -1 : x->e > y->e;
}

static KlyVec3 to_phys(KlyVec3 local, KlyDVec3 off) {
    return kly_v3((float)((double)local.x + off.x), (float)((double)local.y + off.y), (float)((double)local.z + off.z));
}

static KlyVec3 to_local(KlyVec3 phys, KlyDVec3 off) {
    return kly_v3((float)((double)phys.x - off.x), (float)((double)phys.y - off.y), (float)((double)phys.z - off.z));
}

static void char_release(RtCharacter *c) {
    if (c->ch) kly_physics_character_destroy(c->ch);
    c->ch = NULL;
    c->rw = NULL;
}

/* The capsule (centred on the character's position) stands on the
 * transform position, the feet: they are `lift` below its centre. */
static void capsule_dims(const KlyCharacterBody *b, float *radius, float *half_height, float *lift) {
    float r = b->radius > 0 ? b->radius : 0.4f;
    float h = b->height > 2 * r ? b->height : 2 * r + 0.1f;
    float hh = (h - 2 * r) * 0.5f;
    if (hh < 0.01f) hh = 0.01f;
    *radius = r;
    *half_height = hh;
    *lift = hh + r + CHAR_PADDING;
}

/* A character's identity across saves: its entity's GUID. */
static uint64_t char_key(KlyEcs *ecs, KlyEntity e) {
    uint64_t g = kly_entity_guid(ecs, e);
    return g ? kly_hash_combine(0x6368617261637465ull, g) : 0;
}

static KlyCharacter *char_create(KlyRuntime *rt, RtWorld *rw, const KlyCharacterBody *b, KlyVec3 centre, KlyEntity e) {
    float r, hh, lift;
    capsule_dims(b, &r, &hh, &lift);
    KlyShape *cap = kly_physics_shape_capsule(rt->physics, hh, r);
    KlyCharacter *ch = kly_physics_character_create(rw->physics, &(KlyCharacterDesc){
        .shape = cap, .position = centre, .step_height = b->step_height > 0 ? b->step_height : -1.0f,
        .padding = CHAR_PADDING, .user_data = e, .key = char_key(rt->ecs, e) });
    kly_physics_shape_release(cap);
    if (ch && b->fall_speed != 0) kly_physics_character_set_velocity(ch, kly_v3(0, b->fall_speed, 0));
    return ch;
}

static float char_lift(const KlyCharacterBody *b) {
    float r, hh, lift;
    capsule_dims(b, &r, &hh, &lift);
    return lift;
}

static RtCharacter *char_find(KlyRuntime *rt, uint64_t sort, KlyEntity e) {
    RtCharacter key = { .sort = sort, .e = e };
    uint32_t lo = 0, hi = rt->chars.len;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (char_cmp(&rt->chars.data[mid], &key) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo < rt->chars.len && char_cmp(&rt->chars.data[lo], &key) == 0 ? &rt->chars.data[lo] : NULL;
}

KlyCharacter *rt_character_of(const KlyRuntime *rt, KlyEntity e) {
    kly_vec_foreach(const RtCharacter, c, &rt->chars) if (c->e == e) return c->ch;
    return NULL;
}

const KlyPhysicsLayers *rt_physics_layers(KlyRuntime *rt) {
    if (!rt->layers_read) {
        const KlyKdlNode *n = rt->project ? kly_kdl_child(&kly_project_extras(rt->project)->root, "physics-layers") : NULL;
        if (!kly_physics_layers_read(&rt->layers, n)) kly_log_warn("runtime: project.kproj's physics-layers has errors");
        rt->layers_read = true;
    }
    return &rt->layers;
}

static uint64_t char_sort_key(KlyEcs *ecs, KlyEntity e) {
    uint64_t g = kly_entity_guid(ecs, e);
    return g ? g >> 1 : (1ull << 63) | e;
}

/* The character list follows the entities with KlyCharacterBody: new ones
 * join in sort order, gone ones (entity deleted or component removed) lose
 * their controller. */
static void chars_refresh(KlyRuntime *rt) {
    KlyEcs *ecs = rt->ecs;
    kly_vec_foreach(RtCharacter, c, &rt->chars) c->seen = false;
    kly_vec_clear(&rt->s_new_chars);
    for (KlyIter q = kly_query_iter(ecs, rt->q_chars); kly_query_next(&q);)
        for (uint32_t i = 0; i < q.count; ++i) {
            KlyEntity e = q.entities[i];
            RtCharacter *c = char_find(rt, char_sort_key(ecs, e), e);
            if (c) c->seen = true;
            else kly_vec_push(&rt->s_new_chars, (RtCharacter){ .sort = char_sort_key(ecs, e), .e = e, .seen = true });
        }
    /* gone: entity deleted or component removed */
    for (uint32_t i = 0; i < rt->chars.len;) {
        if (rt->chars.data[i].seen) {
            ++i;
            continue;
        }
        char_release(&rt->chars.data[i]);
        kly_vec_remove_at(&rt->chars, i);
    }
    if (rt->s_new_chars.len) {
        kly_vec_foreach(RtCharacter, n, &rt->s_new_chars) kly_vec_push(&rt->chars, *n);
        qsort(rt->chars.data, rt->chars.len, sizeof(RtCharacter), char_cmp);
    }
}

/* Swimming: a character whose feet are deeper than SWIM_DEPTH of its
 * height swims (no gravity): its move is slowed and it rises or sinks
 * towards floating with SWIM_FLOAT of its height under the surface.
 * Stateless (the depth decides every tick), and deeper than wading: a
 * character walks through water up to its chest. */
#define SWIM_DEPTH 0.65f
#define SWIM_FLOAT 0.75f
#define SWIM_SPEED 0.6f

static KlyVec3 char_water_move(KlyRuntime *rt, RtWorld *rw, RtCharacter *c, const KlyCharacterBody *b, KlyVec3 pos,
                               KlyEntity zone) {
    KlyVec3 move = b->move;
    bool swim = false;
    if (rw->water) {
        float r, hh, lift;
        capsule_dims(b, &r, &hh, &lift);
        float height = 2.0f * (r + hh);
        /* the feet in world metres: physics space plus the physics origin */
        KlyDVec3 off = kly_physics_ecs_zone_offset(rw->binding, zone);
        KlyDVec3 o = kly_world_cell_origin(rw->world, rw->origin);
        KlyDVec3 feet = kly_dv3((double)pos.x + off.x + o.x, (double)pos.y + off.y + o.y, (double)pos.z + off.z + o.z);
        KlyWaterInfo wi;
        rt_water_at(rt, rw, feet, &wi);
        if (wi.kind != KLY_WATER_NONE && wi.depth > SWIM_DEPTH * height) {
            swim = true;
            float err = wi.depth - SWIM_FLOAT * height; /* > 0: too deep, rise */
            float vy = KLY_CLAMP(err * 3.0f, -2.0f, 2.0f) + wi.velocity.y;
            /* touching a walkable bottom (a shore rising under the swimmer):
             * never pressed down into it, so moving on climbs the slope and
             * walks out once the water is shallow enough */
            if (c->ch && kly_physics_character_ground(c->ch) == KLY_GROUND_ON_GROUND) vy = fmaxf(vy, 0.0f);
            move = kly_v3(move.x * SWIM_SPEED + wi.velocity.x * 0.5f, vy, move.z * SWIM_SPEED + wi.velocity.z * 0.5f);
        }
    }
    kly_physics_character_set_swimming(c->ch, swim);
    return move;
}

/* PostUpdate: characters for new entities (in GUID order), teleports and
 * world changes, the desired velocity. */
static void chars_push(KlyIter *it) {
    KlyRuntime *rt = it->ctx;
    KlyEcs *ecs = rt->ecs;
    chars_refresh(rt);
    kly_vec_foreach(RtCharacter, c, &rt->chars) {
        const KlyCharacterBody *b = kly_get(ecs, c->e, KlyCharacterBody);
        const KlyTransform *t = kly_get(ecs, c->e, KlyTransform);
        KlyEntity zone = kly_target(ecs, c->e, KLY_ID(InZone), 0);
        RtWorld *rw = rt_world_of_entity(rt, kly_target(ecs, c->e, KLY_ID(InWorld), 0));
        if (!b || !t || !rw || !rw->physics || !rw->binding) {
            char_release(c);
            continue;
        }
        kly_physics_world_apply_rebase(rw->physics);
        KlyDVec3 off = kly_physics_ecs_zone_offset(rw->binding, zone);
        off.y += char_lift(b); /* physics holds the capsule's centre */
        if (c->ch && c->rw != rw) char_release(c);
        if (!c->ch) {
            c->ch = char_create(rt, rw, b, to_phys(t->pos, off), c->e);
            c->rw = rw;
            c->zone = zone;
            c->synced = t->pos;
            if (!c->ch) continue;
        } else if (zone != c->zone || memcmp(&t->pos, &c->synced, sizeof t->pos) != 0) {
            /* moved by something else: a portal, a shift, a zone rebase, a script */
            kly_physics_character_set_position(c->ch, to_phys(t->pos, off));
            c->zone = zone;
            c->synced = t->pos;
        }
        kly_physics_character_move(c->ch, char_water_move(rt, rw, c, b, t->pos, zone));
    }
}

/* PreRender: positions back into the ECS (zone-local). */
static void chars_pull(KlyIter *it) {
    KlyRuntime *rt = it->ctx;
    KlyEcs *ecs = rt->ecs;
    kly_vec_foreach(RtCharacter, c, &rt->chars) {
        if (!c->ch || !kly_entity_alive(ecs, c->e)) continue;
        KlyTransform *t = kly_get_mut(ecs, c->e, KlyTransform);
        KlyCharacterBody *b = kly_get_mut(ecs, c->e, KlyCharacterBody);
        if (!t || !b) continue;
        KlyDVec3 off = kly_physics_ecs_zone_offset(c->rw->binding, c->zone);
        off.y += char_lift(b);
        t->pos = to_local(kly_physics_character_position(c->ch), off);
        c->synced = t->pos;
        KlyGroundState g = kly_physics_character_ground(c->ch);
        b->ground = (uint32_t)g;
        b->fall_speed = g == KLY_GROUND_ON_GROUND ? 0.0f : kly_physics_character_velocity(c->ch).y;
    }
}

/* Before a world's physics goes away. */
void rt_characters_release_world(KlyRuntime *rt, RtWorld *rw) {
    kly_vec_foreach(RtCharacter, c, &rt->chars) if (c->rw == rw) char_release(c);
}

/* A load restoring rw's physics state, after its settle: the bodies and
 * characters of content already there, made now so they take their saved
 * state before the next tick (characters only those the state has; others
 * are made by the next tick's push, as they would have been). */
void rt_physics_restore_content(KlyRuntime *rt, RtWorld *rw) {
    kly_vec_foreach(RtTileChunk, ch, &rt->tile_chunks) if (ch->rw == rw && !ch->body) chunk_build(rt, ch);
    KlyEcs *ecs = rt->ecs;
    chars_refresh(rt);
    kly_vec_foreach(RtCharacter, c, &rt->chars) {
        if (c->ch) continue;
        const KlyCharacterBody *b = kly_get(ecs, c->e, KlyCharacterBody);
        const KlyTransform *t = kly_get(ecs, c->e, KlyTransform);
        KlyEntity zone = kly_target(ecs, c->e, KLY_ID(InZone), 0);
        if (!b || !t || rt_world_of_entity(rt, kly_target(ecs, c->e, KLY_ID(InWorld), 0)) != rw ||
            !kly_physics_world_restore_expects_character(rw->physics, char_key(ecs, c->e)))
            continue;
        KlyDVec3 off = kly_physics_ecs_zone_offset(rw->binding, zone);
        off.y += char_lift(b);
        c->ch = char_create(rt, rw, b, to_phys(t->pos, off), c->e);
        c->rw = rw;
        c->zone = zone;
        c->synced = t->pos;
    }
}

/* After the restore finished: each character's synced position is the one
 * the last pull wrote from its (restored) controller, so a transform moved
 * since still reads as a teleport at the next push. */
void rt_characters_restored(KlyRuntime *rt, RtWorld *rw) {
    KlyEcs *ecs = rt->ecs;
    kly_vec_foreach(RtCharacter, c, &rt->chars) {
        if (!c->ch || c->rw != rw) continue;
        const KlyCharacterBody *b = kly_get(ecs, c->e, KlyCharacterBody);
        if (!b) continue;
        KlyDVec3 off = kly_physics_ecs_zone_offset(rw->binding, c->zone);
        off.y += char_lift(b);
        c->synced = to_local(kly_physics_character_position(c->ch), off);
    }
}

KlyRuntimePhysicsStats kly_runtime_physics_stats(const KlyRuntime *rt) {
    KlyRuntimePhysicsStats s = { 0 };
    s.tile_chunks = rt->tile_chunks.len;
    kly_vec_foreach(const RtTileChunk, ch, &rt->tile_chunks) s.tile_bodies += ch->body != KLY_BODY_NONE;
    s.tile_builds = rt->tile_builds;
    s.tile_spawns = rt->tile_spawns;
    s.asset_shapes = rt->asset_shapes.count;
    kly_vec_foreach(const RtCharacter, c, &rt->chars) s.characters += c->ch != NULL;
    s.restored = rt->phys_restored;
    s.unrestored = rt->phys_unrestored;
    return s;
}

/* ---- lifecycle ---- */

/* kly_entity_relocate moved an entity: a character controller of it (or
 * relative to it as a zone) follows; the list stays in sort order. */
static void chars_on_relocate(KlyEcs *ecs, KlyEntity from, KlyEntity to, void *user) {
    KlyRuntime *rt = user;
    bool moved = false;
    kly_vec_foreach(RtCharacter, c, &rt->chars) {
        if (c->zone == from) c->zone = to;
        if (c->e != from) continue;
        c->e = to;
        c->sort = char_sort_key(ecs, to);
        if (c->ch) kly_physics_character_set_user_data(c->ch, to);
        moved = true;
    }
    if (moved && rt->chars.len > 1) qsort(rt->chars.data, rt->chars.len, sizeof(RtCharacter), char_cmp);
}

void rt_physics_content_init(KlyRuntime *rt) {
    kly_ecs_add_relocate_hook(rt->ecs, chars_on_relocate, rt);
    kly_register(rt->ecs, KlyCharacterBody);
    rt->q_chars = kly_query_new(rt->ecs, &(KlyQueryDesc){ .terms = {
        { KLY_ID(KlyCharacterBody), KLY_ACCESS_READ, KLY_OPER_AND },
        { KLY_ID(KlyTransform), KLY_ACCESS_READ, KLY_OPER_AND } } });
    /* No query: exclusive, main thread, after every Update system. */
    kly_system_register(rt->ecs, &(KlySystemDesc){ .name = "Runtime.characters.push", .phase = KLY_PHASE_POST_UPDATE,
                                                   .fn = chars_push, .ctx = rt, .module = RT_MODULE_TAG,
                                                   .main_thread = true });
    kly_system_register(rt->ecs, &(KlySystemDesc){ .name = "Runtime.characters.pull", .phase = KLY_PHASE_PRE_RENDER,
                                                   .fn = chars_pull, .ctx = rt, .module = RT_MODULE_TAG,
                                                   .main_thread = true });
}

void rt_physics_content_fini(KlyRuntime *rt) {
    kly_ecs_remove_relocate_hook(rt->ecs, chars_on_relocate, rt);
    kly_vec_foreach(RtCharacter, c, &rt->chars) char_release(c);
    kly_vec_free(&rt->chars);
    kly_vec_free(&rt->s_new_chars);
    kly_vec_foreach(RtTileChunk, ch, &rt->tile_chunks) chunk_destroy_body(ch);
    kly_vec_free(&rt->tile_chunks);
    for (uint32_t i = 0; i < rt->asset_shapes.count; ++i)
        kly_physics_shape_release((KlyShape *)(uintptr_t)rt->asset_shapes.values[i]);
    kly_map_free(&rt->asset_shapes);
    for (uint32_t i = 0; i < rt->phys_models.count; ++i) {
        RtModel *m = (RtModel *)(uintptr_t)rt->phys_models.values[i];
        if (m->mapped) kly_cooked_unmap(&m->file);
        kly_free(m);
    }
    kly_map_free(&rt->phys_models);
    kly_vec_free(&rt->s_tri_v);
    kly_vec_free(&rt->s_tri_i);
    if (rt->q_chars) kly_query_free(rt->ecs, rt->q_chars);
    rt->q_chars = NULL;
}
