/* Render graph tests: compile (culling, barriers, aliasing, async compute,
 * subgraphs) without a GPU, then execution on a headless device. */
#include "kly_test.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/render_graph.h"

#include <stdio.h>
#include <stdlib.h>

static const KlyRgTextureDesc k_rt = { .format = KLY_FORMAT_RGBA8_UNORM, .width = 64, .height = 64 };
static const KlyRgTextureDesc k_depth = { .format = KLY_FORMAT_D32_FLOAT, .width = 64, .height = 64 };
static const float k_black[4] = { 0, 0, 0, 1 };

static const KlyRgBarrier *find_barrier(const KlyRenderGraph *g, uint32_t ci, uint32_t res, bool tex) {
    const KlyRgCompiledPass *cp = kly_rg_compiled(g, ci);
    for (uint32_t i = 0; cp && i < cp->barrier_count; i++) {
        if (cp->barriers[i].resource == res && cp->barriers[i].is_texture == tex) return &cp->barriers[i];
    }
    return NULL;
}

static uint32_t compiled_index(const KlyRenderGraph *g, KlyRgPass p) {
    for (uint32_t i = 0; i < kly_rg_compiled_count(g); i++) {
        if (kly_rg_compiled(g, i)->pass.id == p.id) return i;
    }
    return UINT32_MAX;
}

/* ---- Culling ------------------------------------------------------------- */

KLY_TEST(rg_culls_passes_nobody_consumes) {
    KlyRenderGraph *g = kly_rg_create(NULL);
    KlyRgTexture out = kly_rg_import_texture(g, "backbuffer", (KlyTexture){ 1 }, &k_rt, KLY_RHI_ACCESS_NONE, KLY_RHI_ACCESS_PRESENT);
    KlyRgTexture unused = kly_rg_texture(g, "unused", &k_rt);
    KlyRgTexture mid = kly_rg_texture(g, "mid", &k_rt);
    KlyRgPass a = kly_rg_add_pass(g, "dead", KLY_QUEUE_GRAPHICS, NULL, NULL, 0);
    kly_rg_color(g, a, 0, unused, KLY_LOAD_CLEAR, k_black);
    KlyRgPass b = kly_rg_add_pass(g, "produce", KLY_QUEUE_GRAPHICS, NULL, NULL, 0);
    kly_rg_color(g, b, 0, mid, KLY_LOAD_CLEAR, k_black);
    KlyRgPass c = kly_rg_add_pass(g, "consume", KLY_QUEUE_GRAPHICS, NULL, NULL, 0);
    kly_rg_use_texture(g, c, mid, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_color(g, c, 0, out, KLY_LOAD_CLEAR, k_black);
    KlyRgPass d = kly_rg_add_pass(g, "capture", KLY_QUEUE_GRAPHICS, NULL, NULL, 0);
    kly_rg_use_texture(g, d, unused, KLY_RHI_ACCESS_TRANSFER_READ); /* reads 'unused' but ... */
    KLY_REQUIRE(kly_rg_compile(g, NULL));
    KLY_EXPECT(kly_rg_pass_culled(g, a)); /* ... 'capture' itself is culled, so 'dead' is too */
    KLY_EXPECT(kly_rg_pass_culled(g, d));
    KLY_EXPECT(!kly_rg_pass_culled(g, b) && !kly_rg_pass_culled(g, c));
    KLY_EXPECT_EQ_INT(kly_rg_compiled_count(g), 2);
    KLY_EXPECT_STR(kly_rg_compiled(g, 0)->name, "produce");
    /* A side effect keeps the capture and, through it, the pass it reads. */
    kly_rg_side_effect(g, d);
    KLY_REQUIRE(kly_rg_compile(g, NULL));
    KLY_EXPECT(!kly_rg_pass_culled(g, a) && !kly_rg_pass_culled(g, d));
    KLY_EXPECT_EQ_INT(kly_rg_compiled_count(g), 4);
    kly_rg_destroy(g);
}

KLY_TEST(rg_load_op_decides_dependencies) {
    for (int load = 0; load < 2; load++) {
        KlyRenderGraph *g = kly_rg_create(NULL);
        KlyRgTexture out = kly_rg_import_texture(g, "out", (KlyTexture){ 1 }, &k_rt, KLY_RHI_ACCESS_NONE, KLY_RHI_ACCESS_NONE);
        KlyRgTexture depth = kly_rg_texture(g, "depth", &k_depth);
        KlyRgPass pre = kly_rg_add_pass(g, "prepass", KLY_QUEUE_GRAPHICS, NULL, NULL, 0);
        kly_rg_depth(g, pre, depth, KLY_LOAD_CLEAR, 1.0f, true);
        KlyRgPass lit = kly_rg_add_pass(g, "lit", KLY_QUEUE_GRAPHICS, NULL, NULL, 0);
        kly_rg_color(g, lit, 0, out, KLY_LOAD_CLEAR, k_black);
        /* load: depth tested read-only (needs the prepass); clear: depth rewritten from scratch */
        if (load) kly_rg_depth(g, lit, depth, KLY_LOAD_LOAD, 0, false);
        else kly_rg_depth(g, lit, depth, KLY_LOAD_CLEAR, 1.0f, true);
        KLY_REQUIRE(kly_rg_compile(g, NULL));
        KLY_EXPECT_EQ_INT(kly_rg_pass_culled(g, pre), !load);
        if (load) {
            const KlyRgBarrier *b = find_barrier(g, 1, depth.id, true);
            KLY_REQUIRE(b != NULL);
            KLY_EXPECT_EQ_U64(b->before, KLY_RHI_ACCESS_DEPTH_WRITE);
            KLY_EXPECT_EQ_U64(b->after, KLY_RHI_ACCESS_DEPTH_READ);
            KLY_EXPECT_EQ_INT(b->old_layout, KLY_LAYOUT_DEPTH_TARGET);
            KLY_EXPECT_EQ_INT(b->new_layout, KLY_LAYOUT_DEPTH_READ_ONLY);
        }
        kly_rg_destroy(g);
    }
}

/* ---- Barriers ------------------------------------------------------------- */

KLY_TEST(rg_barriers_raw_war_and_layouts) {
    KlyRenderGraph *g = kly_rg_create(NULL);
    KlyRgTexture out = kly_rg_import_texture(g, "out", (KlyTexture){ 1 }, &k_rt, KLY_RHI_ACCESS_NONE, KLY_RHI_ACCESS_PRESENT);
    KlyRgTexture color = kly_rg_texture(g, "color", &k_rt);
    KlyRgBuffer args = kly_rg_buffer(g, "args", &(KlyRgBufferDesc){ 256 });
    KlyRgPass p0 = kly_rg_add_pass(g, "cull", KLY_QUEUE_GRAPHICS, NULL, NULL, 0);
    kly_rg_use_buffer(g, p0, args, KLY_RHI_ACCESS_COMPUTE_WRITE);
    KlyRgPass p1 = kly_rg_add_pass(g, "draw", KLY_QUEUE_GRAPHICS, NULL, NULL, 0);
    kly_rg_use_buffer(g, p1, args, KLY_RHI_ACCESS_INDIRECT);
    kly_rg_color(g, p1, 0, color, KLY_LOAD_CLEAR, k_black);
    KlyRgPass p2 = kly_rg_add_pass(g, "post", KLY_QUEUE_GRAPHICS, NULL, NULL, 0);
    kly_rg_use_texture(g, p2, color, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_color(g, p2, 0, out, KLY_LOAD_CLEAR, k_black);
    KlyRgPass p3 = kly_rg_add_pass(g, "post2", KLY_QUEUE_GRAPHICS, NULL, NULL, 0);
    kly_rg_use_texture(g, p3, color, KLY_RHI_ACCESS_SHADER_READ); /* same read again: no barrier */
    kly_rg_color(g, p3, 0, out, KLY_LOAD_LOAD, NULL);
    KlyRgPass p4 = kly_rg_add_pass(g, "reuse", KLY_QUEUE_GRAPHICS, NULL, NULL, 0);
    kly_rg_use_buffer(g, p4, args, KLY_RHI_ACCESS_COMPUTE_WRITE); /* WAR after the indirect read */
    kly_rg_use_texture(g, p4, out, KLY_RHI_ACCESS_TRANSFER_WRITE);
    KLY_REQUIRE(kly_rg_compile(g, NULL));
    KLY_EXPECT_EQ_INT(kly_rg_compiled_count(g), 5);

    /* First write of a transient buffer waits for earlier frames' writes to
     * the same (reused) memory. */
    const KlyRgBarrier *b = find_barrier(g, 0, args.id, false);
    KLY_REQUIRE(b);
    KLY_EXPECT(b->discard);
    KLY_EXPECT((b->before & KLY_RHI_ACCESS_COMPUTE_WRITE) != 0);
    KLY_EXPECT_EQ_U64(b->after, KLY_RHI_ACCESS_COMPUTE_WRITE);
    b = find_barrier(g, 1, args.id, false);
    KLY_REQUIRE(b);
    KLY_EXPECT_EQ_U64(b->before, KLY_RHI_ACCESS_COMPUTE_WRITE);
    KLY_EXPECT_EQ_U64(b->after, KLY_RHI_ACCESS_INDIRECT);
    b = find_barrier(g, 1, color.id, true); /* first use: discard into an attachment */
    KLY_REQUIRE(b);
    KLY_EXPECT(b->discard);
    KLY_EXPECT_EQ_INT(b->old_layout, KLY_LAYOUT_UNDEFINED);
    KLY_EXPECT_EQ_INT(b->new_layout, KLY_LAYOUT_COLOR_TARGET);
    b = find_barrier(g, 2, color.id, true);
    KLY_REQUIRE(b);
    KLY_EXPECT_EQ_U64(b->before, KLY_RHI_ACCESS_COLOR_TARGET);
    KLY_EXPECT_EQ_U64(b->after, KLY_RHI_ACCESS_SHADER_READ);
    KLY_EXPECT_EQ_INT(b->new_layout, KLY_LAYOUT_SHADER_READ_ONLY);
    KLY_EXPECT(find_barrier(g, 3, color.id, true) == NULL);
    b = find_barrier(g, 3, out.id, true); /* WAW on the same attachment */
    KLY_REQUIRE(b);
    KLY_EXPECT_EQ_U64(b->before, KLY_RHI_ACCESS_COLOR_TARGET);
    b = find_barrier(g, 4, args.id, false);
    KLY_REQUIRE(b);
    KLY_EXPECT_EQ_U64(b->before, KLY_RHI_ACCESS_INDIRECT);
    KLY_EXPECT_EQ_U64(b->after, KLY_RHI_ACCESS_COMPUTE_WRITE);
    b = find_barrier(g, 4, out.id, true);
    KLY_REQUIRE(b);
    KLY_EXPECT_EQ_INT(b->old_layout, KLY_LAYOUT_COLOR_TARGET);
    KLY_EXPECT_EQ_INT(b->new_layout, KLY_LAYOUT_TRANSFER_DST);

    uint32_t nf = 0;
    const KlyRgBarrier *fb = kly_rg_final_barriers(g, &nf);
    KLY_REQUIRE(nf == 1);
    KLY_EXPECT_EQ_U64(fb[0].resource, out.id);
    KLY_EXPECT_EQ_U64(fb[0].before, KLY_RHI_ACCESS_TRANSFER_WRITE);
    KLY_EXPECT_EQ_INT(fb[0].new_layout, KLY_LAYOUT_PRESENT);
    kly_rg_destroy(g);
}

KLY_TEST(rg_imported_initial_state_is_respected) {
    KlyRenderGraph *g = kly_rg_create(NULL);
    KlyRgTexture hist = kly_rg_import_texture(g, "history", (KlyTexture){ 1 }, &k_rt, KLY_RHI_ACCESS_SHADER_READ,
                                              KLY_RHI_ACCESS_SHADER_READ);
    KlyRgTexture out = kly_rg_import_texture(g, "out", (KlyTexture){ 2 }, &k_rt, KLY_RHI_ACCESS_NONE, KLY_RHI_ACCESS_NONE);
    KlyRgPass p = kly_rg_add_pass(g, "taa", KLY_QUEUE_GRAPHICS, NULL, NULL, 0);
    kly_rg_use_texture(g, p, hist, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_color(g, p, 0, out, KLY_LOAD_CLEAR, k_black);
    KlyRgPass w = kly_rg_add_pass(g, "update history", KLY_QUEUE_GRAPHICS, NULL, NULL, 0);
    kly_rg_use_texture(g, w, out, KLY_RHI_ACCESS_TRANSFER_READ);
    kly_rg_use_texture(g, w, hist, KLY_RHI_ACCESS_TRANSFER_WRITE);
    KLY_REQUIRE(kly_rg_compile(g, NULL));
    /* History keeps its contents (not discarded) and transitions back at the end. */
    const KlyRgBarrier *b = find_barrier(g, 0, hist.id, true);
    KLY_REQUIRE(b);
    KLY_EXPECT(!b->discard);
    KLY_EXPECT_EQ_INT(b->old_layout, KLY_LAYOUT_SHADER_READ_ONLY);
    b = find_barrier(g, 1, hist.id, true);
    KLY_REQUIRE(b);
    KLY_EXPECT_EQ_U64(b->before, KLY_RHI_ACCESS_SHADER_READ); /* WAR */
    KLY_EXPECT_EQ_INT(b->new_layout, KLY_LAYOUT_TRANSFER_DST);
    uint32_t nf = 0;
    const KlyRgBarrier *fb = kly_rg_final_barriers(g, &nf);
    KLY_REQUIRE(nf == 1);
    KLY_EXPECT_EQ_U64(fb[0].resource, hist.id);
    KLY_EXPECT_EQ_INT(fb[0].old_layout, KLY_LAYOUT_TRANSFER_DST);
    KLY_EXPECT_EQ_INT(fb[0].new_layout, KLY_LAYOUT_SHADER_READ_ONLY);
    kly_rg_destroy(g);
}

/* ---- Aliasing --------------------------------------------------------------- */

static KlyRgMemoryReq fixed_req(void *user, const KlyRgTextureDesc *t, const KlyRgBufferDesc *b, uint32_t usage) {
    uint32_t *bits = user;
    uint32_t tb = bits ? (t && t->format == KLY_FORMAT_D32_FLOAT ? bits[1] : bits[0]) : ~0u;
    return (KlyRgMemoryReq){ t ? 1000u * t->width : b->size, 4096, tb };
}

/* t0 lives in passes 0-1, t1 in 1-2, t2 in 2-3, t3 in 3-4: t0 and t2 (and
 * t1 and t3) never overlap in time, so they can share memory. */
static KlyRenderGraph *chain_graph(KlyRgTexture t[4]) {
    KlyRenderGraph *g = kly_rg_create(NULL);
    KlyRgTexture out = kly_rg_import_texture(g, "out", (KlyTexture){ 1 }, &k_rt, KLY_RHI_ACCESS_NONE, KLY_RHI_ACCESS_NONE);
    for (int i = 0; i < 4; i++) {
        char name[16];
        snprintf(name, sizeof name, "t%d", i);
        t[i] = kly_rg_texture(g, name, &k_rt);
    }
    for (int i = 0; i < 5; i++) {
        char name[16];
        snprintf(name, sizeof name, "p%d", i);
        KlyRgPass p = kly_rg_add_pass(g, name, KLY_QUEUE_GRAPHICS, NULL, NULL, 0);
        if (i > 0) kly_rg_use_texture(g, p, t[i - 1], KLY_RHI_ACCESS_SHADER_READ);
        kly_rg_color(g, p, 0, i < 4 ? t[i] : out, KLY_LOAD_CLEAR, k_black);
    }
    return g;
}

KLY_TEST(rg_aliases_transients_by_lifetime) {
    KlyRgTexture t[4];
    KlyRenderGraph *g = chain_graph(t);
    KLY_REQUIRE(kly_rg_compile(g, &(KlyRgCompileDesc){ .memory = fixed_req }));
    KlyRgPlacement pl[4];
    for (int i = 0; i < 4; i++) pl[i] = kly_rg_texture_placement(g, t[i]);
    KLY_EXPECT_EQ_INT(pl[0].first_pass, 0);
    KLY_EXPECT_EQ_INT(pl[0].last_pass, 1);
    KLY_EXPECT_EQ_INT(pl[3].last_pass, 4);
    KLY_EXPECT_EQ_INT(kly_rg_heap_count(g), 1);
    KLY_EXPECT_EQ_U64(kly_rg_unaliased_size(g), 4 * 64000);
    KLY_EXPECT_EQ_U64(kly_rg_heap_size(g, 0), 65536 + 64000); /* second range starts 4 KiB aligned */
    KLY_EXPECT_EQ_U64(pl[0].offset, pl[2].offset);
    KLY_EXPECT_EQ_U64(pl[1].offset, pl[3].offset);
    KLY_EXPECT(pl[0].offset != pl[1].offset);
    KLY_EXPECT_EQ_U64(pl[0].usage, KLY_TEXTURE_COLOR_TARGET | KLY_TEXTURE_SAMPLED);
    /* t2's first use waits for t0's last use (its sampled read in p1). */
    const KlyRgBarrier *b = find_barrier(g, 2, t[2].id, true);
    KLY_REQUIRE(b);
    KLY_EXPECT(b->discard);
    KLY_EXPECT(b->before & KLY_RHI_ACCESS_SHADER_READ);
    /* Without aliasing every transient gets its own range. */
    KLY_REQUIRE(kly_rg_compile(g, &(KlyRgCompileDesc){ .memory = fixed_req, .disable_aliasing = true }));
    KLY_EXPECT_EQ_U64(kly_rg_heap_size(g, 0), 3 * 65536 + 64000);
    kly_rg_destroy(g);
}

KLY_TEST(rg_heaps_split_by_memory_type) {
    KlyRenderGraph *g = kly_rg_create(NULL);
    KlyRgTexture out = kly_rg_import_texture(g, "out", (KlyTexture){ 1 }, &k_rt, KLY_RHI_ACCESS_NONE, KLY_RHI_ACCESS_NONE);
    KlyRgTexture d = kly_rg_texture(g, "depth", &k_depth);
    KlyRgBuffer buf = kly_rg_buffer(g, "buf", &(KlyRgBufferDesc){ 5000 });
    KlyRgPass p = kly_rg_add_pass(g, "p", KLY_QUEUE_GRAPHICS, NULL, NULL, 0);
    kly_rg_color(g, p, 0, out, KLY_LOAD_CLEAR, k_black);
    kly_rg_depth(g, p, d, KLY_LOAD_CLEAR, 1, true);
    kly_rg_use_buffer(g, p, buf, KLY_RHI_ACCESS_SHADER_READ);
    uint32_t bits[2] = { 0x1, 0x2 };
    KLY_REQUIRE(kly_rg_compile(g, &(KlyRgCompileDesc){ .memory = fixed_req, .memory_user = bits }));
    /* buffers never share with textures; the depth texture's memory types don't match colour's */
    KLY_EXPECT_EQ_INT(kly_rg_heap_count(g), 2);
    KLY_EXPECT(kly_rg_texture_placement(g, d).heap != kly_rg_buffer_placement(g, buf).heap);
    KLY_EXPECT_EQ_U64(kly_rg_buffer_placement(g, buf).usage & KLY_BUFFER_STORAGE, KLY_BUFFER_STORAGE);
    KLY_EXPECT_EQ_U64(kly_rg_texture_placement(g, out).heap, UINT32_MAX); /* imports are not placed */
    kly_rg_destroy(g);
}

/* ---- Async compute ------------------------------------------------------------ */

static KlyRenderGraph *async_graph(KlyRgBuffer *args, KlyRgPass *cull, KlyRgPass *draw) {
    KlyRenderGraph *g = kly_rg_create(NULL);
    KlyRgTexture out = kly_rg_import_texture(g, "out", (KlyTexture){ 1 }, &k_rt, KLY_RHI_ACCESS_NONE, KLY_RHI_ACCESS_NONE);
    *args = kly_rg_buffer(g, "args", &(KlyRgBufferDesc){ 1024 });
    KlyRgPass shadow = kly_rg_add_pass(g, "shadow", KLY_QUEUE_GRAPHICS, NULL, NULL, 0);
    kly_rg_color(g, shadow, 0, out, KLY_LOAD_CLEAR, k_black);
    *cull = kly_rg_add_pass(g, "cull", KLY_QUEUE_COMPUTE, NULL, NULL, 0);
    kly_rg_use_buffer(g, *cull, *args, KLY_RHI_ACCESS_COMPUTE_WRITE);
    *draw = kly_rg_add_pass(g, "draw", KLY_QUEUE_GRAPHICS, NULL, NULL, 0);
    kly_rg_use_buffer(g, *draw, *args, KLY_RHI_ACCESS_INDIRECT);
    kly_rg_color(g, *draw, 0, out, KLY_LOAD_LOAD, NULL);
    return g;
}

KLY_TEST(rg_async_compute_waits) {
    KlyRgBuffer args;
    KlyRgPass cull, draw;
    KlyRenderGraph *g = async_graph(&args, &cull, &draw);
    KLY_REQUIRE(kly_rg_compile(g, &(KlyRgCompileDesc){ .async_compute = true }));
    uint32_t ci = compiled_index(g, cull), di = compiled_index(g, draw);
    KLY_EXPECT_EQ_INT(kly_rg_compiled(g, ci)->queue, KLY_QUEUE_COMPUTE);
    const KlyRgCompiledPass *dp = kly_rg_compiled(g, di);
    KLY_REQUIRE(dp->wait_count == 1);
    KLY_EXPECT_EQ_INT(dp->waits[0], ci);
    KLY_EXPECT(kly_rg_compiled(g, ci)->signals);
    /* The semaphore covers the write; no same-queue barrier on the buffer. */
    KLY_EXPECT(find_barrier(g, di, args.id, false) == NULL);
    /* Without async compute everything runs on graphics with a barrier instead. */
    KLY_REQUIRE(kly_rg_compile(g, NULL));
    KLY_EXPECT_EQ_INT(kly_rg_compiled(g, ci)->queue, KLY_QUEUE_GRAPHICS);
    KLY_EXPECT_EQ_INT(kly_rg_compiled(g, di)->wait_count, 0);
    const KlyRgBarrier *b = find_barrier(g, di, args.id, false);
    KLY_REQUIRE(b);
    KLY_EXPECT_EQ_U64(b->before, KLY_RHI_ACCESS_COMPUTE_WRITE);
    kly_rg_destroy(g);
}

KLY_TEST(rg_rejects_graphics_access_on_compute_queue) {
    KlyRenderGraph *g = kly_rg_create(NULL);
    KlyRgTexture out = kly_rg_import_texture(g, "out", (KlyTexture){ 1 }, &k_rt, KLY_RHI_ACCESS_NONE, KLY_RHI_ACCESS_NONE);
    KlyRgPass p = kly_rg_add_pass(g, "bad", KLY_QUEUE_COMPUTE, NULL, NULL, 0);
    kly_rg_color(g, p, 0, out, KLY_LOAD_CLEAR, k_black);
    kly_log_set_stderr(false);
    KLY_EXPECT(!kly_rg_compile(g, &(KlyRgCompileDesc){ .async_compute = true }));
    kly_log_set_stderr(true);
    kly_rg_destroy(g);
}

/* ---- Subgraphs per view -------------------------------------------------------- */

typedef struct ViewOut { KlyRgTexture color; } ViewOut;

static ViewOut build_view(KlyRenderGraph *g, const char *name) {
    kly_rg_push_scope(g, name);
    KlyRgTexture depth = kly_rg_texture(g, "depth", &k_depth);
    KlyRgTexture color = kly_rg_texture(g, "color", &k_rt);
    KlyRgPass pre = kly_rg_add_pass(g, "depth", KLY_QUEUE_GRAPHICS, NULL, NULL, 0);
    kly_rg_depth(g, pre, depth, KLY_LOAD_CLEAR, 1, true);
    KlyRgPass lit = kly_rg_add_pass(g, "lit", KLY_QUEUE_GRAPHICS, NULL, NULL, 0);
    kly_rg_depth(g, lit, depth, KLY_LOAD_LOAD, 0, false);
    kly_rg_color(g, lit, 0, color, KLY_LOAD_CLEAR, k_black);
    kly_rg_pop_scope(g);
    return (ViewOut){ color };
}

KLY_TEST(rg_subgraphs_per_view) {
    KlyRenderGraph *g = kly_rg_create(NULL);
    KlyRgTexture out = kly_rg_import_texture(g, "backbuffer", (KlyTexture){ 1 }, &k_rt, KLY_RHI_ACCESS_NONE, KLY_RHI_ACCESS_PRESENT);
    ViewOut main_view = build_view(g, "main");
    ViewOut portal0 = build_view(g, "portal0");
    ViewOut portal1 = build_view(g, "portal1"); /* not visible this frame */
    (void)portal1;
    KlyRgPass comp = kly_rg_add_pass(g, "composite", KLY_QUEUE_GRAPHICS, NULL, NULL, 0);
    kly_rg_use_texture(g, comp, main_view.color, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_use_texture(g, comp, portal0.color, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_color(g, comp, 0, out, KLY_LOAD_CLEAR, k_black);
    KLY_REQUIRE(kly_rg_compile(g, NULL));
    KLY_EXPECT_STR(kly_rg_texture_name(g, portal0.color), "portal0/color");
    KLY_EXPECT(!kly_rg_pass_culled(g, kly_rg_find_pass(g, "portal0/depth")));
    KLY_EXPECT(!kly_rg_pass_culled(g, kly_rg_find_pass(g, "main/lit")));
    KLY_EXPECT(kly_rg_pass_culled(g, kly_rg_find_pass(g, "portal1/depth")));
    KLY_EXPECT(kly_rg_pass_culled(g, kly_rg_find_pass(g, "portal1/lit")));
    KLY_EXPECT_EQ_INT(kly_rg_compiled_count(g), 5);
    /* Main depth lives in
     * passes 0-1 and portal0 depth in 2-3, so they share memory. */
    KLY_EXPECT_EQ_U64(kly_rg_texture_placement(g, (KlyRgTexture){ main_view.color.id - 1 }).offset,
                      kly_rg_texture_placement(g, (KlyRgTexture){ portal0.color.id - 1 }).offset);
    kly_rg_destroy(g);
}

/* ---- Property: random graphs against an independent hazard model ---------- */

/* Random graphs (both queues, imports, aliasing, attachments with load/clear)
 * compiled with async compute; the compiled barriers and waits are replayed
 * against a model of what Vulkan needs: every texture is in the layout its
 * access wants, every barrier's old layout is the current one, same-queue
 * RAW / WAR / WAW hazards have a barrier waiting on the earlier access, and
 * cross-queue hazards are ordered by semaphore waits (transitively). Aliased
 * memory counts as a write by the new resource. */
#define PR_RES 7
#define PR_PASS 12
enum { PR_COLOR, PR_DEPTH, PR_BUF };

typedef struct PrUse {
    uint32_t res, access;
} PrUse;

typedef struct PrRes {
    int kind;
    bool imported;
    uint32_t initial, final;
    uint32_t id;
    /* model state */
    bool touched;
    KlyLayout layout;
    uint32_t last_w;          /* access of the last write (or layout transition) */
    uint32_t w_queue, w_pass; /* UINT32_MAX = before the graph */
    uint32_t visible;         /* same-queue accesses that see last_w */
    uint32_t reads[KLY_QUEUE_COUNT], r_pass[KLY_QUEUE_COUNT];
} PrRes;

static uint32_t pr_rand(uint64_t *s) {
    *s = *s * 6364136223846793005ull + 1442695040888963407ull;
    return (uint32_t)(*s >> 33);
}

static uint32_t pr_mask(uint32_t q) { return q == KLY_QUEUE_GRAPHICS ? ~0u : (uint32_t)KLY_RHI_ACCESS_COMPUTE_QUEUE_MASK; }

static const KlyRgBarrier *pr_barrier(const KlyRgCompiledPass *cp, uint32_t res, bool tex) {
    for (uint32_t i = 0; i < cp->barrier_count; i++)
        if (cp->barriers[i].resource == res && cp->barriers[i].is_texture == tex) return &cp->barriers[i];
    return NULL;
}

/* Requires a barrier on r before this pass whose source scope covers `need`. */
static bool pr_need_barrier(const KlyRgCompiledPass *cp, const PrRes *r, uint32_t need, uint32_t q, const char *what,
                            uint64_t seed, uint32_t ci) {
    need &= pr_mask(q);
    if (!need) return true;
    const KlyRgBarrier *b = pr_barrier(cp, r->id, r->kind != PR_BUF);
    if (b && (b->before & need) == need) return true;
    kly_test_fail(__FILE__, __LINE__, "seed %llu pass %u (%s): %s hazard on resource %u not covered (need %x, have %x)",
                  (unsigned long long)seed, ci, cp->name, what, r->id, need, b ? b->before : 0);
    return false;
}

static bool pr_need_wait(int32_t (*clock)[KLY_QUEUE_COUNT], uint32_t ci, uint32_t q, uint32_t pass, const char *what,
                         uint64_t seed, const PrRes *r) {
    if (pass == UINT32_MAX) return true;
    if (clock[ci][q] >= (int32_t)pass) return true;
    kly_test_fail(__FILE__, __LINE__, "seed %llu pass %u: cross-queue %s on resource %u not ordered after pass %u",
                  (unsigned long long)seed, ci, what, r->id, pass);
    return false;
}

#define PR_REQUIRE(c)                                                     \
    do {                                                                  \
        if (!(c)) {                                                       \
            kly_test_fail(__FILE__, __LINE__, "seed %llu: %s", (unsigned long long)seed, #c); \
            return false;                                                 \
        }                                                                 \
    } while (0)

static bool pr_run(uint64_t seed) {
    uint64_t rng = seed;
    KlyRenderGraph *g = kly_rg_create(NULL);
    PrRes res[PR_RES];
    memset(res, 0, sizeof res);
    static const uint32_t inits[] = { KLY_RHI_ACCESS_NONE, KLY_RHI_ACCESS_SHADER_READ, KLY_RHI_ACCESS_COLOR_TARGET,
                                      KLY_RHI_ACCESS_TRANSFER_WRITE, KLY_RHI_ACCESS_COMPUTE_WRITE };
    for (uint32_t i = 0; i < PR_RES; i++) {
        PrRes *r = &res[i];
        r->kind = (int)(pr_rand(&rng) % 3);
        r->imported = pr_rand(&rng) % 3 == 0;
        char name[16];
        snprintf(name, sizeof name, "r%u", i);
        if (r->kind == PR_BUF) {
            r->initial = r->imported ? inits[pr_rand(&rng) % 5] & ~(uint32_t)KLY_RHI_ACCESS_COLOR_TARGET : 0;
            r->final = r->imported ? inits[pr_rand(&rng) % 5] & ~(uint32_t)KLY_RHI_ACCESS_COLOR_TARGET : 0;
            r->id = r->imported ? kly_rg_import_buffer(g, name, (KlyBuffer){ i + 1 }, 4096, r->initial, r->final).id
                                : kly_rg_buffer(g, name, &(KlyRgBufferDesc){ 1024u << (pr_rand(&rng) % 3) }).id;
        } else {
            const KlyRgTextureDesc *d = r->kind == PR_DEPTH ? &k_depth : &k_rt;
            if (r->imported) {
                r->initial = r->kind == PR_DEPTH ? (pr_rand(&rng) % 2 ? KLY_RHI_ACCESS_DEPTH_WRITE : KLY_RHI_ACCESS_NONE)
                                                 : inits[pr_rand(&rng) % 5];
                r->final = r->kind == PR_DEPTH ? KLY_RHI_ACCESS_SHADER_READ : inits[pr_rand(&rng) % 5];
                r->id = kly_rg_import_texture(g, name, (KlyTexture){ i + 1 }, d, r->initial, r->final).id;
            } else {
                r->id = kly_rg_texture(g, name, d).id;
            }
        }
    }
    PrUse uses[PR_PASS][3];
    uint32_t nuse[PR_PASS] = { 0 };
    KlyRgPass passes[PR_PASS];
    for (uint32_t p = 0; p < PR_PASS; p++) {
        KlyQueue q = pr_rand(&rng) % 3 == 0 ? KLY_QUEUE_COMPUTE : KLY_QUEUE_GRAPHICS;
        char name[16];
        snprintf(name, sizeof name, "p%u", p);
        passes[p] = kly_rg_add_pass(g, name, q, NULL, NULL, 0);
        if (pr_rand(&rng) % 2) kly_rg_side_effect(g, passes[p]);
        bool has_color = false, has_depth = false;
        uint32_t want = 1 + pr_rand(&rng) % 3;
        for (uint32_t k = 0; k < want; k++) {
            uint32_t ri = pr_rand(&rng) % PR_RES;
            bool dup = false;
            for (uint32_t j = 0; j < nuse[p]; j++) dup |= uses[p][j].res == ri;
            if (dup) continue;
            PrRes *r = &res[ri];
            uint32_t a = 0, pick = pr_rand(&rng);
            if (q == KLY_QUEUE_COMPUTE) {
                static const uint32_t cb[] = { KLY_RHI_ACCESS_COMPUTE_READ, KLY_RHI_ACCESS_COMPUTE_WRITE,
                                               KLY_RHI_ACCESS_TRANSFER_WRITE, KLY_RHI_ACCESS_INDIRECT };
                static const uint32_t ct[] = { KLY_RHI_ACCESS_COMPUTE_READ, KLY_RHI_ACCESS_COMPUTE_WRITE,
                                               KLY_RHI_ACCESS_TRANSFER_READ, KLY_RHI_ACCESS_TRANSFER_WRITE };
                a = r->kind == PR_BUF ? cb[pick % 4] : r->kind == PR_DEPTH ? KLY_RHI_ACCESS_COMPUTE_READ : ct[pick % 4];
                if (r->kind == PR_BUF) kly_rg_use_buffer(g, passes[p], (KlyRgBuffer){ r->id }, a);
                else kly_rg_use_texture(g, passes[p], (KlyRgTexture){ r->id }, a);
            } else if (r->kind == PR_BUF) {
                static const uint32_t gb[] = { KLY_RHI_ACCESS_INDIRECT, KLY_RHI_ACCESS_VERTEX, KLY_RHI_ACCESS_SHADER_READ,
                                               KLY_RHI_ACCESS_SHADER_WRITE, KLY_RHI_ACCESS_COMPUTE_WRITE,
                                               KLY_RHI_ACCESS_TRANSFER_WRITE };
                a = gb[pick % 6];
                kly_rg_use_buffer(g, passes[p], (KlyRgBuffer){ r->id }, a);
            } else if (r->kind == PR_DEPTH) {
                uint32_t m = pick % 4;
                if (m < 2 && !has_depth) {
                    has_depth = true;
                    bool write = m == 0;
                    KlyLoadOp load = write && pr_rand(&rng) % 2 ? KLY_LOAD_CLEAR : KLY_LOAD_LOAD;
                    kly_rg_depth(g, passes[p], (KlyRgTexture){ r->id }, load, 1.0f, write);
                    a = write ? KLY_RHI_ACCESS_DEPTH_WRITE : KLY_RHI_ACCESS_DEPTH_READ;
                } else {
                    a = m == 3 ? KLY_RHI_ACCESS_COMPUTE_READ : KLY_RHI_ACCESS_SHADER_READ;
                    kly_rg_use_texture(g, passes[p], (KlyRgTexture){ r->id }, a);
                }
            } else {
                uint32_t m = pick % 6;
                if (m < 2 && !has_color) {
                    has_color = true;
                    kly_rg_color(g, passes[p], 0, (KlyRgTexture){ r->id }, m ? KLY_LOAD_LOAD : KLY_LOAD_CLEAR, k_black);
                    a = KLY_RHI_ACCESS_COLOR_TARGET;
                } else {
                    static const uint32_t gt[] = { KLY_RHI_ACCESS_SHADER_READ, KLY_RHI_ACCESS_COMPUTE_WRITE,
                                                   KLY_RHI_ACCESS_TRANSFER_READ, KLY_RHI_ACCESS_TRANSFER_WRITE };
                    a = gt[m % 4];
                    kly_rg_use_texture(g, passes[p], (KlyRgTexture){ r->id }, a);
                }
            }
            uses[p][nuse[p]++] = (PrUse){ ri, a };
        }
    }
    PR_REQUIRE(kly_rg_compile(g, &(KlyRgCompileDesc){ .async_compute = true }));

    uint32_t nc = kly_rg_compiled_count(g);
    int32_t (*clock)[KLY_QUEUE_COUNT] = kly_alloc(sizeof(int32_t) * KLY_QUEUE_COUNT * (nc ? nc : 1));
    for (uint32_t i = 0; i < PR_RES; i++) {
        PrRes *r = &res[i];
        r->layout = r->imported && r->kind != PR_BUF ? kly_access_layout(r->initial) : KLY_LAYOUT_UNDEFINED;
        r->last_w = r->imported ? r->initial : 0;
        r->w_queue = KLY_QUEUE_GRAPHICS;
        r->w_pass = UINT32_MAX;
        for (uint32_t q = 0; q < KLY_QUEUE_COUNT; q++) r->r_pass[q] = UINT32_MAX;
    }
    bool ok = true;
    for (uint32_t ci = 0; ci < nc && ok; ci++) {
        const KlyRgCompiledPass *cp = kly_rg_compiled(g, ci);
        uint32_t q = cp->queue, p = cp->pass.id - 1;
        /* Happens-before: the previous pass on this queue, plus waited passes. */
        for (uint32_t k = 0; k < KLY_QUEUE_COUNT; k++) clock[ci][k] = -1;
        for (uint32_t pj = ci; pj-- > 0;)
            if (kly_rg_compiled(g, pj)->queue == q) {
                memcpy(clock[ci], clock[pj], sizeof clock[ci]);
                clock[ci][q] = (int32_t)pj;
                break;
            }
        for (uint32_t w = 0; w < cp->wait_count; w++) {
            uint32_t wp = cp->waits[w];
            PR_REQUIRE(wp < ci);
            uint32_t wq = kly_rg_compiled(g, wp)->queue;
            KLY_EXPECT(wq != q);
            for (uint32_t k = 0; k < KLY_QUEUE_COUNT; k++) clock[ci][k] = KLY_MAX(clock[ci][k], clock[wp][k]);
            clock[ci][wq] = KLY_MAX(clock[ci][wq], (int32_t)wp);
        }
        /* Layouts through this pass's barriers. */
        for (uint32_t bi = 0; bi < cp->barrier_count; bi++) {
            const KlyRgBarrier *b = &cp->barriers[bi];
            PrRes *r = NULL;
            for (uint32_t i = 0; i < PR_RES; i++)
                if (res[i].id == b->resource && (res[i].kind != PR_BUF) == b->is_texture) r = &res[i];
            PR_REQUIRE(r);
            KLY_EXPECT((b->before & ~pr_mask(q)) == 0);
            if (!b->is_texture) continue;
            if (!b->discard && b->old_layout != r->layout) {
                kly_test_fail(__FILE__, __LINE__, "seed %llu pass %u: barrier old layout %d, texture is in %d",
                              (unsigned long long)seed, ci, b->old_layout, r->layout);
                ok = false;
            }
            r->layout = b->new_layout;
        }
        for (uint32_t k = 0; k < nuse[p] && ok; k++) {
            PrRes *r = &res[uses[p][k].res];
            uint32_t a = uses[p][k].access;
            bool writes = kly_rhi_access_writes(a), reads = (a & KLY_RHI_ACCESS_READ_MASK) != 0;
            const KlyRgBarrier *b = pr_barrier(cp, r->id, r->kind != PR_BUF);
            if (r->kind != PR_BUF && r->layout != kly_access_layout(a)) {
                kly_test_fail(__FILE__, __LINE__, "seed %llu pass %u: texture %u in layout %d for access %x",
                              (unsigned long long)seed, ci, r->id, r->layout, a);
                ok = false;
                break;
            }
            /* Aliased memory: the first use of r overwrites what earlier tenants left. */
            if (!r->touched && !r->imported) {
                KlyRgPlacement pl = r->kind == PR_BUF ? kly_rg_buffer_placement(g, (KlyRgBuffer){ r->id })
                                                      : kly_rg_texture_placement(g, (KlyRgTexture){ r->id });
                for (uint32_t i = 0; i < PR_RES && ok; i++) {
                    PrRes *o = &res[i];
                    if (o == r || o->imported || !o->touched) continue;
                    KlyRgPlacement op = o->kind == PR_BUF ? kly_rg_buffer_placement(g, (KlyRgBuffer){ o->id })
                                                          : kly_rg_texture_placement(g, (KlyRgTexture){ o->id });
                    if (op.heap != pl.heap || op.offset >= pl.offset + pl.size || pl.offset >= op.offset + op.size) continue;
                    KLY_EXPECT(op.last_pass < pl.first_pass);
                    uint32_t same = 0;
                    if (o->w_queue == q || o->w_pass == UINT32_MAX) same |= o->last_w;
                    else ok &= pr_need_wait(clock, ci, o->w_queue, o->w_pass, "alias-after-write", seed, r);
                    for (uint32_t oq = 0; oq < KLY_QUEUE_COUNT; oq++) {
                        if (!o->reads[oq]) continue;
                        if (oq == q) same |= o->reads[oq];
                        else ok &= pr_need_wait(clock, ci, oq, o->r_pass[oq], "alias-after-read", seed, r);
                    }
                    ok &= pr_need_barrier(cp, r, same, q, "alias", seed, ci);
                }
            }
            /* Against the last write (or transition). */
            if (r->last_w) {
                bool same_q = r->w_queue == q || r->w_pass == UINT32_MAX;
                if (!same_q) {
                    ok &= pr_need_wait(clock, ci, r->w_queue, r->w_pass, "access-after-write", seed, r);
                } else {
                    if (reads && (a & ~r->visible)) ok &= pr_need_barrier(cp, r, r->last_w, q, "RAW", seed, ci);
                    bool any_reads = false;
                    for (uint32_t oq = 0; oq < KLY_QUEUE_COUNT; oq++) any_reads |= r->reads[oq] != 0;
                    if (writes && !any_reads) ok &= pr_need_barrier(cp, r, r->last_w, q, "WAW", seed, ci);
                }
            }
            if (writes) {
                for (uint32_t oq = 0; oq < KLY_QUEUE_COUNT; oq++) {
                    if (!r->reads[oq]) continue;
                    if (oq == q) ok &= pr_need_barrier(cp, r, r->reads[oq], q, "WAR", seed, ci);
                    else ok &= pr_need_wait(clock, ci, oq, r->r_pass[oq], "write-after-read", seed, r);
                }
            }
            /* Update. A layout transition is a write. */
            bool transition = b && b->is_texture && b->old_layout != b->new_layout;
            if (writes || transition) {
                r->last_w = a;
                r->w_queue = q;
                r->w_pass = ci;
                r->visible = a;
                memset(r->reads, 0, sizeof r->reads);
                for (uint32_t oq = 0; oq < KLY_QUEUE_COUNT; oq++) r->r_pass[oq] = UINT32_MAX;
                if (!writes) {
                    r->reads[q] = a;
                    r->r_pass[q] = ci;
                }
            } else {
                if (r->w_queue == q || r->w_pass == UINT32_MAX) r->visible |= a;
                r->reads[q] |= a;
                r->r_pass[q] = ci;
            }
            r->touched = true;
        }
    }
    /* Imports end in their final layout. */
    uint32_t nf = 0;
    const KlyRgBarrier *fb = kly_rg_final_barriers(g, &nf);
    for (uint32_t i = 0; i < nf && ok; i++) {
        for (uint32_t k = 0; k < PR_RES; k++) {
            PrRes *r = &res[k];
            if (r->id != fb[i].resource || r->kind == PR_BUF || !fb[i].is_texture) continue;
            if (fb[i].old_layout != r->layout) {
                kly_test_fail(__FILE__, __LINE__, "seed %llu: final barrier old layout %d, texture is in %d",
                              (unsigned long long)seed, fb[i].old_layout, r->layout);
                ok = false;
            }
            r->layout = fb[i].new_layout;
        }
    }
    for (uint32_t k = 0; k < PR_RES && ok; k++) {
        const PrRes *r = &res[k];
        if (r->imported && r->kind != PR_BUF && r->final != KLY_RHI_ACCESS_NONE && r->touched &&
            r->layout != kly_access_layout(r->final)) {
            kly_test_fail(__FILE__, __LINE__, "seed %llu: import %u ends in layout %d, wants %d", (unsigned long long)seed,
                          r->id, r->layout, kly_access_layout(r->final));
            ok = false;
        }
    }
    kly_free(clock);
    kly_rg_destroy(g);
    return ok;
}

KLY_TEST(rg_random_graphs_satisfy_hazard_model) {
    for (uint64_t seed = 1; seed <= 3000; seed++)
        if (!pr_run(seed)) break;
}

KLY_TEST(rg_compile_is_deterministic) {
    KlyRgTexture t[4];
    KlyRenderGraph *a = chain_graph(t), *b = chain_graph(t);
    KLY_REQUIRE(kly_rg_compile(a, NULL) && kly_rg_compile(b, NULL));
    KLY_REQUIRE(kly_rg_compiled_count(a) == kly_rg_compiled_count(b));
    for (uint32_t i = 0; i < kly_rg_compiled_count(a); i++) {
        const KlyRgCompiledPass *pa = kly_rg_compiled(a, i), *pb = kly_rg_compiled(b, i);
        KLY_EXPECT(pa->barrier_count == pb->barrier_count);
        KLY_EXPECT(memcmp(pa->barriers, pb->barriers, sizeof(KlyRgBarrier) * pa->barrier_count) == 0);
    }
    for (int i = 0; i < 4; i++) {
        KlyRgPlacement x = kly_rg_texture_placement(a, t[i]), y = kly_rg_texture_placement(b, t[i]);
        KLY_EXPECT(memcmp(&x, &y, sizeof x) == 0);
    }
    /* Reset and rebuild reuses the graph. */
    kly_rg_reset(a);
    KLY_EXPECT_EQ_INT(kly_rg_compiled_count(a), 0);
    kly_rg_destroy(a);
    kly_rg_destroy(b);
}

/* ---- Execution on the GPU ---------------------------------------------------------- */

static KlyRhi *gpu(void) {
    KlyRhi *rhi = kly_rhi_create(&(KlyRhiDesc){ .app_name = "test_rhi_graph", .validation = KLY_RHI_VALIDATION_ON });
    static bool noted;
    if (!noted) {
        fprintf(stderr, "    note: %s\n", rhi ? "graph GPU tests on a Vulkan device" : "no Vulkan device, graph GPU tests skipped");
        noted = true;
    }
    return rhi;
}

typedef struct DrawData {
    KlyPipeline pipeline;
    float color[4];
} DrawData;

static void exec_draw(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const DrawData *d = data;
    kly_cmd_bind_pipeline(cmd, d->pipeline);
    struct { float color[4]; uint32_t texture, sampler; } push = { { d->color[0], d->color[1], d->color[2], d->color[3] },
                                                                   KLY_BINDLESS_NONE, 0 };
    kly_cmd_push_constants(cmd, &push, sizeof push, 0);
    kly_cmd_draw(cmd, 3, 1, 0, 0);
}

typedef struct CopyData {
    KlyRgTexture src;
    KlyRgBuffer dst;
} CopyData;

static void exec_copy(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const CopyData *d = data;
    kly_cmd_copy_texture_to_buffer(cmd, kly_rg_get_texture(ctx, d->src), 0, 0, kly_rg_get_buffer(ctx, d->dst), 0);
}

typedef struct Rgba8 { uint8_t r, g, b, a; } Rgba8;

KLY_TEST(rg_execute_aliased_passes_on_gpu) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 32, H = 16 };
    KlyPipeline pipe = kly_rhi_graphics_pipeline_create(rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("rhi_test.vs_tri"), .fs = kly_shader_embedded("rhi_test.fs_tri"),
        .color_count = 1, .color_formats = { KLY_FORMAT_RGBA8_UNORM } });
    KlyBuffer out[2];
    for (int i = 0; i < 2; i++)
        out[i] = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = W * H * 4, .memory = KLY_MEMORY_READBACK });
    KlyRenderGraph *g = kly_rg_create(rhi);
    uint32_t live_after_first[4] = { 0 };
    for (int frame = 0; frame < 4; frame++) {
        kly_rhi_frame_begin(rhi);
        kly_rg_reset(g);
        KlyRgTextureDesc td = { .format = KLY_FORMAT_RGBA8_UNORM, .width = W, .height = H };
        KlyRgTexture t[2];
        KlyRgBuffer ob[2];
        for (int i = 0; i < 2; i++) {
            /* Last frame the CPU read it: the first GPU write must wait for that. */
            ob[i] = kly_rg_import_buffer(g, i ? "out1" : "out0", out[i], W * H * 4, KLY_RHI_ACCESS_HOST_READ,
                                         KLY_RHI_ACCESS_HOST_READ);
            t[i] = kly_rg_texture(g, i ? "t1" : "t0", &td);
            float c = (float)(frame + 1) / 8.0f;
            DrawData dd = { pipe, { i ? 0.0f : c, i ? c : 0.0f, 0.5f, 1.0f } };
            KlyRgPass draw = kly_rg_add_pass(g, "draw", KLY_QUEUE_GRAPHICS, exec_draw, &dd, sizeof dd);
            float clear[4] = { 0, 0, 0, 1 };
            kly_rg_color(g, draw, 0, t[i], KLY_LOAD_CLEAR, clear);
            CopyData cd = { t[i], ob[i] };
            KlyRgPass copy = kly_rg_add_pass(g, "copy", KLY_QUEUE_GRAPHICS, exec_copy, &cd, sizeof cd);
            kly_rg_use_texture(g, copy, t[i], KLY_RHI_ACCESS_TRANSFER_READ);
            kly_rg_use_buffer(g, copy, ob[i], KLY_RHI_ACCESS_TRANSFER_WRITE);
        }
        KlySyncPoint sp = kly_rg_execute(g);
        KLY_EXPECT(sp.value != 0);
        /* t0 (passes 0-1) and t1 (passes 2-3) share memory. */
        KLY_EXPECT_EQ_INT(kly_rg_heap_count(g), 1);
        KLY_EXPECT_EQ_U64(kly_rg_texture_placement(g, t[0]).offset, kly_rg_texture_placement(g, t[1]).offset);
        kly_rhi_frame_end(rhi);
        kly_rhi_sync_wait(rhi, sp);
        for (int i = 0; i < 2; i++) {
            const Rgba8 *px = kly_rhi_buffer_map(rhi, out[i]);
            Rgba8 l = px[(H / 2) * W + W / 4], r = px[(H / 2) * W + W * 3 / 4];
            uint8_t want = (uint8_t)((frame + 1) * 255 / 8.0f + 0.5f);
            KLY_EXPECT(r.r == 0 && r.g == 0 && r.b == 0);
            if (i == 0) KLY_EXPECT(abs((int)l.r - want) <= 1 && l.g == 0 && abs((int)l.b - 128) <= 1);
            else KLY_EXPECT(l.r == 0 && abs((int)l.g - want) <= 1);
        }
        uint32_t live[4];
        kly_rhi_live_counts(rhi, live);
        if (frame == 1) memcpy(live_after_first, live, sizeof live);
        /* Once each frame slot has its heap, nothing more is created. */
        if (frame > 1) KLY_EXPECT(memcmp(live, live_after_first, sizeof live) == 0);
    }
    kly_rg_destroy(g);
    kly_rhi_buffer_destroy(rhi, out[0]);
    kly_rhi_buffer_destroy(rhi, out[1]);
    kly_rhi_pipeline_destroy(rhi, pipe);
    kly_rhi_wait_idle(rhi);
    uint32_t live[4];
    kly_rhi_live_counts(rhi, live);
    KLY_EXPECT_EQ_INT(live[0] + live[1] + live[2] + live[3], 0);
    KLY_EXPECT_EQ_INT(kly_rhi_validation_errors(rhi), 0);
    kly_rhi_destroy(rhi);
}

typedef struct FillData {
    KlyPipeline pipe;
    KlyRgBuffer src, dst;
    uint32_t n;
} FillData;

static void exec_seed(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const FillData *d = data;
    kly_cmd_fill_buffer(cmd, kly_rg_get_buffer(ctx, d->src), 0, d->n * 4, 3);
    kly_cmd_fill_buffer(cmd, kly_rg_get_buffer(ctx, d->dst), 0, (d->n + 1) * 4, 0);
}

static void exec_fill(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const FillData *d = data;
    KlyRhi *rhi = kly_rg_rhi(ctx);
    kly_cmd_bind_pipeline(cmd, d->pipe);
    uint32_t push[4] = { kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->src)),
                         kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->dst)), d->n, 5 };
    kly_cmd_push_constants(cmd, push, sizeof push, 0);
    kly_cmd_dispatch(cmd, (d->n + 63) / 64, 1, 1);
}

static void exec_copy_buf(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const FillData *d = data;
    kly_cmd_copy_buffer(cmd, kly_rg_get_buffer(ctx, d->dst), 0, kly_rg_get_buffer(ctx, d->src), 0, (d->n + 1) * 4);
}

KLY_TEST(rg_execute_compute_queue_pass_on_gpu) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { N = 200 };
    KlyPipeline pipe = kly_rhi_compute_pipeline_create(rhi, &(KlyComputePipelineDesc){ .cs = kly_shader_embedded("rhi_test.cs_fill") });
    KlyBuffer result = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = (N + 1) * 4, .memory = KLY_MEMORY_READBACK });
    KlyRenderGraph *g = kly_rg_create(rhi);
    kly_rhi_frame_begin(rhi);
    KlyRgBuffer src = kly_rg_buffer(g, "src", &(KlyRgBufferDesc){ N * 4 });
    KlyRgBuffer dst = kly_rg_buffer(g, "dst", &(KlyRgBufferDesc){ (N + 1) * 4 });
    KlyRgBuffer res = kly_rg_import_buffer(g, "result", result, (N + 1) * 4, KLY_RHI_ACCESS_NONE, KLY_RHI_ACCESS_HOST_READ);
    FillData fd = { pipe, src, dst, N };
    KlyRgPass seed = kly_rg_add_pass(g, "seed", KLY_QUEUE_GRAPHICS, exec_seed, &fd, sizeof fd);
    kly_rg_use_buffer(g, seed, src, KLY_RHI_ACCESS_TRANSFER_WRITE);
    kly_rg_use_buffer(g, seed, dst, KLY_RHI_ACCESS_TRANSFER_WRITE);
    KlyRgPass fill = kly_rg_add_pass(g, "fill", KLY_QUEUE_COMPUTE, exec_fill, &fd, sizeof fd);
    kly_rg_use_buffer(g, fill, src, KLY_RHI_ACCESS_COMPUTE_READ);
    kly_rg_use_buffer(g, fill, dst, KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE);
    FillData cd = { pipe, res, dst, N };
    KlyRgPass copy = kly_rg_add_pass(g, "copy", KLY_QUEUE_GRAPHICS, exec_copy_buf, &cd, sizeof cd);
    kly_rg_use_buffer(g, copy, dst, KLY_RHI_ACCESS_TRANSFER_READ);
    kly_rg_use_buffer(g, copy, res, KLY_RHI_ACCESS_TRANSFER_WRITE);
    KlySyncPoint sp = kly_rg_execute(g);
    kly_rhi_frame_end(rhi);
    kly_rhi_sync_wait(rhi, sp);
    const uint32_t *v = kly_rhi_buffer_map(rhi, result);
    KLY_EXPECT_EQ_INT(v[0], N);
    int bad = 0;
    for (uint32_t i = 0; i < N; i++) bad += v[1 + i] != 3 * 5 + i;
    KLY_EXPECT_EQ_INT(bad, 0);
    kly_rg_destroy(g);
    kly_rhi_buffer_destroy(rhi, result);
    kly_rhi_pipeline_destroy(rhi, pipe);
    kly_rhi_wait_idle(rhi);
    KLY_EXPECT_EQ_INT(kly_rhi_validation_errors(rhi), 0);
    kly_rhi_destroy(rhi);
}
