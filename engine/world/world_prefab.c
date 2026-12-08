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
            KlyPrefabLink link = { .prefab = desc.link, .node = i };
            kly_set_id(ecs, e, link_id, &link);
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
    kly_kdl_write(&d.root, out);
    kly_kdl_free(&d);
    kly_vec_free(&members);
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

int kly_prefab_register_importer(void) {
    return (int)kly_assets_register_importer(&(KlyAssetImporter){ .extension = KLY_PREFAB_EXTENSION, .type_name = "prefab",
                                                                  .version = 1, .kind = KLY_COOKED_PREFAB,
                                                                  .cook = cook_prefab });
}
