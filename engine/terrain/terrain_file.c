/* The .kterr tile format.
 *
 *   header (48 bytes, little-endian)
 *     0  "KTER"                 16 resolution (u32)     36 payload size (u32)
 *     4  version (u16)          20 layer count (u32)    40 payload CRC-32
 *     6  header size (u16)      24 height min (f32)     44 header CRC-32 (bytes 0..43)
 *     8  column x, z (i32 x2)   28 height max (f32)
 *                               32 flags: bit 0 holes present, bits 8..15 encoding
 *   payload (encoding 1)
 *     heights, then each splat layer plane: residuals of the predictor
 *     left + up - up-left (left, up or 0 on the borders), zigzag, LEB128
 *     varints; then the hole bits verbatim when present. The whole stream
 *     is zero-run-length coded: 0x00 n stands for n + 1 zero bytes.
 *
 * Smooth heights and flat weight areas compress to about a byte per sample
 * and much less, and the bytes are a pure function of the data. */
#include "terrain_internal.h"

#include "kly/fs.h"

#define KTERR_HEADER 48u
#define KTERR_ENC_DELTA_VARINT 1u
#define KTERR_FLAG_HOLES 1u

/* ---- CRC-32 (IEEE, reflected), nibble table ---- */

static const uint32_t crc_nibble[16] = {
    0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu, 0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
    0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu, 0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu,
};

static uint32_t crc32(const void *data, size_t n) {
    const uint8_t *p = data;
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) {
        c ^= p[i];
        c = (c >> 4) ^ crc_nibble[c & 15];
        c = (c >> 4) ^ crc_nibble[c & 15];
    }
    return ~c;
}

/* ---- little-endian helpers ---- */

static void put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static void put_u32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i));
}
static uint16_t get_u16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t get_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint32_t f32_bits(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}
static float bits_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, 4);
    return f;
}

/* ---- the varint stream ---- */

typedef KlyVec(uint8_t) ByteVec;

static void put_varint(ByteVec *v, uint32_t x) {
    while (x >= 0x80) {
        kly_vec_push(v, (uint8_t)(x | 0x80));
        x >>= 7;
    }
    kly_vec_push(v, (uint8_t)x);
}

static uint32_t zigzag(int32_t v) { return ((uint32_t)v << 1) ^ (uint32_t)(v >> 31); }
static int32_t unzigzag(uint32_t u) { return (int32_t)(u >> 1) ^ -(int32_t)(u & 1); }

static int32_t predict(const int32_t *plane, uint32_t res, uint32_t i, uint32_t j) {
    if (i && j) return plane[j * res + i - 1] + plane[(j - 1) * res + i] - plane[(j - 1) * res + i - 1];
    if (i) return plane[j * res + i - 1];
    if (j) return plane[(j - 1) * res + i];
    return 0;
}

static void encode_plane(const int32_t *plane, uint32_t res, ByteVec *out) {
    for (uint32_t j = 0; j < res; ++j)
        for (uint32_t i = 0; i < res; ++i) put_varint(out, zigzag(plane[j * res + i] - predict(plane, res, i, j)));
}

void kly_kterr_encode(const KlyTerrainTileData *d, KlyStrBuf *out) {
    uint32_t res = d->resolution, L = d->layer_count;
    size_t n = (size_t)res * res, hb = terrain_hole_bytes(res);
    bool holes = false;
    for (size_t i = 0; i < hb && !holes; ++i) holes = d->holes[i] != 0;
    ByteVec raw = { 0 };
    int32_t *plane = KLY_NEW_ARRAY(int32_t, n);
    for (size_t i = 0; i < n; ++i) plane[i] = d->heights[i];
    encode_plane(plane, res, &raw);
    for (uint32_t l = 0; l < L; ++l) {
        for (size_t i = 0; i < n; ++i) plane[i] = d->splat[i * L + l];
        encode_plane(plane, res, &raw);
    }
    kly_free(plane);
    if (holes)
        for (size_t i = 0; i < hb; ++i) kly_vec_push(&raw, d->holes[i]);
    /* zero runs */
    ByteVec pay = { 0 };
    for (uint32_t i = 0; i < raw.len;) {
        if (raw.data[i]) {
            kly_vec_push(&pay, raw.data[i++]);
            continue;
        }
        uint32_t run = 1;
        while (i + run < raw.len && raw.data[i + run] == 0 && run < 256) run++;
        kly_vec_push(&pay, 0);
        kly_vec_push(&pay, (uint8_t)(run - 1));
        i += run;
    }
    kly_vec_free(&raw);
    uint8_t h[KTERR_HEADER];
    memset(h, 0, sizeof h);
    memcpy(h, "KTER", 4);
    put_u16(h + 4, KLY_KTERR_VERSION);
    put_u16(h + 6, KTERR_HEADER);
    put_u32(h + 8, (uint32_t)d->column.x);
    put_u32(h + 12, (uint32_t)d->column.z);
    put_u32(h + 16, res);
    put_u32(h + 20, L);
    put_u32(h + 24, f32_bits(d->height_min));
    put_u32(h + 28, f32_bits(d->height_max));
    put_u32(h + 32, (holes ? KTERR_FLAG_HOLES : 0) | (KTERR_ENC_DELTA_VARINT << 8));
    put_u32(h + 36, pay.len);
    put_u32(h + 40, crc32(pay.data, pay.len));
    put_u32(h + 44, crc32(h, 44));
    kly_sb_append(out, (KlyStr){ (const char *)h, sizeof h });
    if (pay.len) kly_sb_append(out, (KlyStr){ (const char *)pay.data, pay.len });
    kly_vec_free(&pay);
}

/* Reader over the zero-run coded stream. */
typedef struct Reader {
    const uint8_t *p, *end;
    uint32_t zeros;           /* pending zero bytes of a run */
    bool bad;
} Reader;

static bool rd_byte(Reader *r, uint8_t *out) {
    if (r->zeros) {
        r->zeros--;
        *out = 0;
        return true;
    }
    if (r->p >= r->end) return false;
    uint8_t b = *r->p++;
    if (b == 0) {
        if (r->p >= r->end) return false;
        r->zeros = *r->p++; /* this zero plus n more */
    }
    *out = b;
    return true;
}

static bool rd_varint(Reader *r, uint32_t *out) {
    uint32_t v = 0;
    for (int shift = 0; shift < 35; shift += 7) {
        uint8_t b;
        if (!rd_byte(r, &b)) return false;
        if (shift == 28 && (b & 0x70)) return false; /* beyond 32 bits */
        v |= (uint32_t)(b & 0x7f) << shift;
        if (!(b & 0x80)) {
            *out = v;
            return true;
        }
    }
    return false;
}

static bool decode_plane(Reader *r, uint32_t res, int32_t maxv, int32_t *plane) {
    for (uint32_t j = 0; j < res; ++j)
        for (uint32_t i = 0; i < res; ++i) {
            uint32_t u;
            if (!rd_varint(r, &u)) return false;
            int64_t v = (int64_t)predict(plane, res, i, j) + unzigzag(u);
            if (v < 0 || v > maxv) return false;
            plane[j * res + i] = (int32_t)v;
        }
    return true;
}

#define FAIL(...)                                    \
    do {                                             \
        if (err) kly_sb_appendf(err, __VA_ARGS__);   \
        goto fail;                                   \
    } while (0)

bool kly_kterr_decode(const void *bytes, size_t size, KlyTerrainTileData *out, KlyStrBuf *err) {
    memset(out, 0, sizeof *out);
    const uint8_t *b = bytes;
    int32_t *plane = NULL;
    if (size < KTERR_HEADER) FAIL("truncated header (%zu bytes)", size);
    if (memcmp(b, "KTER", 4) != 0) FAIL("not a .kterr file");
    if (get_u16(b + 4) != KLY_KTERR_VERSION) FAIL("unsupported version %u", get_u16(b + 4));
    if (get_u16(b + 6) != KTERR_HEADER) FAIL("bad header size %u", get_u16(b + 6));
    if (crc32(b, 44) != get_u32(b + 44)) FAIL("header checksum mismatch");
    uint32_t res = get_u32(b + 16), L = get_u32(b + 20), flags = get_u32(b + 32), pay = get_u32(b + 36);
    uint32_t q = res - 1;
    if (res < KLY_TERRAIN_MIN_RESOLUTION || res > KLY_TERRAIN_MAX_RESOLUTION || (q & (q - 1)))
        FAIL("bad resolution %u", res);
    if (L < 1 || L > KLY_TERRAIN_MAX_LAYERS) FAIL("bad layer count %u", L);
    if ((flags >> 8) != KTERR_ENC_DELTA_VARINT || (flags & 0xfe)) FAIL("unknown encoding or flags 0x%x", flags);
    if ((size_t)pay != size - KTERR_HEADER) FAIL("payload size %u, file has %zu", pay, size - KTERR_HEADER);
    if (crc32(b + KTERR_HEADER, pay) != get_u32(b + 40)) FAIL("payload checksum mismatch");
    out->column = kly_terrain_column((int32_t)get_u32(b + 8), (int32_t)get_u32(b + 12));
    out->resolution = res;
    out->layer_count = L;
    out->height_min = bits_f32(get_u32(b + 24));
    out->height_max = bits_f32(get_u32(b + 28));
    if (!(out->height_max > out->height_min) || !isfinite(out->height_min) || !isfinite(out->height_max))
        FAIL("bad height range");
    size_t n = (size_t)res * res, hb = terrain_hole_bytes(res);
    out->heights = KLY_NEW_ARRAY(uint16_t, n);
    out->splat = KLY_NEW_ARRAY(uint8_t, n * L);
    out->holes = KLY_NEW_ARRAY(uint8_t, hb);
    plane = KLY_NEW_ARRAY(int32_t, n);
    Reader r = { b + KTERR_HEADER, b + size, 0, false };
    if (!decode_plane(&r, res, 65535, plane)) FAIL("corrupt heights");
    for (size_t i = 0; i < n; ++i) out->heights[i] = (uint16_t)plane[i];
    for (uint32_t l = 0; l < L; ++l) {
        if (!decode_plane(&r, res, 255, plane)) FAIL("corrupt splat layer %u", l);
        for (size_t i = 0; i < n; ++i) out->splat[i * L + l] = (uint8_t)plane[i];
    }
    for (size_t i = 0; i < n; ++i) {
        uint32_t sum = 0;
        for (uint32_t l = 0; l < L; ++l) sum += out->splat[i * L + l];
        if (sum != 255) FAIL("splat weights of sample %zu sum to %u", i, sum);
    }
    if (flags & KTERR_FLAG_HOLES) {
        for (size_t i = 0; i < hb; ++i)
            if (!rd_byte(&r, &out->holes[i])) FAIL("truncated holes");
        if (n % 8 && (out->holes[hb - 1] >> (n % 8))) FAIL("hole padding bits set");
    }
    if (r.zeros || r.p != r.end) FAIL("trailing bytes");
    kly_free(plane);
    return true;
fail:
    kly_free(plane);
    kly_terrain_tile_data_free(out);
    return false;
}

bool kly_terrain_tile_read_file(const char *path, KlyTerrainTileData *out, bool *exists) {
    memset(out, 0, sizeof *out);
    size_t size = 0;
    char *bytes = kly_fs_read(path, &size);
    if (exists) *exists = bytes != NULL || kly_fs_exists(path);
    if (!bytes) {
        if (kly_fs_exists(path)) kly_log_error("terrain: can't read %s", path);
        return false;
    }
    KlyStrBuf err = { 0 };
    bool ok = kly_kterr_decode(bytes, size, out, &err);
    if (!ok) kly_log_error("terrain: %s: %s", path, kly_sb_cstr(&err));
    kly_sb_free(&err);
    kly_free(bytes);
    return ok;
}

bool kly_terrain_tile_write_file(const char *path, const KlyTerrainTileData *d) {
    KlyStr dir = kly_path_dirname(kly_str(path));
    char *ds = kly_strndup(dir.ptr, dir.len);
    bool ok = !ds[0] || kly_fs_mkdirs(ds);
    kly_free(ds);
    KlyStrBuf bytes = { 0 };
    kly_kterr_encode(d, &bytes);
    ok = ok && kly_fs_write(path, bytes.data, bytes.len);
    if (!ok) kly_log_error("terrain: can't write %s", path);
    kly_sb_free(&bytes);
    return ok;
}
