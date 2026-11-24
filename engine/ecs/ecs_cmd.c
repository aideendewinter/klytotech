/* Klytotech ECS — deferred command buffers.
 *
 * Flushing applies the commands of a list of buffers (one system's batches,
 * in batch order) sorted by entity id. Commands for the same entity keep
 * their recorded order, so the result never depends on which thread
 * recorded what or how work was split into batches. */
#include "ecs_internal.h"

#include <stdlib.h>

static _Thread_local KlyEcs *tls_ecs;
static _Thread_local CmdBuf *tls_buf;

#define PROV_BUF_SHIFT 32
#define PROV_BUF_MASK 0x3fffffffull

CmdBuf *ecs_current_buffer(KlyEcs *ecs) {
    if (tls_ecs == ecs && tls_buf) return tls_buf;
    if (ecs->defer_depth > 0) return &ecs->main_buf;
    return NULL;
}

ThreadBuf ecs_set_thread_buffer(KlyEcs *ecs, CmdBuf *b) {
    ThreadBuf prev = { tls_ecs, tls_buf };
    tls_ecs = b ? ecs : NULL;
    tls_buf = b;
    return prev;
}

void ecs_restore_thread_buffer(ThreadBuf prev) {
    tls_ecs = prev.ecs;
    tls_buf = prev.buf;
}

bool kly_ecs_is_deferred(const KlyEcs *ecs) {
    return ecs->defer_depth > 0 || (tls_ecs == ecs && tls_buf);
}

CmdBuf *ecs_buf_acquire(KlyEcs *ecs) {
    CmdBuf *b;
    if (ecs->buf_pool.len) {
        b = kly_vec_pop(&ecs->buf_pool);
    } else {
        b = KLY_NEW(CmdBuf);
        kly_arena_init(&b->data, 16 * 1024);
    }
    b->buffer_id = (ecs->next_buffer_id++) & (uint32_t)PROV_BUF_MASK;
    return b;
}

void ecs_buf_release(KlyEcs *ecs, CmdBuf *b) {
    ecs_buf_reset(ecs, b);
    kly_vec_push(&ecs->buf_pool, b);
}

void ecs_buf_reset(KlyEcs *ecs, CmdBuf *b) {
    for (uint32_t i = 0; i < b->cmds.len; ++i) {
        Cmd *c = &b->cmds.data[i];
        if (c->kind == CMD_SET && c->data) {
            const KlyTypeDesc *type = ecs_id_type(ecs, c->id);
            if (type) kly_value_fini(ecs->types, type->id, c->data, 1);
            c->data = NULL;
        }
    }
    kly_vec_clear(&b->cmds);
    kly_arena_reset(&b->data);
    b->provisional_count = 0;
}

void cmd_push(CmdBuf *b, CmdKind kind, KlyEntity e, KlyId id, void *data) {
    kly_vec_push(&b->cmds, (Cmd){ (uint8_t)kind, e, id, data, b->cmds.len });
}

KlyEntity cmd_new(KlyEcs *ecs, CmdBuf *b) {
    KLY_UNUSED(ecs);
    KlyEntity e = KLY_ENTITY_PROVISIONAL | ((uint64_t)(b->buffer_id & PROV_BUF_MASK) << PROV_BUF_SHIFT) |
                  b->provisional_count++;
    cmd_push(b, CMD_NEW, e, 0, NULL);
    return e;
}

void *cmd_stage(KlyEcs *ecs, CmdBuf *b, KlyId id) {
    const KlyTypeDesc *type = ecs_id_type(ecs, id);
    KLY_CHECK(type);
    void *p = kly_arena_alloc(&b->data, type->size, type->align ? type->align : 1);
    if (type->needs_ctor) kly_value_init(ecs->types, type->id, p, 1);
    return p;
}

typedef struct CmdRef {
    uint64_t key_hi;  /* 0 = real entity, 1 + buffer slot = provisional */
    uint64_t key_lo;  /* entity index or provisional local index */
    uint32_t buf;
    uint32_t cmd;
} CmdRef;

static int cmp_ref(const void *pa, const void *pb) {
    const CmdRef *a = pa, *b = pb;
    if (a->key_hi != b->key_hi) return a->key_hi < b->key_hi ? -1 : 1;
    if (a->key_lo != b->key_lo) return a->key_lo < b->key_lo ? -1 : 1;
    if (a->buf != b->buf) return a->buf < b->buf ? -1 : 1;
    return a->cmd < b->cmd ? -1 : a->cmd > b->cmd;
}

static void apply_buffers(KlyEcs *ecs, CmdBuf **bufs, uint32_t count) {
    uint32_t total = 0;
    for (uint32_t i = 0; i < count; ++i) total += bufs[i]->cmds.len;
    if (!total) return;
    CmdRef *refs = kly_alloc(sizeof(CmdRef) * total);
    KlyEntity **resolved = kly_alloc(sizeof(KlyEntity *) * count);
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; ++i) {
        CmdBuf *b = bufs[i];
        resolved[i] = b->provisional_count ? kly_calloc(b->provisional_count, sizeof(KlyEntity)) : NULL;
        for (uint32_t j = 0; j < b->cmds.len; ++j) {
            KlyEntity e = b->cmds.data[j].e;
            CmdRef r = { 0, kly_entity_index(e), i, j };
            if (e & KLY_ENTITY_PROVISIONAL) {
                if (((e >> PROV_BUF_SHIFT) & PROV_BUF_MASK) != b->buffer_id)
                    kly_panic("provisional entity used outside the command buffer that created it");
                r.key_hi = 1 + i;
                r.key_lo = (uint32_t)e;
            }
            refs[n++] = r;
        }
    }
    qsort(refs, n, sizeof(CmdRef), cmp_ref);
    for (uint32_t k = 0; k < n; ++k) {
        CmdBuf *b = bufs[refs[k].buf];
        Cmd *c = &b->cmds.data[refs[k].cmd];
        KlyEntity e = c->e;
        if (e & KLY_ENTITY_PROVISIONAL) e = c->kind == CMD_NEW ? 0 : resolved[refs[k].buf][(uint32_t)c->e];
        switch ((CmdKind)c->kind) {
        case CMD_NEW: resolved[refs[k].buf][(uint32_t)c->e] = ecs_new_now(ecs); break;
        case CMD_DELETE: ecs_delete_now(ecs, e); break;
        case CMD_ADD: ecs_add_now(ecs, e, c->id); break;
        case CMD_REMOVE: ecs_remove_now(ecs, e, c->id); break;
        case CMD_SET:
            ecs_set_move_now(ecs, e, c->id, c->data);
            c->data = NULL; /* moved (or destroyed) */
            break;
        }
    }
    for (uint32_t i = 0; i < count; ++i) kly_free(resolved[i]);
    kly_free(resolved);
    kly_free(refs);
}

static void flush_main(KlyEcs *ecs) {
    /* Observers fired while applying record into main_buf; loop until quiet. */
    for (int guard = 0; ecs->main_buf.cmds.len; ++guard) {
        if (guard > 1000) kly_panic("observer feedback loop while flushing commands");
        CmdBuf *snap = ecs_buf_acquire(ecs);
        CmdBuf tmp = *snap;
        *snap = ecs->main_buf;
        ecs->main_buf = tmp;
        ecs->main_buf.buffer_id = (ecs->next_buffer_id++) & (uint32_t)PROV_BUF_MASK;
        apply_buffers(ecs, &snap, 1);
        ecs_buf_release(ecs, snap);
    }
}

void ecs_flush_buffers(KlyEcs *ecs, CmdBuf **bufs, uint32_t count) {
    bool outer = !ecs->flushing;
    ecs->flushing = true;
    apply_buffers(ecs, bufs, count);
    for (uint32_t i = 0; i < count; ++i) ecs_buf_reset(ecs, bufs[i]);
    if (outer) {
        flush_main(ecs);
        ecs->flushing = false;
    }
}

void ecs_flush_pending(KlyEcs *ecs) {
    if (ecs->defer_depth == 0 && !(tls_ecs == ecs && tls_buf) && !ecs->flushing && ecs->main_buf.cmds.len) {
        ecs->flushing = true;
        flush_main(ecs);
        ecs->flushing = false;
    }
}

void kly_ecs_defer_begin(KlyEcs *ecs) { ecs->defer_depth++; }

void kly_ecs_defer_end(KlyEcs *ecs) {
    KLY_CHECK(ecs->defer_depth > 0);
    if (--ecs->defer_depth == 0) ecs_flush_pending(ecs);
}
