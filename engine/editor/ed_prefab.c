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
 * Nested prefabs: a link is a stack of levels, the outermost prefab first.
 * A prefab file keeps the links of the instances it holds (without its
 * own level) with their overrides and the nested prefab's hash. When a
 * prefab changes, every prefab holding it is re-synced from it (keeping
 * what it overrides), written, and passed on in turn: to its instances,
 * then to the prefabs holding it; a loop is refused. */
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
    /* the prefabs being re-synced into the ones holding them (loops) */
    uint64_t chain[16];
    uint32_t chain_n;
    /* Create Prefab... */
    bool dialog, dialog_focus;
    KlyEntity dialog_entity;
    char path[256];
    char error[200];
};

typedef KlyVec(KlyEntity) EntVec;

#define DEPTH 16u /* nesting levels looked at */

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

/* e's link at level k (0: the outermost prefab). */
static bool level_of(KlyEditor *ed, KlyEntity e, uint32_t k, KlyPrefabLevel *out) {
    const KlyPrefabLink *l = link_of(ed, e);
    KlyPrefabLevel st[DEPTH];
    uint32_t n = l ? kly_prefab_link_stack(l, st, DEPTH) : 0;
    if (k >= n || k >= DEPTH) return false;
    if (out) *out = st[k];
    return true;
}

static uint32_t depth_of(KlyEditor *ed, KlyEntity e) {
    const KlyPrefabLink *l = link_of(ed, e);
    uint32_t n = l ? kly_prefab_link_stack(l, NULL, 0) : 0;
    return n < DEPTH ? n : DEPTH;
}

/* A link of `head` on top of `rest` (outermost first), set on l. */
static void set_link(KlyPrefabLink *l, const KlyPrefabLevel *head, uint32_t head_n, const KlyPrefabLink *rest, uint32_t skip) {
    KlyPrefabLevel st[DEPTH];
    uint32_t n = 0;
    for (uint32_t i = 0; i < head_n && n < DEPTH; i++) st[n++] = head[i];
    KlyPrefabLevel more[DEPTH];
    uint32_t m = rest ? kly_prefab_link_stack(rest, more, DEPTH) : 0;
    for (uint32_t i = skip; i < m && i < DEPTH && n < DEPTH; i++) st[n++] = more[i];
    kly_prefab_link_set_stack(l, st, n);
}

static void link_free(KlyPrefabLink *l) {
    kly_prefab_link_set_stack(l, NULL, 0);
    kly_vec_free(&l->levels);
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
            if (hash) *hash = kly_prefab_hash((KlyStr){ text, n });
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

/* A prefab's source hash, recorded with the prefabs nesting it. */
static uint64_t hash_of(void *user, uint64_t guid) {
    KlyEditor *ed = user;
    EdPrefabEntry *c = ed->prefabs ? cache_find(ed->prefabs, guid) : NULL;
    if (c) return c->hash;
    KlyAssetDb *db = kly_editor_assets(ed);
    KlyAssetInfo info;
    return db && kly_assets_info(db, guid, &info) ? info.content_hash : 0;
}

/* A prefab's name for the UI: its root's, else its file's. */
static void prefab_label(KlyEditor *ed, uint64_t guid, char *out, size_t cap) {
    const KlyPrefab *p = prefab_get(ed, guid);
    if (p && kly_prefab_name(p)[0]) {
        snprintf(out, cap, "%s", kly_prefab_name(p));
        return;
    }
    char rel[256] = "?";
    source_path(ed, guid, NULL, rel, sizeof rel);
    KlyStr stem = kly_path_stem(kly_str(rel));
    snprintf(out, cap, "%.*s", KLY_STR_ARG(stem));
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

/* The root of the level-k instance e belongs to (0: none). */
static KlyEntity level_root(KlyEditor *ed, KlyEntity e, uint32_t k) {
    KlyPrefabLevel lv;
    if (!level_of(ed, e, k, &lv)) return 0;
    uint64_t guid = lv.prefab;
    for (int d = 0; e && d < 64; d++) {
        if (!level_of(ed, e, k, &lv) || lv.prefab != guid) return 0;
        if (lv.node == 0) return e;
        e = kly_target(ed->ecs, e, KLY_ID(ChildOf), 0);
    }
    return 0;
}

KlyEntity kly_editor_prefab_root(KlyEditor *ed, KlyEntity e) { return level_root(ed, e, 0); }
KlyEntity kly_editor_prefab_level_root(KlyEditor *ed, KlyEntity e, uint32_t level) { return level_root(ed, e, level); }
uint32_t kly_editor_prefab_levels(KlyEditor *ed, KlyEntity e) { return depth_of(ed, e); }

/* The instance's entities by prefab index (0 where it has none). */
static void members_by_node(KlyEditor *ed, KlyEntity root, uint64_t guid, uint32_t k, uint32_t count, KlyEntity *by_node,
                            EntVec *extra) {
    memset(by_node, 0, sizeof(KlyEntity) * count);
    uint32_t n = kly_prefab_members(ed->ecs, root, NULL, 0);
    KlyEntity *all = kly_calloc(n ? n : 1, sizeof(KlyEntity));
    kly_prefab_members(ed->ecs, root, all, n);
    for (uint32_t i = 0; i < n; i++) {
        KlyPrefabLevel lv;
        if (!level_of(ed, all[i], k, &lv) || lv.prefab != guid) continue;
        if (lv.node < count && !by_node[lv.node]) by_node[lv.node] = all[i];
        else if (extra) kly_vec_push(extra, all[i]); /* a node the prefab lost */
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

static void set_overrides_at(KlyEditor *ed, KlyEntity e, uint32_t k, const char *list) {
    KlyPrefabLink *l = kly_get_mut_id(ed->ecs, e, link_id(ed));
    if (!l || (k > 0 && k > l->levels.len)) return;
    char **at = k == 0 ? &l->overrides : &l->levels.data[k - 1].overrides;
    if (strcmp(*at ? *at : "", list) == 0) return;
    kly_free(*at);
    *at = list[0] ? kly_strdup(list) : NULL;
}

static void set_overrides(KlyEditor *ed, KlyEntity e, const char *list) { set_overrides_at(ed, e, 0, list); }

/* Works out every member's overrides against p (level k) and stores them. */
static void refresh_level(KlyEditor *ed, KlyEntity root, uint64_t guid, const KlyPrefab *p, uint32_t k) {
    uint32_t n = kly_prefab_count(p);
    KlyEntity *by_node = kly_calloc(n, sizeof(KlyEntity));
    members_by_node(ed, root, guid, k, n, by_node, NULL);
    NodeMap map = { by_node, n };
    KlyStrBuf list = { 0 };
    for (uint32_t i = 0; i < n; i++) {
        if (!by_node[i]) continue;
        kly_sb_clear(&list);
        diff_entity(ed, p, i, by_node[i], &map, &list);
        set_overrides_at(ed, by_node[i], k, kly_sb_cstr(&list));
    }
    kly_sb_free(&list);
    kly_free(by_node);
}

static void refresh_instance(KlyEditor *ed, KlyEntity root, uint64_t guid, const KlyPrefab *p) {
    refresh_level(ed, root, guid, p, 0);
}

/* Before root's subtree is written as its level-k prefab: what that
 * prefab overrides of the ones it nests (level k + 1) is worked out from
 * the values now; deeper levels are the nested prefabs' own business. */
static void refresh_nested(KlyEditor *ed, KlyEntity root, uint32_t k) {
    uint32_t n = kly_prefab_members(ed->ecs, root, NULL, 0);
    KlyEntity *m = kly_calloc(n ? n : 1, sizeof(KlyEntity));
    kly_prefab_members(ed->ecs, root, m, n);
    for (uint32_t i = 0; i < n; i++) {
        KlyPrefabLevel lv;
        if (!level_of(ed, m[i], k + 1, &lv) || lv.node != 0) continue;
        const KlyPrefab *q = prefab_get(ed, lv.prefab);
        if (q) refresh_level(ed, m[i], lv.prefab, q, k + 1);
    }
    kly_free(m);
}

/* e's levels below the first as p has them for node (its own nesting). */
static bool relink_from_file(KlyEditor *ed, KlyEntity e, const KlyPrefab *p, uint32_t node) {
    KlyPrefabLink *l = kly_get_mut_id(ed->ecs, e, link_id(ed));
    if (!l) return false;
    KlyPrefabLevel want[DEPTH], have[DEPTH];
    uint32_t hn = kly_prefab_link_stack(l, have, DEPTH);
    want[0] = have[0];
    uint32_t wn = 1 + kly_prefab_levels(p, ed->ecs, node, want + 1, DEPTH - 1);
    if (wn > DEPTH) wn = DEPTH;
    if (hn > DEPTH) hn = DEPTH;
    bool same = wn == hn;
    for (uint32_t i = 1; same && i < wn; i++)
        same = want[i].prefab == have[i].prefab && want[i].node == have[i].node && want[i].hash == have[i].hash &&
               strcmp(want[i].overrides ? want[i].overrides : "", have[i].overrides ? have[i].overrides : "") == 0;
    if (same) return false;
    kly_prefab_link_set_stack(l, want, wn);
    return true;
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
    changed |= relink_from_file(ed, e, p, node);
    return changed;
}

/* Brings an instance up to date with p: its missing entities made (unless
 * the root removed them), ones the prefab lost deleted, and every member
 * synced. Returns whether anything changed. */
static bool sync_instance(KlyEditor *ed, KlyEntity root, uint64_t guid, const KlyPrefab *p) {
    uint32_t n = kly_prefab_count(p);
    KlyEntity *by_node = kly_calloc(n, sizeof(KlyEntity));
    EntVec lost = { 0 };
    members_by_node(ed, root, guid, 0, n, by_node, &lost);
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
            KlyPrefabLink nl = { .prefab = guid, .node = i };
            kly_set_id(ed->ecs, e, lid, &nl); /* its nesting: by sync_entity */
            by_node[i] = e;
            made = changed = true;
        }
    }
    kly_free(root_ov);
    NodeMap map = { by_node, n };
    for (uint32_t i = 0; i < n; i++)
        if (by_node[i]) changed |= sync_entity(ed, p, i, by_node[i], &map);
    kly_vec_free(&lost);
    kly_free(by_node);
    return changed;
}

static void propagate(KlyEditor *ed, uint64_t guid, const int32_t *remap, uint32_t remap_n);

/* A prefab's new content: instances keep their overrides (worked out
 * against the old content first), take the rest from the new one. remap
 * (old index -> new, -1 gone; NULL: the same) renumbers their links when
 * the prefab's entities moved; `except` (an instance root) is left alone. */
static void prefab_changed(KlyEditor *ed, uint64_t guid, KlyPrefab *fresh, uint64_t hash, const int32_t *remap,
                           uint32_t remap_n, KlyEntity except) {
    EdPrefabs *s = state(ed);
    EdPrefabEntry *c = cache_find(s, guid);
    EntVec roots = { 0 };
    linked(ed, guid, true, &roots);
    if (c && c->p)
        kly_vec_foreach(KlyEntity, r, &roots) if (*r != except) refresh_instance(ed, *r, guid, c->p);
    if (remap) {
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
            l->node = l->node < remap_n && remap[l->node] >= 0 ? (uint32_t)remap[l->node] : UINT32_MAX;
            if (l->node == 0 && l->overrides) { /* the root's removed children: renumbered too */
                KlyStrBuf keep = { 0 };
                for (const char *q = l->overrides; *q;) {
                    const char *nl = strchr(q, '\n');
                    size_t len = nl ? (size_t)(nl - q) : strlen(q);
                    unsigned old;
                    if (len > 2 && q[0] == '-' && q[1] == '#' && sscanf(q + 2, "%u", &old) == 1) {
                        if (old < remap_n && remap[old] > 0) kly_sb_appendf(&keep, "-#%d\n", remap[old]);
                    } else {
                        kly_sb_appendf(&keep, "%.*s\n", (int)len, q);
                    }
                    q += len + (nl ? 1 : 0);
                }
                set_overrides(ed, *e, kly_sb_cstr(&keep));
                kly_sb_free(&keep);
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
    propagate(ed, guid, remap, remap_n);
    s->undo_rev = ed->undo ? kly_undo_revision(ed->undo) : 0;
}

/* ---- nested prefabs ---- */

static bool write_text(KlyEditor *ed, const char *abs, const KlyStrBuf *text);

/* The nested prefab a holder is re-synced from: the one whose change is
 * being passed on (it is on the chain then; loops are caught in
 * propagate, by the holders, not here). */
static const KlyPrefab *nested_source(void *user, uint64_t guid, uint64_t *hash) {
    KlyEditor *ed = user;
    const KlyPrefab *p = prefab_get(ed, guid);
    if (hash) *hash = hash_of(ed, guid);
    return p;
}

/* Prefab guid changed: every prefab holding an instance of it takes the
 * change (keeping what it overrides), is written, and passes it on to
 * its own instances and the prefabs holding it in turn. */
static void propagate(KlyEditor *ed, uint64_t guid, const int32_t *remap, uint32_t remap_n) {
    EdPrefabs *s = state(ed);
    KlyAssetDb *db = kly_editor_assets(ed);
    if (!db || s->chain_n >= KLY_ARRAY_COUNT(s->chain)) return;
    KlyAssetType type = kly_assets_registered_type(KLY_PREFAB_EXTENSION);
    KlyVec(uint64_t) users = { 0 };
    for (uint32_t i = 0; i < kly_assets_count(db); i++) {
        KlyAssetInfo info;
        if (!kly_assets_at(db, i, &info) || info.type != type || info.ref == guid) continue;
        const KlyPrefab *p = prefab_get(ed, info.ref);
        uint64_t nest[64];
        uint32_t nn = p ? kly_prefab_nested(p, ed->ecs, nest, 64) : 0;
        for (uint32_t k = 0; k < nn && k < 64; k++)
            if (nest[k] == guid) kly_vec_push(&users, info.ref);
    }
    s->chain[s->chain_n++] = guid;
    bool wrote = false;
    kly_vec_foreach(uint64_t, up, &users) {
        bool loop = false;
        for (uint32_t i = 0; i < s->chain_n; i++) loop |= s->chain[i] == *up;
        char rel[256] = "?";
        KlyStrBuf abs = { 0 }, text = { 0 };
        source_path(ed, *up, &abs, rel, sizeof rel);
        if (loop) {
            char msg[400];
            snprintf(msg, sizeof msg, "Prefab assets/%s holds itself (through its nested prefabs); not updated", rel);
            ed_console_add(ed, KLY_LOG_ERROR, msg);
            kly_sb_free(&abs);
            continue;
        }
        const KlyPrefab *p = prefab_get(ed, *up);
        uint32_t pn = kly_prefab_count(p);
        int32_t *premap = kly_calloc(pn ? pn : 1, sizeof(int32_t));
        KlyPrefabResyncDesc d = { .source = nested_source, .user = ed, .only = guid, .remap = remap,
                                  .remap_count = remap_n, .out_remap = premap };
        if (p && kly_prefab_resync(p, ed->ecs, &d, &text, NULL)) {
            uint64_t h = kly_prefab_hash((KlyStr){ text.data, text.len });
            KlyPrefab *fresh = h != hash_of(ed, *up) ? kly_prefab_parse((KlyStr){ text.data, text.len }, NULL) : NULL;
            if (fresh && write_text(ed, kly_sb_cstr(&abs), &text)) {
                char msg[400];
                snprintf(msg, sizeof msg, "Updated assets/%s with the prefab it holds", rel);
                ed_console_add(ed, KLY_LOG_INFO, msg);
                prefab_changed(ed, *up, fresh, h, premap, pn, 0);
                wrote = true;
            } else {
                kly_prefab_free(fresh);
            }
        }
        kly_free(premap);
        kly_sb_free(&abs);
        kly_sb_free(&text);
    }
    s->chain_n--;
    kly_vec_free(&users);
    if (wrote && s->chain_n == 0) kly_assets_scan(db);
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
    if (!c) { /* never used here: only the prefabs holding it */
        propagate(ed, guid, NULL, 0);
        return;
    }
    uint64_t h = 0;
    KlyPrefab *p = read_source(ed, guid, &h);
    if (!p || h == c->hash) {
        kly_prefab_free(p);
        return;
    }
    prefab_changed(ed, guid, p, h, NULL, 0, 0);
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
    refresh_all(ed); /* what the entities override of the prefabs they are part of */
    bool ok = kly_prefab_write_as(ed->ecs, root, 0, hash_of, ed, &text) && write_text(ed, kly_sb_cstr(&abs), &text);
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
            c->hash = kly_prefab_hash((KlyStr){ text.data, text.len });
        } else {
            kly_vec_push(&s->cache, ((EdPrefabEntry){ guid, parsed, kly_prefab_hash((KlyStr){ text.data, text.len }) }));
        }
        uint32_t n = kly_prefab_members(ed->ecs, root, NULL, 0);
        KlyEntity *m = kly_calloc(n, sizeof(KlyEntity));
        kly_prefab_members(ed->ecs, root, m, n);
        KlyId lid = link_id(ed);
        kly_undo_begin(ed->undo, "Create Prefab");
        for (uint32_t i = 0; i < n; i++) {
            /* the new prefab on top of what the entity was part of */
            KlyPrefabLink nl = { 0 };
            set_link(&nl, &(KlyPrefabLevel){ .prefab = guid, .node = i }, 1, link_of(ed, m[i]), 0);
            if (kly_has_id(ed->ecs, m[i], lid)) kly_undo_remove_component(ed->undo, m[i], lid);
            kly_undo_add_component(ed->undo, m[i], lid, &nl);
            link_free(&nl);
        }
        kly_undo_end(ed->undo);
        kly_free(m);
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
                                                                       .link = prefab });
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
static void relink_saved(KlyEditor *ed, KlyEntity root, uint64_t guid, uint32_t k, int32_t *remap, uint32_t remap_n) {
    for (uint32_t i = 0; i < remap_n; i++) remap[i] = -1;
    uint32_t n = kly_prefab_members(ed->ecs, root, NULL, 0);
    KlyEntity *m = kly_calloc(n ? n : 1, sizeof(KlyEntity));
    kly_prefab_members(ed->ecs, root, m, n);
    KlyId lid = link_id(ed);
    /* the levels above k, as the root has them */
    KlyPrefabLevel above[DEPTH];
    uint32_t an = 0;
    for (; an < k && an < DEPTH - 1 && level_of(ed, root, an, &above[an]); an++) {}
    for (uint32_t i = 0; i < n; i++) {
        KlyPrefabLevel lv;
        bool has = level_of(ed, m[i], k, &lv) && lv.prefab == guid;
        if (has && lv.node < remap_n) remap[lv.node] = (int32_t)i;
        KlyPrefabLink nl = { 0 };
        if (has) {
            /* renumbered, nothing overridden: it is the prefab now */
            KlyPrefabLevel st[DEPTH];
            uint32_t d = kly_prefab_link_stack(link_of(ed, m[i]), st, DEPTH);
            st[k].node = i;
            st[k].overrides = NULL;
            kly_prefab_link_set_stack(&nl, st, d < DEPTH ? d : DEPTH);
        } else if (k == 0) {
            set_link(&nl, &(KlyPrefabLevel){ .prefab = guid, .node = i }, 1, link_of(ed, m[i]), 0);
        } else {
            /* new in the nested prefab: the outer levels make it again */
            KlyPrefabLevel st[DEPTH];
            for (uint32_t j = 0; j < an; j++) st[j] = (KlyPrefabLevel){ above[j].prefab, UINT32_MAX, NULL, 0 };
            st[an] = (KlyPrefabLevel){ guid, i, NULL, 0 };
            kly_prefab_link_set_stack(&nl, st, an + 1);
        }
        kly_set_id(ed->ecs, m[i], lid, &nl);
        link_free(&nl);
    }
    kly_free(m);
}

bool kly_editor_prefab_apply(KlyEditor *ed, KlyEntity instance) { return kly_editor_prefab_apply_level(ed, instance, 0); }

bool kly_editor_prefab_apply_level(KlyEditor *ed, KlyEntity instance, uint32_t level) {
    KlyEntity root = level_root(ed, instance, level);
    KlyPrefabLevel lv;
    if (!root || !level_of(ed, root, level, &lv)) return false;
    uint64_t guid = lv.prefab;
    for (uint32_t k = 0; k < level; k++) { /* a prefab can't take itself */
        KlyPrefabLevel up;
        if (level_of(ed, root, k, &up) && up.prefab == guid) return false;
    }
    refresh_nested(ed, root, level);
    KlyStrBuf abs = { 0 }, text = { 0 };
    char rel[256];
    bool ok = source_path(ed, guid, &abs, rel, sizeof rel) && kly_prefab_write_as(ed->ecs, root, guid, hash_of, ed, &text) &&
              write_text(ed, kly_sb_cstr(&abs), &text);
    KlyPrefab *fresh = ok ? kly_prefab_parse((KlyStr){ text.data, text.len }, NULL) : NULL;
    if (fresh) {
        const KlyPrefab *old = prefab_get(ed, guid);
        uint32_t old_n = old ? kly_prefab_count(old) : 0;
        int32_t *remap = kly_calloc(old_n ? old_n : 1, sizeof(int32_t));
        relink_saved(ed, root, guid, level, remap, old_n);
        prefab_changed(ed, guid, fresh, kly_prefab_hash((KlyStr){ text.data, text.len }), remap, old_n, level == 0 ? root : 0);
        kly_free(remap);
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

static bool list_overrides(const char *list, const char *comp, const char *field) {
    if (!list) return false;
    char line[200];
    if (field) snprintf(line, sizeof line, "%s.%s", comp, field);
    else snprintf(line, sizeof line, "+%s", comp);
    if (has_line(list, line)) return true;
    if (field) return false;
    size_t n = strlen(comp); /* any field of the component */
    for (const char *q = list; *q;) {
        const char *nl = strchr(q, '\n');
        size_t len = nl ? (size_t)(nl - q) : strlen(q);
        if (len > n && memcmp(q, comp, n) == 0 && q[n] == '.') return true;
        q += len + (nl ? 1 : 0);
    }
    return false;
}

int ed_prefab_field_overridden(KlyEditor *ed, KlyEntity e, const char *comp, const char *field, char *tip, size_t tip_cap) {
    const KlyPrefabLink *l = link_of(ed, e);
    KlyPrefabLevel st[DEPTH];
    uint32_t n = l ? kly_prefab_link_stack(l, st, DEPTH) : 0;
    for (uint32_t k = 0; k < n && k < DEPTH; k++) {
        if (!list_overrides(st[k].overrides, comp, field)) continue;
        if (tip && tip_cap) {
            char inner[96], outer[96];
            prefab_label(ed, st[k].prefab, inner, sizeof inner);
            if (k == 0) {
                snprintf(tip, tip_cap, "Overrides %s: click to revert", inner);
            } else {
                prefab_label(ed, st[k - 1].prefab, outer, sizeof outer);
                snprintf(tip, tip_cap, "Set by %s over %s (open %s to change it)", outer, inner, outer);
            }
        }
        return (int)k;
    }
    return -1;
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
    members_by_node(ed, root, guid, 0, n, by_node, NULL);
    NodeMap map = { by_node, n };
    refresh_instance(ed, root, guid, p);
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
    uint32_t n = kly_prefab_members(ed->ecs, root, NULL, 0);
    KlyEntity *m = kly_calloc(n ? n : 1, sizeof(KlyEntity));
    kly_prefab_members(ed->ecs, root, m, n);
    KlyId lid = link_id(ed);
    kly_undo_begin(ed->undo, "Unpack prefab");
    for (uint32_t i = 0; i < n; i++)
        if (kly_has_id(ed->ecs, m[i], lid)) kly_undo_remove_component(ed->undo, m[i], lid);
    kly_undo_end(ed->undo);
    kly_free(m);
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
        uint32_t depth = depth_of(ed, e);
        for (uint32_t k = 1; k < depth; k++) { /* the prefabs it holds this entity from */
            KlyPrefabLevel lv;
            char nm[96];
            if (!level_of(ed, e, k, &lv)) break;
            prefab_label(ed, lv.prefab, nm, sizeof nm);
            kui_text_dim("%*s" KUI_ICON_CUBES "  from %s", (int)(k * 2), "", nm);
        }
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
        if (kui_button(KUI_ICON_SAVE " Apply")) kly_editor_prefab_apply(ed, root);
        ed_kui_anchor("inspector.prefab.apply");
        if (igIsItemHovered(0)) igSetTooltip("Save this instance as the prefab (every instance takes it)");
        uint32_t depth = depth_of(ed, e);
        if (depth > 1) {
            /* nested: which prefab to apply to */
            igSameLine(0, 2);
            if (igArrowButton("##apply_level", ImGuiDir_Down)) igOpenPopup_Str("##prefab_apply_level", 0);
            ed_kui_anchor("inspector.prefab.apply_menu");
            if (igIsItemHovered(0)) igSetTooltip("Apply to one of the prefabs this entity is part of");
            if (igBeginPopup("##prefab_apply_level", 0)) {
                for (uint32_t k = 0; k < depth; k++) {
                    KlyPrefabLevel lv;
                    if (!level_of(ed, e, k, &lv) || !level_root(ed, e, k)) continue;
                    char nm[96], item[140], an[64];
                    prefab_label(ed, lv.prefab, nm, sizeof nm);
                    snprintf(item, sizeof item, "Apply to %s##lvl%u", nm, k);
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
