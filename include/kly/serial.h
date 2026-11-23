/* Klytotech — reflection-driven serialization.
 *
 * Text: a value becomes a KDL node. Scalar fields are properties, compound
 * fields (structs, vectors, math types, arrays) are child nodes:
 *
 *   Transform { pos 0.0 1.5 0.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }
 *   Health current=50.0 max=100.0 invulnerable=#false
 *
 * Binary: a self-describing stream that stores field names, so data written
 * by an older build loads through the same by-name migration as hot reload.
 *
 * Both writers can take a baseline value and emit only the fields that differ
 * (save deltas); readers apply onto an existing value, so a delta read over
 * its baseline reproduces the original. */
#ifndef KLY_SERIAL_H
#define KLY_SERIAL_H

#include "kdl.h"
#include "reflect.h"

KLY_EXTERN_C_BEGIN

typedef uint64_t (*KlyEntityRemapFn)(void *user, uint64_t entity);

typedef struct KlySerialCtx {
    const KlyTypeRegistry *types;
    bool skip_transient;      /* default true when written via kly_serial_ctx() */
    bool skip_editor_only;
    /* Entity references: write maps runtime entity -> stable id, read maps
     * stable id -> runtime entity. NULL = store raw values. */
    KlyEntityRemapFn remap_entity;
    void *remap_user;
    KlyStrBuf *warnings;      /* optional: unknown fields, conversions */
} KlySerialCtx;

static inline KlySerialCtx kly_serial_ctx(const KlyTypeRegistry *types) {
    KlySerialCtx c = { 0 };
    c.types = types;
    c.skip_transient = true;
    return c;
}

/* ---- text ---- */

/* Writes value as properties/children of `node`. With a baseline, only
 * differing fields are written. Returns the number of fields written. */
uint32_t kly_serial_write_kdl(const KlySerialCtx *ctx, KlyTypeId type, const void *value,
                              const void *baseline, KlyKdlDoc *doc, KlyKdlNode *node);
/* Reads properties/children of node into an initialised value. Fields not
 * mentioned keep their current value. Returns false on hard type errors. */
bool kly_serial_read_kdl(const KlySerialCtx *ctx, KlyTypeId type, void *value, const KlyKdlNode *node);

/* ---- binary stream ---- */

typedef struct KlyBinWriter {
    KlyVec(uint8_t) bytes;
} KlyBinWriter;

typedef struct KlyBinReader {
    const uint8_t *p, *end;
    bool failed;
} KlyBinReader;

void kly_bin_free(KlyBinWriter *w);
void kly_bin_u8(KlyBinWriter *w, uint8_t v);
void kly_bin_varu(KlyBinWriter *w, uint64_t v);       /* LEB128 */
void kly_bin_vari(KlyBinWriter *w, int64_t v);        /* zigzag LEB128 */
void kly_bin_u32(KlyBinWriter *w, uint32_t v);        /* fixed little-endian */
void kly_bin_u64(KlyBinWriter *w, uint64_t v);
void kly_bin_f32(KlyBinWriter *w, float v);
void kly_bin_f64(KlyBinWriter *w, double v);
void kly_bin_bytes(KlyBinWriter *w, const void *data, size_t n);
void kly_bin_str(KlyBinWriter *w, const char *s);     /* varu length + bytes */
/* Reserves a u32 to be patched later (chunk sizes). Returns its offset. */
uint32_t kly_bin_reserve_u32(KlyBinWriter *w);
void kly_bin_patch_u32(KlyBinWriter *w, uint32_t offset, uint32_t v);

static inline KlyBinReader kly_bin_reader(const void *data, size_t n) {
    KlyBinReader r = { (const uint8_t *)data, (const uint8_t *)data + n, false };
    return r;
}
uint8_t kly_bin_read_u8(KlyBinReader *r);
uint64_t kly_bin_read_varu(KlyBinReader *r);
int64_t kly_bin_read_vari(KlyBinReader *r);
uint32_t kly_bin_read_u32(KlyBinReader *r);
uint64_t kly_bin_read_u64(KlyBinReader *r);
float kly_bin_read_f32(KlyBinReader *r);
double kly_bin_read_f64(KlyBinReader *r);
const void *kly_bin_read_bytes(KlyBinReader *r, size_t n);
/* Returns a pointer into the buffer and its length (not NUL-terminated). */
KlyStr kly_bin_read_str(KlyBinReader *r);
static inline size_t kly_bin_remaining(const KlyBinReader *r) { return (size_t)(r->end - r->p); }

/* ---- reflected binary ---- */

uint32_t kly_serial_write_bin(const KlySerialCtx *ctx, KlyTypeId type, const void *value,
                              const void *baseline, KlyBinWriter *w);
bool kly_serial_read_bin(const KlySerialCtx *ctx, KlyTypeId type, void *value, KlyBinReader *r);

KLY_EXTERN_C_END

#endif
