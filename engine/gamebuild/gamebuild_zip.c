/* Klytotech — building a game: the zip of a game folder.
 *
 * A plain zip (no zip64: under 4 GiB), entries in sorted path order under
 * one top-level folder, deflated with stb_image_write's zlib compressor
 * where that makes them smaller, stored otherwise. Timestamps are fixed
 * (1980-01-01) so the same files always zip to the same bytes; the
 * game's executable carries Unix mode 0755 so it runs once unpacked on
 * Linux, whichever host zipped it. */
#include "gamebuild_internal.h"

#include "kly/fs.h"

/* stb_image_write's zlib compressor (third_party/impl/stb_impl.c builds it;
 * allocates with kly_alloc). */
unsigned char *stbi_zlib_compress(unsigned char *data, int data_len, int *out_len, int quality);

static uint32_t g_crc[256];

static void crc_init(void) {
    if (g_crc[1]) return;
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
        g_crc[i] = c;
    }
}

static uint32_t crc32(const uint8_t *p, size_t n) {
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < n; i++) c = g_crc[(c ^ p[i]) & 0xff] ^ (c >> 8);
    return c ^ 0xffffffffu;
}

static void put16(KlyStrBuf *b, uint32_t v) {
    kly_sb_append_char(b, (char)(v & 0xff));
    kly_sb_append_char(b, (char)((v >> 8) & 0xff));
}
static void put32(KlyStrBuf *b, uint32_t v) {
    put16(b, v & 0xffff);
    put16(b, v >> 16);
}
static void put_bytes(KlyStrBuf *b, const void *p, size_t n) { kly_sb_append(b, (KlyStr){ (const char *)p, n }); }

#define DOS_TIME 0u
#define DOS_DATE ((0u << 9) | (1u << 5) | 1u) /* 1980-01-01 */
#define MADE_BY ((3u << 8) | 20u)             /* Unix, zip 2.0 */

typedef struct Zip {
    KlyStrBuf out, central;
    uint32_t entries;
    const char *exec_rel;   /* the file marked executable (relative to the top folder) */
    bool too_big;
} Zip;

static void entry(Zip *z, const char *name, const uint8_t *data, size_t size, bool dir, bool exec) {
    if (z->out.len > 0xf0000000u || size > 0x7fffffffu) {
        z->too_big = true;
        return;
    }
    uint32_t crc = dir ? 0 : crc32(data, size);
    uint32_t method = 0;
    unsigned char *packed = NULL;
    int packed_len = 0;
    const uint8_t *body = data;
    size_t body_len = size;
    if (!dir && size > 64) {
        packed = stbi_zlib_compress((unsigned char *)data, (int)size, &packed_len, 8);
        /* raw deflate: without the zlib header (2 bytes) and Adler-32 (4) */
        if (packed && packed_len > 6 && (size_t)(packed_len - 6) < size) {
            method = 8;
            body = packed + 2;
            body_len = (size_t)packed_len - 6;
        }
    }
    uint32_t offset = (uint32_t)z->out.len;
    uint32_t name_len = (uint32_t)strlen(name);
    put32(&z->out, 0x04034b50u);
    put16(&z->out, 20);
    put16(&z->out, 0x0800); /* UTF-8 names */
    put16(&z->out, method);
    put16(&z->out, DOS_TIME);
    put16(&z->out, DOS_DATE);
    put32(&z->out, crc);
    put32(&z->out, (uint32_t)body_len);
    put32(&z->out, (uint32_t)size);
    put16(&z->out, name_len);
    put16(&z->out, 0);
    put_bytes(&z->out, name, name_len);
    if (body_len) put_bytes(&z->out, body, body_len);
    uint32_t mode = dir ? 0040755u : exec ? 0100755u : 0100644u;
    put32(&z->central, 0x02014b50u);
    put16(&z->central, MADE_BY);
    put16(&z->central, 20);
    put16(&z->central, 0x0800);
    put16(&z->central, method);
    put16(&z->central, DOS_TIME);
    put16(&z->central, DOS_DATE);
    put32(&z->central, crc);
    put32(&z->central, (uint32_t)body_len);
    put32(&z->central, (uint32_t)size);
    put16(&z->central, name_len);
    put16(&z->central, 0); /* extra */
    put16(&z->central, 0); /* comment */
    put16(&z->central, 0); /* disk */
    put16(&z->central, 0); /* internal attributes */
    put32(&z->central, (mode << 16) | (dir ? 0x10u : 0u));
    put32(&z->central, offset);
    put_bytes(&z->central, name, name_len);
    z->entries++;
    kly_free(packed);
}

static bool add_dir(Zip *z, const char *abs, const char *rel, KlyStrBuf *err) {
    KlyPathList names = { 0 };
    if (!kly_fs_list(abs, &names)) {
        kly_sb_appendf(err, "can't list %s", abs);
        return false;
    }
    KlyStrBuf dn = { 0 };
    kly_sb_appendf(&dn, "%s/", rel);
    entry(z, kly_sb_cstr(&dn), NULL, 0, true, false);
    kly_sb_free(&dn);
    bool ok = true;
    kly_vec_foreach(char *, n, &names) {
        KlyStrBuf a = { 0 }, r = { 0 };
        kly_path_join(&a, abs, *n);
        kly_sb_appendf(&r, "%s/%s", rel, *n);
        if (kly_fs_is_dir(kly_sb_cstr(&a))) {
            ok = add_dir(z, kly_sb_cstr(&a), kly_sb_cstr(&r), err);
        } else {
            size_t size = 0;
            char *data = kly_fs_read(kly_sb_cstr(&a), &size);
            if (!data) {
                kly_sb_appendf(err, "can't read %s", kly_sb_cstr(&a));
                ok = false;
            } else {
                /* the executable: "<top>/<exec_rel>" */
                const char *slash = strchr(kly_sb_cstr(&r), '/');
                bool exec = z->exec_rel && slash && strcmp(slash + 1, z->exec_rel) == 0;
                entry(z, kly_sb_cstr(&r), (const uint8_t *)data, size, false, exec);
            }
            kly_free(data);
        }
        kly_sb_free(&a);
        kly_sb_free(&r);
        if (!ok) break;
    }
    kly_fs_list_free(&names);
    return ok;
}

bool gb_zip_dir(const char *dir, const char *zip_path, const char *exec_rel, KlyStrBuf *err) {
    crc_init();
    Zip z = { .exec_rel = exec_rel };
    KlyStr top = kly_path_filename(kly_str(dir));
    char *top_name = kly_strndup(top.ptr, top.len);
    bool ok = add_dir(&z, dir, top_name, err);
    kly_free(top_name);
    if (ok && z.too_big) {
        kly_sb_append_c(err, "the game is too large for a zip without zip64 (4 GiB)");
        ok = false;
    }
    if (ok) {
        uint32_t cd_offset = (uint32_t)z.out.len, cd_size = (uint32_t)z.central.len;
        put_bytes(&z.out, z.central.data, z.central.len);
        put32(&z.out, 0x06054b50u);
        put16(&z.out, 0);
        put16(&z.out, 0);
        put16(&z.out, z.entries);
        put16(&z.out, z.entries);
        put32(&z.out, cd_size);
        put32(&z.out, cd_offset);
        put16(&z.out, 0);
        if (z.entries > 0xffff) {
            kly_sb_append_c(err, "too many files for a zip without zip64 (65535)");
            ok = false;
        } else if (!kly_fs_write(zip_path, z.out.data, z.out.len)) {
            kly_sb_appendf(err, "can't write %s", zip_path);
            ok = false;
        }
    }
    kly_sb_free(&z.out);
    kly_sb_free(&z.central);
    return ok;
}
