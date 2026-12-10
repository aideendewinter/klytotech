/* Klytotech editor — undo / redo over the type registry (kly/editor_undo.h).
 *
 * Every operation addresses entities by GUID. Field changes are pairs of
 * reflected binary deltas; structural edits store reflected snapshots. */
#include "kly/editor_undo.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/serial.h"

#include <stdio.h>

typedef enum OpKind { OP_FIELDS, OP_CREATE, OP_DELETE, OP_ADD, OP_REMOVE, OP_CUSTOM } OpKind;

/* One entity of a snapshot: handle, GUID, name and every id it holds. */
typedef struct SnapId {
    KlyId id;
    bool has_value;
    KlyBinWriter value;     /* full reflected value (no baseline) */
} SnapId;
typedef struct SnapEntity {
    KlyEntity handle;
    uint64_t guid;
    char *name;
    KlyVec(SnapId) ids;
} SnapEntity;
typedef KlyVec(SnapEntity) Snapshot;

typedef struct Op {
    OpKind kind;
    uint64_t guid;
    KlyId comp;
    KlyBinWriter before, after;  /* FIELDS: deltas; ADD/REMOVE: value in `after` / `before` */
    void *orig;                  /* FIELDS while a group is open: value before the group */
    const KlyTypeDesc *orig_desc; /* the layout orig was made with */
    Snapshot snap;               /* CREATE / DELETE */
    KlyUndoCommandDesc custom;
} Op;

typedef struct Entry {
    char label[64];
    KlyVec(Op) ops;
} Entry;

typedef struct Capture {
    KlyEntity e;
    KlyId comp;
    void *value;
    const KlyTypeDesc *desc;     /* the component's layout when captured */
} Capture;

struct KlyUndoStack {
    KlyEcs *ecs;
    KlyVec(Entry) entries;
    uint32_t cursor;           /* entries [0, cursor) are applied */
    int depth;
    Entry pending;
    bool has_pending;
    KlyVec(Capture) caps;
    uint64_t revision;
    KlyVec(KlyEntity) last;
};

static KlySerialCtx ctx_of(KlyUndoStack *u) {
    KlySerialCtx c = kly_serial_ctx(kly_ecs_types(u->ecs));
    c.skip_transient = false;    /* undo restores transient fields too */
    return c;
}

static uint64_t ensure_guid(KlyUndoStack *u, KlyEntity e) {
    uint64_t g = kly_entity_guid(u->ecs, e);
    if (!g) {
        g = kly_guid_random(); // determinism: editor authoring GUID (never simulation)
        kly_entity_set_guid(u->ecs, e, g);
    }
    return g;
}

static void note(KlyUndoStack *u, KlyEntity e) {
    kly_vec_foreach(KlyEntity, x, &u->last) if (*x == e) return;
    kly_vec_push(&u->last, e);
}

/* ---- snapshots ---- */

static void snap_free(Snapshot *s) {
    kly_vec_foreach(SnapEntity, se, s) {
        kly_vec_foreach(SnapId, si, &se->ids) kly_bin_free(&si->value);
        kly_vec_free(&se->ids);
        kly_free(se->name);
    }
    kly_vec_free(s);
}

typedef struct IdCollect {
    KlyVec(KlyId) ids;
} IdCollect;
static void collect_id(KlyId id, void *user) { kly_vec_push(&((IdCollect *)user)->ids, id); }

static void snap_entity(KlyUndoStack *u, KlyEntity e, Snapshot *out) {
    SnapEntity se = { .handle = e, .guid = ensure_guid(u, e) };
    const char *nm = kly_entity_name(u->ecs, e);
    se.name = nm ? kly_strdup(nm) : NULL;
    IdCollect ic = { 0 };
    kly_entity_each_id(u->ecs, e, collect_id, &ic);
    KlySerialCtx sc = ctx_of(u);
    kly_vec_foreach(KlyId, idp, &ic.ids) {
        KlyId id = *idp;
        if (id == KLY_ID(KlyGuid) || id == KLY_ID(KlyName)) continue; /* restored through their APIs */
        SnapId si = { .id = id };
        const void *v = kly_get_id(u->ecs, e, id);
        const KlyTypeDesc *t = kly_component_type(u->ecs, kly_id_is_pair(id) ? kly_pair_rel(id) : id);
        if (v && t && t->size) {
            si.has_value = true;
            kly_serial_write_bin(&sc, t->id, v, NULL, &si.value);
        }
        kly_vec_push(&se.ids, si);
    }
    kly_vec_free(&ic.ids);
    kly_vec_push(out, se);
}

/* The entity and its ChildOf descendants, parents first. */
static void snap_tree(KlyUndoStack *u, KlyEntity root, Snapshot *out) {
    KlyVec(KlyEntity) todo = { 0 };
    kly_vec_push(&todo, root);
    KlyQuery *q = kly_query_new(u->ecs, &(KlyQueryDesc){ .terms = { { kly_pair_wildcard(KLY_ID(ChildOf)), KLY_ACCESS_NONE } } });
    for (uint32_t i = 0; i < todo.len; i++) {
        KlyEntity e = todo.data[i];
        snap_entity(u, e, out);
        for (KlyIter it = kly_query_iter(u->ecs, q); kly_query_next(&it);) {
            if (kly_pair_target_index(it.ids[0]) != kly_entity_index(e)) continue;
            for (uint32_t r = 0; r < it.count; r++) kly_vec_push(&todo, it.entities[r]);
        }
    }
    kly_query_free(u->ecs, q);
    kly_vec_free(&todo);
}

static void snap_restore(KlyUndoStack *u, const Snapshot *s) {
    KlySerialCtx sc = ctx_of(u);
    kly_vec_foreach(SnapEntity, se, s) {
        KlyEntity e = se->handle;
        if (kly_entity_alive(u->ecs, e) || !kly_entity_new_at(u->ecs, e)) e = kly_entity_new(u->ecs);
        kly_entity_set_guid(u->ecs, e, se->guid);
        if (se->name) kly_entity_set_name(u->ecs, e, se->name);
        kly_vec_foreach(SnapId, si, &se->ids) {
            if (!si->has_value) {
                kly_add_id(u->ecs, e, si->id);
                continue;
            }
            const KlyTypeDesc *t = kly_component_type(u->ecs, kly_id_is_pair(si->id) ? kly_pair_rel(si->id) : si->id);
            void *dst = kly_ensure_id(u->ecs, e, si->id);
            if (dst && t) {
                KlyBinReader r = kly_bin_reader(si->value.bytes.data, si->value.bytes.len);
                kly_serial_read_bin(&sc, t->id, dst, &r);
            }
        }
        note(u, e);
    }
}

static void snap_delete(KlyUndoStack *u, const Snapshot *s) {
    if (!s->len) return;
    KlyEntity e = kly_entity_by_guid(u->ecs, s->data[0].guid);
    if (e) kly_entity_delete(u->ecs, e); /* cascades to the ChildOf descendants */
}

/* ---- lifetime ---- */

/* Frees a value made with layout d. Descriptors stay valid for the
 * registry's life, but once the component was re-registered (a module
 * reload) an old one's hooks may point into a closed library: then only
 * the reflective defaults run (owned strings and vectors). */
static void value_free(KlyUndoStack *u, KlyId comp, const KlyTypeDesc *d, void *v) {
    if (!v) return;
    if (d) {
        if (d == kly_component_type(u->ecs, comp)) {
            kly_value_fini_desc(d, v, 1);
        } else {
            KlyTypeDesc plain = *d;
            plain.hooks = (KlyTypeHooks){ 0 };
            kly_value_fini_desc(&plain, v, 1);
        }
    }
    kly_free(v);
}

KlyUndoStack *kly_undo_create(KlyEcs *ecs) {
    KlyUndoStack *u = KLY_NEW(KlyUndoStack);
    u->ecs = ecs;
    return u;
}

static void op_free(KlyUndoStack *u, Op *op) {
    kly_bin_free(&op->before);
    kly_bin_free(&op->after);
    value_free(u, op->comp, op->orig_desc, op->orig);
    op->orig = NULL;
    snap_free(&op->snap);
    if (op->kind == OP_CUSTOM && op->custom.free) op->custom.free(op->custom.data);
}

static void entry_free(KlyUndoStack *u, Entry *e) {
    kly_vec_foreach(Op, op, &e->ops) op_free(u, op);
    kly_vec_free(&e->ops);
}

static void caps_clear(KlyUndoStack *u) {
    kly_vec_foreach(Capture, c, &u->caps) value_free(u, c->comp, c->desc, c->value);
    kly_vec_clear(&u->caps);
}

static void caps_drop(KlyUndoStack *u, KlyEntity e, KlyId comp) {
    for (uint32_t i = 0; i < u->caps.len; i++) {
        Capture *c = &u->caps.data[i];
        if (c->e != e || c->comp != comp) continue;
        value_free(u, c->comp, c->desc, c->value);
        kly_vec_remove_at(&u->caps, i);
        return;
    }
}

void kly_undo_clear(KlyUndoStack *u) {
    kly_vec_foreach(Entry, e, &u->entries) entry_free(u, e);
    kly_vec_clear(&u->entries);
    if (u->has_pending) entry_free(u, &u->pending);
    memset(&u->pending, 0, sizeof u->pending);
    u->has_pending = false;
    u->depth = 0;
    u->cursor = 0;
    caps_clear(u);
    u->revision++;
}

void kly_undo_destroy(KlyUndoStack *u) {
    if (!u) return;
    kly_undo_clear(u);
    kly_vec_free(&u->entries);
    kly_vec_free(&u->caps);
    kly_vec_free(&u->last);
    kly_free(u);
}

/* ---- recording ---- */

static void finalize_ops(KlyUndoStack *u, Entry *e) {
    /* Coalesced field ops dropped their temporary original values. */
    kly_vec_foreach(Op, op, &e->ops) {
        value_free(u, op->comp, op->orig_desc, op->orig);
        op->orig = NULL;
    }
}

static void push_entry(KlyUndoStack *u, Entry *e) {
    finalize_ops(u, e);
    if (!e->ops.len) {
        entry_free(u, e);
        return;
    }
    /* Recording drops the redo tail. */
    for (uint32_t i = u->cursor; i < u->entries.len; i++) entry_free(u, &u->entries.data[i]);
    u->entries.len = u->cursor;
    kly_vec_push(&u->entries, *e);
    u->cursor = u->entries.len;
    u->revision++;
}

static Op *add_op(KlyUndoStack *u, const char *label, Op op) {
    if (!u->has_pending) {
        memset(&u->pending, 0, sizeof u->pending);
        snprintf(u->pending.label, sizeof u->pending.label, "%s", label ? label : "Edit");
        u->has_pending = true;
    }
    kly_vec_push(&u->pending.ops, op);
    Op *r = &kly_vec_last(&u->pending.ops);
    if (u->depth == 0) {
        Entry e = u->pending;
        u->has_pending = false;
        memset(&u->pending, 0, sizeof u->pending);
        push_entry(u, &e);
        return NULL;
    }
    return r;
}

void kly_undo_begin(KlyUndoStack *u, const char *label) {
    if (u->depth++ == 0 && !u->has_pending) {
        memset(&u->pending, 0, sizeof u->pending);
        snprintf(u->pending.label, sizeof u->pending.label, "%s", label ? label : "Edit");
        u->has_pending = true;
    }
}

void kly_undo_end(KlyUndoStack *u) {
    if (u->depth <= 0) return;
    if (--u->depth == 0 && u->has_pending) {
        Entry e = u->pending;
        u->has_pending = false;
        memset(&u->pending, 0, sizeof u->pending);
        push_entry(u, &e);
    }
}

bool kly_undo_capturing(const KlyUndoStack *u, KlyEntity e, KlyId comp) {
    kly_vec_foreach(Capture, c, &u->caps) if (c->e == e && c->comp == comp) return true;
    return false;
}

bool kly_undo_capture(KlyUndoStack *u, KlyEntity e, KlyId comp) {
    return kly_undo_capture_value(u, e, comp, kly_get_id(u->ecs, e, comp));
}

bool kly_undo_capture_value(KlyUndoStack *u, KlyEntity e, KlyId comp, const void *before) {
    const KlyTypeDesc *t = kly_component_type(u->ecs, comp);
    const void *v = before;
    if (!t || !v) return false;
    kly_vec_foreach(Capture, c, &u->caps) if (c->e == e && c->comp == comp) return true;
    /* kly_alloc is malloc-aligned, enough for every reflectable type. */
    Capture c = { e, comp, kly_alloc(KLY_MAX(t->size, 16u)), t };
    kly_value_init(kly_ecs_types(u->ecs), t->id, c.value, 1);
    kly_value_copy(kly_ecs_types(u->ecs), t->id, c.value, v, 1);
    kly_vec_push(&u->caps, c);
    return true;
}

static void deltas(KlyUndoStack *u, const KlyTypeDesc *t, const void *before, const void *after, Op *op) {
    KlySerialCtx sc = ctx_of(u);
    kly_vec_clear(&op->before.bytes);
    kly_vec_clear(&op->after.bytes);
    kly_serial_write_bin(&sc, t->id, before, after, &op->before);
    kly_serial_write_bin(&sc, t->id, after, before, &op->after);
}

bool kly_undo_commit(KlyUndoStack *u, KlyEntity e, KlyId comp, const char *label) {
    Capture cap = { 0 };
    uint32_t ci = UINT32_MAX;
    for (uint32_t i = 0; i < u->caps.len; i++)
        if (u->caps.data[i].e == e && u->caps.data[i].comp == comp) ci = i;
    if (ci == UINT32_MAX) return false;
    cap = u->caps.data[ci];
    kly_vec_remove_at(&u->caps, ci);
    const KlyTypeDesc *t = kly_component_type(u->ecs, comp);
    const KlyTypeRegistry *reg = kly_ecs_types(u->ecs);
    const void *now = kly_get_id(u->ecs, e, comp);
    bool recorded = false;
    /* The component may have been re-registered with another layout since
     * the capture (a module reload): the captured bytes no longer compare
     * or diff against it, so the gesture is dropped. */
    bool same_layout = t && (t == cap.desc || t->layout_hash == cap.desc->layout_hash);
    if (same_layout && now && !kly_value_equal(reg, t->id, cap.value, now)) {
        uint64_t guid = ensure_guid(u, e);
        /* Coalesce with an earlier change to the same component in this group. */
        Op *prev = NULL;
        if (u->has_pending)
            kly_vec_foreach(Op, op, &u->pending.ops) if (op->kind == OP_FIELDS && op->guid == guid && op->comp == comp && op->orig) prev = op;
        if (prev && prev->orig_desc && prev->orig_desc->layout_hash == t->layout_hash) {
            deltas(u, t, prev->orig, now, prev);
        } else {
            Op op = { .kind = OP_FIELDS, .guid = guid, .comp = comp };
            deltas(u, t, cap.value, now, &op);
            if (u->depth > 0) {
                op.orig = cap.value; /* kept until the group ends */
                op.orig_desc = cap.desc;
                cap.value = NULL;
            }
            add_op(u, label, op);
        }
        kly_vec_clear(&u->last);
        note(u, e);
        recorded = true;
    }
    value_free(u, comp, cap.desc, cap.value);
    return recorded;
}

/* Resolves "a.b.c" to a field's address and type inside a struct value. */
static void *field_at(const KlyTypeRegistry *reg, const KlyTypeDesc *t, void *base, const char *path, KlyTypeId *out_type) {
    while (t && t->kind == KLY_KIND_STRUCT) {
        const char *dot = strchr(path, '.');
        size_t n = dot ? (size_t)(dot - path) : strlen(path);
        const KlyFieldDesc *f = NULL;
        for (uint32_t i = 0; i < t->field_count; i++)
            if (strlen(t->fields[i].name) == n && memcmp(t->fields[i].name, path, n) == 0) f = &t->fields[i];
        if (!f) return NULL;
        base = (uint8_t *)base + f->offset;
        if (!dot) {
            *out_type = f->type;
            return base;
        }
        path = dot + 1;
        t = kly_types_get(reg, f->type);
    }
    /* Math types: x / y / z / w components. */
    if (t && (t->id == KLY_TYPE_VEC2 || t->id == KLY_TYPE_VEC3 || t->id == KLY_TYPE_VEC4 || t->id == KLY_TYPE_QUAT) &&
        path[0] && !path[1]) {
        int i = path[0] == 'x' ? 0 : path[0] == 'y' ? 1 : path[0] == 'z' ? 2 : path[0] == 'w' ? 3 : -1;
        if (i < 0) return NULL;
        *out_type = KLY_TYPE_F32;
        return (float *)base + i;
    }
    return NULL;
}

bool kly_undo_set_field(KlyUndoStack *u, KlyEntity e, KlyId comp, const char *path, const void *value) {
    const KlyTypeDesc *t = kly_component_type(u->ecs, comp);
    if (!t || !kly_get_id(u->ecs, e, comp)) return false;
    bool had = kly_undo_capturing(u, e, comp);
    if (!kly_undo_capture(u, e, comp)) return false;
    void *v = kly_get_mut_id(u->ecs, e, comp);
    KlyTypeId ft = 0;
    void *dst = field_at(kly_ecs_types(u->ecs), t, v, path, &ft);
    if (!dst) {
        /* Drop only the capture made here: others belong to gestures in
         * progress (an inspector drag on another component). */
        if (!had) caps_drop(u, e, comp);
        return false;
    }
    kly_value_copy(kly_ecs_types(u->ecs), ft, dst, value, 1);
    char label[64];
    snprintf(label, sizeof label, "Set %s.%s", t->name, path);
    kly_undo_commit(u, e, comp, label);
    return true;
}

void kly_undo_record_created(KlyUndoStack *u, KlyEntity e) {
    Op op = { .kind = OP_CREATE, .guid = ensure_guid(u, e) };
    snap_tree(u, e, &op.snap);
    char label[64];
    snprintf(label, sizeof label, "Create %s", kly_entity_name(u->ecs, e) ? kly_entity_name(u->ecs, e) : "entity");
    kly_vec_clear(&u->last);
    note(u, e);
    add_op(u, label, op);
}

KlyEntity kly_undo_create_entity(KlyUndoStack *u, const char *name, const KlyId *ids, uint32_t id_count) {
    KlyEntity e = kly_entity_new(u->ecs);
    ensure_guid(u, e);
    if (name) kly_entity_set_name(u->ecs, e, name);
    for (uint32_t i = 0; i < id_count; i++) kly_add_id(u->ecs, e, ids[i]);
    kly_undo_record_created(u, e);
    return e;
}

bool kly_undo_delete_entity(KlyUndoStack *u, KlyEntity e) {
    if (!kly_entity_alive(u->ecs, e)) return false;
    Op op = { .kind = OP_DELETE, .guid = ensure_guid(u, e) };
    snap_tree(u, e, &op.snap);
    char label[64];
    snprintf(label, sizeof label, "Delete %s", kly_entity_name(u->ecs, e) ? kly_entity_name(u->ecs, e) : "entity");
    kly_entity_delete(u->ecs, e);
    kly_vec_clear(&u->last);
    add_op(u, label, op);
    return true;
}

bool kly_undo_add_component(KlyUndoStack *u, KlyEntity e, KlyId comp, const void *value) {
    if (!kly_entity_alive(u->ecs, e) || kly_has_id(u->ecs, e, comp)) return false;
    const KlyTypeDesc *t = kly_component_type(u->ecs, kly_id_is_pair(comp) ? kly_pair_rel(comp) : comp);
    Op op = { .kind = OP_ADD, .guid = ensure_guid(u, e), .comp = comp };
    if (value && t && t->size) kly_set_id(u->ecs, e, comp, value);
    else kly_add_id(u->ecs, e, comp);
    const void *v = kly_get_id(u->ecs, e, comp);
    if (v && t && t->size) {
        KlySerialCtx sc = ctx_of(u);
        kly_serial_write_bin(&sc, t->id, v, NULL, &op.after);
    }
    char label[64];
    snprintf(label, sizeof label, "Add %s", t ? t->name : "component");
    kly_vec_clear(&u->last);
    note(u, e);
    add_op(u, label, op);
    return true;
}

bool kly_undo_remove_component(KlyUndoStack *u, KlyEntity e, KlyId comp) {
    if (!kly_has_id(u->ecs, e, comp)) return false;
    const KlyTypeDesc *t = kly_component_type(u->ecs, kly_id_is_pair(comp) ? kly_pair_rel(comp) : comp);
    Op op = { .kind = OP_REMOVE, .guid = ensure_guid(u, e), .comp = comp };
    const void *v = kly_get_id(u->ecs, e, comp);
    if (v && t && t->size) {
        KlySerialCtx sc = ctx_of(u);
        kly_serial_write_bin(&sc, t->id, v, NULL, &op.before);
    }
    kly_remove_id(u->ecs, e, comp);
    char label[64];
    snprintf(label, sizeof label, "Remove %s", t ? t->name : "component");
    kly_vec_clear(&u->last);
    note(u, e);
    add_op(u, label, op);
    return true;
}

void kly_undo_push(KlyUndoStack *u, const KlyUndoCommandDesc *cmd) {
    Op op = { .kind = OP_CUSTOM, .custom = *cmd };
    kly_vec_clear(&u->last);
    add_op(u, cmd->label, op);
}

static bool op_owned(const Op *op, uint32_t owner) { return op->kind == OP_CUSTOM && op->custom.owner == owner; }

void kly_undo_remove_owner(KlyUndoStack *u, uint32_t owner) {
    if (!owner) return;
    /* An open group is cut the same way: from the owner's first op on (the
     * ones after it may depend on it), keeping what came before. */
    if (u->has_pending)
        for (uint32_t i = 0; i < u->pending.ops.len; i++) {
            if (!op_owned(&u->pending.ops.data[i], owner)) continue;
            for (uint32_t k = i; k < u->pending.ops.len; k++) op_free(u, &u->pending.ops.data[k]);
            u->pending.ops.len = i;
            break;
        }
    /* History through an owner's command can't be replayed without it:
     * drop every entry that contains one, and everything after it. */
    for (uint32_t i = 0; i < u->entries.len; i++) {
        bool has = false;
        kly_vec_foreach(Op, op, &u->entries.data[i].ops) if (op_owned(op, owner)) has = true;
        if (!has) continue;
        for (uint32_t k = i; k < u->entries.len; k++) entry_free(u, &u->entries.data[k]);
        u->entries.len = i;
        if (u->cursor > i) u->cursor = i;
        /* Entries before i stay valid; the ones they precede are gone. */
        u->revision++;
        return;
    }
}

/* ---- applying ---- */

static void read_onto(KlyUndoStack *u, uint64_t guid, KlyId comp, const KlyBinWriter *delta) {
    KlyEntity e = kly_entity_by_guid(u->ecs, guid);
    const KlyTypeDesc *t = kly_component_type(u->ecs, kly_id_is_pair(comp) ? kly_pair_rel(comp) : comp);
    if (!e || !t) return;
    void *v = kly_get_mut_id(u->ecs, e, comp);
    if (!v) return;
    KlySerialCtx sc = ctx_of(u);
    KlyBinReader r = kly_bin_reader(delta->bytes.data, delta->bytes.len);
    kly_serial_read_bin(&sc, t->id, v, &r);
    note(u, e);
}

static void add_with(KlyUndoStack *u, uint64_t guid, KlyId comp, const KlyBinWriter *value) {
    KlyEntity e = kly_entity_by_guid(u->ecs, guid);
    if (!e) return;
    kly_add_id(u->ecs, e, comp);
    if (value->bytes.len) read_onto(u, guid, comp, value);
    note(u, e);
}

static void remove_from(KlyUndoStack *u, uint64_t guid, KlyId comp) {
    KlyEntity e = kly_entity_by_guid(u->ecs, guid);
    if (!e) return;
    kly_remove_id(u->ecs, e, comp);
    note(u, e);
}

static void apply_op(KlyUndoStack *u, Op *op, bool undo) {
    switch (op->kind) {
    case OP_FIELDS: read_onto(u, op->guid, op->comp, undo ? &op->before : &op->after); break;
    case OP_CREATE:
        if (undo) snap_delete(u, &op->snap);
        else snap_restore(u, &op->snap);
        break;
    case OP_DELETE:
        if (undo) snap_restore(u, &op->snap);
        else snap_delete(u, &op->snap);
        break;
    case OP_ADD:
        if (undo) remove_from(u, op->guid, op->comp);
        else add_with(u, op->guid, op->comp, &op->after);
        break;
    case OP_REMOVE:
        if (undo) add_with(u, op->guid, op->comp, &op->before);
        else remove_from(u, op->guid, op->comp);
        break;
    case OP_CUSTOM:
        if (undo && op->custom.undo) op->custom.undo(op->custom.data);
        if (!undo && op->custom.redo) op->custom.redo(op->custom.data);
        break;
    }
}

static void flush_pending(KlyUndoStack *u) {
    /* Undo in the middle of a gesture closes the gesture first. */
    if (u->depth > 0) {
        u->depth = 1;
        kly_undo_end(u);
    }
    caps_clear(u);
}

bool kly_undo_undo(KlyUndoStack *u) {
    flush_pending(u);
    if (!u->cursor) return false;
    Entry *e = &u->entries.data[--u->cursor];
    kly_vec_clear(&u->last);
    for (uint32_t i = e->ops.len; i-- > 0;) apply_op(u, &e->ops.data[i], true);
    u->revision++;
    return true;
}

bool kly_undo_redo(KlyUndoStack *u) {
    flush_pending(u);
    if (u->cursor >= u->entries.len) return false;
    Entry *e = &u->entries.data[u->cursor++];
    kly_vec_clear(&u->last);
    for (uint32_t i = 0; i < e->ops.len; i++) apply_op(u, &e->ops.data[i], false);
    u->revision++;
    return true;
}

bool kly_undo_can_undo(const KlyUndoStack *u) { return u->cursor > 0; }
bool kly_undo_can_redo(const KlyUndoStack *u) { return u->cursor < u->entries.len; }
const char *kly_undo_label(const KlyUndoStack *u) { return u->cursor ? u->entries.data[u->cursor - 1].label : NULL; }
const char *kly_redo_label(const KlyUndoStack *u) {
    return u->cursor < u->entries.len ? u->entries.data[u->cursor].label : NULL;
}
uint32_t kly_undo_depth(const KlyUndoStack *u) { return u->cursor; }
uint32_t kly_undo_count(const KlyUndoStack *u) { return u->entries.len; }
const char *kly_undo_entry_label(const KlyUndoStack *u, uint32_t i) {
    return i < u->entries.len ? u->entries.data[i].label : NULL;
}
uint64_t kly_undo_revision(const KlyUndoStack *u) { return u->revision; }
uint32_t kly_undo_last_entities(const KlyUndoStack *u, const KlyEntity **out) {
    if (out) *out = u->last.data;
    return u->last.len;
}
