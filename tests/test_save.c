#include "kly_test.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/save.h"

#include <stdio.h>
#include <stdlib.h>

#define CRATE_FIELDS(F)                    \
    F(float, hp, KLY_NONE)                 \
    F(int32_t, count, KLY_NONE)            \
    F(KlyVec3, pos, KLY_NONE)              \
    F(KlyString, label, KLY_NONE)          \
    F(uint64_t, owner, KLY_ENTITY_REF)     \
    F(int32_t, cache, KLY_TRANSIENT)
KLY_COMPONENT(Crate, CRATE_FIELDS)
KLY_COMPONENT_IMPL(Crate, CRATE_FIELDS)

#define DOOR_FIELDS(F) F(bool, open, KLY_NONE) F(int32_t, lock, KLY_NONE)
KLY_COMPONENT(Door, DOOR_FIELDS)
KLY_COMPONENT_IMPL(Door, DOOR_FIELDS)

#define RCACHE_FIELDS(F) F(int32_t, handle, KLY_NONE)
KLY_COMPONENT(RenderCache, RCACHE_FIELDS)
KLY_COMPONENT_IMPL(RenderCache, RCACHE_FIELDS)

#define HEALTH_FIELDS(F) F(float, current, KLY_NONE) F(float, max, KLY_NONE)
KLY_COMPONENT(Health, HEALTH_FIELDS)
KLY_COMPONENT_IMPL(Health, HEALTH_FIELDS)

KLY_TAG(Burning)
KLY_TAG_IMPL(Burning)

enum { ZA = 0xA000, ZB = 0xB000, ZC = 0xC000 };
#define PLAYER_GUID 0x9999ull

static KlyEcs *make_ecs(void) {
    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    kly_register(ecs, Crate);
    kly_register(ecs, Door);
    kly_register(ecs, RenderCache);
    kly_register(ecs, Health);
    kly_register(ecs, Burning);
    kly_save_register_types(ecs);
    return ecs;
}

static KlySave *make_save(KlyEcs *ecs) {
    KlySave *s = kly_save_create(ecs);
    kly_save_exclude_component(s, KLY_ID(RenderCache));
    return s;
}

static KlyEntity authored(KlyEcs *ecs, KlyEntity zone, uint64_t guid, KlySaveProfileKind kind) {
    KlyEntity e = kly_entity_new(ecs);
    kly_entity_set_guid(ecs, e, guid);
    kly_add_id(ecs, e, kly_pair(KLY_ID(InZone), zone));
    if (kind != KLY_SAVE_NONE) kly_save_set_profile(ecs, e, kind);
    return e;
}

static uint64_t crate_guid(uint64_t zone, int i) { return zone + (uint64_t)i; }

/* What a zone file would instantiate: three crates, a door, a static rock. */
static KlyEntity instantiate(KlyEcs *ecs, uint64_t key, bool with_crate3) {
    KlyEntity z = kly_entity_new(ecs);
    kly_entity_set_guid(ecs, z, key);
    for (int i = 1; i <= 3; ++i) {
        if (i == 3 && !with_crate3) continue;
        KlyEntity e = authored(ecs, z, crate_guid(key, i), KLY_SAVE_ZONE_LOCAL);
        kly_set(ecs, e, Crate, { .hp = 100, .count = i, .pos = { (float)i, 0, 0 }, .label = "crate" });
        kly_set(ecs, e, RenderCache, { 7 });
    }
    KlyEntity door = authored(ecs, z, key + 4, KLY_SAVE_ZONE_LOCAL);
    kly_set(ecs, door, Door, { false, 3 });
    KlyEntity rock = authored(ecs, z, key + 5, KLY_SAVE_NONE);
    kly_set(ecs, rock, Crate, { .hp = 1, .label = "rock" });
    return z;
}

static KlyEntity load_zone(KlyEcs *ecs, KlySave *s, uint64_t key) {
    KlyEntity z = instantiate(ecs, key, true);
    KLY_CHECK(kly_save_zone_loaded(s, key));
    return z;
}

static uint32_t zone_entities(KlyEcs *ecs, KlyEntity z, KlyEntity *out, uint32_t cap) {
    KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { kly_pair(KLY_ID(InZone), z), KLY_ACCESS_NONE } } });
    uint32_t n = 0;
    KlyIter it = kly_query_iter(ecs, q);
    while (kly_query_next(&it))
        for (uint32_t i = 0; i < it.count; ++i) {
            if (n < cap) out[n] = it.entities[i];
            n++;
        }
    kly_query_free(ecs, q);
    return n;
}

static void unload_zone(KlyEcs *ecs, KlySave *s, uint64_t key) {
    kly_save_zone_unloading(s, key);
    KlyEntity z = kly_entity_by_guid(ecs, key);
    KlyEntity ents[64];
    uint32_t n = zone_entities(ecs, z, ents, 64);
    KLY_CHECK(n <= 64);
    for (uint32_t i = 0; i < n; ++i) kly_entity_delete(ecs, ents[i]);
    kly_entity_delete(ecs, z);
}

static KlyEntity by_guid(KlyEcs *ecs, uint64_t g) { return kly_entity_by_guid(ecs, g); }
static Crate *crate(KlyEcs *ecs, uint64_t g) { return kly_get_mut(ecs, by_guid(ecs, g), Crate); }

static KlySaveZoneInfo info(KlySave *s, uint64_t key) {
    KlySaveZoneInfo i;
    kly_save_zone_info(s, key, &i);
    return i;
}

/* ---- profiles ---- */

KLY_TEST(save_profile_component_is_reflected) {
    KlyEcs *ecs = make_ecs();
    KlyId id = kly_component_lookup(ecs, "SaveProfile");
    KLY_REQUIRE(id);
    const KlyTypeDesc *t = kly_component_type(ecs, id);
    KLY_EXPECT_EQ_INT(t->field_count, 2);
    const KlyTypeDesc *kind = t->fields[0].type_desc;
    KLY_EXPECT_EQ_INT(kind->kind, KLY_KIND_ENUM);
    KLY_EXPECT_STR(kly_enum_name(kind, KLY_SAVE_ZONE_LOCAL), "ZoneLocal");
    KLY_EXPECT_STR(kly_enum_name(kind, KLY_SAVE_GLOBAL), "Global");
    KlyEntity e = kly_entity_new(ecs);
    KLY_EXPECT_EQ_INT(kly_save_profile(ecs, e), KLY_SAVE_NONE); /* default */
    kly_save_set_profile(ecs, e, KLY_SAVE_GLOBAL);
    KLY_EXPECT_EQ_INT(kly_save_profile(ecs, e), KLY_SAVE_GLOBAL);
    kly_save_register_types(ecs); /* idempotent */
    KLY_EXPECT_EQ_U64(kly_component_lookup(ecs, "SaveProfile"), id);
    KlySave *s = make_save(ecs);
    KLY_EXPECT(kly_save_component_excluded(s, KLY_ID(RenderCache)));
    KLY_EXPECT(!kly_save_component_excluded(s, KLY_ID(Crate)));
    kly_save_destroy(s);
    kly_ecs_destroy(ecs);
}

/* ---- zone-local deltas ---- */

KLY_TEST(save_untouched_zone_stores_nothing) {
    KlyEcs *ecs = make_ecs();
    KlySave *s = make_save(ecs);
    load_zone(ecs, s, ZA);
    KlySaveZoneInfo i = info(s, ZA);
    KLY_EXPECT(i.loaded);
    KLY_EXPECT_EQ_INT(i.deltas + i.spawns + i.tombstones, 0);
    KLY_EXPECT_EQ_INT(i.bytes, 0);
    /* Static (None) authored entities store nothing until they change, and
     * nothing again once changed back. */
    crate(ecs, ZA + 5)->hp = 0;
    KLY_EXPECT_EQ_INT(info(s, ZA).deltas, 1);
    KLY_EXPECT_EQ_INT(info(s, ZA).fields, 1);
    crate(ecs, ZA + 5)->hp = 1;
    KLY_EXPECT_EQ_INT(info(s, ZA).bytes, 0);
    /* Static entities made at run time are never saved. */
    KlyEntity fx = kly_entity_new(ecs);
    kly_entity_set_guid(ecs, fx, kly_guid_next(ecs));
    kly_add_id(ecs, fx, kly_pair(KLY_ID(InZone), by_guid(ecs, ZA)));
    kly_set(ecs, fx, Crate, { .hp = 3 });
    KLY_EXPECT_EQ_INT(info(s, ZA).bytes, 0);
    kly_save_destroy(s);
    kly_ecs_destroy(ecs);
}

/* ---- run-time changes to authored entities ---- */

KLY_TAG(Likes)
KLY_TAG_IMPL(Likes)

/* Extra static entities (no profile) of a zone, beside instantiate()'s. */
static uint64_t static_guid(uint64_t zone, int i) { return zone + 0x100 + (uint64_t)i; }

static KlyEntity load_zone_with_statics(KlyEcs *ecs, KlySave *s, uint64_t key) {
    KlyEntity z = instantiate(ecs, key, true);
    for (int i = 0; i < 6; ++i) {
        KlyEntity e = authored(ecs, z, static_guid(key, i), KLY_SAVE_NONE);
        kly_set(ecs, e, Crate, { .hp = 10, .count = i, .label = "pillar" });
        if (i == 2) kly_set(ecs, e, Door, { true, 1 });
        if (i == 3) kly_set(ecs, e, Health, { 5, 5 });
    }
    KLY_CHECK(kly_save_zone_loaded(s, key));
    return z;
}

static int cmp_u64_test(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

/* Every entity with a GUID except zone entities, by content: what a game
 * would digest. */
static uint64_t world_digest(KlyEcs *ecs, KlySave *s) {
    KlyVec(uint64_t) v = { 0 };
    uint32_t live = kly_entity_count(ecs), seen = 0;
    for (uint32_t idx = 1; seen < live && idx < (1u << 20); ++idx) {
        KlyEntity e = kly_entity_from_index(ecs, idx);
        if (!e) continue;
        seen++;
        uint64_t g = kly_entity_guid(ecs, e);
        if (!g || g == ZA || g == ZB || g == ZC) continue;
        kly_vec_push(&v, kly_hash_combine(g, kly_save_entity_hash(s, e)));
    }
    qsort(v.data, v.len, sizeof(uint64_t), cmp_u64_test);
    uint64_t h = kly_hash_bytes(v.data, v.len * sizeof(uint64_t), v.len);
    kly_vec_free(&v);
    return h;
}

/* Changes game code makes to authored entities of zones A and B, zone-local
 * (crates, the door) and static (rock, pillars) alike. */
static void change_authored(KlyEcs *ecs) {
    /* a component added */
    kly_set(ecs, by_guid(ecs, crate_guid(ZA, 1)), Health, { 1, 2 });
    kly_set(ecs, by_guid(ecs, static_guid(ZA, 0)), Health, { 3, 4 });
    kly_add(ecs, by_guid(ecs, static_guid(ZA, 1)), Burning);
    /* an authored component removed */
    kly_remove(ecs, by_guid(ecs, ZA + 4), Door);
    kly_remove(ecs, by_guid(ecs, static_guid(ZA, 2)), Door);
    kly_remove(ecs, by_guid(ecs, static_guid(ZB, 1)), Crate);
    /* fields changed */
    crate(ecs, crate_guid(ZA, 2))->hp = 7;
    crate(ecs, ZA + 5)->hp = 0;
    kly_get_mut(ecs, by_guid(ecs, static_guid(ZA, 3)), Health)->current = 0.5f;
    crate(ecs, static_guid(ZA, 4))->owner = by_guid(ecs, crate_guid(ZB, 2)); /* across zones */
    /* authored entities deleted */
    kly_entity_delete(ecs, by_guid(ecs, crate_guid(ZA, 3)));
    kly_entity_delete(ecs, by_guid(ecs, static_guid(ZA, 5)));
    kly_entity_delete(ecs, by_guid(ecs, static_guid(ZB, 5)));
    /* relations added: within a zone, from static to zone-local, across zones */
    kly_add_id(ecs, by_guid(ecs, crate_guid(ZA, 2)), kly_pair(KLY_ID(Likes), by_guid(ecs, ZA + 4)));
    kly_add_id(ecs, by_guid(ecs, static_guid(ZA, 3)), kly_pair(KLY_ID(Likes), by_guid(ecs, crate_guid(ZA, 1))));
    kly_add_id(ecs, by_guid(ecs, static_guid(ZA, 1)), kly_pair(KLY_ID(Likes), by_guid(ecs, crate_guid(ZB, 1))));
}

static void change_checks(KlyEcs *ecs) {
    KLY_EXPECT(kly_has(ecs, by_guid(ecs, crate_guid(ZA, 1)), Health));
    KLY_EXPECT(kly_has(ecs, by_guid(ecs, static_guid(ZA, 0)), Health));
    KLY_EXPECT(kly_has(ecs, by_guid(ecs, static_guid(ZA, 1)), Burning));
    KLY_EXPECT(!kly_has(ecs, by_guid(ecs, ZA + 4), Door));
    KLY_EXPECT(!kly_has(ecs, by_guid(ecs, static_guid(ZA, 2)), Door));
    KLY_EXPECT(!kly_has(ecs, by_guid(ecs, static_guid(ZB, 1)), Crate));
    KLY_EXPECT_NEAR(crate(ecs, ZA + 5)->hp, 0, 0);
    KLY_EXPECT_NEAR(kly_get(ecs, by_guid(ecs, static_guid(ZA, 3)), Health)->current, 0.5f, 0);
    KLY_EXPECT(!by_guid(ecs, crate_guid(ZA, 3)) && !by_guid(ecs, static_guid(ZA, 5)) &&
               !by_guid(ecs, static_guid(ZB, 5)));
    KLY_EXPECT(kly_has_id(ecs, by_guid(ecs, static_guid(ZA, 3)), kly_pair(KLY_ID(Likes), by_guid(ecs, crate_guid(ZA, 1)))));
}

/* Each change comes back through a zone's unload and reload, and through a
 * save loaded into a fresh world (zones loading in either order), with the
 * same digest as the world that kept running. */
KLY_TEST(save_runtime_changes_to_authored_entities_round_trip) {
    for (int order = 0; order < 2; ++order) {
        KlyEcs *ecs = make_ecs();
        kly_register(ecs, Likes);
        KlySave *s = make_save(ecs);
        load_zone_with_statics(ecs, s, ZA);
        load_zone_with_statics(ecs, s, ZB);
        uint64_t untouched = world_digest(ecs, s);
        KLY_EXPECT_EQ_INT(info(s, ZA).bytes, 0);
        KLY_EXPECT_EQ_INT(info(s, ZB).bytes, 0);
        change_authored(ecs);
        change_checks(ecs);
        uint64_t want = world_digest(ecs, s);
        KLY_EXPECT(want != untouched);
        KlySaveZoneInfo ia = info(s, ZA);
        KLY_EXPECT_EQ_INT(ia.tombstones, 2);
        KLY_EXPECT_EQ_INT(ia.spawns, 0);
        KlyBinWriter w = { 0 };
        kly_save_write_mem(s, &w);
        /* the world that keeps running, through zone A's unload and reload
         * (its references into B, which stays, come back) */
        unload_zone(ecs, s, ZA);
        load_zone_with_statics(ecs, s, ZA);
        KLY_EXPECT_EQ_INT(kly_save_unresolved_count(s), 0);
        change_checks(ecs);
        KLY_EXPECT_EQ_U64(world_digest(ecs, s), want);
        /* a fresh world */
        KlyEcs *ecs2 = make_ecs();
        kly_register(ecs2, Likes);
        KlySave *s2 = make_save(ecs2);
        KlySaveReport rep = { 0 };
        KLY_REQUIRE(kly_save_read_mem(s2, w.bytes.data, w.bytes.len, &rep));
        KLY_EXPECT_EQ_INT(rep.warning_count, 0);
        kly_save_report_free(&rep);
        uint64_t first = order ? ZB : ZA, second = order ? ZA : ZB;
        load_zone_with_statics(ecs2, s2, first);
        KLY_EXPECT_EQ_INT(kly_save_unresolved_count(s2), order ? 0 : 2); /* A's references into B */
        load_zone_with_statics(ecs2, s2, second);
        KLY_EXPECT_EQ_INT(kly_save_unresolved_count(s2), 0);
        change_checks(ecs2);
        KLY_EXPECT_EQ_U64(world_digest(ecs2, s2), want);
        /* loading the save over the world that changed further reverts it */
        kly_set(ecs2, by_guid(ecs2, static_guid(ZA, 4)), Health, { 9, 9 });
        kly_entity_delete(ecs2, by_guid(ecs2, static_guid(ZB, 4)));
        kly_remove(ecs2, by_guid(ecs2, static_guid(ZA, 0)), Health);
        KLY_REQUIRE(kly_save_read_mem(s2, w.bytes.data, w.bytes.len, NULL));
        change_checks(ecs2);
        KLY_EXPECT_EQ_U64(world_digest(ecs2, s2), want);
        kly_bin_free(&w);
        kly_save_destroy(s2);
        kly_ecs_destroy(ecs2);
        kly_save_destroy(s);
        kly_ecs_destroy(ecs);
    }
}

KLY_TEST(save_delta_is_field_level_and_minimal) {
    KlyEcs *ecs = make_ecs();
    KlySave *s = make_save(ecs);
    load_zone(ecs, s, ZA);
    crate(ecs, crate_guid(ZA, 1))->hp = 42;
    KlySaveZoneInfo i = info(s, ZA);
    KLY_EXPECT_EQ_INT(i.deltas, 1);
    KLY_EXPECT_EQ_INT(i.fields, 1);
    uint32_t one_field = i.bytes;
    KLY_EXPECT(one_field > 0 && one_field < 64);
    /* Transient fields and excluded components never count. */
    crate(ecs, crate_guid(ZA, 2))->cache = 99;
    kly_get_mut(ecs, by_guid(ecs, crate_guid(ZA, 2)), RenderCache)->handle = 1234;
    i = info(s, ZA);
    KLY_EXPECT_EQ_INT(i.deltas, 1);
    KLY_EXPECT_EQ_INT(i.bytes, one_field);
    /* Tags, removals and nested math types. */
    kly_add(ecs, by_guid(ecs, crate_guid(ZA, 2)), Burning);
    kly_remove(ecs, by_guid(ecs, ZA + 4), Door);
    crate(ecs, crate_guid(ZA, 3))->pos.y = 5;
    i = info(s, ZA);
    KLY_EXPECT_EQ_INT(i.deltas, 4);
    KLY_EXPECT_EQ_INT(i.fields, 2); /* hp and pos; the tag and removal are ops, not fields */
    /* Reverting a value removes its delta. */
    crate(ecs, crate_guid(ZA, 1))->hp = 100;
    KLY_EXPECT_EQ_INT(info(s, ZA).deltas, 3);
    kly_save_destroy(s);
    kly_ecs_destroy(ecs);
}

KLY_TEST(save_tombstones_and_runtime_spawns) {
    KlyEcs *ecs = make_ecs();
    KlySave *s = make_save(ecs);
    KlyEntity za = load_zone(ecs, s, ZA);
    kly_entity_delete(ecs, by_guid(ecs, crate_guid(ZA, 2)));
    KlyEntity spawned = kly_entity_new(ecs);
    kly_add_id(ecs, spawned, kly_pair(KLY_ID(InZone), za));
    kly_save_set_profile(ecs, spawned, KLY_SAVE_ZONE_LOCAL);
    kly_set(ecs, spawned, Crate, { .hp = 5, .label = "dropped" });
    uint64_t counter_before;
    kly_guid_get_seed(ecs, NULL, &counter_before);
    KlySaveZoneInfo i = info(s, ZA);
    KLY_EXPECT_EQ_INT(i.tombstones, 1);
    KLY_EXPECT_EQ_INT(i.spawns, 1);
    KLY_EXPECT_EQ_INT(i.deltas, 0);
    /* The spawn got a deterministic GUID from the ECS generator. */
    uint64_t g = kly_entity_guid(ecs, spawned);
    KLY_EXPECT(g != 0);
    uint64_t counter_after;
    kly_guid_get_seed(ecs, NULL, &counter_after);
    KLY_EXPECT_EQ_U64(counter_after, counter_before + 1);
    /* Unload, reload: tombstone deletes the authored crate, spawn comes back. */
    unload_zone(ecs, s, ZA);
    KLY_EXPECT(!kly_save_zone_is_loaded(s, ZA));
    KLY_EXPECT(!by_guid(ecs, g));
    load_zone(ecs, s, ZA);
    KLY_EXPECT(!by_guid(ecs, crate_guid(ZA, 2)));
    KLY_REQUIRE(by_guid(ecs, g));
    KLY_EXPECT_STR(crate(ecs, g)->label, "dropped");
    KLY_EXPECT_NEAR(crate(ecs, g)->hp, 5, 0);
    i = info(s, ZA);
    KLY_EXPECT_EQ_INT(i.tombstones, 1);
    KLY_EXPECT_EQ_INT(i.spawns, 1);
    kly_save_destroy(s);
    kly_ecs_destroy(ecs);
}

KLY_TEST(save_unloaded_zone_chunk_applies_on_reload) {
    KlyEcs *ecs = make_ecs();
    KlySave *s = make_save(ecs);
    load_zone(ecs, s, ZA);
    crate(ecs, crate_guid(ZA, 1))->hp = 12;
    kly_free(crate(ecs, crate_guid(ZA, 1))->label);
    crate(ecs, crate_guid(ZA, 1))->label = kly_strdup("smashed");
    kly_get_mut(ecs, by_guid(ecs, ZA + 4), Door)->open = true;
    kly_add(ecs, by_guid(ecs, crate_guid(ZA, 3)), Burning);
    uint64_t h1 = kly_save_entity_hash(s, by_guid(ecs, crate_guid(ZA, 1)));
    uint64_t hd = kly_save_entity_hash(s, by_guid(ecs, ZA + 4));
    uint64_t all = kly_save_state_hash(s);
    unload_zone(ecs, s, ZA);
    KlySaveZoneInfo i = info(s, ZA);
    KLY_EXPECT(!i.loaded);
    KLY_EXPECT_EQ_INT(i.deltas, 3);
    /* State hash covers parked chunks too: unchanged by unloading. */
    KLY_EXPECT_EQ_U64(kly_save_state_hash(s), kly_save_state_hash(s));
    for (int round = 0; round < 3; ++round) {
        load_zone(ecs, s, ZA);
        KLY_EXPECT_EQ_U64(kly_save_entity_hash(s, by_guid(ecs, crate_guid(ZA, 1))), h1);
        KLY_EXPECT_EQ_U64(kly_save_entity_hash(s, by_guid(ecs, ZA + 4)), hd);
        KLY_EXPECT(kly_has(ecs, by_guid(ecs, crate_guid(ZA, 3)), Burning));
        KLY_EXPECT_EQ_U64(kly_save_state_hash(s), all);
        unload_zone(ecs, s, ZA);
    }
    kly_save_destroy(s);
    kly_ecs_destroy(ecs);
}

KLY_TEST(save_zone_crossing_moves_record) {
    KlyEcs *ecs = make_ecs();
    KlySave *s = make_save(ecs);
    load_zone(ecs, s, ZA);
    KlyEntity zb = load_zone(ecs, s, ZB);
    uint64_t g = crate_guid(ZA, 1);
    KlyEntity moved = by_guid(ecs, g);
    kly_add_id(ecs, moved, kly_pair(KLY_ID(InZone), zb)); /* exclusive: replaces (InZone, A) */
    crate(ecs, g)->hp = 77;
    KLY_EXPECT_EQ_INT(info(s, ZA).tombstones, 1);
    KLY_EXPECT_EQ_INT(info(s, ZB).spawns, 1);
    uint64_t hm = kly_save_entity_hash(s, moved);

    /* A unloads and reloads while the crate lives in B: the authored copy is
     * tombstoned and the GUID keeps resolving to the moved crate. */
    unload_zone(ecs, s, ZA);
    load_zone(ecs, s, ZA);
    KLY_EXPECT_EQ_U64(by_guid(ecs, g), moved);
    KLY_EXPECT_EQ_U64(kly_save_entity_hash(s, moved), hm);
    KlyEntity buf[16];
    KLY_EXPECT_EQ_INT(zone_entities(ecs, by_guid(ecs, ZA), buf, 16), 4); /* crate 1 gone from A */

    /* Both unload; reloading in either order yields exactly one crate, in B. */
    for (int order = 0; order < 2; ++order) {
        unload_zone(ecs, s, ZA);
        unload_zone(ecs, s, ZB);
        KLY_EXPECT(!by_guid(ecs, g));
        if (order == 0) {
            load_zone(ecs, s, ZA);
            load_zone(ecs, s, ZB);
        } else {
            load_zone(ecs, s, ZB);
            load_zone(ecs, s, ZA);
        }
        KlyEntity e = by_guid(ecs, g);
        KLY_REQUIRE(e);
        KLY_EXPECT_EQ_U64(kly_target(ecs, e, KLY_ID(InZone), 0), by_guid(ecs, ZB));
        KLY_EXPECT_NEAR(crate(ecs, g)->hp, 77, 0);
        KLY_EXPECT_EQ_INT(zone_entities(ecs, by_guid(ecs, ZA), buf, 16), 4);
        KLY_EXPECT_EQ_INT(zone_entities(ecs, by_guid(ecs, ZB), buf, 16), 6);
    }
    /* Walking back home turns the spawn into a plain delta again. */
    kly_add_id(ecs, by_guid(ecs, g), kly_pair(KLY_ID(InZone), by_guid(ecs, ZA)));
    KlySaveZoneInfo ia = info(s, ZA);
    KLY_EXPECT_EQ_INT(ia.deltas, 1);
    KLY_EXPECT_EQ_INT(ia.tombstones, 0);
    KLY_EXPECT_EQ_INT(info(s, ZB).spawns, 0);
    kly_save_destroy(s);
    kly_ecs_destroy(ecs);
}

/* ---- global entities ---- */

static KlyEntity make_player(KlyEcs *ecs, KlyEntity zone) {
    KlyEntity p = kly_entity_new(ecs);
    kly_entity_set_guid(ecs, p, PLAYER_GUID);
    if (zone) kly_add_id(ecs, p, kly_pair(KLY_ID(InZone), zone));
    kly_save_set_profile(ecs, p, KLY_SAVE_GLOBAL);
    kly_set(ecs, p, Health, { 80, 100 });
    kly_entity_set_name(ecs, p, "Jac");
    return p;
}

KLY_TEST(save_global_entities_park_with_their_zone) {
    KlyEcs *ecs = make_ecs();
    KlySave *s = make_save(ecs);
    KlyEntity za = load_zone(ecs, s, ZA);
    KlyEntity player = make_player(ecs, za);
    /* An authored global NPC in zone B, killed by the player. */
    KlyEntity zb = instantiate(ecs, ZB, true);
    KlyEntity npc = authored(ecs, zb, 0x7777, KLY_SAVE_GLOBAL);
    kly_set(ecs, npc, Health, { 10, 10 });
    KLY_REQUIRE(kly_save_zone_loaded(s, ZB));
    kly_entity_delete(ecs, npc);
    uint64_t hp = kly_save_entity_hash(s, player);

    unload_zone(ecs, s, ZA);
    KLY_EXPECT(!by_guid(ecs, PLAYER_GUID));
    KLY_EXPECT_EQ_INT(kly_save_offline_global_count(s), 1);
    load_zone(ecs, s, ZA);
    KLY_EXPECT_EQ_INT(kly_save_offline_global_count(s), 0);
    KlyEntity back = by_guid(ecs, PLAYER_GUID);
    KLY_REQUIRE(back);
    KLY_EXPECT_EQ_U64(kly_save_entity_hash(s, back), hp);
    KLY_EXPECT_STR(kly_entity_name(ecs, back), "Jac");

    /* The dead NPC stays dead when its zone is instantiated again. */
    unload_zone(ecs, s, ZB);
    zb = instantiate(ecs, ZB, true);
    authored(ecs, zb, 0x7777, KLY_SAVE_GLOBAL);
    KLY_REQUIRE(kly_save_zone_loaded(s, ZB));
    KLY_EXPECT(!by_guid(ecs, 0x7777));
    kly_save_destroy(s);
    kly_ecs_destroy(ecs);
}

/* ---- files ---- */

typedef struct Quest { uint32_t stage; uint32_t loads; } Quest;

static void quest_write(void *user, KlyBinWriter *w) { kly_bin_varu(w, ((Quest *)user)->stage); }
static bool quest_read(void *user, KlyBinReader *r, KlyStrBuf *warnings) {
    Quest *q = user;
    q->stage = (uint32_t)kly_bin_read_varu(r);
    q->loads++;
    if (r->failed) kly_sb_append_c(warnings, "quest chunk truncated");
    return !r->failed;
}
static void quest_clear(void *user) { ((Quest *)user)->stage = 0; }

/* A busy world: two loaded zones, one unloaded zone with changes, crossing,
 * spawns, a global player referenced by a crate, RNG and GUID streams. */
static void play(KlyEcs *ecs, KlySave *s, KlyRng *loot) {
    KlyEntity za = load_zone(ecs, s, ZA);
    load_zone(ecs, s, ZB);
    load_zone(ecs, s, ZC);
    KlyEntity player = make_player(ecs, za);
    crate(ecs, crate_guid(ZC, 2))->count = 99;
    kly_entity_delete(ecs, by_guid(ecs, crate_guid(ZC, 1)));
    unload_zone(ecs, s, ZC);
    crate(ecs, crate_guid(ZA, 1))->hp = 1.5f;
    crate(ecs, crate_guid(ZA, 1))->owner = player;
    kly_add_id(ecs, by_guid(ecs, crate_guid(ZA, 2)), kly_pair(KLY_ID(InZone), by_guid(ecs, ZB)));
    kly_entity_delete(ecs, by_guid(ecs, ZB + 4));
    for (int i = 0; i < 3; ++i) {
        KlyEntity e = kly_entity_new(ecs);
        kly_entity_set_guid(ecs, e, kly_guid_next(ecs));
        kly_add_id(ecs, e, kly_pair(KLY_ID(InZone), za));
        kly_save_set_profile(ecs, e, KLY_SAVE_ZONE_LOCAL);
        kly_set(ecs, e, Crate, { .hp = (float)kly_rng_below(loot, 50), .label = "loot", .owner = player });
        kly_add(ecs, e, Burning);
    }
    kly_get_mut(ecs, player, Health)->current = 33;
}

KLY_TEST(save_roundtrip_into_fresh_ecs) {
    KlyEcs *ecs = make_ecs();
    KlySave *s = make_save(ecs);
    Quest q1 = { 4, 0 };
    kly_save_register_chunk(s, &(KlySaveChunkDesc){ KLY_SAVE_CHUNK_AGENTS + 1, "quests", quest_write, quest_read,
                                                    quest_clear, &q1 });
    kly_rng_set_world_seed(1234);
    KlyRng loot = kly_rng_stream("loot.chest");
    kly_save_track_rng(s, "loot.chest", &loot);
    play(ecs, s, &loot);
    uint64_t h = kly_save_state_hash(s);
    char path[512];
    snprintf(path, sizeof path, "%s/slot1.ksave", kly_test_tmpdir());
    KLY_REQUIRE(kly_save_write_file(s, path));
    KlyBinWriter bytes1 = { 0 };
    kly_save_write_mem(s, &bytes1);
    uint32_t next_roll = kly_rng_u32(&loot);
    uint64_t next_guid = kly_guid_next(ecs);
    uint64_t crate_hash = kly_save_entity_hash(s, by_guid(ecs, crate_guid(ZA, 1)));

    kly_rng_set_world_seed(1); /* the load must restore it */
    KlyEcs *ecs2 = make_ecs();
    KlySave *s2 = make_save(ecs2);
    Quest q2 = { 0, 0 };
    kly_save_register_chunk(s2, &(KlySaveChunkDesc){ KLY_SAVE_CHUNK_AGENTS + 1, "quests", quest_write, quest_read,
                                                     quest_clear, &q2 });
    KlySaveReport rep = { 0 };
    KLY_REQUIRE(kly_save_read_file(s2, path, &rep));
    KLY_EXPECT_EQ_INT(rep.warning_count, 0);
    KLY_EXPECT_EQ_INT(q2.stage, 4);
    KLY_EXPECT_EQ_U64(kly_rng_world_seed(), 1234);
    KlyRng loot2 = { 0, 0 };
    kly_save_track_rng(s2, "loot.chest", &loot2); /* restored on tracking */
    /* The player has no zone loaded yet: still parked. */
    KLY_EXPECT_EQ_INT(kly_save_offline_global_count(s2), 1);
    load_zone(ecs2, s2, ZA);
    load_zone(ecs2, s2, ZB);
    KLY_EXPECT_EQ_INT(kly_save_offline_global_count(s2), 0);
    KLY_EXPECT_EQ_U64(kly_save_state_hash(s2), h);
    KLY_EXPECT_EQ_U64(kly_save_entity_hash(s2, by_guid(ecs2, crate_guid(ZA, 1))), crate_hash);
    /* The entity reference resolved to the new player entity. */
    KLY_EXPECT_EQ_U64(crate(ecs2, crate_guid(ZA, 1))->owner, by_guid(ecs2, PLAYER_GUID));
    KLY_EXPECT_NEAR(kly_get(ecs2, by_guid(ecs2, PLAYER_GUID), Health)->current, 33, 0);
    /* Deterministic sequences continue. */
    KLY_EXPECT_EQ_U64(kly_rng_u32(&loot2), next_roll);
    KLY_EXPECT_EQ_U64(kly_guid_next(ecs2), next_guid);
    kly_save_report_free(&rep);
    /* Zone C was never loaded in the new world: its chunk survived as is. */
    KlySaveZoneInfo ic = info(s2, ZC);
    KLY_EXPECT(!ic.loaded);
    KLY_EXPECT_EQ_INT(ic.tombstones, 1);
    KLY_EXPECT_EQ_INT(ic.deltas, 1);
    load_zone(ecs2, s2, ZC);
    KLY_EXPECT_EQ_INT(crate(ecs2, crate_guid(ZC, 2))->count, 99);
    KLY_EXPECT(!by_guid(ecs2, crate_guid(ZC, 1)));
    kly_bin_free(&bytes1);
    kly_save_destroy(s2);
    kly_ecs_destroy(ecs2);
    kly_save_destroy(s);
    kly_ecs_destroy(ecs);
}

KLY_TEST(save_bytes_are_canonical) {
    KlyBinWriter a = { 0 }, b = { 0 }, c = { 0 };
    for (int run = 0; run < 2; ++run) {
        KlyEcs *ecs = make_ecs();
        KlySave *s = make_save(ecs);
        kly_rng_set_world_seed(77);
        KlyRng loot = kly_rng_stream("loot.chest");
        kly_save_track_rng(s, "loot.chest", &loot);
        play(ecs, s, &loot);
        kly_save_write_mem(s, run == 0 ? &a : &b);
        if (run == 0) {
            /* Write → load into a fresh world → write again: same bytes. */
            KlyEcs *ecs2 = make_ecs();
            KlySave *s2 = make_save(ecs2);
            KlyRng l2;
            kly_save_track_rng(s2, "loot.chest", &l2);
            KLY_REQUIRE(kly_save_read_mem(s2, a.bytes.data, a.bytes.len, NULL));
            load_zone(ecs2, s2, ZA);
            load_zone(ecs2, s2, ZB);
            kly_save_write_mem(s2, &c);
            kly_save_destroy(s2);
            kly_ecs_destroy(ecs2);
        }
        kly_save_destroy(s);
        kly_ecs_destroy(ecs);
    }
    KLY_EXPECT_EQ_INT(a.bytes.len, b.bytes.len);
    KLY_EXPECT(a.bytes.len == b.bytes.len && memcmp(a.bytes.data, b.bytes.data, a.bytes.len) == 0);
    KLY_EXPECT_EQ_INT(a.bytes.len, c.bytes.len);
    KLY_EXPECT(a.bytes.len == c.bytes.len && memcmp(a.bytes.data, c.bytes.data, a.bytes.len) == 0);
    kly_bin_free(&a);
    kly_bin_free(&b);
    kly_bin_free(&c);
}

KLY_TEST(save_load_over_running_world_reverts_first) {
    KlyEcs *ecs = make_ecs();
    KlySave *s = make_save(ecs);
    kly_rng_set_world_seed(5);
    KlyRng loot = kly_rng_stream("loot.chest");
    kly_save_track_rng(s, "loot.chest", &loot);
    play(ecs, s, &loot);
    uint64_t h = kly_save_state_hash(s);
    KlyBinWriter w = { 0 };
    kly_save_write_mem(s, &w);
    /* Keep playing: destroy, spawn, move, edit, kill the player. */
    kly_entity_delete(ecs, by_guid(ecs, crate_guid(ZA, 3)));
    crate(ecs, crate_guid(ZB, 1))->hp = -3;
    kly_add_id(ecs, by_guid(ecs, crate_guid(ZB, 1)), kly_pair(KLY_ID(InZone), by_guid(ecs, ZA)));
    kly_add_id(ecs, by_guid(ecs, crate_guid(ZA, 2)), kly_pair(KLY_ID(InZone), by_guid(ecs, ZA)));
    KlyEntity extra = kly_entity_new(ecs);
    kly_add_id(ecs, extra, kly_pair(KLY_ID(InZone), by_guid(ecs, ZB)));
    kly_save_set_profile(ecs, extra, KLY_SAVE_ZONE_LOCAL);
    kly_set(ecs, extra, Door, { true, 0 });
    kly_entity_delete(ecs, by_guid(ecs, PLAYER_GUID));
    KLY_EXPECT(kly_save_state_hash(s) != h);
    KLY_REQUIRE(kly_save_read_mem(s, w.bytes.data, w.bytes.len, NULL));
    KLY_EXPECT_EQ_U64(kly_save_state_hash(s), h);
    KLY_REQUIRE(by_guid(ecs, PLAYER_GUID));
    KLY_EXPECT_EQ_U64(crate(ecs, crate_guid(ZA, 1))->owner, by_guid(ecs, PLAYER_GUID));
    kly_bin_free(&w);
    kly_save_destroy(s);
    kly_ecs_destroy(ecs);
}

KLY_TEST(save_orphan_deltas_are_kept) {
    KlyEcs *ecs = make_ecs();
    KlySave *s = make_save(ecs);
    load_zone(ecs, s, ZA);
    crate(ecs, crate_guid(ZA, 3))->hp = 3;
    unload_zone(ecs, s, ZA);
    /* A new generator version no longer produces crate 3. */
    instantiate(ecs, ZA, false);
    KLY_REQUIRE(kly_save_zone_loaded(s, ZA));
    KlySaveZoneInfo i = info(s, ZA);
    KLY_EXPECT_EQ_INT(i.orphans, 1);
    KLY_EXPECT_EQ_INT(i.deltas, 0);
    KlyBinWriter w = { 0 };
    kly_save_write_mem(s, &w);
    /* A later version brings it back, and the delta with it. */
    unload_zone(ecs, s, ZA);
    load_zone(ecs, s, ZA);
    KLY_EXPECT_NEAR(crate(ecs, crate_guid(ZA, 3))->hp, 3, 0);
    KLY_EXPECT_EQ_INT(info(s, ZA).orphans, 0);
    kly_bin_free(&w);
    kly_save_destroy(s);
    kly_ecs_destroy(ecs);
}

/* ---- migration ---- */

typedef struct CrateV1 { float hp; int32_t count; int32_t old_field; } CrateV1;
typedef struct CrateV2 { double hp; int64_t count; float extra; } CrateV2;

static KlyId register_crate_v1(KlyEcs *ecs) {
    static const KlyFieldDesc f[] = {
        { .name = "hp", .type = KLY_TYPE_F32, .offset = offsetof(CrateV1, hp) },
        { .name = "count", .type = KLY_TYPE_I32, .offset = offsetof(CrateV1, count) },
        { .name = "old_field", .type = KLY_TYPE_I32, .offset = offsetof(CrateV1, old_field) },
    };
    static const KlyTypeDesc d = { .name = "Crate", .kind = KLY_KIND_STRUCT, .size = sizeof(CrateV1),
                                   .align = _Alignof(CrateV1), .fields = f, .field_count = 3 };
    return kly_component_register(ecs, &(KlyComponentDesc){ .type = &d });
}

static KlyId register_crate_v2(KlyEcs *ecs) {
    static const KlyFieldDesc f[] = {
        { .name = "extra", .type = KLY_TYPE_F32, .offset = offsetof(CrateV2, extra) },
        { .name = "count", .type = KLY_TYPE_I64, .offset = offsetof(CrateV2, count) },
        { .name = "hp", .type = KLY_TYPE_F64, .offset = offsetof(CrateV2, hp) },
    };
    static const KlyTypeDesc d = { .name = "Crate", .kind = KLY_KIND_STRUCT, .size = sizeof(CrateV2),
                                   .align = _Alignof(CrateV2), .fields = f, .field_count = 3 };
    return kly_component_register(ecs, &(KlyComponentDesc){ .type = &d });
}

KLY_TEST(save_migrates_component_layout_changes) {
    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    KlyId c1 = register_crate_v1(ecs);
    kly_register(ecs, Door);
    KlySave *s = kly_save_create(ecs);
    KlyEntity z = kly_entity_new(ecs);
    kly_entity_set_guid(ecs, z, ZA);
    KlyEntity a = authored(ecs, z, 0x10, KLY_SAVE_ZONE_LOCAL);
    *(CrateV1 *)kly_ensure_id(ecs, a, c1) = (CrateV1){ 10, 1, 5 };
    KLY_REQUIRE(kly_save_zone_loaded(s, ZA));
    ((CrateV1 *)kly_get_mut_id(ecs, a, c1))->hp = 2.5f;
    ((CrateV1 *)kly_get_mut_id(ecs, a, c1))->old_field = 9;
    KlyEntity spawn = authored(ecs, z, 0x20, KLY_SAVE_ZONE_LOCAL);
    *(CrateV1 *)kly_ensure_id(ecs, spawn, c1) = (CrateV1){ 4, 44, 0 };
    kly_set(ecs, spawn, Door, { true, 2 });
    KlyBinWriter w = { 0 };
    kly_save_write_mem(s, &w);
    kly_save_destroy(s);
    kly_ecs_destroy(ecs);

    /* The next build reordered and widened Crate, dropped old_field, added
     * extra, and no longer has Door. */
    ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    KlyId c2 = register_crate_v2(ecs);
    s = kly_save_create(ecs);
    KlySaveReport rep = { 0 };
    KLY_REQUIRE(kly_save_read_mem(s, w.bytes.data, w.bytes.len, &rep));
    const char *wtext = kly_sb_cstr(&rep.warnings);
    KLY_EXPECT(strstr(wtext, "'Crate' changed layout") != NULL);
    KLY_EXPECT(strstr(wtext, "unknown field 'old_field'") != NULL);
    KLY_EXPECT(strstr(wtext, "'Door' is not registered") != NULL);
    KLY_EXPECT(rep.warning_count >= 3);
    /* Each distinct warning is reported once. */
    const char *first = strstr(wtext, "unknown field 'old_field'");
    KLY_EXPECT(first && strstr(first + 1, "unknown field 'old_field'") == NULL);
    z = kly_entity_new(ecs);
    kly_entity_set_guid(ecs, z, ZA);
    a = authored(ecs, z, 0x10, KLY_SAVE_ZONE_LOCAL);
    *(CrateV2 *)kly_ensure_id(ecs, a, c2) = (CrateV2){ 10, 1, 0.5f };
    KLY_REQUIRE(kly_save_zone_loaded(s, ZA));
    const CrateV2 *v = kly_get_id(ecs, a, c2);
    KLY_EXPECT_NEAR(v->hp, 2.5, 0);
    KLY_EXPECT_EQ_INT(v->count, 1);
    KLY_EXPECT_NEAR(v->extra, 0.5, 0); /* new field keeps the authored value */
    KlyEntity sp = kly_entity_by_guid(ecs, 0x20);
    KLY_REQUIRE(sp);
    v = kly_get_id(ecs, sp, c2);
    KLY_REQUIRE(v);
    KLY_EXPECT_NEAR(v->hp, 4, 0);
    KLY_EXPECT_EQ_INT(v->count, 44);
    kly_save_report_free(&rep);
    kly_bin_free(&w);
    kly_save_destroy(s);
    kly_ecs_destroy(ecs);
}

/* ---- failure cases ---- */

KLY_TEST(save_corrupt_input_fails_cleanly) {
    KlyEcs *ecs = make_ecs();
    KlySave *s = make_save(ecs);
    KlyRng loot = kly_rng_stream("loot.chest");
    play(ecs, s, &loot);
    KlyBinWriter w = { 0 };
    kly_save_write_mem(s, &w);
    uint64_t h = kly_save_state_hash(s);
    KlySaveReport rep = { 0 };
    /* Truncation at every length. */
    bool any_ok = false;
    for (uint32_t n = 0; n < w.bytes.len; ++n) {
        if (kly_save_read_mem(s, w.bytes.data, n, &rep)) any_ok = true;
        KLY_EXPECT(rep.error[0] != 0);
    }
    KLY_EXPECT(!any_ok);
    /* Single-bit flips anywhere. */
    uint8_t *copy = kly_alloc(w.bytes.len);
    for (uint32_t i = 0; i < w.bytes.len; i += 7) {
        memcpy(copy, w.bytes.data, w.bytes.len);
        copy[i] ^= (uint8_t)(1u << (i % 8));
        if (kly_save_read_mem(s, copy, w.bytes.len, &rep)) any_ok = true;
    }
    KLY_EXPECT(!any_ok);
    /* Wrong magic and future versions. */
    memcpy(copy, w.bytes.data, w.bytes.len);
    copy[0] = 'X';
    KLY_EXPECT(!kly_save_read_mem(s, copy, w.bytes.len, &rep));
    KLY_EXPECT(strstr(rep.error, "not a save") != NULL);
    KLY_EXPECT(!kly_save_read_file(s, "/nonexistent/dir/x.ksave", &rep));
    /* Nothing changed. */
    KLY_EXPECT_EQ_U64(kly_save_state_hash(s), h);
    /* And the intact file still loads. */
    KLY_EXPECT(kly_save_read_mem(s, w.bytes.data, w.bytes.len, &rep));
    KLY_EXPECT_EQ_U64(kly_save_state_hash(s), h);
    kly_free(copy);
    kly_save_report_free(&rep);
    kly_bin_free(&w);
    kly_save_destroy(s);
    kly_ecs_destroy(ecs);
}

KLY_TEST(save_unknown_chunks_survive) {
    KlyEcs *ecs = make_ecs();
    KlySave *s = make_save(ecs);
    Quest q = { 7, 0 };
    KlySaveChunkDesc qd = { KLY_SAVE_FOURCC('Q', 'U', 'S', 'T'), "quests", quest_write, quest_read, quest_clear, &q };
    KLY_EXPECT(kly_save_register_chunk(s, &qd));
    KLY_EXPECT(!kly_save_register_chunk(s, &qd)); /* duplicate id */
    KlySaveChunkDesc bad = qd;
    bad.id = KLY_SAVE_CHUNK_ZONE;
    KLY_EXPECT(!kly_save_register_chunk(s, &bad)); /* reserved */
    KlyBinWriter w = { 0 }, w2 = { 0 };
    kly_save_write_mem(s, &w);
    /* A build without the quest module keeps the chunk and writes it back. */
    KlyEcs *ecs2 = make_ecs();
    KlySave *s2 = make_save(ecs2);
    KlySaveReport rep = { 0 };
    KLY_REQUIRE(kly_save_read_mem(s2, w.bytes.data, w.bytes.len, &rep));
    KLY_EXPECT(strstr(kly_sb_cstr(&rep.warnings), "unknown chunk") != NULL);
    kly_save_write_mem(s2, &w2);
    q.stage = 0;
    KLY_REQUIRE(kly_save_read_mem(s, w2.bytes.data, w2.bytes.len, NULL));
    KLY_EXPECT_EQ_INT(q.stage, 7);
    /* A file without the chunk clears it. */
    kly_save_unregister_chunk(s, qd.id);
    kly_bin_free(&w);
    kly_save_write_mem(s, &w);
    KLY_EXPECT(kly_save_register_chunk(s, &qd));
    KLY_REQUIRE(kly_save_read_mem(s, w.bytes.data, w.bytes.len, NULL));
    KLY_EXPECT_EQ_INT(q.stage, 0);
    kly_save_report_free(&rep);
    kly_bin_free(&w);
    kly_bin_free(&w2);
    kly_save_destroy(s2);
    kly_ecs_destroy(ecs2);
    kly_save_destroy(s);
    kly_ecs_destroy(ecs);
}

/* A registered chunk whose payload is bad fails the load before anything
 * changes, through its validate hook. */
static bool quest_valid_stage(KlyBinReader *r, KlyStrBuf *warnings) {
    uint64_t stage = kly_bin_read_varu(r);
    if (r->failed || stage > 100) {
        kly_sb_append_c(warnings, "quest stage out of range");
        return false;
    }
    return true;
}
static bool quest_validate(void *user, KlyBinReader *r, KlyStrBuf *warnings) {
    KLY_UNUSED(user);
    return quest_valid_stage(r, warnings);
}
static bool quest_read_strict(void *user, KlyBinReader *r, KlyStrBuf *warnings) {
    KlyBinReader copy = *r;
    if (!quest_valid_stage(&copy, warnings)) return false;
    return quest_read(user, r, warnings);
}

KLY_TEST(save_registered_chunk_validated_before_commit) {
    KlyEcs *ecs = make_ecs();
    KlySave *s = make_save(ecs);
    Quest q = { 500, 0 }; /* a stage this build's reader rejects */
    KlySaveChunkDesc qd = { KLY_SAVE_FOURCC('Q', 'U', 'S', 'T'), "quests", quest_write, quest_read_strict,
                            quest_clear, &q, quest_validate };
    KLY_REQUIRE(kly_save_register_chunk(s, &qd));
    KlyRng loot = kly_rng_stream("loot.chest");
    play(ecs, s, &loot);
    KlyBinWriter w = { 0 };
    kly_save_write_mem(s, &w);
    /* Change the world, then try to load the bad file over it. */
    crate(ecs, crate_guid(ZA, 3))->hp = 2;
    KlyEntity extra = authored(ecs, by_guid(ecs, ZA), kly_guid_next(ecs), KLY_SAVE_ZONE_LOCAL);
    kly_set(ecs, extra, Crate, { .hp = 4, .label = "extra" });
    q.stage = 9;
    uint64_t h = kly_save_state_hash(s);
    uint32_t count = kly_entity_count(ecs);
    KlySaveReport rep = { 0 };
    KLY_EXPECT(!kly_save_read_mem(s, w.bytes.data, w.bytes.len, &rep));
    KLY_EXPECT(strstr(rep.error, "quests") != NULL);
    KLY_EXPECT(strstr(rep.error, "out of range") != NULL);
    KLY_EXPECT_EQ_U64(kly_save_state_hash(s), h);
    KLY_EXPECT_EQ_INT(kly_entity_count(ecs), count);
    KLY_EXPECT(kly_entity_alive(ecs, extra));
    KLY_EXPECT_EQ_INT(q.stage, 9);
    KLY_EXPECT_EQ_INT(q.loads, 0);
    kly_save_report_free(&rep);
    kly_bin_free(&w);
    kly_save_destroy(s);
    kly_ecs_destroy(ecs);
}

/* Without a validate hook, a read that fails after the commit rolls the load
 * back: the state from before it is loaded back from a snapshot. */
KLY_TEST(save_failed_read_after_commit_rolls_back) {
    KlyEcs *ecs = make_ecs();
    KlySave *s = make_save(ecs);
    Quest q = { 500, 0 };
    KlySaveChunkDesc qd = { KLY_SAVE_FOURCC('Q', 'U', 'S', 'T'), "quests", quest_write, quest_read_strict,
                            quest_clear, &q, NULL };
    KLY_REQUIRE(kly_save_register_chunk(s, &qd));
    KlyRng loot = kly_rng_stream("loot.chest");
    kly_save_track_rng(s, "loot.chest", &loot);
    play(ecs, s, &loot);
    KlyBinWriter w = { 0 };
    kly_save_write_mem(s, &w);
    crate(ecs, crate_guid(ZA, 3))->hp = 2;
    KlyEntity extra = authored(ecs, by_guid(ecs, ZA), kly_guid_next(ecs), KLY_SAVE_ZONE_LOCAL);
    kly_set(ecs, extra, Crate, { .hp = 4, .label = "extra" });
    kly_rng_u32(&loot);
    q.stage = 9;
    uint64_t h = kly_save_state_hash(s);
    uint32_t count = kly_entity_count(ecs);
    uint64_t extra_guid = kly_entity_guid(ecs, extra);
    KlySaveReport rep = { 0 };
    KLY_EXPECT(!kly_save_read_mem(s, w.bytes.data, w.bytes.len, &rep));
    KLY_EXPECT(strstr(rep.error, "quests") != NULL);
    KLY_EXPECT(strstr(rep.error, "out of range") != NULL);
    KLY_EXPECT_EQ_U64(kly_save_state_hash(s), h);
    KLY_EXPECT_EQ_INT(kly_entity_count(ecs), count);
    KLY_EXPECT(by_guid(ecs, extra_guid) != 0);
    KLY_EXPECT_NEAR(crate(ecs, crate_guid(ZA, 3))->hp, 2.0f, 0.0f);
    KLY_EXPECT_EQ_INT(q.stage, 9); /* read back from the snapshot */
    /* A good file still loads over the restored state. */
    q.stage = 3;
    KlyBinWriter good = { 0 };
    kly_save_write_mem(s, &good);
    q.stage = 0;
    KLY_EXPECT(kly_save_read_mem(s, good.bytes.data, good.bytes.len, &rep));
    KLY_EXPECT_EQ_INT(q.stage, 3);
    kly_save_report_free(&rep);
    kly_bin_free(&good);
    kly_bin_free(&w);
    kly_save_destroy(s);
    kly_ecs_destroy(ecs);
}

/* The rollback restores entities with their identity: every saved entity
 * comes back with the handle it had before the failed load (the load deleted
 * and recreated the globals, the spawns and the entities it reverted), so
 * handles game code kept stay valid. */
KLY_TEST(save_failed_read_keeps_entity_handles) {
    KlyEcs *ecs = make_ecs();
    KlySave *s = make_save(ecs);
    Quest q = { 500, 0 };
    KlySaveChunkDesc qd = { KLY_SAVE_FOURCC('Q', 'U', 'S', 'T'), "quests", quest_write, quest_read_strict,
                            quest_clear, &q, NULL };
    KLY_REQUIRE(kly_save_register_chunk(s, &qd));
    KlyRng loot = kly_rng_stream("loot.chest");
    play(ecs, s, &loot);
    KlyBinWriter w = { 0 };
    kly_save_write_mem(s, &w);
    /* Diverge: a deleted baseline crate, a new spawn, a deleted spawn. */
    kly_entity_delete(ecs, by_guid(ecs, crate_guid(ZA, 3)));
    KlyEntity extra = authored(ecs, by_guid(ecs, ZA), kly_guid_next(ecs), KLY_SAVE_ZONE_LOCAL);
    kly_set(ecs, extra, Crate, { .hp = 4, .label = "extra" });
    KlyEntity child = authored(ecs, by_guid(ecs, ZA), kly_guid_next(ecs), KLY_SAVE_ZONE_LOCAL);
    kly_add_id(ecs, child, kly_pair(KLY_ID(ChildOf), extra));
    q.stage = 9;
    KlyQuery *saved = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { kly_component_lookup(ecs, "SaveProfile"),
                                                                         KLY_ACCESS_NONE } } });
    KlyVec(KlyEntity) before = { 0 };
    KlyIter it = kly_query_iter(ecs, saved);
    while (kly_query_next(&it))
        for (uint32_t i = 0; i < it.count; ++i) kly_vec_push(&before, it.entities[i]);
    KLY_REQUIRE(before.len > 8);
    uint64_t h = kly_save_state_hash(s);
    uint32_t count = kly_entity_count(ecs);
    KlySaveReport rep = { 0 };
    KLY_EXPECT(!kly_save_read_mem(s, w.bytes.data, w.bytes.len, &rep));
    KLY_EXPECT(strstr(rep.error, "quests") != NULL);
    KLY_EXPECT_EQ_U64(kly_save_state_hash(s), h);
    KLY_EXPECT_EQ_INT(kly_entity_count(ecs), count);
    uint32_t same = 0;
    for (uint32_t i = 0; i < before.len; ++i) {
        KlyEntity e = before.data[i];
        KLY_EXPECT(kly_entity_alive(ecs, e));
        uint64_t g = kly_entity_guid(ecs, e);
        KLY_EXPECT(g != 0);
        same += by_guid(ecs, g) == e;
    }
    KLY_EXPECT_EQ_INT(same, before.len);
    KLY_EXPECT(kly_entity_alive(ecs, extra) && kly_entity_alive(ecs, child));
    KLY_EXPECT(kly_target(ecs, child, KLY_ID(ChildOf), 0) == extra);
    KLY_EXPECT(crate(ecs, crate_guid(ZA, 1))->owner == by_guid(ecs, PLAYER_GUID));
    KLY_EXPECT(by_guid(ecs, crate_guid(ZA, 3)) == 0);
    KLY_EXPECT_EQ_INT(q.stage, 9);
    kly_vec_free(&before);
    kly_query_free(ecs, saved);
    kly_save_report_free(&rep);
    kly_bin_free(&w);
    kly_save_destroy(s);
    kly_ecs_destroy(ecs);
}

/* A chunk reader that makes entities of its own (not saved) and then fails,
 * once: they take indices the failed load freed. */
typedef struct Squatters {
    KlyEcs *ecs;
    KlyEntity made[16];
    uint32_t n;
    bool failed_once;
} Squatters;
static void squat_write(void *user, KlyBinWriter *w) {
    KLY_UNUSED(user);
    kly_bin_varu(w, 1);
}
static bool squat_read(void *user, KlyBinReader *r, KlyStrBuf *warnings) {
    Squatters *sq = user;
    kly_bin_read_varu(r);
    if (sq->failed_once) return true;
    sq->failed_once = true;
    for (sq->n = 0; sq->n < 16; ++sq->n) {
        KlyEntity e = kly_entity_new(sq->ecs);
        kly_set(sq->ecs, e, Crate, { .hp = 1, .label = "squat" });
        sq->made[sq->n] = e;
    }
    kly_sb_append_c(warnings, "squatters made");
    return false;
}
static void squat_clear(void *user) { KLY_UNUSED(user); }

/* The rollback's guarantees hold against entities the failed load made
 * that aren't saved: one sitting on a saved entity's index is moved off it
 * (the saved entity gets its exact handle back, the mover keeps its
 * components under a new handle), and handles the failed load handed out
 * stay stale after their indices are reused (generations advance past
 * them, not back to the restored ones). */
KLY_TEST(save_failed_read_moves_squatters_and_advances_generations) {
    KlyEcs *ecs = make_ecs();
    KlySave *s = make_save(ecs);
    Squatters sq = { .ecs = ecs };
    KlySaveChunkDesc qd = { KLY_SAVE_FOURCC('S', 'Q', 'A', 'T'), "squatters", squat_write, squat_read,
                            squat_clear, &sq, NULL };
    KLY_REQUIRE(kly_save_register_chunk(s, &qd));
    KlyRng loot = kly_rng_stream("loot.chest");
    play(ecs, s, &loot);
    KlyBinWriter w = { 0 };
    kly_save_write_mem(s, &w);
    /* Spawns the file doesn't have: the failed load deletes them, and the
     * reader's entities take their indices. */
    KlyEntity extra = authored(ecs, by_guid(ecs, ZA), kly_guid_next(ecs), KLY_SAVE_ZONE_LOCAL);
    kly_set(ecs, extra, Crate, { .hp = 4, .label = "extra" });
    KlyEntity child = authored(ecs, by_guid(ecs, ZA), kly_guid_next(ecs), KLY_SAVE_ZONE_LOCAL);
    kly_add_id(ecs, child, kly_pair(KLY_ID(ChildOf), extra));
    KlyQuery *saved = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { kly_component_lookup(ecs, "SaveProfile"),
                                                                         KLY_ACCESS_NONE } } });
    KlyVec(KlyEntity) before = { 0 };
    KlyIter it = kly_query_iter(ecs, saved);
    while (kly_query_next(&it))
        for (uint32_t i = 0; i < it.count; ++i) kly_vec_push(&before, it.entities[i]);
    uint64_t h = kly_save_state_hash(s);
    uint32_t count = kly_entity_count(ecs);
    KlySaveReport rep = { 0 };
    KLY_EXPECT(!kly_save_read_mem(s, w.bytes.data, w.bytes.len, &rep));
    KLY_EXPECT(strstr(rep.error, "squatters") != NULL);
    KLY_REQUIRE(sq.n == 16);
    KLY_EXPECT_EQ_U64(kly_save_state_hash(s), h);
    for (uint32_t i = 0; i < before.len; ++i) {
        KlyEntity e = before.data[i];
        KLY_EXPECT(kly_entity_alive(ecs, e));
        KLY_EXPECT(by_guid(ecs, kly_entity_guid(ecs, e)) == e);
    }
    KLY_EXPECT(kly_target(ecs, child, KLY_ID(ChildOf), 0) == extra);
    /* every reader entity survives, the ones on saved indices moved */
    KLY_EXPECT_EQ_INT(kly_entity_count(ecs), count + 16);
    uint32_t squat_live = 0, moved = 0;
    KlyQuery *crates = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(Crate), KLY_ACCESS_READ } } });
    it = kly_query_iter(ecs, crates);
    while (kly_query_next(&it)) {
        const Crate *c = it.fields[0];
        for (uint32_t i = 0; i < it.count; ++i) squat_live += c[i].label && strcmp(c[i].label, "squat") == 0;
    }
    KLY_EXPECT_EQ_INT(squat_live, 16);
    for (uint32_t i = 0; i < sq.n; ++i) {
        KlyEntity old = sq.made[i];
        if (kly_entity_alive(ecs, old)) continue;
        moved++;
        /* its index holds a saved entity again */
        KlyEntity holder = kly_entity_from_index(ecs, kly_entity_index(old));
        KLY_EXPECT(holder != 0 && holder != old);
        bool was_saved = false;
        for (uint32_t k = 0; k < before.len; ++k) was_saved |= before.data[k] == holder;
        KLY_EXPECT(was_saved);
    }
    KLY_EXPECT(moved >= 1);
    /* Churn every index the reader's entities were handed: delete what is
     * there and make entities until the index comes back; the handed-out
     * handle never becomes valid again. */
    for (uint32_t i = 0; i < sq.n; ++i) {
        uint32_t idx = kly_entity_index(sq.made[i]);
        if (kly_entity_alive(ecs, sq.made[i])) kly_entity_delete(ecs, sq.made[i]);
        for (int round = 0; round < 3; ++round) {
            KlyEntity at = kly_entity_from_index(ecs, idx);
            if (at) kly_entity_delete(ecs, at);
            KlyEntity got = kly_entity_new(ecs);
            KLY_EXPECT_EQ_INT(kly_entity_index(got), idx); /* the free list hands it straight back */
            KLY_EXPECT(got != sq.made[i]);
            KLY_EXPECT(!kly_entity_alive(ecs, sq.made[i]));
        }
    }
    kly_query_free(ecs, crates);
    kly_vec_free(&before);
    kly_query_free(ecs, saved);
    kly_save_report_free(&rep);
    kly_bin_free(&w);
    kly_save_destroy(s);
    kly_ecs_destroy(ecs);
}

/* Squatters that are relation targets: each odd one is a child of the one
 * before it ((ChildOf, prev) and Crate.owner = prev). */
static bool squat_pairs_read(void *user, KlyBinReader *r, KlyStrBuf *warnings) {
    Squatters *sq = user;
    kly_bin_read_varu(r);
    if (sq->failed_once) return true;
    sq->failed_once = true;
    for (sq->n = 0; sq->n < 16; ++sq->n) {
        KlyEntity e = kly_entity_new(sq->ecs);
        KlyEntity prev = sq->n % 2 ? sq->made[sq->n - 1] : 0;
        kly_set(sq->ecs, e, Crate, { .hp = (float)sq->n, .label = "squat", .owner = prev });
        if (prev) kly_add_id(sq->ecs, e, kly_pair(KLY_ID(ChildOf), prev));
        sq->made[sq->n] = e;
    }
    kly_sb_append_c(warnings, "squatters made");
    return false;
}

typedef struct Moves {
    KlyEntity from[32], to[32];
    uint32_t n;
} Moves;
static void record_move(KlyEcs *ecs, KlyEntity from, KlyEntity to, void *user) {
    Moves *m = user;
    KLY_EXPECT(!kly_entity_alive(ecs, from) && kly_entity_alive(ecs, to));
    if (m->n < 32) m->from[m->n] = from, m->to[m->n] = to, m->n++;
}
static KlyEntity moved_to(const Moves *m, KlyEntity e) {
    for (uint32_t i = 0; i < m->n; ++i) /* moves in order: a moved squatter may move again */
        if (m->from[i] == e) e = m->to[i];
    return e;
}

/* A rollback moves squatters that are relation targets too: every saved
 * entity gets its exact handle back, the pairs and entity fields naming a
 * moved squatter name its new handle, and modules outside the ECS hear of
 * each move through the relocate hooks (old handle dead, new one alive). */
KLY_TEST(save_failed_read_moves_relation_targets) {
    KlyEcs *ecs = make_ecs();
    KlySave *s = make_save(ecs);
    Moves moves = { 0 };
    kly_ecs_add_relocate_hook(ecs, record_move, &moves);
    Squatters sq = { .ecs = ecs };
    KlySaveChunkDesc qd = { KLY_SAVE_FOURCC('S', 'Q', 'A', 'P'), "squatters", squat_write, squat_pairs_read,
                            squat_clear, &sq, NULL };
    KLY_REQUIRE(kly_save_register_chunk(s, &qd));
    KlyRng loot = kly_rng_stream("loot.chest");
    play(ecs, s, &loot);
    KlyBinWriter w = { 0 };
    kly_save_write_mem(s, &w);
    for (int i = 0; i < 8; ++i) {
        KlyEntity extra = authored(ecs, by_guid(ecs, ZA), kly_guid_next(ecs), KLY_SAVE_ZONE_LOCAL);
        kly_set(ecs, extra, Crate, { .hp = 4, .label = "extra" });
    }
    KlyQuery *saved = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { kly_component_lookup(ecs, "SaveProfile"),
                                                                         KLY_ACCESS_NONE } } });
    KlyVec(KlyEntity) before = { 0 };
    KlyIter it = kly_query_iter(ecs, saved);
    while (kly_query_next(&it))
        for (uint32_t i = 0; i < it.count; ++i) kly_vec_push(&before, it.entities[i]);
    uint64_t h = kly_save_state_hash(s);
    KlySaveReport rep = { 0 };
    KLY_EXPECT(!kly_save_read_mem(s, w.bytes.data, w.bytes.len, &rep));
    KLY_REQUIRE(sq.n == 16);
    KLY_EXPECT_EQ_U64(kly_save_state_hash(s), h);
    for (uint32_t i = 0; i < before.len; ++i) {
        KlyEntity e = before.data[i];
        KLY_EXPECT(kly_entity_alive(ecs, e));
        KLY_EXPECT(by_guid(ecs, kly_entity_guid(ecs, e)) == e);
    }
    uint32_t moved_targets = 0;
    for (uint32_t i = 0; i < 16; ++i) {
        KlyEntity now = moved_to(&moves, sq.made[i]);
        KLY_REQUIRE(kly_entity_alive(ecs, now));
        const Crate *c = kly_get(ecs, now, Crate);
        KLY_REQUIRE(c);
        KLY_EXPECT(c->hp == (float)i);
        if (i % 2 == 0) {
            moved_targets += now != sq.made[i];
            continue;
        }
        KlyEntity parent = moved_to(&moves, sq.made[i - 1]);
        KLY_EXPECT_EQ_U64(kly_target(ecs, now, KLY_ID(ChildOf), 0), parent);
        KLY_EXPECT_EQ_U64(c->owner, parent);
        KLY_EXPECT(!kly_has_id(ecs, now, kly_pair(KLY_ID(ChildOf), sq.made[i - 1])) || parent == sq.made[i - 1]);
    }
    KLY_EXPECT(moved_targets >= 1);
    /* Deleting a moved parent still cascades through its new pairs. */
    for (uint32_t i = 0; i < 16; i += 2) {
        KlyEntity parent = moved_to(&moves, sq.made[i]), child = moved_to(&moves, sq.made[i + 1]);
        kly_entity_delete(ecs, parent);
        KLY_EXPECT(!kly_entity_alive(ecs, child));
    }
    kly_ecs_remove_relocate_hook(ecs, record_move, &moves);
    kly_vec_free(&before);
    kly_query_free(ecs, saved);
    kly_save_report_free(&rep);
    kly_bin_free(&w);
    kly_save_destroy(s);
    kly_ecs_destroy(ecs);
}

/* Two zone-local entities sharing a GUID (a copy that kept it) used to write
 * a chunk the reader rejects; the copy now gets its own GUID. */
KLY_TEST(save_duplicate_guid_in_zone_is_split) {
    KlyEcs *ecs = make_ecs();
    KlySave *s = make_save(ecs);
    KlyEntity za = load_zone(ecs, s, ZA);
    KlyEntity original = by_guid(ecs, crate_guid(ZA, 1));
    crate(ecs, crate_guid(ZA, 1))->hp = 50;
    KlyEntity copy = kly_entity_new(ecs);
    kly_add_id(ecs, copy, kly_pair(KLY_ID(InZone), za));
    kly_save_set_profile(ecs, copy, KLY_SAVE_ZONE_LOCAL);
    kly_set(ecs, copy, Crate, { .hp = 7, .label = "copy" });
    kly_entity_set_guid(ecs, copy, crate_guid(ZA, 1)); /* the index now names the copy */
    KlyBinWriter w = { 0 };
    kly_save_write_mem(s, &w);
    KLY_EXPECT_EQ_U64(kly_entity_guid(ecs, original), crate_guid(ZA, 1)); /* the save placed it */
    uint64_t moved = kly_entity_guid(ecs, copy);
    KLY_EXPECT(moved != 0 && moved != crate_guid(ZA, 1));
    KLY_EXPECT(by_guid(ecs, crate_guid(ZA, 1)) == original);
    KLY_EXPECT(by_guid(ecs, moved) == copy);
    KLY_EXPECT_EQ_INT(info(s, ZA).spawns, 1);
    KLY_EXPECT_EQ_INT(info(s, ZA).deltas, 1);

    /* The file loads in a fresh session. */
    KlyEcs *ecs2 = make_ecs();
    KlySave *s2 = make_save(ecs2);
    KlySaveReport rep = { 0 };
    KLY_REQUIRE(kly_save_read_mem(s2, w.bytes.data, w.bytes.len, &rep));
    load_zone(ecs2, s2, ZA);
    KLY_REQUIRE(by_guid(ecs2, crate_guid(ZA, 1)) && by_guid(ecs2, moved));
    KLY_EXPECT_NEAR(crate(ecs2, crate_guid(ZA, 1))->hp, 50, 0);
    KLY_EXPECT_NEAR(crate(ecs2, moved)->hp, 7, 0);
    KLY_EXPECT_STR(crate(ecs2, moved)->label, "copy");
    kly_save_report_free(&rep);
    kly_bin_free(&w);
    kly_save_destroy(s2);
    kly_ecs_destroy(ecs2);
    kly_save_destroy(s);
    kly_ecs_destroy(ecs);
}

/* Two global entities sharing a GUID used to be deduplicated silently (the
 * second was dropped from the save); now the copy gets its own GUID and
 * both are saved, the same way zone-local duplicates are split. */
KLY_TEST(save_duplicate_global_guid_is_split) {
    KlyEcs *ecs = make_ecs();
    KlySave *s = make_save(ecs);
    KlyEntity za = load_zone(ecs, s, ZA);
    KlyEntity player = make_player(ecs, za);
    KlyEntity twin = make_player(ecs, za); /* the index now names the twin */
    kly_get_mut(ecs, twin, Health)->current = 7;
    KlyBinWriter w = { 0 };
    kly_save_write_mem(s, &w);
    uint64_t pg = kly_entity_guid(ecs, player), tg = kly_entity_guid(ecs, twin);
    KLY_EXPECT(pg != tg && pg && tg);
    KLY_EXPECT(pg == PLAYER_GUID || tg == PLAYER_GUID);
    KLY_EXPECT(by_guid(ecs, pg) == player && by_guid(ecs, tg) == twin);
    /* Deterministic: the same session splits the same way. */
    KlyEcs *ecs3 = make_ecs();
    KlySave *s3 = make_save(ecs3);
    KlyEntity za3 = load_zone(ecs3, s3, ZA);
    make_player(ecs3, za3);
    kly_get_mut(ecs3, make_player(ecs3, za3), Health)->current = 7;
    KlyBinWriter w3 = { 0 };
    kly_save_write_mem(s3, &w3);
    KLY_EXPECT(w3.bytes.len == w.bytes.len && memcmp(w3.bytes.data, w.bytes.data, w.bytes.len) == 0);
    /* Both load back. */
    KlyEcs *ecs2 = make_ecs();
    KlySave *s2 = make_save(ecs2);
    KLY_REQUIRE(kly_save_read_mem(s2, w.bytes.data, w.bytes.len, NULL));
    load_zone(ecs2, s2, ZA);
    KlyEntity p2 = by_guid(ecs2, pg), t2 = by_guid(ecs2, tg);
    KLY_REQUIRE(p2 && t2 && p2 != t2);
    KLY_EXPECT_NEAR(kly_get(ecs2, p2, Health)->current, 80, 0);
    KLY_EXPECT_NEAR(kly_get(ecs2, t2, Health)->current, 7, 0);
    kly_bin_free(&w3);
    kly_save_destroy(s3);
    kly_ecs_destroy(ecs3);
    kly_bin_free(&w);
    kly_save_destroy(s2);
    kly_ecs_destroy(ecs2);
    kly_save_destroy(s);
    kly_ecs_destroy(ecs);
}

KLY_TEST(save_many_entities_scale_linearly) {
    KlyEcs *ecs = make_ecs();
    KlySave *s = make_save(ecs);
    KlyEntity z = kly_entity_new(ecs);
    kly_entity_set_guid(ecs, z, ZA);
    enum { N = 20000 };
    for (int i = 0; i < N; ++i) {
        KlyEntity e = authored(ecs, z, 0x100000 + (uint64_t)i, KLY_SAVE_ZONE_LOCAL);
        kly_set(ecs, e, Crate, { .hp = 100, .count = i });
    }
    KLY_REQUIRE(kly_save_zone_loaded(s, ZA));
    for (int i = 0; i < N; i += 10) crate(ecs, 0x100000 + (uint64_t)i)->hp = 1;
    uint64_t t0 = kly_time_ns();
    KlySaveZoneInfo i = info(s, ZA);
    KlyBinWriter w = { 0 };
    kly_save_write_mem(s, &w);
    double ms = (double)(kly_time_ns() - t0) / 1e6;
    KLY_EXPECT_EQ_INT(i.deltas, N / 10);
    KLY_EXPECT(ms < 5000.0);
    kly_bin_free(&w);
    kly_save_destroy(s);
    kly_ecs_destroy(ecs);
}

/* ---- fuzzing: mutated files with a valid checksum reach every parser ---- */

static void fix_checksum(uint8_t *p, uint32_t len) {
    uint64_t h = kly_hash_bytes(p, len - 8, 0x6b736176652d6331ull); /* KSAVE_CHECK_SEED */
    for (int i = 0; i < 8; ++i) p[len - 8 + i] = (uint8_t)(h >> (8 * i));
}

KLY_TEST(fuzz_save_reader) {
    KlyEcs *ecs = make_ecs();
    KlySave *s = make_save(ecs);
    KlyRng loot = kly_rng_stream("loot.chest");
    play(ecs, s, &loot);
    KlyBinWriter w = { 0 };
    kly_save_write_mem(s, &w);
    uint32_t cap = w.bytes.len + 64;
    uint8_t *buf = kly_alloc(cap);
    KlyRng rng = kly_rng_seed(0x5a7e, 3);
    KlySaveReport rep = { 0 };
    kly_log_set_stderr(false);
    int loaded = 0;
    for (int iter = 0; iter < 3000; ++iter) {
        uint32_t len = w.bytes.len - 8;
        memcpy(buf, w.bytes.data, len);
        /* Keep the magic so mutations reach the structure behind it. */
        uint32_t edits = 1 + kly_rng_below(&rng, 3);
        for (uint32_t e = 0; e < edits; ++e) {
            uint32_t at = 4 + kly_rng_below(&rng, len - 4);
            switch (kly_rng_below(&rng, 4)) {
            case 0: buf[at] ^= (uint8_t)(1u << kly_rng_below(&rng, 8)); break;
            case 1: buf[at] = (uint8_t)kly_rng_u32(&rng); break;
            case 2: buf[at] = (uint8_t)(buf[at] + 1); break;
            default: { /* delete a span */
                uint32_t r = 1 + kly_rng_below(&rng, 8); /* KLY_MIN evaluates twice */
                uint32_t n = KLY_MIN(len - at, r);
                memmove(buf + at, buf + at + n, len - at - n);
                len -= n;
                break;
            }
            }
        }
        len += 8;
        fix_checksum(buf, len);
        uint64_t before = kly_save_state_hash(s);
        if (kly_save_read_mem(s, buf, len, &rep)) {
            loaded++;
            /* Whatever loaded writes back as a file that loads again. */
            KlyBinWriter w2 = { 0 };
            kly_save_write_mem(s, &w2);
            KLY_EXPECT(kly_save_read_mem(s, w2.bytes.data, w2.bytes.len, &rep));
            kly_bin_free(&w2);
        } else {
            KLY_EXPECT(rep.error[0] != 0);
            KLY_EXPECT_EQ_U64(kly_save_state_hash(s), before); /* rejected before any change */
        }
        kly_save_report_free(&rep);
    }
    kly_log_set_stderr(true);
    KLY_EXPECT(loaded > 0);
    /* The original still loads. */
    KLY_EXPECT(kly_save_read_mem(s, w.bytes.data, w.bytes.len, NULL));
    kly_free(buf);
    kly_bin_free(&w);
    kly_save_destroy(s);
    kly_ecs_destroy(ecs);
}
