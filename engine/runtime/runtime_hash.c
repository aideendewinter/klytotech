/* State digests: all simulation state hashed per component, so a replay
 * that diverges can say which component of which entity differs first.
 *
 * One cell per (entity GUID, component name). Values are hashed through
 * reflection: transient fields are skipped at every level and entity
 * references are hashed as the target's GUID, so the digest doesn't depend
 * on entity indices or component ids (a save loaded into a fresh runtime
 * digests the same). Relationships become one cell per relation, "(Name)",
 * over the target GUIDs. Entities without a GUID are digested by content
 * into one "#anonymous" cell. Zone and world entities are bookkeeping of the
 * world module (implicit ones appear on demand) and are left out. Extra
 * cells cover non-ECS state: "#agents", "#physics/<world>", "#input",
 * "#residency", "#guid", "#rng" and "#time". */
#include "runtime_internal.h"

static uint64_t hash_desc(const KlyRuntime *rt, const KlyTypeDesc *d, const void *p, uint32_t count, uint64_t h);

static uint64_t entity_ref_hash(const KlyRuntime *rt, uint64_t e, uint64_t h) {
    if (!e) return kly_hash_combine(h, 0);
    uint64_t g = kly_entity_alive(rt->ecs, e) ? kly_entity_guid(rt->ecs, e) : 0;
    /* A reference to an entity without a GUID can't be named portably. */
    return kly_hash_combine(h, g ? g : 0x616e6f6e796d6f75ull);
}

static uint64_t hash_fields(const KlyRuntime *rt, const KlyTypeDesc *d, const unsigned char *b, uint64_t h) {
    for (uint32_t i = 0; i < d->field_count; ++i) {
        const KlyFieldDesc *f = &d->fields[i];
        if (f->transient) continue;
        uint32_t n = f->count ? f->count : 1;
        if (f->entity_ref || f->type == KLY_TYPE_ENTITY) {
            for (uint32_t k = 0; k < n; ++k) {
                uint64_t e;
                memcpy(&e, b + f->offset + (size_t)k * sizeof(uint64_t), sizeof e);
                h = entity_ref_hash(rt, e, h);
            }
            continue;
        }
        h = hash_desc(rt, f->type_desc, b + f->offset, n, h);
    }
    return h;
}

static uint64_t hash_desc(const KlyRuntime *rt, const KlyTypeDesc *d, const void *p, uint32_t count, uint64_t h) {
    if (!d || !d->size) return h;
    if (d->kind == KLY_KIND_STRUCT) {
        for (uint32_t c = 0; c < count; ++c) h = hash_fields(rt, d, (const unsigned char *)p + (size_t)c * d->size, h);
        return h;
    }
    if (d->kind == KLY_KIND_VECTOR) {
        for (uint32_t c = 0; c < count; ++c) {
            const KlyVecRaw *v = (const KlyVecRaw *)((const unsigned char *)p + (size_t)c * d->size);
            h = kly_hash_combine(h, v->len);
            if (v->len) h = hash_desc(rt, d->elem_desc, v->data, v->len, h);
        }
        return h;
    }
    if (d->id == KLY_TYPE_ENTITY) {
        for (uint32_t c = 0; c < count; ++c) h = entity_ref_hash(rt, ((const uint64_t *)p)[c], h);
        return h;
    }
    if (d->id == KLY_TYPE_STRING) {
        for (uint32_t c = 0; c < count; ++c) {
            const char *s = ((char *const *)p)[c];
            h = kly_hash_bytes(s ? s : "", s ? strlen(s) : 0, h);
        }
        return h;
    }
    return kly_hash_bytes(p, (size_t)d->size * count, h);
}

/* ---- entity enumeration ---- */

static int guid_cmp(const void *a, const void *b) {
    uint64_t x = ((const RtEntGuid *)a)->guid, y = ((const RtEntGuid *)b)->guid;
    return x < y ? -1 : x > y;
}

static int id_name_cmp(const void *a, const void *b) {
    const RtIdName *x = a, *y = b;
    int r = strcmp(x->name, y->name);
    if (r) return r;
    return x->target < y->target ? -1 : x->target > y->target;
}

static bool structural(const KlyRuntime *rt, KlyEntity e, uint64_t guid) {
    if (!guid) return false;
    kly_vec_foreach(RtWorld *, rw, &rt->worlds) {
        if ((*rw)->entity == e) return true;
        KlyZoneRef r = kly_world_zone_ref_of_entity((*rw)->world, e);
        if (r.world) return true;
    }
    return false;
}

typedef struct IdCollect {
    KlyRuntime *rt;
} IdCollect;

static void collect_id(KlyId id, void *user) {
    KlyRuntime *rt = user;
    KlyEcs *ecs = rt->ecs;
    if (id == KLY_ID(KlyGuid)) return;
    if (kly_id_is_pair(id)) {
        const KlyTypeDesc *t = kly_component_type(ecs, kly_pair_rel(id));
        if (!t) return;
        KlyEntity target = kly_entity_from_index(ecs, kly_pair_target_index(id));
        uint64_t g = target ? kly_entity_guid(ecs, target) : 0;
        char buf[96];
        snprintf(buf, sizeof buf, "(%s)", t->name);
        kly_vec_push(&rt->s_ids, (RtIdName){ kly_intern_c(buf), g ? g : 0x616e6f6e796d6f75ull, id });
        return;
    }
    const KlyTypeDesc *t = kly_component_type(ecs, id);
    if (t) kly_vec_push(&rt->s_ids, (RtIdName){ kly_intern_c(t->name), 0, id });
}

/* Appends the cells of one entity (ids sorted by name, pairs merged per
 * relation). With guid == 0, folds everything into one content hash. */
static uint64_t entity_cells(KlyRuntime *rt, KlyEntity e, uint64_t guid, KlyStateDigest *out) {
    KlyEcs *ecs = rt->ecs;
    kly_vec_clear(&rt->s_ids);
    kly_entity_each_id(ecs, e, collect_id, rt);
    if (rt->s_ids.len > 1) qsort(rt->s_ids.data, rt->s_ids.len, sizeof(RtIdName), id_name_cmp);
    uint64_t whole = 0x656e74;
    for (uint32_t i = 0; i < rt->s_ids.len;) {
        const char *name = rt->s_ids.data[i].name;
        uint64_t h = kly_hash_cstr(name);
        for (; i < rt->s_ids.len && rt->s_ids.data[i].name == name; ++i) {
            const RtIdName *in = &rt->s_ids.data[i];
            if (kly_id_is_pair(in->id)) {
                h = kly_hash_combine(h, in->target);
                const KlyTypeDesc *t = kly_component_type(ecs, kly_pair_rel(in->id));
                const void *data = t && t->size ? kly_get_id(ecs, e, in->id) : NULL;
                if (data) h = hash_desc(rt, t, data, 1, h);
            } else {
                const KlyTypeDesc *t = kly_component_type(ecs, in->id);
                const void *data = t->size ? kly_get_id(ecs, e, in->id) : NULL;
                if (data) h = hash_desc(rt, t, data, 1, h);
            }
        }
        if (guid) kly_vec_push(&out->cells, (KlyDigestCell){ guid, name, h });
        else whole = kly_hash_combine(whole, h);
    }
    return whole;
}

static void entity_digest(KlyRuntime *rt, KlyStateDigest *out) {
    KlyEcs *ecs = rt->ecs;
    kly_vec_clear(&rt->s_guid);
    kly_vec_clear(&rt->s_anon);
    uint32_t live = kly_entity_count(ecs), seen = 0;
    for (uint32_t idx = 1; seen < live && idx < UINT32_MAX; ++idx) {
        KlyEntity e = kly_entity_from_index(ecs, idx);
        if (!e) continue;
        seen++;
        uint64_t g = kly_entity_guid(ecs, e);
        if (structural(rt, e, g)) continue;
        if (g) kly_vec_push(&rt->s_guid, (RtEntGuid){ g, e });
        else kly_vec_push(&rt->s_anon, entity_cells(rt, e, 0, out));
    }
    if (rt->s_guid.len > 1) qsort(rt->s_guid.data, rt->s_guid.len, sizeof(RtEntGuid), guid_cmp);
    if (rt->s_anon.len) {
        /* Order-free: the anonymous entities' content hashes, sorted. */
        if (rt->s_anon.len > 1) qsort(rt->s_anon.data, rt->s_anon.len, sizeof(uint64_t), rt_key_cmp);
        uint64_t h = 0x616e6f6e;
        kly_vec_foreach(uint64_t, a, &rt->s_anon) h = kly_hash_combine(h, *a);
        kly_vec_push(&out->cells, (KlyDigestCell){ 0, kly_intern_c("#anonymous"), h });
    }
    kly_vec_foreach(RtEntGuid, eg, &rt->s_guid) entity_cells(rt, eg->e, eg->guid, out);
}

static void extra(KlyStateDigest *out, const char *name, uint64_t h) {
    kly_vec_push(&out->cells, (KlyDigestCell){ 0, kly_intern_c(name), h });
}

static int cell_cmp(const void *a, const void *b) {
    const KlyDigestCell *x = a, *y = b;
    if (x->guid != y->guid) return x->guid < y->guid ? -1 : 1;
    return strcmp(x->name, y->name);
}

void rt_digest_compute(KlyRuntime *rt, uint32_t flags, KlyStateDigest *out) {
    kly_vec_clear(&out->cells);
    out->tick = rt->tick;
    if (flags & KLY_DIGEST_ENTITIES) entity_digest(rt, out);
    if (flags & KLY_DIGEST_AGENTS) extra(out, "#agents", kly_agents_state_hash(rt->agents));
    if (flags & KLY_DIGEST_PHYSICS) {
        kly_vec_foreach(RtWorld *, rw, &rt->worlds) {
            if (!(*rw)->physics) continue;
            char name[64];
            snprintf(name, sizeof name, "#physics/%s", kly_world_key((*rw)->world));
            extra(out, name, kly_physics_world_state_hash((*rw)->physics));
        }
    }
    if (flags & KLY_DIGEST_INPUT) extra(out, "#input", kly_input_state_hash(rt->input));
    if (flags & KLY_DIGEST_RUNTIME) {
        uint64_t h = 0x7265736964;
        kly_vec_foreach(KlyZoneKey, k, &rt->instantiated) h = kly_hash_combine(h, *k);
        h = kly_hash_combine(h, 0x696d706c);
        /* implicit zones loaded, in key order */
        kly_vec_clear(&rt->s_keys);
        kly_vec_foreach(RtImplicit, im, &rt->implicit) kly_vec_push(&rt->s_keys, im->key);
        if (rt->s_keys.len > 1) qsort(rt->s_keys.data, rt->s_keys.len, sizeof(KlyZoneKey), rt_key_cmp);
        kly_vec_foreach(KlyZoneKey, k, &rt->s_keys) h = kly_hash_combine(h, *k);
        kly_vec_clear(&rt->s_keys);
        for (uint32_t i = 0; i < KLY_RUNTIME_MAX_VIEWS; ++i)
            if (rt->views[i].used && rt->views[i].has_tracker && rt->views[i].tracker.has_active)
                h = kly_hash_combine(kly_hash_combine(h, i), rt->views[i].tracker.active.key);
        extra(out, "#residency", h);
        uint64_t seed, counter;
        kly_guid_get_seed(rt->ecs, &seed, &counter);
        extra(out, "#guid", kly_hash_combine(seed, counter));
        extra(out, "#rng", kly_rng_world_seed());
        extra(out, "#time", rt->tick);
        /* sounds from game code, once there are any (kly/sound.h) */
        uint64_t sh;
        if (rt_sound_digest(rt, &sh)) extra(out, "#sound", sh);
    }
    if (out->cells.len > 1) qsort(out->cells.data, out->cells.len, sizeof(KlyDigestCell), cell_cmp);
    uint64_t h = 0x6469676573;
    kly_vec_foreach(KlyDigestCell, c, &out->cells)
        h = kly_hash_combine(kly_hash_combine(kly_hash_combine(h, c->guid), kly_hash_cstr(c->name)), c->hash);
    out->hash = h;
}

void kly_runtime_digest(KlyRuntime *rt, uint32_t flags, KlyStateDigest *out) { rt_digest_compute(rt, flags, out); }

void kly_digest_free(KlyStateDigest *d) {
    kly_vec_free(&d->cells);
    memset(d, 0, sizeof *d);
}

/* Entity cells are reported before "#..." cells (guid 0): a divergence that
 * shows up in physics too is more useful named by its component. */
bool kly_digest_first_diff(const KlyStateDigest *a, const KlyStateDigest *b, KlyDigestCell *in_a, KlyDigestCell *in_b) {
    KlyDigestCell da = { 0 }, db = { 0 };
    bool have_entity = false, have_extra = false;
    uint32_t i = 0, j = 0;
    while (!have_entity && (i < a->cells.len || j < b->cells.len)) {
        const KlyDigestCell *x = i < a->cells.len ? &a->cells.data[i] : NULL;
        const KlyDigestCell *y = j < b->cells.len ? &b->cells.data[j] : NULL;
        int c = !x ? 1 : !y ? -1 : cell_cmp(x, y);
        if (c == 0 && x->hash == y->hash) {
            i++, j++;
            continue;
        }
        /* a cell missing on one side is reported with hash 0 there */
        KlyDigestCell ca = c <= 0 ? *x : (KlyDigestCell){ y->guid, y->name, 0 };
        KlyDigestCell cb = c >= 0 ? *y : (KlyDigestCell){ x->guid, x->name, 0 };
        if (c <= 0) i++;
        if (c >= 0) j++;
        bool extra_cell = ca.guid == 0 && ca.name[0] == '#';
        if (!extra_cell || !have_extra) da = ca, db = cb;
        if (extra_cell) have_extra = true;
        else have_entity = true;
    }
    if (!have_entity && !have_extra) return false;
    if (in_a) *in_a = da;
    if (in_b) *in_b = db;
    return true;
}
