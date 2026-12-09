/* Prefabs (.kprefab, kly/prefab.h): parsing, making instances, writing an
 * entity and its children, and the asset importer that cooks them.
 *
 * A prefab keeps its parsed KDL: each entity's node is read with the ECS's
 * registered types when an instance is made, so a prefab parsed before a
 * game module loaded still makes that module's components afterwards. */
#include "kly/prefab.h"

#include "kly/assets.h"

#include "world_internal.h"

#include <stdio.h>

KLY_COMPONENT_IMPL(KlyPrefabLink, KLY_PREFAB_LINK_FIELDS)

void kly_prefab_register(KlyEcs *ecs) {
    KlyTypeRegistry *reg = kly_ecs_types(ecs);
    if (!kly_types_find(reg, "KlyPrefabLevel")) {
        static const KlyFieldDesc level_fields[] = {
            { .name = "prefab", .type = KLY_TYPE_U64, .offset = offsetof(KlyPrefabLevel, prefab) },
            { .name = "node", .type = KLY_TYPE_U32, .offset = offsetof(KlyPrefabLevel, node) },
            { .name = "overrides", .type = KLY_TYPE_STRING, .offset = offsetof(KlyPrefabLevel, overrides) },
            { .name = "hash", .type = KLY_TYPE_U64, .offset = offsetof(KlyPrefabLevel, hash) },
        };
        static const KlyTypeDesc level_desc = { .name = "KlyPrefabLevel", .kind = KLY_KIND_STRUCT,
                                                .size = sizeof(KlyPrefabLevel), .align = _Alignof(KlyPrefabLevel),
                                                .fields = level_fields, .field_count = KLY_ARRAY_COUNT(level_fields) };
        kly_types_register(reg, &level_desc);
    }
    KlyId id = kly_component_lookup(ecs, "KlyPrefabLink");
    if (id) KlyPrefabLink__kly_type = (KlyTypeId)id;
    else kly_register(ecs, KlyPrefabLink);
}

uint32_t kly_prefab_link_stack(const KlyPrefabLink *l, KlyPrefabLevel *out, uint32_t cap) {
    if (!l || !l->prefab) return 0;
    if (cap > 0) out[0] = (KlyPrefabLevel){ l->prefab, l->node, l->overrides, l->hash };
    for (uint32_t i = 0; i < l->levels.len; i++)
        if (i + 1 < cap) out[i + 1] = l->levels.data[i];
    return 1 + l->levels.len;
}

void kly_prefab_link_set_stack(KlyPrefabLink *l, const KlyPrefabLevel *stack, uint32_t n) {
    /* copies first: stack may point into l */
    KlyPrefabLevel *copy = kly_calloc(n ? n : 1, sizeof(KlyPrefabLevel));
    for (uint32_t i = 0; i < n; i++) {
        copy[i] = stack[i];
        copy[i].overrides = stack[i].overrides && stack[i].overrides[0] ? kly_strdup(stack[i].overrides) : NULL;
    }
    kly_free(l->overrides);
    kly_vec_foreach(KlyPrefabLevel, v, &l->levels) kly_free(v->overrides);
    kly_vec_clear(&l->levels);
    l->prefab = n ? copy[0].prefab : 0;
    l->node = n ? copy[0].node : 0;
    l->overrides = n ? copy[0].overrides : NULL;
    l->hash = n ? copy[0].hash : 0;
    for (uint32_t i = 1; i < n; i++) kly_vec_push(&l->levels, copy[i]);
    kly_free(copy);
}

struct KlyPrefab {
    KlyKdlDoc doc;
    KlyVec(const KlyKdlNode *) nodes;   /* entity nodes, file order (root first) */
    KlyVec(uint64_t) ids;               /* their prefab ids */
    KlyVec(int32_t) parents;            /* index of the ChildOf target, -1 none */
    char *name;
    KlyPrefabLink scratch;              /* kly_prefab_levels' last read */
    bool scratch_set;
};

/* ---- parsing ---- */

static int32_t index_of(const KlyPrefab *p, uint64_t id) {
    for (uint32_t i = 0; i < p->ids.len; i++)
        if (p->ids.data[i] == id) return (int32_t)i;
    return -1;
}

static void perr(KlyStrBuf *err, uint32_t line, const char *what) {
    if (err) kly_sb_appendf(err, "kprefab:%u: %s\n", line, what);
}

KlyPrefab *kly_prefab_parse(KlyStr text, KlyStrBuf *err) {
    KlyPrefab *p = KLY_NEW(KlyPrefab);
    kly_kdl_init(&p->doc);
    if (!kly_kdl_parse(&p->doc, text)) {
        perr(err, p->doc.error_line, p->doc.error);
        kly_prefab_free(p);
        return NULL;
    }
    const KlyKdlNode *hdr = kly_kdl_child(&p->doc.root, "kprefab");
    if (!hdr) {
        perr(err, 1, "not a prefab (no kprefab node)");
        kly_prefab_free(p);
        return NULL;
    }
    if (kly_kdl_as_int(kly_kdl_get_prop(hdr, "version"), 1) > (int64_t)KLY_PREFAB_VERSION) {
        perr(err, hdr->line, "made by a newer engine");
        kly_prefab_free(p);
        return NULL;
    }
    p->name = kly_strdup(kly_kdl_as_str(kly_kdl_get_prop(hdr, "name"), ""));
    kly_kdl_foreach_child(&p->doc.root, n) {
        if (strcmp(n->name, "entity") != 0) continue;
        const KlyKdlValue *v = kly_kdl_get_arg(n, 0);
        uint64_t id = v && v->type == KLY_KDL_INT ? kly_kdl_as_uint(v, 0) : 0;
        if (!id || index_of(p, id) >= 0) {
            perr(err, n->line, id ? "an entity id is used twice" : "an entity needs an id");
            kly_prefab_free(p);
            return NULL;
        }
        kly_vec_push(&p->nodes, n);
        kly_vec_push(&p->ids, id);
    }
    if (!p->nodes.len) {
        perr(err, hdr->line, "a prefab needs an entity");
        kly_prefab_free(p);
        return NULL;
    }
    for (uint32_t i = 0; i < p->nodes.len; i++) {
        int32_t parent = -1;
        kly_kdl_foreach_child(p->nodes.data[i], c) {
            const char *rel;
            if (strcmp(c->name, "pair") != 0 || !kdl_str_arg(c, 0, &rel) || strcmp(rel, "ChildOf") != 0) continue;
            parent = index_of(p, kly_kdl_as_uint(kly_kdl_get_arg(c, 1), 0));
        }
        if (i == 0) parent = -1; /* the root stands on its own */
        else if (parent < 0) {
            perr(err, p->nodes.data[i]->line, "every entity but the first must be under another (pair \"ChildOf\")");
            kly_prefab_free(p);
            return NULL;
        }
        kly_vec_push(&p->parents, parent);
    }
    /* no cycles: every entity reaches the root */
    for (uint32_t i = 1; i < p->nodes.len; i++) {
        int32_t at = (int32_t)i;
        uint32_t steps = 0;
        while (at > 0 && steps++ <= p->nodes.len) at = p->parents.data[at];
        if (at != 0) {
            perr(err, p->nodes.data[i]->line, "the entities' ChildOf pairs make a loop");
            kly_prefab_free(p);
            return NULL;
        }
    }
    return p;
}

KlyPrefab *kly_prefab_parse_cooked(const void *data, size_t size, KlyStrBuf *err) {
    const void *payload;
    size_t n;
    if (!kly_cooked_data_view(data, size, KLY_COOKED_PREFAB, &payload, &n)) {
        if (err) kly_sb_append_c(err, "kprefab: not a cooked prefab\n");
        return NULL;
    }
    return kly_prefab_parse((KlyStr){ (const char *)payload, n }, err);
}

void kly_prefab_free(KlyPrefab *p) {
    if (!p) return;
    kly_kdl_free(&p->doc);
    kly_vec_free(&p->nodes);
    kly_vec_free(&p->ids);
    kly_vec_free(&p->parents);
    if (p->scratch_set) kly_prefab_link_set_stack(&p->scratch, NULL, 0), kly_vec_free(&p->scratch.levels);
    kly_free(p->name);
    kly_free(p);
}

uint32_t kly_prefab_count(const KlyPrefab *p) { return p ? p->nodes.len : 0; }
const char *kly_prefab_name(const KlyPrefab *p) { return p && p->name ? p->name : ""; }
int32_t kly_prefab_parent(const KlyPrefab *p, uint32_t i) { return p && i < p->parents.len ? p->parents.data[i] : -1; }
const KlyKdlNode *kly_prefab_node(const KlyPrefab *p, uint32_t i) { return p && i < p->nodes.len ? p->nodes.data[i] : NULL; }

const KlyKdlNode *kly_prefab_component_node(const KlyPrefab *p, uint32_t i, const char *name) {
    const KlyKdlNode *n = kly_prefab_node(p, i);
    if (!n || !name || strcmp(name, "pair") == 0) return NULL;
    return kly_kdl_child(n, name);
}

typedef struct RemapCtx {
    const KlyPrefab *p;
    KlyEntityRemapFn fn;
    void *user;
    const KlyEntity *made;   /* spawning: the new entities by index */
} RemapCtx;

/* A prefab id in an entity field: the instance's entity (0: outside). */
static uint64_t remap_read(void *user, uint64_t id) {
    RemapCtx *r = user;
    int32_t i = id ? index_of(r->p, id) : -1;
    if (i < 0) return 0;
    if (r->made) return r->made[i];
    return r->fn ? r->fn(r->user, (uint64_t)i) : 0;
}

bool kly_prefab_read_component(const KlyPrefab *p, KlyEcs *ecs, uint32_t i, KlyId id, void *value,
                               KlyEntityRemapFn remap, void *remap_user) {
    const KlyTypeDesc *t = id ? kly_component_type(ecs, id) : NULL;
    const KlyKdlNode *n = t ? kly_prefab_component_node(p, i, t->name) : NULL;
    if (!n) return false;
    if (!t->size) return true;
    RemapCtx rc = { p, remap, remap_user, NULL };
    KlySerialCtx ctx = kly_serial_ctx(kly_ecs_types(ecs));
    ctx.remap_entity = remap_read;
    ctx.remap_user = &rc;
    return kly_serial_read_kdl(&ctx, t->id, value, n);
}

/* Entity i's KlyPrefabLink in the file into *l (initialised; fini it). */
static bool read_link(const KlyPrefab *p, KlyEcs *ecs, uint32_t i, KlyPrefabLink *l) {
    KlyId lid = kly_component_lookup(ecs, "KlyPrefabLink");
    memset(l, 0, sizeof *l);
    if (!lid) return false;
    kly_value_init(kly_ecs_types(ecs), (KlyTypeId)lid, l, 1);
    return kly_prefab_read_component(p, ecs, i, lid, l, NULL, NULL) && l->prefab;
}

static void fini_link(KlyEcs *ecs, KlyPrefabLink *l) {
    KlyId lid = kly_component_lookup(ecs, "KlyPrefabLink");
    if (lid) kly_value_fini(kly_ecs_types(ecs), (KlyTypeId)lid, l, 1);
}

uint32_t kly_prefab_levels(const KlyPrefab *p, KlyEcs *ecs, uint32_t i, KlyPrefabLevel *out, uint32_t cap) {
    if (!p || !ecs || i >= p->nodes.len) return 0;
    KlyPrefab *mp = (KlyPrefab *)p;
    if (mp->scratch_set) fini_link(ecs, &mp->scratch);
    mp->scratch_set = read_link(p, ecs, i, &mp->scratch);
    if (!mp->scratch_set) {
        fini_link(ecs, &mp->scratch);
        memset(&mp->scratch, 0, sizeof mp->scratch);
        return 0;
    }
    return kly_prefab_link_stack(&mp->scratch, out, cap);
}

static int u64_cmp(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

uint32_t kly_prefab_nested(const KlyPrefab *p, KlyEcs *ecs, uint64_t *out, uint32_t cap) {
    KlyVec(uint64_t) all = { 0 };
    for (uint32_t i = 0; p && i < p->nodes.len; i++) {
        if (!kly_prefab_component_node(p, i, "KlyPrefabLink")) continue;
        KlyPrefabLink l;
        if (read_link(p, ecs, i, &l)) {
            bool seen = false;
            kly_vec_foreach(uint64_t, g, &all) seen |= *g == l.prefab;
            if (!seen) kly_vec_push(&all, l.prefab);
        }
        fini_link(ecs, &l);
    }
    if (all.len > 1) world_sort(all.data, all.len, sizeof(uint64_t), u64_cmp);
    for (uint32_t i = 0; i < all.len && i < cap; i++) out[i] = all.data[i];
    uint32_t n = all.len;
    kly_vec_free(&all);
    return n;
}

/* ---- instances ---- */

static void set_guid(KlyEcs *ecs, KlyEntity e, uint64_t guid) {
    if (kly_ecs_is_deferred(ecs)) kly_set_id(ecs, e, KLY_ID(KlyGuid), &(KlyGuid){ guid });
    else kly_entity_set_guid(ecs, e, guid);
}

KlyEntity kly_prefab_spawn(KlyEcs *ecs, const KlyPrefab *p, const KlyPrefabSpawnDesc *d) {
    if (!ecs || !p || !p->nodes.len) return 0;
    KlyPrefabSpawnDesc desc = d ? *d : (KlyPrefabSpawnDesc){ 0 };
    uint32_t n = p->nodes.len;
    KlyEntity *made = kly_calloc(n, sizeof(KlyEntity));
    /* entities and GUIDs first, in file order: references in any order resolve */
    for (uint32_t i = 0; i < n; i++) {
        made[i] = kly_entity_new(ecs);
        set_guid(ecs, made[i], desc.authoring ? kly_guid_random() : kly_guid_next(ecs)); // determinism: kly_guid_next in games
    }
    RemapCtx rc = { p, NULL, NULL, made };
    KlySerialCtx ctx = kly_serial_ctx(kly_ecs_types(ecs));
    ctx.remap_entity = remap_read;
    ctx.remap_user = &rc;
    KlyId link_id = desc.link ? kly_component_lookup(ecs, "KlyPrefabLink") : 0;
    for (uint32_t i = 0; i < n; i++) {
        KlyEntity e = made[i];
        kly_kdl_foreach_child(p->nodes.data[i], c) {
            if (strcmp(c->name, "pair") == 0) {
                const char *rel;
                if (!kdl_str_arg(c, 0, &rel)) continue;
                KlyId rid = kly_component_lookup(ecs, rel);
                int32_t ti = index_of(p, kly_kdl_as_uint(kly_kdl_get_arg(c, 1), 0));
                if (!rid || ti < 0) continue; /* unknown, or outside the prefab */
                if (rid == KLY_ID(ChildOf) && i == 0) continue;
                KlyId pid = kly_pair(rid, made[ti]);
                const KlyTypeDesc *t = kly_component_type(ecs, rid);
                if (t && t->size) {
                    void *tmp = kly_alloc_aligned(t->size, t->align);
                    kly_value_init(ctx.types, t->id, tmp, 1);
                    if (kly_serial_read_kdl(&ctx, t->id, tmp, c)) kly_set_id(ecs, e, pid, tmp);
                    kly_value_fini(ctx.types, t->id, tmp, 1);
                    kly_free_aligned(tmp);
                } else {
                    kly_add_id(ecs, e, pid);
                }
                continue;
            }
            KlyId id = kly_component_lookup(ecs, c->name);
            const KlyTypeDesc *t = id ? kly_component_type(ecs, id) : NULL;
            if (!t || id == KLY_ID(KlyGuid) || strcmp(c->name, "KlyPrefabLink") == 0 || strcmp(c->name, "KlyZoneRaw") == 0) {
                if (!t) kly_log_warn("prefab %s: unknown component \"%s\" skipped", kly_prefab_name(p), c->name);
                continue;
            }
            if (!t->size) {
                kly_add_id(ecs, e, id);
                continue;
            }
            void *tmp = kly_alloc_aligned(t->size, t->align);
            kly_value_init(ctx.types, t->id, tmp, 1);
            if (id == KLY_ID(KlyTransform) && i == 0) {
                kly_serial_read_kdl(&ctx, t->id, tmp, c);
                ((KlyTransform *)tmp)->pos = desc.pos;
                kly_set_id(ecs, e, id, tmp);
            } else if (kly_serial_read_kdl(&ctx, t->id, tmp, c)) {
                kly_set_id(ecs, e, id, tmp);
            } else {
                kly_log_warn("prefab %s: component \"%s\" doesn't read", kly_prefab_name(p), c->name);
            }
            kly_value_fini(ctx.types, t->id, tmp, 1);
            kly_free_aligned(tmp);
        }
        if (i == 0 && !kly_prefab_component_node(p, 0, "KlyTransform")) {
            KlyTransform t = kly_transform_identity();
            t.pos = desc.pos;
            kly_set_id(ecs, e, KLY_ID(KlyTransform), &t);
        }
        if (i == 0 && desc.parent) kly_add_id(ecs, e, kly_pair(KLY_ID(ChildOf), desc.parent));
        if (desc.zone) kly_add_id(ecs, e, kly_pair(KLY_ID(InZone), desc.zone));
        if (desc.world) kly_add_id(ecs, e, kly_pair(KLY_ID(InWorld), desc.world));
        if (link_id) {
            /* this prefab's level, then the entity's nesting in the file */
            KlyPrefabLevel stack[16] = { { .prefab = desc.link, .node = i } };
            KlyPrefabLink file;
            uint32_t depth = 1;
            if (read_link(p, ecs, i, &file)) depth += kly_prefab_link_stack(&file, stack + 1, 15);
            if (depth > 16) depth = 16;
            KlyPrefabLink link = { 0 };
            kly_prefab_link_set_stack(&link, stack, depth);
            kly_set_id(ecs, e, link_id, &link);
            kly_prefab_link_set_stack(&link, NULL, 0);
            kly_vec_free(&link.levels);
            fini_link(ecs, &file);
        }
        if (desc.out && i < desc.out_cap) desc.out[i] = e;
    }
    KlyEntity root = made[0];
    kly_free(made);
    return root;
}

/* ---- writing ---- */

typedef KlyVec(KlyEntity) EntVec;

typedef struct GuidEnt {
    uint64_t guid;
    KlyEntity e;
} GuidEnt;

static int guid_ent_cmp(const void *a, const void *b) {
    const GuidEnt *x = a, *y = b;
    if (x->guid != y->guid) return x->guid < y->guid ? -1 : 1;
    return x->e < y->e ? -1 : x->e > y->e;
}

static void collect_members(KlyEcs *ecs, KlyEntity e, EntVec *out, uint32_t depth) {
    kly_vec_push(out, e);
    if (depth > 64) return;
    KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { kly_pair(KLY_ID(ChildOf), e), KLY_ACCESS_NONE, KLY_OPER_AND } } });
    KlyVec(GuidEnt) kids = { 0 };
    for (KlyIter it = kly_query_iter(ecs, q); kly_query_next(&it);)
        for (uint32_t i = 0; i < it.count; i++) kly_vec_push(&kids, (GuidEnt){ kly_entity_guid(ecs, it.entities[i]), it.entities[i] });
    kly_query_free(ecs, q);
    if (kids.len > 1) world_sort(kids.data, kids.len, sizeof(GuidEnt), guid_ent_cmp);
    kly_vec_foreach(GuidEnt, k, &kids) collect_members(ecs, k->e, out, depth + 1);
    kly_vec_free(&kids);
}

uint32_t kly_prefab_members(KlyEcs *ecs, KlyEntity root, KlyEntity *out, uint32_t cap) {
    if (!ecs || !root || !kly_entity_alive(ecs, root)) return 0;
    EntVec all = { 0 };
    collect_members(ecs, root, &all, 0);
    for (uint32_t i = 0; i < all.len && i < cap; i++) out[i] = all.data[i];
    uint32_t n = all.len;
    kly_vec_free(&all);
    return n;
}

typedef struct WriteCtx {
    KlyEcs *ecs;
    const EntVec *members;
} WriteCtx;

static uint64_t local_id(const WriteCtx *w, KlyEntity e) {
    for (uint32_t i = 0; e && i < w->members->len; i++)
        if (w->members->data[i] == e) return i + 1;
    return 0;
}

static uint64_t remap_write(void *user, uint64_t e) { return local_id(user, (KlyEntity)e); }

typedef struct CompName {
    KlyId id;
    const char *name;
    uint64_t target;          /* pairs: the target's prefab id */
    bool pair;
} CompName;
typedef KlyVec(CompName) CompVec;

typedef struct CollectCtx {
    WriteCtx *w;
    CompVec *out;
    KlyId skip_link, skip_raw;
} CollectCtx;

static void collect_comp(KlyId id, void *user) {
    CollectCtx *c = user;
    KlyEcs *ecs = c->w->ecs;
    if (id == KLY_ID(KlyGuid) || (c->skip_link && id == c->skip_link) || (c->skip_raw && id == c->skip_raw)) return;
    if (kly_id_is_pair(id)) {
        KlyId rel = kly_pair_rel(id);
        if (rel == KLY_ID(InZone) || rel == KLY_ID(InWorld)) return;
        const KlyTypeDesc *t = kly_component_type(ecs, rel);
        uint64_t target = local_id(c->w, kly_entity_from_index(ecs, kly_pair_target_index(id)));
        if (!t || !target) return; /* outside the prefab (the root's own parent, say) */
        kly_vec_push(c->out, (CompName){ id, t->name, target, true });
        return;
    }
    const KlyTypeDesc *t = kly_component_type(ecs, id);
    if (t) kly_vec_push(c->out, (CompName){ id, t->name, 0, false });
}

static int comp_cmp(const void *a, const void *b) {
    const CompName *x = a, *y = b;
    if (x->pair != y->pair) return x->pair ? 1 : -1;
    int r = strcmp(x->name, y->name);
    if (r) return r;
    return x->target < y->target ? -1 : x->target > y->target;
}

bool kly_prefab_write(KlyEcs *ecs, KlyEntity root, KlyStrBuf *out) {
    return kly_prefab_write_as(ecs, root, 0, NULL, NULL, out);
}

/* e's link as kept in prefab `self`: the levels below self's (all of
 * them when self isn't in it), hashes filled in. False: nothing to keep. */
static bool nested_link(const KlyPrefabLink *l, uint64_t self, KlyPrefabHashFn hash_of, void *user, KlyPrefabLink *out) {
    KlyPrefabLevel stack[16];
    uint32_t n = kly_prefab_link_stack(l, stack, 16);
    if (n > 16) n = 16;
    uint32_t from = 0;
    for (uint32_t i = 0; self && i < n; i++)
        if (stack[i].prefab == self) from = i + 1;
    if (from >= n) return false;
    for (uint32_t i = from; i < n; i++) stack[i].hash = hash_of ? hash_of(user, stack[i].prefab) : 0;
    memset(out, 0, sizeof *out);
    kly_prefab_link_set_stack(out, stack + from, n - from);
    return true;
}

bool kly_prefab_write_as(KlyEcs *ecs, KlyEntity root, uint64_t self, KlyPrefabHashFn hash_of, void *user, KlyStrBuf *out) {
    if (!ecs || !root || !kly_entity_alive(ecs, root)) return false;
    EntVec members = { 0 };
    collect_members(ecs, root, &members, 0);
    WriteCtx w = { ecs, &members };
    KlyKdlDoc d;
    kly_kdl_init(&d);
    KlyKdlNode *hn = kly_kdl_add(&d, NULL, "kprefab");
    kly_kdl_prop(&d, hn, "version", kly_kdl_int(KLY_PREFAB_VERSION));
    const char *nm = kly_entity_name(ecs, root);
    kly_kdl_prop(&d, hn, "name", kly_kdl_str(&d, nm ? nm : ""));
    KlySerialCtx ctx = kly_serial_ctx(kly_ecs_types(ecs));
    ctx.remap_entity = remap_write;
    ctx.remap_user = &w;
    KlyId link_id = kly_component_lookup(ecs, "KlyPrefabLink");
    CollectCtx cc = { &w, NULL, 0, kly_component_lookup(ecs, "KlyZoneRaw") };
    for (uint32_t i = 0; i < members.len; i++) {
        KlyEntity e = members.data[i];
        KlyKdlNode *en = kly_kdl_add(&d, NULL, "entity");
        kly_kdl_arg(&d, en, kly_kdl_uint(i + 1));
        CompVec comps = { 0 };
        cc.out = &comps;
        kly_entity_each_id(ecs, e, collect_comp, &cc);
        if (comps.len > 1) world_sort(comps.data, comps.len, sizeof(CompName), comp_cmp);
        kly_vec_foreach(CompName, cn, &comps) {
            KlyPrefabLink kept;
            if (link_id && cn->id == link_id) {
                if (!nested_link(kly_get_id(ecs, e, link_id), self, hash_of, user, &kept)) continue;
                KlyKdlNode *node = kly_kdl_add(&d, en, cn->name);
                kly_serial_write_kdl(&ctx, (KlyTypeId)link_id, &kept, NULL, &d, node);
                kly_prefab_link_set_stack(&kept, NULL, 0);
                kly_vec_free(&kept.levels);
                continue;
            }
            const KlyTypeDesc *t = kly_component_type(ecs, cn->pair ? kly_pair_rel(cn->id) : cn->id);
            KlyKdlNode *node;
            if (cn->pair) {
                node = kly_kdl_add(&d, en, "pair");
                kly_kdl_arg(&d, node, kly_kdl_str(&d, cn->name));
                kly_kdl_arg(&d, node, kly_kdl_uint(cn->target));
            } else {
                node = kly_kdl_add(&d, en, cn->name);
            }
            const void *data = t->size ? kly_get_id(ecs, e, cn->id) : NULL;
            if (!data) continue;
            if (i == 0 && cn->id == KLY_ID(KlyTransform)) {
                KlyTransform at_origin = *(const KlyTransform *)data;
                at_origin.pos = kly_v3(0, 0, 0);
                kly_serial_write_kdl(&ctx, t->id, &at_origin, NULL, &d, node);
            } else {
                kly_serial_write_kdl(&ctx, t->id, data, NULL, &d, node);
            }
        }
        kly_vec_free(&comps);
    }
    kly_kdl_write(&d.root, out);
    kly_kdl_free(&d);
    kly_vec_free(&members);
    return true;
}

/* ---- nested prefabs ---- */

uint64_t kly_prefab_hash(KlyStr text) { return kly_hash_bytes(text.ptr, text.len, 0x6b6d657461ull); }

static bool ov_has(const char *list, const char *line) {
    size_t n = strlen(line);
    for (const char *q = list ? list : ""; *q;) {
        const char *e = strchr(q, '\n');
        size_t len = e ? (size_t)(e - q) : strlen(q);
        if (len == n && memcmp(q, line, n) == 0) return true;
        q += len + (e ? 1 : 0);
    }
    return false;
}

/* One nested instance in p being re-synced. */
typedef struct Nested {
    uint64_t prefab;
    const KlyPrefab *q;
    uint64_t hash;
    int32_t *by_node;       /* q's index -> p's index (-1 none) */
    uint64_t *ids;          /* q's index -> p's id after (0 none) */
} Nested;

typedef struct ResyncCtx {
    const KlyPrefab *p;
    KlyEcs *ecs;
    const KlyPrefabResyncDesc *d;
    int32_t *nest_of;       /* p's index -> its Nested (-1: p's own) */
    uint32_t *q_node;       /* p's index -> its node in the nested prefab (after remap) */
    KlyVec(Nested) nested;
    const Nested *cur;      /* remapping q's ids */
} ResyncCtx;

static uint64_t remap_q(void *user, uint64_t i) {
    const ResyncCtx *r = user;
    return i < kly_prefab_count(r->cur->q) ? r->cur->ids[i] : 0;
}
static uint64_t remap_p(void *user, uint64_t i) {
    const ResyncCtx *r = user;
    return i < r->p->ids.len ? r->p->ids.data[i] : 0;
}
static uint64_t remap_same(void *user, uint64_t v) {
    KLY_UNUSED(user);
    return v;
}

typedef struct OutComp {
    const char *name;
    const KlyKdlNode *copy;  /* verbatim, or */
    KlyTypeId type;          /* a value of this type */
    void *value;
} OutComp;

static int out_comp_cmp(const void *a, const void *b) { return strcmp(((const OutComp *)a)->name, ((const OutComp *)b)->name); }

static bool skip_nested_comp(const char *name, bool root) {
    return strcmp(name, "pair") == 0 || strcmp(name, "KlyGuid") == 0 || strcmp(name, "KlyPrefabLink") == 0 ||
           strcmp(name, "KlyZoneRaw") == 0 || (root && strcmp(name, "KlyName") == 0);
}

/* The new link of a nested entity: its first level (overrides kept,
 * the new hash) on top of the nested prefab's own nesting of that node. */
static void nested_link_node(ResyncCtx *r, const Nested *n, uint32_t qi, const char *ov, KlyKdlDoc *d, KlyKdlNode *en) {
    KlyId lid = kly_component_lookup(r->ecs, "KlyPrefabLink");
    KlyPrefabLevel stack[16] = { { n->prefab, qi, (char *)ov, n->hash } };
    KlyPrefabLink inner;
    uint32_t depth = 1;
    if (read_link(n->q, r->ecs, qi, &inner)) depth += kly_prefab_link_stack(&inner, stack + 1, 15);
    if (depth > 16) depth = 16;
    KlyPrefabLink l = { 0 };
    kly_prefab_link_set_stack(&l, stack, depth);
    KlySerialCtx ctx = kly_serial_ctx(kly_ecs_types(r->ecs));
    kly_serial_write_kdl(&ctx, (KlyTypeId)lid, &l, NULL, d, kly_kdl_add(d, en, "KlyPrefabLink"));
    kly_prefab_link_set_stack(&l, NULL, 0);
    kly_vec_free(&l.levels);
    fini_link(r->ecs, &inner);
}

/* Entity pi of p (-1: new) as nested node qi of n, into en. */
static void merge_entity(ResyncCtx *r, const Nested *n, int32_t pi, uint32_t qi, const char *ov, KlyKdlDoc *d, KlyKdlNode *en) {
    KlyTypeRegistry *reg = kly_ecs_types(r->ecs);
    bool root = qi == 0;
    KlyVec(OutComp) comps = { 0 };
    const KlyKdlNode *pn = pi >= 0 ? r->p->nodes.data[pi] : NULL;
    char line[200];
    r->cur = n;
    /* the nested prefab's components, with what p overrides kept */
    kly_kdl_foreach_child(kly_prefab_node(n->q, qi), c) {
        if (skip_nested_comp(c->name, root)) continue;
        snprintf(line, sizeof line, "-%s", c->name);
        if (ov_has(ov, line)) continue;
        const KlyKdlNode *mine = pn ? kly_kdl_child(pn, c->name) : NULL;
        KlyId id = kly_component_lookup(r->ecs, c->name);
        const KlyTypeDesc *t = id ? kly_component_type(r->ecs, id) : NULL;
        if (!t || !t->size) {
            kly_vec_push(&comps, ((OutComp){ c->name, mine ? mine : c, 0, NULL }));
            continue;
        }
        void *qv = kly_alloc_aligned(t->size, t->align);
        kly_value_init(reg, t->id, qv, 1);
        kly_prefab_read_component(n->q, r->ecs, qi, id, qv, remap_q, r);
        if (mine) {
            void *pv = kly_alloc_aligned(t->size, t->align);
            kly_value_init(reg, t->id, pv, 1);
            kly_prefab_read_component(r->p, r->ecs, (uint32_t)pi, id, pv, remap_p, r);
            for (uint32_t i = 0; i < t->field_count; i++) {
                const KlyFieldDesc *f = &t->fields[i];
                snprintf(line, sizeof line, "%s.%s", t->name, f->name);
                bool own = root && id == KLY_ID(KlyTransform) && (strcmp(f->name, "pos") == 0 || strcmp(f->name, "rot") == 0);
                if (f->transient || own || ov_has(ov, line)) continue;
                uint32_t cnt = f->count > 1 ? f->count : 1;
                kly_value_fini(reg, f->type, (uint8_t *)pv + f->offset, cnt);
                kly_value_init(reg, f->type, (uint8_t *)pv + f->offset, cnt);
                kly_value_copy(reg, f->type, (uint8_t *)pv + f->offset, (uint8_t *)qv + f->offset, cnt);
            }
            kly_value_fini(reg, t->id, qv, 1);
            kly_free_aligned(qv);
            qv = pv;
        }
        kly_vec_push(&comps, ((OutComp){ t->name, NULL, t->id, qv }));
    }
    /* p's own: ones it added, and the ones a nested prefab never rules */
    if (pn)
        kly_kdl_foreach_child(pn, c) {
            if (strcmp(c->name, "pair") == 0 || strcmp(c->name, "KlyPrefabLink") == 0) continue;
            if (kly_prefab_component_node(n->q, qi, c->name) && !skip_nested_comp(c->name, root)) continue;
            snprintf(line, sizeof line, "+%s", c->name);
            bool keep = ov_has(ov, line) || strcmp(c->name, "KlyTransform") == 0 || strcmp(c->name, "KlyName") == 0 ||
                        strcmp(c->name, "KlyGuid") == 0;
            if (keep) kly_vec_push(&comps, ((OutComp){ c->name, c, 0, NULL }));
        }
    if (comps.len > 1) world_sort(comps.data, comps.len, sizeof(OutComp), out_comp_cmp);
    KlySerialCtx ctx = kly_serial_ctx(reg);
    ctx.remap_entity = remap_same;
    bool linked = false;
    kly_vec_foreach(OutComp, oc, &comps) {
        if (!linked && strcmp(oc->name, "KlyPrefabLink") > 0) {
            nested_link_node(r, n, qi, ov, d, en);
            linked = true;
        }
        if (oc->copy) {
            kly_kdl_copy_node(d, en, oc->copy);
        } else {
            kly_serial_write_kdl(&ctx, oc->type, oc->value, NULL, d, kly_kdl_add(d, en, oc->name));
            kly_value_fini(reg, oc->type, oc->value, 1);
            kly_free_aligned(oc->value);
        }
    }
    if (!linked) nested_link_node(r, n, qi, ov, d, en);
    kly_vec_free(&comps);
    /* pairs: p's (its parent and anything p set) */
    if (pn)
        kly_kdl_foreach_child(pn, c) if (strcmp(c->name, "pair") == 0) kly_kdl_copy_node(d, en, c);
}

static int32_t remapped(const KlyPrefabResyncDesc *d, uint64_t prefab, uint32_t node) {
    if (!d->remap || prefab != d->only) return (int32_t)node;
    return node < d->remap_count ? d->remap[node] : -1;
}

bool kly_prefab_resync(const KlyPrefab *p, KlyEcs *ecs, const KlyPrefabResyncDesc *d, KlyStrBuf *out, KlyStrBuf *log) {
    if (!p || !ecs || !d || !d->source || !kly_component_lookup(ecs, "KlyPrefabLink")) return false;
    uint32_t np = p->nodes.len;
    ResyncCtx r = { p, ecs, d, kly_calloc(np, sizeof(int32_t)), kly_calloc(np, sizeof(uint32_t)), { 0 }, NULL };
    char **ovs = kly_calloc(np, sizeof(char *));
    /* the nested instances: p's entities whose first level is a node 0 */
    for (uint32_t i = 0; i < np; i++) {
        r.nest_of[i] = -1;
        KlyPrefabLink l;
        bool has = read_link(p, ecs, i, &l);
        if (has) {
            ovs[i] = l.overrides ? kly_strdup(l.overrides) : NULL;
            r.q_node[i] = l.node;
        }
        if (has && l.node == 0 && (!d->only || l.prefab == d->only)) {
            uint64_t h = 0;
            const KlyPrefab *q = d->source(d->user, l.prefab, &h);
            if (q && (d->only || !l.hash || l.hash != h)) {
                Nested n = { l.prefab, q, h, kly_calloc(kly_prefab_count(q), sizeof(int32_t)),
                             kly_calloc(kly_prefab_count(q), sizeof(uint64_t)) };
                for (uint32_t k = 0; k < kly_prefab_count(q); k++) n.by_node[k] = -1;
                kly_vec_push(&r.nested, n);
                r.nest_of[i] = (int32_t)r.nested.len - 1;
                if (log && l.hash != h && l.hash)
                    kly_sb_appendf(log, "prefab %s: its nested prefab %s changed since it was saved; re-synced\n",
                                   d->name ? d->name : kly_prefab_name(p), kly_prefab_name(q));
            }
        }
        fini_link(ecs, &l);
    }
    if (!r.nested.len) {
        for (uint32_t i = 0; i < np; i++) kly_free(ovs[i]);
        kly_free(r.nest_of), kly_free(r.q_node), kly_free(ovs);
        return false;
    }
    /* members: under a nested root, with the same first-level prefab */
    for (uint32_t i = 0; i < np; i++) {
        if (r.nest_of[i] >= 0) continue;
        KlyPrefabLevel lv[1];
        if (!kly_prefab_levels(p, ecs, i, lv, 1)) continue;
        int32_t at = p->parents.data[i];
        for (uint32_t steps = 0; at >= 0 && steps < np; steps++, at = p->parents.data[at])
            if (r.nest_of[at] >= 0) break;
        if (at < 0 || r.nested.data[r.nest_of[at]].prefab != lv[0].prefab) continue;
        /* only when the chain between is all the same instance */
        bool same = true;
        for (int32_t up = p->parents.data[i]; up != at && up >= 0; up = p->parents.data[up]) {
            KlyPrefabLevel ul[1];
            same &= kly_prefab_levels(p, ecs, (uint32_t)up, ul, 1) && ul[0].prefab == lv[0].prefab;
        }
        if (same) r.nest_of[i] = r.nest_of[at];
    }
    /* renumbered nodes, and the map from the nested prefab into p */
    for (uint32_t i = 0; i < np; i++) {
        if (r.nest_of[i] < 0) continue;
        Nested *n = &r.nested.data[r.nest_of[i]];
        int32_t qi = remapped(d, n->prefab, r.q_node[i]);
        if (qi >= 0 && (uint32_t)qi < kly_prefab_count(n->q) && n->by_node[qi] < 0) {
            r.q_node[i] = (uint32_t)qi;
            n->by_node[qi] = (int32_t)i;
            n->ids[qi] = p->ids.data[i];
        } else {
            r.q_node[i] = UINT32_MAX; /* gone */
        }
    }
    /* entities to make: the nested prefab's that p has none of */
    uint64_t next_id = 0;
    kly_vec_foreach(uint64_t, id, &p->ids) if (*id > next_id) next_id = *id;
    kly_vec_foreach(Nested, n, &r.nested) {
        int32_t ri = n->by_node[0];
        char line[32];
        for (bool made = true; made;) {
            made = false;
            for (uint32_t k = 1; k < kly_prefab_count(n->q); k++) {
                snprintf(line, sizeof line, "-#%u", k);
                int32_t parent = kly_prefab_parent(n->q, k);
                if (n->ids[k] || parent < 0 || !n->ids[parent] || (ri >= 0 && ov_has(ovs[ri], line))) continue;
                n->ids[k] = ++next_id;
                made = true;
            }
        }
    }
    /* dropped: gone nodes and everything under them */
    bool *drop = kly_calloc(np ? np : 1, sizeof(bool));
    for (uint32_t i = 0; i < np; i++) {
        int32_t at = (int32_t)i;
        for (uint32_t steps = 0; at >= 0 && steps <= np; steps++, at = p->parents.data[at])
            if (r.nest_of[at] >= 0 && r.q_node[at] == UINT32_MAX) drop[i] = true;
    }
    /* the new text */
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    int32_t kept = 0;
    if (d->out_remap)
        for (uint32_t i = 0; i < np; i++) d->out_remap[i] = drop[i] ? -1 : kept++;
    kly_kdl_foreach_child(&p->doc.root, top) {
        if (strcmp(top->name, "entity") != 0) {
            kly_kdl_copy_node(&doc, NULL, top);
            continue;
        }
        int32_t i = index_of(p, kly_kdl_as_uint(kly_kdl_get_arg(top, 0), 0));
        if (i < 0 || drop[i]) continue;
        if (r.nest_of[i] < 0) {
            kly_kdl_copy_node(&doc, NULL, top);
            continue;
        }
        const Nested *n = &r.nested.data[r.nest_of[i]];
        KlyKdlNode *en = kly_kdl_add(&doc, NULL, "entity");
        kly_kdl_arg(&doc, en, kly_kdl_uint(p->ids.data[i]));
        /* the root's removed children are renumbered with the rest */
        KlyStrBuf ov = { 0 };
        for (const char *q = ovs[i] ? ovs[i] : ""; *q;) {
            const char *nl = strchr(q, '\n');
            size_t len = nl ? (size_t)(nl - q) : strlen(q);
            unsigned old;
            if (len > 2 && q[0] == '-' && q[1] == '#' && sscanf(q + 2, "%u", &old) == 1) {
                int32_t to = remapped(d, n->prefab, old);
                if (to > 0) kly_sb_appendf(&ov, "-#%d\n", to);
            } else {
                kly_sb_appendf(&ov, "%.*s\n", (int)len, q);
            }
            q += len + (nl ? 1 : 0);
        }
        merge_entity(&r, n, i, r.q_node[i], kly_sb_cstr(&ov), &doc, en);
        kly_sb_free(&ov);
    }
    kly_vec_foreach(Nested, n, &r.nested) {
        for (uint32_t k = 1; k < kly_prefab_count(n->q); k++) {
            if (!n->ids[k] || n->by_node[k] >= 0) continue;
            KlyKdlNode *en = kly_kdl_add(&doc, NULL, "entity");
            kly_kdl_arg(&doc, en, kly_kdl_uint(n->ids[k]));
            merge_entity(&r, n, -1, k, NULL, &doc, en);
            KlyKdlNode *pr = kly_kdl_add(&doc, en, "pair");
            kly_kdl_arg(&doc, pr, kly_kdl_str(&doc, "ChildOf"));
            kly_kdl_arg(&doc, pr, kly_kdl_uint(n->ids[kly_prefab_parent(n->q, k)]));
        }
    }
    kly_kdl_write(&doc.root, out);
    kly_kdl_free(&doc);
    kly_vec_foreach(Nested, n, &r.nested) kly_free(n->by_node), kly_free(n->ids);
    kly_vec_free(&r.nested);
    for (uint32_t i = 0; i < np; i++) kly_free(ovs[i]);
    kly_free(ovs), kly_free(drop), kly_free(r.nest_of), kly_free(r.q_node);
    return true;
}

/* ---- the importer ---- */

static bool cook_prefab(const void *src, size_t size, const KlyKdlNode *settings, KlyStrBuf *payload, char *err,
                        size_t cap) {
    KLY_UNUSED(settings);
    KlyStrBuf why = { 0 };
    KlyPrefab *p = kly_prefab_parse((KlyStr){ (const char *)src, size }, &why);
    if (!p) {
        snprintf(err, cap, "%s", why.len ? kly_sb_cstr(&why) : "not a .kprefab file");
        kly_sb_free(&why);
        return false;
    }
    kly_kdl_write(&p->doc.root, payload);
    kly_prefab_free(p);
    kly_sb_free(&why);
    return true;
}

/* A u64 field of a serialized struct: a property, or a child's argument. */
static uint64_t kdl_field_u64(const KlyKdlNode *n, const char *name) {
    const KlyKdlValue *v = kly_kdl_get_prop(n, name);
    if (!v) {
        const KlyKdlNode *c = kly_kdl_child(n, name);
        v = c ? kly_kdl_get_arg(c, 0) : NULL;
    }
    return kly_kdl_as_uint(v, 0);
}

/* The cook guard: the hashes of the prefabs this one holds go into its
 * cook key, so a change to one cooks it again; one changed since this
 * file was written is reported (games re-sync it when loading the
 * prefab, the editor rewrites the file). Read on the cooking database's
 * thread, against the database last opened. */
static uint64_t salt_prefab(const void *src, size_t size) {
    KlyAssetDb *db = kly_assets_current();
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    uint64_t salt = 0;
    if (db && kly_kdl_parse(&doc, (KlyStr){ (const char *)src, size })) {
        const KlyKdlNode *hdr = kly_kdl_child(&doc.root, "kprefab");
        const char *name = hdr ? kly_kdl_as_str(kly_kdl_get_prop(hdr, "name"), "") : "";
        KlyVec(uint64_t) warned = { 0 };
        kly_kdl_foreach_child(&doc.root, en) {
            const KlyKdlNode *l = strcmp(en->name, "entity") == 0 ? kly_kdl_child(en, "KlyPrefabLink") : NULL;
            uint64_t q = l ? kdl_field_u64(l, "prefab") : 0;
            KlyAssetInfo info;
            if (!q || !kly_assets_info(db, q, &info)) continue;
            salt = kly_hash_combine(salt, kly_hash_combine(q, info.content_hash));
            uint64_t recorded = kdl_field_u64(l, "hash");
            bool seen = false;
            kly_vec_foreach(uint64_t, w, &warned) seen |= *w == q;
            if (recorded && recorded != info.content_hash && !seen) {
                kly_vec_push(&warned, q);
                kly_log_warn("prefab %s: the prefab it holds, %s, changed since it was saved; a game re-syncs it when "
                             "loading (open and save %s in the editor to update the file)",
                             name[0] ? name : "?", info.path, name[0] ? name : "it");
            }
        }
        kly_vec_free(&warned);
    }
    kly_kdl_free(&doc);
    return salt;
}

int kly_prefab_register_importer(void) {
    return (int)kly_assets_register_importer(&(KlyAssetImporter){ .extension = KLY_PREFAB_EXTENSION, .type_name = "prefab",
                                                                  .version = 1, .kind = KLY_COOKED_PREFAB,
                                                                  .cook = cook_prefab, .salt = salt_prefab });
}
