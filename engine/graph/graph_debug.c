/* Klytotech node graphs — live-debug state and its IPC wire format.
 *
 * Wire format: u32 magic "KGDB", varu version, varu count, then per report
 * varu frame, varu node, str pin ("" = activation), u8 kind, value. */
#include "graph_internal.h"

#define DEBUG_MAGIC 0x4244474bu /* "KGDB" little-endian */
#define DEBUG_VERSION 1u

typedef struct DbgPin {
    char *name;
    KlyGraphValue value;
    uint64_t frame;
} DbgPin;

typedef struct DbgNode {
    KlyGraphId id;
    uint64_t last_frame;
    uint64_t hits;
    bool active_seen;
    KlyVec(DbgPin) pins;
} DbgNode;

struct KlyGraphDebug {
    KlyMap index; /* node id -> slot */
    KlyVec(DbgNode) nodes;
    uint64_t frame;
};

KlyGraphDebug *kly_graph_debug_create(void) { return KLY_NEW(KlyGraphDebug); }

void kly_graph_debug_clear(KlyGraphDebug *d) {
    kly_vec_foreach(DbgNode, n, &d->nodes) {
        kly_vec_foreach(DbgPin, p, &n->pins) kly_free(p->name);
        kly_vec_free(&n->pins);
    }
    kly_vec_clear(&d->nodes);
    kly_map_clear(&d->index);
    d->frame = 0;
}

void kly_graph_debug_destroy(KlyGraphDebug *d) {
    if (!d) return;
    kly_graph_debug_clear(d);
    kly_vec_free(&d->nodes);
    kly_map_free(&d->index);
    kly_free(d);
}

static DbgNode *dbg_node(const KlyGraphDebug *d, KlyGraphId id, bool create) {
    uint64_t slot;
    if (kly_map_get(&d->index, id, &slot)) return &d->nodes.data[slot];
    if (!create) return NULL;
    KlyGraphDebug *m = (KlyGraphDebug *)d;
    kly_map_set(&m->index, id, m->nodes.len);
    DbgNode *n = kly_vec_push_zero(&m->nodes);
    n->id = id;
    return n;
}

void kly_graph_debug_apply(KlyGraphDebug *d, const KlyGraphDebugReport *r) {
    if (!r->node) return;
    if (r->frame > d->frame) d->frame = r->frame;
    DbgNode *n = dbg_node(d, r->node, true);
    if (!r->pin) {
        n->hits++;
        n->active_seen = true;
        if (r->frame > n->last_frame) n->last_frame = r->frame;
        return;
    }
    kly_vec_foreach(DbgPin, p, &n->pins) if (strcmp(p->name, r->pin) == 0) {
        if (r->frame >= p->frame) {
            p->value = r->value;
            p->frame = r->frame;
        }
        return;
    }
    kly_vec_push(&n->pins, (DbgPin){ kly_strdup(r->pin), r->value, r->frame });
}

uint64_t kly_graph_debug_frame(const KlyGraphDebug *d) { return d->frame; }

bool kly_graph_debug_active(const KlyGraphDebug *d, KlyGraphId node, uint64_t frames) {
    const DbgNode *n = dbg_node(d, node, false);
    return n && n->active_seen && n->last_frame + frames >= d->frame;
}

uint64_t kly_graph_debug_hits(const KlyGraphDebug *d, KlyGraphId node) {
    const DbgNode *n = dbg_node(d, node, false);
    return n ? n->hits : 0;
}

bool kly_graph_debug_pin(const KlyGraphDebug *d, KlyGraphId node, const char *pin, KlyGraphValue *out) {
    const DbgNode *n = dbg_node(d, node, false);
    if (!n) return false;
    kly_vec_foreach(DbgPin, p, &n->pins) if (strcmp(p->name, pin) == 0) {
        *out = p->value;
        return true;
    }
    return false;
}

void kly_graph_debug_encode(const KlyGraphDebugReport *reports, uint32_t count, KlyBinWriter *w) {
    kly_bin_u32(w, DEBUG_MAGIC);
    kly_bin_varu(w, DEBUG_VERSION);
    kly_bin_varu(w, count);
    for (uint32_t i = 0; i < count; ++i) {
        const KlyGraphDebugReport *r = &reports[i];
        kly_bin_varu(w, r->frame);
        kly_bin_varu(w, r->node);
        kly_bin_str(w, r->pin ? r->pin : "");
        kly_bin_u8(w, (uint8_t)r->value.kind);
        switch (r->value.kind) {
        case KLY_GRAPH_VALUE_BOOL:
        case KLY_GRAPH_VALUE_INT: kly_bin_vari(w, r->value.i); break;
        case KLY_GRAPH_VALUE_FLOAT: kly_bin_f32(w, r->value.f[0]); break;
        case KLY_GRAPH_VALUE_VEC4:
            for (int k = 0; k < 4; ++k) kly_bin_f32(w, r->value.f[k]);
            break;
        default: break;
        }
    }
}

bool kly_graph_debug_decode(KlyGraphDebug *d, const void *data, size_t size) {
    KlyBinReader r = kly_bin_reader(data, size);
    if (kly_bin_read_u32(&r) != DEBUG_MAGIC || kly_bin_read_varu(&r) != DEBUG_VERSION || r.failed) return false;
    uint64_t count = kly_bin_read_varu(&r);
    char pin[128];
    for (uint64_t i = 0; i < count && !r.failed; ++i) {
        KlyGraphDebugReport rep = { 0 };
        rep.frame = kly_bin_read_varu(&r);
        uint64_t node = kly_bin_read_varu(&r);
        KlyStr name = kly_bin_read_str(&r);
        rep.value.kind = (KlyGraphValueKind)kly_bin_read_u8(&r);
        switch (rep.value.kind) {
        case KLY_GRAPH_VALUE_NONE: break;
        case KLY_GRAPH_VALUE_BOOL:
        case KLY_GRAPH_VALUE_INT: rep.value.i = kly_bin_read_vari(&r); break;
        case KLY_GRAPH_VALUE_FLOAT: rep.value.f[0] = kly_bin_read_f32(&r); break;
        case KLY_GRAPH_VALUE_VEC4:
            for (int k = 0; k < 4; ++k) rep.value.f[k] = kly_bin_read_f32(&r);
            break;
        default: return false;
        }
        if (r.failed || node > UINT32_MAX || name.len >= sizeof pin) return false;
        memcpy(pin, name.ptr, name.len);
        pin[name.len] = 0;
        rep.node = (KlyGraphId)node;
        rep.pin = name.len ? pin : NULL;
        kly_graph_debug_apply(d, &rep);
    }
    return !r.failed;
}
