/* Light probes (irradiance grids) and reflection probes: progressive
 * captures of the scene from the probes' positions (six small views each,
 * lit by the renderer itself), projected to second-order harmonics of the
 * bounced light and of the sky's visibility (shaders/probes.slang), or
 * folded into octahedral reflection maps; the table the lit passes read
 * (lighting.slang probe_irradiance, probe_reflection). See render.h. */
#include "render_internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define GRID_FACE 16u      /* a grid probe's capture: six 16x16 views */
#define REFL_FACE 64u      /* a reflection probe's: six 64x64 views */
#define REFL_SIZE 128u     /* its octahedral map; blurred levels at 32 and 8 */
#define PROBE_WORDS 40u    /* per probe: 9 float4 (bounce rgb, sky visibility), float4 (valid, ...) */
#define MAX_PROBES_PER_GRID 4096u
/* The table: a header, the grids, the reflection probes (float4 units). */
#define TABLE_GRID 1u
#define TABLE_REFL (1u + KLY_PROBE_MAX_GRIDS * 3u)
#define TABLE_FLOAT4S (TABLE_REFL + KLY_PROBE_MAX_REFLECTIONS * 4u)

typedef struct ProbeGrid {
    uint64_t id;
    uint32_t revision;
    KlyVec3 half;
    float spacing;
    uint32_t dims[3], count;
    KlyBuffer sh;
    uint64_t *stamp;   /* per probe: lighting hash + 1 it was captured with (0 = never) */
    uint32_t cursor;   /* where the round-robin of stale probes continues */
    KlyVec3 center;    /* this frame, camera-relative */
    KlyRgBuffer rg;
    bool seen;
} ProbeGrid;

typedef struct ReflProbe {
    uint64_t id;
    uint32_t revision;
    KlyVec3 half;
    float band;
    KlyTexture tex[3]; /* 128, 32, 8 */
    uint64_t stamp;
    uint32_t baked;    /* the bake that last captured it */
    bool valid;        /* captured at least once */
    KlyVec3 center;
    KlyRgTexture rg[3];
    bool seen;
} ReflProbe;

struct KlyProbeSystem {
    KlyRenderer *r;
    KlyVec(ProbeGrid) grids;
    KlyVec(ReflProbe) refls;
    KlyBuffer tables[KLY_MAX_FRAMES_IN_FLIGHT];
    KlyRgBuffer rg_bufs[KLY_PROBE_MAX_GRIDS];
    KlyRgTexture rg_texs[KLY_PROBE_MAX_REFLECTIONS * 3];
    KlyRenderProbes out;
    KlyProbeStats stats;
    uint32_t bakes;    /* KLY_PROBE_BAKE captures so far */
};

void kly_probe_grid_dims(KlyVec3 half, float spacing, uint32_t dims[3]) {
    float s = spacing > 0.05f ? spacing : 2.0f;
    const float *h = &half.x;
    uint32_t total = 1;
    for (int i = 0; i < 3; i++) {
        float n = roundf(2.0f * fmaxf(h[i], 0.0f) / s) + 1.0f;
        dims[i] = (uint32_t)KLY_CLAMP(n, 2.0f, 64.0f);
        total *= dims[i];
    }
    /* very large volumes: coarser, never more than MAX_PROBES_PER_GRID probes */
    while (total > MAX_PROBES_PER_GRID) {
        total = 1;
        for (int i = 0; i < 3; i++) {
            dims[i] = KLY_MAX((dims[i] + 1) / 2, 2u);
            total *= dims[i];
        }
    }
}

static KlyVec3 grid_cell(const ProbeGrid *g) {
    return kly_v3(2.0f * g->half.x / (float)(g->dims[0] - 1), 2.0f * g->half.y / (float)(g->dims[1] - 1),
                  2.0f * g->half.z / (float)(g->dims[2] - 1));
}

static KlyVec3 grid_probe_pos(const ProbeGrid *g, uint32_t i) {
    uint32_t x = i % g->dims[0], y = (i / g->dims[0]) % g->dims[1], z = i / (g->dims[0] * g->dims[1]);
    KlyVec3 c = grid_cell(g);
    return kly_v3(g->center.x - g->half.x + c.x * (float)x, g->center.y - g->half.y + c.y * (float)y,
                  g->center.z - g->half.z + c.z * (float)z);
}

static void grid_free(KlyRenderer *r, ProbeGrid *g) {
    kly_rhi_buffer_destroy(r->rhi, g->sh);
    kly_free(g->stamp);
}

static void refl_free(KlyRenderer *r, ReflProbe *p) {
    for (int i = 0; i < 3; i++) kly_rhi_texture_destroy(r->rhi, p->tex[i]);
}

static bool grid_init(KlyRenderer *r, ProbeGrid *g, const KlyProbeDesc *d) {
    memset(g, 0, sizeof *g);
    g->id = d->id;
    g->revision = d->revision;
    g->half = kly_v3(fmaxf(d->half_extents.x, 0.05f), fmaxf(d->half_extents.y, 0.05f), fmaxf(d->half_extents.z, 0.05f));
    g->spacing = d->spacing > 0.05f ? d->spacing : 2.0f;
    kly_probe_grid_dims(g->half, g->spacing, g->dims);
    g->count = g->dims[0] * g->dims[1] * g->dims[2];
    uint64_t size = (uint64_t)g->count * PROBE_WORDS * 4;
    g->sh = kly_rhi_buffer_create(r->rhi, &(KlyBufferDesc){ .size = size, .usage = KLY_BUFFER_STORAGE, .name = "probe grid" });
    if (!g->sh.id) return false;
    void *zero = kly_alloc(size);
    memset(zero, 0, size); /* no probe valid yet: the sky's ambient until captured */
    bool ok = kly_rhi_upload_buffer_now(r->rhi, g->sh, 0, zero, size);
    kly_free(zero);
    g->stamp = KLY_NEW_ARRAY(uint64_t, g->count);
    memset(g->stamp, 0, sizeof(uint64_t) * g->count);
    return ok;
}

static bool refl_init(KlyRenderer *r, ReflProbe *p, const KlyProbeDesc *d) {
    memset(p, 0, sizeof *p);
    p->id = d->id;
    p->revision = d->revision;
    p->half = kly_v3(fmaxf(d->half_extents.x, 0.05f), fmaxf(d->half_extents.y, 0.05f), fmaxf(d->half_extents.z, 0.05f));
    p->band = d->spacing > 0 ? d->spacing : 0.5f;
    static const uint32_t sizes[3] = { REFL_SIZE, REFL_SIZE / 4, REFL_SIZE / 16 };
    for (int i = 0; i < 3; i++) {
        p->tex[i] = kly_rhi_texture_create(r->rhi, &(KlyTextureDesc){ .format = RENDER_HDR_FORMAT, .width = sizes[i],
                                                                     .height = sizes[i],
                                                                     .usage = KLY_TEXTURE_SAMPLED | KLY_TEXTURE_COLOR_TARGET,
                                                                     .name = "reflection probe" });
        if (!p->tex[i].id) return false;
    }
    return true;
}

KlyProbeSystem *kly_probe_system_create(KlyRenderer *r) {
    KlyProbeSystem *ps = KLY_NEW(KlyProbeSystem);
    memset(ps, 0, sizeof *ps);
    ps->r = r;
    for (uint32_t i = 0; i < KLY_MAX_FRAMES_IN_FLIGHT; i++) {
        ps->tables[i] = kly_rhi_buffer_create(r->rhi, &(KlyBufferDesc){ .size = TABLE_FLOAT4S * 16, .usage = KLY_BUFFER_STORAGE,
                                                                        .memory = KLY_MEMORY_UPLOAD, .name = "probe table" });
        if (!ps->tables[i].id) {
            kly_probe_system_destroy(ps);
            return NULL;
        }
    }
    return ps;
}

void kly_probe_system_destroy(KlyProbeSystem *ps) {
    if (!ps) return;
    kly_vec_foreach(ProbeGrid, g, &ps->grids) grid_free(ps->r, g);
    kly_vec_foreach(ReflProbe, p, &ps->refls) refl_free(ps->r, p);
    kly_vec_free(&ps->grids);
    kly_vec_free(&ps->refls);
    for (uint32_t i = 0; i < KLY_MAX_FRAMES_IN_FLIGHT; i++) kly_rhi_buffer_destroy(ps->r->rhi, ps->tables[i]);
    kly_free(ps);
}

KlyProbeStats kly_probe_system_stats(const KlyProbeSystem *ps) { return ps->stats; }

static int desc_cmp(const void *a, const void *b) {
    uint64_t x = ((const KlyProbeDesc *)a)->id, y = ((const KlyProbeDesc *)b)->id;
    return x < y ? -1 : x > y;
}

const KlyRenderProbes *kly_probe_system_prepare(KlyProbeSystem *ps, KlyRenderGraph *g, const KlyProbeDesc *probes,
                                                uint32_t count) {
    KlyRenderer *r = ps->r;
    kly_vec_foreach(ProbeGrid, gr, &ps->grids) gr->seen = false;
    kly_vec_foreach(ReflProbe, p, &ps->refls) p->seen = false;
    /* in id order: the same probes give the same table and the same captures */
    KlyProbeDesc *sorted = count ? KLY_NEW_ARRAY(KlyProbeDesc, count) : NULL;
    if (count) memcpy(sorted, probes, sizeof *sorted * count);
    if (count > 1) qsort(sorted, count, sizeof *sorted, desc_cmp);
    uint32_t ngrid = 0, nrefl = 0;
    for (uint32_t i = 0; i < count; i++) {
        const KlyProbeDesc *d = &sorted[i];
        if (d->kind == KLY_PROBE_GRID) {
            if (ngrid >= KLY_PROBE_MAX_GRIDS) continue;
            ProbeGrid *gr = NULL;
            kly_vec_foreach(ProbeGrid, x, &ps->grids) if (x->id == d->id) gr = x;
            uint32_t dims[3];
            kly_probe_grid_dims(d->half_extents, d->spacing, dims);
            bool changed = gr && (gr->revision != d->revision || dims[0] != gr->dims[0] || dims[1] != gr->dims[1] ||
                                  dims[2] != gr->dims[2] || fabsf(gr->half.x - d->half_extents.x) > 1e-4f ||
                                  fabsf(gr->half.y - d->half_extents.y) > 1e-4f || fabsf(gr->half.z - d->half_extents.z) > 1e-4f);
            if (changed) { /* a different volume: new probes */
                grid_free(r, gr);
                if (!grid_init(r, gr, d)) {
                    grid_free(r, gr);
                    kly_vec_swap_remove(&ps->grids, (uint32_t)(gr - ps->grids.data));
                    continue;
                }
            }
            if (!gr) {
                ProbeGrid ng;
                if (!grid_init(r, &ng, d)) {
                    grid_free(r, &ng);
                    continue;
                }
                kly_vec_push(&ps->grids, ng);
                gr = &ps->grids.data[ps->grids.len - 1];
            }
            gr->center = d->center;
            gr->seen = true;
            ngrid++;
        } else {
            if (nrefl >= KLY_PROBE_MAX_REFLECTIONS) continue;
            ReflProbe *p = NULL;
            kly_vec_foreach(ReflProbe, x, &ps->refls) if (x->id == d->id) p = x;
            if (p && p->revision != d->revision) { /* moved or changed: capture again */
                p->revision = d->revision;
                p->valid = false;
                p->stamp = 0;
            }
            if (!p) {
                ReflProbe np;
                if (!refl_init(r, &np, d)) {
                    refl_free(r, &np);
                    continue;
                }
                kly_vec_push(&ps->refls, np);
                p = &ps->refls.data[ps->refls.len - 1];
            }
            p->half = kly_v3(fmaxf(d->half_extents.x, 0.05f), fmaxf(d->half_extents.y, 0.05f), fmaxf(d->half_extents.z, 0.05f));
            p->band = d->spacing > 0 ? d->spacing : 0.5f;
            p->center = d->center;
            p->seen = true;
            nrefl++;
        }
    }
    kly_free(sorted);
    /* probes not given this frame are gone */
    for (uint32_t i = 0; i < ps->grids.len;) {
        if (ps->grids.data[i].seen) {
            i++;
            continue;
        }
        grid_free(r, &ps->grids.data[i]);
        kly_vec_remove_at(&ps->grids, i);
    }
    for (uint32_t i = 0; i < ps->refls.len;) {
        if (ps->refls.data[i].seen) {
            i++;
            continue;
        }
        refl_free(r, &ps->refls.data[i]);
        kly_vec_remove_at(&ps->refls, i);
    }
    /* the table, in this frame slot's mapped buffer (its last use finished
     * at kly_rhi_frame_begin) */
    KlyBuffer tb = ps->tables[kly_rhi_frame_slot(r->rhi)];
    float *t = kly_rhi_buffer_map(r->rhi, tb);
    memset(t, 0, TABLE_FLOAT4S * 16);
    uint32_t *tu = (uint32_t *)t;
    uint32_t gi = 0, ri = 0, probes_live = 0;
    kly_vec_foreach(ProbeGrid, gr, &ps->grids) {
        float *e = &t[(TABLE_GRID + gi * 3) * 4];
        KlyVec3 c = grid_cell(gr);
        e[0] = gr->center.x - gr->half.x;
        e[1] = gr->center.y - gr->half.y;
        e[2] = gr->center.z - gr->half.z;
        e[4] = c.x;
        e[5] = c.y;
        e[6] = c.z;
        uint32_t *eu = (uint32_t *)&e[8];
        eu[0] = gr->dims[0];
        eu[1] = gr->dims[1];
        eu[2] = gr->dims[2];
        eu[3] = kly_rhi_buffer_bindless(r->rhi, gr->sh);
        gr->rg = kly_rg_import_buffer(g, "probe grid", gr->sh, (uint64_t)gr->count * PROBE_WORDS * 4, KLY_RHI_ACCESS_SHADER_READ,
                                      KLY_RHI_ACCESS_SHADER_READ);
        ps->rg_bufs[gi] = gr->rg;
        probes_live += gr->count;
        gi++;
    }
    uint32_t nt = 0;
    kly_vec_foreach(ReflProbe, p, &ps->refls) {
        float *e = &t[(TABLE_REFL + ri * 4) * 4];
        e[0] = p->center.x;
        e[1] = p->center.y;
        e[2] = p->center.z;
        e[3] = p->valid ? 1.0f : 0.0f;
        e[4] = p->center.x - p->half.x;
        e[5] = p->center.y - p->half.y;
        e[6] = p->center.z - p->half.z;
        e[7] = p->band;
        e[8] = p->center.x + p->half.x;
        e[9] = p->center.y + p->half.y;
        e[10] = p->center.z + p->half.z;
        uint32_t *eu = (uint32_t *)&e[12];
        for (int k = 0; k < 3; k++) {
            eu[k] = kly_rhi_texture_bindless(r->rhi, p->tex[k]);
            KlyRgTextureDesc td = { .format = RENDER_HDR_FORMAT, .width = REFL_SIZE >> (2 * k), .height = REFL_SIZE >> (2 * k) };
            p->rg[k] = kly_rg_import_texture(g, "reflection probe", p->tex[k], &td,
                                             p->valid ? KLY_RHI_ACCESS_SHADER_READ : KLY_RHI_ACCESS_NONE,
                                             KLY_RHI_ACCESS_SHADER_READ);
            ps->rg_texs[nt++] = p->rg[k];
        }
        ri++;
    }
    tu[0] = gi;
    tu[1] = ri;
    ps->out = (KlyRenderProbes){ .table = kly_rhi_buffer_bindless(r->rhi, tb), .grid_count = gi, .reflection_count = ri,
                                 .buffers = ps->rg_bufs, .buffer_count = gi, .textures = ps->rg_texs, .texture_count = nt };
    ps->stats = (KlyProbeStats){ .grids = gi, .reflections = ri, .probes = probes_live };
    return &ps->out;
}

/* ---- captures ---------------------------------------------------------------------------- */

/* shaders/probes.slang ProbePush */
typedef struct ProbePush {
    uint32_t color[6], depth[6], views[6];
    uint32_t out, probe, face, flags;
    float near_limit, pad[3];
} ProbePush;
_Static_assert(sizeof(ProbePush) == 104, "layout shared with shaders/probes.slang");

typedef struct ProbePass {
    KlyPipeline pipeline;
    ProbePush push;
    KlyRgTexture color[6], depth[6];
    KlyRgBuffer views[6];
    KlyRgBuffer out;
    KlyRgTexture src; /* reflection blur: its source (push.color[0]) */
    bool compute;
} ProbePass;

static void exec_probe(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const ProbePass *d = data;
    KlyRhi *rhi = kly_rg_rhi(ctx);
    ProbePush pc = d->push;
    for (int f = 0; f < 6; f++) {
        pc.color[f] = d->color[f].id ? kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->color[f])) : KLY_BINDLESS_NONE;
        pc.depth[f] = d->depth[f].id ? kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->depth[f])) : KLY_BINDLESS_NONE;
        pc.views[f] = d->views[f].id ? kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->views[f])) : KLY_BINDLESS_NONE;
    }
    if (d->src.id) pc.color[0] = kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->src));
    pc.out = d->out.id ? kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->out)) : KLY_BINDLESS_NONE;
    kly_cmd_bind_pipeline(cmd, d->pipeline);
    kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
    if (d->compute) kly_cmd_dispatch(cmd, 1, 1, 1);
    else kly_cmd_draw(cmd, 3, 1, 0, 0);
}

/* The six views of a capture at camera-relative `p`, `size` square. */
static void capture_faces(KlyRenderGraph *g, KlyRenderer *r, const KlyRenderView *scene, const KlyRenderSharedShadows *shadows,
                          const KlyRenderProbes *probes, KlyVec3 p, uint32_t size, KlyViewOutputs out[6]) {
    static const float dirs[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
    static const float ups[6][3] = { { 0, 1, 0 }, { 0, 1, 0 }, { 0, 0, -1 }, { 0, 0, 1 }, { 0, 1, 0 }, { 0, 1, 0 } };
    float znear, zfar;
    render_proj_planes(scene->proj, &znear, &zfar);
    zfar = KLY_MAX(zfar, 50.0f);
    KlyViewZone *zones = KLY_NEW_ARRAY(KlyViewZone, scene->zone_count ? scene->zone_count : 1);
    uint32_t nz = 0;
    for (uint32_t k = 0; k < scene->zone_count; k++) {
        /* a cross-fading pair (HLOD and full zone) is drawn once, whole */
        if (scene->zones[k].fade_complement) continue;
        uint32_t i = nz++;
        zones[i] = scene->zones[k];
        zones[i].offset = kly_v3_sub(zones[i].offset, p);
        /* placed zones keep their transform (it applies before the offset);
         * the clip plane moves with the origin */
        KlyVec4 cp = zones[i].clip_plane;
        zones[i].clip_plane.w = cp.w + cp.x * p.x + cp.y * p.y + cp.z * p.z;
        zones[i].fade = 0;
    }
    uint32_t nl = KLY_MIN(scene->light_count, (uint32_t)KLY_RENDER_MAX_LIGHTS);
    KlyRenderLight *lights = KLY_NEW_ARRAY(KlyRenderLight, nl ? nl : 1);
    for (uint32_t i = 0; i < nl; i++) {
        lights[i] = scene->lights[i];
        lights[i].position = kly_v3_sub(lights[i].position, p);
        lights[i].shadows = false; /* reduced views draw no point or spot shadows */
    }
    float brightness = r->settings.brightness > 0 ? r->settings.brightness : 1.0f;
    /* the probes as the faces see them: from the capture's position */
    KlyRenderProbes from_here = *probes;
    from_here.origin = kly_v3_add(probes->origin, p);
    for (int f = 0; f < 6; f++) {
        KlyRenderView v = *scene;
        KlyVec3 d = kly_v3(dirs[f][0], dirs[f][1], dirs[f][2]), u = kly_v3(ups[f][0], ups[f][1], ups[f][2]);
        v.view = kly_mat4_look_at(kly_v3(0, 0, 0), d, u);
        v.proj = kly_mat4_perspective(0.5f * KLY_PI, 1.0f, 0.05f, zfar);
        v.width = v.height = size;
        v.zones = zones;
        v.zone_count = nz;
        v.lights = lights;
        v.light_count = nl;
        v.cull_flags = KLY_CULL_FRUSTUM | KLY_CULL_CONE;
        v.flags = KLY_VIEW_REDUCED | KLY_VIEW_NO_AA | KLY_VIEW_NO_BLOOM | KLY_VIEW_LINEAR;
        v.history = NULL;
        v.hook = NULL;
        v.hook_user = NULL;
        v.hook_motion = false;
        v.draw_hook = NULL;
        v.camera_motion = kly_v3(0, 0, 0);
        v.camera_position = (KlyDVec3){ scene->camera_position.x + p.x, scene->camera_position.y + p.y,
                                        scene->camera_position.z + p.z };
        v.shared_shadows = shadows;
        v.exposure = 1.0f / brightness; /* radiance, whatever the display's brightness */
        v.focus = (KlyRenderFocus){ 0 };
        v.grade = NULL;
        v.probes = &from_here;
        if (!shadows) v.flags |= KLY_VIEW_NO_SHADOWS;
        out[f] = kly_render_add_view(g, r, &v, "probe face");
    }
    kly_free(lights);
    kly_free(zones);
}

static void capture_grid_probe(KlyProbeSystem *ps, KlyRenderGraph *g, const KlyRenderView *scene,
                               const KlyRenderSharedShadows *shadows, ProbeGrid *gr, uint32_t i) {
    KlyRenderer *r = ps->r;
    KlyViewOutputs vo[6];
    capture_faces(g, r, scene, shadows, &ps->out, grid_probe_pos(gr, i), GRID_FACE, vo);
    KlyVec3 c = grid_cell(gr);
    ProbePass d = { .pipeline = r->probe_project, .out = gr->rg, .compute = true };
    d.push.probe = i;
    d.push.face = GRID_FACE;
    /* a probe whose views mostly end this close is inside something */
    d.push.near_limit = 0.15f * fminf(c.x, fminf(c.y, c.z));
    for (int f = 0; f < 6; f++) {
        d.color[f] = vo[f].color;
        d.depth[f] = vo[f].depth;
        d.views[f] = vo[f].view_constants;
    }
    KlyRgPass p = kly_rg_add_pass(g, "probe project", KLY_QUEUE_GRAPHICS, exec_probe, &d, sizeof d);
    for (int f = 0; f < 6; f++) {
        kly_rg_use_texture(g, p, vo[f].color, KLY_RHI_ACCESS_COMPUTE_READ);
        kly_rg_use_texture(g, p, vo[f].depth, KLY_RHI_ACCESS_COMPUTE_READ);
        kly_rg_use_buffer(g, p, vo[f].view_constants, KLY_RHI_ACCESS_COMPUTE_READ);
    }
    kly_rg_use_buffer(g, p, gr->rg, KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE);
}

static void capture_reflection(KlyProbeSystem *ps, KlyRenderGraph *g, const KlyRenderView *scene,
                               const KlyRenderSharedShadows *shadows, ReflProbe *rp) {
    KlyRenderer *r = ps->r;
    KlyViewOutputs vo[6];
    capture_faces(g, r, scene, shadows, &ps->out, rp->center, REFL_FACE, vo);
    ProbePass d = { .pipeline = r->probe_octa };
    d.push.face = REFL_FACE;
    for (int f = 0; f < 6; f++) {
        d.color[f] = vo[f].color;
        d.views[f] = vo[f].view_constants;
    }
    KlyRgPass p = kly_rg_add_pass(g, "reflection probe", KLY_QUEUE_GRAPHICS, exec_probe, &d, sizeof d);
    for (int f = 0; f < 6; f++) {
        kly_rg_use_texture(g, p, vo[f].color, KLY_RHI_ACCESS_SHADER_READ);
        kly_rg_use_buffer(g, p, vo[f].view_constants, KLY_RHI_ACCESS_SHADER_READ);
    }
    kly_rg_color(g, p, 0, rp->rg[0], KLY_LOAD_DONT_CARE, NULL);
    /* the blurred levels: two halvings each (128 -> 64 -> 32, 32 -> 16 -> 8) */
    KlyRgTexture src = rp->rg[0];
    for (int level = 1; level < 3; level++) {
        uint32_t s0 = REFL_SIZE >> (2 * level - 1);
        KlyRgTexture mid = kly_rg_texture(g, "reflection blur", &(KlyRgTextureDesc){ .format = RENDER_HDR_FORMAT, .width = s0,
                                                                                    .height = s0 });
        KlyRgTexture steps[2] = { mid, rp->rg[level] };
        for (int k = 0; k < 2; k++) {
            ProbePass b = { .pipeline = r->probe_blur, .src = src };
            KlyRgPass bp = kly_rg_add_pass(g, "reflection blur", KLY_QUEUE_GRAPHICS, exec_probe, &b, sizeof b);
            kly_rg_use_texture(g, bp, src, KLY_RHI_ACCESS_SHADER_READ);
            kly_rg_color(g, bp, 0, steps[k], KLY_LOAD_DONT_CARE, NULL);
            src = steps[k];
        }
    }
    rp->valid = true;
}

void kly_probe_system_capture(KlyProbeSystem *ps, KlyRenderGraph *g, const KlyRenderView *scene,
                              const KlyRenderSharedShadows *shadows, uint64_t lighting, uint32_t budget) {
    uint64_t stamp = lighting + 1u;
    if (stamp == 0) stamp = 1;
    if (!scene || scene->path != KLY_RENDER_PATH_FULL) return;
    if (shadows && !shadows->atlas.id) shadows = NULL;
    uint32_t used = 0, captured = 0;
    /* a bake captures every probe again (each bake a bounce more) */
    bool bake = budget == KLY_PROBE_BAKE;
    if (bake) ps->bakes++;
    kly_rg_push_scope(g, "probes");
    /* reflection probes first: never captured, then stale, nearest first */
    for (int pass = 0; pass < 2; pass++) {
        for (;;) {
            ReflProbe *best = NULL;
            float best_d = 0;
            kly_vec_foreach(ReflProbe, p, &ps->refls) {
                if ((bake && p->baked == ps->bakes) || (!bake && p->stamp == stamp) || (pass == 0 && p->valid) || (pass == 1 && !p->valid))
                    continue;
                float dd = kly_v3_len2(p->center);
                if (!best || dd < best_d) best = p, best_d = dd;
            }
            if (!best || (budget != KLY_PROBE_BAKE && used + 4 > budget)) break;
            capture_reflection(ps, g, scene, shadows, best);
            best->stamp = stamp;
            best->baked = ps->bakes;
            used += 4;
            captured++;
        }
    }
    /* grid probes: round-robin over the stale ones (never captured first) */
    for (int pass = 0; pass < 2; pass++) {
        kly_vec_foreach(ProbeGrid, gr, &ps->grids) {
            for (uint32_t k = 0; k < gr->count; k++) {
                if (budget != KLY_PROBE_BAKE && used >= budget) break;
                uint32_t i = (gr->cursor + k) % gr->count;
                if (bake ? pass == 1 : gr->stamp[i] == stamp || (pass == 0 && gr->stamp[i] != 0)) continue;
                capture_grid_probe(ps, g, scene, shadows, gr, i);
                gr->stamp[i] = stamp;
                if (pass == 1) gr->cursor = (i + 1) % gr->count;
                used++;
                captured++;
            }
        }
    }
    kly_rg_pop_scope(g);
    uint32_t pending = 0;
    kly_vec_foreach(ProbeGrid, gr, &ps->grids) for (uint32_t k = 0; k < gr->count; k++) pending += gr->stamp[k] != stamp;
    kly_vec_foreach(ReflProbe, p, &ps->refls) pending += p->stamp != stamp;
    ps->stats.captured = captured;
    ps->stats.pending = pending;
}

static uint64_t hash_q(uint64_t h, const float *v, uint32_t n, float scale) {
    for (uint32_t i = 0; i < n; i++) {
        int32_t q = (int32_t)lrintf(v[i] * scale);
        h = kly_hash_bytes(&q, sizeof q, h);
    }
    return h;
}

uint64_t kly_probe_lighting_hash(const KlyRenderView *v) {
    uint64_t h = 0x70726f6265ull;
    h = hash_q(h, &v->sun_direction.x, 3, 200.0f);
    h = hash_q(h, &v->sun_color.x, 3, 50.0f);
    h = hash_q(h, &v->ambient.x, 3, 200.0f);
    h = hash_q(h, &v->ground_ambient.x, 3, 200.0f);
    if (v->sky) h = hash_q(h, &v->sky->sh[0].x, 9 * 3, 200.0f);
    for (uint32_t i = 0; i < v->light_count; i++) {
        const KlyRenderLight *l = &v->lights[i];
        float x[9] = { l->color.x * l->intensity, l->color.y * l->intensity, l->color.z * l->intensity, l->range,
                       l->inner_angle, l->outer_angle, (float)l->type, l->direction.x, l->direction.y };
        h = hash_q(h, x, 9, 50.0f);
    }
    return h;
}
