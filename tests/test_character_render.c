/* Character bakes drawn by the renderer (FULL path, static mesh path, no
 * skinning) on lavapipe: a lineup of diverse characters and a close-up of
 * their faces, and the expression shapes on one face. Skips cleanly
 * without a Vulkan device.
 *
 * Set KLY_TEST_SHOTS=<dir> to write the images there (PNG). */
#include "kly_test.h"
#include "character_gallery.h"
#include "kly/character.h"
#include "kly/mem.h"
#include "kly/render.h"
#include "kly/render_graph.h"
#include "kly/rhi.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <stb_image_write.h>

typedef struct Rgba8 { uint8_t r, g, b, a; } Rgba8;
typedef struct CopyTex { KlyRgTexture src; KlyRgBuffer dst; } CopyTex;

static void exec_copy_tex(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const CopyTex *d = data;
    kly_cmd_copy_texture_to_buffer(cmd, kly_rg_get_texture(ctx, d->src), 0, 0, kly_rg_get_buffer(ctx, d->dst), 0);
}

static void readback_tex(KlyRenderGraph *g, KlyRgTexture t, KlyBuffer dst) {
    CopyTex d = { t, kly_rg_import_buffer(g, "readback", dst, 0, KLY_RHI_ACCESS_HOST_READ, KLY_RHI_ACCESS_HOST_READ) };
    KlyRgPass p = kly_rg_add_pass(g, "readback", KLY_QUEUE_GRAPHICS, exec_copy_tex, &d, sizeof d);
    kly_rg_use_texture(g, p, t, KLY_RHI_ACCESS_TRANSFER_READ);
    kly_rg_use_buffer(g, p, d.dst, KLY_RHI_ACCESS_TRANSFER_WRITE);
}

static void write_cb(void *ctx, void *data, int size) { fwrite(data, 1, (size_t)size, (FILE *)ctx); }

static void shot(const char *name, const Rgba8 *px, uint32_t w, uint32_t h) {
    const char *dir = getenv("KLY_TEST_SHOTS");
    if (!dir) return;
    char path[1024];
    snprintf(path, sizeof path, "%s/%s.png", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    stbi_write_png_to_func(write_cb, f, (int)w, (int)h, 4, px, (int)w * 4);
    fclose(f);
}

typedef struct Scene {
    KlyCharBaker *bakers[GALLERY_COUNT];
    KlySubmesh *subs[GALLERY_COUNT];
    KlyCookMesh meshes[GALLERY_COUNT];
    KlyCookInstance inst[GALLERY_COUNT];
    KlyVec(KlyMaterialDesc) mats;
    uint64_t tex_guid[GALLERY_COUNT * 3];
    uint32_t tex_count;
    KlyZoneBatch batch;
} Scene;

static uint32_t upload_texture(KlyRenderer *r, const KlyCharTexture *t, uint64_t guid) {
    KlyTextureMip mips[16];
    uint64_t off = 0;
    uint32_t w = t->width, h = t->height;
    for (uint32_t m = 0; m < t->mip_count && m < 16; ++m) {
        uint64_t size = (uint64_t)w * h * 4;
        mips[m] = (KlyTextureMip){ t->pixels + off, size };
        off += size;
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
    }
    KlyRenderTextureDesc d = { KLY_FORMAT_RGBA8_SRGB, t->width, t->height, t->mip_count, mips, t->name };
    return kly_renderer_texture_acquire(r, guid, &d);
}

KLY_TEST(character_render_lineup) {
    KlyRhi *rhi = kly_rhi_create(&(KlyRhiDesc){ .app_name = "test_character_render", .validation = KLY_RHI_VALIDATION_ON });
    if (!rhi) {
        fprintf(stderr, "    note: no Vulkan device, GPU test skipped\n");
        return;
    }
    kly_test_allow_leaks();
    KlyCharBase *base = kly_char_base_generate(&(KlyCharBaseDesc){ .anatomy = true });
    KLY_REQUIRE(base != NULL);
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    Scene sc;
    memset(&sc, 0, sizeof sc);
    KlyCharBakeOptions o;
    memset(&o, 0, sizeof o);
    o.gates = kly_char_gates_default();
    o.gates.young_ages = true;
    o.texture_size = 512;
    const float spacing = 0.85f;
    for (int i = 0; i < GALLERY_COUNT; ++i) {
        KlyCharacter c;
        gallery_character(i, &c);
        sc.bakers[i] = kly_char_baker_create(base);
        kly_char_baker_update(sc.bakers[i], &c, &o);
        const KlyCharBake *b = kly_char_baker_result(sc.bakers[i]);
        uint32_t first_mat = sc.mats.len;
        for (uint32_t m = 0; m < b->material_count; ++m) {
            KlyMaterialDesc d = b->materials[m].desc;
            int32_t t = b->materials[m].texture;
            if (t >= 0) {
                uint64_t guid = 0xc4a40000ull + (uint64_t)i * 4 + (uint64_t)t;
                d.base_color_texture = upload_texture(r, &b->textures[t], guid);
                sc.tex_guid[sc.tex_count++] = guid;
            }
            kly_vec_push(&sc.mats, d);
        }
        sc.subs[i] = kly_alloc(sizeof(KlySubmesh) * b->submesh_count);
        for (uint32_t s = 0; s < b->submesh_count; ++s) {
            sc.subs[i][s] = b->submeshes[s];
            sc.subs[i][s].material += first_mat;
        }
        KlyMeshData md = kly_char_bake_mesh(b);
        md.submeshes = sc.subs[i];
        sc.meshes[i] = (KlyCookMesh){ 0xc4a4ull + (uint64_t)i, md };
        float x = ((float)i - 0.5f * (float)(GALLERY_COUNT - 1)) * spacing;
        sc.inst[i] = (KlyCookInstance){ (uint32_t)i, kly_mat4_translate(kly_v3(x, 0, 0)), 100u + (uint64_t)i };
        kly_char_fini(&c);
    }
    KLY_REQUIRE(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = sc.meshes, .mesh_count = GALLERY_COUNT, .instances = sc.inst,
                                                  .instance_count = GALLERY_COUNT, .materials = sc.mats.data,
                                                  .material_count = sc.mats.len },
                              &sc.batch));
    KlyRenderZone *z = kly_renderer_zone_create(r, &sc.batch, sc.mats.data, sc.mats.len);
    kly_renderer_zone_adopt_textures(z, sc.tex_guid, sc.tex_count);
    KLY_REQUIRE(z != NULL);
    /* the floor-less lineup, then the faces */
    struct {
        const char *name;
        uint32_t w, h;
        KlyVec3 eye, target;
        float fov;
    } views[2] = {
        { "character_lineup", 960, 540, { 0.0f, 1.05f, 4.6f }, { 0.0f, 0.88f, 0.0f }, 45.0f },
        { "character_faces", 960, 360, { 0.0f, 1.45f, 1.9f }, { 0.0f, 1.40f, 0.0f }, 40.0f },
    };
    KlyRenderGraph *g = kly_rg_create(rhi);
    for (int vi = 0; vi < 2; ++vi) {
        uint32_t W = views[vi].w, H = views[vi].h;
        KlyVec3 eye = views[vi].eye;
        KlyViewZone vz = { z, kly_v3_sub(kly_v3(0, 0, 0), eye) };
        KlyRenderView v = {
            .view = kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3_sub(views[vi].target, eye), kly_v3(0, 1, 0)),
            .proj = kly_mat4_perspective(views[vi].fov * KLY_DEG2RAD, (float)W / (float)H, 0.05f, 50.0f),
            .width = W,
            .height = H,
            .clear_color = { 0.55f, 0.60f, 0.66f, 1 },
            .sun_direction = kly_v3_norm(kly_v3(-0.35f, 0.8f, 0.55f)),
            .sun_color = { 2.2f, 2.1f, 1.95f },
            .ambient = { 0.38f, 0.40f, 0.46f },
            .zones = &vz,
            .zone_count = 1,
            .cull_flags = KLY_CULL_FRUSTUM,
            .path = KLY_RENDER_PATH_FULL,
            .camera_position = { eye.x, eye.y, eye.z },
        };
        KlyBuffer px = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = (uint64_t)W * H * 4, .memory = KLY_MEMORY_READBACK, .name = "shot" });
        kly_rhi_frame_begin(rhi);
        kly_rg_reset(g);
        KlyViewOutputs out = kly_render_add_view(g, r, &v, "main");
        readback_tex(g, out.color, px);
        KlySyncPoint sp = kly_rg_execute(g);
        kly_rhi_frame_end(rhi);
        kly_rhi_sync_wait(rhi, sp);
        const Rgba8 *img = kly_rhi_buffer_map(rhi, px);
        shot(views[vi].name, img, W, H);
        /* characters cover a good part of the frame and differ from the background */
        uint32_t fg = 0;
        for (uint32_t k = 0; k < W * H; ++k) {
            int dr = abs((int)img[k].r - (int)img[0].r), dg = abs((int)img[k].g - (int)img[0].g), db = abs((int)img[k].b - (int)img[0].b);
            if (dr + dg + db > 40) fg++;
        }
        fprintf(stderr, "    note: %s %ux%u, %.1f%% character pixels\n", views[vi].name, W, H, 100.0 * fg / (W * H));
        KLY_EXPECT(fg > W * H / 20);
        kly_rhi_buffer_destroy(rhi, px);
    }
    kly_rg_destroy(g);
    kly_renderer_zone_destroy(r, z);
    kly_renderer_destroy(r);
    kly_rhi_wait_idle(rhi);
    KLY_EXPECT_EQ_INT(kly_rhi_validation_errors(rhi), 0);
    kly_rhi_destroy(rhi);
    kly_zone_batch_free(&sc.batch);
    for (int i = 0; i < GALLERY_COUNT; ++i) {
        kly_char_baker_destroy(sc.bakers[i]);
        kly_free(sc.subs[i]);
    }
    kly_vec_free(&sc.mats);
    kly_char_base_free(base);
}

/* Expression shapes on one face (morphs applied on the CPU, positions and
 * normals), drawn close up: neutral, smile, jawOpen, eyeBlink, browInnerUp,
 * mouthFunnel. Each differs from the neutral face where its muscles are. */
KLY_TEST(character_render_expressions) {
    KlyRhi *rhi = kly_rhi_create(&(KlyRhiDesc){ .app_name = "test_character_render", .validation = KLY_RHI_VALIDATION_ON });
    if (!rhi) {
        fprintf(stderr, "    note: no Vulkan device, GPU test skipped\n");
        return;
    }
    kly_test_allow_leaks();
    KlyCharBase *base = kly_char_base_generate(&(KlyCharBaseDesc){ .anatomy = true });
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(base && r);
    KlyCharacter c;
    gallery_character(1, &c);
    c.hair.style = KLY_CHAR_HAIR_SHORT;
    c.accessories.hearing_aids = KLY_CHAR_HEARING_NONE;
    KlyCharBaker *bk = kly_char_baker_create(base);
    KlyCharBakeOptions o = { .gates = kly_char_gates_default(), .texture_size = 512 };
    kly_char_baker_update(bk, &c, &o);
    const KlyCharBake *b = kly_char_baker_result(bk);
    static const struct { const char *name; const char *morphs[2]; } shots[] = {
        { "expression_neutral", { NULL, NULL } },
        { "expression_smile", { "mouthSmileLeft", "mouthSmileRight" } },
        { "expression_jawOpen", { "jawOpen", NULL } },
        { "expression_eyeBlink", { "eyeBlinkLeft", "eyeBlinkRight" } },
        { "expression_browInnerUp", { "browInnerUp", NULL } },
        { "expression_mouthFunnel", { "mouthFunnel", NULL } },
    };
    enum { W = 480, H = 480, N = (int)KLY_ARRAY_COUNT(shots) };
    Rgba8 *imgs = kly_alloc(sizeof(Rgba8) * W * H * N);
    KlyVec3 *pos = kly_alloc(sizeof(KlyVec3) * b->vertex_count), *nrm = kly_alloc(sizeof(KlyVec3) * b->vertex_count);
    float *w = kly_calloc(b->morph_count, sizeof(float));
    KlyVec3 head = b->joints_desc[kly_char_joint_find("Head")].position;
    KlyRenderGraph *g = kly_rg_create(rhi);
    for (int si = 0; si < N; ++si) {
        memset(w, 0, sizeof(float) * b->morph_count);
        for (int k = 0; k < 2; ++k)
            if (shots[si].morphs[k]) {
                int32_t m = kly_char_bake_find_morph(b, shots[si].morphs[k]);
                KLY_REQUIRE(m >= 0);
                w[m] = 1.0f;
            }
        kly_char_bake_apply_morphs(b, w, pos);
        memcpy(nrm, b->normals, sizeof(KlyVec3) * b->vertex_count);
        for (uint32_t m = 0; m < b->morph_count; ++m) {
            if (w[m] == 0) continue;
            for (uint32_t k = 0; k < b->morphs[m].count; ++k)
                nrm[b->morphs[m].indices[k]] = kly_v3_add(nrm[b->morphs[m].indices[k]], kly_v3_scale(b->morphs[m].normals[k], w[m]));
        }
        for (uint32_t v = 0; v < b->vertex_count; ++v) nrm[v] = kly_v3_norm(nrm[v]);
        KlyVec(KlyMaterialDesc) mats = { 0 };
        uint64_t tex[3];
        uint32_t ntex = 0;
        for (uint32_t m = 0; m < b->material_count; ++m) {
            KlyMaterialDesc d = b->materials[m].desc;
            int32_t t = b->materials[m].texture;
            if (t >= 0) {
                uint64_t guid = 0xe5e00000ull + (uint64_t)si * 4 + (uint64_t)t;
                d.base_color_texture = upload_texture(r, &b->textures[t], guid);
                bool have = false;
                for (uint32_t i = 0; i < ntex; ++i) have = have || tex[i] == guid;
                if (!have) tex[ntex++] = guid;
            }
            kly_vec_push(&mats, d);
        }
        KlyMeshData md = kly_char_bake_mesh(b);
        md.positions = pos;
        md.normals = nrm;
        KlyCookMesh cm = { 0xe5e0ull + (uint64_t)si, md };
        KlyCookInstance ci = { 0, kly_mat4_identity(), 900u + (uint64_t)si };
        KlyZoneBatch batch;
        KLY_REQUIRE(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = &cm, .mesh_count = 1, .instances = &ci, .instance_count = 1,
                                                      .materials = mats.data, .material_count = mats.len },
                                  &batch));
        KlyRenderZone *z = kly_renderer_zone_create(r, &batch, mats.data, mats.len);
        KLY_REQUIRE(z != NULL);
        kly_renderer_zone_adopt_textures(z, tex, ntex);
        KlyVec3 eye = kly_v3_add(head, kly_v3(0.05f, 0.10f, 0.42f)), target = kly_v3_add(head, kly_v3(0, 0.085f, 0));
        KlyViewZone vz = { z, kly_v3_sub(kly_v3(0, 0, 0), eye) };
        KlyRenderView v = {
            .view = kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3_sub(target, eye), kly_v3(0, 1, 0)),
            .proj = kly_mat4_perspective(32.0f * KLY_DEG2RAD, 1.0f, 0.05f, 20.0f),
            .width = W,
            .height = H,
            .clear_color = { 0.55f, 0.60f, 0.66f, 1 },
            .sun_direction = kly_v3_norm(kly_v3(-0.35f, 0.7f, 0.65f)),
            .sun_color = { 2.2f, 2.1f, 1.95f },
            .ambient = { 0.42f, 0.44f, 0.50f },
            .zones = &vz,
            .zone_count = 1,
            .cull_flags = KLY_CULL_FRUSTUM,
            .path = KLY_RENDER_PATH_FULL,
            .camera_position = { eye.x, eye.y, eye.z },
        };
        KlyBuffer px = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = (uint64_t)W * H * 4, .memory = KLY_MEMORY_READBACK, .name = "shot" });
        kly_rhi_frame_begin(rhi);
        kly_rg_reset(g);
        KlyViewOutputs out = kly_render_add_view(g, r, &v, "main");
        readback_tex(g, out.color, px);
        KlySyncPoint sp = kly_rg_execute(g);
        kly_rhi_frame_end(rhi);
        kly_rhi_sync_wait(rhi, sp);
        memcpy(&imgs[(size_t)si * W * H], kly_rhi_buffer_map(rhi, px), sizeof(Rgba8) * W * H);
        shot(shots[si].name, &imgs[(size_t)si * W * H], W, H);
        kly_rhi_buffer_destroy(rhi, px);
        kly_rhi_wait_idle(rhi);
        kly_renderer_zone_destroy(r, z);
        kly_zone_batch_free(&batch);
        kly_vec_free(&mats);
    }
    /* every expression changes the face */
    for (int si = 1; si < N; ++si) {
        uint32_t diff = 0;
        for (uint32_t k = 0; k < W * H; ++k) {
            const Rgba8 *a = &imgs[k], *q = &imgs[(size_t)si * W * H + k];
            diff += abs((int)a->r - (int)q->r) + abs((int)a->g - (int)q->g) + abs((int)a->b - (int)q->b) > 30;
        }
        fprintf(stderr, "    note: %s: %.1f%% of the face differs from neutral\n", shots[si].name, 100.0 * diff / (W * H));
        KLY_EXPECT(diff > W * H / 400);
    }
    kly_rg_destroy(g);
    kly_renderer_destroy(r);
    kly_rhi_wait_idle(rhi);
    KLY_EXPECT_EQ_INT(kly_rhi_validation_errors(rhi), 0);
    kly_rhi_destroy(rhi);
    kly_free(imgs);
    kly_free(pos);
    kly_free(nrm);
    kly_free(w);
    kly_char_baker_destroy(bk);
    kly_char_fini(&c);
    kly_char_base_free(base);
}
