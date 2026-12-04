/* Klytotech — KDL documents (the text format of every source file).
 *
 * Supports the KDL 2 core: nodes with arguments, properties and children;
 * quoted, raw and bare-identifier strings; integers (dec/hex/oct/bin),
 * floats, #true/#false/#null/#inf/#-inf/#nan; type annotations; line,
 * block and slashdash comments.
 *
 *   zone "x+0000.y+0000.z+0000" name="Entrance Hall" {
 *       entity guid=0x1f00 { Transform { pos 0.0 1.5 0.0 } }
 *   }
 *
 * Writing is deterministic: same tree, same bytes. */
#ifndef KLY_KDL_H
#define KLY_KDL_H

#include "base.h"
#include "mem.h"

KLY_EXTERN_C_BEGIN

typedef enum KlyKdlType {
    KLY_KDL_NULL,
    KLY_KDL_BOOL,
    KLY_KDL_INT,
    KLY_KDL_FLOAT,
    KLY_KDL_STRING,
} KlyKdlType;

typedef struct KlyKdlValue {
    KlyKdlType type;
    const char *annotation; /* (type) annotation, or NULL */
    union {
        bool b;
        int64_t i;
        double f;
        const char *s;
    };
    bool is_unsigned;       /* INT parsed beyond INT64_MAX (stored in .i as bits) */
} KlyKdlValue;

typedef struct KlyKdlEntry {
    const char *key;        /* NULL for an argument */
    KlyKdlValue value;
    struct KlyKdlEntry *next;
} KlyKdlEntry;

typedef struct KlyKdlNode {
    const char *name;
    const char *annotation;
    KlyKdlEntry *entries, *entries_tail;
    struct KlyKdlNode *first_child, *last_child, *next;
    uint32_t arg_count, prop_count, child_count;
    uint32_t line;
} KlyKdlNode;

typedef struct KlyKdlDoc {
    KlyArena arena;
    KlyKdlNode root;        /* top-level nodes are root's children */
    char error[256];
    uint32_t error_line;
} KlyKdlDoc;

void kly_kdl_init(KlyKdlDoc *doc);
void kly_kdl_free(KlyKdlDoc *doc);
/* Parses into an initialised doc. On failure returns false and fills
 * doc->error / doc->error_line. */
bool kly_kdl_parse(KlyKdlDoc *doc, KlyStr text);
bool kly_kdl_parse_file(KlyKdlDoc *doc, const char *path);
/* Serialises root's children. */
void kly_kdl_write(const KlyKdlNode *root, KlyStrBuf *out);
bool kly_kdl_write_file(const KlyKdlDoc *doc, const char *path);

/* ---- building ---- */
KlyKdlNode *kly_kdl_add(KlyKdlDoc *doc, KlyKdlNode *parent, const char *name);
void kly_kdl_arg(KlyKdlDoc *doc, KlyKdlNode *n, KlyKdlValue v);
/* Sets (replaces) a property. */
void kly_kdl_prop(KlyKdlDoc *doc, KlyKdlNode *n, const char *key, KlyKdlValue v);
/* Deep copy of a node (from any document) as the last child of parent
 * (NULL = top level). */
KlyKdlNode *kly_kdl_copy_node(KlyKdlDoc *doc, KlyKdlNode *parent, const KlyKdlNode *src);
static inline KlyKdlValue kly_kdl_int(int64_t i) { KlyKdlValue v = { .type = KLY_KDL_INT }; v.i = i; return v; }
static inline KlyKdlValue kly_kdl_uint(uint64_t u) {
    KlyKdlValue v = { .type = KLY_KDL_INT }; v.i = (int64_t)u; v.is_unsigned = u > (uint64_t)INT64_MAX; return v;
}
static inline KlyKdlValue kly_kdl_float(double f) { KlyKdlValue v = { .type = KLY_KDL_FLOAT }; v.f = f; return v; }
static inline KlyKdlValue kly_kdl_bool(bool b) { KlyKdlValue v = { .type = KLY_KDL_BOOL }; v.b = b; return v; }
static inline KlyKdlValue kly_kdl_null(void) { KlyKdlValue v = { .type = KLY_KDL_NULL }; return v; }
/* The string is copied into the document. */
KlyKdlValue kly_kdl_str(KlyKdlDoc *doc, const char *s);

/* ---- reading ---- */
const KlyKdlNode *kly_kdl_child(const KlyKdlNode *n, const char *name);
const KlyKdlValue *kly_kdl_get_arg(const KlyKdlNode *n, uint32_t index);
const KlyKdlValue *kly_kdl_get_prop(const KlyKdlNode *n, const char *key);
#define kly_kdl_foreach_child(n, c) for (const KlyKdlNode *c = (n)->first_child; c; c = c->next)

/* Typed getters with defaults (numbers convert between int and float). */
bool kly_kdl_as_bool(const KlyKdlValue *v, bool dflt);
int64_t kly_kdl_as_int(const KlyKdlValue *v, int64_t dflt);
uint64_t kly_kdl_as_uint(const KlyKdlValue *v, uint64_t dflt);
double kly_kdl_as_float(const KlyKdlValue *v, double dflt);
const char *kly_kdl_as_str(const KlyKdlValue *v, const char *dflt);
bool kly_kdl_is_number(const KlyKdlValue *v);

/* Shortest decimal text that parses back to exactly the same double. */
void kly_format_double(double d, char *buf, size_t cap);
/* Same for a float (shortest text that round-trips through float). */
void kly_format_float(float f, char *buf, size_t cap);

KLY_EXTERN_C_END

#endif
