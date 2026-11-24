/* World shifts: the request -> pending -> blending -> done state machine,
 * destination readiness through stream hints, and the move itself (through
 * the portal module's relocation, which handles bodies and attachments). */
#include "kly/shift.h"

#include "kly/log.h"
#include "kly/mem.h"

#include <math.h>
#include <stdio.h>

typedef struct ShiftRec {
    KlyShift id;
    KlyEntity entity;
    KlyShiftDesc desc;
    KlyShiftState state;
    KlyWorld *from;
    KlyZoneKey dest_zone;             /* hinted destination zone (0 = implicit / none) */
    KlyStreamHint hint;
    double start_s;                   /* blend start (simulation time) */
    float duration_s;
    float last_u;                     /* for cue crossing */
    uint32_t next_cue;
    KlyShiftFx fx;
} ShiftRec;

typedef struct FxEntry {
    KlyAssetRef ref;
    KlyShiftFx fx;
} FxEntry;

struct KlyShiftSystem {
    KlyShiftSystemDesc desc;
    KlyProject *project;
    KlyEcs *ecs;
    KlyVec(ShiftRec) shifts;          /* in request order */
    KlyVec(FxEntry) effects;
    KlyVec(KlyShiftEvent) events;
    KlyShift next_id;
};

/* Main thread only, like every shift call. */
static KlyShiftSystem *g_current;

void kly_shift_set_current(KlyShiftSystem *sys) { g_current = sys; }
KlyShiftSystem *kly_shift_current(void) { return g_current; }

KlyShiftSystem *kly_shift_system_create(const KlyShiftSystemDesc *desc) {
    if (!desc || !desc->portals) {
        kly_log_error("shift: the shift system needs a portal system");
        return NULL;
    }
    KlyShiftSystem *sys = KLY_NEW(KlyShiftSystem);
    sys->desc = *desc;
    sys->project = kly_portal_system_project(desc->portals);
    sys->ecs = kly_project_ecs(sys->project);
    sys->next_id = 1;
    return sys;
}

static void release_hint(KlyShiftSystem *sys, ShiftRec *r) {
    if (r->hint && sys->desc.streamer) kly_stream_hint_release(sys->desc.streamer, r->hint);
    r->hint = 0;
}

void kly_shift_system_destroy(KlyShiftSystem *sys) {
    if (!sys) return;
    kly_vec_foreach(ShiftRec, r, &sys->shifts) release_hint(sys, r);
    kly_vec_free(&sys->shifts);
    kly_vec_free(&sys->effects);
    kly_vec_free(&sys->events);
    if (g_current == sys) g_current = NULL;
    kly_free(sys);
}

void kly_shift_register_effect(KlyShiftSystem *sys, KlyAssetRef ref, const KlyShiftFx *fx) {
    kly_vec_foreach(FxEntry, e, &sys->effects) if (e->ref == ref) {
        e->fx = *fx;
        return;
    }
    FxEntry *e = kly_vec_push_zero(&sys->effects);
    e->ref = ref;
    e->fx = *fx;
}

static void resolve_effect(KlyShiftSystem *sys, KlyAssetRef ref, KlyShiftFx *out) {
    if (ref) {
        kly_vec_foreach(FxEntry, e, &sys->effects) if (e->ref == ref) {
            *out = e->fx;
            return;
        }
        if (sys->desc.load_effect && sys->desc.load_effect(sys->desc.user, ref, out)) {
            kly_shift_register_effect(sys, ref, out);
            return;
        }
        kly_log_warn("shift: effect %016llx not found; using crossfade", (unsigned long long)ref);
    }
    kly_shift_fx_builtin(KLY_FX_CROSSFADE, out);
}

static ShiftRec *find(const KlyShiftSystem *sys, KlyShift s) {
    kly_vec_foreach(ShiftRec, r, &sys->shifts) if (r->id == s) return r;
    return NULL;
}

/* Where the entity would land now: destination zone and its local position,
 * in double. The cell lookup normalizes, but the position itself is never
 * round-tripped through float: same-position shifts add the exact integer
 * offset between the two zone anchors to the local position. */
static bool destination(KlyShiftSystem *sys, const ShiftRec *r, KlyWorld *from, KlyZoneRef fz, KlyVec3 local,
                        KlyZoneRef *dz, KlyDVec3 *dlocal) {
    KlyWorld *to = r->desc.to_world;
    if (r->desc.position.explicit_target) {
        KlyGlobalPos t = r->desc.position.target;
        *dz = kly_world_zone_ref_at_cell(to, kly_world_pos_normalize(to, t).cell);
        *dlocal = kly_dv3_add(kly_world_rebase_offset(to, t.cell, dz->anchor), kly_v3_to_dv3(t.local));
    } else {
        /* Same cell size, same origin: the global position carries over. */
        *dz = kly_world_zone_ref_at_cell(to, kly_world_zone_to_global(from, fz.anchor, local).cell);
        *dlocal = kly_dv3_add(kly_world_rebase_offset(from, fz.anchor, dz->anchor), kly_v3_to_dv3(local));
    }
    (void)sys;
    return true;
}

static void hint_destination(KlyShiftSystem *sys, ShiftRec *r, KlyZoneRef dz) {
    KlyZoneKey key = dz.implicit ? 0 : dz.key;
    if (r->hint && key == r->dest_zone) return;
    release_hint(sys, r);
    r->dest_zone = key;
    /* Empty cells have nothing to load. */
    if (key && sys->desc.streamer)
        r->hint = kly_stream_hint_zone_key(sys->desc.streamer, key, (KlyHintDesc){ .tier = KLY_TIER_FULL, .priority = KLY_HINT_HIGH });
}

KlyShift kly_shift_begin(KlyShiftSystem *sys, KlyEntity e, const KlyShiftDesc *desc) {
    KlyWorld *from;
    KlyZoneRef fz;
    const KlyTransform *t = kly_get(sys->ecs, e, KlyTransform);
    if (!desc || !desc->to_world || !t || !kly_portal_entity_zone(sys->desc.portals, e, &from, &fz)) {
        kly_log_warn("shift: entity %llu needs a transform, (InZone, z) and a destination world", (unsigned long long)e);
        return 0;
    }
    kly_vec_foreach(ShiftRec, r, &sys->shifts) if (r->entity == e) {
        kly_log_warn("shift: entity %llu is already shifting", (unsigned long long)e);
        return 0;
    }
    if (!desc->position.explicit_target && !kly_iv3_eq(kly_world_cell_size(from), kly_world_cell_size(desc->to_world))) {
        kly_log_warn("shift: %s -> %s keeps the position only between worlds with the same cell size; give a target",
                     kly_world_key(from), kly_world_key(desc->to_world));
        return 0;
    }
    ShiftRec r = { .id = sys->next_id++, .entity = e, .desc = *desc, .state = KLY_SHIFT_PENDING, .from = from };
    resolve_effect(sys, desc->effect, &r.fx);
    r.duration_s = desc->duration_s > 0 ? desc->duration_s : r.fx.duration_s;
    KlyZoneRef dz;
    KlyDVec3 dl;
    destination(sys, &r, from, fz, t->pos, &dz, &dl);
    hint_destination(sys, &r, dz);
    kly_vec_push(&sys->shifts, r);
    return r.id;
}

KlyShiftState kly_shift_state(const KlyShiftSystem *sys, KlyShift s) {
    if (!sys || !s || s >= sys->next_id) return KLY_SHIFT_INVALID;
    const ShiftRec *r = find(sys, s);
    return r ? r->state : KLY_SHIFT_DONE;
}

static bool dest_ready(const KlyShiftSystem *sys, const ShiftRec *r) {
    if (r->desc.on_ready == KLY_SHIFT_FORCE || !sys->desc.streamer || !r->dest_zone) return true;
    return r->hint && kly_stream_hint_ready(sys->desc.streamer, r->hint);
}

bool kly_shift_ready(const KlyShiftSystem *sys, KlyShift s) {
    const ShiftRec *r = find(sys, s);
    if (!r) return kly_shift_state(sys, s) == KLY_SHIFT_DONE;
    return r->state != KLY_SHIFT_PENDING || dest_ready(sys, r);
}

static void remove_at(KlyShiftSystem *sys, uint32_t i) {
    release_hint(sys, &sys->shifts.data[i]);
    kly_vec_remove_at(&sys->shifts, i);
}

bool kly_shift_cancel(KlyShiftSystem *sys, KlyShift s) {
    for (uint32_t i = 0; i < sys->shifts.len; ++i) {
        if (sys->shifts.data[i].id != s) continue;
        if (sys->shifts.data[i].state != KLY_SHIFT_PENDING) return false;
        remove_at(sys, i);
        return true;
    }
    return false;
}

KlyShift kly_world_shift(KlyEntity e, KlyShiftDesc desc) {
    if (!g_current) {
        kly_log_error("shift: no current shift system (kly_shift_set_current)");
        return 0;
    }
    return kly_shift_begin(g_current, e, &desc);
}

KlyShiftState kly_world_shift_state(KlyShift s) { return kly_shift_state(g_current, s); }

/* ---- update ------------------------------------------------------------------------- */

static void event(KlyShiftSystem *sys, KlyShiftEventType type, const ShiftRec *r, const char *cue) {
    KlyShiftEvent *ev = kly_vec_push_zero(&sys->events);
    ev->type = type;
    ev->shift = r->id;
    ev->entity = r->entity;
    if (cue) snprintf(ev->cue, sizeof ev->cue, "%s", cue);
}

/* Moves the entity (and, with carry, its attachments) to the destination.
 * False when the entity is gone or lost its zone. */
static bool start(KlyShiftSystem *sys, ShiftRec *r) {
    KlyWorld *from;
    KlyZoneRef fz;
    const KlyTransform *t = kly_get(sys->ecs, r->entity, KlyTransform);
    if (!kly_entity_alive(sys->ecs, r->entity) || !t || !kly_portal_entity_zone(sys->desc.portals, r->entity, &from, &fz))
        return false;
    KlyZoneRef dz;
    KlyDVec3 dl;
    destination(sys, r, from, fz, t->pos, &dz, &dl);
    r->from = from;
    /* The offset is exact for same-position shifts (whole cells), so the
     * relocation's single float add rounds once, like the double result. */
    KlyVec3 land = kly_dv3_to_v3(dl);
    KlyPortalXf xf = { kly_quat_identity(), kly_dv3_to_v3(kly_dv3_sub(dl, kly_v3_to_dv3(t->pos))) };
    bool carry = (r->desc.flags & KLY_SHIFT_CARRY_ATTACHED) != 0;
    if (!kly_portal_relocate(sys->desc.portals, r->entity, r->desc.to_world, dz, xf, carry)) return false;
    /* An explicit target's offset may itself round: land exactly there. */
    KlyTransform *mt = kly_get_mut(sys->ecs, r->entity, KlyTransform);
    if (mt) mt->pos = land;
    return true;
}

static void fire_cues(KlyShiftSystem *sys, ShiftRec *r, float u) {
    while (r->next_cue < r->fx.cue_count && r->fx.cues[r->next_cue].at <= u) {
        event(sys, KLY_SHIFT_EVENT_CUE, r, r->fx.cues[r->next_cue].name);
        r->next_cue++;
    }
}

void kly_shift_update(KlyShiftSystem *sys, double now) {
    for (uint32_t i = 0; i < sys->shifts.len;) {
        ShiftRec *r = &sys->shifts.data[i];
        if (r->state == KLY_SHIFT_PENDING) {
            /* The entity may have walked into another cell meanwhile. */
            KlyWorld *from;
            KlyZoneRef fz;
            const KlyTransform *t = kly_get(sys->ecs, r->entity, KlyTransform);
            if (!r->desc.position.explicit_target && t && kly_portal_entity_zone(sys->desc.portals, r->entity, &from, &fz)) {
                KlyZoneRef dz;
                KlyDVec3 dl;
                destination(sys, r, from, fz, t->pos, &dz, &dl);
                hint_destination(sys, r, dz);
            }
            if (!dest_ready(sys, r)) {
                i++;
                continue;
            }
            if (!start(sys, r)) {
                kly_log_warn("shift: entity %llu vanished before its shift started", (unsigned long long)r->entity);
                remove_at(sys, i);
                continue;
            }
            r = &sys->shifts.data[i];
            r->state = KLY_SHIFT_BLENDING;
            r->start_s = now;
            event(sys, KLY_SHIFT_EVENT_BLEND_STARTED, r, NULL);
        }
        float u = r->duration_s > 0 ? (float)((now - r->start_s) / (double)r->duration_s) : 1.0f;
        u = KLY_CLAMP(u, 0.0f, 1.0f);
        fire_cues(sys, r, u);
        r->last_u = u;
        if (u >= 1.0f) {
            event(sys, KLY_SHIFT_EVENT_DONE, r, NULL);
            remove_at(sys, i);
            continue;
        }
        i++;
    }
}

/* ---- presentation ---------------------------------------------------------------------- */

static const KlyFxPost *post_for(const KlyShiftFx *fx, const KlyWorld *w) {
    const char *key = w ? kly_world_key(w) : NULL;
    for (uint32_t i = 0; key && i < fx->post_count; ++i)
        if (strcmp(fx->post[i].world, key) == 0) return &fx->post[i];
    return NULL;
}

bool kly_shift_blend(const KlyShiftSystem *sys, KlyShift s, double time_s, KlyShiftBlend *out) {
    const ShiftRec *r = find(sys, s);
    if (!r || r->state != KLY_SHIFT_BLENDING) return false;
    float u = r->duration_s > 0 ? (float)((time_s - r->start_s) / (double)r->duration_s) : 1.0f;
    kly_shift_fx_blend(&r->fx, u, out);
    out->shift = r->id;
    out->from = r->from;
    out->to = r->desc.to_world;
    out->from_post = post_for(&r->fx, r->from);
    out->to_post = post_for(&r->fx, r->desc.to_world);
    return true;
}

KlyShift kly_shift_active(const KlyShiftSystem *sys) {
    KlyShift best = 0;
    double start = -INFINITY;
    kly_vec_foreach(ShiftRec, r, &sys->shifts) {
        if (r->state == KLY_SHIFT_BLENDING && r->start_s >= start) {
            start = r->start_s;
            best = r->id;
        }
    }
    return best;
}

bool kly_shift_render_only(const KlyShiftSystem *sys, const KlyWorld *w) {
    kly_vec_foreach(ShiftRec, r, &sys->shifts) if (r->state == KLY_SHIFT_BLENDING && r->from == w && r->desc.to_world != w) return true;
    return false;
}

uint32_t kly_shift_drain_events(KlyShiftSystem *sys, KlyShiftEvent *out, uint32_t cap) {
    uint32_t n = KLY_MIN(cap, sys->events.len);
    memcpy(out, sys->events.data, sizeof(KlyShiftEvent) * n);
    memmove(sys->events.data, sys->events.data + n, sizeof(KlyShiftEvent) * (sys->events.len - n));
    sys->events.len -= n;
    return n;
}
