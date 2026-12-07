/* The parts and wear library (kly/character.h): what parts/<id>.kpb
 * ("KCP2") and wear/<id>.kwear ("KCW1") files are installed, read from
 * each file's header and META chunk only (docs/character-formats.md), and
 * the description helpers that use it (adding a part or wear item resolves
 * conflicts the way kly_char_sanitize_with_library does).
 *
 * Files are listed bytewise (kly_fs_list) and the result is sorted by id,
 * so the library is the same on every platform whatever the directory
 * order. Strings in META are a u8 length and that many bytes; lists are
 * a u8 count and that many strings. */
#include "character_internal.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/serial.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define FOURCC_(a, b, c, d) ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
#define PART_MAGIC FOURCC_('K', 'C', 'P', '2')
#define WEAR_MAGIC FOURCC_('K', 'C', 'W', '1')
#define TAG_META FOURCC_('M', 'E', 'T', 'A')
#define HEAD_FIRST_READ 4096u
#define HEAD_MAX ((size_t)64 << 20) /* header and META of one file, at most */

struct KlyCharLibrary {
    KlyVec(KlyCharPartDesc) parts;
    KlyVec(KlyCharWearDesc) wear;
};

KlyCharLibrary *kly_char_library_create(void) { return KLY_NEW(KlyCharLibrary); }

void kly_char_library_close(KlyCharLibrary *lib) {
    if (!lib) return;
    kly_vec_foreach(KlyCharPartDesc, p, &lib->parts) kly_free((char *)p->path);
    kly_vec_foreach(KlyCharWearDesc, w, &lib->wear) kly_free((char *)w->path);
    kly_vec_free(&lib->parts);
    kly_vec_free(&lib->wear);
    kly_free(lib);
}

/* ---- reading ---- */

/* A string into dst (cap bytes with the NUL): false if the stream ended or
 * it doesn't fit and mustn't be cut. */
static bool read_str(KlyBinReader *r, char *dst, size_t cap, bool cut) {
    uint8_t n = kly_bin_read_u8(r);
    const char *s = kly_bin_read_bytes(r, n);
    if (r->failed || !s) return false;
    if ((size_t)n >= cap) {
        if (!cut) return false;
        n = (uint8_t)(cap - 1);
    }
    memcpy(dst, s, n);
    memset(dst + n, 0, cap - n);
    return true;
}

typedef struct Head {
    char id[KLY_CHAR_WEAR_ID_MAX];
    uint64_t core;
    const uint8_t *meta;
    uint32_t meta_size;
} Head;

/* The header and the META chunk of d[0..n). 1: found; 0: bad file (*why);
 * -1: more bytes needed (*need), when the buffer may be a file's head. */
static int parse_head(const uint8_t *d, size_t n, bool whole, uint32_t magic, uint32_t id_max, Head *h, size_t *need,
                      const char **why) {
    KlyBinReader r = kly_bin_reader(d, n);
    if (n < 17) {
        if (!whole) {
            *need = 17 + 255;
            return -1;
        }
        *why = "too short";
        return 0;
    }
    if (kly_bin_read_u32(&r) != magic) {
        *why = "not a file of this kind (wrong magic)";
        return 0;
    }
    if (kly_bin_read_u32(&r) != KLY_CHAR_BASE_VERSION) {
        *why = "built for another base version";
        return 0;
    }
    h->core = kly_bin_read_u64(&r);
    uint8_t idn = kly_bin_read_u8(&r);
    if (kly_bin_remaining(&r) < idn) {
        if (!whole) {
            *need = 17 + (size_t)idn;
            return -1;
        }
        *why = "truncated header";
        return 0;
    }
    r.p -= 1;
    if (!read_str(&r, h->id, id_max, false) || !kly_char_id_valid(h->id, id_max)) {
        *why = "bad id";
        return 0;
    }
    for (;;) {
        size_t at = (size_t)(r.p - d);
        if (kly_bin_remaining(&r) < 8) {
            if (!whole) {
                *need = at + 8;
                return -1;
            }
            *why = "no META chunk";
            return 0;
        }
        uint32_t tag = kly_bin_read_u32(&r), size = kly_bin_read_u32(&r);
        if (kly_bin_remaining(&r) < size) {
            if (!whole && at + 8 + (size_t)size <= HEAD_MAX) {
                *need = at + 8 + (size_t)size;
                return -1;
            }
            *why = "truncated chunk";
            return 0;
        }
        if (tag == TAG_META) {
            h->meta = r.p;
            h->meta_size = size;
            return 1;
        }
        r.p += size; /* an earlier unknown chunk */
    }
}

/* Reads only as much of the file as its header and META need. */
static char *read_head(const char *path, uint32_t magic, uint32_t id_max, Head *h, size_t *size, const char **why) {
    size_t cap = HEAD_FIRST_READ;
    for (;;) {
        size_t n = 0;
        char *d = kly_fs_read_head(path, cap, &n);
        if (!d) {
            *why = "can't be read";
            return NULL;
        }
        size_t need = 0;
        int got = parse_head((const uint8_t *)d, n, n < cap, magic, id_max, h, &need, why);
        if (got > 0) {
            *size = n;
            return d;
        }
        kly_free(d);
        if (got == 0) return NULL;
        if (need <= cap || need > HEAD_MAX) {
            *why = "truncated";
            return NULL;
        }
        cap = need;
    }
}

static bool finite3(float a, float b, float c) { return isfinite(a) && isfinite(b) && isfinite(c); }

static bool parse_part_meta(KlyBinReader *r, KlyCharPartDesc *p, const char **why) {
    p->kind = kly_bin_read_u8(r);
    p->mirror = kly_bin_read_u8(r);
    p->material = kly_bin_read_u8(r);
    if (r->failed || p->kind >= KLY_CHAR_PART_KIND_COUNT || p->mirror > 1) {
        *why = "bad kind";
        return false;
    }
    if (!read_str(r, p->label, sizeof p->label, true)) {
        *why = "bad label";
        return false;
    }
    p->ring_count = kly_bin_read_u8(r);
    if (r->failed || p->ring_count > KLY_CHAR_PART_RINGS_MAX) {
        *why = "too many rings";
        return false;
    }
    for (uint32_t i = 0; i < p->ring_count; ++i)
        if (!read_str(r, p->rings[i], sizeof p->rings[i], false) || !p->rings[i][0]) {
            *why = "bad ring name";
            return false;
        }
    p->conflict_count = kly_bin_read_u8(r);
    if (r->failed || p->conflict_count > KLY_CHAR_PART_CONFLICTS_MAX) {
        *why = "too many conflicts";
        return false;
    }
    for (uint32_t i = 0; i < p->conflict_count; ++i)
        if (!read_str(r, p->conflicts[i], sizeof p->conflicts[i], false) ||
            !kly_char_id_valid(p->conflicts[i], KLY_CHAR_WEAR_ID_MAX)) {
            *why = "bad conflict id";
            return false;
        }
    p->param_count = kly_bin_read_u8(r);
    if (r->failed || p->param_count > KLY_CHAR_PART_PARAMS) {
        *why = "too many parameters";
        return false;
    }
    for (uint32_t i = 0; i < p->param_count; ++i) {
        KlyCharPartParam *q = &p->params[i];
        if (!read_str(r, q->name, sizeof q->name, false) || !q->name[0]) {
            *why = "bad parameter name";
            return false;
        }
        q->min = kly_bin_read_f32(r);
        q->max = kly_bin_read_f32(r);
        q->def = kly_bin_read_f32(r);
        if (r->failed || !finite3(q->min, q->max, q->def) || !(q->min < q->max) || q->def < q->min || q->def > q->max) {
            *why = "bad parameter range";
            return false;
        }
    }
    /* (optional, after the parameters) the own material's default colour */
    if (kly_bin_remaining(r) >= 13) {
        p->has_color = kly_bin_read_u8(r);
        p->color.x = kly_bin_read_f32(r);
        p->color.y = kly_bin_read_f32(r);
        p->color.z = kly_bin_read_f32(r);
        if (r->failed || p->has_color > 1 || !finite3(p->color.x, p->color.y, p->color.z) || p->color.x < 0 || p->color.x > 1 ||
            p->color.y < 0 || p->color.y > 1 || p->color.z < 0 || p->color.z > 1) {
            *why = "bad colour";
            return false;
        }
    }
    return true;
}

static bool parse_wear_meta(KlyBinReader *r, KlyCharWearDesc *w, const char **why) {
    if (!read_str(r, w->label, sizeof w->label, true)) {
        *why = "bad label";
        return false;
    }
    w->kind = kly_bin_read_u8(r);
    w->layer = kly_bin_read_u8(r);
    if (r->failed || w->kind >= KLY_CHAR_WEAR_KIND_COUNT) {
        *why = "bad kind";
        return false;
    }
    if (!read_str(r, w->author, sizeof w->author, true) || !read_str(r, w->licence, sizeof w->licence, true)) {
        *why = "bad author or licence";
        return false;
    }
    if (!read_str(r, w->diffuse, sizeof w->diffuse, false) || !read_str(r, w->normal, sizeof w->normal, false) ||
        !read_str(r, w->opacity, sizeof w->opacity, false)) {
        *why = "bad texture name";
        return false;
    }
    return true;
}

bool char_wear_read_head(const void *data, size_t size, KlyCharWearDesc *w, size_t *body, const char **why) {
    Head h = { 0 };
    size_t need = 0;
    memset(w, 0, sizeof *w);
    if (!data || parse_head(data, size, true, WEAR_MAGIC, KLY_CHAR_WEAR_ID_MAX, &h, &need, why) <= 0) return false;
    memcpy(w->id, h.id, KLY_CHAR_WEAR_ID_MAX);
    w->core_hash = h.core;
    KlyBinReader r = kly_bin_reader(h.meta, h.meta_size);
    if (!parse_wear_meta(&r, w, why)) return false;
    *body = (size_t)(h.meta + h.meta_size - (const uint8_t *)data);
    return true;
}

bool char_part_read_head(const void *data, size_t size, KlyCharPartDesc *p, size_t *body, const char **why) {
    Head h = { 0 };
    size_t need = 0;
    memset(p, 0, sizeof *p);
    if (!data || parse_head(data, size, true, PART_MAGIC, KLY_CHAR_PART_ID_MAX, &h, &need, why) <= 0) return false;
    memcpy(p->id, h.id, KLY_CHAR_PART_ID_MAX);
    p->core_hash = h.core;
    KlyBinReader r = kly_bin_reader(h.meta, h.meta_size);
    if (!parse_part_meta(&r, p, why)) return false;
    *body = (size_t)(h.meta + h.meta_size - (const uint8_t *)data);
    return true;
}

static bool ends_with(const char *s, const char *suffix) {
    size_t n = strlen(s), m = strlen(suffix);
    return n > m && !strcmp(s + n - m, suffix);
}

static int cmp_part(const void *a, const void *b) { return strcmp(((const KlyCharPartDesc *)a)->id, ((const KlyCharPartDesc *)b)->id); }
static int cmp_wear(const void *a, const void *b) { return strcmp(((const KlyCharWearDesc *)a)->id, ((const KlyCharWearDesc *)b)->id); }

static uint32_t scan_kind(KlyCharLibrary *lib, const char *dir, bool parts, uint64_t core_hash) {
    char sub[1024];
    snprintf(sub, sizeof sub, "%s/%s", dir, parts ? "parts" : "wear");
    if (!kly_fs_is_dir(sub)) return 0;
    KlyPathList files = { 0 };
    kly_fs_list(sub, &files);
    uint32_t added = 0;
    for (uint32_t i = 0; i < files.len; ++i) {
        if (!ends_with(files.data[i], parts ? ".kpb" : ".kwear")) continue;
        char path[1280];
        snprintf(path, sizeof path, "%s/%s", sub, files.data[i]);
        Head h = { 0 };
        size_t n = 0;
        const char *why = NULL;
        uint32_t id_max = parts ? KLY_CHAR_PART_ID_MAX : KLY_CHAR_WEAR_ID_MAX;
        char *d = read_head(path, parts ? PART_MAGIC : WEAR_MAGIC, id_max, &h, &n, &why);
        if (d && core_hash && h.core != core_hash) why = "built for another core base";
        bool ok = d && !why;
        if (ok) {
            KlyBinReader r = kly_bin_reader(h.meta, h.meta_size);
            if (parts) {
                if (kly_char_library_find_part(lib, h.id)) {
                    kly_free(d);
                    continue; /* an earlier directory has it */
                }
                KlyCharPartDesc p = { 0 };
                memcpy(p.id, h.id, KLY_CHAR_PART_ID_MAX);
                p.core_hash = h.core;
                ok = parse_part_meta(&r, &p, &why);
                if (ok) {
                    p.path = kly_strdup(path);
                    kly_vec_push(&lib->parts, p);
                }
            } else {
                if (kly_char_library_find_wear(lib, h.id)) {
                    kly_free(d);
                    continue;
                }
                KlyCharWearDesc w = { 0 };
                memcpy(w.id, h.id, KLY_CHAR_WEAR_ID_MAX);
                w.core_hash = h.core;
                ok = parse_wear_meta(&r, &w, &why);
                if (ok) {
                    w.path = kly_strdup(path);
                    kly_vec_push(&lib->wear, w);
                }
            }
        }
        kly_free(d);
        if (ok) {
            added++;
            /* sorted after each item: the lookups above stay binary searches */
            if (parts) qsort(lib->parts.data, lib->parts.len, sizeof *lib->parts.data, cmp_part);
            else qsort(lib->wear.data, lib->wear.len, sizeof *lib->wear.data, cmp_wear);
        } else {
            kly_log_warn("character library: %s skipped: %s", path, why ? why : "unreadable");
        }
    }
    kly_fs_list_free(&files);
    return added;
}

uint32_t kly_char_library_scan(KlyCharLibrary *lib, const char *dir, uint64_t core_hash) {
    if (!lib || !dir || !dir[0]) return 0;
    return scan_kind(lib, dir, true, core_hash) + scan_kind(lib, dir, false, core_hash);
}

KlyCharLibrary *kly_char_library_open(const char *const *dirs, uint32_t dir_count, uint64_t core_hash) {
    KlyCharLibrary *lib = kly_char_library_create();
    for (uint32_t i = 0; i < dir_count; ++i) kly_char_library_scan(lib, dirs ? dirs[i] : NULL, core_hash);
    return lib;
}

uint32_t kly_char_library_part_count(const KlyCharLibrary *lib) { return lib ? lib->parts.len : 0; }
const KlyCharPartDesc *kly_char_library_part(const KlyCharLibrary *lib, uint32_t index) {
    return lib && index < lib->parts.len ? &lib->parts.data[index] : NULL;
}
uint32_t kly_char_library_wear_count(const KlyCharLibrary *lib) { return lib ? lib->wear.len : 0; }
const KlyCharWearDesc *kly_char_library_wear(const KlyCharLibrary *lib, uint32_t index) {
    return lib && index < lib->wear.len ? &lib->wear.data[index] : NULL;
}

const KlyCharPartDesc *kly_char_library_find_part(const KlyCharLibrary *lib, const char *id) {
    if (!lib || !id || !lib->parts.len) return NULL;
    KlyCharPartDesc key;
    snprintf(key.id, sizeof key.id, "%s", id);
    if (strlen(id) >= sizeof key.id) return NULL;
    return bsearch(&key, lib->parts.data, lib->parts.len, sizeof key, cmp_part);
}

const KlyCharWearDesc *kly_char_library_find_wear(const KlyCharLibrary *lib, const char *id) {
    if (!lib || !id || !lib->wear.len) return NULL;
    KlyCharWearDesc key;
    snprintf(key.id, sizeof key.id, "%s", id);
    if (strlen(id) >= sizeof key.id) return NULL;
    return bsearch(&key, lib->wear.data, lib->wear.len, sizeof key, cmp_wear);
}

static bool lists(const KlyCharPartDesc *p, const char *id) {
    if (!p) return false;
    for (uint32_t i = 0; i < p->conflict_count; ++i)
        if (!strcmp(p->conflicts[i], id)) return true;
    return false;
}

bool kly_char_library_conflict(const KlyCharLibrary *lib, const char *part_id, const char *other_id) {
    if (!lib || !part_id || !other_id) return false;
    return lists(kly_char_library_find_part(lib, part_id), other_id) || lists(kly_char_library_find_part(lib, other_id), part_id);
}

bool kly_char_library_conflict_garment(const KlyCharLibrary *lib, const char *part_id, KlyCharGarmentKind kind) {
    if (!lib || !part_id || (unsigned)kind >= KLY_CHAR_GARMENT_COUNT) return false;
    char id[KLY_CHAR_WEAR_ID_MAX];
    snprintf(id, sizeof id, "garment_%s", kly_char_garment_id(kind));
    return lists(kly_char_library_find_part(lib, part_id), id);
}

/* ---- writing (klyto-charbase, tests) ---- */

static void write_str(KlyBinWriter *w, const char *s, size_t cap) {
    size_t n = s ? strnlen(s, cap) : 0;
    if (n > 255) n = 255;
    kly_bin_u8(w, (uint8_t)n);
    kly_bin_bytes(w, s, n);
}

static void write_header(KlyBinWriter *w, uint32_t magic, uint64_t core, const char *id, size_t id_max) {
    kly_bin_u32(w, magic);
    kly_bin_u32(w, KLY_CHAR_BASE_VERSION);
    kly_bin_u64(w, core);
    write_str(w, id, id_max);
    kly_bin_u32(w, TAG_META);
}

static void finish(KlyBinWriter *w, uint32_t size_at, KlyStrBuf *out) {
    kly_bin_patch_u32(w, size_at, (uint32_t)(w->bytes.len - size_at - 4));
    kly_sb_append(out, (KlyStr){ (const char *)w->bytes.data, w->bytes.len });
    kly_bin_free(w);
}

void kly_char_part_write_head(const KlyCharPartDesc *d, KlyStrBuf *out) {
    KlyBinWriter w = { 0 };
    write_header(&w, PART_MAGIC, d->core_hash, d->id, sizeof d->id);
    uint32_t size_at = kly_bin_reserve_u32(&w);
    kly_bin_u8(&w, d->kind);
    kly_bin_u8(&w, d->mirror);
    kly_bin_u8(&w, d->material);
    write_str(&w, d->label, sizeof d->label);
    uint32_t nr = KLY_MIN(d->ring_count, (uint32_t)KLY_CHAR_PART_RINGS_MAX);
    kly_bin_u8(&w, (uint8_t)nr);
    for (uint32_t i = 0; i < nr; ++i) write_str(&w, d->rings[i], sizeof d->rings[i]);
    uint32_t nc = KLY_MIN(d->conflict_count, (uint32_t)KLY_CHAR_PART_CONFLICTS_MAX);
    kly_bin_u8(&w, (uint8_t)nc);
    for (uint32_t i = 0; i < nc; ++i) write_str(&w, d->conflicts[i], sizeof d->conflicts[i]);
    uint32_t np = KLY_MIN(d->param_count, (uint32_t)KLY_CHAR_PART_PARAMS);
    kly_bin_u8(&w, (uint8_t)np);
    for (uint32_t i = 0; i < np; ++i) {
        write_str(&w, d->params[i].name, sizeof d->params[i].name);
        kly_bin_f32(&w, d->params[i].min);
        kly_bin_f32(&w, d->params[i].max);
        kly_bin_f32(&w, d->params[i].def);
    }
    if (d->has_color) {
        kly_bin_u8(&w, 1);
        kly_bin_f32(&w, d->color.x);
        kly_bin_f32(&w, d->color.y);
        kly_bin_f32(&w, d->color.z);
    }
    finish(&w, size_at, out);
}

void kly_char_wear_write_head(const KlyCharWearDesc *d, KlyStrBuf *out) {
    KlyBinWriter w = { 0 };
    write_header(&w, WEAR_MAGIC, d->core_hash, d->id, sizeof d->id);
    uint32_t size_at = kly_bin_reserve_u32(&w);
    write_str(&w, d->label, sizeof d->label);
    kly_bin_u8(&w, d->kind);
    kly_bin_u8(&w, d->layer);
    write_str(&w, d->author, sizeof d->author);
    write_str(&w, d->licence, sizeof d->licence);
    write_str(&w, d->diffuse, sizeof d->diffuse);
    write_str(&w, d->normal, sizeof d->normal);
    write_str(&w, d->opacity, sizeof d->opacity);
    finish(&w, size_at, out);
}

/* ---- parts and wear on a description ---- */

int32_t kly_char_find_part(const KlyCharacter *c, const char *id) {
    if (!c || !id) return -1;
    for (uint32_t i = 0; i < c->parts.len; ++i)
        if (!strncmp(c->parts.data[i].id, id, KLY_CHAR_PART_ID_MAX)) return (int32_t)i;
    return -1;
}

int32_t kly_char_find_wear(const KlyCharacter *c, const char *id) {
    if (!c || !id) return -1;
    for (uint32_t i = 0; i < c->wear.len; ++i)
        if (!strncmp(c->wear.data[i].id, id, KLY_CHAR_WEAR_ID_MAX)) return (int32_t)i;
    return -1;
}

bool kly_char_add_part(KlyCharacter *c, const KlyCharLibrary *lib, const char *id) {
    const KlyCharPartDesc *d = kly_char_library_find_part(lib, id);
    if (!c || !d || kly_char_find_part(c, id) >= 0) return false;
    for (uint32_t i = 0; i < c->parts.len;) {
        if (kly_char_library_conflict(lib, id, c->parts.data[i].id)) kly_vec_remove_at(&c->parts, i);
        else i++;
    }
    for (uint32_t i = 0; i < c->wear.len;) {
        if (kly_char_library_conflict(lib, id, c->wear.data[i].id)) kly_vec_remove_at(&c->wear, i);
        else i++;
    }
    for (uint32_t i = 0; i < c->garments.len;) {
        if (kly_char_library_conflict_garment(lib, id, (KlyCharGarmentKind)c->garments.data[i].kind)) kly_vec_remove_at(&c->garments, i);
        else i++;
    }
    KlyCharPart p = { .color = KLY_CHAR_PART_COLOR_DEFAULT };
    if (d->has_color) p.color = d->color;
    memcpy(p.id, d->id, sizeof p.id);
    for (uint32_t k = 0; k < d->param_count; ++k) p.params[k] = d->params[k].def;
    kly_vec_push(&c->parts, p);
    return true;
}

bool kly_char_add_wear(KlyCharacter *c, const KlyCharLibrary *lib, const char *id) {
    const KlyCharWearDesc *d = kly_char_library_find_wear(lib, id);
    if (!c || !d || kly_char_find_wear(c, id) >= 0) return false;
    for (uint32_t i = 0; i < c->parts.len;) {
        if (kly_char_library_conflict(lib, c->parts.data[i].id, id)) kly_vec_remove_at(&c->parts, i);
        else i++;
    }
    KlyCharWear w = { .tint = { 1, 1, 1 } };
    memcpy(w.id, d->id, sizeof w.id);
    kly_vec_push(&c->wear, w);
    return true;
}

bool kly_char_remove_part(KlyCharacter *c, const char *id) {
    int32_t at = kly_char_find_part(c, id);
    if (at < 0) return false;
    kly_vec_remove_at(&c->parts, (uint32_t)at);
    return true;
}

bool kly_char_remove_wear(KlyCharacter *c, const char *id) {
    int32_t at = kly_char_find_wear(c, id);
    if (at < 0) return false;
    kly_vec_remove_at(&c->wear, (uint32_t)at);
    return true;
}
