/* Klytotech editor — Dear ImGui renderer on the engine's RHI.
 *
 * Instead of ImGui's stock Vulkan backend, draw lists go through the RHI and
 * render graph like everything else:
 *
 *  - Textures: ImGui 1.92 texture requests (ImGuiBackendFlags_
 *    RendererHasTextures) become RHI textures; ImTextureID holds the
 *    KlyTexture handle and the shader samples it through its bindless index.
 *    Updates (new glyphs) re-create the texture: the old one is destroyed
 *    deferred, so frames in flight keep sampling it safely.
 *  - Geometry: every frame's vertices and indices are copied through the
 *    frame's staging ring (kly_cmd_upload_buffer) into per-frame-slot
 *    buffers; the vertex shader pulls ImDrawVert from the bindless storage
 *    buffer, the index buffer is bound normally.
 *  - Frame: one render graph: the viewport scene (ed_scene_gpu.c), an upload
 *    pass, then the UI pass into a persistent RGBA8 image ("ui"), which the
 *    UI pass may sample the scene image from (ED_TEX_SCENE). Offscreen
 *    rendering reads "ui" back; presenting blits it into the swapchain image
 *    with a fullscreen triangle in a separate submission that waits on and
 *    signals the swapchain. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/log.h"
#include "kly/render_graph.h"
#include "kly/rhi.h"
#include "kly/thread.h"

const uint32_t *kly_editor_embedded_shader(const char *name, size_t *out_size);

/* ImTextureID values below this are special. */
#define ED_TEX_SCENE 1u
#define ED_CPU_SLOTS 4

typedef struct ImguiPush {
    float scale[2];
    float translate[2];
    uint32_t vertices, texture, sampler, pad;
} ImguiPush;

typedef struct FrameBuffers {
    KlyBuffer vb, ib;
    uint64_t vcap, icap;
    uint32_t vb_access, ib_access;
} FrameBuffers;

typedef struct PipeEntry {
    KlyFormat format;
    KlyPipeline ui, blit;
} PipeEntry;

struct EdGpu {
    KlyRhi *rhi;
    KlySampler sampler;
    PipeEntry pipes[4];
    uint32_t pipe_count;
    FrameBuffers frames[KLY_MAX_FRAMES_IN_FLIGHT];
    KlyRenderGraph *graph;
    EdSceneGpu *scene_gpu;
    const EdScene *scene;        /* requested this frame (or NULL) */
    KlyTexture ui;
    uint32_t ui_w, ui_h, ui_access;
    KlyVec(uint8_t) vtx_scratch;
    KlyVec(uint8_t) idx_scratch;
    struct { KlyTexture tex; uint32_t w, h; uint64_t gen; } cpu[ED_CPU_SLOTS];
    uint32_t live_textures;
};

static KlyShaderDesc shader(const char *name) {
    KlyShaderDesc d = { 0 };
    d.code = kly_editor_embedded_shader(name, &d.size);
    return d;
}

static PipeEntry *pipes_for(EdGpu *g, KlyFormat fmt) {
    for (uint32_t i = 0; i < g->pipe_count; i++)
        if (g->pipes[i].format == fmt) return &g->pipes[i];
    if (g->pipe_count == KLY_ARRAY_COUNT(g->pipes)) return NULL;
    PipeEntry *p = &g->pipes[g->pipe_count];
    KlyGraphicsPipelineDesc d = {
        .vs = shader("imgui.vs_imgui"), .fs = shader("imgui.fs_imgui"),
        .topology = KLY_TOPOLOGY_TRIANGLE_LIST, .cull = KLY_CULL_NONE,
        .color_count = 1, .color_formats = { fmt }, .blend = { KLY_BLEND_ALPHA },
        .name = "editor.imgui",
    };
    if (!d.vs.code || !d.fs.code) {
        kly_log_error("editor: ImGui shaders are missing");
        return NULL;
    }
    p->ui = kly_rhi_graphics_pipeline_create(g->rhi, &d);
    d.vs = shader("imgui.vs_blit");
    d.fs = shader("imgui.fs_blit");
    d.blend[0] = KLY_BLEND_OPAQUE;
    d.name = "editor.blit";
    p->blit = kly_rhi_graphics_pipeline_create(g->rhi, &d);
    if (!p->ui.id || !p->blit.id) return NULL;
    p->format = fmt;
    g->pipe_count++;
    return p;
}

EdGpu *ed_gpu_create(KlyRhi *rhi) {
    if (!rhi) return NULL;
    EdGpu *g = KLY_NEW(EdGpu);
    g->rhi = rhi;
    g->sampler = kly_rhi_sampler_create(rhi, &(KlySamplerDesc){
        .min_filter = KLY_FILTER_LINEAR, .mag_filter = KLY_FILTER_LINEAR, .mip_filter = KLY_FILTER_LINEAR,
        .address_u = KLY_ADDRESS_CLAMP, .address_v = KLY_ADDRESS_CLAMP, .address_w = KLY_ADDRESS_CLAMP,
        .name = "editor.ui" });
    g->graph = kly_rg_create(rhi);
    g->scene_gpu = ed_scene_gpu_create(rhi);
    if (!pipes_for(g, KLY_FORMAT_RGBA8_UNORM)) {
        ed_gpu_destroy(g);
        return NULL;
    }
    return g;
}

EdSceneGpu *ed_gpu_scene(EdGpu *g) { return g ? g->scene_gpu : NULL; }

void ed_gpu_destroy(EdGpu *g) {
    if (!g) return;
    kly_rhi_wait_idle(g->rhi);
    for (uint32_t i = 0; i < g->pipe_count; i++) {
        kly_rhi_pipeline_destroy(g->rhi, g->pipes[i].ui);
        kly_rhi_pipeline_destroy(g->rhi, g->pipes[i].blit);
    }
    for (uint32_t i = 0; i < KLY_MAX_FRAMES_IN_FLIGHT; i++) {
        if (g->frames[i].vb.id) kly_rhi_buffer_destroy(g->rhi, g->frames[i].vb);
        if (g->frames[i].ib.id) kly_rhi_buffer_destroy(g->rhi, g->frames[i].ib);
    }
    for (uint32_t i = 0; i < ED_CPU_SLOTS; i++)
        if (g->cpu[i].tex.id) kly_rhi_texture_destroy(g->rhi, g->cpu[i].tex);
    if (g->ui.id) kly_rhi_texture_destroy(g->rhi, g->ui);
    ed_scene_gpu_destroy(g->scene_gpu);
    kly_rg_destroy(g->graph);
    kly_rhi_sampler_destroy(g->rhi, g->sampler);
    kly_vec_free(&g->vtx_scratch);
    kly_vec_free(&g->idx_scratch);
    kly_rhi_wait_idle(g->rhi);
    kly_free(g);
}

void ed_gpu_release_terrain(EdGpu *g, const KlyTerrain *t) {
    if (g) ed_scene_gpu_release_terrain(g->scene_gpu, t);
}

/* ---- textures ------------------------------------------------------------- */

static KlyTexture texture_from(EdGpu *g, ImTextureData *t) {
    KlyTexture tex = kly_rhi_texture_create(g->rhi, &(KlyTextureDesc){
        .format = KLY_FORMAT_RGBA8_UNORM, .width = (uint32_t)t->Width, .height = (uint32_t)t->Height,
        .usage = KLY_TEXTURE_SAMPLED | KLY_TEXTURE_TRANSFER_DST, .name = "editor.imgui_texture" });
    if (!tex.id) return tex;
    size_t n = (size_t)t->Width * (size_t)t->Height;
    if (t->Format == ImTextureFormat_RGBA32) {
        kly_rhi_upload_texture_now(g->rhi, tex, 0, 0, t->Pixels, n * 4, KLY_RHI_ACCESS_SHADER_READ);
    } else {
        uint8_t *rgba = kly_alloc(n * 4);
        for (size_t i = 0; i < n; i++) {
            rgba[i * 4 + 0] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = 255;
            rgba[i * 4 + 3] = t->Pixels[i];
        }
        kly_rhi_upload_texture_now(g->rhi, tex, 0, 0, rgba, n * 4, KLY_RHI_ACCESS_SHADER_READ);
        kly_free(rgba);
    }
    return tex;
}

void ed_gpu_textures(EdGpu *g, ImDrawData *dd) {
    if (!g || !dd || !dd->Textures) return;
    for (int i = 0; i < dd->Textures->Size; i++) {
        ImTextureData *t = dd->Textures->Data[i];
        if (t->Status == ImTextureStatus_WantCreate || t->Status == ImTextureStatus_WantUpdates) {
            KlyTexture old = { (uint32_t)t->TexID };
            KlyTexture tex = texture_from(g, t);
            if (!tex.id) continue;
            if (old.id) kly_rhi_texture_destroy(g->rhi, old);
            else g->live_textures++;
            t->TexID = tex.id;
            ImTextureData_SetStatus(t, ImTextureStatus_OK);
        } else if (t->Status == ImTextureStatus_WantDestroy && t->UnusedFrames > 0) {
            KlyTexture old = { (uint32_t)t->TexID };
            if (old.id) {
                kly_rhi_texture_destroy(g->rhi, old);
                g->live_textures--;
            }
            t->TexID = 0;
            ImTextureData_SetStatus(t, ImTextureStatus_Destroyed);
        }
    }
}

/* Destroys every ImGui texture (at shutdown, before the context goes). */
void ed_gpu_release_imgui_textures(EdGpu *g, ImDrawData *dd);
void ed_gpu_release_imgui_textures(EdGpu *g, ImDrawData *dd) {
    if (!g || !dd || !dd->Textures) return;
    for (int i = 0; i < dd->Textures->Size; i++) {
        ImTextureData *t = dd->Textures->Data[i];
        KlyTexture old = { (uint32_t)t->TexID };
        if (old.id) {
            kly_rhi_texture_destroy(g->rhi, old);
            g->live_textures--;
        }
        t->TexID = 0;
        ImTextureData_SetStatus(t, ImTextureStatus_Destroyed);
    }
}

uint64_t ed_gpu_scene_texture(EdGpu *g, const EdScene *scene) {
    if (!g || !scene || !scene->width || !scene->height) return 0;
    g->scene = scene;
    return ED_TEX_SCENE;
}

uint64_t ed_gpu_cpu_texture(EdGpu *g, uint32_t slot, const uint8_t *rgba, uint32_t w, uint32_t h, uint64_t gen) {
    if (!g || slot >= ED_CPU_SLOTS || !rgba || !w || !h) return 0;
    if (!g->cpu[slot].tex.id || g->cpu[slot].w != w || g->cpu[slot].h != h || g->cpu[slot].gen != gen) {
        if (g->cpu[slot].tex.id) kly_rhi_texture_destroy(g->rhi, g->cpu[slot].tex);
        g->cpu[slot].tex = kly_rhi_texture_create(g->rhi, &(KlyTextureDesc){
            .format = KLY_FORMAT_RGBA8_UNORM, .width = w, .height = h,
            .usage = KLY_TEXTURE_SAMPLED | KLY_TEXTURE_TRANSFER_DST, .name = "editor.cpu_image" });
        if (!g->cpu[slot].tex.id) return 0;
        kly_rhi_upload_texture_now(g->rhi, g->cpu[slot].tex, 0, 0, rgba, (uint64_t)w * h * 4, KLY_RHI_ACCESS_SHADER_READ);
        g->cpu[slot].w = w;
        g->cpu[slot].h = h;
        g->cpu[slot].gen = gen;
    }
    return g->cpu[slot].tex.id;
}

/* ---- frame ------------------------------------------------------------------ */

typedef struct UploadPass {
    EdGpu *gpu;
    KlyRgBuffer vb, ib;
    uint64_t vbytes, ibytes;
} UploadPass;

typedef struct UiPass {
    EdGpu *gpu;
    ImDrawData *dd;
    KlyRgBuffer vb, ib;
    KlyRgTexture scene;
    KlyPipeline pipe;
    uint32_t width, height;
} UiPass;

static void exec_upload(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const UploadPass *p = data;
    EdGpu *g = p->gpu;
    if (p->vbytes) kly_cmd_upload_buffer(cmd, kly_rg_get_buffer(ctx, p->vb), 0, g->vtx_scratch.data, p->vbytes);
    if (p->ibytes) kly_cmd_upload_buffer(cmd, kly_rg_get_buffer(ctx, p->ib), 0, g->idx_scratch.data, p->ibytes);
}

static void exec_ui(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const UiPass *p = data;
    EdGpu *g = p->gpu;
    ImDrawData *dd = p->dd;
    if (!dd || dd->TotalIdxCount == 0) return;
    KlyBuffer vb = kly_rg_get_buffer(ctx, p->vb), ib = kly_rg_get_buffer(ctx, p->ib);
    kly_cmd_bind_pipeline(cmd, p->pipe);
    kly_cmd_bind_index_buffer(cmd, ib, 0, sizeof(ImDrawIdx) == 2);
    ImguiPush pc = { 0 };
    pc.scale[0] = 2.0f / dd->DisplaySize.x;
    pc.scale[1] = 2.0f / dd->DisplaySize.y;
    pc.translate[0] = -1.0f - dd->DisplayPos.x * pc.scale[0];
    pc.translate[1] = -1.0f - dd->DisplayPos.y * pc.scale[1];
    pc.vertices = kly_rhi_buffer_bindless(g->rhi, vb);
    pc.sampler = kly_rhi_sampler_bindless(g->rhi, g->sampler);
    uint32_t scene_bindless = p->scene.id ? kly_rhi_texture_bindless(g->rhi, kly_rg_get_texture(ctx, p->scene))
                                          : KLY_BINDLESS_NONE;
    uint32_t last_tex = UINT32_MAX;
    uint32_t vtx_base = 0, idx_base = 0;
    ImVec2 off = dd->DisplayPos;
    for (int l = 0; l < dd->CmdLists.Size; l++) {
        ImDrawList *list = dd->CmdLists.Data[l];
        for (int c = 0; c < list->CmdBuffer.Size; c++) {
            ImDrawCmd *dc = &list->CmdBuffer.Data[c];
            if (dc->UserCallback) continue; /* no callbacks in the editor */
            float x0 = KLY_MAX(dc->ClipRect.x - off.x, 0.0f), y0 = KLY_MAX(dc->ClipRect.y - off.y, 0.0f);
            float x1 = KLY_MIN(dc->ClipRect.z - off.x, (float)p->width);
            float y1 = KLY_MIN(dc->ClipRect.w - off.y, (float)p->height);
            if (x1 <= x0 || y1 <= y0 || !dc->ElemCount) continue;
            ImTextureID id = ImDrawCmd_GetTexID(dc);
            uint32_t bindless = id == ED_TEX_SCENE ? scene_bindless
                                                   : kly_rhi_texture_bindless(g->rhi, (KlyTexture){ (uint32_t)id });
            if (bindless == KLY_BINDLESS_NONE) continue;
            if (bindless != last_tex) {
                pc.texture = bindless;
                kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
                last_tex = bindless;
            }
            kly_cmd_set_scissor(cmd, (KlyRect){ (int32_t)x0, (int32_t)y0, (uint32_t)(x1 - x0), (uint32_t)(y1 - y0) });
            kly_cmd_draw_indexed(cmd, dc->ElemCount, 1, idx_base + dc->IdxOffset, (int32_t)(vtx_base + dc->VtxOffset), 0);
        }
        vtx_base += (uint32_t)list->VtxBuffer.Size;
        idx_base += (uint32_t)list->IdxBuffer.Size;
    }
}

static bool ensure_buffer(EdGpu *g, KlyBuffer *b, uint64_t *cap, uint64_t need, uint32_t usage, uint32_t *access,
                          const char *name) {
    if (need <= *cap && b->id) return true;
    uint64_t sz = KLY_MAX(need + need / 2, (uint64_t)64 * 1024);
    if (b->id) kly_rhi_buffer_destroy(g->rhi, *b);
    *b = kly_rhi_buffer_create(g->rhi, &(KlyBufferDesc){ .size = sz, .usage = usage, .memory = KLY_MEMORY_GPU, .name = name });
    *cap = b->id ? sz : 0;
    *access = KLY_RHI_ACCESS_NONE;
    return b->id != 0;
}

static bool ensure_ui_target(EdGpu *g, uint32_t w, uint32_t h) {
    if (g->ui.id && g->ui_w == w && g->ui_h == h) return true;
    if (g->ui.id) kly_rhi_texture_destroy(g->rhi, g->ui);
    g->ui = kly_rhi_texture_create(g->rhi, &(KlyTextureDesc){
        .format = KLY_FORMAT_RGBA8_UNORM, .width = w, .height = h,
        .usage = KLY_TEXTURE_COLOR_TARGET | KLY_TEXTURE_SAMPLED | KLY_TEXTURE_TRANSFER_SRC, .name = "editor.ui" });
    g->ui_w = w;
    g->ui_h = h;
    g->ui_access = KLY_RHI_ACCESS_NONE;
    return g->ui.id != 0;
}

/* Builds and runs the frame graph into g->ui. */
static KlySyncPoint draw_frame(EdGpu *g, ImDrawData *dd, uint32_t w, uint32_t h, KlyEditorFrameStats *st) {
    uint64_t t0 = kly_time_ns(); // determinism: editor frame timing (presentation only)
    KlySyncPoint none = { 0 };
    PipeEntry *pipes = pipes_for(g, KLY_FORMAT_RGBA8_UNORM);
    if (!pipes || !ensure_ui_target(g, w, h)) return none;
    /* Concatenate geometry. */
    uint64_t vbytes = dd ? (uint64_t)dd->TotalVtxCount * sizeof(ImDrawVert) : 0;
    uint64_t ibytes = dd ? (uint64_t)dd->TotalIdxCount * sizeof(ImDrawIdx) : 0;
    ibytes = KLY_ALIGN_UP(ibytes, 4);
    kly_vec_resize(&g->vtx_scratch, (uint32_t)vbytes);
    kly_vec_resize(&g->idx_scratch, (uint32_t)ibytes);
    uint32_t draws = 0;
    if (dd) {
        uint8_t *vp = g->vtx_scratch.data, *ip = g->idx_scratch.data;
        for (int l = 0; l < dd->CmdLists.Size; l++) {
            ImDrawList *list = dd->CmdLists.Data[l];
            memcpy(vp, list->VtxBuffer.Data, (size_t)list->VtxBuffer.Size * sizeof(ImDrawVert));
            memcpy(ip, list->IdxBuffer.Data, (size_t)list->IdxBuffer.Size * sizeof(ImDrawIdx));
            vp += (size_t)list->VtxBuffer.Size * sizeof(ImDrawVert);
            ip += (size_t)list->IdxBuffer.Size * sizeof(ImDrawIdx);
            draws += (uint32_t)list->CmdBuffer.Size;
        }
    }

    kly_rhi_frame_begin(g->rhi);
    FrameBuffers *fb = &g->frames[kly_rhi_frame_slot(g->rhi)];
    bool ok = ensure_buffer(g, &fb->vb, &fb->vcap, KLY_MAX(vbytes, 4), KLY_BUFFER_STORAGE, &fb->vb_access, "editor.imgui_vb") &&
              ensure_buffer(g, &fb->ib, &fb->icap, KLY_MAX(ibytes, 4), KLY_BUFFER_INDEX, &fb->ib_access, "editor.imgui_ib");
    KlySyncPoint sp = none;
    if (ok) {
        KlyRenderGraph *rg = g->graph;
        kly_rg_reset(rg);
        KlyRgTexture scene = { 0 };
        if (g->scene && g->scene_gpu) scene.id = ed_scene_gpu_add(g->scene_gpu, rg, g->scene);
        KlyRgTextureDesc td = { .format = KLY_FORMAT_RGBA8_UNORM, .width = w, .height = h };
        KlyRgTexture ui = kly_rg_import_texture(rg, "editor/ui", g->ui, &td, g->ui_access, KLY_RHI_ACCESS_SHADER_READ);
        KlyRgBuffer vb = kly_rg_import_buffer(rg, "editor/vb", fb->vb, fb->vcap, fb->vb_access, KLY_RHI_ACCESS_SHADER_READ);
        KlyRgBuffer ib = kly_rg_import_buffer(rg, "editor/ib", fb->ib, fb->icap, fb->ib_access, KLY_RHI_ACCESS_INDEX);
        UploadPass up = { g, vb, ib, vbytes, ibytes };
        KlyRgPass pu = kly_rg_add_pass(rg, "editor/upload", KLY_QUEUE_GRAPHICS, exec_upload, &up, sizeof up);
        kly_rg_use_buffer(rg, pu, vb, KLY_RHI_ACCESS_TRANSFER_WRITE);
        kly_rg_use_buffer(rg, pu, ib, KLY_RHI_ACCESS_TRANSFER_WRITE);
        UiPass upass = { g, dd, vb, ib, scene, pipes->ui, w, h };
        KlyRgPass pd = kly_rg_add_pass(rg, "editor/ui", KLY_QUEUE_GRAPHICS, exec_ui, &upass, sizeof upass);
        const float clear[4] = { 0, 0, 0, 1 };
        kly_rg_color(rg, pd, 0, ui, KLY_LOAD_CLEAR, clear);
        kly_rg_use_buffer(rg, pd, vb, KLY_RHI_ACCESS_SHADER_READ);
        kly_rg_use_buffer(rg, pd, ib, KLY_RHI_ACCESS_INDEX);
        if (scene.id) kly_rg_use_texture(rg, pd, scene, KLY_RHI_ACCESS_SHADER_READ);
        kly_rg_side_effect(rg, pd);
        sp = kly_rg_execute(rg);
        g->ui_access = KLY_RHI_ACCESS_SHADER_READ;
        fb->vb_access = KLY_RHI_ACCESS_SHADER_READ;
        fb->ib_access = KLY_RHI_ACCESS_INDEX;
    }
    g->scene = NULL;
    if (st) {
        st->vertices = dd ? (uint32_t)dd->TotalVtxCount : 0;
        st->indices = dd ? (uint32_t)dd->TotalIdxCount : 0;
        st->draw_cmds = draws;
        st->render_ms = (double)(kly_time_ns() - t0) / 1e6; // determinism: presentation timing
    }
    return sp;
}

bool ed_gpu_render_offscreen(EdGpu *g, ImDrawData *dd, uint32_t w, uint32_t h, uint8_t *out, KlyEditorFrameStats *st) {
    if (!g || !w || !h) return false;
    KlySyncPoint sp = draw_frame(g, dd, w, h, st);
    kly_rhi_frame_end(g->rhi);
    if (!sp.value) return false;
    kly_rhi_sync_wait(g->rhi, sp);
    if (!out) return true;
    return kly_rhi_readback_texture_now(g->rhi, g->ui, 0, 0, KLY_RHI_ACCESS_SHADER_READ, out, (uint64_t)w * h * 4);
}

typedef struct BlitData {
    KlyPipeline pipe;
    uint32_t texture, sampler;
} BlitData;

bool ed_gpu_present(EdGpu *g, ImDrawData *dd, KlySwapchain *sc, KlyEditorFrameStats *st) {
    if (!g || !sc || !dd) return false;
    uint32_t w = (uint32_t)dd->DisplaySize.x, h = (uint32_t)dd->DisplaySize.y;
    if (!w || !h) return false;
    PipeEntry *pipes = pipes_for(g, kly_rhi_swapchain_format(sc));
    KlySyncPoint sp = draw_frame(g, dd, w, h, st);
    KlyTexture img = kly_rhi_swapchain_acquire(g->rhi, sc);
    if (!img.id || !pipes || !sp.value) {
        kly_rhi_frame_end(g->rhi);
        return false;
    }
    KlyCmd *cmd = kly_rhi_cmd_begin(g->rhi, KLY_QUEUE_GRAPHICS);
    KlyBarrier b = { .texture = img, .before = KLY_RHI_ACCESS_NONE, .after = KLY_RHI_ACCESS_COLOR_TARGET, .discard = true };
    kly_cmd_barriers(cmd, &b, 1);
    kly_cmd_begin_rendering(cmd, &(KlyRenderingDesc){
        .color_count = 1, .colors = { { .texture = img, .load = KLY_LOAD_DONT_CARE, .store = KLY_STORE_STORE } } });
    kly_cmd_bind_pipeline(cmd, pipes->blit);
    ImguiPush pc = { .texture = kly_rhi_texture_bindless(g->rhi, g->ui), .sampler = kly_rhi_sampler_bindless(g->rhi, g->sampler) };
    kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
    kly_cmd_draw(cmd, 3, 1, 0, 0);
    kly_cmd_end_rendering(cmd);
    b = (KlyBarrier){ .texture = img, .before = KLY_RHI_ACCESS_COLOR_TARGET, .after = KLY_RHI_ACCESS_PRESENT };
    kly_cmd_barriers(cmd, &b, 1);
    kly_rhi_submit(g->rhi, &(KlySubmitDesc){ .cmds = &cmd, .cmd_count = 1, .swapchain = sc });
    bool ok = kly_rhi_swapchain_present(g->rhi, sc);
    kly_rhi_frame_end(g->rhi);
    return ok;
}

/* ---- host helpers (kly/editor.h) ---- */

KlyRhi *kly_editor_rhi_create(int window_system, bool validation) {
    return kly_rhi_create(&(KlyRhiDesc){ .app_name = "klyto-editor",
                                         .validation = validation ? KLY_RHI_VALIDATION_ON : KLY_RHI_VALIDATION_OFF,
                                         .window_system = (KlyWindowSystem)window_system });
}

void kly_editor_rhi_report(KlyRhi *rhi, uint32_t *live_resources, uint32_t *validation_errors) {
    kly_rhi_wait_idle(rhi);
    uint32_t live[4];
    kly_rhi_live_counts(rhi, live);
    if (live_resources) *live_resources = live[0] + live[1] + live[2] + live[3];
    if (validation_errors) *validation_errors = kly_rhi_validation_errors(rhi);
}

void kly_editor_rhi_destroy(KlyRhi *rhi) { kly_rhi_destroy(rhi); }

int kly_editor_window_system(const char *system) {
    if (!system) return KLY_WINDOW_NONE;
    if (strcmp(system, "win32") == 0) return KLY_WINDOW_WIN32;
    if (strcmp(system, "x11") == 0) return KLY_WINDOW_XLIB;
    if (strcmp(system, "wayland") == 0) return KLY_WINDOW_WAYLAND;
    return KLY_WINDOW_NONE;
}

KlySwapchain *kly_editor_swapchain_create(KlyRhi *rhi, const char *system, void *display, void *window,
                                          uint64_t window_id, uint32_t width, uint32_t height) {
    KlyNativeWindow nw = { (KlyWindowSystem)kly_editor_window_system(system), display, window, window_id };
    return kly_rhi_swapchain_create(rhi, &(KlySwapchainDesc){ .window = nw, .width = width, .height = height, .vsync = true });
}

bool kly_editor_swapchain_resize(KlyRhi *rhi, KlySwapchain *sc, uint32_t width, uint32_t height) {
    return kly_rhi_swapchain_resize(rhi, sc, width, height);
}

void kly_editor_swapchain_destroy(KlyRhi *rhi, KlySwapchain *sc) { kly_rhi_swapchain_destroy(rhi, sc); }
