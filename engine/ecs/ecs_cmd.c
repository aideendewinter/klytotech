/* Klytotech ECS — deferred command buffers.
 *
 * Flushing applies the commands of a list of buffers (one system's batches,
 * in batch order) in recorded order. Batches are contiguous slices of the
 * system's chunks, so the concatenated order is the same however the work
 * was split across threads, and structural effects that span entities
 * (deleting a target, then pairing with it) match immediate mode.
 *
 * Provisional handles resolve per buffer: an entity created in a buffer is
 * created when its CMD_NEW applies, before any later command that names it,
 * either as the subject or as a pair target (KLY_PAIR_PROVISIONAL). */
#include "ecs_internal.h"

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

static bool id_has_provisional_target(KlyId id) {
    return kly_id_is_pair(id) && (kly_pair_target_index(id) & KLY_PAIR_PROVISIONAL);
}

void cmd_push(CmdBuf *b, CmdKind kind, KlyEntity e, KlyId id, void *data) {
    /* A pair carries only the provisional slot, not the buffer: catch slots
     * this buffer never handed out (a handle from another scope) here. */
    if (id_has_provisional_target(id) && (kly_pair_target_index(id) & ~KLY_PAIR_PROVISIONAL) >= b->provisional_count)
        kly_panic("pair targets a provisional entity from another command buffer");
    kly_vec_push(&b->cmds, (Cmd){ (uint8_t)kind, e, id, data, b->cmds.len });
}

KlyEntity cmd_new(KlyEcs *ecs, CmdBuf *b) {
    KLY_UNUSED(ecs);
    KLY_CHECK(b->provisional_count < KLY_PAIR_PROVISIONAL - 1);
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

/* Maps a provisional handle (as a subject or pair target) to the entity
 * created for it; 0 if it was never created or has died since, in which case
 * the command is dropped, as it would be for a dead entity immediately. */
static KlyEntity resolve_entity(const KlyEcs *ecs, const CmdBuf *b, const KlyEntity *resolved, KlyEntity e) {
    if (!(e & KLY_ENTITY_PROVISIONAL)) return e;
    if (((e >> PROV_BUF_SHIFT) & PROV_BUF_MASK) != b->buffer_id)
        kly_panic("provisional entity used outside the command buffer that created it");
    uint32_t local = (uint32_t)e;
    KlyEntity r = local < b->provisional_count ? resolved[local] : 0;
    return kly_entity_alive(ecs, r) ? r : 0;
}

static bool resolve_id(const KlyEcs *ecs, const CmdBuf *b, const KlyEntity *resolved, KlyId *id) {
    if (!id_has_provisional_target(*id)) return true;
    uint32_t local = kly_pair_target_index(*id) & ~KLY_PAIR_PROVISIONAL;
    KlyEntity t = local < b->provisional_count ? resolved[local] : 0;
    if (!kly_entity_alive(ecs, t)) return false;
    *id = (*id & ~0xffffffffull) | kly_entity_index(t);
    return true;
}

/* KlyEntity fields of a staged value that hold a provisional handle of
 * this buffer get the entity created for it (0 if it was never created or
 * has died), so a value set while deferred can name an entity made in the
 * same scope (a prefab's entities pointing at each other). */
static void resolve_value_refs(const KlyEcs *ecs, const CmdBuf *b, const KlyEntity *resolved, const KlyTypeDesc *t,
                               void *p, uint32_t depth) {
    if (!t || depth > 32) return;
    switch (t->kind) {
    case KLY_KIND_PRIMITIVE: {
        if (t->id != KLY_TYPE_ENTITY) return;
        KlyEntity e = *(KlyEntity *)p;
        if ((e & KLY_ENTITY_PROVISIONAL) && ((e >> PROV_BUF_SHIFT) & PROV_BUF_MASK) == b->buffer_id)
            *(KlyEntity *)p = resolve_entity(ecs, b, resolved, e);
        return;
    }
    case KLY_KIND_VECTOR: {
        KlyVecRaw *v = p;
        const KlyTypeDesc *el = t->elem_desc;
        for (uint32_t i = 0; el && i < v->len; ++i)
            resolve_value_refs(ecs, b, resolved, el, (unsigned char *)v->data + (size_t)i * el->size, depth + 1);
        return;
    }
    case KLY_KIND_STRUCT:
        for (uint32_t i = 0; i < t->field_count; ++i) {
            const KlyFieldDesc *f = &t->fields[i];
            const KlyTypeDesc *ft = f->type_desc;
            if (!ft || (ft->kind == KLY_KIND_PRIMITIVE && ft->id != KLY_TYPE_ENTITY)) continue;
            uint32_t n = f->count ? f->count : 1;
            for (uint32_t k = 0; k < n; ++k)
                resolve_value_refs(ecs, b, resolved, ft, (unsigned char *)p + f->offset + (size_t)k * ft->size, depth + 1);
        }
        return;
    default: return;
    }
}

static void drop_staged(KlyEcs *ecs, Cmd *c) {
    if (c->kind != CMD_SET || !c->data) return;
    const KlyTypeDesc *type = ecs_id_type(ecs, c->id);
    if (type) kly_value_fini(ecs->types, type->id, c->data, 1);
    c->data = NULL;
}

static void apply_buffer(KlyEcs *ecs, CmdBuf *b) {
    if (!b->cmds.len) return;
    KlyEntity *resolved = b->provisional_count ? kly_calloc(b->provisional_count, sizeof(KlyEntity)) : NULL;
    KlyVec(KlyEntity) parented = { 0 }; /* put under a parent: a sibling order after the commands */
    for (uint32_t k = 0; k < b->cmds.len; ++k) {
        Cmd *c = &b->cmds.data[k];
        if (c->kind == CMD_NEW) {
            resolved[(uint32_t)c->e] = ecs_new_now(ecs);
            continue;
        }
        KlyEntity e = resolve_entity(ecs, b, resolved, c->e);
        KlyId id = c->id;
        if (!resolve_id(ecs, b, resolved, &id)) {
            kly_log_warn("command on a pair whose provisional target was deleted ignored");
            drop_staged(ecs, c);
            continue;
        }
        switch ((CmdKind)c->kind) {
        case CMD_NEW: break;
        case CMD_NEW_AT:
            if (!ecs_new_at_now(ecs, e))
                kly_log_error("deferred kly_entity_new_at(%u): index taken before the command applied", kly_entity_index(e));
            break;
        case CMD_DELETE: ecs_delete_now(ecs, e); break;
        case CMD_ADD:
            ecs_add_now(ecs, e, id);
            if (kly_id_is_pair(id) && kly_pair_rel(id) == KLY_ID(ChildOf)) kly_vec_push(&parented, e);
            break;
        case CMD_REMOVE: ecs_remove_now(ecs, e, id); break;
        case CMD_SET:
            if (b->provisional_count && c->data) resolve_value_refs(ecs, b, resolved, ecs_id_type(ecs, c->id), c->data, 0);
            ecs_set_move_now(ecs, e, id, c->data);
            c->data = NULL; /* moved (or destroyed) */
            break;
        }
    }
    kly_free(resolved);
    if (parented.len) ecs_sibling_fill(ecs, parented.data, parented.len);
    kly_vec_free(&parented);
}

static void apply_buffers(KlyEcs *ecs, CmdBuf **bufs, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) apply_buffer(ecs, bufs[i]);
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
