/* ECS micro-benchmarks. Run with: zig build bench -Doptimize=ReleaseFast */
#include "kly/ecs.h"
#include "kly/job.h"
#include "kly/thread.h"

#include <stdio.h>

#define POS_FIELDS(F) F(float, x, KLY_NONE) F(float, y, KLY_NONE) F(float, z, KLY_NONE)
KLY_COMPONENT(BPos, POS_FIELDS)
KLY_COMPONENT_IMPL(BPos, POS_FIELDS)
#define VEL_FIELDS(F) F(float, x, KLY_NONE) F(float, y, KLY_NONE) F(float, z, KLY_NONE)
KLY_COMPONENT(BVel, VEL_FIELDS)
KLY_COMPONENT_IMPL(BVel, VEL_FIELDS)
KLY_TAG(BTag)
KLY_TAG_IMPL(BTag)

static double ms_since(uint64_t t0) { return (double)(kly_time_ns() - t0) / 1e6; }

static void integrate(KlyIter *it) {
    BPos *p = kly_field(it, BPos, 0);
    const BVel *v = kly_field(it, BVel, 1);
    for (uint32_t i = 0; i < it->count; ++i) {
        p[i].x += v[i].x * it->dt;
        p[i].y += v[i].y * it->dt;
        p[i].z += v[i].z * it->dt;
    }
}

int main(void) {
    enum { N = 1000000 };
    KlyJobSystem *js = kly_jobs_create(NULL);
    KlyEcs *ecs = kly_ecs_create(&(KlyEcsDesc){ .jobs = js });
    kly_register(ecs, BPos);
    kly_register(ecs, BVel);
    kly_register(ecs, BTag);
    KlyEntity *es = kly_alloc(sizeof(KlyEntity) * N);

    uint64_t t0 = kly_time_ns();
    for (int i = 0; i < N; ++i) es[i] = kly_entity_new(ecs);
    printf("create %d entities:            %8.2f ms\n", N, ms_since(t0));

    t0 = kly_time_ns();
    for (int i = 0; i < N; ++i) {
        kly_set(ecs, es[i], BPos, { (float)i, 0, 0 });
        kly_set(ecs, es[i], BVel, { 1, 2, 3 });
    }
    printf("set 2 components each:           %8.2f ms\n", ms_since(t0));

    KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = {
        { KLY_ID(BPos), KLY_ACCESS_WRITE }, { KLY_ID(BVel), KLY_ACCESS_READ } } });
    t0 = kly_time_ns();
    for (int rep = 0; rep < 10; ++rep) {
        KlyIter it = kly_query_iter(ecs, q);
        it.dt = 1.0f / 60.0f;
        while (kly_query_next(&it)) integrate(&it);
    }
    printf("query iterate x10 (1M rows):     %8.2f ms  (%.2f ns/row)\n", ms_since(t0), ms_since(t0) * 1e6 / (10.0 * N));
    kly_query_free(ecs, q);

    t0 = kly_time_ns();
    for (int i = 0; i < N; i += 2) kly_add(ecs, es[i], BTag);
    for (int i = 0; i < N; i += 2) kly_remove(ecs, es[i], BTag);
    printf("add+remove tag on 500k:          %8.2f ms\n", ms_since(t0));

    t0 = kly_time_ns();
    kly_ecs_defer_begin(ecs);
    for (int i = 0; i < N; i += 2) kly_add(ecs, es[i], BTag);
    kly_ecs_defer_end(ecs);
    printf("deferred add tag on 500k+flush:  %8.2f ms\n", ms_since(t0));

    kly_system_register(ecs, &(KlySystemDesc){ .name = "integrate", .phase = KLY_PHASE_UPDATE, .fn = integrate,
        .multi_threaded = true,
        .query = { .terms = { { KLY_ID(BPos), KLY_ACCESS_WRITE }, { KLY_ID(BVel), KLY_ACCESS_READ } } } });
    kly_ecs_progress(ecs, 1.0f / 60.0f); /* warm */
    t0 = kly_time_ns();
    for (int rep = 0; rep < 10; ++rep) kly_ecs_progress(ecs, 1.0f / 60.0f);
    printf("progress x10, parallel (%u thr): %8.2f ms\n", kly_jobs_worker_count(js) + 1, ms_since(t0));

    t0 = kly_time_ns();
    uint64_t h = kly_ecs_state_hash(ecs);
    printf("state hash (1M entities):        %8.2f ms  [%016llx]\n", ms_since(t0), (unsigned long long)h);

    t0 = kly_time_ns();
    for (int i = 0; i < N; ++i) kly_entity_delete(ecs, es[i]);
    printf("delete %d entities:            %8.2f ms\n", N, ms_since(t0));

    kly_free(es);
    kly_ecs_destroy(ecs);
    kly_jobs_destroy(js);
    return 0;
}
