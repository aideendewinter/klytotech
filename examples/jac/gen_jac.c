/* Generates examples/jac: Jac's first session as far as the engine goes
 * today. Everything is text (KDL, and glTF with embedded base64 buffers),
 * and the output is a pure function of this file, so regenerating gives
 * the same bytes.
 *
 *   project.kproj        "Jac's First Session": worlds Main and Outdoors
 *   input.kdl            move_x / move_y / move_z / jump
 *   tilesets/            interior kit (Room tool: walls, doors, floors,
 *                        ceilings) and a terrain kit
 *   assets/kit/          one glTF mesh per tile, plus a crate; .kmeta sidecars
 *   worlds/Main          32 x 16 x 32 m interior cells: "Entrance Hall",
 *                        "Gallery" and "Library", three rooms painted with
 *                        the Room tool and joined by doors
 *   worlds/Outdoors      64 x 32 x 64 m cells: a 3 x 3 meadow of terrain
 *                        tiles solved by WFC, one zone per footprint
 *
 * Steps 9 and 10 (portals, world shifts) wait for those modules. */
#include "kly/assets.h"
#include "kly/fs.h"
#include "kly/kdl.h"
#include "kly/log.h"
#include "kly/tilebuild.h"
#include "kly/world.h"

#include <stdio.h>

bool kly_example_jac_generate(const char *dir);

/* ---- files ---- */

static bool put(const char *root, const char *rel, const char *text, size_t len) {
    KlyStrBuf p = { 0 };
    kly_path_join(&p, root, rel);
    KlyStr d = kly_path_dirname(kly_sb_str(&p));
    char *ds = kly_strndup(d.ptr, d.len);
    kly_fs_mkdirs(ds);
    kly_free(ds);
    bool ok = kly_fs_write(kly_sb_cstr(&p), text, len);
    if (!ok) kly_log_error("example: can't write %s", kly_sb_cstr(&p));
    kly_sb_free(&p);
    return ok;
}

static bool put_sb(const char *root, const char *rel, const KlyStrBuf *sb) {
    return put(root, rel, kly_sb_cstr(sb), sb->len);
}

/* ---- glTF boxes ---- */

typedef struct Box {
    float x0, y0, z0, x1, y1, z1;
} Box;

typedef struct Kit {
    const char *name;
    float color[3];
    Box boxes[6];
    uint32_t count;
} Kit;

static const Kit kits[] = {
    { "wall", { 0.85f, 0.8f, 0.7f }, { { -1, 0, -0.2f, 1, 4, 0.2f } }, 1 },
    { "wall_window", { 0.85f, 0.8f, 0.7f },
      { { -1, 0, -0.2f, 1, 1.2f, 0.2f }, { -1, 2.6f, -0.2f, 1, 4, 0.2f }, { -1, 1.2f, -0.2f, -0.6f, 2.6f, 0.2f },
        { 0.6f, 1.2f, -0.2f, 1, 2.6f, 0.2f } }, 4 },
    { "wall_corner", { 0.85f, 0.8f, 0.7f }, { { -0.2f, 0, -0.2f, 1, 4, 0.2f }, { -0.2f, 0, 0.2f, 0.2f, 4, 1 } }, 2 },
    { "wall_t", { 0.85f, 0.8f, 0.7f }, { { -1, 0, -0.2f, 1, 4, 0.2f }, { -0.2f, 0, 0.2f, 0.2f, 4, 1 } }, 2 },
    { "wall_x", { 0.85f, 0.8f, 0.7f },
      { { -1, 0, -0.2f, 1, 4, 0.2f }, { -0.2f, 0, -1, 0.2f, 4, -0.2f }, { -0.2f, 0, 0.2f, 0.2f, 4, 1 } }, 3 },
    { "wall_end", { 0.85f, 0.8f, 0.7f }, { { -0.2f, 0, -0.2f, 1, 4, 0.2f } }, 1 },
    { "pillar", { 0.75f, 0.72f, 0.65f }, { { -0.3f, 0, -0.3f, 0.3f, 4, 0.3f } }, 1 },
    { "wall_door", { 0.85f, 0.8f, 0.7f },
      { { -1, 0, -0.2f, -0.5f, 4, 0.2f }, { 0.5f, 0, -0.2f, 1, 4, 0.2f }, { -0.5f, 2.6f, -0.2f, 0.5f, 4, 0.2f } }, 3 },
    { "floor", { 0.55f, 0.38f, 0.22f }, { { -1, 0, -1, 1, 0.2f, 1 } }, 1 },
    { "ceiling", { 0.95f, 0.95f, 0.92f }, { { -1, 3.8f, -1, 1, 4, 1 } }, 1 },
    { "door", { 0.4f, 0.25f, 0.12f }, { { -0.5f, 0, -0.05f, 0.5f, 2.6f, 0.05f } }, 1 },
    { "grass", { 0.3f, 0.6f, 0.25f }, { { -2, -0.5f, -2, 2, 0, 2 } }, 1 },
    { "flowers", { 0.35f, 0.62f, 0.3f },
      { { -2, -0.5f, -2, 2, 0, 2 }, { -1, 0, -1, -0.8f, 0.3f, -0.8f }, { 0.6f, 0, 0.4f, 0.8f, 0.3f, 0.6f } }, 3 },
    { "pond", { 0.2f, 0.4f, 0.7f }, { { -2, -0.6f, -2, 2, -0.2f, 2 } }, 1 },
    { "crate", { 0.6f, 0.45f, 0.25f }, { { -0.5f, -0.5f, -0.5f, 0.5f, 0.5f, 0.5f } }, 1 },
};

typedef KlyVec(uint8_t) ByteVec;

static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void base64(KlyStrBuf *sb, const uint8_t *d, size_t n) {
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)d[i] << 16 | (i + 1 < n ? (uint32_t)d[i + 1] << 8 : 0) | (i + 2 < n ? d[i + 2] : 0);
        kly_sb_append_char(sb, b64[(v >> 18) & 63]);
        kly_sb_append_char(sb, b64[(v >> 12) & 63]);
        kly_sb_append_char(sb, i + 1 < n ? b64[(v >> 6) & 63] : '=');
        kly_sb_append_char(sb, i + 2 < n ? b64[v & 63] : '=');
    }
}

static void put_f32(ByteVec *buf, float f) {
    uint8_t b[4];
    memcpy(b, &f, 4); /* glTF buffers are little-endian, like every target */
    for (int i = 0; i < 4; ++i) kly_vec_push(buf, b[i]);
}

static void put_u32(ByteVec *buf, uint32_t v) {
    for (int i = 0; i < 4; ++i) kly_vec_push(buf, (uint8_t)(v >> (8 * i)));
}

static void fmt(KlyStrBuf *sb, float f) {
    char t[32];
    kly_format_float(f, t, sizeof t);
    kly_sb_append_c(sb, t);
}

/* Six faces per box, four vertices each, outward normals, CCW. */
static void kit_gltf(const Kit *k, KlyStrBuf *out) {
    ByteVec pos = { 0 }, nrm = { 0 }, idx = { 0 };
    float mn[3] = { 1e9f, 1e9f, 1e9f }, mx[3] = { -1e9f, -1e9f, -1e9f };
    uint32_t vcount = 0, icount = 0;
    for (uint32_t b = 0; b < k->count; ++b) {
        const Box *x = &k->boxes[b];
        float lo[3] = { x->x0, x->y0, x->z0 }, hi[3] = { x->x1, x->y1, x->z1 };
        for (int a = 0; a < 3; ++a) {
            mn[a] = KLY_MIN(mn[a], lo[a]);
            mx[a] = KLY_MAX(mx[a], hi[a]);
        }
        for (int axis = 0; axis < 3; ++axis)
            for (int side = 0; side < 2; ++side) {
                int u = (axis + 1) % 3, v = (axis + 2) % 3;
                float n[3] = { 0, 0, 0 };
                n[axis] = side ? 1.0f : -1.0f;
                float corner[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
                for (int c = 0; c < 4; ++c) {
                    float p[3];
                    p[axis] = side ? hi[axis] : lo[axis];
                    p[u] = corner[c][0] ? hi[u] : lo[u];
                    p[v] = corner[c][1] ? hi[v] : lo[v];
                    for (int a = 0; a < 3; ++a) put_f32(&pos, p[a]), put_f32(&nrm, n[a]);
                }
                /* (u, v, n) is right-handed: CCW seen from +n on the + side */
                uint32_t q[6] = { 0, 1, 2, 0, 2, 3 }, r[6] = { 0, 2, 1, 0, 3, 2 };
                for (int i = 0; i < 6; ++i) put_u32(&idx, vcount + (side ? q[i] : r[i]));
                vcount += 4;
                icount += 6;
            }
    }
    ByteVec all = { 0 };
    for (uint32_t i = 0; i < pos.len; ++i) kly_vec_push(&all, pos.data[i]);
    for (uint32_t i = 0; i < nrm.len; ++i) kly_vec_push(&all, nrm.data[i]);
    for (uint32_t i = 0; i < idx.len; ++i) kly_vec_push(&all, idx.data[i]);
    kly_sb_appendf(out, "{\n  \"asset\": {\"version\": \"2.0\", \"generator\": \"klyto-example-jac\"},\n");
    kly_sb_appendf(out, "  \"scene\": 0,\n  \"scenes\": [{\"nodes\": [0]}],\n");
    kly_sb_appendf(out, "  \"nodes\": [{\"name\": \"%s\", \"mesh\": 0}],\n", k->name);
    kly_sb_appendf(out, "  \"meshes\": [{\"name\": \"%s\", \"primitives\": [{\"attributes\": {\"POSITION\": 0, \"NORMAL\": 1}, "
                        "\"indices\": 2, \"material\": 0}]}],\n", k->name);
    kly_sb_appendf(out, "  \"materials\": [{\"name\": \"%s\", \"pbrMetallicRoughness\": {\"baseColorFactor\": [", k->name);
    for (int i = 0; i < 3; ++i) fmt(out, k->color[i]), kly_sb_append_c(out, ", ");
    kly_sb_appendf(out, "1.0], \"metallicFactor\": 0.0, \"roughnessFactor\": 0.8}}],\n");
    kly_sb_appendf(out, "  \"accessors\": [\n    {\"bufferView\": 0, \"componentType\": 5126, \"count\": %u, \"type\": \"VEC3\", \"min\": [", vcount);
    for (int i = 0; i < 3; ++i) fmt(out, mn[i]), kly_sb_append_c(out, i < 2 ? ", " : "], \"max\": [");
    for (int i = 0; i < 3; ++i) fmt(out, mx[i]), kly_sb_append_c(out, i < 2 ? ", " : "]},\n");
    kly_sb_appendf(out, "    {\"bufferView\": 1, \"componentType\": 5126, \"count\": %u, \"type\": \"VEC3\"},\n", vcount);
    kly_sb_appendf(out, "    {\"bufferView\": 2, \"componentType\": 5125, \"count\": %u, \"type\": \"SCALAR\"}\n  ],\n", icount);
    kly_sb_appendf(out, "  \"bufferViews\": [\n    {\"buffer\": 0, \"byteOffset\": 0, \"byteLength\": %u},\n", pos.len);
    kly_sb_appendf(out, "    {\"buffer\": 0, \"byteOffset\": %u, \"byteLength\": %u},\n", pos.len, nrm.len);
    kly_sb_appendf(out, "    {\"buffer\": 0, \"byteOffset\": %u, \"byteLength\": %u}\n  ],\n", pos.len + nrm.len, idx.len);
    kly_sb_appendf(out, "  \"buffers\": [{\"byteLength\": %u, \"uri\": \"data:application/octet-stream;base64,", all.len);
    base64(out, all.data, all.len);
    kly_sb_append_c(out, "\"}]\n}\n");
    kly_vec_free(&pos);
    kly_vec_free(&nrm);
    kly_vec_free(&idx);
    kly_vec_free(&all);
}

/* Stable GUID per asset path, so references survive regeneration. */
static uint64_t asset_guid(const char *rel) { return kly_hash_cstr(rel) | 1u; }

static bool write_assets(const char *root) {
    bool ok = true;
    for (size_t i = 0; i < KLY_ARRAY_COUNT(kits); ++i) {
        char rel[96], meta[160];
        snprintf(rel, sizeof rel, "assets/kit/%s.gltf", kits[i].name);
        KlyStrBuf sb = { 0 };
        kit_gltf(&kits[i], &sb);
        ok = ok && put_sb(root, rel, &sb);
        kly_sb_free(&sb);
        /* hash 0: the asset database fills in the content hash on first scan */
        snprintf(meta, sizeof meta, "asset version=1 guid=%llu type=\"model\" hash=0\n",
                 (unsigned long long)asset_guid(rel + strlen("assets/")));
        snprintf(rel, sizeof rel, "assets/kit/%s.gltf.kmeta", kits[i].name);
        ok = ok && put(root, rel, meta, strlen(meta));
    }
    return ok;
}

/* ---- tilesets ---- */

static bool interior_tileset(KlyTileset *ts) {
    /* The built-in kit with 4 m storeys (cell sizes are powers of two) and
     * the glTF meshes above. */
    KlyStrBuf src = { 0 };
    const char *t = kly_tileset_example_text();
    for (const char *p = t; *p;) {
        if (strncmp(p, "grid 2.0 3.0 2.0", 16) == 0) {
            kly_sb_append_c(&src, "grid 2.0 4.0 2.0");
            p += 16;
        } else if (strncmp(p, ".glb", 4) == 0) {
            kly_sb_append_c(&src, ".gltf");
            p += 4;
        } else {
            kly_sb_append_char(&src, *p++);
        }
    }
    KlyTilesetError err;
    bool ok = kly_tileset_parse(ts, kly_sb_str(&src), &err);
    if (!ok) kly_log_error("example: interior tileset line %u: %s", err.line, err.msg);
    kly_sb_free(&src);
    return ok;
}

static const char terrain_text[] =
    "tileset \"terrain\" version=1 {\n"
    "    grid 4.0 4.0 4.0\n"
    "    socket \"g\"\n"
    "    socket \"w\"\n"
    "    socket \"v\" vertical=#true\n"
    "    compat \"g\" \"w\"\n"
    "    tile \"grass\" mesh=\"kit/grass.gltf\" weight=20 { faces sides=\"g\" top=\"v\" bottom=\"v\"; }\n"
    "    tile \"flowers\" mesh=\"kit/flowers.gltf\" weight=5 { faces sides=\"g\" top=\"v\" bottom=\"v\"; }\n"
    "    tile \"pond\" mesh=\"kit/pond.gltf\" weight=3 { faces sides=\"w\" top=\"v\" bottom=\"v\"; }\n"
    "}\n";

/* ---- zones ---- */

typedef struct ZoneOwner {
    KlyWorld *w;
    int32_t per[3];
} ZoneOwner;

static int32_t floor_div(int32_t a, int32_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

static uint64_t owner(void *user, int32_t x, int32_t y, int32_t z) {
    ZoneOwner *o = user;
    return kly_world_zone_at_cell(o->w, kly_iv3(floor_div(x, o->per[0]), floor_div(y, o->per[1]), floor_div(z, o->per[2])));
}

/* Writes a zone file: hand-written entities, then the zone's tiles. */
static bool write_zone(const char *root, KlyWorld *w, KlyZoneKey key, const char *entities, const KlyTileGrid *g,
                       const KlyTileset *ts, const int32_t per[3]) {
    KlyIVec3 a = kly_world_zone_anchor(w, key);
    char id[KLY_ZONE_ID_MAX];
    kly_zone_id_format(a, id, sizeof id);
    KlyStrBuf text = { 0 };
    kly_sb_appendf(&text, "zone \"%s\" world=\"%s\"\n%s", id, kly_world_key(w), entities);
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *sec = kly_kdl_add(&doc, NULL, "section");
    kly_kdl_arg(&doc, sec, kly_kdl_str(&doc, "tiles"));
    ZoneOwner o = { w, { per[0], per[1], per[2] } };
    KlyTileSection s = { kly_cell_box(a.x * per[0], a.y * per[1], a.z * per[2], (a.x + 1) * per[0], (a.y + 1) * per[1],
                                      (a.z + 1) * per[2]),
                         owner, &o, key };
    kly_tile_section_write_kdl(g, ts, &s, &doc, sec);
    kly_kdl_write(&doc.root, &text);
    kly_kdl_free(&doc);
    KlyStrBuf path = { 0 };
    kly_project_zone_path(w, a, "", &path);
    bool ok = put_sb(root, kly_sb_cstr(&path) + (kly_sb_cstr(&path)[0] == '/'), &text);
    kly_sb_free(&path);
    kly_sb_free(&text);
    return ok;
}

/* A static slab under a zone so dynamic props have something to land on. */
static void ground_entity(KlyStrBuf *sb, uint64_t guid, float hx, float y, float hz) {
    kly_sb_appendf(sb,
                   "entity %llu {\n"
                   "    KlyTransform { pos %.1f %.2f %.1f; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }\n"
                   "    KlyRigidBody motion=0 friction=0.6 gravity_factor=1.0 allow_sleeping=#true\n"
                   "    KlyCollider type=1 { half_extents %.1f 0.5 %.1f; }\n"
                   "}\n",
                   (unsigned long long)guid, (double)hx, (double)(y - 0.5f), (double)hz, (double)hx, (double)hz);
}

static bool interior(const char *root, KlyProject *p) {
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main", .display_name = "Main",
                                                              .cell_size = { 32, 16, 32 }, .overlap_m = 4, .seed = 1 });
    const char *names[] = { "Entrance Hall", "Gallery", "Library" };
    KlyZoneKey keys[3];
    for (int i = 0; i < 3; ++i) {
        KlyIVec3 c = kly_iv3(i, 0, 0);
        /* Step 2 creates the zone; step 3 renames it (the ID never changes). */
        KLY_CHECK(kly_world_zone_create(w, &c, 1, NULL, &keys[i]));
        kly_world_zone_set_display_name(w, keys[i], names[i]);
    }
    kly_project_set_start_zone(p, keys[0]);
    kly_kdl_add(kly_world_extras(w), NULL, "tileset");
    kly_kdl_arg(kly_world_extras(w), kly_world_extras(w)->root.last_child, kly_kdl_str(kly_world_extras(w), "interior"));

    KlyTileset ts;
    if (!interior_tileset(&ts)) return false;
    KlyStrBuf tsb = { 0 };
    kly_tileset_write(&ts, &tsb);
    bool ok = put_sb(root, "tilesets/interior.ktiles", &tsb);
    kly_sb_free(&tsb);
    /* Steps 5 and 6: rooms painted with the Room tool; the solver fills
     * walls, floors, ceilings and the doors that join them. 16 x 4 x 16
     * tiles per cell. */
    KlyTileGrid *g = kly_tile_grid_create();
    KlyTileBuild *b = kly_tile_build_create(&(KlyTileBuildDesc){ .ts = &ts, .grid = g, .seed = 2026 });
    kly_tile_room_add(b, kly_cell_box(2, 0, 2, 15, 3, 14), NULL);  /* Entrance Hall */
    kly_tile_room_add(b, kly_cell_box(14, 0, 3, 31, 3, 13), NULL); /* Gallery, through the hall's east wall */
    kly_tile_room_add(b, kly_cell_box(30, 0, 2, 46, 3, 14), NULL); /* Library */
    ok = ok && kly_tile_build_solve(b, NULL);
    ok = ok && kly_tile_room_doors(b, NULL) >= 2 && kly_tile_room_unreachable(b) == 0;
    if (!ok) kly_log_error("example: the rooms did not solve");
    int32_t per[3] = { 16, 4, 16 };
    for (int i = 0; i < 3 && ok; ++i) {
        KlyStrBuf e = { 0 };
        ground_entity(&e, 0x4a41430000000100ull + (uint64_t)i, 16.0f, 0.2f, 16.0f);
        if (i == 0) {
            kly_sb_append_c(&e, "entity 5352135737868780033 {\n"
                                "    KlyName name=\"player_start\"\n"
                                "    KlyTransform { pos 17.0 0.2 17.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }\n"
                                "}\n");
            /* a crate Jac can push: saved as zone-local deltas */
            kly_sb_appendf(&e,
                           "entity 5352135737868780034 {\n"
                           "    KlyTransform { pos 10.0 0.7 10.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0; }\n"
                           "    KlyRigidBody motion=2 friction=0.5 linear_damping=0.05 angular_damping=0.05 "
                           "gravity_factor=1.0 allow_sleeping=#true\n"
                           "    KlyCollider type=1 { half_extents 0.5 0.5 0.5; }\n"
                           "    KlyStaticMesh asset=%llu mesh=0\n"
                           "    SaveProfile kind=\"ZoneLocal\"\n"
                           "}\n",
                           (unsigned long long)asset_guid("kit/crate.gltf"));
        }
        ok = write_zone(root, w, keys[i], kly_sb_cstr(&e), g, &ts, per);
        kly_sb_free(&e);
    }
    kly_tile_build_destroy(b);
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
    return ok;
}

static bool outdoors(const char *root, KlyProject *p) {
    /* Step 8: a second world with its own grid, terrain tiles aligned to the
     * zone footprints. */
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Outdoors", .display_name = "Outdoors",
                                                              .cell_size = { 64, 32, 64 }, .seed = 8 });
    kly_kdl_add(kly_world_extras(w), NULL, "tileset");
    kly_kdl_arg(kly_world_extras(w), kly_world_extras(w)->root.last_child, kly_kdl_str(kly_world_extras(w), "terrain"));
    KlyTileset ts;
    KlyTilesetError err;
    if (!kly_tileset_parse(&ts, KLY_STR(terrain_text), &err)) {
        kly_log_error("example: terrain tileset line %u: %s", err.line, err.msg);
        kly_tileset_free(&ts);
        return false;
    }
    KlyStrBuf tsb = { 0 };
    kly_tileset_write(&ts, &tsb);
    bool ok = put_sb(root, "tilesets/terrain.ktiles", &tsb);
    kly_sb_free(&tsb);
    KlyTileGrid *g = kly_tile_grid_create();
    KlyWfc *wfc = kly_wfc_create();
    KlyWfcResult r = { 0 };
    KlyWfcGridSolve s = { kly_cell_box(-16, 0, -16, 32, 1, 32), 88, 0, NULL, NULL };
    ok = ok && kly_wfc_solve_grid(wfc, &ts, g, &s, &r);
    kly_wfc_result_free(&r);
    kly_wfc_destroy(wfc);
    int32_t per[3] = { 16, 8, 16 };
    uint32_t n = 0;
    for (int z = -1; z <= 1 && ok; ++z)
        for (int x = -1; x <= 1 && ok; ++x) {
            KlyIVec3 c = kly_iv3(x, 0, z);
            KlyZoneKey k;
            ok = kly_world_zone_create(w, &c, 1, x == 0 && z == 0 ? "Meadow" : NULL, &k);
            KlyStrBuf e = { 0 };
            ground_entity(&e, 0x4a41430000000200ull + n++, 32.0f, 0.0f, 32.0f);
            ok = ok && write_zone(root, w, k, kly_sb_cstr(&e), g, &ts, per);
            kly_sb_free(&e);
        }
    kly_tile_grid_destroy(g);
    kly_tileset_free(&ts);
    return ok;
}

static const char input_text[] =
    "action \"move_x\" kind=\"axis\" {\n"
    "    key \"D\"\n    key \"A\" scale=-1.0\n    gamepad-axis \"left_x\" deadzone=0.2\n}\n"
    "action \"move_z\" kind=\"axis\" {\n"
    "    key \"S\"\n    key \"W\" scale=-1.0\n    gamepad-axis \"left_y\" deadzone=0.2\n}\n"
    "action \"move_y\" kind=\"axis\" {\n    key \"E\"\n    key \"Q\" scale=-1.0\n}\n"
    "action \"jump\" kind=\"button\" {\n    key \"Space\"\n    gamepad-button \"south\"\n}\n";

bool kly_example_jac_generate(const char *root) {
    kly_fs_mkdirs(root);
    KlyProject *p = kly_project_create(&(KlyProjectDesc){ .name = "Jac's First Session" });
    bool ok = write_assets(root) && interior(root, p) && outdoors(root, p);
    ok = ok && kly_project_save(p, root);
    ok = ok && put(root, "input.kdl", input_text, strlen(input_text));
    ok = ok && put(root, ".gitignore", ".klyto/\nsettings.user\n", strlen(".klyto/\nsettings.user\n"));
    kly_project_destroy(p);
    /* Let the asset database settle the sidecars (content hashes); it keeps
     * the GUIDs written above. */
    KlyAssetDb *db = ok ? kly_assets_open(&(KlyAssetDbDesc){ .project_dir = root }) : NULL;
    if (db) kly_assets_close(db);
    KlyStrBuf cache = { 0 };
    kly_path_join(&cache, root, ".klyto");
    if (kly_fs_exists(kly_sb_cstr(&cache))) kly_fs_remove_tree(kly_sb_cstr(&cache));
    kly_sb_free(&cache);
    return ok && db;
}
