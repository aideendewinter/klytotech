/* Heightfield bodies: one static body per resident tile, placed at the
 * column origin relative to the physics world's origin cell. Holes become
 * KLY_HEIGHTFIELD_HOLE samples; the backend drops every triangle touching
 * one, the same rule the renderer uses. Heights include the layer
 * materials' static vertex offsets (terrain_offset.c). */
#include "terrain_internal.h"

#include "kly/physics.h"
#include "kly/world.h"

void terrain_physics_add(KlyTerrain *t, KlyTerrainTile *tile) {
    if (!t->pw || tile->body) return;
    KlyPhysics *phys = kly_physics_world_context(t->pw);
    size_t n = (size_t)t->res * t->res;
    float *h = KLY_NEW_ARRAY(float, n);
    const KlyTerrainTileData *d = &tile->data;
    const float *off = terrain_tile_offsets(t, tile);
    for (size_t i = 0; i < n; ++i)
        h[i] = terrain_hole_get(d->holes, (uint32_t)i)
                   ? KLY_HEIGHTFIELD_HOLE
                   : kly_terrain_dequantize(&t->s, d->heights[i]) + (off ? off[i] : 0.0f);
    KlyShape *shape = kly_physics_shape_heightfield(phys, &(KlyHeightfieldDesc){
        .heights = h, .samples = t->res, .offset = kly_v3(0, 0, 0), .scale = kly_v3((float)t->sx, 1.0f, (float)t->sz) });
    kly_free(h);
    if (!shape) {
        kly_log_error("terrain: heightfield shape failed");
        return;
    }
    /* A rebase still pending would move the new body a second time. */
    if (kly_physics_rebase_pending(t->pw)) kly_physics_world_apply_rebase(t->pw);
    KlyIVec3 col_cell = kly_iv3(d->column.x, 0, d->column.z);
    KlyDVec3 pos = t->world ? kly_world_rebase_offset(t->world, col_cell, t->origin)
                            : kly_dv3((d->column.x - t->origin.x) * t->tile_x, -(double)t->origin.y * 64.0,
                                      (d->column.z - t->origin.z) * t->tile_z);
    KlyBodyDesc bd = kly_physics_body_desc(shape, KLY_MOTION_STATIC);
    bd.position = kly_dv3_to_v3(pos);
    bd.friction = 0.8f;
    bd.sort_key = kly_terrain_column_key(d->column);
    bd.user_data = kly_hash_combine(0x7465727261696eull, kly_terrain_column_key(d->column)); /* "terrain" */
    bd.key = bd.user_data; /* the column names the body across saves */
    tile->body = kly_physics_body_create(t->pw, &bd);
    tile->body_rev = tile->revision;
    tile->body_gen = t->offsets_gen;
    kly_physics_shape_release(shape);
}

void terrain_physics_remove(KlyTerrain *t, KlyTerrainTile *tile) {
    if (t->pw && tile->body) kly_physics_body_destroy(t->pw, tile->body);
    tile->body = 0;
}

/* Bodies are created in column order so ids don't depend on load order. */
static void add_all_sorted(KlyTerrain *t) {
    uint32_t n = t->tiles.len;
    KlyTerrainColumn *cols = KLY_NEW_ARRAY(KlyTerrainColumn, n ? n : 1);
    kly_terrain_columns(t, cols, n);
    for (uint32_t i = 0; i < n; ++i) terrain_physics_add(t, kly_terrain_tile(t, cols[i]));
    kly_free(cols);
}

void kly_terrain_attach_physics(KlyTerrain *t, KlyPhysicsWorld *pw, KlyIVec3 origin_cell) {
    if (t->pw != pw) kly_terrain_detach_physics(t);
    t->origin = origin_cell;
    if (t->pw == pw || !pw) return;
    t->pw = pw;
    add_all_sorted(t);
}

void kly_terrain_detach_physics(KlyTerrain *t) {
    if (!t->pw) return;
    kly_vec_foreach(KlyTerrainTile *, tp, &t->tiles) terrain_physics_remove(t, *tp);
    t->pw = NULL;
}

uint32_t kly_terrain_body_count(const KlyTerrain *t) {
    uint32_t n = 0;
    kly_vec_foreach(KlyTerrainTile *, tp, &t->tiles) n += (*tp)->body != 0;
    return n;
}

void kly_terrain_sync_physics(KlyTerrain *t) {
    if (!t->pw) return;
    uint32_t n = t->tiles.len;
    KlyTerrainColumn *cols = KLY_NEW_ARRAY(KlyTerrainColumn, n ? n : 1);
    kly_terrain_columns(t, cols, n);
    for (uint32_t i = 0; i < n; ++i) {
        KlyTerrainTile *tile = kly_terrain_tile(t, cols[i]);
        if (tile->body && tile->body_rev == tile->revision && tile->body_gen == t->offsets_gen) continue;
        terrain_physics_remove(t, tile);
        terrain_physics_add(t, tile);
    }
    kly_free(cols);
}
