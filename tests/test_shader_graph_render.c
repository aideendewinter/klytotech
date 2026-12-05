/* Shader-graph materials on a headless Vulkan device (lavapipe; skipped
 * without one, graph compiles skipped without slangc): the built-in
 * contract material and graph-built PBR / toon materials against the
 * built-in shader with the same inputs (pixel tolerance), vertex offsets in
 * colour, depth and shadow passes, alpha clipping in shadows, a custom
 * Slang node, hot swapping a shader under live materials, the fallback,
 * and every other pass (BASIC path, outlines, motion vectors) with
 * validation (including synchronization) clean.
 *
 * Set KLY_TEST_SHOTS=<dir> to write the images (PPM). */
#include "kly_test.h"
#include "shader_graph_fixtures.h"

#include "kly/fs.h"
#include "kly/log.h"
#include "kly/material.h"
#include "kly/render.h"
#include "kly/terrain_render.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

enum { W = 96, H = 72 };

typedef struct Rgba8 { uint8_t r, g, b, a; } Rgba8;

static KlyRhi *gpu(void) {
    static bool noted;
    KlyRhi *rhi = kly_rhi_create(&(KlyRhiDesc){ .app_name = "test_shader_graph_render", .validation = KLY_RHI_VALIDATION_ON });
    if (!noted) {
        fprintf(stderr, "    note: %s\n", rhi ? "shader graph GPU tests on a Vulkan device" : "no Vulkan device, GPU tests skipped");
        noted = true;
    }
    return rhi;
}

static void gpu_done(KlyRhi *rhi) {
    kly_rhi_wait_idle(rhi);
    uint32_t live[4];
    kly_rhi_live_counts(rhi, live);
    KLY_EXPECT_EQ_INT(live[0] + live[1] + live[2] + live[3], 0);
    KLY_EXPECT_EQ_INT(kly_rhi_validation_errors(rhi), 0);
    kly_rhi_destroy(rhi);
}

static bool have_slangc(void) {
    const char *s = getenv("KLY_SLANGC");
    if (!s || !kly_fs_exists(s)) {
        static bool noted;
        if (!noted) fprintf(stderr, "    note: no slangc (KLY_SLANGC), graph materials skipped\n");
        noted = true;
        return false;
    }
    return true;
}

static void shot(const char *name, const Rgba8 *px) {
    const char *dir = getenv("KLY_TEST_SHOTS");
    if (!dir) return;
    char path[1024];
    snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6 %d %d 255\n", W, H);
    for (int i = 0; i < W * H; i++) fwrite(&px[i], 1, 3, f);
    fclose(f);
}

/* ---- geometry: a box, a UV sphere ---- */

typedef struct Mesh {
    KlyVec3 *pos, *nrm;
    KlyVec2 *uv;
    KlyVec4 *tan;
    uint32_t *idx;
    uint32_t nv, ni;
    KlySubmesh sub;
} Mesh;

static void mesh_free(Mesh *m) {
    kly_free(m->pos);
    kly_free(m->nrm);
    kly_free(m->uv);
    kly_free(m->tan);
    kly_free(m->idx);
}

static KlyMeshData view_of(const Mesh *m) {
    return (KlyMeshData){ .positions = m->pos, .normals = m->nrm, .uvs = m->uv, .tangents = m->tan, .vertex_count = m->nv,
                          .indices = m->idx, .index_count = m->ni, .submeshes = &m->sub, .submesh_count = 1 };
}

static Mesh make_box(KlyVec3 half, uint32_t mat) {
    Mesh m = { 0 };
    m.nv = 24;
    m.ni = 36;
    m.pos = KLY_NEW_ARRAY(KlyVec3, 24);
    m.nrm = KLY_NEW_ARRAY(KlyVec3, 24);
    m.uv = KLY_NEW_ARRAY(KlyVec2, 24);
    m.tan = KLY_NEW_ARRAY(KlyVec4, 24);
    m.idx = KLY_NEW_ARRAY(uint32_t, 36);
    static const float faces[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
    for (int f = 0; f < 6; f++) {
        KlyVec3 n = kly_v3(faces[f][0], faces[f][1], faces[f][2]);
        KlyVec3 u = fabsf(n.y) > 0.5f ? kly_v3(1, 0, 0) : kly_v3(0, 1, 0);
        KlyVec3 v = kly_v3_cross(n, u);
        for (int k = 0; k < 4; k++) {
            float su = (k == 1 || k == 2) ? 1.0f : -1.0f, sv = (k >= 2) ? 1.0f : -1.0f;
            KlyVec3 p = kly_v3_add(n, kly_v3_add(kly_v3_scale(u, su), kly_v3_scale(v, sv)));
            m.pos[f * 4 + k] = kly_v3_mul(p, half);
            m.nrm[f * 4 + k] = n;
            m.uv[f * 4 + k] = kly_v2(su * 0.5f + 0.5f, sv * 0.5f + 0.5f);
            m.tan[f * 4 + k] = kly_v4(u.x, u.y, u.z, 1.0f);
        }
        uint32_t b = (uint32_t)f * 4;
        uint32_t tri[6] = { b, b + 1, b + 2, b, b + 2, b + 3 };
        memcpy(&m.idx[f * 6], tri, sizeof tri);
    }
    m.sub = (KlySubmesh){ 0, 36, mat };
    return m;
}

/* An upward-facing square (one face), uv 0..1. */
static Mesh make_quad(float half, uint32_t mat) {
    Mesh m = make_box(kly_v3(half, 0, half), mat);
    /* the box's +Y face is vertices 8..11, indices 12..17 */
    memmove(m.pos, m.pos + 8, sizeof(KlyVec3) * 4);
    memmove(m.nrm, m.nrm + 8, sizeof(KlyVec3) * 4);
    memmove(m.uv, m.uv + 8, sizeof(KlyVec2) * 4);
    memmove(m.tan, m.tan + 8, sizeof(KlyVec4) * 4);
    uint32_t tri[6] = { 0, 1, 2, 0, 2, 3 };
    memcpy(m.idx, tri, sizeof tri);
    m.nv = 4;
    m.ni = 6;
    m.sub = (KlySubmesh){ 0, 6, mat };
    return m;
}

static Mesh make_sphere(float r, uint32_t mat) {
    enum { SEG = 24, RING = 16 };
    Mesh m = { 0 };
    m.nv = (SEG + 1) * (RING + 1);
    m.ni = SEG * RING * 6;
    m.pos = KLY_NEW_ARRAY(KlyVec3, m.nv);
    m.nrm = KLY_NEW_ARRAY(KlyVec3, m.nv);
    m.uv = KLY_NEW_ARRAY(KlyVec2, m.nv);
    m.tan = KLY_NEW_ARRAY(KlyVec4, m.nv);
    m.idx = KLY_NEW_ARRAY(uint32_t, m.ni);
    uint32_t v = 0, i = 0;
    for (int y = 0; y <= RING; y++)
        for (int x = 0; x <= SEG; x++) {
            float th = (float)y / RING * 3.14159265f, ph = (float)x / SEG * 6.2831853f;
            KlyVec3 n = kly_v3(sinf(th) * cosf(ph), cosf(th), sinf(th) * sinf(ph));
            m.nrm[v] = n;
            m.pos[v] = kly_v3_scale(n, r);
            m.uv[v] = kly_v2((float)x / SEG, (float)y / RING);
            m.tan[v] = kly_v4(-sinf(ph), 0, cosf(ph), 1);
            v++;
        }
    for (int y = 0; y < RING; y++)
        for (int x = 0; x < SEG; x++) {
            uint32_t a = (uint32_t)(y * (SEG + 1) + x), b = a + SEG + 1;
            uint32_t t[6] = { a, a + 1, b, a + 1, b + 1, b };
            memcpy(&m.idx[i], t, sizeof t);
            i += 6;
        }
    m.sub = (KlySubmesh){ 0, m.ni, mat };
    return m;
}

/* A floor (material 0) and an object (material 1). */
typedef struct Scene {
    Mesh floor, obj;
    KlyCookMesh meshes[2];
    KlyCookInstance inst[2];
} Scene;

static void scene_init(Scene *s, bool sphere, KlyMat4 at) {
    memset(s, 0, sizeof *s);
    s->floor = make_box(kly_v3(8, 0.25f, 8), 0);
    s->obj = sphere ? make_sphere(1.2f, 1) : make_box(kly_v3(1, 1, 1), 1);
    s->meshes[0] = (KlyCookMesh){ 1, view_of(&s->floor) };
    s->meshes[1] = (KlyCookMesh){ 2, view_of(&s->obj) };
    s->inst[0] = (KlyCookInstance){ 0, kly_mat4_translate(kly_v3(0, -0.25f, 0)), 1 };
    s->inst[1] = (KlyCookInstance){ 1, at, 2 };
}

static void scene_free(Scene *s) {
    mesh_free(&s->floor);
    mesh_free(&s->obj);
}

static KlyRenderZone *scene_zone(KlyRenderer *r, Scene *s, const KlyMaterialDesc mats[2]) {
    KlyZoneBatch b;
    if (!kly_zone_cook(&(KlyZoneCookDesc){ .meshes = s->meshes, .mesh_count = 2, .instances = s->inst, .instance_count = 2,
                                           .materials = mats, .material_count = 2 }, &b))
        return NULL;
    KlyRenderZone *z = kly_renderer_zone_create(r, &b, mats, 2);
    kly_zone_batch_free(&b);
    return z;
}

typedef struct CopyTex { KlyRgTexture src; KlyRgBuffer dst; } CopyTex;
static void exec_copy_tex(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const CopyTex *d = data;
    kly_cmd_copy_texture_to_buffer(cmd, kly_rg_get_texture(ctx, d->src), 0, 0, kly_rg_get_buffer(ctx, d->dst), 0);
}

typedef struct RenderOpts {
    KlyRenderPath path;
    float time;
    bool outline;
    KlyViewHistory *history;
    KlyVec3 eye;
} RenderOpts;

/* One frame of the zone; pixels copied into out. */
static void render(KlyRhi *rhi, KlyRenderer *r, KlyRenderZone *z, const RenderOpts *o, Rgba8 *out) {
    KlyBuffer px = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = W * H * 4, .memory = KLY_MEMORY_READBACK, .name = "px" });
    KlyRenderGraph *g = kly_rg_create(rhi);
    kly_rhi_frame_begin(rhi);
    KlyVec3 eye = o->eye.x || o->eye.y || o->eye.z ? o->eye : kly_v3(0, 3.5f, 7);
    KlyViewZone vz = { z, kly_v3_scale(eye, -1.0f) };
    KlyRenderView v = {
        .view = kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3_sub(kly_v3(0, 0.6f, 0), eye), kly_v3(0, 1, 0)),
        .proj = kly_mat4_perspective(50 * KLY_DEG2RAD, (float)W / H, 0.1f, 100.0f),
        .width = W, .height = H, .clear_color = { 0.4f, 0.55f, 0.75f, 1 },
        .sun_direction = kly_v3_norm(kly_v3(-0.5f, 1.0f, 0.4f)), .sun_color = { 2.0f, 1.9f, 1.8f },
        .ambient = { 0.3f, 0.32f, 0.4f }, .zones = &vz, .zone_count = 1,
        .cull_flags = KLY_CULL_FRUSTUM, .path = o->path ? o->path : KLY_RENDER_PATH_FULL,
        .camera_position = { eye.x, eye.y, eye.z }, .time_s = o->time, .history = o->history,
        .flags = KLY_VIEW_NO_BLOOM,
    };
    KlyViewOutputs vo = kly_render_add_view(g, r, &v, "main");
    KlyRgTexture color = vo.color;
    if (o->outline) kly_render_add_outline(g, r, &v, color, vo.depth, kly_v4(1, 0.6f, 0, 1));
    CopyTex d = { color, kly_rg_import_buffer(g, "readback", px, 0, KLY_RHI_ACCESS_HOST_READ, KLY_RHI_ACCESS_HOST_READ) };
    KlyRgPass p = kly_rg_add_pass(g, "readback", KLY_QUEUE_GRAPHICS, exec_copy_tex, &d, sizeof d);
    kly_rg_use_texture(g, p, color, KLY_RHI_ACCESS_TRANSFER_READ);
    kly_rg_use_buffer(g, p, d.dst, KLY_RHI_ACCESS_TRANSFER_WRITE);
    KlySyncPoint sp = kly_rg_execute(g);
    kly_rhi_frame_end(rhi);
    kly_rhi_sync_wait(rhi, sp);
    memcpy(out, kly_rhi_buffer_map(rhi, px), W * H * 4);
    kly_rg_destroy(g);
    kly_rhi_buffer_destroy(rhi, px);
}

static float lum(Rgba8 p) { return 0.2126f * p.r + 0.7152f * p.g + 0.0722f * p.b; }

/* Largest and mean per-channel difference. */
static void diff(const Rgba8 *a, const Rgba8 *b, int *max, float *mean) {
    *max = 0;
    double sum = 0;
    for (int i = 0; i < W * H; i++) {
        int d[3] = { abs(a[i].r - b[i].r), abs(a[i].g - b[i].g), abs(a[i].b - b[i].b) };
        for (int k = 0; k < 3; k++) {
            *max = KLY_MAX(*max, d[k]);
            sum += d[k];
        }
    }
    *mean = (float)(sum / (W * H * 3));
}

/* ---- compiling graphs ---- */

typedef struct Compiled {
    KlyShaderGraphOutput out;
    uint32_t handle;
    KlyBuffer params;
} Compiled;

static bool compile_graph(KlyRenderer *r, KlyGraph *g, uint64_t key, Compiled *c) {
    memset(c, 0, sizeof *c);
    char cache[1024];
    snprintf(cache, sizeof cache, "%s/sg_render_cache", kly_test_tmpdir());
    if (!kly_shader_graph_build(g, &(KlyShaderCompileDesc){ .cache_dir = cache }, &c->out)) {
        kly_vec_foreach(KlyGraphDiag, d, &c->out.diags) fprintf(stderr, "    diag node %u: %s\n", d->node, d->msg);
        return false;
    }
    c->handle = kly_renderer_material_shader_set(r, key, &(KlyMaterialShaderDesc){ c->out.data.spirv, c->out.data.spirv_size,
                                                                                   kly_material_shader_tag(&c->out.data), "test",
                                                                                   c->out.data.flags });
    if (c->out.data.param_words) {
        uint32_t *w = KLY_NEW_ARRAY(uint32_t, c->out.data.param_words);
        kly_material_params_pack(&c->out.data, NULL, NULL, NULL, w);
        c->params = kly_renderer_material_params_create(r, w, c->out.data.param_words);
        kly_free(w);
    }
    return kly_renderer_material_shader_ready(r, c->handle);
}

static KlyMaterialDesc graph_desc(const KlyRhi *rhi, const Compiled *c) {
    KlyMaterialDesc d = { .base_color = c->out.data.fallback_color, .roughness = c->out.data.fallback_roughness,
                          .metallic = c->out.data.fallback_metallic, .base_color_texture = KLY_BINDLESS_NONE,
                          .flags = c->out.data.flags & (KLY_RENDER_MATERIAL_PIPELINE_MASK | KLY_RENDER_MATERIAL_UNLIT),
                          .alpha_cutoff = c->out.data.alpha_cutoff, .shader = c->handle,
                          .params = c->params.id ? kly_rhi_buffer_bindless((KlyRhi *)rhi, c->params) : KLY_BINDLESS_NONE };
    return d;
}

static void compiled_free(KlyRhi *rhi, Compiled *c) {
    kly_rhi_buffer_destroy(rhi, c->params);
    kly_shader_graph_output_free(&c->out);
}

static const KlyMaterialDesc g_floor = { .base_color = { 0.6f, 0.6f, 0.6f, 1 }, .roughness = 0.9f, .base_color_texture = KLY_BINDLESS_NONE };

/* ---- tests ---- */

/* Without slangc nothing compiles graphs, but materials can still name
 * shaders: unknown or unavailable ones draw with their own factors through
 * the built-in shader, pixel for pixel. */
KLY_TEST(shader_graph_unavailable_shader_falls_back) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r);
    /* the contract is checked at build time (material_default.slang) */
    size_t n = 0;
    KLY_EXPECT(kly_rhi_embedded_shader("material_default.fs_lit", &n) && n);
    Scene s;
    scene_init(&s, true, kly_mat4_translate(kly_v3(0, 1.3f, 0)));
    KlyMaterialDesc mats[2] = { g_floor, { .base_color = { 0.8f, 0.3f, 0.2f, 1 }, .roughness = 0.4f, .metallic = 0.0f,
                                           .base_color_texture = KLY_BINDLESS_NONE } };
    KlyRenderZone *z = scene_zone(r, &s, mats);
    Rgba8 *a = KLY_NEW_ARRAY(Rgba8, W * H), *b = KLY_NEW_ARRAY(Rgba8, W * H);
    render(rhi, r, z, &(RenderOpts){ 0 }, a);
    kly_renderer_zone_destroy(r, z);
    /* a material naming an unknown shader handle falls back to its factors */
    mats[1].shader = 7;
    mats[1].params = KLY_BINDLESS_NONE;
    z = scene_zone(r, &s, mats);
    render(rhi, r, z, &(RenderOpts){ 0 }, b);
    int mx;
    float mean;
    diff(a, b, &mx, &mean);
    KLY_EXPECT_EQ_INT(mx, 0);
    KLY_EXPECT(!kly_renderer_material_shader_ready(r, 7));
    KLY_EXPECT_EQ_INT(kly_renderer_material_shader_find(r, 42), 0);
    kly_renderer_zone_destroy(r, z);
    kly_free(a);
    kly_free(b);
    scene_free(&s);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}

/* A graph with constant base colour, metallic and roughness through the PBR
 * output renders like the built-in shader with the same factors. */
KLY_TEST(shader_graph_pbr_matches_builtin_pbr) {
    if (!have_slangc()) return;
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    SgEnv e = sg_env();
    const float base[4] = { 0.8f, 0.3f, 0.2f, 1 };
    KlyGraph *g = sg_graph_pbr_constant(&e, base, 0.25f, 0.4f);
    Compiled c;
    KLY_REQUIRE(compile_graph(r, g, 101, &c));
    Scene s;
    scene_init(&s, true, kly_mat4_translate(kly_v3(0, 1.3f, 0)));
    KlyMaterialDesc builtin[2] = { g_floor, { .base_color = { base[0], base[1], base[2], 1 }, .roughness = 0.4f, .metallic = 0.25f,
                                              .base_color_texture = KLY_BINDLESS_NONE } };
    KlyMaterialDesc graph[2] = { g_floor, graph_desc(rhi, &c) };
    KlyRenderZone *za = scene_zone(r, &s, builtin), *zb = scene_zone(r, &s, graph);
    Rgba8 *a = KLY_NEW_ARRAY(Rgba8, W * H), *b = KLY_NEW_ARRAY(Rgba8, W * H);
    render(rhi, r, za, &(RenderOpts){ 0 }, a);
    render(rhi, r, zb, &(RenderOpts){ 0 }, b);
    shot("sg_pbr_builtin", a);
    shot("sg_pbr_graph", b);
    int mx;
    float mean;
    diff(a, b, &mx, &mean);
    if (mx > 2 || mean > 0.2f) fprintf(stderr, "    graph vs built-in PBR: max %d, mean %.3f\n", mx, (double)mean);
    KLY_EXPECT(mx <= 2);
    KLY_EXPECT(mean <= 0.2f);
    /* the object is actually lit (not the sky) */
    KLY_EXPECT(lum(a[(H / 2) * W + W / 2]) > 30);
    kly_renderer_zone_destroy(r, za);
    kly_renderer_zone_destroy(r, zb);
    kly_free(a);
    kly_free(b);
    scene_free(&s);
    KLY_EXPECT_EQ_INT(kly_rhi_validation_errors(rhi), 0);
    compiled_free(rhi, &c);
    kly_graph_destroy(g);
    sg_env_free(&e);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}

/* The toon output with constant wrap and bands matches the built-in
 * stylized terms (KlyMaterialDesc.wrap / .toon). */
KLY_TEST(shader_graph_toon_matches_builtin_stylized) {
    if (!have_slangc()) return;
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    SgEnv e = sg_env();
    KlyGraph *g = kly_graph_create(e.type);
    KlyGraphId out = sg_add(g, "output.toon", 0, 0);
    sg_set4(&e, g, out, "base_color", 0.9f, 0.6f, 0.4f, 1);
    sg_setf(&e, g, out, "roughness", 0.7f);
    sg_setf(&e, g, out, "wrap", 0.4f);
    sg_setf(&e, g, out, "bands", 3);
    Compiled c;
    KLY_REQUIRE(compile_graph(r, g, 102, &c));
    Scene s;
    scene_init(&s, true, kly_mat4_translate(kly_v3(0, 1.3f, 0)));
    KlyMaterialDesc builtin[2] = { g_floor, { .base_color = { 0.9f, 0.6f, 0.4f, 1 }, .roughness = 0.7f, .wrap = 0.4f, .toon = 3,
                                              .base_color_texture = KLY_BINDLESS_NONE } };
    KlyMaterialDesc plain[2] = { g_floor, { .base_color = { 0.9f, 0.6f, 0.4f, 1 }, .roughness = 0.7f,
                                            .base_color_texture = KLY_BINDLESS_NONE } };
    KlyMaterialDesc graph[2] = { g_floor, graph_desc(rhi, &c) };
    KlyRenderZone *za = scene_zone(r, &s, builtin), *zb = scene_zone(r, &s, graph), *zc = scene_zone(r, &s, plain);
    Rgba8 *a = KLY_NEW_ARRAY(Rgba8, W * H), *b = KLY_NEW_ARRAY(Rgba8, W * H), *p = KLY_NEW_ARRAY(Rgba8, W * H);
    render(rhi, r, za, &(RenderOpts){ 0 }, a);
    render(rhi, r, zb, &(RenderOpts){ 0 }, b);
    render(rhi, r, zc, &(RenderOpts){ 0 }, p);
    shot("sg_toon_graph", b);
    int mx;
    float mean;
    diff(a, b, &mx, &mean);
    if (mx > 2) fprintf(stderr, "    toon graph vs built-in stylized: max %d, mean %.3f\n", mx, (double)mean);
    KLY_EXPECT(mx <= 2);
    /* and it is not plain PBR */
    diff(p, b, &mx, &mean);
    KLY_EXPECT(mx > 10);
    kly_renderer_zone_destroy(r, za);
    kly_renderer_zone_destroy(r, zb);
    kly_renderer_zone_destroy(r, zc);
    kly_free(a);
    kly_free(b);
    kly_free(p);
    scene_free(&s);
    compiled_free(rhi, &c);
    kly_graph_destroy(g);
    sg_env_free(&e);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}

/* A constant object-space vertex offset draws (colour, depth and shadow)
 * exactly like the geometry moved there. */
KLY_TEST(shader_graph_vertex_offset_moves_geometry_and_shadows) {
    if (!have_slangc()) return;
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    SgEnv e = sg_env();
    const float base[4] = { 0.3f, 0.6f, 0.9f, 1 };
    KlyGraph *g = sg_graph_pbr_constant(&e, base, 0.0f, 0.6f);
    KlyGraphId out = kly_graph_node_at(g, 0).id;
    sg_set3(&e, g, out, "vertex_offset", 0, 1.0f, 0);
    Compiled c;
    KLY_REQUIRE(compile_graph(r, g, 103, &c));
    KLY_EXPECT(c.out.data.flags & KLY_MATERIAL_SHADER_VERTEX_OFFSET);
    Scene moved, offset;
    scene_init(&moved, false, kly_mat4_translate(kly_v3(0, 2.0f, 0)));
    scene_init(&offset, false, kly_mat4_translate(kly_v3(0, 1.0f, 0)));
    KlyMaterialDesc builtin[2] = { g_floor, { .base_color = { base[0], base[1], base[2], 1 }, .roughness = 0.6f,
                                              .base_color_texture = KLY_BINDLESS_NONE } };
    KlyMaterialDesc graph[2] = { g_floor, graph_desc(rhi, &c) };
    KlyRenderZone *za = scene_zone(r, &moved, builtin), *zb = scene_zone(r, &offset, graph);
    Rgba8 *a = KLY_NEW_ARRAY(Rgba8, W * H), *b = KLY_NEW_ARRAY(Rgba8, W * H);
    render(rhi, r, za, &(RenderOpts){ 0 }, a);
    render(rhi, r, zb, &(RenderOpts){ 0 }, b);
    shot("sg_offset_builtin", a);
    shot("sg_offset_graph", b);
    int mx;
    float mean;
    diff(a, b, &mx, &mean);
    if (mx > 3) fprintf(stderr, "    vertex offset vs moved: max %d, mean %.3f\n", mx, (double)mean);
    KLY_EXPECT(mx <= 3);
    KLY_EXPECT(mean <= 0.3f);
    kly_renderer_zone_destroy(r, za);
    kly_renderer_zone_destroy(r, zb);
    kly_free(a);
    kly_free(b);
    scene_free(&moved);
    scene_free(&offset);
    compiled_free(rhi, &c);
    kly_graph_destroy(g);
    sg_env_free(&e);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}

/* A slab with checkerboard alpha (masked) casts a checkered shadow; the
 * same slab opaque casts a solid one. */
KLY_TEST(shader_graph_alpha_clip_holds_in_shadows) {
    if (!have_slangc()) return;
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    SgEnv e = sg_env();
    KlyGraph *g = kly_graph_create(e.type);
    KlyGraphId out = sg_add(g, "output.pbr", 0, 0);
    sg_setf(&e, g, out, "blend", 1);
    sg_set4(&e, g, out, "base_color", 0.9f, 0.9f, 0.9f, 1);
    KlyGraphId chk = sg_add(g, "pattern.checker", -200, 0);
    sg_set4(&e, g, chk, "color_a", 0, 0, 0, 0);
    sg_set4(&e, g, chk, "color_b", 1, 1, 1, 1);
    sg_set(&e, g, chk, "frequency", (float[]){ 4, 4 }, 2, NULL);
    KlyGraphId a = sg_add(g, "math.swizzle", -100, 0);
    sg_sets(&e, g, a, "mask", "a");
    sg_link(g, chk, "out", a, "in");
    sg_link(g, a, "out", out, "alpha");
    Compiled c;
    KLY_REQUIRE(compile_graph(r, g, 104, &c));
    KLY_EXPECT(c.out.data.flags & KLY_RENDER_MATERIAL_ALPHA_MASK);
    /* a thin slab high above the floor; the camera looks down at the floor */
    Scene s;
    memset(&s, 0, sizeof s);
    s.floor = make_box(kly_v3(8, 0.25f, 8), 0);
    s.obj = make_quad(2, 1);
    s.meshes[0] = (KlyCookMesh){ 1, view_of(&s.floor) };
    s.meshes[1] = (KlyCookMesh){ 2, view_of(&s.obj) };
    s.inst[0] = (KlyCookInstance){ 0, kly_mat4_translate(kly_v3(0, -0.25f, 0)), 1 };
    s.inst[1] = (KlyCookInstance){ 1, kly_mat4_translate(kly_v3(2.5f, 3.0f, -2.0f)), 2 };
    KlyMaterialDesc masked[2] = { g_floor, graph_desc(rhi, &c) };
    KlyMaterialDesc opaque[2] = { g_floor, { .base_color = { 0.9f, 0.9f, 0.9f, 1 }, .roughness = 0.5f,
                                             .base_color_texture = KLY_BINDLESS_NONE } };
    KlyRenderZone *zm = scene_zone(r, &s, masked), *zo = scene_zone(r, &s, opaque);
    Rgba8 *im = KLY_NEW_ARRAY(Rgba8, W * H), *io = KLY_NEW_ARRAY(Rgba8, W * H);
    RenderOpts ro = { .eye = { -3, 6, 6 } };
    render(rhi, r, zm, &ro, im);
    render(rhi, r, zo, &ro, io);
    shot("sg_clip_shadow_masked", im);
    shot("sg_clip_shadow_opaque", io);
    /* floor pixels in the opaque slab's shadow (darker than the lit floor,
     * brighter than the background); in the masked image a good part of
     * them are lit through the holes */
    uint32_t shadow = 0, lit_through = 0;
    for (int i = 0; i < W * H; i++) {
        float lo = lum(io[i]), lm = lum(im[i]);
        if (lo < 80 || lo > 150) continue;
        shadow++;
        if (lm > lo + 40) lit_through++;
    }
    if (!(shadow > 40 && lit_through > shadow / 6)) fprintf(stderr, "    shadow %u, lit through holes %u\n", shadow, lit_through);
    KLY_EXPECT(shadow > 40);
    KLY_EXPECT(lit_through > shadow / 6);
    kly_renderer_zone_destroy(r, zm);
    kly_renderer_zone_destroy(r, zo);
    kly_free(im);
    kly_free(io);
    scene_free(&s);
    compiled_free(rhi, &c);
    kly_graph_destroy(g);
    sg_env_free(&e);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}

/* Custom Slang code: red on one half of the UVs, green on the other. */
static KlyGraph *custom_graph(const SgEnv *e, const char *code) {
    KlyGraph *g = kly_graph_create(e->type);
    KlyGraphId out = sg_add(g, "output.unlit", 400, 0);
    KlyGraphId cu = sg_add(g, "custom.slang", 0, 0);
    sg_sets(e, g, cu, "inputs", "float2 uv");
    sg_sets(e, g, cu, "outputs", "color c");
    sg_sets(e, g, cu, "code", code);
    KlyGraphId uv = sg_add(g, "input.uv", -200, 0);
    sg_link(g, uv, "uv", cu, "uv");
    sg_link(g, cu, "c", out, "color");
    return g;
}

KLY_TEST(shader_graph_custom_node_and_hot_swap) {
    if (!have_slangc()) return;
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    SgEnv e = sg_env();
    KlyGraph *g1 = custom_graph(&e, "c = uv.x < 0.5 ? float4(1, 0, 0, 1) : float4(0, 1, 0, 1);");
    KlyGraph *g2 = custom_graph(&e, "c = float4(0, 0, 1, 1);");
    Compiled c1, c2;
    KLY_REQUIRE(compile_graph(r, g1, 105, &c1));
    Scene s;
    scene_init(&s, false, kly_mat4_translate(kly_v3(0, 1.2f, 0)));
    KlyMaterialDesc mats[2] = { g_floor, graph_desc(rhi, &c1) };
    mats[1].base_color = kly_v4(1, 1, 0, 1); /* fallback: yellow */
    KlyRenderZone *z = scene_zone(r, &s, mats);
    Rgba8 *a = KLY_NEW_ARRAY(Rgba8, W * H);
    render(rhi, r, z, &(RenderOpts){ 0 }, a);
    shot("sg_custom", a);
    uint32_t red = 0, green = 0, blue = 0, yellow = 0;
    for (int i = 0; i < W * H; i++) {
        red += a[i].r > 150 && a[i].g < 60 && a[i].b < 60;
        green += a[i].g > 150 && a[i].r < 60 && a[i].b < 60;
    }
    KLY_EXPECT(red > 50);
    KLY_EXPECT(green > 50);
    /* hot swap: the same key, new code; the zone is not rebuilt */
    KLY_REQUIRE(compile_graph(r, g2, 105, &c2));
    KLY_EXPECT_EQ_INT(c2.handle, c1.handle);
    KLY_EXPECT_EQ_INT(kly_renderer_material_shader_revision(r, c1.handle), 2);
    render(rhi, r, z, &(RenderOpts){ 0 }, a);
    for (int i = 0; i < W * H; i++) blue += a[i].b > 150 && a[i].r < 60 && a[i].g < 60;
    KLY_EXPECT(blue > 100);
    /* cleared (a failed compile): the material's own factors */
    kly_renderer_material_shader_clear(r, 105);
    KLY_EXPECT(!kly_renderer_material_shader_ready(r, c1.handle));
    render(rhi, r, z, &(RenderOpts){ 0 }, a);
    for (int i = 0; i < W * H; i++) yellow += a[i].r > 100 && a[i].g > 100 && a[i].b < 60;
    KLY_EXPECT(yellow > 100);
    kly_renderer_zone_destroy(r, z);
    kly_free(a);
    scene_free(&s);
    compiled_free(rhi, &c1);
    compiled_free(rhi, &c2);
    kly_graph_destroy(g1);
    kly_graph_destroy(g2);
    sg_env_free(&e);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}

/* Every pass with graph materials: BASIC path, selection outline, TAA with
 * motion vectors of a moving zone, transparent graphs; validation clean. */
KLY_TEST(shader_graph_every_pass_is_valid) {
    if (!have_slangc()) return;
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    SgEnv e = sg_env();
    KlyGraph *pond = sg_graph_pond(&e), *portal = sg_graph_portal(&e);
    Compiled cp, cq;
    KLY_REQUIRE(compile_graph(r, pond, 106, &cp));
    KLY_REQUIRE(compile_graph(r, portal, 107, &cq));
    Scene s;
    scene_init(&s, true, kly_mat4_translate(kly_v3(0, 1.3f, 0)));
    KlyMaterialDesc mats[2] = { graph_desc(rhi, &cq), graph_desc(rhi, &cp) };
    mats[1].flags |= KLY_RENDER_MATERIAL_ALPHA_BLEND;
    KlyRenderZone *z = scene_zone(r, &s, mats);
    Rgba8 *a = KLY_NEW_ARRAY(Rgba8, W * H), *b = KLY_NEW_ARRAY(Rgba8, W * H);
    render(rhi, r, z, &(RenderOpts){ .path = KLY_RENDER_PATH_BASIC, .outline = true }, a);
    KlyViewHistory *h = kly_view_history_create(r);
    for (int f = 0; f < 3; f++) {
        KlyMat4 m = kly_mat4_translate(kly_v3(0.1f * (float)f, 1.3f, 0));
        kly_renderer_zone_set_transforms(z, 1, 1, &m);
        render(rhi, r, z, &(RenderOpts){ .history = h, .time = 0.5f * (float)f, .outline = true }, b);
    }
    shot("sg_every_pass", b);
    KLY_EXPECT(lum(b[(H / 2) * W + W / 2]) > 5);
    kly_view_history_destroy(r, h);
    kly_renderer_zone_destroy(r, z);
    kly_free(a);
    kly_free(b);
    scene_free(&s);
    compiled_free(rhi, &cp);
    compiled_free(rhi, &cq);
    kly_graph_destroy(pond);
    kly_graph_destroy(portal);
    sg_env_free(&e);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}


/* ---- vertex attributes, animated offsets, live parameter blocks ---- */

static float sg_half(uint16_t h) {
    uint32_t sg = (uint32_t)(h >> 15) << 31, e = (h >> 10) & 31, m = h & 1023, f;
    if (e == 0) f = sg;
    else if (e == 31) f = sg | 0x7f800000u | (m << 13);
    else f = sg | ((e + 112) << 23) | (m << 13);
    float out;
    memcpy(&out, &f, 4);
    return out;
}

/* Vertex Color and UV set 1 reach a graph from the mesh (the second set and
 * the colours end to end through the batch), and an unlit graph shows them;
 * the material contract's terrain-layer entry points link into a pipeline. */
KLY_TEST(shader_graph_vertex_color_and_uv1_nodes) {
    if (!have_slangc()) return;
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    SgEnv e = sg_env();
    for (int which = 0; which < 2; which++) {
        KlyGraph *g = kly_graph_create(e.type);
        KlyGraphId out = sg_add(g, "output.unlit", 400, 0);
        KlyGraphId src = which == 0 ? sg_add(g, "input.vertex_color", 0, 0) : sg_add(g, "input.uv", 0, 0);
        if (which == 0) {
            sg_link(g, src, "color", out, "color");
        } else {
            sg_setf(&e, g, src, "set", 1);
            sg_link(g, src, "uv", out, "color"); /* (u, v, 0, 1) */
        }
        Compiled c;
        KLY_REQUIRE(compile_graph(r, g, 900 + (uint64_t)which, &c));
        KLY_EXPECT(kly_renderer_terrain_layer_pipeline(r, c.handle).id != 0);
        Scene sc;
        scene_init(&sc, false, kly_mat4_translate(kly_v3(0, 1.0f, 0)));
        KlyVec4 *col = KLY_NEW_ARRAY(KlyVec4, sc.obj.nv);
        KlyVec2 *uv1 = KLY_NEW_ARRAY(KlyVec2, sc.obj.nv);
        for (uint32_t i = 0; i < sc.obj.nv; i++) col[i] = kly_v4(0.0f, 0.8f, 0.3f, 1), uv1[i] = kly_v2(0.9f, 0.1f);
        sc.meshes[1].data.colors = col;
        sc.meshes[1].data.uvs1 = uv1;
        KlyMaterialDesc mats[2] = { g_floor, graph_desc(rhi, &c) };
        KlyRenderZone *z = scene_zone(r, &sc, mats);
        Rgba8 *px = KLY_NEW_ARRAY(Rgba8, W * H);
        render(rhi, r, z, &(RenderOpts){ 0 }, px);
        shot(which ? "sg_uv1" : "sg_vertex_color", px);
        Rgba8 mid = px[(H / 2 - 4) * W + W / 2];
        fprintf(stderr, "    %s: object pixel %d,%d,%d\n", which ? "uv1" : "vertex colour", mid.r, mid.g, mid.b);
        if (which == 0) KLY_EXPECT(mid.g > 150 && mid.r < 60 && mid.b > 50 && mid.b < 160);
        else KLY_EXPECT(mid.r > 180 && mid.g > 40 && mid.g < 120 && mid.b < 30);
        kly_free(px);
        kly_renderer_zone_destroy(r, z);
        kly_free(col);
        kly_free(uv1);
        scene_free(&sc);
        compiled_free(rhi, &c);
        kly_graph_destroy(g);
    }
    sg_env_free(&e);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}

/* An animated vertex offset (moving with presentation time) on a still
 * zone gets motion vectors: the velocity pass draws its groups, the
 * previous end evaluated at the previous frame's time, while the still
 * floor writes none. */
KLY_TEST(shader_graph_animated_offset_motion_vectors) {
    if (!have_slangc()) return;
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KlyRenderSettings rs = *kly_renderer_settings(r);
    rs.aa = KLY_AA_TAA;
    kly_renderer_set_settings(r, &rs);
    SgEnv e = sg_env();
    const float base[4] = { 0.8f, 0.4f, 0.2f, 1 };
    KlyGraph *g = sg_graph_pbr_constant(&e, base, 0.0f, 0.6f);
    KlyGraphId out = kly_graph_node_at(g, 0).id;
    KlyGraphId t = sg_add(g, "input.time", 0, 300), cmb = sg_add(g, "math.combine", 100, 300);
    sg_link(g, t, "time", cmb, "x"); /* slides along +X by 1 m per second */
    sg_link(g, cmb, "xyz", out, "vertex_offset");
    Compiled c;
    KLY_REQUIRE(compile_graph(r, g, 950, &c));
    KLY_EXPECT((c.out.data.flags & KLY_MATERIAL_SHADER_VERTEX_OFFSET) && (c.out.data.flags & KLY_MATERIAL_SHADER_USES_TIME));
    Scene sc;
    scene_init(&sc, false, kly_mat4_translate(kly_v3(0, 1.0f, 0)));
    KlyMaterialDesc mats[2] = { g_floor, graph_desc(rhi, &c) };
    KlyRenderZone *z = scene_zone(r, &sc, mats);
    KlyViewHistory *h = kly_view_history_create(r);
    KlyBuffer vel = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = W * H * 4, .memory = KLY_MEMORY_READBACK, .name = "vel" });
    KlyVec3 eye = kly_v3(0, 3.5f, 7);
    float obj_v = 0, floor_v = 0;
    bool drawn = false;
    for (int f = 0; f < 3; f++) {
        KlyRenderGraph *rg = kly_rg_create(rhi);
        kly_rhi_frame_begin(rhi);
        KlyViewZone vz = { z, kly_v3_scale(eye, -1.0f) };
        KlyRenderView v = {
            .view = kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3_sub(kly_v3(0, 0.6f, 0), eye), kly_v3(0, 1, 0)),
            .proj = kly_mat4_perspective(50 * KLY_DEG2RAD, (float)W / H, 0.1f, 100.0f),
            .width = W, .height = H, .clear_color = { 0.4f, 0.55f, 0.75f, 1 },
            .sun_direction = { 0, 1, 0 }, .sun_color = { 1, 1, 1 }, .ambient = { 0.3f, 0.3f, 0.3f },
            .zones = &vz, .zone_count = 1, .cull_flags = KLY_CULL_FRUSTUM, .path = KLY_RENDER_PATH_FULL,
            .camera_position = { eye.x, eye.y, eye.z }, .time_s = 0.05f * (float)f, .history = h, .flags = KLY_VIEW_NO_BLOOM,
        };
        KlyViewOutputs vo = kly_render_add_view(rg, r, &v, "main");
        if (f == 2) {
            drawn = vo.velocity.id != 0;
            if (drawn) {
                CopyTex d = { vo.velocity, kly_rg_import_buffer(rg, "readback", vel, 0, KLY_RHI_ACCESS_HOST_READ, KLY_RHI_ACCESS_HOST_READ) };
                KlyRgPass p = kly_rg_add_pass(rg, "readback", KLY_QUEUE_GRAPHICS, exec_copy_tex, &d, sizeof d);
                kly_rg_use_texture(rg, p, vo.velocity, KLY_RHI_ACCESS_TRANSFER_READ);
                kly_rg_use_buffer(rg, p, d.dst, KLY_RHI_ACCESS_TRANSFER_WRITE);
            }
        }
        KlySyncPoint sp = kly_rg_execute(rg);
        kly_rhi_frame_end(rhi);
        kly_rhi_sync_wait(rhi, sp);
        kly_rg_destroy(rg);
    }
    KLY_REQUIRE(drawn); /* a still zone with an animated offset: the velocity pass ran */
    const uint16_t *mv = kly_rhi_buffer_map(rhi, vel);
    /* the object (moving right, so the previous position is to the left: x < 0) and the floor */
    obj_v = sg_half(mv[((H / 2 - 4) * W + W / 2) * 2]);
    floor_v = sg_half(mv[((H - 3) * W + W / 2) * 2]);
    fprintf(stderr, "    animated offset: object motion %.4f, floor %.1f\n", (double)obj_v, (double)floor_v);
    KLY_EXPECT(obj_v < -0.003f && obj_v > -0.2f);
    KLY_EXPECT(floor_v > 30000.0f); /* not written: camera motion from depth */
    kly_rhi_buffer_destroy(rhi, vel);
    kly_view_history_destroy(r, h);
    kly_renderer_zone_destroy(r, z);
    scene_free(&sc);
    compiled_free(rhi, &c);
    kly_graph_destroy(g);
    sg_env_free(&e);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}

/* A loaded zone's material swaps its parameter block live (what the
 * runtime does when a .kmat is recooked): the next frame draws the new
 * value; a blend-mode change re-keys the material's draw groups, so the
 * same zone draws it transparent at once (no re-cook). */
KLY_TEST(shader_graph_zone_parameter_blocks_update_live) {
    if (!have_slangc()) return;
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    SgEnv e = sg_env();
    KlyGraph *g = kly_graph_create(e.type);
    KlyGraphId out = sg_add(g, "output.unlit", 400, 0), pc = sg_add(g, "param.color", 0, 0);
    sg_sets(&e, g, pc, "name", "tint");
    sg_set4(&e, g, pc, "value", 1, 0, 0, 1);
    sg_link(g, pc, "out", out, "color");
    sg_setf(&e, g, out, "alpha", 0.5f); /* drawn once the material blends */
    Compiled c;
    KLY_REQUIRE(compile_graph(r, g, 960, &c));
    Scene sc;
    scene_init(&sc, false, kly_mat4_translate(kly_v3(0, 1.0f, 0)));
    KlyMaterialDesc mats[2] = { g_floor, graph_desc(rhi, &c) };
    KlyRenderZone *z = scene_zone(r, &sc, mats);
    kly_renderer_zone_adopt_material_params(z, 1, c.params); /* the zone owns the block now */
    c.params = (KlyBuffer){ 0 };
    Rgba8 *px = KLY_NEW_ARRAY(Rgba8, W * H);
    render(rhi, r, z, &(RenderOpts){ 0 }, px);
    Rgba8 before = px[(H / 2 - 4) * W + W / 2];
    KlyMaterialFile mf;
    kly_material_file_init(&mf);
    kly_material_file_set(&mf, "tint", (float[4]){ 0, 0, 1, 1 }, 4);
    uint32_t *w = KLY_NEW_ARRAY(uint32_t, c.out.data.param_words);
    kly_material_params_pack(&c.out.data, &mf, NULL, NULL, w);
    KlyBuffer nb = kly_renderer_material_params_create(r, w, c.out.data.param_words);
    kly_free(w);
    KlyMaterialDesc d;
    KLY_REQUIRE(kly_renderer_zone_material(z, 1, &d));
    d.params = kly_rhi_buffer_bindless(rhi, nb);
    kly_renderer_zone_adopt_material_params(z, 1, nb);
    KlyMaterialDesc all[2];
    kly_renderer_zone_material(z, 0, &all[0]);
    all[1] = d;
    KLY_REQUIRE(kly_renderer_zone_update_materials(z, all, 2));
    render(rhi, r, z, &(RenderOpts){ 0 }, px);
    Rgba8 after = px[(H / 2 - 4) * W + W / 2];
    fprintf(stderr, "    live params: %d,%d,%d -> %d,%d,%d\n", before.r, before.g, before.b, after.r, after.g, after.b);
    KLY_EXPECT(before.r > 200 && before.b < 30);
    KLY_EXPECT(after.b > 200 && after.r < 30);
    /* blend mode: the groups move to the transparent pass, alpha 0.5 over the background */
    all[1].flags |= KLY_RENDER_MATERIAL_ALPHA_BLEND;
    KLY_REQUIRE(kly_renderer_zone_update_materials(z, all, 2));
    KlyMaterialDesc now;
    kly_renderer_zone_material(z, 1, &now);
    KLY_EXPECT(now.flags & KLY_RENDER_MATERIAL_ALPHA_BLEND);
    render(rhi, r, z, &(RenderOpts){ 0 }, px);
    Rgba8 blended = px[(H / 2 - 4) * W + W / 2];
    fprintf(stderr, "    live blend: %d,%d,%d\n", blended.r, blended.g, blended.b);
    KLY_EXPECT(blended.r > after.r + 40 && blended.g > after.g + 40); /* what is behind shows through */
    /* and back to opaque */
    all[1].flags &= ~(uint32_t)KLY_RENDER_MATERIAL_ALPHA_BLEND;
    KLY_REQUIRE(kly_renderer_zone_update_materials(z, all, 2));
    render(rhi, r, z, &(RenderOpts){ 0 }, px);
    Rgba8 opaque = px[(H / 2 - 4) * W + W / 2];
    KLY_EXPECT(abs((int)opaque.b - (int)after.b) <= 1 && abs((int)opaque.r - (int)after.r) <= 1);
    kly_material_file_free(&mf);
    kly_free(px);
    kly_renderer_zone_destroy(r, z);
    scene_free(&sc);
    compiled_free(rhi, &c);
    kly_graph_destroy(g);
    sg_env_free(&e);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}

/* ---- terrain layer materials ---- */

typedef struct TerrainHook {
    KlyTerrainRenderer *tr;
    KlyTerrain *t;
    KlyDVec3 eye;
    const KlyTerrainLayerMaterial *lm;
    uint32_t lm_count;
    const KlyFoliageMaterial *fm;
    uint32_t fm_count;
    /* a table to ask kly_renderer_material_table_ready about with the frame's graph */
    KlyRenderer *r;
    KlyBuffer ready_table;
    bool ready;
} TerrainHook;

static void terrain_hook(void *user, KlyRenderGraph *g, const KlyRenderHookContext *c) {
    TerrainHook *h = user;
    KlyTerrainView tv = { .view = c->view, .proj = c->proj, .camera = h->eye, .layer_materials = h->lm,
                          .layer_material_count = h->lm_count, .view_constants = c->view_constants,
                          .foliage_materials = h->fm, .foliage_material_count = h->fm_count };
    if (h->ready_table.id && c->stage == KLY_RENDER_HOOK_DEPTH) h->ready = kly_renderer_material_table_ready(h->r, h->ready_table, g);
    if (c->stage == KLY_RENDER_HOOK_DEPTH) kly_terrain_render_add_depth(g, h->tr, h->t, &tv, c->depth, "terrain depth");
    if (c->stage == KLY_RENDER_HOOK_OPAQUE && c->view_constants.id) {
        KlyTerrainLighting l = { c->view_constants, c->lights, c->cluster_counts, c->cluster_indices, c->shadow_tiles,
                                 c->sun_shadows, c->local_shadows, c->ao };
        tv.lighting = &l;
        kly_terrain_render_add(g, h->tr, h->t, &tv, c->color, c->depth, "terrain");
    }
}

/* A top-down frame of the terrain (sun overhead, no ambient) through the
 * renderer's FULL path; depth readback optional. */
static void render_terrain(KlyRhi *rhi, KlyRenderer *r, TerrainHook *h, Rgba8 *out) {
    KlyBuffer px = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = W * H * 4, .memory = KLY_MEMORY_READBACK, .name = "px" });
    KlyRenderGraph *g = kly_rg_create(rhi);
    kly_rhi_frame_begin(rhi);
    KlyRenderView v = {
        .view = kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3(0, -1, 0), kly_v3(0, 0, -1)),
        .proj = kly_mat4_perspective(40 * KLY_DEG2RAD, (float)W / H, 0.1f, 200.0f),
        .width = W, .height = H, .clear_color = { 0, 0, 0, 1 }, .sun_direction = { 0, 1, 0 }, .sun_color = { 0.2f, 0.2f, 0.2f },
        .ambient = { 0, 0, 0 }, .ground_ambient = { 0, 0, 0 }, .path = KLY_RENDER_PATH_FULL,
        .camera_position = { h->eye.x, h->eye.y, h->eye.z }, .flags = KLY_VIEW_NO_BLOOM | KLY_VIEW_NO_SKY | KLY_VIEW_NO_SHADOWS,
        .hook = terrain_hook, .hook_user = h,
    };
    KlyViewOutputs vo = kly_render_add_view(g, r, &v, "main");
    CopyTex d = { vo.color, kly_rg_import_buffer(g, "readback", px, 0, KLY_RHI_ACCESS_HOST_READ, KLY_RHI_ACCESS_HOST_READ) };
    KlyRgPass p = kly_rg_add_pass(g, "readback", KLY_QUEUE_GRAPHICS, exec_copy_tex, &d, sizeof d);
    kly_rg_use_texture(g, p, vo.color, KLY_RHI_ACCESS_TRANSFER_READ);
    kly_rg_use_buffer(g, p, d.dst, KLY_RHI_ACCESS_TRANSFER_WRITE);
    KlySyncPoint sp = kly_rg_execute(g);
    kly_rhi_frame_end(rhi);
    kly_rhi_sync_wait(rhi, sp);
    memcpy(out, kly_rhi_buffer_map(rhi, px), W * H * 4);
    kly_rg_destroy(g);
    kly_rhi_buffer_destroy(rhi, px);
}

/* Terrain layers blend surfaces, not lit results: two material layers
 * whose world normals lean 60 degrees apart (+X and -X) meet half and
 * half; the blended normal points up at the overhead sun, so the mix is
 * about twice as bright as either layer alone (blending lit results would
 * give the same brightness as one layer). And a layer material's vertex
 * offset lifts the terrain where that layer lies. */
KLY_TEST(shader_graph_terrain_layers_blend_surfaces) {
    if (!have_slangc()) return;
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    SgEnv e = sg_env();
    KlyGraph *g = kly_graph_create(e.type);
    KlyGraphId out = sg_add(g, "output.pbr", 400, 0), pn = sg_add(g, "param.vector", 0, 0), lift = sg_add(g, "param.float", 0, 100);
    sg_sets(&e, g, pn, "name", "n");
    sg_set4(&e, g, pn, "value", 0, 1, 0, 0);
    sg_link(g, pn, "out", out, "normal");
    sg_setf(&e, g, out, "normal_space", 1); /* world */
    sg_setf(&e, g, out, "roughness", 1.0f);
    sg_set4(&e, g, out, "base_color", 0.8f, 0.8f, 0.8f, 1);
    sg_sets(&e, g, lift, "name", "lift");
    KlyGraphId lv = sg_add(g, "math.combine", 200, 100);
    sg_link(g, lift, "out", lv, "y");
    sg_link(g, lv, "xyz", out, "vertex_offset");
    Compiled c;
    KLY_REQUIRE(compile_graph(r, g, 970, &c));
    KLY_EXPECT(kly_renderer_terrain_offset_pipeline(r, c.handle).id != 0);
    /* two parameter blocks: normals leaning +X and -X; layer 1 also lifts by 2 m */
    const KlyMaterialParam *np = kly_material_shader_param(&c.out.data, "n"), *lp = kly_material_shader_param(&c.out.data, "lift");
    KLY_REQUIRE(np && lp);
    KlyBuffer blocks[2], tables[2];
    for (int k = 0; k < 2; k++) {
        uint32_t *w = KLY_NEW_ARRAY(uint32_t, c.out.data.param_words);
        kly_material_params_pack(&c.out.data, NULL, NULL, NULL, w);
        float n[4] = { k ? -0.8660254f : 0.8660254f, 0.5f, 0, 0 }, up = 0;
        memcpy(&w[np->offset], n, sizeof n);
        memcpy(&w[lp->offset], &up, 4);
        blocks[k] = kly_renderer_material_params_create(r, w, c.out.data.param_words);
        kly_free(w);
        KlyMaterialDesc d = graph_desc(rhi, &c);
        d.params = kly_rhi_buffer_bindless(rhi, blocks[k]);
        tables[k] = kly_renderer_material_table(r, &d, 1);
    }
    /* a 128 m column: layer 0 everywhere, layer 1 painted half in over the west half */
    KlyTerrainSettings s = kly_terrain_settings_default();
    s.resolution = 65;
    s.layer_count = 2;
    s.layers[0].color = kly_v4(0.8f, 0.8f, 0.8f, 1);
    s.layers[1].color = kly_v4(0.8f, 0.8f, 0.8f, 1);
    s.layers[0].detail = s.layers[1].detail = 0;
    KlyTerrain *t = kly_terrain_create(&(KlyTerrainDesc){ .settings = &s });
    kly_terrain_tile_create(t, kly_terrain_column(0, 0), 0.0);
    for (float x = 8; x < 64; x += 8)
        for (float z = 8; z < 128; z += 8)
            kly_terrain_apply(t, &(KlyTerrainBrush){ .tool = KLY_TERRAIN_PAINT, .falloff = KLY_FALLOFF_CONSTANT, .radius = 6,
                                                     .strength = 0.5f, .layer = 1 }, x, z, NULL);
    KlyTerrainRenderer *tr = kly_terrain_renderer_create(rhi, KLY_RENDER_HDR_FORMAT, 0);
    KLY_REQUIRE(tr != NULL);
    KlyTerrainLayerMaterial lm[2];
    for (int k = 0; k < 2; k++)
        lm[k] = (KlyTerrainLayerMaterial){ .layer = (uint32_t)k, .pipeline = kly_renderer_terrain_layer_pipeline(r, c.handle),
                                           .materials = kly_rhi_buffer_bindless(rhi, tables[k]),
                                           .sampler = kly_renderer_draw_sampler(r), .textures = KLY_BINDLESS_NONE };
    KLY_REQUIRE(lm[0].pipeline.id != 0);
    TerrainHook h = { tr, t, kly_dv3(40, 60, 64), lm, 2 };
    Rgba8 *img = KLY_NEW_ARRAY(Rgba8, W * H);
    render_terrain(rhi, r, &h, img);
    shot("terrain_blend_surfaces", img);
    /* from above x = 40: x = 32 (blended) left of the centre, x = 66 (layer 0 alone) right of it */
    float m_per_px = 2.0f * 60.0f * tanf(20 * KLY_DEG2RAD) / H;
    int cy = H / 2, bx = W / 2 - (int)(8 / m_per_px), sx = W / 2 + (int)(26 / m_per_px);
    Rgba8 blended = img[cy * W + bx], single = img[cy * W + sx];
    fprintf(stderr, "    terrain blend: single layer %.0f, half and half %.0f\n", (double)lum(single), (double)lum(blended));
    KLY_EXPECT(lum(single) > 20);
    KLY_EXPECT(lum(blended) > lum(single) * 1.2f); /* the blended normal faces the sun */
    /* vertex offsets: layer 1 lifts by its share * 40 m, so the painted half
     * comes nearer the camera and its edge (x ~ 62) moves outwards on screen */
    lm[1].offset_pipeline = kly_renderer_terrain_offset_pipeline(r, c.handle);
    {
        uint32_t *w = KLY_NEW_ARRAY(uint32_t, c.out.data.param_words);
        kly_material_params_pack(&c.out.data, NULL, NULL, NULL, w);
        float n[4] = { -0.8660254f, 0.5f, 0, 0 }, up = 40.0f;
        memcpy(&w[np->offset], n, sizeof n);
        memcpy(&w[lp->offset], &up, 4);
        kly_rhi_buffer_destroy(rhi, blocks[1]);
        kly_rhi_buffer_destroy(rhi, tables[1]);
        blocks[1] = kly_renderer_material_params_create(r, w, c.out.data.param_words);
        kly_free(w);
        KlyMaterialDesc d = graph_desc(rhi, &c);
        d.params = kly_rhi_buffer_bindless(rhi, blocks[1]);
        tables[1] = kly_renderer_material_table(r, &d, 1);
        lm[1].materials = kly_rhi_buffer_bindless(rhi, tables[1]);
    }
    Rgba8 *lifted = KLY_NEW_ARRAY(Rgba8, W * H);
    render_terrain(rhi, r, &h, lifted);
    shot("terrain_vertex_offset", lifted);
    /* bright (blended) columns along the centre row */
    uint32_t bright0 = 0, bright1 = 0;
    for (int x = 0; x < W; x++) {
        bright0 += lum(img[cy * W + x]) > lum(single) * 1.2f;
        bright1 += lum(lifted[cy * W + x]) > lum(single) * 1.2f;
    }
    fprintf(stderr, "    terrain offset: blended columns %u -> %u\n", bright0, bright1);
    KLY_EXPECT(bright1 > bright0 + 4);
    /* foliage with a material: yellow posts drawn grey (the material's base colour) */
    KlyFoliageInstance inst[2] = { { { 100, 0, 64 }, 0, 1, 0 }, { { 104, 0, 60 }, 1, 1, 0 } };
    kly_terrain_set_foliage(t, 0, inst, 2);
    KlyTerrainSettings fs = *kly_terrain_settings(t);
    fs.foliage_count = 1;
    fs.foliage[0] = (KlyFoliageType){ .name = "post", .layer = 0, .density = 0, .max_slope_deg = 90, .min_height = -999,
                                      .max_height = 999, .min_scale = 1, .max_scale = 1, .size = 8, .shape = KLY_FOLIAGE_TREE,
                                      .color = { 0.95f, 0.85f, 0.05f, 1 } };
    kly_terrain_set_settings(t, &fs);
    kly_terrain_set_foliage(t, 0, inst, 2);
    h.eye = kly_dv3(102, 60, 62);
    h.lm_count = 0;
    uint32_t yellow[2];
    for (int pass = 0; pass < 2; pass++) {
        KlyFoliageMaterial fm = { .type = 0, .pipeline = kly_renderer_foliage_pipeline(r, c.handle),
                                  .materials = kly_rhi_buffer_bindless(rhi, tables[0]), .sampler = kly_renderer_draw_sampler(r),
                                  .textures = KLY_BINDLESS_NONE };
        KLY_REQUIRE(fm.pipeline.id != 0);
        h.fm = &fm;
        h.fm_count = pass;
        render_terrain(rhi, r, &h, img);
        yellow[pass] = 0;
        for (int i = 0; i < W * H; i++) {
            yellow[pass] += img[i].r > 20 && img[i].g > 15 && img[i].b * 3 < img[i].r;
        }
    }
    shot("terrain_foliage_material", img);
    fprintf(stderr, "    foliage material: yellow %u -> %u\n", yellow[0], yellow[1]);
    KLY_EXPECT(yellow[0] > 10);    /* the type's colour */
    KLY_EXPECT(yellow[1] * 4 < yellow[0]); /* the material's */
    KLY_EXPECT_EQ_INT(kly_rhi_validation_errors(rhi), 0);
    kly_free(img);
    kly_free(lifted);
    kly_terrain_renderer_release(tr, t);
    kly_terrain_renderer_destroy(tr);
    kly_terrain_destroy(t);
    for (int k = 0; k < 2; k++) {
        kly_rhi_buffer_destroy(rhi, blocks[k]);
        kly_rhi_buffer_destroy(rhi, tables[k]);
    }
    compiled_free(rhi, &c);
    kly_graph_destroy(g);
    sg_env_free(&e);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}

/* ---- motion vectors of terrain layers' and foliage's animated offsets ---- */

typedef struct VelHook {
    KlyTerrainRenderer *tr;
    KlyTerrain *t;
    KlyDVec3 eye;
    const KlyTerrainLayerMaterial *lm;
    uint32_t lm_count;
    const KlyFoliageMaterial *fm;
    uint32_t fm_count;
    uint32_t velocity_calls;
} VelHook;

static void vel_hook(void *user, KlyRenderGraph *g, const KlyRenderHookContext *c) {
    VelHook *h = user;
    KlyTerrainView tv = { .view = c->view, .proj = c->proj, .camera = h->eye, .layer_materials = h->lm,
                          .layer_material_count = h->lm_count, .view_constants = c->view_constants,
                          .foliage_materials = h->fm, .foliage_material_count = h->fm_count };
    if (c->stage == KLY_RENDER_HOOK_DEPTH) kly_terrain_render_add_depth(g, h->tr, h->t, &tv, c->depth, "terrain depth");
    if (c->stage == KLY_RENDER_HOOK_VELOCITY) {
        tv.prev_view_constants = c->prev_view_constants;
        kly_terrain_render_add_velocity(g, h->tr, h->t, &tv, c->color, c->depth, "terrain velocity");
        h->velocity_calls++;
    }
    if (c->stage == KLY_RENDER_HOOK_OPAQUE && c->view_constants.id) {
        KlyTerrainLighting l = { c->view_constants, c->lights, c->cluster_counts, c->cluster_indices, c->shadow_tiles,
                                 c->sun_shadows, c->local_shadows, c->ao };
        tv.lighting = &l;
        kly_terrain_render_add(g, h->tr, h->t, &tv, c->color, c->depth, "terrain");
    }
}

/* Three frames under TAA with the camera at eye(f) looking along `dir`,
 * presentation time 0.1 s apart; the last frame's motion vectors (RG16F,
 * W x H) into vel, or false when the view drew none. */
static bool render_velocity(KlyRhi *rhi, KlyRenderer *r, VelHook *h, KlyDVec3 eye0, KlyVec3 step, KlyVec3 dir, uint16_t *vel) {
    KlyViewHistory *hist = kly_view_history_create(r);
    KlyBuffer buf = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = W * H * 4, .memory = KLY_MEMORY_READBACK, .name = "vel" });
    bool drawn = false;
    for (int f = 0; f < 3; f++) {
        h->eye = kly_dv3(eye0.x + step.x * f, eye0.y + step.y * f, eye0.z + step.z * f);
        KlyRenderGraph *rg = kly_rg_create(rhi);
        kly_rhi_frame_begin(rhi);
        KlyRenderView v = {
            .view = kly_mat4_look_at(kly_v3(0, 0, 0), dir, kly_v3(0, 1, 0)),
            .proj = kly_mat4_perspective(50 * KLY_DEG2RAD, (float)W / H, 0.1f, 300.0f),
            .width = W, .height = H, .clear_color = { 0.4f, 0.55f, 0.75f, 1 }, .sun_direction = { 0, 1, 0 },
            .sun_color = { 1, 1, 1 }, .ambient = { 0.3f, 0.3f, 0.3f }, .path = KLY_RENDER_PATH_FULL,
            .camera_position = h->eye, .camera_motion = f ? step : kly_v3(0, 0, 0), .time_s = 0.1f * (float)f,
            .history = hist, .flags = KLY_VIEW_NO_BLOOM | KLY_VIEW_NO_SHADOWS, .hook = vel_hook, .hook_user = h,
            .hook_motion = true,
        };
        KlyViewOutputs vo = kly_render_add_view(rg, r, &v, "main");
        if (f == 2 && vo.velocity.id) {
            drawn = true;
            CopyTex d = { vo.velocity, kly_rg_import_buffer(rg, "readback", buf, 0, KLY_RHI_ACCESS_HOST_READ, KLY_RHI_ACCESS_HOST_READ) };
            KlyRgPass p = kly_rg_add_pass(rg, "readback", KLY_QUEUE_GRAPHICS, exec_copy_tex, &d, sizeof d);
            kly_rg_use_texture(rg, p, vo.velocity, KLY_RHI_ACCESS_TRANSFER_READ);
            kly_rg_use_buffer(rg, p, d.dst, KLY_RHI_ACCESS_TRANSFER_WRITE);
        }
        KlySyncPoint sp = kly_rg_execute(rg);
        kly_rhi_frame_end(rhi);
        kly_rhi_sync_wait(rhi, sp);
        kly_rg_destroy(rg);
    }
    if (drawn) memcpy(vel, kly_rhi_buffer_map(rhi, buf), W * H * 4);
    kly_rhi_buffer_destroy(rhi, buf);
    kly_view_history_destroy(r, hist);
    return drawn;
}

/* NDC xy of a camera-relative point. */
static KlyVec2 ndc_of(KlyMat4 vp, KlyVec3 p) {
    KlyVec4 c = kly_mat4_mul_v4(vp, kly_v4(p.x, p.y, p.z, 1));
    return kly_v2(c.x / c.w, c.y / c.w);
}

/* A terrain layer whose offset bobs with time and follows the camera
 * (y = 0.5 sin(time) + 0.05 camera.x) gets motion vectors: at a pixel the
 * terrain point moved from where last frame's time and camera put it,
 * matching the projection of the two (and not what this frame's camera
 * would give); a still layer writes none. Foliage whose material sways it
 * with time (wind) moves on screen the way it sways. Validation clean. */
KLY_TEST(shader_graph_terrain_and_foliage_offsets_motion_vectors) {
    if (!have_slangc()) return;
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KlyRenderSettings rs = *kly_renderer_settings(r);
    rs.aa = KLY_AA_TAA;
    kly_renderer_set_settings(r, &rs);
    SgEnv e = sg_env();
    const float grey[4] = { 0.6f, 0.6f, 0.6f, 1 };
    /* the wave: y = 0.5 sin(time) + 0.05 camera.x */
    KlyGraph *g = sg_graph_pbr_constant(&e, grey, 0.0f, 0.8f);
    KlyGraphId out = kly_graph_node_at(g, 0).id;
    KlyGraphId tm = sg_add(g, "input.time", 0, 300), cam = sg_add(g, "input.camera", 0, 400);
    KlyGraphId ka = sg_add(g, "const.float", 0, 500), kb = sg_add(g, "const.float", 0, 600);
    KLY_REQUIRE(sg_setf(&e, g, ka, "value", 0.5f) && sg_setf(&e, g, kb, "value", 0.05f));
    KlyGraphId sw = sg_add(g, "math.swizzle", 100, 400);
    KLY_REQUIRE(sg_sets(&e, g, sw, "mask", "x"));
    KlyGraphId m1 = sg_add(g, "math.multiply", 200, 300), m2 = sg_add(g, "math.multiply", 200, 400);
    KlyGraphId ad = sg_add(g, "math.add", 300, 300), cb = sg_add(g, "math.combine", 400, 300);
    KLY_REQUIRE(sg_link(g, tm, "sin", m1, "a") && sg_link(g, ka, "out", m1, "b"));
    KLY_REQUIRE(sg_link(g, cam, "position", sw, "in") && sg_link(g, sw, "out", m2, "a") && sg_link(g, kb, "out", m2, "b"));
    KLY_REQUIRE(sg_link(g, m1, "out", ad, "a") && sg_link(g, m2, "out", ad, "b"));
    KLY_REQUIRE(sg_link(g, ad, "out", cb, "y") && sg_link(g, cb, "xyz", out, "vertex_offset"));
    Compiled c;
    KLY_REQUIRE(compile_graph(r, g, 980, &c));
    KLY_EXPECT(c.out.data.flags & KLY_MATERIAL_SHADER_ANIMATED_OFFSET);
    KlyBuffer table;
    {
        KlyMaterialDesc d = graph_desc(rhi, &c);
        table = kly_renderer_material_table(r, &d, 1);
    }
    /* wind: the shape slides along +X by 2 m per second */
    KlyGraph *wg = sg_graph_pbr_constant(&e, grey, 0.0f, 0.8f);
    KlyGraphId wout = kly_graph_node_at(wg, 0).id;
    KlyGraphId wt = sg_add(wg, "input.time", 0, 300), wk = sg_add(wg, "const.float", 0, 400);
    KLY_REQUIRE(sg_setf(&e, wg, wk, "value", 2.0f));
    KlyGraphId wm = sg_add(wg, "math.multiply", 200, 300), wc = sg_add(wg, "math.combine", 300, 300);
    KLY_REQUIRE(sg_link(wg, wt, "time", wm, "a") && sg_link(wg, wk, "out", wm, "b"));
    KLY_REQUIRE(sg_link(wg, wm, "out", wc, "x") && sg_link(wg, wc, "xyz", wout, "vertex_offset"));
    Compiled wcomp;
    KLY_REQUIRE(compile_graph(r, wg, 981, &wcomp));
    KlyBuffer wtable;
    {
        KlyMaterialDesc d = graph_desc(rhi, &wcomp);
        wtable = kly_renderer_material_table(r, &d, 1);
    }
    KLY_EXPECT(kly_renderer_foliage_velocity_pipeline(r, wcomp.handle).id != 0);
    KLY_EXPECT(kly_renderer_foliage_velocity_pipeline(r, c.handle).id != 0); /* camera and time: animated too */
    /* a flat 128 m column at height 0, one layer */
    KlyTerrainSettings s = kly_terrain_settings_default();
    s.resolution = 65;
    s.layer_count = 1;
    s.layers[0].color = kly_v4(0.6f, 0.6f, 0.6f, 1);
    s.layers[0].detail = 0;
    KlyTerrain *t = kly_terrain_create(&(KlyTerrainDesc){ .settings = &s });
    kly_terrain_tile_create(t, kly_terrain_column(0, 0), 0.0);
    KlyTerrainRenderer *tr = kly_terrain_renderer_create(rhi, KLY_RENDER_HDR_FORMAT, 0);
    KLY_REQUIRE(tr != NULL);
    KlyTerrainLayerMaterial lm = { .layer = 0, .pipeline = kly_renderer_terrain_layer_pipeline(r, c.handle),
                                   .offset_pipeline = kly_renderer_terrain_offset_pipeline(r, c.handle),
                                   .animated_offset = true, .materials = kly_rhi_buffer_bindless(rhi, table),
                                   .sampler = kly_renderer_draw_sampler(r), .textures = KLY_BINDLESS_NONE };
    KLY_REQUIRE(lm.pipeline.id && lm.offset_pipeline.id);
    VelHook h = { tr, t, { 0, 0, 0 }, &lm, 1, NULL, 0, 0 };
    uint16_t *vel = KLY_NEW_ARRAY(uint16_t, W * H * 2);
    /* from x = 64, 30 m up and 50 m south, looking 50 m north and down; 5 m east per frame */
    KlyDVec3 eye0 = kly_dv3(64, 30, 110);
    KlyVec3 step = kly_v3(5, 0, 0), dir = kly_v3(0, -30, -50);
    KLY_REQUIRE(render_velocity(rhi, r, &h, eye0, step, dir, vel));
    KLY_EXPECT(h.velocity_calls == 2); /* frames with a history */
    /* the centre pixel's point: on the plane y = 0.5 sin(0.2) + 0.05 * 74 (this frame's camera x) */
    KlyMat4 vp = kly_mat4_mul(kly_mat4_perspective(50 * KLY_DEG2RAD, (float)W / H, 0.1f, 300.0f),
                              kly_mat4_look_at(kly_v3(0, 0, 0), dir, kly_v3(0, 1, 0)));
    KlyMat4 inv = kly_mat4_inverse(vp);
    int px = W / 2, py = H / 2;
    float nx = ((float)px + 0.5f) / W * 2 - 1, ny = ((float)py + 0.5f) / H * 2 - 1;
    KlyVec4 a4 = kly_mat4_mul_v4(inv, kly_v4(nx, ny, 0.2f, 1)), b4 = kly_mat4_mul_v4(inv, kly_v4(nx, ny, 0.9f, 1));
    KlyVec3 ra = kly_v3_scale(kly_v3(a4.x, a4.y, a4.z), 1.0f / a4.w), rb = kly_v3_scale(kly_v3(b4.x, b4.y, b4.z), 1.0f / b4.w);
    double cam1x = eye0.x + 2 * step.x, cam0x = eye0.x + step.x;
    float y1 = 0.5f * sinf(0.2f) + 0.05f * (float)cam1x, y0 = 0.5f * sinf(0.1f) + 0.05f * (float)cam0x;
    float plane = y1 - (float)eye0.y; /* camera-relative */
    float k = (plane - ra.y) / (rb.y - ra.y);
    KlyVec3 pc1 = kly_v3_add(ra, kly_v3_scale(kly_v3_sub(rb, ra), k)); /* this frame, camera-relative */
    /* last frame: the same terrain point at last frame's height, relative to last frame's camera */
    KlyVec3 pc0 = kly_v3(pc1.x + step.x, pc1.y - (y1 - y0), pc1.z);
    KlyVec2 n1 = ndc_of(vp, pc1), n0 = ndc_of(vp, pc0);
    KlyVec2 want = kly_v2(n0.x - n1.x, n0.y - n1.y);
    /* with this frame's camera for last frame's offset the height would move by the bob alone */
    KlyVec2 nw = ndc_of(vp, kly_v3(pc1.x + step.x, pc1.y - 0.5f * (sinf(0.2f) - sinf(0.1f)), pc1.z));
    KlyVec2 wrong = kly_v2(nw.x - n1.x, nw.y - n1.y);
    const uint16_t *m = &vel[(py * W + px) * 2];
    KlyVec2 got = kly_v2(sg_half(m[0]), sg_half(m[1]));
    fprintf(stderr, "    terrain wave: motion (%.5f, %.5f), expected (%.5f, %.5f), with this frame's camera (%.5f, %.5f)\n",
            (double)got.x, (double)got.y, (double)want.x, (double)want.y, (double)wrong.x, (double)wrong.y);
    KLY_EXPECT(fabsf(got.x - want.x) < 0.1f * fabsf(want.x) + 2e-4f);
    KLY_EXPECT(fabsf(got.y - want.y) < 0.1f * fabsf(want.y) + 2e-4f);
    KLY_EXPECT(fabsf(want.y - wrong.y) > 4.0f * (fabsf(got.y - want.y) + 1e-4f)); /* the check tells them apart */
    /* every terrain pixel of the lower half has a motion vector */
    uint32_t written = 0, terrain_px = 0;
    for (int y = H / 2; y < H - 2; y++)
        for (int x = 2; x < W - 2; x++) {
            terrain_px++;
            written += sg_half(vel[(y * W + x) * 2]) < 30000.0f;
        }
    KLY_EXPECT_EQ_INT(written, terrain_px);
    /* a layer whose offset doesn't animate: no motion vectors of its own */
    lm.animated_offset = false;
    lm.offset_pipeline = (KlyPipeline){ 0 };
    KLY_REQUIRE(render_velocity(rhi, r, &h, eye0, step, dir, vel));
    KLY_EXPECT(sg_half(vel[(py * W + px) * 2]) > 30000.0f);
    /* wind: posts sway +X; seen from the south, their previous place is to the left */
    KlyTerrainSettings fs = *kly_terrain_settings(t);
    fs.foliage_count = 1;
    fs.foliage[0] = (KlyFoliageType){ .name = "post", .layer = 0, .density = 0, .max_slope_deg = 90, .min_height = -999,
                                      .max_height = 999, .min_scale = 1, .max_scale = 1, .size = 8, .shape = KLY_FOLIAGE_TREE,
                                      .color = { 0.95f, 0.85f, 0.05f, 1 } };
    kly_terrain_set_settings(t, &fs);
    KlyFoliageInstance inst[3] = { { { 60, 0, 64 }, 0, 1, 0 }, { { 64, 0, 64 }, 0.5f, 1, 0 }, { { 68, 0, 64 }, 1, 1, 0 } };
    kly_terrain_set_foliage(t, 0, inst, 3);
    KlyFoliageMaterial fm = { .type = 0, .pipeline = kly_renderer_foliage_pipeline(r, wcomp.handle),
                              .materials = kly_rhi_buffer_bindless(rhi, wtable), .sampler = kly_renderer_draw_sampler(r),
                              .textures = KLY_BINDLESS_NONE,
                              .depth_pipeline = kly_renderer_foliage_depth_pipeline(r, wcomp.handle, false),
                              .velocity_pipeline = kly_renderer_foliage_velocity_pipeline(r, wcomp.handle) };
    h.fm = &fm;
    h.fm_count = 1;
    h.lm_count = 0;
    KlyDVec3 side = kly_dv3(64, 6, 90);
    KLY_REQUIRE(render_velocity(rhi, r, &h, side, kly_v3(0, 0, 0), kly_v3(0, -0.15f, -1), vel));
    uint32_t swaying = 0, other = 0;
    for (int i = 0; i < W * H; i++) {
        float vx = sg_half(vel[i * 2]), vy = sg_half(vel[i * 2 + 1]);
        if (vx > 30000.0f) continue;
        if (vx < -0.002f && fabsf(vy) < fabsf(vx)) swaying++;
        else other++;
    }
    fprintf(stderr, "    foliage wind: %u pixels moving left, %u other written\n", swaying, other);
    KLY_EXPECT(swaying > 20);
    KLY_EXPECT_EQ_INT(other, 0);
    /* a material with no offset of its own still sways in the terrain's
     * wind (a strong one, blowing towards +X), like the built-in shapes;
     * with the type's wind off it stands still */
    KlyGraph *sg = sg_graph_pbr_constant(&e, grey, 0.0f, 0.8f);
    Compiled scomp;
    KLY_REQUIRE(compile_graph(r, sg, 982, &scomp));
    KlyBuffer stable;
    {
        KlyMaterialDesc d = graph_desc(rhi, &scomp);
        stable = kly_renderer_material_table(r, &d, 1);
    }
    KlyFoliageMaterial sfm = { .type = 0, .pipeline = kly_renderer_foliage_pipeline(r, scomp.handle),
                               .materials = kly_rhi_buffer_bindless(rhi, stable), .sampler = kly_renderer_draw_sampler(r),
                               .textures = KLY_BINDLESS_NONE,
                               .depth_pipeline = kly_renderer_foliage_depth_pipeline(r, scomp.handle, false),
                               .velocity_pipeline = kly_renderer_foliage_velocity_pipeline(r, scomp.handle) };
    KLY_EXPECT(sfm.velocity_pipeline.id != 0);
    h.fm = &sfm;
    uint32_t moving[2] = { 0, 0 };
    for (int still = 0; still < 2; still++) {
        fs.wind = (KlyTerrainWind){ 3.0f, 0.0f };
        fs.foliage[0].wind = still ? -1.0f : 1.0f;
        kly_terrain_set_settings(t, &fs);
        KLY_REQUIRE(render_velocity(rhi, r, &h, side, kly_v3(0, 0, 0), kly_v3(0, -0.15f, -1), vel));
        for (int i = 0; i < W * H; i++) {
            float vx = sg_half(vel[i * 2]), vy = sg_half(vel[i * 2 + 1]);
            if (vx < 30000.0f && fabsf(vx) + fabsf(vy) > 1e-4f) moving[still]++;
        }
    }
    fprintf(stderr, "    graph foliage in the terrain's wind: %u pixels moving, %u with its wind off\n", moving[0], moving[1]);
    KLY_EXPECT(moving[0] > 20);
    KLY_EXPECT_EQ_INT(moving[1], 0);
    kly_rhi_buffer_destroy(rhi, stable);
    compiled_free(rhi, &scomp);
    kly_graph_destroy(sg);
    KLY_EXPECT_EQ_INT(kly_rhi_validation_errors(rhi), 0);
    kly_free(vel);
    kly_terrain_renderer_release(tr, t);
    kly_terrain_renderer_destroy(tr);
    kly_terrain_destroy(t);
    kly_rhi_buffer_destroy(rhi, table);
    kly_rhi_buffer_destroy(rhi, wtable);
    compiled_free(rhi, &c);
    compiled_free(rhi, &wcomp);
    kly_graph_destroy(g);
    kly_graph_destroy(wg);
    sg_env_free(&e);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}

/* ---- HLOD atlases ---- */

/* A one-quad HLOD (1 m, facing up, uv = xz, uv1 = (0.75, 0.5) everywhere,
 * colour (1, 0.5, 0.25)) baked into a 64-texel atlas. */
static bool quad_atlas(const KlyHlodAtlasMaterial *mat, KlyHlodMesh *mesh, KlyHlodAtlas *atlas) {
    KlyVec3 p[4] = { { 0, 0, 0 }, { 1, 0, 0 }, { 1, 0, 1 }, { 0, 0, 1 } }, n[4] = { { 0, 1, 0 }, { 0, 1, 0 }, { 0, 1, 0 }, { 0, 1, 0 } };
    KlyVec2 uv[4] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } }, uv1[4] = { { 0.75f, 0.5f }, { 0.75f, 0.5f }, { 0.75f, 0.5f }, { 0.75f, 0.5f } };
    KlyVec4 col[4] = { { 1, 0.5f, 0.25f, 1 }, { 1, 0.5f, 0.25f, 1 }, { 1, 0.5f, 0.25f, 1 }, { 1, 0.5f, 0.25f, 1 } };
    uint32_t idx[6] = { 0, 2, 1, 0, 3, 2 };
    KlyHlodSource src = { { .positions = p, .normals = n, .uvs = uv, .uvs1 = uv1, .colors = col, .vertex_count = 4, .indices = idx,
                            .index_count = 6 }, kly_mat4_identity() };
    if (!kly_hlod_bake(&(KlyHlodDesc){ .sources = &src, .source_count = 1, .target_ratio = 1 }, mesh)) return false;
    return kly_hlod_bake_atlas(mesh, mat, 1, 64, atlas);
}

/* The atlas base texel under a point of the quad (its atlas UV, by the
 * vertices' barycentrics over the first triangle that holds it). */
static const uint8_t *atlas_at(const KlyHlodMesh *m, const KlyHlodAtlas *a, float x, float z) {
    for (uint32_t t = 0; t + 2 < m->index_count; t += 3) {
        KlyVec3 p0 = m->positions[m->indices[t]], p1 = m->positions[m->indices[t + 1]], p2 = m->positions[m->indices[t + 2]];
        float d = (p1.x - p0.x) * (p2.z - p0.z) - (p2.x - p0.x) * (p1.z - p0.z);
        if (fabsf(d) < 1e-9f) continue;
        float w1 = ((x - p0.x) * (p2.z - p0.z) - (p2.x - p0.x) * (z - p0.z)) / d;
        float w2 = ((p1.x - p0.x) * (z - p0.z) - (x - p0.x) * (p1.z - p0.z)) / d, w0 = 1 - w1 - w2;
        if (w0 < 0 || w1 < 0 || w2 < 0) continue;
        KlyVec2 a0 = m->uvs[m->indices[t]], a1 = m->uvs[m->indices[t + 1]], a2 = m->uvs[m->indices[t + 2]];
        float u = a0.x * w0 + a1.x * w1 + a2.x * w2, v = a0.y * w0 + a1.y * w1 + a2.y * w2;
        uint32_t px = KLY_MIN((uint32_t)(u * (float)a->size), a->size - 1), py = KLY_MIN((uint32_t)(v * (float)a->size), a->size - 1);
        return &a->base[((size_t)py * a->size + px) * 4];
    }
    return NULL;
}

/* The CPU bake samples textures with the UV set they name and multiplies
 * base colour by the vertex colour; shader-graph materials are baked with
 * their shader on the GPU (here: base colour = the UV, which their
 * fallback factors can't show). */
KLY_TEST(shader_graph_hlod_atlas_bakes_vertex_colours_uv1_and_shaders) {
    /* a 2x2 texture: white left half, black right half */
    uint8_t px[16] = { 255, 255, 255, 255, 0, 0, 0, 255, 255, 255, 255, 255, 0, 0, 0, 255 };
    KlyHlodAtlasMaterial m = { .desc = { .base_color = { 1, 1, 1, 1 }, .roughness = 1 }, .base = { 2, 2, px, 0 } };
    uint8_t got[2][3];
    for (int set = 0; set < 2; set++) {
        m.base.uv_set = (uint32_t)set;
        KlyHlodMesh mesh;
        KlyHlodAtlas atlas;
        KLY_REQUIRE(quad_atlas(&m, &mesh, &atlas));
        KLY_EXPECT(atlas.gpu == NULL); /* no shader-graph material */
        const uint8_t *c = atlas_at(&mesh, &atlas, 0.2f, 0.5f);
        KLY_REQUIRE(c);
        memcpy(got[set], c, 3);
        kly_hlod_atlas_free(&atlas);
        kly_hlod_mesh_free(&mesh);
    }
    fprintf(stderr, "    atlas: uv set 0 %d,%d,%d; uv set 1 %d,%d,%d\n", got[0][0], got[0][1], got[0][2], got[1][0], got[1][1], got[1][2]);
    /* set 0 at u = 0.2: the white half times the vertex colour; set 1 (0.75 everywhere): the black half */
    KLY_EXPECT(got[0][0] > 200 && abs(2 * got[0][1] - got[0][0]) < 8 && abs(4 * got[0][2] - got[0][0]) < 16); /* white (bilinear, near the wrap) x (1, 0.5, 0.25) */
    KLY_EXPECT(got[1][0] < 20 && got[1][1] < 20);
    /* a shader-graph material: recorded, then baked with its shader */
    if (!have_slangc()) return;
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    SgEnv e = sg_env();
    KlyGraph *g = kly_graph_create(e.type);
    KlyGraphId out = sg_add(g, "output.pbr", 400, 0), uvn = sg_add(g, "input.uv", 0, 0), cmb = sg_add(g, "math.combine", 200, 0);
    sg_link(g, uvn, "uv", cmb, "x");
    sg_link(g, cmb, "xyz", out, "base_color");
    Compiled c;
    KLY_REQUIRE(compile_graph(r, g, 980, &c));
    KlyHlodAtlasMaterial gm = { .desc = { .base_color = c.out.data.fallback_color, .roughness = 1 }, .gpu = true };
    KlyHlodMesh mesh;
    KlyHlodAtlas atlas;
    KLY_REQUIRE(quad_atlas(&gm, &mesh, &atlas));
    KLY_REQUIRE(atlas.gpu != NULL && atlas.gpu->range_count == 1 && atlas.gpu->ranges[0].index_count == 6);
    KLY_EXPECT_EQ_INT(atlas.gpu->slack_range_count, 1); /* the grown copies */
    const uint8_t *a0 = atlas_at(&mesh, &atlas, 0.2f, 0.5f), *a1 = atlas_at(&mesh, &atlas, 0.8f, 0.5f);
    KLY_REQUIRE(a0 && a1);
    int cpu0 = a0[0], cpu1 = a1[0];
    KlyMaterialDesc d = graph_desc(rhi, &c);
    KLY_EXPECT(kly_hlod_atlas_bake_gpu(r, &atlas, &d, 1, NULL, 0));
    KLY_EXPECT(atlas.gpu == NULL && atlas.gpu_baked);
    a0 = atlas_at(&mesh, &atlas, 0.2f, 0.5f), a1 = atlas_at(&mesh, &atlas, 0.8f, 0.5f);
    fprintf(stderr, "    atlas gpu bake: red at u 0.2 / 0.8: cpu %d / %d, gpu %d / %d\n", cpu0, cpu1, a0[0], a1[0]);
    KLY_EXPECT(abs(cpu0 - cpu1) < 4);               /* the fallback: one colour */
    KLY_EXPECT(a0[0] > 30 && a0[0] < 80);           /* 0.2 */
    KLY_EXPECT(a1[0] > 180 && a1[0] < 225);         /* 0.8 */
    /* Thin chart triangles (slivers far thinner than a texel, each a chart
     * of its own): the CPU's slack covers texels no texel centre of the
     * exact triangle hits; the GPU bake's grown copies cover the same ones,
     * so every texel the CPU gave a sliver gets the shader's value (u =
     * 0.9 there), none keeps the fallback. */
    {
        enum { N = 6 };
        KlyHlodMesh th = { 0 };
        th.vertex_count = 3 * N;
        th.positions = KLY_NEW_ARRAY(KlyVec3, 3 * N);
        th.normals = KLY_NEW_ARRAY(KlyVec3, 3 * N);
        th.uvs = KLY_NEW_ARRAY(KlyVec2, 3 * N);
        th.index_count = 3 * N;
        th.indices = KLY_NEW_ARRAY(uint32_t, 3 * N);
        for (uint32_t i = 0; i < N; i++) {
            float x = (float)i * 0.5f, w = 0.0015f * (float)(i + 1); /* 1.5 to 9 mm wide, 1 m long */
            th.positions[i * 3 + 0] = kly_v3(x, 0, 0);
            th.positions[i * 3 + 1] = kly_v3(x + w, 0, 1);
            th.positions[i * 3 + 2] = kly_v3(x + w * 0.5f + 0.0004f, 0, 0.0f + 0.3f * (float)(i % 2));
            for (int j = 0; j < 3; j++) {
                th.normals[i * 3 + (uint32_t)j] = kly_v3(0, 1, 0);
                th.uvs[i * 3 + (uint32_t)j] = kly_v2(0.9f, 0.5f);
                th.indices[i * 3 + (uint32_t)j] = i * 3 + (uint32_t)(2 - j); /* facing up */
            }
        }
        th.submesh_count = 1;
        th.submeshes = KLY_NEW_ARRAY(KlySubmesh, 1);
        th.submeshes[0] = (KlySubmesh){ 0, 3 * N, 0 };
        KlyHlodAtlas ta;
        KLY_REQUIRE(kly_hlod_bake_atlas(&th, &gm, 1, 64, &ta));
        KLY_REQUIRE(ta.gpu != NULL);
        size_t n = (size_t)ta.size * ta.size;
        uint8_t *bits = kly_alloc(n);
        memcpy(bits, ta.gpu->texels, n);
        uint8_t fallback = ta.base[0];
        for (size_t i = 0; i < n; i++)
            if (bits[i] & 2) fallback = ta.base[i * 4];
        KLY_EXPECT(kly_hlod_atlas_bake_gpu(r, &ta, &d, 1, NULL, 0));
        uint32_t marked = 0, shaded = 0;
        for (size_t i = 0; i < n; i++) {
            if (!(bits[i] & 2)) continue;
            marked++;
            shaded += ta.base[i * 4] > 215 && ta.base[i * 4] < 245;
        }
        fprintf(stderr, "    thin charts: %u texels marked, %u shaded on the GPU (fallback red %d)\n", marked, shaded, fallback);
        KLY_EXPECT(marked >= N * 4);
        KLY_EXPECT_EQ_INT(shaded, marked);
        /* The slack ring reads the triangle's attributes clamped to its
         * edges, like the CPU bake: slivers whose u runs 0.3 -> 0.7 across
         * their width (the slack is wide next to them) give no texel a u
         * outside 0.3..0.7 (extrapolated, the ring would reach far past). */
        for (uint32_t i = 0; i < N; i++)
            for (int j = 0; j < 3; j++) th.uvs[i * 3 + (uint32_t)j] = kly_v2(j == 2 ? 0.7f : 0.3f, 0.5f);
        KlyHlodAtlas tc;
        KLY_REQUIRE(kly_hlod_bake_atlas(&th, &gm, 1, 64, &tc));
        KLY_REQUIRE(tc.gpu != NULL);
        memcpy(bits, tc.gpu->texels, n);
        KLY_EXPECT(kly_hlod_atlas_bake_gpu(r, &tc, &d, 1, NULL, 0));
        uint32_t inside = 0, lo = 255, hi = 0;
        marked = 0;
        for (size_t i = 0; i < n; i++) {
            if (!(bits[i] & 2)) continue;
            marked++;
            uint8_t v = tc.base[i * 4];
            lo = KLY_MIN(lo, (uint32_t)v), hi = KLY_MAX(hi, (uint32_t)v);
            inside += v >= 73 && v <= 182; /* 0.3 .. 0.7 (8-bit, +-3) */
        }
        fprintf(stderr, "    clamped slack: %u texels, red %u..%u\n", marked, lo, hi);
        KLY_EXPECT(marked >= N * 4);
        KLY_EXPECT_EQ_INT(inside, marked);
        kly_hlod_atlas_free(&tc);
        kly_free(bits);
        kly_hlod_atlas_free(&ta);
        kly_hlod_mesh_free(&th);
    }
    KLY_EXPECT_EQ_INT(kly_rhi_validation_errors(rhi), 0);
    kly_hlod_atlas_free(&atlas);
    kly_hlod_mesh_free(&mesh);
    compiled_free(rhi, &c);
    kly_graph_destroy(g);
    sg_env_free(&e);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}

/* Terrain layers keep their shading model: an unlit layer covering the
 * terrain shows its colour as it is (no sun, no highlight), and a toon
 * layer shades in bands like a toon mesh (its lit value differs from the
 * same surface shaded PBR, which falls between two bands). */
static float terrain_layer_lum(KlyRhi *rhi, KlyRenderer *r, const char *master, float bands, Rgba8 *img) {
    SgEnv e = sg_env();
    KlyGraph *g = kly_graph_create(e.type);
    KlyGraphId out = sg_add(g, master, 400, 0);
    bool unlit = strcmp(master, "output.unlit") == 0;
    if (unlit) {
        sg_set4(&e, g, out, "color", 0.1f, 0.6f, 0.3f, 1);
    } else {
        /* a normal leaning from the overhead sun: N.L = 0.7, between toon bands */
        KlyGraphId pn = sg_add(g, "const.vec3", 0, 0);
        sg_set3(&e, g, pn, "value", 0.7141428f, 0.7f, 0);
        sg_link(g, pn, "out", out, "normal");
        sg_setf(&e, g, out, "normal_space", 1);
        sg_set4(&e, g, out, "base_color", 0.8f, 0.8f, 0.8f, 1);
        sg_setf(&e, g, out, "roughness", 1.0f);
        if (strcmp(master, "output.toon") == 0) {
            sg_setf(&e, g, out, "bands", bands); /* below 2: smooth */
            sg_setf(&e, g, out, "wrap", 0.0f);
        }
    }
    Compiled c;
    float l = -1;
    if (compile_graph(r, g, 975 + (uint32_t)bands + (unlit ? 7u : 0u), &c)) {
        KlyMaterialDesc d = graph_desc(rhi, &c);
        KlyBuffer table = kly_renderer_material_table(r, &d, 1);
        KlyTerrainSettings s = kly_terrain_settings_default();
        s.resolution = 33;
        s.layer_count = 1;
        s.layers[0].color = kly_v4(0.8f, 0.8f, 0.8f, 1);
        s.layers[0].detail = 0;
        KlyTerrain *t = kly_terrain_create(&(KlyTerrainDesc){ .settings = &s });
        kly_terrain_tile_create(t, kly_terrain_column(0, 0), 0.0);
        KlyTerrainRenderer *tr = kly_terrain_renderer_create(rhi, KLY_RENDER_HDR_FORMAT, 0);
        KlyTerrainLayerMaterial lm = { .layer = 0, .pipeline = kly_renderer_terrain_layer_pipeline(r, c.handle),
                                       .materials = kly_rhi_buffer_bindless(rhi, table), .sampler = kly_renderer_draw_sampler(r),
                                       .textures = KLY_BINDLESS_NONE };
        TerrainHook h = { tr, t, kly_dv3(64, 60, 64), &lm, 1 };
        render_terrain(rhi, r, &h, img);
        Rgba8 px = img[(H / 2) * W + W / 2];
        l = unlit ? (float)px.g : lum(px);
        if (unlit) fprintf(stderr, "    unlit terrain layer: %d %d %d\n", px.r, px.g, px.b);
        kly_terrain_renderer_release(tr, t);
        kly_terrain_renderer_destroy(tr);
        kly_terrain_destroy(t);
        kly_rhi_buffer_destroy(rhi, table);
        compiled_free(rhi, &c);
    }
    kly_graph_destroy(g);
    sg_env_free(&e);
    return l;
}

KLY_TEST(shader_graph_terrain_layers_keep_toon_and_unlit_shading) {
    if (!have_slangc()) return;
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    Rgba8 *img = KLY_NEW_ARRAY(Rgba8, W * H);
    float pbr = terrain_layer_lum(rhi, r, "output.toon", 1, img); /* smooth toon */
    float toon2 = terrain_layer_lum(rhi, r, "output.toon", 2, img);
    float green = terrain_layer_lum(rhi, r, "output.unlit", 0, img);
    Rgba8 c = img[(H / 2) * W + W / 2];
    fprintf(stderr, "    terrain shading: smooth %.0f, toon (2 bands) %.0f\n", (double)pbr, (double)toon2);
    KLY_EXPECT(pbr > 0 && toon2 >= 0);
    KLY_EXPECT(fabsf(toon2 - pbr) > 6); /* banded: not the smooth value */
    /* unlit: the colour itself (0.1, 0.6, 0.3 linear, through the display transform), green over red and blue */
    KLY_EXPECT(green > 60);
    KLY_EXPECT(c.g > c.r + 40 && c.g > c.b + 20);
    KLY_EXPECT_EQ_INT(kly_rhi_validation_errors(rhi), 0);
    kly_free(img);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}

/* A lit layer material whose normal leans from the overhead sun (N.L =
 * 0.7): toon with `bands` (from 2: banded) or PBR. */
static bool leaning_layer(KlyRenderer *r, const char *master, float bands, uint64_t key, Compiled *c) {
    SgEnv e = sg_env();
    KlyGraph *g = kly_graph_create(e.type);
    KlyGraphId out = sg_add(g, master, 400, 0), pn = sg_add(g, "const.vec3", 0, 0);
    sg_set3(&e, g, pn, "value", 0.7141428f, 0.7f, 0);
    sg_link(g, pn, "out", out, "normal");
    sg_setf(&e, g, out, "normal_space", 1);
    sg_set4(&e, g, out, "base_color", 0.8f, 0.8f, 0.8f, 1);
    sg_setf(&e, g, out, "roughness", 1.0f);
    if (strcmp(master, "output.toon") == 0) {
        sg_setf(&e, g, out, "bands", bands);
        sg_setf(&e, g, out, "wrap", 0.0f);
    }
    bool ok = compile_graph(r, g, key, c);
    kly_graph_destroy(g);
    sg_env_free(&e);
    return ok;
}

/* A toon layer and a PBR layer sharing pixels: each is lit with its own
 * shading model and the two mixed by their shares, so where they meet half
 * and half the terrain falls between the toon and the PBR shading (the
 * old band blend left it smooth wherever the weighted bands stayed below
 * 2: here 1, exactly the PBR value). */
KLY_TEST(shader_graph_terrain_toon_and_smooth_layers_mix_their_shading) {
    if (!have_slangc()) return;
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    Compiled pc, tc;
    KLY_REQUIRE(leaning_layer(r, "output.pbr", 0, 1990, &pc) && leaning_layer(r, "output.toon", 2, 1991, &tc));
    KlyMaterialDesc pd = graph_desc(rhi, &pc), td = graph_desc(rhi, &tc);
    KlyBuffer tables[2] = { kly_renderer_material_table(r, &pd, 1), kly_renderer_material_table(r, &td, 1) };
    float lums[3]; /* layer 1 (toon) over the west half at 0, 0.5, 1 */
    Rgba8 *img = KLY_NEW_ARRAY(Rgba8, W * H);
    for (int run = 0; run < 3; run++) {
        KlyTerrainSettings s = kly_terrain_settings_default();
        s.resolution = 65;
        s.layer_count = 2;
        s.layers[0].color = s.layers[1].color = kly_v4(0.8f, 0.8f, 0.8f, 1);
        s.layers[0].detail = s.layers[1].detail = 0;
        KlyTerrain *t = kly_terrain_create(&(KlyTerrainDesc){ .settings = &s });
        kly_terrain_tile_create(t, kly_terrain_column(0, 0), 0.0);
        if (run)
            for (int64_t gz = 0; gz < 65; gz++)
                for (int64_t gx = 0; gx < 65; gx++) {
                    uint8_t w[KLY_TERRAIN_MAX_LAYERS] = { 0 };
                    w[1] = run == 1 ? 128 : 255;
                    w[0] = (uint8_t)(255 - w[1]);
                    kly_terrain_set_splat(t, gx, gz, w);
                }
        KlyTerrainRenderer *tr = kly_terrain_renderer_create(rhi, KLY_RENDER_HDR_FORMAT, 0);
        KlyTerrainLayerMaterial lm[2];
        for (int k = 0; k < 2; k++)
            lm[k] = (KlyTerrainLayerMaterial){ .layer = (uint32_t)k,
                                               .pipeline = kly_renderer_terrain_layer_pipeline(r, k ? tc.handle : pc.handle),
                                               .materials = kly_rhi_buffer_bindless(rhi, tables[k]),
                                               .sampler = kly_renderer_draw_sampler(r), .textures = KLY_BINDLESS_NONE };
        TerrainHook h = { tr, t, kly_dv3(64, 60, 64), lm, 2 };
        render_terrain(rhi, r, &h, img);
        lums[run] = lum(img[(H / 2) * W + W / 2]);
        kly_terrain_renderer_release(tr, t);
        kly_terrain_renderer_destroy(tr);
        kly_terrain_destroy(t);
    }
    fprintf(stderr, "    toon and PBR layers: PBR %.1f, half and half %.1f, toon %.1f\n", (double)lums[0], (double)lums[1],
            (double)lums[2]);
    KLY_EXPECT(fabsf(lums[2] - lums[0]) > 6); /* toon is banded */
    float lo = fminf(lums[0], lums[2]), hi = fmaxf(lums[0], lums[2]);
    KLY_EXPECT(lums[1] > lo + 2 && lums[1] < hi - 2); /* in between: both shadings, mixed */
    KLY_EXPECT_EQ_INT(kly_rhi_validation_errors(rhi), 0);
    kly_free(img);
    for (int k = 0; k < 2; k++) kly_rhi_buffer_destroy(rhi, tables[k]);
    compiled_free(rhi, &pc);
    compiled_free(rhi, &tc);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}

/* Standalone material tables (terrain layers, foliage) with async uploads:
 * staged with their parameter blocks, copied with the zone uploads;
 * kly_renderer_wait_resident makes them drawable at once, and a frame's
 * graph can draw one the frame it is made (its copy is submitted ahead of
 * the frame and the graph waits for it on the GPU): no fallback frame,
 * the same image a blocking upload gives. A table destroyed while staged
 * drops its copy. Validation (with synchronization) clean. */
KLY_TEST(shader_graph_standalone_tables_upload_async) {
    if (!have_slangc()) return;
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    SgEnv e = sg_env();
    KlyGraph *g = kly_graph_create(e.type);
    KlyGraphId out = sg_add(g, "output.pbr", 400, 0), tint = sg_add(g, "param.color", 0, 0);
    sg_sets(&e, g, tint, "name", "tint");
    sg_set4(&e, g, tint, "value", 0.9f, 0.15f, 0.1f, 1);
    sg_link(g, tint, "out", out, "base_color");
    sg_setf(&e, g, out, "roughness", 1.0f);
    KlyTerrainSettings s = kly_terrain_settings_default();
    s.resolution = 33;
    s.layer_count = 1;
    s.layers[0].color = kly_v4(0.2f, 0.8f, 0.2f, 1); /* the fallback: green */
    s.layers[0].detail = 0;
    KlyTerrain *t = kly_terrain_create(&(KlyTerrainDesc){ .settings = &s });
    kly_terrain_tile_create(t, kly_terrain_column(0, 0), 0.0);
    Rgba8 *img[3] = { KLY_NEW_ARRAY(Rgba8, W * H), KLY_NEW_ARRAY(Rgba8, W * H), KLY_NEW_ARRAY(Rgba8, W * H) },
          *plain = KLY_NEW_ARRAY(Rgba8, W * H);
    for (int async = 0; async < 2; async++) {
        KlyRenderer *r = kly_renderer_create(rhi, NULL);
        kly_renderer_set_async_uploads(r, async == 1);
        Compiled c;
        KLY_REQUIRE(compile_graph(r, g, 990, &c));
        KlyMaterialDesc d = graph_desc(rhi, &c);
        KlyBuffer table = kly_renderer_material_table(r, &d, 1);
        KlyBuffer gone = kly_renderer_material_table(r, &d, 1);
        kly_renderer_material_buffer_destroy(r, gone); /* staged: its copy is dropped */
        KLY_EXPECT(kly_renderer_material_table_ready(r, table, NULL) == !async);
        if (async) {
            kly_renderer_submit_uploads(r); /* submitted, not resident for this frame yet */
            KLY_EXPECT(!kly_renderer_material_table_ready(r, table, NULL));
            kly_renderer_wait_resident(r);
        }
        KLY_EXPECT(kly_renderer_material_table_ready(r, table, NULL));
        KlyTerrainRenderer *tr = kly_terrain_renderer_create(rhi, KLY_RENDER_HDR_FORMAT, 0);
        KLY_REQUIRE(tr != NULL);
        KlyTerrainLayerMaterial lm = { .layer = 0, .pipeline = kly_renderer_terrain_layer_pipeline(r, c.handle),
                                       .materials = kly_rhi_buffer_bindless(rhi, table), .sampler = kly_renderer_draw_sampler(r),
                                       .textures = KLY_BINDLESS_NONE };
        TerrainHook h = { tr, t, kly_dv3(32, 40, 32), &lm, 1, NULL, 0 };
        render_terrain(rhi, r, &h, img[async]);
        if (!async) { /* the layer's own colour, for comparison */
            h.lm_count = 0;
            render_terrain(rhi, r, &h, plain);
        } else { /* a table made now, drawn by the next frame: no wait, no fallback */
            KlyBuffer now = kly_renderer_material_table(r, &d, 1);
            KLY_EXPECT(!kly_renderer_material_table_ready(r, now, NULL));
            lm.materials = kly_rhi_buffer_bindless(rhi, now);
            h.r = r;
            h.ready_table = now;
            render_terrain(rhi, r, &h, img[2]);
            KLY_EXPECT(h.ready);
            kly_renderer_material_buffer_destroy(r, now);
        }
        kly_terrain_renderer_destroy(tr);
        kly_renderer_material_buffer_destroy(r, table);
        compiled_free(rhi, &c);
        kly_renderer_destroy(r);
    }
    shot("terrain_async_table", img[1]);
    int max, fmax;
    float mean, fmean;
    diff(img[0], img[1], &max, &mean);
    diff(plain, img[1], &fmax, &fmean);
    fprintf(stderr, "    async table: blocking vs async max %d; vs the layer's own colour mean %.1f\n", max, (double)fmean);
    KLY_EXPECT_EQ_INT(max, 0);     /* async uploads draw what blocking ones draw */
    KLY_EXPECT(fmean > 10.0f);     /* and that is the material, not the fallback */
    diff(img[0], img[2], &max, &mean);
    fprintf(stderr, "    a table drawn the frame it was made: vs blocking max %d\n", max);
    KLY_EXPECT_EQ_INT(max, 0);
    kly_free(plain);
    kly_free(img[0]);
    kly_free(img[1]);
    kly_free(img[2]);
    kly_terrain_destroy(t);
    kly_graph_destroy(g);
    sg_env_free(&e);
    gpu_done(rhi);
}

/* The terrain hook with the sun cascades too. */
static void terrain_hook_shadowed(void *user, KlyRenderGraph *g, const KlyRenderHookContext *c) {
    const TerrainHook *h = user;
    KlyTerrainView tv = { .view = c->view, .proj = c->proj, .camera = h->eye, .layer_materials = h->lm,
                          .layer_material_count = h->lm_count, .view_constants = c->view_constants,
                          .foliage_materials = h->fm, .foliage_material_count = h->fm_count };
    if (c->stage == KLY_RENDER_HOOK_DEPTH) kly_terrain_render_add_depth(g, h->tr, h->t, &tv, c->depth, "terrain depth");
    if (c->stage == KLY_RENDER_HOOK_SHADOW) {
        KlyTerrainShadowView sv = { .atlas = c->shadow->atlas, .cascade_count = c->shadow->cascade_count,
                                    .depth_bias = c->shadow->depth_bias, .depth_bias_slope = c->shadow->depth_bias_slope };
        for (uint32_t i = 0; i < sv.cascade_count && i < KLY_TERRAIN_SHADOW_VIEWS; ++i) {
            sv.view_proj[i] = c->shadow->view_proj[i];
            sv.rect[i] = c->shadow->rect[i];
            sv.view_constants[i] = c->shadow->view_constants[i];
        }
        kly_terrain_render_add_shadows(g, h->tr, h->t, &tv, &sv, "terrain shadows");
    }
    if (c->stage == KLY_RENDER_HOOK_OPAQUE && c->view_constants.id) {
        KlyTerrainLighting l = { c->view_constants, c->lights, c->cluster_counts, c->cluster_indices, c->shadow_tiles,
                                 c->sun_shadows, c->local_shadows, c->ao };
        tv.lighting = &l;
        kly_terrain_render_add(g, h->tr, h->t, &tv, c->color, c->depth, "terrain");
    }
}

/* A top-down frame with a low sun from +X and its shadows. */
static void render_terrain_shadowed(KlyRhi *rhi, KlyRenderer *r, TerrainHook *h, Rgba8 *out) {
    KlyBuffer px = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = W * H * 4, .memory = KLY_MEMORY_READBACK, .name = "px" });
    KlyRenderGraph *g = kly_rg_create(rhi);
    kly_rhi_frame_begin(rhi);
    KlyRenderView v = {
        .view = kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3(0, -1, 0), kly_v3(0, 0, -1)),
        .proj = kly_mat4_perspective(40 * KLY_DEG2RAD, (float)W / H, 0.1f, 200.0f),
        .width = W, .height = H, .clear_color = { 0, 0, 0, 1 }, .sun_direction = { 0.7f, 1, 0 }, .sun_color = { 1, 1, 1 },
        .ambient = { 0.03f, 0.03f, 0.03f }, .ground_ambient = { 0, 0, 0 }, .path = KLY_RENDER_PATH_FULL,
        .camera_position = { h->eye.x, h->eye.y, h->eye.z }, .flags = KLY_VIEW_NO_BLOOM | KLY_VIEW_NO_SKY,
        .hook = terrain_hook_shadowed, .hook_user = h,
    };
    KlyViewOutputs vo = kly_render_add_view(g, r, &v, "main");
    CopyTex d = { vo.color, kly_rg_import_buffer(g, "readback", px, 0, KLY_RHI_ACCESS_HOST_READ, KLY_RHI_ACCESS_HOST_READ) };
    KlyRgPass p = kly_rg_add_pass(g, "readback", KLY_QUEUE_GRAPHICS, exec_copy_tex, &d, sizeof d);
    kly_rg_use_texture(g, p, vo.color, KLY_RHI_ACCESS_TRANSFER_READ);
    kly_rg_use_buffer(g, p, d.dst, KLY_RHI_ACCESS_TRANSFER_WRITE);
    KlySyncPoint sp = kly_rg_execute(g);
    kly_rhi_frame_end(rhi);
    kly_rhi_sync_wait(rhi, sp);
    memcpy(out, kly_rhi_buffer_map(rhi, px), W * H * 4);
    kly_rg_destroy(g);
    kly_rhi_buffer_destroy(rhi, px);
}

/* Foliage drawn with an alpha-clipped material clips in the depth and
 * shadow passes too: a card cut into bands (checker alpha up its height)
 * casts a banded shadow, where the same card drawn opaque casts a solid
 * one. A transparent material's alpha is coverage (foliage is drawn
 * unsorted), in its shadow too: the same bands. And a foliage material's
 * vertex offset moves the card, its shadow with it. The shadow cascades
 * read the renderer's per-cascade view constants. Validation (with
 * synchronization) clean. */
KLY_TEST(shader_graph_foliage_clips_in_depth_and_shadows) {
    if (!have_slangc()) return;
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    SgEnv e = sg_env();
    enum { MASKED, OPAQUE, BLENDED, MOVED, N };
    Compiled c[N];
    for (int k = 0; k < N; k++) {
        KlyGraph *g = kly_graph_create(e.type);
        KlyGraphId out = sg_add(g, "output.pbr", 0, 0);
        sg_setf(&e, g, out, "blend", k == MASKED ? 1.0f : k == BLENDED ? 2.0f : 0.0f);
        sg_set4(&e, g, out, "base_color", 0.9f, 0.9f, 0.9f, 1);
        if (k == MOVED) { /* 6 m towards +Z, in world space */
            KlyGraphId off = sg_add(g, "const.vec3", -200, 200);
            sg_set3(&e, g, off, "value", 0, 0, 6);
            sg_link(g, off, "out", out, "vertex_offset");
            sg_setf(&e, g, out, "offset_space", 1);
        }
        KlyGraphId chk = sg_add(g, "pattern.checker", -200, 0);
        sg_set4(&e, g, chk, "color_a", 0, 0, 0, 0);
        sg_set4(&e, g, chk, "color_b", 1, 1, 1, 1);
        sg_set(&e, g, chk, "frequency", (float[]){ 4, 4 }, 2, NULL);
        KlyGraphId a = sg_add(g, "math.swizzle", -100, 0);
        sg_sets(&e, g, a, "mask", "a");
        sg_link(g, chk, "out", a, "in");
        sg_link(g, a, "out", out, "alpha");
        KLY_REQUIRE(compile_graph(r, g, 1200 + (uint64_t)k, &c[k]));
        kly_graph_destroy(g);
    }
    KLY_EXPECT(kly_renderer_foliage_depth_pipeline(r, c[MASKED].handle, true).id != 0);
    KLY_EXPECT(kly_renderer_foliage_depth_pipeline(r, c[MASKED].handle, false).id != 0);
    KLY_EXPECT(kly_renderer_foliage_depth_pipeline(r, c[OPAQUE].handle, true).id == 0); /* opaque: the plain shapes cast */
    KLY_EXPECT(kly_renderer_foliage_depth_pipeline(r, c[BLENDED].handle, true).id != 0);
    KLY_EXPECT(kly_renderer_foliage_depth_pipeline(r, c[MOVED].handle, true).id != 0); /* the moved shapes cast */
    KlyTerrainSettings s = kly_terrain_settings_default();
    s.resolution = 33;
    s.layer_count = 1;
    s.layers[0].color = kly_v4(0.8f, 0.8f, 0.8f, 1);
    s.layers[0].detail = 0;
    s.foliage_count = 1;
    s.foliage[0] = (KlyFoliageType){ .name = "card", .layer = 0, .density = 0, .max_slope_deg = 90, .min_height = -999,
                                     .max_height = 999, .min_scale = 1, .max_scale = 1, .size = 16, .shape = KLY_FOLIAGE_GRASS,
                                     .wind = -1, .lod_distance = { 200, 0 }, /* a big still clump of blade cards */
                                     .color = { 0.9f, 0.9f, 0.9f, 1 } };
    KlyTerrain *t = kly_terrain_create(&(KlyTerrainDesc){ .settings = &s });
    kly_terrain_tile_create(t, kly_terrain_column(0, 0), 0.0);
    KlyFoliageInstance inst = { { 32, 0, 32 }, 0, 1, 0 };
    kly_terrain_set_foliage(t, 0, &inst, 1);
    KlyTerrainRenderer *tr = kly_terrain_renderer_create(rhi, KLY_RENDER_HDR_FORMAT, 0);
    KLY_REQUIRE(tr != NULL);
    Rgba8 *img[N];
    for (int k = 0; k < N; k++) img[k] = KLY_NEW_ARRAY(Rgba8, W * H);
    for (int k = 0; k < N; k++) {
        KlyMaterialDesc d = graph_desc(rhi, &c[k]);
        KlyBuffer table = kly_renderer_material_table(r, &d, 1);
        KlyFoliageMaterial fm = { .type = 0, .pipeline = kly_renderer_foliage_pipeline(r, c[k].handle),
                                  .materials = kly_rhi_buffer_bindless(rhi, table), .sampler = kly_renderer_draw_sampler(r),
                                  .textures = KLY_BINDLESS_NONE,
                                  .depth_pipeline = kly_renderer_foliage_depth_pipeline(r, c[k].handle, false),
                                  .shadow_pipeline = kly_renderer_foliage_depth_pipeline(r, c[k].handle, true) };
        KLY_REQUIRE(fm.pipeline.id != 0);
        TerrainHook h = { tr, t, kly_dv3(30, 40, 32), NULL, 0, &fm, 1 };
        render_terrain_shadowed(rhi, r, &h, img[k]);
        kly_renderer_material_buffer_destroy(r, table);
    }
    shot("foliage_clip_shadow_masked", img[MASKED]);
    shot("foliage_clip_shadow_opaque", img[OPAQUE]);
    shot("foliage_clip_shadow_blended", img[BLENDED]);
    shot("foliage_clip_shadow_moved", img[MOVED]);
    /* the ground in the opaque card's shadow (left of the card: the sun is
     * at +X), and how much of it the masked card lets the sun through */
    float lit = 0;
    for (int x = 0; x < 8; x++) lit = fmaxf(lit, lum(img[1][(H / 2) * W + W - 1 - x]));
    uint32_t shadow = 0, through = 0;
    for (int i = 0; i < W * H; i++) {
        float lo = lum(img[1][i]), lm = lum(img[0][i]);
        if (lo > lit * 0.4f) continue;
        shadow++;
        if (lm > lit * 0.6f) through++;
    }
    fprintf(stderr, "    foliage clip: ground lit %.0f, opaque shadow %u px, lit through the masked card %u px\n", (double)lit,
            shadow, through);
    KLY_EXPECT(lit > 60);
    KLY_EXPECT(shadow > 60);
    KLY_EXPECT(through > shadow / 4);
    /* the transparent card's coverage: the same bands of sun through it;
     * the moved card's shadow moved with it */
    uint32_t through_blend = 0, moved_shadow = 0, moved_same = 0;
    for (int i = 0; i < W * H; i++) {
        float lo = lum(img[OPAQUE][i]), lb = lum(img[BLENDED][i]), lmv = lum(img[MOVED][i]);
        if (lo <= lit * 0.4f && lb > lit * 0.6f) through_blend++;
        if (lmv <= lit * 0.4f) {
            moved_shadow++;
            moved_same += lo <= lit * 0.4f;
        }
    }
    fprintf(stderr, "    foliage coverage: %u px lit through the transparent card; moved card: shadow %u px, %u where the "
            "unmoved one's is\n", through_blend, moved_shadow, moved_same);
    KLY_EXPECT(through_blend > shadow / 4);
    KLY_EXPECT(moved_shadow > 60);
    KLY_EXPECT(moved_same < moved_shadow / 2);
    for (int k = 0; k < N; k++) kly_free(img[k]);
    kly_terrain_renderer_destroy(tr);
    kly_terrain_destroy(t);
    for (int k = 0; k < N; k++) compiled_free(rhi, &c[k]);
    sg_env_free(&e);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}
