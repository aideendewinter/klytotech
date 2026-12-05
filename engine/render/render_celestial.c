/* GPU resources of celestial skies (render.h kly_sky_celestial): the star
 * catalogue binned on the faces of a cube, so the sky shader looks at the
 * few stars of one cell per pixel, and the radii of moon shapes. */
#include "kly/assets.h"
#include "kly/log.h"
#include "kly/render_assets.h"
#include "render_internal.h"

#include <math.h>
#include <string.h>

/* The cube cell of a direction (post.slang star_cell does the same). */
static uint32_t cube_cell(KlyVec3 d, uint32_t grid) {
    float ax = fabsf(d.x), ay = fabsf(d.y), az = fabsf(d.z);
    uint32_t face;
    float u, v;
    if (ax >= ay && ax >= az) {
        face = d.x >= 0 ? 0u : 1u;
        u = d.y / ax;
        v = d.z / ax;
    } else if (ay >= az) {
        face = d.y >= 0 ? 2u : 3u;
        u = d.x / ay;
        v = d.z / ay;
    } else {
        face = d.z >= 0 ? 4u : 5u;
        u = d.x / az;
        v = d.y / az;
    }
    int32_t cu = (int32_t)floorf((u * 0.5f + 0.5f) * (float)grid), cv = (int32_t)floorf((v * 0.5f + 0.5f) * (float)grid);
    cu = KLY_CLAMP(cu, 0, (int32_t)grid - 1);
    cv = KLY_CLAMP(cv, 0, (int32_t)grid - 1);
    return face * grid * grid + (uint32_t)cv * grid + (uint32_t)cu;
}

/* The cells a star shows in: its own and those within a small angle of
 * it (a star near a cell's edge still draws whole). At most 9. */
static uint32_t star_cells(KlyVec3 d, uint32_t grid, uint32_t *out) {
    KlyVec3 t = fabsf(d.y) < 0.9f ? kly_v3(0, 1, 0) : kly_v3(1, 0, 0);
    KlyVec3 a = kly_v3_norm(kly_v3_cross(d, t)), b = kly_v3_cross(d, a);
    const float m = 0.012f; /* radians: wider than a star's glow on screen */
    uint32_t n = 0;
    for (int k = 0; k < 9; k++) {
        float ox = (float)(k % 3 - 1) * m, oy = (float)(k / 3 - 1) * m;
        uint32_t c = cube_cell(kly_v3_norm(kly_v3_add(d, kly_v3_add(kly_v3_scale(a, ox), kly_v3_scale(b, oy)))), grid);
        bool seen = false;
        for (uint32_t i = 0; i < n; i++) seen |= out[i] == c;
        if (!seen) out[n++] = c;
    }
    return n;
}

/* Layout: cells + 1 offsets (into the star list, in stars), padded to a
 * multiple of 4 words, then 8 words a star: x, y, z, magnitude, B-V. */
uint32_t render_star_grid(KlyRenderer *r) {
    if (r->star_grid.id) return kly_rhi_buffer_bindless(r->rhi, r->star_grid);
    const KlyCatalogueStar *stars;
    uint32_t count = kly_celestial_catalogue(&stars);
    if (!count) return KLY_BINDLESS_NONE;
    const uint32_t G = RENDER_STAR_GRID, cells = 6 * G * G;
    uint32_t *cell_of = KLY_NEW_ARRAY(uint32_t, (size_t)count * 9);
    uint8_t *ncell = KLY_NEW_ARRAY(uint8_t, count);
    uint32_t *start = KLY_NEW_ARRAY(uint32_t, cells + 1);
    memset(start, 0, sizeof(uint32_t) * (cells + 1));
    for (uint32_t i = 0; i < count; i++) {
        ncell[i] = (uint8_t)star_cells(kly_v3(stars[i].x, stars[i].y, stars[i].z), G, cell_of + (size_t)i * 9);
        for (uint32_t k = 0; k < ncell[i]; k++) start[cell_of[(size_t)i * 9 + k] + 1]++;
    }
    for (uint32_t c = 0; c < cells; c++) start[c + 1] += start[c];
    uint32_t total = start[cells];
    uint32_t head = (cells + 1 + 3) & ~3u;
    uint32_t words = head + total * 8;
    uint32_t *w = KLY_NEW_ARRAY(uint32_t, words);
    memset(w, 0, sizeof(uint32_t) * words);
    memcpy(w, start, sizeof(uint32_t) * (cells + 1));
    uint32_t *fill = KLY_NEW_ARRAY(uint32_t, cells);
    memcpy(fill, start, sizeof(uint32_t) * cells);
    for (uint32_t i = 0; i < count; i++)
        for (uint32_t k = 0; k < ncell[i]; k++) {
            uint32_t at = head + fill[cell_of[(size_t)i * 9 + k]]++ * 8;
            float v[5] = { stars[i].x, stars[i].y, stars[i].z, stars[i].magnitude, stars[i].color_index };
            memcpy(w + at, v, sizeof v);
        }
    r->star_grid = kly_renderer_material_params_create(r, w, words);
    kly_free(fill);
    kly_free(w);
    kly_free(start);
    kly_free(ncell);
    kly_free(cell_of);
    return r->star_grid.id ? kly_rhi_buffer_bindless(r->rhi, r->star_grid) : KLY_BINDLESS_NONE;
}

/* A shape kept under key: its handle (its place in sky_shapes), NONE when
 * it is not there (*known: whether the key was seen, made or not). */
static uint32_t shape_find(KlyRenderer *r, uint64_t key, bool *known) {
    *known = false;
    for (uint32_t i = 0; i < r->sky_shapes.len; i++)
        if (r->sky_shapes.data[i].key == key) {
            *known = true;
            return r->sky_shapes.data[i].radii ? i : KLY_BINDLESS_NONE;
        }
    return KLY_BINDLESS_NONE;
}

const float *render_sky_shape_radii(const KlyRenderer *r, uint32_t handle) {
    return handle < r->sky_shapes.len ? r->sky_shapes.data[handle].radii : NULL;
}

uint32_t kly_renderer_sky_shape(KlyRenderer *r, uint64_t key, const float *radii) {
    bool known;
    uint32_t at = shape_find(r, key, &known);
    if (known || !radii) return at;
    float *copy = KLY_NEW_ARRAY(float, KLY_CELESTIAL_SHAPE_W * KLY_CELESTIAL_SHAPE_H);
    memcpy(copy, radii, sizeof(float) * KLY_CELESTIAL_SHAPE_W * KLY_CELESTIAL_SHAPE_H);
    kly_vec_push(&r->sky_shapes, ((struct RenderSkyShape){ key, copy }));
    return r->sky_shapes.len - 1;
}

uint32_t kly_sky_moon_shape(KlyRenderer *r, const KlyAssetDb *db, const KlyCelestialMoon *m) {
    bool round = m->shape.x == m->shape.y && m->shape.y == m->shape.z && !(m->lumps > 0);
    if (!r || (!m->mesh && round)) return KLY_BINDLESS_NONE;
    float shape[5] = { m->shape.x, m->shape.y, m->shape.z, m->lumps, (float)(m->seed & 0xffffffu) };
    uint64_t key = (m->mesh ? kly_hash_bytes(&m->mesh, sizeof m->mesh, 0x6d6f6f6e6d657368ull)
                            : kly_hash_bytes(shape, sizeof shape, (uint64_t)m->seed ^ 0x73686170ull)) | 1u;
    bool known;
    uint32_t at = shape_find(r, key, &known);
    if (known) return at;
    float *radii = KLY_NEW_ARRAY(float, KLY_CELESTIAL_SHAPE_W * KLY_CELESTIAL_SHAPE_H);
    bool ok = false;
    if (m->mesh) {
        KlyAssetRef ref = db ? kly_assets_by_guid(db, m->mesh) : 0;
        KlyMappedFile mf;
        if (ref && kly_assets_map(db, ref, &mf)) {
            KlyModelView v;
            if (kly_cooked_model_view(mf.data, mf.size, &v)) {
                KlyModelPoints pts = { 0 };
                KlyModelIndices idx = { 0 };
                kly_cooked_model_triangles(&v, kly_mat4_identity(), false, &pts, &idx);
                if (idx.len >= 3) {
                    kly_celestial_shape_mesh(pts.data, pts.len, idx.data, idx.len, radii);
                    ok = true;
                }
                kly_vec_free(&pts);
                kly_vec_free(&idx);
            }
            kly_cooked_unmap(&mf);
        }
        if (!ok) kly_log_warn("render: moon mesh %016llx can't be loaded (drawn round)", (unsigned long long)m->mesh);
    } else {
        kly_celestial_shape_procedural(m, radii);
        ok = true;
    }
    at = kly_renderer_sky_shape(r, key, ok ? radii : NULL);
    if (!ok) kly_vec_push(&r->sky_shapes, ((struct RenderSkyShape){ key, NULL })); /* don't try again */
    kly_free(radii);
    return at;
}

void render_celestial_destroy(KlyRenderer *r) {
    if (r->star_grid.id) kly_rhi_buffer_destroy(r->rhi, r->star_grid);
    r->star_grid = (KlyBuffer){ 0 };
    kly_vec_foreach(struct RenderSkyShape, s, &r->sky_shapes) kly_free(s->radii);
    kly_vec_free(&r->sky_shapes);
}
