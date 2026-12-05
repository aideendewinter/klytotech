/* src/wander/wander.c: entities that stroll to random points around where
 * they started, deterministically (docs/manual/gameplay/replays.md).
 *
 * Game modules link no engine symbols, and kly/rng.h's functions are
 * engine symbols, so a module can't call kly_rng_stream. This module keeps
 * its own generator state in a component field instead: saved with the
 * game, part of the replay digest, and seeded from the entity's GUID. */
// [head]
#include "kly/module.h"

#include <math.h>

KLY_MODULE_DECLARE()

KLY_MODULE_USES(KlyTransform)
KLY_MODULE_USES(KlyGuid)
// [/head]

// [component]
#define WANDER_FIELDS(F)                                     \
    F(float, radius, KLY_RANGE(0.0, 50.0) KLY_UNITS("m"))    \
    F(float, speed, KLY_RANGE(0.0, 20.0) KLY_UNITS("m/s"))   \
    F(KlyVec3, target, KLY_READ_ONLY KLY_UNITS("m"))         \
    F(KlyVec3, home, KLY_HIDDEN KLY_UNITS("m"))              \
    F(uint64_t, rng, KLY_HIDDEN)                             \
    F(bool, ready, KLY_HIDDEN)
KLY_COMPONENT(Wander, WANDER_FIELDS)
KLY_COMPONENT_IMPL(Wander, WANDER_FIELDS)
// [/component]

// [rng]
/* SplitMix64: one 64-bit word of state, the same numbers on every run. */
static uint64_t mix_next(uint64_t *state) {
    uint64_t z = (*state += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

/* Uniform in [0, 1), built from integer bits. */
static float mix_unit(uint64_t *state) { return (float)(mix_next(state) >> 40) * (1.0f / 16777216.0f); }

/* A named stream per entity: FNV-1a of the name, mixed with the GUID, so
 * adding a stream with another name never shifts this one. */
static uint64_t stream_seed(const char *name, uint64_t guid) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (const char *c = name; *c; ++c) h = (h ^ (uint8_t)*c) * 0x100000001b3ull;
    uint64_t s = h ^ guid;
    return mix_next(&s);
}
// [/rng]

// [system]
static void pick_target(Wander *w) {
    float a = 6.2831853f * mix_unit(&w->rng);
    float r = w->radius * sqrtf(mix_unit(&w->rng));
    w->target = kly_v3(w->home.x + r * cosf(a), w->home.y, w->home.z + r * sinf(a));
}

static void wander_system(KlyIter *it) {
    Wander *w = kly_field(it, Wander, 0);
    KlyTransform *tr = kly_field(it, KlyTransform, 1);
    const KlyGuid *guid = kly_field(it, KlyGuid, 2);
    for (uint32_t i = 0; i < it->count; ++i) {
        if (!w[i].ready) {
            w[i].home = tr[i].pos;
            w[i].rng = stream_seed("wander", guid[i].value);
            w[i].ready = true;
            pick_target(&w[i]);
        }
        KlyVec3 to = kly_v3_sub(w[i].target, tr[i].pos);
        float d = kly_v3_len(to), step = w[i].speed * it->dt;
        if (d <= step) {
            tr[i].pos = w[i].target;
            pick_target(&w[i]);
        } else {
            tr[i].pos = kly_v3_add(tr[i].pos, kly_v3_scale(to, step / d));
        }
    }
}
// [/system]

// [load]
KLY_EXPORT void kly_module_load(KlyModuleCtx *ctx) {
    KLY_MOD_LOOKUP(ctx, KlyTransform);
    KLY_MOD_LOOKUP(ctx, KlyGuid);
    KLY_MODULE_REGISTER(ctx, Wander);
    ctx->api->system_register(ctx, &(KlySystemDesc){
        .name = "wander.walk", .phase = KLY_PHASE_UPDATE, .fn = wander_system,
        .query = { .terms = {
            { KLY_ID(Wander), KLY_ACCESS_WRITE, KLY_OPER_AND },
            { KLY_ID(KlyTransform), KLY_ACCESS_WRITE, KLY_OPER_AND },
            { KLY_ID(KlyGuid), KLY_ACCESS_READ, KLY_OPER_AND }, /* the seed needs a stable GUID */
        } },
    });
}

KLY_EXPORT void kly_module_unload(KlyModuleCtx *ctx) { (void)ctx; }
// [/load]
