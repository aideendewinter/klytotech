/* Frames: the camera of a view, the zones it draws (instantiated zones from
 * their cooked batches, everything else from the HLOD cut the streamer
 * selected) with camera-relative offsets, and the portal hook. Rendering is
 * presentation only: it reads simulation state and never changes it. */
#include "runtime_internal.h"

#include <math.h>

#define RT_EYE_HEIGHT 1.6f

/* Smooth noise in -1..1 over x from hashed integer points (axis picks the
 * sequence): the same x always gives the same value. */
static float shake_noise(double x, uint32_t axis) {
    double f = floor(x);
    int64_t i = (int64_t)f;
    float u = (float)(x - f);
    float v[2];
    for (int k = 0; k < 2; ++k) {
        uint64_t key[2] = { (uint64_t)(i + k), axis };
        v[k] = (float)(kly_hash_bytes(key, sizeof key, 0x7368616b65ull) >> 40) / (float)(1u << 24) * 2.0f - 1.0f;
    }
    u = u * u * (3.0f - 2.0f * u);
    return v[0] + (v[1] - v[0]) * u;
}

/* A world shift's camera curves (.kfx `camera { shake; fov }`): degrees
 * added to the field of view, and a shake turning the view by up to
 * RT_SHAKE_DEG per unit of shake, from noise over simulation time (the
 * same tick always shakes the same way: replays and captures match). */
#define RT_SHAKE_DEG 1.5f
#define RT_SHAKE_HZ 14.0
static void shift_camera(const KlyRuntime *rt, double *fov_deg, KlyQuat *rot) {
    KlyShift sh = rt->shifts ? kly_shift_active(rt->shifts) : 0;
    KlyShiftBlend b;
    double now = kly_runtime_time(rt);
    if (!sh || !kly_shift_blend(rt->shifts, sh, now, &b)) return;
    *fov_deg = KLY_CLAMP(*fov_deg + b.fov_offset_deg, 1.0, 179.0);
    if (b.shake == 0) return;
    double x = now * RT_SHAKE_HZ;
    float a = b.shake * RT_SHAKE_DEG * KLY_DEG2RAD;
    float pitch = shake_noise(x, 0) * a, yaw = shake_noise(x, 1) * a, roll = shake_noise(x, 2) * a * 0.5f;
    KlyQuat q = kly_quat_mul(kly_quat_axis_angle(kly_v3(0, 1, 0), yaw),
                             kly_quat_mul(kly_quat_axis_angle(kly_v3(1, 0, 0), pitch), kly_quat_axis_angle(kly_v3(0, 0, 1), roll)));
    *rot = kly_quat_norm(kly_quat_mul(*rot, q));
}

bool rt_view_camera(const KlyRuntime *rt, uint32_t view, uint32_t width, uint32_t height, bool present,
                    KlyRuntimeFrameView *out) {
    if (view >= KLY_RUNTIME_MAX_VIEWS || !rt->views[view].used) return false;
    const RtView *v = &rt->views[view];
    KlyEntity e = v->focus_guid ? kly_entity_by_guid(rt->ecs, v->focus_guid)
                                : v->camera_guid ? kly_entity_by_guid(rt->ecs, v->camera_guid) : KLY_ENTITY_NULL;
    KlyWorld *w;
    KlyGlobalPos g;
    if (!e || !kly_runtime_entity_global(rt, e, &w, &g)) return false;
    const KlyTransform *t = kly_get(rt->ecs, e, KlyTransform);
    const KlyCamera *cam = kly_get(rt->ecs, e, KlyCamera);
    KlyQuat rot = kly_quat_norm(t->rot);
    double fov_deg = cam && cam->fov_deg > 0 ? cam->fov_deg : kly_setting_get_float(rt->settings, "display.fov");
    float znear = cam && cam->near_m > 0 ? cam->near_m : 0.1f, zfar = cam && cam->far_m > 0 ? cam->far_m : 4000.0f;
    KlyCameraState cs;
    bool brain = rt->cams && kly_has(rt->ecs, e, KlyCameraBrain) &&
                 (present ? kly_camera_brain_present(rt->cams, e, kly_runtime_alpha(rt), &cs) : kly_camera_state(rt->cams, e, &cs));
    if (brain) {
        /* the brain's output (its lens wins over KlyCamera's) */
        g.local = kly_v3_add(g.local, kly_v3_sub(cs.pos, t->pos));
        rot = kly_quat_norm(cs.rot);
        if (cs.fov_deg > 0) fov_deg = cs.fov_deg;
        if (cs.near_m > 0) znear = cs.near_m;
        if (cs.far_m > 0) zfar = cs.far_m;
    } else if (!cam) {
        /* a focus entity (the player) carries the eye at eye height */
        g.local.y += RT_EYE_HEIGHT;
    }
    if (!(fov_deg > 0)) fov_deg = 70;
    if (present) shift_camera(rt, &fov_deg, &rot);
    out->world = w;
    out->camera = kly_world_pos_normalize(w, g);
    out->rot = rot;
    out->fov_y_rad = (float)(fov_deg * KLY_DEG2RAD);
    out->width = width;
    out->height = height;
    /* Camera-relative: the view only rotates. */
    out->view = kly_mat4_from_quat(kly_quat_conj(rot));
    out->proj = kly_mat4_perspective(out->fov_y_rad, height ? (float)width / (float)height : 1.0f, znear, zfar);
    return true;
}

bool kly_runtime_camera(const KlyRuntime *rt, uint32_t view, uint32_t width, uint32_t height,
                        KlyRuntimeFrameView *out) {
    return rt_view_camera(rt, view, width, height, true, out);
}

/* ---- environment and focus (presentation only) ---- */

/* Hot reload: a .kworld that changed on disk gives its world a new
 * environment node (the rest of the file needs a restart). Changes are
 * found by content, not modification time: file times can stay equal
 * across a quick rewrite (Windows advances them in ~15 ms steps). The first
 * poll only notes the files' contents. */
void rt_poll_world_environments(KlyRuntime *rt) {
    rt->world_polls = 0;
    if (!rt->project_path) return;
    kly_vec_foreach(RtWorld *, rwp, &rt->worlds) {
        RtWorld *rw = *rwp;
        KlyStrBuf path = { 0 };
        kly_project_world_path(rw->world, rt->project_path, &path);
        size_t size = 0;
        char *text = kly_fs_read(kly_sb_cstr(&path), &size);
        if (text) {
            uint64_t hash = kly_hash_bytes(text, size, 0x6b6c7977u) | 1u;
            if (rw->env_hash && hash != rw->env_hash) {
                KlyKdlDoc *doc = KLY_NEW(KlyKdlDoc);
                kly_kdl_init(doc);
                if (kly_kdl_parse(doc, (KlyStr){ text, size })) {
                    if (rw->env_file) kly_kdl_free(rw->env_file);
                    kly_free(rw->env_file);
                    rw->env_file = doc;
                    rw->env_rev++;
                    kly_log_info("runtime: reloaded the environment of %s", kly_world_key(rw->world));
                } else {
                    kly_log_warn("runtime: %s: %s (environment kept)", kly_sb_cstr(&path), doc->error);
                    kly_kdl_free(doc);
                    kly_free(doc);
                }
            }
            rw->env_hash = hash;
            kly_free(text);
        }
        kly_sb_free(&path);
    }
}

bool kly_runtime_set_world_environment(KlyRuntime *rt, const char *world, const KlyKdlNode *env) {
    KlyWorld *w = world ? kly_project_world(rt->project, world) : NULL;
    if (!w) return false;
    kly_world_extras_set(w, "environment", env, NULL, 0);
    RtWorld *rw = rt_world(rt, w);
    if (rw) rw->env_rev++;
    if (rw && rw->env_file) { /* the extras hold the newest now */
        kly_kdl_free(rw->env_file);
        kly_free(rw->env_file);
        rw->env_file = NULL;
    }
    return true;
}

/* The world file's `environment` node (KlyEnvironmentDesc in render.h),
 * from the file as reloaded when it changed. */
static void world_environment(KlyRuntime *rt, KlyWorld *w, RtEnvironment *out) {
    memset(out, 0, sizeof *out);
    out->world = w;
    RtWorld *rw = rt_world(rt, w);
    const KlyKdlNode *root = rw && rw->env_file ? &rw->env_file->root : &kly_world_extras(w)->root;
    kly_environment_read(kly_kdl_child(root, "environment"), &out->desc);
}

bool kly_runtime_world_environment(KlyRuntime *rt, const char *world, KlyEnvironmentDesc *out) {
    KlyWorld *w = world ? kly_project_world(rt->project, world) : NULL;
    if (!w) return false;
    RtEnvironment e;
    world_environment(rt, w, &e);
    *out = e.desc;
    return true;
}

/* ---- celestial systems ---- */

static const KlyCelestialDesc *world_celestial(KlyRuntime *rt, const KlyWorld *w) {
    RtWorld *rw = w ? rt_world(rt, (KlyWorld *)w) : NULL;
    if (!rw) return NULL;
    if (!rw->celestial || rw->celestial_rev != rw->env_rev) {
        if (!rw->celestial) rw->celestial = KLY_NEW(KlyCelestialDesc);
        kly_celestial_default(rw->celestial);
        const KlyKdlNode *root = rw->env_file ? &rw->env_file->root : &kly_world_extras(rw->world)->root;
        const KlyKdlNode *cel = kly_kdl_child(kly_kdl_child(root, "environment"), "celestial");
        if (cel) kly_celestial_read(cel, rw->celestial);
        rw->celestial_rev = rw->env_rev;
    }
    return rw->celestial->enabled ? rw->celestial : NULL;
}

static double celestial_time(const KlyRuntime *rt, const KlyCelestialDesc *d, double tick) {
    double whole = floor(KLY_MAX(tick, 0.0)), dt = 1.0 / (double)rt->hz;
    double rate = d->rate > 0 ? (double)d->rate : 1.0;
    return kly_celestial_time(d, (uint64_t)whole, dt) + (KLY_MAX(tick, 0.0) - whole) * dt * rate;
}

bool kly_runtime_celestial(KlyRuntime *rt, const KlyWorld *w, KlyCelestialDesc *out) {
    const KlyCelestialDesc *d = world_celestial(rt, w);
    if (d) *out = *d;
    else kly_celestial_default(out);
    return d != NULL;
}

double kly_runtime_celestial_time(KlyRuntime *rt, const KlyWorld *w, double tick) {
    const KlyCelestialDesc *d = world_celestial(rt, w);
    return d ? celestial_time(rt, d, tick) : 0.0;
}

bool kly_runtime_celestial_state(KlyRuntime *rt, const KlyWorld *w, KlyDVec3 at, KlyCelestialState *out) {
    const KlyCelestialDesc *d = world_celestial(rt, w);
    memset(out, 0, sizeof *out);
    if (!d) return false;
    kly_celestial_eval(d, celestial_time(rt, d, (double)rt->tick), at, out);
    return true;
}

bool kly_runtime_tide_at(KlyRuntime *rt, const KlyWorld *w, KlyDVec3 at, double tick, KlyTide *out) {
    const KlyCelestialDesc *d = world_celestial(rt, w);
    *out = (KlyTide){ 0 };
    if (!d) return false;
    kly_celestial_tide(d, celestial_time(rt, d, tick), at, out);
    double rate = d->rate > 0 ? (double)d->rate : 1.0;
    out->rate = (float)((double)out->rate * rate); /* per simulated second */
    return true;
}

bool kly_runtime_celestial_date(KlyRuntime *rt, const KlyWorld *w, KlyCalendarDate *out) {
    const KlyCelestialDesc *d = world_celestial(rt, w);
    memset(out, 0, sizeof *out);
    if (!d) return false;
    kly_calendar_date(&d->calendar, d->seed, celestial_time(rt, d, (double)rt->tick), out);
    return true;
}

bool kly_runtime_tide(KlyRuntime *rt, const KlyWorld *w, KlyDVec3 at, KlyTide *out) {
    return kly_runtime_tide_at(rt, w, at, (double)rt->tick, out);
}

/* A KlyEnvironment over the world file's environment: fog and exposure
 * replace it, the sky and grade fields override where they are not 0. */
void kly_environment_override(KlyEnvironmentDesc *d, const KlyEnvironment *ev) {
    d->fog = (KlyRenderFog){ .density = ev->fog_density, .height_falloff = ev->fog_height_falloff,
                             .base_height = ev->fog_base_height, .anisotropy = ev->fog_anisotropy,
                             .albedo = ev->fog_albedo, .distance = ev->fog_distance, .color = d->fog.color };
    d->exposure = ev->exposure;
    KlySkyDesc *s = &d->sky;
    if (ev->time_of_day > 0) s->time_of_day = ev->time_of_day;
    if (kly_v3_len2(ev->sun_direction) > 0) {
        s->time_of_day = -1.0f;
        s->sun_direction = ev->sun_direction;
    }
    if (ev->turbidity > 0) s->turbidity = ev->turbidity;
    if (ev->sun_intensity > 0) s->sun_intensity = ev->sun_intensity;
    if (kly_v3_len2(ev->sun_tint) > 0) s->sun_tint = ev->sun_tint;
    if (ev->ambient > 0) s->ambient = ev->ambient;
    if (ev->cloud_coverage != 0) s->cloud_coverage = KLY_MAX(ev->cloud_coverage, 0.0f);
    if (kly_v3_len2(ev->fog_color) > 0) d->fog.color = ev->fog_color;
    if (ev->grade_saturation > 0) d->grade.saturation = ev->grade_saturation;
    if (ev->grade_contrast > 0) d->grade.contrast = ev->grade_contrast;
    if (ev->grade_temperature != 0) d->grade.temperature = ev->grade_temperature;
}

/* The sky model of a desc: kly_sky_model runs only for settings not seen
 * lately (a few worlds' skies are kept). */
static void sky_model(KlyRuntime *rt, const KlySkyDesc *d, KlySkyModel *out) {
    uint64_t frame = ++rt->sky_uses;
    RtSkyCache *oldest = NULL;
    kly_vec_foreach(RtSkyCache, c, &rt->sky_cache) {
        if (memcmp(&c->desc, d, sizeof *d) == 0) {
            c->used = frame;
            *out = c->model;
            return;
        }
        if (!oldest || c->used < oldest->used) oldest = c;
    }
    RtSkyCache *c = rt->sky_cache.len < 8 ? kly_vec_push_zero(&rt->sky_cache) : oldest;
    c->desc = *d;
    c->used = frame;
    kly_sky_model(d, &c->model);
    *out = c->model;
}

/* World file defaults, overridden by the winning KlyEnvironment component
 * of each world (highest priority, then lowest GUID: independent of
 * iteration order). */
static void collect_environments(KlyRuntime *rt, RtFrame *f) {
    kly_vec_clear(&rt->s_envs);
    for (uint32_t i = 0; i < f->zone_count + 1; ++i) {
        KlyWorld *w = i == 0 ? f->world : f->zones[i - 1].world;
        bool have = false;
        kly_vec_foreach(RtEnvironment, e, &rt->s_envs) have |= e->world == w;
        if (!w || have) continue;
        RtEnvironment *env = kly_vec_push_zero(&rt->s_envs);
        world_environment(rt, w, env);
    }
    uint32_t n = rt->s_envs.len;
    int32_t *prio = KLY_NEW_ARRAY(int32_t, n ? n : 1);
    uint64_t *guid = KLY_NEW_ARRAY(uint64_t, n ? n : 1);
    const KlyEnvironment **win = KLY_NEW_ARRAY(const KlyEnvironment *, n ? n : 1);
    KlyIter it = kly_query_iter(rt->ecs, rt->q_env);
    while (kly_query_next(&it)) {
        const KlyEnvironment *ev = kly_field(&it, KlyEnvironment, 0);
        for (uint32_t r = 0; r < it.count; ++r) {
            KlyWorld *w;
            KlyGlobalPos g;
            if (!kly_runtime_entity_global(rt, it.entities[r], &w, &g)) continue;
            uint64_t id = kly_entity_guid(rt->ecs, it.entities[r]);
            for (uint32_t k = 0; k < n; ++k) {
                if (rt->s_envs.data[k].world != w) continue;
                if (win[k] && (ev[r].priority < prio[k] || (ev[r].priority == prio[k] && id >= guid[k]))) continue;
                win[k] = &ev[r];
                prio[k] = ev[r].priority;
                guid[k] = id;
            }
        }
    }
    for (uint32_t k = 0; k < n; ++k) {
        RtEnvironment *e = &rt->s_envs.data[k];
        if (win[k]) kly_environment_override(&e->desc, win[k]);
        sky_model(rt, &e->desc.sky, &e->sky);
    }
    kly_free(prio);
    kly_free(guid);
    kly_free(win);
    f->environments = rt->s_envs.data;
    f->environment_count = rt->s_envs.len;
}

bool kly_light_render(const KlyLight *l, KlyQuat rot, KlyRenderLight *out) {
    if (!(l->intensity > 0)) return false;
    KlyQuat q = kly_quat_norm(rot);
    KlyVec3 col = kly_v3_len2(l->color) > 0 ? l->color : kly_v3(1, 1, 1);
    float inner = l->inner_angle > 0 ? l->inner_angle : 25.0f;
    float outer = l->outer_angle > 0 ? l->outer_angle : 40.0f;
    *out = (KlyRenderLight){ .type = l->type == 1 ? KLY_LIGHT_SPOT : KLY_LIGHT_POINT,
                             .direction = kly_quat_rotate(q, kly_v3(0, 0, -1)), .color = col,
                             .intensity = l->intensity, .range = l->range > 0 ? l->range : 10.0f,
                             .inner_angle = KLY_MIN(inner, outer) * KLY_DEG2RAD, .outer_angle = outer * KLY_DEG2RAD,
                             .shadows = l->shadows };
    return true;
}

/* Every KlyLight of a resident world, by GUID (presentation only). */
static int light_guid_cmp(const void *a, const void *b) {
    uint64_t x = ((const RtLight *)a)->guid, y = ((const RtLight *)b)->guid;
    return x < y ? -1 : x > y;
}

static void collect_lights(KlyRuntime *rt, RtFrame *f) {
    kly_vec_clear(&rt->s_lights);
    KlyIter it = kly_query_iter(rt->ecs, rt->q_lights);
    while (kly_query_next(&it)) {
        const KlyLight *l = kly_field(&it, KlyLight, 0);
        for (uint32_t r = 0; r < it.count; ++r) {
            KlyWorld *w;
            KlyGlobalPos g;
            KlyRenderLight rl;
            if (l[r].intensity <= 0 || !kly_runtime_entity_global(rt, it.entities[r], &w, &g)) continue;
            const KlyTransform *t = kly_get(rt->ecs, it.entities[r], KlyTransform);
            if (!kly_light_render(&l[r], t ? t->rot : kly_quat_identity(), &rl)) continue;
            RtLight *o = kly_vec_push_zero(&rt->s_lights);
            o->world = w;
            o->guid = kly_entity_guid(rt->ecs, it.entities[r]);
            o->pos = kly_world_pos_to_d(w, g);
            o->light = rl;
        }
    }
    if (rt->s_lights.len > 1) qsort(rt->s_lights.data, rt->s_lights.len, sizeof(RtLight), light_guid_cmp);
    f->lights = rt->s_lights.data;
    f->light_count = rt->s_lights.len;
}

static int probe_guid_cmp(const void *a, const void *b) {
    uint64_t x = ((const RtProbe *)a)->guid, y = ((const RtProbe *)b)->guid;
    return x < y ? -1 : x > y;
}

static void collect_probes(KlyRuntime *rt, RtFrame *f) {
    kly_vec_clear(&rt->s_probes);
    KlyIter it = kly_query_iter(rt->ecs, rt->q_probes);
    while (kly_query_next(&it)) {
        const KlyLightProbe *p = kly_field(&it, KlyLightProbe, 0);
        for (uint32_t r = 0; r < it.count; ++r) {
            KlyWorld *w;
            KlyGlobalPos g;
            if (!kly_runtime_entity_global(rt, it.entities[r], &w, &g)) continue;
            RtProbe *o = kly_vec_push_zero(&rt->s_probes);
            o->world = w;
            o->guid = kly_entity_guid(rt->ecs, it.entities[r]);
            o->pos = kly_world_pos_to_d(w, g);
            o->type = p[r].type;
            o->size = p[r].size;
            o->spacing = p[r].spacing;
        }
    }
    if (rt->s_probes.len > 1) qsort(rt->s_probes.data, rt->s_probes.len, sizeof(RtProbe), probe_guid_cmp);
    f->probes = rt->s_probes.data;
    f->probe_count = rt->s_probes.len;
    double v;
    f->probe_budget = kly_setting_applied(rt->settings, "render.probes.budget", &v) ? (uint32_t)KLY_CLAMP(v, 0.0, 256.0) : 8u;
}

static KlyRenderFocus camera_focus(const KlyRuntime *rt, uint32_t view);

bool kly_runtime_environment(KlyRuntime *rt, uint32_t view, KlyRuntimeEnvironment *out) {
    KlyRuntimeFrameView cv;
    if (!kly_runtime_camera(rt, view, 16, 16, &cv)) return false;
    RtFrame f = { .world = cv.world };
    collect_environments(rt, &f);
    KlyRenderFocus focus = camera_focus(rt, view);
    const RtEnvironment *e = f.environment_count ? &f.environments[0] : NULL;
    *out = (KlyRuntimeEnvironment){ .focus_distance = focus.distance, .focus_range = focus.range, .focus_max_blur = focus.max_blur };
    if (e) {
        out->fog_density = e->desc.fog.density;
        out->fog_height_falloff = e->desc.fog.height_falloff;
        out->fog_base_height = e->desc.fog.base_height;
        out->fog_anisotropy = e->desc.fog.anisotropy;
        out->fog_albedo = e->desc.fog.albedo;
        out->fog_distance = e->desc.fog.distance;
        out->exposure = e->desc.exposure;
    }
    return true;
}

bool kly_runtime_environment_desc(KlyRuntime *rt, uint32_t view, KlyEnvironmentDesc *out) {
    KlyRuntimeFrameView cv;
    if (!kly_runtime_camera(rt, view, 16, 16, &cv)) return false;
    RtFrame f = { .world = cv.world };
    collect_environments(rt, &f);
    if (f.environment_count) *out = f.environments[0].desc;
    else kly_environment_default(out);
    return true;
}

/* Depth of field from the view's camera (or focus) entity. */
static KlyRenderFocus camera_focus(const KlyRuntime *rt, uint32_t view) {
    KlyRenderFocus out = { 0 };
    const RtView *v = &rt->views[view];
    KlyEntity e = v->focus_guid ? kly_entity_by_guid(rt->ecs, v->focus_guid)
                                : v->camera_guid ? kly_entity_by_guid(rt->ecs, v->camera_guid) : KLY_ENTITY_NULL;
    const KlyCameraFocus *cf = e ? kly_get(rt->ecs, e, KlyCameraFocus) : NULL;
    if (!cf) return out;
    out.distance = cf->distance;
    out.range = cf->range;
    out.max_blur = cf->max_blur;
    KlyEntity t = cf->target ? kly_entity_by_guid(rt->ecs, cf->target) : KLY_ENTITY_NULL;
    KlyWorld *cw, *tw;
    KlyGlobalPos cg, tg;
    if (t && kly_runtime_entity_global(rt, e, &cw, &cg) && kly_runtime_entity_global(rt, t, &tw, &tg) && cw == tw) {
        if (!kly_get(rt->ecs, e, KlyCamera)) cg.local.y += RT_EYE_HEIGHT; /* the eye, as kly_runtime_camera places it */
        KlyDVec3 a = kly_world_pos_to_d(cw, cg), b = kly_world_pos_to_d(tw, tg);
        double dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z;
        out.distance = (float)sqrt(dx * dx + dy * dy + dz * dz);
    }
    return out;
}

typedef struct HookCtx {
    KlyRuntime *rt;
    const KlyRuntimeFrameView *main;
} HookCtx;

static void views_hook(void *user, KlyRenderGraph *g) {
    HookCtx *h = user;
    h->rt->desc.hooks.render_views(h->rt->desc.hooks.user, h->rt, g, h->main);
}

/* Whether two HLOD nodes cover overlapping cells (one contains the other). */
static bool hlod_overlaps(KlyHlodKey a, KlyHlodKey b) {
    if (a.world != b.world) return false;
    while (a.level < b.level) a = kly_hlod_parent(a);
    while (b.level < a.level) b = kly_hlod_parent(b);
    return kly_iv3_eq(a.block, b.block);
}

static bool hlod_in(const KlyHlodKey *keys, uint32_t n, KlyHlodKey k) {
    for (uint32_t i = 0; i < n; ++i)
        if (keys[i].world == k.world && keys[i].level == k.level && kly_iv3_eq(keys[i].block, k.block)) return true;
    return false;
}

static KlyIVec3 node_origin(KlyHlodKey k) {
    return kly_iv3(k.block.x * (1 << k.level), k.block.y * (1 << k.level), k.block.z * (1 << k.level));
}

/* Coverage for a KlyViewZone: 0 means fully drawn, so an alpha of 0 (shown
 * for its first frame, before the fade starts) becomes a sliver. */
static float coverage(float alpha) { return alpha >= 1.0f ? 0.0f : KLY_MAX(alpha, 1e-4f); }

/* Fills f's zone list (every resident world: portal views may look into
 * any), portal surfaces and the blending shift (main thread).
 *
 * Cross-fades (temporal dither, stream.h fade state): a Full zone fading in
 * draws with its alpha and its level-0 HLOD with the complementary pattern
 * (with no LOD drawn behind it, the zone shows fully);
 * an HLOD node fading in draws with its alpha, and the nodes it replaces
 * (drawn last frame, still resident, no longer selected) keep drawing with
 * the complement until every overlapping replacement is fully in. */
static void collect_zones(KlyRuntime *rt, const KlyRuntimeFrameView *cv, RtFrame *f) {
    kly_vec_clear(&rt->s_draw);
    kly_vec_clear(&rt->s_fading);
    kly_vec_clear(&rt->s_hlod_now);
    kly_vec_foreach(KlyZoneKey, k, &rt->instantiated) {
        KlyWorld *w;
        KlyZoneKey key = kly_project_zone_resolve(rt->project, *k, &w);
        RtGpuZone *gz = (RtGpuZone *)(uintptr_t)kly_map_get_or(&rt->render_zones, key, 0);
        if (!gz || !rt_render_zone_resident(gz)) continue; /* its LOD stays until it is on the GPU */
        KlyZoneStreamState st = kly_stream_zone_state(rt->stream, key);
        KlyIVec3 anchor = kly_world_zone_anchor(w, key);
        float alpha = st.fade.draw_full ? st.fade.full_alpha : 1.0f;
        kly_vec_push(&rt->s_draw, ((RtDrawZone){ w, gz, anchor, coverage(alpha), false }));
        if (alpha < 1.0f) kly_vec_push(&rt->s_fading, ((RtFading){ kly_hlod_key(w, anchor, 0), alpha, rt->s_draw.len - 1 }));
    }
    uint32_t n = kly_stream_hlod_selected(rt->stream, NULL, 0);
    kly_vec_resize(&rt->s_hlod, n);
    kly_stream_hlod_selected(rt->stream, rt->s_hlod.data, n);
    kly_vec_foreach(KlyHlodKey, k, &rt->s_hlod) {
        if (!kly_stream_hlod_resident(rt->stream, *k)) continue;
        float fade = 0.0f;
        bool complement = false;
        KlyZoneKey z = k->level == 0 ? kly_world_zone_at_cell(k->world, k->block) : 0;
        KlyZoneStreamState st = z ? kly_stream_zone_state(rt->stream, z) : (KlyZoneStreamState){ 0 };
        RtGpuZone *full = z && st.instantiated ? (RtGpuZone *)(uintptr_t)kly_map_get_or(&rt->render_zones, z, 0) : NULL;
        if (full && !rt_render_zone_resident(full)) {
            /* the zone's geometry is still uploading: its LOD shows in full */
        } else if (z && st.instantiated) {
            /* the LOD side of a Full zone's fade */
            if (!st.fade.draw_lod) continue;
            fade = st.fade.draw_full ? 1.0f - st.fade.full_alpha : 0.0f;
            complement = fade > 0.0f && fade < 1.0f;
            if (fade >= 1.0f) fade = 0.0f;
        } else {
            float alpha = kly_stream_hlod_alpha(rt->stream, *k);
            fade = coverage(alpha);
            if (alpha < 1.0f) kly_vec_push(&rt->s_fading, ((RtFading){ *k, alpha, UINT32_MAX }));
        }
        RtGpuZone *gz = rt_hlod_gpu(rt, *k);
        if (!gz) continue;
        kly_vec_push(&rt->s_draw, ((RtDrawZone){ k->world, gz, node_origin(*k), fade, complement }));
        kly_vec_push(&rt->s_hlod_now, *k);
    }
    /* nodes being replaced: fade out against the least faded-in replacement */
    kly_vec_foreach(KlyHlodKey, k, &rt->hlod_drawn) {
        if (hlod_in(rt->s_hlod.data, rt->s_hlod.len, *k) || !kly_stream_hlod_resident(rt->stream, *k)) continue;
        float m = 1.0f;
        kly_vec_foreach(RtFading, fd, &rt->s_fading) if (hlod_overlaps(fd->key, *k)) m = KLY_MIN(m, fd->alpha);
        if (m >= 1.0f) continue;
        RtGpuZone *gz = rt_hlod_gpu(rt, *k);
        if (!gz) continue;
        float fade = 1.0f - m;
        kly_vec_push(&rt->s_draw, ((RtDrawZone){ k->world, gz, node_origin(*k), fade >= 1.0f ? 0.0f : fade, fade < 1.0f }));
        kly_vec_push(&rt->s_hlod_now, *k);
    }
    /* A Full zone with no LOD drawn behind it shows fully: never a gap. */
    kly_vec_foreach(RtFading, fd, &rt->s_fading) {
        if (fd->draw == UINT32_MAX) continue;
        bool behind = false;
        kly_vec_foreach(KlyHlodKey, k, &rt->s_hlod_now) behind |= hlod_overlaps(fd->key, *k);
        if (!behind) rt->s_draw.data[fd->draw].fade = 0.0f;
    }
    kly_vec_clear(&rt->hlod_drawn);
    kly_vec_foreach(KlyHlodKey, k, &rt->s_hlod_now) kly_vec_push(&rt->hlod_drawn, *k);
    KlyIVec3 cs = kly_world_cell_size(cv->world);
    f->world = cv->world;
    f->rot = cv->rot;
    f->near_m = 0.1f;
    f->portals = kly_portal_surfaces(rt->portals, &f->portal_count);
    f->settings = rt->settings;
    KlyShift sh = kly_shift_active(rt->shifts);
    f->shifting = sh && kly_shift_blend(rt->shifts, sh, kly_runtime_time(rt), &f->blend);
    f->view = cv->view;
    f->proj = cv->proj;
    f->camera_cell = cv->camera.cell;
    f->camera_local = cv->camera.local;
    f->cell_size = kly_dv3(cs.x, cs.y, cs.z);
    rt_anim_draw_zones(rt, f, &rt->s_draw);
    rt_movers_draw_zones(rt, &rt->s_draw);
    rt_placements_prev(rt, rt->s_draw.data, rt->s_draw.len, kly_runtime_time(rt));
    f->zones = rt->s_draw.data;
    f->zone_count = rt->s_draw.len;
    f->width = cv->width;
    f->height = cv->height;
    f->clear_color = kly_v4(0.45f, 0.6f, 0.8f, 1.0f);
    f->time_s = (float)kly_runtime_time(rt);
    f->tick = (double)rt->tick + KLY_CLAMP(rt->accumulator * rt->hz, 0.0, 1.0);
    f->tick_seconds = 1.0 / (double)rt->hz;
    RtWorld *rw = rt_world(rt, cv->world);
    f->terrain = rw ? rw->terrain : NULL;
    f->camera_world = kly_world_pos_to_d(cv->world, cv->camera);
    rt_water_frame(rt, cv->world, f->camera_world, 0.0f, f);
}

static bool frame_for(KlyRuntime *rt, uint32_t width, uint32_t height, KlyRuntimeFrameView *cv, RtFrame *f,
                      HookCtx *hc) {
    if (!rt->render || !kly_runtime_camera(rt, 0, width, height, cv)) return false;
    memset(f, 0, sizeof *f);
    collect_zones(rt, cv, f);
    collect_environments(rt, f);
    collect_lights(rt, f);
    collect_probes(rt, f);
    f->focus = camera_focus(rt, 0);
    double v;
    f->foliage_density = kly_setting_applied(rt->settings, "render.foliage.density", &v) ? (float)KLY_CLAMP(v, 0.0, 1.0) : 1.0f;
    f->shift_simplified = kly_setting_applied(rt->settings, "render.shift.quality", &v) && v == 1.0;
    if (rt->ui) { /* the game UI is the frame's last pass */
        f->ui = rt_ui_draw;
        f->ui_user = rt;
    }
    if (rt->desc.hooks.render_views) {
        hc->rt = rt;
        hc->main = cv;
        f->hook = views_hook;
        f->hook_user = hc;
    }
    return true;
}

/* After a frame was drawn: stream fades advance by the presentation time
 * since the last frame (simulation time plus the interpolation alpha), not
 * by frames drawn, so a frame shows the fade state of its time whatever
 * the frame rate (a capture at the same time as the last frame changes
 * nothing). */
static void present_fades(KlyRuntime *rt) {
    double now = kly_runtime_time(rt) + (double)kly_runtime_alpha(rt) / (double)rt->hz;
    float dt = rt->presented && now > rt->present_time ? (float)(now - rt->present_time) : 0.0f;
    rt->present_time = now;
    rt->presented = true;
    kly_stream_present(rt->stream, dt);
}

void kly_runtime_wait_resident(KlyRuntime *rt) {
    if (rt && rt->render) rt_render_wait_resident(rt->render);
}

bool kly_runtime_render_offscreen(KlyRuntime *rt, uint32_t width, uint32_t height, uint8_t *rgba) {
    KlyRuntimeFrameView cv;
    RtFrame f;
    HookCtx hc;
    if (rt->render) rt_apply_pending_settings(rt); /* a capture shows the settings as they are now */
    if (!frame_for(rt, width, height, &cv, &f, &hc)) return false;
    bool ok = rt_render_offscreen(rt->render, &f, rgba);
    if (ok) present_fades(rt);
    return ok;
}

bool kly_runtime_render_to_texture(KlyRuntime *rt, KlyTexture target, bool external) {
    KlyRhi *rhi = rt->render ? rt_render_rhi(rt->render) : NULL;
    const KlyTextureDesc *td = rhi ? kly_rhi_texture_desc(rhi, target) : NULL;
    if (!td) return false;
    KlyRuntimeFrameView cv;
    RtFrame f;
    HookCtx hc;
    rt_apply_pending_settings(rt); /* a capture shows the settings as they are now */
    if (!frame_for(rt, td->width, td->height, &cv, &f, &hc)) return false;
    /* the first frame into a texture finds it in no layout yet */
    bool first = !kly_map_has(&rt->render_targets, target.id);
    bool ok = rt_render_to_texture(rt->render, &f, target, external, first);
    kly_map_set(&rt->render_targets, target.id, 1);
    if (ok) present_fades(rt);
    return ok;
}

void kly_runtime_forget_render_target(KlyRuntime *rt, KlyTexture target) { kly_map_remove(&rt->render_targets, target.id); }

bool kly_runtime_set_window(KlyRuntime *rt, KlyWindow *window) {
    rt_render_detach_window(rt->render);
    rt->desc.window = window;
    if (!window || !rt->render) return window == NULL;
    if (rt_render_attach_window(rt->render, window)) return true;
    kly_log_warn("runtime: no swapchain for the new window");
    rt->desc.window = NULL;
    return false;
}

bool kly_runtime_present(KlyRuntime *rt) {
    if (!rt->render || !rt->desc.window) return false;
    int32_t w, h;
    kly_window_pixel_size(rt->desc.window, &w, &h);
    KlyRuntimeFrameView cv;
    RtFrame f;
    HookCtx hc;
    if (w <= 0 || h <= 0 || !frame_for(rt, (uint32_t)w, (uint32_t)h, &cv, &f, &hc)) return false;
    bool ok = rt_render_present(rt->render, &f);
    if (ok) present_fades(rt);
    return ok;
}

KlyRuntimeRenderStats kly_runtime_render_stats(const KlyRuntime *rt) {
    KlyRuntimeRenderStats s = { 0 };
    s.gpu_zones = rt->render_zones.count;
    kly_mutex_lock((KlyMutex *)&rt->hlod_lock);
    s.hlod_baked = rt->hlod_bakes;
    s.hlod_digest = rt_hlod_digest(rt, &s.hlod_gpu_pending); /* under the lock */
    s.hlod_gpu_baked = rt->hlod_gpu_bakes;
    s.hlod_loaded = rt->hlod_handles.count;
    s.hlod_hidden_statics = rt_hlod_hidden_count(rt); /* under the lock */
    kly_mutex_unlock((KlyMutex *)&rt->hlod_lock);
    s.zones_uploaded = rt->zones_cooked;
    rt_anim_render_stats(rt, &s);
    rt_movers_render_stats(rt, &s);
    s.shaders_compiling = rt_shaders_compiling(rt);
    if (rt->render)
        s.swapchain = rt_render_present_info(rt->render, &s.vsync, &s.vsync_optional, &s.present_width, &s.present_height,
                                             &s.presented);
    return s;
}
