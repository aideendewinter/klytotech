/* Procedural generation: noise, painterly textures with mips and nature
 * meshes; every generator deterministic (same bytes on every run and with
 * any number of workers). */
#include "kly_test.h"
#include "kly/job.h"
#include "kly/mem.h"
#include "kly/procgen.h"

#include <stdio.h>
#include <stdlib.h>

KLY_TEST(procgen_noise_is_smooth_bounded_and_tiles) {
    for (int i = 0; i < 400; ++i) {
        float x = (float)i * 0.173f - 20.0f, y = (float)i * 0.311f - 9.0f;
        float n = kly_procgen_noise2(x, y, 0, 7), f = kly_procgen_fbm2(x, y, 0, 4, 7);
        KLY_EXPECT(n >= 0.0f && n <= 1.0f && f >= 0.0f && f <= 1.0f);
        /* a period repeats exactly */
        KLY_EXPECT(fabsf(kly_procgen_noise2(x, y, 8, 3) - kly_procgen_noise2(x + 8.0f, y - 16.0f, 8, 3)) < 1e-4f);
        KLY_EXPECT(fabsf(kly_procgen_fbm2(x, y, 4, 3, 3) - kly_procgen_fbm2(x + 4.0f, y, 4, 3, 3)) < 1e-4f);
        float d = kly_procgen_noise3(kly_v3(x, y, x * 0.5f), 2);
        KLY_EXPECT(d >= 0.0f && d <= 1.0f);
    }
    /* continuous: neighbours close */
    KLY_EXPECT(fabsf(kly_procgen_noise2(3.5f, 1.25f, 0, 1) - kly_procgen_noise2(3.501f, 1.25f, 0, 1)) < 0.01f);
    KLY_EXPECT(kly_procgen_hash(1, 2, 3, 4) != kly_procgen_hash(1, 2, 3, 5));
}

KLY_TEST(procgen_textures_are_deterministic_across_worker_counts) {
    KlyJobSystem *j2 = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = 2, .name = "pg2" });
    KlyJobSystem *j4 = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = 4, .name = "pg4" });
    for (uint32_t t = 0; t < KLY_PROC_TEX_COUNT; ++t)
        for (int nm = 0; nm < 2; ++nm) {
            KlyProcImage a, b, c;
            bool ok = kly_procgen_texture((KlyProcTexture)t, 64, 11, nm == 1, NULL, &a);
            bool expect_ok = nm == 0 || t >= KLY_PROC_TEX_BARK;
            KLY_EXPECT(ok == expect_ok);
            if (!ok) continue;
            KLY_REQUIRE(kly_procgen_texture((KlyProcTexture)t, 64, 11, nm == 1, j2, &b));
            KLY_REQUIRE(kly_procgen_texture((KlyProcTexture)t, 64, 11, nm == 1, j4, &c));
            KLY_EXPECT_EQ_INT(a.mip_count, 7);
            KLY_EXPECT(a.size == b.size && a.size == c.size);
            KLY_EXPECT(memcmp(a.pixels, b.pixels, a.size) == 0);
            KLY_EXPECT(memcmp(a.pixels, c.pixels, a.size) == 0);
            KLY_EXPECT(kly_procgen_image_hash(&a) == kly_procgen_image_hash(&c));
            /* another seed paints another texture */
            KlyProcImage d;
            KLY_REQUIRE(kly_procgen_texture((KlyProcTexture)t, 64, 12, nm == 1, NULL, &d));
            KLY_EXPECT(kly_procgen_image_hash(&a) != kly_procgen_image_hash(&d));
            kly_procgen_image_free(&a);
            kly_procgen_image_free(&b);
            kly_procgen_image_free(&c);
            kly_procgen_image_free(&d);
        }
    KlyProcImage bad;
    KLY_EXPECT(!kly_procgen_texture(KLY_PROC_TEX_BLADE, 100, 1, false, NULL, &bad)); /* not a power of two */
    kly_jobs_destroy(j2);
    kly_jobs_destroy(j4);
}

static double cover(const KlyProcImage *im, uint32_t level) {
    uint32_t w = KLY_MAX(im->width >> level, 1u), h = KLY_MAX(im->height >> level, 1u);
    const uint8_t *p = im->pixels + im->offset[level];
    size_t in = 0;
    for (size_t i = 0; i < (size_t)w * h; ++i) in += p[i * 4 + 3] >= 128;
    return (double)in / (double)(w * h);
}

/* Cut-out cards keep their coverage down the mips (thin blades don't fade
 * away in the distance); tiles are opaque; multipliers sit around 1. */
KLY_TEST(procgen_textures_keep_coverage_and_tint_around_one) {
    KlyProcImage im;
    KLY_REQUIRE(kly_procgen_texture(KLY_PROC_TEX_BLADE, 128, 1, false, NULL, &im));
    double c0 = cover(&im, 0);
    KLY_EXPECT(c0 > 0.2 && c0 < 0.9);
    for (uint32_t l = 1; l < 5; ++l) KLY_EXPECT(fabs(cover(&im, l) - c0) < 0.12);
    kly_procgen_image_free(&im);
    for (uint32_t t = KLY_PROC_TEX_BARK; t < KLY_PROC_TEX_COUNT; ++t) {
        KLY_REQUIRE(kly_procgen_texture((KlyProcTexture)t, 64, 5, false, NULL, &im));
        double sum = 0;
        for (size_t i = 0; i < 64 * 64; ++i) {
            KLY_EXPECT_EQ_INT(im.pixels[i * 4 + 3], 255);
            sum += im.pixels[i * 4 + 1];
        }
        double mean = sum / (64.0 * 64.0) / 127.5; /* the multiplier */
        if (mean < 0.6 || mean > 1.4) fprintf(stderr, "    %s: mean multiplier %.2f\n", kly_procgen_texture_name((KlyProcTexture)t), mean);
        KLY_EXPECT(mean > 0.6 && mean < 1.4);
        kly_procgen_image_free(&im);
    }
    /* a tile wraps: its first and last columns are neighbours, not a seam */
    KLY_REQUIRE(kly_procgen_texture(KLY_PROC_TEX_GROUND_DIRT, 128, 3, false, NULL, &im));
    double seam = 0, inner = 0;
    for (uint32_t y = 0; y < 128; ++y) {
        const uint8_t *row = im.pixels + (size_t)y * 128 * 4;
        seam += abs((int)row[0 * 4 + 1] - (int)row[127 * 4 + 1]);
        inner += abs((int)row[63 * 4 + 1] - (int)row[64 * 4 + 1]);
    }
    KLY_EXPECT(seam < inner * 2.0 + 128.0);
    kly_procgen_image_free(&im);
}

KLY_TEST(procgen_halve_matches_a_box_filter) {
    uint8_t src[3 * 3 * 4], dst[1 * 1 * 4];
    for (int i = 0; i < 36; ++i) src[i] = (uint8_t)(i * 7);
    kly_procgen_halve_rgba8(src, 3, 3, dst, 1, 1);
    for (int c = 0; c < 4; ++c) KLY_EXPECT_EQ_INT(dst[c], (src[c] + src[4 + c] + src[12 + c] + src[16 + c] + 2) / 4);
}

KLY_TEST(procgen_plants_are_deterministic_sane_and_lighter_with_lod) {
    for (uint32_t k = 0; k < KLY_PROC_PLANT_COUNT; ++k) {
        uint32_t lods = kly_procgen_plant_lods((KlyProcPlant)k);
        KLY_EXPECT(lods >= 2 && lods <= KLY_PROCGEN_LODS);
        for (uint32_t seed = 0; seed < 3; ++seed) {
            uint32_t prev = UINT32_MAX;
            char line[160];
            int at = snprintf(line, sizeof line, "    %s %u:", kly_procgen_plant_name((KlyProcPlant)k), seed);
            for (uint32_t l = 0; l < lods; ++l) {
                KlyProcMesh a, b;
                kly_procgen_plant((KlyProcPlant)k, seed, l, &a);
                kly_procgen_plant((KlyProcPlant)k, seed, l, &b);
                KLY_EXPECT(kly_procgen_mesh_hash(&a) == kly_procgen_mesh_hash(&b));
                KLY_EXPECT(a.indices.len > 0 && a.indices.len % 3 == 0);
                uint32_t tris = a.indices.len / 3;
                KLY_EXPECT(tris < prev);
                prev = tris;
                at += snprintf(line + at, sizeof line - (size_t)at, " %u", tris);
                float top = -1e9f, bottom = 1e9f, reach = 0;
                bool cards = false;
                kly_vec_foreach(KlyProcVertex, v, &a.verts) {
                    top = KLY_MAX(top, v->pos.y);
                    bottom = KLY_MIN(bottom, v->pos.y);
                    reach = KLY_MAX(reach, sqrtf(v->pos.x * v->pos.x + v->pos.z * v->pos.z));
                    KLY_EXPECT(fabsf(kly_v3_len(v->normal) - 1.0f) < 1e-3f);
                    KLY_EXPECT(v->slot < KLY_PROC_SLOT_COUNT);
                    cards |= (v->flags & KLY_PROC_VERTEX_CARD) != 0;
                }
                kly_vec_foreach(uint32_t, i, &a.indices) KLY_EXPECT(*i < a.verts.len);
                bool sane = k == KLY_PROC_ROCK ? top > 0.2f && top < 0.9f && bottom < 0.0f && reach > 0.3f && reach < 0.8f
                                               : fabsf(top - 1.0f) < 1e-4f && bottom > (k == KLY_PROC_BUSH ? -0.15f : -0.01f) &&
                                                     reach < (kly_procgen_plant_is_tree((KlyProcPlant)k) ? 0.85f : 1.0f);
                if (!sane) fprintf(stderr, "    %s %u lod %u: top %.3f bottom %.3f reach %.3f\n", kly_procgen_plant_name((KlyProcPlant)k), seed, l, top, bottom, reach);
                KLY_EXPECT(sane);
                /* the last level of solid plants has no cards (HLOD bakes) */
                if (l == lods - 1 && (kly_procgen_plant_is_tree((KlyProcPlant)k) || k == KLY_PROC_BUSH || k == KLY_PROC_ROCK)) KLY_EXPECT(!cards);
                if (l == 0) KLY_EXPECT(cards == (k != KLY_PROC_ROCK && k != KLY_PROC_DEAD_TREE));
                kly_procgen_mesh_free(&a);
                kly_procgen_mesh_free(&b);
            }
            if (seed == 0) fprintf(stderr, "%s triangles per level\n", line);
        }
        /* variants differ */
        KlyProcMesh a, b;
        kly_procgen_plant((KlyProcPlant)k, 1, 0, &a);
        kly_procgen_plant((KlyProcPlant)k, 2, 0, &b);
        KLY_EXPECT(kly_procgen_mesh_hash(&a) != kly_procgen_mesh_hash(&b));
        kly_procgen_mesh_free(&a);
        kly_procgen_mesh_free(&b);
    }
}

/* Trees: many distinct variants per species (each the same on every call),
 * young ones lighter and slimmer than mature ones, the levels of detail
 * of a variant standing where the full one does (the same crown and
 * reach), the conifers' tops made of needles (no bare wood above the
 * highest needle), wind weights rising from a rigid foot. */
KLY_TEST(procgen_tree_species_vary_by_seed_and_age) {
    for (uint32_t k = 0; k < KLY_PROC_PLANT_COUNT; ++k) {
        if (!kly_procgen_plant_is_tree((KlyProcPlant)k)) continue;
        uint64_t hashes[8];
        uint32_t lod0[8];
        for (uint32_t s = 0; s < 8; ++s) {
            KlyProcMesh a, b;
            kly_procgen_plant_aged((KlyProcPlant)k, s, 1.0f, 0, &a);
            kly_procgen_plant_aged((KlyProcPlant)k, s, 1.0f, 0, &b);
            hashes[s] = kly_procgen_mesh_hash(&a);
            KLY_EXPECT(hashes[s] == kly_procgen_mesh_hash(&b));
            lod0[s] = a.indices.len / 3;
            for (uint32_t i = 0; i < s; ++i) KLY_EXPECT(hashes[i] != hashes[s]);
            /* the far level spans about what the full one does */
            float reach0 = 0, reach2 = 0, wood_top = 0, leaf_top = 0;
            kly_vec_foreach(KlyProcVertex, v, &a.verts) {
                reach0 = KLY_MAX(reach0, sqrtf(v->pos.x * v->pos.x + v->pos.z * v->pos.z));
                bool wood = v->slot == KLY_PROC_SLOT_BARK || v->slot == KLY_PROC_SLOT_PALE_BARK;
                if (wood) wood_top = KLY_MAX(wood_top, v->pos.y);
                else leaf_top = KLY_MAX(leaf_top, v->pos.y);
                if (wood && v->pos.y < 0.02f) KLY_EXPECT(v->bend == 0);
            }
            if (k == KLY_PROC_PINE || k == KLY_PROC_SPRUCE) KLY_EXPECT(wood_top < leaf_top - 0.05f); /* no stick at the top */
            KlyProcMesh far;
            kly_procgen_plant_aged((KlyProcPlant)k, s, 1.0f, KLY_PROCGEN_LODS - 1, &far);
            kly_vec_foreach(KlyProcVertex, v, &far.verts) reach2 = KLY_MAX(reach2, sqrtf(v->pos.x * v->pos.x + v->pos.z * v->pos.z));
            if (fabsf(reach2 - reach0) > 0.3f * reach0)
                fprintf(stderr, "    %s %u: reach %.3f full, %.3f far\n", kly_procgen_plant_name((KlyProcPlant)k), s, reach0, reach2);
            KLY_EXPECT(fabsf(reach2 - reach0) <= 0.3f * reach0);
            kly_procgen_mesh_free(&a);
            kly_procgen_mesh_free(&b);
            kly_procgen_mesh_free(&far);
        }
        /* young: fewer triangles than the mature tree of the same seed, and another shape */
        for (uint32_t s = 0; s < 4; ++s) {
            KlyProcMesh y;
            kly_procgen_plant_aged((KlyProcPlant)k, s, 0.4f, 0, &y);
            KLY_EXPECT(y.indices.len / 3 < lod0[s]);
            KLY_EXPECT(kly_procgen_mesh_hash(&y) != hashes[s]);
            kly_procgen_mesh_free(&y);
        }
    }
}

/* Clumps shade as one rounded mass: grass normals point up and outwards,
 * never down or flat along a card. */
KLY_TEST(procgen_grass_normals_are_bent_up_and_out) {
    KlyProcMesh m;
    kly_procgen_plant(KLY_PROC_GRASS, 4, 0, &m);
    uint32_t blades = 0;
    kly_vec_foreach(KlyProcVertex, v, &m.verts) {
        KLY_EXPECT(v->normal.y > 0.6f);
        KLY_EXPECT(v->flags & KLY_PROC_VERTEX_CARD);
        blades += v->slot == KLY_PROC_SLOT_BLADE;
        /* roots rigid and shaded, tips free */
        if (v->uv.y == 0.0f) KLY_EXPECT(v->bend == 0 && v->ao < 140);
        if (v->uv.y == 1.0f) KLY_EXPECT(v->bend == 255 && v->ao == 255);
    }
    KLY_EXPECT(blades == m.verts.len);
    uint32_t n = m.indices.len / 3 / 16; /* 4 segments, 4 triangles each */
    KLY_EXPECT(n >= 5 && n <= 9);
    kly_procgen_mesh_free(&m);
}

/* Solid parts wind counter-clockwise seen from outside: each triangle's
 * face normal agrees with its vertices' normals (back faces are culled,
 * so an inverted part would vanish behind its own depth). Cards are
 * drawn from both sides and skipped. */
KLY_TEST(procgen_solid_parts_face_outwards) {
    for (uint32_t k = 0; k < KLY_PROC_PLANT_COUNT; ++k)
        for (uint32_t l = 0; l < kly_procgen_plant_lods((KlyProcPlant)k); ++l) {
            KlyProcMesh m;
            kly_procgen_plant((KlyProcPlant)k, 1, l, &m);
            uint32_t solid = 0, inverted[KLY_PROC_SLOT_COUNT] = { 0 };
            for (uint32_t i = 0; i < m.indices.len; i += 3) {
                const KlyProcVertex *a = &m.verts.data[m.indices.data[i]], *b = &m.verts.data[m.indices.data[i + 1]],
                                    *c = &m.verts.data[m.indices.data[i + 2]];
                if (a->flags & KLY_PROC_VERTEX_CARD) continue;
                KlyVec3 fn = kly_v3_cross(kly_v3_sub(b->pos, a->pos), kly_v3_sub(c->pos, a->pos));
                if (kly_v3_len(fn) < 1e-9f) continue;
                solid++;
                if (kly_v3_dot(fn, kly_v3_add(kly_v3_add(a->normal, b->normal), c->normal)) < 0) inverted[a->slot]++;
            }
            for (uint32_t s = 0; s < KLY_PROC_SLOT_COUNT; ++s)
                if (inverted[s]) fprintf(stderr, "    %s lod %u: %u inverted triangles of slot %u (of %u solid)\n",
                                         kly_procgen_plant_name((KlyProcPlant)k), l, inverted[s], s, solid);
            for (uint32_t s = 0; s < KLY_PROC_SLOT_COUNT; ++s) KLY_EXPECT_EQ_INT(inverted[s], 0);
            kly_procgen_mesh_free(&m);
        }
}

/* Reeds (the Meadow pond's): a tall narrow clump, its seed heads solid
 * (the bark slot, so the stem colour browns them) high on the stalks, and
 * nothing of them at the far level but fewer leaves and coarser heads. */
KLY_TEST(procgen_reed_is_tall_with_seed_heads) {
    for (uint32_t seed = 0; seed < 3; ++seed) {
        for (uint32_t l = 0; l < kly_procgen_plant_lods(KLY_PROC_REED); ++l) {
            KlyProcMesh m;
            kly_procgen_plant(KLY_PROC_REED, seed, l, &m);
            float reach = 0, head_lo = 1e9f, head_hi = -1e9f;
            uint32_t head_verts = 0, blade_verts = 0;
            kly_vec_foreach(KlyProcVertex, v, &m.verts) {
                reach = KLY_MAX(reach, sqrtf(v->pos.x * v->pos.x + v->pos.z * v->pos.z));
                if (v->slot == KLY_PROC_SLOT_BARK) {
                    head_verts++;
                    head_lo = KLY_MIN(head_lo, v->pos.y);
                    head_hi = KLY_MAX(head_hi, v->pos.y);
                    KLY_EXPECT(!(v->flags & KLY_PROC_VERTEX_CARD));
                }
                blade_verts += v->slot == KLY_PROC_SLOT_BLADE;
            }
            fprintf(stderr, "    reed %u lod %u: %u triangles, reach %.2f, heads %.2f-%.2f\n", seed, l, m.indices.len / 3,
                    (double)reach, (double)head_lo, (double)head_hi);
            KLY_EXPECT(head_verts > 0 && blade_verts > 0);
            KLY_EXPECT(reach < 0.5f); /* tall and narrow: a clump half as wide as it is tall at most */
            KLY_EXPECT(head_lo > 0.55f && head_hi < 1.0f); /* the heads high on the stalks, under the spikes */
            kly_procgen_mesh_free(&m);
        }
    }
}
