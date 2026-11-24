/* Lighting maths on the CPU: stable sun cascades, TAA jitter, projection
 * planes and light packing. Pure and deterministic. */
#include "render_internal.h"

#include <math.h>

void render_proj_planes(KlyMat4 proj, float *out_near, float *out_far) {
    /* kly_mat4_perspective: m10 = f / (n - f), m14 = n f / (n - f), m11 = -1 */
    float n = 0.1f, f = 4000.0f;
    if (proj.m[11] < -0.5f && proj.m[10] != 0.0f && proj.m[10] != -1.0f) {
        float cn = proj.m[14] / proj.m[10], cf = proj.m[14] / (proj.m[10] + 1.0f);
        if (isfinite(cn) && cn > 0) n = cn;
        if (isfinite(cf) && cf > n) f = cf;
        else f = n * 1e5f; /* infinite far plane */
    }
    *out_near = n;
    *out_far = f;
}

KlyMat4 render_jitter_proj(KlyMat4 p, float jx, float jy) {
    /* clip' = clip + (jx, jy) * clip.w: add the w row to the x and y rows */
    for (int c = 0; c < 4; c++) {
        p.m[c * 4 + 0] += jx * p.m[c * 4 + 3];
        p.m[c * 4 + 1] += jy * p.m[c * 4 + 3];
    }
    return p;
}

static float halton(uint32_t i, uint32_t base) {
    float f = 1.0f, r = 0.0f;
    while (i > 0) {
        f /= (float)base;
        r += f * (float)(i % base);
        i /= base;
    }
    return r;
}

KlyVec2 kly_render_jitter(uint32_t frame) {
    uint32_t i = (frame % 8u) + 1u; /* 8-sample Halton(2, 3) cycle */
    return kly_v2(halton(i, 2) - 0.5f, halton(i, 3) - 0.5f);
}

/* Light-space basis looking along -sun: z = sun direction. */
static void light_basis(KlyVec3 sun, KlyVec3 *x, KlyVec3 *y, KlyVec3 *z) {
    *z = kly_v3_norm(sun);
    KlyVec3 up = fabsf(z->y) > 0.99f ? kly_v3(1, 0, 0) : kly_v3(0, 1, 0);
    *x = kly_v3_norm(kly_v3_cross(up, *z));
    *y = kly_v3_cross(*z, *x);
}

void kly_render_cascades(KlyMat4 view, KlyMat4 proj, KlyVec3 sun_direction, KlyDVec3 camera_position, uint32_t count,
                         float distance, uint32_t resolution, KlyCascades *out) {
    memset(out, 0, sizeof *out);
    count = KLY_CLAMP(count, 1u, KLY_RENDER_MAX_CASCADES);
    if (!(distance > 0) || !resolution) return;
    out->count = count;
    float n, f;
    render_proj_planes(proj, &n, &f);
    distance = KLY_MIN(distance, f);
    float tx = proj.m[0] != 0 ? 1.0f / fabsf(proj.m[0]) : 1.0f, ty = proj.m[5] != 0 ? 1.0f / fabsf(proj.m[5]) : 1.0f;
    /* camera-relative space from view space: the inverse of the view */
    KlyMat4 inv_view = kly_mat4_inverse(view);
    KlyVec3 lx, ly, lz;
    light_basis(sun_direction, &lx, &ly, &lz);
    const float lambda = 0.8f; /* practical split: mostly logarithmic */
    float prev = n;
    for (uint32_t c = 0; c < count; c++) {
        float t = (float)(c + 1) / (float)count;
        float split = lambda * n * powf(distance / n, t) + (1.0f - lambda) * (n + (distance - n) * t);
        out->split_far[c] = split;
        /* Bounding sphere of the slice: centred on the view axis where the
         * near and far corner distances are equal, so it only depends on
         * the projection and the split depths (not on the camera's
         * orientation) and doesn't change size as the camera turns. */
        float a = prev, b = split, k2 = tx * tx + ty * ty;
        float zc = KLY_MIN(0.5f * (a + b) * (1.0f + k2), b);
        float ra = sqrtf((zc - a) * (zc - a) + a * a * k2), rb = sqrtf((b - zc) * (b - zc) + b * b * k2);
        float radius = ceilf(fmaxf(ra, rb) * 16.0f) / 16.0f;
        KlyVec3 center = kly_mat4_mul_point(inv_view, kly_v3(0, 0, -zc));
        /* Snap the centre to whole texels of the light-space grid anchored
         * at the world origin (camera_position + camera-relative point). */
        float texel = 2.0f * radius / (float)resolution;
        double ax = camera_position.x * lx.x + camera_position.y * lx.y + camera_position.z * lx.z;
        double ay = camera_position.x * ly.x + camera_position.y * ly.y + camera_position.z * ly.z;
        double cx = (double)kly_v3_dot(center, lx) + ax, cy = (double)kly_v3_dot(center, ly) + ay;
        cx = floor(cx / texel) * texel - ax;
        cy = floor(cy / texel) * texel - ay;
        float cz = kly_v3_dot(center, lz);
        /* casters up to `reach` beyond the sphere towards the sun still cast */
        float reach = fmaxf(radius * 2.0f, 100.0f);
        KlyMat4 lv = kly_mat4_identity();
        lv.m[0] = lx.x; lv.m[4] = lx.y; lv.m[8] = lx.z; lv.m[12] = (float)-cx;
        lv.m[1] = ly.x; lv.m[5] = ly.y; lv.m[9] = ly.z; lv.m[13] = (float)-cy;
        lv.m[2] = lz.x; lv.m[6] = lz.y; lv.m[10] = lz.z; lv.m[14] = -(cz + radius + reach);
        KlyMat4 lp = kly_mat4_ortho(-radius, radius, -radius, radius, 0.0f, 2.0f * radius + reach);
        out->view_proj[c] = kly_mat4_mul(lp, lv);
        out->texel_world[c] = texel;
        prev = split;
    }
}

uint32_t render_pack_lights(const KlyRenderLight *lights, uint32_t count, RenderGpuLight *out, uint32_t *src) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < count && n < KLY_RENDER_MAX_LIGHTS; i++) {
        const KlyRenderLight *l = &lights[i];
        if (!(l->range > 0) || !(l->intensity > 0)) continue;
        KlyVec3 dir = kly_v3_len(l->direction) > 0 ? kly_v3_norm(l->direction) : kly_v3(0, -1, 0);
        float outer = l->type == KLY_LIGHT_SPOT ? KLY_CLAMP(l->outer_angle, 0.01f, 1.55f) : KLY_PI;
        float inner = l->type == KLY_LIGHT_SPOT ? KLY_CLAMP(l->inner_angle, 0.0f, outer) : KLY_PI;
        out[n] = (RenderGpuLight){
            .pos_range = { l->position.x, l->position.y, l->position.z, l->range },
            .color = { l->color.x * l->intensity, l->color.y * l->intensity, l->color.z * l->intensity },
            .type = l->type == KLY_LIGHT_SPOT ? 1u : 0u,
            .dir_cos_outer = { dir.x, dir.y, dir.z, cosf(outer) },
            .cos_inner = cosf(inner),
            .shadow_tile = -1,
        };
        src[n] = i;
        n++;
    }
    return n;
}
