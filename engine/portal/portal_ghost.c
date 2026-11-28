/* Ghost bodies: an object partly through a portal (its bounds straddle the
 * plane inside the rectangle, its centre not across yet) gets a kinematic
 * copy of its body on the far side, at the link transform of its pose, so
 * things there collide with the part that pokes through. While straddling,
 * the body and its ghost sit on KLY_LAYER_PORTAL_PASSING, which doesn't
 * collide with KLY_LAYER_PORTAL_FRAME (the portal entities' own bodies, the
 * wall around each portal), so the object can pass the frame's opening.
 *
 * The ghost follows the body (one way: what it touches on the far side
 * doesn't push back). When the centre crosses, the real body moves through
 * (kly_portal_step) and the ghost changes sides; when the object leaves the
 * plane, the ghost goes and the body's layer is restored. Ghosts are
 * updated in entity GUID order, so body ids stay a function of the session.
 *
 * Saves: a ghost body's key is its traveller's body key with the entrance
 * portal's GUID; the records (kly_portal_ghost_records) let a load make the
 * ghosts again with their saved ids before the restores finish. */
#include "portal_internal.h"

#include <stdlib.h>

static uint64_t ghost_guid(const KlyPortalSystem *sys, KlyEntity e) {
    uint64_t g = kly_entity_guid(sys->ecs, e);
    return g ? g : e;
}

/* A ghost's identity across saves: its traveller's body and the portal. */
static uint64_t ghost_key(uint64_t body_key, uint64_t portal) {
    return body_key ? kly_hash_combine(kly_hash_combine(0x67686f7374626f64ull, body_key), portal) : 0; /* "ghostbod" */
}

static KlyId handle_id(const KlyPortalSystem *sys) { return kly_component_lookup(sys->ecs, "KlyPhysicsHandle"); }

static KlyPhysicsWorld *world_physics(KlyPortalSystem *sys, KlyWorld *w) {
    if (!sys->desc.physics || !w) return NULL;
    KlyPhysicsEcs *b = sys->desc.physics(sys->desc.user, w);
    return b ? kly_physics_ecs_world(b) : NULL;
}

/* Passing bodies never collide with portal frames, in every world we use. */
static void ensure_layers(KlyPortalSystem *sys, KlyPhysicsWorld *pw) {
    kly_vec_foreach(KlyPhysicsWorld *, w, &sys->ghost_layered) if (*w == pw) return;
    kly_physics_world_set_layers_collide(pw, KLY_LAYER_PORTAL_PASSING, KLY_LAYER_PORTAL_FRAME, false);
    kly_vec_push(&sys->ghost_layered, pw);
}

/* The entity's body, if it is in a world this system can reach. */
static bool real_body(KlyPortalSystem *sys, KlyEntity e, KlyPhysicsWorld **pw, KlyBodyId *body) {
    KlyId hid = handle_id(sys);
    const KlyPhysicsHandle *h = hid ? kly_get_id(sys->ecs, e, hid) : NULL;
    if (!h || !h->body || !h->world) return false;
    KlyWorld *w;
    KlyZoneRef z;
    if (!kly_portal_entity_zone(sys, e, &w, &z)) return false;
    KlyPhysicsWorld *cur = world_physics(sys, w);
    if (!cur || (uint64_t)(uintptr_t)cur != h->world || !kly_physics_body_valid(cur, h->body)) return false;
    *pw = cur;
    *body = h->body;
    return true;
}

/* Portal entities' bodies are the frames around their openings. */
static void tag_frames(KlyPortalSystem *sys) {
    KlyId hid = handle_id(sys);
    if (!hid) return;
    kly_vec_foreach(PortalRec, r, &sys->recs) {
        const KlyPhysicsHandle *h = kly_get_id(sys->ecs, r->info.entity, hid);
        KlyPhysicsWorld *pw = h ? world_physics(sys, r->info.world) : NULL;
        if (!pw || (uint64_t)(uintptr_t)pw != h->world || !kly_physics_body_valid(pw, h->body)) continue;
        ensure_layers(sys, pw);
        if (kly_physics_body_layer(pw, h->body) != KLY_LAYER_PORTAL_FRAME)
            kly_physics_body_set_layer(pw, h->body, KLY_LAYER_PORTAL_FRAME);
    }
}

/* Radius of a sphere around the body's origin holding its shape. */
static float body_radius(const KlyPhysicsWorld *pw, KlyBodyId body) {
    const KlyShape *s = kly_physics_body_shape(pw, body);
    if (!s) return 0.0f;
    KlyAabb b = kly_physics_shape_bounds(s);
    KlyVec3 m = kly_v3(fmaxf(fabsf(b.min.x), fabsf(b.max.x)), fmaxf(fabsf(b.min.y), fabsf(b.max.y)),
                       fmaxf(fabsf(b.min.z), fabsf(b.max.z)));
    return kly_v3_len(m);
}

/* The first portal (by GUID) the entity's bounds straddle, and the
 * transform from its zone to the exit zone. */
static const PortalRec *straddled(const KlyPortalSystem *sys, KlyWorld *w, KlyZoneRef z, KlyVec3 pos, float r,
                                  KlyPortalXf *xf) {
    kly_vec_foreach(const PortalRec, rec, &sys->recs) {
        if (!rec->info.active || rec->info.world != w || (rec->info.flags & KLY_PORTAL_ONE_WAY)) continue;
        KlyVec3 off = portal_rebase(w, z.anchor, rec->info.zone.anchor);
        KlyVec3 l = kly_portal_xf_point(kly_portal_xf_inverse(rec->info.frame.pose), kly_v3_add(pos, off));
        if (!(fabsf(l.z) < r) || fabsf(l.x) > rec->info.frame.half_extents.x + r ||
            fabsf(l.y) > rec->info.frame.half_extents.y + r)
            continue;
        *xf = kly_portal_xf_mul(rec->info.link, portal_xf_translate(off));
        return rec;
    }
    return NULL;
}

static int straddle_cmp(const void *x, const void *y) {
    const Straddle *a = x, *b = y;
    if (a->guid != b->guid) return a->guid < b->guid ? -1 : 1;
    return a->entity < b->entity ? -1 : (a->entity > b->entity ? 1 : 0);
}

static Ghost *find_ghost(KlyPortalSystem *sys, KlyEntity e) {
    kly_vec_foreach(Ghost, g, &sys->ghosts) if (g->entity == e) return g;
    return NULL;
}

static bool ghost_world_alive(KlyPortalSystem *sys, const Ghost *g) {
    return world_physics(sys, g->world) == g->pw && kly_physics_body_valid(g->pw, g->body);
}

/* Drops a ghost; with restore, puts the real body back on its own layer. */
static void ghost_drop(KlyPortalSystem *sys, Ghost *g, bool restore) {
    if (ghost_world_alive(sys, g)) kly_physics_body_destroy(g->pw, g->body);
    KlyPhysicsWorld *pw;
    KlyBodyId body;
    if (restore && kly_entity_alive(sys->ecs, g->entity) && real_body(sys, g->entity, &pw, &body) &&
        kly_physics_body_layer(pw, body) == KLY_LAYER_PORTAL_PASSING)
        kly_physics_body_set_layer(pw, body, g->saved_layer);
}

void portal_ghosts_update(KlyPortalSystem *sys) {
    if (!sys->desc.physics) return;
    tag_frames(sys);
    kly_vec_clear(&sys->straddles);
    KlyId hid = handle_id(sys);
    if (hid) {
        KlyIter it = kly_query_iter(sys->ecs, sys->travellers);
        while (kly_query_next(&it)) {
            const KlyTransform *tr = kly_field(&it, KlyTransform, 1);
            for (uint32_t i = 0; i < it.count; ++i) {
                KlyEntity e = it.entities[i];
                KlyPhysicsWorld *pw;
                KlyBodyId body;
                if (!real_body(sys, e, &pw, &body)) continue;
                KlyWorld *w;
                KlyZoneRef z;
                kly_portal_entity_zone(sys, e, &w, &z);
                Straddle s = { e, ghost_guid(sys, e), 0, { { 0, 0, 0, 1 }, { 0, 0, 0 } }, tr[i].pos, tr[i].rot };
                const PortalRec *rec = straddled(sys, w, z, tr[i].pos, body_radius(pw, body), &s.xf);
                if (!rec) continue;
                s.rec = (uint32_t)(rec - sys->recs.data);
                kly_vec_push(&sys->straddles, s);
            }
        }
    }
    if (sys->straddles.len > 1) qsort(sys->straddles.data, sys->straddles.len, sizeof(Straddle), straddle_cmp);
    /* Ghosts of objects no longer straddling go first (in GUID order). */
    for (uint32_t i = 0; i < sys->ghosts.len;) {
        Ghost *g = &sys->ghosts.data[i];
        bool still = false;
        kly_vec_foreach(Straddle, s, &sys->straddles) if (s->entity == g->entity) still = true;
        if (still) {
            i++;
            continue;
        }
        ghost_drop(sys, g, true);
        kly_vec_remove_at(&sys->ghosts, i);
    }
    kly_vec_foreach(Straddle, s, &sys->straddles) {
        const PortalRec *rec = &sys->recs.data[s->rec];
        const KlyPortalInfo *exit = kly_portal_find(sys, rec->info.partner);
        KlyPhysicsWorld *src, *dst = exit ? world_physics(sys, exit->world) : NULL;
        KlyBodyId body;
        if (!dst || !real_body(sys, s->entity, &src, &body)) continue;
        KlyEntity exit_zone = kly_world_zone_entity(exit->world, exit->zone.key);
        KlyDVec3 off = kly_physics_ecs_zone_offset(sys->desc.physics(sys->desc.user, exit->world), exit_zone);
        KlyVec3 local = kly_portal_xf_point(s->xf, s->pos);
        KlyVec3 pos = kly_dv3_to_v3(kly_dv3_add(kly_v3_to_dv3(local), off));
        KlyQuat rot = kly_quat_norm(kly_quat_mul(s->xf.rot, s->rot));
        Ghost *g = find_ghost(sys, s->entity);
        if (g && (g->portal != rec->info.guid || !ghost_world_alive(sys, g) || g->pw != dst)) {
            /* Crossed (or the portal changed): the ghost changes sides. */
            if (ghost_world_alive(sys, g)) kly_physics_body_destroy(g->pw, g->body);
            g->body = KLY_BODY_NONE;
        }
        if (!g) {
            g = kly_vec_push_zero(&sys->ghosts);
            g->entity = s->entity;
            g->saved_layer = kly_physics_body_layer(src, body);
        }
        ensure_layers(sys, src);
        ensure_layers(sys, dst);
        if (kly_physics_body_layer(src, body) != KLY_LAYER_PORTAL_PASSING)
            kly_physics_body_set_layer(src, body, KLY_LAYER_PORTAL_PASSING);
        if (!g->body) {
            KlyBodyDesc d = kly_physics_body_desc(kly_physics_body_shape(src, body), KLY_MOTION_KINEMATIC);
            d.position = pos;
            d.rotation = rot;
            d.layer = KLY_LAYER_PORTAL_PASSING;
            d.allow_sleeping = false;
            d.user_data = s->entity;
            d.sort_key = s->guid;
            d.key = ghost_key(kly_physics_body_key(src, body), rec->info.guid);
            g->body = kly_physics_body_create(dst, &d);
            g->pw = dst;
            g->world = exit->world;
            g->portal = rec->info.guid;
        } else {
            kly_physics_body_move_kinematic(dst, g->body, pos, rot);
        }
        /* what drawing needs: the link and the entrance plane in the
         * entity's zone */
        KlyWorld *ew;
        KlyZoneRef ez;
        kly_portal_entity_zone(sys, s->entity, &ew, &ez);
        KlyVec3 roff = portal_rebase(rec->info.world, ez.anchor, rec->info.zone.anchor);
        KlyVec3 n = kly_quat_rotate(rec->info.frame.pose.rot, kly_v3(0, 0, 1));
        g->plane = kly_v4(n.x, n.y, n.z, kly_v3_dot(n, kly_v3_sub(roff, rec->info.frame.pose.pos)));
        /* the near part is the side its centre is on (the ghost changes
         * sides when the centre crosses) */
        if (kly_v3_dot(n, s->pos) + g->plane.w < 0) g->plane = kly_v4(-n.x, -n.y, -n.z, -g->plane.w);
        g->xf = s->xf;
        g->exit_zone = exit->zone;
    }
}

void kly_portal_ghosts_clear(KlyPortalSystem *sys) {
    kly_vec_foreach(Ghost, g, &sys->ghosts) ghost_drop(sys, g, true);
    kly_vec_clear(&sys->ghosts);
    kly_vec_clear(&sys->ghost_layered);
}

uint32_t kly_portal_ghost_count(const KlyPortalSystem *sys) { return sys->ghosts.len; }

bool kly_portal_ghost_view(const KlyPortalSystem *sys, KlyEntity e, KlyPortalGhostView *out) {
    kly_vec_foreach(const Ghost, g, &sys->ghosts) if (g->entity == e && g->body) {
        out->portal = g->portal;
        out->world = g->world;
        out->zone = g->exit_zone;
        out->xf = g->xf;
        out->near_plane = g->plane;
        /* the far part (dot < 0 before the link) carried through it */
        KlyVec3 n = kly_v3(g->plane.x, g->plane.y, g->plane.z), rn = kly_quat_rotate(g->xf.rot, n);
        out->far_plane = kly_v4(-rn.x, -rn.y, -rn.z, kly_v3_dot(rn, g->xf.pos) - g->plane.w);
        return true;
    }
    return false;
}

bool kly_portal_ghost(const KlyPortalSystem *sys, KlyEntity e, KlyWorld **world, KlyBodyId *body) {
    kly_vec_foreach(const Ghost, g, &sys->ghosts) if (g->entity == e && g->body) {
        if (world) *world = g->world;
        if (body) *body = g->body;
        return true;
    }
    return false;
}

/* ---- saves ---- */

uint32_t kly_portal_ghost_records(const KlyPortalSystem *csys, KlyPortalGhostRecord *out, uint32_t cap) {
    KlyPortalSystem *sys = (KlyPortalSystem *)csys;
    uint32_t n = 0;
    kly_vec_foreach(const Ghost, g, &sys->ghosts) {
        uint64_t guid = kly_entity_alive(sys->ecs, g->entity) ? kly_entity_guid(sys->ecs, g->entity) : 0;
        if (!guid || !g->body || !ghost_world_alive(sys, g) || !kly_physics_body_key(g->pw, g->body)) continue;
        if (out && n < cap)
            out[n] = (KlyPortalGhostRecord){ guid, g->portal, g->world, g->saved_layer, g->exit_zone, g->xf, g->plane };
        n++;
    }
    return n;
}

uint32_t kly_portal_ghosts_restore(KlyPortalSystem *sys, const KlyPortalGhostRecord *records, uint32_t count) {
    portal_zone_cache_reset(sys); /* a load makes zone entities again */
    kly_portal_ghosts_clear(sys);
    if (!sys->desc.physics) return 0;
    uint32_t made = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const KlyPortalGhostRecord *r = &records[i];
        KlyEntity e = kly_entity_by_guid(sys->ecs, r->entity_guid);
        KlyPhysicsWorld *src, *dst = world_physics(sys, r->world);
        KlyBodyId body;
        if (!e || !dst || find_ghost(sys, e) || !real_body(sys, e, &src, &body)) continue;
        uint64_t key = ghost_key(kly_physics_body_key(src, body), r->portal);
        if (!kly_physics_world_restore_expects(dst, key)) continue;
        /* Where the last update put it (the restore gives it its state). */
        const KlyTransform *t = kly_get(sys->ecs, e, KlyTransform);
        KlyEntity exit_zone = kly_world_zone_entity(r->world, r->exit_zone.key);
        KlyDVec3 off = kly_physics_ecs_zone_offset(sys->desc.physics(sys->desc.user, r->world), exit_zone);
        KlyBodyDesc d = kly_physics_body_desc(kly_physics_body_shape(src, body), KLY_MOTION_KINEMATIC);
        if (t) {
            d.position = kly_dv3_to_v3(kly_dv3_add(kly_v3_to_dv3(kly_portal_xf_point(r->xf, t->pos)), off));
            d.rotation = kly_quat_norm(kly_quat_mul(r->xf.rot, t->rot));
        }
        d.layer = KLY_LAYER_PORTAL_PASSING;
        d.allow_sleeping = false;
        d.user_data = e;
        d.sort_key = r->entity_guid;
        d.key = key;
        Ghost *g = kly_vec_push_zero(&sys->ghosts);
        g->entity = e;
        g->portal = r->portal;
        g->world = r->world;
        g->pw = dst;
        g->body = kly_physics_body_create(dst, &d);
        g->saved_layer = r->saved_layer;
        g->exit_zone = r->exit_zone;
        g->xf = r->xf;
        g->plane = r->plane;
        ensure_layers(sys, src);
        ensure_layers(sys, dst);
        made += g->body != KLY_BODY_NONE;
    }
    return made;
}
