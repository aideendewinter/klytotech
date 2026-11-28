/* Klytotech save — entity records: full records, field-level deltas against
 * a baseline record, application onto live entities and validation. */
#include "save_internal.h"

#include <stdio.h>
#include <stdlib.h>

/* ---- serialization contexts ---- */

static uint64_t remap_to_guid(void *user, uint64_t e) {
    KlySave *s = user;
    if (!e || !kly_entity_alive(s->ecs, e)) return 0;
    return kly_entity_guid(s->ecs, e);
}

static uint64_t remap_from_guid(void *user, uint64_t guid) {
    KlySave *s = user;
    KlyEntity e = guid ? kly_entity_by_guid(s->ecs, guid) : 0;
    if (guid && !e) s->unresolved = true; /* not loaded (yet) */
    return e;
}

KlySerialCtx save_write_ctx(KlySave *s) {
    KlySerialCtx c = kly_serial_ctx(kly_ecs_types(s->ecs));
    c.remap_entity = remap_to_guid;
    c.remap_user = s;
    return c;
}

KlySerialCtx save_read_ctx(KlySave *s, KlyStrBuf *warnings) {
    KlySerialCtx c = kly_serial_ctx(kly_ecs_types(s->ecs));
    c.remap_entity = remap_from_guid;
    c.remap_user = s;
    c.warnings = warnings;
    return c;
}

KlySaveProfileKind save_entity_profile(const KlySave *s, KlyEntity e, bool *agent) {
    const KlySaveProfile *p = kly_get_id(s->ecs, e, s->profile_id);
    if (agent) *agent = p ? p->agent : false;
    return p ? p->kind : KLY_SAVE_NONE;
}

uint64_t save_ensure_guid(KlySave *s, KlyEntity e) {
    uint64_t g = kly_entity_guid(s->ecs, e);
    if (!g) {
        g = kly_guid_next(s->ecs);
        kly_entity_set_guid(s->ecs, e, g);
    }
    return g;
}

/* ---- collecting an entity's saveable ids ---- */

typedef struct Item {
    uint8_t code;
    const char *name;
    uint64_t target;
    KlyId id;
    const KlyTypeDesc *type;
} Item;
typedef KlyVec(Item) ItemVec;
typedef KlyVec(KlyId) IdVec;

static void collect_id(KlyId id, void *user) { kly_vec_push((IdVec *)user, id); }

static int cmp_item(const void *a, const void *b) {
    const Item *x = a, *y = b;
    int c = strcmp(x->name, y->name);
    if (c) return c;
    if (x->target != y->target) return x->target < y->target ? -1 : 1;
    return (int)x->code - (int)y->code;
}

static void collect_items(KlySave *s, KlyEntity e, ItemVec *out) {
    KlyEcs *ecs = s->ecs;
    IdVec ids = { 0 };
    kly_entity_each_id(ecs, e, collect_id, &ids);
    for (uint32_t i = 0; i < ids.len; ++i) {
        KlyId id = ids.data[i];
        Item it = { .id = id };
        if (kly_id_is_pair(id)) {
            KlyId rel = kly_pair_rel(id);
            if (rel == KLY_ID(InZone) || kly_map_has(&s->excluded, rel)) continue;
            KlyEntity target = kly_entity_from_index(ecs, kly_pair_target_index(id));
            it.target = target ? kly_entity_guid(ecs, target) : 0;
            if (!it.target) continue; /* targets without a GUID can't be referenced across sessions */
            it.type = kly_component_type(ecs, rel);
            it.code = OP_PAIR;
        } else {
            if (id == KLY_ID(KlyGuid) || kly_map_has(&s->excluded, id)) continue;
            it.type = kly_component_type(ecs, id);
            it.code = it.type->size ? OP_SET : OP_TAG;
        }
        if (!it.type) continue;
        it.name = it.type->name;
        kly_vec_push(out, it);
    }
    kly_vec_free(&ids);
    if (out->len > 1) qsort(out->data, out->len, sizeof(Item), cmp_item);
}

/* ---- writing ---- */

static void op_header(KlyBinWriter *w, uint8_t code, const char *name, uint64_t target) {
    kly_bin_u8(w, code);
    kly_bin_str(w, name);
    if (code == OP_PAIR || code == OP_UNPAIR) kly_bin_u64(w, target);
}

/* Length-prefixed reflected value; returns the top-level field count. */
static uint32_t write_value(KlySave *s, const KlyTypeDesc *t, const void *v, const void *base, KlyBinWriter *w) {
    KlySerialCtx ctx = save_write_ctx(s);
    uint32_t at = kly_bin_reserve_u32(w);
    uint32_t start = w->bytes.len;
    uint32_t n = kly_serial_write_bin(&ctx, t->id, v, base, w);
    kly_bin_patch_u32(w, at, w->bytes.len - start);
    return n;
}

static void write_item_full(KlySave *s, KlyEntity e, const Item *it, KlyBinWriter *w) {
    op_header(w, it->code, it->name, it->target);
    if (it->code == OP_SET) {
        write_value(s, it->type, kly_get_id(s->ecs, e, it->id), NULL, w);
    } else if (it->code == OP_PAIR) {
        const void *v = it->type->size ? kly_get_id(s->ecs, e, it->id) : NULL;
        kly_bin_u8(w, v != NULL);
        if (v) write_value(s, it->type, v, NULL, w);
    }
}

uint32_t save_write_full(KlySave *s, KlyEntity e, KlyBinWriter *w) {
    ItemVec items = { 0 };
    collect_items(s, e, &items);
    kly_bin_u32(w, items.len);
    for (uint32_t i = 0; i < items.len; ++i) write_item_full(s, e, &items.data[i], w);
    uint32_t n = items.len;
    kly_vec_free(&items);
    return n;
}

/* Decodes a saved value into a fresh temporary of the current type. */
static void *decode_temp(KlySave *s, const KlySerialCtx *ctx, const KlyTypeDesc *t, const uint8_t *val,
                         uint32_t len, bool *ok) {
    KlyTypeRegistry *types = kly_ecs_types(s->ecs);
    void *tmp = kly_calloc(1, t->size ? t->size : 1);
    kly_value_init(types, t->id, tmp, 1);
    KlyBinReader r = kly_bin_reader(val, len);
    *ok = kly_serial_read_bin(ctx, t->id, tmp, &r);
    return tmp;
}

static void free_temp(KlySave *s, const KlyTypeDesc *t, void *tmp) {
    kly_value_fini(kly_ecs_types(s->ecs), t->id, tmp, 1);
    kly_free(tmp);
}

static bool op_matches(const SaveOp *op, const Item *it) {
    if (!kly_str_eq_c(op->name, it->name)) return false;
    if (it->code == OP_PAIR) return op->code == OP_PAIR && op->target == it->target;
    return op->code == it->code;
}

uint32_t save_write_delta(KlySave *s, KlyEntity e, const uint8_t *base, uint32_t base_len, KlyBinWriter *w,
                          uint32_t *fields) {
    SaveOpVec bops = { 0 };
    ItemVec items = { 0 };
    if (!save_ops_parse(base, base_len, &bops)) kly_panic("corrupt baseline record");
    collect_items(s, e, &items);
    bool *used = kly_calloc(bops.len ? bops.len : 1, sizeof(bool));
    int32_t *match = kly_alloc(sizeof(int32_t) * (items.len ? items.len : 1));
    for (uint32_t i = 0; i < items.len; ++i) {
        match[i] = -1;
        for (uint32_t j = 0; j < bops.len; ++j)
            if (!used[j] && op_matches(&bops.data[j], &items.data[i])) {
                match[i] = (int32_t)j;
                used[j] = true;
                break;
            }
    }
    uint32_t start = w->bytes.len;
    uint32_t count_at = kly_bin_reserve_u32(w);
    uint32_t count = 0, nfields = 0;
    /* Removals first, so exclusive relationships can be re-added after. */
    for (uint32_t j = 0; j < bops.len; ++j) {
        if (used[j]) continue;
        const SaveOp *op = &bops.data[j];
        char name[256];
        snprintf(name, sizeof name, "%.*s", KLY_STR_ARG(op->name));
        op_header(w, op->code == OP_PAIR ? OP_UNPAIR : OP_REMOVE, name, op->target);
        count++;
    }
    KlySerialCtx rctx = save_read_ctx(s, NULL);
    for (uint32_t i = 0; i < items.len; ++i) {
        const Item *it = &items.data[i];
        if (match[i] < 0) {
            write_item_full(s, e, it, w);
            count++;
            continue;
        }
        const SaveOp *bop = &bops.data[match[i]];
        if (it->code == OP_SET) {
            bool ok;
            void *tmp = decode_temp(s, &rctx, it->type, bop->val, bop->val_len, &ok);
            uint32_t op_start = w->bytes.len;
            op_header(w, OP_SET, it->name, 0);
            uint32_t n = write_value(s, it->type, kly_get_id(s->ecs, e, it->id), tmp, w);
            free_temp(s, it->type, tmp);
            if (n == 0) {
                w->bytes.len = op_start;
            } else {
                count++;
                nfields += n;
            }
        } else if (it->code == OP_PAIR && it->type->size) {
            /* Pair values are rare: compare full encodings. */
            uint32_t op_start = w->bytes.len;
            write_item_full(s, e, it, w);
            /* Skip header (code, name, target, has_value) to reach the value bytes. */
            KlyBinReader r = kly_bin_reader(w->bytes.data + op_start, w->bytes.len - op_start);
            kly_bin_read_u8(&r);
            kly_bin_read_str(&r);
            kly_bin_read_u64(&r);
            bool has = kly_bin_read_u8(&r) != 0;
            uint32_t vlen = has ? kly_bin_read_u32(&r) : 0;
            bool same = has == bop->has_val && vlen == bop->val_len &&
                        (!vlen || memcmp(r.p, bop->val, vlen) == 0);
            if (same) w->bytes.len = op_start;
            else count++;
        }
    }
    if (count) kly_bin_patch_u32(w, count_at, count);
    else w->bytes.len = start;
    if (fields) *fields += nfields;
    kly_free(used);
    kly_free(match);
    kly_vec_free(&bops);
    kly_vec_free(&items);
    return count;
}

/* ---- parsing ---- */

bool save_ops_parse(const uint8_t *ops, size_t len, SaveOpVec *out) {
    KlyBinReader r = kly_bin_reader(ops, len);
    uint32_t n = kly_bin_read_u32(&r);
    if (r.failed || n > kly_bin_remaining(&r)) return false;
    for (uint32_t i = 0; i < n; ++i) {
        SaveOp op = { 0 };
        op.code = kly_bin_read_u8(&r);
        op.name = kly_bin_read_str(&r);
        if (op.code < OP_SET || op.code > OP_UNPAIR || op.name.len == 0) return false;
        if (op.code == OP_PAIR || op.code == OP_UNPAIR) op.target = kly_bin_read_u64(&r);
        if (op.code == OP_PAIR) op.has_val = kly_bin_read_u8(&r) != 0;
        if (op.code == OP_SET) op.has_val = true;
        if (op.has_val) {
            op.val_len = kly_bin_read_u32(&r);
            op.val = kly_bin_read_bytes(&r, op.val_len);
        }
        if (r.failed) return false;
        kly_vec_push(out, op);
    }
    return !r.failed && r.p == r.end;
}

void save_ops_names(const uint8_t *ops, uint32_t len, void (*fn)(KlyStr name, void *u), void *u) {
    SaveOpVec v = { 0 };
    if (save_ops_parse(ops, len, &v))
        for (uint32_t i = 0; i < v.len; ++i) fn(v.data[i].name, u);
    kly_vec_free(&v);
}

static KlyId lookup(KlySave *s, KlyStr name) {
    char buf[256];
    if (name.len >= sizeof buf) return 0;
    memcpy(buf, name.ptr, name.len);
    buf[name.len] = 0;
    return kly_component_lookup(s->ecs, buf);
}

/* ---- applying ---- */

/* One op onto a live entity. Returns false when an entity reference in it
 * (the relation's target, an entity field) names an entity that isn't
 * loaded: the op is applied without it. */
static bool apply_op(KlySave *s, KlyEntity e, const SaveOp *op, const KlySerialCtx *ctx) {
    KlyEcs *ecs = s->ecs;
    KlyId comp = lookup(s, op->name);
    if (!comp) {
        kly_log_debug("save: unknown component '%.*s' skipped", KLY_STR_ARG(op->name));
        return true;
    }
    const KlyTypeDesc *t = kly_component_type(ecs, comp);
    s->unresolved = false;
    switch (op->code) {
    case OP_SET:
        if (!t->size) {
            kly_add_id(ecs, e, comp);
        } else {
            void *p = kly_ensure_id(ecs, e, comp);
            KlyBinReader r = kly_bin_reader(op->val, op->val_len);
            if (!kly_serial_read_bin(ctx, t->id, p, &r)) kly_log_warn("save: could not read %s", t->name);
        }
        break;
    case OP_TAG: kly_add_id(ecs, e, comp); break;
    case OP_REMOVE: kly_remove_id(ecs, e, comp); break;
    case OP_PAIR:
    case OP_UNPAIR: {
        KlyEntity target = kly_entity_by_guid(ecs, op->target);
        if (!target) {
            /* An unpair needs nothing: without its target there is no pair. */
            kly_log_debug("save: pair target %llu of %s not loaded", (unsigned long long)op->target, t->name);
            return op->code == OP_UNPAIR;
        }
        KlyId pair = kly_pair(comp, target);
        if (op->code == OP_UNPAIR) {
            kly_remove_id(ecs, e, pair);
            break;
        }
        kly_add_id(ecs, e, pair);
        if (op->has_val && t->size) {
            void *p = kly_get_mut_id(ecs, e, pair);
            KlyBinReader r = kly_bin_reader(op->val, op->val_len);
            if (p && !kly_serial_read_bin(ctx, t->id, p, &r)) kly_log_warn("save: could not read %s", t->name);
        }
        break;
    }
    default: break;
    }
    return !s->unresolved;
}

/* The op as a record of its own. */
static void write_one_op(const SaveOp *op, ByteVec *out) {
    KlyBinWriter w = { 0 };
    kly_bin_u32(&w, 1);
    kly_bin_u8(&w, op->code);
    kly_bin_varu(&w, op->name.len);
    kly_bin_bytes(&w, op->name.ptr, op->name.len);
    if (op->code == OP_PAIR || op->code == OP_UNPAIR) kly_bin_u64(&w, op->target);
    if (op->code == OP_PAIR) kly_bin_u8(&w, op->has_val);
    if (op->has_val) {
        kly_bin_u32(&w, op->val_len);
        kly_bin_bytes(&w, op->val, op->val_len);
    }
    out->data = w.bytes.data;
    out->len = w.bytes.len;
    out->cap = w.bytes.cap;
}

void save_ops_apply(KlySave *s, KlyEntity e, const uint8_t *ops, uint32_t len, KlyStrBuf *warnings) {
    SaveOpVec v = { 0 };
    if (!save_ops_parse(ops, len, &v)) {
        kly_log_error("save: corrupt record for entity %llu", (unsigned long long)kly_entity_guid(s->ecs, e));
        kly_vec_free(&v);
        return;
    }
    KlySerialCtx ctx = save_read_ctx(s, warnings);
    uint64_t g = kly_entity_guid(s->ecs, e);
    for (uint32_t i = 0; i < v.len; ++i) {
        if (apply_op(s, e, &v.data[i], &ctx) || !g || s->retrying) continue;
        /* Its reference may be to an entity of a zone that loads next:
         * retried when zones load, until kly_save_drop_unresolved. */
        SavePending *p = kly_vec_push_zero(&s->pending);
        p->guid = g;
        p->zone = save_zone_of(s, e);
        write_one_op(&v.data[i], &p->op);
    }
    kly_vec_free(&v);
}

void save_retry_pending(KlySave *s) {
    if (!s->pending.len) return;
    KlySerialCtx ctx = save_read_ctx(s, NULL);
    s->retrying = true;
    uint32_t out = 0;
    for (uint32_t i = 0; i < s->pending.len; ++i) {
        SavePending *p = &s->pending.data[i];
        KlyEntity e = kly_entity_by_guid(s->ecs, p->guid);
        SaveOpVec v = { 0 };
        bool done = !e || !save_ops_parse(p->op.data, p->op.len, &v) || v.len != 1 || apply_op(s, e, &v.data[0], &ctx);
        kly_vec_free(&v);
        if (done) kly_vec_free(&p->op);
        else s->pending.data[out++] = *p;
    }
    s->pending.len = out;
    s->retrying = false;
}

void save_pending_drop_zone(KlySave *s, uint64_t zone) {
    uint32_t out = 0;
    for (uint32_t i = 0; i < s->pending.len; ++i) {
        if (s->pending.data[i].zone == zone) kly_vec_free(&s->pending.data[i].op);
        else s->pending.data[out++] = s->pending.data[i];
    }
    s->pending.len = out;
}

void kly_save_drop_unresolved(KlySave *s) {
    if (!s->pending.len) return;
    kly_log_debug("save: %u references to entities that didn't load dropped", s->pending.len);
    for (uint32_t i = 0; i < s->pending.len; ++i) kly_vec_free(&s->pending.data[i].op);
    kly_vec_clear(&s->pending);
}

uint32_t kly_save_unresolved_count(const KlySave *s) { return s->pending.len; }


void save_strip_to(KlySave *s, KlyEntity e, const uint8_t *ops, uint32_t len) {
    SaveOpVec v = { 0 };
    ItemVec items = { 0 };
    save_ops_parse(ops, len, &v);
    collect_items(s, e, &items);
    for (uint32_t i = 0; i < items.len; ++i) {
        bool keep = false;
        for (uint32_t j = 0; j < v.len && !keep; ++j) keep = op_matches(&v.data[j], &items.data[i]);
        if (!keep) kly_remove_id(s->ecs, e, items.data[i].id);
    }
    kly_vec_free(&v);
    kly_vec_free(&items);
}

bool save_ops_validate(KlySave *s, const uint8_t *ops, uint32_t len, KlyStrBuf *warnings) {
    SaveOpVec v = { 0 };
    if (!save_ops_parse(ops, len, &v)) {
        kly_vec_free(&v);
        return false;
    }
    KlySerialCtx ctx = kly_serial_ctx(kly_ecs_types(s->ecs));
    ctx.warnings = warnings;
    bool ok = true;
    for (uint32_t i = 0; i < v.len && ok; ++i) {
        const SaveOp *op = &v.data[i];
        KlyId comp = lookup(s, op->name);
        if (!comp) {
            if (warnings)
                kly_sb_appendf(warnings, "component '%.*s' is not registered; its saved data is skipped\n",
                               KLY_STR_ARG(op->name));
            continue;
        }
        const KlyTypeDesc *t = kly_component_type(s->ecs, comp);
        if (!op->has_val || !t->size) continue;
        void *tmp = decode_temp(s, &ctx, t, op->val, op->val_len, &ok);
        free_temp(s, t, tmp);
    }
    kly_vec_free(&v);
    return ok;
}
