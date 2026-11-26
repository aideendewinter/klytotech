/* Moving static meshes: entities with KlyStaticMesh that move (KlyDynamic,
 * or a rigid body that isn't static: a crate to push, a spawned prop) are
 * not cooked into their zone's batch (runtime_loader.c skips them, with
 * the same rule); each is drawn as a zone of
 * its own, cooked once from its model at the identity and moved every
 * frame to the entity's transform (kly_renderer_zone_set_transforms, so
 * it gets motion vectors). Like skinned meshes, one partly through a
 * portal is drawn cut at the plane and again on the far side (its ghost,
 * kly_portal_ghost_view). Presentation only: nothing here feeds back into
 * the simulation. */
#include "kly/anim.h"
#include "kly/portal.h"
#include "kly/render.h"

#include "runtime_internal.h"

typedef struct RtMover {
    KlyEntity e;
    uint64_t model, material;
    uint32_t mesh;
    RtGpuZone *zone;
    bool seen, drawn;
} RtMover;

struct RtMovers {
    KlyVec(RtMover) list;
    KlyQuery *q;
    uint32_t ghosts; /* placed copies drawn last frame */
};

static void mover_release(KlyRuntime *rt, RtMover *m) {
    if (m->zone && rt->render) rt_render_gpu_free(rt->render, m->zone);
    m->zone = NULL;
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

void rt_movers_draw_zones(KlyRuntime *rt, RtDrawZoneVec *out) {
    if (!rt->render) return;
    RtMovers *mv = movers(rt);
    kly_vec_foreach(RtMover, m, &mv->list) m->seen = false;
    mv->ghosts = 0;
    KlyIter it = kly_query_iter(rt->ecs, mv->q);
    while (kly_query_next(&it)) {
        const KlyStaticMesh *sm = kly_field(&it, KlyStaticMesh, 0);
        const KlyTransform *t = kly_field(&it, KlyTransform, 1);
        for (uint32_t i = 0; i < it.count; ++i) {
            KlyEntity e = it.entities[i];
            /* skinned and animated entities are drawn by runtime_anim.c */
            if (kly_has(rt->ecs, e, KlySkinnedMesh) || kly_has(rt->ecs, e, KlyAnimPlayer) || !rt_entity_moves(rt, e)) continue;
            RtWorld *rw;
            KlyZoneRef ref;
            if (!rt_zone_of_entity(rt, kly_target(rt->ecs, e, KLY_ID(InZone), 0), &rw, &ref)) continue;
            if (!sm[i].asset || !rt_render_has_model(rt->render, sm[i].asset)) continue;
            RtMover *m = mover_of(mv, e);
            if (m && (m->model != sm[i].asset || m->mesh != sm[i].mesh || m->material != sm[i].material)) mover_release(rt, m);
            if (!m) {
                kly_vec_push(&mv->list, ((RtMover){ .e = e }));
                m = &kly_vec_last(&mv->list);
            }
            m->seen = true;
            m->drawn = false;
            if (!m->zone) {
                m->model = sm[i].asset, m->mesh = sm[i].mesh, m->material = sm[i].material;
                RtStaticInstance inst = { sm[i].asset, sm[i].mesh, kly_mat4_identity(), kly_entity_guid(rt->ecs, e), sm[i].material };
                RtBatch *b = rt_render_cook(rt->render, &inst, 1);
                m->zone = b ? rt_render_upload(rt->render, b) : NULL;
                rt_render_batch_free(b);
                if (!m->zone) continue;
            }
            const KlyVisibility *vis = kly_get(rt->ecs, e, KlyVisibility);
            if (vis && !vis->visible) continue;
            rt_render_zone_move(m->zone, kly_transform_matrix(t[i]));
            m->drawn = true;
            RtDrawZone dz = { rw->world, m->zone, ref.anchor, 0.0f, false };
            /* partly through a portal: cut at the plane, the rest drawn on the far side */
            KlyPortalGhostView gv;
            if (rt->portals && kly_portal_ghost_view(rt->portals, e, &gv)) {
                dz.clip = true;
                dz.plane = gv.near_plane;
                RtDrawZone ghost = { gv.world, m->zone, gv.zone.anchor, 0.0f, false };
                ghost.placed = true;
                ghost.place_slot = gv.portal;
                ghost.placement = kly_mat4_mul(kly_mat4_translate(gv.xf.pos), kly_mat4_from_quat(gv.xf.rot));
                ghost.clip = true;
                ghost.plane = gv.far_plane;
                kly_vec_push(out, ghost);
                mv->ghosts++;
            }
            kly_vec_push(out, dz);
        }
    }
    uint32_t n = 0;
    for (uint32_t i = 0; i < mv->list.len; i++) {
        if (mv->list.data[i].seen) mv->list.data[n++] = mv->list.data[i];
        else mover_release(rt, &mv->list.data[i]);
    }
    mv->list.len = n;
}

void rt_movers_refresh_materials(KlyRuntime *rt) {
    if (!rt->movers || !rt->render) return;
    kly_vec_foreach(RtMover, m, &rt->movers->list) if (m->zone) rt_render_zone_refresh(rt->render, m->zone);
}

void rt_movers_render_stats(const KlyRuntime *rt, KlyRuntimeRenderStats *out) {
    if (!rt->movers) return;
    kly_vec_foreach(RtMover, m, &rt->movers->list) out->moving_meshes += m->drawn;
    out->mover_ghosts = rt->movers->ghosts;
}

void rt_movers_destroy(KlyRuntime *rt) {
    if (!rt->movers) return;
    kly_vec_foreach(RtMover, m, &rt->movers->list) mover_release(rt, m);
    kly_vec_free(&rt->movers->list);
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
