#include "kly/reflect.h"
#include "kly/log.h"

#include <stdio.h>
#include <stdlib.h>

/* Every registration produces an immutable snapshot that stays alive until
 * the registry is destroyed, so descriptors captured by fields (or by data
 * migrating across a hot reload) never dangle. */
typedef struct Snapshot {
    KlyTypeDesc desc;
    KlyFieldDesc *fields;
    KlyEnumConst *constants;
    KlyArena strings;
    struct Snapshot *older;
} Snapshot;

typedef struct Entry {
    Snapshot *current;
} Entry;

struct KlyTypeRegistry {
    KlyVec(Entry) entries; /* index = type id */
    KlyMap by_name;        /* name hash -> id */
};

static const struct {
    const char *name;
    uint32_t size, align;
} g_builtins[KLY_TYPE_BUILTIN_COUNT] = {
    [KLY_TYPE_NONE] = { "none", 0, 1 },
    [KLY_TYPE_BOOL] = { "bool", 1, 1 },
    [KLY_TYPE_I8] = { "i8", 1, 1 },
    [KLY_TYPE_U8] = { "u8", 1, 1 },
    [KLY_TYPE_I16] = { "i16", 2, 2 },
    [KLY_TYPE_U16] = { "u16", 2, 2 },
    [KLY_TYPE_I32] = { "i32", 4, 4 },
    [KLY_TYPE_U32] = { "u32", 4, 4 },
    [KLY_TYPE_I64] = { "i64", 8, 8 },
    [KLY_TYPE_U64] = { "u64", 8, 8 },
    [KLY_TYPE_F32] = { "f32", 4, 4 },
    [KLY_TYPE_F64] = { "f64", 8, 8 },
    [KLY_TYPE_STRING] = { "string", sizeof(char *), _Alignof(char *) },
    [KLY_TYPE_VEC2] = { "vec2", 8, 4 },
    [KLY_TYPE_VEC3] = { "vec3", 12, 4 },
    [KLY_TYPE_VEC4] = { "vec4", 16, 4 },
    [KLY_TYPE_QUAT] = { "quat", 16, 4 },
    [KLY_TYPE_IVEC3] = { "ivec3", 12, 4 },
    [KLY_TYPE_DVEC3] = { "dvec3", 24, 8 },
    [KLY_TYPE_ENTITY] = { "entity", 8, 8 },
    [KLY_TYPE_ASSET] = { "asset", 8, 8 },
};

/* C spellings accepted in field type names, mapped to builtins. */
static const struct {
    const char *c_name;
    KlyTypeId id;
} g_aliases[] = {
    { "bool", KLY_TYPE_BOOL },       { "int8_t", KLY_TYPE_I8 },      { "uint8_t", KLY_TYPE_U8 },
    { "int16_t", KLY_TYPE_I16 },     { "uint16_t", KLY_TYPE_U16 },   { "int32_t", KLY_TYPE_I32 },
    { "int", KLY_TYPE_I32 },         { "uint32_t", KLY_TYPE_U32 },   { "int64_t", KLY_TYPE_I64 },
    { "uint64_t", KLY_TYPE_U64 },    { "float", KLY_TYPE_F32 },      { "double", KLY_TYPE_F64 },
    { "char*", KLY_TYPE_STRING },    { "KlyString", KLY_TYPE_STRING }, { "KlyVec2", KLY_TYPE_VEC2 },
    { "KlyVec3", KLY_TYPE_VEC3 },    { "KlyVec4", KLY_TYPE_VEC4 },   { "KlyQuat", KLY_TYPE_QUAT },
    { "KlyIVec3", KLY_TYPE_IVEC3 },  { "KlyDVec3", KLY_TYPE_DVEC3 }, { "KlyEntity", KLY_TYPE_ENTITY },
    { "KlyAssetRef", KLY_TYPE_ASSET },
};

static uint64_t name_key(KlyStr s) { return kly_hash_bytes(s.ptr, s.len, 0x7e7e); }

static Snapshot *snapshot_new(void) {
    Snapshot *s = KLY_NEW(Snapshot);
    kly_arena_init(&s->strings, 1024);
    return s;
}

static void snapshot_free_chain(Snapshot *s) {
    while (s) {
        Snapshot *older = s->older;
        kly_free(s->fields);
        kly_free(s->constants);
        kly_arena_free(&s->strings);
        kly_free(s);
        s = older;
    }
}

static const char *snap_str(Snapshot *s, const char *str) {
    return str ? kly_arena_strdup(&s->strings, kly_str(str)) : NULL;
}

static KlyTypeId add_entry(KlyTypeRegistry *reg, Snapshot *s) {
    KlyTypeId id = reg->entries.len;
    s->desc.id = id;
    kly_vec_push(&reg->entries, (Entry){ s });
    kly_map_set(&reg->by_name, name_key(kly_str(s->desc.name)), id);
    return id;
}

KlyTypeRegistry *kly_types_create(void) {
    KlyTypeRegistry *reg = KLY_NEW(KlyTypeRegistry);
    for (uint32_t i = 0; i < KLY_TYPE_BUILTIN_COUNT; ++i) {
        Snapshot *s = snapshot_new();
        s->desc.name = g_builtins[i].name;
        s->desc.kind = KLY_KIND_PRIMITIVE;
        s->desc.size = g_builtins[i].size;
        s->desc.align = g_builtins[i].align;
        s->desc.has_heap = i == KLY_TYPE_STRING;
        s->desc.layout_hash = kly_hash_combine(0xb17u, i);
        add_entry(reg, s);
    }
    return reg;
}

void kly_types_destroy(KlyTypeRegistry *reg) {
    if (!reg) return;
    for (uint32_t i = 0; i < reg->entries.len; ++i) snapshot_free_chain(reg->entries.data[i].current);
    kly_vec_free(&reg->entries);
    kly_map_free(&reg->by_name);
    kly_free(reg);
}

const KlyTypeDesc *kly_types_get(const KlyTypeRegistry *reg, KlyTypeId id) {
    return id < reg->entries.len ? &reg->entries.data[id].current->desc : NULL;
}

const KlyTypeDesc *kly_types_previous(const KlyTypeRegistry *reg, KlyTypeId id) {
    if (id >= reg->entries.len) return NULL;
    Snapshot *older = reg->entries.data[id].current->older;
    return older ? &older->desc : NULL;
}

uint32_t kly_types_count(const KlyTypeRegistry *reg) { return reg->entries.len; }

static KlyTypeId find_str(const KlyTypeRegistry *reg, KlyStr name) {
    uint64_t id;
    if (!kly_map_get(&reg->by_name, name_key(name), &id)) return 0;
    /* Guard against hash collisions. */
    return kly_str_eq_c(name, reg->entries.data[id].current->desc.name) ? (KlyTypeId)id : 0;
}

KlyTypeId kly_types_find(const KlyTypeRegistry *reg, const char *name) {
    return find_str(reg, kly_str(name));
}

/* Normalises a C type spelling: strips whitespace and "const". */
static void normalise_type_name(const char *in, char *out, size_t cap) {
    size_t n = 0;
    for (const char *p = in; *p && n + 1 < cap; ++p) {
        if (strncmp(p, "const", 5) == 0 && (p == in || p[-1] == ' ' || p[-1] == '(') &&
            (p[5] == ' ' || p[5] == '*' || p[5] == 0)) {
            p += 4;
            continue;
        }
        if (*p != ' ' && *p != '\t') out[n++] = *p;
    }
    out[n] = 0;
}

static KlyTypeId resolve_vector(KlyTypeRegistry *reg, const char *norm);

static KlyTypeId resolve_name(KlyTypeRegistry *reg, const char *type_name) {
    if (!type_name) return 0;
    char norm[128];
    normalise_type_name(type_name, norm, sizeof norm);
    for (size_t i = 0; i < KLY_ARRAY_COUNT(g_aliases); ++i)
        if (strcmp(norm, g_aliases[i].c_name) == 0) return g_aliases[i].id;
    if (strncmp(norm, "KlyVec(", 7) == 0) return resolve_vector(reg, norm);
    return find_str(reg, kly_str(norm));
}

static KlyTypeId resolve_vector(KlyTypeRegistry *reg, const char *norm) {
    size_t len = strlen(norm);
    if (len < 9 || norm[len - 1] != ')') return 0;
    char elem_name[128];
    snprintf(elem_name, sizeof elem_name, "%.*s", (int)(len - 8), norm + 7);
    KlyTypeId elem = resolve_name(reg, elem_name);
    if (!elem) return 0;
    /* Reuse the vector type unless its element type was re-registered. */
    KlyTypeId existing = find_str(reg, kly_str(norm));
    if (existing && kly_types_get(reg, existing)->elem_desc == kly_types_get(reg, elem))
        return existing;
    KlyTypeDesc d = { .name = norm, .kind = KLY_KIND_VECTOR, .size = sizeof(KlyVecRaw),
                      .align = _Alignof(KlyVecRaw), .elem_type = elem };
    return kly_types_register(reg, &d);
}

static uint64_t compute_layout_hash(const KlyTypeDesc *d) {
    uint64_t h = kly_hash_combine(d->kind, kly_hash_combine(d->size, d->align));
    for (uint32_t i = 0; i < d->field_count; ++i) {
        const KlyFieldDesc *f = &d->fields[i];
        h = kly_hash_combine(h, kly_hash_cstr(f->name));
        h = kly_hash_combine(h, f->type_desc ? f->type_desc->layout_hash : f->type);
        h = kly_hash_combine(h, ((uint64_t)f->offset << 32) | f->count);
    }
    for (uint32_t i = 0; i < d->constant_count; ++i)
        h = kly_hash_combine(h, kly_hash_combine(kly_hash_cstr(d->constants[i].name),
                                                 (uint64_t)d->constants[i].value));
    if (d->elem_desc) h = kly_hash_combine(h, d->elem_desc->layout_hash);
    return h;
}

KlyTypeId kly_types_register(KlyTypeRegistry *reg, const KlyTypeDesc *in) {
    KLY_CHECK(in && in->name);
    KlyTypeId prev_id = find_str(reg, kly_str(in->name));
    if (prev_id && prev_id < KLY_TYPE_BUILTIN_COUNT) {
        kly_log_error("type '%s' shadows a builtin", in->name);
        return 0;
    }
    Snapshot *s = snapshot_new();
    s->desc = *in;
    s->desc.name = snap_str(s, in->name);
    s->desc.elem_type_name = NULL;
    s->desc.has_heap = false;
    s->desc.needs_ctor = in->hooks.ctor != NULL;
    if (s->desc.kind == KLY_KIND_ENUM || s->desc.kind == KLY_KIND_BITMASK) {
        if (!s->desc.underlying) s->desc.underlying = KLY_TYPE_I32;
        s->desc.size = g_builtins[s->desc.underlying].size;
        s->desc.align = g_builtins[s->desc.underlying].align;
    }
    if (in->constant_count) {
        s->constants = kly_alloc(sizeof(KlyEnumConst) * in->constant_count);
        for (uint32_t i = 0; i < in->constant_count; ++i)
            s->constants[i] = (KlyEnumConst){ snap_str(s, in->constants[i].name), in->constants[i].value };
        s->desc.constants = s->constants;
    }
    bool ok = true;
    if (s->desc.kind == KLY_KIND_VECTOR) {
        KlyTypeId e = in->elem_type ? in->elem_type : resolve_name(reg, in->elem_type_name);
        if (!e) {
            kly_log_error("type '%s': unknown element type '%s'", in->name,
                          in->elem_type_name ? in->elem_type_name : "?");
            ok = false;
        } else {
            s->desc.elem_type = e;
            s->desc.elem_desc = kly_types_get(reg, e);
            s->desc.has_heap = true;
            s->desc.size = sizeof(KlyVecRaw);
            s->desc.align = _Alignof(KlyVecRaw);
        }
    }
    if (in->field_count) {
        s->fields = kly_alloc(sizeof(KlyFieldDesc) * in->field_count);
        for (uint32_t i = 0; i < in->field_count && ok; ++i) {
            KlyFieldDesc f = in->fields[i];
            f.name = snap_str(s, f.name);
            KlyTypeId t = f.type;
            if (!t) t = resolve_name(reg, f.type_name);
            if (t == KLY_TYPE_U64 && f.entity_ref) t = KLY_TYPE_ENTITY;
            if (t == KLY_TYPE_U64 && f.asset_ref) t = KLY_TYPE_ASSET;
            if (!t) {
                kly_log_error("type '%s': field '%s' has unknown type '%s'", in->name, f.name,
                              f.type_name ? f.type_name : "?");
                ok = false;
                break;
            }
            f.type = t;
            f.type_name = NULL;
            f.units = snap_str(s, f.units);
            f.asset_kind = snap_str(s, f.asset_kind);
            f.enum_names = snap_str(s, f.enum_names);
            f.display = snap_str(s, f.display);
            f.elem_type_name = NULL;
            if (f.count == 0) f.count = 1;
            f.type_desc = kly_types_get(reg, t);
            if (f.type_desc->has_heap) s->desc.has_heap = true;
            if (f.type_desc->needs_ctor) s->desc.needs_ctor = true;
            s->fields[i] = f;
        }
        s->desc.fields = s->fields;
    }
    if (!ok) {
        snapshot_free_chain(s);
        return 0;
    }
    s->desc.layout_hash = compute_layout_hash(&s->desc);
    if (prev_id) {
        Entry *e = &reg->entries.data[prev_id];
        s->desc.id = prev_id;
        s->older = e->current;
        e->current = s;
        return prev_id;
    }
    return add_entry(reg, s);
}

static bool desc_stale(const KlyTypeRegistry *reg, const KlyTypeDesc *d) {
    for (uint32_t i = 0; i < d->field_count; ++i)
        if (d->fields[i].type_desc && d->fields[i].type_desc != kly_types_get(reg, d->fields[i].type)) return true;
    return d->elem_desc && d->elem_desc != kly_types_get(reg, d->elem_type);
}

uint32_t kly_types_refresh(KlyTypeRegistry *reg) {
    uint32_t refreshed = 0;
    /* Nesting is acyclic, so each pass fixes at least one more level; the
     * bound only guards against a malformed self-referencing chain. */
    for (uint32_t pass = 0; pass <= reg->entries.len; ++pass) {
        bool changed = false;
        for (uint32_t i = KLY_TYPE_BUILTIN_COUNT; i < reg->entries.len; ++i) {
            const KlyTypeDesc *d = &reg->entries.data[i].current->desc;
            if (!desc_stale(reg, d)) continue;
            /* d stays alive (older snapshots are kept), so it can be the input. */
            KlyTypeDesc copy = *d;
            if (!kly_types_register(reg, &copy)) continue;
            refreshed++;
            changed = true;
        }
        if (!changed) return refreshed;
    }
    kly_log_warn("type refresh did not settle (self-referencing nested types?)");
    return refreshed;
}

uint64_t kly_types_registry_hash(const KlyTypeRegistry *reg) {
    uint64_t h = 0x5eed;
    for (uint32_t i = KLY_TYPE_BUILTIN_COUNT; i < reg->entries.len; ++i) {
        const KlyTypeDesc *d = &reg->entries.data[i].current->desc;
        h = kly_hash_combine(h, kly_hash_cstr(d->name));
        h = kly_hash_combine(h, d->layout_hash);
    }
    return h;
}

/* ---- primitives ---- */

uint32_t kly_prim_size(KlyTypeId t) { return t < KLY_TYPE_BUILTIN_COUNT ? g_builtins[t].size : 0; }

bool kly_prim_is_numeric(KlyTypeId t) { return t >= KLY_TYPE_BOOL && t <= KLY_TYPE_F64; }

/* Float -> integer conversions saturate (NaN -> 0): out-of-range casts are
 * undefined behaviour and give different results on different CPUs, and
 * these values come from files (hand-edited KDL, retyped fields in saves). */
static int64_t f64_to_i64(double v) {
    if (v != v) return 0;
    if (v >= 9223372036854775808.0) return INT64_MAX;
    if (v <= -9223372036854775808.0) return INT64_MIN;
    return (int64_t)v;
}

static uint64_t f64_to_u64(double v) {
    if (!(v > 0)) return 0; /* also NaN */
    if (v >= 18446744073709551616.0) return UINT64_MAX;
    return (uint64_t)v;
}

int64_t kly_prim_get_i64(KlyTypeId t, const void *p) {
    switch (t) {
    case KLY_TYPE_BOOL: return *(const bool *)p;
    case KLY_TYPE_I8: return *(const int8_t *)p;
    case KLY_TYPE_U8: return *(const uint8_t *)p;
    case KLY_TYPE_I16: return *(const int16_t *)p;
    case KLY_TYPE_U16: return *(const uint16_t *)p;
    case KLY_TYPE_I32: return *(const int32_t *)p;
    case KLY_TYPE_U32: return *(const uint32_t *)p;
    case KLY_TYPE_I64: return *(const int64_t *)p;
    case KLY_TYPE_U64: case KLY_TYPE_ENTITY: case KLY_TYPE_ASSET: return (int64_t)*(const uint64_t *)p;
    case KLY_TYPE_F32: return f64_to_i64(*(const float *)p);
    case KLY_TYPE_F64: return f64_to_i64(*(const double *)p);
    default: return 0;
    }
}

void kly_prim_set_i64(KlyTypeId t, void *p, int64_t v) {
    switch (t) {
    case KLY_TYPE_BOOL: *(bool *)p = v != 0; break;
    case KLY_TYPE_I8: *(int8_t *)p = (int8_t)v; break;
    case KLY_TYPE_U8: *(uint8_t *)p = (uint8_t)v; break;
    case KLY_TYPE_I16: *(int16_t *)p = (int16_t)v; break;
    case KLY_TYPE_U16: *(uint16_t *)p = (uint16_t)v; break;
    case KLY_TYPE_I32: *(int32_t *)p = (int32_t)v; break;
    case KLY_TYPE_U32: *(uint32_t *)p = (uint32_t)v; break;
    case KLY_TYPE_I64: *(int64_t *)p = v; break;
    case KLY_TYPE_U64: case KLY_TYPE_ENTITY: case KLY_TYPE_ASSET: *(uint64_t *)p = (uint64_t)v; break;
    case KLY_TYPE_F32: *(float *)p = (float)v; break;
    case KLY_TYPE_F64: *(double *)p = (double)v; break;
    default: break;
    }
}

double kly_prim_get_f64(KlyTypeId t, const void *p) {
    if (t == KLY_TYPE_F32) return *(const float *)p;
    if (t == KLY_TYPE_F64) return *(const double *)p;
    if (t == KLY_TYPE_U64) return (double)*(const uint64_t *)p;
    return (double)kly_prim_get_i64(t, p);
}

void kly_prim_set_f64(KlyTypeId t, void *p, double v) {
    if (v != v && t != KLY_TYPE_F32 && t != KLY_TYPE_F64) v = 0;
    switch (t) {
    case KLY_TYPE_F32: *(float *)p = (float)v; return;
    case KLY_TYPE_F64: *(double *)p = v; return;
    case KLY_TYPE_BOOL: *(bool *)p = v != 0; return;
    case KLY_TYPE_U64: case KLY_TYPE_ENTITY: case KLY_TYPE_ASSET: *(uint64_t *)p = f64_to_u64(v); return;
    case KLY_TYPE_I8: v = KLY_CLAMP(v, INT8_MIN, INT8_MAX); break;
    case KLY_TYPE_U8: v = KLY_CLAMP(v, 0, UINT8_MAX); break;
    case KLY_TYPE_I16: v = KLY_CLAMP(v, INT16_MIN, INT16_MAX); break;
    case KLY_TYPE_U16: v = KLY_CLAMP(v, 0, UINT16_MAX); break;
    case KLY_TYPE_I32: v = KLY_CLAMP(v, INT32_MIN, INT32_MAX); break;
    case KLY_TYPE_U32: v = KLY_CLAMP(v, 0, (double)UINT32_MAX); break;
    default: break;
    }
    kly_prim_set_i64(t, p, f64_to_i64(v));
}

/* ---- value operations ---- */

static void init_desc(const KlyTypeDesc *d, void *ptr, uint32_t count) {
    if (!d->size || !count) return; /* an empty vector's data may be NULL */
    memset(ptr, 0, (size_t)d->size * count);
    if (!d->needs_ctor) return;
    for (uint32_t c = 0; c < count; ++c) {
        unsigned char *base = (unsigned char *)ptr + (size_t)c * d->size;
        for (uint32_t i = 0; i < d->field_count; ++i) {
            const KlyFieldDesc *f = &d->fields[i];
            if (f->type_desc->needs_ctor) init_desc(f->type_desc, base + f->offset, f->count);
        }
    }
    if (d->hooks.ctor) d->hooks.ctor(ptr, count, d);
}

static void fini_desc(const KlyTypeDesc *d, void *ptr, uint32_t count) {
    if (d->hooks.dtor) {
        d->hooks.dtor(ptr, count, d);
        return;
    }
    if (!d->has_heap) return;
    for (uint32_t c = 0; c < count; ++c) {
        unsigned char *base = (unsigned char *)ptr + (size_t)c * d->size;
        if (d->kind == KLY_KIND_PRIMITIVE) { /* string */
            kly_free(*(char **)base);
            *(char **)base = NULL;
        } else if (d->kind == KLY_KIND_VECTOR) {
            KlyVecRaw *v = (KlyVecRaw *)base;
            if (v->data) fini_desc(d->elem_desc, v->data, v->len);
            kly_vec_free_raw(v);
        } else {
            for (uint32_t i = 0; i < d->field_count; ++i) {
                const KlyFieldDesc *f = &d->fields[i];
                if (f->type_desc->has_heap || f->type_desc->hooks.dtor)
                    fini_desc(f->type_desc, base + f->offset, f->count);
            }
        }
    }
}

/* dst is uninitialised memory. */
static void copy_construct(const KlyTypeDesc *d, void *dst, const void *src, uint32_t count) {
    if (!d->size || !count) return;
    if (d->hooks.copy) {
        memset(dst, 0, (size_t)d->size * count);
        d->hooks.copy(dst, src, count, d);
        return;
    }
    memcpy(dst, src, (size_t)d->size * count);
    if (!d->has_heap) return;
    for (uint32_t c = 0; c < count; ++c) {
        unsigned char *db = (unsigned char *)dst + (size_t)c * d->size;
        const unsigned char *sb = (const unsigned char *)src + (size_t)c * d->size;
        if (d->kind == KLY_KIND_PRIMITIVE) {
            const char *s = *(char *const *)sb;
            *(char **)db = s ? kly_strdup(s) : NULL;
        } else if (d->kind == KLY_KIND_VECTOR) {
            const KlyVecRaw *sv = (const KlyVecRaw *)sb;
            KlyVecRaw *dv = (KlyVecRaw *)db;
            *dv = (KlyVecRaw){ 0 };
            if (sv->len) {
                kly_vec_grow_raw(dv, sv->len, d->elem_desc->size ? d->elem_desc->size : 1);
                copy_construct(d->elem_desc, dv->data, sv->data, sv->len);
                dv->len = sv->len;
            }
        } else {
            for (uint32_t i = 0; i < d->field_count; ++i) {
                const KlyFieldDesc *f = &d->fields[i];
                if (f->type_desc->has_heap || f->type_desc->hooks.copy)
                    copy_construct(f->type_desc, db + f->offset, sb + f->offset, f->count);
            }
        }
    }
}

static bool equal_desc(const KlyTypeDesc *d, const void *a, const void *b, uint32_t count) {
    if (!d->size) return true;
    if (d->kind == KLY_KIND_PRIMITIVE || d->kind == KLY_KIND_ENUM || d->kind == KLY_KIND_BITMASK) {
        if (d->id == KLY_TYPE_STRING) {
            for (uint32_t c = 0; c < count; ++c) {
                const char *sa = ((char *const *)a)[c], *sb = ((char *const *)b)[c];
                if (!sa || !sb) {
                    if ((sa && *sa) || (sb && *sb)) return false; /* NULL == "" */
                } else if (strcmp(sa, sb) != 0) {
                    return false;
                }
            }
            return true;
        }
        if (d->id == KLY_TYPE_BOOL) {
            for (uint32_t c = 0; c < count; ++c)
                if (!((const bool *)a)[c] != !((const bool *)b)[c]) return false;
            return true;
        }
        return memcmp(a, b, (size_t)d->size * count) == 0; /* bitwise: deterministic */
    }
    for (uint32_t c = 0; c < count; ++c) {
        const unsigned char *pa = (const unsigned char *)a + (size_t)c * d->size;
        const unsigned char *pb = (const unsigned char *)b + (size_t)c * d->size;
        if (d->kind == KLY_KIND_VECTOR) {
            const KlyVecRaw *va = (const KlyVecRaw *)pa, *vb = (const KlyVecRaw *)pb;
            if (va->len != vb->len) return false;
            if (va->len && !equal_desc(d->elem_desc, va->data, vb->data, va->len)) return false;
        } else {
            for (uint32_t i = 0; i < d->field_count; ++i) {
                const KlyFieldDesc *f = &d->fields[i];
                if (!equal_desc(f->type_desc, pa + f->offset, pb + f->offset, f->count)) return false;
            }
        }
    }
    return true;
}

static uint64_t hash_desc(const KlyTypeDesc *d, const void *p, uint32_t count, uint64_t h) {
    if (!d->size) return h;
    if (d->kind != KLY_KIND_STRUCT && d->kind != KLY_KIND_VECTOR) {
        if (d->id == KLY_TYPE_STRING) {
            for (uint32_t c = 0; c < count; ++c) {
                const char *s = ((char *const *)p)[c];
                h = kly_hash_bytes(s ? s : "", s ? strlen(s) : 0, h);
            }
            return h;
        }
        return kly_hash_bytes(p, (size_t)d->size * count, h);
    }
    for (uint32_t c = 0; c < count; ++c) {
        const unsigned char *b = (const unsigned char *)p + (size_t)c * d->size;
        if (d->kind == KLY_KIND_VECTOR) {
            const KlyVecRaw *v = (const KlyVecRaw *)b;
            h = kly_hash_combine(h, v->len);
            if (v->len) h = hash_desc(d->elem_desc, v->data, v->len, h);
        } else {
            for (uint32_t i = 0; i < d->field_count; ++i) {
                const KlyFieldDesc *f = &d->fields[i];
                h = hash_desc(f->type_desc, b + f->offset, f->count, h);
            }
        }
    }
    return h;
}

void kly_value_init(const KlyTypeRegistry *reg, KlyTypeId type, void *ptr, uint32_t count) {
    init_desc(kly_types_get(reg, type), ptr, count);
}

void kly_value_fini(const KlyTypeRegistry *reg, KlyTypeId type, void *ptr, uint32_t count) {
    fini_desc(kly_types_get(reg, type), ptr, count);
}

void kly_value_fini_desc(const KlyTypeDesc *type, void *ptr, uint32_t count) { fini_desc(type, ptr, count); }

void kly_value_copy(const KlyTypeRegistry *reg, KlyTypeId type, void *dst, const void *src,
                    uint32_t count) {
    const KlyTypeDesc *d = kly_types_get(reg, type);
    if (dst == src) return;
    fini_desc(d, dst, count);
    copy_construct(d, dst, src, count);
}

bool kly_value_equal(const KlyTypeRegistry *reg, KlyTypeId type, const void *a, const void *b) {
    return equal_desc(kly_types_get(reg, type), a, b, 1);
}

uint64_t kly_value_hash(const KlyTypeRegistry *reg, KlyTypeId type, const void *ptr, uint64_t seed) {
    return hash_desc(kly_types_get(reg, type), ptr, 1, seed);
}

/* ---- enums ---- */

const char *kly_enum_name(const KlyTypeDesc *e, int64_t v) {
    for (uint32_t i = 0; i < e->constant_count; ++i)
        if (e->constants[i].value == v) return e->constants[i].name;
    return NULL;
}

bool kly_enum_value(const KlyTypeDesc *e, KlyStr name, int64_t *out) {
    for (uint32_t i = 0; i < e->constant_count; ++i) {
        if (kly_str_eq_c(name, e->constants[i].name)) {
            *out = e->constants[i].value;
            return true;
        }
    }
    return false;
}

static bool spec_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == ',' || c == '|'; }

uint32_t kly_enum_spec_parse(const char *spec, KlyStr *names, int64_t *values, uint32_t cap) {
    uint32_t n = 0;
    int64_t next = 0;
    for (const char *p = spec ? spec : ""; *p;) {
        while (*p && spec_space(*p)) p++;
        if (!*p) break;
        const char *b = p;
        while (*p && !spec_space(*p) && *p != '=') p++;
        KlyStr name = { b, (size_t)(p - b) };
        int64_t v = next;
        if (*p == '=') {
            char *end = NULL;
            v = (int64_t)strtoll(p + 1, &end, 0);
            p = end && end > p + 1 ? end : p + 1;
            while (*p && !spec_space(*p)) p++;
        }
        if (n < cap) {
            if (names) names[n] = name;
            if (values) values[n] = v;
        }
        n++;
        next = v + 1;
    }
    return n;
}

bool kly_enum_spec_name(const char *spec, int64_t value, KlyStr *out) {
    KlyStr names[64];
    int64_t values[64];
    uint32_t n = KLY_MIN(kly_enum_spec_parse(spec, names, values, 64), 64u);
    for (uint32_t i = 0; i < n; i++)
        if (values[i] == value) {
            if (out) *out = names[i];
            return true;
        }
    return false;
}

/* ---- migration ---- */

static bool is_int(KlyTypeId t) { return t >= KLY_TYPE_I8 && t <= KLY_TYPE_U64; }
static bool is_float(KlyTypeId t) { return t == KLY_TYPE_F32 || t == KLY_TYPE_F64; }
static bool is_signed(KlyTypeId t) {
    return t == KLY_TYPE_I8 || t == KLY_TYPE_I16 || t == KLY_TYPE_I32 || t == KLY_TYPE_I64;
}

static bool int_fits(int64_t v, bool src_unsigned_big, KlyTypeId dst) {
    if (src_unsigned_big) return dst == KLY_TYPE_U64;
    switch (dst) {
    case KLY_TYPE_I8: return v >= INT8_MIN && v <= INT8_MAX;
    case KLY_TYPE_U8: return v >= 0 && v <= UINT8_MAX;
    case KLY_TYPE_I16: return v >= INT16_MIN && v <= INT16_MAX;
    case KLY_TYPE_U16: return v >= 0 && v <= UINT16_MAX;
    case KLY_TYPE_I32: return v >= INT32_MIN && v <= INT32_MAX;
    case KLY_TYPE_U32: return v >= 0 && v <= (int64_t)UINT32_MAX;
    case KLY_TYPE_I64: return true;
    case KLY_TYPE_U64: return v >= 0;
    default: return false;
    }
}

static void migrate_desc(const KlyTypeDesc *od, const void *src, const KlyTypeDesc *nd, void *dst,
                         const char *path, KlyStrBuf *log);

/* Converts one scalar between primitive/enum types. Returns false if unsafe. */
static bool convert_scalar(const KlyTypeDesc *od, const void *src, const KlyTypeDesc *nd, void *dst) {
    KlyTypeId ot = od->kind == KLY_KIND_PRIMITIVE ? od->id : od->underlying;
    KlyTypeId nt = nd->kind == KLY_KIND_PRIMITIVE ? nd->id : nd->underlying;
    if (od->kind == KLY_KIND_ENUM && nd->kind == KLY_KIND_ENUM) {
        const char *name = kly_enum_name(od, kly_prim_get_i64(ot, src));
        int64_t v;
        if (!name || !kly_enum_value(nd, kly_str(name), &v)) return false;
        kly_prim_set_i64(nt, dst, v);
        return true;
    }
    if (od->kind != nd->kind && (od->kind == KLY_KIND_ENUM || nd->kind == KLY_KIND_ENUM)) return false;
    if (ot == nt && od->kind == nd->kind) {
        memcpy(dst, src, nd->size);
        return true;
    }
    if (ot == KLY_TYPE_BOOL && (is_int(nt) || is_float(nt))) {
        kly_prim_set_i64(nt, dst, *(const bool *)src);
        return true;
    }
    if (is_int(ot) && is_float(nt)) {
        kly_prim_set_f64(nt, dst, kly_prim_get_f64(ot, src));
        return true;
    }
    if (is_int(ot) && is_int(nt)) {
        bool big = ot == KLY_TYPE_U64 && *(const uint64_t *)src > (uint64_t)INT64_MAX;
        int64_t v = kly_prim_get_i64(ot, src);
        if (!int_fits(v, big, nt)) return false;
        if (big) *(uint64_t *)dst = *(const uint64_t *)src;
        else kly_prim_set_i64(nt, dst, v);
        return true;
    }
    if (ot == KLY_TYPE_F32 && nt == KLY_TYPE_F64) {
        *(double *)dst = *(const float *)src;
        return true;
    }
    KLY_UNUSED(is_signed);
    return false;
}

static void migrate_desc(const KlyTypeDesc *od, const void *src, const KlyTypeDesc *nd, void *dst,
                         const char *path, KlyStrBuf *log) {
    if (od->kind == KLY_KIND_STRUCT && nd->kind == KLY_KIND_STRUCT) {
        const unsigned char *sb = src;
        unsigned char *db = dst;
        for (uint32_t i = 0; i < nd->field_count; ++i) {
            const KlyFieldDesc *nf = &nd->fields[i];
            const KlyFieldDesc *of = NULL;
            for (uint32_t j = 0; j < od->field_count; ++j)
                if (strcmp(od->fields[j].name, nf->name) == 0) of = &od->fields[j];
            if (!of) continue; /* new field: keeps its default */
            char sub[256];
            snprintf(sub, sizeof sub, "%s.%s", path, nf->name);
            uint32_t n = KLY_MIN(of->count, nf->count);
            for (uint32_t k = 0; k < n; ++k)
                migrate_desc(of->type_desc, sb + of->offset + (size_t)k * of->type_desc->size,
                             nf->type_desc, db + nf->offset + (size_t)k * nf->type_desc->size, sub,
                             log);
            if (of->count != nf->count && log)
                kly_sb_appendf(log, "%s: array length %u -> %u\n", sub, of->count, nf->count);
        }
        if (log) {
            for (uint32_t j = 0; j < od->field_count; ++j) {
                bool kept = false;
                for (uint32_t i = 0; i < nd->field_count; ++i)
                    if (strcmp(od->fields[j].name, nd->fields[i].name) == 0) kept = true;
                if (!kept) kly_sb_appendf(log, "%s.%s: removed, value dropped\n", path, od->fields[j].name);
            }
        }
        return;
    }
    if (od->kind == KLY_KIND_VECTOR && nd->kind == KLY_KIND_VECTOR) {
        const KlyVecRaw *sv = src;
        KlyVecRaw *dv = dst;
        fini_desc(nd, dv, 1);
        if (!sv->len) return;
        const KlyTypeDesc *oe = od->elem_desc, *ne = nd->elem_desc;
        kly_vec_grow_raw(dv, sv->len, ne->size ? ne->size : 1);
        for (uint32_t k = 0; k < sv->len; ++k) {
            void *de = (unsigned char *)dv->data + (size_t)k * ne->size;
            init_desc(ne, de, 1);
            migrate_desc(oe, (const unsigned char *)sv->data + (size_t)k * oe->size, ne, de, path, log);
        }
        dv->len = sv->len;
        return;
    }
    if (od->id == KLY_TYPE_STRING || nd->id == KLY_TYPE_STRING) {
        if (od->id == nd->id) {
            fini_desc(nd, dst, 1);
            copy_construct(nd, dst, src, 1);
        } else if (log) {
            kly_sb_appendf(log, "%s: %s -> %s not convertible, using default\n", path, od->name, nd->name);
        }
        return;
    }
    if (od->kind == KLY_KIND_STRUCT || nd->kind == KLY_KIND_STRUCT || od->kind == KLY_KIND_VECTOR ||
        nd->kind == KLY_KIND_VECTOR) {
        if (log) kly_sb_appendf(log, "%s: %s -> %s not convertible, using default\n", path, od->name, nd->name);
        return;
    }
    if (od->kind == KLY_KIND_PRIMITIVE && nd->kind == KLY_KIND_PRIMITIVE && od->id == nd->id) {
        memcpy(dst, src, nd->size);
        return;
    }
    if (!convert_scalar(od, src, nd, dst) && log)
        kly_sb_appendf(log, "%s: %s -> %s not safely convertible, using default\n", path, od->name,
                       nd->name);
}

void kly_value_migrate(const KlyTypeRegistry *reg, const KlyTypeDesc *old_desc, const void *src,
                       const KlyTypeDesc *new_desc, void *dst, KlyStrBuf *log) {
    KLY_UNUSED(reg);
    migrate_desc(old_desc, src, new_desc, dst, new_desc->name, log);
}
