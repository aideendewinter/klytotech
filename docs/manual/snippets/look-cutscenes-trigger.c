/* A game module that plays a cutscene from game code: a CutsceneTrigger
 * names a director entity (by GUID); when the player walks within `radius`
 * the director starts, once. While it plays, the Jump action skips it. Every
 * tick the module reads the timeline signals that fired and logs them. */
#include "kly/runtime.h"
#include "kly/timeline.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

KLY_MODULE_DECLARE()

KLY_MODULE_USES(KlyDirector)

// [component]
#define CUTSCENE_TRIGGER_FIELDS(F)                           \
    F(uint64_t, director, KLY_NONE)                          \
    F(float, radius, KLY_RANGE(0.0, 100.0) KLY_UNITS("m"))  \
    F(bool, fired, KLY_READ_ONLY)
KLY_COMPONENT(CutsceneTrigger, CUTSCENE_TRIGGER_FIELDS)
KLY_COMPONENT_IMPL(CutsceneTrigger, CUTSCENE_TRIGGER_FIELDS)
// [/component]

typedef struct Cutscenes {
    KlyModuleCtx *ctx;
    const KlyGameApi *g;
    KlyQuery *triggers;
} Cutscenes;

// [play]
static void trigger_system(KlyIter *it) {
    Cutscenes *c = it->ctx;
    const KlyModuleApi *api = c->ctx->api;
    KlyEcs *ecs = c->ctx->ecs;
    KlyRuntime *rt = c->g->rt;
    KlyEntity player = c->g->entity_by_guid(rt, KLY_RUNTIME_PLAYER_GUID);
    KlyWorld *pw = NULL;
    KlyDVec3 pp = { 0, 0, 0 };
    bool has_player = player && c->g->entity_world_pos(rt, player, &pw, &pp);
    for (KlyIter q = api->query_iter(ecs, c->triggers); api->query_next(&q);) {
        CutsceneTrigger *t = kly_field(&q, CutsceneTrigger, 0);
        for (uint32_t i = 0; i < q.count; ++i) {
            KlyEntity dir = c->g->entity_by_guid(rt, t[i].director);
            const KlyDirector *d = dir ? api->get_id(ecs, dir, KLY_ID(KlyDirector)) : NULL;
            if (!d) continue;
            if (d->playing) { /* playing: Jump skips to the end (retroactive signals still fire) */
                if (c->g->action_pressed(rt, "jump")) c->g->director_skip(rt, dir);
                continue;
            }
            if (t[i].fired || !has_player) continue;
            KlyWorld *tw;
            KlyDVec3 tp;
            if (!c->g->entity_world_pos(rt, q.entities[i], &tw, &tp) || tw != pw) continue;
            double dx = pp.x - tp.x, dz = pp.z - tp.z;
            if (dx * dx + dz * dz > (double)t[i].radius * t[i].radius) continue;
            t[i].fired = true;
            c->g->director_play(rt, dir); /* from the start if it had finished */
        }
    }
}
// [/play]

// [signals]
static void signal_system(KlyIter *it) {
    Cutscenes *c = it->ctx;
    const char *name;
    KlyEntity director;
    /* The signals fired in this tick, in order; false past the last. */
    for (uint32_t i = 0; c->g->timeline_signal(c->g->rt, i, &name, &director); ++i) {
        if (strcmp(name, "intro_done") == 0) kly_mod_logf(c->ctx, KLY_LOG_INFO, "the intro has finished");
        else kly_mod_logf(c->ctx, KLY_LOG_INFO, "timeline signal %s", name);
    }
}
// [/signals]

// [load]
KLY_EXPORT void kly_module_load(KlyModuleCtx *ctx) {
    const KlyGameApi *g = ctx->host_user;
    if (!g || g->version != KLY_GAME_API_VERSION || g->size < sizeof(KlyGameApi)) return;
    KLY_MOD_LOOKUP(ctx, KlyDirector);
    KLY_MODULE_REGISTER(ctx, CutsceneTrigger);
    Cutscenes *c = calloc(1, sizeof *c);
    if (!c) return;
    c->ctx = ctx;
    c->g = g;
    c->triggers = ctx->api->query_new(ctx->ecs, &(KlyQueryDesc){ .terms = {
        { KLY_ID(CutsceneTrigger), KLY_ACCESS_WRITE, KLY_OPER_AND } } });
    ctx->module_user = c;
    ctx->api->system_register(ctx, &(KlySystemDesc){ .name = "cutscenes.trigger", .phase = KLY_PHASE_UPDATE,
                                                     .fn = trigger_system, .ctx = c, .main_thread = true });
    ctx->api->system_register(ctx, &(KlySystemDesc){ .name = "cutscenes.signals", .phase = KLY_PHASE_UPDATE,
                                                     .fn = signal_system, .ctx = c, .main_thread = true });
}

KLY_EXPORT void kly_module_unload(KlyModuleCtx *ctx) {
    Cutscenes *c = ctx->module_user;
    if (!c) return;
    ctx->api->query_free(ctx->ecs, c->triggers);
    free(c);
}
// [/load]
