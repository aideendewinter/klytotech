/* Terrain: columns and settings, the .kterr format (round trips,
 * determinism, corrupt files), seams across tiles, brushes (every tool,
 * determinism, editing limits, undo), streaming references, physics,
 * chunk LOD meshes, foliage and HLOD contributions. */
#include "kly_test.h"
#include "kly/fs.h"
#include "kly/job.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/physics.h"
#include "kly/thread.h"
#include "kly/terrain.h"
#include "kly/world.h"

#include <stdio.h>
#include <stdlib.h>

/* ---- fixtures ---------------------------------------------------------------- */

/* A world of 64 x 32 x 64 m cells with a 3 x 3 grid of zones at y = 0. */
typedef struct Fix {
    KlyProject *p;
    KlyWorld *w;
    KlyZoneKey zones[3][3]; /* [z + 1][x + 1] */
} Fix;

static void fix_init(Fix *f, uint32_t resolution) {
    memset(f, 0, sizeof *f);
    f->p = kly_project_create(&(KlyProjectDesc){ .name = "T" });
    f->w = kly_project_world_create(f->p, &(KlyWorldDesc){ .key = "Outdoors", .cell_size = { 64, 32, 64 }, .seed = 8 });
    for (int z = -1; z <= 1; ++z)
        for (int x = -1; x <= 1; ++x) {
            KlyIVec3 c = kly_iv3(x, 0, z);
            KLY_CHECK(kly_world_zone_create(f->w, &c, 1, NULL, &f->zones[z + 1][x + 1]));
        }
    KlyTerrainSettings s = kly_terrain_settings_default();
    s.resolution = resolution;
    s.height_min = -64;
    s.height_max = 192;
    kly_terrain_settings_to_world(f->w, &s);
}

static void fix_free(Fix *f) { kly_project_destroy(f->p); }

static KlyTerrain *terrain_new(Fix *f, const char *root) {
    return kly_terrain_create(&(KlyTerrainDesc){ .world = f->w, .root = root });
}

/* Every pair of resident tiles agrees on every sample they share. */
static uint32_t seam_mismatches(const KlyTerrain *t) {
    uint32_t bad = 0, n = kly_terrain_tile_count(t);
    for (uint32_t a = 0; a < n; ++a) {
        const KlyTerrainTileData *da = kly_terrain_tile_data(kly_terrain_tile_at(t, a));
        uint32_t res = da->resolution, q = res - 1, L = da->layer_count;
        for (uint32_t b = 0; b < n; ++b) {
            if (a == b) continue;
            const KlyTerrainTileData *db = kly_terrain_tile_data(kly_terrain_tile_at(t, b));
            int dx = db->column.x - da->column.x, dz = db->column.z - da->column.z;
            if (abs(dx) > 1 || abs(dz) > 1) continue;
            for (uint32_t j = 0; j < res; ++j)
                for (uint32_t i = 0; i < res; ++i) {
                    int64_t bi = (int64_t)i - dx * (int64_t)q, bj = (int64_t)j - dz * (int64_t)q;
                    if (bi < 0 || bj < 0 || bi > q || bj > q) continue;
                    uint32_t ia = j * res + i, ib = (uint32_t)(bj * res + bi);
                    if (da->heights[ia] != db->heights[ib]) bad++;
                    if (memcmp(&da->splat[ia * L], &db->splat[ib * L], L) != 0) bad++;
                    if (((da->holes[ia >> 3] >> (ia & 7)) & 1) != ((db->holes[ib >> 3] >> (ib & 7)) & 1)) bad++;
                }
        }
    }
    return bad;
}

static const char *tmp_root(const char *name, char *buf, size_t cap) {
    snprintf(buf, cap, "%s/%s", kly_test_tmpdir(), name);
    kly_fs_remove_tree(buf);
    kly_fs_mkdirs(buf);
    return buf;
}

/* ---- columns and settings ------------------------------------------------------------- */

KLY_TEST(terrain_column_names_and_keys) {
    char buf[48];
    kly_terrain_column_format(kly_terrain_column(3, -1), buf, sizeof buf);
    KLY_EXPECT_STR(buf, "x+0003.z-0001");
    KlyTerrainColumn c;
    KLY_EXPECT(kly_terrain_column_parse(KLY_STR("x-0012.z+0000"), &c) && c.x == -12 && c.z == 0);
    KLY_EXPECT(!kly_terrain_column_parse(KLY_STR("x+12.z+0000"), &c));
    KLY_EXPECT(!kly_terrain_column_parse(KLY_STR("x-0000.z+0000"), &c));
    KLY_EXPECT(!kly_terrain_column_parse(KLY_STR("x+0001.z+00001"), &c));
    KLY_EXPECT(!kly_terrain_column_parse(KLY_STR("x+0001.y+0001"), &c));
    /* keys sort by (z, x), negatives first */
    KLY_EXPECT(kly_terrain_column_key(kly_terrain_column(5, -1)) < kly_terrain_column_key(kly_terrain_column(-5, 0)));
    KLY_EXPECT(kly_terrain_column_key(kly_terrain_column(-1, 0)) < kly_terrain_column_key(kly_terrain_column(0, 0)));
    KlyTerrainColumn r = kly_terrain_column_of_key(kly_terrain_column_key(kly_terrain_column(-7, 9)));
    KLY_EXPECT(r.x == -7 && r.z == 9);
}

KLY_TEST(terrain_settings_round_trip_through_the_world_file) {
    Fix f;
    fix_init(&f, 65);
    KlyTerrainSettings s;
    KLY_REQUIRE(kly_terrain_settings_from_world(f.w, &s));
    s.layers[1].color = kly_v4(0.22f, 0.5f, 0.125f, 1.0f);
    s.foliage_count = 1;
    s.foliage[0] = (KlyFoliageType){ .name = "tuft", .layer = 0, .density = 0.4f, .max_slope_deg = 30, .min_height = -10,
                                     .max_height = 50, .min_scale = 0.8f, .max_scale = 1.2f, .size = 0.6f,
                                     .shape = KLY_FOLIAGE_GRASS, .color = { 0.3f, 0.6f, 0.2f, 1 }, .hlod = true };
    kly_terrain_settings_to_world(f.w, &s);
    kly_terrain_settings_to_world(f.w, &s); /* replaces, never duplicates */
    KlyStrBuf text = { 0 };
    kly_world_write_kworld(f.w, &text);
    KLY_EXPECT(strstr(kly_sb_cstr(&text), "terrain resolution=65") != NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&text), "color 0.22 0.5 0.125 1.0") != NULL);
    const char *first = strstr(kly_sb_cstr(&text), "terrain ");
    KLY_EXPECT(first && strstr(first + 1, "\nterrain ") == NULL);
    /* read back into a fresh world */
    KlyProject *p2 = kly_project_create(&(KlyProjectDesc){ .name = "T2" });
    KlyWorld *w2 = kly_project_world_create(p2, &(KlyWorldDesc){ .key = "Outdoors" });
    KlyStrBuf err = { 0 };
    KLY_REQUIRE(kly_world_read_kworld(w2, kly_sb_str(&text), "Outdoors.kworld", &err));
    KlyTerrainSettings r;
    KLY_REQUIRE(kly_terrain_settings_from_world(w2, &r));
    KLY_EXPECT_EQ_INT(r.resolution, 65);
    KLY_EXPECT(r.height_min == -64 && r.height_max == 192);
    KLY_EXPECT_EQ_INT(r.layer_count, 4);
    KLY_EXPECT(r.layers[1].color.x == 0.22f && r.layers[1].color.z == 0.125f);
    KLY_EXPECT_EQ_INT(r.foliage_count, 1);
    KLY_EXPECT_STR(r.foliage[0].name, "tuft");
    KLY_EXPECT(r.foliage[0].density == 0.4f && r.foliage[0].hlod && r.foliage[0].shape == KLY_FOLIAGE_GRASS);
    /* invalid settings are rejected */
    KlyTerrainSettings bad = s;
    bad.resolution = 100;
    KLY_EXPECT(!kly_terrain_settings_valid(&bad, NULL));
    bad = s;
    bad.foliage[0].layer = 9;
    KLY_EXPECT(!kly_terrain_settings_valid(&bad, NULL));
    kly_sb_free(&err);
    kly_sb_free(&text);
    kly_project_destroy(p2);
    fix_free(&f);
}

KLY_TEST(terrain_quantization_covers_the_height_range) {
    KlyTerrainSettings s = kly_terrain_settings_default();
    KLY_EXPECT_EQ_INT(kly_terrain_quantize(&s, s.height_min), 0);
    KLY_EXPECT_EQ_INT(kly_terrain_quantize(&s, s.height_max), 65535);
    KLY_EXPECT_EQ_INT(kly_terrain_quantize(&s, -1e9), 0);
    KLY_EXPECT_EQ_INT(kly_terrain_quantize(&s, 1e9), 65535);
    double step = (s.height_max - s.height_min) / 65535.0;
    for (double h = -100; h < 100; h += 7.31) KLY_EXPECT_NEAR(kly_terrain_dequantize(&s, kly_terrain_quantize(&s, h)), h, step * 0.51);
}

/* ---- the .kterr format ---------------------------------------------------------------- */

static void rough_tile(KlyTerrainTileData *d, const KlyTerrainSettings *s, KlyTerrainColumn c, uint64_t seed) {
    kly_terrain_tile_data_init(d, s, c, 10.0);
    uint32_t res = d->resolution, L = d->layer_count;
    for (uint32_t j = 0; j < res; ++j)
        for (uint32_t i = 0; i < res; ++i) {
            uint32_t k = j * res + i;
            d->heights[k] = (uint16_t)(20000 + 3000 * sinf((float)i * 0.13f + (float)seed) + 2000 * cosf((float)j * 0.07f) +
                                       (kly_hash_u64(seed * 7919 + k) & 63));
            float w[8];
            for (uint32_t l = 0; l < L; ++l) w[l] = (float)((kly_hash_u64(seed + k * 31 + l) >> 50) % 9) * (l == 0 ? 4.0f : 1.0f);
            /* normalised like the terrain does */
            float sum = 0;
            for (uint32_t l = 0; l < L; ++l) sum += w[l];
            uint32_t tot = 0;
            for (uint32_t l = 0; l < L; ++l) {
                d->splat[k * L + l] = sum > 0 ? (uint8_t)(w[l] * 255.0f / sum) : (l == 0 ? 255 : 0);
                tot += d->splat[k * L + l];
            }
            d->splat[k * L] = (uint8_t)(d->splat[k * L] + (255 - tot));
            if ((kly_hash_u64(seed ^ k) & 255) == 0) d->holes[k >> 3] |= (uint8_t)(1u << (k & 7));
        }
}

KLY_TEST(terrain_kterr_round_trips_with_deterministic_bytes) {
    KlyTerrainSettings s = kly_terrain_settings_default();
    uint32_t sizes[] = { 17, 65, 257 };
    for (uint32_t r = 0; r < 3; ++r) {
        s.resolution = sizes[r];
        KlyTerrainTileData d, back;
        rough_tile(&d, &s, kly_terrain_column(-3, 5), r + 1);
        KlyStrBuf a = { 0 }, b = { 0 }, err = { 0 };
        kly_kterr_encode(&d, &a);
        kly_kterr_encode(&d, &b);
        KLY_EXPECT(a.len == b.len && memcmp(a.data, b.data, a.len) == 0);
        KLY_REQUIRE(kly_kterr_decode(a.data, a.len, &back, &err));
        KLY_EXPECT_EQ_U64(kly_terrain_tile_data_hash(&back), kly_terrain_tile_data_hash(&d));
        KLY_EXPECT(back.column.x == -3 && back.column.z == 5 && back.height_min == s.height_min);
        /* noisy data costs about its raw size, never much more */
        size_t raw = (size_t)sizes[r] * sizes[r] * (2 + s.layer_count);
        KLY_EXPECT(a.len < raw + raw / 2);
        kly_terrain_tile_data_free(&back);
        kly_terrain_tile_data_free(&d);
        kly_sb_free(&a);
        kly_sb_free(&b);
        kly_sb_free(&err);
    }
    /* smooth relief and painted areas compress well */
    s.resolution = 257;
    KlyTerrainTileData smooth;
    kly_terrain_tile_data_init(&smooth, &s, kly_terrain_column(0, 0), 0.0);
    for (uint32_t j = 0; j < 257; ++j)
        for (uint32_t i = 0; i < 257; ++i) {
            uint32_t k = j * 257 + i;
            smooth.heights[k] = (uint16_t)(30000 + 2000 * sinf((float)i * 0.05f) * cosf((float)j * 0.03f));
            if (i > 128) {
                smooth.splat[k * 4] = (uint8_t)(255 - KLY_MIN(i - 128, 255u));
                smooth.splat[k * 4 + 2] = (uint8_t)KLY_MIN(i - 128, 255u);
            }
        }
    KlyStrBuf sb = { 0 };
    kly_kterr_encode(&smooth, &sb);
    KLY_EXPECT(sb.len < (size_t)257 * 257 * 6 / 3);
    kly_sb_free(&sb);
    kly_terrain_tile_data_free(&smooth);
    /* a flat tile is tiny */
    KlyTerrainTileData flat;
    kly_terrain_tile_data_init(&flat, &s, kly_terrain_column(0, 0), 0.0);
    KlyStrBuf fb = { 0 };
    kly_kterr_encode(&flat, &fb);
    KLY_EXPECT(fb.len < 4096);
    kly_sb_free(&fb);
    kly_terrain_tile_data_free(&flat);
}

/* CRC-32 (IEEE, reflected) to re-seal mutated files, so the fuzzer gets
 * past the checksums into the decoder proper. */
static uint32_t test_crc32(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) {
        c ^= p[i];
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}
static void put32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i));
}

/* Mutated, re-sealed tiles: the decoder refuses or accepts, never crashes,
 * and whatever it accepts encodes back to data that decodes the same. */
KLY_TEST(terrain_kterr_fuzz) {
    KlyTerrainSettings s = kly_terrain_settings_default();
    s.resolution = 17;
    KlyTerrainTileData d;
    rough_tile(&d, &s, kly_terrain_column(1, -2), 5);
    KlyStrBuf good = { 0 }, enc = { 0 };
    kly_kterr_encode(&d, &good);
    kly_terrain_tile_data_free(&d);
    uint64_t st = 0x6b74657272ull;
    uint8_t *buf = kly_alloc(good.len + 256);
    uint32_t accepted = 0;
    for (int round = 0; round < 3000; ++round) {
        size_t n = good.len;
        memcpy(buf, good.data, n);
        uint32_t edits = 1 + (uint32_t)(kly_hash_u64(++st) % 4);
        for (uint32_t e = 0; e < edits; ++e) {
            uint64_t h = kly_hash_u64(++st);
            /* mostly the payload; sometimes header fields (sizes, flags, ranges) */
            size_t lo = (h & 7) == 0 ? 8 : 48;
            size_t at = lo + (size_t)((h >> 8) % (n > lo ? n - lo : 1));
            switch ((h >> 4) & 3) {
            case 0: buf[at] ^= (uint8_t)(1u << ((h >> 40) & 7)); break;
            case 1: buf[at] = (uint8_t)(h >> 48); break;
            case 2: n = at > 48 ? at : n; break;                       /* truncate */
            default: if (n < good.len + 200) buf[n++] = (uint8_t)(h >> 32); break; /* extend */
            }
        }
        put32(buf + 36, (uint32_t)(n - 48));
        put32(buf + 40, test_crc32(buf + 48, n - 48));
        put32(buf + 44, test_crc32(buf, 44));
        KlyTerrainTileData out, back;
        if (!kly_kterr_decode(buf, n, &out, NULL)) continue;
        accepted++;
        kly_sb_clear(&enc);
        kly_kterr_encode(&out, &enc);
        bool again = kly_kterr_decode(enc.data, enc.len, &back, NULL);
        if (!again || kly_terrain_tile_data_hash(&back) != kly_terrain_tile_data_hash(&out))
            kly_test_fail(__FILE__, __LINE__, "round %d: accepted tile does not re-encode faithfully", round);
        if (again) kly_terrain_tile_data_free(&back);
        kly_terrain_tile_data_free(&out);
    }
    KLY_EXPECT(accepted > 0);
    kly_free(buf);
    kly_sb_free(&good);
    kly_sb_free(&enc);
}

KLY_TEST(terrain_kterr_rejects_corrupt_files) {
    KlyTerrainSettings s = kly_terrain_settings_default();
    s.resolution = 33;
    KlyTerrainTileData d, out;
    rough_tile(&d, &s, kly_terrain_column(1, 2), 9);
    KlyStrBuf good = { 0 }, err = { 0 };
    kly_kterr_encode(&d, &good);
    /* every truncation fails */
    uint32_t accepted = 0;
    for (size_t n = 0; n < good.len; n += good.len / 97 + 1) {
        if (kly_kterr_decode(good.data, n, &out, &err)) {
            accepted++;
            kly_terrain_tile_data_free(&out);
        }
    }
    KLY_EXPECT_EQ_INT(accepted, 0);
    /* every single-bit flip is caught (CRCs and validation) */
    uint8_t *copy = kly_alloc(good.len);
    for (size_t i = 0; i < good.len; i += 7) {
        memcpy(copy, good.data, good.len);
        copy[i] ^= (uint8_t)(1u << (i % 8));
        if (kly_kterr_decode(copy, good.len, &out, &err)) {
            accepted++;
            kly_terrain_tile_data_free(&out);
        }
    }
    KLY_EXPECT_EQ_INT(accepted, 0);
    /* a valid CRC over a broken stream is still rejected: trailing bytes */
    KlyStrBuf longer = { 0 };
    kly_sb_append(&longer, kly_sb_str(&good));
    kly_sb_append_char(&longer, 1);
    kly_sb_clear(&err);
    KLY_EXPECT(!kly_kterr_decode(longer.data, longer.len, &out, &err));
    KLY_EXPECT(err.len > 0);
    /* garbage */
    KLY_EXPECT(!kly_kterr_decode("hello", 5, &out, NULL));
    kly_free(copy);
    kly_sb_free(&longer);
    kly_sb_free(&good);
    kly_sb_free(&err);
    kly_terrain_tile_data_free(&d);
}

KLY_TEST(terrain_files_are_written_atomically_and_read_back) {
    char root[512];
    tmp_root("terrain-files", root, sizeof root);
    Fix f;
    fix_init(&f, 33);
    KlyTerrain *t = terrain_new(&f, root);
    KLY_REQUIRE(t != NULL);
    KlyTerrainTile *tile = kly_terrain_tile_create(t, kly_terrain_column(0, 0), 5.0);
    KLY_REQUIRE(tile != NULL);
    KLY_EXPECT(kly_terrain_tile_dirty(tile));
    KLY_REQUIRE(kly_terrain_save(t));
    KLY_EXPECT(!kly_terrain_tile_dirty(tile));
    KlyStrBuf path = { 0 };
    kly_terrain_tile_path(f.w, root, kly_terrain_column(0, 0), &path);
    KLY_EXPECT(strstr(kly_sb_cstr(&path), "/worlds/Outdoors/terrain/x+0000.z+0000.kterr") != NULL);
    KlyTerrainTileData d;
    bool exists = false;
    KLY_REQUIRE(kly_terrain_tile_read_file(kly_sb_cstr(&path), &d, &exists));
    KLY_EXPECT(exists);
    KLY_EXPECT_EQ_U64(kly_terrain_tile_data_hash(&d), kly_terrain_tile_data_hash(kly_terrain_tile_data(tile)));
    kly_terrain_tile_data_free(&d);
    /* no temp files left behind */
    KlyPathList names = { 0 };
    KlyStrBuf dir = { 0 };
    kly_sb_appendf(&dir, "%s/worlds/Outdoors/terrain", root);
    KLY_REQUIRE(kly_fs_list(kly_sb_cstr(&dir), &names));
    KLY_EXPECT_EQ_INT(names.len, 1);
    kly_fs_list_free(&names);
    /* missing and corrupt files */
    KlyStrBuf missing = { 0 };
    kly_terrain_tile_path(f.w, root, kly_terrain_column(5, 5), &missing);
    KLY_EXPECT(!kly_terrain_tile_read_file(kly_sb_cstr(&missing), &d, &exists) && !exists);
    KLY_REQUIRE(kly_fs_write(kly_sb_cstr(&missing), "KTERgarbage", 11));
    kly_log_set_stderr(false);
    KLY_EXPECT(!kly_terrain_tile_read_file(kly_sb_cstr(&missing), &d, &exists) && exists);
    kly_log_set_stderr(true);
    kly_sb_free(&missing);
    kly_sb_free(&dir);
    kly_sb_free(&path);
    kly_terrain_destroy(t);
    fix_free(&f);
}

/* ---- seams ------------------------------------------------------------------------------- */

KLY_TEST(terrain_new_tiles_take_their_edges_from_neighbours) {
    Fix f;
    fix_init(&f, 33);
    KlyTerrain *t = terrain_new(&f, NULL);
    kly_terrain_tile_create(t, kly_terrain_column(0, 0), 10.0);
    /* make the shared edge interesting */
    for (int64_t gz = 0; gz <= 32; ++gz) kly_terrain_set_height(t, 32, gz, 12.0 + (double)gz * 0.25);
    kly_terrain_tile_create(t, kly_terrain_column(1, 0), 30.0);
    kly_terrain_tile_create(t, kly_terrain_column(1, 1), -5.0);
    kly_terrain_tile_create(t, kly_terrain_column(0, 1), 0.0);
    KLY_EXPECT_EQ_INT(seam_mismatches(t), 0);
    float a, b;
    KLY_REQUIRE(kly_terrain_get_height(t, 32, 16, &a));
    KLY_EXPECT_NEAR(a, 16.0, 0.01);
    /* the new tile's interior blends from that edge towards its own height */
    KLY_REQUIRE(kly_terrain_get_height(t, 33, 16, &b));
    KLY_EXPECT(fabsf(b - a) < 2.0f);
    kly_terrain_destroy(t);
    fix_free(&f);
}

KLY_TEST(terrain_adopted_tiles_never_open_a_crack) {
    Fix f;
    fix_init(&f, 33);
    KlyTerrain *t = terrain_new(&f, NULL);
    const KlyTerrainSettings *s = kly_terrain_settings(t);
    KlyTerrainTileData a, b;
    rough_tile(&a, s, kly_terrain_column(0, 0), 1);
    rough_tile(&b, s, kly_terrain_column(1, 0), 2); /* disagrees on the shared edge */
    KLY_REQUIRE(kly_terrain_tile_adopt(t, &a));
    KLY_REQUIRE(kly_terrain_tile_adopt(t, &b));
    KLY_EXPECT_EQ_INT(seam_mismatches(t), 0);
    kly_terrain_tile_data_free(&a);
    kly_terrain_tile_data_free(&b);
    kly_terrain_destroy(t);
    fix_free(&f);
}

KLY_TEST(terrain_sample_writes_reach_every_tile_holding_the_sample) {
    Fix f;
    fix_init(&f, 17);
    KlyTerrain *t = terrain_new(&f, NULL);
    for (int z = 0; z < 2; ++z)
        for (int x = 0; x < 2; ++x) kly_terrain_tile_create(t, kly_terrain_column(x, z), 0.0);
    /* the corner shared by four tiles */
    KLY_EXPECT_EQ_INT(kly_terrain_set_height(t, 16, 16, 7.5), 4);
    KLY_EXPECT_EQ_INT(kly_terrain_set_hole(t, 16, 16, true), 4);
    uint8_t w[8] = { 0, 255, 0, 0 };
    KLY_EXPECT_EQ_INT(kly_terrain_set_splat(t, 16, 16, w), 4);
    KLY_EXPECT_EQ_INT(kly_terrain_set_height(t, 16, 5, 7.5), 2);
    KLY_EXPECT_EQ_INT(kly_terrain_set_height(t, 5, 5, 7.5), 1);
    KLY_EXPECT_EQ_INT(seam_mismatches(t), 0);
    bool hole;
    KLY_EXPECT(kly_terrain_get_hole(t, 16, 16, &hole) && hole);
    uint8_t got[8];
    KLY_EXPECT(kly_terrain_get_splat(t, 16, 16, got) && got[1] == 255 && got[0] == 0);
    kly_terrain_destroy(t);
    fix_free(&f);
}

/* ---- brushes ------------------------------------------------------------------------------ */

static KlyTerrainBrush brush(KlyTerrainTool tool, float radius, float strength) {
    return (KlyTerrainBrush){ .tool = tool, .falloff = KLY_FALLOFF_SMOOTH, .radius = radius, .strength = strength,
                              .hardness = 0.3f, .seed = 77, .layer = 2, .iterations = 6 };
}

/* 2 x 2 tiles of 64 m around the origin of the world (columns -1..0). */
static KlyTerrain *quad_terrain(Fix *f, uint32_t res) {
    KlyTerrain *t = terrain_new(f, NULL);
    for (int z = -1; z <= 0; ++z)
        for (int x = -1; x <= 0; ++x) kly_terrain_tile_create(t, kly_terrain_column(x, z), 4.0);
    return t;
    KLY_UNUSED(res);
}

/* A stroke of every tool across the corner where the four tiles meet. */
static void every_tool(KlyTerrain *t) {
    KlyTerrainStroke *s = kly_terrain_stroke_begin(t);
    KlyTerrainBrush raise = brush(KLY_TERRAIN_RAISE, 12, 1);
    for (int k = 0; k < 6; ++k) kly_terrain_stroke_dab(s, &raise, -6.0 + k * 2.5, -3.0 + k);
    kly_terrain_undo_free(kly_terrain_stroke_end(s));
    KlyTerrainTool tools[] = { KLY_TERRAIN_LOWER, KLY_TERRAIN_SMOOTH, KLY_TERRAIN_FLATTEN, KLY_TERRAIN_NOISE,
                               KLY_TERRAIN_ERODE, KLY_TERRAIN_PAINT, KLY_TERRAIN_HOLE };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(tools); ++i) {
        KlyTerrainBrush b = brush(tools[i], 9, 0.8f);
        b.target_height = 1.0f;
        kly_terrain_apply(t, &b, 3.0 - (double)i, -2.0 + (double)i * 0.7, NULL);
    }
    KlyTerrainBrush ramp = brush(KLY_TERRAIN_RAMP, 4, 1);
    ramp.ramp_start = kly_dv3(-20, 2, -20);
    ramp.ramp_end = kly_dv3(20, 14, 18);
    kly_terrain_apply(t, &ramp, 0, 0, NULL);
}

KLY_TEST(terrain_every_brush_works_across_seams) {
    Fix f;
    fix_init(&f, 65);
    KlyTerrain *t = quad_terrain(&f, 65);
    uint64_t h0 = kly_terrain_hash(t);
    for (int tool = 0; tool < KLY_TERRAIN_TOOL_COUNT; ++tool) {
        KlyTerrainBrush b = brush((KlyTerrainTool)tool, 10, 1);
        b.target_height = 20;
        b.ramp_start = kly_dv3(-15, 0, 0);
        b.ramp_end = kly_dv3(15, 12, 0);
        if (tool == KLY_TERRAIN_SMOOTH || tool == KLY_TERRAIN_ERODE) /* needs relief first */
            kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_NOISE, .radius = 12, .strength = 1, .seed = 3, .noise_scale = 3 }, 0, 0, NULL);
        uint64_t before = kly_terrain_hash(t);
        KlyTerrainDabResult r = kly_terrain_apply(t, &b, 0.0, 0.0, NULL);
        KLY_EXPECT(r.changed > 0);
        KLY_EXPECT(kly_terrain_hash(t) != before);
        KLY_EXPECT_EQ_INT(r.blocked, 0);
        KLY_EXPECT_EQ_INT(seam_mismatches(t), 0);
    }
    KLY_EXPECT(kly_terrain_hash(t) != h0);
    kly_terrain_destroy(t);
    fix_free(&f);
}

KLY_TEST(terrain_brush_effects) {
    Fix f;
    fix_init(&f, 65);
    KlyTerrain *t = quad_terrain(&f, 65);
    float h;
    /* raise: highest in the middle, untouched outside the radius */
    kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_RAISE, .radius = 8, .strength = 1 }, 0, 0, NULL);
    float mid, edge, out;
    KLY_REQUIRE(kly_terrain_height_at(t, 0, 0, &mid) && kly_terrain_height_at(t, 6, 0, &edge) && kly_terrain_height_at(t, 9, 0, &out));
    KLY_EXPECT(mid > edge && edge > out);
    KLY_EXPECT_NEAR(mid, 4.0 + 8 * 0.05, 0.01);
    KLY_EXPECT_NEAR(out, 4.0, 0.005);
    /* flatten pulls to the target */
    for (int i = 0; i < 20; ++i)
        kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_FLATTEN, .falloff = KLY_FALLOFF_CONSTANT, .radius = 5, .strength = 0.5f, .target_height = 10 }, -20, -20, NULL);
    KLY_REQUIRE(kly_terrain_height_at(t, -20, -20, &h));
    KLY_EXPECT_NEAR(h, 10.0, 0.01);
    /* ramp: a straight slope between its ends */
    KlyTerrainBrush ramp = { .tool = KLY_TERRAIN_RAMP, .falloff = KLY_FALLOFF_CONSTANT, .radius = 3, .strength = 1,
                             .ramp_start = { 10, 0, -30 }, .ramp_end = { 30, 10, -30 } };
    kly_terrain_apply(t, &ramp, 0, 0, NULL);
    KLY_REQUIRE(kly_terrain_height_at(t, 20, -30, &h));
    KLY_EXPECT_NEAR(h, 5.0, 0.05);
    KLY_REQUIRE(kly_terrain_height_at(t, 15, -30, &h));
    KLY_EXPECT_NEAR(h, 2.5, 0.05);
    /* paint: weights stay normalised and the layer dominates in the middle */
    kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_PAINT, .radius = 6, .strength = 1, .layer = 3 }, 20, 20, NULL);
    kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_PAINT, .radius = 6, .strength = 0.3f, .layer = 1 }, 22, 20, NULL);
    for (int64_t gz = 0; gz < 64; gz += 3)
        for (int64_t gx = 0; gx < 64; gx += 3) {
            uint8_t w[8];
            KLY_REQUIRE(kly_terrain_get_splat(t, gx, gz, w));
            KLY_EXPECT_EQ_INT(w[0] + w[1] + w[2] + w[3], 255);
        }
    uint8_t w[8];
    int64_t gx, gz;
    kly_terrain_sample_of(t, 20, 20, &gx, &gz);
    KLY_REQUIRE(kly_terrain_get_splat(t, gx, gz, w));
    KLY_EXPECT(w[3] > 128);
    /* holes: cut, then fill */
    kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_HOLE, .radius = 2, .strength = 1 }, -10, 10, NULL);
    KLY_EXPECT(kly_terrain_hole_at(t, -10, 10));
    KLY_EXPECT(!kly_terrain_hole_at(t, -14, 10));
    kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_HOLE, .radius = 3, .strength = 1, .erase = true }, -10, 10, NULL);
    KLY_EXPECT(!kly_terrain_hole_at(t, -10, 10));
    /* erosion moves material downhill: a spike steeper than the talus slope flattens */
    int64_t sx, sz;
    kly_terrain_sample_of(t, -25, 15, &sx, &sz);
    for (int64_t dz = -1; dz <= 1; ++dz)
        for (int64_t dx = -1; dx <= 1; ++dx) kly_terrain_set_height(t, sx + dx, sz + dz, dx || dz ? 6.0 : 9.0);
    float peak0, peak1;
    KLY_REQUIRE(kly_terrain_height_at(t, -25, 15, &peak0));
    kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_ERODE, .falloff = KLY_FALLOFF_CONSTANT, .radius = 6, .strength = 1, .iterations = 20 }, -25, 15, NULL);
    KLY_REQUIRE(kly_terrain_height_at(t, -25, 15, &peak1));
    KLY_EXPECT(peak1 < peak0);
    KLY_EXPECT_EQ_INT(seam_mismatches(t), 0);
    kly_terrain_destroy(t);
    fix_free(&f);
}

KLY_TEST(terrain_brushes_are_deterministic) {
    Fix f;
    fix_init(&f, 65);
    uint64_t hashes[2];
    for (int run = 0; run < 2; ++run) {
        KlyTerrain *t = quad_terrain(&f, 65);
        every_tool(t);
        hashes[run] = kly_terrain_hash(t);
        kly_terrain_destroy(t);
    }
    KLY_EXPECT_EQ_U64(hashes[0], hashes[1]);
    /* tile creation order doesn't matter either */
    KlyTerrain *t = terrain_new(&f, NULL);
    for (int z = 0; z >= -1; --z)
        for (int x = 0; x >= -1; --x) kly_terrain_tile_create(t, kly_terrain_column(x, z), 4.0);
    every_tool(t);
    KLY_EXPECT_EQ_U64(kly_terrain_hash(t), hashes[0]);
    /* a different noise seed gives a different result */
    KlyTerrainBrush b = brush(KLY_TERRAIN_NOISE, 10, 1);
    uint64_t before = kly_terrain_hash(t);
    KlyTerrainUndo *u = NULL;
    kly_terrain_apply(t, &b, 0, 0, &u);
    uint64_t seed77 = kly_terrain_hash(t);
    kly_terrain_undo_apply(t, u, false);
    KLY_EXPECT_EQ_U64(kly_terrain_hash(t), before);
    b.seed = 78;
    kly_terrain_apply(t, &b, 0, 0, NULL);
    KLY_EXPECT(kly_terrain_hash(t) != seed77);
    kly_terrain_undo_free(u);
    kly_terrain_destroy(t);
    fix_free(&f);
}

KLY_TEST(terrain_editing_is_limited_to_editable_columns) {
    Fix f;
    fix_init(&f, 33);
    KlyTerrain *t = quad_terrain(&f, 33);
    /* the active zone (0,0) and its Full neighbours */
    KlyTerrainColumn cols[16];
    uint32_t n = kly_terrain_editable_columns(f.p, f.w, f.zones[1][1], cols, 16);
    KLY_EXPECT_EQ_INT(n, 9);
    /* downgrade the (1,0) neighbour to LOD: its column drops out */
    kly_project_edge_set(f.p, f.zones[1][1], f.zones[1][2], KLY_EDGE_LOD);
    n = kly_terrain_editable_columns(f.p, f.w, f.zones[1][1], cols, 16);
    KLY_EXPECT_EQ_INT(n, 8);
    /* only column (-1, -1) is editable */
    KlyTerrainColumn only = kly_terrain_column(-1, -1);
    kly_terrain_set_editable(t, &only, 1);
    uint64_t h0 = kly_terrain_hash(t);
    KlyTerrainDabResult r = kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_RAISE, .radius = 10, .strength = 1 }, 0, 0, NULL);
    KLY_EXPECT(r.changed > 0 && r.blocked > 0);
    KLY_EXPECT(kly_terrain_hash(t) != h0);
    /* the seam samples are shared with locked columns: unchanged */
    float h;
    KLY_REQUIRE(kly_terrain_get_height(t, 0, -1, &h));
    KLY_EXPECT_NEAR(h, 4.0, 0.005);
    KLY_REQUIRE(kly_terrain_get_height(t, -1, -1, &h));
    KLY_EXPECT(h > 4.1f);
    KLY_EXPECT_EQ_INT(seam_mismatches(t), 0);
    /* nothing editable under the brush: nothing changes */
    uint64_t h1 = kly_terrain_hash(t);
    r = kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_RAISE, .radius = 4, .strength = 1 }, 20, 20, NULL);
    KLY_EXPECT_EQ_INT(r.changed, 0);
    KLY_EXPECT(r.blocked > 0);
    KLY_EXPECT_EQ_U64(kly_terrain_hash(t), h1);
    /* an editable column without a tile gets one on first touch */
    KlyTerrainColumn two[2] = { kly_terrain_column(-1, -1), kly_terrain_column(-2, -1) };
    kly_terrain_set_editable(t, two, 2);
    KlyTerrainUndo *u = NULL;
    r = kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_RAISE, .radius = 6, .strength = 1 }, -64, -32, &u);
    KLY_EXPECT_EQ_INT(r.tiles_created, 1);
    KLY_EXPECT(kly_terrain_tile(t, kly_terrain_column(-2, -1)) != NULL);
    KLY_EXPECT_EQ_INT(seam_mismatches(t), 0);
    kly_terrain_undo_apply(t, u, false); /* undo removes the created tile */
    KLY_EXPECT(kly_terrain_tile(t, kly_terrain_column(-2, -1)) == NULL);
    KLY_EXPECT_EQ_U64(kly_terrain_hash(t), h1);
    kly_terrain_undo_apply(t, u, true);
    KLY_EXPECT(kly_terrain_tile(t, kly_terrain_column(-2, -1)) != NULL);
    KLY_EXPECT_EQ_INT(seam_mismatches(t), 0);
    kly_terrain_undo_free(u);
    kly_terrain_destroy(t);
    fix_free(&f);
}

KLY_TEST(terrain_undo_records_only_changed_samples) {
    Fix f;
    fix_init(&f, 129);
    KlyTerrain *t = quad_terrain(&f, 129);
    uint64_t h0 = kly_terrain_hash(t);
    KlyTerrainStroke *s = kly_terrain_stroke_begin(t);
    for (int i = 0; i < 10; ++i)
        kly_terrain_stroke_dab(s, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_RAISE, .radius = 4, .strength = 0.5f }, -5.0 + i, 0.5 * i);
    kly_terrain_stroke_dab(s, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_PAINT, .radius = 3, .strength = 1, .layer = 2 }, 0, 0);
    kly_terrain_stroke_dab(s, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_HOLE, .radius = 1, .strength = 1 }, 1, 1);
    KlyTerrainUndo *u = kly_terrain_stroke_end(s);
    KLY_REQUIRE(u != NULL);
    uint64_t h1 = kly_terrain_hash(t);
    KLY_EXPECT(h1 != h0);
    /* a few hundred samples (counted per tile), far less than the tiles */
    uint32_t samples = kly_terrain_undo_samples(u);
    KLY_EXPECT(samples > 100 && samples < 4000);
    KLY_EXPECT(kly_terrain_undo_bytes(u) < 64 * 1024);
    kly_terrain_undo_apply(t, u, false);
    KLY_EXPECT_EQ_U64(kly_terrain_hash(t), h0);
    kly_terrain_undo_apply(t, u, true);
    KLY_EXPECT_EQ_U64(kly_terrain_hash(t), h1);
    KLY_EXPECT_EQ_INT(seam_mismatches(t), 0);
    kly_terrain_undo_free(u);
    /* a stroke that changes nothing has no record */
    s = kly_terrain_stroke_begin(t);
    kly_terrain_stroke_dab(s, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_RAISE, .radius = 4, .strength = 0 }, 0, 0);
    KLY_EXPECT(kly_terrain_stroke_end(s) == NULL);
    kly_terrain_destroy(t);
    fix_free(&f);
}

KLY_TEST(terrain_brush_strokes_over_four_large_tiles_are_interactive) {
    Fix f;
    fix_init(&f, 257);
    KlyTerrain *t = quad_terrain(&f, 257);
    const KlyTerrainTool tools[] = { KLY_TERRAIN_RAISE, KLY_TERRAIN_SMOOTH, KLY_TERRAIN_NOISE, KLY_TERRAIN_PAINT, KLY_TERRAIN_ERODE };
    for (size_t k = 0; k < KLY_ARRAY_COUNT(tools); ++k) {
        uint64_t t0 = kly_time_ns(); // determinism: timing report only
        KlyTerrainStroke *s = kly_terrain_stroke_begin(t);
        uint32_t dabs = 0;
        /* a 16 m brush dragged across the corner of all four tiles */
        for (double x = -40; x <= 40; x += 4, ++dabs)
            kly_terrain_stroke_dab(s, &(KlyTerrainBrush){ .tool = tools[k], .radius = 16, .strength = 0.6f, .layer = 1, .seed = 5, .iterations = 4 }, x, x * 0.5);
        uint64_t t1 = kly_time_ns(); // determinism: timing report only
        KlyTerrainUndo *u = kly_terrain_stroke_end(s);
        uint64_t t2 = kly_time_ns(); // determinism: timing report only
        double per_dab = (double)(t1 - t0) / 1e6 / dabs, end = (double)(t2 - t1) / 1e6;
        fprintf(stderr, "    note: %-6s 16 m brush over 4 x 257^2 tiles: %.2f ms per dab, %.2f ms to close the stroke (%zu KB undo)\n",
                kly_terrain_tool_name(tools[k]), per_dab, end, kly_terrain_undo_bytes(u) / 1024);
        KLY_EXPECT(per_dab < 50.0); /* generous: debug builds under sanitizers */
        kly_terrain_undo_free(u);
    }
    KLY_EXPECT_EQ_INT(seam_mismatches(t), 0);
    kly_terrain_destroy(t);
    fix_free(&f);
}

/* ---- streaming ------------------------------------------------------------------------------- */

KLY_TEST(terrain_columns_stream_with_their_zones) {
    char root[512];
    tmp_root("terrain-stream", root, sizeof root);
    Fix f;
    fix_init(&f, 33);
    /* a second zone in column (0, 0), one cell up */
    KlyIVec3 up = kly_iv3(0, 1, 0);
    KlyZoneKey upper;
    KLY_REQUIRE(kly_world_zone_create(f.w, &up, 1, NULL, &upper));
    /* author two columns and save them */
    KlyTerrain *author = terrain_new(&f, root);
    kly_terrain_tile_create(author, kly_terrain_column(0, 0), 3.0);
    kly_terrain_tile_create(author, kly_terrain_column(1, 0), 3.0);
    kly_terrain_apply(author, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_RAISE, .radius = 10, .strength = 1 }, 64, 20, NULL);
    uint64_t authored = kly_terrain_hash(author);
    KLY_REQUIRE(kly_terrain_save(author));
    kly_terrain_destroy(author);

    KlyTerrain *t = terrain_new(&f, root);
    KlyZoneKey ground = f.zones[1][1], east = f.zones[1][2], west = f.zones[1][0];
    KlyTerrainZoneBlob b;
    KLY_REQUIRE(kly_terrain_read_zone(f.w, kly_terrain_settings(t), root, ground, &b));
    KLY_EXPECT_EQ_INT(b.count, 1);
    kly_terrain_zone_loaded(t, ground, &b);
    kly_terrain_zone_loaded(t, ground, &b); /* twice is once */
    KLY_EXPECT_EQ_INT(kly_terrain_tile_count(t), 1);
    KLY_EXPECT_EQ_INT(kly_terrain_column_refs(t, kly_terrain_column(0, 0)), 1);
    /* the upper zone shares the column: no second tile, one more reference */
    KlyTerrainZoneBlob bu;
    kly_terrain_read_zone(f.w, kly_terrain_settings(t), root, upper, &bu);
    kly_terrain_zone_loaded(t, upper, &bu);
    KLY_EXPECT_EQ_INT(kly_terrain_column_refs(t, kly_terrain_column(0, 0)), 2);
    KLY_EXPECT_EQ_INT(kly_terrain_tile_count(t), 1);
    kly_terrain_zone_unloaded(t, ground);
    KLY_EXPECT(kly_terrain_tile(t, kly_terrain_column(0, 0)) != NULL); /* still held by the upper zone */
    kly_terrain_zone_unloaded(t, upper);
    KLY_EXPECT(kly_terrain_tile(t, kly_terrain_column(0, 0)) == NULL);
    /* a zone whose column has no file loads nothing and costs nothing */
    KlyTerrainZoneBlob bw;
    kly_terrain_read_zone(f.w, kly_terrain_settings(t), root, west, &bw);
    KLY_EXPECT_EQ_INT(bw.count, 0);
    KLY_EXPECT_EQ_INT(kly_terrain_zone_blob_bytes(&bw), 0);
    kly_terrain_zone_loaded(t, west, &bw);
    KLY_EXPECT_EQ_INT(kly_terrain_tile_count(t), 0);
    /* both authored columns back (the blob is reusable): same data as authored */
    KlyTerrainZoneBlob be;
    kly_terrain_read_zone(f.w, kly_terrain_settings(t), root, east, &be);
    kly_terrain_zone_loaded(t, east, &be);
    kly_terrain_zone_loaded(t, ground, &b);
    KLY_EXPECT_EQ_U64(kly_terrain_hash(t), authored);
    KLY_EXPECT_EQ_INT(seam_mismatches(t), 0);
    kly_terrain_zone_blob_free(&b);
    kly_terrain_zone_blob_free(&bu);
    kly_terrain_zone_blob_free(&bw);
    kly_terrain_zone_blob_free(&be);
    kly_terrain_destroy(t);
    fix_free(&f);
}

/* ---- physics ---------------------------------------------------------------------------------- */

KLY_TEST(terrain_bodies_land_on_terrain_and_fall_through_holes) {
    Fix f;
    fix_init(&f, 33);
    KlyTerrain *t = terrain_new(&f, NULL);
    kly_terrain_tile_create(t, kly_terrain_column(0, 0), 0.0);
    kly_terrain_tile_create(t, kly_terrain_column(1, 0), 0.0);
    /* a hill at (20, 30) and a hole at (90, 30) in the second tile */
    for (int i = 0; i < 8; ++i)
        kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_RAISE, .falloff = KLY_FALLOFF_SMOOTH, .radius = 12, .strength = 1 }, 20, 30, NULL);
    kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_HOLE, .falloff = KLY_FALLOFF_CONSTANT, .radius = 5, .strength = 1 }, 90, 30, NULL);
    float hill;
    KLY_REQUIRE(kly_terrain_height_at(t, 20, 30, &hill));
    KLY_EXPECT(hill > 3.0f);
    KlyPhysics *phys = kly_physics_create(NULL);
    KlyPhysicsWorld *pw = kly_physics_world_create(phys, NULL);
    /* physics origin at cell (1, 0, 0): positions are relative to x = 64 */
    kly_terrain_attach_physics(t, pw, kly_iv3(1, 0, 0));
    KLY_EXPECT_EQ_INT(kly_terrain_body_count(t), 2);
    KlyShape *ball = kly_physics_shape_sphere(phys, 0.5f);
    KlyBodyDesc d = kly_physics_body_desc(ball, KLY_MOTION_DYNAMIC);
    d.position = kly_v3(20 - 64, hill + 5, 30);
    d.allow_sleeping = false;
    KlyBodyId on_hill = kly_physics_body_create(pw, &d);
    d.position = kly_v3(90 - 64, 5, 30);
    KlyBodyId over_hole = kly_physics_body_create(pw, &d);
    d.position = kly_v3(100 - 64, 5, 50);
    KlyBodyId flat = kly_physics_body_create(pw, &d);
    for (int i = 0; i < 180; ++i) kly_physics_world_step(pw);
    KlyVec3 a = kly_physics_body_position(pw, on_hill), b = kly_physics_body_position(pw, over_hole), c = kly_physics_body_position(pw, flat);
    float ha;
    KLY_REQUIRE(kly_terrain_height_at(t, a.x + 64, a.z, &ha));
    KLY_EXPECT(a.y > ha && a.y < ha + 1.0f); /* resting on the slope */
    KLY_EXPECT(b.y < -10.0f);                /* fell through */
    KLY_EXPECT_NEAR(c.y, 0.5, 0.05);         /* resting on flat ground */
    /* a raycast agrees with the CPU raycast */
    KlyRayHit rh;
    KLY_REQUIRE(kly_physics_raycast(pw, kly_v3(15 - 64, 50, 25), kly_v3(0, -100, 0), NULL, &rh));
    KlyTerrainHit th;
    KLY_REQUIRE(kly_terrain_raycast(t, kly_dv3(15, 50, 25), kly_v3(0, -1, 0), 100, &th));
    KLY_EXPECT_NEAR(rh.point.y, th.point.y, 0.05);
    KLY_EXPECT(!kly_terrain_raycast(t, kly_dv3(90, 50, 30), kly_v3(0, -1, 0), 100, &th));
    /* edits rebuild the changed body; removing a tile removes its body */
    kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_HOLE, .radius = 6, .strength = 1, .erase = true }, 90, 30, NULL);
    kly_terrain_sync_physics(t);
    KLY_EXPECT(kly_physics_raycast(pw, kly_v3(90 - 64, 50, 30), kly_v3(0, -100, 0), NULL, &rh));
    kly_terrain_tile_remove(t, kly_terrain_column(1, 0));
    KLY_EXPECT_EQ_INT(kly_terrain_body_count(t), 1);
    kly_terrain_detach_physics(t);
    KLY_EXPECT_EQ_INT(kly_terrain_body_count(t), 0);
    kly_physics_shape_release(ball);
    kly_physics_world_destroy(pw);
    kly_physics_destroy(phys);
    kly_terrain_destroy(t);
    fix_free(&f);
}

/* ---- meshes and LOD ------------------------------------------------------------------------------ */

/* Twice the signed area of a triangle on the chunk grid, positive when it
 * faces +Y (counter-clockwise seen from above). */
static int64_t tri_area2(uint32_t V, uint32_t a, uint32_t b, uint32_t c) {
    int64_t ax = a % V, az = a / V, bx = b % V, bz = b / V, cx = c % V, cz = c / V;
    return (bz - az) * (cx - ax) - (bx - ax) * (cz - az);
}

typedef KlyVec(uint64_t) SegVec;

/* Edge segments of the triangles lying on one chunk side (0 -X, 1 +X, 2 -Z, 3 +Z). */
static void side_segments(const KlyTerrainIndexVec *idx, uint32_t cq, int side, SegVec *out) {
    uint32_t V = cq + 1;
    for (uint32_t t = 0; t + 2 < idx->len; t += 3)
        for (int e = 0; e < 3; ++e) {
            uint32_t a = idx->data[t + e], b = idx->data[t + (e + 1) % 3];
            uint32_t ai = a % V, aj = a / V, bi = b % V, bj = b / V;
            bool on = side == 0 ? (ai == 0 && bi == 0) : side == 1 ? (ai == cq && bi == cq) : side == 2 ? (aj == 0 && bj == 0) : (aj == cq && bj == cq);
            if (!on) continue;
            uint32_t pa = side < 2 ? aj : ai, pb = side < 2 ? bj : bi;
            kly_vec_push(out, ((uint64_t)KLY_MIN(pa, pb) << 32) | KLY_MAX(pa, pb));
        }
}

static int u64_cmp(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

KLY_TEST(terrain_chunk_lods_cover_the_chunk_and_stitch_without_cracks) {
    uint32_t cq = 32;
    KLY_EXPECT_EQ_INT(kly_terrain_lod_count(cq), 6);
    KlyTerrainIndexVec idx = { 0 }, coarse = { 0 };
    for (uint32_t lod = 0; lod < 6; ++lod)
        for (uint32_t mask = 0; mask < 16; ++mask) {
            if (lod == 5 && mask) continue; /* nothing is coarser than the last level */
            kly_terrain_chunk_indices(cq, lod, mask, &idx);
            KLY_REQUIRE(idx.len % 3 == 0 && idx.len > 0);
            int64_t area = 0;
            uint32_t flipped = 0;
            for (uint32_t t = 0; t < idx.len; t += 3) {
                int64_t a = tri_area2(cq + 1, idx.data[t], idx.data[t + 1], idx.data[t + 2]);
                flipped += a <= 0;
                area += a;
            }
            KLY_EXPECT_EQ_INT(flipped, 0);                   /* all face up, none degenerate */
            KLY_EXPECT_EQ_INT(area, (int64_t)cq * cq * 2); /* the chunk covered exactly once */
            /* each stitched side uses exactly the coarser level's segments */
            for (int side = 0; side < 4; ++side) {
                if (!(mask & (1u << side))) continue;
                kly_terrain_chunk_indices(cq, lod + 1, 0, &coarse);
                SegVec a = { 0 }, b = { 0 };
                side_segments(&idx, cq, side, &a);
                side_segments(&coarse, cq, side, &b);
                qsort(a.data, a.len, 8, u64_cmp);
                qsort(b.data, b.len, 8, u64_cmp);
                KLY_EXPECT(a.len == b.len && a.len > 0 && memcmp(a.data, b.data, a.len * 8) == 0);
                kly_vec_free(&a);
                kly_vec_free(&b);
            }
        }
    kly_vec_free(&idx);
    kly_vec_free(&coarse);
}

KLY_TEST(terrain_lod_selection_keeps_neighbours_within_one_level) {
    Fix f;
    fix_init(&f, 257);
    KlyTerrain *t = terrain_new(&f, NULL);
    for (int z = -1; z <= 1; ++z)
        for (int x = -1; x <= 1; ++x) kly_terrain_tile_create(t, kly_terrain_column(x, z), 0.0);
    KlyTerrainLodVec lods = { 0 };
    kly_terrain_select_lods(t, kly_dv3(-60, 4, -60), &(KlyTerrainLodParams){ .lod0_distance = 8 }, &lods);
    KLY_REQUIRE(lods.len == 9);
    uint32_t C = lods.data[0].chunks, max_seen = 0, bad = 0, masked = 0;
    KLY_REQUIRE(C == 8);
    /* the global chunk grid over the 3 x 3 tiles */
    uint8_t grid[24][24], mask[24][24];
    kly_vec_foreach(KlyTerrainLodTile, lt, &lods)
        for (uint32_t cz = 0; cz < C; ++cz)
            for (uint32_t cx = 0; cx < C; ++cx) {
                grid[(lt->column.z + 1) * C + cz][(lt->column.x + 1) * C + cx] = lt->lod[cz * C + cx];
                mask[(lt->column.z + 1) * C + cz][(lt->column.x + 1) * C + cx] = lt->mask[cz * C + cx];
            }
    for (int z = 0; z < 24; ++z)
        for (int x = 0; x < 24; ++x) {
            max_seen = KLY_MAX(max_seen, grid[z][x]);
            static const int d[4][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
            for (int k = 0; k < 4; ++k) {
                int nx = x + d[k][0], nz = z + d[k][1];
                if (nx < 0 || nz < 0 || nx >= 24 || nz >= 24) continue;
                int diff = (int)grid[nz][nx] - (int)grid[z][x];
                if (diff > 1 || diff < -1) bad++;
                if (((mask[z][x] >> k) & 1) != (diff == 1)) bad++;
                masked += diff == 1;
            }
        }
    KLY_EXPECT_EQ_INT(bad, 0);
    KLY_EXPECT(max_seen >= 2); /* far chunks really are coarser */
    KLY_EXPECT(masked > 0);    /* and seams between levels are stitched */
    KLY_EXPECT_EQ_INT(grid[0][0], 0);
    kly_terrain_lods_free(&lods);
    kly_terrain_destroy(t);
    fix_free(&f);
}

KLY_TEST(terrain_chunk_vertices_match_across_tiles_and_edits_touch_only_nearby_chunks) {
    Fix f;
    fix_init(&f, 65);
    KlyTerrain *t = terrain_new(&f, NULL);
    KlyTerrainTile *a = kly_terrain_tile_create(t, kly_terrain_column(0, 0), 0.0);
    KlyTerrainTile *b = kly_terrain_tile_create(t, kly_terrain_column(1, 0), 0.0);
    kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_NOISE, .radius = 30, .strength = 1, .seed = 9, .noise_scale = 4 }, 64, 20, NULL);
    /* the last column of a's last chunk is the first of b's first chunk:
     * same height and the same normal (normals read across the seam) */
    uint32_t q = 32, V = q + 1;
    static KlyTerrainVertex va[33 * 33], vb[33 * 33];
    kly_terrain_chunk_vertices(t, a, 1, 0, va);
    kly_terrain_chunk_vertices(t, b, 0, 0, vb);
    uint32_t diff = 0;
    for (uint32_t j = 0; j < V; ++j) diff += va[j * V + q].y != vb[j * V].y || va[j * V + q].normal != vb[j * V].normal;
    KLY_EXPECT_EQ_INT(diff, 0);
    KLY_EXPECT(va[q].x == 64.0f && vb[0].x == 0.0f); /* tile-local, exact */
    /* a small dab bumps only the chunks around it */
    uint32_t chunks;
    const uint32_t *revs = kly_terrain_tile_chunk_revisions(a, &chunks);
    KLY_REQUIRE(chunks == 2);
    uint32_t before[4];
    memcpy(before, revs, sizeof before);
    kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_RAISE, .radius = 3, .strength = 1 }, 10, 10, NULL);
    KLY_EXPECT(revs[0] != before[0]);
    KLY_EXPECT(revs[1] == before[1] && revs[2] == before[2] && revs[3] == before[3]);
    kly_terrain_destroy(t);
    fix_free(&f);
}

KLY_TEST(terrain_hlod_meshes_drop_holes_and_split_by_layer) {
    KlyTerrainSettings s = kly_terrain_settings_default();
    s.resolution = 33;
    KlyTerrainTileData d;
    kly_terrain_tile_data_init(&d, &s, kly_terrain_column(0, 0), 1.0);
    /* left half rock (layer 2), one hole sample */
    for (uint32_t j = 0; j < 33; ++j)
        for (uint32_t i = 0; i < 16; ++i) {
            memset(&d.splat[(j * 33 + i) * 4], 0, 4);
            d.splat[(j * 33 + i) * 4 + 2] = 255;
        }
    uint32_t hole = 16 * 33 + 24;
    d.holes[hole >> 3] |= (uint8_t)(1u << (hole & 7));
    KlyTerrainMesh full, coarse;
    kly_terrain_mesh_from_data(&d, kly_v2(2, 2), 0, kly_v3(0, 0, 0), &full);
    kly_terrain_mesh_from_data(&d, kly_v2(2, 2), 2, kly_v3(0, 0, 0), &coarse);
    KLY_EXPECT_EQ_INT(full.indices.len / 3, 32 * 32 * 2 - 8);    /* the 4 quads around the hole sample */
    KLY_EXPECT_EQ_INT(coarse.indices.len / 3, 8 * 8 * 2 - 8);    /* a coarse vertex: its 4 quads */
    uint32_t grass = full.first_index[1] - full.first_index[0], rock = full.first_index[3] - full.first_index[2];
    KLY_EXPECT(grass > 0 && rock > 0);
    KLY_EXPECT_EQ_INT(full.first_index[2] - full.first_index[1], 0); /* no dirt */
    kly_terrain_mesh_free(&full);
    kly_terrain_mesh_free(&coarse);
    kly_terrain_tile_data_free(&d);
    for (int sh = 0; sh < KLY_FOLIAGE_SHAPE_COUNT; ++sh) {
        KlyTerrainMesh m;
        kly_foliage_shape_mesh((KlyFoliageShape)sh, &m);
        KLY_EXPECT(m.indices.len >= 12 && m.indices.len % 3 == 0);
        kly_terrain_mesh_free(&m);
    }
}

/* Layer styles, the new foliage shapes and their stem colour, wind
 * weight, distances and model, and the terrain's wind survive the world
 * file; defaults are not written. */
KLY_TEST(terrain_settings_round_trip_styles_foliage_art_and_wind) {
    Fix f;
    fix_init(&f, 65);
    KlyTerrainSettings s;
    KLY_REQUIRE(kly_terrain_settings_from_world(f.w, &s));
    KLY_EXPECT_EQ_INT(s.layers[0].style, KLY_TERRAIN_STYLE_GRASS); /* the defaults are styled */
    KLY_EXPECT_EQ_INT(s.layers[2].style, KLY_TERRAIN_STYLE_ROCK);
    KLY_EXPECT(s.wind.strength == 1.0f);
    s.layers[1].style = KLY_TERRAIN_STYLE_SAND;
    s.layers[3].style = KLY_TERRAIN_STYLE_PLAIN;
    s.wind = (KlyTerrainWind){ 2.5f, 135.0f };
    s.foliage_count = 3;
    s.foliage[0] = (KlyFoliageType){ .name = "daisy", .layer = 0, .density = 0.4f, .max_slope_deg = 30, .min_height = -10,
                                     .max_height = 50, .min_scale = 0.8f, .max_scale = 1.2f, .size = 0.5f,
                                     .shape = KLY_FOLIAGE_FLOWER, .color = { 0.9f, 0.9f, 0.95f, 1 },
                                     .stem_color = { 0.1f, 0.4f, 0.1f, 1 }, .wind = 1.5f };
    s.foliage[1] = (KlyFoliageType){ .name = "fir", .layer = 0, .density = 0.01f, .max_slope_deg = 30, .min_height = -10,
                                     .max_height = 50, .min_scale = 1, .max_scale = 1, .size = 9, .shape = KLY_FOLIAGE_PINE,
                                     .color = { 0.1f, 0.3f, 0.1f, 1 }, .lod_distance = { 30, 90 }, .max_distance = 450,
                                     .hlod = true };
    s.foliage[2] = (KlyFoliageType){ .name = "stump", .layer = 0, .density = 0.01f, .max_slope_deg = 30, .min_height = -10,
                                     .max_height = 50, .min_scale = 1, .max_scale = 1, .size = 1, .shape = KLY_FOLIAGE_ROCK,
                                     .color = { 0.5f, 0.4f, 0.3f, 1 }, .mesh = 0x1234567890abcdefull, .wind = -1 };
    kly_terrain_settings_to_world(f.w, &s);
    KlyStrBuf text = { 0 };
    kly_world_write_kworld(f.w, &text);
    const char *t = kly_sb_cstr(&text);
    KLY_EXPECT(strstr(t, "style=\"sand\"") != NULL && strstr(t, "style=\"plain\"") == NULL);
    KLY_EXPECT(strstr(t, "shape=\"flower\"") != NULL && strstr(t, "shape=\"pine\"") != NULL);
    KLY_EXPECT(strstr(t, "wind strength=2.5 direction=135") != NULL);
    KLY_EXPECT(strstr(t, "stem-color 0.1 0.4 0.1 1.0") != NULL);
    KlyProject *p2 = kly_project_create(&(KlyProjectDesc){ .name = "T2" });
    KlyWorld *w2 = kly_project_world_create(p2, &(KlyWorldDesc){ .key = "Outdoors" });
    KlyStrBuf err = { 0 };
    KLY_REQUIRE(kly_world_read_kworld(w2, kly_sb_str(&text), "Outdoors.kworld", &err));
    KlyTerrainSettings r;
    KLY_REQUIRE(kly_terrain_settings_from_world(w2, &r));
    KLY_EXPECT_EQ_INT(r.layers[0].style, KLY_TERRAIN_STYLE_GRASS);
    KLY_EXPECT_EQ_INT(r.layers[1].style, KLY_TERRAIN_STYLE_SAND);
    KLY_EXPECT_EQ_INT(r.layers[3].style, KLY_TERRAIN_STYLE_PLAIN);
    KLY_EXPECT(r.wind.strength == 2.5f && r.wind.direction_deg == 135.0f);
    KLY_EXPECT_EQ_INT(r.foliage_count, 3);
    KLY_EXPECT(r.foliage[0].shape == KLY_FOLIAGE_FLOWER && r.foliage[0].wind == 1.5f && r.foliage[0].stem_color.y == 0.4f);
    KLY_EXPECT(r.foliage[1].shape == KLY_FOLIAGE_PINE && r.foliage[1].lod_distance[0] == 30 && r.foliage[1].lod_distance[1] == 90 &&
               r.foliage[1].max_distance == 450 && r.foliage[1].stem_color.w == 0);
    KLY_EXPECT(r.foliage[2].mesh == 0x1234567890abcdefull && r.foliage[2].wind == -1);
    /* effective values: the type's own, else the shape's (scaled by size) */
    float d[3];
    KLY_EXPECT_EQ_INT(kly_foliage_type_distances(&r.foliage[1], d), 3);
    KLY_EXPECT(d[0] == 30 && d[1] == 90 && d[2] == 450);
    KLY_EXPECT_EQ_INT(kly_foliage_type_distances(&r.foliage[0], d), 2);
    KLY_EXPECT(d[0] > 0 && d[2] > d[0]);
    KLY_EXPECT(kly_foliage_type_wind(&r.foliage[0]) == 1.5f && kly_foliage_type_wind(&r.foliage[2]) == 0.0f);
    KLY_EXPECT(kly_foliage_type_wind(&r.foliage[1]) == 1.0f);
    KLY_EXPECT(kly_foliage_type_stem_color(&r.foliage[1]).w > 0); /* the pine's own bark */
    /* unknown styles and negative distances are rejected */
    KlyTerrainSettings bad = r;
    bad.layers[0].style = KLY_TERRAIN_STYLE_COUNT;
    KLY_EXPECT(!kly_terrain_settings_valid(&bad, NULL));
    bad = r;
    bad.foliage[1].lod_distance[0] = -1;
    KLY_EXPECT(!kly_terrain_settings_valid(&bad, NULL));
    kly_sb_free(&err);
    kly_sb_free(&text);
    kly_project_destroy(p2);
    fix_free(&f);
}

/* Every built-in shape (the tree species too) survives the settings text
 * by name with its scale range; trees have more variants than the small
 * plants, and an instance's variant is young exactly when its scale is in
 * the lowest fifth of the type's range. */
KLY_TEST(terrain_foliage_species_round_trip_and_pick_variants_by_age) {
    KlyTerrainSettings s = kly_terrain_settings_default();
    s.foliage_count = KLY_FOLIAGE_SHAPE_COUNT;
    for (uint32_t k = 0; k < KLY_FOLIAGE_SHAPE_COUNT; ++k) {
        s.foliage[k] = (KlyFoliageType){ .layer = 0, .density = 0.01f, .max_slope_deg = 30, .min_height = -10, .max_height = 50,
                                         .min_scale = 0.5f, .max_scale = 1.5f, .size = 6, .shape = k, .color = { 0.2f, 0.4f, 0.1f, 1 } };
        snprintf(s.foliage[k].name, sizeof s.foliage[k].name, "t%u", k);
    }
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    kly_terrain_settings_write(&s, &doc, NULL);
    KlyStrBuf text = { 0 };
    kly_kdl_write(&doc.root, &text);
    const char *t = kly_sb_cstr(&text);
    KLY_EXPECT(strstr(t, "shape=\"birch\"") && strstr(t, "shape=\"round-tree\"") && strstr(t, "shape=\"spruce\"") &&
               strstr(t, "shape=\"dead-tree\"") && strstr(t, "shape=\"reed\""));
    KlyTerrainSettings r;
    KLY_REQUIRE(kly_terrain_settings_read(&r, doc.root.first_child, NULL));
    KLY_EXPECT_EQ_INT(r.foliage_count, KLY_FOLIAGE_SHAPE_COUNT);
    for (uint32_t k = 0; k < KLY_FOLIAGE_SHAPE_COUNT; ++k) {
        KLY_EXPECT_EQ_INT(r.foliage[k].shape, k);
        KLY_EXPECT(r.foliage[k].min_scale == 0.5f && r.foliage[k].max_scale == 1.5f);
        bool tree = kly_foliage_shape_is_tree((KlyFoliageShape)k);
        KLY_EXPECT(tree == (k == KLY_FOLIAGE_TREE || k == KLY_FOLIAGE_PINE || (k >= KLY_FOLIAGE_BIRCH && k <= KLY_FOLIAGE_DEAD_TREE)));
        KLY_EXPECT_EQ_INT(kly_foliage_shape_variants((KlyFoliageShape)k), tree ? KLY_FOLIAGE_VARIANTS : 3u);
        /* the HLOD mesh of every variant is closed and solid */
        KlyTerrainMesh m;
        kly_foliage_shape_variant_mesh((KlyFoliageShape)k, kly_foliage_shape_variants((KlyFoliageShape)k) - 1, &m);
        KLY_EXPECT(m.indices.len >= 12 && m.indices.len % 3 == 0);
        kly_terrain_mesh_free(&m);
    }
    /* variants by age: young below a fifth of the range, every variant used */
    uint32_t seen = 0;
    for (int i = 0; i < 400; ++i) {
        KlyFoliageInstance in = { { (float)(i % 20) * 3.1f, 0.5f, (float)(i / 20) * 2.7f }, 0, 0.5f + (float)(i % 7) / 6.0f, 0 };
        uint32_t v = kly_foliage_instance_variant(&r.foliage[KLY_FOLIAGE_SPRUCE], &in);
        bool young = in.scale < 0.7f;
        KLY_EXPECT(v < KLY_FOLIAGE_VARIANTS && (v >= KLY_FOLIAGE_VARIANTS - KLY_FOLIAGE_YOUNG_VARIANTS) == young);
        KLY_EXPECT(v == kly_foliage_instance_variant(&r.foliage[KLY_FOLIAGE_SPRUCE], &in)); /* a function of the instance */
        seen |= 1u << v;
        KLY_EXPECT(kly_foliage_instance_variant(&r.foliage[KLY_FOLIAGE_GRASS], &in) < 3u);
        float rnd = kly_foliage_instance_random(&in);
        KLY_EXPECT(rnd >= 0.0f && rnd < 1.0f);
    }
    KLY_EXPECT_EQ_INT(seen, (1u << KLY_FOLIAGE_VARIANTS) - 1u);
    /* a type with a model has one */
    KlyFoliageType model = r.foliage[KLY_FOLIAGE_TREE];
    model.mesh = 5;
    KlyFoliageInstance one = { { 1, 2, 3 }, 0, 0.6f, 0 };
    KLY_EXPECT_EQ_INT(kly_foliage_instance_variant(&model, &one), 0);
    kly_sb_free(&text);
    kly_kdl_free(&doc);
}

/* Scattered trees are mostly mature: their scales lean to the top of the
 * range, a tail of young ones below a fifth of it. */
KLY_TEST(terrain_tree_scatter_skews_towards_mature) {
    Fix f;
    fix_init(&f, 65);
    KlyTerrainSettings s;
    KLY_REQUIRE(kly_terrain_settings_from_world(f.w, &s));
    s.foliage_count = 2;
    for (int i = 0; i < 2; ++i)
        s.foliage[i] = (KlyFoliageType){ .name = { 't', (char)('0' + i) }, .layer = 0, .density = 0.3f, .max_slope_deg = 90, .min_height = -64,
                                         .max_height = 192, .min_scale = 0.5f, .max_scale = 1.5f, .size = 1,
                                         .shape = i ? KLY_FOLIAGE_GRASS : KLY_FOLIAGE_SPRUCE, .color = { 0.2f, 0.4f, 0.1f, 1 } };
    kly_terrain_settings_to_world(f.w, &s);
    KlyTerrain *t = terrain_new(&f, NULL);
    kly_terrain_tile_create(t, kly_terrain_column(0, 0), 2.0);
    kly_terrain_scatter_zone(t, f.zones[1][1]);
    uint32_t n, count[2] = { 0, 0 }, young[2] = { 0, 0 };
    double mean[2] = { 0, 0 };
    const KlyFoliageInstance *inst = kly_terrain_foliage(t, f.zones[1][1], &n);
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t k = inst[i].type;
        count[k]++;
        mean[k] += inst[i].scale;
        young[k] += inst[i].scale < 0.7f;
    }
    KLY_REQUIRE(count[0] > 200 && count[1] > 200);
    mean[0] /= count[0], mean[1] /= count[1];
    KLY_EXPECT(mean[0] > 1.08 && mean[0] < 1.25); /* 1 - (1 - r)^2: two thirds up */
    KLY_EXPECT(mean[1] > 0.92 && mean[1] < 1.08); /* uniform */
    double share = (double)young[0] / count[0];
    KLY_EXPECT(share > 0.05 && share < 0.17);
    kly_terrain_destroy(t);
    fix_free(&f);
}

/* HLOD bakes place a type's model, not its shape. */
KLY_TEST(terrain_hlod_lists_model_foliage_instead_of_shapes) {
    Fix f;
    fix_init(&f, 65);
    KlyTerrainSettings s;
    KLY_REQUIRE(kly_terrain_settings_from_world(f.w, &s));
    s.foliage_count = 2;
    for (int i = 0; i < 2; ++i)
        s.foliage[i] = (KlyFoliageType){ .name = { 't', 'r', 'e', 'e', (char)('0' + i) }, .layer = 0, .density = 0.01f, .max_slope_deg = 30, .min_height = -64,
                                         .max_height = 192, .min_scale = 1, .max_scale = 1, .size = 2, .shape = KLY_FOLIAGE_TREE,
                                         .color = { 0.2f, 0.4f, 0.1f, 1 }, .hlod = true, .mesh = i ? 77u : 0u };
    kly_terrain_settings_to_world(f.w, &s);
    KlyFoliageInstance inst[2] = { { { 3, 0, 4 }, 0, 1, 0 }, { { 5, 1, 6 }, 1.0f, 1.5f, 1 } };
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *sec = kly_kdl_add(&doc, NULL, "section");
    kly_kdl_arg(&doc, sec, kly_kdl_str(&doc, "foliage"));
    kly_terrain_foliage_write(inst, 2, &s, &doc, sec);
    KlyStrBuf text = { 0 };
    kly_kdl_write(&doc.root, &text);
    KlyTerrainHlod h;
    KLY_REQUIRE(kly_terrain_hlod_zone(f.w, &s, NULL, f.zones[1][1], kly_sb_cstr(&text), text.len, NULL, &h));
    KLY_EXPECT(h.foliage_ranges[1] > h.foliage_ranges[0]);          /* the shape */
    KLY_EXPECT_EQ_INT(h.foliage_ranges[2] - h.foliage_ranges[1], 0); /* not the model's type */
    KLY_REQUIRE(h.models.len == 1);
    KLY_EXPECT(h.models.data[0].model == 77u);
    KLY_EXPECT(fabsf(h.models.data[0].transform.m[12] - 5) < 1e-4f && fabsf(h.models.data[0].transform.m[13] - 1) < 1e-4f);
    KLY_EXPECT(fabsf(kly_v3_len(kly_v3(h.models.data[0].transform.m[0], h.models.data[0].transform.m[1],
                                       h.models.data[0].transform.m[2])) - 3.0f) < 1e-4f); /* scale x size */
    KLY_EXPECT_EQ_INT(h.models.data[0].pick, kly_foliage_instance_pick(&inst[1]));
    /* the shape's cards keep their painterly textures: parts by surface,
     * covering its range, at least one textured and cut out */
    uint32_t covered = 0, textured = 0;
    kly_vec_foreach(KlyTerrainHlodPart, part, &h.foliage_parts) {
        KLY_EXPECT_EQ_INT(part->type, 0);
        covered += part->count;
        if (part->texture < 0) continue;
        textured++;
        uint8_t *img = NULL;
        uint32_t iw = 0, ih = 0;
        KLY_EXPECT(kly_terrain_hlod_part_image(part, &img, &iw, &ih) && iw > 0 && ih > 0);
        uint32_t clear = 0;
        for (uint32_t i = 0; img && i < iw * ih; ++i) clear += img[i * 4 + 3] < 128;
        if (part->cutout) KLY_EXPECT(clear > 0); /* the leaves' gaps */
        kly_free(img);
    }
    KLY_EXPECT_EQ_INT(covered, h.foliage_ranges[1] - h.foliage_ranges[0]);
    KLY_EXPECT(textured > 0);
    kly_terrain_hlod_free(&h);
    kly_sb_free(&text);
    kly_kdl_free(&doc);
    fix_free(&f);
}

/* ---- foliage ------------------------------------------------------------------------------------- */

static void add_foliage_rules(Fix *f) {
    KlyTerrainSettings s;
    kly_terrain_settings_from_world(f->w, &s);
    s.foliage_count = 2;
    s.foliage[0] = (KlyFoliageType){ .name = "tuft", .layer = 0, .density = 0.2f, .max_slope_deg = 35, .min_height = -64,
                                     .max_height = 192, .min_scale = 0.8f, .max_scale = 1.2f, .size = 0.6f,
                                     .shape = KLY_FOLIAGE_GRASS, .color = { 0.3f, 0.6f, 0.2f, 1 } };
    s.foliage[1] = (KlyFoliageType){ .name = "pine", .layer = 2, .density = 0.01f, .max_slope_deg = 40, .min_height = -64,
                                     .max_height = 192, .min_scale = 0.9f, .max_scale = 1.4f, .size = 8.0f,
                                     .shape = KLY_FOLIAGE_TREE, .color = { 0.1f, 0.3f, 0.15f, 1 }, .hlod = true };
    kly_terrain_settings_to_world(f->w, &s);
}

/* Instances as a hash of their fields (not their padding). */
static uint64_t foliage_hash(const KlyFoliageInstance *inst, uint32_t n) {
    uint64_t h = 0;
    for (uint32_t i = 0; i < n; ++i) {
        float v[5] = { inst[i].pos.x, inst[i].pos.y, inst[i].pos.z, inst[i].yaw, inst[i].scale };
        h = kly_hash_bytes(v, sizeof v, h);
        h = kly_hash_combine(h, ((uint64_t)inst[i].type << 1) | inst[i].pinned);
    }
    return h;
}

KLY_TEST(terrain_foliage_scatter_is_deterministic_and_follows_the_rules) {
    Fix f;
    fix_init(&f, 65);
    add_foliage_rules(&f);
    uint64_t hashes[2];
    uint32_t counts[2];
    for (int run = 0; run < 2; ++run) {
        KlyTerrain *t = terrain_new(&f, NULL);
        kly_terrain_tile_create(t, kly_terrain_column(0, 0), 2.0);
        /* rock (layer 2) on the east half, a hole in the grass */
        for (double x = 36; x <= 68; x += 4)
            for (double z = -4; z <= 68; z += 4)
                kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_PAINT, .falloff = KLY_FALLOFF_CONSTANT, .radius = 5, .strength = 1, .layer = 2 }, x, z, NULL);
        kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_HOLE, .falloff = KLY_FALLOFF_CONSTANT, .radius = 6, .strength = 1 }, 15, 15, NULL);
        counts[run] = kly_terrain_scatter_zone(t, f.zones[1][1]);
        uint32_t n;
        const KlyFoliageInstance *inst = kly_terrain_foliage(t, f.zones[1][1], &n);
        KLY_REQUIRE(n == counts[run] && n > 100);
        hashes[run] = foliage_hash(inst, n);
        uint32_t tufts_on_rock = 0, pines_on_grass = 0, in_hole = 0, off_ground = 0;
        for (uint32_t i = 0; i < n; ++i) {
            /* zone-local == world here (the zone's origin is 0) */
            if (inst[i].type == 0 && inst[i].pos.x > 40) tufts_on_rock++;
            if (inst[i].type == 1 && inst[i].pos.x < 30) pines_on_grass++;
            if (kly_terrain_hole_at(t, inst[i].pos.x, inst[i].pos.z)) in_hole++;
            float h = 0;
            kly_terrain_height_at(t, inst[i].pos.x, inst[i].pos.z, &h);
            off_ground += fabsf(inst[i].pos.y - h) > 0.02f;
        }
        KLY_EXPECT_EQ_INT(tufts_on_rock, 0);
        KLY_EXPECT_EQ_INT(pines_on_grass, 0);
        KLY_EXPECT_EQ_INT(in_hole, 0);
        KLY_EXPECT_EQ_INT(off_ground, 0);
        kly_terrain_destroy(t);
    }
    KLY_EXPECT_EQ_U64(hashes[0], hashes[1]);
    KLY_EXPECT_EQ_INT(counts[0], counts[1]);
    fix_free(&f);
}

/* Ground below the lowest zone of its column (a hollow under a zone at
 * y = 0: cell y = -1 has no zone) is still scattered, into that zone. */
KLY_TEST(terrain_foliage_scatters_into_hollows_below_the_zone) {
    Fix f;
    fix_init(&f, 65);
    add_foliage_rules(&f);
    KlyTerrain *t = terrain_new(&f, NULL);
    kly_terrain_tile_create(t, kly_terrain_column(0, 0), 2.0);
    for (int i = 0; i < 4; ++i)
        kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_FLATTEN, .falloff = KLY_FALLOFF_SMOOTH, .radius = 14,
                                                 .strength = 1, .hardness = 0.6f, .target_height = -3.0f },
                          32, 32, NULL);
    float h = 0;
    KLY_REQUIRE(kly_terrain_height_at(t, 32, 32, &h) && h < -2.5f);
    kly_terrain_scatter_zone(t, f.zones[1][1]);
    uint32_t n, below = 0;
    const KlyFoliageInstance *inst = kly_terrain_foliage(t, f.zones[1][1], &n);
    for (uint32_t i = 0; i < n; ++i) below += inst[i].pos.y < -1.0f;
    KLY_EXPECT(below > 20);
    kly_terrain_destroy(t);
    fix_free(&f);
}

static KlyTerrain *g_section_terrain;
static KlyTerrain *section_lookup(void *user, KlyWorld *w) {
    KLY_UNUSED(user), KLY_UNUSED(w);
    return g_section_terrain;
}

KLY_TEST(terrain_foliage_round_trips_through_zone_files) {
    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    KlyProject *p = kly_project_create(&(KlyProjectDesc){ .name = "F", .ecs = ecs });
    Fix f = { .p = p };
    f.w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Outdoors", .cell_size = { 64, 32, 64 }, .seed = 8 });
    KlyIVec3 c = kly_iv3(0, 0, 0);
    KlyZoneKey zone;
    KLY_REQUIRE(kly_world_zone_create(f.w, &c, 1, NULL, &zone));
    KlyTerrainSettings s = kly_terrain_settings_default();
    s.resolution = 33;
    kly_terrain_settings_to_world(f.w, &s);
    add_foliage_rules(&f);
    kly_terrain_settings_from_world(f.w, &s);
    KlyTerrain *t = kly_terrain_create(&(KlyTerrainDesc){ .world = f.w });
    g_section_terrain = t;
    static const KlyTerrainSectionHook hook = { section_lookup, NULL };
    KLY_REQUIRE(kly_terrain_register_foliage_section(p, &hook));
    kly_terrain_tile_create(t, kly_terrain_column(0, 0), 1.0);
    uint32_t n = kly_terrain_scatter_zone(t, zone);
    KLY_REQUIRE(n > 10);
    KlyStrBuf a = { 0 }, b = { 0 };
    KLY_REQUIRE(kly_zone_write(f.w, zone, &a));
    KLY_EXPECT(strstr(kly_sb_cstr(&a), "section \"foliage\"") != NULL);
    KLY_EXPECT(strstr(kly_sb_cstr(&a), "type \"tuft\"") != NULL);
    uint32_t n0;
    const KlyFoliageInstance *i0 = kly_terrain_foliage(t, zone, &n0);
    uint64_t h0 = kly_hash_bytes(i0, sizeof *i0 * n0, 0);
    /* read back: identical instances (stored quantised), identical text */
    kly_terrain_set_foliage(t, zone, NULL, 0);
    KlyStrBuf err = { 0 };
    KLY_REQUIRE(kly_zone_read(f.w, zone, kly_sb_str(&a), "zone", &err));
    uint32_t n1;
    const KlyFoliageInstance *i1 = kly_terrain_foliage(t, zone, &n1);
    KLY_EXPECT_EQ_INT(n1, n0);
    KLY_EXPECT_EQ_U64(kly_hash_bytes(i1, sizeof *i1 * n1, 0), h0);
    KLY_REQUIRE(kly_zone_write(f.w, zone, &b));
    KLY_EXPECT(a.len == b.len && memcmp(a.data, b.data, a.len) == 0);
    /* the same section from any thread, straight from the text */
    KlyFoliageVec v = { 0 };
    KLY_REQUIRE(kly_terrain_foliage_from_zone_text(a.data, a.len, &s, &v));
    KLY_EXPECT_EQ_INT(v.len, n0);
    kly_vec_free(&v);
    kly_sb_free(&a);
    kly_sb_free(&b);
    kly_sb_free(&err);
    kly_zone_despawn(f.w, zone);
    kly_terrain_destroy(t);
    kly_project_destroy(p);
    kly_ecs_destroy(ecs);
}

KLY_TEST(terrain_hlod_contribution_of_a_zone) {
    char root[512];
    tmp_root("terrain-hlod", root, sizeof root);
    Fix f;
    fix_init(&f, 65);
    add_foliage_rules(&f);
    KlyTerrain *t = terrain_new(&f, root);
    kly_terrain_tile_create(t, kly_terrain_column(0, 0), 2.0);
    kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_PAINT, .falloff = KLY_FALLOFF_CONSTANT, .radius = 30, .strength = 1, .layer = 2 }, 32, 32, NULL);
    KLY_REQUIRE(kly_terrain_save(t));
    kly_terrain_scatter_zone(t, f.zones[1][1]);
    /* the zone file text with its foliage section */
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *sec = kly_kdl_add(&doc, NULL, "section");
    kly_kdl_arg(&doc, sec, kly_kdl_str(&doc, "foliage"));
    uint32_t n;
    const KlyFoliageInstance *inst = kly_terrain_foliage(t, f.zones[1][1], &n);
    kly_terrain_foliage_write(inst, n, kly_terrain_settings(t), &doc, sec);
    KlyStrBuf text = { 0 };
    kly_kdl_write(&doc.root, &text);
    kly_kdl_free(&doc);
    KlyTerrainHlod h;
    KLY_REQUIRE(kly_terrain_hlod_zone(f.w, kly_terrain_settings(t), root, f.zones[1][1], text.data, text.len, NULL, &h));
    KLY_EXPECT_EQ_INT(h.material_count, 6);
    KLY_EXPECT_EQ_INT(h.terrain.indices.len / 3, 16 * 16 * 2); /* simplified to 16 quads a side */
    KLY_EXPECT(h.terrain.first_index[3] - h.terrain.first_index[2] > 0); /* a rock submesh */
    /* only the pine (hlod = true) goes into the bake */
    KLY_EXPECT_EQ_INT(h.foliage_ranges[1] - h.foliage_ranges[0], 0);
    KLY_EXPECT(h.foliage_ranges[2] - h.foliage_ranges[1] > 0);
    kly_terrain_hlod_free(&h);
    /* a zone in another column without a file has nothing to add */
    KLY_EXPECT(!kly_terrain_hlod_zone(f.w, kly_terrain_settings(t), root, f.zones[0][0], NULL, 0, NULL, &h));
    kly_terrain_hlod_free(&h);
    kly_sb_free(&text);
    kly_terrain_destroy(t);
    fix_free(&f);
}

/* A zone may hold any number of columns: scattering and its HLOD
 * contribution cover all of them (9 x 9 = 81 here). */
KLY_TEST(terrain_large_zones_scatter_and_bake_every_column) {
    char root[512];
    tmp_root("terrain-large-zone", root, sizeof root);
    KlyProject *p = kly_project_create(&(KlyProjectDesc){ .name = "L" });
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Outdoors", .cell_size = { 64, 32, 64 }, .seed = 3 });
    KlyIVec3 cells[81];
    for (int z = 0; z < 9; ++z)
        for (int x = 0; x < 9; ++x) cells[z * 9 + x] = kly_iv3(x, 0, z);
    KlyZoneKey zone;
    KLY_REQUIRE(kly_world_zone_create(w, cells, 81, NULL, &zone));
    KlyTerrainSettings s = kly_terrain_settings_default();
    s.resolution = 17;
    s.height_min = -64;
    s.height_max = 192;
    s.foliage_count = 1;
    s.foliage[0] = (KlyFoliageType){ .name = "pine", .layer = 0, .density = 0.005f, .max_slope_deg = 40, .min_height = -64,
                                     .max_height = 192, .min_scale = 1, .max_scale = 1, .size = 8.0f,
                                     .shape = KLY_FOLIAGE_TREE, .color = { 0.1f, 0.3f, 0.15f, 1 }, .hlod = true };
    kly_terrain_settings_to_world(w, &s);
    KlyTerrain *t = kly_terrain_create(&(KlyTerrainDesc){ .world = w, .root = root });
    for (int i = 0; i < 81; ++i) kly_terrain_tile_create(t, kly_terrain_column(cells[i].x, cells[i].z), 2.0);
    KLY_REQUIRE(kly_terrain_save(t));
    KlyTerrainColumn cols[81];
    KLY_REQUIRE(kly_terrain_zone_columns(w, zone, cols, 81) == 81);
    KLY_REQUIRE(kly_terrain_scatter_zone(t, zone) > 0);
    uint32_t n;
    const KlyFoliageInstance *inst = kly_terrain_foliage(t, zone, &n);
    bool seen[81] = { false };
    for (uint32_t i = 0; i < n; ++i) {
        int cx = (int)floorf(inst[i].pos.x / 64.0f), cz = (int)floorf(inst[i].pos.z / 64.0f);
        if (cx >= 0 && cx < 9 && cz >= 0 && cz < 9) seen[cz * 9 + cx] = true;
    }
    uint32_t missing = 0;
    for (int i = 0; i < 81; ++i) missing += !seen[i];
    KLY_EXPECT_EQ_INT(missing, 0);
    KlyTerrainHlod h;
    KLY_REQUIRE(kly_terrain_hlod_zone(w, kly_terrain_settings(t), root, zone, NULL, 0, NULL, &h));
    KLY_EXPECT_EQ_INT(h.terrain.indices.len / 3, 81 * 16 * 16 * 2);
    kly_terrain_hlod_free(&h);
    kly_terrain_destroy(t);
    kly_project_destroy(p);
}

/* ---- static vertex offsets of layer materials ------------------------------------------------ */

/* Layer 0: a ridge pattern in world x (and a sideways part physics drops);
 * layer 2: a constant lift. Plain IEEE arithmetic, like the shader graph's
 * programs. */
static bool test_offsets(void *user, uint32_t layer, const KlyTerrainOffsetPoint *pts, uint32_t count, KlyVec3 *out) {
    uint32_t *calls = user;
    if (calls) (*calls)++;
    for (uint32_t i = 0; i < count; ++i) {
        float x = pts[i].world.x, f = x * 0.125f - floorf(x * 0.125f);
        if (layer == 0) out[i] = kly_v3(5.0f, 0.5f + 1.5f * f * (1.0f - f) * pts[i].normal.y, 0);
        else out[i] = kly_v3(0, 2.0f, 0);
    }
    return true;
}

static KlyTerrainOffsets *test_offsets_new(uint32_t *calls) {
    return kly_terrain_offsets_create(&(KlyTerrainOffsetsDesc){ .eval = test_offsets, .user = calls, .layers = 0x5, .key = 42 });
}

typedef struct HlodJob {
    Fix *f;
    const char *root;
    KlyTerrainOffsets *o;
    uint64_t hash;
} HlodJob;

static void hlod_job(void *arg) {
    HlodJob *j = arg;
    KlyTerrainSettings s;
    kly_terrain_settings_from_world(j->f->w, &s);
    KlyTerrainHlod h;
    j->hash = 0;
    if (kly_terrain_hlod_zone(j->f->w, &s, j->root, j->f->zones[1][1], NULL, 0, j->o, &h))
        j->hash = kly_hash_bytes(h.terrain.positions.data, sizeof(KlyVec3) * h.terrain.positions.len, 0);
    kly_terrain_hlod_free(&h);
}

KLY_TEST(terrain_static_offsets_move_physics_foliage_and_hlods) {
    char root[512];
    tmp_root("terrain-offsets", root, sizeof root);
    Fix f;
    fix_init(&f, 33);
    add_foliage_rules(&f);
    KlyTerrain *t = terrain_new(&f, root);
    kly_terrain_tile_create(t, kly_terrain_column(0, 0), 2.0);
    kly_terrain_tile_create(t, kly_terrain_column(1, 0), 2.0);
    for (int i = 0; i < 6; ++i)
        kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_RAISE, .radius = 14, .strength = 1 }, 40, 30, NULL);
    /* rock (layer 2) on the second tile's east half */
    for (double x = 96; x <= 130; x += 4)
        for (double z = -4; z <= 68; z += 4)
            kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_PAINT, .falloff = KLY_FALLOFF_CONSTANT, .radius = 5, .strength = 1, .layer = 2 }, x, z, NULL);
    KLY_REQUIRE(kly_terrain_save(t));
    uint32_t calls = 0;
    KlyTerrainOffsets *o = test_offsets_new(&calls);
    kly_terrain_set_offsets(t, o);
    KlyPhysics *phys = kly_physics_create(NULL);
    KlyPhysicsWorld *pw = kly_physics_world_create(phys, NULL);
    kly_terrain_attach_physics(t, pw, kly_iv3(0, 0, 0));
    KLY_EXPECT_EQ_INT(kly_terrain_body_count(t), 2);
    /* physics rays hit the offset surface (grass: the ridges; rock: + 2 m),
     * not the sculpted heights */
    uint32_t off_surface = 0, lifted = 0, n = 0;
    for (double x = 1.3; x < 127; x += 5.1)
        for (double z = 1.7; z < 63; z += 6.3) {
            float raw, surf;
            KLY_REQUIRE(kly_terrain_sculpted_height_at(t, x, z, &raw) && kly_terrain_surface_height_at(t, x, z, &surf));
            KlyRayHit rh;
            KLY_REQUIRE(kly_physics_raycast(pw, kly_v3((float)x, 100, (float)z), kly_v3(0, -200, 0), NULL, &rh));
            off_surface += fabsf(rh.point.y - surf) > 1e-2f; /* Jolt stores 8-bit samples per block */
            lifted += surf - raw > 0.45f;
            n++;
        }
    KLY_EXPECT_EQ_INT(off_surface, 0);
    KLY_EXPECT_EQ_INT(lifted, n); /* every layer's offset is at least 0.5 m up */
    float rock_raw, rock;
    KLY_REQUIRE(kly_terrain_sculpted_height_at(t, 120, 30, &rock_raw) && kly_terrain_surface_height_at(t, 120, 30, &rock));
    KLY_EXPECT_NEAR(rock - rock_raw, 2.0, 1e-4);
    /* shared seam samples have the same offset in both tiles: no step */
    KlyTerrainHit th;
    float left, right;
    KLY_REQUIRE(kly_terrain_surface_height_at(t, 63.999, 20, &left) && kly_terrain_surface_height_at(t, 64.0, 20, &right));
    KLY_EXPECT_NEAR(left, right, 1e-3);
    /* the drawn surface is the collided one: every chunk vertex the
     * renderer uploads sits exactly on it, and terrain rays hit it */
    {
        const KlyTerrainTile *tile = kly_terrain_tile(t, kly_terrain_column(1, 0));
        uint32_t cq = kly_terrain_chunk_quads(33), chunks = 32 / cq, per = (cq + 1) * (cq + 1), drawn_off = 0, nv = 0;
        KlyTerrainVertex *cv = KLY_NEW_ARRAY(KlyTerrainVertex, per);
        for (uint32_t c = 0; c < chunks * chunks; ++c) {
            kly_terrain_chunk_vertices(t, tile, c % chunks, c / chunks, cv);
            for (uint32_t k = 0; k < per; ++k) {
                float s;
                if (cv[k].x >= 64.0f || cv[k].z >= 64.0f) continue; /* the far edges' quads are the neighbours' */
                KLY_REQUIRE(kly_terrain_surface_height_at(t, 64.0 + cv[k].x, cv[k].z, &s));
                drawn_off += cv[k].y != s; /* bit for bit */
                nv++;
            }
        }
        KLY_EXPECT(nv >= 32 * 32);
        KLY_EXPECT_EQ_INT(drawn_off, 0);
        kly_free(cv);
        float h40;
        KLY_REQUIRE(kly_terrain_raycast(t, kly_dv3(40, 100, 30), kly_v3(0, -1, 0), 200, &th));
        KLY_REQUIRE(kly_terrain_height_at(t, 40, 30, &h40));
        KLY_EXPECT_NEAR(th.point.y, h40, 1e-3);
        float r40;
        KLY_REQUIRE(kly_terrain_sculpted_height_at(t, 40, 30, &r40));
        KLY_EXPECT(h40 - r40 > 0.45f); /* the offset surface, not the sculpted one */
    }
    /* a tile's offsets don't depend on its neighbours being resident */
    float *with = KLY_NEW_ARRAY(float, 33 * 33), *alone = KLY_NEW_ARRAY(float, 33 * 33);
    const KlyTerrainTileData *d0 = kly_terrain_tile_data(kly_terrain_tile(t, kly_terrain_column(0, 0)));
    KLY_REQUIRE(kly_terrain_offset_heights(o, d0, kly_terrain_spacing(t), kly_terrain_column_origin(t, d0->column), with));
    KlyTerrain *t2 = terrain_new(&f, root);
    KLY_REQUIRE(kly_terrain_load_columns(t2, &(KlyTerrainColumn){ 0, 0 }, 1) == 1);
    const KlyTerrainTileData *d1 = kly_terrain_tile_data(kly_terrain_tile(t2, kly_terrain_column(0, 0)));
    KLY_REQUIRE(kly_terrain_offset_heights(o, d1, kly_terrain_spacing(t2), kly_terrain_column_origin(t2, d1->column), alone));
    KLY_EXPECT(memcmp(with, alone, sizeof(float) * 33 * 33) == 0);
    kly_terrain_destroy(t2);
    /* foliage stands on the offset surface */
    uint32_t count = kly_terrain_scatter_zone(t, f.zones[1][1]);
    const KlyFoliageInstance *inst = kly_terrain_foliage(t, f.zones[1][1], &n);
    KLY_REQUIRE(count > 20 && n == count);
    uint32_t floating = 0;
    for (uint32_t i = 0; i < n; ++i) {
        KlyRayHit rh;
        KLY_REQUIRE(kly_physics_raycast(pw, kly_v3(inst[i].pos.x, 100, inst[i].pos.z), kly_v3(0, -200, 0), NULL, &rh));
        float surf;
        KLY_REQUIRE(kly_terrain_surface_height_at(t, inst[i].pos.x, inst[i].pos.z, &surf));
        bool off = fabsf(inst[i].pos.y - surf) > 0.01f ||      /* stored to the centimetre */
                   fabsf(inst[i].pos.y - rh.point.y) > 0.02f;  /* and on the collision surface */
        if (off) fprintf(stderr, "    foliage at %.3f %.3f: y %.4f, surface %.4f, ray %.4f\n", (double)inst[i].pos.x,
                         (double)inst[i].pos.z, (double)inst[i].pos.y, (double)surf, (double)rh.point.y);
        floating += off;
    }
    KLY_EXPECT_EQ_INT(floating, 0);
    /* HLOD vertices are the offset surface, the same on any worker count */
    KlyTerrainHlod h;
    KLY_REQUIRE(kly_terrain_hlod_zone(f.w, kly_terrain_settings(t), root, f.zones[1][1], NULL, 0, o, &h));
    uint32_t hlod_off = 0;
    kly_vec_foreach(KlyVec3, p, &h.terrain.positions) {
        float surf; /* the far edges' quads are the neighbours' (not resident) */
        KLY_REQUIRE(kly_terrain_surface_height_at(t, fminf(p->x, 63.9999f), fminf(p->z, 63.9999f), &surf));
        hlod_off += fabsf(p->y - surf) > 2e-3f;
    }
    KLY_EXPECT(h.terrain.positions.len > 100);
    KLY_EXPECT_EQ_INT(hlod_off, 0);
    uint64_t one = kly_hash_bytes(h.terrain.positions.data, sizeof(KlyVec3) * h.terrain.positions.len, 0);
    kly_terrain_hlod_free(&h);
    HlodJob jobs[8];
    KlyJobSystem *js = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = 4, .name = "hlod" });
    KlyJobCounter counter = { 0 };
    for (int i = 0; i < 8; ++i) {
        jobs[i] = (HlodJob){ &f, root, kly_terrain_offsets_retain(o), 0 };
        kly_job_submit(js, hlod_job, &jobs[i], KLY_JOB_NORMAL, &counter);
    }
    kly_job_wait(js, &counter);
    kly_jobs_destroy(js);
    for (int i = 0; i < 8; ++i) {
        KLY_EXPECT_EQ_U64(jobs[i].hash, one);
        kly_terrain_offsets_release(jobs[i].o);
    }
    /* without offsets: the sculpted heights again, bodies rebuilt */
    kly_terrain_set_offsets(t, NULL);
    float raw, surf;
    KLY_REQUIRE(kly_terrain_sculpted_height_at(t, 40, 30, &raw) && kly_terrain_surface_height_at(t, 40, 30, &surf));
    KLY_EXPECT_NEAR(raw, surf, 0);
    /* stored foliage followed the surface down (it keeps standing on it) */
    inst = kly_terrain_foliage(t, f.zones[1][1], &n);
    floating = 0;
    for (uint32_t i = 0; i < n; ++i) {
        float s;
        KLY_REQUIRE(kly_terrain_surface_height_at(t, inst[i].pos.x, inst[i].pos.z, &s));
        floating += fabsf(inst[i].pos.y - s) > 0.011f;
    }
    KLY_EXPECT_EQ_INT(floating, 0);
    KlyRayHit rh;
    KLY_REQUIRE(kly_physics_raycast(pw, kly_v3(40, 100, 30), kly_v3(0, -200, 0), NULL, &rh));
    KLY_EXPECT_NEAR(rh.point.y, raw, 1e-2);
    kly_terrain_offsets_release(o);
    kly_terrain_destroy(t);
    kly_physics_world_destroy(pw);
    kly_physics_destroy(phys);
    kly_free(with);
    kly_free(alone);
    fix_free(&f);
}

/* ---- editing settings, pinned foliage, scatter on workers ----------------- */

/* Rough ground with rock on the east half over the nine zones' columns. */
static KlyTerrain *meadow_terrain(Fix *f) {
    KlyTerrain *t = terrain_new(f, NULL);
    for (int z = -1; z <= 1; ++z)
        for (int x = -1; x <= 1; ++x) kly_terrain_tile_create(t, kly_terrain_column(x, z), 2.0);
    KlyTerrainBrush n = brush(KLY_TERRAIN_NOISE, 90, 1);
    n.noise_scale = 6;
    kly_terrain_apply(t, &n, 0, 0, NULL);
    for (double x = 20; x <= 120; x += 6)
        for (double z = -60; z <= 120; z += 6)
            kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_PAINT, .falloff = KLY_FALLOFF_CONSTANT, .radius = 7,
                                                     .strength = 1, .layer = 2 }, x, z, NULL);
    return t;
}

KLY_TEST(terrain_scatter_is_the_same_on_any_worker_count) {
    Fix f;
    fix_init(&f, 65);
    add_foliage_rules(&f);
    KlyZoneKey zones[9];
    for (int i = 0; i < 9; ++i) zones[i] = f.zones[i / 3][i % 3];
    uint64_t want[9] = { 0 };
    uint32_t want_total = 0;
    const uint32_t workers[] = { 0, 1, 4 };
    for (size_t run = 0; run < KLY_ARRAY_COUNT(workers); ++run) {
        KlyTerrain *t = meadow_terrain(&f);
        KlyJobSystem *js = workers[run] ? kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = workers[run], .name = "scatter-test" }) : NULL;
        uint32_t total = kly_terrain_scatter_zones(t, zones, 9, js);
        if (js) kly_jobs_destroy(js);
        KLY_EXPECT(total > 1000);
        for (int i = 0; i < 9; ++i) {
            uint32_t n;
            const KlyFoliageInstance *inst = kly_terrain_foliage(t, zones[i], &n);
            uint64_t h = foliage_hash(inst, n);
            if (run == 0) want[i] = h;
            else KLY_EXPECT_EQ_U64(h, want[i]);
        }
        if (run == 0) want_total = total;
        else KLY_EXPECT_EQ_INT(total, want_total);
        /* zone by zone gives the same as all at once */
        if (run == 0) {
            for (int i = 0; i < 9; ++i) kly_terrain_scatter_zone(t, zones[i]);
            for (int i = 0; i < 9; ++i) {
                uint32_t n;
                const KlyFoliageInstance *inst = kly_terrain_foliage(t, zones[i], &n);
                KLY_EXPECT_EQ_U64(foliage_hash(inst, n), want[i]);
            }
        }
        kly_terrain_destroy(t);
    }
    fix_free(&f);
}

KLY_TEST(terrain_scatter_keeps_pinned_instances_and_their_clearance) {
    Fix f;
    fix_init(&f, 65);
    add_foliage_rules(&f);
    KlyTerrainSettings s;
    KLY_REQUIRE(kly_terrain_settings_from_world(f.w, &s));
    s.foliage[0].clearance = 5.0f; /* tufts keep 5 m from planted ones */
    kly_terrain_settings_to_world(f.w, &s);
    KlyTerrain *t = meadow_terrain(&f);
    KlyZoneKey z = f.zones[1][1];
    float h;
    KLY_REQUIRE(kly_terrain_height_at(t, 10, 12, &h));
    KlyFoliageInstance planted[2] = { { kly_v3(10, h, 12), 1.0f, 1.5f, 1, true }, { kly_v3(30, 0, 30), 0.5f, 1.0f, 0, true } };
    kly_terrain_set_foliage(t, z, planted, 2);
    uint32_t scattered = kly_terrain_scatter_zone(t, z);
    uint32_t n;
    const KlyFoliageInstance *inst = kly_terrain_foliage(t, z, &n);
    KLY_REQUIRE(n == scattered + 2);
    /* the pinned ones stay, after the scattered ones, in their order */
    KLY_EXPECT(inst[n - 2].pinned && inst[n - 1].pinned);
    KLY_EXPECT_NEAR(inst[n - 2].pos.x, 10, 0.01);
    KLY_EXPECT_NEAR(inst[n - 1].pos.z, 30, 0.01);
    KLY_EXPECT_EQ_INT(inst[n - 2].type, 1);
    uint32_t near_tufts = 0, other_pinned = 0, tufts = 0;
    for (uint32_t i = 0; i + 2 < n; ++i) {
        other_pinned += inst[i].pinned;
        if (inst[i].type != 0) continue;
        tufts++;
        for (int k = 0; k < 2; ++k) {
            float dx = inst[i].pos.x - planted[k].pos.x, dz = inst[i].pos.z - planted[k].pos.z;
            near_tufts += dx * dx + dz * dz < 25.0f;
        }
    }
    KLY_EXPECT(tufts > 100);
    KLY_EXPECT_EQ_INT(near_tufts, 0);
    KLY_EXPECT_EQ_INT(other_pinned, 0);
    /* rescattering gives the same zone */
    uint64_t h1 = foliage_hash(inst, n);
    kly_terrain_scatter_zone(t, z);
    inst = kly_terrain_foliage(t, z, &n);
    KLY_EXPECT_EQ_U64(foliage_hash(inst, n), h1);
    /* written as `p` rows, read back pinned */
    KlyKdlDoc d;
    kly_kdl_init(&d);
    KlyKdlNode *sec = kly_kdl_add(&d, &d.root, "section");
    kly_terrain_foliage_write(inst, n, &s, &d, sec);
    KlyStrBuf text = { 0 };
    kly_kdl_write(&d.root, &text);
    KLY_EXPECT(strstr(kly_sb_cstr(&text), "p 1000 ") != NULL);
    KlyFoliageVec back = { 0 };
    KLY_EXPECT(kly_terrain_foliage_read(sec, &s, &back, NULL));
    KLY_EXPECT_EQ_INT(back.len, n);
    uint32_t pinned_back = 0;
    kly_vec_foreach(KlyFoliageInstance, b, &back) pinned_back += b->pinned;
    KLY_EXPECT_EQ_INT(pinned_back, 2);
    kly_vec_free(&back);
    kly_sb_free(&text);
    kly_kdl_free(&d);
    kly_terrain_destroy(t);
    fix_free(&f);
}

KLY_TEST(terrain_layers_remap_with_their_weights) {
    Fix f;
    fix_init(&f, 33);
    KlyTerrain *t = terrain_new(&f, NULL);
    kly_terrain_tile_create(t, kly_terrain_column(0, 0), 0.0);
    kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_PAINT, .falloff = KLY_FALLOFF_CONSTANT, .radius = 10, .strength = 1,
                                             .layer = 2 }, 20, 20, NULL);
    int64_t gx, gz;
    kly_terrain_sample_of(t, 20, 20, &gx, &gz);
    uint8_t w0[KLY_TERRAIN_MAX_LAYERS], w1[KLY_TERRAIN_MAX_LAYERS];
    KLY_REQUIRE(kly_terrain_get_splat(t, gx, gz, w0));
    KLY_REQUIRE(w0[2] == 255);
    /* rock first, then grass and dirt; sand removed; a new "mud" layer */
    KlyTerrainSettings s = *kly_terrain_settings(t), n = s;
    n.layer_count = 4;
    n.layers[0] = s.layers[2], n.layers[1] = s.layers[0], n.layers[2] = s.layers[1];
    snprintf(n.layers[3].name, sizeof n.layers[3].name, "mud");
    int32_t from[4] = { 2, 0, 1, -1 };
    uint64_t uid = kly_terrain_tile_uid(kly_terrain_tile(t, kly_terrain_column(0, 0)));
    KLY_REQUIRE(kly_terrain_remap_layers(t, &n, from));
    KLY_EXPECT(kly_terrain_tile_uid(kly_terrain_tile(t, kly_terrain_column(0, 0))) != uid);
    KLY_REQUIRE(kly_terrain_get_splat(t, gx, gz, w1));
    KLY_EXPECT_EQ_INT(w1[0], 255);
    KLY_EXPECT_EQ_INT(w1[3], 0);
    KLY_REQUIRE(kly_terrain_get_splat(t, gx + 12, gz + 12, w1)); /* untouched: grass */
    KLY_EXPECT_EQ_INT(w1[1], 255);
    /* a sample on a removed layer only goes to the first layer */
    n = *kly_terrain_settings(t);
    KlyTerrainSettings one = n;
    one.layer_count = 1;
    one.layers[0] = n.layers[3];
    int32_t only_mud[1] = { 3 };
    KLY_REQUIRE(kly_terrain_remap_layers(t, &one, only_mud));
    KLY_REQUIRE(kly_terrain_get_splat(t, gx, gz, w1));
    KLY_EXPECT_EQ_INT(w1[0], 255);
    /* the resolution can't change under tiles */
    one.resolution = 65;
    KLY_EXPECT(!kly_terrain_remap_layers(t, &one, only_mud));
    KLY_EXPECT(!kly_terrain_set_settings(t, &one));
    /* exact weights back */
    uint8_t *splat = kly_alloc(33 * 33 * 4);
    memset(splat, 0, 33 * 33 * 4);
    for (int i = 0; i < 33 * 33; ++i) splat[i * 4 + (i % 4)] = 255;
    KLY_REQUIRE(kly_terrain_remap_layers(t, &s, (int32_t[4]){ 0, -1, -1, -1 }));
    KLY_EXPECT(kly_terrain_tile_set_splat(t, kly_terrain_column(0, 0), splat));
    KLY_EXPECT(memcmp(kly_terrain_tile_data(kly_terrain_tile(t, kly_terrain_column(0, 0)))->splat, splat, 33 * 33 * 4) == 0);
    kly_free(splat);
    kly_terrain_destroy(t);
    /* with no tiles, anything may change */
    t = terrain_new(&f, NULL);
    KlyTerrainSettings big = s;
    big.resolution = 129, big.height_min = -10, big.height_max = 10;
    KLY_EXPECT(kly_terrain_set_settings(t, &big));
    KLY_EXPECT_EQ_INT(kly_terrain_settings(t)->resolution, 129);
    kly_terrain_destroy(t);
    fix_free(&f);
}

KLY_TEST(terrain_stroke_heights_writes_a_grid_into_editable_columns) {
    Fix f;
    fix_init(&f, 33);
    KlyTerrain *t = terrain_new(&f, NULL);
    kly_terrain_set_editable(t, (KlyTerrainColumn[]){ kly_terrain_column(0, 0) }, 1);
    /* 2 x 1 columns of samples: the second isn't editable */
    uint32_t w = 65, h = 33;
    float *hv = kly_alloc(sizeof *hv * w * h);
    for (uint32_t j = 0; j < h; ++j)
        for (uint32_t i = 0; i < w; ++i) hv[j * w + i] = (float)i * 0.25f;
    hv[5 * w + 5] = NAN; /* skipped */
    KlyTerrainStroke *st = kly_terrain_stroke_begin(t);
    KlyTerrainDabResult r = kly_terrain_stroke_heights(st, 0, 0, w, h, hv);
    KlyTerrainUndo *u = kly_terrain_stroke_end(st);
    KLY_EXPECT(u != NULL);
    /* the inner 31 x 31 samples (gx 0 was 0 already); the tile's edges are
     * shared with columns that aren't editable */
    KLY_EXPECT_EQ_INT(r.changed, 31 * 31 - 1);
    KLY_EXPECT(r.blocked > 0);
    float got;
    KLY_REQUIRE(kly_terrain_get_height(t, 10, 7, &got));
    KLY_EXPECT_NEAR(got, 2.5, 0.01);
    KLY_REQUIRE(kly_terrain_get_height(t, 5, 5, &got));
    KLY_EXPECT_NEAR(got, 0.0, 0.01);
    KLY_EXPECT(kly_terrain_tile(t, kly_terrain_column(1, 0)) == NULL);
    kly_terrain_undo_apply(t, u, false); /* removes the tile it made */
    KLY_EXPECT_EQ_INT(kly_terrain_tile_count(t), 0);
    kly_terrain_undo_free(u);
    kly_free(hv);
    kly_terrain_destroy(t);
    fix_free(&f);
}

/* Trees in a clump crowd each other, a lone one doesn't; age follows the
 * scale's place in its type's range; other types get neither. */
KLY_TEST(terrain_foliage_crowding_and_age) {
    KlyTerrainSettings s;
    memset(&s, 0, sizeof s);
    s.foliage_count = 2;
    s.foliage[0] = (KlyFoliageType){ .density = 0.01f, .min_scale = 0.5f, .max_scale = 1.5f, .size = 10, .shape = KLY_FOLIAGE_TREE };
    s.foliage[1] = (KlyFoliageType){ .density = 0.3f, .min_scale = 1, .max_scale = 1, .size = 0.4f, .shape = KLY_FOLIAGE_GRASS };
    KlyFoliageInstance in[6] = {
        { { 0, 0, 0 }, 0, 1.0f, 0 },    /* a clump of three */
        { { 2, 0, 1 }, 0, 1.0f, 0 },
        { { 1, 0, -2 }, 0, 1.5f, 0 },
        { { 60, 0, 60 }, 0, 0.5f, 0 },  /* alone */
        { { 11, 0, 0 }, 0, 0.5f, 0 },   /* a small tree past a cell edge, near the clump */
        { { 0.5f, 0, 0.5f }, 0, 1, 1 }, /* grass under them */
    };
    float crowd[6], age[6];
    kly_foliage_crowding(&s, in, 6, crowd, age);
    KLY_EXPECT(crowd[0] > 0.5f && crowd[1] > 0.5f && crowd[2] > 0.3f);
    KLY_EXPECT(crowd[2] < crowd[0]); /* the tallest is squeezed least */
    KLY_EXPECT_NEAR(crowd[3], 0.0f, 0.0f);
    KLY_EXPECT_NEAR(crowd[5], 0.0f, 0.0f);
    KLY_EXPECT_NEAR(age[0], 0.5f, 1e-6f);
    KLY_EXPECT_NEAR(age[2], 1.0f, 1e-6f);
    KLY_EXPECT_NEAR(age[3], 0.0f, 1e-6f);
    KLY_EXPECT_NEAR(age[5], 0.5f, 0.0f);
    float again[6], age2[6];
    kly_foliage_crowding(&s, in, 6, again, age2);
    KLY_EXPECT(memcmp(crowd, again, sizeof crowd) == 0 && memcmp(age, age2, sizeof age) == 0);
    KLY_EXPECT(kly_foliage_type_is_tree(&s.foliage[0]) && !kly_foliage_type_is_tree(&s.foliage[1]));
}
