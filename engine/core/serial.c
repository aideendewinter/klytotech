#include "kly/serial.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static void warn(const KlySerialCtx *ctx, const char *fmt, const char *a, const char *b) {
    if (ctx->warnings) {
        kly_sb_appendf(ctx->warnings, fmt, a, b);
        kly_sb_append_char(ctx->warnings, '\n');
    }
}

static bool field_skipped(const KlySerialCtx *ctx, const KlyFieldDesc *f) {
    return (ctx->skip_transient && f->transient) || (ctx->skip_editor_only && f->editor_only);
}

/* Math types: component count and component type. */
static bool math_shape(KlyTypeId t, uint32_t *n, KlyTypeId *comp) {
    switch (t) {
    case KLY_TYPE_VEC2: *n = 2; *comp = KLY_TYPE_F32; return true;
    case KLY_TYPE_VEC3: *n = 3; *comp = KLY_TYPE_F32; return true;
    case KLY_TYPE_VEC4: case KLY_TYPE_QUAT: *n = 4; *comp = KLY_TYPE_F32; return true;
    case KLY_TYPE_IVEC3: *n = 3; *comp = KLY_TYPE_I32; return true;
    case KLY_TYPE_DVEC3: *n = 3; *comp = KLY_TYPE_F64; return true;
    default: return false;
    }
}

static bool is_scalar(const KlyTypeDesc *d) {
    if (d->kind == KLY_KIND_ENUM || d->kind == KLY_KIND_BITMASK) return true;
    uint32_t n;
    KlyTypeId c;
    return d->kind == KLY_KIND_PRIMITIVE && !math_shape(d->id, &n, &c) && d->id != KLY_TYPE_NONE;
}

static uint64_t remap(const KlySerialCtx *ctx, uint64_t e) {
    return ctx->remap_entity ? ctx->remap_entity(ctx->remap_user, e) : e;
}

static bool values_equal(const KlySerialCtx *ctx, const KlyTypeDesc *d, const void *a, const void *b, uint32_t count) {
    for (uint32_t k = 0; k < count; ++k)
        if (!kly_value_equal(ctx->types, d->id, (const unsigned char *)a + (size_t)k * d->size,
                             (const unsigned char *)b + (size_t)k * d->size))
            return false;
    return true;
}

/* ================= text ================= */

static KlyKdlValue float_value(float f) {
    /* Shortest text for the float, so 0.1f is written as 0.1. */
    char buf[48];
    kly_format_float(f, buf, sizeof buf);
    if (buf[0] == '#') return kly_kdl_float((double)f);
    return kly_kdl_float(strtod(buf, NULL));
}

static KlyKdlValue scalar_to_kdl(const KlySerialCtx *ctx, KlyKdlDoc *doc, const KlyTypeDesc *d, const void *p) {
    if (d->kind == KLY_KIND_ENUM) {
        int64_t v = kly_prim_get_i64(d->underlying, p);
        const char *name = kly_enum_name(d, v);
        return name ? kly_kdl_str(doc, name) : kly_kdl_int(v);
    }
    if (d->kind == KLY_KIND_BITMASK) {
        uint64_t bits = (uint64_t)kly_prim_get_i64(d->underlying, p);
        KlyStrBuf sb = { 0 };
        kly_sb_append(&sb, KLY_STR(""));
        for (uint32_t i = 0; i < d->constant_count; ++i) {
            uint64_t c = (uint64_t)d->constants[i].value;
            if (c && (bits & c) == c) {
                if (sb.len) kly_sb_append_char(&sb, '|');
                kly_sb_append_c(&sb, d->constants[i].name);
                bits &= ~c;
            }
        }
        KlyKdlValue v = bits ? kly_kdl_uint((uint64_t)kly_prim_get_i64(d->underlying, p)) : kly_kdl_str(doc, sb.data);
        kly_sb_free(&sb);
        return v;
    }
    switch (d->id) {
    case KLY_TYPE_BOOL: return kly_kdl_bool(*(const bool *)p);
    case KLY_TYPE_F32: return float_value(*(const float *)p);
    case KLY_TYPE_F64: return kly_kdl_float(*(const double *)p);
    case KLY_TYPE_U64: case KLY_TYPE_ASSET: return kly_kdl_uint(*(const uint64_t *)p);
    case KLY_TYPE_ENTITY: return kly_kdl_uint(remap(ctx, *(const uint64_t *)p));
    case KLY_TYPE_STRING: {
        const char *s = *(char *const *)p;
        return kly_kdl_str(doc, s ? s : "");
    }
    default: return kly_kdl_int(kly_prim_get_i64(d->id, p));
    }
}

static bool kdl_to_scalar(const KlySerialCtx *ctx, const KlyTypeDesc *d, const KlyKdlValue *v, void *p,
                          const char *path) {
    if (d->kind == KLY_KIND_ENUM || d->kind == KLY_KIND_BITMASK) {
        if (v->type == KLY_KDL_INT) {
            kly_prim_set_i64(d->underlying, p, v->i);
            return true;
        }
        if (v->type != KLY_KDL_STRING) return false;
        if (d->kind == KLY_KIND_ENUM) {
            int64_t val;
            if (!kly_enum_value(d, kly_str(v->s), &val)) {
                warn(ctx, "%s: unknown constant '%s'", path, v->s);
                return true;
            }
            kly_prim_set_i64(d->underlying, p, val);
            return true;
        }
        int64_t bits = 0;
        const char *s = v->s;
        while (*s) {
            const char *bar = strchr(s, '|');
            size_t len = bar ? (size_t)(bar - s) : strlen(s);
            int64_t c;
            if (len && kly_enum_value(d, (KlyStr){ s, len }, &c)) bits |= c;
            else if (len) warn(ctx, "%s: unknown flag in '%s'", path, v->s);
            s += len + (bar ? 1 : 0);
        }
        kly_prim_set_i64(d->underlying, p, bits);
        return true;
    }
    switch (d->id) {
    case KLY_TYPE_BOOL:
        if (v->type != KLY_KDL_BOOL) return false;
        *(bool *)p = v->b;
        return true;
    case KLY_TYPE_STRING: {
        if (v->type != KLY_KDL_STRING && v->type != KLY_KDL_NULL) return false;
        char **sp = (char **)p;
        kly_free(*sp);
        *sp = v->type == KLY_KDL_STRING ? kly_strdup(v->s) : NULL;
        return true;
    }
    case KLY_TYPE_F32: case KLY_TYPE_F64:
        if (!kly_kdl_is_number(v)) return false;
        kly_prim_set_f64(d->id, p, kly_kdl_as_float(v, 0));
        return true;
    case KLY_TYPE_U64: case KLY_TYPE_ASSET:
        if (v->type != KLY_KDL_INT) return false;
        *(uint64_t *)p = (uint64_t)v->i;
        return true;
    case KLY_TYPE_ENTITY:
        if (v->type != KLY_KDL_INT) return false;
        *(uint64_t *)p = remap(ctx, (uint64_t)v->i);
        return true;
    default:
        if (v->type == KLY_KDL_INT) kly_prim_set_i64(d->id, p, v->i);
        else if (v->type == KLY_KDL_FLOAT) kly_prim_set_f64(d->id, p, v->f);
        else if (v->type == KLY_KDL_BOOL) kly_prim_set_i64(d->id, p, v->b);
        else return false;
        return true;
    }
}

static void write_math_args(KlyKdlDoc *doc, KlyKdlNode *n, KlyTypeId t, const void *p) {
    uint32_t count;
    KlyTypeId comp;
    math_shape(t, &count, &comp);
    for (uint32_t i = 0; i < count; ++i) {
        if (comp == KLY_TYPE_F32) kly_kdl_arg(doc, n, float_value(((const float *)p)[i]));
        else if (comp == KLY_TYPE_F64) kly_kdl_arg(doc, n, kly_kdl_float(((const double *)p)[i]));
        else kly_kdl_arg(doc, n, kly_kdl_int(((const int32_t *)p)[i]));
    }
}

static bool read_math_args(const KlyKdlNode *n, KlyTypeId t, void *p, uint32_t first_arg) {
    uint32_t count;
    KlyTypeId comp;
    math_shape(t, &count, &comp);
    for (uint32_t i = 0; i < count; ++i) {
        const KlyKdlValue *v = kly_kdl_get_arg(n, first_arg + i);
        if (!kly_kdl_is_number(v)) return false;
        if (comp == KLY_TYPE_F32) ((float *)p)[i] = (float)kly_kdl_as_float(v, 0);
        else if (comp == KLY_TYPE_F64) ((double *)p)[i] = kly_kdl_as_float(v, 0);
        else ((int32_t *)p)[i] = (int32_t)kly_kdl_as_int(v, 0);
    }
    return true;
}

static uint32_t write_into(const KlySerialCtx *ctx, const KlyTypeDesc *d, const void *p, const void *base,
                           KlyKdlDoc *doc, KlyKdlNode *node);

/* Writes `count` consecutive elements of d as the contents of node. */
static void write_elements(const KlySerialCtx *ctx, const KlyTypeDesc *d, const void *p, uint32_t count,
                           KlyKdlDoc *doc, KlyKdlNode *node) {
    for (uint32_t k = 0; k < count; ++k) {
        const void *ep = (const unsigned char *)p + (size_t)k * d->size;
        if (is_scalar(d)) {
            kly_kdl_arg(doc, node, scalar_to_kdl(ctx, doc, d, ep));
        } else {
            KlyKdlNode *item = kly_kdl_add(doc, node, "-");
            write_into(ctx, d, ep, NULL, doc, item);
        }
    }
}

static bool is_text(const KlyFieldDesc *f) {
    return f->text && f->count > 1 && f->type_desc && (f->type_desc->id == KLY_TYPE_U8 || f->type_desc->id == KLY_TYPE_I8);
}

static uint32_t write_field(const KlySerialCtx *ctx, const KlyFieldDesc *f, const void *p, const void *base,
                            KlyKdlDoc *doc, KlyKdlNode *node) {
    const KlyTypeDesc *d = f->type_desc;
    uint32_t n;
    KlyTypeId comp;
    if (is_text(f)) {
        char *s = kly_alloc(f->count + 1);
        size_t len = 0;
        while (len < f->count && ((const char *)p)[len]) len++;
        memcpy(s, p, len);
        s[len] = 0;
        kly_kdl_prop(doc, node, f->name, kly_kdl_str(doc, s));
        kly_free(s);
        return 1;
    }
    if (f->count == 1 && is_scalar(d)) {
        kly_kdl_prop(doc, node, f->name, scalar_to_kdl(ctx, doc, d, p));
        return 1;
    }
    KlyKdlNode *child = kly_kdl_add(doc, node, f->name);
    if (f->count == 1 && d->kind == KLY_KIND_PRIMITIVE && math_shape(d->id, &n, &comp)) {
        write_math_args(doc, child, d->id, p);
    } else if (f->count == 1 && d->kind == KLY_KIND_STRUCT) {
        write_into(ctx, d, p, base, doc, child);
    } else if (f->count == 1 && d->kind == KLY_KIND_VECTOR) {
        const KlyVecRaw *v = p;
        write_elements(ctx, d->elem_desc, v->data, v->len, doc, child);
    } else {
        write_elements(ctx, d, p, f->count, doc, child);
    }
    return 1;
}

static uint32_t write_into(const KlySerialCtx *ctx, const KlyTypeDesc *d, const void *p, const void *base,
                           KlyKdlDoc *doc, KlyKdlNode *node) {
    uint32_t n;
    KlyTypeId comp;
    if (d->kind == KLY_KIND_STRUCT) {
        uint32_t written = 0;
        for (uint32_t i = 0; i < d->field_count; ++i) {
            const KlyFieldDesc *f = &d->fields[i];
            if (field_skipped(ctx, f)) continue;
            const void *fp = (const unsigned char *)p + f->offset;
            const void *fb = base ? (const unsigned char *)base + f->offset : NULL;
            if (fb && values_equal(ctx, f->type_desc, fp, fb, f->count)) continue;
            /* a hidden vector left empty (a script's timers) reads back
             * empty without being written: files stay as they were */
            if (!fb && f->hidden && f->count == 1 && f->type_desc->kind == KLY_KIND_VECTOR && !((const KlyVecRaw *)fp)->len)
                continue;
            written += write_field(ctx, f, fp, fb, doc, node);
        }
        return written;
    }
    if (base && values_equal(ctx, d, p, base, 1)) return 0;
    if (d->kind == KLY_KIND_VECTOR) {
        const KlyVecRaw *v = p;
        write_elements(ctx, d->elem_desc, v->data, v->len, doc, node);
    } else if (d->kind == KLY_KIND_PRIMITIVE && math_shape(d->id, &n, &comp)) {
        write_math_args(doc, node, d->id, p);
    } else {
        kly_kdl_arg(doc, node, scalar_to_kdl(ctx, doc, d, p));
    }
    return 1;
}

uint32_t kly_serial_write_kdl(const KlySerialCtx *ctx, KlyTypeId type, const void *value, const void *baseline,
                              KlyKdlDoc *doc, KlyKdlNode *node) {
    return write_into(ctx, kly_types_get(ctx->types, type), value, baseline, doc, node);
}

static bool read_into(const KlySerialCtx *ctx, const KlyTypeDesc *d, void *p, const KlyKdlNode *node,
                      const char *path);

/* Reads elements (args for scalars, "-" children otherwise) into a buffer of
 * `cap` initialised slots, or grows the vector when vec != NULL. */
static bool read_elements(const KlySerialCtx *ctx, const KlyTypeDesc *d, void *p, uint32_t cap, KlyVecRaw *vec,
                          const KlyKdlNode *node, const char *path) {
    uint32_t count = is_scalar(d) ? node->arg_count : node->child_count;
    if (vec) {
        kly_value_fini(ctx->types, d->id, vec->data, vec->len);
        vec->len = 0;
        if (count) kly_vec_grow_raw(vec, count, d->size ? d->size : 1);
        kly_value_init(ctx->types, d->id, vec->data, count);
        vec->len = count;
        p = vec->data;
        cap = count;
    } else if (count > cap) {
        warn(ctx, "%s: too many elements%s", path, "");
        count = cap;
    }
    bool ok = true;
    if (is_scalar(d)) {
        for (uint32_t k = 0; k < count; ++k)
            ok = kdl_to_scalar(ctx, d, kly_kdl_get_arg(node, k), (unsigned char *)p + (size_t)k * d->size, path) && ok;
    } else {
        uint32_t k = 0;
        kly_kdl_foreach_child(node, c) {
            if (k >= count) break;
            ok = read_into(ctx, d, (unsigned char *)p + (size_t)k * d->size, c, path) && ok;
            k++;
        }
    }
    return ok;
}

static bool read_field(const KlySerialCtx *ctx, const KlyFieldDesc *f, void *p, const KlyKdlNode *node,
                       const char *path) {
    const KlyTypeDesc *d = f->type_desc;
    char sub[256];
    snprintf(sub, sizeof sub, "%s.%s", path, f->name);
    if (is_text(f)) {
        const KlyKdlValue *v = kly_kdl_get_prop(node, f->name);
        if (!v) return true;
        if (v->type != KLY_KDL_STRING) {
            warn(ctx, "%s: expected a string%s", sub, "");
            return false;
        }
        size_t len = strlen(v->s);
        if (len >= f->count) {
            warn(ctx, "%s: text too long, cut%s", sub, "");
            len = f->count - 1;
        }
        memset(p, 0, f->count);
        memcpy(p, v->s, len);
        return true;
    }
    if (f->count == 1 && is_scalar(d)) {
        const KlyKdlValue *v = kly_kdl_get_prop(node, f->name);
        if (!v) return true;
        if (!kdl_to_scalar(ctx, d, v, p, sub)) {
            warn(ctx, "%s: wrong value type for %s", sub, d->name);
            return false;
        }
        return true;
    }
    const KlyKdlNode *child = kly_kdl_child(node, f->name);
    if (!child) return true;
    uint32_t n;
    KlyTypeId comp;
    if (f->count == 1 && d->kind == KLY_KIND_PRIMITIVE && math_shape(d->id, &n, &comp)) {
        if (!read_math_args(child, d->id, p, 0)) {
            warn(ctx, "%s: expected %s components", sub, d->name);
            return false;
        }
        return true;
    }
    if (f->count == 1 && d->kind == KLY_KIND_STRUCT) return read_into(ctx, d, p, child, sub);
    if (f->count == 1 && d->kind == KLY_KIND_VECTOR) return read_elements(ctx, d->elem_desc, NULL, 0, p, child, sub);
    return read_elements(ctx, d, p, f->count, NULL, child, sub);
}

static bool read_into(const KlySerialCtx *ctx, const KlyTypeDesc *d, void *p, const KlyKdlNode *node,
                      const char *path) {
    uint32_t n;
    KlyTypeId comp;
    if (d->kind == KLY_KIND_STRUCT) {
        bool ok = true;
        for (uint32_t i = 0; i < d->field_count; ++i)
            ok = read_field(ctx, &d->fields[i], (unsigned char *)p + d->fields[i].offset, node, path) && ok;
        if (ctx->warnings) {
            for (const KlyKdlEntry *e = node->entries; e; e = e->next) {
                if (!e->key) continue;
                bool known = false;
                for (uint32_t i = 0; i < d->field_count && !known; ++i) known = strcmp(d->fields[i].name, e->key) == 0;
                if (!known) warn(ctx, "%s: unknown field '%s' ignored", path, e->key);
            }
            kly_kdl_foreach_child(node, c) {
                bool known = false;
                for (uint32_t i = 0; i < d->field_count && !known; ++i) known = strcmp(d->fields[i].name, c->name) == 0;
                if (!known) warn(ctx, "%s: unknown field '%s' ignored", path, c->name);
            }
        }
        return ok;
    }
    if (d->kind == KLY_KIND_VECTOR) return read_elements(ctx, d->elem_desc, NULL, 0, p, node, path);
    if (d->kind == KLY_KIND_PRIMITIVE && math_shape(d->id, &n, &comp)) return read_math_args(node, d->id, p, 0);
    const KlyKdlValue *v = kly_kdl_get_arg(node, 0);
    return v ? kdl_to_scalar(ctx, d, v, p, path) : true;
}

bool kly_serial_read_kdl(const KlySerialCtx *ctx, KlyTypeId type, void *value, const KlyKdlNode *node) {
    const KlyTypeDesc *d = kly_types_get(ctx->types, type);
    return read_into(ctx, d, value, node, d->name);
}

/* ================= binary stream ================= */

void kly_bin_free(KlyBinWriter *w) { kly_vec_free(&w->bytes); }

void kly_bin_bytes(KlyBinWriter *w, const void *data, size_t n) {
    if (!n) return;
    kly_vec_reserve(&w->bytes, w->bytes.len + (uint32_t)n);
    memcpy(w->bytes.data + w->bytes.len, data, n);
    w->bytes.len += (uint32_t)n;
}

void kly_bin_u8(KlyBinWriter *w, uint8_t v) { kly_vec_push(&w->bytes, v); }

void kly_bin_varu(KlyBinWriter *w, uint64_t v) {
    do {
        uint8_t b = v & 0x7f;
        v >>= 7;
        if (v) b |= 0x80;
        kly_bin_u8(w, b);
    } while (v);
}

void kly_bin_vari(KlyBinWriter *w, int64_t v) { kly_bin_varu(w, ((uint64_t)v << 1) ^ (uint64_t)(v >> 63)); }

void kly_bin_u32(KlyBinWriter *w, uint32_t v) {
    uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    kly_bin_bytes(w, b, 4);
}

void kly_bin_u64(KlyBinWriter *w, uint64_t v) {
    kly_bin_u32(w, (uint32_t)v);
    kly_bin_u32(w, (uint32_t)(v >> 32));
}

void kly_bin_f32(KlyBinWriter *w, float v) {
    uint32_t u;
    memcpy(&u, &v, 4);
    kly_bin_u32(w, u);
}

void kly_bin_f64(KlyBinWriter *w, double v) {
    uint64_t u;
    memcpy(&u, &v, 8);
    kly_bin_u64(w, u);
}

void kly_bin_str(KlyBinWriter *w, const char *s) {
    size_t n = s ? strlen(s) : 0;
    kly_bin_varu(w, n);
    kly_bin_bytes(w, s, n);
}

uint32_t kly_bin_reserve_u32(KlyBinWriter *w) {
    uint32_t off = w->bytes.len;
    kly_bin_u32(w, 0);
    return off;
}

void kly_bin_patch_u32(KlyBinWriter *w, uint32_t off, uint32_t v) {
    uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    memcpy(w->bytes.data + off, b, 4);
}

static bool need(KlyBinReader *r, size_t n) {
    if (r->failed || (size_t)(r->end - r->p) < n) {
        r->failed = true;
        return false;
    }
    return true;
}

uint8_t kly_bin_read_u8(KlyBinReader *r) { return need(r, 1) ? *r->p++ : 0; }

uint64_t kly_bin_read_varu(KlyBinReader *r) {
    uint64_t v = 0;
    for (int shift = 0; shift < 64; shift += 7) {
        if (!need(r, 1)) return 0;
        uint8_t b = *r->p++;
        v |= (uint64_t)(b & 0x7f) << shift;
        if (!(b & 0x80)) return v;
    }
    r->failed = true;
    return 0;
}

int64_t kly_bin_read_vari(KlyBinReader *r) {
    uint64_t u = kly_bin_read_varu(r);
    return (int64_t)(u >> 1) ^ -(int64_t)(u & 1);
}

uint32_t kly_bin_read_u32(KlyBinReader *r) {
    if (!need(r, 4)) return 0;
    uint32_t v = (uint32_t)r->p[0] | ((uint32_t)r->p[1] << 8) | ((uint32_t)r->p[2] << 16) | ((uint32_t)r->p[3] << 24);
    r->p += 4;
    return v;
}

uint64_t kly_bin_read_u64(KlyBinReader *r) {
    uint64_t lo = kly_bin_read_u32(r);
    return lo | ((uint64_t)kly_bin_read_u32(r) << 32);
}

float kly_bin_read_f32(KlyBinReader *r) {
    uint32_t u = kly_bin_read_u32(r);
    float f;
    memcpy(&f, &u, 4);
    return f;
}

double kly_bin_read_f64(KlyBinReader *r) {
    uint64_t u = kly_bin_read_u64(r);
    double d;
    memcpy(&d, &u, 8);
    return d;
}

const void *kly_bin_read_bytes(KlyBinReader *r, size_t n) {
    if (!need(r, n)) return NULL;
    const void *p = r->p;
    r->p += n;
    return p;
}

KlyStr kly_bin_read_str(KlyBinReader *r) {
    uint64_t n = kly_bin_read_varu(r);
    const char *p = kly_bin_read_bytes(r, (size_t)n);
    return p ? (KlyStr){ p, (size_t)n } : (KlyStr){ "", 0 };
}

/* ================= reflected binary ================= */

enum {
    TAG_BOOL = 1, TAG_INT, TAG_UINT, TAG_F32, TAG_F64, TAG_STR, TAG_NAME, /* enum constant name */
    TAG_MATH, TAG_STRUCT, TAG_ARRAY, TAG_ENTITY,
};

static void bin_value(const KlySerialCtx *ctx, const KlyTypeDesc *d, const void *p, const void *base, KlyBinWriter *w);

static void bin_elements(const KlySerialCtx *ctx, const KlyTypeDesc *d, const void *p, uint32_t count, KlyBinWriter *w) {
    kly_bin_u8(w, TAG_ARRAY);
    kly_bin_varu(w, count);
    for (uint32_t k = 0; k < count; ++k) bin_value(ctx, d, (const unsigned char *)p + (size_t)k * d->size, NULL, w);
}

static uint32_t bin_struct_fields(const KlySerialCtx *ctx, const KlyTypeDesc *d, const void *p, const void *base,
                                  KlyBinWriter *w) {
    uint32_t count_at = kly_bin_reserve_u32(w);
    uint32_t written = 0;
    for (uint32_t i = 0; i < d->field_count; ++i) {
        const KlyFieldDesc *f = &d->fields[i];
        if (field_skipped(ctx, f)) continue;
        const void *fp = (const unsigned char *)p + f->offset;
        const void *fb = base ? (const unsigned char *)base + f->offset : NULL;
        if (fb && values_equal(ctx, f->type_desc, fp, fb, f->count)) continue;
        kly_bin_str(w, f->name);
        if (f->count == 1) bin_value(ctx, f->type_desc, fp, fb, w);
        else bin_elements(ctx, f->type_desc, fp, f->count, w);
        written++;
    }
    kly_bin_patch_u32(w, count_at, written);
    return written;
}

static void bin_value(const KlySerialCtx *ctx, const KlyTypeDesc *d, const void *p, const void *base, KlyBinWriter *w) {
    uint32_t n;
    KlyTypeId comp;
    if (d->kind == KLY_KIND_STRUCT) {
        kly_bin_u8(w, TAG_STRUCT);
        bin_struct_fields(ctx, d, p, base, w);
        return;
    }
    if (d->kind == KLY_KIND_VECTOR) {
        const KlyVecRaw *v = p;
        bin_elements(ctx, d->elem_desc, v->data, v->len, w);
        return;
    }
    if (d->kind == KLY_KIND_ENUM) {
        const char *name = kly_enum_name(d, kly_prim_get_i64(d->underlying, p));
        if (name) {
            kly_bin_u8(w, TAG_NAME);
            kly_bin_str(w, name);
        } else {
            kly_bin_u8(w, TAG_INT);
            kly_bin_vari(w, kly_prim_get_i64(d->underlying, p));
        }
        return;
    }
    if (d->kind == KLY_KIND_BITMASK) {
        kly_bin_u8(w, TAG_UINT);
        kly_bin_varu(w, (uint64_t)kly_prim_get_i64(d->underlying, p));
        return;
    }
    if (math_shape(d->id, &n, &comp)) {
        kly_bin_u8(w, TAG_MATH);
        kly_bin_u8(w, (uint8_t)d->id);
        kly_bin_bytes(w, p, d->size);
        return;
    }
    switch (d->id) {
    case KLY_TYPE_BOOL: kly_bin_u8(w, TAG_BOOL); kly_bin_u8(w, *(const bool *)p); break;
    case KLY_TYPE_F32: kly_bin_u8(w, TAG_F32); kly_bin_f32(w, *(const float *)p); break;
    case KLY_TYPE_F64: kly_bin_u8(w, TAG_F64); kly_bin_f64(w, *(const double *)p); break;
    case KLY_TYPE_STRING: kly_bin_u8(w, TAG_STR); kly_bin_str(w, *(char *const *)p); break;
    case KLY_TYPE_ENTITY: kly_bin_u8(w, TAG_ENTITY); kly_bin_u64(w, remap(ctx, *(const uint64_t *)p)); break;
    case KLY_TYPE_U8: case KLY_TYPE_U16: case KLY_TYPE_U32: case KLY_TYPE_U64: case KLY_TYPE_ASSET:
        kly_bin_u8(w, TAG_UINT);
        kly_bin_varu(w, d->id == KLY_TYPE_U64 || d->id == KLY_TYPE_ASSET ? *(const uint64_t *)p : (uint64_t)kly_prim_get_i64(d->id, p));
        break;
    default: kly_bin_u8(w, TAG_INT); kly_bin_vari(w, kly_prim_get_i64(d->id, p)); break;
    }
}

uint32_t kly_serial_write_bin(const KlySerialCtx *ctx, KlyTypeId type, const void *value, const void *baseline,
                              KlyBinWriter *w) {
    const KlyTypeDesc *d = kly_types_get(ctx->types, type);
    if (d->kind == KLY_KIND_STRUCT) {
        kly_bin_u8(w, TAG_STRUCT);
        return bin_struct_fields(ctx, d, value, baseline, w);
    }
    bin_value(ctx, d, value, baseline, w);
    return 1;
}

/* Unknown data is skipped without a type, so its nesting comes from the
 * stream: bound it (real types nest a handful of levels). */
#define BIN_SKIP_MAX_DEPTH 128

static void bin_skip_at(KlyBinReader *r, uint8_t tag, uint32_t depth) {
    if (depth > BIN_SKIP_MAX_DEPTH) {
        r->failed = true;
        return;
    }
    switch (tag) {
    case TAG_BOOL: kly_bin_read_u8(r); break;
    case TAG_INT: kly_bin_read_vari(r); break;
    case TAG_UINT: kly_bin_read_varu(r); break;
    case TAG_F32: kly_bin_read_u32(r); break;
    case TAG_F64: case TAG_ENTITY: kly_bin_read_u64(r); break;
    case TAG_STR: case TAG_NAME: kly_bin_read_str(r); break;
    case TAG_MATH: {
        uint8_t t = kly_bin_read_u8(r);
        kly_bin_read_bytes(r, kly_prim_size(t));
        break;
    }
    case TAG_STRUCT: {
        uint32_t n = kly_bin_read_u32(r);
        for (uint32_t i = 0; i < n && !r->failed; ++i) {
            kly_bin_read_str(r);
            bin_skip_at(r, kly_bin_read_u8(r), depth + 1);
        }
        break;
    }
    case TAG_ARRAY: {
        uint64_t n = kly_bin_read_varu(r);
        for (uint64_t i = 0; i < n && !r->failed; ++i) bin_skip_at(r, kly_bin_read_u8(r), depth + 1);
        break;
    }
    default: r->failed = true; break;
    }
}

static void bin_skip(KlyBinReader *r, uint8_t tag) { bin_skip_at(r, tag, 0); }

static bool bin_read_value(const KlySerialCtx *ctx, const KlyTypeDesc *d, void *p, uint8_t tag, KlyBinReader *r,
                           const char *path);

static bool bin_read_array(const KlySerialCtx *ctx, const KlyTypeDesc *d, void *p, uint32_t cap, KlyVecRaw *vec,
                           KlyBinReader *r, const char *path) {
    uint64_t n = kly_bin_read_varu(r);
    if (r->failed || n > kly_bin_remaining(r)) {
        r->failed = true;
        return false;
    }
    if (vec) {
        kly_value_fini(ctx->types, d->id, vec->data, vec->len);
        vec->len = 0;
        if (n) kly_vec_grow_raw(vec, (uint32_t)n, d->size ? d->size : 1);
        kly_value_init(ctx->types, d->id, vec->data, (uint32_t)n);
        vec->len = (uint32_t)n;
        p = vec->data;
        cap = (uint32_t)n;
    }
    bool ok = true;
    for (uint64_t k = 0; k < n && !r->failed; ++k) {
        uint8_t et = kly_bin_read_u8(r);
        if (k < cap) ok = bin_read_value(ctx, d, (unsigned char *)p + (size_t)k * d->size, et, r, path) && ok;
        else bin_skip(r, et);
    }
    return ok && !r->failed;
}

static bool bin_read_struct(const KlySerialCtx *ctx, const KlyTypeDesc *d, void *p, KlyBinReader *r, const char *path) {
    uint32_t n = kly_bin_read_u32(r);
    bool ok = true;
    for (uint32_t i = 0; i < n && !r->failed; ++i) {
        KlyStr name = kly_bin_read_str(r);
        uint8_t tag = kly_bin_read_u8(r);
        const KlyFieldDesc *f = NULL;
        for (uint32_t k = 0; k < d->field_count && !f; ++k)
            if (kly_str_eq_c(name, d->fields[k].name)) f = &d->fields[k];
        if (!f) {
            if (ctx->warnings) kly_sb_appendf(ctx->warnings, "%s: unknown field '%.*s' ignored\n", path, KLY_STR_ARG(name));
            bin_skip(r, tag);
            continue;
        }
        char sub[256];
        snprintf(sub, sizeof sub, "%s.%s", path, f->name);
        void *fp = (unsigned char *)p + f->offset;
        if (f->count > 1) {
            if (tag == TAG_ARRAY) ok = bin_read_array(ctx, f->type_desc, fp, f->count, NULL, r, sub) && ok;
            else bin_skip(r, tag);
        } else {
            ok = bin_read_value(ctx, f->type_desc, fp, tag, r, sub) && ok;
        }
    }
    return ok && !r->failed;
}

static bool bin_read_value(const KlySerialCtx *ctx, const KlyTypeDesc *d, void *p, uint8_t tag, KlyBinReader *r,
                           const char *path) {
    uint32_t n;
    KlyTypeId comp;
    if (d->kind == KLY_KIND_STRUCT) {
        if (tag != TAG_STRUCT) goto mismatch;
        return bin_read_struct(ctx, d, p, r, path);
    }
    if (d->kind == KLY_KIND_VECTOR) {
        if (tag != TAG_ARRAY) goto mismatch;
        return bin_read_array(ctx, d->elem_desc, NULL, 0, p, r, path);
    }
    if (math_shape(d->id, &n, &comp)) {
        if (tag != TAG_MATH) goto mismatch;
        uint8_t t = kly_bin_read_u8(r);
        const void *bytes = kly_bin_read_bytes(r, kly_prim_size(t));
        if (!bytes) return false;
        if (t == d->id) memcpy(p, bytes, d->size);
        else if (ctx->warnings) {
            const KlyTypeDesc *st = kly_types_get(ctx->types, t);
            kly_sb_appendf(ctx->warnings, "%s: stored %s, expected %s\n", path, st ? st->name : "?", d->name);
        }
        return true;
    }
    KlyTypeId prim = d->kind == KLY_KIND_PRIMITIVE ? d->id : d->underlying;
    switch (tag) {
    case TAG_NAME: {
        KlyStr name = kly_bin_read_str(r);
        int64_t v;
        if (d->kind == KLY_KIND_ENUM && kly_enum_value(d, name, &v)) kly_prim_set_i64(prim, p, v);
        else if (ctx->warnings) kly_sb_appendf(ctx->warnings, "%s: unknown constant '%.*s'\n", path, KLY_STR_ARG(name));
        return true;
    }
    case TAG_STR: {
        KlyStr s = kly_bin_read_str(r);
        if (prim != KLY_TYPE_STRING) goto mismatch_consumed;
        char **sp = p;
        kly_free(*sp);
        *sp = kly_strndup(s.ptr, s.len);
        return !r->failed;
    }
    case TAG_BOOL: {
        uint8_t b = kly_bin_read_u8(r);
        if (!kly_prim_is_numeric(prim)) goto mismatch_consumed;
        kly_prim_set_i64(prim, p, b);
        return true;
    }
    case TAG_INT: {
        int64_t v = kly_bin_read_vari(r);
        if (!kly_prim_is_numeric(prim)) goto mismatch_consumed;
        kly_prim_set_i64(prim, p, v);
        return true;
    }
    case TAG_UINT: {
        uint64_t v = kly_bin_read_varu(r);
        if (prim == KLY_TYPE_U64 || prim == KLY_TYPE_ASSET || prim == KLY_TYPE_ENTITY) *(uint64_t *)p = v;
        else if (kly_prim_is_numeric(prim)) kly_prim_set_i64(prim, p, (int64_t)v);
        else goto mismatch_consumed;
        return true;
    }
    case TAG_F32: case TAG_F64: {
        double v = tag == TAG_F32 ? kly_bin_read_f32(r) : kly_bin_read_f64(r);
        if (!kly_prim_is_numeric(prim)) goto mismatch_consumed;
        kly_prim_set_f64(prim, p, v);
        return true;
    }
    case TAG_ENTITY: {
        uint64_t v = kly_bin_read_u64(r);
        if (prim != KLY_TYPE_ENTITY && prim != KLY_TYPE_U64) goto mismatch_consumed;
        *(uint64_t *)p = remap(ctx, v);
        return true;
    }
    default: break;
    }
mismatch:
    bin_skip(r, tag);
mismatch_consumed:
    warn(ctx, "%s: stored value doesn't fit %s, keeping default", path, d->name);
    return !r->failed;
}

bool kly_serial_read_bin(const KlySerialCtx *ctx, KlyTypeId type, void *value, KlyBinReader *r) {
    const KlyTypeDesc *d = kly_types_get(ctx->types, type);
    uint8_t tag = kly_bin_read_u8(r);
    return bin_read_value(ctx, d, value, tag, r, d->name) && !r->failed;
}
