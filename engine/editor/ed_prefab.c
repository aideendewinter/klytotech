/* Klytotech editor — prefabs (kly/prefab.h): Create Prefab... from the
 * Outliner, placing one by dragging it from Assets into the viewport,
 * opening one to edit and saving it, the Inspector's prefab bar and its
 * overrides with Revert, and keeping placed instances up to date.
 *
 * Instances are flattened into their zone (every component saved there)
 * with a KlyPrefabLink on each entity. An override is a field whose value
 * differs from the prefab's, a component the instance added or removed,
 * or (on the root) a child it removed; the list is worked out again after
 * every change to the history, and stored in the link so a zone loaded
 * later knows what to keep when the prefab changed meanwhile. The root's
 * position, rotation and name always belong to the instance.
 *
 * When a prefab changes (saved here, or its file changed on disk), every
 * instance in a loaded zone first works out its overrides against the old
 * prefab, then takes the new prefab's values for everything else; a zone
 * loaded later does the same from its stored list. Those updates are not
 * undo steps (the prefab file isn't either): they mark the zones unsaved.
 *
 * Nested prefabs: every entity belongs to the one prefab whose file
 * defines it. An instance of Q under an instance of P is Q's (its link
 * says Q, `nest` which of P's references it is), so Q's changes reach it
 * like any instance of Q, and its overrides are its own. P's file holds
 * the reference (Q, the parent, the place) and P's own overrides of Q's
 * entities; P's instances add, remove and move their nested instances to
 * match, unless the root's overrides say the instance removed ("-~k") or
 * moved ("~k") one, and put P's overrides on them. A nested entity's link
 * lists its overrides against Q's file and, in `held`, the ones that are
 * P's; the rest are the instance's own. Apply writes the outermost prefab
 * (P, Q's overrides included as P's); Apply to Q writes Q. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/assets.h"
#include "kly/editor_undo.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/prefab.h"
#include "kly/world.h"

#include <stdio.h>
#include <string.h>

typedef struct EdPrefabEntry {
    uint64_t guid;
    KlyPrefab *p;
    uint64_t hash;           /* of the source text it was parsed from */
} EdPrefabEntry;

struct EdPrefabs {
    KlyProject *project;     /* the project this state is for */
    KlyVec(EdPrefabEntry) cache;
    uint64_t undo_rev;       /* history revision overrides were worked out at */
    /* the open prefab: an instance placed to edit it */
    uint64_t open_guid, open_root;  /* asset, root entity GUID */
    /* Create Prefab... */
    bool dialog, dialog_focus;
    KlyEntity dialog_entity;
    char path[256];
    char error[200];
};

typedef KlyVec(KlyEntity) EntVec;

static EdPrefabs *state(KlyEditor *ed) {
    if (ed->prefabs && ed->prefabs->project != ed->project) ed_prefab_free(ed);
    if (!ed->prefabs) {
        ed->prefabs = KLY_NEW(EdPrefabs);
        ed->prefabs->project = ed->project;
    }
    return ed->prefabs;
}

void ed_prefab_free(KlyEditor *ed) {
    EdPrefabs *s = ed->prefabs;
    if (!s) return;
    kly_vec_foreach(EdPrefabEntry, c, &s->cache) kly_prefab_free(c->p);
    kly_vec_free(&s->cache);
    kly_free(s);
    ed->prefabs = NULL;
}

static KlyId link_id(KlyEditor *ed) {
    KlyId id = kly_component_lookup(ed->ecs, "KlyPrefabLink");
    if (!id) {
        kly_prefab_register(ed->ecs);
        id = kly_component_lookup(ed->ecs, "KlyPrefabLink");
    }
    return id;
}

static const KlyPrefabLink *link_of(KlyEditor *ed, KlyEntity e) {
    KlyId id = link_id(ed);
    return e && id && kly_entity_alive(ed->ecs, e) ? kly_get_id(ed->ecs, e, id) : NULL;
}

/* ---- the cache ---- */

static bool source_path(KlyEditor *ed, uint64_t guid, KlyStrBuf *abs, char *rel, size_t cap) {
    KlyAssetDb *db = kly_editor_assets(ed);
    KlyAssetInfo info;
    if (!db || !guid || !kly_assets_info(db, guid, &info)) return false;
    if (rel) snprintf(rel, cap, "%s", info.path);
    if (abs) {
        kly_sb_clear(abs);
        kly_sb_appendf(abs, "%s/assets/%s", ed->root, info.path);
    }
    return true;
}

static EdPrefabEntry *cache_find(EdPrefabs *s, uint64_t guid) {
    kly_vec_foreach(EdPrefabEntry, c, &s->cache) if (c->guid == guid) return c;
    return NULL;
}

/* Parses the prefab's source file now (NULL: missing or not a prefab). */
static KlyPrefab *read_source(KlyEditor *ed, uint64_t guid, uint64_t *hash) {
    KlyStrBuf abs = { 0 };
    KlyPrefab *p = NULL;
    if (source_path(ed, guid, &abs, NULL, 0)) {
        size_t n = 0;
        char *text = kly_fs_read(kly_sb_cstr(&abs), &n);
        if (text) {
            KlyStrBuf err = { 0 };
            p = kly_prefab_parse((KlyStr){ text, n }, &err);
            if (!p) ed_console_add(ed, KLY_LOG_ERROR, kly_sb_cstr(&err));
            if (hash) *hash = kly_hash_bytes(text, n, 0);
            kly_sb_free(&err);
            kly_free(text);
        }
    }
    kly_sb_free(&abs);
    return p;
}

static const KlyPrefab *prefab_get(KlyEditor *ed, uint64_t guid) {
    EdPrefabs *s = state(ed);
    EdPrefabEntry *c = cache_find(s, guid);
    if (c) return c->p;
    uint64_t h = 0;
    KlyPrefab *p = read_source(ed, guid, &h);
    if (!p) return NULL;
    kly_vec_push(&s->cache, ((EdPrefabEntry){ guid, p, h }));
    return p;
}

/* kly_prefab_spawn's nested prefabs */
static const KlyPrefab *spawn_source(void *user, uint64_t guid) { return prefab_get(user, guid); }

/* Whether prefab `outer` holds `inner`, through its nested prefabs (a
 * loop counts). */
static bool holds(KlyEditor *ed, uint64_t outer, uint64_t inner, uint32_t depth) {
    const KlyPrefab *p = depth < 16 ? prefab_get(ed, outer) : NULL;
    if (depth >= 16) return true;
    KlyPrefabNested r;
    for (uint32_t k = 0; kly_prefab_nested_at(p, k, &r); k++)
        if (r.prefab == inner || holds(ed, r.prefab, inner, depth + 1)) return true;
    return false;
}

/* ---- instances ---- */

/* Every linked entity of the prefab in loaded zones (0: any prefab). */
static void linked(KlyEditor *ed, uint64_t guid, bool roots_only, EntVec *out) {
    KlyId lid = link_id(ed);
    if (!lid) return;
    KlyQuery *q = kly_query_new(ed->ecs, &(KlyQueryDesc){ .terms = { { lid, KLY_ACCESS_READ, KLY_OPER_AND } } });
    for (KlyIter it = kly_query_iter(ed->ecs, q); kly_query_next(&it);)
        for (uint32_t i = 0; i < it.count; i++) {
            const KlyPrefabLink *l = kly_get_id(ed->ecs, it.entities[i], lid);
            if (!l || (guid && l->prefab != guid) || (roots_only && l->node != 0)) continue;
            kly_vec_push(out, it.entities[i]);
        }
    kly_query_free(ed->ecs, q);
    /* a fixed order (queries visit tables in creation order) */
    for (uint32_t i = 1; i < out->len; i++)
        for (uint32_t k = i; k > 0 && kly_entity_guid(ed->ecs, out->data[k]) < kly_entity_guid(ed->ecs, out->data[k - 1]); k--) {
            KlyEntity x = out->data[k];
            out->data[k] = out->data[k - 1];
            out->data[k - 1] = x;
        }
}

KlyEntity kly_editor_prefab_root(KlyEditor *ed, KlyEntity e) {
    const KlyPrefabLink *l = link_of(ed, e);
    if (!l) return 0;
    uint64_t guid = l->prefab;
    for (int d = 0; e && d < 64; d++) {
        l = link_of(ed, e);
        if (!l || l->prefab != guid) return 0;
        if (l->node == 0) return e;
        e = kly_target(ed->ecs, e, KLY_ID(ChildOf), 0);
    }
    return 0;
}

/* The instance's entities by prefab index (0 where it has none). */
static void members_by_node(KlyEditor *ed, KlyEntity root, uint64_t guid, uint32_t count, KlyEntity *by_node, EntVec *extra) {
    memset(by_node, 0, sizeof(KlyEntity) * count);
    uint32_t n = kly_prefab_members(ed->ecs, root, NULL, 0);
    KlyEntity *all = kly_calloc(n ? n : 1, sizeof(KlyEntity));
    kly_prefab_members(ed->ecs, root, all, n);
    for (uint32_t i = 0; i < n; i++) {
        const KlyPrefabLink *l = link_of(ed, all[i]);
        if (l && l->prefab == guid && l->node < count && !by_node[l->node]) by_node[l->node] = all[i];
        else if (extra && l && l->prefab == guid) kly_vec_push(extra, all[i]); /* a node the prefab lost */
    }
    kly_free(all);
}

typedef struct NodeMap {
    const KlyEntity *by_node;
    uint32_t count;
} NodeMap;

static uint64_t node_entity(void *user, uint64_t i) {
    const NodeMap *m = user;
    return i < m->count ? m->by_node[i] : 0;
}

static bool skipped_component(KlyEditor *ed, KlyId id, bool root) {
    if (kly_id_is_pair(id) || id == KLY_ID(KlyGuid) || id == link_id(ed) || id == kly_zone_raw_component(ed->ecs, false))
        return true;
    return root && id == KLY_ID(KlyName);
}

/* The root's position and rotation are the instance's own. */
static bool own_field(KlyId id, const char *field, bool root) {
    return root && id == KLY_ID(KlyTransform) && (strcmp(field, "pos") == 0 || strcmp(field, "rot") == 0);
}

static bool field_equal(const KlyTypeRegistry *reg, const KlyFieldDesc *f, const void *a, const void *b) {
    uint32_t n = f->count > 1 ? f->count : 1;
    const KlyTypeDesc *ft = kly_types_get(reg, f->type);
    size_t size = ft ? ft->size : kly_prim_size(f->type);
    for (uint32_t k = 0; k < n; k++)
        if (!kly_value_equal(reg, f->type, (const uint8_t *)a + f->offset + size * k, (const uint8_t *)b + f->offset + size * k))
            return false;
    return true;
}

static bool has_line(const char *list, const char *line) {
    size_t n = strlen(line);
    for (const char *p = list ? list : ""; *p;) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len == n && memcmp(p, line, n) == 0) return true;
        p += len + (e ? 1 : 0);
    }
    return false;
}

/* An instance's nested instances (other prefabs' roots under its own
 * entities), and the one for reference k (0: none). */
static void nested_of(KlyEditor *ed, KlyEntity root, uint64_t guid, EntVec *out) {
    uint32_t n = kly_prefab_nested_roots(ed->ecs, root, guid, NULL, 0);
    for (uint32_t i = 0; i < n; i++) kly_vec_push(out, 0);
    kly_prefab_nested_roots(ed->ecs, root, guid, out->data, n);
}

static KlyEntity nested_at(KlyEditor *ed, const EntVec *v, uint32_t k) {
    kly_vec_foreach(KlyEntity, e, v) {
        const KlyPrefabLink *l = link_of(ed, *e);
        if (l && l->nest == k + 1) return *e;
    }
    return 0;
}

static bool place_equal(const KlyTransform *a, const KlyTransform *b) {
    return a->pos.x == b->pos.x && a->pos.y == b->pos.y && a->pos.z == b->pos.z && a->rot.x == b->rot.x &&
           a->rot.y == b->rot.y && a->rot.z == b->rot.z && a->rot.w == b->rot.w && a->scale.x == b->scale.x &&
           a->scale.y == b->scale.y && a->scale.z == b->scale.z;
}

/* The root's override lines for p's nested references. */
static void diff_nested(KlyEditor *ed, const KlyPrefab *p, KlyEntity root, uint64_t guid, const KlyEntity *by_node,
                        KlyStrBuf *out) {
    EntVec nr = { 0 };
    nested_of(ed, root, guid, &nr);
    KlyPrefabNested r;
    for (uint32_t k = 0; kly_prefab_nested_at(p, k, &r); k++) {
        KlyEntity e = nested_at(ed, &nr, k);
        const KlyTransform *t = e ? kly_get_id(ed->ecs, e, KLY_ID(KlyTransform)) : NULL;
        if (!e) kly_sb_appendf(out, "-~%u\n", k);
        else if (!t || !place_equal(t, &r.local) || kly_target(ed->ecs, e, KLY_ID(ChildOf), 0) != by_node[r.parent])
            kly_sb_appendf(out, "~%u\n", k);
    }
    kly_vec_free(&nr);
}

typedef KlyVec(KlyId) IdVec;
static void push_id(KlyId id, void *u) { kly_vec_push((IdVec *)u, id); }

/* Overrides of one instance entity against prefab entity `node`. */
static void diff_entity(KlyEditor *ed, const KlyPrefab *p, uint32_t node, KlyEntity e, const NodeMap *map, KlyStrBuf *out) {
    KlyTypeRegistry *reg = kly_ecs_types(ed->ecs);
    bool root = node == 0;
    IdVec ids = { 0 };
    kly_entity_each_id(ed->ecs, e, push_id, &ids);
    kly_vec_foreach(KlyId, idp, &ids) {
        KlyId id = *idp;
        if (skipped_component(ed, id, root)) continue;
        const KlyTypeDesc *t = kly_component_type(ed->ecs, id);
        if (!t) continue;
        if (!kly_prefab_component_node(p, node, t->name)) {
            kly_sb_appendf(out, "+%s\n", t->name);
            continue;
        }
        if (!t->size) continue;
        void *pv = kly_alloc_aligned(t->size, t->align);
        kly_value_init(reg, t->id, pv, 1);
        kly_prefab_read_component(p, ed->ecs, node, id, pv, node_entity, (void *)map);
        const void *cur = kly_get_id(ed->ecs, e, id);
        for (uint32_t i = 0; cur && i < t->field_count; i++) {
            const KlyFieldDesc *f = &t->fields[i];
            if (f->transient || own_field(id, f->name, root)) continue;
            if (!field_equal(reg, f, cur, pv)) kly_sb_appendf(out, "%s.%s\n", t->name, f->name);
        }
        kly_value_fini(reg, t->id, pv, 1);
        kly_free_aligned(pv);
    }
    kly_vec_free(&ids);
    kly_kdl_foreach_child(kly_prefab_node(p, node), c) {
        if (strcmp(c->name, "pair") == 0) continue;
        KlyId id = kly_component_lookup(ed->ecs, c->name);
        if (!id || skipped_component(ed, id, root) || kly_has_id(ed->ecs, e, id)) continue;
        kly_sb_appendf(out, "-%s\n", c->name);
    }
    if (root)
        for (uint32_t i = 1; i < map->count; i++)
            if (!map->by_node[i]) kly_sb_appendf(out, "-#%u\n", i);
}

static void set_overrides(KlyEditor *ed, KlyEntity e, const char *list) {
    KlyPrefabLink *l = kly_get_mut_id(ed->ecs, e, link_id(ed));
    if (!l || strcmp(l->overrides ? l->overrides : "", list) == 0) return;
    kly_free(l->overrides);
    l->overrides = list[0] ? kly_strdup(list) : NULL;
}

static void set_held(KlyEditor *ed, KlyEntity e, const char *list) {
    KlyPrefabLink *l = kly_get_mut_id(ed->ecs, e, link_id(ed));
    if (!l || strcmp(l->held ? l->held : "", list ? list : "") == 0) return;
    kly_free(l->held);
    l->held = list && list[0] ? kly_strdup(list) : NULL;
}

/* list without the lines of `minus` */
static void lines_minus(const char *list, const char *minus, KlyStrBuf *out) {
    for (const char *q = list ? list : ""; *q;) {
        const char *nl = strchr(q, '\n');
        size_t len = nl ? (size_t)(nl - q) : strlen(q);
        char line[256];
        snprintf(line, sizeof line, "%.*s", (int)len, q);
        if (len && !has_line(minus, line)) kly_sb_appendf(out, "%s\n", line);
        q += len + (nl ? 1 : 0);
    }
}

/* After its holder was written from this instance: what its nested
 * instances override is the holder's now. */
static void hold_all(KlyEditor *ed, KlyEntity root, uint64_t self, KlyUndoStack *u) {
    uint32_t nn = kly_prefab_nested_roots(ed->ecs, root, self, NULL, 0);
    KlyEntity *nested = kly_calloc(nn ? nn : 1, sizeof(KlyEntity));
    kly_prefab_nested_roots(ed->ecs, root, self, nested, nn);
    for (uint32_t k = 0; k < nn; k++) {
        const KlyPrefabLink *nl = link_of(ed, nested[k]);
        if (!nl) continue;
        uint64_t q = nl->prefab;
        uint32_t n = kly_prefab_owned(ed->ecs, nested[k], q, NULL, 0);
        KlyEntity *m = kly_calloc(n ? n : 1, sizeof(KlyEntity));
        kly_prefab_owned(ed->ecs, nested[k], q, m, n);
        for (uint32_t i = 0; i < n; i++) {
            const KlyPrefabLink *l = link_of(ed, m[i]);
            if (!l || l->prefab != q) continue;
            KlyStrBuf keep = { 0 };
            for (const char *c = l->overrides ? l->overrides : ""; *c;) { /* not its own nested prefabs' lines */
                const char *e = strchr(c, '\n');
                size_t len = e ? (size_t)(e - c) : strlen(c);
                if (len && c[0] != '~' && !(c[0] == '-' && len > 1 && c[1] == '~')) kly_sb_appendf(&keep, "%.*s\n", (int)len, c);
                c += len + (e ? 1 : 0);
            }
            if (u) { /* an undo step's part (Create Prefab) */
                const char *was = l->held ? l->held : "";
                if (strcmp(was, kly_sb_cstr(&keep)) != 0) {
                    char *v = keep.len ? (char *)kly_sb_cstr(&keep) : NULL;
                    kly_undo_set_field(u, m[i], link_id(ed), "held", &v);
                }
            } else {
                set_held(ed, m[i], kly_sb_cstr(&keep));
            }
            kly_sb_free(&keep);
        }
        kly_free(m);
    }
    kly_free(nested);
}

/* Works out every member's overrides against p and stores them. */
static void refresh_instance(KlyEditor *ed, KlyEntity root, uint64_t guid, const KlyPrefab *p) {
    uint32_t n = kly_prefab_count(p);
    KlyEntity *by_node = kly_calloc(n, sizeof(KlyEntity));
    members_by_node(ed, root, guid, n, by_node, NULL);
    NodeMap map = { by_node, n };
    KlyStrBuf list = { 0 };
    for (uint32_t i = 0; i < n; i++) {
        if (!by_node[i]) continue;
        kly_sb_clear(&list);
        diff_entity(ed, p, i, by_node[i], &map, &list);
        if (i == 0) diff_nested(ed, p, root, guid, by_node, &list);
        set_overrides(ed, by_node[i], kly_sb_cstr(&list));
    }
    kly_sb_free(&list);
    kly_free(by_node);
}

static void refresh_all(KlyEditor *ed) {
    EntVec roots = { 0 };
    linked(ed, 0, true, &roots);
    kly_vec_foreach(KlyEntity, r, &roots) {
        const KlyPrefabLink *l = link_of(ed, *r);
        const KlyPrefab *p = l ? prefab_get(ed, l->prefab) : NULL;
        if (p) refresh_instance(ed, *r, l->prefab, p);
    }
    kly_vec_free(&roots);
}

/* Takes the prefab's value for everything entity e doesn't override. */
static bool sync_entity(KlyEditor *ed, const KlyPrefab *p, uint32_t node, KlyEntity e, const NodeMap *map) {
    KlyTypeRegistry *reg = kly_ecs_types(ed->ecs);
    bool root = node == 0, changed = false;
    const KlyPrefabLink *l = link_of(ed, e);
    char *ov = l && l->overrides ? kly_strdup(l->overrides) : NULL;
    char line[200];
    kly_kdl_foreach_child(kly_prefab_node(p, node), c) {
        if (strcmp(c->name, "pair") == 0) continue;
        KlyId id = kly_component_lookup(ed->ecs, c->name);
        const KlyTypeDesc *t = id ? kly_component_type(ed->ecs, id) : NULL;
        if (!t || skipped_component(ed, id, root)) continue;
        snprintf(line, sizeof line, "-%s", t->name);
        if (has_line(ov, line)) continue;
        if (!t->size) {
            if (!kly_has_id(ed->ecs, e, id)) kly_add_id(ed->ecs, e, id), changed = true;
            continue;
        }
        void *pv = kly_alloc_aligned(t->size, t->align);
        kly_value_init(reg, t->id, pv, 1);
        kly_prefab_read_component(p, ed->ecs, node, id, pv, node_entity, (void *)map);
        if (!kly_has_id(ed->ecs, e, id)) {
            kly_set_id(ed->ecs, e, id, pv);
            changed = true;
        } else {
            uint8_t *cur = kly_get_mut_id(ed->ecs, e, id);
            for (uint32_t i = 0; i < t->field_count; i++) {
                const KlyFieldDesc *f = &t->fields[i];
                if (f->transient || own_field(id, f->name, root)) continue;
                snprintf(line, sizeof line, "%s.%s", t->name, f->name);
                if (has_line(ov, line) || field_equal(reg, f, cur, pv)) continue;
                const KlyTypeDesc *ft = kly_types_get(reg, f->type);
                uint32_t cnt = f->count > 1 ? f->count : 1;
                kly_value_fini(reg, f->type, cur + f->offset, cnt);
                kly_value_init(reg, f->type, cur + f->offset, cnt);
                kly_value_copy(reg, f->type, cur + f->offset, (uint8_t *)pv + f->offset, cnt);
                (void)ft;
                changed = true;
            }
        }
        kly_value_fini(reg, t->id, pv, 1);
        kly_free_aligned(pv);
    }
    /* components the prefab no longer has (unless the instance added them) */
    IdVec ids = { 0 };
    kly_entity_each_id(ed->ecs, e, push_id, &ids);
    kly_vec_foreach(KlyId, idp, &ids) {
        if (skipped_component(ed, *idp, root) || *idp == KLY_ID(KlyTransform) || *idp == KLY_ID(KlyName)) continue;
        const KlyTypeDesc *t = kly_component_type(ed->ecs, *idp);
        if (!t || kly_prefab_component_node(p, node, t->name)) continue;
        snprintf(line, sizeof line, "+%s", t->name);
        if (has_line(ov, line)) continue;
        kly_remove_id(ed->ecs, e, *idp);
        changed = true;
    }
    kly_vec_free(&ids);
    kly_free(ov);
    return changed;
}

static bool sync_entity(KlyEditor *ed, const KlyPrefab *p, uint32_t node, KlyEntity e, const NodeMap *map);

/* A nested instance (q's, root nroot) inside an instance of p, its
 * reference k: p's overrides put on it, but where the instance has its
 * own; fields p no longer overrides go back to q's. */
static bool sync_held(KlyEditor *ed, const KlyPrefab *p, uint32_t k, KlyEntity nroot, uint64_t qguid, const KlyPrefab *q) {
    uint32_t qn = kly_prefab_count(q);
    KlyEntity *qb = kly_calloc(qn ? qn : 1, sizeof(KlyEntity));
    members_by_node(ed, nroot, qguid, qn, qb, NULL);
    NodeMap map = { qb, qn };
    bool changed = false;
    for (uint32_t i = 0; i < qn; i++) {
        if (!qb[i]) continue;
        const KlyPrefabLink *l = link_of(ed, qb[i]);
        if (!l) continue;
        const char *plist = kly_prefab_nested_overrides(p, k, i);
        KlyStrBuf own = { 0 };
        lines_minus(l->overrides, l->held, &own);
        if (strcmp(l->held ? l->held : "", plist) != 0) {
            /* what p stopped overriding comes from q again */
            KlyStrBuf keep = { 0 };
            kly_sb_appendf(&keep, "%s%s", kly_sb_cstr(&own), plist);
            set_overrides(ed, qb[i], kly_sb_cstr(&keep));
            changed |= sync_entity(ed, q, i, qb[i], &map);
            kly_sb_free(&keep);
        }
        changed |= kly_prefab_apply_nested(p, k, q, ed->ecs, i, qb[i], qb, kly_sb_cstr(&own));
        set_held(ed, qb[i], plist);
        kly_sb_free(&own);
    }
    kly_free(qb);
    return changed;
}

/* Brings an instance up to date with p: its missing entities made (unless
 * the root removed them), ones the prefab lost deleted, and every member
 * synced. Returns whether anything changed. */
static bool sync_instance(KlyEditor *ed, KlyEntity root, uint64_t guid, const KlyPrefab *p) {
    uint32_t n = kly_prefab_count(p);
    KlyEntity *by_node = kly_calloc(n, sizeof(KlyEntity));
    EntVec lost = { 0 };
    members_by_node(ed, root, guid, n, by_node, &lost);
    bool changed = false;
    kly_vec_foreach(KlyEntity, e, &lost) if (kly_entity_alive(ed->ecs, *e)) kly_entity_delete(ed->ecs, *e), changed = true;
    const KlyPrefabLink *rl = link_of(ed, root);
    char *root_ov = rl && rl->overrides ? kly_strdup(rl->overrides) : NULL;
    KlyEntity zone = kly_target(ed->ecs, root, KLY_ID(InZone), 0);
    KlyId lid = link_id(ed);
    for (bool made = true; made;) { /* parents before children, in any file order */
        made = false;
        for (uint32_t i = 1; i < n; i++) {
            char line[32];
            snprintf(line, sizeof line, "-#%u", i);
            int32_t parent = kly_prefab_parent(p, i);
            if (by_node[i] || has_line(root_ov, line) || parent < 0 || !by_node[parent]) continue;
            KlyEntity e = kly_entity_new(ed->ecs);
            kly_entity_set_guid(ed->ecs, e, kly_guid_random()); // determinism: editor authoring GUID
            kly_add_id(ed->ecs, e, kly_pair(KLY_ID(ChildOf), by_node[parent]));
            if (zone) kly_add_id(ed->ecs, e, kly_pair(KLY_ID(InZone), zone));
            kly_set_id(ed->ecs, e, lid, &(KlyPrefabLink){ .prefab = guid, .node = i });
            by_node[i] = e;
            made = changed = true;
        }
    }
    NodeMap map = { by_node, n };
    for (uint32_t i = 0; i < n; i++)
        if (by_node[i]) changed |= sync_entity(ed, p, i, by_node[i], &map);
    /* nested instances: the ones it lost deleted, missing ones made, the
     * rest put in place (unless the instance moved them) */
    EntVec nr = { 0 };
    nested_of(ed, root, guid, &nr);
    uint32_t refs = kly_prefab_nested_count(p);
    kly_vec_foreach(KlyEntity, e, &nr) {
        const KlyPrefabLink *l = link_of(ed, *e);
        if (l && l->nest > refs && kly_entity_alive(ed->ecs, *e)) kly_entity_delete(ed->ecs, *e), changed = true;
    }
    KlyPrefabNested r;
    for (uint32_t k = 0; kly_prefab_nested_at(p, k, &r); k++) {
        char gone[32], moved[32];
        snprintf(gone, sizeof gone, "-~%u", k);
        snprintf(moved, sizeof moved, "~%u", k);
        KlyEntity e = nested_at(ed, &nr, k);
        if (e && kly_entity_alive(ed->ecs, e)) {
            const KlyTransform *t = kly_get_id(ed->ecs, e, KLY_ID(KlyTransform));
            if (!has_line(root_ov, moved) && (!t || !place_equal(t, &r.local))) {
                kly_set_id(ed->ecs, e, KLY_ID(KlyTransform), &r.local);
                changed = true;
            }
            const KlyPrefab *q = prefab_get(ed, r.prefab);
            if (q) changed |= sync_held(ed, p, k, e, r.prefab, q);
            continue;
        }
        const KlyPrefab *q = has_line(root_ov, gone) || !by_node[r.parent] ? NULL : prefab_get(ed, r.prefab);
        if (!q || r.prefab == guid || holds(ed, r.prefab, guid, 0)) continue;
        kly_prefab_spawn(ed->ecs, q, &(KlyPrefabSpawnDesc){ .zone = zone, .pos = r.local.pos, .parent = by_node[r.parent],
                                                          .authoring = true, .link = r.prefab, .source = spawn_source,
                                                          .source_user = ed, .root_local = &r.local, .nest = k + 1,
                                                          .holder = p });
        changed = true;
    }
    kly_vec_free(&nr);
    kly_free(root_ov);
    kly_vec_free(&lost);
    kly_free(by_node);
    return changed;
}

/* An override list with its "-#n" (remap) and "~n" / "-~n" (nest_remap)
 * lines renumbered; ones whose entity or reference is gone dropped. */
static void renumber_overrides(const char *ov, const int32_t *remap, uint32_t remap_n, const int32_t *nest_remap,
                               uint32_t nest_n, KlyStrBuf *keep) {
    for (const char *q = ov ? ov : ""; *q;) {
        const char *nl = strchr(q, '\n');
        size_t len = nl ? (size_t)(nl - q) : strlen(q);
        unsigned old;
        if (remap && len > 2 && q[0] == '-' && q[1] == '#' && sscanf(q + 2, "%u", &old) == 1) {
            if (old < remap_n && remap[old] > 0) kly_sb_appendf(keep, "-#%d\n", remap[old]);
        } else if (nest_remap && len > 2 && q[0] == '-' && q[1] == '~' && sscanf(q + 2, "%u", &old) == 1) {
            if (old < nest_n && nest_remap[old] >= 0) kly_sb_appendf(keep, "-~%d\n", nest_remap[old]);
        } else if (nest_remap && len > 1 && q[0] == '~' && sscanf(q + 1, "%u", &old) == 1) {
            if (old < nest_n && nest_remap[old] >= 0) kly_sb_appendf(keep, "~%d\n", nest_remap[old]);
        } else {
            kly_sb_appendf(keep, "%.*s\n", (int)len, q);
        }
        q += len + (nl ? 1 : 0);
    }
}

/* A prefab's new content: instances keep their overrides (worked out
 * against the old content first), take the rest from the new one. remap
 * (old index -> new, -1 gone; NULL: the same) renumbers their links when
 * the prefab's entities moved, nest_remap the same for its nested
 * references; `except` (an instance root) is left alone. */
static void prefab_changed(KlyEditor *ed, uint64_t guid, KlyPrefab *fresh, uint64_t hash, const int32_t *remap,
                           uint32_t remap_n, const int32_t *nest_remap, uint32_t nest_n, KlyEntity except) {
    EdPrefabs *s = state(ed);
    EdPrefabEntry *c = cache_find(s, guid);
    EntVec roots = { 0 };
    linked(ed, guid, true, &roots);
    if (c && c->p)
        kly_vec_foreach(KlyEntity, r, &roots) if (*r != except) refresh_instance(ed, *r, guid, c->p);
    if (remap || nest_remap) {
        EntVec all = { 0 };
        linked(ed, guid, false, &all);
        uint32_t ex_n = except ? kly_prefab_members(ed->ecs, except, NULL, 0) : 0;
        KlyEntity *ex = kly_calloc(ex_n ? ex_n : 1, sizeof(KlyEntity));
        if (except) kly_prefab_members(ed->ecs, except, ex, ex_n);
        kly_vec_foreach(KlyEntity, e, &all) {
            bool skip = false;
            for (uint32_t i = 0; i < ex_n; i++) skip |= ex[i] == *e;
            if (skip) continue;
            KlyPrefabLink *l = kly_get_mut_id(ed->ecs, *e, link_id(ed));
            if (!l) continue;
            if (remap) l->node = l->node < remap_n && remap[l->node] >= 0 ? (uint32_t)remap[l->node] : UINT32_MAX;
            if (l->node != 0) continue;
            if (l->overrides) { /* the root's removed children and nested instances: renumbered too */
                KlyStrBuf keep = { 0 };
                renumber_overrides(l->overrides, remap, remap_n, nest_remap, nest_n, &keep);
                set_overrides(ed, *e, kly_sb_cstr(&keep));
                kly_sb_free(&keep);
            }
            if (nest_remap) { /* its nested instances' references */
                EntVec nr = { 0 };
                nested_of(ed, *e, guid, &nr);
                kly_vec_foreach(KlyEntity, ne, &nr) {
                    KlyPrefabLink *nl = kly_get_mut_id(ed->ecs, *ne, link_id(ed));
                    if (nl && nl->nest)
                        nl->nest = nl->nest - 1 < nest_n && nest_remap[nl->nest - 1] >= 0 ? (uint32_t)nest_remap[nl->nest - 1] + 1
                                                                                         : UINT32_MAX;
                }
                kly_vec_free(&nr);
            }
        }
        kly_free(ex);
        kly_vec_free(&all);
    }
    if (c) {
        kly_prefab_free(c->p);
        c->p = fresh;
        c->hash = hash;
    } else {
        kly_vec_push(&s->cache, ((EdPrefabEntry){ guid, fresh, hash }));
    }
    kly_vec_foreach(KlyEntity, r, &roots) {
        if (*r == except || !kly_entity_alive(ed->ecs, *r)) continue;
        if (sync_instance(ed, *r, guid, fresh)) ed_zones_mark_dirty(ed, ed_entity_zone(ed, *r));
    }
    kly_vec_free(&roots);
    s->undo_rev = ed->undo ? kly_undo_revision(ed->undo) : 0;
}

/* ---- per frame, zones, assets ---- */

void ed_prefab_update(KlyEditor *ed) {
    if (!ed->project || !ed->undo) return;
    EdPrefabs *s = state(ed);
    uint64_t rev = kly_undo_revision(ed->undo);
    if (rev == s->undo_rev) return;
    s->undo_rev = rev;
    refresh_all(ed);
    if (s->open_root && !kly_entity_by_guid(ed->ecs, s->open_root)) s->open_root = s->open_guid = 0; /* deleted */
}

void ed_prefab_zone_loaded(KlyEditor *ed, KlyZoneKey zone) {
    if (!ed->project || !link_id(ed)) return;
    EntVec roots = { 0 };
    linked(ed, 0, true, &roots);
    bool changed = false;
    kly_vec_foreach(KlyEntity, r, &roots) {
        if (ed_entity_zone(ed, *r) != zone) continue;
        const KlyPrefabLink *l = link_of(ed, *r);
        const KlyPrefab *p = l ? prefab_get(ed, l->prefab) : NULL;
        if (p) changed |= sync_instance(ed, *r, l->prefab, p);
    }
    kly_vec_free(&roots);
    if (changed) ed_zones_mark_dirty(ed, zone);
}

void ed_prefab_asset_cooked(KlyEditor *ed, uint64_t guid) {
    if (!ed->project) return;
    EdPrefabs *s = state(ed);
    EdPrefabEntry *c = cache_find(s, guid);
    if (!c) return; /* never used: read when it is */
    uint64_t h = 0;
    KlyPrefab *p = read_source(ed, guid, &h);
    if (!p || h == c->hash) {
        kly_prefab_free(p);
        return;
    }
    prefab_changed(ed, guid, p, h, NULL, 0, NULL, 0, 0);
}

/* ---- the calls ---- */

static bool write_text(KlyEditor *ed, const char *abs, const KlyStrBuf *text) {
    KlyStr dir = kly_path_dirname(kly_str(abs));
    char d[700];
    snprintf(d, sizeof d, "%.*s", KLY_STR_ARG(dir));
    kly_fs_mkdirs(d);
    return ed_files_write(ed, abs, text->data ? text->data : "", text->len, NULL);
}

bool kly_editor_create_prefab(KlyEditor *ed, KlyEntity root, const char *path, uint64_t *out_guid) {
    EdPrefabs *s = state(ed);
    s->error[0] = 0;
    KlyAssetDb *db = kly_editor_assets(ed);
    if (!ed->project || !db || !root || !kly_entity_alive(ed->ecs, root) || !path || !path[0]) {
        snprintf(s->error, sizeof s->error, "Select an entity in the active zone first");
        return false;
    }
    char rel[256];
    const char *p = strncmp(path, "assets/", 7) == 0 ? path + 7 : path;
    bool ext = kly_str_eq_c(kly_path_extension(kly_str(p)), KLY_PREFAB_EXTENSION);
    snprintf(rel, sizeof rel, "%s%s", p, ext ? "" : "." KLY_PREFAB_EXTENSION);
    if (strstr(rel, "..") || rel[0] == '/') {
        snprintf(s->error, sizeof s->error, "The prefab goes under assets/");
        return false;
    }
    KlyStrBuf abs = { 0 }, text = { 0 };
    kly_sb_appendf(&abs, "%s/assets/%s", ed->root, rel);
    if (kly_fs_exists(kly_sb_cstr(&abs))) {
        snprintf(s->error, sizeof s->error, "assets/%s exists already", rel);
        kly_sb_free(&abs);
        return false;
    }
    /* other prefabs' instances under it stay theirs: references in the file */
    bool ok = kly_prefab_write_as(ed->ecs, root, 0, &text) && write_text(ed, kly_sb_cstr(&abs), &text);
    uint64_t guid = 0;
    if (ok) {
        kly_assets_scan(db);
        guid = kly_assets_find(db, rel);
        ok = guid != 0;
    }
    KlyPrefab *parsed = ok ? kly_prefab_parse((KlyStr){ text.data, text.len }, NULL) : NULL;
    if (ok && parsed) {
        /* the entities become its first instance (one undo step) */
        EdPrefabEntry *c = cache_find(s, guid);
        if (c) {
            kly_prefab_free(c->p);
            c->p = parsed;
            c->hash = kly_hash_bytes(text.data, text.len, 0);
        } else {
            kly_vec_push(&s->cache, ((EdPrefabEntry){ guid, parsed, kly_hash_bytes(text.data, text.len, 0) }));
        }
        uint32_t n = kly_prefab_owned(ed->ecs, root, 0, NULL, 0);
        KlyEntity *m = kly_calloc(n ? n : 1, sizeof(KlyEntity));
        kly_prefab_owned(ed->ecs, root, 0, m, n);
        uint32_t nn = kly_prefab_nested_roots(ed->ecs, root, 0, NULL, 0);
        KlyEntity *nested = kly_calloc(nn ? nn : 1, sizeof(KlyEntity));
        kly_prefab_nested_roots(ed->ecs, root, 0, nested, nn);
        KlyId lid = link_id(ed);
        kly_undo_begin(ed->undo, "Create Prefab");
        for (uint32_t i = 0; i < n; i++) {
            if (kly_has_id(ed->ecs, m[i], lid)) kly_undo_remove_component(ed->undo, m[i], lid);
            kly_undo_add_component(ed->undo, m[i], lid, &(KlyPrefabLink){ .prefab = guid, .node = i });
        }
        for (uint32_t k = 0; k < nn; k++) { /* each nested instance: which reference it is */
            uint32_t nest = k + 1;
            kly_undo_set_field(ed->undo, nested[k], lid, "nest", &nest);
        }
        hold_all(ed, root, guid, ed->undo); /* what they override is the new prefab's (undone with it) */
        kly_undo_end(ed->undo);
        kly_free(m);
        kly_free(nested);
        ed_zones_mark_dirty(ed, ed_entity_zone(ed, root));
        s->undo_rev = kly_undo_revision(ed->undo);
        ed_toast(ed, "Saved assets/%s", rel);
    } else {
        kly_prefab_free(parsed);
        if (!s->error[0]) snprintf(s->error, sizeof s->error, "Could not write assets/%s", rel);
        ok = false;
    }
    if (out_guid) *out_guid = ok ? guid : 0;
    kly_sb_free(&abs);
    kly_sb_free(&text);
    return ok;
}

KlyEntity kly_editor_place_prefab(KlyEditor *ed, uint64_t prefab, KlyVec3 local_pos) {
    if (!ed->project || !ed->undo) return 0;
    const KlyPrefab *p = prefab_get(ed, prefab);
    if (!p) {
        ed_toast(ed, "That prefab doesn't load (see the Console)");
        return 0;
    }
    KlyZoneKey z = ed_zones_materialize_active(ed);
    if (!z) return 0;
    KlyEntity zent = kly_world_zone_entity(ed->zones.world, z);
    KlyEntity root = kly_prefab_spawn(ed->ecs, p, &(KlyPrefabSpawnDesc){ .zone = zent, .pos = local_pos, .authoring = true,
                                                                       .link = prefab, .source = spawn_source,
                                                                       .source_user = ed });
    if (!root) return 0;
    bool blocked = false;
    ed_place_entity(ed, root, local_pos, &blocked);
    ed->vp.blocked_faces = 0;
    kly_undo_record_created(ed->undo, root); /* with its children */
    EdPrefabs *s = state(ed);
    s->undo_rev = kly_undo_revision(ed->undo);
    ed_zones_mark_dirty(ed, z);
    ed->selected = root;
    if (blocked) ed_toast(ed, "Placed %s at the edge of the placement limit", kly_prefab_name(p));
    return root;
}

/* The members of an instance in its written order, relinked to the new
 * prefab's indices (overrides cleared: it is the prefab now); remap gets
 * old index -> new for the other instances. */
static void relink_saved(KlyEditor *ed, KlyEntity root, uint64_t guid, int32_t *remap, uint32_t remap_n, int32_t *nest_remap,
                         uint32_t nest_n) {
    for (uint32_t i = 0; i < remap_n; i++) remap[i] = -1;
    for (uint32_t i = 0; i < nest_n; i++) nest_remap[i] = -1;
    /* its nested instances, in the written order */
    uint32_t nn = kly_prefab_nested_roots(ed->ecs, root, guid, NULL, 0);
    KlyEntity *nested = kly_calloc(nn ? nn : 1, sizeof(KlyEntity));
    kly_prefab_nested_roots(ed->ecs, root, guid, nested, nn);
    for (uint32_t k = 0; k < nn; k++) {
        KlyPrefabLink *l = kly_get_mut_id(ed->ecs, nested[k], link_id(ed));
        if (!l) continue;
        if (l->nest && l->nest - 1 < nest_n) nest_remap[l->nest - 1] = (int32_t)k;
        l->nest = k + 1;
    }
    kly_free(nested);
    uint32_t n = kly_prefab_owned(ed->ecs, root, guid, NULL, 0);
    KlyEntity *m = kly_calloc(n ? n : 1, sizeof(KlyEntity));
    kly_prefab_owned(ed->ecs, root, guid, m, n);
    KlyId lid = link_id(ed);
    for (uint32_t i = 0; i < n; i++) {
        KlyPrefabLink *l = kly_get_mut_id(ed->ecs, m[i], lid);
        if (l && l->prefab == guid && l->node < remap_n) remap[l->node] = (int32_t)i;
        if (!l) {
            kly_set_id(ed->ecs, m[i], lid, &(KlyPrefabLink){ .prefab = guid, .node = i });
            continue;
        }
        l->prefab = guid;
        l->node = i;
        kly_free(l->overrides);
        l->overrides = NULL;
        kly_free(l->held); /* the prefab's own now, not a holder's */
        l->held = NULL;
    }
    kly_free(m);
}

/* The roots of the instances e is part of, outermost first: its own
 * prefab's, then (a nested instance) its holder's, and so on. */
static uint32_t level_roots(KlyEditor *ed, KlyEntity e, KlyEntity *out, uint32_t cap) {
    KlyEntity chain[16];
    uint32_t n = 0;
    for (KlyEntity r = kly_editor_prefab_root(ed, e); r && n < 16;) {
        chain[n++] = r;
        const KlyPrefabLink *l = link_of(ed, r);
        KlyEntity up = l && l->nest ? kly_target(ed->ecs, r, KLY_ID(ChildOf), 0) : 0;
        r = up ? kly_editor_prefab_root(ed, up) : 0;
    }
    for (uint32_t i = 0; i < n && i < cap; i++) out[i] = chain[n - 1 - i];
    return n;
}

uint32_t kly_editor_prefab_levels(KlyEditor *ed, KlyEntity e) { return level_roots(ed, e, NULL, 0); }

KlyEntity kly_editor_prefab_level_root(KlyEditor *ed, KlyEntity e, uint32_t level) {
    KlyEntity r[16];
    uint32_t n = level_roots(ed, e, r, 16);
    return level < n && level < 16 ? r[level] : 0;
}

static bool apply_root(KlyEditor *ed, KlyEntity root);

bool kly_editor_prefab_apply(KlyEditor *ed, KlyEntity instance) { return kly_editor_prefab_apply_level(ed, instance, 0); }

typedef struct HeldLines {
    uint32_t node;
    char *lines;
} HeldLines;

/* After Apply to a nested prefab: its holder (the instance one level out,
 * `holder`) no longer overrides what was applied, so every instance of the
 * holder shows the nested prefab's value now. */
static void drop_held(KlyEditor *ed, KlyEntity holder, uint32_t k, const HeldLines *held, uint32_t n) {
    const KlyPrefabLink *hl = link_of(ed, holder);
    KlyStrBuf abs = { 0 };
    if (!hl || !source_path(ed, hl->prefab, &abs, NULL, 0)) {
        kly_sb_free(&abs);
        return;
    }
    uint64_t guid = hl->prefab;
    size_t len = 0;
    char *src = kly_fs_read(kly_sb_cstr(&abs), &len);
    KlyStrBuf text = { 0 };
    if (src) kly_sb_append(&text, (KlyStr){ src, len });
    kly_free(src);
    bool changed = false;
    for (uint32_t i = 0; i < n && text.len; i++) {
        KlyPrefab *p = kly_prefab_parse((KlyStr){ text.data, text.len }, NULL);
        KlyStrBuf out = { 0 };
        if (p && kly_prefab_drop_nested_overrides(p, k, held[i].node, held[i].lines, &out)) {
            kly_sb_clear(&text);
            kly_sb_append(&text, (KlyStr){ out.data, out.len });
            changed = true;
        }
        kly_sb_free(&out);
        kly_prefab_free(p);
    }
    KlyPrefab *fresh = changed && write_text(ed, kly_sb_cstr(&abs), &text) ? kly_prefab_parse((KlyStr){ text.data, text.len }, NULL) : NULL;
    if (fresh) prefab_changed(ed, guid, fresh, kly_hash_bytes(text.data, text.len, 0), NULL, 0, NULL, 0, 0);
    kly_sb_free(&text);
    kly_sb_free(&abs);
}

bool kly_editor_prefab_apply_level(KlyEditor *ed, KlyEntity instance, uint32_t level) {
    KlyEntity root = kly_editor_prefab_level_root(ed, instance, level);
    KlyEntity holder = level ? kly_editor_prefab_level_root(ed, instance, level - 1) : 0;
    const KlyPrefabLink *rl = link_of(ed, root);
    if (!root || !rl) return false;
    /* what the holder overrides on the entities being applied */
    KlyVec(HeldLines) held = { 0 };
    uint32_t k = rl->nest ? rl->nest - 1 : 0;
    if (holder && rl->nest) {
        uint32_t n = kly_prefab_owned(ed->ecs, root, rl->prefab, NULL, 0);
        KlyEntity *m = kly_calloc(n ? n : 1, sizeof(KlyEntity));
        kly_prefab_owned(ed->ecs, root, rl->prefab, m, n);
        for (uint32_t i = 0; i < n; i++) {
            const KlyPrefabLink *l = link_of(ed, m[i]);
            if (l && l->prefab == rl->prefab && l->held && l->held[0])
                kly_vec_push(&held, ((HeldLines){ l->node, kly_strdup(l->held) }));
        }
        kly_free(m);
    }
    bool ok = apply_root(ed, root);
    if (ok && held.len) drop_held(ed, holder, k, held.data, held.len);
    kly_vec_foreach(HeldLines, h, &held) kly_free(h->lines);
    kly_vec_free(&held);
    return ok;
}

static bool apply_root(KlyEditor *ed, KlyEntity root) {
    const KlyPrefabLink *l = link_of(ed, root);
    if (!root || !l) return false;
    uint64_t guid = l->prefab;
    KlyStrBuf abs = { 0 }, text = { 0 };
    char rel[256];
    /* a prefab can't hold itself: refused if one of its nested instances does */
    uint32_t nn = kly_prefab_nested_roots(ed->ecs, root, guid, NULL, 0);
    KlyEntity *nested = kly_calloc(nn ? nn : 1, sizeof(KlyEntity));
    kly_prefab_nested_roots(ed->ecs, root, guid, nested, nn);
    bool loop = false;
    for (uint32_t k = 0; k < nn; k++) {
        const KlyPrefabLink *nl = link_of(ed, nested[k]);
        loop |= nl && holds(ed, nl->prefab, guid, 0);
    }
    kly_free(nested);
    if (loop) {
        ed_toast(ed, "Not saved: a prefab inside it holds this prefab");
        return false;
    }
    bool ok = source_path(ed, guid, &abs, rel, sizeof rel) && kly_prefab_write_as(ed->ecs, root, guid, &text) &&
              write_text(ed, kly_sb_cstr(&abs), &text);
    KlyPrefab *fresh = ok ? kly_prefab_parse((KlyStr){ text.data, text.len }, NULL) : NULL;
    if (fresh) {
        const KlyPrefab *old = prefab_get(ed, guid);
        uint32_t old_n = old ? kly_prefab_count(old) : 0, old_nest = old ? kly_prefab_nested_count(old) : 0;
        int32_t *remap = kly_calloc(old_n ? old_n : 1, sizeof(int32_t));
        int32_t *nest_remap = kly_calloc(old_nest ? old_nest : 1, sizeof(int32_t));
        relink_saved(ed, root, guid, remap, old_n, nest_remap, old_nest);
        hold_all(ed, root, guid, NULL); /* its nested instances' overrides are this prefab's now */
        prefab_changed(ed, guid, fresh, kly_hash_bytes(text.data, text.len, 0), remap, old_n, nest_remap, old_nest, root);
        kly_free(remap);
        kly_free(nest_remap);
        ed_zones_mark_dirty(ed, ed_entity_zone(ed, root));
        KlyAssetDb *db = kly_editor_assets(ed);
        if (db) kly_assets_scan(db);
        ed_toast(ed, "Saved assets/%s", rel);
    } else {
        ed_toast(ed, "Could not save the prefab");
    }
    kly_sb_free(&abs);
    kly_sb_free(&text);
    return fresh != NULL;
}

bool kly_editor_open_prefab(KlyEditor *ed, uint64_t prefab) {
    EdPrefabs *s = state(ed);
    if (s->open_root) kly_editor_close_prefab(ed);
    /* where the view looks, on the ground */
    KlyVec3 ro, rd, at = kly_v3(0, 0, 0);
    if (ed->vp.w > 0) {
        ed_viewport_ray(ed, ed->vp.x + ed->vp.w * 0.5f, ed->vp.y + ed->vp.h * 0.5f, &ro, &rd);
        at = ed_surface_point(ed, ro, rd);
    }
    KlyEntity root = kly_editor_place_prefab(ed, prefab, at);
    if (!root) return false;
    s->open_guid = prefab;
    s->open_root = kly_entity_guid(ed->ecs, root);
    kly_editor_show_panel(ed, "Inspector", true);
    return true;
}

uint64_t kly_editor_open_prefab_guid(const KlyEditor *ed) { return ed->prefabs ? ed->prefabs->open_guid : 0; }

bool kly_editor_save_prefab(KlyEditor *ed) {
    EdPrefabs *s = state(ed);
    KlyEntity root = s->open_root ? kly_entity_by_guid(ed->ecs, s->open_root) : 0;
    return root && kly_editor_prefab_apply(ed, root);
}

void kly_editor_close_prefab(KlyEditor *ed) {
    EdPrefabs *s = state(ed);
    KlyEntity root = s->open_root ? kly_entity_by_guid(ed->ecs, s->open_root) : 0;
    if (root && ed->undo) {
        KlyZoneKey z = ed_entity_zone(ed, root);
        kly_undo_delete_entity(ed->undo, root); /* with its children; undo brings it back */
        if (ed->selected && !kly_entity_alive(ed->ecs, ed->selected)) ed->selected = 0;
        ed_zones_mark_dirty(ed, z);
    }
    s->open_root = s->open_guid = 0;
}

uint32_t kly_editor_prefab_overrides(KlyEditor *ed, KlyEntity e, KlyStrBuf *out) {
    KlyEntity root = kly_editor_prefab_root(ed, e);
    const KlyPrefabLink *rl = link_of(ed, root);
    const KlyPrefab *p = rl ? prefab_get(ed, rl->prefab) : NULL;
    if (!p) return 0;
    refresh_instance(ed, root, rl->prefab, p);
    const KlyPrefabLink *l = link_of(ed, e);
    uint32_t n = 0;
    for (const char *q = l && l->overrides ? l->overrides : ""; *q; q++) n += *q == '\n';
    if (out && l && l->overrides) kly_sb_append_c(out, l->overrides);
    return n;
}

bool ed_prefab_field_overridden(KlyEditor *ed, KlyEntity e, const char *comp, const char *field) {
    const KlyPrefabLink *l = link_of(ed, e);
    if (!l || !l->overrides) return false;
    char line[200];
    if (field) snprintf(line, sizeof line, "%s.%s", comp, field);
    else snprintf(line, sizeof line, "+%s", comp);
    if (has_line(l->overrides, line)) return true;
    if (field) return false;
    size_t n = strlen(comp); /* any field of the component */
    for (const char *q = l->overrides; *q;) {
        const char *nl = strchr(q, '\n');
        size_t len = nl ? (size_t)(nl - q) : strlen(q);
        if (len > n && memcmp(q, comp, n) == 0 && q[n] == '.') return true;
        q += len + (nl ? 1 : 0);
    }
    return false;
}

/* Reverts one override of e (as one undo step each call): a field, a
 * component (field NULL: every field of it; an added one removed, a
 * removed one added back), or everything on the instance (component NULL,
 * on its root: its children too). */
bool kly_editor_prefab_revert(KlyEditor *ed, KlyEntity e, const char *component, const char *field) {
    KlyEntity root = kly_editor_prefab_root(ed, e);
    const KlyPrefabLink *rl = link_of(ed, root);
    const KlyPrefabLink *l = link_of(ed, e);
    const KlyPrefab *p = rl ? prefab_get(ed, rl->prefab) : NULL;
    if (!p || !l || !ed->undo) return false;
    uint64_t guid = rl->prefab;
    uint32_t n = kly_prefab_count(p);
    KlyEntity *by_node = kly_calloc(n, sizeof(KlyEntity));
    members_by_node(ed, root, guid, n, by_node, NULL);
    NodeMap map = { by_node, n };
    refresh_instance(ed, root, guid, p);
    /* a nested instance: what its holder overrides reverts to the holder's value */
    KlyEntity up = rl->nest ? kly_target(ed->ecs, root, KLY_ID(ChildOf), 0) : 0;
    KlyEntity hroot = up ? kly_editor_prefab_root(ed, up) : 0;
    const KlyPrefabLink *hl = link_of(ed, hroot);
    const KlyPrefab *holder = hl ? prefab_get(ed, hl->prefab) : NULL;
    uint32_t hk = rl->nest ? rl->nest - 1 : 0;
    KlyTypeRegistry *reg = kly_ecs_types(ed->ecs);
    bool did = false;
    kly_undo_begin(ed->undo, component ? "Revert to prefab" : "Revert all to prefab");
    /* entities to revert: e, or (component NULL on the root) every member */
    EntVec todo = { 0 };
    if (!component && e == root) {
        for (uint32_t i = 0; i < n; i++)
            if (by_node[i]) kly_vec_push(&todo, by_node[i]);
    } else {
        kly_vec_push(&todo, e);
    }
    kly_vec_foreach(KlyEntity, ep, &todo) {
        KlyEntity x = *ep;
        const KlyPrefabLink *xl = link_of(ed, x);
        if (!xl || xl->node >= n) continue;
        uint32_t node = xl->node;
        bool is_root = node == 0;
        char *ov = xl->overrides ? kly_strdup(xl->overrides) : NULL;
        char *hv = xl->held ? kly_strdup(xl->held) : NULL; /* the link moves as components change */
        for (const char *q = ov ? ov : ""; *q;) {
            const char *nl = strchr(q, '\n');
            size_t len = nl ? (size_t)(nl - q) : strlen(q);
            char line[200];
            snprintf(line, sizeof line, "%.*s", (int)len, q);
            q += len + (nl ? 1 : 0);
            if (line[0] == '-' && line[1] == '#') continue; /* children: below */
            const char *name = line[0] == '+' || line[0] == '-' ? line + 1 : line;
            char cname[160];
            snprintf(cname, sizeof cname, "%s", name);
            char *dot = line[0] == '+' || line[0] == '-' ? NULL : strchr(cname, '.');
            if (dot) *dot = 0;
            if (component && strcmp(cname, component) != 0) continue;
            if (field && (!dot || strcmp(dot + 1, field) != 0)) continue;
            bool held = holder && has_line(hv, line);
            if (held && !dot) continue; /* a component the holder added or removed: that is its state */
            KlyId id = kly_component_lookup(ed->ecs, cname);
            const KlyTypeDesc *t = id ? kly_component_type(ed->ecs, id) : NULL;
            if (!t) continue;
            if (line[0] == '+') {
                kly_undo_remove_component(ed->undo, x, id);
                did = true;
                continue;
            }
            void *pv = kly_alloc_aligned(KLY_MAX(t->size, 1u), t->align ? t->align : 1);
            if (t->size) kly_value_init(reg, t->id, pv, 1);
            if (t->size) kly_prefab_read_component(p, ed->ecs, node, id, pv, node_entity, &map);
            if (t->size && held) kly_prefab_nested_value(holder, hk, node, ed->ecs, id, pv, p, by_node);
            if (line[0] == '-') {
                kly_undo_add_component(ed->undo, x, id, t->size ? pv : NULL);
                did = true;
            } else {
                for (uint32_t i = 0; i < t->field_count; i++)
                    if (strcmp(t->fields[i].name, dot + 1) == 0 && !own_field(id, dot + 1, is_root)) {
                        kly_undo_set_field(ed->undo, x, id, dot + 1, (uint8_t *)pv + t->fields[i].offset);
                        did = true;
                    }
            }
            if (t->size) kly_value_fini(reg, t->id, pv, 1);
            kly_free_aligned(pv);
        }
        kly_free(ov);
        kly_free(hv);
    }
    kly_vec_free(&todo);
    kly_undo_end(ed->undo);
    kly_free(by_node);
    if (!component && e == root) {
        /* children the instance removed come back (not an undo step: the
         * instance is synced, and its root's list cleared) */
        set_overrides(ed, root, "");
        refresh_instance(ed, root, guid, p);
        const KlyPrefabLink *now = link_of(ed, root);
        KlyStrBuf keep = { 0 };
        for (const char *q = now && now->overrides ? now->overrides : ""; *q;) {
            const char *nl = strchr(q, '\n');
            size_t len = nl ? (size_t)(nl - q) : strlen(q);
            if (!(len > 2 && q[0] == '-' && q[1] == '#')) kly_sb_appendf(&keep, "%.*s\n", (int)len, q);
            q += len + (nl ? 1 : 0);
        }
        set_overrides(ed, root, kly_sb_cstr(&keep));
        kly_sb_free(&keep);
        did |= sync_instance(ed, root, guid, p);
    }
    refresh_instance(ed, root, guid, p);
    if (did) ed_zones_mark_dirty(ed, ed_entity_zone(ed, root));
    return did;
}

bool kly_editor_prefab_unpack(KlyEditor *ed, KlyEntity instance) {
    KlyEntity root = kly_editor_prefab_root(ed, instance);
    if (!root || !ed->undo) return false;
    uint64_t guid = link_of(ed, root)->prefab;
    /* its own entities; nested instances stay instances of theirs, placed on their own now */
    uint32_t n = kly_prefab_owned(ed->ecs, root, guid, NULL, 0);
    KlyEntity *m = kly_calloc(n ? n : 1, sizeof(KlyEntity));
    kly_prefab_owned(ed->ecs, root, guid, m, n);
    uint32_t nn = kly_prefab_nested_roots(ed->ecs, root, guid, NULL, 0);
    KlyEntity *nested = kly_calloc(nn ? nn : 1, sizeof(KlyEntity));
    kly_prefab_nested_roots(ed->ecs, root, guid, nested, nn);
    KlyId lid = link_id(ed);
    kly_undo_begin(ed->undo, "Unpack prefab");
    for (uint32_t i = 0; i < n; i++)
        if (kly_has_id(ed->ecs, m[i], lid)) kly_undo_remove_component(ed->undo, m[i], lid);
    uint32_t zero = 0;
    for (uint32_t k = 0; k < nn; k++) kly_undo_set_field(ed->undo, nested[k], lid, "nest", &zero);
    kly_undo_end(ed->undo);
    kly_free(m);
    kly_free(nested);
    ed_zones_mark_dirty(ed, ed_entity_zone(ed, root));
    return true;
}

/* ---- UI ---- */

void ed_prefab_create_dialog(KlyEditor *ed, KlyEntity e) {
    EdPrefabs *s = state(ed);
    const char *nm = kly_entity_name(ed->ecs, e);
    char stem[96];
    snprintf(stem, sizeof stem, "%s", nm && nm[0] ? nm : "prefab");
    for (char *c = stem; *c; c++)
        if (*c == ' ' || *c == '/' || *c == '\\' || *c == ':') *c = '_';
    snprintf(s->path, sizeof s->path, "prefabs/%s.%s", stem, KLY_PREFAB_EXTENSION);
    s->dialog = s->dialog_focus = true;
    s->dialog_entity = e;
    s->error[0] = 0;
}

void ed_prefab_draw(KlyEditor *ed) {
    if (!ed->prefabs || !ed->prefabs->dialog) return;
    EdPrefabs *s = ed->prefabs;
    if (!igIsPopupOpen_Str("Create Prefab##prefab", 0)) igOpenPopup_Str("Create Prefab##prefab", 0);
    igSetNextWindowSize(ed_v2(440, 0), ImGuiCond_Appearing);
    if (!igBeginPopupModal("Create Prefab##prefab", NULL, ImGuiWindowFlags_AlwaysAutoResize)) return;
    const char *nm = kly_entity_name(ed->ecs, s->dialog_entity);
    kui_text("%s  %s and its children become a prefab asset.", KUI_ICON_CUBES, nm && nm[0] ? nm : "The entity");
    igSetNextItemWidth(400);
    if (s->dialog_focus) igSetKeyboardFocusHere(0);
    s->dialog_focus = false;
    bool enter = igInputText("##prefab_path", s->path, sizeof s->path, ImGuiInputTextFlags_EnterReturnsTrue, NULL, NULL);
    ed_kui_anchor("prefab.path");
    kui_text_dim("assets/%s", s->path);
    bool create = kui_button_primary("Create") || enter;
    ed_kui_anchor("prefab.create");
    igSameLine(0, -1);
    bool cancel = kui_button("Cancel") || igIsKeyPressed_Bool(ImGuiKey_Escape, false);
    ed_kui_anchor("prefab.cancel");
    if (create && kly_editor_create_prefab(ed, s->dialog_entity, s->path, NULL)) cancel = true;
    if (s->error[0]) kui_text_error("%s", s->error);
    if (cancel) {
        s->dialog = false;
        igCloseCurrentPopup();
    }
    igEndPopup();
}

/* The Inspector's prefab bar, under the entity's GUID and zone. */
void ed_prefab_inspector(KlyEditor *ed, KlyEntity e, bool locked) {
    EdPrefabs *s = state(ed);
    KlyEntity root = kly_editor_prefab_root(ed, e);
    const KlyPrefabLink *l = link_of(ed, e);
    if (!l) return;
    char rel[256] = "?";
    source_path(ed, l->prefab, NULL, rel, sizeof rel);
    bool open = root && s->open_root && kly_entity_guid(ed->ecs, root) == s->open_root;
    if (open) kui_text_accent(KUI_ICON_PEN "  Editing prefab %s", rel);
    else kui_text_accent(KUI_ICON_CUBES "  Prefab %s", rel);
    ed_kui_anchor("inspector.prefab");
    uint32_t n = 0;
    for (const char *q = l->overrides ? l->overrides : ""; *q; q++) n += *q == '\n';
    if (!open) {
        const char *part = root == e ? "" : "Part of an instance; ";
        if (n) kui_text_dim("%s%u override%s on this entity", part, n, n == 1 ? "" : "s");
        else kui_text_dim("%s%s", part, root == e ? "Same as the prefab" : "same as the prefab");
    }
    if (locked) return;
    if (open) {
        if (kui_button_primary(KUI_ICON_SAVE " Save Prefab")) kly_editor_save_prefab(ed);
        ed_kui_anchor("inspector.prefab.save");
        igSameLine(0, -1);
        if (kui_button("Close Prefab")) kly_editor_close_prefab(ed);
        ed_kui_anchor("inspector.prefab.close");
        return;
    }
    if (root && root != e) {
        if (kui_button("Select Root")) ed->selected = root;
        ed_kui_anchor("inspector.prefab.root");
        igSameLine(0, -1);
    }
    if (kui_button(KUI_ICON_FOLDER_OPEN " Open")) kly_editor_open_prefab(ed, l->prefab);
    ed_kui_anchor("inspector.prefab.open");
    if (root) {
        igSameLine(0, -1);
        KlyEntity levels[16];
        uint32_t depth = level_roots(ed, e, levels, 16);
        if (kui_button(KUI_ICON_SAVE " Apply")) kly_editor_prefab_apply(ed, e);
        ed_kui_anchor("inspector.prefab.apply");
        if (igIsItemHovered(0))
            igSetTooltip(depth > 1 ? "Save to the outermost prefab (its overrides of the prefabs it holds included)"
                                   : "Save this instance as the prefab (every instance takes it)");
        if (depth > 1) {
            /* nested: which prefab to apply to */
            igSameLine(0, 2);
            if (igArrowButton("##apply_level", ImGuiDir_Down)) igOpenPopup_Str("##prefab_apply_level", 0);
            ed_kui_anchor("inspector.prefab.apply_menu");
            if (igIsItemHovered(0)) igSetTooltip("Apply to one of the prefabs this entity is part of");
            if (igBeginPopup("##prefab_apply_level", 0)) {
                for (uint32_t k = 0; k < depth && k < 16; k++) {
                    const KlyPrefabLink *ll = link_of(ed, levels[k]);
                    const KlyPrefab *lp = ll ? prefab_get(ed, ll->prefab) : NULL;
                    char item[160], an[64];
                    snprintf(item, sizeof item, "Apply to %s##lvl%u", lp ? kly_prefab_name(lp) : "?", k);
                    if (igSelectable_Bool(item, false, 0, ed_v2(0, 0))) kly_editor_prefab_apply_level(ed, e, k);
                    snprintf(an, sizeof an, "inspector.prefab.apply.%u", k);
                    ed_kui_anchor(an);
                }
                igEndPopup();
            }
        }
        igSameLine(0, -1);
        if (kui_button(KUI_ICON_UNDO " Revert All")) kly_editor_prefab_revert(ed, root == e ? root : e, NULL, NULL);
        ed_kui_anchor("inspector.prefab.revert_all");
        igSameLine(0, -1);
        if (kui_button("Unpack")) kly_editor_prefab_unpack(ed, root);
        ed_kui_anchor("inspector.prefab.unpack");
        if (igIsItemHovered(0)) igSetTooltip("Keep the entities, drop their link to the prefab");
    }
}
