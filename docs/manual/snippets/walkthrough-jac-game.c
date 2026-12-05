/* docs/manual/snippets/walkthrough-jac-game.c: the game module of the
 * walkthrough (docs/manual/walkthrough/), the same code as
 * examples/jac/src/jac_game/jac_game.c split into regions. */
/* jac_game: the gameplay of Jac's first session, as a hot-reloadable game
 * module (see "Scripting and hot reload" in docs/design.md).
 *
 *   JacController  on the player: walks with a character controller and
 *                  goes through portals (both added on first sight), faces
 *                  the way it walks (relative to the camera), sets its
 *                  walking speed, and freezes it while it is dead or the
 *                  intro cutscene plays; on first sight view 0 switches to
 *                  the main camera (a camera brain, when the zone has one)
 *                  and Jac gets the look made in the character creator,
 *                  assets/characters/jac.kchar (KlyCharacterAsset: the
 *                  runtime bakes it into a skinned, animatable mesh)
 *   JacVitals      on the player (added on first sight): health, deaths,
 *                  the world shift in flight; the HUD binds to it
 *   JacGreeter     a greeter's animator learns how far Jac is: `near` while
 *                  within `radius`, `distance` (its blend tree) always
 *   JacDoor        a door that slides up while the player is within
 *                  `radius` (its kinematic collider moves with it) and closes
 *                  again when the player walks away
 *   JacDeathZone   an axis-aligned box: walking into it kills the player,
 *                  who is shifted (kly_world_shift through the game API) to
 *                  `respawn_pos` in zone `respawn_zone` (usually in the
 *                  Spirit world) with the effect asset `effect`; when the
 *                  shift is done the player is alive again
 *
 * Like every module it links no engine symbols: the ECS through ctx->api,
 * the runtime through the KlyGameApi in ctx->host_user. All state lives in
 * components, so a reload keeps it. Systems have no query (they are
 * exclusive and run on the main thread) because they look at the player
 * from other entities' systems. */
// [header]
#include "kly/character.h"
#include "kly/runtime.h"
#include "kly/timeline.h"

#include <math.h>
#include <stdlib.h>

KLY_MODULE_DECLARE()

KLY_MODULE_USES(KlyTransform)
KLY_MODULE_USES(KlyPlayer)
KLY_MODULE_USES(KlyCharacterBody)
KLY_MODULE_USES(KlyPortalTraveller)
KLY_MODULE_USES(KlyCharacterAsset)
KLY_MODULE_USES(KlyDirector)
// [/header]

// [controller-component]
#define JAC_CONTROLLER_FIELDS(F)                                  \
    F(float, walk_speed, KLY_RANGE(0.0, 100.0) KLY_UNITS("m/s"))  \
    F(bool, face_movement, KLY_NONE)
KLY_COMPONENT(JacController, JAC_CONTROLLER_FIELDS)
KLY_COMPONENT_IMPL(JacController, JAC_CONTROLLER_FIELDS)
// [/controller-component]

// [vitals-component]
#define JAC_VITALS_FIELDS(F)                                      \
    F(float, health, KLY_RANGE(0.0, 1000.0))                      \
    F(float, max_health, KLY_RANGE(1.0, 1000.0))                  \
    F(uint32_t, deaths, KLY_READ_ONLY)                            \
    F(bool, dead, KLY_READ_ONLY)                                  \
    F(uint32_t, shift, KLY_TRANSIENT KLY_HIDDEN)
KLY_COMPONENT(JacVitals, JAC_VITALS_FIELDS)
KLY_COMPONENT_IMPL(JacVitals, JAC_VITALS_FIELDS)
// [/vitals-component]

// [greeter-component]
#define JAC_GREETER_FIELDS(F)                                     \
    F(float, radius, KLY_RANGE(0.0, 100.0) KLY_UNITS("m"))        \
    F(bool, near, KLY_READ_ONLY)
KLY_COMPONENT(JacGreeter, JAC_GREETER_FIELDS)
KLY_COMPONENT_IMPL(JacGreeter, JAC_GREETER_FIELDS)
// [/greeter-component]

// [door-component]
#define JAC_DOOR_FIELDS(F)                                        \
    F(float, radius, KLY_RANGE(0.0, 100.0) KLY_UNITS("m"))        \
    F(float, open_height, KLY_RANGE(0.0, 20.0) KLY_UNITS("m"))    \
    F(float, speed, KLY_RANGE(0.0, 100.0))                        \
    F(float, openness, KLY_READ_ONLY)                             \
    F(float, closed_y, KLY_HIDDEN)                                \
    F(bool, ready, KLY_HIDDEN)
KLY_COMPONENT(JacDoor, JAC_DOOR_FIELDS)
KLY_COMPONENT_IMPL(JacDoor, JAC_DOOR_FIELDS)
// [/door-component]

// [death-zone-component]
#define JAC_DEATH_ZONE_FIELDS(F)                                  \
    F(KlyVec3, half_extents, KLY_UNITS("m"))                      \
    F(uint64_t, respawn_zone, KLY_NONE)                           \
    F(KlyVec3, respawn_pos, KLY_UNITS("m"))                       \
    F(uint64_t, effect, KLY_ASSET_REF)                            \
    F(float, duration, KLY_RANGE(0.0, 60.0) KLY_UNITS("s"))
KLY_COMPONENT(JacDeathZone, JAC_DEATH_ZONE_FIELDS)
KLY_COMPONENT_IMPL(JacDeathZone, JAC_DEATH_ZONE_FIELDS)
// [/death-zone-component]

// [state]
/* Per-load state (never kept across a reload). */
typedef struct Jac {
    KlyModuleCtx *ctx;
    const KlyGameApi *g;
    KlyQuery *players, *doors, *zones, *greeters;
} Jac;

static Jac *jac_of(KlyIter *it) { return it->ctx; }

static KlyEntity the_player(Jac *j) { return j->g->entity_by_guid(j->g->rt, KLY_RUNTIME_PLAYER_GUID); }

/* The intro cutscene is running (its director, if the zone has one). */
static bool in_cutscene(Jac *j) {
    KlyEntity d = j->ctx->api->entity_lookup(j->ctx, "intro");
    const KlyDirector *dc = d ? j->ctx->api->get_id(j->ctx->ecs, d, KLY_ID(KlyDirector)) : NULL;
    return dc && dc->playing;
}
// [/state]

/* ---- the player ---- */

// [controller-system]
static void controller_system(KlyIter *it) {
    Jac *j = jac_of(it);
    const KlyModuleApi *api = j->ctx->api;
    KlyEcs *ecs = j->ctx->ecs;
    KlyRuntime *rt = j->g->rt;
    float mx = j->g->action_value(rt, "move_x"), mz = j->g->action_value(rt, "move_z");
    bool cutscene = in_cutscene(j);
    for (KlyIter q = api->query_iter(ecs, j->players); api->query_next(&q);) {
        KlyPlayer *pl = kly_field(&q, KlyPlayer, 0);
        KlyTransform *tr = kly_field(&q, KlyTransform, 1);
        for (uint32_t i = 0; i < q.count; ++i) {
            KlyEntity e = q.entities[i];
            const JacController *c = api->get_id(ecs, e, KLY_ID(JacController));
            const JacVitals *v = api->get_id(ecs, e, KLY_ID(JacVitals));
            if (!v) { /* first sight (lands at the end of the phase): Jac walks, has vitals */
                api->set_id(ecs, e, KLY_ID(JacVitals), &(JacVitals){ .health = 100, .max_health = 100 });
                if (!c) api->set_id(ecs, e, KLY_ID(JacController), &(JacController){ .walk_speed = 5, .face_movement = true });
                if (!api->has_id(ecs, e, KLY_ID(KlyCharacterBody)))
                    api->set_id(ecs, e, KLY_ID(KlyCharacterBody),
                                &(KlyCharacterBody){ .radius = 0.4f, .height = 1.8f, .step_height = 0.4f });
                if (!api->has_id(ecs, e, KLY_ID(KlyPortalTraveller))) /* Jac goes through portals */
                    api->set_id(ecs, e, KLY_ID(KlyPortalTraveller), &(KlyPortalTraveller){ 0 });
                /* Jac's look: the character made in the creator */
                uint64_t look = j->g->asset(rt, "characters/jac.kchar");
                if (look && !api->has_id(ecs, e, KLY_ID(KlyCharacterAsset)))
                    api->set_id(ecs, e, KLY_ID(KlyCharacterAsset), &(KlyCharacterAsset){ .asset = look });
                /* the third-person camera rig: view 0 renders the main camera's brain */
                if (api->entity_lookup(j->ctx, "main_camera")) j->g->view_follow_camera(rt, 0, "main_camera");
            }
            pl[i].frozen = (v && v->dead) || cutscene;
            if (c && c->walk_speed > 0) pl[i].speed = c->walk_speed;
            if (c && c->face_movement && !pl[i].frozen && mx * mx + mz * mz > 0.01f) {
                /* input turns with the camera (as the runtime moves Jac): x right, z back */
                float wx = mx, wz = mz;
                KlyQuat cam;
                if (j->g->view_camera_rot(rt, e, &cam)) {
                    float fx = -2.0f * (cam.x * cam.z + cam.w * cam.y), fz = -(1.0f - 2.0f * (cam.x * cam.x + cam.y * cam.y));
                    float len = sqrtf(fx * fx + fz * fz);
                    if (len > 1e-4f) {
                        fx /= len, fz /= len;
                        wx = -fz * mx - fx * mz, wz = fx * mx - fz * mz;
                    }
                }
                tr[i].rot = kly_quat_axis_angle(kly_v3(0, 1, 0), atan2f(-wx, -wz)); /* -Z is forward */
            }
        }
    }
}
// [/controller-system]

/* ---- greeters ---- */

// [greeter-system]
static void greeter_system(KlyIter *it) {
    Jac *j = jac_of(it);
    const KlyModuleApi *api = j->ctx->api;
    KlyEcs *ecs = j->ctx->ecs;
    KlyRuntime *rt = j->g->rt;
    KlyWorld *pw = NULL;
    KlyDVec3 pp = { 0, 0, 0 };
    KlyEntity player = the_player(j);
    bool has_player = player && j->g->entity_world_pos(rt, player, &pw, &pp);
    for (KlyIter q = api->query_iter(ecs, j->greeters); api->query_next(&q);) {
        JacGreeter *gr = kly_field(&q, JacGreeter, 0);
        for (uint32_t i = 0; i < q.count; ++i) {
            KlyWorld *gw;
            KlyDVec3 gp;
            float d = 1000.0f;
            if (has_player && j->g->entity_world_pos(rt, q.entities[i], &gw, &gp) && gw == pw) {
                double dx = pp.x - gp.x, dz = pp.z - gp.z;
                d = (float)sqrt(dx * dx + dz * dz);
            }
            gr[i].near = d <= gr[i].radius;
            j->g->animator_set(rt, q.entities[i], "near", gr[i].near ? 1.0f : 0.0f);
            j->g->animator_set(rt, q.entities[i], "distance", d);
        }
    }
}
// [/greeter-system]

/* ---- doors ---- */

// [door-system]
static void door_system(KlyIter *it) {
    Jac *j = jac_of(it);
    const KlyModuleApi *api = j->ctx->api;
    KlyEcs *ecs = j->ctx->ecs;
    KlyRuntime *rt = j->g->rt;
    KlyWorld *pw = NULL;
    KlyDVec3 pp = { 0, 0, 0 };
    KlyEntity player = the_player(j);
    bool has_player = player && j->g->entity_world_pos(rt, player, &pw, &pp);
    float dt = j->g->dt(rt);
    for (KlyIter q = api->query_iter(ecs, j->doors); api->query_next(&q);) {
        JacDoor *d = kly_field(&q, JacDoor, 0);
        KlyTransform *tr = kly_field(&q, KlyTransform, 1);
        for (uint32_t i = 0; i < q.count; ++i) {
            if (!d[i].ready) {
                d[i].closed_y = tr[i].pos.y;
                d[i].ready = true;
            }
            KlyWorld *dw;
            KlyDVec3 dp;
            bool near = false;
            if (has_player && j->g->entity_world_pos(rt, q.entities[i], &dw, &dp) && dw == pw) {
                double dx = pp.x - dp.x, dz = pp.z - dp.z; /* horizontal: the door slides vertically */
                near = dx * dx + dz * dz <= (double)d[i].radius * d[i].radius;
            }
            float step = (d[i].speed > 0 ? d[i].speed : 1.0f) * dt;
            d[i].openness = near ? fminf(1.0f, d[i].openness + step) : fmaxf(0.0f, d[i].openness - step);
            tr[i].pos.y = d[i].closed_y + d[i].openness * d[i].open_height;
        }
    }
}
// [/door-system]

/* ---- death ---- */

// [death-system]
static void death_system(KlyIter *it) {
    Jac *j = jac_of(it);
    const KlyModuleApi *api = j->ctx->api;
    KlyEcs *ecs = j->ctx->ecs;
    KlyRuntime *rt = j->g->rt;
    KlyEntity player = the_player(j);
    JacVitals *v = player ? api->get_mut_id(ecs, player, KLY_ID(JacVitals)) : NULL;
    if (!v) return;
    if (v->dead) { /* back to life once the shift has finished */
        if (!v->shift || j->g->shift_state(rt, v->shift) == KLY_SHIFT_DONE) {
            v->dead = false;
            v->shift = 0;
            v->health = v->max_health;
        }
        return;
    }
    KlyWorld *pw;
    KlyDVec3 pp;
    if (!j->g->entity_world_pos(rt, player, &pw, &pp)) return;
    for (KlyIter q = api->query_iter(ecs, j->zones); api->query_next(&q);) {
        const JacDeathZone *z = kly_field(&q, JacDeathZone, 0);
        for (uint32_t i = 0; i < q.count; ++i) {
            KlyWorld *zw;
            KlyDVec3 c;
            if (!j->g->entity_world_pos(rt, q.entities[i], &zw, &c) || zw != pw) continue;
            if (fabs(pp.x - c.x) > z[i].half_extents.x || fabs(pp.y - c.y) > z[i].half_extents.y ||
                fabs(pp.z - c.z) > z[i].half_extents.z)
                continue;
            KlyWorld *to;
            KlyGlobalPos at;
            if (!j->g->zone_point(rt, z[i].respawn_zone, z[i].respawn_pos, &to, &at)) continue;
            v->health = 0;
            v->dead = true;
            v->deaths++;
            v->shift = j->g->world_shift(rt, player, &(KlyShiftDesc){
                .to_world = to, .position = kly_shift_target(at), .effect = z[i].effect,
                .duration_s = z[i].duration, .on_ready = KLY_SHIFT_WAIT, .flags = KLY_SHIFT_CARRY_ATTACHED });
            kly_mod_logf(j->ctx, KLY_LOG_INFO, "Jac died (%u); shifting to %s", v->deaths, j->g->world_key(to));
            return;
        }
    }
}
// [/death-system]

/* ---- module entry points ---- */

// [load]
KLY_EXPORT void kly_module_load(KlyModuleCtx *ctx) {
    const KlyGameApi *g = ctx->host_user;
    if (!g || g->version != KLY_GAME_API_VERSION || g->size < sizeof(KlyGameApi)) {
        kly_mod_logf(ctx, KLY_LOG_ERROR, "jac_game needs the runtime's game API version %u", KLY_GAME_API_VERSION);
        return;
    }
    const KlyModuleApi *api = ctx->api;
    KLY_MOD_LOOKUP(ctx, KlyTransform);
    KLY_MOD_LOOKUP(ctx, KlyPlayer);
    KLY_MOD_LOOKUP(ctx, KlyCharacterBody);
    KLY_MOD_LOOKUP(ctx, KlyPortalTraveller);
    KLY_MOD_LOOKUP(ctx, KlyCharacterAsset);
    KLY_MODULE_REGISTER(ctx, JacController);
    KLY_MODULE_REGISTER(ctx, JacVitals);
    KLY_MODULE_REGISTER(ctx, JacDoor);
    KLY_MODULE_REGISTER(ctx, JacGreeter);
    KLY_MOD_LOOKUP(ctx, KlyDirector);
    KLY_MODULE_REGISTER(ctx, JacDeathZone);

    Jac *j = calloc(1, sizeof(Jac)); /* module-side memory: the engine allocator is not linked */
    if (!j) return;
    j->ctx = ctx;
    j->g = g;
    j->players = api->query_new(ctx->ecs, &(KlyQueryDesc){ .terms = {
        { KLY_ID(KlyPlayer), KLY_ACCESS_WRITE, KLY_OPER_AND }, { KLY_ID(KlyTransform), KLY_ACCESS_WRITE, KLY_OPER_AND } } });
    j->doors = api->query_new(ctx->ecs, &(KlyQueryDesc){ .terms = {
        { KLY_ID(JacDoor), KLY_ACCESS_WRITE, KLY_OPER_AND }, { KLY_ID(KlyTransform), KLY_ACCESS_WRITE, KLY_OPER_AND } } });
    j->zones = api->query_new(ctx->ecs, &(KlyQueryDesc){ .terms = {
        { KLY_ID(JacDeathZone), KLY_ACCESS_READ, KLY_OPER_AND }, { KLY_ID(KlyTransform), KLY_ACCESS_READ, KLY_OPER_AND } } });
    j->greeters = api->query_new(ctx->ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(JacGreeter), KLY_ACCESS_WRITE, KLY_OPER_AND } } });
    ctx->module_user = j;
    /* No query: exclusive, main thread, in registration order. */
    api->system_register(ctx, &(KlySystemDesc){ .name = "jac.controller", .phase = KLY_PHASE_UPDATE,
                                                .fn = controller_system, .ctx = j, .main_thread = true });
    api->system_register(ctx, &(KlySystemDesc){ .name = "jac.doors", .phase = KLY_PHASE_UPDATE, .fn = door_system,
                                                .ctx = j, .main_thread = true });
    api->system_register(ctx, &(KlySystemDesc){ .name = "jac.greeters", .phase = KLY_PHASE_UPDATE, .fn = greeter_system,
                                                .ctx = j, .main_thread = true });
    api->system_register(ctx, &(KlySystemDesc){ .name = "jac.death", .phase = KLY_PHASE_POST_UPDATE,
                                                .fn = death_system, .ctx = j, .main_thread = true });
    kly_mod_logf(ctx, KLY_LOG_INFO, "jac_game generation %u loaded", ctx->generation);
}
// [/load]

// [unload]
KLY_EXPORT void kly_module_unload(KlyModuleCtx *ctx) {
    Jac *j = ctx->module_user;
    if (!j) return;
    ctx->api->query_free(ctx->ecs, j->players);
    ctx->api->query_free(ctx->ecs, j->doors);
    ctx->api->query_free(ctx->ecs, j->zones);
    ctx->api->query_free(ctx->ecs, j->greeters);
    free(j);
}
// [/unload]
