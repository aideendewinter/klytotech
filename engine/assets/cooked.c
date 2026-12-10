/* Klytotech assets — cooked file writer, readers and memory mapping.
 *
 * The writer produces identical bytes for identical calls: no timestamps,
 * zeroed padding, sections in call order, STRS last. The engine only targets
 * little-endian hosts, so structs are written as-is (static asserts pin
 * their sizes). */
#include "assets_internal.h"

#include "kly/log.h"

#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

_Static_assert(sizeof(KlyCookedHeader) == 48, "cooked header layout");
_Static_assert(sizeof(KlyCookedSection) == 24, "cooked section layout");
_Static_assert(sizeof(KlyCookedVertex) == 48, "vertex layout");
_Static_assert(sizeof(KlyCookedSkin) == 24, "skin layout");
_Static_assert(sizeof(KlyCookedSubmesh) == 48, "submesh layout");
_Static_assert(sizeof(KlyCookedMesh) == 16, "mesh layout");
_Static_assert(sizeof(KlyCookedTexRef) == 16, "texref layout");
_Static_assert(sizeof(KlyCookedMaterial) == 136, "material layout");
_Static_assert(sizeof(KlyCookedNode) == 80, "node layout");
_Static_assert(sizeof(KlyCookedPortal) == 80, "portal layout");
_Static_assert(sizeof(KlyCookedImageInfo) == 32, "image info layout");
_Static_assert(sizeof(KlyCookedMip) == 24, "mip layout");
_Static_assert(sizeof(KlyCookedAudioInfo) == 32, "audio info layout");
_Static_assert(sizeof(KlyCookedNodeAnim) == 16, "node anim layout");
_Static_assert(sizeof(KlyCookedSkinInfo) == 16, "skin info layout");
_Static_assert(sizeof(KlyCookedJoint) == 72, "joint layout");
_Static_assert(sizeof(KlyCookedMorph) == 24, "morph layout");
_Static_assert(sizeof(KlyCookedMorphDelta) == 40, "morph delta layout");
_Static_assert(sizeof(KlyCookedAnim) == 16, "anim layout");
_Static_assert(sizeof(KlyCookedAnimChannel) == 32, "anim channel layout");

#define STRS KLY_FOURCC('S', 'T', 'R', 'S')

/* ---- writer ---- */

void cw_init(CookWriter *w, uint32_t kind, uint64_t guid, uint64_t key) {
    memset(w, 0, sizeof *w);
    w->kind = kind;
    w->guid = guid;
    w->key = key;
    kly_sb_append_char(&w->strings, 0); /* offset 0 = "" */
}

void cw_free(CookWriter *w) {
    kly_vec_free(&w->sections);
    kly_vec_free(&w->payload);
    kly_sb_free(&w->strings);
}

static void pad16(CookWriter *w) {
    while (w->payload.len & 15) kly_vec_push(&w->payload, 0);
}

void cw_section(CookWriter *w, uint32_t fourcc, uint32_t count, const void *data, size_t size) {
    pad16(w);
    KlyCookedSection s = { fourcc, count, w->payload.len, size };
    kly_vec_push(&w->sections, s);
    if (size) {
        uint32_t at = w->payload.len;
        kly_vec_resize(&w->payload, at + (uint32_t)size);
        memcpy(w->payload.data + at, data, size);
    }
}

uint32_t cw_str(CookWriter *w, const char *s) {
    if (!s || !s[0]) return 0;
    w->has_strings = true;
    /* Linear dedup keeps output independent of hashing; string tables are
     * small (names and extras). */
    size_t n = strlen(s);
    for (size_t i = 1; i + n < w->strings.len; ++i)
        if (w->strings.data[i - 1] == 0 && memcmp(w->strings.data + i, s, n + 1) == 0) return (uint32_t)i;
    uint32_t off = (uint32_t)w->strings.len;
    kly_sb_append(&w->strings, (KlyStr){ s, n });
    kly_sb_append_char(&w->strings, 0);
    return off;
}

void cw_finish(CookWriter *w, CookOutput *out) {
    cw_section(w, STRS, (uint32_t)w->strings.len, w->strings.data, w->strings.len);
    uint32_t nsec = w->sections.len;
    uint64_t base = KLY_ALIGN_UP(sizeof(KlyCookedHeader) + sizeof(KlyCookedSection) * nsec, 16);
    uint64_t total = base + w->payload.len;
    kly_vec_clear(&out->bytes);
    kly_vec_resize(&out->bytes, (uint32_t)total); /* zero-filled */
    uint32_t version = w->kind == KLY_COOKED_MODEL ? KLY_COOKED_MODEL_VERSION : KLY_COOKED_FORMAT_VERSION;
    KlyCookedHeader h = { KLY_COOKED_MAGIC, w->kind, version, nsec,
                          w->guid, w->key, total, 0 };
    memcpy(out->bytes.data, &h, sizeof h);
    for (uint32_t i = 0; i < nsec; ++i) {
        KlyCookedSection s = w->sections.data[i];
        s.offset += base;
        memcpy(out->bytes.data + sizeof h + sizeof s * i, &s, sizeof s);
    }
    if (w->payload.len) memcpy(out->bytes.data + base, w->payload.data, w->payload.len);
}

/* ---- readers ---- */

static const KlyCookedSection *find_section(const uint8_t *data, const KlyCookedHeader *h, uint32_t fourcc) {
    const KlyCookedSection *t = (const KlyCookedSection *)(data + sizeof *h);
    for (uint32_t i = 0; i < h->section_count; ++i)
        if (t[i].fourcc == fourcc) return &t[i];
    return NULL;
}

static const KlyCookedHeader *check_header(const void *data, size_t size, uint32_t kind) {
    if (!data || size < sizeof(KlyCookedHeader) || ((uintptr_t)data & 7)) return NULL;
    const KlyCookedHeader *h = (const KlyCookedHeader *)data;
    uint32_t version = kind == KLY_COOKED_MODEL ? KLY_COOKED_MODEL_VERSION : KLY_COOKED_FORMAT_VERSION;
    /* model files of versions 2 and 3 lack only optional sections */
    bool old_model = kind == KLY_COOKED_MODEL && (h->version == 2u || h->version == 3u);
    if (h->magic != KLY_COOKED_MAGIC || h->kind != kind || (h->version != version && !old_model) ||
        h->file_size != size || h->section_count > 64 ||
        sizeof *h + (uint64_t)h->section_count * sizeof(KlyCookedSection) > size)
        return NULL;
    const KlyCookedSection *t = (const KlyCookedSection *)((const uint8_t *)data + sizeof *h);
    for (uint32_t i = 0; i < h->section_count; ++i)
        if (t[i].offset > size || t[i].size > size - t[i].offset || (t[i].offset & 15)) return NULL;
    return h;
}

/* Section with exactly count * elem bytes (absent sections give count 0). */
static bool get_array(const uint8_t *data, const KlyCookedHeader *h, uint32_t fourcc, size_t elem,
                      const void **out, uint32_t *count) {
    const KlyCookedSection *s = find_section(data, h, fourcc);
    *out = NULL;
    *count = 0;
    if (!s) return true;
    if ((uint64_t)s->count * elem != s->size) return false;
    *out = data + s->offset;
    *count = s->count;
    return true;
}

/* Skins, morphs and animations: every index and range checked. */
static bool model_anim_view(const uint8_t *d, const KlyCookedHeader *h, KlyModelView *v) {
    uint32_t nanm = 0;
    bool ok = get_array(d, h, KLY_FOURCC('N', 'A', 'N', 'M'), sizeof(KlyCookedNodeAnim), (const void **)&v->node_anim, &nanm) &&
              get_array(d, h, KLY_FOURCC('S', 'K', 'N', 'S'), sizeof(KlyCookedSkinInfo), (const void **)&v->skins, &v->skin_count) &&
              get_array(d, h, KLY_FOURCC('J', 'N', 'T', 'S'), sizeof(KlyCookedJoint), (const void **)&v->joints, &v->joint_count) &&
              get_array(d, h, KLY_FOURCC('M', 'T', 'G', 'T'), sizeof(KlyCookedMorph), (const void **)&v->morphs, &v->morph_count) &&
              get_array(d, h, KLY_FOURCC('M', 'D', 'L', 'T'), sizeof(KlyCookedMorphDelta), (const void **)&v->morph_deltas,
                        &v->morph_delta_count) &&
              get_array(d, h, KLY_FOURCC('M', 'W', 'T', 'S'), sizeof(float), (const void **)&v->morph_weights, &v->morph_weight_count) &&
              get_array(d, h, KLY_FOURCC('A', 'N', 'I', 'M'), sizeof(KlyCookedAnim), (const void **)&v->anims, &v->anim_count) &&
              get_array(d, h, KLY_FOURCC('A', 'C', 'H', 'N'), sizeof(KlyCookedAnimChannel), (const void **)&v->anim_channels,
                        &v->anim_channel_count) &&
              get_array(d, h, KLY_FOURCC('A', 'K', 'E', 'Y'), sizeof(float), (const void **)&v->anim_floats, &v->anim_float_count);
    if (!ok || (v->node_anim && nanm != v->node_count)) return false;
    for (uint32_t i = 0; v->node_anim && i < nanm; i++) {
        const KlyCookedNodeAnim *na = &v->node_anim[i];
        if (na->skin < -1 || (na->skin >= 0 && (uint32_t)na->skin >= v->skin_count) ||
            (uint64_t)na->first_weight + na->weight_count > v->morph_weight_count)
            return false;
    }
    for (uint32_t i = 0; i < v->skin_count; i++) {
        const KlyCookedSkinInfo *s = &v->skins[i];
        if ((uint64_t)s->first_joint + s->joint_count > v->joint_count || s->skeleton < -1 ||
            (s->skeleton >= 0 && (uint32_t)s->skeleton >= v->node_count) || s->name >= v->strings_size)
            return false;
    }
    for (uint32_t i = 0; i < v->joint_count; i++)
        if (v->joints[i].node >= v->node_count || v->joints[i].skin >= v->skin_count) return false;
    for (uint32_t i = 0; i < v->morph_count; i++) {
        const KlyCookedMorph *m = &v->morphs[i];
        if (m->mesh >= v->mesh_count || (uint64_t)m->first_delta + m->delta_count > v->morph_delta_count ||
            m->name >= v->strings_size)
            return false;
    }
    for (uint32_t i = 0; i < v->morph_delta_count; i++)
        if (v->morph_deltas[i].vertex >= v->vertex_count) return false;
    for (uint32_t i = 0; i < v->anim_count; i++) {
        const KlyCookedAnim *a = &v->anims[i];
        if ((uint64_t)a->first_channel + a->channel_count > v->anim_channel_count || a->name >= v->strings_size ||
            !(a->duration >= 0.0f && a->duration < 1e9f))
            return false;
    }
    for (uint32_t i = 0; i < v->anim_channel_count; i++) {
        const KlyCookedAnimChannel *c = &v->anim_channels[i];
        uint64_t per = (uint64_t)c->components * (c->interp == KLY_ANIM_INTERP_CUBIC ? 3u : 1u);
        if (c->node >= v->node_count || c->path > KLY_ANIM_PATH_WEIGHTS || c->interp > KLY_ANIM_INTERP_CUBIC ||
            c->components == 0 || c->components > 1024 || c->key_count == 0 ||
            (uint64_t)c->times + c->key_count > v->anim_float_count ||
            (uint64_t)c->values + per * c->key_count > v->anim_float_count)
            return false;
        if ((c->path == KLY_ANIM_PATH_ROTATION && c->components != 4) ||
            ((c->path == KLY_ANIM_PATH_TRANSLATION || c->path == KLY_ANIM_PATH_SCALE) && c->components != 3))
            return false;
    }
    return true;
}

bool kly_cooked_model_view(const void *data, size_t size, KlyModelView *v) {
    memset(v, 0, sizeof *v);
    const KlyCookedHeader *h = check_header(data, size, KLY_COOKED_MODEL);
    if (!h) return false;
    const uint8_t *d = (const uint8_t *)data;
    uint32_t skin_count = 0;
    bool ok = get_array(d, h, KLY_FOURCC('V', 'E', 'R', 'T'), sizeof(KlyCookedVertex),
                        (const void **)&v->vertices, &v->vertex_count) &&
              get_array(d, h, KLY_FOURCC('S', 'K', 'I', 'N'), sizeof(KlyCookedSkin),
                        (const void **)&v->skin, &skin_count) &&
              get_array(d, h, KLY_FOURCC('I', 'N', 'D', 'X'), sizeof(uint32_t),
                        (const void **)&v->indices, &v->index_count) &&
              get_array(d, h, KLY_FOURCC('S', 'U', 'B', 'M'), sizeof(KlyCookedSubmesh),
                        (const void **)&v->submeshes, &v->submesh_count) &&
              get_array(d, h, KLY_FOURCC('M', 'E', 'S', 'H'), sizeof(KlyCookedMesh),
                        (const void **)&v->meshes, &v->mesh_count) &&
              get_array(d, h, KLY_FOURCC('M', 'A', 'T', 'L'), sizeof(KlyCookedMaterial),
                        (const void **)&v->materials, &v->material_count) &&
              get_array(d, h, KLY_FOURCC('N', 'O', 'D', 'E'), sizeof(KlyCookedNode),
                        (const void **)&v->nodes, &v->node_count) &&
              get_array(d, h, KLY_FOURCC('P', 'R', 'T', 'L'), sizeof(KlyCookedPortal),
                        (const void **)&v->portals, &v->portal_count) &&
              get_array(d, h, STRS, 1, (const void **)&v->strings, &v->strings_size);
    uint32_t pair_count = 0;
    ok = ok && get_array(d, h, KLY_FOURCC('M', 'P', 'A', 'R'), sizeof(uint32_t), (const void **)&v->morph_pairs, &pair_count);
    if (!ok || (v->skin && skin_count != v->vertex_count)) return false;
    uint32_t skin2_count = 0;
    if (!get_array(d, h, KLY_FOURCC('S', 'K', 'N', '2'), sizeof(KlyCookedSkin), (const void **)&v->skin2, &skin2_count))
        return false;
    if (v->skin2 && (!v->skin || skin2_count != v->vertex_count)) return false;
    if (v->morph_pairs && pair_count != v->mesh_count) return false;
    /* second UV set, colours, shader-graph materials: exactly one entry per vertex / material */
    uint32_t uv1_count = 0, color_count = 0, kmat_count = 0;
    ok = get_array(d, h, KLY_FOURCC('U', 'V', 'S', '1'), sizeof(float) * 2, (const void **)&v->uv1, &uv1_count) &&
         get_array(d, h, KLY_FOURCC('C', 'O', 'L', 'R'), sizeof(float) * 4, (const void **)&v->colors, &color_count) &&
         get_array(d, h, KLY_FOURCC('M', 'K', 'M', 'T'), sizeof(uint64_t), (const void **)&v->material_kmat, &kmat_count);
    if (!ok || (v->uv1 && uv1_count != v->vertex_count) || (v->colors && color_count != v->vertex_count) ||
        (v->material_kmat && kmat_count != v->material_count))
        return false;
    for (uint32_t i = 0; v->morph_pairs && i < pair_count; ++i)
        if (v->morph_pairs[i] != UINT32_MAX && (v->morph_pairs[i] >= v->mesh_count || v->morph_pairs[v->morph_pairs[i]] != i))
            return false;
    if (!v->strings_size || v->strings[v->strings_size - 1] != 0) return false;
    /* Bounds of everything the renderer will index with. */
    for (uint32_t i = 0; i < v->submesh_count; ++i) {
        const KlyCookedSubmesh *s = &v->submeshes[i];
        if ((uint64_t)s->first_index + s->index_count > v->index_count ||
            (uint64_t)s->base_vertex + s->vertex_count > v->vertex_count ||
            (s->material >= 0 && (uint32_t)s->material >= v->material_count))
            return false;
    }
    for (uint32_t i = 0; i < v->mesh_count; ++i)
        if ((uint64_t)v->meshes[i].first_submesh + v->meshes[i].submesh_count > v->submesh_count) return false;
    for (uint32_t i = 0; i < v->node_count; ++i)
        if (v->nodes[i].parent >= (int32_t)i || v->nodes[i].parent < -1 || (v->nodes[i].mesh >= 0 && (uint32_t)v->nodes[i].mesh >= v->mesh_count))
            return false;
    if (!model_anim_view(d, h, v)) {
        memset(v, 0, sizeof *v);
        return false;
    }
    v->header = h;
    return true;
}

uint32_t kly_pixel_format_block_bytes(KlyPixelFormat f) {
    switch (f) {
    case KLY_PIXEL_RGBA8_UNORM:
    case KLY_PIXEL_RGBA8_SRGB: return 4;
    case KLY_PIXEL_RGBA16_FLOAT: return 8;
    case KLY_PIXEL_RGBA32_FLOAT: return 16;
    case KLY_PIXEL_BC1_UNORM:
    case KLY_PIXEL_BC1_SRGB:
    case KLY_PIXEL_BC4_UNORM: return 8;
    case KLY_PIXEL_BC3_UNORM:
    case KLY_PIXEL_BC3_SRGB:
    case KLY_PIXEL_BC5_UNORM:
    case KLY_PIXEL_BC6H_UFLOAT:
    case KLY_PIXEL_BC7_UNORM:
    case KLY_PIXEL_BC7_SRGB: return 16;
    default: return 0;
    }
}

bool kly_pixel_format_is_compressed(KlyPixelFormat f) { return f >= KLY_PIXEL_BC1_UNORM; }

bool kly_cooked_image_view(const void *data, size_t size, KlyImageView *v) {
    memset(v, 0, sizeof *v);
    const KlyCookedHeader *h = check_header(data, size, KLY_COOKED_IMAGE);
    if (!h) return false;
    const uint8_t *d = (const uint8_t *)data;
    uint32_t info_count = 0, mip_count = 0, pixel_bytes = 0;
    if (!get_array(d, h, KLY_FOURCC('I', 'M', 'G', 'I'), sizeof(KlyCookedImageInfo),
                   (const void **)&v->info, &info_count) ||
        !get_array(d, h, KLY_FOURCC('M', 'I', 'P', 'S'), sizeof(KlyCookedMip),
                   (const void **)&v->mips, &mip_count) ||
        !get_array(d, h, KLY_FOURCC('P', 'I', 'X', 'L'), 1, (const void **)&v->pixels, &pixel_bytes))
        return false;
    if (info_count != 1 || mip_count != v->info->mip_count || !mip_count) return false;
    /* The renderer sizes the GPU image and its copies from these, so a mip
     * chain longer than the image allows, or a mip smaller than its
     * dimensions need, must not get through. */
    const KlyCookedImageInfo *info = v->info;
    uint32_t block = kly_pixel_format_block_bytes((KlyPixelFormat)info->format);
    if (!block || !info->width || !info->height) return false;
    uint32_t chain = 1;
    for (uint32_t s = KLY_MAX(info->width, info->height); s > 1; s >>= 1) chain++;
    if (mip_count > chain) return false;
    v->pixels_size = pixel_bytes;
    for (uint32_t i = 0; i < mip_count; ++i) {
        const KlyCookedMip *m = &v->mips[i];
        uint32_t mw = KLY_MAX(info->width >> i, 1u), mh = KLY_MAX(info->height >> i, 1u);
        uint64_t need = kly_pixel_format_is_compressed((KlyPixelFormat)info->format)
                            ? (uint64_t)((mw + 3) / 4) * ((mh + 3) / 4) * block
                            : (uint64_t)mw * mh * block;
        if (m->width != mw || m->height != mh || m->size < need) return false;
        if (m->offset > v->pixels_size || m->size > v->pixels_size - m->offset) return false;
    }
    v->header = h;
    return true;
}

bool kly_cooked_audio_view(const void *data, size_t size, KlyAudioView *v) {
    memset(v, 0, sizeof *v);
    const KlyCookedHeader *h = check_header(data, size, KLY_COOKED_AUDIO);
    if (!h) return false;
    const uint8_t *d = (const uint8_t *)data;
    uint32_t info_count = 0;
    if (!get_array(d, h, KLY_FOURCC('A', 'U', 'D', 'I'), sizeof(KlyCookedAudioInfo),
                   (const void **)&v->info, &info_count) || info_count != 1)
        return false;
    const KlyCookedSection *s = find_section(d, h, KLY_FOURCC('D', 'A', 'T', 'A'));
    if (!s || !v->info->channels || !v->info->sample_rate) return false;
    /* Checked without overflow: a huge frame count must not wrap to the
     * section size and let the mixer read past it. */
    if (v->info->encoding == KLY_AUDIO_PCM_S16 &&
        (v->info->frame_count > UINT64_MAX / ((uint64_t)v->info->channels * sizeof(int16_t)) ||
         s->size != v->info->frame_count * v->info->channels * sizeof(int16_t)))
        return false;
    v->data = d + s->offset;
    v->data_size = s->size;
    v->header = h;
    return true;
}

bool kly_cooked_data_view(const void *data, size_t size, uint32_t kind, const void **payload, size_t *payload_size) {
    *payload = NULL;
    *payload_size = 0;
    const KlyCookedHeader *h = check_header(data, size, kind);
    if (!h) return false;
    const KlyCookedSection *s = find_section((const uint8_t *)data, h, KLY_FOURCC('D', 'A', 'T', 'A'));
    if (!s) return false;
    *payload = (const uint8_t *)data + s->offset;
    *payload_size = s->size;
    return true;
}

/* ---- memory mapping ---- */

bool kly_cooked_map(const char *path, KlyMappedFile *out) {
    memset(out, 0, sizeof *out);
#if defined(_WIN32)
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(f, &sz) || sz.QuadPart == 0) {
        CloseHandle(f);
        return false;
    }
    HANDLE m = CreateFileMappingA(f, NULL, PAGE_READONLY, 0, 0, NULL);
    CloseHandle(f);
    if (!m) return false;
    void *p = MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0);
    if (!p) {
        CloseHandle(m);
        return false;
    }
    out->data = p;
    out->size = (size_t)sz.QuadPart;
    out->handle_ = m;
#else
    int fd = open(path, O_RDONLY);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size == 0) {
        close(fd);
        return false;
    }
    void *p = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return false;
    out->data = p;
    out->size = (size_t)st.st_size;
    out->handle_ = p;
#endif
    return true;
}

void kly_cooked_unmap(KlyMappedFile *f) {
    if (!f->data) return;
    if (!f->handle_) { /* a built-in asset's bytes (kly_assets_map): nothing mapped */
        memset(f, 0, sizeof *f);
        return;
    }
#if defined(_WIN32)
    UnmapViewOfFile(f->data);
    CloseHandle((HANDLE)f->handle_);
#else
    munmap((void *)f->data, f->size);
#endif
    memset(f, 0, sizeof *f);
}

/* ---- collision triangles ---- */

static KlyMat4 node_world_depth(const KlyModelView *v, int32_t i, uint32_t depth) {
    KlyMat4 local;
    memcpy(local.m, v->nodes[i].local, sizeof local.m);
    int32_t p = v->nodes[i].parent;
    if (p < 0 || (uint32_t)p >= v->node_count || depth > 64) return local;
    return kly_mat4_mul(node_world_depth(v, p, depth + 1), local);
}

KlyMat4 kly_cooked_node_world(const KlyModelView *v, int32_t node) {
    if (node < 0 || (uint32_t)node >= v->node_count) return kly_mat4_identity();
    return node_world_depth(v, node, 0);
}

void kly_cooked_mesh_triangles(const KlyModelView *v, uint32_t mesh, KlyMat4 xf, bool flip, KlyModelPoints *verts,
                               KlyModelIndices *idx) {
    if (mesh >= v->mesh_count) return;
    const KlyCookedMesh *m = &v->meshes[mesh];
    for (uint32_t s = m->first_submesh; s < m->first_submesh + m->submesh_count && s < v->submesh_count; ++s) {
        const KlyCookedSubmesh *sm = &v->submeshes[s];
        if (sm->flags & (KLY_SUBMESH_PORTAL | KLY_SUBMESH_DETAIL)) continue; /* a portal face is a hole, detail no wall */
        if (sm->base_vertex + sm->vertex_count > v->vertex_count || sm->first_index + sm->index_count > v->index_count)
            continue;
        uint32_t base = verts->len;
        for (uint32_t k = 0; k < sm->vertex_count; ++k) {
            const float *p = v->vertices[sm->base_vertex + k].position;
            kly_vec_push(verts, kly_mat4_mul_point(xf, kly_v3(p[0], p[1], p[2])));
        }
        for (uint32_t t = 0; t + 2 < sm->index_count; t += 3) {
            const uint32_t *ix = &v->indices[sm->first_index + t];
            if (ix[0] >= sm->vertex_count || ix[1] >= sm->vertex_count || ix[2] >= sm->vertex_count) continue;
            kly_vec_push(idx, base + ix[0]);
            kly_vec_push(idx, base + (flip ? ix[2] : ix[1]));
            kly_vec_push(idx, base + (flip ? ix[1] : ix[2]));
        }
    }
}

bool kly_cooked_mesh_bounds(const KlyModelView *v, uint32_t mesh, KlyAabb *out) {
    if (mesh >= v->mesh_count) return false;
    const KlyCookedMesh *m = &v->meshes[mesh];
    KlyAabb b = kly_aabb_empty();
    for (uint32_t s = m->first_submesh; s < m->first_submesh + m->submesh_count && s < v->submesh_count; ++s) {
        const KlyCookedSubmesh *sm = &v->submeshes[s];
        if (sm->flags & KLY_SUBMESH_PORTAL) continue;
        kly_aabb_expand(&b, kly_v3(sm->aabb_min[0], sm->aabb_min[1], sm->aabb_min[2]));
        kly_aabb_expand(&b, kly_v3(sm->aabb_max[0], sm->aabb_max[1], sm->aabb_max[2]));
    }
    if (b.min.x > b.max.x) return false;
    *out = b;
    return true;
}

void kly_cooked_model_triangles(const KlyModelView *v, KlyMat4 xf, bool flip, KlyModelPoints *verts, KlyModelIndices *idx) {
    if (!v->node_count) {
        for (uint32_t m = 0; m < v->mesh_count; ++m) kly_cooked_mesh_triangles(v, m, xf, flip, verts, idx);
        return;
    }
    for (uint32_t n = 0; n < v->node_count; ++n) {
        int32_t m = v->nodes[n].mesh;
        if (m < 0 || (uint32_t)m >= v->mesh_count) continue;
        kly_cooked_mesh_triangles(v, (uint32_t)m, kly_mat4_mul(xf, kly_cooked_node_world(v, (int32_t)n)), flip, verts, idx);
    }
}

static bool prefix_nocase(const char *s, const char *p) {
    for (; *p; ++s, ++p) {
        char a = *s, b = *p;
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

uint32_t kly_cooked_foliage_variants(const KlyModelView *v, int32_t *roots, uint32_t max) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < v->node_count && n < max; ++i) {
        if (v->nodes[i].parent >= 0) continue;
        if (prefix_nocase(kly_cooked_str(v, v->nodes[i].name), "variant")) roots[n++] = (int32_t)i;
    }
    return n;
}

uint32_t kly_cooked_node_lod(const KlyModelView *v, int32_t node) {
    for (int32_t n = node, guard = 0; n >= 0 && (uint32_t)n < v->node_count && guard < 256; n = v->nodes[n].parent, ++guard) {
        const char *s = kly_cooked_str(v, v->nodes[n].name);
        size_t len = strlen(s);
        /* "..._LOD<digits>" */
        size_t d = len;
        while (d > 0 && s[d - 1] >= '0' && s[d - 1] <= '9') --d;
        if (d < len && d >= 4 && prefix_nocase(s + d - 4, "_lod")) return (uint32_t)atoi(s + d);
    }
    return 0;
}

bool kly_cooked_node_under(const KlyModelView *v, int32_t node, int32_t root) {
    for (int32_t n = node, guard = 0; n >= 0 && (uint32_t)n < v->node_count && guard < 256; n = v->nodes[n].parent, ++guard)
        if (n == root) return true;
    return false;
}
