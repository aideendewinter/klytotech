/* Klytotech — runtime type reflection.
 *
 * One KlyTypeDesc describes a type for the inspector, serialization, undo,
 * save deltas and hot-reload migration. Types are registered at runtime with
 * a descriptor, or at compile time with an X-macro that declares the struct
 * and its descriptor together:
 *
 *   #define HEALTH_FIELDS(F)                          \
 *       F(float, current, KLY_RANGE(0.0f, 10000.0f)) \
 *       F(float, max,     KLY_RANGE(1.0f, 10000.0f)) \
 *       F(bool,  invulnerable, KLY_NONE)
 *   KLY_COMPONENT(Health, HEALTH_FIELDS)        // in a header
 *   KLY_COMPONENT_IMPL(Health, HEALTH_FIELDS)   // in exactly one .c file
 */
#ifndef KLY_REFLECT_H
#define KLY_REFLECT_H

#include "base.h"
#include "math.h"
#include "mem.h"

KLY_EXTERN_C_BEGIN

typedef uint32_t KlyTypeId;

/* Built-in types have fixed ids, identical in every registry. */
typedef enum KlyBuiltinType {
    KLY_TYPE_NONE = 0,
    KLY_TYPE_BOOL,
    KLY_TYPE_I8,
    KLY_TYPE_U8,
    KLY_TYPE_I16,
    KLY_TYPE_U16,
    KLY_TYPE_I32,
    KLY_TYPE_U32,
    KLY_TYPE_I64,
    KLY_TYPE_U64,
    KLY_TYPE_F32,
    KLY_TYPE_F64,
    KLY_TYPE_STRING,  /* char *, owned, heap-allocated with kly_alloc */
    KLY_TYPE_VEC2,
    KLY_TYPE_VEC3,
    KLY_TYPE_VEC4,
    KLY_TYPE_QUAT,
    KLY_TYPE_IVEC3,
    KLY_TYPE_DVEC3,
    KLY_TYPE_ENTITY,  /* KlyEntity (uint64_t) */
    KLY_TYPE_ASSET,   /* KlyAssetRef: 64-bit stable GUID */
    KLY_TYPE_BUILTIN_COUNT,
} KlyBuiltinType;

typedef enum KlyTypeKind {
    KLY_KIND_PRIMITIVE,
    KLY_KIND_STRUCT,
    KLY_KIND_ENUM,
    KLY_KIND_BITMASK,
    KLY_KIND_VECTOR, /* KlyVec of elem_type */
} KlyTypeKind;

typedef uint64_t KlyAssetRef;

/* Field attributes. Each attribute macro sets its own members, so several can
 * be combined: F(float, speed, KLY_RANGE(0, 10), KLY_UNITS("m/s")) */
typedef struct KlyFieldDesc {
    const char *name;
    KlyTypeId type;          /* resolved id; 0 = resolve type_name at registration */
    const char *type_name;   /* used when type is 0 (nested structs, enums) */
    uint32_t offset;
    uint32_t count;          /* fixed array length; 0 or 1 = scalar */
    KlyTypeId elem_type;     /* KLY_KIND_VECTOR fields declared inline */
    const char *elem_type_name;
    /* attributes */
    bool has_range;
    double range_min, range_max;
    const char *units;       /* "m", "deg", "s", ... */
    bool hidden, read_only, color, asset_ref, entity_ref;
    bool transient;          /* never saved */
    bool editor_only;        /* stripped from cooked/game data */
    /* References for the editor's pickers (see "References" below). */
    bool entity_guid;        /* a uint64_t holding an entity's GUID (not a handle) */
    bool zone_ref;           /* a uint64_t holding a zone key (KlyZoneKey) */
    const char *asset_kind;  /* asset_ref: which assets fit ("model", "kmat", ...) */
    /* Geometry hints for the editor's viewport tools (see "Geometry" below). */
    bool point;              /* a KlyVec3 position, zone-local metres */
    const char *point_zone;  /* point: the KLY_ZONE_REF field naming its zone (NULL = the entity's) */
    bool half_extents;       /* a KlyVec3 of box half sizes around the entity */
    /* Names for an integer field's values (KLY_ENUM): a hint for the
     * editor, the field stays a plain integer everywhere else. */
    const char *enum_names;
    /* The Inspector's label (KLY_DISPLAY); NULL = the name, humanised
     * ("half_extents" shows as "Half Extents"). */
    const char *display;
    /* A fixed char array (type U8 or I8, count > 1) holding NUL-terminated
     * text: text files save it as one string (cut to count - 1 bytes on
     * reading); binary streams keep the array. */
    bool text;
    /* Set by the registry: the exact descriptor of `type` at registration
     * time, so old layouts stay readable during migration. */
    const struct KlyTypeDesc *type_desc;
    /* Physics layers (KLY_PHYSICS_LAYER, KLY_LAYER_MASK below). */
    bool physics_layer, layer_mask;
} KlyFieldDesc;

typedef void (*KlyTypeHook)(void *ptr, uint32_t count, const struct KlyTypeDesc *type);
typedef void (*KlyTypeCopyHook)(void *dst, const void *src, uint32_t count,
                                const struct KlyTypeDesc *type);

typedef struct KlyTypeHooks {
    KlyTypeHook ctor;      /* default: zero, then reflective defaults */
    KlyTypeHook dtor;      /* default: frees owned strings/vectors */
    KlyTypeCopyHook copy;  /* default: reflective deep copy */
    KlyTypeCopyHook move;  /* default: memcpy (moves leave the source dead) */
} KlyTypeHooks;

typedef struct KlyEnumConst {
    const char *name;
    int64_t value;
} KlyEnumConst;

typedef struct KlyTypeDesc {
    const char *name;
    KlyTypeKind kind;
    uint32_t size;
    uint32_t align;
    uint32_t version;
    const KlyFieldDesc *fields;  /* structs */
    uint32_t field_count;
    const KlyEnumConst *constants; /* enums and bitmasks */
    uint32_t constant_count;
    KlyTypeId underlying;        /* enums/bitmasks: integer type (default I32) */
    KlyTypeId elem_type;         /* vectors */
    const char *elem_type_name;
    KlyTypeHooks hooks;
    /* Filled in by the registry: */
    KlyTypeId id;
    uint64_t layout_hash;
    bool has_heap;               /* contains strings or vectors (needs dtor/copy) */
    bool needs_ctor;             /* has a ctor hook, directly or in a nested field */
    const struct KlyTypeDesc *elem_desc; /* vectors: element descriptor snapshot */
} KlyTypeDesc;

typedef struct KlyTypeRegistry KlyTypeRegistry;

KlyTypeRegistry *kly_types_create(void);
void kly_types_destroy(KlyTypeRegistry *reg);

/* Registers or re-registers a type by name. Re-registering keeps the id; the
 * previous descriptor stays readable through kly_types_previous until the
 * next registration of the same name (used for hot-reload migration).
 * Returns 0 if a field's type can't be resolved. */
KlyTypeId kly_types_register(KlyTypeRegistry *reg, const KlyTypeDesc *desc);
const KlyTypeDesc *kly_types_get(const KlyTypeRegistry *reg, KlyTypeId id);
KlyTypeId kly_types_find(const KlyTypeRegistry *reg, const char *name);
const KlyTypeDesc *kly_types_previous(const KlyTypeRegistry *reg, KlyTypeId id);
/* Re-registers every type whose fields (or vector element) still point at an
 * older descriptor of a nested type, until all point at current ones, so a
 * nested type re-registered on its own (new hooks, hooks cleared when a
 * module unloads, a new layout) is seen by the types that contain it.
 * Returns how many types were re-registered. */
uint32_t kly_types_refresh(KlyTypeRegistry *reg);
uint32_t kly_types_count(const KlyTypeRegistry *reg);
/* Hash over every registered type's layout; stored in save headers. */
uint64_t kly_types_registry_hash(const KlyTypeRegistry *reg);

/* ---- value operations (driven entirely by the descriptor) ---- */

void kly_value_init(const KlyTypeRegistry *reg, KlyTypeId type, void *ptr, uint32_t count);
void kly_value_fini(const KlyTypeRegistry *reg, KlyTypeId type, void *ptr, uint32_t count);
/* Destroys values laid out with a specific snapshot (e.g. the layout before a
 * hot reload, when the id already resolves to the new one). */
void kly_value_fini_desc(const KlyTypeDesc *type, void *ptr, uint32_t count);
void kly_value_copy(const KlyTypeRegistry *reg, KlyTypeId type, void *dst, const void *src,
                    uint32_t count);
bool kly_value_equal(const KlyTypeRegistry *reg, KlyTypeId type, const void *a, const void *b);
/* Hash of the logical value (follows strings and vectors, skips padding). */
uint64_t kly_value_hash(const KlyTypeRegistry *reg, KlyTypeId type, const void *ptr,
                        uint64_t seed);

/* Migrates a value from one descriptor to another field by field, by name.
 * New fields keep the value dst was initialised with; removed fields are
 * dropped; numeric conversions happen where safe. Warnings are appended to
 * `log` (may be NULL). dst must already be initialised for new_desc. */
void kly_value_migrate(const KlyTypeRegistry *reg, const KlyTypeDesc *old_desc,
                       const void *src, const KlyTypeDesc *new_desc, void *dst, KlyStrBuf *log);

/* Enum helpers. */
const char *kly_enum_name(const KlyTypeDesc *e, int64_t value);
bool kly_enum_value(const KlyTypeDesc *e, KlyStr name, int64_t *out);
/* A KLY_ENUM spec ("Static Kinematic Dynamic", "Auto Static User=6"):
 * writes up to cap names (slices of spec) and values in order, returns how
 * many it holds. kly_enum_spec_name: the name of a value. */
uint32_t kly_enum_spec_parse(const char *spec, KlyStr *names, int64_t *values, uint32_t cap);
bool kly_enum_spec_name(const char *spec, int64_t value, KlyStr *out);

/* Reads/writes any integer, float or bool primitive as double / int64. */
bool kly_prim_is_numeric(KlyTypeId t);
double kly_prim_get_f64(KlyTypeId t, const void *p);
void kly_prim_set_f64(KlyTypeId t, void *p, double v);
int64_t kly_prim_get_i64(KlyTypeId t, const void *p);
void kly_prim_set_i64(KlyTypeId t, void *p, int64_t v);
uint32_t kly_prim_size(KlyTypeId t);

/* ---- compile-time registration ---- */

#define KLY_NONE
#define KLY_RANGE(lo, hi) .has_range = true, .range_min = (lo), .range_max = (hi),
#define KLY_UNITS(u) .units = (u),
#define KLY_HIDDEN .hidden = true,
#define KLY_READ_ONLY .read_only = true,
#define KLY_COLOR .color = true,
#define KLY_ASSET_REF .asset_ref = true,
#define KLY_ENTITY_REF .entity_ref = true,
/* References. Four kinds of 64-bit fields point at something else, and
 * saying which lets the editor offer a picker instead of a raw number:
 *
 *   KLY_ENTITY_REF        an entity handle (KlyEntity). Saved as the
 *                         target's GUID and remapped on load and on entity
 *                         moves; the inspector picks from the outliner or
 *                         the viewport.
 *   KLY_ENTITY_GUID       an entity GUID kept as a plain number (the value
 *                         is saved as it is: cameras' follow / look_at,
 *                         timeline bindings). Same picker.
 *   KLY_ASSET_REF_OF(k)   an asset GUID of the kinds k (KLY_ASSET_REF: any):
 *                         space-separated names, each a file extension
 *                         ("kmat", "ktimeline"), a group ("model" = gltf glb,
 *                         "image", "audio"), "kgraph:<type>" for graph files
 *                         of one graph type ("kgraph:animation"), or a
 *                         library item ("@clip", "@skeleton", "@skinned_mesh").
 *                         The picker lists those assets and takes drops from
 *                         the Assets panel.
 *   KLY_ZONE_REF          a zone key (KlyZoneKey); picked from a list of the
 *                         project's zones or on the Zone Map.
 *
 * Only KLY_ENTITY_REF and KLY_ASSET_REF change how a value is stored;
 * the others are hints and keep the type's layout hash. Game modules use
 * them the same way as engine components. */
#define KLY_ENTITY_GUID .entity_guid = true,
#define KLY_ZONE_REF .zone_ref = true,
#define KLY_ASSET_REF_OF(kinds) .asset_ref = true, .asset_kind = (kinds),
/* Geometry. Hints that let the editor edit a KlyVec3 field in the
 * viewport (they change nothing else, and keep the layout hash):
 *
 *   KLY_POINT             a position in the entity's zone (zone-local
 *                         metres): drawn as a marker, set by clicking in the
 *                         viewport ("pick position").
 *   KLY_POINT_IN(f)       a position in the zone that the KLY_ZONE_REF
 *                         field f of the same component names (a respawn
 *                         point in another world): picking makes that zone
 *                         active, takes the click there, and comes back.
 *   KLY_HALF_EXTENTS      half the size of a box centred on the entity and
 *                         turned with it (a trigger volume, a box
 *                         collider): drawn as a box with a handle on each
 *                         face to drag. */
#define KLY_POINT .point = true,
#define KLY_POINT_IN(zone_field) .point = true, .point_zone = (zone_field),
#define KLY_HALF_EXTENTS .half_extents = true,
/* Named values of an integer field, for the Inspector (a list to pick
 * from instead of a number):
 *
 *   F(uint32_t, motion, KLY_ENUM("Static Kinematic Dynamic"))
 *   F(int32_t, mood, KLY_ENUM("Calm Angry=5 Furious"))      // 0, 5, 6
 *
 * Names are separated by spaces; each is the previous value plus one (the
 * first 0) unless it says `=value`. A hint like the ones above: the field
 * keeps its integer type, layout hash and saved form (the number). On a
 * string field (KlyString) the names are the strings to pick from, saved
 * as they are (empty: the field's default, listed as "(default)"):
 *
 *   F(KlyString, blend, KLY_ENUM("override additive"))
 */
#define KLY_ENUM(names) .enum_names = (names),
/* The Inspector's label for a field, when its name humanised
 * ("jump_height" -> "Jump Height") isn't the right one:
 * F(float, fov_deg, KLY_DISPLAY("Field of View") KLY_UNITS("deg")). A hint:
 * the field keeps its name everywhere else (files, saves, code). */
#define KLY_DISPLAY(text) .display = (text),
/* Physics layers (kly/physics.h), hints for the Inspector, which names
 * them as the project does (Project Settings > Physics Layers):
 *   KLY_PHYSICS_LAYER   an integer holding one layer: a list to pick from
 *   KLY_LAYER_MASK      a uint32_t of KLY_LAYER_BIT()s: a checkbox per
 *                       layer (0 shows as "Everything")
 * F(uint32_t, hits, KLY_LAYER_MASK) in a script makes a mask a designer
 * picks for its queries (kly_raycast_all ...). */
#define KLY_PHYSICS_LAYER .physics_layer = true,
#define KLY_LAYER_MASK .layer_mask = true,
#define KLY_TRANSIENT .transient = true,
#define KLY_EDITOR_ONLY .editor_only = true,

/* Maps a C type to a builtin id; anything else resolves by name. */
#define KLY_TYPE_OF(T)                                                                      \
    _Generic((T *)0,                                                                        \
        bool *: KLY_TYPE_BOOL, int8_t *: KLY_TYPE_I8, uint8_t *: KLY_TYPE_U8,              \
        int16_t *: KLY_TYPE_I16, uint16_t *: KLY_TYPE_U16, int32_t *: KLY_TYPE_I32,        \
        uint32_t *: KLY_TYPE_U32, long long *: KLY_TYPE_I64, unsigned long long *: KLY_TYPE_U64, \
        long *: (sizeof(long) == 8 ? KLY_TYPE_I64 : KLY_TYPE_I32),                         \
        unsigned long *: (sizeof(long) == 8 ? KLY_TYPE_U64 : KLY_TYPE_U32),                \
        float *: KLY_TYPE_F32, double *: KLY_TYPE_F64, char **: KLY_TYPE_STRING,           \
        KlyVec2 *: KLY_TYPE_VEC2, KlyVec3 *: KLY_TYPE_VEC3, KlyVec4 *: KLY_TYPE_VEC4,      \
        KlyQuat *: KLY_TYPE_QUAT, KlyIVec3 *: KLY_TYPE_IVEC3, KlyDVec3 *: KLY_TYPE_DVEC3,  \
        default: KLY_TYPE_NONE)

/* Owned string field: F(KlyString, name, KLY_NONE). Entity and asset
 * references are uint64_t fields tagged KLY_ENTITY_REF / KLY_ASSET_REF. */
typedef char *KlyString;

#define KLY_DECL_FIELD_(T, n, ...) T n;
#define KLY_DESC_FIELD_(T, n, ...)                                                          \
    { .name = #n, .type = KLY_TYPE_OF(T), .type_name = #T,                                  \
      .offset = (uint32_t)offsetof(KLY_CUR_TYPE_, n), __VA_ARGS__ },

#define KLY_COMPONENT(T, FIELDS)                                                            \
    typedef struct T { FIELDS(KLY_DECL_FIELD_) } T;                                         \
    const KlyTypeDesc *T##__kly_desc(void);                                                 \
    extern KlyTypeId T##__kly_type;

#define KLY_COMPONENT_IMPL(T, FIELDS)                                                       \
    KlyTypeId T##__kly_type;                                                                \
    const KlyTypeDesc *T##__kly_desc(void) {                                                \
        typedef T KLY_CUR_TYPE_;                                                            \
        static const KlyFieldDesc fields[] = { FIELDS(KLY_DESC_FIELD_) };                  \
        static const KlyTypeDesc desc = {                                                   \
            .name = #T, .kind = KLY_KIND_STRUCT, .size = sizeof(T), .align = _Alignof(T),  \
            .fields = fields, .field_count = KLY_ARRAY_COUNT(fields) };                     \
        return &desc;                                                                       \
    }

/* Zero-size tag: KLY_TAG(Selected) in a header, KLY_TAG_IMPL(Selected) in a .c */
#define KLY_TAG(T)                                                                          \
    typedef struct T T;                                                                     \
    const KlyTypeDesc *T##__kly_desc(void);                                                 \
    extern KlyTypeId T##__kly_type;
#define KLY_TAG_IMPL(T)                                                                     \
    KlyTypeId T##__kly_type;                                                                \
    const KlyTypeDesc *T##__kly_desc(void) {                                                \
        static const KlyTypeDesc desc = { .name = #T, .kind = KLY_KIND_STRUCT, .size = 0,   \
                                          .align = 1 };                                     \
        return &desc;                                                                       \
    }

KLY_EXTERN_C_END

#endif
