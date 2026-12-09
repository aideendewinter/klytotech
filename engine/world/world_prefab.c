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
    KlyId id = kly_component_lookup(ecs, "KlyPrefabLink");
    if (id) KlyPrefabLink__kly_type = (KlyTypeId)id;
    else kly_register(ecs, KlyPrefabLink);
}

struct KlyPrefab {
    KlyKdlDoc doc;
    KlyVec(const KlyKdlNode *) nodes;   /* entity nodes, file order (root first) */
    KlyVec(uint64_t) ids;               /* their prefab ids */
    KlyVec(int32_t) parents;            /* index of the ChildOf target, -1 none */
    KlyVec(KlyPrefabNested) nested;     /* nested prefab references, file order (parent as an index) */
    KlyVec(const KlyKdlNode *) nested_nodes; /* their KDL nodes (the holder's overrides) */
    char *name;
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

/* A nested reference's place: KlyTransform { pos x y z; rot x y z w; scale x y z } */
static void read_floats(const KlyKdlNode *n, const char *name, float *out, uint32_t count) {
    const KlyKdlNode *c = n ? kly_kdl_child(n, name) : NULL;
    for (uint32_t i = 0; c && i < count; i++) {
        const KlyKdlValue *v = kly_kdl_get_arg(c, i);
        if (v) out[i] = (float)kly_kdl_as_float(v, out[i]);
    }
}

static KlyTransform read_place(const KlyKdlNode *n) {
    KlyTransform t = kly_transform_identity();
    const KlyKdlNode *tn = kly_kdl_child(n, "KlyTransform");
    read_floats(tn, "pos", &t.pos.x, 3);
    read_floats(tn, "rot", &t.rot.x, 4);
    read_floats(tn, "scale", &t.scale.x, 3);
    return t;
}

static void write_floats(KlyKdlDoc *d, KlyKdlNode *parent, const char *name, const float *v, uint32_t count) {
    KlyKdlNode *c = kly_kdl_add(d, parent, name);
    for (uint32_t i = 0; i < count; i++) kly_kdl_arg(d, c, kly_kdl_float(v[i]));
}

static void write_place(KlyKdlDoc *d, KlyKdlNode *n, const KlyTransform *t) {
    KlyKdlNode *tn = kly_kdl_add(d, n, "KlyTransform");
    write_floats(d, tn, "pos", &t->pos.x, 3);
    write_floats(d, tn, "rot", &t->rot.x, 4);
    write_floats(d, tn, "scale", &t->scale.x, 3);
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
    kly_kdl_foreach_child(&p->doc.root, n) {
        if (strcmp(n->name, "nested") != 0) continue;
        KlyPrefabNested r = { .prefab = kly_kdl_as_uint(kly_kdl_get_prop(n, "prefab"), 0), .local = read_place(n) };
        int32_t at = index_of(p, kly_kdl_as_uint(kly_kdl_get_prop(n, "parent"), 0));
        if (!r.prefab || at < 0) {
            perr(err, n->line, r.prefab ? "a nested prefab's parent isn't one of the prefab's entities" : "a nested prefab needs prefab=");
            kly_prefab_free(p);
            return NULL;
        }
        r.parent = (uint32_t)at;
        kly_vec_push(&p->nested, r);
        kly_vec_push(&p->nested_nodes, n);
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
    kly_vec_free(&p->nested);
    kly_vec_free(&p->nested_nodes);
    kly_free(p->name);
    kly_free(p);
}

uint32_t kly_prefab_count(const KlyPrefab *p) { return p ? p->nodes.len : 0; }
const char *kly_prefab_name(const KlyPrefab *p) { return p && p->name ? p->name : ""; }
int32_t kly_prefab_parent(const KlyPrefab *p, uint32_t i) { return p && i < p->parents.len ? p->parents.data[i] : -1; }
const KlyKdlNode *kly_prefab_node(const KlyPrefab *p, uint32_t i) { return p && i < p->nodes.len ? p->nodes.data[i] : NULL; }

uint32_t kly_prefab_nested_count(const KlyPrefab *p) { return p ? p->nested.len : 0; }

/* A nested reference's overrides of its prefab's entity `node`: the
 * `node <n> overrides="..." { components }` child (NULL: none). */
static const KlyKdlNode *nested_entry(const KlyKdlNode *ref, uint32_t node, const char **list) {
    if (list) *list = "";
    if (!ref) return NULL;
    kly_kdl_foreach_child(ref, c) {
        if (strcmp(c->name, "node") != 0 || kly_kdl_as_uint(kly_kdl_get_arg(c, 0), UINT64_MAX) != node) continue;
        if (list) *list = kly_kdl_as_str(kly_kdl_get_prop(c, "overrides"), "");
        return c;
    }
    return NULL;
}

const char *kly_prefab_nested_overrides(const KlyPrefab *p, uint32_t k, uint32_t node) {
    const char *list = "";
    nested_entry(p && k < p->nested_nodes.len ? p->nested_nodes.data[k] : NULL, node, &list);
    return list;
}

static bool line_in(const char *list, const char *line, size_t n) {
    for (const char *q = list ? list : ""; *q;) {
        const char *e = strchr(q, '\n');
        size_t len = e ? (size_t)(e - q) : strlen(q);
        if (len == n && memcmp(q, line, n) == 0) return true;
        q += len + (e ? 1 : 0);
    }
    return false;
}

static bool has_linef(const char *list, const char *fmt, const char *a, const char *b) {
    char line[256];
    int n = snprintf(line, sizeof line, fmt, a, b);
    return n > 0 && (size_t)n < sizeof line && line_in(list, line, (size_t)n);
}

/* The holder's values over `value` (component t of the nested entity):
 * the fields its list names, read from its entry. */
static bool overlay_fields(KlySerialCtx *ctx, const KlyTypeDesc *t, const KlyKdlNode *entry, const char *list, void *value) {
    const KlyKdlNode *cn = entry ? kly_kdl_child(entry, t->name) : NULL;
    bool any = false;
    for (uint32_t i = 0; cn && i < t->field_count; i++) any |= has_linef(list, "%s.%s", t->name, t->fields[i].name);
    if (!any) return false;
    void *ov = kly_alloc_aligned(t->size, t->align);
    kly_value_init(ctx->types, t->id, ov, 1);
    bool changed = false;
    if (kly_serial_read_kdl(ctx, t->id, ov, cn)) {
        for (uint32_t i = 0; i < t->field_count; i++) {
            const KlyFieldDesc *f = &t->fields[i];
            if (!has_linef(list, "%s.%s", t->name, f->name)) continue;
            uint32_t cnt = f->count > 1 ? f->count : 1;
            const KlyTypeDesc *ft = kly_types_get(ctx->types, f->type);
            size_t sz = (ft ? ft->size : kly_prim_size(f->type)) * cnt;
            if (memcmp((uint8_t *)value + f->offset, (uint8_t *)ov + f->offset, sz) == 0) continue;
            kly_value_fini(ctx->types, f->type, (uint8_t *)value + f->offset, cnt);
            kly_value_init(ctx->types, f->type, (uint8_t *)value + f->offset, cnt);
            kly_value_copy(ctx->types, f->type, (uint8_t *)value + f->offset, (uint8_t *)ov + f->offset, cnt);
            changed = true;
        }
    }
    kly_value_fini(ctx->types, t->id, ov, 1);
    kly_free_aligned(ov);
    return changed;
}

bool kly_prefab_nested_at(const KlyPrefab *p, uint32_t i, KlyPrefabNested *out) {
    if (!p || i >= p->nested.len) return false;
    if (out) *out = p->nested.data[i];
    return true;
}

static int u64_cmp(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

uint32_t kly_prefab_nested(const KlyPrefab *p, uint64_t *out, uint32_t cap) {
    uint32_t n = kly_prefab_nested_count(p);
    uint64_t *all = kly_calloc(n ? n : 1, sizeof(uint64_t));
    for (uint32_t i = 0; i < n; i++) all[i] = p->nested.data[i].prefab;
    if (n > 1) world_sort(all, n, sizeof(uint64_t), u64_cmp);
    uint32_t k = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (k && all[k - 1] == all[i]) continue;
        all[k++] = all[i];
    }
    for (uint32_t i = 0; i < k && i < cap; i++) out[i] = all[i];
    kly_free(all);
    return k;
}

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

/* ---- instances ---- */

static void set_guid(KlyEcs *ecs, KlyEntity e, uint64_t guid) {
    if (kly_ecs_is_deferred(ecs)) kly_set_id(ecs, e, KLY_ID(KlyGuid), &(KlyGuid){ guid });
    else kly_entity_set_guid(ecs, e, guid);
}

#define SPAWN_DEPTH 16u

/* The prefabs being spawned, outermost first: one that would hold itself
 * is skipped. */
typedef struct SpawnChain {
    uint64_t guid[SPAWN_DEPTH];
    uint32_t n;
} SpawnChain;

static KlyEntity spawn(KlyEcs *ecs, const KlyPrefab *p, const KlyPrefabSpawnDesc *d, SpawnChain *chain);

KlyEntity kly_prefab_spawn(KlyEcs *ecs, const KlyPrefab *p, const KlyPrefabSpawnDesc *d) {
    SpawnChain chain = { .n = 0 };
    if (d && d->link) chain.guid[chain.n++] = d->link;
    return spawn(ecs, p, d, &chain);
}

static KlyEntity spawn(KlyEcs *ecs, const KlyPrefab *p, const KlyPrefabSpawnDesc *d, SpawnChain *chain) {
    if (!ecs || !p || !p->nodes.len) return 0;
    KlyPrefabSpawnDesc desc = d ? *d : (KlyPrefabSpawnDesc){ 0 };
    uint32_t n = p->nodes.len;
    KlyEntity *made = kly_calloc(n, sizeof(KlyEntity));
    /* a nested instance: its holder's overrides (values, components added
     * and removed, children removed) */
    const KlyKdlNode *ref = desc.holder && desc.nest && desc.nest - 1 < desc.holder->nested_nodes.len
                                ? desc.holder->nested_nodes.data[desc.nest - 1]
                                : NULL;
    const char *root_list = "";
    nested_entry(ref, 0, &root_list);
    bool *skip = kly_calloc(n, sizeof(bool));
    for (uint32_t i = 1; i < n; i++) { /* parents come first in a prefab's file order or not: walk up */
        char line[32];
        int len = snprintf(line, sizeof line, "-#%u", i);
        skip[i] = line_in(root_list, line, (size_t)len);
        for (int32_t at = p->parents.data[i], steps = 0; !skip[i] && at > 0 && steps < (int32_t)n; at = p->parents.data[at], steps++) {
            len = snprintf(line, sizeof line, "-#%d", at);
            skip[i] = line_in(root_list, line, (size_t)len);
        }
    }
    /* entities and GUIDs first, in file order: references in any order resolve */
    for (uint32_t i = 0; i < n; i++) {
        if (skip[i]) continue;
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
        if (!e) continue;
        const char *list = "";
        const KlyKdlNode *entry = nested_entry(ref, i, &list);
        kly_kdl_foreach_child(p->nodes.data[i], c) {
            if (strcmp(c->name, "pair") == 0) {
                const char *rel;
                if (!kdl_str_arg(c, 0, &rel)) continue;
                KlyId rid = kly_component_lookup(ecs, rel);
                int32_t ti = index_of(p, kly_kdl_as_uint(kly_kdl_get_arg(c, 1), 0));
                if (!rid || ti < 0 || !made[ti]) continue; /* unknown, outside the prefab, or removed */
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
            if (has_linef(list, "-%s%s", c->name, "")) continue; /* the holder removed it */
            if (!t || id == KLY_ID(KlyGuid) || (link_id && id == link_id) || strcmp(c->name, "KlyZoneRaw") == 0) {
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
                if (desc.root_local) *(KlyTransform *)tmp = *desc.root_local;
                ((KlyTransform *)tmp)->pos = desc.pos;
                kly_set_id(ecs, e, id, tmp);
            } else if (kly_serial_read_kdl(&ctx, t->id, tmp, c)) {
                overlay_fields(&ctx, t, entry, list, tmp);
                kly_set_id(ecs, e, id, tmp);
            } else {
                kly_log_warn("prefab %s: component \"%s\" doesn't read", kly_prefab_name(p), c->name);
            }
            kly_value_fini(ctx.types, t->id, tmp, 1);
            kly_free_aligned(tmp);
        }
        /* components the holder added */
        for (const char *q = list; entry && *q;) {
            const char *nl = strchr(q, '\n');
            size_t len = nl ? (size_t)(nl - q) : strlen(q);
            char name[128];
            if (len > 1 && len < sizeof name && q[0] == '+') {
                memcpy(name, q + 1, len - 1);
                name[len - 1] = 0;
                KlyId id = kly_component_lookup(ecs, name);
                const KlyTypeDesc *t = id ? kly_component_type(ecs, id) : NULL;
                const KlyKdlNode *cn = kly_kdl_child(entry, name);
                if (t && !t->size) kly_add_id(ecs, e, id);
                else if (t && cn) {
                    void *tmp = kly_alloc_aligned(t->size, t->align);
                    kly_value_init(ctx.types, t->id, tmp, 1);
                    if (kly_serial_read_kdl(&ctx, t->id, tmp, cn)) kly_set_id(ecs, e, id, tmp);
                    kly_value_fini(ctx.types, t->id, tmp, 1);
                    kly_free_aligned(tmp);
                }
            }
            q += len + (nl ? 1 : 0);
        }
        if (i == 0 && !kly_prefab_component_node(p, 0, "KlyTransform")) {
            KlyTransform t = desc.root_local ? *desc.root_local : kly_transform_identity();
            t.pos = desc.pos;
            kly_set_id(ecs, e, KLY_ID(KlyTransform), &t);
        }
        if (i == 0 && desc.parent) kly_add_id(ecs, e, kly_pair(KLY_ID(ChildOf), desc.parent));
        if (desc.zone) kly_add_id(ecs, e, kly_pair(KLY_ID(InZone), desc.zone));
        if (desc.world) kly_add_id(ecs, e, kly_pair(KLY_ID(InWorld), desc.world));
        if (link_id) {
            KlyPrefabLink link = { .prefab = desc.link, .node = i, .nest = i == 0 ? desc.nest : 0,
                                   .held = ref && list[0] ? (char *)list : NULL };
            kly_set_id(ecs, e, link_id, &link);
        }
        if (desc.out && i < desc.out_cap) desc.out[i] = e;
    }
    /* nested prefabs, depth first after this one's own entities */
    for (uint32_t k = 0; desc.source && k < p->nested.len; k++) {
        const KlyPrefabNested *r = &p->nested.data[k];
        if (!made[r->parent]) continue; /* under a removed entity */
        bool loop = chain->n >= SPAWN_DEPTH;
        for (uint32_t c = 0; c < chain->n; c++) loop |= chain->guid[c] == r->prefab;
        if (loop) {
            kly_log_error("prefab %s: nested prefab %016llx would hold itself; skipped", kly_prefab_name(p),
                          (unsigned long long)r->prefab);
            continue;
        }
        const KlyPrefab *q = desc.source(desc.source_user, r->prefab);
        if (!q) {
            kly_log_warn("prefab %s: nested prefab %016llx is missing; skipped", kly_prefab_name(p), (unsigned long long)r->prefab);
            continue;
        }
        KlyPrefabSpawnDesc nd = { .zone = desc.zone, .world = desc.world, .pos = r->local.pos, .parent = made[r->parent],
                                  .authoring = desc.authoring, .link = desc.link ? r->prefab : 0, .source = desc.source,
                                  .source_user = desc.source_user, .root_local = &r->local, .nest = k + 1, .holder = p };
        chain->guid[chain->n++] = r->prefab;
        spawn(ecs, q, &nd, chain);
        chain->n--;
    }
    KlyEntity root = made[0];
    kly_free(made);
    kly_free(skip);
    return root;
}

bool kly_prefab_apply_nested(const KlyPrefab *holder, uint32_t k, const KlyPrefab *q, KlyEcs *ecs, uint32_t node, KlyEntity e,
                             const KlyEntity *q_by_node, const char *keep) {
    const KlyKdlNode *ref = holder && k < holder->nested_nodes.len ? holder->nested_nodes.data[k] : NULL;
    const char *list = "";
    const KlyKdlNode *entry = nested_entry(ref, node, &list);
    if (!entry || !q || !ecs || !e) return false;
    /* the lines the instance keeps as its own are left out */
    KlyStrBuf use = { 0 };
    for (const char *c = list; *c;) {
        const char *nl = strchr(c, '\n');
        size_t len = nl ? (size_t)(nl - c) : strlen(c);
        if (!line_in(keep, c, len)) kly_sb_appendf(&use, "%.*s\n", (int)len, c);
        c += len + (nl ? 1 : 0);
    }
    const char *lines = use.len ? kly_sb_cstr(&use) : "";
    RemapCtx rc = { q, NULL, NULL, q_by_node };
    KlySerialCtx ctx = kly_serial_ctx(kly_ecs_types(ecs));
    ctx.remap_entity = remap_read;
    ctx.remap_user = &rc;
    bool changed = false;
    kly_kdl_foreach_child(entry, cn) {
        KlyId id = kly_component_lookup(ecs, cn->name);
        const KlyTypeDesc *t = id ? kly_component_type(ecs, id) : NULL;
        if (!t) continue;
        if (has_linef(lines, "+%s%s", t->name, "") && !kly_has_id(ecs, e, id)) {
            if (!t->size) {
                kly_add_id(ecs, e, id);
            } else {
                void *tmp = kly_alloc_aligned(t->size, t->align);
                kly_value_init(ctx.types, t->id, tmp, 1);
                if (kly_serial_read_kdl(&ctx, t->id, tmp, cn)) kly_set_id(ecs, e, id, tmp);
                kly_value_fini(ctx.types, t->id, tmp, 1);
                kly_free_aligned(tmp);
            }
            changed = true;
            continue;
        }
        void *cur = t->size ? kly_get_mut_id(ecs, e, id) : NULL;
        if (cur) changed |= overlay_fields(&ctx, t, entry, lines, cur);
    }
    /* components it removed */
    for (const char *c = lines; *c;) {
        const char *nl = strchr(c, '\n');
        size_t len = nl ? (size_t)(nl - c) : strlen(c);
        char name[128];
        if (len > 1 && len < sizeof name && c[0] == '-' && c[1] != '#' && c[1] != '~') {
            memcpy(name, c + 1, len - 1);
            name[len - 1] = 0;
            KlyId id = kly_component_lookup(ecs, name);
            if (id && kly_has_id(ecs, e, id)) kly_remove_id(ecs, e, id), changed = true;
        }
        c += len + (nl ? 1 : 0);
    }
    kly_sb_free(&use);
    return changed;
}

bool kly_prefab_nested_value(const KlyPrefab *holder, uint32_t k, uint32_t node, KlyEcs *ecs, KlyId id, void *value,
                             const KlyPrefab *q, const KlyEntity *q_by_node) {
    const KlyKdlNode *ref = holder && k < holder->nested_nodes.len ? holder->nested_nodes.data[k] : NULL;
    const char *list = "";
    const KlyKdlNode *entry = nested_entry(ref, node, &list);
    const KlyTypeDesc *t = id && ecs ? kly_component_type(ecs, id) : NULL;
    if (!entry || !t || !t->size || !q) return false;
    RemapCtx rc = { q, NULL, NULL, q_by_node };
    KlySerialCtx ctx = kly_serial_ctx(kly_ecs_types(ecs));
    ctx.remap_entity = remap_read;
    ctx.remap_user = &rc;
    return overlay_fields(&ctx, t, entry, list, value);
}

bool kly_prefab_drop_nested_overrides(const KlyPrefab *p, uint32_t k, uint32_t node, const char *lines, KlyStrBuf *out) {
    if (!p || k >= p->nested_nodes.len) return false;
    const KlyKdlNode *ref = p->nested_nodes.data[k];
    const char *list = "";
    const KlyKdlNode *entry = nested_entry(ref, node, &list);
    KlyStrBuf keep = { 0 };
    bool dropped = false;
    for (const char *c = list; *c;) {
        const char *nl = strchr(c, '\n');
        size_t len = nl ? (size_t)(nl - c) : strlen(c);
        if (len && line_in(lines, c, len)) dropped = true;
        else if (len) kly_sb_appendf(&keep, "%.*s\n", (int)len, c);
        c += len + (nl ? 1 : 0);
    }
    if (dropped) {
        KlyKdlDoc d;
        kly_kdl_init(&d);
        kly_kdl_foreach_child(&p->doc.root, top) {
            if (top != ref) {
                kly_kdl_copy_node(&d, NULL, top);
                continue;
            }
            KlyKdlNode *nn = kly_kdl_add(&d, NULL, "nested");
            kly_kdl_prop(&d, nn, "prefab", kly_kdl_uint(kly_kdl_as_uint(kly_kdl_get_prop(top, "prefab"), 0)));
            kly_kdl_prop(&d, nn, "parent", kly_kdl_uint(kly_kdl_as_uint(kly_kdl_get_prop(top, "parent"), 0)));
            kly_kdl_foreach_child(top, c) {
                if (c != entry) {
                    kly_kdl_copy_node(&d, nn, c);
                } else if (keep.len) {
                    KlyKdlNode *cc = kly_kdl_copy_node(&d, nn, c);
                    kly_kdl_prop(&d, cc, "overrides", kly_kdl_str(&d, kly_sb_cstr(&keep)));
                }
            }
        }
        kly_kdl_write(&d.root, out);
        kly_kdl_free(&d);
    }
    kly_sb_free(&keep);
    return dropped;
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

/* Another prefab's instance root under a prefab being written as `self`. */
static bool nested_root(KlyEcs *ecs, KlyEntity e, uint64_t self) {
    KlyId lid = kly_component_lookup(ecs, "KlyPrefabLink");
    const KlyPrefabLink *l = lid ? kly_get_id(ecs, e, lid) : NULL;
    return l && l->prefab && l->node == 0 && l->prefab != self;
}

/* e and its descendants, children in GUID order, depth first; with
 * `nested`, instance roots of other prefabs go there instead, without
 * what is under them. */
static void collect_split(KlyEcs *ecs, KlyEntity e, EntVec *out, EntVec *nested, uint64_t self, uint32_t depth) {
    if (depth && nested && nested_root(ecs, e, self)) {
        kly_vec_push(nested, e);
        return;
    }
    kly_vec_push(out, e);
    if (depth > 64) return;
    KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { kly_pair(KLY_ID(ChildOf), e), KLY_ACCESS_NONE, KLY_OPER_AND } } });
    KlyVec(GuidEnt) kids = { 0 };
    for (KlyIter it = kly_query_iter(ecs, q); kly_query_next(&it);)
        for (uint32_t i = 0; i < it.count; i++) kly_vec_push(&kids, (GuidEnt){ kly_entity_guid(ecs, it.entities[i]), it.entities[i] });
    kly_query_free(ecs, q);
    if (kids.len > 1) world_sort(kids.data, kids.len, sizeof(GuidEnt), guid_ent_cmp);
    kly_vec_foreach(GuidEnt, k, &kids) collect_split(ecs, k->e, out, nested, self, depth + 1);
    kly_vec_free(&kids);
}

static void collect_members(KlyEcs *ecs, KlyEntity e, EntVec *out, uint32_t depth) {
    collect_split(ecs, e, out, NULL, 0, depth);
}

static uint32_t copy_out(EntVec *v, KlyEntity *out, uint32_t cap) {
    for (uint32_t i = 0; i < v->len && i < cap; i++) out[i] = v->data[i];
    uint32_t n = v->len;
    kly_vec_free(v);
    return n;
}

uint32_t kly_prefab_owned(KlyEcs *ecs, KlyEntity root, uint64_t self, KlyEntity *out, uint32_t cap) {
    if (!ecs || !root || !kly_entity_alive(ecs, root)) return 0;
    EntVec own = { 0 }, nested = { 0 };
    collect_split(ecs, root, &own, &nested, self, 0);
    kly_vec_free(&nested);
    return copy_out(&own, out, cap);
}

uint32_t kly_prefab_nested_roots(KlyEcs *ecs, KlyEntity root, uint64_t self, KlyEntity *out, uint32_t cap) {
    if (!ecs || !root || !kly_entity_alive(ecs, root)) return 0;
    EntVec own = { 0 }, nested = { 0 };
    collect_split(ecs, root, &own, &nested, self, 0);
    kly_vec_free(&own);
    return copy_out(&nested, out, cap);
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

static bool write_prefab(KlyEcs *ecs, KlyEntity root, bool split, uint64_t self, KlyStrBuf *out);

/* In a holder's overrides, entity fields point at the nested prefab's own
 * ids (its link's node + 1; 0 outside it). */
typedef struct NestedRemap {
    KlyEcs *ecs;
    KlyId lid;
    uint64_t prefab;
} NestedRemap;

static uint64_t remap_nested_write(void *user, uint64_t v) {
    NestedRemap *r = user;
    KlyEntity e = (KlyEntity)v;
    const KlyPrefabLink *l = e && kly_entity_alive(r->ecs, e) ? kly_get_id(r->ecs, e, r->lid) : NULL;
    return l && l->prefab == r->prefab ? (uint64_t)l->node + 1 : 0;
}

/* The holder's overrides of one nested instance: each of its entities
 * whose link lists overrides, the lines (but those of its own nested
 * prefabs, "-~n" and "~n") and the values they name. */
static void write_nested_overrides(KlyEcs *ecs, KlyEntity nroot, uint64_t prefab, KlyKdlDoc *d, KlyKdlNode *nn) {
    KlyId lid = kly_component_lookup(ecs, "KlyPrefabLink");
    EntVec own = { 0 }, deeper = { 0 };
    collect_split(ecs, nroot, &own, &deeper, prefab, 0);
    NestedRemap nr = { ecs, lid, prefab };
    KlySerialCtx ctx = kly_serial_ctx(kly_ecs_types(ecs));
    ctx.remap_entity = remap_nested_write;
    ctx.remap_user = &nr;
    kly_vec_foreach(KlyEntity, e, &own) {
        const KlyPrefabLink *l = kly_get_id(ecs, *e, lid);
        if (!l || l->prefab != prefab || !l->overrides || !l->overrides[0]) continue;
        KlyStrBuf lines = { 0 };
        KlyVec(const char *) comps = { 0 };
        for (const char *q = l->overrides; *q;) {
            const char *nl = strchr(q, '\n');
            size_t len = nl ? (size_t)(nl - q) : strlen(q);
            bool nested_line = (len > 1 && q[0] == '~') || (len > 2 && q[0] == '-' && q[1] == '~');
            if (len && !nested_line) kly_sb_appendf(&lines, "%.*s\n", (int)len, q);
            q += len + (nl ? 1 : 0);
        }
        if (!lines.len) {
            kly_sb_free(&lines);
            continue;
        }
        KlyKdlNode *en = kly_kdl_add(d, nn, "node");
        kly_kdl_arg(d, en, kly_kdl_uint(l->node));
        kly_kdl_prop(d, en, "overrides", kly_kdl_str(d, kly_sb_cstr(&lines)));
        /* the values: each component a line names, once, in name order */
        CompVec cv = { 0 };
        WriteCtx w = { ecs, &own };
        CollectCtx cc = { &w, &cv, lid, kly_component_lookup(ecs, "KlyZoneRaw") };
        kly_entity_each_id(ecs, *e, collect_comp, &cc);
        if (cv.len > 1) world_sort(cv.data, cv.len, sizeof(CompName), comp_cmp);
        kly_vec_foreach(CompName, cn, &cv) {
            if (cn->pair) continue;
            const char *ls = kly_sb_cstr(&lines);
            bool named = has_linef(ls, "+%s%s", cn->name, "");
            const KlyTypeDesc *t = kly_component_type(ecs, cn->id);
            for (uint32_t i = 0; t && !named && i < t->field_count; i++) named = has_linef(ls, "%s.%s", cn->name, t->fields[i].name);
            if (!named || !t) continue;
            KlyKdlNode *node = kly_kdl_add(d, en, cn->name);
            const void *data = t->size ? kly_get_id(ecs, *e, cn->id) : NULL;
            if (data) kly_serial_write_kdl(&ctx, t->id, data, NULL, d, node);
        }
        kly_vec_free(&cv);
        kly_vec_free(&comps);
        kly_sb_free(&lines);
    }
    kly_vec_free(&own);
    kly_vec_free(&deeper);
}

bool kly_prefab_write(KlyEcs *ecs, KlyEntity root, KlyStrBuf *out) { return write_prefab(ecs, root, false, 0, out); }

bool kly_prefab_write_as(KlyEcs *ecs, KlyEntity root, uint64_t self, KlyStrBuf *out) {
    return write_prefab(ecs, root, true, self, out);
}

static bool write_prefab(KlyEcs *ecs, KlyEntity root, bool split, uint64_t self, KlyStrBuf *out) {
    if (!ecs || !root || !kly_entity_alive(ecs, root)) return false;
    EntVec members = { 0 }, nested = { 0 };
    collect_split(ecs, root, &members, split ? &nested : NULL, self, 0);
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
    CollectCtx cc = { &w, NULL, kly_component_lookup(ecs, "KlyPrefabLink"), kly_component_lookup(ecs, "KlyZoneRaw") };
    for (uint32_t i = 0; i < members.len; i++) {
        KlyEntity e = members.data[i];
        KlyKdlNode *en = kly_kdl_add(&d, NULL, "entity");
        kly_kdl_arg(&d, en, kly_kdl_uint(i + 1));
        CompVec comps = { 0 };
        cc.out = &comps;
        kly_entity_each_id(ecs, e, collect_comp, &cc);
        if (comps.len > 1) world_sort(comps.data, comps.len, sizeof(CompName), comp_cmp);
        kly_vec_foreach(CompName, cn, &comps) {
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
    /* other prefabs' instances: references (the prefab, its parent here, its place) */
    KlyId lid = kly_component_lookup(ecs, "KlyPrefabLink");
    kly_vec_foreach(KlyEntity, ne, &nested) {
        const KlyPrefabLink *l = kly_get_id(ecs, *ne, lid);
        uint64_t parent = local_id(&w, kly_target(ecs, *ne, KLY_ID(ChildOf), 0));
        const KlyTransform *t = kly_get_id(ecs, *ne, KLY_ID(KlyTransform));
        KlyTransform place = t ? *t : kly_transform_identity();
        KlyKdlNode *nn = kly_kdl_add(&d, NULL, "nested");
        kly_kdl_prop(&d, nn, "prefab", kly_kdl_uint(l->prefab));
        kly_kdl_prop(&d, nn, "parent", kly_kdl_uint(parent));
        write_place(&d, nn, &place);
        write_nested_overrides(ecs, *ne, l->prefab, &d, nn);
    }
    kly_kdl_write(&d.root, out);
    kly_kdl_free(&d);
    kly_vec_free(&members);
    kly_vec_free(&nested);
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

/* Nested prefabs are a plain dependency: cooking checks they exist (a
 * missing one is reported; it is skipped when spawning), and whether they
 * do goes into the cook key, so adding one later cooks this again. Read
 * on the cooking database's thread, against the database last opened. */
static uint64_t salt_prefab(const void *src, size_t size) {
    KlyAssetDb *db = kly_assets_current();
    KlyPrefab *p = db ? kly_prefab_parse((KlyStr){ (const char *)src, size }, NULL) : NULL;
    uint64_t salt = 0;
    uint32_t n = kly_prefab_nested(p, NULL, 0);
    uint64_t *q = kly_calloc(n ? n : 1, sizeof(uint64_t));
    kly_prefab_nested(p, q, n);
    for (uint32_t i = 0; i < n; i++) {
        KlyAssetInfo info;
        bool there = kly_assets_info(db, q[i], &info);
        salt = kly_hash_combine(salt, kly_hash_combine(q[i], there));
        if (!there)
            kly_log_warn("prefab %s: the nested prefab %016llx isn't in the project", kly_prefab_name(p), (unsigned long long)q[i]);
    }
    kly_free(q);
    kly_prefab_free(p);
    return salt;
}

int kly_prefab_register_importer(void) {
    return (int)kly_assets_register_importer(&(KlyAssetImporter){ .extension = KLY_PREFAB_EXTENSION, .type_name = "prefab",
                                                                  .version = 1, .kind = KLY_COOKED_PREFAB,
                                                                  .cook = cook_prefab, .salt = salt_prefab });
}
