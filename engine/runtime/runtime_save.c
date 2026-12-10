/* Saves: everything goes through save.h (profiles, zone chunks, parked
 * globals, the agents chunk, RNG streams, the GUID seed). The runtime adds
 * one chunk of its own with the tick, the views and their active zones,
 * and each world's physics origin; loading restores them and then settles
 * streaming so the views' zones are instantiated again.
 *
 * Exactness when streaming is not settled. Lockstep loads requested in
 * tick N land in tick N+1, so a save taken while requests are in flight
 * would describe a state the loader can't reproduce (it would instantiate
 * those zones before tick N+1 instead of during it). Saving therefore
 * settles streaming first, like a loading screen: the same lockstep rounds
 * the loader runs, without advancing time or touching the views. Both
 * sides then continue from the same settled state. The settle is part of
 * the simulation: a session being recorded notes it, and replays repeat it
 * at the same tick boundary. Save between ticks, never from inside one.
 *
 * Physics (version 3). Each resident world's simulation state is saved
 * after its origin (kly_physics_world_save: contact caches, sleep timers,
 * body ids...), so a body awake and in contact continues exactly. Loading
 * makes the world again, restoring that state (rt_physics_rebuild); after
 * the load's settle every owner makes its bodies and characters with their
 * keys and the restore finishes (rt_physics_after_load), all before the
 * next tick. Saves of versions 1 and 2 have no physics state: bodies start
 * cold from their components, as before.
 *
 * Portals (version 4). The streamer's portal input (zones resident through
 * portals, like the example's Outdoors behind the meadow portal) is saved,
 * and the load's settle requests exactly those zones: portal records are
 * only rebuilt by the next portal step, so they can't promote anything
 * before it. Worlds restoring a saved state stay through the settle, so
 * one resident only through a portal comes back with its state. The portal
 * ghosts (kinematic copies of bodies straddling a portal) are saved as
 * records; their bodies are keyed like any other, and the load makes them
 * again before the restores finish (kly_portal_ghosts_restore). Each
 * portal's frame at the last step, which the next step sweeps moving
 * portals from, is saved too.
 *
 * Stream hints (version 5). Hints game code holds are simulation input (a
 * Full hint keeps its zones instantiated), so they are saved with their ids
 * (kly_stream_hints_write) and are back before the load's settle, which
 * then instantiates the hinted zones like the run that saved had them. A
 * world shift's hint is left to the shift chunk (the shift hints again).
 *
 * Not saved: the ECS's own tick counter, which only times the collection
 * of empty archetype tables (every KLY_ECS_TABLE_IDLE_TICKS). Collection
 * only changes the order queries visit a recreated archetype's rows in, and
 * a load recreates every table in an order of its own anyway; nothing in
 * the simulation depends on that order (systems sort by GUID or entity),
 * which the save tests check by loading at other collection phases. */
#include "runtime_internal.h"

/* 2: each view's first-person body setting; 3: each world's physics state;
 * 4: the portal stream input and the portal ghosts; 5: the stream hints */
#define RT_CHUNK_VERSION 5u

static void write_pos(KlyBinWriter *w, KlyGlobalPos p) {
    kly_bin_vari(w, p.cell.x);
    kly_bin_vari(w, p.cell.y);
    kly_bin_vari(w, p.cell.z);
    kly_bin_f32(w, p.local.x);
    kly_bin_f32(w, p.local.y);
    kly_bin_f32(w, p.local.z);
}

static KlyGlobalPos read_pos(KlyBinReader *r) {
    KlyGlobalPos p;
    p.cell.x = (int32_t)kly_bin_read_vari(r);
    p.cell.y = (int32_t)kly_bin_read_vari(r);
    p.cell.z = (int32_t)kly_bin_read_vari(r);
    p.local.x = kly_bin_read_f32(r);
    p.local.y = kly_bin_read_f32(r);
    p.local.z = kly_bin_read_f32(r);
    return p;
}

static void write_ivec(KlyBinWriter *w, KlyIVec3 v) {
    kly_bin_vari(w, v.x);
    kly_bin_vari(w, v.y);
    kly_bin_vari(w, v.z);
}

static KlyIVec3 read_ivec(KlyBinReader *r) {
    KlyIVec3 v;
    v.x = (int32_t)kly_bin_read_vari(r);
    v.y = (int32_t)kly_bin_read_vari(r);
    v.z = (int32_t)kly_bin_read_vari(r);
    return v;
}

static void write_quat(KlyBinWriter *w, KlyQuat q) {
    kly_bin_f32(w, q.x);
    kly_bin_f32(w, q.y);
    kly_bin_f32(w, q.z);
    kly_bin_f32(w, q.w);
}

static KlyQuat read_quat(KlyBinReader *r) {
    KlyQuat q;
    q.x = kly_bin_read_f32(r);
    q.y = kly_bin_read_f32(r);
    q.z = kly_bin_read_f32(r);
    q.w = kly_bin_read_f32(r);
    return q;
}

static void write_v3(KlyBinWriter *w, KlyVec3 v) {
    kly_bin_f32(w, v.x);
    kly_bin_f32(w, v.y);
    kly_bin_f32(w, v.z);
}

static KlyVec3 read_v3(KlyBinReader *r) {
    KlyVec3 v;
    v.x = kly_bin_read_f32(r);
    v.y = kly_bin_read_f32(r);
    v.z = kly_bin_read_f32(r);
    return v;
}

/* Version 4: the portal stream input, the ghost records, the portals'
 * previous frames. */
static void write_portals(KlyRuntime *rt, KlyBinWriter *w) {
    uint32_t n = kly_stream_portal_zones(rt->stream, NULL, 0);
    kly_vec_resize(&rt->s_keys, n);
    kly_stream_portal_zones(rt->stream, rt->s_keys.data, n);
    kly_bin_varu(w, n);
    kly_vec_foreach(KlyZoneKey, k, &rt->s_keys) kly_bin_u64(w, *k);
    kly_vec_clear(&rt->s_keys);
    uint32_t ng = rt->portals ? kly_portal_ghost_records(rt->portals, NULL, 0) : 0;
    KlyPortalGhostRecord *g = KLY_NEW_ARRAY(KlyPortalGhostRecord, ng ? ng : 1);
    if (ng) kly_portal_ghost_records(rt->portals, g, ng);
    kly_bin_varu(w, ng);
    for (uint32_t i = 0; i < ng; ++i) {
        kly_bin_u64(w, g[i].entity_guid);
        kly_bin_u64(w, g[i].portal);
        kly_bin_str(w, kly_world_key(g[i].world));
        kly_bin_varu(w, g[i].saved_layer);
        kly_bin_u64(w, g[i].exit_zone.key);
        write_ivec(w, g[i].exit_zone.anchor);
        kly_bin_u8(w, g[i].exit_zone.implicit);
        write_quat(w, g[i].xf.rot);
        write_v3(w, g[i].xf.pos);
        write_quat(w, (KlyQuat){ g[i].plane.x, g[i].plane.y, g[i].plane.z, g[i].plane.w });
    }
    kly_free(g);
    uint32_t nf = rt->portals ? kly_portal_prev_frames(rt->portals, NULL, 0) : 0;
    KlyPortalPrevFrame *f = KLY_NEW_ARRAY(KlyPortalPrevFrame, nf ? nf : 1);
    if (nf) kly_portal_prev_frames(rt->portals, f, nf);
    kly_bin_varu(w, nf);
    for (uint32_t i = 0; i < nf; ++i) {
        kly_bin_u64(w, f[i].portal);
        kly_bin_str(w, kly_world_key(f[i].world));
        write_ivec(w, f[i].anchor);
        write_quat(w, f[i].frame.pose.rot);
        write_v3(w, f[i].frame.pose.pos);
        kly_bin_f32(w, f[i].frame.half_extents.x);
        kly_bin_f32(w, f[i].frame.half_extents.y);
    }
    kly_free(f);
}

/* Reads (with rt) or skips (NULL) what write_portals wrote. */
static void read_portals(KlyRuntime *rt, KlyBinReader *r) {
    uint64_t n = kly_bin_read_varu(r);
    for (uint64_t i = 0; i < n && !r->failed; ++i) {
        uint64_t k = kly_bin_read_u64(r);
        if (rt) kly_vec_push(&rt->load_portal_zones, k);
    }
    uint64_t ng = kly_bin_read_varu(r);
    for (uint64_t i = 0; i < ng && !r->failed; ++i) {
        KlyPortalGhostRecord g = { 0 };
        g.entity_guid = kly_bin_read_u64(r);
        g.portal = kly_bin_read_u64(r);
        KlyStr wk = kly_bin_read_str(r);
        g.saved_layer = (uint32_t)kly_bin_read_varu(r);
        g.exit_zone.key = kly_bin_read_u64(r);
        g.exit_zone.anchor = read_ivec(r);
        g.exit_zone.implicit = kly_bin_read_u8(r) != 0;
        g.xf.rot = read_quat(r);
        g.xf.pos = read_v3(r);
        KlyQuat pl = read_quat(r);
        g.plane = kly_v4(pl.x, pl.y, pl.z, pl.w);
        if (!rt) continue;
        char key[KLY_WORLD_KEY_MAX + 1] = { 0 };
        memcpy(key, wk.ptr, KLY_MIN(wk.len, (size_t)KLY_WORLD_KEY_MAX));
        g.world = kly_project_world(rt->project, key);
        g.exit_zone.world = g.world;
        if (g.world) kly_vec_push(&rt->load_ghosts, g);
    }
    uint64_t nf = kly_bin_read_varu(r);
    KlyPortalPrevFrame *frames = rt ? KLY_NEW_ARRAY(KlyPortalPrevFrame, nf && !r->failed && nf < 65536 ? nf : 1) : NULL;
    uint32_t kept = 0;
    for (uint64_t i = 0; i < nf && !r->failed; ++i) {
        KlyPortalPrevFrame f = { 0 };
        f.portal = kly_bin_read_u64(r);
        KlyStr wk = kly_bin_read_str(r);
        f.anchor = read_ivec(r);
        f.frame.pose.rot = read_quat(r);
        f.frame.pose.pos = read_v3(r);
        f.frame.half_extents.x = kly_bin_read_f32(r);
        f.frame.half_extents.y = kly_bin_read_f32(r);
        if (!rt || i >= 65536) continue;
        char key[KLY_WORLD_KEY_MAX + 1] = { 0 };
        memcpy(key, wk.ptr, KLY_MIN(wk.len, (size_t)KLY_WORLD_KEY_MAX));
        f.world = kly_project_world(rt->project, key);
        if (f.world) frames[kept++] = f;
    }
    if (rt && rt->portals && !r->failed) kly_portal_restore_prev_frames(rt->portals, frames, kept);
    kly_free(frames);
}

static void chunk_write(void *user, KlyBinWriter *w) {
    KlyRuntime *rt = user;
    kly_bin_varu(w, RT_CHUNK_VERSION);
    kly_bin_u64(w, rt->tick);
    kly_bin_varu(w, KLY_RUNTIME_MAX_VIEWS);
    for (uint32_t i = 0; i < KLY_RUNTIME_MAX_VIEWS; ++i) {
        const RtView *v = &rt->views[i];
        kly_bin_u8(w, v->used);
        if (!v->used) continue;
        kly_bin_u64(w, v->focus_guid);
        kly_bin_str(w, v->camera_name ? v->camera_name : "");
        kly_bin_u64(w, v->camera_guid);
        bool active = v->has_tracker && v->tracker.has_active;
        kly_bin_u8(w, active);
        if (active) {
            kly_bin_str(w, kly_world_key(v->tracker.world));
            kly_bin_u64(w, v->tracker.active.key);
            write_ivec(w, v->tracker.active.anchor);
            kly_bin_u8(w, v->tracker.active.implicit);
        }
        kly_bin_u8(w, v->has_focus);
        if (v->has_focus) {
            write_pos(w, v->focus);
            write_pos(w, v->prev_focus);
        }
        kly_bin_varu(w, v->body);
    }
    kly_bin_varu(w, rt->worlds.len);
    kly_vec_foreach(RtWorld *, rw, &rt->worlds) {
        kly_bin_str(w, kly_world_key((*rw)->world));
        write_ivec(w, (*rw)->origin);
        size_t n = 0;
        void *state = (*rw)->physics ? kly_physics_world_save((*rw)->physics, &n) : NULL;
        kly_bin_varu(w, n); /* 0: no physics world */
        kly_bin_bytes(w, state, n);
        kly_free(state);
    }
    write_portals(rt, w);
    kly_stream_hints_write(rt->stream, w);
}

/* The chunk's structure, without touching anything: the reader must not
 * fail after the save commits (physics states are checked here too). */
static bool chunk_validate(void *user, KlyBinReader *r, KlyStrBuf *warnings) {
    KLY_UNUSED(user);
    uint64_t version = kly_bin_read_varu(r);
    if (version < 1 || version > RT_CHUNK_VERSION) {
        kly_sb_appendf(warnings, "runtime chunk version %llu is not supported\n", (unsigned long long)version);
        return false;
    }
    kly_bin_read_u64(r);
    uint64_t nviews = kly_bin_read_varu(r);
    for (uint64_t i = 0; i < nviews && !r->failed; ++i) {
        if (!kly_bin_read_u8(r)) continue;
        kly_bin_read_u64(r);
        kly_bin_read_str(r);
        kly_bin_read_u64(r);
        if (kly_bin_read_u8(r)) {
            kly_bin_read_str(r);
            kly_bin_read_u64(r);
            read_ivec(r);
            kly_bin_read_u8(r);
        }
        if (kly_bin_read_u8(r)) {
            read_pos(r);
            read_pos(r);
        }
        if (version >= 2) kly_bin_read_varu(r);
    }
    uint64_t nworlds = kly_bin_read_varu(r);
    for (uint64_t i = 0; i < nworlds && !r->failed; ++i) {
        kly_bin_read_str(r);
        read_ivec(r);
        if (version < 3) continue;
        uint64_t n = kly_bin_read_varu(r);
        const void *state = n ? kly_bin_read_bytes(r, (size_t)n) : NULL;
        if (n && (!state || !kly_physics_world_save_valid(state, (size_t)n))) {
            kly_sb_appendf(warnings, "runtime chunk: physics state %llu is corrupt\n", (unsigned long long)i);
            return false;
        }
    }
    if (version >= 4) read_portals(NULL, r);
    if (version >= 5 && !kly_stream_hints_read(NULL, r)) {
        kly_sb_appendf(warnings, "runtime chunk: stream hints are corrupt\n");
        return false;
    }
    if (r->failed) {
        kly_sb_appendf(warnings, "runtime chunk is truncated\n");
        return false;
    }
    return true;
}

static bool chunk_read(void *user, KlyBinReader *r, KlyStrBuf *warnings) {
    KlyRuntime *rt = user;
    uint64_t version = kly_bin_read_varu(r);
    if (version < 1 || version > RT_CHUNK_VERSION) {
        kly_sb_appendf(warnings, "runtime chunk version %llu is not supported\n", (unsigned long long)version);
        return false;
    }
    rt->tick = kly_bin_read_u64(r);
    rt->accumulator = 0;
    uint64_t nviews = kly_bin_read_varu(r);
    for (uint32_t i = 0; i < KLY_RUNTIME_MAX_VIEWS; ++i) kly_runtime_view_clear(rt, i);
    for (uint64_t i = 0; i < nviews && !r->failed; ++i) {
        if (!kly_bin_read_u8(r)) continue;
        uint64_t focus = kly_bin_read_u64(r);
        KlyStr cam = kly_bin_read_str(r);
        uint64_t cam_guid = kly_bin_read_u64(r);
        RtView tmp = { 0 };
        RtView *v = i < KLY_RUNTIME_MAX_VIEWS ? &rt->views[i] : &tmp;
        if (focus) kly_runtime_view_follow(rt, (uint32_t)i, focus);
        else if (cam.len) {
            char *name = kly_strndup(cam.ptr, cam.len);
            kly_runtime_view_follow_camera(rt, (uint32_t)i, name);
            kly_free(name);
        }
        v->camera_guid = cam_guid;
        if (kly_bin_read_u8(r)) {
            KlyStr wk = kly_bin_read_str(r);
            char key[KLY_WORLD_KEY_MAX + 1] = { 0 };
            memcpy(key, wk.ptr, KLY_MIN(wk.len, (size_t)KLY_WORLD_KEY_MAX));
            KlyZoneRef a = { kly_project_world(rt->project, key), { 0, 0, 0 }, 0, false };
            a.key = kly_bin_read_u64(r);
            a.anchor = read_ivec(r);
            a.implicit = kly_bin_read_u8(r) != 0;
            if (a.world && v != &tmp) {
                kly_zone_tracker_init(&v->tracker, a.world);
                v->has_tracker = true;
                v->tracker.active = a;
                v->tracker.has_active = true;
                v->active_key = a.key;
                v->anchor = a.anchor;
                v->has_anchor = true;
                v->implicit_dirty = true;
            }
        }
        if (kly_bin_read_u8(r)) {
            v->focus = read_pos(r);
            v->prev_focus = read_pos(r);
            v->has_focus = v != &tmp;
            if (v->has_tracker) { /* the velocity the next tick's prediction starts from */
                KlyWorld *w = v->tracker.world;
                KlyDVec3 d = kly_dv3_sub(kly_world_pos_to_d(w, v->focus), kly_world_pos_to_d(w, v->prev_focus));
                v->velocity = kly_v3((float)(d.x * rt->hz), (float)(d.y * rt->hz), (float)(d.z * rt->hz));
            }
        }
        if (version >= 2) {
            uint32_t body = (uint32_t)kly_bin_read_varu(r);
            if (v != &tmp) kly_runtime_view_set_body(rt, (uint32_t)i, body);
        }
    }
    uint64_t nworlds = kly_bin_read_varu(r);
    for (uint64_t i = 0; i < nworlds && !r->failed; ++i) {
        KlyStr wk = kly_bin_read_str(r);
        KlyIVec3 origin = read_ivec(r);
        uint64_t nstate = version >= 3 ? kly_bin_read_varu(r) : 0;
        const void *state = nstate ? kly_bin_read_bytes(r, (size_t)nstate) : NULL;
        char key[KLY_WORLD_KEY_MAX + 1] = { 0 };
        memcpy(key, wk.ptr, KLY_MIN(wk.len, (size_t)KLY_WORLD_KEY_MAX));
        RtWorld *rw = rt_world(rt, kly_project_world(rt->project, key));
        if (!rw) continue;
        if (state) {
            /* The saved simulation, under the saved origin. */
            rt_physics_rebuild(rt, rw, origin, state, (size_t)nstate);
        } else if (rw->physics) {
            /* Bodies of zones loaded now move with the origin; zones loaded
             * after this get offsets for it directly. */
            if (!kly_iv3_eq(origin, rw->origin))
                kly_physics_rebase(rw->physics, kly_world_rebase_offset(rw->world, rw->origin, origin));
            rw->origin = origin;
            kly_vec_foreach(RtZoneOffset, z, &rw->zones)
                kly_physics_ecs_set_zone_offset(rw->binding, z->zone, kly_world_rebase_offset(rw->world, z->anchor, origin));
        } else {
            rw->origin = origin;
        }
    }
    kly_vec_clear(&rt->load_portal_zones);
    kly_vec_clear(&rt->load_ghosts);
    rt->load_portals = version >= 4;
    if (rt->load_portals) read_portals(rt, r);
    if (version >= 5 && !kly_stream_hints_read(rt->stream, r)) r->failed = true;
    if (r->failed) {
        kly_sb_appendf(warnings, "runtime chunk is truncated\n");
        return false;
    }
    return true;
}

void rt_save_init(KlyRuntime *rt) {
    kly_save_register_chunk(rt->save, &(KlySaveChunkDesc){ .id = RT_CHUNK_RUNTIME, .name = "runtime",
                                                           .write = chunk_write, .read = chunk_read,
                                                           .validate = chunk_validate, .user = rt });
}

static void settle_for_save(KlyRuntime *rt) {
    if (kly_runtime_settled(rt)) return;
    rt_settle_streaming(rt, 0);
    rt_session_mark_settle(rt);
}

void kly_runtime_save_mem(KlyRuntime *rt, KlyBinWriter *out) {
    settle_for_save(rt);
    kly_save_write_mem(rt->save, out);
}

bool kly_runtime_save(KlyRuntime *rt, const char *path) {
    settle_for_save(rt);
    return kly_save_write_file(rt->save, path);
}

static bool after_load(KlyRuntime *rt, bool ok) {
    if (!ok) {
        /* A load rolled back reads its snapshot's physics states again. */
        if (rt->portals) kly_portal_sync(rt->portals);
        rt_physics_after_load(rt);
        return false;
    }
    /* The save only knows zones by key; bring the views' zones back now,
     * like a loading screen, so the next tick starts complete (and the
     * zones resident through portals, from the saved portal input). */
    bool settled = rt_settle_streaming(rt, 2);
    /* Portal records as the last step left them: queries before the next
     * step see the loaded portals (moving ones with their saved frames). */
    if (rt->portals) kly_portal_sync(rt->portals);
    rt_physics_after_load(rt);
    rt_char_after_load(rt);
    rt_sound_after_load(rt);
    return settled;
}

bool kly_runtime_load_mem(KlyRuntime *rt, const void *data, size_t size, KlySaveReport *report) {
    rt->loading = true;
    bool ok = after_load(rt, kly_save_read_mem(rt->save, data, size, report));
    rt->loading = false;
    rt_slots_note_load(rt, ok, report ? report->error : NULL); /* the next tick's scripts see it */
    return ok;
}

bool kly_runtime_load(KlyRuntime *rt, const char *path, KlySaveReport *report) {
    rt->loading = true;
    bool ok = after_load(rt, kly_save_read_file(rt->save, path, report));
    rt->loading = false;
    rt_slots_note_load(rt, ok, report ? report->error : NULL); /* the next tick's scripts see it */
    return ok;
}
