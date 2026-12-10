/* Portal rendering: per-frame planning (culling, sorting, budget, virtual
 * cameras), portal views as render-graph subgraphs and the surface
 * composite. See portal_render.h. */
#include "kly/portal_render.h"

#include "kly/log.h"
#include "kly/mem.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct Slot {
    KlyTexture tex;
    KlyTexture depth;        /* linear views with motion: the view's depth (R32F) */
    KlyFormat format;        /* of tex: the colour format, or linear HDR */
    uint32_t width, height;
    bool written;            /* holds a rendered image */
    bool depth_written;      /* depth holds the image's depth */
    KlyRgTexture rg, rg_depth; /* imported this frame (0 = not yet) */
    int32_t origin[2];       /* mapping of the image it holds */
    float scale;
} Slot;

typedef struct Candidate {
    const KlyPortalSurface *info;
    float area;
    KlyScreenRect rect;
    bool extruded;
    KlyVec4 clip[8];
} Candidate;

/* Per planned view in the surfaces buffer: its 8 clip-space corners, then
 * (portals into the main view, with motion) the columns of the matrix
 * from its view's NDC and depth to the main camera's last-frame clip space. */
#define PLAN_STRIDE 12u

/* A camera planning happens from: the real one or a virtual one. */
typedef struct Ctx {
    KlyWorld *world;
    KlyIVec3 cell;
    KlyVec3 local;
    KlyQuat rot;
    KlyMat4 view, proj;
    uint32_t width, height;
    uint64_t key, exclude;
    uint32_t depth;
    float near_m;
} Ctx;

struct KlyPortalRenderer {
    KlyRhi *rhi;
    KlyRenderer *r;
    KlyPortalRendererDesc desc;
    KlyFormat color_format, depth_format;
    KlyPipeline composite, blit;
    /* linear views (temporal upscaling): composite and blit in HDR, the
     * blit with the view's depth, and the portals' motion vectors */
    KlyPipeline composite_hdr, blit_hdr, blit_motion, velocity;
    KlySampler sampler;
    KlyBuffer surfaces[KLY_MAX_FRAMES_IN_FLIGHT]; /* persistently mapped, one per frame slot */
    KlyPortalBudget budget;
    KlyPortalPool pool;
    KlyVec(Slot) slots;
    KlyPortalView plan[KLY_PORTAL_MAX_PLAN];
    uint32_t plan_slot[KLY_PORTAL_MAX_PLAN];
    uint32_t plan_count;
    Candidate cands[KLY_PORTAL_MAX_PLAN];
    uint32_t max_depth, max_views;
    float resolution_scale;
    bool reduced;
    KlyPortalRenderStats stats;
};

/* ---- lifecycle ------------------------------------------------------------------ */

KlyPortalRenderer *kly_portal_renderer_create(KlyRhi *rhi, KlyRenderer *r, const KlyPortalRendererDesc *desc) {
    KlyPortalRenderer *pr = KLY_NEW(KlyPortalRenderer);
    pr->rhi = rhi;
    pr->r = r;
    if (desc) pr->desc = *desc;
    if (pr->desc.fallback_color.x == 0 && pr->desc.fallback_color.y == 0 && pr->desc.fallback_color.z == 0 &&
        pr->desc.fallback_color.w == 0)
        pr->desc.fallback_color = kly_v4(0.08f, 0.08f, 0.09f, 1.0f);
    if (pr->desc.clip_offset <= 0) pr->desc.clip_offset = 0.01f;
    pr->max_depth = pr->desc.max_depth ? pr->desc.max_depth : 2;
    pr->max_views = pr->desc.max_views ? pr->desc.max_views : 6;
    pr->resolution_scale = pr->desc.resolution_scale > 0 ? pr->desc.resolution_scale : 1.0f;
    pr->reduced = pr->desc.reduced;
    /* Formats match the renderer's defaults (render.h). */
    pr->color_format = KLY_FORMAT_RGBA8_UNORM;
    pr->depth_format = KLY_FORMAT_D32_FLOAT;
    kly_portal_budget_init(&pr->budget, pr->max_depth, pr->max_views);
    if (!rhi) return pr; /* planning only (tools, tests) */
    pr->composite = kly_rhi_graphics_pipeline_create(rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("portal.vs_composite"), .fs = kly_shader_embedded("portal.fs_composite"),
        .cull = KLY_CULL_NONE, .depth_compare = KLY_COMPARE_LESS_EQUAL, .depth_format = pr->depth_format,
        .color_count = 1, .color_formats = { pr->color_format }, .name = "portal composite" });
    pr->blit = kly_rhi_graphics_pipeline_create(rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("portal.vs_blit"), .fs = kly_shader_embedded("portal.fs_blit"),
        .color_count = 1, .color_formats = { pr->color_format }, .name = "portal blit" });
    pr->sampler = kly_rhi_sampler_create(rhi, &(KlySamplerDesc){ .address_u = KLY_ADDRESS_CLAMP,
                                                                  .address_v = KLY_ADDRESS_CLAMP,
                                                                  .address_w = KLY_ADDRESS_CLAMP, .name = "portal" });
    pr->composite_hdr = kly_rhi_graphics_pipeline_create(rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("portal.vs_composite"), .fs = kly_shader_embedded("portal.fs_composite"),
        .cull = KLY_CULL_NONE, .depth_compare = KLY_COMPARE_LESS_EQUAL, .depth_format = pr->depth_format,
        .color_count = 1, .color_formats = { KLY_RENDER_HDR_FORMAT }, .name = "portal composite (linear)" });
    pr->blit_hdr = kly_rhi_graphics_pipeline_create(rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("portal.vs_blit"), .fs = kly_shader_embedded("portal.fs_blit"),
        .color_count = 1, .color_formats = { KLY_RENDER_HDR_FORMAT }, .name = "portal blit (linear)" });
    pr->blit_motion = kly_rhi_graphics_pipeline_create(rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("portal.vs_blit"), .fs = kly_shader_embedded("portal.fs_blit_depth"),
        .color_count = 2, .color_formats = { KLY_RENDER_HDR_FORMAT, KLY_FORMAT_R32_FLOAT }, .name = "portal blit (motion)" });
    pr->velocity = kly_rhi_graphics_pipeline_create(rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("portal.vs_composite"), .fs = kly_shader_embedded("portal.fs_velocity"),
        .cull = KLY_CULL_NONE, .depth_compare = KLY_COMPARE_LESS_EQUAL, .depth_format = pr->depth_format,
        .color_count = 1, .color_formats = { KLY_FORMAT_RG16_FLOAT }, .name = "portal velocity" });
    bool ok = pr->composite.id && pr->blit.id && pr->sampler.id && pr->composite_hdr.id && pr->blit_hdr.id && pr->blit_motion.id &&
              pr->velocity.id;
    for (uint32_t i = 0; i < KLY_MAX_FRAMES_IN_FLIGHT; ++i) {
        pr->surfaces[i] = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = KLY_PORTAL_MAX_PLAN * PLAN_STRIDE * sizeof(KlyVec4),
                                                                       .usage = KLY_BUFFER_STORAGE, .memory = KLY_MEMORY_UPLOAD,
                                                                       .name = "portal surfaces" });
        ok = ok && pr->surfaces[i].id;
    }
    if (!ok) {
        kly_log_error("portal: renderer pipelines failed");
        kly_portal_renderer_destroy(pr);
        return NULL;
    }
    return pr;
}

void kly_portal_renderer_destroy(KlyPortalRenderer *pr) {
    if (!pr) return;
    if (pr->rhi) {
        kly_vec_foreach(Slot, s, &pr->slots) {
            if (s->tex.id) kly_rhi_texture_destroy(pr->rhi, s->tex);
            if (s->depth.id) kly_rhi_texture_destroy(pr->rhi, s->depth);
        }
        kly_rhi_pipeline_destroy(pr->rhi, pr->composite);
        kly_rhi_pipeline_destroy(pr->rhi, pr->blit);
        kly_rhi_pipeline_destroy(pr->rhi, pr->composite_hdr);
        kly_rhi_pipeline_destroy(pr->rhi, pr->blit_hdr);
        kly_rhi_pipeline_destroy(pr->rhi, pr->blit_motion);
        kly_rhi_pipeline_destroy(pr->rhi, pr->velocity);
        kly_rhi_sampler_destroy(pr->rhi, pr->sampler);
        for (uint32_t i = 0; i < KLY_MAX_FRAMES_IN_FLIGHT; ++i) kly_rhi_buffer_destroy(pr->rhi, pr->surfaces[i]);
    }
    kly_vec_free(&pr->slots);
    kly_portal_pool_free(&pr->pool);
    kly_portal_budget_free(&pr->budget);
    kly_free(pr);
}

void kly_portal_renderer_apply_settings(KlyPortalRenderer *pr, const KlySettings *s) {
    double v;
    if (kly_setting_applied(s, "render.portal.quality", &v)) pr->reduced = v >= 0.5;
    if (kly_setting_applied(s, "render.portal.recursion_depth", &v)) pr->max_depth = (uint32_t)v;
    if (kly_setting_applied(s, "render.portal.views_per_frame", &v)) pr->max_views = (uint32_t)KLY_MAX(v, 1.0);
    if (kly_setting_applied(s, "render.portal.resolution_scale", &v)) pr->resolution_scale = (float)v;
    /* Depth 0 renders no portal views at all (every portal falls back). */
    pr->budget.max_depth = pr->max_depth;
    pr->budget.max_views = pr->max_views;
}

KlyPortalRenderStats kly_portal_render_stats(const KlyPortalRenderer *pr) { return pr->stats; }

const KlyPortalView *kly_portal_planned(const KlyPortalRenderer *pr, uint32_t *count) {
    *count = pr->plan_count;
    return pr->plan;
}

/* ---- planning ---------------------------------------------------------------------- */

typedef struct Surfaces {
    const KlyPortalSurface *data;
    uint32_t count;
} Surfaces;

static const KlyPortalSurface *find_surface(Surfaces s, uint64_t guid) {
    uint32_t lo = 0, hi = s.count;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (s.data[mid].guid < guid) lo = mid + 1;
        else hi = mid;
    }
    return lo < s.count && s.data[lo].guid == guid ? &s.data[lo] : NULL;
}

static KlyMat4 view_of(KlyQuat rot) { return kly_mat4_from_quat(kly_quat_conj(rot)); }

static int cand_cmp(const void *x, const void *y) {
    const Candidate *a = x, *b = y;
    if (a->area != b->area) return a->area > b->area ? -1 : 1;
    return a->info->guid < b->info->guid ? -1 : (a->info->guid > b->info->guid ? 1 : 0);
}

/* Visible linked portals seen from ctx, sorted by screen area. */
static uint32_t gather(KlyPortalRenderer *pr, Surfaces sys, const Ctx *ctx, uint32_t cap) {
    KlyMat4 vp = kly_mat4_mul(ctx->proj, ctx->view);
    KlyFrustum fr = kly_frustum_from_matrix(vp);
    uint32_t n = 0;
    for (uint32_t i = 0; i < sys.count && n < cap; ++i) {
        const KlyPortalSurface *p = &sys.data[i];
        if (!(p->flags & KLY_PORTAL_SOURCE) || p->world != ctx->world || p->guid == ctx->exclude) continue;
        if (!find_surface(sys, p->partner)) continue;
        KlyPortalXf pose = p->frame.pose;
        KlyVec3 c = kly_v3_sub(kly_v3_add(pose.pos, kly_portal_rebase(p->cell_size, p->anchor, ctx->cell)), ctx->local);
        KlyVec3 nrm = kly_quat_rotate(pose.rot, kly_v3(0, 0, -1));
        float side = -kly_v3_dot(c, nrm); /* camera distance in front of the plane */
        if (side <= 0.0f) continue;
        KlyVec3 ax = kly_v3_scale(kly_quat_rotate(pose.rot, kly_v3(1, 0, 0)), p->frame.half_extents.x);
        KlyVec3 ay = kly_v3_scale(kly_quat_rotate(pose.rot, kly_v3(0, 1, 0)), p->frame.half_extents.y);
        /* 1 mm towards the camera so the surface wins over the face drawn by the mesh. */
        KlyVec3 base = kly_v3_add(c, kly_v3_scale(nrm, 0.001f));
        KlyVec3 corners[8] = {
            kly_v3_sub(kly_v3_sub(base, ax), ay), kly_v3_sub(kly_v3_add(base, ax), ay),
            kly_v3_add(kly_v3_add(base, ax), ay), kly_v3_add(kly_v3_sub(base, ax), ay),
        };
        bool extruded = false;
        if (ctx->depth == 0 && side < ctx->near_m * 1.5f) {
            float lx = -kly_v3_dot(c, kly_v3_norm(ax)), ly = -kly_v3_dot(c, kly_v3_norm(ay));
            extruded = fabsf(lx) <= p->frame.half_extents.x + ctx->near_m &&
                       fabsf(ly) <= p->frame.half_extents.y + ctx->near_m;
        }
        uint32_t nc = 4;
        if (extruded) {
            /* Behind the plane, so the near plane (in front of it now) never cuts it. */
            for (int k = 0; k < 4; ++k) corners[4 + k] = kly_v3_sub(corners[k], kly_v3_scale(nrm, ctx->near_m * 2.0f));
            nc = 8;
        }
        KlyAabb box = kly_aabb_empty();
        for (uint32_t k = 0; k < nc; ++k) kly_aabb_expand(&box, corners[k]);
        if (!kly_frustum_test_aabb(&fr, box)) continue;
        Candidate *cd = &pr->cands[n];
        if (!kly_portal_screen_rect(vp, corners, nc, ctx->width, ctx->height, &cd->rect)) continue;
        cd->info = p;
        cd->extruded = extruded;
        cd->area = (cd->rect.x1 - cd->rect.x0) * (cd->rect.y1 - cd->rect.y0);
        for (uint32_t k = 0; k < 8; ++k) {
            KlyVec3 q = corners[k < nc ? k : k - 4];
            cd->clip[k] = kly_mat4_mul_v4(vp, kly_v4(q.x, q.y, q.z, 1.0f));
        }
        n++;
    }
    if (n > 1) qsort(pr->cands, n, sizeof(Candidate), cand_cmp);
    return n;
}

/* Virtual camera through portal p (seen from ctx) and its projection,
 * oblique on the exit plane and cropped to the view's target. */
static void virtual_camera(const KlyPortalRenderer *pr, Surfaces sys, const Ctx *ctx, const KlyPortalSurface *p,
                           KlyPortalView *v) {
    const KlyPortalSurface *exit = find_surface(sys, p->partner);
    KlyVec3 cam = kly_v3_add(ctx->local, kly_portal_rebase(p->cell_size, ctx->cell, p->anchor));
    v->world = exit->world;
    v->cell = exit->anchor;
    v->cam_local = kly_portal_xf_point(p->link, cam);
    v->cam_rot = kly_quat_norm(kly_quat_mul(p->link.rot, ctx->rot));
    v->view = view_of(v->cam_rot);
    KlyVec3 n = kly_quat_rotate(exit->frame.pose.rot, kly_v3(0, 0, -1));
    KlyVec3 c = kly_v3_sub(exit->frame.pose.pos, v->cam_local);
    KlyPlane pl = kly_plane_from_point_normal(kly_v3_sub(c, kly_v3_scale(n, pr->desc.clip_offset)), n);
    KlyVec4 cv = kly_plane_to_view(pl, v->view);
    /* Behind the exit plane (the usual case) the near plane becomes oblique,
     * unless the camera is about to step through: an oblique plane that
     * close to the eye degenerates the depth (shading went grainy and dark
     * for the last frame before a crossing), and the plain projection shows
     * what the camera will see from the other side a moment later. */
    bool oblique = cv.w < -3.0f * KLY_MAX(ctx->near_m, 0.01f);
    KlyMat4 proj = oblique ? kly_projection_oblique(ctx->proj, cv) : ctx->proj;
    /* Crop: parent pixel x maps to target pixel (x - origin) * scale. */
    float ax = (float)ctx->width * v->scale / (float)v->width;
    float bx = ((float)ctx->width * 0.5f - (float)v->origin[0]) * v->scale * 2.0f / (float)v->width - 1.0f;
    float ay = (float)ctx->height * v->scale / (float)v->height;
    float by = ((float)ctx->height * 0.5f - (float)v->origin[1]) * v->scale * 2.0f / (float)v->height - 1.0f;
    KlyMat4 crop = kly_mat4_identity();
    crop.m[0] = ax;
    crop.m[12] = bx;
    crop.m[5] = ay;
    crop.m[13] = by;
    v->proj = kly_mat4_mul(crop, proj);
}

static bool want_reduced(const KlyPortalRenderer *pr, uint32_t quality) {
    if (quality == KLY_PORTAL_QUALITY_FULL) return false;
    if (quality == KLY_PORTAL_QUALITY_REDUCED) return true;
    return pr->reduced;
}

static void plan_from(KlyPortalRenderer *pr, Surfaces sys, const Ctx *ctx, uint32_t parent) {
    uint32_t room = KLY_PORTAL_MAX_PLAN - pr->plan_count;
    uint32_t n = gather(pr, sys, ctx, room);
    for (uint32_t i = 0; i < n; ++i) {
        const Candidate *cd = &pr->cands[i];
        uint32_t idx = pr->plan_count++;
        KlyPortalView *v = &pr->plan[idx];
        memset(v, 0, sizeof *v);
        v->portal = cd->info->guid;
        v->key = kly_portal_view_key(ctx->key, v->portal);
        v->parent = parent;
        v->depth = ctx->depth + 1;
        v->rect = cd->rect;
        v->area = cd->area;
        v->extruded = cd->extruded;
        memcpy(v->clip_corners, cd->clip, sizeof v->clip_corners);
        v->reduced = want_reduced(pr, cd->info->quality);
        v->scale = pr->resolution_scale * (v->reduced ? 0.5f : 1.0f);
        v->origin[0] = (int32_t)floorf(cd->rect.x0);
        v->origin[1] = (int32_t)floorf(cd->rect.y0);
        float w = (ceilf(cd->rect.x1) - (float)v->origin[0]) * v->scale;
        float h = (ceilf(cd->rect.y1) - (float)v->origin[1]) * v->scale;
        uint32_t tw = (uint32_t)KLY_MAX(ceilf(w), 1.0f), th = (uint32_t)KLY_MAX(ceilf(h), 1.0f);
        pr->plan_slot[idx] = UINT32_MAX;
        v->decision = kly_portal_budget_request(&pr->budget, v->key, v->depth);
        if (v->decision == KLY_PORTAL_RENDER) {
            bool fresh, prev;
            uint32_t s = kly_portal_pool_acquire(&pr->pool, v->key, tw, th, &fresh, &prev);
            pr->plan_slot[idx] = s;
            v->width = pr->pool.slots.data[s].width;
            v->height = pr->pool.slots.data[s].height;
            virtual_camera(pr, sys, ctx, cd->info, v);
        } else if (v->decision == KLY_PORTAL_PREVIOUS_FRAME) {
            uint32_t s = kly_portal_pool_find(&pr->pool, v->key);
            if (s == UINT32_MAX || s >= pr->slots.len || !pr->slots.data[s].written) {
                v->decision = KLY_PORTAL_FALLBACK;
            } else {
                pr->plan_slot[idx] = s;
                v->width = pr->pool.slots.data[s].width;
                v->height = pr->pool.slots.data[s].height;
            }
        }
    }
}

uint32_t kly_portal_plan(KlyPortalRenderer *pr, const KlyPortalSurface *surfaces, uint32_t count,
                         const KlyPortalCamera *cam) {
    Surfaces sys = { surfaces, count };
    kly_portal_budget_begin_frame(&pr->budget);
    kly_portal_pool_begin_frame(&pr->pool);
    pr->plan_count = 0;
    memset(&pr->stats, 0, sizeof pr->stats);
    if (!cam->world) return 0;
    Ctx root = { cam->world, cam->anchor, cam->pos, cam->rot, view_of(cam->rot), cam->proj,
                 cam->width, cam->height, 0, 0, 0, cam->near_m > 0 ? cam->near_m : 0.1f };
    plan_from(pr, sys, &root, UINT32_MAX);
    /* Breadth first: views appended later are deeper. */
    for (uint32_t i = 0; i < pr->plan_count; ++i) {
        const KlyPortalView *v = &pr->plan[i];
        if (v->decision != KLY_PORTAL_RENDER) continue;
        Ctx c = { v->world, v->cell, v->cam_local, v->cam_rot, v->view, v->proj, v->width, v->height,
                  v->key, find_surface(sys, v->portal)->partner, v->depth, 0.0f };
        plan_from(pr, sys, &c, i);
    }
    for (uint32_t i = 0; i < pr->plan_count; ++i) {
        const KlyPortalView *v = &pr->plan[i];
        pr->stats.rendered += v->decision == KLY_PORTAL_RENDER;
        pr->stats.previous_frame += v->decision == KLY_PORTAL_PREVIOUS_FRAME;
        pr->stats.fallback += v->decision == KLY_PORTAL_FALLBACK;
        pr->stats.extruded += v->extruded;
    }
    pr->stats.planned = pr->plan_count;
    return pr->plan_count;
}

/* ---- graph ----------------------------------------------------------------------------- */

typedef struct CompositePush {
    uint32_t verts, first, box, texture, sampler;
    uint32_t depth; /* the velocity pass: the slot's depth */
    float origin[2], uv_scale[2];
    float screen[2]; /* the velocity pass: the target's size */
    float color[4];
} CompositePush;
_Static_assert(sizeof(CompositePush) == 64, "layout shared with shaders/portal.slang");

typedef struct CompositeData {
    KlyPortalRenderer *pr;
    KlyPipeline pipeline;
    KlyRgBuffer surfaces;
    KlyRgTexture target, depth;
    CompositePush push;
} CompositeData;

typedef struct BlitData {
    KlyPortalRenderer *pr;
    KlyPipeline pipeline;
    KlyRgTexture src, depth;
} BlitData;

static void exec_composite(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const CompositeData *d = data;
    KlyRhi *rhi = kly_rg_rhi(ctx);
    CompositePush pc = d->push;
    pc.verts = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->surfaces));
    pc.texture = d->target.id ? kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->target)) : KLY_BINDLESS_NONE;
    pc.depth = d->depth.id ? kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->depth)) : KLY_BINDLESS_NONE;
    pc.sampler = kly_rhi_sampler_bindless(rhi, d->pr->sampler);
    kly_cmd_bind_pipeline(cmd, d->pipeline);
    kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
    kly_cmd_draw(cmd, pc.box ? 30 : 6, 1, 0, 0);
}

static void exec_blit(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const BlitData *d = data;
    KlyRhi *rhi = kly_rg_rhi(ctx);
    uint32_t src[2] = { kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->src)),
                        d->depth.id ? kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->depth)) : KLY_BINDLESS_NONE };
    kly_cmd_bind_pipeline(cmd, d->pipeline);
    kly_cmd_push_constants(cmd, src, sizeof src, 0);
    kly_cmd_draw(cmd, 3, 1, 0, 0);
}

static KlyRgTexture slot_import(KlyRenderGraph *g, KlyPortalRenderer *pr, uint32_t s) {
    Slot *sl = &pr->slots.data[s];
    if (!sl->rg.id) {
        KlyRgTextureDesc d = { .format = sl->format, .width = sl->width, .height = sl->height };
        sl->rg = kly_rg_import_texture(g, "portal target", sl->tex, &d, sl->written ? KLY_RHI_ACCESS_SHADER_READ : KLY_RHI_ACCESS_NONE,
                                       KLY_RHI_ACCESS_SHADER_READ);
    }
    return sl->rg;
}

static KlyRgTexture slot_import_depth(KlyRenderGraph *g, KlyPortalRenderer *pr, uint32_t s) {
    (void)pr;
    Slot *sl = &pr->slots.data[s];
    if (!sl->rg_depth.id && sl->depth.id) {
        KlyRgTextureDesc d = { .format = KLY_FORMAT_R32_FLOAT, .width = sl->width, .height = sl->height };
        sl->rg_depth = kly_rg_import_texture(g, "portal depth", sl->depth, &d,
                                             sl->depth_written ? KLY_RHI_ACCESS_SHADER_READ : KLY_RHI_ACCESS_NONE,
                                             KLY_RHI_ACCESS_SHADER_READ);
    }
    return sl->rg_depth;
}

/* (Re)creates a slot's textures when the pool sized it anew or the views
 * turned linear (or back); `motion`: with a depth copy. */
static void slot_prepare(KlyPortalRenderer *pr, uint32_t s, bool linear, bool motion) {
    while (pr->slots.len <= s) kly_vec_push(&pr->slots, (Slot){ 0 });
    const KlyPortalSlot *ps = &pr->pool.slots.data[s];
    Slot *sl = &pr->slots.data[s];
    KlyFormat format = linear ? KLY_RENDER_HDR_FORMAT : pr->color_format;
    bool sized = sl->width == ps->width && sl->height == ps->height;
    if (!sized || sl->format != format || !sl->tex.id) {
        if (sl->tex.id) kly_rhi_texture_destroy(pr->rhi, sl->tex);
        sl->tex = kly_rhi_texture_create(pr->rhi, &(KlyTextureDesc){ .format = format, .width = ps->width, .height = ps->height,
                                                                     .usage = KLY_TEXTURE_SAMPLED | KLY_TEXTURE_COLOR_TARGET,
                                                                     .name = "portal target" });
        sl->format = format;
        sl->written = false;
    }
    if (sl->depth.id && (!sized || !motion)) {
        kly_rhi_texture_destroy(pr->rhi, sl->depth);
        sl->depth = (KlyTexture){ 0 };
    }
    if (motion && !sl->depth.id) {
        sl->depth = kly_rhi_texture_create(pr->rhi, &(KlyTextureDesc){ .format = KLY_FORMAT_R32_FLOAT, .width = ps->width,
                                                                       .height = ps->height,
                                                                       .usage = KLY_TEXTURE_SAMPLED | KLY_TEXTURE_COLOR_TARGET,
                                                                       .name = "portal depth" });
        sl->depth_written = false;
    }
    sl->width = ps->width;
    sl->height = ps->height;
}

typedef struct Emit {
    KlyRenderGraph *g;
    KlyPortalRenderer *pr;
    KlyRgBuffer surfaces;
    bool linear;            /* the main colour is linear HDR: so are the portal views */
    KlyRgTexture velocity;  /* the main view's motion vectors (portals write theirs), 0 = none */
} Emit;

static void emit_children(Emit *e, uint32_t parent, KlyRgTexture color, KlyRgTexture depth);

static void emit_composite(Emit *e, uint32_t i, KlyRgTexture color, KlyRgTexture depth) {
    KlyPortalRenderer *pr = e->pr;
    KlyPortalView *v = &pr->plan[i];
    CompositeData d = { .pr = pr, .pipeline = e->linear ? pr->composite_hdr : pr->composite, .surfaces = e->surfaces };
    d.push.first = i * PLAN_STRIDE;
    d.push.box = v->extruded;
    memcpy(d.push.color, &pr->desc.fallback_color, sizeof d.push.color);
    uint32_t s = pr->plan_slot[i];
    if (v->decision != KLY_PORTAL_FALLBACK && s != UINT32_MAX) {
        const Slot *sl = &pr->slots.data[s];
        d.target = slot_import(e->g, pr, s);
        d.push.origin[0] = (float)sl->origin[0];
        d.push.origin[1] = (float)sl->origin[1];
        d.push.uv_scale[0] = sl->scale / (float)sl->width;
        d.push.uv_scale[1] = sl->scale / (float)sl->height;
    }
    KlyRgPass p = kly_rg_add_pass(e->g, "portal composite", KLY_QUEUE_GRAPHICS, exec_composite, &d, sizeof d);
    kly_rg_use_buffer(e->g, p, e->surfaces, KLY_RHI_ACCESS_SHADER_READ);
    if (d.target.id) kly_rg_use_texture(e->g, p, d.target, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_color(e->g, p, 0, color, KLY_LOAD_LOAD, NULL);
    if (depth.id) kly_rg_depth(e->g, p, depth, KLY_LOAD_LOAD, 0, false);
    /* into the main view: the motion seen through the portal (rendered this
     * frame; a previous frame's image keeps the surface's own) */
    if (e->velocity.id && v->parent == UINT32_MAX && v->decision == KLY_PORTAL_RENDER && d.target.id && depth.id &&
        pr->slots.data[s].depth_written) {
        const KlyRgTextureDesc *vd = kly_rg_texture_desc(e->g, e->velocity);
        CompositeData m = d;
        m.pipeline = pr->velocity;
        m.target = (KlyRgTexture){ 0 };
        m.depth = slot_import_depth(e->g, pr, s);
        m.push.screen[0] = (float)vd->width;
        m.push.screen[1] = (float)vd->height;
        vd = NULL;
        KlyRgPass mp = kly_rg_add_pass(e->g, "portal velocity", KLY_QUEUE_GRAPHICS, exec_composite, &m, sizeof m);
        kly_rg_use_buffer(e->g, mp, e->surfaces, KLY_RHI_ACCESS_SHADER_READ);
        kly_rg_use_texture(e->g, mp, m.depth, KLY_RHI_ACCESS_SHADER_READ);
        kly_rg_color(e->g, mp, 0, e->velocity, KLY_LOAD_LOAD, NULL);
        kly_rg_depth(e->g, mp, depth, KLY_LOAD_LOAD, 0, false);
    }
}

static void emit_view(Emit *e, uint32_t i) {
    KlyPortalRenderer *pr = e->pr;
    KlyPortalView *v = &pr->plan[i];
    KlyPortalSceneRequest req = { v->world, v->cell, v->cam_local, v->reduced, v->depth, v->portal };
    KlyRenderView rv = { 0 };
    if (!pr->desc.scene || !pr->desc.scene(pr->desc.user, &req, &rv)) {
        v->decision = KLY_PORTAL_FALLBACK;
        return;
    }
    rv.view = v->view;
    rv.proj = v->proj;
    rv.width = v->width;
    rv.height = v->height;
    if (e->linear) rv.flags |= KLY_VIEW_LINEAR;
    char scope[32];
    snprintf(scope, sizeof scope, "portal%u", i);
    KlyViewOutputs vo = kly_render_add_view(e->g, pr->r, &rv, scope);
    emit_children(e, i, vo.color, vo.depth);
    uint32_t s = pr->plan_slot[i];
    bool motion = e->velocity.id && v->parent == UINT32_MAX && vo.linear;
    slot_prepare(pr, s, vo.linear, motion);
    Slot *sl = &pr->slots.data[s];
    KlyRgTexture dst = slot_import(e->g, pr, s);
    KlyRgTexture dst_depth = motion ? slot_import_depth(e->g, pr, s) : (KlyRgTexture){ 0 };
    BlitData bd = { pr, dst_depth.id ? pr->blit_motion : vo.linear ? pr->blit_hdr : pr->blit, vo.color,
                    dst_depth.id ? vo.depth : (KlyRgTexture){ 0 } };
    KlyRgPass p = kly_rg_add_pass(e->g, "portal blit", KLY_QUEUE_GRAPHICS, exec_blit, &bd, sizeof bd);
    kly_rg_use_texture(e->g, p, vo.color, KLY_RHI_ACCESS_SHADER_READ);
    if (bd.depth.id) kly_rg_use_texture(e->g, p, vo.depth, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_color(e->g, p, 0, dst, KLY_LOAD_DONT_CARE, NULL);
    if (dst_depth.id) kly_rg_color(e->g, p, 1, dst_depth, KLY_LOAD_DONT_CARE, NULL);
    sl->written = true;
    sl->depth_written = dst_depth.id != 0;
    sl->origin[0] = v->origin[0];
    sl->origin[1] = v->origin[1];
    sl->scale = v->scale;
}

static void emit_children(Emit *e, uint32_t parent, KlyRgTexture color, KlyRgTexture depth) {
    for (uint32_t i = 0; i < e->pr->plan_count; ++i) {
        if (e->pr->plan[i].parent != parent) continue;
        if (e->pr->plan[i].decision == KLY_PORTAL_RENDER) emit_view(e, i);
        emit_composite(e, i, color, depth);
    }
}

KlyRgTexture kly_portal_render(KlyRenderGraph *g, KlyPortalRenderer *pr, const KlyPortalSurface *surfaces,
                               uint32_t count, const KlyPortalCamera *cam, KlyRgTexture color, KlyRgTexture depth) {
    KLY_CHECK(pr->rhi);
    uint32_t n = kly_portal_plan(pr, surfaces, count, cam);
    kly_vec_foreach(Slot, s, &pr->slots) s->rg = s->rg_depth = (KlyRgTexture){ 0 };
    if (!n) return color;
    /* linear HDR main colour (temporal upscaling): the portal views too */
    const KlyRgTextureDesc *cd = kly_rg_texture_desc(g, color);
    bool linear = cd && cd->format == KLY_RENDER_HDR_FORMAT;
    cd = NULL;
    KlyRgTexture velocity = linear ? cam->velocity : (KlyRgTexture){ 0 };
    /* Render slots need textures before any view samples them. */
    for (uint32_t i = 0; i < n; ++i)
        if (pr->plan[i].decision == KLY_PORTAL_RENDER)
            slot_prepare(pr, pr->plan_slot[i], linear, velocity.id && pr->plan[i].parent == UINT32_MAX);
    /* Surface corners go through this frame slot's mapped buffer: the slot's
     * previous GPU use finished at kly_rhi_frame_begin. */
    KlyBuffer sb = pr->surfaces[kly_rhi_frame_slot(pr->rhi)];
    KlyVec4 *dst = kly_rhi_buffer_map(pr->rhi, sb);
    /* the main camera's view (rotation only, camera-relative) */
    KlyMat4 inv_main = kly_mat4_inverse(view_of(cam->rot));
    for (uint32_t i = 0; i < n; ++i) {
        const KlyPortalView *v = &pr->plan[i];
        memcpy(&dst[i * PLAN_STRIDE], v->clip_corners, sizeof v->clip_corners);
        if (!velocity.id || v->parent != UINT32_MAX || v->decision != KLY_PORTAL_RENDER) continue;
        /* the portal view's NDC and depth -> its camera-relative space ->
         * the main camera's (the virtual camera sees what the main one
         * sees through the portal) -> the main camera's last frame */
        KlyMat4 m = kly_mat4_mul(kly_mat4_mul(cam->prev_view_proj, kly_mat4_mul(inv_main, v->view)),
                                 kly_mat4_inverse(kly_mat4_mul(v->proj, v->view)));
        memcpy(&dst[i * PLAN_STRIDE + 8], m.m, sizeof m.m);
    }
    KlyRgBuffer surf = kly_rg_import_buffer(g, "portal surfaces", sb, KLY_PORTAL_MAX_PLAN * PLAN_STRIDE * sizeof(KlyVec4),
                                            KLY_RHI_ACCESS_HOST_WRITE, KLY_RHI_ACCESS_NONE);
    Emit e = { g, pr, surf, linear, velocity };
    emit_children(&e, UINT32_MAX, color, depth);
    uint32_t targets = 0;
    kly_vec_foreach(Slot, s, &pr->slots) targets += s->tex.id != 0;
    pr->stats.targets = targets;
    /* Scene callbacks may have turned renders into fallbacks. */
    pr->stats.rendered = pr->stats.fallback = pr->stats.previous_frame = 0;
    for (uint32_t i = 0; i < n; ++i) {
        pr->stats.rendered += pr->plan[i].decision == KLY_PORTAL_RENDER;
        pr->stats.previous_frame += pr->plan[i].decision == KLY_PORTAL_PREVIOUS_FRAME;
        pr->stats.fallback += pr->plan[i].decision == KLY_PORTAL_FALLBACK;
    }
    return color;
}
