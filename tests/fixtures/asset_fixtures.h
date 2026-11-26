/* Test fixtures for the assets and audio suites: small glTF models, images,
 * KTX2 containers and WAV files generated in code, so no binaries are
 * committed. Header-only (static functions); include from one .c file. */
#ifndef KLY_TEST_ASSET_FIXTURES_H
#define KLY_TEST_ASSET_FIXTURES_H

#include "kly/fs.h"
#include "kly/mem.h"

#include <math.h>
#include <stdio.h>

typedef KlyVec(uint8_t) FxBytes;

/* ---- glTF ---- */

typedef struct GPrim {
    const float *pos;          /* xyz per vertex */
    const float *nrm;          /* optional */
    const float *uv;           /* optional */
    uint32_t vcount;
    const uint32_t *idx;       /* optional (non-indexed if NULL) */
    uint32_t icount;
    int material;              /* -1 = none */
    const char *extras;        /* JSON object text or NULL */
    const uint16_t *joints;    /* optional JOINTS_0 (4 per vertex) */
    const float *weights;      /* optional WEIGHTS_0 (4 per vertex) */
    const float *uv1;          /* optional TEXCOORD_1 */
    const uint8_t *color;      /* optional COLOR_0 (RGBA8, normalized) */
    const uint16_t *joints1;   /* optional JOINTS_1 (4 per vertex, with joints) */
    const float *weights1;     /* optional WEIGHTS_1 (4 per vertex) */
} GPrim;

typedef struct GMesh {
    const char *name;
    const GPrim *prims;
    uint32_t prim_count;
    const char *extras;
} GMesh;

typedef struct GMat {
    const char *name;
    float base[4];
    float metallic, roughness;
    const char *base_tex;      /* image URI relative to the .gltf, or NULL */
    const char *extras;
    int double_sided;
} GMat;

typedef struct GNode {
    const char *name;
    int mesh;                  /* -1 = none */
    int children[4];
    int child_count;
    float t[3];
    const char *extras;
} GNode;

typedef struct GModel {
    const GMesh *meshes;
    uint32_t mesh_count;
    const GMat *mats;
    uint32_t mat_count;
    const GNode *nodes;
    uint32_t node_count;
} GModel;

static inline void fx_buf_append(FxBytes *buf, const void *data, size_t n) {
    while (buf->len & 3) kly_vec_push(buf, 0);
    for (size_t i = 0; i < n; ++i) kly_vec_push(buf, ((const uint8_t *)data)[i]);
}

/* Writes <dir>/<stem>.gltf and <dir>/<stem>.bin. */
static inline bool fx_write_gltf(const char *dir, const char *stem, const GModel *m) {
    FxBytes bin = { 0 };
    KlyStrBuf views = { 0 }, accs = { 0 }, meshes = { 0 }, js = { 0 };
    uint32_t nviews = 0;
#define FX_VIEW(data, size, target)                                                         \
    do {                                                                                    \
        uint32_t off_ = (bin.len + 3u) & ~3u;                                               \
        fx_buf_append(&bin, (data), (size));                                        \
        kly_sb_appendf(&views, "%s{\"buffer\":0,\"byteOffset\":%u,\"byteLength\":%u,\"target\":%u}", \
                       nviews ? "," : "", off_, (unsigned)(size), (unsigned)(target));      \
        nviews++;                                                                           \
    } while (0)
    for (uint32_t mi = 0; mi < m->mesh_count; ++mi) {
        const GMesh *mesh = &m->meshes[mi];
        kly_sb_appendf(&meshes, "%s{\"name\":\"%s\",\"primitives\":[", mi ? "," : "", mesh->name ? mesh->name : "");
        for (uint32_t pi = 0; pi < mesh->prim_count; ++pi) {
            const GPrim *p = &mesh->prims[pi];
            float mn[3] = { INFINITY, INFINITY, INFINITY }, mx[3] = { -INFINITY, -INFINITY, -INFINITY };
            for (uint32_t v = 0; v < p->vcount; ++v)
                for (int k = 0; k < 3; ++k) {
                    mn[k] = fminf(mn[k], p->pos[v * 3 + k]);
                    mx[k] = fmaxf(mx[k], p->pos[v * 3 + k]);
                }
            uint32_t acc_pos = nviews;
            FX_VIEW(p->pos, sizeof(float) * 3 * p->vcount, 34962);
            kly_sb_appendf(&accs, "%s{\"bufferView\":%u,\"componentType\":5126,\"count\":%u,\"type\":\"VEC3\","
                                  "\"min\":[%g,%g,%g],\"max\":[%g,%g,%g]}",
                           acc_pos ? "," : "", acc_pos, p->vcount, mn[0], mn[1], mn[2], mx[0], mx[1], mx[2]);
            kly_sb_appendf(&meshes, "%s{\"attributes\":{\"POSITION\":%u", pi ? "," : "", acc_pos);
            if (p->nrm) {
                uint32_t a = nviews;
                FX_VIEW(p->nrm, sizeof(float) * 3 * p->vcount, 34962);
                kly_sb_appendf(&accs, ",{\"bufferView\":%u,\"componentType\":5126,\"count\":%u,\"type\":\"VEC3\"}", a, p->vcount);
                kly_sb_appendf(&meshes, ",\"NORMAL\":%u", a);
            }
            if (p->uv) {
                uint32_t a = nviews;
                FX_VIEW(p->uv, sizeof(float) * 2 * p->vcount, 34962);
                kly_sb_appendf(&accs, ",{\"bufferView\":%u,\"componentType\":5126,\"count\":%u,\"type\":\"VEC2\"}", a, p->vcount);
                kly_sb_appendf(&meshes, ",\"TEXCOORD_0\":%u", a);
            }
            if (p->uv1) {
                uint32_t a = nviews;
                FX_VIEW(p->uv1, sizeof(float) * 2 * p->vcount, 34962);
                kly_sb_appendf(&accs, ",{\"bufferView\":%u,\"componentType\":5126,\"count\":%u,\"type\":\"VEC2\"}", a, p->vcount);
                kly_sb_appendf(&meshes, ",\"TEXCOORD_1\":%u", a);
            }
            if (p->color) {
                uint32_t a = nviews;
                FX_VIEW(p->color, 4u * p->vcount, 34962);
                kly_sb_appendf(&accs, ",{\"bufferView\":%u,\"componentType\":5121,\"normalized\":true,\"count\":%u,\"type\":\"VEC4\"}",
                               a, p->vcount);
                kly_sb_appendf(&meshes, ",\"COLOR_0\":%u", a);
            }
            if (p->joints && p->weights) {
                uint32_t j = nviews;
                FX_VIEW(p->joints, sizeof(uint16_t) * 4 * p->vcount, 34962);
                kly_sb_appendf(&accs, ",{\"bufferView\":%u,\"componentType\":5123,\"count\":%u,\"type\":\"VEC4\"}", j, p->vcount);
                uint32_t w = nviews;
                FX_VIEW(p->weights, sizeof(float) * 4 * p->vcount, 34962);
                kly_sb_appendf(&accs, ",{\"bufferView\":%u,\"componentType\":5126,\"count\":%u,\"type\":\"VEC4\"}", w, p->vcount);
                kly_sb_appendf(&meshes, ",\"JOINTS_0\":%u,\"WEIGHTS_0\":%u", j, w);
            }
            if (p->joints1 && p->weights1) {
                uint32_t j = nviews;
                FX_VIEW(p->joints1, sizeof(uint16_t) * 4 * p->vcount, 34962);
                kly_sb_appendf(&accs, ",{\"bufferView\":%u,\"componentType\":5123,\"count\":%u,\"type\":\"VEC4\"}", j, p->vcount);
                uint32_t w = nviews;
                FX_VIEW(p->weights1, sizeof(float) * 4 * p->vcount, 34962);
                kly_sb_appendf(&accs, ",{\"bufferView\":%u,\"componentType\":5126,\"count\":%u,\"type\":\"VEC4\"}", w, p->vcount);
                kly_sb_appendf(&meshes, ",\"JOINTS_1\":%u,\"WEIGHTS_1\":%u", j, w);
            }
            kly_sb_append_c(&meshes, "}");
            if (p->idx) {
                uint32_t a = nviews;
                FX_VIEW(p->idx, sizeof(uint32_t) * p->icount, 34963);
                kly_sb_appendf(&accs, ",{\"bufferView\":%u,\"componentType\":5125,\"count\":%u,\"type\":\"SCALAR\"}", a, p->icount);
                kly_sb_appendf(&meshes, ",\"indices\":%u", a);
            }
            if (p->material >= 0) kly_sb_appendf(&meshes, ",\"material\":%d", p->material);
            if (p->extras) kly_sb_appendf(&meshes, ",\"extras\":%s", p->extras);
            kly_sb_append_c(&meshes, "}");
        }
        kly_sb_append_c(&meshes, "]");
        if (mesh->extras) kly_sb_appendf(&meshes, ",\"extras\":%s", mesh->extras);
        kly_sb_append_c(&meshes, "}");
    }
#undef FX_VIEW
    kly_sb_appendf(&js, "{\"asset\":{\"version\":\"2.0\"},\"buffers\":[{\"uri\":\"%s.bin\",\"byteLength\":%u}],", strrchr(stem, '/') ? strrchr(stem, '/') + 1 : stem, bin.len);
    kly_sb_appendf(&js, "\"bufferViews\":[%s],\"accessors\":[%s],\"meshes\":[%s]", kly_sb_cstr(&views),
                   kly_sb_cstr(&accs), kly_sb_cstr(&meshes));
    /* Materials, with one image + texture per material that has base_tex. */
    if (m->mat_count) {
        KlyStrBuf imgs = { 0 }, texs = { 0 };
        uint32_t ntex = 0;
        kly_sb_append_c(&js, ",\"materials\":[");
        for (uint32_t i = 0; i < m->mat_count; ++i) {
            const GMat *g = &m->mats[i];
            kly_sb_appendf(&js, "%s{\"name\":\"%s\",\"pbrMetallicRoughness\":{\"baseColorFactor\":[%g,%g,%g,%g],"
                                "\"metallicFactor\":%g,\"roughnessFactor\":%g",
                           i ? "," : "", g->name ? g->name : "", g->base[0], g->base[1], g->base[2], g->base[3],
                           g->metallic, g->roughness);
            if (g->base_tex) {
                kly_sb_appendf(&imgs, "%s{\"uri\":\"%s\"}", ntex ? "," : "", g->base_tex);
                kly_sb_appendf(&texs, "%s{\"source\":%u}", ntex ? "," : "", ntex);
                kly_sb_appendf(&js, ",\"baseColorTexture\":{\"index\":%u}", ntex);
                ntex++;
            }
            kly_sb_append_c(&js, "}");
            if (g->double_sided) kly_sb_append_c(&js, ",\"doubleSided\":true");
            if (g->extras) kly_sb_appendf(&js, ",\"extras\":%s", g->extras);
            kly_sb_append_c(&js, "}");
        }
        kly_sb_append_c(&js, "]");
        if (ntex) kly_sb_appendf(&js, ",\"images\":[%s],\"textures\":[%s]", kly_sb_cstr(&imgs), kly_sb_cstr(&texs));
        kly_sb_free(&imgs);
        kly_sb_free(&texs);
    }
    if (m->node_count) {
        kly_sb_append_c(&js, ",\"nodes\":[");
        for (uint32_t i = 0; i < m->node_count; ++i) {
            const GNode *n = &m->nodes[i];
            kly_sb_appendf(&js, "%s{\"name\":\"%s\",\"translation\":[%g,%g,%g]", i ? "," : "", n->name ? n->name : "",
                           n->t[0], n->t[1], n->t[2]);
            if (n->mesh >= 0) kly_sb_appendf(&js, ",\"mesh\":%d", n->mesh);
            if (n->child_count) {
                kly_sb_append_c(&js, ",\"children\":[");
                for (int c = 0; c < n->child_count; ++c) kly_sb_appendf(&js, "%s%d", c ? "," : "", n->children[c]);
                kly_sb_append_c(&js, "]");
            }
            if (n->extras) kly_sb_appendf(&js, ",\"extras\":%s", n->extras);
            kly_sb_append_c(&js, "}");
        }
        kly_sb_append_c(&js, "],\"scenes\":[{\"nodes\":[0]}],\"scene\":0");
    }
    kly_sb_append_c(&js, "}");

    char path[1024];
    snprintf(path, sizeof path, "%s/%s.bin", dir, stem);
    bool ok = kly_fs_write(path, bin.data, bin.len);
    snprintf(path, sizeof path, "%s/%s.gltf", dir, stem);
    ok = ok && kly_fs_write(path, js.data, js.len);
    kly_vec_free(&bin);
    kly_sb_free(&views);
    kly_sb_free(&accs);
    kly_sb_free(&meshes);
    kly_sb_free(&js);
    return ok;
}

/* A unit cube (24 vertices, 36 indices) with normals and UVs. */
static const float fx_cube_pos[24 * 3] = {
    -1,-1, 1,  1,-1, 1,  1, 1, 1, -1, 1, 1,   /* +z */
     1,-1,-1, -1,-1,-1, -1, 1,-1,  1, 1,-1,   /* -z */
     1,-1, 1,  1,-1,-1,  1, 1,-1,  1, 1, 1,   /* +x */
    -1,-1,-1, -1,-1, 1, -1, 1, 1, -1, 1,-1,   /* -x */
    -1, 1, 1,  1, 1, 1,  1, 1,-1, -1, 1,-1,   /* +y */
    -1,-1,-1,  1,-1,-1,  1,-1, 1, -1,-1, 1,   /* -y */
};
static const float fx_cube_nrm[24 * 3] = {
    0,0,1, 0,0,1, 0,0,1, 0,0,1,   0,0,-1, 0,0,-1, 0,0,-1, 0,0,-1,
    1,0,0, 1,0,0, 1,0,0, 1,0,0,   -1,0,0, -1,0,0, -1,0,0, -1,0,0,
    0,1,0, 0,1,0, 0,1,0, 0,1,0,   0,-1,0, 0,-1,0, 0,-1,0, 0,-1,0,
};
static const float fx_cube_uv[24 * 2] = {
    0,0, 1,0, 1,1, 0,1,  0,0, 1,0, 1,1, 0,1,  0,0, 1,0, 1,1, 0,1,
    0,0, 1,0, 1,1, 0,1,  0,0, 1,0, 1,1, 0,1,  0,0, 1,0, 1,1, 0,1,
};
static const uint32_t fx_cube_idx[36] = {
    0,1,2, 0,2,3,  4,5,6, 4,6,7,  8,9,10, 8,10,11,  12,13,14, 12,14,15,  16,17,18, 16,18,19,  20,21,22, 20,22,23,
};

/* ---- images ---- */

static inline void fx_write_cb(void *ctx, void *data, int size) {
    FxBytes *v = (FxBytes *)ctx;
    for (int i = 0; i < size; ++i) kly_vec_push(v, ((uint8_t *)data)[i]);
}

/* ---- KTX2 ---- */

/* Writes a KTX2 file with the given levels (largest first). */
static inline bool fx_write_ktx2(const char *path, uint32_t vk_format, uint32_t w, uint32_t h, uint32_t levels,
                          const uint8_t *const *level_data, const uint64_t *level_size, uint32_t supercompression) {
    FxBytes f = { 0 };
    static const uint8_t id[12] = { 0xAB, 'K', 'T', 'X', ' ', '2', '0', 0xBB, '\r', '\n', 0x1A, '\n' };
    for (int i = 0; i < 12; ++i) kly_vec_push(&f, id[i]);
    uint32_t hdr[9] = { vk_format, 1, w, h, 0, 0, 1, levels, supercompression };
    fx_buf_append(&f, hdr, sizeof hdr);
    uint32_t index[4] = { 0, 0, 0, 0 };
    uint64_t sgd[2] = { 0, 0 };
    fx_buf_append(&f, index, sizeof index);
    fx_buf_append(&f, sgd, sizeof sgd);
    uint64_t data_off = 80 + 24ull * levels;
    /* KTX2 stores the smallest level first in the file. */
    uint64_t offsets[16];
    uint64_t at = data_off;
    for (uint32_t i = levels; i-- > 0;) {
        offsets[i] = at;
        at += level_size[i];
    }
    for (uint32_t i = 0; i < levels; ++i) {
        uint64_t e[3] = { offsets[i], level_size[i], level_size[i] };
        fx_buf_append(&f, e, sizeof e);
    }
    for (uint32_t i = levels; i-- > 0;) fx_buf_append(&f, level_data[i], level_size[i]);
    bool ok = kly_fs_write(path, f.data, f.len);
    kly_vec_free(&f);
    return ok;
}

/* ---- WAV ---- */

/* 16-bit PCM WAV of a sine wave. */
static inline bool fx_write_sine_wav(const char *path, uint32_t rate, uint32_t channels, uint32_t frames, float freq,
                              float amplitude) {
    FxBytes f = { 0 };
    uint32_t data_bytes = frames * channels * 2;
    uint32_t hdr[11];
    memcpy(&hdr[0], "RIFF", 4);
    hdr[1] = 36 + data_bytes;
    memcpy(&hdr[2], "WAVE", 4);
    memcpy(&hdr[3], "fmt ", 4);
    hdr[4] = 16;
    hdr[5] = 1u | (channels << 16);
    hdr[6] = rate;
    hdr[7] = rate * channels * 2;
    hdr[8] = (channels * 2) | (16u << 16);
    memcpy(&hdr[9], "data", 4);
    hdr[10] = data_bytes;
    fx_buf_append(&f, hdr, sizeof hdr);
    for (uint32_t i = 0; i < frames; ++i) {
        double s = sin(2.0 * 3.14159265358979323846 * freq * (double)i / rate) * amplitude;
        int16_t v = (int16_t)lrint(s * 32767.0);
        for (uint32_t c = 0; c < channels; ++c) {
            kly_vec_push(&f, (uint8_t)(v & 0xff));
            kly_vec_push(&f, (uint8_t)((uint16_t)v >> 8));
        }
    }
    bool ok = kly_fs_write(path, f.data, f.len);
    kly_vec_free(&f);
    return ok;
}

#endif
