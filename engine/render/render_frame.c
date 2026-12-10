/* View subgraphs (kly_render_add_view, see render.h for the frame
 * structure): one setup pass uploads every constant buffer of the view,
 * culling covers all zones per pass (two-phase with a view history), the
 * depth pre-pass, ambient occlusion, sun cascades and the local shadow
 * atlas, light clusters, the lit passes, volumetric fog and the transparent
 * pass; render_post.c finishes FULL views. The view's hook (terrain) is
 * called after the depth pre-pass, the sun cascades and the opaque pass.
 * Pass data carries a flexible array of zones, so a view can draw any
 * number of them. */
#include "render_internal.h"

#include <math.h>
#include <stdlib.h>

/* Presentation time and the wrapped absolute camera position (material shaders). */
static void render_view_time(RenderGpuView *gv, const KlyRenderView *v, uint32_t frame) {
    gv->time[0] = v->time_s;
    gv->time[1] = v->history && v->history->valid ? v->history->prev_time_s : v->time_s; /* animated vertex offsets */
    gv->time[2] = (float)frame;
    const double c[3] = { v->camera_position.x, v->camera_position.y, v->camera_position.z };
    for (int i = 0; i < 3; i++) gv->camera[i] = (float)(c[i] - floor(c[i] / RENDER_WORLD_WRAP) * RENDER_WORLD_WRAP);
}

static void put3(float *dst, KlyVec3 v, float w) {
    dst[0] = v.x;
    dst[1] = v.y;
    dst[2] = v.z;
    dst[3] = w;
}

/* The sky model, the fog's ambient colour and the colour grade of a view.
 * Without a model the fog scatters the hemisphere's average, as before
 * there was a sky. */
static void render_view_sky(RenderGpuView *gv, const KlyRenderView *v, const KlyRenderSettings *rs, KlyVec3 ground) {
    const KlySkyModel *m = v->sky;
    KlyVec3 fog = kly_v3_scale(kly_v3_add(v->ambient, ground), 0.5f);
    if (m) {
        put3(gv->sky_zenith, m->zenith, 1.0f);
        put3(gv->sky_horizon, m->horizon, m->haze);
        put3(gv->sky_ground, m->ground, m->sun_cos);
        put3(gv->sky_sun, m->sun_disc, m->glow_g);
        put3(gv->sky_glow, m->glow, m->cloud_coverage);
        float scale = m->cloud_scale > 0 ? m->cloud_scale : 1.0f;
        put3(gv->cloud_lit, m->cloud_lit, scale);
        put3(gv->cloud_shade, m->cloud_shade, 0.0f);
        /* drift: cloud-plane units (a kilometre up, 1.5 noise cells per
         * kilometre at scale 1) per second, wrapped at the noise's period */
        double rate = (double)m->cloud_speed / 1000.0 * 1.5 / scale * (double)v->time_s;
        double dir = (double)m->cloud_direction * (KLY_PI / 180.0);
        double ox = fmod(rate * cos(dir), 256.0), oz = fmod(rate * sin(dir), 256.0);
        gv->cloud_offset[0] = (float)(ox < 0 ? ox + 256.0 : ox);
        gv->cloud_offset[1] = (float)(oz < 0 ? oz + 256.0 : oz);
        if (m->cloud_shadows > 0) {
            /* the clouds stay over the ground: the sky follows the camera
             * (k * 0.001 cloud units per metre, as cloud_shadow) */
            double k = 1.5 / scale * 0.001;
            double cx = fmod(v->camera_position.x * k, 256.0), cz = fmod(v->camera_position.z * k, 256.0);
            gv->cloud_offset[2] = (float)(cx < 0 ? cx + 256.0 : cx);
            gv->cloud_offset[3] = (float)(cz < 0 ? cz + 256.0 : cz);
            put3(gv->sky_dir, m->sun_direction, m->cloud_shadows);
        }
        for (int i = 0; i < 9; i++) put3(gv->sky_sh[i], m->sh[i], 0.0f);
        fog = m->fog;
    }
    if (kly_v3_len2(v->fog.color) > 0) fog = v->fog.color;
    put3(gv->fog_color, fog, 0.0f);
    gv->grade_lut[0] = KLY_BINDLESS_NONE;
    const KlyRenderGrade *gr = v->grade;
    if (!gr || rs->grading == KLY_GRADING_OFF) return;
    /* white balance: warm/cool along blue-orange, tint along green-magenta,
     * normalised to keep the luminance */
    float t = KLY_CLAMP(gr->temperature, -1.0f, 1.0f), n = KLY_CLAMP(gr->tint, -1.0f, 1.0f);
    KlyVec3 wb = kly_v3(1.0f + 0.10f * t + 0.03f * n, 1.0f - 0.06f * n, 1.0f - 0.14f * t + 0.03f * n);
    float l = 0.2126f * wb.x + 0.7152f * wb.y + 0.0722f * wb.z;
    put3(gv->grade_wb, kly_v3_scale(wb, 1.0f / l), 1.0f);
    put3(gv->grade_lift, gr->lift, KLY_MAX(gr->saturation, 0.0f));
    KlyVec3 gm = gr->gamma;
    put3(gv->grade_gamma, kly_v3(1.0f / KLY_MAX(gm.x, 0.01f), 1.0f / KLY_MAX(gm.y, 0.01f), 1.0f / KLY_MAX(gm.z, 0.01f)),
         KLY_MAX(gr->contrast, 0.01f));
    bool lut = rs->grading >= KLY_GRADING_FULL && gr->lut != KLY_BINDLESS_NONE && gr->lut_size >= 2 && gr->lut_strength > 0;
    put3(gv->grade_gain, gr->gain, lut ? KLY_MIN(gr->lut_strength, 1.0f) : 0.0f);
    gv->grade_lut[0] = lut ? gr->lut : KLY_BINDLESS_NONE;
    gv->grade_lut[1] = lut ? gr->lut_size : 0;
}

typedef struct ZoneDraw {
    KlyRenderZone *z;
    float offset[3];
    float morph;         /* KlyViewZone.morph */
    float fade;          /* 1 = fully drawn */
    uint32_t draw_flags; /* DRAW_FADE_COMPLEMENT */
    uint32_t item_base, group_base;
    uint32_t passes;     /* KlyViewZone.flags (KLY_VIEW_ZONE_SHADOW_ONLY, _NO_SHADOW) */
    bool animated_only;  /* velocity pass of a still zone: only groups with animated vertex offsets */
    uint32_t placements, placement; /* KlyViewZone.placement (NONE = none) */
    bool placed;         /* KlyViewZone.placed: `place` moves the zone before offset */
    bool place_moved;    /* the placement differs from last frame's (velocity pass) */
    KlyMat4 place;
} ZoneDraw;

/* A view zone's bounds in camera-relative space (placement, then offset). */
static KlyAabb view_zone_bounds(const KlyViewZone *vz, KlyAabb b) {
    if (vz->placed && b.min.x <= b.max.x) b = kly_aabb_transform(b, vz->placement);
    return (KlyAabb){ kly_v3_add(b.min, vz->offset), kly_v3_add(b.max, vz->offset) };
}

static void zone_draw_place(KlyRenderer *r, ZoneDraw *zd, const KlyViewZone *vz) {
    zd->placement = render_placement_add(r, vz, &zd->placements);
    zd->placed = vz->placed;
    zd->place = vz->placed ? vz->placement : kly_mat4_identity();
    zd->place_moved = vz->placed && vz->has_prev_placement &&
                      memcmp(vz->prev_placement.m, vz->placement.m, sizeof vz->placement.m) != 0;
}

typedef struct SortedGroup {
    uint32_t zone, group;
} SortedGroup;

enum { MP_OPAQUE = 1, MP_BLEND = 2 };

/* A mesh pass over the view's zones. */
typedef struct MeshPass {
    KlyRenderer *r;
    uint32_t kind;  /* RP_* */
    uint32_t which; /* MP_* */
    bool culled;
    uint32_t phases;
    KlyRgBuffer commands[2], counts[2];
    KlyRgBuffer view_buf;
    uint32_t frame;
    bool sky; /* FULL lit pass: the sky after the opaque draws */
    KlyRgTexture depth; /* velocity pass: the visibility test */
    uint32_t zone_count, sorted_count;
    ZoneDraw zones[]; /* then SortedGroup[sorted_count] */
} MeshPass;

#define LOCAL_TILES 16u
#define MAX_TILES (LOCAL_TILES > KLY_RENDER_MAX_CASCADES ? LOCAL_TILES : KLY_RENDER_MAX_CASCADES)

typedef struct ShadowTile {
    KlyRect rect;
    KlyRgBuffer view_buf;
    KlyRgBuffer commands, counts; /* culled (cascades); 0 = static draws */
} ShadowTile;

typedef struct ShadowPass {
    KlyRenderer *r;
    uint32_t frame;
    uint32_t tile_count;
    ShadowTile tiles[MAX_TILES];
    uint32_t zone_count, mask_words;
    ZoneDraw zones[]; /* then uint32_t masks[tile_count][mask_words] (local tiles) */
} ShadowPass;

typedef struct CullPass {
    KlyRenderer *r;
    float view[16], planes[6][4];
    float hiz_vp[16];
    KlyRgBuffer view_buf, hiz_view_buf, commands, counts, late;
    KlyRgBuffer slots, chunks; /* each item's command, per-chunk drawn counts (packing) */
    KlyRgTexture hiz;
    uint32_t flags, phase, hiz_w, hiz_h, hiz_mips;
    float lod_scale;
    uint32_t zone_count, total_groups;
    ZoneDraw zones[];
} CullPass;

/* Constant buffers of a view, uploaded by its setup pass. View-type
 * buffers get the bindless indices of their transient resources patched in
 * at execution. */
typedef struct SetupPass {
    KlyRenderer *r;
    RenderGpuView main;
    KlyRgBuffer main_buf;
    RenderGpuView prev;         /* last frame's inputs of vertex offsets (velocity passes; prev_buf 0 = none) */
    KlyRgBuffer prev_buf;
    KlyRgBuffer lights, cluster_counts, cluster_indices, tiles;
    KlyRgTexture sun_atlas, local_atlas;
    KlyRgTexture ao;            /* -> effects[0] */
    KlyRgBuffer exposure, fog;  /* -> effects[1], effects[2] */
    bool no_metering;           /* exposure is another view's (KlyRenderView.shared_exposure) or metered later */
    uint32_t light_count, tile_count, extra_count;
    RenderGpuLight light_data[KLY_RENDER_MAX_LIGHTS];
    RenderGpuShadowTile tile_data[LOCAL_TILES];
    KlyRgBuffer extra_bufs[MAX_TILES + 2 * KLY_RENDER_MAX_CASCADES];
    float extra_vp[MAX_TILES + 2 * KLY_RENDER_MAX_CASCADES][16];
    KlyRgBuffer bodies;         /* the celestial sky's bodies (-> celestial[0]) */
    uint32_t body_count;
    RenderGpuSkyBody body_data[KLY_SKY_MAX_BODIES];
    const float *shape_src[KLY_SKY_MAX_SHAPES]; /* after the bodies (the renderer keeps them) */
    uint32_t shape_count;
} SetupPass;

/* ---- Helpers --------------------------------------------------------------------------- */

static void fill_planes(KlyMat4 vp, float planes[6][4]) {
    KlyFrustum f = kly_frustum_from_matrix(vp);
    for (int i = 0; i < 6; i++) {
        planes[i][0] = f.planes[i].n.x;
        planes[i][1] = f.planes[i].n.y;
        planes[i][2] = f.planes[i].n.z;
        planes[i][3] = f.planes[i].d;
    }
}

static void put_mat(float dst[16], KlyMat4 m) { memcpy(dst, m.m, sizeof m.m); }

static size_t zones_size(uint32_t n) { return sizeof(ZoneDraw) * n; }

static KlyRgBuffer small_buffer(KlyRenderGraph *g, const char *name, uint64_t size) {
    return kly_rg_buffer(g, name, &(KlyRgBufferDesc){ KLY_MAX(size, 16ull) });
}

/* A group's dither coverage and flags: the view zone's, or a level of
 * detail's cross-fade (kly_renderer_zone_set_materials_fade) on its
 * material. */
static float group_fade(const ZoneDraw *zd, const KlyDrawGroup *g, uint32_t *flags) {
    const KlyRenderZone *z = zd->z;
    if (flags) *flags = zd->draw_flags;
    if (zd->fade < 1.0f || !(z->materials_fade > 0) || g->material >= 64) return zd->fade;
    uint64_t bit = 1ull << g->material;
    if (z->fade_out_materials & bit) return 1.0f - z->materials_fade;
    if (z->fade_in_materials & bit) {
        if (flags) *flags |= DRAW_FADE_COMPLEMENT;
        return z->materials_fade;
    }
    return zd->fade;
}

/* Creates the pipeline variants a pass will bind (at build time, so
 * recording never creates pipelines). */
static uint32_t pass_key(uint32_t kind, const KlyDrawGroup *g, const ZoneDraw *zd) {
    if (kind == RP_MASK) return 0;
    if (kind == RP_VELOCITY) return render_pipe_key(g->pipeline_key, false) & (PK_DOUBLE_SIDED | PK_FLIP);
    uint32_t key = render_pipe_key(g->pipeline_key, group_fade(zd, g, NULL) < 1.0f && kind != RP_SHADOW);
    if (kind == RP_SHADOW) key &= PK_ALPHA_MASK; /* both faces, no dither */
    if (kind == RP_DEPTH) key &= ~(uint32_t)PK_BLEND;
    return key;
}

/* The shader-graph shader of a group's material (0 = built-in). */
static uint32_t group_shader(const KlyRenderZone *z, const KlyDrawGroup *g) {
    return z->material_shaders && g->material < z->material_count ? z->material_shaders[g->material] : 0;
}

static void ensure_pipelines(KlyRenderer *r, uint32_t kind, uint32_t which, const ZoneDraw *zones, uint32_t n) {
    for (uint32_t zi = 0; zi < n; zi++) {
        const KlyRenderZone *z = zones[zi].z;
        for (uint32_t gi = 0; gi < z->group_count; gi++) {
            const KlyDrawGroup *g = &z->cpu_groups[gi];
            bool blend = g->pipeline_key & KLY_RENDER_MATERIAL_ALPHA_BLEND;
            if (!(which & (blend ? MP_BLEND : MP_OPAQUE))) continue;
            render_draw_pipeline(r, kind, pass_key(kind, g, &zones[zi]), group_shader(z, g));
        }
    }
}

/* The celestial sky of a view: its bodies (uploaded by the setup pass),
 * stars and other suns. */
static void render_view_celestial(KlyRenderer *r, KlyRenderGraph *g, SetupPass *setup, const KlyRenderView *v, bool full) {
    RenderGpuView *gv = &setup->main;
    gv->celestial[0] = gv->star_grid[0] = KLY_BINDLESS_NONE;
    gv->shadow2[0] = 0;
    uint32_t ns = full && v->suns ? KLY_MIN(v->sun_count, KLY_RENDER_MAX_SUNS) : 0;
    for (uint32_t i = 0; i < ns; i++) {
        KlyVec3 d = kly_v3_norm(v->suns[i].direction);
        put3(gv->suns[i][0], d, 0.0f);
        put3(gv->suns[i][1], v->suns[i].color, 0.0f);
    }
    gv->celestial[2] = ns;
    const KlySkyCelestial *c = v->celestial;
    if (!c || !v->sky) return;
    gv->celestial[3] = VIEW_CEL_SKY;
    put3(gv->sky_dir, v->sky->sun_direction, gv->sky_dir[3]);
    uint32_t nb = KLY_MIN(c->body_count, KLY_SKY_MAX_BODIES);
    setup->shape_count = 0;
    for (uint32_t i = 0; i < nb; i++) {
        const KlySkyBody *b = &c->bodies[i];
        RenderGpuSkyBody *o = &setup->body_data[i];
        memset(o, 0, sizeof *o);
        put3(o->v[0], kly_v3_norm(b->direction), b->angular_radius);
        put3(o->v[1], b->color, (float)b->kind);
        o->v[2][0] = b->limb_darkening;
        o->v[2][1] = b->corona;
        o->v[2][2] = b->spots;
        o->v[2][3] = (float)(b->seed & 0xffffu);
        put3(o->v[3], b->glow, b->glow_g);
        put3(o->v[4], b->axis_x, (float)b->maria);
        put3(o->v[5], b->axis_y, 0.0f);
        memcpy(&o->v[5][3], &b->texture, 4);
        put3(o->v[6], b->axis_z, 0.0f);
        /* a shape: its radii follow the bodies (the word it starts at) */
        uint32_t shape_at = KLY_BINDLESS_NONE;
        const float *radii = b->kind == KLY_SKY_BODY_MOON && b->shape != KLY_BINDLESS_NONE ? render_sky_shape_radii(r, b->shape) : NULL;
        if (radii) {
            uint32_t k = 0;
            while (k < setup->shape_count && setup->shape_src[k] != radii) k++;
            if (k == setup->shape_count && k < KLY_SKY_MAX_SHAPES) setup->shape_src[setup->shape_count++] = radii;
            if (k < setup->shape_count)
                shape_at = (uint32_t)((sizeof(RenderGpuSkyBody) * nb + (size_t)k * RENDER_SKY_SHAPE_BYTES) / 4);
        }
        memcpy(&o->v[6][3], &shape_at, 4);
        put3(o->v[7], b->light_direction, 0.0f);
        put3(o->v[8], b->light_color, 0.0f);
        put3(o->v[9], b->light2_direction, 0.0f);
        put3(o->v[10], b->light2_color, 0.0f);
    }
    if (nb) {
        setup->body_count = nb;
        setup->bodies = small_buffer(g, "sky bodies", sizeof(RenderGpuSkyBody) * nb + (uint64_t)setup->shape_count * RENDER_SKY_SHAPE_BYTES);
    }
    gv->celestial[1] = nb;
    for (int k = 0; k < 3; k++) put3(gv->star_rot[k], c->star_rotation[k], 0.0f);
    gv->stars[0] = c->star_brightness;
    gv->stars[2] = c->twinkle;
    gv->stars[3] = (float)(c->star_seed & 0xffffu);
    if (c->stars == KLY_STARS_CATALOGUE) {
        uint32_t grid = render_star_grid(r);
        if (grid != KLY_BINDLESS_NONE) {
            gv->celestial[3] |= VIEW_CEL_CATALOGUE;
            gv->star_grid[0] = grid;
            gv->star_grid[1] = RENDER_STAR_GRID;
            gv->stars[1] = c->star_limit;
        }
    } else if (c->stars == KLY_STARS_PROCEDURAL) {
        gv->celestial[3] |= VIEW_CEL_PROCEDURAL;
        gv->stars[1] = c->star_density;
    }
}

/* ---- Setup ---------------------------------------------------------------------------- */

static void exec_setup(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const SetupPass *d = data;
    KlyRhi *rhi = kly_rg_rhi(ctx);
    RenderGpuView v = d->main;
    if (d->lights.id) {
        v.lights[0] = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->lights));
        v.lights[2] = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->cluster_counts));
        v.lights[3] = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->cluster_indices));
        kly_cmd_upload_buffer(cmd, kly_rg_get_buffer(ctx, d->lights), 0, d->light_data, sizeof(RenderGpuLight) * d->light_count);
    }
    if (d->sun_atlas.id) v.shadow[0] = kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->sun_atlas));
    if (d->bodies.id) {
        v.celestial[0] = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->bodies));
        KlyBuffer bb = kly_rg_get_buffer(ctx, d->bodies);
        kly_cmd_upload_buffer(cmd, bb, 0, d->body_data, sizeof(RenderGpuSkyBody) * d->body_count);
        for (uint32_t k = 0; k < d->shape_count; k++)
            kly_cmd_upload_buffer(cmd, bb, sizeof(RenderGpuSkyBody) * d->body_count + (uint64_t)k * RENDER_SKY_SHAPE_BYTES,
                                  d->shape_src[k], RENDER_SKY_SHAPE_BYTES);
    }
    if (d->ao.id) v.effects[0] = kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->ao));
    if (d->exposure.id) v.effects[1] = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->exposure));
    if (d->fog.id) v.effects[2] = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->fog));
    if (d->local_atlas.id) {
        v.shadow[2] = kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->local_atlas));
        v.shadow[3] = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->tiles));
        kly_cmd_upload_buffer(cmd, kly_rg_get_buffer(ctx, d->tiles), 0, d->tile_data, sizeof(RenderGpuShadowTile) * d->tile_count);
    }
    if (d->prev_buf.id) {
        v.prev[0] = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->prev_buf)) + 1u;
        kly_cmd_upload_buffer(cmd, kly_rg_get_buffer(ctx, d->prev_buf), 0, &d->prev, sizeof d->prev);
    }
    kly_cmd_upload_buffer(cmd, kly_rg_get_buffer(ctx, d->main_buf), 0, &v, sizeof v);
    /* shadow-tile views: the main view with their own matrices (vertex
     * shaders read the ViewData prefix, material shaders time and camera) */
    for (uint32_t i = 0; i < d->extra_count; i++) {
        RenderGpuView t = d->main;
        memcpy(t.vp, d->extra_vp[i], sizeof t.vp);
        KlyMat4 m;
        memcpy(m.m, d->extra_vp[i], sizeof m.m);
        fill_planes(m, t.planes);
        kly_cmd_upload_buffer(cmd, kly_rg_get_buffer(ctx, d->extra_bufs[i]), 0, &t, sizeof t);
    }
}

/* ---- Culling --------------------------------------------------------------------------- */

static void exec_cull_pass(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const CullPass *d = data;
    KlyRhi *rhi = kly_rg_rhi(ctx);
    KlyBuffer view = kly_rg_get_buffer(ctx, d->view_buf), hview = kly_rg_get_buffer(ctx, d->hiz_view_buf);
    KlyBuffer counts = kly_rg_get_buffer(ctx, d->counts);
    float head[52] = { 0 }; /* ViewData's culling prefix: vp, planes, (unused) lighting */
    memcpy(head, d->view, sizeof d->view);
    memcpy(head + 16, d->planes, sizeof d->planes);
    kly_cmd_upload_buffer(cmd, view, 0, head, sizeof head);
    kly_cmd_upload_buffer(cmd, hview, 0, d->hiz_vp, sizeof d->hiz_vp);
    kly_cmd_fill_buffer(cmd, counts, 0, UINT64_MAX, 0);
    KlyBarrier b = { .before = KLY_RHI_ACCESS_TRANSFER_WRITE, .after = KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE };
    kly_cmd_barriers(cmd, &b, 1);
    uint32_t cmds = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->slots));
    uint32_t packed = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->commands));
    uint32_t chunks = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->chunks));
    uint32_t cnts = kly_rhi_buffer_bindless(rhi, counts);
    uint32_t late = d->late.id ? kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->late)) : KLY_BINDLESS_NONE;
    uint32_t hiz = d->hiz.id ? kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->hiz)) : KLY_BINDLESS_NONE;
    /* every item's command into its slot, then each group's drawn ones
     * packed in item order, chunks of a group in parallel (shaders/
     * cull.slang: the draw order must not depend on thread timing) */
    for (int stage = 0; stage < 3; stage++) {
        if (stage) {
            KlyBarrier cb = { .before = KLY_RHI_ACCESS_COMPUTE_WRITE,
                              .after = KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE };
            kly_cmd_barriers(cmd, &cb, 1);
        }
        kly_cmd_bind_pipeline(cmd, stage == 0 ? d->r->cull : stage == 1 ? d->r->cull_count : d->r->cull_compact);
        for (uint32_t zi = 0; zi < d->zone_count; zi++) {
            const ZoneDraw *zd = &d->zones[zi];
            const KlyRenderZone *z = zd->z;
            if (!z->item_count) continue;
            CullPush pc = {
                .view = kly_rhi_buffer_bindless(rhi, view),
                .items = kly_rhi_buffer_bindless(rhi, z->items),
                .clusters = kly_rhi_buffer_bindless(rhi, z->clusters),
                .instances = kly_rhi_buffer_bindless(rhi, render_zone_instances(z, rhi)),
                .item_groups = kly_rhi_buffer_bindless(rhi, z->item_groups),
                .groups = kly_rhi_buffer_bindless(rhi, z->groups),
                .commands = cmds,
                .counts = cnts,
                .item_count = z->item_count,
                .flags = d->hiz.id ? d->flags : d->flags & ~(uint32_t)KLY_CULL_HIZ,
                .hiz = hiz,
                .hiz_mips = d->hiz_mips,
                .zone_offset = { zd->offset[0], zd->offset[1], zd->offset[2] },
                .hiz_width = d->hiz_w,
                .hiz_height = d->hiz_h,
                .item_base = zd->item_base,
                .group_base = zd->group_base,
                .late = late,
                .phase = d->phase,
                .hiz_view = kly_rhi_buffer_bindless(rhi, hview),
                .item_lods = z->item_lods.id ? kly_rhi_buffer_bindless(rhi, z->item_lods) : KLY_BINDLESS_NONE,
                .lod_groups =
                    z->lod_groups.id ? kly_rhi_buffer_bindless(rhi, z->lod_groups) : KLY_BINDLESS_NONE,
                .lod_scale = d->lod_scale,
                .placements = zd->placements,
                .placement = zd->placement,
                .packed = packed,
                .chunks = chunks,
            };
            kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
            if (stage) kly_cmd_dispatch(cmd, KLY_MAX(z->cull_chunks, 1u), z->group_count, 1);
            else kly_cmd_dispatch(cmd, (z->item_count + 63) / 64, 1, 1);
        }
    }
}

typedef struct CullDesc {
    KlyMat4 vp, hiz_vp;
    uint32_t flags, phase;
    KlyRgTexture hiz;
    uint32_t hiz_w, hiz_h, hiz_mips;
    KlyRgBuffer late; /* phase 1 writes it, phase 2 reads it */
    float lod_scale;  /* mesh LOD selection (the main camera's, for every pass of the view) */
} CullDesc;

static KlyCullOutputs add_cull_pass(KlyRenderGraph *g, KlyRenderer *r, const ZoneDraw *zones, uint32_t n,
                                    uint32_t total_items, uint32_t total_groups, const CullDesc *cd, const char *name) {
    size_t size = sizeof(CullPass) + zones_size(n);
    CullPass *d = kly_alloc(size);
    memset(d, 0, sizeof *d);
    d->r = r;
    put_mat(d->view, cd->vp);
    fill_planes(cd->vp, d->planes);
    put_mat(d->hiz_vp, cd->hiz_vp);
    d->view_buf = small_buffer(g, "cull view", sizeof(float) * 52);
    d->hiz_view_buf = small_buffer(g, "hiz view", 64);
    d->commands = small_buffer(g, "commands", (uint64_t)total_items * sizeof(KlyDrawIndexedIndirect));
    d->counts = small_buffer(g, "counts", (uint64_t)total_groups * 4);
    d->slots = small_buffer(g, "cull slots", (uint64_t)total_items * sizeof(KlyDrawIndexedIndirect));
    d->chunks = small_buffer(g, "cull chunks", (uint64_t)total_items * 4);
    d->late = cd->late;
    d->hiz = cd->hiz;
    d->flags = cd->flags;
    d->phase = cd->phase;
    d->hiz_w = cd->hiz_w;
    d->hiz_h = cd->hiz_h;
    d->hiz_mips = cd->hiz_mips;
    d->lod_scale = cd->lod_scale;
    d->zone_count = n;
    d->total_groups = total_groups;
    memcpy(d->zones, zones, zones_size(n));
    KlyRgPass p = kly_rg_add_pass(g, name, KLY_QUEUE_COMPUTE, exec_cull_pass, d, size);
    kly_rg_use_buffer(g, p, d->view_buf, KLY_RHI_ACCESS_TRANSFER_WRITE | KLY_RHI_ACCESS_COMPUTE_READ);
    kly_rg_use_buffer(g, p, d->hiz_view_buf, KLY_RHI_ACCESS_TRANSFER_WRITE | KLY_RHI_ACCESS_COMPUTE_READ);
    kly_rg_use_buffer(g, p, d->counts, KLY_RHI_ACCESS_TRANSFER_WRITE | KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE);
    kly_rg_use_buffer(g, p, d->commands, KLY_RHI_ACCESS_COMPUTE_WRITE);
    kly_rg_use_buffer(g, p, d->slots, KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE);
    kly_rg_use_buffer(g, p, d->chunks, KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE);
    if (cd->late.id)
        kly_rg_use_buffer(g, p, cd->late, cd->phase == 2 ? KLY_RHI_ACCESS_COMPUTE_READ : KLY_RHI_ACCESS_COMPUTE_WRITE);
    if (cd->hiz.id) kly_rg_use_texture(g, p, cd->hiz, KLY_RHI_ACCESS_COMPUTE_READ);
    KlyCullOutputs out = { d->commands, d->counts };
    kly_free(d);
    return out;
}

/* ---- Mesh passes ------------------------------------------------------------------------ */

typedef struct Binder {
    KlyCmd *cmd;
    KlyRhi *rhi;
    KlyRenderer *r;
    uint32_t kind;
    int64_t bound_key; /* (shader << 8) | pipeline key, -1 = none */
    const KlyRenderZone *bound_zone;
    uint32_t depth;    /* velocity pass: depth texture index */
    uint32_t textures; /* residency table */
} Binder;

/* One draw group of one zone, with the given command sets (culled) or the
 * zone's static commands. */
static void draw_group(Binder *b, const ZoneDraw *zd, uint32_t gi, uint32_t view, uint32_t frame, const KlyBuffer *cmds,
                       const KlyBuffer *counts, uint32_t phases) {
    const KlyRenderZone *z = zd->z;
    const KlyDrawGroup *g = &z->cpu_groups[gi];
    if (!g->item_count && !g->draw_count) return;
    if (g->material < 64 && (z->hidden_materials >> g->material) & 1u) return; /* dropped (a level of detail) */
    /* shadow-only zones cast but aren't seen; others can opt out of casting */
    if ((zd->passes & KLY_VIEW_ZONE_SHADOW_ONLY) && b->kind != RP_SHADOW) return;
    if ((zd->passes & KLY_VIEW_ZONE_NO_SHADOW) && b->kind == RP_SHADOW) return;
    if (b->bound_zone != z) {
        kly_cmd_bind_index_buffer(b->cmd, z->indices, 0, false);
        b->bound_zone = z;
    }
    uint32_t key = pass_key(b->kind, g, zd), shader = group_shader(z, g), gflags;
    float gfade = group_fade(zd, g, &gflags);
    int64_t bound = ((int64_t)shader << 8) | key;
    if (bound != b->bound_key) {
        kly_cmd_bind_pipeline(b->cmd, render_draw_pipeline(b->r, b->kind, key, shader));
        b->bound_key = bound;
    }
    DrawPush pc = {
        .view = view,
        .vertices = kly_rhi_buffer_bindless(b->rhi, z->vertices),
        .instances = kly_rhi_buffer_bindless(b->rhi, render_zone_instances(z, b->rhi)),
        .materials = kly_rhi_buffer_bindless(b->rhi, z->materials),
        .material = g->material,
        .sampler = kly_rhi_sampler_bindless(b->rhi, b->r->linear),
        .fade = b->kind == RP_SHADOW ? 1.0f : gfade,
        .draw_flags = gflags,
        .zone_offset = { zd->offset[0], zd->offset[1], zd->offset[2] },
        .frame = frame,
        .prev_instances = b->kind == RP_VELOCITY ? render_zone_prev_instances(z, b->rhi) : KLY_BINDLESS_NONE,
        .prev_positions = b->kind == RP_VELOCITY && z->prev_positions.id ? kly_rhi_buffer_bindless(b->rhi, z->prev_positions)
                                                                         : KLY_BINDLESS_NONE,
        .depth = b->depth,
        .textures = b->textures,
        .morph = z->morph.id && zd->morph > 0 ? kly_rhi_buffer_bindless(b->rhi, z->morph) : KLY_BINDLESS_NONE,
        .morph_t = zd->morph,
        .attrs = z->attrs.id ? kly_rhi_buffer_bindless(b->rhi, z->attrs) : KLY_BINDLESS_NONE,
        .layer = KLY_BINDLESS_NONE,
        .placements = zd->placements,
        .placement = zd->placement,
    };
    kly_cmd_push_constants(b->cmd, &pc, sizeof pc, 0);
    if (!phases) {
        kly_cmd_draw_indexed_indirect_count(b->cmd, z->draws, (uint64_t)g->first_draw * sizeof(KlyDrawIndexedIndirect),
                                            z->draw_counts, (uint64_t)gi * 4, g->draw_count, sizeof(KlyDrawIndexedIndirect));
        return;
    }
    for (uint32_t ph = 0; ph < phases; ph++) {
        kly_cmd_draw_indexed_indirect_count(b->cmd, cmds[ph],
                                            (uint64_t)(zd->item_base + g->first_item) * sizeof(KlyDrawIndexedIndirect),
                                            counts[ph], (uint64_t)(zd->group_base + gi) * 4, g->item_count,
                                            sizeof(KlyDrawIndexedIndirect));
    }
}

static void exec_mesh(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const MeshPass *d = data;
    KlyRhi *rhi = kly_rg_rhi(ctx);
    uint32_t view = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->view_buf));
    KlyBuffer cmds[2] = { { 0 }, { 0 } }, counts[2] = { { 0 }, { 0 } };
    uint32_t phases = d->culled ? d->phases : 0;
    for (uint32_t p = 0; p < phases; p++) {
        cmds[p] = kly_rg_get_buffer(ctx, d->commands[p]);
        counts[p] = kly_rg_get_buffer(ctx, d->counts[p]);
    }
    Binder b = { cmd, rhi, d->r, d->kind, -1, NULL,
                 d->depth.id ? kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->depth)) : KLY_BINDLESS_NONE,
                 render_stream_table(d->r) };
    if (d->which & MP_OPAQUE) {
        for (uint32_t zi = 0; zi < d->zone_count; zi++) {
            const ZoneDraw *zd = &d->zones[zi];
            for (uint32_t gi = 0; gi < zd->z->group_count; gi++) {
                if (zd->z->cpu_groups[gi].pipeline_key & KLY_RENDER_MATERIAL_ALPHA_BLEND) continue;
                if (zd->animated_only && !render_shader_animated(d->r, group_shader(zd->z, &zd->z->cpu_groups[gi]))) continue;
                draw_group(&b, zd, gi, view, d->frame, cmds, counts, phases);
            }
        }
    }
    if (d->sky) {
        kly_cmd_bind_pipeline(cmd, d->r->sky);
        PostPush pc = { .view = view, .sampler = kly_rhi_sampler_bindless(rhi, d->r->linear_clamp) };
        kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
        kly_cmd_draw(cmd, 3, 1, 0, 0);
        b.bound_key = -1;
    }
    if (d->which & MP_BLEND) {
        const SortedGroup *sorted = (const SortedGroup *)(d->zones + d->zone_count);
        for (uint32_t i = 0; i < d->sorted_count; i++)
            draw_group(&b, &d->zones[sorted[i].zone], sorted[i].group, view, d->frame, cmds, counts, phases);
    }
}

typedef struct SortKey {
    float dist;
    uint32_t zone, group;
} SortKey;

static int sort_far_first(const void *pa, const void *pb) {
    const SortKey *a = pa, *b = pb;
    if (a->dist != b->dist) return a->dist > b->dist ? -1 : 1;
    if (a->zone != b->zone) return a->zone < b->zone ? -1 : 1;
    return a->group < b->group ? -1 : a->group > b->group;
}

/* Transparent groups back to front by the distance of their bounds' centre
 * from the eye (ties: zone, then group, so the order is deterministic). */
static uint32_t sort_blend(const ZoneDraw *zones, uint32_t n, KlyVec3 eye, SortedGroup **out) {
    KlyVec(SortKey) keys = { 0 };
    for (uint32_t zi = 0; zi < n; zi++) {
        const KlyRenderZone *z = zones[zi].z;
        for (uint32_t gi = 0; gi < z->group_count; gi++) {
            if (!(z->cpu_groups[gi].pipeline_key & KLY_RENDER_MATERIAL_ALPHA_BLEND)) continue;
            KlyVec3 c = kly_aabb_center(z->group_bounds[gi]);
            if (zones[zi].placed) c = kly_mat4_mul_point(zones[zi].place, c); /* a placed copy sorts where it is drawn */
            c = kly_v3_add(c, kly_v3(zones[zi].offset[0], zones[zi].offset[1], zones[zi].offset[2]));
            kly_vec_push(&keys, ((SortKey){ kly_v3_dist(c, eye), zi, gi }));
        }
    }
    if (keys.len) qsort(keys.data, keys.len, sizeof(SortKey), sort_far_first);
    *out = KLY_NEW_ARRAY(SortedGroup, keys.len ? keys.len : 1);
    for (uint32_t i = 0; i < keys.len; i++) (*out)[i] = (SortedGroup){ keys.data[i].zone, keys.data[i].group };
    uint32_t count = keys.len;
    kly_vec_free(&keys);
    return count;
}

typedef struct MeshDesc {
    uint32_t kind, which;
    bool culled, sky;
    uint32_t phases;
    KlyCullOutputs cull[2];
    KlyRgBuffer view_buf;
    uint32_t frame;
    const SortedGroup *sorted;
    uint32_t sorted_count;
    KlyRgTexture depth; /* velocity pass */
} MeshDesc;

static KlyRgPass add_mesh_pass(KlyRenderGraph *g, KlyRenderer *r, const char *name, const ZoneDraw *zones, uint32_t n,
                               const MeshDesc *md) {
    ensure_pipelines(r, md->kind, md->which, zones, n);
    size_t size = sizeof(MeshPass) + zones_size(n) + sizeof(SortedGroup) * md->sorted_count;
    MeshPass *d = kly_alloc(size);
    memset(d, 0, sizeof *d);
    d->r = r;
    d->kind = md->kind;
    d->which = md->which;
    d->culled = md->culled;
    d->phases = md->phases;
    d->view_buf = md->view_buf;
    d->frame = md->frame;
    d->sky = md->sky;
    d->depth = md->depth;
    d->zone_count = n;
    d->sorted_count = md->sorted_count;
    for (uint32_t p = 0; p < md->phases; p++) {
        d->commands[p] = md->cull[p].commands;
        d->counts[p] = md->cull[p].counts;
    }
    memcpy(d->zones, zones, zones_size(n));
    if (md->sorted_count) memcpy(d->zones + n, md->sorted, sizeof(SortedGroup) * md->sorted_count);
    KlyRgPass p = kly_rg_add_pass(g, name, KLY_QUEUE_GRAPHICS, exec_mesh, d, size);
    kly_free(d);
    kly_rg_use_buffer(g, p, md->view_buf, KLY_RHI_ACCESS_SHADER_READ);
    for (uint32_t ph = 0; ph < md->phases && md->culled; ph++) {
        kly_rg_use_buffer(g, p, md->cull[ph].commands, KLY_RHI_ACCESS_INDIRECT);
        kly_rg_use_buffer(g, p, md->cull[ph].counts, KLY_RHI_ACCESS_INDIRECT);
    }
    return p;
}

/* ---- Shadows ---------------------------------------------------------------------------------- */

static void exec_shadow(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const ShadowPass *d = data;
    KlyRhi *rhi = kly_rg_rhi(ctx);
    const uint32_t *masks = (const uint32_t *)(d->zones + d->zone_count);
    for (uint32_t t = 0; t < d->tile_count; t++) {
        const ShadowTile *st = &d->tiles[t];
        kly_cmd_set_viewport(cmd, (float)st->rect.x, (float)st->rect.y, (float)st->rect.width, (float)st->rect.height, 0, 1);
        kly_cmd_set_scissor(cmd, st->rect);
        uint32_t view = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, st->view_buf));
        KlyBuffer cmds = kly_rg_get_buffer(ctx, st->commands), counts = kly_rg_get_buffer(ctx, st->counts);
        uint32_t phases = st->commands.id ? 1 : 0;
        Binder b = { cmd, rhi, d->r, RP_SHADOW, -1, NULL, KLY_BINDLESS_NONE, render_stream_table(d->r) };
        for (uint32_t zi = 0; zi < d->zone_count; zi++) {
            if (d->mask_words && !(masks[t * d->mask_words + zi / 32] & (1u << (zi % 32)))) continue;
            const ZoneDraw *zd = &d->zones[zi];
            for (uint32_t gi = 0; gi < zd->z->group_count; gi++) {
                if (zd->z->cpu_groups[gi].pipeline_key & KLY_RENDER_MATERIAL_ALPHA_BLEND) continue;
                draw_group(&b, zd, gi, view, d->frame, &cmds, &counts, phases);
            }
        }
    }
}

static KlyRgPass add_shadow_pass(KlyRenderGraph *g, KlyRenderer *r, const char *name, KlyRgTexture atlas,
                                 const ZoneDraw *zones, uint32_t n, const ShadowTile *tiles, uint32_t tile_count,
                                 const uint32_t *masks, uint32_t mask_words, uint32_t frame) {
    ensure_pipelines(r, RP_SHADOW, MP_OPAQUE, zones, n);
    size_t size = sizeof(ShadowPass) + zones_size(n) + sizeof(uint32_t) * tile_count * mask_words;
    ShadowPass *d = kly_alloc(size);
    memset(d, 0, sizeof *d);
    d->r = r;
    d->frame = frame;
    d->tile_count = tile_count;
    memcpy(d->tiles, tiles, sizeof(ShadowTile) * tile_count);
    d->zone_count = n;
    d->mask_words = mask_words;
    memcpy(d->zones, zones, zones_size(n));
    if (mask_words) memcpy(d->zones + n, masks, sizeof(uint32_t) * tile_count * mask_words);
    KlyRgPass p = kly_rg_add_pass(g, name, KLY_QUEUE_GRAPHICS, exec_shadow, d, size);
    kly_free(d);
    kly_rg_depth(g, p, atlas, KLY_LOAD_CLEAR, 1.0f, true);
    for (uint32_t t = 0; t < tile_count; t++) {
        kly_rg_use_buffer(g, p, tiles[t].view_buf, KLY_RHI_ACCESS_SHADER_READ);
        if (tiles[t].commands.id) {
            kly_rg_use_buffer(g, p, tiles[t].commands, KLY_RHI_ACCESS_INDIRECT);
            kly_rg_use_buffer(g, p, tiles[t].counts, KLY_RHI_ACCESS_INDIRECT);
        }
    }
    return p;
}

/* ---- Light clusters ------------------------------------------------------------------------------ */

typedef struct ClusterPass {
    KlyRenderer *r;
    KlyRgBuffer view_buf;
    uint32_t total;
} ClusterPass;

static void exec_clusters(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const ClusterPass *d = data;
    uint32_t pc[4] = { kly_rhi_buffer_bindless(kly_rg_rhi(ctx), kly_rg_get_buffer(ctx, d->view_buf)), 0, 0, 0 };
    kly_cmd_bind_pipeline(cmd, d->r->clusters);
    kly_cmd_push_constants(cmd, pc, sizeof pc, 0);
    kly_cmd_dispatch(cmd, (d->total + 63) / 64, 1, 1);
}

/* ---- The view ------------------------------------------------------------------------------------- */

static KlyMat4 translate(KlyVec3 t) { return kly_mat4_translate(t); }

static float srgb_to_linear(float c) {
    c = KLY_CLAMP(c, 0.0f, 1.0f);
    return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
}

static bool history_textures(KlyRenderer *r, KlyViewHistory *h, uint32_t w, uint32_t hh, bool taa, bool hiz) {
    if (h->width != w || h->height != hh) {
        kly_rhi_texture_destroy(r->rhi, h->taa[0]);
        kly_rhi_texture_destroy(r->rhi, h->taa[1]);
        kly_rhi_texture_destroy(r->rhi, h->hiz);
        h->taa[0] = h->taa[1] = h->hiz = (KlyTexture){ 0 };
        h->width = w;
        h->height = hh;
        kly_view_history_reset(h);
    }
    if (taa && !h->taa[0].id) {
        for (int i = 0; i < 2; i++)
            h->taa[i] = kly_rhi_texture_create(r->rhi, &(KlyTextureDesc){ .format = RENDER_HDR_FORMAT, .width = w, .height = hh,
                                                                          .usage = KLY_TEXTURE_SAMPLED | KLY_TEXTURE_COLOR_TARGET,
                                                                          .name = "taa history" });
        h->taa_valid = false;
    }
    if (hiz && !h->hiz.id) {
        h->hiz_w = w;
        h->hiz_h = hh;
        h->hiz_mips = KLY_MIN(kly_hiz_mip_count(w, hh), 16u);
        h->hiz = kly_rhi_texture_create(r->rhi, &(KlyTextureDesc){ .format = KLY_FORMAT_R32_FLOAT, .width = w, .height = hh,
                                                                   .mip_levels = h->hiz_mips,
                                                                   .usage = KLY_TEXTURE_SAMPLED | KLY_TEXTURE_STORAGE,
                                                                   .name = "hiz history" });
        h->hiz_valid = false;
    }
    return (!taa || h->taa[0].id) && (!hiz || h->hiz.id);
}

static bool history_exposure(KlyRenderer *r, KlyViewHistory *h) {
    if (h->exposure.id) return true;
    h->exposure = kly_rhi_buffer_create(r->rhi, &(KlyBufferDesc){ .size = sizeof(RenderExposure), .usage = KLY_BUFFER_STORAGE,
                                                                  .name = "exposure" });
    RenderExposure zero = { 0 };
    if (!h->exposure.id || !kly_rhi_upload_buffer_now(r->rhi, h->exposure, 0, &zero, sizeof zero)) return false;
    h->exposure_valid = false;
    return true;
}

static void exec_nothing(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    (void)cmd, (void)ctx, (void)data; /* the attachment's clear is the work */
}

/* Calls the view's hook (and declares nothing itself: the hook's passes do). */
static void call_hook(const KlyRenderView *v, KlyRenderGraph *g, const KlyRenderHookContext *ctx) {
    if (v->hook) v->hook(v->hook_user, g, ctx);
}

/* Reads of the textures the view's materials sample (world-space panels)
 * and of the light probes' data. */
static void use_material_textures(KlyRenderGraph *g, KlyRgPass p, const KlyRenderView *v) {
    for (uint32_t i = 0; i < v->material_texture_count; i++)
        if (v->material_textures[i].id) kly_rg_use_texture(g, p, v->material_textures[i], KLY_RHI_ACCESS_SHADER_READ);
    if (v->probes && v->path == KLY_RENDER_PATH_FULL) {
        for (uint32_t i = 0; i < v->probes->buffer_count; i++)
            if (v->probes->buffers[i].id) kly_rg_use_buffer(g, p, v->probes->buffers[i], KLY_RHI_ACCESS_SHADER_READ);
        for (uint32_t i = 0; i < v->probes->texture_count; i++)
            if (v->probes->textures[i].id) kly_rg_use_texture(g, p, v->probes->textures[i], KLY_RHI_ACCESS_SHADER_READ);
    }
}

KlyViewOutputs kly_render_add_view(KlyRenderGraph *g, KlyRenderer *r, const KlyRenderView *v, const char *scope) {
    KlyViewOutputs out = { 0 };
    kly_rg_push_scope(g, scope ? scope : "view");
    render_stream_update(r, g); /* streamed textures: once per frame, then every view waits for them */
    render_zone_uploads_flush(r, g); /* async zone uploads staged since the last frame */
    const KlyRenderSettings *rs = &r->settings;
    bool full = v->path == KLY_RENDER_PATH_FULL;
    bool reduced = (v->flags & KLY_VIEW_REDUCED) != 0;
    KlyViewHistory *h = v->history;
    uint32_t w = KLY_MAX(v->width, 1u), hh = KLY_MAX(v->height, 1u);

    /* ---- zones ---- */
    ZoneDraw *zones = KLY_NEW_ARRAY(ZoneDraw, v->zone_count ? v->zone_count : 1);
    uint32_t n = 0, total_items = 0, total_groups = 0;
    for (uint32_t i = 0; i < v->zone_count; i++) {
        const KlyViewZone *vz = &v->zones[i];
        if (!vz->zone || !vz->zone->group_count || !render_zone_ready(r, vz->zone, g)) continue; /* not on the GPU yet */
        if (rs->view_distance > 0) { /* render.view_distance: the zone's nearest point (the camera is at the origin) */
            KlyAabb b = view_zone_bounds(vz, vz->zone->bounds);
            KlyVec3 lo = b.min, hi = b.max;
            KlyVec3 q = kly_v3(KLY_CLAMP(0.0f, lo.x, hi.x), KLY_CLAMP(0.0f, lo.y, hi.y), KLY_CLAMP(0.0f, lo.z, hi.z));
            if (kly_v3_len(q) > rs->view_distance) continue;
        }
        render_zone_motion_sync(vz->zone); /* moving zones: this frame's instance buffers */
        if (r->streaming) { /* texture need: the zone's size on screen */
            KlyAabb b = view_zone_bounds(vz, vz->zone->bounds);
            KlyVec3 c = kly_aabb_center(b);
            float rad = 0.5f * kly_v3_len(kly_v3_sub(b.max, b.min));
            float d = KLY_MAX(kly_v3_len(c) - rad, 0.25f);
            render_stream_need(r, vz->zone, 2.0f * rad * fabsf(v->proj.m[5]) * 0.5f * (float)KLY_MAX(v->height, 1u) / d);
        }
        float fade = vz->fade > 0 ? KLY_MIN(vz->fade, 1.0f) : 1.0f;
        zones[n] = (ZoneDraw){ .z = vz->zone, .offset = { vz->offset.x, vz->offset.y, vz->offset.z },
                               .morph = KLY_CLAMP(vz->morph, 0.0f, 1.0f), .fade = fade,
                               .draw_flags = vz->fade_complement && fade < 1.0f ? DRAW_FADE_COMPLEMENT : 0,
                               .item_base = total_items, .group_base = total_groups, .passes = vz->flags };
        zone_draw_place(r, &zones[n], vz);
        total_items += vz->zone->item_count;
        total_groups += vz->zone->group_count;
        n++;
    }

    /* ---- temporal state and matrices ---- */
    bool want_taa = full && h && rs->aa == KLY_AA_TAA && !(v->flags & KLY_VIEW_NO_AA);
    /* temporal upscaling replaces TAA: jittered frames, accumulated at the output size */
    bool temporal_up = full && h && !(v->flags & KLY_VIEW_NO_AA) && kly_render_temporal_upscaling(r);
    bool culled = v->cull_flags != 0 && n > 0;
    bool want_hiz = culled && (v->cull_flags & KLY_CULL_HIZ) && h;
    if (h && !history_textures(r, h, w, hh, want_taa, want_hiz)) {
        want_taa = false;
        want_hiz = false;
    }
    uint32_t frame = h ? h->sequence : (uint32_t)r->frame;
    /* AO and fog noise rotates per frame only under TAA (which averages it); otherwise it holds still */
    uint32_t noise_frame = want_taa || temporal_up ? frame : 0u;
    r->frame++;
    KlyVec2 jit_px = want_taa || temporal_up ? kly_render_jitter(frame) : kly_v2(0, 0);
    KlyVec2 jit = kly_v2(jit_px.x * 2.0f / (float)w, jit_px.y * 2.0f / (float)hh);
    KlyMat4 proj_jit = render_jitter_proj(v->proj, jit.x, jit.y);
    KlyMat4 vp = kly_mat4_mul(proj_jit, v->view), vp_unjit = kly_mat4_mul(v->proj, v->view);
    bool have_prev = h && h->valid;
    KlyMat4 motion = translate(v->camera_motion);
    KlyMat4 prev_unjit = have_prev ? kly_mat4_mul(h->prev_vp_unjit, motion) : vp_unjit;
    KlyMat4 prev_jit = have_prev ? kly_mat4_mul(h->prev_vp_jit, motion) : vp;
    bool two_phase = want_hiz && h->hiz_valid && have_prev;

    /* ---- view constants ---- */
    SetupPass *setup = KLY_NEW(SetupPass);
    setup->r = r;
    RenderGpuView *gv = &setup->main;
    put_mat(gv->vp, vp);
    fill_planes(vp, gv->planes);
    KlyVec3 sd = kly_v3_norm(v->sun_direction);
    memcpy(gv->sun_dir, &sd, sizeof sd);
    memcpy(gv->sun_color, &v->sun_color, sizeof v->sun_color);
    memcpy(gv->ambient, &v->ambient, sizeof v->ambient);
    KlyVec3 ground = kly_v3_len2(v->ground_ambient) > 0 ? v->ground_ambient : kly_v3_scale(v->ambient, 0.4f);
    memcpy(gv->ground, &ground, sizeof ground);
    float exposure = (v->exposure > 0 ? v->exposure : 1.0f) * rs->brightness;
    gv->ground[3] = exposure;
    put_mat(gv->view, v->view);
    put_mat(gv->inv_proj, kly_mat4_inverse(proj_jit));
    put_mat(gv->unjit_vp, vp_unjit);
    put_mat(gv->prev_vp, prev_unjit);
    put_mat(gv->inv_unjit_vp, kly_mat4_inverse(vp_unjit));
    gv->screen[0] = (float)w;
    gv->screen[1] = (float)hh;
    gv->screen[2] = 1.0f / (float)w;
    gv->screen[3] = 1.0f / (float)hh;
    gv->jitter[0] = jit.x;
    gv->jitter[1] = jit.y;
    gv->jitter[2] = h ? h->prev_jitter_ndc.x : 0;
    gv->jitter[3] = h ? h->prev_jitter_ndc.y : 0;
    gv->misc[0] = frame;
    gv->misc[1] = kly_rhi_sampler_bindless(r->rhi, r->linear_clamp);
    gv->misc[2] = kly_rhi_sampler_bindless(r->rhi, r->point_clamp);
    gv->sky[0] = srgb_to_linear(v->clear_color.x) * 1.4f;
    gv->sky[1] = srgb_to_linear(v->clear_color.y) * 1.4f;
    gv->sky[2] = srgb_to_linear(v->clear_color.z) * 1.4f;
    memcpy(gv->clear, &v->clear_color, sizeof gv->clear);
    render_view_sky(gv, v, rs, ground);
    gv->probes[0] = full && v->probes ? v->probes->table : KLY_BINDLESS_NONE;
    gv->probes[1] = full && v->probes ? KLY_MIN(v->probes->grid_count, KLY_PROBE_MAX_GRIDS) : 0;
    gv->probes[2] = full && v->probes ? KLY_MIN(v->probes->reflection_count, KLY_PROBE_MAX_REFLECTIONS) : 0;
    if (full && v->probes) memcpy(gv->probe_origin, &v->probes->origin, sizeof v->probes->origin);
    render_view_celestial(r, g, setup, v, full);
    KlyVec3 eye = kly_mat4_mul_point(kly_mat4_inverse(v->view), kly_v3(0, 0, 0));
    memcpy(gv->eye, &eye, sizeof eye);
    render_view_time(gv, v, frame);
    gv->time[3] = want_taa || temporal_up ? 1.0f : 0.0f; /* temporal AA: dithered alpha masks (KLY_RENDER_MATERIAL_ALPHA_DITHER) */
    gv->shadow[0] = gv->shadow[2] = gv->shadow[3] = KLY_BINDLESS_NONE;
    gv->lights[0] = gv->lights[2] = gv->lights[3] = KLY_BINDLESS_NONE;
    float znear, zfar;
    render_proj_planes(v->proj, &znear, &zfar);

    /* lights and clusters */
    uint32_t light_src[KLY_RENDER_MAX_LIGHTS];
    uint32_t nl = full && v->lights ? render_pack_lights(v->lights, v->light_count, setup->light_data, light_src) : 0;
    setup->light_count = nl;
    uint32_t tiles_x = (w + 63) / 64, tiles_y = (hh + 63) / 64, slices = 16;
    if (nl) {
        float cfar = KLY_MIN(zfar, 1000.0f), cnear = KLY_MAX(znear, 0.05f);
        float scale = (float)slices / logf(cfar / cnear);
        gv->cluster_z[0] = cnear;
        gv->cluster_z[1] = zfar;
        gv->cluster_z[2] = scale;
        gv->cluster_z[3] = logf(cnear) * scale;
        gv->cluster_dims[0] = tiles_x;
        gv->cluster_dims[1] = tiles_y;
        gv->cluster_dims[2] = slices;
        gv->cluster_dims[3] = 64;
        gv->lights[1] = nl;
        setup->lights = small_buffer(g, "lights", sizeof(RenderGpuLight) * nl);
        uint32_t clusters = tiles_x * tiles_y * slices;
        setup->cluster_counts = small_buffer(g, "cluster counts", (uint64_t)clusters * 4);
        setup->cluster_indices = small_buffer(g, "cluster lights", (uint64_t)clusters * 32 * 4);
    }

    /* sun cascades: a reduced view with shared cascades samples the other
     * view's atlas instead of rendering its own */
    bool sun_lit = full && !(v->flags & KLY_VIEW_NO_SHADOWS) && kly_v3_len2(v->sun_color) > 0;
    const KlyRenderSharedShadows *shared = reduced && sun_lit && v->shared_shadows && v->shared_shadows->atlas.id &&
                                                   v->shared_shadows->cascades.count ? v->shared_shadows : NULL;
    bool shadows = sun_lit && rs->shadow_quality > 0 && (n > 0 || v->hook) && !shared;
    uint32_t res = render_shadow_resolution(rs->shadow_quality);
    KlyCascades cas = { 0 }, cas2 = { 0 };
    if (shared) {
        const KlyCascades *sc = &shared->cascades;
        uint32_t cols = sc->count > 1 ? 2 : 1, rows = sc->count > 2 ? 2 : 1;
        gv->shadow[1] = sc->count;
        for (uint32_t c = 0; c < sc->count; c++) {
            gv->cascade_far[c] = sc->split_far[c];
            put_mat(gv->cascade_vp[c], sc->view_proj[c]);
            gv->local_params[c] = sc->texel_world[c];
        }
        gv->shadow_params[0] = 1.0f / (float)(shared->resolution * cols * (shared->sets > 1 ? 2 : 1));
        gv->shadow_params[1] = 1.0f / (float)(shared->resolution * rows);
        gv->shadow2[0] = shared->sets > 1 ? 1 : 0; /* the atlas is wide; no second set read */
        gv->shadow_params[3] = (float)KLY_MAX(shared->taps, 1u);
        gv->shadow_offset[0] = (float)(v->camera_position.x - shared->camera_position.x);
        gv->shadow_offset[1] = (float)(v->camera_position.y - shared->camera_position.y);
        gv->shadow_offset[2] = (float)(v->camera_position.z - shared->camera_position.z);
        gv->effects[3] |= VIEW_FX_SHARED_CASCADES;
        setup->sun_atlas = shared->atlas;
    }
    if (shadows) {
        kly_render_cascades(v->view, v->proj, sd, v->camera_position, reduced ? 1 : rs->shadow_cascades,
                            rs->shadow_distance, res, &cas);
        uint32_t cols = cas.count > 1 ? 2 : 1, rows = cas.count > 2 ? 2 : 1;
        gv->shadow[1] = cas.count;
        for (uint32_t c = 0; c < cas.count; c++) {
            gv->cascade_far[c] = cas.split_far[c];
            put_mat(gv->cascade_vp[c], cas.view_proj[c]);
            gv->local_params[c] = cas.texel_world[c];
        }
        gv->shadow_params[0] = 1.0f / (float)(res * cols);
        gv->shadow_params[1] = 1.0f / (float)(res * rows);
        gv->shadow_params[3] = (float)render_shadow_taps(rs->shadow_quality);
        /* a second shadowed sun (or moon): cascades of its own, beside
         * the first sun's in an atlas twice as wide */
        int32_t second = -1;
        for (uint32_t i = 0; !reduced && i < gv->celestial[2]; i++)
            if (v->suns[i].shadows) {
                second = (int32_t)i;
                break;
            }
        if (second >= 0) {
            KlyVec3 d2 = kly_v3_norm(v->suns[second].direction);
            kly_render_cascades(v->view, v->proj, d2, v->camera_position, rs->shadow_cascades, rs->shadow_distance, res, &cas2);
            if (cas2.count == cas.count) {
                gv->suns[second][0][3] = 1.0f;
                gv->shadow2[0] = 1;
                gv->shadow2[1] = cas2.count;
                for (uint32_t c = 0; c < cas2.count; c++) put_mat(gv->cascade_vp2[c], cas2.view_proj[c]);
                gv->shadow_params[0] = 1.0f / (float)(res * cols * 2);
            } else {
                cas2.count = 0;
            }
        }
        setup->sun_atlas = kly_rg_texture(g, "sun shadows", &(KlyRgTextureDesc){ .format = r->depth_format,
                                                                                 .width = res * cols * (cas2.count ? 2 : 1),
                                                                                 .height = res * rows });
    }

    /* local shadow atlas: tiles for shadowed spot (one) and point (six) lights in order */
    uint32_t local_tiles = 0;
    uint32_t local_size = rs->shadow_quality >= 3 ? 2048 : 1024, tile_px = local_size / 4;
    uint32_t tile_mask_words = (n + 31) / 32;
    uint32_t *tile_masks = NULL;
    /* (independent of the sun: lamps at night cast shadows too) */
    if (full && nl && (n > 0 || v->hook) && !reduced && rs->shadow_quality >= 2 && !(v->flags & KLY_VIEW_NO_SHADOWS)) {
        tile_masks = KLY_NEW_ARRAY(uint32_t, LOCAL_TILES * (tile_mask_words ? tile_mask_words : 1));
        for (uint32_t i = 0; i < nl; i++) {
            const KlyRenderLight *src = &v->lights[light_src[i]];
            uint32_t need = src->type == KLY_LIGHT_POINT ? 6 : 1;
            if (!src->shadows || local_tiles + need > LOCAL_TILES) continue;
            setup->light_data[i].shadow_tile = (int32_t)local_tiles;
            for (uint32_t f = 0; f < need; f++) {
                static const float dirs[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
                KlyVec3 d = need == 6 ? kly_v3(dirs[f][0], dirs[f][1], dirs[f][2]) : kly_v3_norm(src->direction);
                KlyVec3 up = fabsf(d.y) > 0.99f ? kly_v3(0, 0, 1) : kly_v3(0, 1, 0);
                float fov = need == 6 ? 95.0f * KLY_DEG2RAD : KLY_MIN(2.0f * src->outer_angle + 0.1f, 170.0f * KLY_DEG2RAD);
                KlyMat4 lv = kly_mat4_look_at(src->position, kly_v3_add(src->position, d), up);
                KlyMat4 lp = kly_mat4_perspective(fov, 1.0f, 0.05f, src->range);
                RenderGpuShadowTile *t = &setup->tile_data[local_tiles];
                put_mat(t->vp, kly_mat4_mul(lp, lv));
                uint32_t tx = local_tiles % 4, ty = local_tiles / 4;
                t->rect[0] = (float)tx * 0.25f;
                t->rect[1] = (float)ty * 0.25f;
                t->rect[2] = t->rect[3] = 0.25f;
                /* zones the light can reach */
                uint32_t *mask = &tile_masks[local_tiles * tile_mask_words];
                memset(mask, 0, sizeof(uint32_t) * tile_mask_words);
                for (uint32_t zi = 0; zi < n; zi++) {
                    KlyVec3 o = kly_v3(zones[zi].offset[0], zones[zi].offset[1], zones[zi].offset[2]);
                    KlyAabb b = { kly_v3_add(zones[zi].z->bounds.min, o), kly_v3_add(zones[zi].z->bounds.max, o) };
                    KlyVec3 q = kly_v3(KLY_CLAMP(src->position.x, b.min.x, b.max.x), KLY_CLAMP(src->position.y, b.min.y, b.max.y),
                                       KLY_CLAMP(src->position.z, b.min.z, b.max.z));
                    if (kly_v3_dist(q, src->position) <= src->range) mask[zi / 32] |= 1u << (zi % 32);
                }
                local_tiles++;
            }
        }
        if (local_tiles) {
            setup->tile_count = local_tiles;
            setup->tiles = small_buffer(g, "shadow tiles", sizeof(RenderGpuShadowTile) * local_tiles);
            setup->local_atlas = kly_rg_texture(g, "local shadows", &(KlyRgTextureDesc){ .format = r->depth_format,
                                                                                         .width = local_size, .height = local_size });
            gv->shadow_params[2] = 1.0f / (float)local_size;
        }
    }

    /* effects: AO, fog and auto exposure (reduced views skip all but exposure) */
    bool want_ao = full && !reduced && rs->ambient_occlusion != KLY_AO_OFF && (n > 0 || v->hook);
    bool want_fog = full && !reduced && rs->volumetric_fog > 0 && v->fog.density > 0;
    bool want_ae = full && (v->flags & KLY_VIEW_AUTO_EXPOSURE) != 0;
    uint32_t fog_dims[4] = { 0 };
    gv->effects[0] = gv->effects[1] = gv->effects[2] = KLY_BINDLESS_NONE;
    if (want_ao) {
        gv->effects[3] |= VIEW_FX_AO;
        gv->ao_params[0] = 0.75f;
        gv->ao_params[1] = rs->ambient_occlusion == KLY_AO_SSAO ? 1.0f : 1.5f;
        gv->ao_params[2] = (float)((w + 1) / 2);
        gv->ao_params[3] = (float)((hh + 1) / 2);
    }
    if (want_fog) {
        render_fog_dims(rs->volumetric_fog, w, hh, fog_dims);
        float range = v->fog.distance > 0 ? v->fog.distance : 120.0f;
        float fnear = 0.25f, ffar = KLY_MAX(KLY_MIN(range, zfar), fnear * 2.0f);
        float scale = (float)fog_dims[2] / logf(ffar / fnear);
        gv->fog[0] = v->fog.density;
        gv->fog[1] = KLY_MAX(v->fog.height_falloff, 0.0f);
        gv->fog[2] = (float)(v->fog.base_height - v->camera_position.y);
        gv->fog[3] = KLY_CLAMP(v->fog.anisotropy, -0.9f, 0.9f);
        KlyVec3 alb = kly_v3_len2(v->fog.albedo) > 0 ? v->fog.albedo : kly_v3(0.9f, 0.9f, 0.9f);
        memcpy(gv->fog_albedo, &alb, sizeof alb);
        gv->fog_albedo[3] = ffar;
        memcpy(gv->fog_dims, fog_dims, sizeof fog_dims);
        gv->fog_z[0] = fnear;
        gv->fog_z[1] = ffar;
        gv->fog_z[2] = scale;
        gv->fog_z[3] = logf(fnear) * scale;
        gv->effects[3] |= VIEW_FX_FOG;
    }
    if (want_ao) setup->ao = render_ao_texture(g, w, hh);
    if (want_fog) setup->fog = render_fog_buffer(g, fog_dims);
    float adapt_dt = -1.0f;
    if (want_ae && v->shared_exposure.id) {
        setup->exposure = v->shared_exposure; /* read as it is: no adaptation here */
        setup->no_metering = true;
        gv->effects[3] |= VIEW_FX_AUTO_EXPOSURE;
    } else if (want_ae) {
        if (h && history_exposure(r, h)) {
            setup->exposure = kly_rg_import_buffer(g, "exposure", h->exposure, sizeof(RenderExposure),
                                                   h->exposure_valid ? KLY_RHI_ACCESS_COMPUTE_READ : KLY_RHI_ACCESS_NONE,
                                                   KLY_RHI_ACCESS_COMPUTE_READ);
            if (h->exposure_valid) adapt_dt = KLY_CLAMP(v->time_s - h->exposure_time, 0.0f, 1.0f);
            h->exposure_valid = true;
            h->exposure_time = v->time_s;
        } else {
            setup->exposure = small_buffer(g, "exposure", sizeof(RenderExposure));
        }
        gv->effects[3] |= VIEW_FX_AUTO_EXPOSURE;
    }

    /* shadow-tile view buffers (cascades first, then local tiles) */
    for (uint32_t c = 0; c < cas.count; c++) {
        put_mat(setup->extra_vp[setup->extra_count], cas.view_proj[c]);
        setup->extra_bufs[setup->extra_count++] = small_buffer(g, "cascade view", sizeof(RenderGpuView));
    }
    for (uint32_t c = 0; c < cas2.count; c++) {
        put_mat(setup->extra_vp[setup->extra_count], cas2.view_proj[c]);
        setup->extra_bufs[setup->extra_count++] = small_buffer(g, "cascade view", sizeof(RenderGpuView));
    }
    for (uint32_t t = 0; t < local_tiles; t++) {
        memcpy(setup->extra_vp[setup->extra_count], setup->tile_data[t].vp, sizeof(float) * 16);
        setup->extra_bufs[setup->extra_count++] = small_buffer(g, "shadow tile view", sizeof(RenderGpuView));
    }

    setup->main_buf = small_buffer(g, "view constants", sizeof(RenderGpuView));
    /* where motion vectors are drawn: last frame's time, camera, eye and
     * view for the previous end of animated vertex offsets */
    bool want_velocity = full && have_prev && (want_taa || (rs->motion_blur && !reduced) || temporal_up);
    if (want_velocity) {
        setup->prev = setup->main;
        RenderGpuView *pv = &setup->prev;
        pv->time[0] = h->prev_time_s;
        pv->time[1] = h->prev_time_s;
        for (int i = 0; i < 3; i++) pv->camera[i] = gv->camera[i] - (&v->camera_motion.x)[i]; /* this frame's wrap */
        put_mat(pv->view, h->prev_view);
        memcpy(pv->eye, &h->prev_eye, sizeof h->prev_eye);
        setup->prev_buf = small_buffer(g, "previous view constants", sizeof(RenderGpuView));
    }
    KlyRgPass sp = kly_rg_add_pass(g, "setup", KLY_QUEUE_GRAPHICS, exec_setup, setup, sizeof *setup);
    kly_rg_use_buffer(g, sp, setup->main_buf, KLY_RHI_ACCESS_TRANSFER_WRITE);
    if (setup->prev_buf.id) kly_rg_use_buffer(g, sp, setup->prev_buf, KLY_RHI_ACCESS_TRANSFER_WRITE);
    if (setup->lights.id) kly_rg_use_buffer(g, sp, setup->lights, KLY_RHI_ACCESS_TRANSFER_WRITE);
    if (setup->tiles.id) kly_rg_use_buffer(g, sp, setup->tiles, KLY_RHI_ACCESS_TRANSFER_WRITE);
    if (setup->bodies.id) kly_rg_use_buffer(g, sp, setup->bodies, KLY_RHI_ACCESS_TRANSFER_WRITE);
    for (uint32_t i = 0; i < setup->extra_count; i++) kly_rg_use_buffer(g, sp, setup->extra_bufs[i], KLY_RHI_ACCESS_TRANSFER_WRITE);
    KlyRgBuffer view_buf = setup->main_buf;

    /* ---- culling and depth (two-phase occlusion with a history) ---- */
    KlyRgTexture hiz_hist = { 0 };
    if (want_hiz) {
        KlyRgTextureDesc hd = { .format = KLY_FORMAT_R32_FLOAT, .width = h->hiz_w, .height = h->hiz_h, .mip_levels = h->hiz_mips };
        hiz_hist = kly_rg_import_texture(g, "hiz history", h->hiz, &hd, h->hiz_valid ? KLY_RHI_ACCESS_COMPUTE_READ : KLY_RHI_ACCESS_NONE,
                                         KLY_RHI_ACCESS_COMPUTE_READ);
    }
    KlyCullOutputs cull[2] = { { { 0 }, { 0 } }, { { 0 }, { 0 } } };
    uint32_t phases = 0;
    KlyRgBuffer late = { 0 };
    uint32_t base_flags = v->cull_flags & ~(uint32_t)KLY_CULL_HIZ;
    float lod_scale = kly_render_lod_scale(v->proj, hh, rs->mesh_lod_bias);
    if (culled) {
        if (two_phase) late = small_buffer(g, "late items", (uint64_t)total_items * 4);
        CullDesc cd = { .vp = vp, .hiz_vp = prev_jit, .flags = base_flags | (two_phase ? KLY_CULL_HIZ : 0u),
                        .phase = two_phase ? 1u : 0u, .hiz = two_phase ? hiz_hist : (KlyRgTexture){ 0 },
                        .hiz_w = want_hiz ? h->hiz_w : 0, .hiz_h = want_hiz ? h->hiz_h : 0, .hiz_mips = want_hiz ? h->hiz_mips : 0,
                        .late = late, .lod_scale = lod_scale };
        cull[0] = add_cull_pass(g, r, zones, n, total_items, total_groups, &cd, "cull");
        phases = 1;
    }
    out.depth = kly_rg_texture(g, "depth", &(KlyRgTextureDesc){ .format = r->depth_format, .width = w, .height = hh });
    MeshDesc md = { .kind = RP_DEPTH, .which = MP_OPAQUE, .culled = culled, .phases = phases, .cull = { cull[0] },
                    .view_buf = view_buf, .frame = frame };
    KlyRgPass dp = add_mesh_pass(g, r, "depth", zones, n, &md);
    kly_rg_depth(g, dp, out.depth, KLY_LOAD_CLEAR, 1.0f, true);
    KlyRenderHookContext hook = { .view = v->view, .proj = proj_jit, .width = w, .height = hh };
    if (v->hook) {
        hook.stage = KLY_RENDER_HOOK_DEPTH;
        hook.depth = out.depth;
        hook.view_constants = view_buf; /* time and camera (terrain materials' vertex offsets) */
        call_hook(v, g, &hook);
        hook.view_constants = (KlyRgBuffer){ 0 };
    }
    if (want_hiz) render_add_hiz_into(g, r, out.depth, hiz_hist, h->hiz_w, h->hiz_h, h->hiz_mips);
    if (two_phase) {
        CullDesc cd = { .vp = vp, .hiz_vp = vp, .flags = KLY_CULL_HIZ, .phase = 2, .hiz = hiz_hist, .hiz_w = h->hiz_w,
                        .hiz_h = h->hiz_h, .hiz_mips = h->hiz_mips, .late = late, .lod_scale = lod_scale };
        cull[1] = add_cull_pass(g, r, zones, n, total_items, total_groups, &cd, "cull late");
        MeshDesc md2 = { .kind = RP_DEPTH, .which = MP_OPAQUE, .culled = true, .phases = 1, .cull = { cull[1] },
                         .view_buf = view_buf, .frame = frame };
        KlyRgPass dp2 = add_mesh_pass(g, r, "depth late", zones, n, &md2);
        kly_rg_depth(g, dp2, out.depth, KLY_LOAD_LOAD, 1.0f, true);
        phases = 2;
        out.counts_late = cull[1].counts;
    }
    out.counts = cull[0].counts;

    /* motion vectors of moving zones, where TAA or motion blur can use them */
    bool want_mb = full && rs->motion_blur && !reduced && have_prev;
    if (full && have_prev && (want_taa || want_mb || temporal_up)) {
        ZoneDraw *moving = KLY_NEW_ARRAY(ZoneDraw, n ? n : 1);
        uint32_t nm = 0;
        for (uint32_t zi = 0; zi < n; zi++) {
            if (zones[zi].z->dynamic || zones[zi].place_moved) { /* a moving placement moves a still zone too */
                moving[nm++] = zones[zi];
                continue;
            }
            /* still zones whose materials animate their vertices (waves):
             * just those groups, offset now against the offset last frame */
            bool any = false;
            for (uint32_t gi = 0; gi < zones[zi].z->group_count && !any; gi++)
                any = !(zones[zi].z->cpu_groups[gi].pipeline_key & KLY_RENDER_MATERIAL_ALPHA_BLEND) &&
                      render_shader_animated(r, group_shader(zones[zi].z, &zones[zi].z->cpu_groups[gi]));
            if (any) {
                moving[nm] = zones[zi];
                moving[nm++].animated_only = true;
            }
        }
        /* the hook's geometry (terrain) draws its own animated offsets' */
        bool hook_motion = v->hook && v->hook_motion;
        if (nm || hook_motion || temporal_up) { /* temporal upscaling: composites write theirs into it */
            out.velocity = kly_rg_texture(g, "velocity", &(KlyRgTextureDesc){ .format = RENDER_VELOCITY_FORMAT, .width = w,
                                                                              .height = hh });
            MeshDesc vd = { .kind = RP_VELOCITY, .which = MP_OPAQUE, .view_buf = view_buf, .frame = frame, .depth = out.depth };
            KlyRgPass vp_pass = add_mesh_pass(g, r, "velocity", moving, nm, &vd);
            float none[4] = { RENDER_VELOCITY_NONE, RENDER_VELOCITY_NONE, 0, 0 };
            kly_rg_color(g, vp_pass, 0, out.velocity, KLY_LOAD_CLEAR, none);
            kly_rg_use_texture(g, vp_pass, out.depth, KLY_RHI_ACCESS_SHADER_READ);
            if (setup->prev_buf.id) kly_rg_use_buffer(g, vp_pass, setup->prev_buf, KLY_RHI_ACCESS_SHADER_READ);
            use_material_textures(g, vp_pass, v);
            if (hook_motion) {
                hook.stage = KLY_RENDER_HOOK_VELOCITY;
                hook.color = out.velocity;
                hook.depth = out.depth;
                hook.view_constants = view_buf;
                hook.prev_view_constants = setup->prev_buf;
                call_hook(v, g, &hook);
                hook.view_constants = (KlyRgBuffer){ 0 };
                hook.prev_view_constants = (KlyRgBuffer){ 0 };
                hook.color = (KlyRgTexture){ 0 };
            }
        }
        kly_free(moving);
    } else if (full && temporal_up) { /* no last frame: nothing moved yet, but composites write their motion */
        out.velocity = kly_rg_texture(g, "velocity", &(KlyRgTextureDesc){ .format = RENDER_VELOCITY_FORMAT, .width = w, .height = hh });
        uint8_t unused = 0;
        KlyRgPass vp_pass = kly_rg_add_pass(g, "velocity clear", KLY_QUEUE_GRAPHICS, exec_nothing, &unused, sizeof unused);
        float none[4] = { RENDER_VELOCITY_NONE, RENDER_VELOCITY_NONE, 0, 0 };
        kly_rg_color(g, vp_pass, 0, out.velocity, KLY_LOAD_CLEAR, none);
    }

    SortedGroup *sorted = NULL;
    uint32_t nsorted = sort_blend(zones, n, eye, &sorted);
    float clear[4] = { v->clear_color.x, v->clear_color.y, v->clear_color.z, v->clear_color.w };

    if (!full) {
        out.color = kly_rg_texture(g, "color", &(KlyRgTextureDesc){ .format = r->color_format, .width = w, .height = hh });
        MeshDesc lm = { .kind = RP_BASIC, .which = MP_OPAQUE | MP_BLEND, .culled = culled, .phases = phases,
                        .cull = { cull[0], cull[1] }, .view_buf = view_buf, .frame = frame, .sorted = sorted,
                        .sorted_count = nsorted, .depth = out.depth /* painted contours read it */ };
        KlyRgPass lp = add_mesh_pass(g, r, "lit", zones, n, &lm);
        kly_rg_color(g, lp, 0, out.color, KLY_LOAD_CLEAR, clear);
        kly_rg_depth(g, lp, out.depth, KLY_LOAD_LOAD, 0, false);
        kly_rg_use_texture(g, lp, out.depth, KLY_RHI_ACCESS_SHADER_READ); /* (read-only attachment: one layout) */
        use_material_textures(g, lp, v);
        if (v->hook) { /* no lighting resources on the BASIC path */
            hook.stage = KLY_RENDER_HOOK_OPAQUE;
            hook.color = out.color;
            hook.depth = out.depth;
            call_hook(v, g, &hook);
        }
        if (v->draw_hook) v->draw_hook(v->draw_user, g, out.color, out.depth, proj_jit);
        out.hdr = out.color;
    } else {
        /* ambient occlusion from the finished depth (terrain included) */
        if (want_ao) {
            render_add_ao(g, r, out.depth, view_buf, w, hh, rs->ambient_occlusion, noise_frame, setup->ao);
            out.ao = setup->ao;
        }
        /* sun cascades: culled per cascade, one pass into the atlas */
        if (cas.count) {
            /* the second sun's cascades (cas2) to the right of the first's */
            ShadowTile tiles[2 * KLY_RENDER_MAX_CASCADES];
            KlyMat4 tile_vp[2 * KLY_RENDER_MAX_CASCADES];
            uint32_t cols = cas.count > 1 ? 2 : 1, ntiles = cas.count + cas2.count;
            for (uint32_t t = 0; t < ntiles; t++) {
                uint32_t c = t < cas.count ? t : t - cas.count, x0 = t < cas.count ? 0 : cols;
                tile_vp[t] = t < cas.count ? cas.view_proj[c] : cas2.view_proj[c];
                CullDesc cd = { .vp = tile_vp[t], .hiz_vp = tile_vp[t], .flags = KLY_CULL_FRUSTUM, .lod_scale = lod_scale };
                KlyCullOutputs co = add_cull_pass(g, r, zones, n, total_items, total_groups, &cd, "cull cascade");
                tiles[t] = (ShadowTile){ .rect = { (int32_t)((x0 + c % cols) * res), (int32_t)((c / cols) * res), res, res },
                                         .view_buf = setup->extra_bufs[t], .commands = co.commands, .counts = co.counts };
            }
            add_shadow_pass(g, r, "sun shadows", setup->sun_atlas, zones, n, tiles, ntiles, NULL, 0, frame);
            out.shadow_atlas = setup->sun_atlas;
            out.sun_shadows = (KlyRenderSharedShadows){ setup->sun_atlas, cas, v->camera_position, res,
                                                        render_shadow_taps(rs->shadow_quality), cas2.count ? 2u : 1u };
            if (v->hook) {
                KlyRenderHookShadow hs = { .atlas = setup->sun_atlas, .cascade_count = ntiles };
                for (uint32_t c = 0; c < ntiles; c++) {
                    hs.view_proj[c] = tile_vp[c];
                    hs.rect[c] = tiles[c].rect;
                    hs.view_constants[c] = tiles[c].view_buf;
                }
                render_shadow_bias(KLY_MAX(rs->shadow_quality, 1u), &hs.depth_bias, &hs.depth_bias_slope);
                hook.stage = KLY_RENDER_HOOK_SHADOW;
                hook.shadow = &hs;
                call_hook(v, g, &hook);
                hook.shadow = NULL;
            }
        }
        if (local_tiles) {
            ShadowTile tiles[LOCAL_TILES];
            for (uint32_t t = 0; t < local_tiles; t++)
                tiles[t] = (ShadowTile){ .rect = { (int32_t)((t % 4) * tile_px), (int32_t)((t / 4) * tile_px), tile_px, tile_px },
                                         .view_buf = setup->extra_bufs[cas.count + cas2.count + t] };
            add_shadow_pass(g, r, "local shadows", setup->local_atlas, zones, n, tiles, local_tiles, tile_masks,
                            tile_mask_words, frame);
            if (v->hook) { /* terrain casts into the point/spot tiles too */
                KlyRenderHookShadow hs = { .atlas = setup->local_atlas, .cascade_count = local_tiles };
                for (uint32_t t = 0; t < local_tiles; t++) {
                    memcpy(hs.view_proj[t].m, setup->tile_data[t].vp, sizeof hs.view_proj[t].m);
                    hs.rect[t] = tiles[t].rect;
                    hs.view_constants[t] = tiles[t].view_buf;
                }
                render_shadow_bias(KLY_MAX(rs->shadow_quality, 1u), &hs.depth_bias, &hs.depth_bias_slope);
                hook.stage = KLY_RENDER_HOOK_LOCAL_SHADOW;
                hook.shadow = &hs;
                call_hook(v, g, &hook);
                hook.shadow = NULL;
            }
        }
        if (nl) {
            ClusterPass cp = { r, view_buf, tiles_x * tiles_y * slices };
            KlyRgPass p = kly_rg_add_pass(g, "light clusters", KLY_QUEUE_COMPUTE, exec_clusters, &cp, sizeof cp);
            kly_rg_use_buffer(g, p, view_buf, KLY_RHI_ACCESS_COMPUTE_READ);
            kly_rg_use_buffer(g, p, setup->lights, KLY_RHI_ACCESS_COMPUTE_READ);
            kly_rg_use_buffer(g, p, setup->cluster_counts, KLY_RHI_ACCESS_COMPUTE_WRITE);
            kly_rg_use_buffer(g, p, setup->cluster_indices, KLY_RHI_ACCESS_COMPUTE_WRITE);
        }
        out.hdr = kly_rg_texture(g, "hdr", &(KlyRgTextureDesc){ .format = RENDER_HDR_FORMAT, .width = w, .height = hh });
        float hdr_clear[4] = { srgb_to_linear(clear[0]), srgb_to_linear(clear[1]), srgb_to_linear(clear[2]), 1.0f };
        KlyRgBuffer fog = { 0 };
        if (want_fog) {
            RenderFogInput fi = { .view_buf = view_buf, .lights = setup->lights, .cluster_counts = setup->cluster_counts,
                                  .cluster_indices = setup->cluster_indices, .tiles = setup->tiles,
                                  .sun_atlas = setup->sun_atlas,
                                  .local_atlas = rs->volumetric_fog >= 2 ? setup->local_atlas : (KlyRgTexture){ 0 },
                                  .dims = { fog_dims[0], fog_dims[1], fog_dims[2] }, .frame = noise_frame };
            fog = setup->fog;
            render_add_fog(g, r, &fi, fog);
        }
        for (int pass = 0; pass < 2; pass++) {
            bool blend = pass == 1;
            if (blend) {
                if (v->hook) {
                    hook.stage = KLY_RENDER_HOOK_OPAQUE;
                    hook.color = out.hdr;
                    hook.depth = out.depth;
                    hook.view_constants = view_buf;
                    hook.lights = setup->lights;
                    hook.cluster_counts = setup->cluster_counts;
                    hook.cluster_indices = setup->cluster_indices;
                    hook.shadow_tiles = setup->tiles;
                    hook.sun_shadows = setup->sun_atlas;
                    hook.local_shadows = setup->local_atlas;
                    hook.ao = setup->ao;
                    call_hook(v, g, &hook);
                }
                if (v->draw_hook) v->draw_hook(v->draw_user, g, out.hdr, out.depth, proj_jit);
                /* fog over everything opaque; transparent surfaces drawn over it
                 * add the fog in front of them in their own shader */
                if (fog.id) render_add_fog_apply(g, r, out.hdr, out.depth, view_buf, fog);
            }
            if (blend && !nsorted) break;
            MeshDesc lm = { .kind = RP_PBR, .which = blend ? MP_BLEND : MP_OPAQUE, .culled = culled, .phases = phases,
                            .cull = { cull[0], cull[1] }, .view_buf = view_buf, .frame = frame,
                            .sky = !blend && !(v->flags & KLY_VIEW_NO_SKY), .sorted = sorted,
                            .sorted_count = blend ? nsorted : 0, .depth = out.depth /* painted contours read it */ };
            KlyRgPass lp = add_mesh_pass(g, r, blend ? "transparent" : "lit", zones, n, &lm);
            kly_rg_color(g, lp, 0, out.hdr, blend ? KLY_LOAD_LOAD : KLY_LOAD_CLEAR, hdr_clear);
            kly_rg_depth(g, lp, out.depth, KLY_LOAD_LOAD, 0, false);
            kly_rg_use_texture(g, lp, out.depth, KLY_RHI_ACCESS_SHADER_READ); /* (read-only attachment: one layout) */
            if (setup->sun_atlas.id) kly_rg_use_texture(g, lp, setup->sun_atlas, KLY_RHI_ACCESS_SHADER_READ);
            if (setup->local_atlas.id) kly_rg_use_texture(g, lp, setup->local_atlas, KLY_RHI_ACCESS_SHADER_READ);
            if (setup->ao.id && !blend) kly_rg_use_texture(g, lp, setup->ao, KLY_RHI_ACCESS_SHADER_READ);
            if (fog.id && blend) kly_rg_use_buffer(g, lp, fog, KLY_RHI_ACCESS_SHADER_READ); /* transparent surfaces fog themselves */
            use_material_textures(g, lp, v);
            if (setup->tiles.id) kly_rg_use_buffer(g, lp, setup->tiles, KLY_RHI_ACCESS_SHADER_READ);
            if (setup->bodies.id && lm.sky) kly_rg_use_buffer(g, lp, setup->bodies, KLY_RHI_ACCESS_SHADER_READ);
            if (nl) {
                kly_rg_use_buffer(g, lp, setup->lights, KLY_RHI_ACCESS_SHADER_READ);
                kly_rg_use_buffer(g, lp, setup->cluster_counts, KLY_RHI_ACCESS_SHADER_READ);
                kly_rg_use_buffer(g, lp, setup->cluster_indices, KLY_RHI_ACCESS_SHADER_READ);
            }
        }
        /* metered by kly_render_add_view_metering on the composited image */
        bool meter_later = want_ae && (v->flags & KLY_VIEW_METER_LATER) && (temporal_up || (v->flags & KLY_VIEW_LINEAR));
        RenderPostInput pin = {
            .hdr = out.hdr, .depth = out.depth, .view_buf = view_buf, .width = w, .height = hh,
            .history = want_taa && !temporal_up ? h : NULL, .taa = want_taa && !temporal_up,
            .bloom = rs->bloom && !reduced && !(v->flags & KLY_VIEW_NO_BLOOM),
            .fxaa = rs->aa == KLY_AA_FXAA && !(v->flags & KLY_VIEW_NO_AA),
            .motion_blur = want_mb, .velocity = out.velocity,
            .exposure = exposure, .frame = frame, .time_s = v->time_s,
            .clear_background = (v->flags & KLY_VIEW_NO_SKY) != 0,
            .exposure_buf = setup->exposure, .adapt_dt = adapt_dt, .no_metering = setup->no_metering || meter_later,
            .linear = temporal_up || (v->flags & KLY_VIEW_LINEAR) != 0,
        };
        if (rs->depth_of_field && !reduced) pin.focus = v->focus;
        out.color = render_add_post(g, r, &pin);
        out.exposure = setup->exposure;
        out.linear = pin.linear;
        out.fxaa = pin.fxaa && !temporal_up; /* the temporal paths sharpen instead */
        out.sharpen = pin.taa;
        out.meter_later = meter_later && setup->exposure.id && !setup->no_metering;
        out.adapt_dt = adapt_dt;
        out.bloom = pin.bloom;
    }

    /* ---- history for the next frame ---- */
    if (h) {
        h->prev_vp_jit = vp;
        h->prev_vp_unjit = vp_unjit;
        h->prev_jitter_ndc = jit;
        h->prev_time_s = v->time_s;
        h->prev_view = v->view;
        h->prev_eye = eye;
        h->valid = true;
        h->frames++;
        h->sequence++;
        if (want_hiz) h->hiz_valid = true;
    }
    out.view_constants = view_buf;
    out.jitter_px = jit_px;
    out.temporal = temporal_up;
    out.frame = frame;
    out.view = v->view;
    out.proj = v->proj;
    out.prev_view_proj = prev_unjit;
    kly_free(sorted);
    kly_free(tile_masks);
    kly_free(setup);
    kly_free(zones);
    kly_rg_pop_scope(g);
    return out;
}

/* ---- Selection outline ------------------------------------------------------------------- */

typedef struct OutlineSetup {
    RenderGpuView view;
    KlyRgBuffer view_buf;
    KlyRgTexture depth;
} OutlineSetup;

static void exec_outline_setup(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const OutlineSetup *d = data;
    RenderGpuView v = d->view;
    v.misc[3] = kly_rhi_texture_bindless(kly_rg_rhi(ctx), kly_rg_get_texture(ctx, d->depth));
    kly_cmd_upload_buffer(cmd, kly_rg_get_buffer(ctx, d->view_buf), 0, &v, sizeof v);
}

static void exec_outline_mask(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const MeshPass *d = data;
    KlyRhi *rhi = kly_rg_rhi(ctx);
    uint32_t view = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->view_buf));
    Binder b = { cmd, rhi, d->r, RP_MASK, -1, NULL, KLY_BINDLESS_NONE, render_stream_table(d->r) };
    for (uint32_t zi = 0; zi < d->zone_count; zi++)
        for (uint32_t gi = 0; gi < d->zones[zi].z->group_count; gi++)
            draw_group(&b, &d->zones[zi], gi, view, d->frame, NULL, NULL, 0);
}

typedef struct OutlineComposite {
    KlyPipeline pipeline;
    PostPush push;
    KlyRgTexture mask;
} OutlineComposite;

static void exec_outline(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const OutlineComposite *d = data;
    PostPush pc = d->push;
    pc.src = kly_rhi_texture_bindless(kly_rg_rhi(ctx), kly_rg_get_texture(ctx, d->mask));
    kly_cmd_bind_pipeline(cmd, d->pipeline);
    kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
    kly_cmd_draw(cmd, 3, 1, 0, 0);
}

void kly_render_add_outline(KlyRenderGraph *g, KlyRenderer *r, const KlyRenderView *v, KlyRgTexture target,
                            KlyRgTexture depth, KlyVec4 color) {
    const KlyRgTextureDesc *td = kly_rg_texture_desc(g, target);
    if (!td || !depth.id || !v->zone_count) return;
    /* Copy: adding graph resources below can move the descriptor. */
    const uint32_t width = td->width, height = td->height;
    td = NULL;
    kly_rg_push_scope(g, "outline");
    ZoneDraw *zones = KLY_NEW_ARRAY(ZoneDraw, v->zone_count);
    uint32_t n = 0;
    for (uint32_t i = 0; i < v->zone_count; i++) {
        if (!v->zones[i].zone || !v->zones[i].zone->group_count || !render_zone_ready(r, v->zones[i].zone, g)) continue;
        zones[n++] = (ZoneDraw){ .z = v->zones[i].zone,
                                 .offset = { v->zones[i].offset.x, v->zones[i].offset.y, v->zones[i].offset.z }, .fade = 1.0f };
        zone_draw_place(r, &zones[n - 1], &v->zones[i]);
    }
    for (uint32_t zi = 0; zi < n; zi++)
        for (uint32_t gi = 0; gi < zones[zi].z->group_count; gi++)
            render_draw_pipeline(r, RP_MASK, 0, group_shader(zones[zi].z, &zones[zi].z->cpu_groups[gi]));
    OutlineSetup os = { .depth = depth };
    KlyMat4 vp = kly_mat4_mul(v->proj, v->view);
    put_mat(os.view.vp, vp);
    fill_planes(vp, os.view.planes);
    render_view_time(&os.view, v, 0);
    os.view_buf = small_buffer(g, "outline view", sizeof(RenderGpuView));
    KlyRgPass sp = kly_rg_add_pass(g, "setup", KLY_QUEUE_GRAPHICS, exec_outline_setup, &os, sizeof os);
    kly_rg_use_buffer(g, sp, os.view_buf, KLY_RHI_ACCESS_TRANSFER_WRITE);
    KlyRgTexture mask = kly_rg_texture(g, "mask", &(KlyRgTextureDesc){ .format = KLY_FORMAT_RGBA8_UNORM, .width = width,
                                                                       .height = height });
    size_t size = sizeof(MeshPass) + zones_size(n);
    MeshPass *d = kly_alloc(size);
    memset(d, 0, sizeof *d);
    d->r = r;
    d->kind = RP_MASK;
    d->view_buf = os.view_buf;
    d->zone_count = n;
    memcpy(d->zones, zones, zones_size(n));
    KlyRgPass mp = kly_rg_add_pass(g, "mask", KLY_QUEUE_GRAPHICS, exec_outline_mask, d, size);
    kly_free(d);
    kly_rg_use_buffer(g, mp, os.view_buf, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_use_texture(g, mp, depth, KLY_RHI_ACCESS_SHADER_READ);
    float clear[4] = { 0, 0, 0, 0 };
    kly_rg_color(g, mp, 0, mask, KLY_LOAD_CLEAR, clear);
    OutlineComposite oc = { r->outline,
                            { .p0 = color.x, .p1 = color.y, .p2 = color.z, .p3 = color.w,
                              .src_texel = { 1.0f / (float)width, 1.0f / (float)height } },
                            mask };
    KlyRgPass cp = kly_rg_add_pass(g, "composite", KLY_QUEUE_GRAPHICS, exec_outline, &oc, sizeof oc);
    kly_rg_use_texture(g, cp, mask, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_color(g, cp, 0, target, KLY_LOAD_LOAD, NULL);
    kly_free(zones);
    kly_rg_pop_scope(g);
}
