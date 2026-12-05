/* The runtime's water: each world's wind and ocean (its .kworld's `wind`
 * and `ocean` nodes, the tide from its environment's `celestial` node),
 * the sea level measured once a tick, the KlyWater volumes, buoyancy and
 * the queries characters and scripts make.
 *
 * Buoyancy is a main-thread PostUpdate system: the bodies with KlyBuoyancy
 * are visited in GUID order, each gets the forces kly_buoyancy_compute
 * gives (applied during the coming physics step) and its `submerged`
 * fraction. Everything it reads is this tick's simulation state, so the
 * result is the same whatever the worker count. */
#include "runtime_water.h"

#include "kly/kdl.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- per world ---- */

void rt_water_world_load(KlyRuntime *rt, RtWorld *rw) {
    KLY_UNUSED(rt);
    if (!rw->water) rw->water = KLY_NEW(RtWaterWorld);
    RtWaterWorld *ww = rw->water;
    const KlyKdlNode *root = &kly_world_extras(rw->world)->root;
    const KlyKdlNode *wind = kly_kdl_child(root, "wind");
    ww->has_wind = wind != NULL;
    kly_wind_read(wind, &ww->wind);
    kly_ocean_read(kly_kdl_child(root, "ocean"), &ww->ocean);
    kly_ocean_waves(&ww->ocean, &ww->wind, &ww->waves);
    const KlyKdlNode *env = kly_kdl_child(root, "environment");
    const KlyKdlNode *cel = env ? kly_kdl_child(env, "celestial") : NULL;
    ww->has_celestial = false;
    if (cel) {
        kly_celestial_read(cel, &ww->celestial);
        ww->has_celestial = ww->celestial.enabled;
    }
    ww->level_tick = 0;
    ww->volumes_tick = 0;
}

void rt_water_world_free(RtWorld *rw) {
    if (!rw->water) return;
    kly_vec_free(&rw->water->volumes);
    kly_free(rw->water);
    rw->water = NULL;
}

double rt_water_level(KlyRuntime *rt, RtWorld *rw) {
    RtWaterWorld *ww = rw->water;
    if (!ww) return 0;
    if (ww->level_tick == rt->tick + 1) return ww->level;
    double level = ww->ocean.level;
    if (ww->ocean.enabled && ww->ocean.tides && ww->has_celestial) {
        KlyTide tide;
        kly_celestial_tide(&ww->celestial, kly_celestial_time(&ww->celestial, rt->tick, (double)rt->dt),
                           kly_dv3(ww->ocean.tide_x, 0, ww->ocean.tide_z), &tide);
        level += (double)tide.height;
    }
    ww->level = level;
    ww->level_tick = rt->tick + 1;
    return level;
}

static int volume_cmp(const void *a, const void *b) {
    uint64_t x = ((const RtWaterVolume *)a)->guid, y = ((const RtWaterVolume *)b)->guid;
    return x < y ? -1 : x > y;
}

/* The volumes of every world, collected once a tick (each world's list). */
static void collect_volumes(KlyRuntime *rt) {
    kly_vec_foreach(RtWorld *, rwp, &rt->worlds) {
        RtWorld *rw = *rwp;
        if (!rw->water) continue;
        kly_vec_clear(&rw->water->volumes);
        rw->water->volumes_tick = rt->tick + 1;
    }
    if (!rt->q_water) return;
    KlyEcs *ecs = rt->ecs;
    for (KlyIter q = kly_query_iter(ecs, rt->q_water); kly_query_next(&q);) {
        const KlyWater *wv = kly_field(&q, KlyWater, 0);
        const KlyTransform *tr = kly_field(&q, KlyTransform, 1);
        for (uint32_t i = 0; i < q.count; ++i) {
            KlyEntity e = q.entities[i];
            KlyWorld *w = NULL;
            KlyGlobalPos gp;
            if (!kly_runtime_entity_global(rt, e, &w, &gp)) continue;
            RtWorld *rw = rt_world(rt, w);
            if (!rw || !rw->water) continue;
            KlyVec3 s = tr[i].scale;
            if (s.x == 0 && s.y == 0 && s.z == 0) s = kly_v3(1, 1, 1);
            KlyVec3 h = kly_v3(fabsf(wv[i].half_extents.x * s.x), fabsf(wv[i].half_extents.y * s.y),
                               fabsf(wv[i].half_extents.z * s.z));
            if (!(h.x > 0 && h.y > 0 && h.z > 0)) continue;
            KlyQuat r = tr[i].rot;
            if (r.x == 0 && r.y == 0 && r.z == 0 && r.w == 0) r = kly_quat_identity();
            KlyVec3 ax = kly_quat_rotate(kly_quat_norm(r), kly_v3(1, 0, 0));
            float l = sqrtf(ax.x * ax.x + ax.z * ax.z);
            KlyDVec3 c = kly_world_pos_to_d(w, gp);
            RtWaterVolume v = { .guid = kly_entity_guid(ecs, e), .top = kly_dv3(c.x, c.y + (double)h.y, c.z),
                                .half_x = h.x, .half_z = h.z, .depth = 2.0f * h.y,
                                .cos_yaw = l > 1e-6f ? ax.x / l : 1.0f, .sin_yaw = l > 1e-6f ? ax.z / l : 0.0f,
                                .density = kly_water_volume_density(&wv[i]) };
            kly_water_volume_look(&wv[i], &v.look);
            kly_vec_push(&rw->water->volumes, v);
        }
    }
    kly_vec_foreach(RtWorld *, rwp, &rt->worlds) {
        RtWaterWorld *ww = (*rwp)->water;
        if (ww && ww->volumes.len > 1) qsort(ww->volumes.data, ww->volumes.len, sizeof(RtWaterVolume), volume_cmp);
    }
}

static void ensure_volumes(KlyRuntime *rt, RtWorld *rw) {
    if (rw->water && rw->water->volumes_tick != rt->tick + 1) collect_volumes(rt);
}

/* The volume whose box holds (x, z) and reaches down to y (the first by
 * GUID), or NULL. */
static const RtWaterVolume *volume_at(const RtWaterWorld *ww, KlyDVec3 p) {
    kly_vec_foreach(const RtWaterVolume, v, &ww->volumes) {
        double dx = p.x - v->top.x, dz = p.z - v->top.z;
        double lx = dx * v->cos_yaw + dz * v->sin_yaw, lz = -dx * v->sin_yaw + dz * v->cos_yaw;
        if (fabs(lx) > v->half_x || fabs(lz) > v->half_z) continue;
        if (p.y < v->top.y - (double)v->depth) continue;
        return v;
    }
    return NULL;
}

void rt_water_at(KlyRuntime *rt, RtWorld *rw, KlyDVec3 p, KlyWaterInfo *out) {
    memset(out, 0, sizeof *out);
    out->normal = kly_v3(0, 1, 0);
    if (!rw || !rw->water) return;
    RtWaterWorld *ww = rw->water;
    ensure_volumes(rt, rw);
    const RtWaterVolume *v = volume_at(ww, p);
    if (v) {
        out->kind = KLY_WATER_VOLUME;
        out->surface = v->top.y;
        out->density = v->density;
        out->volume = v->guid;
    } else if (ww->ocean.enabled) {
        KlyWaterSample s;
        kly_waves_sample(&ww->waves, kly_runtime_time(rt), p.x, p.z, &s);
        out->kind = KLY_WATER_OCEAN;
        out->surface = rt_water_level(rt, rw) + (double)s.height;
        out->normal = s.normal;
        out->velocity = s.velocity;
        out->density = ww->ocean.density > 0 ? ww->ocean.density : 1025.0f;
    } else {
        return;
    }
    out->depth = (float)(out->surface - p.y);
    out->in_water = out->depth > 0;
}

/* ---- buoyancy ---- */

typedef struct QueryCtx {
    KlyRuntime *rt;
    RtWorld *rw;
    KlyDVec3 origin; /* physics space -> world */
} QueryCtx;

static bool water_query(void *user, KlyVec3 p, float *surface, KlyVec3 *velocity, float *density) {
    QueryCtx *q = user;
    KlyWaterInfo info;
    KlyDVec3 wp = kly_dv3((double)p.x + q->origin.x, (double)p.y + q->origin.y, (double)p.z + q->origin.z);
    rt_water_at(q->rt, q->rw, wp, &info);
    if (info.kind == KLY_WATER_NONE) return false;
    *surface = (float)(info.surface - q->origin.y);
    *velocity = info.velocity;
    *density = info.density;
    return true;
}

typedef struct BuoyEntry {
    uint64_t sort;
    KlyEntity e;
} BuoyEntry;

static int buoy_cmp(const void *a, const void *b) {
    const BuoyEntry *x = a, *y = b;
    if (x->sort != y->sort) return x->sort < y->sort ? -1 : 1;
    return x->e < y->e ? -1 : x->e > y->e;
}

static float shape_volume(uint32_t type, KlyVec3 h, float r, float hh) {
    const float pi = 3.14159265f;
    switch (type) {
    case KLY_SHAPE_SPHERE: return 4.0f / 3.0f * pi * r * r * r;
    case KLY_SHAPE_CAPSULE: return pi * r * r * 2.0f * hh + 4.0f / 3.0f * pi * r * r * r;
    case KLY_SHAPE_CYLINDER: return pi * r * r * 2.0f * hh;
    default: return 8.0f * h.x * h.y * h.z;
    }
}

static void buoyancy_system(KlyIter *it) {
    KlyRuntime *rt = it->ctx;
    KlyEcs *ecs = rt->ecs;
    if (!rt->q_buoyancy) return;
    /* in GUID order (entities without one after, by id) */
    KlyVec(BuoyEntry) list = { 0 };
    for (KlyIter q = kly_query_iter(ecs, rt->q_buoyancy); kly_query_next(&q);)
        for (uint32_t i = 0; i < q.count; ++i) {
            uint64_t g = kly_entity_guid(ecs, q.entities[i]);
            kly_vec_push(&list, (BuoyEntry){ g ? g >> 1 : (1ull << 63) | q.entities[i], q.entities[i] });
        }
    if (list.len > 1) qsort(list.data, list.len, sizeof(BuoyEntry), buoy_cmp);
    kly_vec_foreach(BuoyEntry, be, &list) {
        KlyEntity e = be->e;
        KlyBuoyancy *by = kly_get_mut(ecs, e, KlyBuoyancy);
        const KlyPhysicsHandle *h = kly_get(ecs, e, KlyPhysicsHandle);
        RtWorld *rw = rt_world_of_entity(rt, kly_target(ecs, e, KLY_ID(InWorld), 0));
        if (!by) continue;
        by->submerged = 0;
        if (!h || !rw || !rw->physics || !rw->water || h->world != (uint64_t)(uintptr_t)rw->physics) continue;
        KlyPhysicsWorld *pw = rw->physics;
        KlyBodyId body = h->body;
        if (!kly_physics_body_valid(pw, body) || kly_physics_body_motion(pw, body) != KLY_MOTION_DYNAMIC) continue;
        RtWaterWorld *ww = rw->water;
        ensure_volumes(rt, rw);
        if (!ww->ocean.enabled && !ww->volumes.len) continue;
        kly_physics_world_apply_rebase(pw);
        const KlyShape *shape = kly_physics_body_shape(pw, body);
        if (!shape) continue;
        KlyAabb bb = kly_physics_shape_bounds(shape);
        uint32_t type = (uint32_t)kly_physics_shape_type(shape);
        KlyBuoyancyBody bd = {
            .position = kly_physics_body_position(pw, body), .rotation = kly_physics_body_rotation(pw, body),
            .linear_velocity = kly_physics_body_linear_velocity(pw, body),
            .angular_velocity = kly_physics_body_angular_velocity(pw, body),
            .center = kly_v3_scale(kly_v3_add(bb.min, bb.max), 0.5f), .half = kly_v3_scale(kly_v3_sub(bb.max, bb.min), 0.5f),
            .mass = kly_physics_body_mass(pw, body), .drag = by->drag, .angular_drag = by->angular_drag,
            .resolution = by->resolution };
        switch (type) {
        case KLY_SHAPE_SPHERE: bd.shape = KLY_BUOYANCY_SPHERE; bd.radius = bd.half.x; break;
        case KLY_SHAPE_CAPSULE:
            bd.shape = KLY_BUOYANCY_CAPSULE;
            bd.radius = bd.half.x;
            bd.half_height = fmaxf(bd.half.y - bd.radius, 0.0f);
            break;
        case KLY_SHAPE_CYLINDER: bd.shape = KLY_BUOYANCY_CYLINDER; bd.radius = bd.half.x; bd.half_height = bd.half.y; break;
        default: bd.shape = KLY_BUOYANCY_BOX; break;
        }
        bd.volume = by->volume > 0 ? by->volume : shape_volume(type, bd.half, bd.radius, bd.half_height);
        QueryCtx qc = { rt, rw, kly_world_cell_origin(rw->world, rw->origin) };
        KlyBuoyancyResult res;
        kly_buoyancy_compute(&bd, kly_physics_world_gravity(pw), water_query, &qc, &res);
        by->submerged = res.submerged;
        if (res.submerged <= 0) continue;
        kly_physics_body_add_force_at(pw, body, res.force, bd.position);
        kly_physics_body_add_torque(pw, body, res.torque);
    }
    kly_vec_free(&list);
}

void rt_water_init(KlyRuntime *rt) {
    kly_water_register(rt->ecs);
    rt->q_water = kly_query_new(rt->ecs, &(KlyQueryDesc){ .terms = {
        { KLY_ID(KlyWater), KLY_ACCESS_READ, KLY_OPER_AND },
        { KLY_ID(KlyTransform), KLY_ACCESS_READ, KLY_OPER_AND } } });
    rt->q_buoyancy = kly_query_new(rt->ecs, &(KlyQueryDesc){ .terms = {
        { KLY_ID(KlyBuoyancy), KLY_ACCESS_WRITE, KLY_OPER_AND },
        { KLY_ID(KlyPhysicsHandle), KLY_ACCESS_READ, KLY_OPER_AND } } });
    /* No query: exclusive, main thread, after every Update system and
     * before the physics step (PhysicsSync) the forces apply in. */
    kly_system_register(rt->ecs, &(KlySystemDesc){ .name = "Runtime.water.buoyancy", .phase = KLY_PHASE_POST_UPDATE,
                                                   .fn = buoyancy_system, .ctx = rt, .module = RT_MODULE_TAG,
                                                   .main_thread = true });
}

void rt_water_fini(KlyRuntime *rt) {
    if (rt->q_water) kly_query_free(rt->ecs, rt->q_water);
    if (rt->q_buoyancy) kly_query_free(rt->ecs, rt->q_buoyancy);
    rt->q_water = rt->q_buoyancy = NULL;
    kly_vec_free(&rt->s_water_bodies);
    kly_vec_foreach(RtWorld *, rwp, &rt->worlds) rt_water_world_free(*rwp);
}

/* ---- public ---- */

bool kly_runtime_water_at(KlyRuntime *rt, KlyWorld *world, KlyDVec3 p, KlyWaterInfo *out) {
    memset(out, 0, sizeof *out);
    out->normal = kly_v3(0, 1, 0);
    RtWorld *rw = world ? rt_world(rt, world) : NULL;
    if (!rw) return false;
    rt_water_at(rt, rw, p, out);
    return out->kind != KLY_WATER_NONE;
}

bool kly_runtime_wind_at(KlyRuntime *rt, KlyWorld *world, KlyDVec3 p, KlyVec3 *out) {
    *out = kly_v3(0, 0, 0);
    RtWorld *rw = world ? rt_world(rt, world) : NULL;
    if (!rw || !rw->water) return false;
    if (rw->water->has_wind) *out = kly_wind_at(&rw->water->wind, kly_runtime_time(rt), p.x, p.z);
    return true;
}

double kly_runtime_sea_level(KlyRuntime *rt, KlyWorld *world) {
    RtWorld *rw = world ? rt_world(rt, world) : NULL;
    return rw && rw->water && rw->water->ocean.enabled ? rt_water_level(rt, rw) : 0.0;
}

bool kly_runtime_set_world_water(KlyRuntime *rt, const char *world, const KlyKdlNode *wind, const KlyKdlNode *ocean) {
    KlyWorld *w = world ? kly_project_world(rt->project, world) : NULL;
    if (!w) return false;
    kly_world_extras_set(w, "wind", wind, NULL, 0);
    kly_world_extras_set(w, "ocean", ocean, NULL, 0);
    RtWorld *rw = rt_world(rt, w);
    if (rw) rt_water_world_load(rt, rw);
    return true;
}

/* ---- the game API ---- */

static bool api_add_force(KlyRuntime *rt, KlyEntity e, KlyVec3 force, KlyVec3 torque) {
    if (!e || !kly_entity_alive(rt->ecs, e)) return false;
    const KlyPhysicsHandle *h = kly_get(rt->ecs, e, KlyPhysicsHandle);
    RtWorld *rw = rt_world_of_entity(rt, kly_target(rt->ecs, e, KLY_ID(InWorld), 0));
    if (!h || !rw || !rw->physics || h->world != (uint64_t)(uintptr_t)rw->physics) return false;
    if (!kly_physics_body_valid(rw->physics, h->body) || kly_physics_body_motion(rw->physics, h->body) != KLY_MOTION_DYNAMIC)
        return false;
    kly_physics_world_apply_rebase(rw->physics);
    kly_physics_body_add_force(rw->physics, h->body, force);
    kly_physics_body_add_torque(rw->physics, h->body, torque);
    return true;
}

void rt_water_api_init(KlyGameApi *g) {
    g->water_at = kly_runtime_water_at;
    g->wind_at = kly_runtime_wind_at;
    g->sea_level = kly_runtime_sea_level;
    g->add_force = api_add_force;
}

/* ---- the frame (presentation) ---- */

void rt_water_frame(KlyRuntime *rt, KlyWorld *w, KlyDVec3 camera, float far_m, RtFrame *f) {
    f->water = NULL;
    f->has_wind = false;
    RtWorld *rw = w ? rt_world(rt, w) : NULL;
    if (!rw || !rw->water) return;
    RtWaterWorld *ww = rw->water;
    double time = kly_runtime_time(rt) + (double)kly_runtime_alpha(rt) / (double)rt->hz;
    f->has_wind = ww->has_wind;
    f->wind = kly_wind_at(&ww->wind, time, camera.x, camera.z);
    ensure_volumes(rt, rw);
    if (!ww->ocean.enabled && !ww->volumes.len) return;
    KlyWaterView *v = &rt->s_water;
    memset(v, 0, sizeof *v);
    v->camera = camera;
    v->time = time;
    v->far = far_m;
    v->ocean = ww->ocean.enabled;
    v->ocean_level = ww->ocean.enabled ? rt_water_level(rt, rw) : 0.0;
    v->waves = ww->waves;
    v->ocean_look = ww->ocean.look;
    v->wind = kly_wind_mean(&ww->wind);
    kly_vec_clear(&rt->s_water_bodies);
    kly_vec_foreach(const RtWaterVolume, wv, &ww->volumes) {
        KlyWaterBodyView b = { .center = kly_v3((float)(wv->top.x - camera.x), (float)(wv->top.y - camera.y),
                                                (float)(wv->top.z - camera.z)),
                               .half_x = wv->half_x, .half_z = wv->half_z, .yaw = atan2f(wv->sin_yaw, wv->cos_yaw),
                               .depth = wv->depth, .look = wv->look };
        kly_vec_push(&rt->s_water_bodies, b);
    }
    v->bodies = rt->s_water_bodies.data;
    v->body_count = rt->s_water_bodies.len;
    f->water = v;
}
