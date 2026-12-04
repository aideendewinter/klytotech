/* Klytotech tiles: internal structures shared by the tiles module sources. */
#ifndef KLY_TILES_INTERNAL_H
#define KLY_TILES_INTERNAL_H

#include "kly/log.h"
#include "kly/mem.h"
#include "kly/tiles.h"
#include "kly/wfc.h"

#include <stdarg.h>
#include <stdio.h>

/* ---- 256-bit variant masks ---- */

typedef struct TMask {
    uint64_t w[4];
} TMask;

static inline void tmask_clear(TMask *m) { m->w[0] = m->w[1] = m->w[2] = m->w[3] = 0; }
static inline void tmask_set(TMask *m, uint32_t i) { m->w[i >> 6] |= 1ull << (i & 63); }
static inline void tmask_reset(TMask *m, uint32_t i) { m->w[i >> 6] &= ~(1ull << (i & 63)); }
static inline bool tmask_test(const TMask *m, uint32_t i) { return (m->w[i >> 6] >> (i & 63)) & 1u; }
static inline bool tmask_any(const TMask *m) { return (m->w[0] | m->w[1] | m->w[2] | m->w[3]) != 0; }
static inline bool tmask_eq(const TMask *a, const TMask *b) {
    return a->w[0] == b->w[0] && a->w[1] == b->w[1] && a->w[2] == b->w[2] && a->w[3] == b->w[3];
}
static inline void tmask_and(TMask *a, const TMask *b) {
    a->w[0] &= b->w[0]; a->w[1] &= b->w[1]; a->w[2] &= b->w[2]; a->w[3] &= b->w[3];
}
static inline void tmask_or(TMask *a, const TMask *b) {
    a->w[0] |= b->w[0]; a->w[1] |= b->w[1]; a->w[2] |= b->w[2]; a->w[3] |= b->w[3];
}
static inline void tmask_andnot(TMask *a, const TMask *b) {
    a->w[0] &= ~b->w[0]; a->w[1] &= ~b->w[1]; a->w[2] &= ~b->w[2]; a->w[3] &= ~b->w[3];
}
static inline bool tmask_intersects(const TMask *a, const TMask *b) {
    return ((a->w[0] & b->w[0]) | (a->w[1] & b->w[1]) | (a->w[2] & b->w[2]) | (a->w[3] & b->w[3])) != 0;
}
/* a is a subset of b */
static inline bool tmask_subset(const TMask *a, const TMask *b) {
    return ((a->w[0] & ~b->w[0]) | (a->w[1] & ~b->w[1]) | (a->w[2] & ~b->w[2]) | (a->w[3] & ~b->w[3])) == 0;
}
static inline uint32_t tmask_count(const TMask *m) {
    return (uint32_t)(__builtin_popcountll(m->w[0]) + __builtin_popcountll(m->w[1]) +
                      __builtin_popcountll(m->w[2]) + __builtin_popcountll(m->w[3]));
}
/* Lowest set bit, or -1. */
static inline int32_t tmask_first(const TMask *m) {
    for (int i = 0; i < 4; ++i)
        if (m->w[i]) return i * 64 + __builtin_ctzll(m->w[i]);
    return -1;
}
#define TMASK_FOREACH(m, var)                                                                     \
    for (uint32_t var##_w = 0; var##_w < 4; ++var##_w)                                            \
        for (uint64_t var##_b = (m)->w[var##_w]; var##_b; var##_b &= var##_b - 1)                 \
            for (uint32_t var = var##_w * 64 + (uint32_t)__builtin_ctzll(var##_b), var##_once = 1; \
                 var##_once; var##_once = 0)

/* ---- compiled tileset ---- */

typedef struct LayerTables {
    uint32_t count;
    KlyTileVariant *variants;
    uint32_t *weights;
    TMask *prop[KLY_TILE_FACE_COUNT];   /* prop[f][v]: variants allowed across face f of v */
    TMask all;
    uint32_t layer_tags;           /* union of tags used by this layer's tiles */
    TMask tag[KLY_TILE_MAX_TAGS];
    bool has_corners, has_connects;
    TMask *corners;                /* [256] when has_corners */
    TMask *connects;               /* [256] when has_connects */
    TMask exterior_only;
    TMask grounded;                /* needs support below */
    TMask support;                 /* can support a grounded tile */
    bool has_height;
    TMask height_limited;
    int32_t *height_min, *height_max; /* per variant */
    bool has_need;
    TMask need_any;                /* variants with a must-neighbour rule */
    TMask *need_mask;              /* per variant */
    uint8_t *need_faces;           /* per variant */
    bool has_max;
    uint32_t *tile_max;            /* per tile index (global), 0 = none */
    /* Cross-layer host rules: hosted[h_layer][h] = variants of this layer
     * allowed when h_layer holds variant h in the same cell; hosted_none for
     * an empty host cell. NULL when no variant has a rule on that layer. */
    TMask *hosted[KLY_TILE_LAYER_COUNT];
    TMask hosted_none[KLY_TILE_LAYER_COUNT];
} LayerTables;

struct KlyTilesetCompiled {
    LayerTables layer[KLY_TILE_LAYER_COUNT];
    int16_t *variant_of;           /* [tile * 8 + xform] -> layer variant or -1 */
    uint32_t tile_count;
    uint64_t hash;
};

static inline const LayerTables *tiles_layer(const KlyTileset *ts, uint32_t layer) {
    return &ts->compiled->layer[layer];
}
static inline int32_t tiles_variant_of(const KlyTileset *ts, KlyTileCell c) {
    if (c.tile >= ts->compiled->tile_count) return -1;
    return ts->compiled->variant_of[(uint32_t)c.tile * 8u + (c.xform & KLY_XFORM_MASK)];
}

void tiles_compiled_free(KlyTilesetCompiled *c);
/* kly_tileset_write; without spawns for the solve hash (spawns don't change a solve). */
void tiles_write(const KlyTileset *ts, KlyStrBuf *out, bool spawns);
void tiles_error(KlyTilesetError *err, uint32_t line, const char *fmt, ...) KLY_PRINTF(3, 4);
bool tiles_socket_match(const KlyTileset *ts, KlySocketRef a, KlySocketRef b, bool vertical);
uint8_t tiles_canonical_orient(uint8_t orient, uint8_t symmetry);
void tiles_tiledef_free(KlyTileDef *t);
void tiles_tiledef_init(KlyTileDef *t, const char *name, uint32_t layer);

/* Grid helpers. */
/* Sets every tile of src in dst (whole-grid copy: no box, so tiles at
 * INT32_MAX are included). */
void tiles_grid_merge(KlyTileGrid *dst, const KlyTileGrid *src);
static inline uint64_t tiles_pack_cell(int32_t x, int32_t y, int32_t z) {
    return ((uint64_t)((uint32_t)x & 0x1fffffu)) | ((uint64_t)((uint32_t)y & 0x1fffffu) << 21) |
           ((uint64_t)((uint32_t)z & 0x1fffffu) << 42);
}
static inline int32_t tiles_sext21(uint64_t v) {
    return (int32_t)((uint32_t)(v & 0x1fffffu) << 11) >> 11;
}
static inline KlyIVec3 tiles_unpack_cell(uint64_t k) {
    return kly_iv3(tiles_sext21(k), tiles_sext21(k >> 21), tiles_sext21(k >> 42));
}

/* Formats a cell value as "name@r" / "namem@r!" etc. into out. */
void tiles_format_cell(const KlyTileset *ts, KlyTileCell c, KlyStrBuf *out);
/* Parses a cell token. */
bool tiles_parse_cell(const KlyTileset *ts, const char *tok, KlyTileCell *out, uint32_t *repeat);

/* Zone sections with an intent block (version 3 sidecar): the writer
 * appends intent's bytes (NULL = empty block); the reader returns a reader
 * over the block (empty for older versions). */
void tiles_section_write_bin_ex(const KlyTileGrid *g, const KlyTileset *ts, const KlyTileSection *s,
                                const KlyBinWriter *intent, KlyBinWriter *w);
bool tiles_section_read_bin_ex(KlyTileGrid *g, const KlyTileset *ts, KlyBinReader *r, KlyTilesetError *err,
                               KlyBinReader *intent);

#endif
