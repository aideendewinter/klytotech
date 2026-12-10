/* MakeHuman morph targets: sparse "index dx dy dz" lines in decimetres,
 * '#' comments, plain or gzip-compressed (the inflate is stb_image's). */
#include "mh_build.h"
#include "kly/fs.h"

#include <string.h>

/* stb_image (third_party/impl/stb_impl.c): raw deflate, kly_alloc'd. */
char *stbi_zlib_decode_noheader_malloc(const char *buffer, int len, int *outlen);

char *mh_gunzip(const uint8_t *d, size_t len, size_t *out_len) {
    /* RFC 1952: magic, method 8 (deflate), flags, mtime, xfl, os */
    if (len < 18 || d[0] != 0x1f || d[1] != 0x8b || d[2] != 8 || (d[3] & 0xe0)) return NULL;
    uint8_t flg = d[3];
    size_t p = 10;
    if (flg & 4) { /* FEXTRA */
        if (p + 2 > len) return NULL;
        p += 2 + (size_t)(d[p] | d[p + 1] << 8);
    }
    for (int bit = 8; bit <= 16; bit <<= 1) /* FNAME, FCOMMENT: NUL-terminated */
        if (flg & bit) {
            while (p < len && d[p]) p++;
            p++;
        }
    if (flg & 2) p += 2; /* FHCRC */
    if (p + 8 > len || len - p - 8 > 0x7fffffff) return NULL;
    int n = 0;
    char *out = stbi_zlib_decode_noheader_malloc((const char *)d + p, (int)(len - p - 8), &n);
    if (!out) return NULL;
    uint32_t isize = (uint32_t)d[len - 4] | (uint32_t)d[len - 3] << 8 | (uint32_t)d[len - 2] << 16 | (uint32_t)d[len - 1] << 24;
    if ((uint32_t)n != isize) {
        kly_free(out);
        return NULL;
    }
    *out_len = (size_t)n;
    return out;
}

static bool is_sp(char c) { return c == ' ' || c == '\t' || c == '\r'; }

bool mh_target_parse(const char *text, size_t len, uint32_t nverts, MhTarget *out) {
    memset(out, 0, sizeof *out);
    U32Vec idx = { 0 };
    Vec3Vec dv = { 0 };
    uint8_t *seen = kly_calloc(nverts ? nverts : 1, 1);
    const char *p = text, *end = text + len;
    while (p < end) {
        const char *e = memchr(p, '\n', (size_t)(end - p));
        if (!e) e = end;
        const char *q = p;
        p = e < end ? e + 1 : end;
        while (q < e && is_sp(*q)) q++;
        if (q == e || *q == '#') continue;
        uint64_t v = 0;
        int digits = 0;
        while (q < e && *q >= '0' && *q <= '9') {
            v = v * 10 + (uint64_t)(*q++ - '0');
            if (v >= nverts) goto fail;
            digits++;
        }
        if (!digits || seen[v]) goto fail;
        seen[v] = 1;
        float c[3];
        for (int k = 0; k < 3; ++k) {
            if (q >= e || !is_sp(*q)) goto fail;
            while (q < e && is_sp(*q)) q++;
            MhNum n;
            double d;
            if (!mh_parse_num(&q, e, &n) || !mh_num_scaled(n, 1, &d)) goto fail;
            c[k] = (float)d;
        }
        while (q < e && is_sp(*q)) q++;
        if (q != e) goto fail;
        kly_vec_push(&idx, (uint32_t)v);
        kly_vec_push(&dv, kly_v3(c[0], c[1], c[2]));
    }
    kly_free(seen);
    out->n = idx.len;
    out->idx = idx.data;
    out->d = dv.data;
    return true;
fail:
    kly_free(seen);
    kly_vec_free(&idx);
    kly_vec_free(&dv);
    return false;
}

bool mh_target_read(const char *path, uint32_t nverts, MhTarget *out, uint64_t *hash) {
    memset(out, 0, sizeof *out);
    size_t size = 0;
    char *data = kly_fs_read(path, &size);
    if (!data) return false;
    if (hash) *hash = kly_hash_bytes(data, size, *hash);
    bool ok;
    if (size >= 2 && (uint8_t)data[0] == 0x1f && (uint8_t)data[1] == 0x8b) {
        size_t n = 0;
        char *text = mh_gunzip((const uint8_t *)data, size, &n);
        ok = text && mh_target_parse(text, n, nverts, out);
        kly_free(text);
    } else {
        ok = mh_target_parse(data, size, nverts, out);
    }
    kly_free(data);
    return ok;
}

void mh_target_free(MhTarget *t) {
    kly_free(t->idx);
    kly_free(t->d);
    memset(t, 0, sizeof *t);
}
