/* Test scripts: prefabs spawned by a script. A PrefabSpawner spawns
 * prefabs/pod.kprefab by path in tick 3 and by GUID in tick 4 (two
 * instances), and keeps their roots' GUIDs. PrefabPart is in the prefab:
 * `buddy` points at another entity of it, `value` comes from the file,
 * and each part counts its ticks once started. */
#include "probe.h"

#define PREFAB_SPAWNER_FIELDS(F)                  \
    F(uint64_t, prefab, KLY_ASSET_REF_OF("kprefab")) \
    F(uint64_t, first, KLY_NONE)                  \
    F(uint64_t, second, KLY_NONE)                 \
    F(bool, missing_is_zero, KLY_NONE)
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
}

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
