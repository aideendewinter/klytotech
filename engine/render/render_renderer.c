/* Forward renderer: zone upload, GPU culling, HiZ, depth pre-pass, lit pass
 * and the world-shift composite, all as render graph passes. */
#include "render_internal.h"

#include <math.h>

struct KlyRenderer {
    KlyRhi *rhi;
    KlyFormat color_format, depth_format;
    KlyPipeline cull, hiz, shift;
    KlyPipeline depth[2], lit[2]; /* [double sided] */
    KlySampler linear;
};

struct KlyRenderZone {
    KlyBuffer vertices, indices, clusters, instances, items, item_groups, groups, draws, materials;
    uint32_t item_count, group_count, material_count;
    KlyDrawGroup *cpu_groups;
};

/* View constants (shaders/render_common.slang ViewData). */
typedef struct RenderGpuView {
    float vp[16];
    float planes[6][4];
    float sun_dir[4];
    float sun_color[4];
    float ambient[4];
} RenderGpuView;
_Static_assert(sizeof(RenderGpuView) == 208, "view layout is shared with shaders");

typedef struct CullPush {
    uint32_t view, items, clusters, instances, item_groups, groups, commands, counts;
    uint32_t item_count, flags, hiz, hiz_mips;
    float zone_offset[3];
    uint32_t hiz_width, hiz_height;
} CullPush;

typedef struct DrawPush {
    uint32_t view, vertices, instances, materials, material, sampler, pad0, pad1;
    float zone_offset[3];
    uint32_t pad2;
} DrawPush;

typedef struct HizPush {
    uint32_t src_texture, src_image, dst_image, first;
    uint32_t src_w, src_h, dst_w, dst_h;
} HizPush;

typedef struct ShiftPush {
    uint32_t from_color, to_color, from_depth, to_depth;
    uint32_t effect;
    float t;
    float center[2];
    uint32_t width, height;
    uint32_t pad[2];
    float params[4];
} ShiftPush;
_Static_assert(sizeof(ShiftPush) == 64, "layout shared with shaders/shift.slang");

/* ---- Create / destroy -------------------------------------------------------- */

static KlyPipeline graphics(KlyRenderer *r, const char *fs, bool double_sided, bool depth_only, const char *name) {
    KlyGraphicsPipelineDesc d = {
        .vs = kly_shader_embedded("forward.vs_main"),
        .cull = double_sided ? KLY_CULL_NONE : KLY_CULL_BACK,
        .depth_format = r->depth_format,
        .name = name,
    };
    if (depth_only) {
        d.depth_compare = KLY_COMPARE_LESS;
        d.depth_write = true;
    } else {
        d.fs = kly_shader_embedded(fs);
        d.depth_compare = KLY_COMPARE_LESS_EQUAL; /* same vertex shader as the pre-pass */
        d.color_count = 1;
        d.color_formats[0] = r->color_format;
    }
    return kly_rhi_graphics_pipeline_create(r->rhi, &d);
}

KlyRenderer *kly_renderer_create(KlyRhi *rhi, const KlyRendererDesc *desc) {
    KlyRenderer *r = KLY_NEW(KlyRenderer);
    r->rhi = rhi;
    r->color_format = desc && desc->color_format ? desc->color_format : KLY_FORMAT_RGBA8_UNORM;
    r->depth_format = desc && desc->depth_format ? desc->depth_format : KLY_FORMAT_D32_FLOAT;
    r->cull = kly_rhi_compute_pipeline_create(rhi, &(KlyComputePipelineDesc){ .cs = kly_shader_embedded("cull.cs_cull"), .name = "cull" });
    r->hiz = kly_rhi_compute_pipeline_create(rhi, &(KlyComputePipelineDesc){ .cs = kly_shader_embedded("hiz.cs_hiz"), .name = "hiz" });
    for (int ds = 0; ds < 2; ds++) {
        r->depth[ds] = graphics(r, NULL, ds, true, ds ? "depth (double sided)" : "depth");
        r->lit[ds] = graphics(r, "forward.fs_main", ds, false, ds ? "lit (double sided)" : "lit");
    }
    r->shift = kly_rhi_graphics_pipeline_create(rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("shift.vs_fullscreen"), .fs = kly_shader_embedded("shift.fs_composite"),
        .color_count = 1, .color_formats = { r->color_format }, .name = "shift composite" });
    r->linear = kly_rhi_sampler_create(rhi, &(KlySamplerDesc){ .max_anisotropy = 8, .name = "linear" });
    bool ok = r->cull.id && r->hiz.id && r->shift.id && r->linear.id;
    for (int ds = 0; ds < 2; ds++) ok = ok && r->depth[ds].id && r->lit[ds].id;
    if (!ok) {
        kly_log_error("render: renderer pipelines failed");
        kly_renderer_destroy(r);
        return NULL;
    }
    return r;
}

void kly_renderer_destroy(KlyRenderer *r) {
    if (!r) return;
    KlyRhi *rhi = r->rhi;
    kly_rhi_pipeline_destroy(rhi, r->cull);
    kly_rhi_pipeline_destroy(rhi, r->hiz);
    kly_rhi_pipeline_destroy(rhi, r->shift);
    for (int ds = 0; ds < 2; ds++) {
        kly_rhi_pipeline_destroy(rhi, r->depth[ds]);
        kly_rhi_pipeline_destroy(rhi, r->lit[ds]);
    }
    kly_rhi_sampler_destroy(rhi, r->linear);
    kly_free(r);
}

/* ---- Zones ------------------------------------------------------------------- */

static KlyBuffer upload(KlyRenderer *r, const void *data, uint64_t size, uint32_t usage, const char *name) {
    /* Empty arrays still get a (16-byte) buffer so every bindless slot is valid. */
    KlyBuffer b = kly_rhi_buffer_create(r->rhi, &(KlyBufferDesc){ .size = size ? size : 16, .usage = usage | KLY_BUFFER_STORAGE, .name = name });
    if (b.id && data && size) kly_rhi_upload_buffer_now(r->rhi, b, 0, data, size);
    return b;
}

KlyRenderZone *kly_renderer_zone_create(KlyRenderer *r, const KlyZoneBatch *b, const KlyMaterialDesc *materials,
                                        uint32_t material_count) {
    KlyRenderZone *z = KLY_NEW(KlyRenderZone);
    z->item_count = b->item_count;
    z->group_count = b->group_count;
    z->vertices = upload(r, b->vertices, (uint64_t)b->vertex_count * sizeof(KlyGpuVertex), 0, "zone vertices");
    z->indices = upload(r, b->indices, (uint64_t)b->index_count * 4, KLY_BUFFER_INDEX, "zone indices");
    z->clusters = upload(r, b->clusters, (uint64_t)b->cluster_count * sizeof(KlyGpuCluster), 0, "zone clusters");
    z->instances = upload(r, b->instances, (uint64_t)b->instance_count * sizeof(KlyGpuInstance), 0, "zone instances");
    z->items = upload(r, b->items, (uint64_t)b->item_count * sizeof(KlyDrawItem), 0, "zone items");
    z->groups = upload(r, b->groups, (uint64_t)b->group_count * sizeof(KlyDrawGroup), 0, "zone groups");
    z->draws = upload(r, b->draws, (uint64_t)b->draw_count * sizeof(KlyDrawIndexedIndirect), KLY_BUFFER_INDIRECT, "zone draws");
    uint32_t *ig = KLY_NEW_ARRAY(uint32_t, b->item_count ? b->item_count : 1);
    for (uint32_t gi = 0; gi < b->group_count; gi++) {
        for (uint32_t i = 0; i < b->groups[gi].item_count; i++) ig[b->groups[gi].first_item + i] = gi;
    }
    z->item_groups = upload(r, ig, (uint64_t)b->item_count * 4, 0, "zone item groups");
    kly_free(ig);
    /* Materials referenced by groups but missing from the table draw magenta. */
    uint32_t needed = material_count;
    for (uint32_t gi = 0; gi < b->group_count; gi++) needed = KLY_MAX(needed, b->groups[gi].material + 1);
    RenderGpuMaterial *mats = KLY_NEW_ARRAY(RenderGpuMaterial, needed ? needed : 1);
    for (uint32_t m = 0; m < needed; m++) {
        if (m < material_count) {
            const KlyMaterialDesc *d = &materials[m];
            mats[m] = (RenderGpuMaterial){ { d->base_color.x, d->base_color.y, d->base_color.z, d->base_color.w },
                                           d->roughness, d->metallic, d->base_color_texture, d->flags };
        } else {
            mats[m] = (RenderGpuMaterial){ { 1, 0, 1, 1 }, 1, 0, KLY_BINDLESS_NONE, 0 };
        }
    }
    z->material_count = needed;
    z->materials = upload(r, mats, sizeof(RenderGpuMaterial) * (needed ? needed : 1), 0, "zone materials");
    kly_free(mats);
    z->cpu_groups = KLY_NEW_ARRAY(KlyDrawGroup, b->group_count ? b->group_count : 1);
    memcpy(z->cpu_groups, b->groups, sizeof(KlyDrawGroup) * b->group_count);
    return z;
}

void kly_renderer_zone_destroy(KlyRenderer *r, KlyRenderZone *z) {
    if (!z) return;
    KlyBuffer bufs[] = { z->vertices, z->indices, z->clusters, z->instances, z->items, z->item_groups, z->groups, z->draws, z->materials };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(bufs); i++) kly_rhi_buffer_destroy(r->rhi, bufs[i]);
    kly_free(z->cpu_groups);
    kly_free(z);
}

/* ---- View constants -------------------------------------------------------------- */

static RenderGpuView gpu_view(KlyMat4 vp, KlyVec3 sun_dir, KlyVec3 sun_color, KlyVec3 ambient) {
    RenderGpuView v;
    memset(&v, 0, sizeof v);
    memcpy(v.vp, vp.m, sizeof v.vp);
    KlyFrustum f = kly_frustum_from_matrix(vp);
    for (int i = 0; i < 6; i++) {
        v.planes[i][0] = f.planes[i].n.x;
        v.planes[i][1] = f.planes[i].n.y;
        v.planes[i][2] = f.planes[i].n.z;
        v.planes[i][3] = f.planes[i].d;
    }
    KlyVec3 sd = kly_v3_norm(sun_dir);
    memcpy(v.sun_dir, &sd, sizeof sd);
    memcpy(v.sun_color, &sun_color, sizeof sun_color);
    memcpy(v.ambient, &ambient, sizeof ambient);
    return v;
}

/* ---- Culling --------------------------------------------------------------------------- */

typedef struct CullData {
    KlyRenderer *r;
    KlyRenderZone *z;
    RenderGpuView view;
    KlyCullView cv;
    KlyRgBuffer view_buf, commands, counts;
    KlyRgTexture hiz;
} CullData;

static void exec_cull(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const CullData *d = data;
    KlyRhi *rhi = kly_rg_rhi(ctx);
    KlyBuffer view = kly_rg_get_buffer(ctx, d->view_buf), counts = kly_rg_get_buffer(ctx, d->counts);
    kly_cmd_upload_buffer(cmd, view, 0, &d->view, sizeof d->view);
    kly_cmd_fill_buffer(cmd, counts, 0, UINT64_MAX, 0);
    KlyBarrier b = { .before = KLY_RHI_ACCESS_TRANSFER_WRITE, .after = KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE };
    kly_cmd_barriers(cmd, &b, 1);
    const KlyRenderZone *z = d->z;
    CullPush pc = {
        .view = kly_rhi_buffer_bindless(rhi, view),
        .items = kly_rhi_buffer_bindless(rhi, z->items),
        .clusters = kly_rhi_buffer_bindless(rhi, z->clusters),
        .instances = kly_rhi_buffer_bindless(rhi, z->instances),
        .item_groups = kly_rhi_buffer_bindless(rhi, z->item_groups),
        .groups = kly_rhi_buffer_bindless(rhi, z->groups),
        .commands = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->commands)),
        .counts = kly_rhi_buffer_bindless(rhi, counts),
        .item_count = z->item_count,
        .flags = d->cv.flags,
        .hiz = d->hiz.id ? kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->hiz)) : KLY_BINDLESS_NONE,
        .hiz_mips = d->cv.hiz_mips,
        .zone_offset = { d->cv.zone_offset.x, d->cv.zone_offset.y, d->cv.zone_offset.z },
        .hiz_width = d->cv.hiz_width,
        .hiz_height = d->cv.hiz_height,
    };
    if (!d->hiz.id) pc.flags &= ~(uint32_t)KLY_CULL_HIZ;
    kly_cmd_bind_pipeline(cmd, d->r->cull);
    kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
    kly_cmd_dispatch(cmd, (z->item_count + 63) / 64, 1, 1);
}

KlyCullOutputs kly_render_add_cull(KlyRenderGraph *g, KlyRenderer *r, KlyRenderZone *z, const KlyCullView *cv,
                                   KlyRgTexture hiz) {
    CullData d = { .r = r, .z = z, .cv = *cv, .hiz = hiz };
    d.view = gpu_view(cv->view_proj, kly_v3(0, 1, 0), kly_v3(0, 0, 0), kly_v3(0, 0, 0));
    d.view_buf = kly_rg_buffer(g, "cull view", &(KlyRgBufferDesc){ sizeof(RenderGpuView) });
    d.commands = kly_rg_buffer(g, "commands", &(KlyRgBufferDesc){ (uint64_t)KLY_MAX(z->item_count, 1u) * sizeof(KlyDrawIndexedIndirect) });
    d.counts = kly_rg_buffer(g, "counts", &(KlyRgBufferDesc){ (uint64_t)KLY_MAX(z->group_count, 1u) * 4 });
    KlyRgPass p = kly_rg_add_pass(g, "cull", KLY_QUEUE_COMPUTE, exec_cull, &d, sizeof d);
    kly_rg_use_buffer(g, p, d.view_buf, KLY_RHI_ACCESS_TRANSFER_WRITE | KLY_RHI_ACCESS_COMPUTE_READ);
    kly_rg_use_buffer(g, p, d.counts, KLY_RHI_ACCESS_TRANSFER_WRITE | KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE);
    kly_rg_use_buffer(g, p, d.commands, KLY_RHI_ACCESS_COMPUTE_WRITE);
    if (hiz.id) kly_rg_use_texture(g, p, hiz, KLY_RHI_ACCESS_COMPUTE_READ);
    return (KlyCullOutputs){ d.commands, d.counts };
}

/* ---- HiZ ---------------------------------------------------------------------------------- */

typedef struct HizData {
    KlyRenderer *r;
    KlyRgTexture depth, hiz;
    uint32_t width, height, mips;
} HizData;

static void exec_hiz(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const HizData *d = data;
    KlyRhi *rhi = kly_rg_rhi(ctx);
    KlyTexture depth = kly_rg_get_texture(ctx, d->depth), hiz = kly_rg_get_texture(ctx, d->hiz);
    kly_cmd_bind_pipeline(cmd, d->r->hiz);
    uint32_t sw = d->width, sh = d->height;
    for (uint32_t m = 0; m < d->mips; m++) {
        uint32_t dw = m ? KLY_MAX(sw >> 1, 1u) : sw, dh = m ? KLY_MAX(sh >> 1, 1u) : sh;
        HizPush pc = {
            .src_texture = kly_rhi_texture_bindless(rhi, depth),
            .src_image = m ? kly_rhi_texture_storage_bindless(rhi, hiz, m - 1) : KLY_BINDLESS_NONE,
            .dst_image = kly_rhi_texture_storage_bindless(rhi, hiz, m),
            .first = m == 0,
            .src_w = sw, .src_h = sh, .dst_w = dw, .dst_h = dh,
        };
        kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
        kly_cmd_dispatch(cmd, (dw + 7) / 8, (dh + 7) / 8, 1);
        KlyBarrier b = { .before = KLY_RHI_ACCESS_COMPUTE_WRITE, .after = KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE };
        kly_cmd_barriers(cmd, &b, 1);
        sw = dw;
        sh = dh;
    }
}

KlyRgTexture kly_render_add_hiz(KlyRenderGraph *g, KlyRenderer *r, KlyRgTexture depth) {
    const KlyRgTextureDesc *dd = kly_rg_texture_desc(g, depth);
    if (!dd) return (KlyRgTexture){ 0 };
    HizData d = { .r = r, .depth = depth, .width = dd->width, .height = dd->height,
                  .mips = KLY_MIN(kly_hiz_mip_count(dd->width, dd->height), 16u) };
    d.hiz = kly_rg_texture(g, "hiz", &(KlyRgTextureDesc){ .format = KLY_FORMAT_R32_FLOAT, .width = d.width,
                                                          .height = d.height, .mip_levels = d.mips });
    KlyRgPass p = kly_rg_add_pass(g, "hiz", KLY_QUEUE_COMPUTE, exec_hiz, &d, sizeof d);
    kly_rg_use_texture(g, p, depth, KLY_RHI_ACCESS_COMPUTE_READ);
    kly_rg_use_texture(g, p, d.hiz, KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE);
    return d.hiz;
}

/* ---- Views ------------------------------------------------------------------------------------ */

typedef struct ZoneDraw {
    KlyRenderZone *z;
    float offset[3];
    KlyRgBuffer commands, counts;
} ZoneDraw;

typedef struct DrawData {
    KlyRenderer *r;
    bool lit, culled;
    KlyRgBuffer view_buf;
    uint32_t zone_count;
    ZoneDraw zones[KLY_RENDER_MAX_VIEW_ZONES];
} DrawData;

typedef struct ViewSetupData {
    RenderGpuView view;
    KlyRgBuffer view_buf;
} ViewSetupData;

static void exec_view_setup(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const ViewSetupData *d = data;
    kly_cmd_upload_buffer(cmd, kly_rg_get_buffer(ctx, d->view_buf), 0, &d->view, sizeof d->view);
}

static void exec_draw(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const DrawData *d = data;
    KlyRhi *rhi = kly_rg_rhi(ctx);
    uint32_t view = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->view_buf));
    int bound = -1;
    for (uint32_t zi = 0; zi < d->zone_count; zi++) {
        const ZoneDraw *zd = &d->zones[zi];
        const KlyRenderZone *z = zd->z;
        if (!z->group_count) continue;
        kly_cmd_bind_index_buffer(cmd, z->indices, 0, false);
        KlyBuffer cmds = d->culled ? kly_rg_get_buffer(ctx, zd->commands) : z->draws;
        KlyBuffer counts = d->culled ? kly_rg_get_buffer(ctx, zd->counts) : (KlyBuffer){ 0 };
        for (uint32_t gi = 0; gi < z->group_count; gi++) {
            const KlyDrawGroup *g = &z->cpu_groups[gi];
            int ds = (g->pipeline_key & KLY_RENDER_MATERIAL_DOUBLE_SIDED) ? 1 : 0;
            if (ds != bound) {
                kly_cmd_bind_pipeline(cmd, d->lit ? d->r->lit[ds] : d->r->depth[ds]);
                bound = ds;
            }
            DrawPush pc = {
                .view = view,
                .vertices = kly_rhi_buffer_bindless(rhi, z->vertices),
                .instances = kly_rhi_buffer_bindless(rhi, z->instances),
                .materials = kly_rhi_buffer_bindless(rhi, z->materials),
                .material = g->material,
                .sampler = kly_rhi_sampler_bindless(rhi, d->r->linear),
                .zone_offset = { zd->offset[0], zd->offset[1], zd->offset[2] },
            };
            kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
            if (d->culled) {
                kly_cmd_draw_indexed_indirect_count(cmd, cmds, (uint64_t)g->first_item * sizeof(KlyDrawIndexedIndirect),
                                                    counts, (uint64_t)gi * 4, g->item_count, sizeof(KlyDrawIndexedIndirect));
            } else {
                kly_cmd_draw_indexed_indirect(cmd, cmds, (uint64_t)g->first_draw * sizeof(KlyDrawIndexedIndirect),
                                              g->draw_count, sizeof(KlyDrawIndexedIndirect));
            }
        }
    }
}

KlyViewOutputs kly_render_add_view(KlyRenderGraph *g, KlyRenderer *r, const KlyRenderView *v, const char *scope) {
    KlyViewOutputs out = { 0 };
    kly_rg_push_scope(g, scope ? scope : "view");
    KlyMat4 vp = kly_mat4_mul(v->proj, v->view);
    ViewSetupData setup = { .view = gpu_view(vp, v->sun_direction, v->sun_color, v->ambient) };
    setup.view_buf = kly_rg_buffer(g, "view constants", &(KlyRgBufferDesc){ sizeof(RenderGpuView) });
    KlyRgPass sp = kly_rg_add_pass(g, "setup", KLY_QUEUE_GRAPHICS, exec_view_setup, &setup, sizeof setup);
    kly_rg_use_buffer(g, sp, setup.view_buf, KLY_RHI_ACCESS_TRANSFER_WRITE);

    DrawData dd = { .r = r, .culled = v->cull_flags != 0, .view_buf = setup.view_buf };
    dd.zone_count = KLY_MIN(v->zone_count, KLY_RENDER_MAX_VIEW_ZONES);
    if (v->zone_count > KLY_RENDER_MAX_VIEW_ZONES) kly_log_warn("render: view has %u zones; drawing %u", v->zone_count, KLY_RENDER_MAX_VIEW_ZONES);
    for (uint32_t zi = 0; zi < dd.zone_count; zi++) {
        ZoneDraw *zd = &dd.zones[zi];
        zd->z = v->zones[zi].zone;
        memcpy(zd->offset, &v->zones[zi].offset, sizeof zd->offset);
        if (dd.culled) {
            KlyCullView cv = { .view_proj = vp, .zone_offset = v->zones[zi].offset, .flags = v->cull_flags & ~(uint32_t)KLY_CULL_HIZ };
            KlyCullOutputs co = kly_render_add_cull(g, r, zd->z, &cv, (KlyRgTexture){ 0 });
            zd->commands = co.commands;
            zd->counts = co.counts;
            if (zi < KLY_ARRAY_COUNT(out.draw_counts)) out.draw_counts[zi] = co.counts;
        }
    }
    out.depth = kly_rg_texture(g, "depth", &(KlyRgTextureDesc){ .format = r->depth_format, .width = v->width, .height = v->height });
    out.color = kly_rg_texture(g, "color", &(KlyRgTextureDesc){ .format = r->color_format, .width = v->width, .height = v->height });
    for (int lit = 0; lit < 2; lit++) {
        dd.lit = lit;
        KlyRgPass p = kly_rg_add_pass(g, lit ? "lit" : "depth", KLY_QUEUE_GRAPHICS, exec_draw, &dd, sizeof dd);
        kly_rg_use_buffer(g, p, setup.view_buf, KLY_RHI_ACCESS_SHADER_READ);
        for (uint32_t zi = 0; zi < dd.zone_count && dd.culled; zi++) {
            kly_rg_use_buffer(g, p, dd.zones[zi].commands, KLY_RHI_ACCESS_INDIRECT);
            kly_rg_use_buffer(g, p, dd.zones[zi].counts, KLY_RHI_ACCESS_INDIRECT);
        }
        if (lit) {
            float clear[4] = { v->clear_color.x, v->clear_color.y, v->clear_color.z, v->clear_color.w };
            kly_rg_color(g, p, 0, out.color, KLY_LOAD_CLEAR, clear);
            kly_rg_depth(g, p, out.depth, KLY_LOAD_LOAD, 0, false);
        } else {
            kly_rg_depth(g, p, out.depth, KLY_LOAD_CLEAR, 1.0f, true);
        }
    }
    kly_rg_pop_scope(g);
    return out;
}

/* ---- World-shift composite ---------------------------------------------------------------------- */

typedef struct ShiftData {
    KlyRenderer *r;
    KlyShiftComposite c;
    uint32_t width, height;
} ShiftData;

static void exec_shift(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const ShiftData *d = data;
    KlyRhi *rhi = kly_rg_rhi(ctx);
    ShiftPush pc = {
        .from_color = kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->c.from_color)),
        .to_color = kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->c.to_color)),
        .from_depth = d->c.from_depth.id ? kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->c.from_depth)) : KLY_BINDLESS_NONE,
        .to_depth = d->c.to_depth.id ? kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->c.to_depth)) : KLY_BINDLESS_NONE,
        .effect = (uint32_t)d->c.effect,
        .t = d->c.t,
        .center = { d->c.center.x, d->c.center.y },
        .width = d->width,
        .height = d->height,
        .params = { d->c.params.x, d->c.params.y, d->c.params.z, d->c.params.w },
    };
    kly_cmd_bind_pipeline(cmd, d->r->shift);
    kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
    kly_cmd_draw(cmd, 3, 1, 0, 0);
}

KlyRgTexture kly_render_add_shift_composite(KlyRenderGraph *g, KlyRenderer *r, const KlyShiftComposite *c) {
    const KlyRgTextureDesc *fd = kly_rg_texture_desc(g, c->from_color);
    if (!fd) return (KlyRgTexture){ 0 };
    ShiftData d = { .r = r, .c = *c, .width = fd->width, .height = fd->height };
    KlyRgTexture out = kly_rg_texture(g, "shift", &(KlyRgTextureDesc){ .format = r->color_format, .width = fd->width, .height = fd->height });
    KlyRgPass p = kly_rg_add_pass(g, "shift composite", KLY_QUEUE_GRAPHICS, exec_shift, &d, sizeof d);
    kly_rg_use_texture(g, p, c->from_color, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_use_texture(g, p, c->to_color, KLY_RHI_ACCESS_SHADER_READ);
    if (c->from_depth.id) kly_rg_use_texture(g, p, c->from_depth, KLY_RHI_ACCESS_SHADER_READ);
    if (c->to_depth.id) kly_rg_use_texture(g, p, c->to_depth, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_color(g, p, 0, out, KLY_LOAD_DONT_CARE, NULL);
    return out;
}
