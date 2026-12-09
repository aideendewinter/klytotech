/* Test scripts: prefabs spawned by a script. A PrefabSpawner spawns
 * prefabs/pod.kprefab by path in tick 3 and by GUID in tick 4 (two
 * instances), and keeps their roots' GUIDs; in tick 6 it looks around the
 * first one's hierarchy and keeps what it found. PrefabPart is in the prefab:
 * `buddy` points at another entity of it, `value` comes from the file,
 * and each part counts its ticks once started. */
#include "probe.h"

#define PREFAB_PART_FIELDS(F)                     \
    F(int32_t, value, KLY_NONE)                   \
    F(KlyEntity, buddy, KLY_ENTITY_REF)           \
    F(uint32_t, ticks, KLY_NONE)                  \
    F(uint32_t, starts, KLY_NONE)
KLY_SCRIPT(PrefabPart, PREFAB_PART_FIELDS, on_start, on_update)

static void PrefabPart_on_start(KlyScript *s, PrefabPart *self) {
    (void)s;
    self->starts++;
}
static void PrefabPart_on_update(KlyScript *s, PrefabPart *self, float dt) {
    (void)s;
    (void)dt;
    self->ticks++;
    self->value++; /* instances change: new ones still start from the file */
}

#define PREFAB_SPAWNER_FIELDS(F)                  \
    F(uint64_t, prefab, KLY_ASSET_REF_OF("kprefab")) \
    F(uint64_t, first, KLY_NONE)                  \
    F(uint64_t, second, KLY_NONE)                 \
    F(bool, missing_is_zero, KLY_NONE)           \
    F(uint64_t, child, KLY_NONE)                  \
    F(uint64_t, path, KLY_NONE)                   \
    F(uint64_t, bad_path, KLY_NONE)               \
    F(uint32_t, children, KLY_NONE)               \
    F(uint64_t, in_children, KLY_NONE)            \
    F(uint64_t, in_children_glow, KLY_NONE)       \
    F(uint32_t, all_n, KLY_NONE)                  \
    F(uint64_t, all_hash, KLY_NONE)               \
    F(uint64_t, in_parent, KLY_NONE)              \
    F(uint64_t, parent_of_glow, KLY_NONE)         \
    F(uint64_t, root_of_light, KLY_NONE)          \
    F(uint64_t, root_of_extra, KLY_NONE)          \
    F(uint64_t, shelf_first, KLY_NONE)            \
    F(uint64_t, shelf_item, KLY_NONE)             \
    F(uint64_t, shelf_part, KLY_NONE)             \
    F(uint64_t, late_a, KLY_NONE)                 \
    F(uint64_t, late_b, KLY_NONE)                 \
    F(bool, late_last, KLY_NONE)
KLY_SCRIPT(PrefabSpawner, PREFAB_SPAWNER_FIELDS, on_update)

static void PrefabSpawner_on_update(KlyScript *s, PrefabSpawner *self, float dt) {
    (void)dt;
    if (s->tick == 3) {
        KlyEntity e = kly_spawn_prefab_path(s, "prefabs/pod.kprefab", kly_v3(4, 1, 4));
        self->first = e ? kly_guid(s, e) : 0;
        self->prefab = kly_asset_of(s, "prefabs/pod.kprefab");
        self->missing_is_zero = kly_spawn_prefab_path(s, "prefabs/none.kprefab", kly_v3(0, 0, 0)) == 0;
    }
    if (s->tick == 4) {
        KlyEntity e = kly_spawn_prefab(s, self->prefab, kly_v3(8, 1, 4));
        self->second = e ? kly_guid(s, e) : 0;
    }
    if (s->tick == 6) {
        KlyEntity root = kly_by_guid(s, self->first);
        self->child = kly_guid(s, kly_child(s, root, "pod_light"));
        self->path = kly_guid(s, kly_find_child(s, root, "glow/glow_extra"));
        self->bad_path = kly_guid(s, kly_find_child(s, root, "glow/nothing"));
        KlyEntity kids[8];
        self->children = kly_children(s, root, kids, 8);
        KlyEntity at = 0;
        kly_get_in_children_id(s, root, KLY_ID(PrefabPart), &at);
        self->in_children = kly_guid(s, at);
        KlyEntity glow = kly_child(s, root, "glow");
        kly_get_in_children_id(s, glow, KLY_ID(PrefabPart), &at);
        self->in_children_glow = kly_guid(s, at);
        KlyEntity all[8];
        self->all_n = kly_find_all_in_children(s, root, PrefabPart, all, 8);
        self->all_hash = 0; /* the order they came in */
        for (uint32_t i = 0; i < self->all_n && i < 8; i++) self->all_hash = kly_hash_combine(self->all_hash, kly_guid(s, all[i]));
        KlyEntity extra = kly_find_child(s, root, "glow/glow_extra");
        kly_get_in_parent_id(s, kly_parent(s, extra), KLY_ID(PrefabPart), &at);
        self->in_parent = kly_guid(s, at);
        self->parent_of_glow = kly_guid(s, kly_parent(s, glow));
        self->root_of_light = kly_guid(s, kly_prefab_root(s, kly_child(s, root, "pod_light")));
        self->root_of_extra = kly_guid(s, kly_prefab_root(s, extra));
        /* the shelf: children in sibling order, not GUID order, two named "item" */
        KlyEntity shelf = kly_find(s, "shelf");
        KlyEntity kids2[8];
        self->shelf_first = kly_children(s, shelf, kids2, 8) ? kly_guid(s, kids2[0]) : 0;
        self->shelf_item = kly_guid(s, kly_child(s, shelf, "item"));
        kly_get_in_children_id(s, shelf, KLY_ID(PrefabPart), &at);
        self->shelf_part = kly_guid(s, at);
    }
    if (s->tick == 7) { /* copies of a child: under the same parent, after the others, in spawn order */
        KlyEntity shelf = kly_find(s, "shelf");
        KlyEntity tool = kly_child(s, shelf, "tool");
        self->late_a = kly_guid(s, kly_spawn(s, tool, kly_v3(1, 0, 0)));
        self->late_b = kly_guid(s, kly_spawn(s, tool, kly_v3(2, 0, 0)));
    }
    if (s->tick == 8) {
        KlyEntity kids3[8];
        uint32_t n = kly_children(s, kly_find(s, "shelf"), kids3, 8);
        self->late_last = n == 5 && kly_guid(s, kids3[3]) == self->late_a && kly_guid(s, kids3[4]) == self->late_b;
    }
}
