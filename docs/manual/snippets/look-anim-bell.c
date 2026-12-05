/* A game module that drives an animation graph's parameters, the way the
 * example's JacGreeter does: every tick it tells each bell's animator how
 * far the player is (`distance`, a float), whether the player is close
 * (`near`, a bool) and, when the player presses Jump close by, fires the
 * `ring` trigger. The graph (a .kgraph of the animation type) declares the
 * three parameters; this code only sets them by name. */
#include "kly/runtime.h"

#include <math.h>
#include <stdlib.h>

KLY_MODULE_DECLARE()

// [component]
#define BELL_FIELDS(F)                                       \
    F(float, radius, KLY_RANGE(0.0, 100.0) KLY_UNITS("m"))  \
    F(uint32_t, rings, KLY_READ_ONLY)
KLY_COMPONENT(Bell, BELL_FIELDS)
KLY_COMPONENT_IMPL(Bell, BELL_FIELDS)
// [/component]

typedef struct BellModule {
    KlyModuleCtx *ctx;
    const KlyGameApi *g;
    KlyQuery *bells;
} BellModule;

// [system]
static void bell_system(KlyIter *it) {
    BellModule *m = it->ctx;
    const KlyModuleApi *api = m->ctx->api;
    KlyRuntime *rt = m->g->rt;
    KlyEntity player = m->g->entity_by_guid(rt, KLY_RUNTIME_PLAYER_GUID);
    KlyWorld *pw = NULL;
    KlyDVec3 pp = { 0, 0, 0 };
    bool has_player = player && m->g->entity_world_pos(rt, player, &pw, &pp);
    bool pressed = m->g->action_pressed(rt, "jump");
    for (KlyIter q = api->query_iter(m->ctx->ecs, m->bells); api->query_next(&q);) {
        Bell *b = kly_field(&q, Bell, 0);
        for (uint32_t i = 0; i < q.count; ++i) {
            KlyEntity e = q.entities[i];
            KlyWorld *bw;
            KlyDVec3 bp;
            float d = 1000.0f; /* far away when the player is elsewhere */
            if (has_player && m->g->entity_world_pos(rt, e, &bw, &bp) && bw == pw) {
                double dx = pp.x - bp.x, dz = pp.z - bp.z;
                d = (float)sqrt(dx * dx + dz * dz);
            }
            bool near = d <= b[i].radius;
            /* Parameters set now are read by the animator at the next tick. */
            m->g->animator_set(rt, e, "distance", d);
            m->g->animator_set(rt, e, "near", near ? 1.0f : 0.0f);
            if (near && pressed) {
                m->g->animator_set(rt, e, "ring", 1.0f); /* a trigger: consumed by the transition that reads it */
                b[i].rings++;
            }
        }
    }
}
// [/system]

// [load]
KLY_EXPORT void kly_module_load(KlyModuleCtx *ctx) {
    const KlyGameApi *g = ctx->host_user;
    if (!g || g->version != KLY_GAME_API_VERSION || g->size < sizeof(KlyGameApi)) {
        kly_mod_logf(ctx, KLY_LOG_ERROR, "bells need the runtime's game API version %u", KLY_GAME_API_VERSION);
        return;
    }
    KLY_MODULE_REGISTER(ctx, Bell);
    BellModule *m = calloc(1, sizeof *m);
    if (!m) return;
    m->ctx = ctx;
    m->g = g;
    m->bells = ctx->api->query_new(ctx->ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(Bell), KLY_ACCESS_WRITE, KLY_OPER_AND } } });
    ctx->module_user = m;
    ctx->api->system_register(ctx, &(KlySystemDesc){ .name = "bells", .phase = KLY_PHASE_UPDATE, .fn = bell_system,
                                                     .ctx = m, .main_thread = true });
}

KLY_EXPORT void kly_module_unload(KlyModuleCtx *ctx) {
    BellModule *m = ctx->module_user;
    if (!m) return;
    ctx->api->query_free(ctx->ecs, m->bells);
    free(m);
}
// [/load]
