/* Moving static meshes: entities with KlyStaticMesh that move (KlyDynamic,
 * or a rigid body that isn't static: a crate to push, a spawned prop) are
 * not cooked into their zone's batch (runtime_loader.c skips them, with
 * the same rule). Movers of one mesh and material in one zone are drawn
 * as one instanced zone (a group): cooked once from their mesh with an
 * instance of its own per entity (KlySceneInstance.own_instance, at the
 * identity), recooked only when the group's members change, and each
 * frame every instance gets its entity's transform
 * (kly_renderer_zone_set_transforms, so they get motion vectors) and
 * visibility. One partly through a portal is drawn cut at the plane and
 * again on the far side (its ghost, kly_portal_ghost_view): from a zone of
 * its own, hidden in its group meanwhile. Presentation only: nothing here
 * feeds back into the simulation. */
#include "kly/anim.h"
#include "kly/portal.h"
#include "kly/render.h"

#include "runtime_internal.h"

#include <stdlib.h>

/* A mover this frame. */
typedef struct MoverNow {
    KlyEntity e;
    uint64_t guid;
    RtWorld *rw;
    KlyZoneRef ref;
    uint64_t model, material;
    uint32_t mesh;
    KlyMat4 xf;
    bool visible;
} MoverNow;

/* Movers sharing a mesh, material and zone: one instanced zone. */
typedef struct MoverGroup {
    KlyWorld *world;
    KlyIVec3 anchor;
    uint64_t model, material;
    uint32_t mesh;
    KlyVec(uint64_t) guids; /* members as cooked (instance order is the zone's) */
    KlyVec(uint32_t) inst;  /* the zone's instance of each member */
    RtGpuZone *zone;
    bool seen;
} MoverGroup;

/* A mover through a portal: drawn from a zone of its own. */
typedef struct RtMover {
    KlyEntity e;
    uint64_t model, material;
    uint32_t mesh;
    RtGpuZone *zone;
    bool seen;
} RtMover;

struct RtMovers {
    KlyVec(MoverGroup) groups;
    KlyVec(RtMover) list; /* ghosting movers' own zones */
    KlyVec(MoverNow) now;
    KlyQuery *q;
    uint32_t ghosts;  /* placed copies drawn last frame */
    uint32_t drawn;   /* movers drawn last frame */
    uint32_t cooks;   /* group zones cooked so far */
};

static void mover_release(KlyRuntime *rt, RtMover *m) {
    if (m->zone && rt->render) rt_render_gpu_free(rt->render, m->zone);
    m->zone = NULL;
}

static void group_release(KlyRuntime *rt, MoverGroup *g) {
    if (g->zone && rt->render) rt_render_gpu_free(rt->render, g->zone);
    g->zone = NULL;
    kly_vec_free(&g->guids);
    kly_vec_free(&g->inst);
}

static RtMovers *movers(KlyRuntime *rt) {
    if (!rt->movers) {
        rt->movers = KLY_NEW(RtMovers);
        rt->movers->q = kly_query_new(rt->ecs, &(KlyQueryDesc){ .terms = {
            { KLY_ID(KlyStaticMesh), KLY_ACCESS_READ, KLY_OPER_AND }, { KLY_ID(KlyTransform), KLY_ACCESS_READ, KLY_OPER_AND } } });
    }
    return rt->movers;
}

bool rt_entity_moves(const KlyRuntime *rt, KlyEntity e) {
    if (kly_has(rt->ecs, e, KlyDynamic)) return true;
    const KlyRigidBody *rb = kly_get(rt->ecs, e, KlyRigidBody);
    return rb && rb->motion != KLY_MOTION_STATIC;
}

static RtMover *mover_of(RtMovers *mv, KlyEntity e) {
    kly_vec_foreach(RtMover, m, &mv->list) if (m->e == e) return m;
    return NULL;
}

static bool same_group(const MoverGroup *g, const MoverNow *m) {
    return g->world == m->rw->world && g->anchor.x == m->ref.anchor.x && g->anchor.y == m->ref.anchor.y &&
           g->anchor.z == m->ref.anchor.z && g->model == m->model && g->mesh == m->mesh && g->material == m->material;
}

/* Members by GUID (entities without one by handle), so the cook is the
 * same whatever order the query visits them in. */
static int by_guid(const void *a, const void *b) {
    const MoverNow *x = a, *y = b;
    return x->guid < y->guid ? -1 : x->guid > y->guid;
}

/* The group's zone for these members (sorted): recooked when they changed. */
static bool group_cook(KlyRuntime *rt, RtMovers *mv, MoverGroup *g, const MoverNow *m, uint32_t n) {
    bool same = g->zone && g->guids.len == n;
    for (uint32_t i = 0; same && i < n; i++) same = g->guids.data[i] == m[i].guid;
    if (same) return true;
    if (g->zone) rt_render_gpu_free(rt->render, g->zone);
    g->zone = NULL;
    kly_vec_clear(&g->guids);
    kly_vec_clear(&g->inst);
    RtStaticInstance *inst = KLY_NEW_ARRAY(RtStaticInstance, n);
    for (uint32_t i = 0; i < n; i++)
        inst[i] = (RtStaticInstance){ m[i].model, m[i].mesh, kly_mat4_identity(), m[i].guid, m[i].material, true };
    RtBatch *b = rt_render_cook(rt->render, inst, n);
    kly_free(inst);
    g->zone = b ? rt_render_upload(rt->render, b) : NULL;
    rt_render_batch_free(b);
    if (!g->zone) return false;
    mv->cooks++;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t at = UINT32_MAX;
        rt_render_zone_instances_of(g->zone, m[i].guid, &at, 1);
        kly_vec_push(&g->guids, m[i].guid);
        kly_vec_push(&g->inst, at);
    }
    return true;
}

static void push_ghost(KlyRuntime *rt, RtMovers *mv, const MoverNow *m, const KlyPortalGhostView *gv, RtDrawZoneVec *out) {
    RtMover *own = mover_of(mv, m->e);
    if (own && (own->model != m->model || own->mesh != m->mesh || own->material != m->material)) mover_release(rt, own);
    if (!own) {
        kly_vec_push(&mv->list, ((RtMover){ .e = m->e }));
        own = &kly_vec_last(&mv->list);
    }
    own->seen = true;
    if (!own->zone) {
        own->model = m->model, own->mesh = m->mesh, own->material = m->material;
        RtStaticInstance inst = { m->model, m->mesh, kly_mat4_identity(), m->guid, m->material, false };
        RtBatch *b = rt_render_cook(rt->render, &inst, 1);
        own->zone = b ? rt_render_upload(rt->render, b) : NULL;
        rt_render_batch_free(b);
        if (!own->zone) return;
    }
    rt_render_zone_move(own->zone, m->xf);
    RtDrawZone dz = { m->rw->world, own->zone, m->ref.anchor, 0.0f, false };
    /* partly through a portal: cut at the plane, the rest drawn on the far side */
    dz.clip = true;
    dz.plane = gv->near_plane;
    RtDrawZone ghost = { gv->world, own->zone, gv->zone.anchor, 0.0f, false };
    ghost.placed = true;
    ghost.place_slot = gv->portal;
    ghost.placement = kly_mat4_mul(kly_mat4_translate(gv->xf.pos), kly_mat4_from_quat(gv->xf.rot));
    ghost.clip = true;
    ghost.plane = gv->far_plane;
    kly_vec_push(out, ghost);
    mv->ghosts++;
    kly_vec_push(out, dz);
}

void rt_movers_draw_zones(KlyRuntime *rt, RtDrawZoneVec *out) {
    if (!rt->render) return;
    RtMovers *mv = movers(rt);
    kly_vec_foreach(RtMover, m, &mv->list) m->seen = false;
    kly_vec_foreach(MoverGroup, g, &mv->groups) g->seen = false;
    mv->ghosts = 0;
    mv->drawn = 0;
    kly_vec_clear(&mv->now);
    KlyIter it = kly_query_iter(rt->ecs, mv->q);
    while (kly_query_next(&it)) {
        const KlyStaticMesh *sm = kly_field(&it, KlyStaticMesh, 0);
        const KlyTransform *t = kly_field(&it, KlyTransform, 1);
        for (uint32_t i = 0; i < it.count; ++i) {
            KlyEntity e = it.entities[i];
            /* skinned and animated entities are drawn by runtime_anim.c */
            if (kly_has(rt->ecs, e, KlySkinnedMesh) || kly_has(rt->ecs, e, KlyAnimPlayer) || !rt_entity_moves(rt, e)) continue;
            MoverNow m = { .e = e };
            if (!rt_zone_of_entity(rt, kly_target(rt->ecs, e, KLY_ID(InZone), 0), &m.rw, &m.ref)) continue;
            if (!sm[i].asset || !rt_render_has_model(rt->render, sm[i].asset)) continue;
            uint64_t g = kly_entity_guid(rt->ecs, e);
            m.guid = g ? g : e;
            m.model = sm[i].asset, m.mesh = sm[i].mesh, m.material = sm[i].material;
            m.xf = kly_transform_matrix(t[i]);
            const KlyVisibility *vis = kly_get(rt->ecs, e, KlyVisibility);
            m.visible = !vis || vis->visible;
            kly_vec_push(&mv->now, m);
        }
    }
    if (mv->now.len > 1) qsort(mv->now.data, mv->now.len, sizeof(MoverNow), by_guid);
    /* groups: members of one (zone, mesh, material), in GUID order */
    bool *done = KLY_NEW_ARRAY(bool, mv->now.len ? mv->now.len : 1);
    MoverNow *members = KLY_NEW_ARRAY(MoverNow, mv->now.len ? mv->now.len : 1);
    for (uint32_t i = 0; i < mv->now.len; i++) {
        if (done[i]) continue;
        uint32_t n = 0;
        for (uint32_t k = i; k < mv->now.len; k++) {
            if (done[k]) continue;
            MoverGroup probe = { .world = mv->now.data[i].rw->world, .anchor = mv->now.data[i].ref.anchor,
                                 .model = mv->now.data[i].model, .mesh = mv->now.data[i].mesh,
                                 .material = mv->now.data[i].material };
            if (!same_group(&probe, &mv->now.data[k])) continue;
            done[k] = true;
            members[n++] = mv->now.data[k];
        }
        MoverGroup *g = NULL;
        kly_vec_foreach(MoverGroup, c, &mv->groups) if (!c->seen && same_group(c, &members[0])) g = c;
        if (!g) {
            g = kly_vec_push_zero(&mv->groups);
            g->world = members[0].rw->world;
            g->anchor = members[0].ref.anchor;
            g->model = members[0].model, g->mesh = members[0].mesh, g->material = members[0].material;
        }
        g->seen = true;
        if (!group_cook(rt, mv, g, members, n)) continue;
        bool any = false;
        for (uint32_t k = 0; k < n; k++) {
            const MoverNow *m = &members[k];
            uint32_t at = g->inst.data[k];
            if (at == UINT32_MAX) continue;
            KlyPortalGhostView gv;
            bool ghosting = m->visible && rt->portals && kly_portal_ghost_view(rt->portals, m->e, &gv);
            /* hidden, or drawn from its own zone while through a portal */
            rt_render_zone_set_instance(g->zone, at, m->xf, !m->visible || ghosting);
            if (ghosting) push_ghost(rt, mv, m, &gv, out);
            if (m->visible) mv->drawn++;
            any |= m->visible && !ghosting;
        }
        if (any) kly_vec_push(out, ((RtDrawZone){ g->world, g->zone, g->anchor, 0.0f, false }));
    }
    kly_free(done);
    kly_free(members);
    uint32_t n = 0;
    for (uint32_t i = 0; i < mv->list.len; i++) {
        if (mv->list.data[i].seen) mv->list.data[n++] = mv->list.data[i];
        else mover_release(rt, &mv->list.data[i]);
    }
    mv->list.len = n;
    n = 0;
    for (uint32_t i = 0; i < mv->groups.len; i++) {
        if (mv->groups.data[i].seen) mv->groups.data[n++] = mv->groups.data[i];
        else group_release(rt, &mv->groups.data[i]);
    }
    mv->groups.len = n;
}

void rt_movers_refresh_materials(KlyRuntime *rt) {
    if (!rt->movers || !rt->render) return;
    kly_vec_foreach(RtMover, m, &rt->movers->list) if (m->zone) rt_render_zone_refresh(rt->render, m->zone);
    kly_vec_foreach(MoverGroup, g, &rt->movers->groups) if (g->zone) rt_render_zone_refresh(rt->render, g->zone);
}

void rt_movers_render_stats(const KlyRuntime *rt, KlyRuntimeRenderStats *out) {
    if (!rt->movers) return;
    out->moving_meshes = rt->movers->drawn;
    out->mover_ghosts = rt->movers->ghosts;
    out->mover_groups = rt->movers->groups.len;
    out->mover_cooks = rt->movers->cooks;
}

void rt_movers_destroy(KlyRuntime *rt) {
    if (!rt->movers) return;
    kly_vec_foreach(RtMover, m, &rt->movers->list) mover_release(rt, m);
    kly_vec_foreach(MoverGroup, g, &rt->movers->groups) group_release(rt, g);
    kly_vec_free(&rt->movers->list);
    kly_vec_free(&rt->movers->groups);
    kly_vec_free(&rt->movers->now);
    kly_query_free(rt->ecs, rt->movers->q);
    kly_free(rt->movers);
    rt->movers = NULL;
}

/* ---- placed copies' previous placements ----
 * A placed copy's motion vectors need where its placement put it last
 * frame (a moving portal moves the copy). Placements of this frame are
 * remembered by (zone, world, slot: the portal the copy is seen through)
 * and handed to the next frame's draws, so two placed copies of one zone
 * in one world keep their own; a frame is a presentation time, so several
 * views of one frame share them. */

void rt_placements_prev(KlyRuntime *rt, RtDrawZone *zones, uint32_t count, double time) {
    if (time != rt->placed_time) {
        kly_vec_clear(&rt->placed_prev);
        kly_vec_foreach(RtPlaced, p, &rt->placed_cur) kly_vec_push(&rt->placed_prev, *p);
        kly_vec_clear(&rt->placed_cur);
        rt->placed_time = time;
        for (uint32_t i = 0; i < count; i++)
            if (zones[i].placed)
                kly_vec_push(&rt->placed_cur, ((RtPlaced){ zones[i].zone, zones[i].world, zones[i].place_slot,
                                                         zones[i].placement }));
    }
    for (uint32_t i = 0; i < count; i++) {
        if (!zones[i].placed) continue;
        kly_vec_foreach(RtPlaced, p, &rt->placed_prev) {
            if (p->zone != zones[i].zone || p->world != zones[i].world || p->slot != zones[i].place_slot) continue;
            zones[i].has_prev = true;
            zones[i].prev_placement = p->placement;
            break;
        }
    }
}

void rt_placements_free(KlyRuntime *rt) {
    kly_vec_free(&rt->placed_prev);
    kly_vec_free(&rt->placed_cur);
}
