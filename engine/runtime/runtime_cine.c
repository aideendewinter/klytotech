/* Cinematics in the runtime: the camera system's view of the engine
 * (zone frames within a world, portal links across worlds, relocation
 * for world shifts, physics for collision, input actions), the portal hook
 * that turns cameras with the entities that cross, timeline audio cues,
 * and the presented camera of a view (a brain's interpolated output). */
#include "kly/timeline.h"

#include "runtime_internal.h"

#include <math.h>

static bool zone_of(const KlyRuntime *rt, KlyEntity e, KlyWorld **w, KlyZoneRef *z) {
    return rt->portals && kly_portal_entity_zone(rt->portals, e, w, z);
}

/* Translation from zone `from`'s local frame to zone `to`'s (one world). */
static KlyPortalXf zone_shift(KlyWorld *w, KlyIVec3 from, KlyIVec3 to) {
    KlyVec3 t = kly_world_global_to_zone(w, to, kly_world_zone_to_global(w, from, kly_v3(0, 0, 0)));
    return (KlyPortalXf){ kly_quat_identity(), t };
}

bool rt_cine_frame_xf(void *user, KlyEntity from, KlyEntity to, KlyPortalXf *out) {
    KlyRuntime *rt = user;
    KlyWorld *wa, *wb;
    KlyZoneRef za, zb;
    bool ha = zone_of(rt, from, &wa, &za), hb = zone_of(rt, to, &wb, &zb);
    *out = kly_portal_xf_identity();
    if (!ha || !hb) return true; /* outside any zone: one shared frame */
    if (wa == wb) {
        *out = zone_shift(wa, za.anchor, zb.anchor);
        return true;
    }
    /* across worlds: through the portal the one or the other last crossed */
    for (int pass = 0; pass < 2; pass++) {
        const KlyPortalTraveller *tv = kly_get(rt->ecs, pass == 0 ? from : to, KlyPortalTraveller);
        if (!tv || !tv->last_portal) continue;
        const KlyPortalInfo *p = kly_portal_find(rt->portals, tv->last_portal);
        const KlyPortalInfo *e = p ? kly_portal_find(rt->portals, p->partner) : NULL;
        if (!p || !e || !p->active || !e->active) continue;
        if (pass == 0) { /* `from` went p -> e: back through e's link into p's world */
            if (e->world != wa || p->world != wb) continue;
            *out = kly_portal_xf_mul(zone_shift(wb, p->zone.anchor, zb.anchor),
                                     kly_portal_xf_mul(e->link, zone_shift(wa, za.anchor, e->zone.anchor)));
        } else { /* `to` went p -> e: forward through p's link */
            if (p->world != wa || e->world != wb) continue;
            *out = kly_portal_xf_mul(zone_shift(wb, e->zone.anchor, zb.anchor),
                                     kly_portal_xf_mul(p->link, zone_shift(wa, za.anchor, p->zone.anchor)));
        }
        return true;
    }
    return false;
}

/* Worlds paired for shifts share cell size and origin: a global position
 * is the same place in both. */
static bool cine_pair_xf(void *user, KlyEntity from, KlyEntity to, KlyPortalXf *out) {
    KlyRuntime *rt = user;
    KlyWorld *wa, *wb;
    KlyZoneRef za, zb;
    if (!rt->project || !zone_of(rt, from, &wa, &za) || !zone_of(rt, to, &wb, &zb) || wa == wb) return false;
    if (kly_project_world_partner(rt->project, wa, NULL) != wb) return false;
    KlyVec3 t = kly_world_global_to_zone(wb, zb.anchor, kly_world_zone_to_global(wa, za.anchor, kly_v3(0, 0, 0)));
    *out = (KlyPortalXf){ kly_quat_identity(), t };
    return true;
}

static bool cine_relocate(void *user, KlyEntity e, KlyEntity ref, KlyTransform local) {
    KlyRuntime *rt = user;
    KlyWorld *w;
    KlyZoneRef z;
    const KlyTransform *cur = kly_get(rt->ecs, e, KlyTransform);
    if (!cur || !zone_of(rt, ref, &w, &z)) return false;
    /* the rigid transform taking the current pose onto `local` */
    KlyQuat r = kly_quat_norm(kly_quat_mul(local.rot, kly_quat_conj(kly_quat_norm(cur->rot))));
    KlyPortalXf xf = { r, kly_v3_sub(local.pos, kly_quat_rotate(r, cur->pos)) };
    if (!kly_portal_relocate(rt->portals, e, w, z, xf, false)) return false;
    kly_portal_traveller_reset(rt->ecs, e);
    return true;
}

static KlyPhysicsWorld *cine_physics(void *user, KlyEntity e, KlyVec3 *offset) {
    KlyRuntime *rt = user;
    KlyWorld *w;
    KlyZoneRef z;
    *offset = kly_v3(0, 0, 0);
    if (!zone_of(rt, e, &w, &z)) return NULL;
    RtWorld *rw = rt_world(rt, w);
    if (!rw || !rw->physics || !rw->binding) return NULL;
    KlyDVec3 o = kly_physics_ecs_zone_offset(rw->binding, kly_target(rt->ecs, e, KLY_ID(InZone), 0));
    *offset = kly_v3((float)o.x, (float)o.y, (float)o.z);
    return rw->physics;
}

static KlyBodyId cine_body(void *user, KlyEntity e) {
    KlyRuntime *rt = user;
    const KlyPhysicsHandle *h = kly_get(rt->ecs, e, KlyPhysicsHandle);
    return h ? (KlyBodyId)h->body : (KlyBodyId)0;
}

static float cine_input(void *user, const char *action) {
    KlyRuntime *rt = user;
    uint32_t a = kly_input_map_find(rt->input_map, action);
    return a != KLY_ACTION_NONE ? kly_input_value(rt->input, a) : 0.0f;
}

void rt_cine_create(KlyRuntime *rt) {
    rt->cams = kly_camera_create(&(KlyCameraDesc){
        .ecs = rt->ecs, .library = kly_runtime_anim_library(rt), .physics = rt->physics,
        .env = { .frame_xf = rt_cine_frame_xf, .relocate = cine_relocate, .physics = cine_physics, .body = cine_body,
                 .input = cine_input, .user = rt, .pair_xf = cine_pair_xf } });
}

void rt_cine_destroy(KlyRuntime *rt) {
    kly_vec_foreach(RtVoice, v, &rt->tl_voices) if (rt->audio) kly_audio_voice_stop(rt->audio, v->voice);
    kly_vec_free(&rt->tl_voices);
    kly_vec_foreach(RtSound, s, &rt->tl_sounds) {
        if (rt->audio && s->clip) kly_audio_clip_release(rt->audio, s->clip);
        if (s->mapped) kly_cooked_unmap(&s->file);
    }
    kly_vec_free(&rt->tl_sounds);
    kly_camera_destroy(rt->cams);
    rt->cams = NULL;
}

/* After a portal crossing (or relocation), cameras turn with the entity. */
void rt_cine_crossed(KlyRuntime *rt, const KlyPortalCrossing *c) {
    if (rt->cams) kly_camera_on_relocate(rt->cams, c->entity, c->xf);
}

KlyCameraSystem *kly_runtime_cameras(const KlyRuntime *rt) { return rt->cams; }

/* ---- timeline audio (presentation) ---- */

KlyAudioClip rt_cine_clip(KlyRuntime *rt, uint64_t asset) {
    kly_vec_foreach(RtSound, s, &rt->tl_sounds) if (s->asset == asset) return s->clip;
    RtSound s = { .asset = asset };
    if (rt->assets && kly_assets_map(rt->assets, asset, &s.file)) {
        s.mapped = true;
        s.clip = kly_audio_clip_from_cooked(rt->audio, s.file.data, s.file.size);
    }
    kly_vec_push(&rt->tl_sounds, s);
    return s.clip;
}

/* A shift cue's sound: the name is an audio asset's path under assets/,
 * with or without its extension; a name that is none (an event name for
 * scripts' on_shift) plays nothing. */
static uint64_t cue_asset(KlyRuntime *rt, const char *name) {
    if (!rt->assets || !name[0]) return 0;
    KlyAssetRef a = kly_assets_find(rt->assets, name);
    static const char *const exts[] = { ".wav", ".ogg", ".mp3", ".flac" };
    char path[96];
    for (uint32_t i = 0; !a && i < KLY_ARRAY_COUNT(exts); i++) {
        snprintf(path, sizeof path, "%s%s", name, exts[i]);
        a = kly_assets_find(rt->assets, path);
    }
    return a;
}

void rt_shift_audio(KlyRuntime *rt, uint32_t first) {
    uint32_t n;
    const KlyShiftEvent *ev = kly_shift_events(rt->shifts, &n);
    if (!rt->audio) return;
    for (uint32_t i = first; i < n; i++) {
        if (ev[i].type != KLY_SHIFT_EVENT_CUE) continue;
        uint64_t asset = cue_asset(rt, ev[i].cue);
        KlyAudioClip clip = asset ? rt_cine_clip(rt, asset) : 0;
        if (clip) kly_audio_play(rt->audio, &(KlyAudioPlayDesc){ .clip = clip, .volume = 1.0f });
    }
}

/* Frame boundary: plays and stops the timeline's audio cues of the ticks
 * since the last frame, starting each sound at its offset (a scrub or a
 * load resumes it mid-clip). */
void rt_cine_audio(KlyRuntime *rt) {
    KlyTimelineSystem *tl = kly_runtime_timeline(rt);
    if (!rt->audio || !tl) return;
    uint32_t n;
    const KlyTimelineAudioCue *cues = kly_timeline_audio_cues(tl, &n);
    for (uint32_t i = 0; i < n; i++) {
        const KlyTimelineAudioCue *c = &cues[i];
        if (c->stop) {
            for (uint32_t k = 0; k < rt->tl_voices.len; k++)
                if (rt->tl_voices.data[k].key == c->key) {
                    kly_audio_voice_stop(rt->audio, rt->tl_voices.data[k].voice);
                    kly_vec_swap_remove(&rt->tl_voices, k);
                    break;
                }
            continue;
        }
        KlyAudioClip clip = rt_cine_clip(rt, c->asset);
        if (!clip) continue;
        KlyVoice v = kly_audio_play(rt->audio, &(KlyAudioPlayDesc){ .clip = clip, .volume = c->volume, .loop = c->loop,
                                                                     .start_seconds = c->offset > 0 ? c->offset : 0 });
        if (v) kly_vec_push(&rt->tl_voices, ((RtVoice){ c->key, v }));
    }
}
