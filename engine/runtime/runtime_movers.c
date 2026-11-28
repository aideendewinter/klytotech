/* Moving static meshes: entities with KlyStaticMesh that move (KlyDynamic,
 * or a rigid body that isn't static: a crate to push, a spawned prop) are
 * not cooked into their zone's batch (runtime_loader.c skips them, with
 * the same rule). Movers of one mesh and material in one zone and one
 * cell of the zone's space (MOVER_CELL metres; a mover keeps its cell
 * until it is MOVER_MARGIN past its edge) are drawn as one instanced zone
 * (a group), so a group is culled, distance-limited and streamed for
 * textures where its members are, not as the whole zone. A group's zone is
 * cooked from the mesh with `capacity` instances of their own
 * (KlySceneInstance.own_instance, at the identity): each member holds a
 * slot from joining until it leaves (the lowest free one; members join in
 * GUID order), empty slots are hidden, and a mover joining or leaving
 * changes slots only; the zone is recooked (twice the capacity, slots
 * kept) only when a group outgrows it. Each frame every occupied slot
 * gets its entity's transform (kly_renderer_zone_set_transforms, so they
 * get motion vectors; a slot's first frame with a member has none) and
 * visibility. One partly through a portal is drawn cut at the plane and
 * again on the far side (its ghost, kly_portal_ghost_view): from a zone of
 * its own, hidden in its group meanwhile. Presentation only: nothing here
 * feeds back into the simulation. */
#include "kly/anim.h"
#include "kly/portal.h"
#include "kly/render.h"

#include "runtime_internal.h"

#include <math.h>
#include <stdlib.h>

#define MOVER_CELL 32.0f   /* metres: the cell a group covers */
#define MOVER_MARGIN 4.0f  /* metres past its cell before a mover changes group */
#define MOVER_MIN_SLOTS 4u

/* A mover this frame. */
typedef struct MoverNow {
    KlyEntity e;
    uint64_t guid;
    RtWorld *rw;
    KlyZoneRef ref;
    uint64_t model, material;
    uint32_t mesh;
    KlyIVec3 cell;
    KlyMat4 xf;
    bool visible;
} MoverNow;

/* Movers sharing a mesh, material, zone and cell: one instanced zone. */
typedef struct MoverGroup {
    KlyWorld *world;
    KlyIVec3 anchor, cell;
    uint64_t model, material;
    uint32_t mesh;
    KlyVec(uint64_t) slot_guid; /* per slot: its member (0 = free) */
    KlyVec(uint32_t) inst;      /* the zone's instance of each slot */
    KlyVec(bool) slot_new;      /* taken this frame: no motion yet */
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
    KlyMap cells;     /* mover GUID -> its cell (packed) + 1: the hysteresis */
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
    kly_vec_free(&g->slot_guid);
    kly_vec_free(&g->inst);
    kly_vec_free(&g->slot_new);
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
    return g->world == m->rw->world && kly_iv3_eq(g->anchor, m->ref.anchor) && kly_iv3_eq(g->cell, m->cell) &&
           g->model == m->model && g->mesh == m->mesh && g->material == m->material;
}

/* Members by GUID (entities without one by handle), so slots are taken in
 * the same order whatever order the query visits them in. */
static int by_guid(const void *a, const void *b) {
    const MoverNow *x = a, *y = b;
    return x->guid < y->guid ? -1 : x->guid > y->guid;
}

static uint64_t pack_cell(KlyIVec3 c) {
    return ((uint64_t)(uint32_t)(c.x & 0x1fffff) << 42) | ((uint64_t)(uint32_t)(c.y & 0x1fffff) << 21) |
           (uint64_t)(uint32_t)(c.z & 0x1fffff);
}

static int32_t unpack21(uint64_t v) {
    int32_t x = (int32_t)(v & 0x1fffff);
    return x & 0x100000 ? x - 0x200000 : x;
}

static KlyIVec3 unpack_cell(uint64_t p) {
    return kly_iv3(unpack21((p >> 42) & 0x1fffff), unpack21((p >> 21) & 0x1fffff), unpack21(p & 0x1fffff));
}

/* The mover's cell: the one it had while within MOVER_MARGIN of it, else
 * the one it is in. */
static KlyIVec3 mover_cell(RtMovers *mv, KlyMap *next, uint64_t guid, KlyVec3 p) {
    uint64_t had = kly_map_get_or(&mv->cells, guid, 0);
    if (had) {
        KlyIVec3 c = unpack_cell(had - 1);
        if (p.x >= (float)c.x * MOVER_CELL - MOVER_MARGIN && p.x < (float)(c.x + 1) * MOVER_CELL + MOVER_MARGIN &&
            p.y >= (float)c.y * MOVER_CELL - MOVER_MARGIN && p.y < (float)(c.y + 1) * MOVER_CELL + MOVER_MARGIN &&
            p.z >= (float)c.z * MOVER_CELL - MOVER_MARGIN && p.z < (float)(c.z + 1) * MOVER_CELL + MOVER_MARGIN) {
            kly_map_set(next, guid, had);
            return c;
        }
    }
    KlyIVec3 c = kly_iv3((int32_t)floorf(p.x / MOVER_CELL), (int32_t)floorf(p.y / MOVER_CELL), (int32_t)floorf(p.z / MOVER_CELL));
    kly_map_set(next, guid, pack_cell(c) + 1);
    return c;
}

/* The group's zone with `capacity` slots (each an instance of its own, at
 * the identity; slot s cooked as GUID s + 1): cooked when there is none or
 * the members outgrew it. */
static bool group_cook(KlyRuntime *rt, RtMovers *mv, MoverGroup *g, uint32_t capacity) {
    if (g->zone && g->inst.len >= capacity) return true;
    if (g->zone) rt_render_gpu_free(rt->render, g->zone);
    g->zone = NULL;
    RtStaticInstance *inst = KLY_NEW_ARRAY(RtStaticInstance, capacity);
    for (uint32_t i = 0; i < capacity; i++)
        inst[i] = (RtStaticInstance){ g->model, g->mesh, kly_mat4_identity(), (uint64_t)i + 1, g->material, true };
    RtBatch *b = rt_render_cook(rt->render, inst, capacity);
    kly_free(inst);
    g->zone = b ? rt_render_upload(rt->render, b) : NULL;
    rt_render_batch_free(b);
    if (!g->zone) return false;
    mv->cooks++;
    while (g->slot_guid.len < capacity) kly_vec_push(&g->slot_guid, 0);
    while (g->slot_new.len < capacity) kly_vec_push(&g->slot_new, true);
    kly_vec_clear(&g->inst);
    for (uint32_t i = 0; i < capacity; i++) {
        uint32_t at = UINT32_MAX;
        rt_render_zone_instances_of(g->zone, (uint64_t)i + 1, &at, 1);
        kly_vec_push(&g->inst, at);
        g->slot_new.data[i] = true; /* a new zone: no previous transforms */
    }
    return true;
}

/* Members leave the slots of GUIDs not in `m` (sorted), then the others take
 * the lowest free slots, in GUID order; the zone grows (doubling) when they
 * don't fit. slot_of[i] = member i's slot. */
static bool group_seat(KlyRuntime *rt, RtMovers *mv, MoverGroup *g, const MoverNow *m, uint32_t n, uint32_t *slot_of) {
    for (uint32_t s = 0; s < g->slot_new.len; s++) g->slot_new.data[s] = false;
    for (uint32_t s = 0; s < g->slot_guid.len; s++) {
        uint64_t guid = g->slot_guid.data[s];
        if (!guid) continue;
        bool here = false;
        for (uint32_t i = 0; i < n && !here; i++) here = m[i].guid == guid;
        if (!here) g->slot_guid.data[s] = 0; /* left */
    }
    for (uint32_t i = 0; i < n; i++) {
        slot_of[i] = UINT32_MAX;
        for (uint32_t s = 0; s < g->slot_guid.len; s++)
            if (g->slot_guid.data[s] == m[i].guid) slot_of[i] = s;
    }
    uint32_t capacity = KLY_MAX((uint32_t)g->inst.len, MOVER_MIN_SLOTS);
    while (capacity < n) capacity *= 2;
    if (!group_cook(rt, mv, g, capacity)) return false;
    for (uint32_t i = 0; i < n; i++) {
        if (slot_of[i] != UINT32_MAX) continue;
        for (uint32_t s = 0; s < g->slot_guid.len; s++) {
            if (g->slot_guid.data[s]) continue;
            g->slot_guid.data[s] = m[i].guid;
            g->slot_new.data[s] = true;
            slot_of[i] = s;
            break;
        }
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
    /* cells (zone space), with hysteresis; movers gone this frame forget theirs */
    KlyMap next = { 0 };
    kly_vec_foreach(MoverNow, m, &mv->now) m->cell = mover_cell(mv, &next, m->guid, kly_v3(m->xf.m[12], m->xf.m[13], m->xf.m[14]));
    kly_map_free(&mv->cells);
    mv->cells = next;
    /* groups: members of one (zone, mesh, material, cell), in GUID order */
    bool *done = KLY_NEW_ARRAY(bool, mv->now.len ? mv->now.len : 1);
    MoverNow *members = KLY_NEW_ARRAY(MoverNow, mv->now.len ? mv->now.len : 1);
    uint32_t *slot_of = KLY_NEW_ARRAY(uint32_t, mv->now.len ? mv->now.len : 1);
    for (uint32_t i = 0; i < mv->now.len; i++) {
        if (done[i]) continue;
        uint32_t n = 0;
        MoverGroup probe = { .world = mv->now.data[i].rw->world, .anchor = mv->now.data[i].ref.anchor, .cell = mv->now.data[i].cell,
                             .model = mv->now.data[i].model, .mesh = mv->now.data[i].mesh, .material = mv->now.data[i].material };
        for (uint32_t k = i; k < mv->now.len; k++) {
            if (done[k] || !same_group(&probe, &mv->now.data[k])) continue;
            done[k] = true;
            members[n++] = mv->now.data[k];
        }
        MoverGroup *g = NULL;
        kly_vec_foreach(MoverGroup, c, &mv->groups) if (!c->seen && same_group(c, &members[0])) g = c;
        if (!g) {
            g = kly_vec_push_zero(&mv->groups);
            *g = probe;
        }
        g->seen = true;
        if (!group_seat(rt, mv, g, members, n, slot_of)) continue;
        bool any = false;
        for (uint32_t k = 0; k < n; k++) {
            const MoverNow *m = &members[k];
            uint32_t s = slot_of[k], at = s < g->inst.len ? g->inst.data[s] : UINT32_MAX;
            if (at == UINT32_MAX) continue;
            KlyPortalGhostView gv;
            bool ghosting = m->visible && rt->portals && kly_portal_ghost_view(rt->portals, m->e, &gv);
            /* hidden, or drawn from its own zone while through a portal */
            rt_render_zone_set_instance(g->zone, at, m->xf, !m->visible || ghosting);
            if (g->slot_new.data[s]) rt_render_zone_cut_motion(g->zone, at); /* a new member: no motion from the slot's last */
            if (ghosting) push_ghost(rt, mv, m, &gv, out);
            if (m->visible) mv->drawn++;
            any |= m->visible && !ghosting;
        }
        for (uint32_t s = 0; s < g->slot_guid.len; s++) /* free slots draw nothing */
            if (!g->slot_guid.data[s] && g->inst.data[s] != UINT32_MAX) rt_render_zone_hide(g->zone, g->inst.data[s]);
        if (any) kly_vec_push(out, ((RtDrawZone){ g->world, g->zone, g->anchor, 0.0f, false }));
    }
    kly_free(done);
    kly_free(members);
    kly_free(slot_of);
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
    kly_map_free(&rt->movers->cells);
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
