/* Portal traversal: the per-step swept centre test and moving entities (with
 * whatever is attached to them) between zones and worlds. */
#include "portal_internal.h"

#include <stdlib.h>

static KlyDVec3 dquat_rotate(KlyQuat q, KlyDVec3 v) {
    double x = q.x, y = q.y, z = q.z, w = q.w;
    double tx = 2.0 * (y * v.z - z * v.y), ty = 2.0 * (z * v.x - x * v.z), tz = 2.0 * (x * v.y - y * v.x);
    return kly_dv3(v.x + w * tx + (y * tz - z * ty), v.y + w * ty + (z * tx - x * tz), v.z + w * tz + (x * ty - y * tx));
}

static uint64_t world_guid(KlyWorld *w) { return kly_world_guid(kly_world_key(w)); }

static bool carried_has(const KlyPortalSystem *sys, KlyEntity e) {
    kly_vec_foreach(Carried, c, &sys->carried) if (c->entity == e) return true;
    return false;
}

/* Root plus its attachment tree (breadth first, entity order per level),
 * each with the transform from its own zone. Attachments in other worlds
 * are left alone. */
static void gather_carried(KlyPortalSystem *sys, KlyEntity root, KlyWorld *from_world, KlyZoneRef from_zone,
                           KlyPortalXf xf, bool carry) {
    kly_vec_clear(&sys->carried);
    kly_vec_push(&sys->carried, (Carried){ root, xf, kly_target(sys->ecs, root, KLY_ID(InZone), 0) });
    if (!carry) return;
    uint32_t begin = 0;
    for (uint32_t depth = 0; depth < KLY_PORTAL_MAX_ATTACH_DEPTH && begin < sys->carried.len; ++depth) {
        uint32_t end = sys->carried.len;
        for (uint32_t i = begin; i < end; ++i) {
            uint32_t parent = kly_entity_index(sys->carried.data[i].entity);
            KlyIter it = kly_query_iter(sys->ecs, sys->attached);
            while (kly_query_next(&it)) {
                if (kly_pair_target_index(it.ids[0]) != parent) continue;
                for (uint32_t r = 0; r < it.count; ++r) {
                    KlyEntity c = it.entities[r];
                    if (carried_has(sys, c)) continue;
                    KlyWorld *cw = from_world;
                    KlyZoneRef cz = from_zone;
                    KlyEntity ze = kly_target(sys->ecs, c, KLY_ID(InZone), 0);
                    if (ze && !portal_zone_of(sys, ze, &cw, &cz)) continue;
                    if (cw != from_world) continue;
                    KlyPortalXf cx = kly_portal_xf_mul(xf, portal_xf_translate(portal_rebase(cw, cz.anchor, from_zone.anchor)));
                    kly_vec_push(&sys->carried, (Carried){ c, cx, ze ? ze : sys->carried.data[0].from_zone });
                }
            }
        }
        begin = end;
    }
}

static void move_body(KlyPortalSystem *sys, KlyEntity e, KlyWorld *from_world, KlyEntity from_e, KlyWorld *to_world,
                      KlyEntity to_zone_entity, KlyPortalXf xf) {
    if (!sys->desc.physics) return;
    /* Looked up per ECS: component ids are per registry. */
    KlyId hid = kly_component_lookup(sys->ecs, "KlyPhysicsHandle");
    const KlyPhysicsHandle *h = hid ? kly_get_id(sys->ecs, e, hid) : NULL;
    if (!h || !h->body || !h->world) return;
    KlyPhysicsEcs *src = sys->desc.physics(sys->desc.user, from_world);
    KlyPhysicsEcs *dst = sys->desc.physics(sys->desc.user, to_world);
    if (!src || !dst) {
        kly_log_warn("portal: no physics binding for %s; body of %llu left behind",
                     kly_world_key(src ? to_world : from_world), (unsigned long long)e);
        return;
    }
    /* Physics space = zone-local + zone offset, so
     * phys' = R (phys - off_src) + t + off_dst, folded in double. */
    KlyDVec3 off_s = kly_physics_ecs_zone_offset(src, from_e);
    KlyDVec3 off_d = kly_physics_ecs_zone_offset(dst, to_zone_entity);
    KlyDVec3 t = kly_dv3_sub(kly_dv3_add(kly_v3_to_dv3(xf.pos), off_d), dquat_rotate(xf.rot, off_s));
    if (!kly_physics_ecs_transfer(sys->ecs, e, kly_physics_ecs_world(dst), (KlyRigidTransform){ xf.rot, t }))
        kly_log_warn("portal: physics transfer of %llu failed", (unsigned long long)e);
}

bool portal_move(KlyPortalSystem *sys, KlyEntity e, KlyWorld *from_world, KlyZoneRef from_zone, KlyWorld *to_world,
                 KlyZoneRef to_zone, KlyPortalXf xf, bool carry, KlyPortalCrossing *report) {
    KlyEntity to_e = kly_world_zone_ensure_entity(to_world, to_zone);
    if (!to_e) return false;
    gather_carried(sys, e, from_world, from_zone, xf, carry);
    KlyId in_zone = kly_pair(KLY_ID(InZone), to_e);
    KlyId in_world = kly_pair(KLY_ID(InWorld), kly_world_entity(to_world));
    uint64_t to_world_guid = world_guid(to_world);
    for (uint32_t i = 0; i < sys->carried.len; ++i) {
        Carried c = sys->carried.data[i];
        KlyTransform *t = kly_get_mut(sys->ecs, c.entity, KlyTransform);
        KlyVec3 pos = kly_v3(0, 0, 0);
        if (t) {
            t->pos = kly_portal_xf_point(c.xf, t->pos);
            t->rot = kly_quat_norm(kly_quat_mul(c.xf.rot, t->rot));
            pos = t->pos;
        }
        KlyPortalTraveller *tv = kly_get_mut(sys->ecs, c.entity, KlyPortalTraveller);
        if (tv) {
            tv->linear_velocity = kly_portal_xf_dir(c.xf, tv->linear_velocity);
            tv->angular_velocity = kly_portal_xf_dir(c.xf, tv->angular_velocity);
            tv->prev_pos = pos;
            tv->prev_anchor = to_zone.anchor;
            tv->prev_world = to_world_guid;
            if (i == 0 && report && report->portal) {
                tv->last_portal = report->portal;
                tv->crossings++;
            }
        }
        move_body(sys, c.entity, from_world, c.from_zone, to_world, to_e, c.xf);
        /* Structural changes last: they move the entity between archetypes. */
        kly_add_id(sys->ecs, c.entity, in_zone);
        if (from_world != to_world || kly_target(sys->ecs, c.entity, KLY_ID(InWorld), 0))
            kly_add_id(sys->ecs, c.entity, in_world);
    }
    portal_zone_cache_reset(sys); /* zone entities may have been created */
    if (report) {
        kly_vec_push(&sys->crossings, *report);
        if (sys->desc.on_cross) sys->desc.on_cross(sys->desc.user, report);
    }
    return true;
}

bool kly_portal_relocate(KlyPortalSystem *sys, KlyEntity e, KlyWorld *to_world, KlyZoneRef to_zone, KlyPortalXf xf,
                         bool carry) {
    KlyWorld *fw;
    KlyZoneRef fz;
    portal_zone_cache_reset(sys);
    if (!to_world || !kly_portal_entity_zone(sys, e, &fw, &fz)) return false;
    if (!to_zone.world) to_zone.world = to_world;
    KlyPortalCrossing rep = { e, 0, 0, fw, to_world, fz.key, to_zone.key, xf, 0.0f };
    return portal_move(sys, e, fw, fz, to_world, to_zone, xf, carry, &rep);
}

/* ---- the step ------------------------------------------------------------------------ */

static int candidate_cmp(const void *x, const void *y) {
    const Candidate *a = x, *b = y;
    if (a->sort_guid != b->sort_guid) return a->sort_guid < b->sort_guid ? -1 : 1;
    return a->entity < b->entity ? -1 : (a->entity > b->entity ? 1 : 0);
}

/* Finds the earliest crossing of one traveller (recs are sorted by GUID, so
 * a strict comparison keeps the lowest GUID on ties). */
static bool find_crossing(const KlyPortalSystem *sys, KlyWorld *w, KlyIVec3 anchor, KlyVec3 p0, KlyVec3 p1,
                          Candidate *out) {
    bool found = false;
    for (uint32_t ri = 0; ri < sys->recs.len; ++ri) {
        const PortalRec *r = &sys->recs.data[ri];
        if (!r->info.active || r->info.world != w || (r->info.flags & KLY_PORTAL_ONE_WAY)) continue;
        KlyVec3 off = portal_rebase(w, anchor, r->info.zone.anchor);
        KlyVec3 q0 = kly_v3_add(p0, off), q1 = kly_v3_add(p1, off);
        /* Cheap reject: the segment's bounding sphere misses the rectangle's. */
        KlyVec3 c = r->info.frame.pose.pos;
        float reach = kly_v3_len(kly_v3_sub(q1, q0)) + r->info.frame.half_extents.x + r->info.frame.half_extents.y;
        if (r->has_prev) reach += kly_v3_len(kly_v3_sub(r->prev.pose.pos, c)) + r->prev.half_extents.x + r->prev.half_extents.y;
        if (kly_v3_len2(kly_v3_sub(q1, c)) > reach * reach) continue;
        float t;
        if (!kly_portal_sweep(r->has_prev ? &r->prev : &r->info.frame, &r->info.frame, q0, q1, &t)) continue;
        if (found && !(t < out->t)) continue;
        found = true;
        out->rec = ri;
        out->t = t;
        out->xf = kly_portal_xf_mul(r->info.link, portal_xf_translate(off));
    }
    return found;
}

uint32_t kly_portal_step(KlyPortalSystem *sys) {
    kly_portal_sync(sys);
    kly_vec_clear(&sys->crossings);
    kly_vec_clear(&sys->candidates);
    KlyIter it = kly_query_iter(sys->ecs, sys->travellers);
    while (kly_query_next(&it)) {
        KlyPortalTraveller *tv = kly_field(&it, KlyPortalTraveller, 0);
        const KlyTransform *tr = kly_field(&it, KlyTransform, 1);
        KlyEntity ze = kly_entity_from_index(sys->ecs, kly_pair_target_index(it.ids[2]));
        KlyWorld *w;
        KlyZoneRef z;
        bool located = portal_zone_of(sys, ze, &w, &z);
        uint64_t wg = located ? world_guid(w) : 0;
        for (uint32_t i = 0; i < it.count; ++i) {
            KlyPortalTraveller *t = &tv[i];
            KlyVec3 p1 = tr[i].pos;
            bool have_prev = located && t->prev_world == wg && wg != 0;
            if (have_prev) {
                KlyVec3 p0 = kly_v3_add(t->prev_pos, portal_rebase(w, t->prev_anchor, z.anchor));
                Candidate c = { 0 };
                if (find_crossing(sys, w, z.anchor, p0, p1, &c)) {
                    c.entity = it.entities[i];
                    c.sort_guid = kly_entity_guid(sys->ecs, c.entity);
                    kly_vec_push(&sys->candidates, c);
                    continue;
                }
            }
            t->prev_pos = p1;
            t->prev_anchor = located ? z.anchor : kly_iv3(0, 0, 0);
            t->prev_world = wg;
        }
    }
    if (sys->candidates.len > 1) qsort(sys->candidates.data, sys->candidates.len, sizeof(Candidate), candidate_cmp);
    for (uint32_t i = 0; i < sys->candidates.len; ++i) {
        const Candidate *c = &sys->candidates.data[i];
        const PortalRec *r = &sys->recs.data[c->rec];
        const KlyPortalInfo *exit = kly_portal_find(sys, r->info.partner);
        KlyWorld *fw;
        KlyZoneRef fz;
        if (!exit || !kly_portal_entity_zone(sys, c->entity, &fw, &fz)) continue;
        KlyPortalCrossing rep = { c->entity, r->info.guid, exit->guid, fw, exit->world, fz.key, exit->zone.key, c->xf, c->t };
        portal_move(sys, c->entity, fw, fz, exit->world, exit->zone, c->xf, true, &rep);
    }
    portal_ghosts_update(sys);
    kly_vec_foreach(PortalRec, r, &sys->recs) {
        r->prev = r->info.frame;
        r->has_prev = r->has_face;
    }
    return sys->crossings.len;
}

const KlyPortalCrossing *kly_portal_crossings(const KlyPortalSystem *sys, uint32_t *count) {
    *count = sys->crossings.len;
    return sys->crossings.data;
}
