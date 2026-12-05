/* Drawing water (kly/water_render.h): a copy of the lit image and depth,
 * the ocean grid and the volumes' grids, and the underwater fog, all in a
 * view's OPAQUE hook stage.
 *
 * The waves are the simulation's (kly_ocean_waves). Their phases are
 * folded with the camera's position and the time on the CPU in double
 * (k (D . camera) - omega t + phase, wrapped to a turn), so the shader
 * works in camera-relative floats however far from the origin the camera
 * is and however long the game has run. Waves fade flat with distance
 * (each over a multiple of its length), where the grid can't follow them. */
#include "kly/water_render.h"
#include "kly/log.h"
#include "kly/mem.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#define RINGS 96u
#define SEGMENTS 192u
#define INNER_SPACING 0.5f
#define BODY_GRID 32u
#define TWO_PI_D 6.283185307179586

/* shaders/water.slang WaterConsts */
typedef struct WaterConsts {
    float ocean[4];  /* level (camera-relative), inner spacing, ring growth, last ring radius */
    float grid[4];   /* rings, segments, centre x, z (camera-relative) */
    float time[4];   /* ripple time, wind x, z, wave count */
    float ripple[4]; /* camera xz wrapped for ripple noise, far distance, horizon haze distance */
    float under[4];  /* underwater: deep rgb, extinction per metre */
    float waves[KLY_OCEAN_MAX_WAVES][8];
    float look[12];
    float bodies[KLY_WATER_MAX_BODIES][20];
} WaterConsts;
_Static_assert(offsetof(WaterConsts, waves) == 80, "layout shared with shaders/water.slang");
_Static_assert(offsetof(WaterConsts, look) == 464, "layout shared with shaders/water.slang");
_Static_assert(offsetof(WaterConsts, bodies) == 512, "layout shared with shaders/water.slang");

/* shaders/water.slang WaterPush */
typedef struct WaterPush {
    uint32_t consts, view, scene, depth, body, flags, sampler, pad;
} WaterPush;
_Static_assert(sizeof(WaterPush) == 32, "layout shared with shaders/water.slang");

struct KlyWaterRenderer {
    KlyRhi *rhi;
    KlyPipeline ocean, body, copy, under;
    KlySampler clamp;
    KlyWaterRenderStats stats;
};

KlyWaterRenderer *kly_water_renderer_create(KlyRhi *rhi, KlyFormat color_format, KlyFormat depth_format) {
    KlyWaterRenderer *r = KLY_NEW(KlyWaterRenderer);
    r->rhi = rhi;
    color_format = color_format ? color_format : KLY_RENDER_HDR_FORMAT;
    depth_format = depth_format ? depth_format : KLY_FORMAT_D32_FLOAT;
    /* both sides: the surface is seen from below when the camera dives */
    r->ocean = kly_rhi_graphics_pipeline_create(rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("water.vs_ocean"), .fs = kly_shader_embedded("water.fs_water"), .cull = KLY_CULL_NONE,
        .depth_compare = KLY_COMPARE_LESS_EQUAL, .depth_write = true, .color_count = 1, .color_formats = { color_format },
        .depth_format = depth_format, .name = "ocean" });
    r->body = kly_rhi_graphics_pipeline_create(rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("water.vs_body"), .fs = kly_shader_embedded("water.fs_water"), .cull = KLY_CULL_NONE,
        .depth_compare = KLY_COMPARE_LESS_EQUAL, .depth_write = true, .color_count = 1, .color_formats = { color_format },
        .depth_format = depth_format, .name = "water volume" });
    r->copy = kly_rhi_graphics_pipeline_create(rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("water.vs_full"), .fs = kly_shader_embedded("water.fs_copy"), .cull = KLY_CULL_NONE,
        .color_count = 2, .color_formats = { color_format, KLY_FORMAT_R32_FLOAT }, .name = "water copy" });
    r->under = kly_rhi_graphics_pipeline_create(rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("water.vs_full"), .fs = kly_shader_embedded("water.fs_underwater"), .cull = KLY_CULL_NONE,
        .color_count = 1, .color_formats = { color_format }, .blend = { KLY_BLEND_PREMULTIPLIED }, .name = "underwater" });
    r->clamp = kly_rhi_sampler_create(rhi, &(KlySamplerDesc){ .address_u = KLY_ADDRESS_CLAMP, .address_v = KLY_ADDRESS_CLAMP,
                                                               .address_w = KLY_ADDRESS_CLAMP, .name = "water scene" });
    if (!r->ocean.id || !r->body.id || !r->copy.id || !r->under.id || !r->clamp.id) {
        kly_log_error("water: pipelines failed");
        kly_water_renderer_destroy(r);
        return NULL;
    }
    return r;
}

void kly_water_renderer_destroy(KlyWaterRenderer *r) {
    if (!r) return;
    KlyPipeline ps[] = { r->ocean, r->body, r->copy, r->under };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(ps); ++i)
        if (ps[i].id) kly_rhi_pipeline_destroy(r->rhi, ps[i]);
    if (r->clamp.id) kly_rhi_sampler_destroy(r->rhi, r->clamp);
    kly_free(r);
}

KlyWaterRenderStats kly_water_render_stats(const KlyWaterRenderer *r) { return r ? r->stats : (KlyWaterRenderStats){ 0 }; }

/* ---- the camera ---- */

static bool in_body(const KlyWaterBodyView *b) {
    /* camera-relative: the camera is at the origin */
    float c = cosf(b->yaw), s = sinf(b->yaw);
    float lx = -b->center.x * c - b->center.z * s, lz = b->center.x * s - b->center.z * c;
    return fabsf(lx) <= b->half_x && fabsf(lz) <= b->half_z && b->center.y > 0 && b->center.y - b->depth < 0;
}

bool kly_water_view_underwater(const KlyWaterView *v, KlyWaterLook *look) {
    if (!v) return false;
    for (uint32_t i = 0; i < v->body_count && i < KLY_WATER_MAX_BODIES; ++i)
        if (in_body(&v->bodies[i])) {
            if (look) *look = v->bodies[i].look;
            return true;
        }
    if (v->ocean) {
        double surface = v->ocean_level + kly_waves_height(&v->waves, v->time, v->camera.x, v->camera.z);
        if (v->camera.y < surface) {
            if (look) *look = v->ocean_look;
            return true;
        }
    }
    return false;
}

/* ---- passes ---- */

typedef struct SetupData {
    KlyRgBuffer consts;
    WaterConsts c;
} SetupData;

static void exec_setup(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const SetupData *d = data;
    kly_cmd_upload_buffer(cmd, kly_rg_get_buffer(ctx, d->consts), 0, &d->c, sizeof d->c);
}

typedef struct DrawData {
    KlyWaterRenderer *r;
    KlyRgBuffer consts, view;
    KlyRgTexture scene, depth;
    uint32_t mode;           /* 0 copy, 1 water, 2 underwater */
    bool ocean;
    uint32_t bodies;
    uint32_t flags;
} DrawData;

static uint32_t tex_index(KlyRhi *rhi, const KlyRgContext *ctx, KlyRgTexture t) {
    return t.id ? kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, t)) : KLY_BINDLESS_NONE;
}

static void exec_draw(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const DrawData *d = data;
    KlyRhi *rhi = kly_rg_rhi(ctx);
    WaterPush pc = { .consts = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->consts)),
                     .view = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->view)),
                     .scene = tex_index(rhi, ctx, d->scene), .depth = tex_index(rhi, ctx, d->depth),
                     .body = KLY_BINDLESS_NONE, .flags = d->flags, .sampler = kly_rhi_sampler_bindless(rhi, d->r->clamp) };
    if (d->mode != 1) {
        kly_cmd_bind_pipeline(cmd, d->mode == 0 ? d->r->copy : d->r->under);
        kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
        kly_cmd_draw(cmd, 3, 1, 0, 0);
        return;
    }
    if (d->ocean) {
        kly_cmd_bind_pipeline(cmd, d->r->ocean);
        kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
        kly_cmd_draw(cmd, RINGS * SEGMENTS * 6u, 1, 0, 0);
    }
    if (d->bodies) {
        kly_cmd_bind_pipeline(cmd, d->r->body);
        for (uint32_t i = 0; i < d->bodies; ++i) {
            pc.body = i;
            kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
            kly_cmd_draw(cmd, BODY_GRID * BODY_GRID * 6u, 1, 0, 0);
        }
    }
}

static void put_look(float *out, const KlyWaterLook *l) {
    out[0] = l->shallow_color.x, out[1] = l->shallow_color.y, out[2] = l->shallow_color.z;
    out[3] = l->clarity > 0 ? l->clarity : 6.0f;
    out[4] = l->deep_color.x, out[5] = l->deep_color.y, out[6] = l->deep_color.z;
    out[7] = l->foam;
    out[8] = l->shore_foam, out[9] = l->refraction, out[10] = l->ripples, out[11] = 0;
}

/* The ratio between neighbouring rings that puts ring RINGS - 1 at `radius`
 * when the first is INNER_SPACING out: s (q^n - 1) / (q - 1) = radius. */
static float ring_growth(float radius) {
    double lo = 1.0001, hi = 2.0;
    double n = RINGS - 1, s = INNER_SPACING;
    for (int i = 0; i < 60; ++i) {
        double q = 0.5 * (lo + hi);
        double r = s * (pow(q, n) - 1.0) / (q - 1.0);
        if (r < radius) lo = q;
        else hi = q;
    }
    return (float)(0.5 * (lo + hi));
}

static double wrap(double v, double period) {
    double m = fmod(v, period);
    return m < 0 ? m + period : m;
}

/* The far distance of a perspective projection (kly_mat4_perspective). */
static float proj_far(KlyMat4 p) {
    float d = p.m[10] + 1.0f;
    float f = fabsf(d) > 1e-9f ? p.m[14] / d : 0.0f;
    return f > 0 && isfinite(f) ? f : 4000.0f;
}

static void fill_consts(const KlyWaterView *v, float far, WaterConsts *c, uint32_t body_count, const KlyWaterLook *under) {
    memset(c, 0, sizeof *c);
    float last = far * 0.92f;
    c->ocean[0] = (float)(v->ocean_level - v->camera.y);
    c->ocean[1] = INNER_SPACING;
    c->ocean[2] = ring_growth(last);
    c->ocean[3] = last;
    /* the grid's centre snapped to the inner spacing in world space, so it
     * doesn't swim as the camera moves */
    double sx = floor(v->camera.x / INNER_SPACING) * INNER_SPACING, sz = floor(v->camera.z / INNER_SPACING) * INNER_SPACING;
    c->grid[0] = (float)RINGS; /* rows of quads; ring RINGS is the skirt at the horizon */
    c->grid[1] = (float)SEGMENTS;
    c->grid[2] = (float)(sx - v->camera.x);
    c->grid[3] = (float)(sz - v->camera.z);
    c->time[0] = (float)wrap(v->time, 2048.0);
    float wl = sqrtf(v->wind.x * v->wind.x + v->wind.z * v->wind.z);
    c->time[1] = wl > 0 ? v->wind.x : 0.0f;
    c->time[2] = wl > 0 ? v->wind.z : 0.0f;
    uint32_t n = v->ocean ? KLY_MIN(v->waves.count, KLY_OCEAN_MAX_WAVES) : 0u;
    c->time[3] = (float)n;
    /* ripple and foam noise repeats every 256 cells, at 0.5 to 4 cells a
     * metre: every octave repeats within 512 m, where the camera wraps */
    c->ripple[0] = (float)wrap(v->camera.x, 512.0);
    c->ripple[1] = (float)wrap(v->camera.z, 512.0);
    c->ripple[2] = far;
    c->ripple[3] = far * 0.45f;
    if (under) {
        c->under[0] = under->deep_color.x, c->under[1] = under->deep_color.y, c->under[2] = under->deep_color.z;
        c->under[3] = 3.0f / (under->clarity > 0 ? under->clarity : 6.0f);
    }
    for (uint32_t i = 0; i < n; ++i) {
        const KlyWave *w = &v->waves.waves[i];
        double ph = (double)w->k * ((double)w->dir_x * v->camera.x + (double)w->dir_z * v->camera.z) -
                    (double)w->omega * v->time + (double)w->phase;
        float *o = c->waves[i];
        o[0] = w->dir_x, o[1] = w->dir_z, o[2] = w->k, o[3] = w->amplitude;
        o[4] = w->steepness;
        o[5] = (float)wrap(ph, TWO_PI_D);
        /* a wave flattens out over 40 of its lengths (and inside the grid) */
        float len = w->k > 0 ? (float)(TWO_PI_D / w->k) : 1.0f;
        o[6] = KLY_MIN(len * 40.0f, last);
        o[7] = 0;
    }
    put_look(c->look, &v->ocean_look);
    for (uint32_t i = 0; i < body_count; ++i) {
        const KlyWaterBodyView *b = &v->bodies[i];
        float *o = c->bodies[i];
        o[0] = b->center.x, o[1] = b->center.y, o[2] = b->center.z, o[3] = b->half_x;
        o[4] = b->half_z, o[5] = cosf(b->yaw), o[6] = sinf(b->yaw), o[7] = b->depth;
        put_look(o + 8, &b->look);
    }
}

void kly_water_render_add(KlyRenderGraph *g, KlyWaterRenderer *r, const KlyWaterView *v, const KlyRenderHookContext *ctx,
                          const char *scope) {
    if (!g || !r || !v || !ctx || ctx->stage != KLY_RENDER_HOOK_OPAQUE || !ctx->view_constants.id || !ctx->color.id ||
        !ctx->depth.id)
        return;
    uint32_t bodies = KLY_MIN(v->body_count, KLY_WATER_MAX_BODIES);
    if (!v->ocean && !bodies) return;
    KlyWaterLook under_look;
    bool under = kly_water_view_underwater(v, &under_look);
    kly_rg_push_scope(g, scope ? scope : "water");
    SetupData sd;
    fill_consts(v, v->far > 0 ? v->far : proj_far(ctx->proj), &sd.c, bodies, under ? &under_look : NULL);
    sd.consts = kly_rg_buffer(g, "water constants", &(KlyRgBufferDesc){ sizeof(WaterConsts) });
    KlyRgPass sp = kly_rg_add_pass(g, "setup", KLY_QUEUE_GRAPHICS, exec_setup, &sd, sizeof sd);
    kly_rg_use_buffer(g, sp, sd.consts, KLY_RHI_ACCESS_TRANSFER_WRITE);

    const KlyRgTextureDesc *cd = kly_rg_texture_desc(g, ctx->color);
    uint32_t w = cd->width, h = cd->height;
    KlyRgTexture scene = kly_rg_texture(g, "water scene", &(KlyRgTextureDesc){ .format = cd->format, .width = w, .height = h });
    KlyRgTexture depth = kly_rg_texture(g, "water depth", &(KlyRgTextureDesc){ .format = KLY_FORMAT_R32_FLOAT, .width = w, .height = h });

    /* the image and depth so far */
    DrawData cp = { .r = r, .consts = sd.consts, .view = ctx->view_constants, .scene = ctx->color, .depth = ctx->depth, .mode = 0 };
    KlyRgPass p = kly_rg_add_pass(g, "copy", KLY_QUEUE_GRAPHICS, exec_draw, &cp, sizeof cp);
    kly_rg_use_buffer(g, p, sd.consts, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_use_buffer(g, p, ctx->view_constants, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_use_texture(g, p, ctx->color, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_use_texture(g, p, ctx->depth, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_color(g, p, 0, scene, KLY_LOAD_DONT_CARE, NULL);
    kly_rg_color(g, p, 1, depth, KLY_LOAD_DONT_CARE, NULL);

    /* the surfaces */
    DrawData dd = { .r = r, .consts = sd.consts, .view = ctx->view_constants, .scene = scene, .depth = depth, .mode = 1,
                    .ocean = v->ocean, .bodies = bodies, .flags = under ? 1u : 0u };
    p = kly_rg_add_pass(g, "surface", KLY_QUEUE_GRAPHICS, exec_draw, &dd, sizeof dd);
    kly_rg_use_buffer(g, p, sd.consts, KLY_RHI_ACCESS_SHADER_READ);
    const KlyRgBuffer bufs[] = { ctx->view_constants, ctx->lights, ctx->cluster_counts, ctx->cluster_indices, ctx->shadow_tiles };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(bufs); ++i)
        if (bufs[i].id) kly_rg_use_buffer(g, p, bufs[i], KLY_RHI_ACCESS_SHADER_READ);
    const KlyRgTexture texs[] = { ctx->sun_shadows, ctx->local_shadows, ctx->ao, scene, depth };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(texs); ++i)
        if (texs[i].id) kly_rg_use_texture(g, p, texs[i], KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_color(g, p, 0, ctx->color, KLY_LOAD_LOAD, NULL);
    kly_rg_depth(g, p, ctx->depth, KLY_LOAD_LOAD, 0, true);

    if (under) {
        DrawData ud = { .r = r, .consts = sd.consts, .view = ctx->view_constants, .depth = ctx->depth, .mode = 2 };
        p = kly_rg_add_pass(g, "underwater", KLY_QUEUE_GRAPHICS, exec_draw, &ud, sizeof ud);
        kly_rg_use_buffer(g, p, sd.consts, KLY_RHI_ACCESS_SHADER_READ);
        kly_rg_use_buffer(g, p, ctx->view_constants, KLY_RHI_ACCESS_SHADER_READ);
        kly_rg_use_texture(g, p, ctx->depth, KLY_RHI_ACCESS_SHADER_READ);
        kly_rg_color(g, p, 0, ctx->color, KLY_LOAD_LOAD, NULL);
    }
    kly_rg_pop_scope(g);
    r->stats.frames++;
    r->stats.bodies = bodies;
    r->stats.ocean = v->ocean;
    r->stats.underwater = under;
}
