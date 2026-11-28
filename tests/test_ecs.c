#include "kly_test.h"
#include "kly/ecs.h"
#include "kly/log.h"
#include "kly/rng.h"
#include "ecs/ecs_internal.h"

#include <stdio.h>
#include <string.h>

#define POS_FIELDS(F) F(float, x, KLY_NONE) F(float, y, KLY_NONE)
KLY_COMPONENT(Pos, POS_FIELDS)
KLY_COMPONENT_IMPL(Pos, POS_FIELDS)

#define VEL_FIELDS(F) F(float, dx, KLY_NONE) F(float, dy, KLY_NONE)
KLY_COMPONENT(Vel, VEL_FIELDS)
KLY_COMPONENT_IMPL(Vel, VEL_FIELDS)

#define LABEL_FIELDS(F) F(KlyString, text, KLY_NONE) F(int32_t, cache, KLY_TRANSIENT)
KLY_COMPONENT(Label, LABEL_FIELDS)
KLY_COMPONENT_IMPL(Label, LABEL_FIELDS)

KLY_TAG(Enemy)
KLY_TAG_IMPL(Enemy)
KLY_TAG(Selected)
KLY_TAG_IMPL(Selected)

static KlyEcs *make_ecs(KlyJobSystem *jobs) {
    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ .jobs = jobs });
    kly_register(ecs, Pos);
    kly_register(ecs, Vel);
    kly_register(ecs, Label);
    kly_register(ecs, Enemy);
    kly_register_flags(ecs, Selected, KLY_COMPONENT_SPARSE);
    return ecs;
}

KLY_TEST(ecs_entity_lifecycle_and_generations) {
    KlyEcs *ecs = make_ecs(NULL);
    KlyEntity a = kly_entity_new(ecs);
    KlyEntity b = kly_entity_new(ecs);
    KLY_EXPECT(a != b);
    KLY_EXPECT(kly_entity_alive(ecs, a));
    KLY_EXPECT_EQ_INT(kly_entity_count(ecs), 2);
    kly_entity_delete(ecs, a);
    KLY_EXPECT(!kly_entity_alive(ecs, a));
    KlyEntity c = kly_entity_new(ecs); /* reuses a's index with a new generation */
    KLY_EXPECT_EQ_INT(kly_entity_index(c), kly_entity_index(a));
    KLY_EXPECT(kly_entity_generation(c) != kly_entity_generation(a));
    KLY_EXPECT(!kly_entity_alive(ecs, a)); /* stale handle detected */
    KLY_EXPECT(kly_get(ecs, a, Pos) == NULL);
    KlyEntity fixed = ((uint64_t)7 << 32) | 50;
    KLY_EXPECT(kly_entity_new_at(ecs, fixed));
    KLY_EXPECT(kly_entity_alive(ecs, fixed));
    KLY_EXPECT(!kly_entity_new_at(ecs, fixed));
    KlyEntity d = kly_entity_new(ecs); /* fills a gap below 50 */
    KLY_EXPECT(kly_entity_index(d) < 50);
    kly_ecs_destroy(ecs);
}

KLY_TEST(ecs_add_set_get_remove) {
    KlyEcs *ecs = make_ecs(NULL);
    KlyEntity e = kly_entity_new(ecs);
    kly_set(ecs, e, Pos, { 1, 2 });
    kly_set(ecs, e, Vel, { 3, 4 });
    kly_add(ecs, e, Enemy);
    KLY_EXPECT(kly_has(ecs, e, Pos) && kly_has(ecs, e, Vel) && kly_has(ecs, e, Enemy));
    KLY_EXPECT_NEAR(kly_get(ecs, e, Pos)->y, 2, 0);
    KLY_EXPECT_NEAR(kly_get(ecs, e, Vel)->dx, 3, 0);
    KLY_EXPECT(kly_get(ecs, e, Enemy) == NULL); /* tags carry no data */
    kly_remove(ecs, e, Vel);
    KLY_EXPECT(!kly_has(ecs, e, Vel));
    KLY_EXPECT_NEAR(kly_get(ecs, e, Pos)->x, 1, 0); /* data survives the move */
    Pos *p = kly_ensure(ecs, e, Pos);
    p->x = 9;
    KLY_EXPECT_NEAR(kly_get(ecs, e, Pos)->x, 9, 0);
    char src[] = "hello";
    kly_set(ecs, e, Label, { .text = src });
    KLY_EXPECT_STR(kly_get(ecs, e, Label)->text, "hello");
    KLY_EXPECT(kly_get(ecs, e, Label)->text != src); /* deep copied */
    kly_entity_set_name(ecs, e, "Door");
    KLY_EXPECT_STR(kly_entity_name(ecs, e), "Door");
    kly_ecs_destroy(ecs);
}

KLY_TEST(ecs_many_entities_cross_chunks) {
    KlyEcs *ecs = make_ecs(NULL);
    enum { N = 5000 };
    KlyEntity es[N];
    for (int i = 0; i < N; ++i) {
        es[i] = kly_entity_new(ecs);
        kly_set(ecs, es[i], Pos, { (float)i, 0 });
    }
    for (int i = 0; i < N; i += 3) kly_set(ecs, es[i], Vel, { 1, 1 });
    for (int i = 0; i < N; i += 2) kly_entity_delete(ecs, es[i]);
    bool ok = true;
    for (int i = 0; i < N; ++i) {
        bool alive = kly_entity_alive(ecs, es[i]);
        if (alive != (i % 2 == 1)) ok = false;
        if (alive && kly_get(ecs, es[i], Pos)->x != (float)i) ok = false;
        if (alive && kly_has(ecs, es[i], Vel) != (i % 3 == 0)) ok = false;
    }
    KLY_EXPECT(ok);
    kly_ecs_destroy(ecs);
}

KLY_TEST(ecs_query_terms) {
    KlyEcs *ecs = make_ecs(NULL);
    for (int i = 0; i < 100; ++i) {
        KlyEntity e = kly_entity_new(ecs);
        kly_set(ecs, e, Pos, { (float)i, 0 });
        if (i % 2) kly_set(ecs, e, Vel, { 1, 0 });
        if (i % 5 == 0) kly_add(ecs, e, Enemy);
    }
    KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = {
        { KLY_ID(Pos), KLY_ACCESS_WRITE },
        { KLY_ID(Vel), KLY_ACCESS_READ, KLY_OPER_OPTIONAL },
        { KLY_ID(Enemy), KLY_ACCESS_NONE, KLY_OPER_NOT },
    } });
    KLY_EXPECT_EQ_INT(kly_query_count(ecs, q), 80);
    int with_vel = 0, total = 0;
    KlyIter it = kly_query_iter(ecs, q);
    while (kly_query_next(&it)) {
        Pos *p = kly_field(&it, Pos, 0);
        Vel *v = kly_field(&it, Vel, 1);
        for (uint32_t i = 0; i < it.count; ++i) {
            if (v) {
                p[i].x += v[i].dx;
                with_vel++;
            }
            total++;
        }
    }
    KLY_EXPECT_EQ_INT(total, 80);
    KLY_EXPECT_EQ_INT(with_vel, 40);
    /* New archetypes created after the query are matched too. */
    KlyEntity late = kly_entity_new(ecs);
    kly_set(ecs, late, Pos, { 0, 0 });
    kly_set(ecs, late, Label, { .text = "x" });
    KLY_EXPECT_EQ_INT(kly_query_count(ecs, q), 81);
    kly_query_free(ecs, q);
    kly_ecs_destroy(ecs);
}

KLY_TEST(ecs_sparse_component) {
    KlyEcs *ecs = make_ecs(NULL);
    KlyEntity a = kly_entity_new(ecs), b = kly_entity_new(ecs);
    kly_set(ecs, a, Pos, { 1, 1 });
    kly_add(ecs, a, Selected);
    kly_add(ecs, b, Selected);
    KLY_EXPECT(kly_has(ecs, a, Selected));
    KLY_EXPECT_EQ_INT(kly_sparse_count(ecs, KLY_ID(Selected)), 2);
    KLY_EXPECT_EQ_U64(kly_sparse_entity(ecs, KLY_ID(Selected), 0), a);
    kly_remove(ecs, a, Selected);
    KLY_EXPECT(!kly_has(ecs, a, Selected));
    KLY_EXPECT_EQ_INT(kly_sparse_count(ecs, KLY_ID(Selected)), 1);
    KLY_EXPECT_NEAR(kly_get(ecs, a, Pos)->x, 1, 0);
    kly_entity_delete(ecs, b);
    KLY_EXPECT_EQ_INT(kly_sparse_count(ecs, KLY_ID(Selected)), 0);
    kly_ecs_destroy(ecs);
}

KLY_TEST(ecs_relationships_exclusive_and_cascade) {
    KlyEcs *ecs = make_ecs(NULL);
    KlyEntity zone_a = kly_entity_new(ecs), zone_b = kly_entity_new(ecs);
    KlyEntity crate = kly_entity_new(ecs);
    kly_add_id(ecs, crate, kly_pair(KLY_ID(InZone), zone_a));
    KLY_EXPECT(kly_has_id(ecs, crate, kly_pair(KLY_ID(InZone), zone_a)));
    KLY_EXPECT(kly_has_id(ecs, crate, kly_pair_wildcard(KLY_ID(InZone))));
    kly_add_id(ecs, crate, kly_pair(KLY_ID(InZone), zone_b)); /* exclusive: replaces */
    KLY_EXPECT(!kly_has_id(ecs, crate, kly_pair(KLY_ID(InZone), zone_a)));
    KLY_EXPECT_EQ_U64(kly_target(ecs, crate, KLY_ID(InZone), 0), zone_b);

    KlyEntity parent = kly_entity_new(ecs), child = kly_entity_new(ecs), grandchild = kly_entity_new(ecs);
    kly_add_id(ecs, child, kly_pair(KLY_ID(ChildOf), parent));
    kly_add_id(ecs, grandchild, kly_pair(KLY_ID(ChildOf), child));
    kly_entity_delete(ecs, parent);
    KLY_EXPECT(!kly_entity_alive(ecs, child));
    KLY_EXPECT(!kly_entity_alive(ecs, grandchild));

    /* Deleting a non-cascading target removes the pair instead. */
    kly_entity_delete(ecs, zone_b);
    KLY_EXPECT(kly_entity_alive(ecs, crate));
    KLY_EXPECT(!kly_has_id(ecs, crate, kly_pair_wildcard(KLY_ID(InZone))));

    /* Wildcard queries resolve the matched pair. */
    KlyEntity z = kly_entity_new(ecs);
    kly_add_id(ecs, crate, kly_pair(KLY_ID(InZone), z));
    KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { kly_pair_wildcard(KLY_ID(InZone)), KLY_ACCESS_NONE } } });
    KlyIter it = kly_query_iter(ecs, q);
    KLY_REQUIRE(kly_query_next(&it));
    KLY_EXPECT_EQ_INT(kly_pair_target_index(it.ids[0]), kly_entity_index(z));
    kly_query_free(ecs, q);
    kly_ecs_destroy(ecs);
}

static int g_adds, g_removes;
static void on_add_vel(KlyEcs *ecs, KlyEntity e, KlyId id, void *data, void *user) {
    g_adds++;
    ((Vel *)data)->dx = 42; /* constructed value is writable */
    kly_add(ecs, e, Enemy);  /* structural change from an observer is deferred */
}
static void on_remove_vel(KlyEcs *ecs, KlyEntity e, KlyId id, void *data, void *user) { g_removes++; }

KLY_TEST(ecs_observers) {
    KlyEcs *ecs = make_ecs(NULL);
    g_adds = g_removes = 0;
    kly_component_register(ecs, &(KlyComponentDesc){ .type = Vel__kly_desc(), .on_add = on_add_vel, .on_remove = on_remove_vel });
    KlyEntity e = kly_entity_new(ecs);
    kly_add(ecs, e, Vel);
    KLY_EXPECT_EQ_INT(g_adds, 1);
    KLY_EXPECT_NEAR(kly_get(ecs, e, Vel)->dx, 42, 0);
    KLY_EXPECT(kly_has(ecs, e, Enemy));
    kly_add(ecs, e, Pos); /* moving tables doesn't re-fire */
    KLY_EXPECT_EQ_INT(g_adds, 1);
    kly_entity_delete(ecs, e);
    KLY_EXPECT_EQ_INT(g_removes, 1);
    kly_ecs_destroy(ecs);
}

KLY_TEST(ecs_deferred_mode_and_provisional_entities) {
    KlyEcs *ecs = make_ecs(NULL);
    KlyEntity e = kly_entity_new(ecs);
    kly_ecs_defer_begin(ecs);
    kly_set(ecs, e, Pos, { 5, 5 });
    KLY_EXPECT(!kly_has(ecs, e, Pos));
    KlyEntity p = kly_entity_new(ecs);
    KLY_EXPECT(p & KLY_ENTITY_PROVISIONAL);
    kly_set(ecs, p, Label, { .text = "spawned" });
    Vel *v = kly_ensure(ecs, p, Vel);
    v->dx = 7;
    kly_ecs_defer_end(ecs);
    KLY_EXPECT_NEAR(kly_get(ecs, e, Pos)->x, 5, 0);
    KLY_EXPECT_EQ_INT(kly_entity_count(ecs), 2);
    KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(Label), KLY_ACCESS_READ }, { KLY_ID(Vel), KLY_ACCESS_READ } } });
    KlyIter it = kly_query_iter(ecs, q);
    KLY_REQUIRE(kly_query_next(&it));
    KLY_EXPECT_STR(kly_field(&it, Label, 0)[0].text, "spawned");
    KLY_EXPECT_NEAR(kly_field(&it, Vel, 1)[0].dx, 7, 0);
    kly_query_free(ecs, q);
    /* Unflushed staged values are released on destroy. */
    kly_ecs_defer_begin(ecs);
    kly_set(ecs, e, Label, { .text = "never applied" });
    kly_ecs_destroy(ecs);
}

/* A pair whose target was created in the same deferred scope resolves to the
 * created entity, whether the holder is real or provisional too. */
KLY_TEST(ecs_deferred_provisional_pair_targets) {
    KlyEcs *ecs = make_ecs(NULL);
    for (int i = 0; i < 5; ++i) kly_entity_new(ecs); /* real indices well above slot 0 */
    KlyEntity holder = kly_entity_new(ecs);
    kly_ecs_defer_begin(ecs);
    KlyEntity parent = kly_entity_new(ecs);
    kly_set(ecs, parent, Label, { .text = "parent" });
    KlyEntity kid = kly_entity_new(ecs);
    kly_add_id(ecs, kid, kly_pair(KLY_ID(ChildOf), parent));
    kly_add_id(ecs, holder, kly_pair(KLY_ID(InZone), parent));
    KLY_EXPECT(!kly_has_id(ecs, holder, kly_pair_wildcard(KLY_ID(InZone))));
    kly_ecs_defer_end(ecs);
    KlyEntity zone = kly_target(ecs, holder, KLY_ID(InZone), 0);
    KLY_REQUIRE(kly_entity_alive(ecs, zone));
    KLY_REQUIRE(kly_get(ecs, zone, Label));
    KLY_EXPECT_STR(kly_get(ecs, zone, Label)->text, "parent");
    KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { kly_pair(KLY_ID(ChildOf), zone), KLY_ACCESS_NONE } } });
    KlyIter it = kly_query_iter(ecs, q);
    KLY_REQUIRE(kly_query_next(&it));
    KLY_EXPECT_EQ_INT(it.count, 1);
    KlyEntity real_kid = it.entities[0];
    kly_query_free(ecs, q);
    /* The pairs are real: deleting the target cascades / clears. */
    kly_entity_delete(ecs, zone);
    KLY_EXPECT(!kly_entity_alive(ecs, real_kid));
    KLY_EXPECT(!kly_has_id(ecs, holder, kly_pair_wildcard(KLY_ID(InZone))));

    /* A provisional target deleted before the pair applies: the add is dropped. */
    kly_ecs_defer_begin(ecs);
    KlyEntity gone = kly_entity_new(ecs);
    kly_entity_delete(ecs, gone);
    KlyEntity reuse = kly_entity_new(ecs); /* likely takes gone's index */
    kly_set(ecs, reuse, Pos, { 1, 1 });
    kly_add_id(ecs, holder, kly_pair(KLY_ID(InZone), gone));
    kly_ecs_defer_end(ecs);
    KLY_EXPECT(!kly_has_id(ecs, holder, kly_pair_wildcard(KLY_ID(InZone))));
    kly_ecs_destroy(ecs);
}

/* Deferred commands apply in recorded order, so effects across entities
 * match running the same calls immediately. */
static void parent_then_child_scope(KlyEcs *ecs, bool deferred, bool delete_first, bool *child_alive, bool *child_paired) {
    KlyEntity child = kly_entity_new(ecs); /* lower index than the parent */
    KlyEntity parent = kly_entity_new(ecs);
    if (deferred) kly_ecs_defer_begin(ecs);
    if (delete_first) {
        kly_entity_delete(ecs, parent);
        kly_add_id(ecs, child, kly_pair(KLY_ID(ChildOf), parent));
    } else {
        kly_add_id(ecs, child, kly_pair(KLY_ID(ChildOf), parent));
        kly_entity_delete(ecs, parent);
    }
    if (deferred) kly_ecs_defer_end(ecs);
    *child_alive = kly_entity_alive(ecs, child);
    *child_paired = kly_has_id(ecs, child, kly_pair_wildcard(KLY_ID(ChildOf)));
}

KLY_TEST(ecs_deferred_order_matches_immediate) {
    for (int delete_first = 0; delete_first < 2; ++delete_first) {
        bool alive[2], paired[2];
        for (int deferred = 0; deferred < 2; ++deferred) {
            KlyEcs *ecs = make_ecs(NULL);
            parent_then_child_scope(ecs, deferred, delete_first, &alive[deferred], &paired[deferred]);
            kly_ecs_destroy(ecs);
        }
        KLY_EXPECT_EQ_INT(alive[0], alive[1]);
        KLY_EXPECT_EQ_INT(paired[0], paired[1]);
        /* delete then pair: the pair is ignored; pair then delete: cascade. */
        KLY_EXPECT_EQ_INT(alive[1], delete_first ? 1 : 0);
        KLY_EXPECT(!paired[1]);
    }
}

/* kly_entity_new_at queues while deferred (an observer or system must not grow
 * the record table under its caller). */
static KlyEntity g_new_at_target;
static bool g_new_at_ok, g_new_at_alive_inside;
static void on_add_pos_new_at(KlyEcs *ecs, KlyEntity e, KlyId id, void *data, void *user) {
    g_new_at_ok = kly_entity_new_at(ecs, g_new_at_target);
    g_new_at_alive_inside = kly_entity_alive(ecs, g_new_at_target);
}

KLY_TEST(ecs_entity_new_at_respects_deferral) {
    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
    kly_component_register(ecs, &(KlyComponentDesc){ .type = Pos__kly_desc(), .on_add = on_add_pos_new_at });
    g_new_at_target = ((uint64_t)3 << 32) | 4000;
    KlyEntity e = kly_entity_new(ecs);
    kly_set(ecs, e, Pos, { 1, 2 }); /* observer calls new_at mid-operation */
    KLY_EXPECT(g_new_at_ok);
    KLY_EXPECT(!g_new_at_alive_inside);
    KLY_EXPECT(kly_entity_alive(ecs, g_new_at_target));
    KLY_EXPECT_NEAR(kly_get(ecs, e, Pos)->y, 2, 0);

    /* Two queued creations of one index: the second is dropped. */
    KlyEntity fixed = ((uint64_t)2 << 32) | 4100;
    kly_ecs_defer_begin(ecs);
    KLY_EXPECT(kly_entity_new_at(ecs, fixed));
    KLY_EXPECT(!kly_entity_alive(ecs, fixed));
    KLY_EXPECT(!kly_entity_new_at(ecs, g_new_at_target)); /* alive now: fails at once */
    KLY_EXPECT(kly_entity_new_at(ecs, fixed));
    kly_ecs_defer_end(ecs);
    KLY_EXPECT(kly_entity_alive(ecs, fixed));
    KLY_EXPECT_EQ_INT(kly_entity_count(ecs), 3);
    kly_ecs_destroy(ecs);
}

/* ---- systems ---- */

static void sys_integrate(KlyIter *it) {
    Pos *p = kly_field(it, Pos, 0);
    const Vel *v = kly_field(it, Vel, 1);
    for (uint32_t i = 0; i < it->count; ++i) {
        p[i].x += v[i].dx * it->dt;
        p[i].y += v[i].dy * it->dt;
    }
}

static void sys_spawn_and_kill(KlyIter *it) {
    const Pos *p = kly_field(it, Pos, 0);
    for (uint32_t i = 0; i < it->count; ++i) {
        if (p[i].x > 3.0f) {
            KlyEntity child = kly_entity_new(it->ecs);
            kly_set(it->ecs, child, Label, { .text = "debris" });
            kly_entity_delete(it->ecs, it->entities[i]);
        }
    }
}

static void sys_read_vel(KlyIter *it) { KLY_UNUSED(it); }

KLY_TEST(ecs_scheduler_levels) {
    KlyEcs *ecs = make_ecs(NULL);
    KlySystemDesc a = { .name = "integrate", .phase = KLY_PHASE_UPDATE, .fn = sys_integrate,
                        .query = { .terms = { { KLY_ID(Pos), KLY_ACCESS_WRITE }, { KLY_ID(Vel), KLY_ACCESS_READ } } } };
    KlySystemDesc b = { .name = "read_vel", .phase = KLY_PHASE_UPDATE, .fn = sys_read_vel,
                        .query = { .terms = { { KLY_ID(Vel), KLY_ACCESS_READ } } } };
    KlySystemDesc c = { .name = "kill", .phase = KLY_PHASE_UPDATE, .fn = sys_spawn_and_kill,
                        .query = { .terms = { { KLY_ID(Pos), KLY_ACCESS_READ } } } };
    KlySystemDesc d = { .name = "label", .phase = KLY_PHASE_UPDATE, .fn = sys_read_vel,
                        .query = { .terms = { { KLY_ID(Label), KLY_ACCESS_WRITE } } } };
    kly_system_register(ecs, &a);
    kly_system_register(ecs, &b);
    kly_system_register(ecs, &c);
    kly_system_register(ecs, &d);
    uint32_t lv[4];
    KLY_EXPECT_EQ_INT(kly_ecs_phase_levels(ecs, KLY_PHASE_UPDATE, lv, 4), 4);
    KLY_EXPECT_EQ_INT(lv[0], 0); /* writes Pos */
    KLY_EXPECT_EQ_INT(lv[1], 0); /* reads Vel only: parallel with integrate */
    KLY_EXPECT_EQ_INT(lv[2], 1); /* reads Pos after a writer */
    KLY_EXPECT_EQ_INT(lv[3], 0); /* unrelated */
    kly_ecs_destroy(ecs);
}

/* Systems run in (order, registration) order; their command buffers flush
 * in that order too (the last write of a component wins). */
static void sys_tag(KlyIter *it) {
    uint64_t v = (uint64_t)(uintptr_t)it->ctx;
    for (uint32_t i = 0; i < it->count; ++i) kly_set(it->ecs, it->entities[i], Label, { .text = v == 1 ? "one" : v == 2 ? "two" : "three" });
}

KLY_TEST(ecs_systems_run_in_order_key_then_registration_order) {
    KlyEcs *ecs = make_ecs(NULL);
    KlyEntity e = kly_entity_new(ecs);
    kly_set(ecs, e, Vel, { 1, 0 });
    /* registered 3 (order 30), 1 (order 10), 2 (order 10), 4 (order 0) */
    uint64_t orders[] = { 30, 10, 10, 0 };
    uint32_t modules[] = { 3, 1, 2, 4 };
    for (int i = 0; i < 4; ++i)
        kly_system_register(ecs, &(KlySystemDesc){ .name = "tag", .phase = KLY_PHASE_UPDATE, .fn = sys_tag,
                                                    .ctx = (void *)(uintptr_t)(modules[i] == 4 ? 3 : modules[i]),
                                                    .module = modules[i], .order = orders[i],
                                                    .query = { .terms = { { KLY_ID(Vel), KLY_ACCESS_READ } } } });
    uint32_t got[4];
    KLY_EXPECT_EQ_INT(kly_ecs_phase_modules(ecs, KLY_PHASE_UPDATE, got, 4), 4);
    KLY_EXPECT_EQ_INT(got[0], 4);
    KLY_EXPECT_EQ_INT(got[1], 1);
    KLY_EXPECT_EQ_INT(got[2], 2);
    KLY_EXPECT_EQ_INT(got[3], 3);
    kly_ecs_progress(ecs, 0.016f);
    const Label *l = kly_get(ecs, e, Label);
    KLY_EXPECT(l && strcmp(l->text, "three") == 0); /* module 3 (order 30) flushed last */
    /* removing one keeps the others' order; a new one goes after its equals */
    kly_systems_remove_module(ecs, 1);
    kly_system_register(ecs, &(KlySystemDesc){ .name = "tag", .phase = KLY_PHASE_UPDATE, .fn = sys_tag, .ctx = (void *)1,
                                                .module = 5, .order = 10,
                                                .query = { .terms = { { KLY_ID(Vel), KLY_ACCESS_READ } } } });
    KLY_EXPECT_EQ_INT(kly_ecs_phase_modules(ecs, KLY_PHASE_UPDATE, got, 4), 4);
    KLY_EXPECT_EQ_INT(got[0], 4);
    KLY_EXPECT_EQ_INT(got[1], 2);
    KLY_EXPECT_EQ_INT(got[2], 5);
    KLY_EXPECT_EQ_INT(got[3], 3);
    kly_ecs_destroy(ecs);
}

static uint64_t run_sim(KlyJobSystem *jobs, bool multi) {
    KlyEcs *ecs = make_ecs(jobs);
    kly_system_register(ecs, &(KlySystemDesc){ .name = "integrate", .phase = KLY_PHASE_UPDATE, .fn = sys_integrate,
        .multi_threaded = multi,
        .query = { .terms = { { KLY_ID(Pos), KLY_ACCESS_WRITE }, { KLY_ID(Vel), KLY_ACCESS_READ } } } });
    kly_system_register(ecs, &(KlySystemDesc){ .name = "kill", .phase = KLY_PHASE_POST_UPDATE, .fn = sys_spawn_and_kill,
        .multi_threaded = multi, .query = { .terms = { { KLY_ID(Pos), KLY_ACCESS_READ } } } });
    for (int i = 0; i < 3000; ++i) {
        KlyEntity e = kly_entity_new(ecs);
        kly_set(ecs, e, Pos, { 0, 0 });
        kly_set(ecs, e, Vel, { (float)(i % 17) * 0.25f, 1 });
        if (i % 7 == 0) kly_add(ecs, e, Enemy);
    }
    for (int t = 0; t < 20; ++t) kly_ecs_progress(ecs, 1.0f / 60.0f * 4);
    uint64_t h = kly_ecs_state_hash(ecs);
    kly_ecs_destroy(ecs);
    return h;
}

KLY_TEST(ecs_deterministic_across_threading) {
    uint64_t serial = run_sim(NULL, false);
    KlyJobSystem *js = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = 4 });
    uint64_t threaded = run_sim(js, false);
    uint64_t chunked = run_sim(js, true);
    uint64_t chunked2 = run_sim(js, true);
    kly_jobs_destroy(js);
    KlyJobSystem *js2 = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = 2 });
    uint64_t chunked3 = run_sim(js2, true);
    kly_jobs_destroy(js2);
    KLY_EXPECT_EQ_U64(serial, threaded);
    KLY_EXPECT_EQ_U64(serial, chunked);
    KLY_EXPECT_EQ_U64(serial, chunked2);
    KLY_EXPECT_EQ_U64(serial, chunked3);
}

KLY_TEST(ecs_state_hash_ignores_transient) {
    KlyEcs *ecs = make_ecs(NULL);
    KlyEntity e = kly_entity_new(ecs);
    kly_set(ecs, e, Label, { .text = "a", .cache = 1 });
    uint64_t h1 = kly_ecs_state_hash(ecs);
    kly_get_mut(ecs, e, Label)->cache = 99;
    KLY_EXPECT_EQ_U64(h1, kly_ecs_state_hash(ecs));
    kly_set(ecs, e, Label, { .text = "b" });
    KLY_EXPECT(h1 != kly_ecs_state_hash(ecs));
    kly_ecs_destroy(ecs);
}

KLY_TEST(ecs_hot_reload_migrates_live_components) {
    KlyEcs *ecs = make_ecs(NULL);
    KlyEntity e = kly_entity_new(ecs);
    kly_set(ecs, e, Pos, { 3, 4 });
    kly_set(ecs, e, Vel, { 1, 2 });
    KlyEntity s = kly_entity_new(ecs);
    kly_set(ecs, s, Pos, { 8, 9 });
    /* "Recompiled" Pos: y removed, z added, x widened to double. */
    typedef struct PosV2 { double x; float z; } PosV2;
    KlyFieldDesc f[] = { { .name = "x", .type = KLY_TYPE_F64, .offset = offsetof(PosV2, x) },
                         { .name = "z", .type = KLY_TYPE_F32, .offset = offsetof(PosV2, z) } };
    KlyTypeDesc d = { .name = "Pos", .kind = KLY_KIND_STRUCT, .size = sizeof(PosV2), .align = _Alignof(PosV2),
                      .version = 2, .fields = f, .field_count = 2 };
    kly_log_set_stderr(false);
    KlyId id = kly_component_register(ecs, &(KlyComponentDesc){ .type = &d });
    kly_log_set_stderr(true);
    KLY_EXPECT_EQ_U64(id, KLY_ID(Pos));
    const PosV2 *p = kly_get_id(ecs, e, id);
    KLY_REQUIRE(p);
    KLY_EXPECT_NEAR(p->x, 3, 0);
    KLY_EXPECT_NEAR(p->z, 0, 0);
    KLY_EXPECT_NEAR(((const PosV2 *)kly_get_id(ecs, s, id))->x, 8, 0);
    KLY_EXPECT_NEAR(kly_get(ecs, e, Vel)->dy, 2, 0); /* neighbours untouched */
    kly_ecs_destroy(ecs);
}

KLY_TEST(ecs_guids) {
    KlyEcs *ecs = make_ecs(NULL);
    KlyEntity a = kly_entity_new(ecs), b = kly_entity_new(ecs);
    kly_entity_set_guid(ecs, a, 0xabc);
    kly_entity_set_guid(ecs, b, 0xdef);
    KLY_EXPECT_EQ_U64(kly_entity_by_guid(ecs, 0xabc), a);
    KLY_EXPECT_EQ_U64(kly_entity_guid(ecs, b), 0xdef);
    kly_entity_set_guid(ecs, a, 0x123); /* re-keying drops the old entry */
    KLY_EXPECT_EQ_U64(kly_entity_by_guid(ecs, 0xabc), 0);
    kly_entity_delete(ecs, b);
    KLY_EXPECT_EQ_U64(kly_entity_by_guid(ecs, 0xdef), 0);
    /* Deterministic sequence for simulation spawns. */
    kly_guid_set_seed(ecs, 99, 0);
    uint64_t g1 = kly_guid_next(ecs), g2 = kly_guid_next(ecs);
    kly_guid_set_seed(ecs, 99, 0);
    KLY_EXPECT_EQ_U64(kly_guid_next(ecs), g1);
    KLY_EXPECT_EQ_U64(kly_guid_next(ecs), g2);
    KLY_EXPECT(g1 != g2);
    KLY_EXPECT(kly_guid_random() != 0);
    kly_ecs_destroy(ecs);
}

KLY_TEST(ecs_transform_component_defaults_to_identity) {
    KlyEcs *ecs = make_ecs(NULL);
    KlyEntity e = kly_entity_new(ecs);
    const KlyTransform *t = kly_ensure_id(ecs, e, KLY_ID(KlyTransform));
    KLY_REQUIRE(t);
    KLY_EXPECT_NEAR(t->rot.w, 1, 0);
    KLY_EXPECT_NEAR(t->scale.y, 1, 0);
    KLY_EXPECT_NEAR(t->pos.x, 0, 0);
    kly_ecs_destroy(ecs);
}

/* Old values are destroyed with the layout they were built with: here the
 * string moves from offset 0 to offset 8, and in v3 it disappears. */
KLY_TEST(ecs_hot_reload_destroys_old_values_with_old_layout) {
    KlyEcs *ecs = make_ecs(NULL);
    KlyEntity e[3];
    for (int i = 0; i < 3; ++i) {
        e[i] = kly_entity_new(ecs);
        kly_set(ecs, e[i], Label, { .text = "hello", .cache = 0x7fffffff });
    }
    typedef struct LabelV2 { int64_t id; char *text; } LabelV2;
    KlyFieldDesc f2[] = { { .name = "id", .type = KLY_TYPE_I64, .offset = offsetof(LabelV2, id) },
                          { .name = "text", .type = KLY_TYPE_STRING, .offset = offsetof(LabelV2, text) } };
    KlyTypeDesc d2 = { .name = "Label", .kind = KLY_KIND_STRUCT, .size = sizeof(LabelV2), .align = 8,
                       .fields = f2, .field_count = 2 };
    kly_log_set_stderr(false);
    KlyId id = kly_component_register(ecs, &(KlyComponentDesc){ .type = &d2 });
    kly_log_set_stderr(true);
    for (int i = 0; i < 3; ++i) KLY_EXPECT_STR(((const LabelV2 *)kly_get_id(ecs, e[i], id))->text, "hello");
    typedef struct LabelV3 { double weight; } LabelV3;
    KlyFieldDesc f3[] = { { .name = "weight", .type = KLY_TYPE_F64, .offset = 0 } };
    KlyTypeDesc d3 = { .name = "Label", .kind = KLY_KIND_STRUCT, .size = sizeof(LabelV3), .align = 8,
                       .fields = f3, .field_count = 1 };
    kly_log_set_stderr(false);
    kly_component_register(ecs, &(KlyComponentDesc){ .type = &d3 }); /* strings released (leak check) */
    kly_log_set_stderr(true);
    KLY_EXPECT(kly_get_id(ecs, e[1], id) != NULL);
    kly_ecs_destroy(ecs);
}

/* A sparse tag that gains fields on reload must get storage for every
 * entity holding it, and one that loses them must release their values. */
KLY_TEST(ecs_hot_reload_sparse_tag_gains_and_loses_fields) {
    KlyEcs *ecs = make_ecs(NULL);
    enum { N = 40 };
    KlyEntity es[N];
    for (int i = 0; i < N; ++i) {
        es[i] = kly_entity_new(ecs);
        kly_add(ecs, es[i], Selected);
    }
    typedef struct SelV2 { uint64_t since; char *who; } SelV2;
    KlyFieldDesc f[] = { { .name = "since", .type = KLY_TYPE_U64, .offset = offsetof(SelV2, since) },
                         { .name = "who", .type = KLY_TYPE_STRING, .offset = offsetof(SelV2, who) } };
    KlyTypeDesc d = { .name = "Selected", .kind = KLY_KIND_STRUCT, .size = sizeof(SelV2), .align = _Alignof(SelV2),
                      .fields = f, .field_count = 2 };
    kly_log_set_stderr(false);
    KlyId id = kly_component_register(ecs, &(KlyComponentDesc){ .type = &d, .flags = KLY_COMPONENT_SPARSE });
    kly_log_set_stderr(true);
    KLY_EXPECT_EQ_U64(id, KLY_ID(Selected));
    for (int i = 0; i < N; ++i) {
        const SelV2 *s = kly_get_id(ecs, es[i], id);
        KLY_REQUIRE(s);
        KLY_EXPECT_EQ_U64(s->since, 0);
        kly_set_id(ecs, es[i], id, &(SelV2){ (uint64_t)i + 1, "x" });
    }
    /* Growing past the migrated storage keeps every value. */
    KlyEntity more[N];
    for (int i = 0; i < N; ++i) {
        more[i] = kly_entity_new(ecs);
        kly_set_id(ecs, more[i], id, &(SelV2){ 1000 + (uint64_t)i, "y" });
    }
    for (int i = 0; i < N; ++i) {
        KLY_EXPECT_EQ_U64(((const SelV2 *)kly_get_id(ecs, es[i], id))->since, (uint64_t)i + 1);
        KLY_EXPECT_EQ_U64(((const SelV2 *)kly_get_id(ecs, more[i], id))->since, 1000 + (uint64_t)i);
    }
    /* Back to a tag: the strings are released (the harness checks for leaks). */
    KlyTypeDesc tag = { .name = "Selected", .kind = KLY_KIND_STRUCT, .size = 0, .align = 1 };
    kly_log_set_stderr(false);
    kly_component_register(ecs, &(KlyComponentDesc){ .type = &tag, .flags = KLY_COMPONENT_SPARSE });
    kly_log_set_stderr(true);
    KLY_EXPECT(kly_has(ecs, es[3], Selected));
    KLY_EXPECT_EQ_INT(kly_sparse_count(ecs, KLY_ID(Selected)), 2 * N);
    kly_ecs_destroy(ecs);
}

/* ChildOf cycles (including an entity parented to itself) are a content
 * error, but deleting such an entity must terminate. */
KLY_TEST(ecs_cascade_delete_terminates_on_cycles) {
    KlyEcs *ecs = make_ecs(NULL);
    KlyEntity self = kly_entity_new(ecs);
    kly_add_id(ecs, self, kly_pair(KLY_ID(ChildOf), self));
    kly_entity_delete(ecs, self);
    KLY_EXPECT(!kly_entity_alive(ecs, self));

    KlyEntity a = kly_entity_new(ecs), b = kly_entity_new(ecs), c = kly_entity_new(ecs);
    kly_add_id(ecs, b, kly_pair(KLY_ID(ChildOf), a));
    kly_add_id(ecs, c, kly_pair(KLY_ID(ChildOf), b));
    kly_add_id(ecs, a, kly_pair(KLY_ID(ChildOf), c));
    KlyEntity bystander = kly_entity_new(ecs);
    kly_set(ecs, bystander, Pos, { 1, 2 });
    kly_entity_delete(ecs, b);
    KLY_EXPECT(!kly_entity_alive(ecs, a));
    KLY_EXPECT(!kly_entity_alive(ecs, b));
    KLY_EXPECT(!kly_entity_alive(ecs, c));
    KLY_EXPECT(kly_entity_alive(ecs, bystander));
    KLY_EXPECT_EQ_INT(kly_entity_count(ecs), 1);
    /* Each freed index is handed out once. */
    KlyEntity n[4];
    for (int i = 0; i < 4; ++i) n[i] = kly_entity_new(ecs);
    for (int i = 0; i < 4; ++i)
        for (int j = i + 1; j < 4; ++j) KLY_EXPECT(kly_entity_index(n[i]) != kly_entity_index(n[j]));
    KLY_EXPECT_EQ_INT(kly_entity_count(ecs), 5);
    kly_ecs_destroy(ecs);
}

/* Cascades are walked with an explicit stack and pair targets are indexed:
 * a 100k-link ChildOf chain (one table per link) deletes without deep
 * recursion or a scan of every table per link. */
KLY_TEST(ecs_cascade_delete_long_chain) {
    KlyEcs *ecs = make_ecs(NULL);
    enum { N = 100000 };
    KlyEntity *chain = kly_alloc(sizeof(KlyEntity) * N);
    chain[0] = kly_entity_new(ecs);
    for (uint32_t i = 1; i < N; ++i) {
        chain[i] = kly_entity_new(ecs);
        kly_add_id(ecs, chain[i], kly_pair(KLY_ID(ChildOf), chain[i - 1]));
    }
    KlyEntity bystander = kly_entity_new(ecs);
    kly_entity_delete(ecs, chain[1]);
    KLY_EXPECT(kly_entity_alive(ecs, chain[0]));
    bool any = false;
    for (uint32_t i = 1; i < N; ++i) any |= kly_entity_alive(ecs, chain[i]);
    KLY_EXPECT(!any);
    KLY_EXPECT(kly_entity_alive(ecs, bystander));
    KLY_EXPECT_EQ_INT(kly_entity_count(ecs), 2);
    kly_free(chain);
    kly_ecs_destroy(ecs);
}

/* Empty tables are freed after KLY_ECS_TABLE_IDLE_TICKS ticks: a deleted
 * ChildOf chain (one table per link) brings the table count back to the
 * baseline, queries made before and after see the right tables, and the
 * slots are reused by the next tables. */
static uint32_t query_rows(KlyEcs *ecs, KlyQuery *q) {
    uint32_t n = 0;
    KlyIter it = kly_query_iter(ecs, q);
    while (kly_query_next(&it)) n += it.count;
    return n;
}

KLY_TEST(ecs_empty_tables_are_freed_after_a_while) {
    KlyEcs *ecs = make_ecs(NULL);
    KlyQuery *pos = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(Pos), KLY_ACCESS_READ } } });
    KlyQuery *kids = kly_query_new(
        ecs, &(KlyQueryDesc){ .terms = { { kly_pair_wildcard(KLY_ID(ChildOf)), KLY_ACCESS_NONE } } });
    KlyEntity bystander = kly_entity_new(ecs);
    kly_set(ecs, bystander, Pos, { 1, 2 });
    uint32_t baseline = kly_ecs_table_count(ecs);
    enum { N = 3000 };
    KlyEntity *chain = kly_alloc(sizeof(KlyEntity) * N);
    for (int round = 0; round < 2; ++round) {
        chain[0] = kly_entity_new(ecs);
        kly_set(ecs, chain[0], Pos, { 0, 0 });
        for (uint32_t i = 1; i < N; ++i) {
            chain[i] = kly_entity_new(ecs);
            kly_set(ecs, chain[i], Pos, { (float)i, 0 });
            kly_add_id(ecs, chain[i], kly_pair(KLY_ID(ChildOf), chain[i - 1]));
        }
        KLY_EXPECT(kly_ecs_table_count(ecs) >= baseline + N - 1);
        KLY_EXPECT_EQ_INT(query_rows(ecs, pos), N + 1);
        KLY_EXPECT_EQ_INT(query_rows(ecs, kids), N - 1);
        kly_entity_delete(ecs, chain[0]);
        KLY_EXPECT_EQ_INT(kly_entity_count(ecs), 1);
        /* not right away: a table emptied now may be refilled next tick */
        kly_ecs_progress(ecs, 1.0f / 60);
        KLY_EXPECT(kly_ecs_table_count(ecs) >= baseline + N - 1);
        for (int t = 0; t < 2 * KLY_ECS_TABLE_IDLE_TICKS; ++t) kly_ecs_progress(ecs, 1.0f / 60);
        KLY_EXPECT(kly_ecs_table_count(ecs) <= baseline + 1);
        KLY_EXPECT_EQ_INT(query_rows(ecs, pos), 1);
        KLY_EXPECT_EQ_INT(query_rows(ecs, kids), 0);
    }
    /* a query made now matches only live tables, and new tables work */
    KlyQuery *late = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(Pos), KLY_ACCESS_READ } } });
    KlyEntity child = kly_entity_new(ecs);
    kly_set(ecs, child, Pos, { 5, 5 });
    kly_add_id(ecs, child, kly_pair(KLY_ID(ChildOf), bystander));
    KLY_EXPECT_EQ_INT(query_rows(ecs, late), 2);
    KLY_EXPECT_EQ_INT(query_rows(ecs, kids), 1);
    kly_entity_delete(ecs, bystander); /* cascades through the rebuilt target list */
    KLY_EXPECT(!kly_entity_alive(ecs, child));
    KLY_EXPECT_EQ_INT(kly_entity_count(ecs), 0);
    kly_free(chain);
    kly_query_free(ecs, late);
    kly_query_free(ecs, kids);
    kly_query_free(ecs, pos);
    kly_ecs_destroy(ecs);
}

/* A reused table slot doesn't change iteration order: queries visit tables
 * in creation order, not by slot. A table made again for an archetype whose
 * table was collected is a new table and comes after every live one; without
 * the collection the old (empty) table is still there and keeps its place. */
static uint32_t query_order(KlyEcs *ecs, KlyQuery *q, KlyEntity *out, uint32_t cap) {
    uint32_t n = 0;
    KlyIter it = kly_query_iter(ecs, q);
    while (kly_query_next(&it))
        for (uint32_t i = 0; i < it.count; ++i)
            if (n < cap) out[n++] = it.entities[i];
    return n;
}

KLY_TEST(ecs_reused_table_slots_keep_iteration_order) {
    for (int run = 0; run < 3; ++run) {
        bool collect = run != 2; /* the last run never collects */
        KlyEcs *ecs = make_ecs(NULL);
        KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(Pos), KLY_ACCESS_READ } } });
        KlyEntity a = kly_entity_new(ecs), b = kly_entity_new(ecs), c = kly_entity_new(ecs);
        kly_set(ecs, a, Pos, { 1, 0 });
        kly_set(ecs, b, Pos, { 2, 0 });
        kly_set(ecs, b, Vel, { 0, 1 });
        kly_set(ecs, c, Pos, { 3, 0 });
        kly_add(ecs, c, Enemy);
        uint32_t before = kly_ecs_table_count(ecs);
        kly_entity_delete(ecs, b); /* empties {Pos, Vel} */
        if (collect) {
            KLY_EXPECT(kly_ecs_collect_tables(ecs) >= 1);
            KLY_EXPECT(kly_ecs_table_count(ecs) < before);
        }
        KlyEntity d = kly_entity_new(ecs); /* {Pos, Label}: takes the freed slot */
        kly_set(ecs, d, Pos, { 4, 0 });
        kly_set(ecs, d, Label, { .text = "d" });
        KlyEntity e = kly_entity_new(ecs); /* {Pos, Vel} again, through a dropped edge */
        kly_set(ecs, e, Pos, { 5, 0 });
        kly_set(ecs, e, Vel, { 1, 1 });
        KLY_EXPECT(kly_has(ecs, e, Vel) && kly_get(ecs, e, Pos)->x == 5);
        KLY_EXPECT_EQ_INT(kly_ecs_table_count(ecs), before + 1);
        /* collected: {Pos, Vel} is new and last; kept: it has its old place */
        KlyEntity want_collected[4] = { a, c, d, e }, want_kept[4] = { a, e, c, d };
        const KlyEntity *want = collect ? want_collected : want_kept;
        KlyEntity got[8], late_got[8];
        KLY_EXPECT_EQ_INT(query_order(ecs, q, got, 8), 4);
        KlyQuery *late = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(Pos), KLY_ACCESS_READ } } });
        KLY_EXPECT_EQ_INT(query_order(ecs, late, late_got, 8), 4);
        for (uint32_t i = 0; i < 4; ++i) {
            KLY_EXPECT_EQ_U64(got[i], want[i]);
            KLY_EXPECT_EQ_U64(late_got[i], want[i]);
        }
        kly_query_free(ecs, late);
        kly_query_free(ecs, q);
        kly_ecs_destroy(ecs);
    }
}

/* Collection is part of the operations: it never changes what a query
 * visits at the moment it runs (only empty tables go, the rest keep their
 * relative order), two runs of the same operations and collections visit
 * the same entities in the same order through archetypes freed and
 * recreated many times, and deletes cascade alike (same handles
 * afterwards). */
static uint64_t order_digest(KlyEcs *ecs, KlyQuery *q) {
    uint64_t h = 1469598103934665603ull;
    KlyIter it = kly_query_iter(ecs, q);
    while (kly_query_next(&it))
        for (uint32_t i = 0; i < it.count; ++i) h = (h ^ it.entities[i]) * 1099511628211ull;
    return h;
}

KLY_TEST(ecs_table_collection_keeps_iteration_order) {
    uint64_t digests[2][40];
    for (int run = 0; run < 2; ++run) {
        KlyEcs *ecs = make_ecs(NULL);
        KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(Pos), KLY_ACCESS_READ } } });
        KlyQuery *late = NULL;
        KlyEntity root = kly_entity_new(ecs);
        kly_set(ecs, root, Pos, { 0, 0 });
        KlyEntity live[16] = { 0 };
        uint32_t collected = 0;
        for (int step = 0; step < 40; ++step) {
            /* a rotating mix of archetypes: some emptied, some refilled */
            uint32_t slot = (uint32_t)(step * 7) % 16;
            if (live[slot] && kly_entity_alive(ecs, live[slot])) kly_entity_delete(ecs, live[slot]);
            KlyEntity e = kly_entity_new(ecs);
            kly_set(ecs, e, Pos, { (float)step, 0 });
            if (step % 3 == 0) kly_set(ecs, e, Vel, { 1, 0 });
            if (step % 4 == 1) kly_add(ecs, e, Enemy);
            if (step % 5 == 2) kly_set(ecs, e, Label, { .text = "x" });
            if (step % 2) kly_add_id(ecs, e, kly_pair(KLY_ID(ChildOf), root));
            live[slot] = e;
            if (step % 6 == 5)
                for (uint32_t k = 0; k < 16; ++k)
                    if (live[k] && kly_entity_alive(ecs, live[k]) && k % 2) kly_entity_delete(ecs, live[k]);
            uint64_t pre = order_digest(ecs, q);
            if (step % 2 == 0) collected += kly_ecs_collect_tables(ecs);
            digests[run][step] = order_digest(ecs, q);
            KLY_EXPECT_EQ_U64(digests[run][step], pre);
            if (step == 20) late = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(Pos), KLY_ACCESS_READ } } });
            if (late) KLY_EXPECT_EQ_U64(order_digest(ecs, late), digests[run][step]);
        }
        KLY_EXPECT(collected > 0);
        kly_entity_delete(ecs, root); /* cascades through the target lists */
        KlyEntity after = kly_entity_new(ecs);
        digests[run][39] ^= after;
        kly_query_free(ecs, late);
        kly_query_free(ecs, q);
        kly_ecs_destroy(ecs);
    }
    for (int i = 0; i < 40; ++i) KLY_EXPECT_EQ_U64(digests[0][i], digests[1][i]);
}

/* A session making ever new archetypes (a pair per target: one table per
 * parent) keeps bookkeeping for its live tables only: once their tables are
 * collected nothing of those archetypes is left, at any count. */
KLY_TEST(ecs_collected_archetypes_leave_nothing_behind) {
    KlyEcs *ecs = make_ecs(NULL);
    kly_entity_new(ecs);
    uint32_t base_tables = 0;
    for (int round = 0; round < 3000; ++round) {
        KlyEntity parent = kly_entity_new(ecs);
        kly_set(ecs, parent, Pos, { 0, 0 });
        KlyEntity child = kly_entity_new(ecs);
        kly_add_id(ecs, child, kly_pair(KLY_ID(ChildOf), parent));
        kly_set(ecs, child, Vel, { 1, 0 });
        kly_entity_delete(ecs, parent); /* cascades to the child */
        if (round % 16 == 15) kly_ecs_collect_tables(ecs);
        if (round == 15) base_tables = ecs->tables.len;
    }
    kly_ecs_collect_tables(ecs);
    KLY_EXPECT(base_tables > 0);
    KLY_EXPECT(ecs->tables.len <= base_tables);  /* slots are reused */
    KLY_EXPECT(ecs->table_order.len < 8);
    KLY_EXPECT(ecs->table_by_hash.count < 8);
    KLY_EXPECT(ecs->target_uses.len < 8);
    KLY_EXPECT(ecs->target_tables.count < 8);
    kly_ecs_destroy(ecs);
}

#define LIKES_FIELDS(F) F(float, amount, KLY_NONE) F(uint64_t, via, KLY_ENTITY_REF)
KLY_COMPONENT(Likes, LIKES_FIELDS)
KLY_COMPONENT_IMPL(Likes, LIKES_FIELDS)
#define OWNER_FIELDS(F) F(uint64_t, who, KLY_ENTITY_REF) F(uint64_t, other, KLY_ENTITY_REF) F(int32_t, n, KLY_NONE)
KLY_COMPONENT(Owner, OWNER_FIELDS)
KLY_COMPONENT_IMPL(Owner, OWNER_FIELDS)
#define WATCH_FIELDS(F) F(uint64_t, target, KLY_ENTITY_REF)
KLY_COMPONENT(Watch, WATCH_FIELDS)
KLY_COMPONENT_IMPL(Watch, WATCH_FIELDS)

typedef struct RelocLog {
    KlyEntity from[8], to[8];
    int order[8];
    uint32_t n;
} RelocLog;
static void reloc_first(KlyEcs *ecs, KlyEntity from, KlyEntity to, void *user) {
    RelocLog *l = user;
    KLY_EXPECT(!kly_entity_alive(ecs, from) && kly_entity_alive(ecs, to));
    /* the ECS side is already done when hooks run */
    KLY_EXPECT(kly_get(ecs, to, Pos) != NULL);
    l->from[l->n] = from, l->to[l->n] = to, l->order[l->n] = 1, l->n++;
}
static void reloc_second(KlyEcs *ecs, KlyEntity from, KlyEntity to, void *user) {
    KLY_UNUSED(ecs);
    RelocLog *l = user;
    l->from[l->n] = from, l->to[l->n] = to, l->order[l->n] = 2, l->n++;
}

/* Relocating a relation target: every pair naming it is renamed (holders
 * keep their pair data and other values, queries on the pair or a wildcard
 * see them), KlyEntity fields follow (table and sparse components, pair
 * data), a self-pair follows too, deleting the moved target cascades
 * through the renamed pairs, and hooks run once each, in order, after the
 * ECS side is done. */
KLY_TEST(ecs_relocate_renames_pairs_and_entity_fields) {
    KlyEcs *ecs = make_ecs(NULL);
    kly_register(ecs, Likes);
    kly_register(ecs, Owner);
    kly_register_flags(ecs, Watch, KLY_COMPONENT_SPARSE);
    RelocLog log = { 0 };
    kly_ecs_add_relocate_hook(ecs, reloc_first, &log);
    kly_ecs_add_relocate_hook(ecs, reloc_second, &log);
    kly_ecs_add_relocate_hook(ecs, reloc_first, &log); /* once */
    KlyEntity t = kly_entity_new(ecs), other = kly_entity_new(ecs);
    kly_set(ecs, t, Pos, { 7, 8 });
    kly_add_id(ecs, t, kly_pair(KLY_ID(Likes), t)); /* a self-pair */
    KlyEntity kids[5];
    for (int i = 0; i < 5; ++i) {
        kids[i] = kly_entity_new(ecs);
        kly_set(ecs, kids[i], Pos, { (float)i, 0 });
        if (i % 2) kly_set(ecs, kids[i], Vel, { 1, (float)i });
        kly_add_id(ecs, kids[i], kly_pair(KLY_ID(ChildOf), t));
        Likes lk = { (float)i * 0.5f, t };
        kly_set_id(ecs, kids[i], kly_pair(KLY_ID(Likes), t), &lk);
        kly_set(ecs, kids[i], Owner, { .who = t, .other = other, .n = i });
        kly_set(ecs, kids[i], Watch, { t });
    }
    KlyEntity moved = kly_entity_relocate(ecs, t);
    KLY_REQUIRE(moved && moved != t && kly_entity_index(moved) != kly_entity_index(t));
    KLY_EXPECT(!kly_entity_alive(ecs, t) && kly_entity_alive(ecs, moved));
    KLY_EXPECT(kly_get(ecs, moved, Pos)->x == 7);
    KLY_EXPECT(kly_has_id(ecs, moved, kly_pair(KLY_ID(Likes), moved)));
    for (int i = 0; i < 5; ++i) {
        KlyEntity k = kids[i];
        KLY_EXPECT(kly_entity_alive(ecs, k));
        KLY_EXPECT_EQ_U64(kly_target(ecs, k, KLY_ID(ChildOf), 0), moved);
        KLY_EXPECT(!kly_has_id(ecs, k, kly_pair(KLY_ID(ChildOf), t)));
        const Likes *lk = kly_get_id(ecs, k, kly_pair(KLY_ID(Likes), moved));
        KLY_REQUIRE(lk);
        KLY_EXPECT(lk->amount == (float)i * 0.5f);
        KLY_EXPECT_EQ_U64(lk->via, moved);
        KLY_EXPECT(kly_get(ecs, k, Pos)->x == (float)i);
        KLY_EXPECT(kly_has(ecs, k, Vel) == (i % 2 == 1));
        const Owner *o = kly_get(ecs, k, Owner);
        KLY_EXPECT_EQ_U64(o->who, moved);
        KLY_EXPECT_EQ_U64(o->other, other);
        KLY_EXPECT_EQ_INT(o->n, i);
        KLY_EXPECT_EQ_U64(kly_get(ecs, k, Watch)->target, moved);
    }
    KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { kly_pair(KLY_ID(ChildOf), moved), KLY_ACCESS_NONE } } });
    KlyQuery *wild = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { kly_pair_wildcard(KLY_ID(ChildOf)), KLY_ACCESS_NONE } } });
    KlyEntity got[8];
    KLY_EXPECT_EQ_INT(query_order(ecs, q, got, 8), 5);
    KLY_EXPECT_EQ_INT(query_order(ecs, wild, got, 8), 5);
    KLY_EXPECT_EQ_INT(log.n, 2);
    KLY_EXPECT(log.order[0] == 1 && log.order[1] == 2);
    KLY_EXPECT(log.from[0] == t && log.to[0] == moved && log.from[1] == t && log.to[1] == moved);
    /* a cascade through the renamed pairs */
    kly_entity_delete(ecs, moved);
    for (int i = 0; i < 5; ++i) KLY_EXPECT(!kly_entity_alive(ecs, kids[i]));
    KLY_EXPECT(kly_entity_alive(ecs, other));
    /* the old index, reused, isn't a target of anything */
    KlyEntity reuse = kly_entity_new(ecs);
    KlyEntity holder = kly_entity_new(ecs);
    kly_add_id(ecs, holder, kly_pair(KLY_ID(ChildOf), reuse));
    kly_entity_delete(ecs, reuse);
    KLY_EXPECT(!kly_entity_alive(ecs, holder));
    kly_ecs_remove_relocate_hook(ecs, reloc_first, &log);
    KlyEntity plain = kly_entity_new(ecs);
    KLY_REQUIRE(kly_entity_relocate(ecs, plain));
    KLY_EXPECT_EQ_INT(log.n, 3);
    KLY_EXPECT(log.order[2] == 2);
    kly_query_free(ecs, wild);
    kly_query_free(ecs, q);
    kly_ecs_destroy(ecs);
}

#define MARKED_FIELDS(F) F(uint64_t, tick, KLY_NONE) F(uint64_t, check, KLY_NONE)
KLY_COMPONENT(Marked, MARKED_FIELDS)
KLY_COMPONENT_IMPL(Marked, MARKED_FIELDS)

/* Copying a sparse component's value from one entity to another: adding the
 * destination may grow the storage the source pointer points into. */
KLY_TEST(ecs_set_from_sparse_value_of_same_component) {
    KlyEcs *ecs = make_ecs(NULL);
    kly_register_flags(ecs, Marked, KLY_COMPONENT_SPARSE);
    KlyEntity src = kly_entity_new(ecs);
    kly_set(ecs, src, Marked, { 0x1122334455667788ull, 0x99aabbccddeeff00ull });
    for (int round = 0; round < 6; ++round) {
        /* Fill the storage so the next add has to grow it. */
        for (uint32_t n = kly_sparse_count(ecs, KLY_ID(Marked)); n < (16u << round); ++n)
            kly_set(ecs, kly_entity_new(ecs), Marked, { 1, 1 });
        KlyEntity dst = kly_entity_new(ecs);
        kly_set_id(ecs, dst, KLY_ID(Marked), kly_get(ecs, src, Marked));
        const Marked *m = kly_get(ecs, dst, Marked);
        KLY_REQUIRE(m);
        KLY_EXPECT_EQ_U64(m->tick, 0x1122334455667788ull);
        KLY_EXPECT_EQ_U64(m->check, 0x99aabbccddeeff00ull);
    }
    kly_ecs_destroy(ecs);
}

/* A system that waits on the job system may run another system's job on its
 * own thread meanwhile; afterwards its commands must still be deferred. */
static _Atomic int g_blocker_started, g_blocker_release;
static void blocker_job(void *arg) {
    KLY_UNUSED(arg);
    g_blocker_started = 1;
    while (!g_blocker_release) kly_thread_yield();
}
static void noop_job(void *arg) { KLY_UNUSED(arg); }
static KlyJobSystem *g_wait_jobs;
static int g_waiter_deferred = -1;
static void sys_waits_on_jobs(KlyIter *it) {
    KlyJobCounter c = { 0 };
    kly_job_submit(g_wait_jobs, noop_job, NULL, KLY_JOB_HIGH, &c);
    kly_job_wait(g_wait_jobs, &c);
    g_waiter_deferred = kly_ecs_is_deferred(it->ecs);
    for (uint32_t i = 0; i < it->count; ++i) kly_add(it->ecs, it->entities[i], Enemy);
    g_blocker_release = 1;
}
static void sys_nothing(KlyIter *it) { KLY_UNUSED(it); }

KLY_TEST(ecs_system_commands_stay_deferred_across_job_waits) {
    KlyJobSystem *js = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = 1 });
    g_wait_jobs = js;
    g_blocker_started = g_blocker_release = 0;
    g_waiter_deferred = -1;
    KlyEcs *ecs = make_ecs(js);
    kly_system_register(ecs, &(KlySystemDesc){ .name = "other", .phase = KLY_PHASE_UPDATE, .fn = sys_nothing,
                                                .query = { .terms = { { KLY_ID(Vel), KLY_ACCESS_READ } } } });
    kly_system_register(ecs, &(KlySystemDesc){ .name = "waiter", .phase = KLY_PHASE_UPDATE, .fn = sys_waits_on_jobs,
                                                .main_thread = true,
                                                .query = { .terms = { { KLY_ID(Pos), KLY_ACCESS_READ } } } });
    uint32_t lv[2];
    kly_ecs_phase_levels(ecs, KLY_PHASE_UPDATE, lv, 2);
    KLY_REQUIRE(lv[0] == lv[1]); /* same level: "other" is queued as a job */
    KlyEntity e = kly_entity_new(ecs);
    kly_set(ecs, e, Pos, { 0, 0 });
    /* Keep the only worker busy so the waiting system picks up "other". */
    KlyJobCounter bc = { 0 };
    kly_job_submit(js, blocker_job, NULL, KLY_JOB_HIGH, &bc);
    while (!g_blocker_started) kly_thread_yield();
    kly_ecs_run_phase(ecs, KLY_PHASE_UPDATE, 0.0f);
    g_blocker_release = 1;
    kly_job_wait(js, &bc);
    KLY_EXPECT_EQ_INT(g_waiter_deferred, 1);
    KLY_EXPECT(kly_has(ecs, e, Enemy));
    kly_ecs_destroy(ecs);
    kly_jobs_destroy(js);
}

/* ---- property test: random operations against a simple model ---- */

typedef struct ModelEnt {
    KlyEntity e;
    bool alive, has_pos, enemy, sel, has_label;
    float x;
    int parent; /* slot, or -1 */
    uint32_t label;
} ModelEnt;

static void model_kill(ModelEnt *m, int n, int slot) {
    if (!m[slot].alive) return;
    m[slot].alive = false;
    for (int i = 0; i < n; ++i)
        if (m[i].alive && m[i].parent == slot) model_kill(m, n, i); /* ChildOf cascades */
}

KLY_TEST(ecs_random_operations_match_model) {
    enum { SLOTS = 96, STEPS = 6000 };
    KlyEcs *ecs = make_ecs(NULL);
    ModelEnt m[SLOTS];
    memset(m, 0, sizeof m);
    int n = 0;
    KlyRng rng = kly_rng_seed(0xec5, 9);
    char text[32];
    for (int step = 0; step < STEPS; ++step) {
        int s = n ? (int)kly_rng_below(&rng, (uint32_t)n) : -1;
        uint32_t op = n < 4 ? 0 : kly_rng_below(&rng, 10);
        if (op == 0 && n < SLOTS) {
            m[n] = (ModelEnt){ .e = kly_entity_new(ecs), .alive = true, .parent = -1 };
            n++;
            continue;
        }
        if (s < 0 || !m[s].alive) continue;
        KlyEntity e = m[s].e;
        switch (op) {
        case 1:
            if (kly_rng_below(&rng, 4) == 0) {
                kly_entity_delete(ecs, e);
                model_kill(m, n, s);
            }
            break;
        case 2:
            m[s].x = (float)kly_rng_below(&rng, 1000);
            m[s].has_pos = true;
            kly_set(ecs, e, Pos, { m[s].x, -m[s].x });
            break;
        case 3:
            kly_remove(ecs, e, Pos);
            m[s].has_pos = false;
            break;
        case 4:
            if (m[s].enemy) kly_remove(ecs, e, Enemy);
            else kly_add(ecs, e, Enemy);
            m[s].enemy = !m[s].enemy;
            break;
        case 5:
            if (m[s].sel) kly_remove(ecs, e, Selected);
            else kly_add(ecs, e, Selected);
            m[s].sel = !m[s].sel;
            break;
        case 6: {
            int p = (int)kly_rng_below(&rng, (uint32_t)n);
            if (!m[p].alive) break;
            kly_add_id(ecs, e, kly_pair(KLY_ID(ChildOf), m[p].e)); /* exclusive: replaces */
            m[s].parent = p;
            break;
        }
        case 7:
            kly_remove_id(ecs, e, kly_pair_wildcard(KLY_ID(ChildOf)));
            m[s].parent = -1;
            break;
        case 8:
            m[s].label = kly_rng_u32(&rng);
            m[s].has_label = true;
            snprintf(text, sizeof text, "L%u", m[s].label);
            kly_set(ecs, e, Label, { .text = text });
            break;
        default: { /* copy a component from another entity */
            int o = (int)kly_rng_below(&rng, (uint32_t)n);
            if (!m[o].alive || !m[o].has_label) break;
            kly_set_id(ecs, e, KLY_ID(Label), kly_get(ecs, m[o].e, Label));
            m[s].label = m[o].label;
            m[s].has_label = true;
            break;
        }
        }
        bool ok = true;
        uint32_t alive = 0;
        for (int i = 0; i < n; ++i) {
            const ModelEnt *me = &m[i];
            ok &= kly_entity_alive(ecs, me->e) == me->alive;
            if (!me->alive) continue;
            alive++;
            const Pos *p = kly_get(ecs, me->e, Pos);
            ok &= (p != NULL) == me->has_pos;
            if (p && me->has_pos) ok &= p->x == me->x && p->y == -me->x;
            ok &= kly_has(ecs, me->e, Enemy) == me->enemy;
            ok &= kly_has(ecs, me->e, Selected) == me->sel;
            ok &= kly_target(ecs, me->e, KLY_ID(ChildOf), 0) == (me->parent >= 0 ? m[me->parent].e : 0);
            const Label *l = kly_get(ecs, me->e, Label);
            ok &= (l != NULL) == me->has_label;
            if (l && me->has_label) {
                snprintf(text, sizeof text, "L%u", me->label);
                ok &= l->text && strcmp(l->text, text) == 0;
            }
        }
        ok &= kly_entity_count(ecs) == alive;
        if (!ok) {
            kly_test_fail(__FILE__, __LINE__, "ECS diverged from the model at step %d (op %u)", step, op);
            break;
        }
    }
    kly_ecs_destroy(ecs);
}
