/* Desired residency: a pure function of the views, graph, hints, portal
 * inputs and world pairs. Then per-tier budgets, dropping the zones that
 * are furthest from the focus in graph distance first. */
#include "stream_internal.h"

#include <math.h>

/* Records the wish (tier, class, sub) for a zone, merging with earlier
 * wishes this tick: highest tier, most urgent (class, sub). */
static ZoneRec *want(KlyStreamer *s, KlyZoneRef ref, KlyTier tier, Klass klass, int64_t sub) {
    if (!ref.world) return NULL;
    ZoneRec *z = stream_zone_ensure(s, ref);
    if (z->want_tick != s->tick) {
        z->want_tick = s->tick;
        z->desired = (uint8_t)tier;
        z->klass = (uint8_t)klass;
        z->sub = sub;
        z->denied = false;
        z->want_file = tier == KLY_TIER_PREFETCH || tier >= KLY_TIER_FULL;
        z->dist = INFINITY;
        kly_vec_push(&s->wants, z);
        stream_zone_has_content(s, z);
        return z;
    }
    if (tier > z->desired) z->desired = (uint8_t)tier;
    /* Tiers are not nested: Prefetch + LOD wants both the file and the HLOD. */
    z->want_file = z->want_file || tier == KLY_TIER_PREFETCH || tier >= KLY_TIER_FULL;
    if (klass < z->klass || (klass == z->klass && sub < z->sub)) {
        z->klass = (uint8_t)klass;
        z->sub = sub;
    }
    return z;
}

static KlyZoneRef edge_ref(const KlyZoneEdge *e) { return kly_world_zone_ref(e->to_world, e->to); }

static void want_view(KlyStreamer *s, const KlyStreamView *v) {
    want(s, v->active, KLY_TIER_ACTIVE, CLASS_ACTIVE, 0);
    kly_zone_ref_edges(v->active, &s->edges);
    kly_vec_foreach(KlyZoneEdge, e, &s->edges) {
        if (e->level == KLY_EDGE_FULL) want(s, edge_ref(e), KLY_TIER_FULL, CLASS_FULL_NEIGHBOUR, 0);
        else if (e->level == KLY_EDGE_LOD) want(s, edge_ref(e), KLY_TIER_LOD, CLASS_LOD, 0);
    }
}

static void want_portals(KlyStreamer *s) {
    for (uint32_t i = 0; i < s->portal_zones.len; ++i) {
        KlyWorld *w;
        KlyZoneKey k = kly_project_zone_resolve(s->project, s->portal_zones.data[i], &w);
        if (k) want(s, kly_world_zone_ref(w, k), KLY_TIER_FULL, CLASS_PORTAL, (int64_t)i);
    }
}

static void want_hints(KlyStreamer *s) {
    kly_vec_foreach(Hint, h, &s->hints) {
        kly_vec_foreach(HintZone, z, &h->zones) {
            /* Re-resolve: a hinted zone may have been merged since. */
            KlyZoneRef ref = z->ref;
            if (!ref.implicit) {
                KlyZoneKey k = kly_world_zone_resolve(ref.world, ref.key);
                if (!k) continue;
                ref = kly_world_zone_ref(ref.world, k);
            }
            want(s, ref, h->tier, CLASS_HINT, z->sub);
        }
    }
}

/* Partner world's zone at the same anchor is kept at Prefetch or LOD. */
static void want_mirrors(KlyStreamer *s) {
    uint32_t n = s->wants.len;
    for (uint32_t i = 0; i < n; ++i) {
        ZoneRec *z = s->wants.data[i];
        if (z->desired < KLY_TIER_FULL || !z->ref.world) continue;
        bool lod = false;
        KlyWorld *partner = kly_project_world_partner(s->project, z->ref.world, &lod);
        if (!partner) continue;
        KlyZoneRef pr = kly_world_zone_ref_at_cell(partner, z->ref.anchor);
        if (!pr.implicit) want(s, pr, lod ? KLY_TIER_LOD : KLY_TIER_PREFETCH, CLASS_PREDICTION, 0);
    }
}

static void want_prediction(KlyStreamer *s, const KlyStreamView *v) {
    float horizon = s->desc.prediction_s, step = s->desc.prediction_step_s;
    KlyWorld *w = v->active.world;
    if (horizon <= 0 || !w || kly_v3_len2(v->velocity) == 0) return;
    KlyDVec3 p = kly_world_pos_to_d(w, v->focus);
    uint32_t steps = (uint32_t)ceilf(horizon / step);
    for (uint32_t i = 1; i <= steps; ++i) {
        double t = KLY_MIN((double)i * step, (double)horizon);
        KlyDVec3 q = kly_dv3(p.x + v->velocity.x * t, p.y + v->velocity.y * t, p.z + v->velocity.z * t);
        KlyZoneRef r = kly_world_zone_ref_at_cell(w, kly_world_cell_of(w, q));
        if (!r.implicit) want(s, r, KLY_TIER_PREFETCH, CLASS_PREDICTION, (int64_t)llround(t * 1000.0));
    }
}

/* Every zone with its core within view distance shows at least as LOD. */
static void want_view_distance(KlyStreamer *s, const KlyStreamView *v) {
    KlyWorld *w = v->active.world;
    if (!w) return;
    KlyDVec3 focus = kly_world_pos_to_d(w, v->focus);
    double range = s->desc.view_distance_m;
    for (uint32_t i = 0, n = kly_world_zone_count(w); i < n; ++i) {
        KlyZoneKey k = kly_world_zone_at(w, i);
        double d = stream_zone_distance(w, k, focus);
        if (d > range) continue;
        ZoneRec *z = want(s, kly_world_zone_ref(w, k), KLY_TIER_LOD, CLASS_LOD, (int64_t)llround(d * 100.0));
        if (z) z->dist = KLY_MIN(z->dist, d);
    }
}

/* Distance of every wanted zone to the nearest focus in its world. */
static void measure_distances(KlyStreamer *s) {
    kly_vec_foreach(ZoneRec *, zp, &s->wants) {
        ZoneRec *z = *zp;
        if (z->ref.implicit) {
            z->dist = 0;
            continue;
        }
        kly_vec_foreach(ViewSlot, vs, &s->views) {
            if (!vs->used || vs->view.active.world != z->ref.world) continue;
            double d = stream_zone_distance(z->ref.world, z->ref.key, kly_world_pos_to_d(z->ref.world, vs->view.focus));
            z->dist = KLY_MIN(z->dist, d);
        }
    }
}

void stream_compute_desired(KlyStreamer *s) {
    kly_vec_clear(&s->wants);
    kly_vec_foreach(ViewSlot, vs, &s->views) if (vs->used) want_view(s, &vs->view);
    want_portals(s);
    want_hints(s);
    want_mirrors(s);
    kly_vec_foreach(ViewSlot, vs, &s->views) if (vs->used) want_prediction(s, &vs->view);
    kly_vec_foreach(ViewSlot, vs, &s->views) if (vs->used) want_view_distance(s, &vs->view);
    measure_distances(s);
}

/* ---- budgets ---- */

/* BFS hop count from the active zones over Full and LOD edges. */
static void graph_distances(KlyStreamer *s, KlyMap *dist) {
    KlyVec(KlyZoneRef) queue = { 0 };
    kly_vec_foreach(ViewSlot, vs, &s->views) {
        if (vs->used && vs->view.active.world && !kly_map_has(dist, vs->view.active.key) &&
            kly_map_set(dist, vs->view.active.key, 0))
            kly_vec_push(&queue, vs->view.active);
    }
    for (uint32_t head = 0; head < queue.len; ++head) {
        KlyZoneRef r = queue.data[head];
        uint64_t d = kly_map_get_or(dist, r.key, 0);
        kly_zone_ref_edges(r, &s->edges);
        kly_vec_foreach(KlyZoneEdge, e, &s->edges) {
            if (!kly_map_has(dist, e->to) && kly_map_set(dist, e->to, d + 1)) kly_vec_push(&queue, edge_ref(e));
        }
    }
    kly_vec_free(&queue);
}


static int ranked_cmp(const void *a, const void *b) {
    const Ranked *x = a, *y = b;
    bool ax = x->z->desired == KLY_TIER_ACTIVE, ay = y->z->desired == KLY_TIER_ACTIVE;
    if (ax != ay) return ax ? -1 : 1;
    if (x->hops != y->hops) return x->hops < y->hops ? -1 : 1;
    if (x->z->dist != y->z->dist) return x->z->dist < y->z->dist ? -1 : 1;
    return x->z->ref.key < y->z->ref.key ? -1 : x->z->ref.key > y->z->ref.key;
}

static size_t zone_size(const ZoneRec *z) { return stream_blob_resident(z) ? z->blob.size : z->known_size; }

/* Keeps the nearest zones of a group within budget; the rest are denied. */
static void enforce(KlyStreamer *s, RankedVec *group, size_t budget, KlyMap *hops, bool *have_hops) {
    size_t total = 0;
    kly_vec_foreach(Ranked, r, group) total += zone_size(r->z);
    if (!budget || total <= budget) return;
    if (!*have_hops) {
        graph_distances(s, hops);
        *have_hops = true;
    }
    kly_vec_foreach(Ranked, r, group) r->hops = kly_map_get_or(hops, r->z->ref.key, UINT64_MAX);
    if (group->len > 1) qsort(group->data, group->len, sizeof(Ranked), ranked_cmp);
    size_t used = 0;
    kly_vec_foreach(Ranked, r, group) {
        size_t sz = zone_size(r->z);
        if (r->z->desired == KLY_TIER_ACTIVE || used + sz <= budget) used += sz;
        else r->z->denied = true;
    }
}

void stream_apply_budgets(KlyStreamer *s) {
    RankedVec full = s->scratch.full, prefetch = s->scratch.prefetch;
    kly_vec_clear(&full);
    kly_vec_clear(&prefetch);
    kly_vec_foreach(ZoneRec *, zp, &s->wants) {
        ZoneRec *z = *zp;
        if (z->content != 1) continue;
        if (z->desired >= KLY_TIER_FULL) kly_vec_push(&full, (Ranked){ z, 0 });
        else if (z->want_file) kly_vec_push(&prefetch, (Ranked){ z, 0 });
    }
    KlyMap hops = s->scratch.hops;
    kly_map_clear(&hops);
    bool have = false;
    enforce(s, &full, s->desc.budget_full, &hops, &have);
    /* A zone denied Full falls back to LOD. */
    kly_vec_foreach(Ranked, r, &full) if (r->z->denied) {
        r->z->desired = KLY_TIER_LOD;
        r->z->want_file = false;
        r->z->klass = CLASS_LOD;
    }
    enforce(s, &prefetch, s->desc.budget_prefetch, &hops, &have);
    kly_vec_foreach(Ranked, r, &prefetch) if (r->z->denied) {
        r->z->want_file = false;
        if (r->z->desired == KLY_TIER_PREFETCH) r->z->desired = KLY_TIER_UNLOADED;
    }
    s->scratch.hops = hops;
    s->scratch.full = full;
    s->scratch.prefetch = prefetch;
}
