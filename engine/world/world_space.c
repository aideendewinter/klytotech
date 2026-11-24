/* Coordinates, zone boundaries, placement limits, the active-zone tracker
 * and dynamic entity membership. Positions inside the engine are doubles
 * only transiently; cell offsets are integer multiples of power-of-two
 * sizes, so every origin difference is exact. */
#include "world_internal.h"

#include <math.h>
#include <stdlib.h>

/* ---- coordinates ---- */

static inline double axis_size(const KlyWorld *w, int a) {
    return a == 0 ? w->cell_size.x : a == 1 ? w->cell_size.y : w->cell_size.z;
}
static inline int32_t *iv_axis(KlyIVec3 *v, int a) { return a == 0 ? &v->x : a == 1 ? &v->y : &v->z; }
static inline int32_t iv_get(KlyIVec3 v, int a) { return a == 0 ? v.x : a == 1 ? v.y : v.z; }
static inline float *v_axis(KlyVec3 *v, int a) { return a == 0 ? &v->x : a == 1 ? &v->y : &v->z; }
static inline double *dv_axis(KlyDVec3 *v, int a) { return a == 0 ? &v->x : a == 1 ? &v->y : &v->z; }

KlyDVec3 kly_world_cell_origin(const KlyWorld *w, KlyIVec3 c) {
    return kly_dv3((double)c.x * w->cell_size.x, (double)c.y * w->cell_size.y, (double)c.z * w->cell_size.z);
}

KlyIVec3 kly_world_cell_of(const KlyWorld *w, KlyDVec3 p) {
    return kly_iv3((int32_t)floor(p.x / w->cell_size.x), (int32_t)floor(p.y / w->cell_size.y),
                   (int32_t)floor(p.z / w->cell_size.z));
}

KlyDVec3 kly_world_pos_to_d(const KlyWorld *w, KlyGlobalPos p) {
    return kly_dv3_add(kly_world_cell_origin(w, p.cell), kly_v3_to_dv3(p.local));
}

KlyGlobalPos kly_world_pos_from_d(const KlyWorld *w, KlyDVec3 p) {
    KlyGlobalPos r;
    r.cell = kly_world_cell_of(w, p);
    r.local = kly_dv3_to_v3(kly_dv3_sub(p, kly_world_cell_origin(w, r.cell)));
    return kly_world_pos_normalize(w, r);
}

KlyGlobalPos kly_world_pos_normalize(const KlyWorld *w, KlyGlobalPos p) {
    for (int a = 0; a < 3; ++a) {
        double size = axis_size(w, a);
        double l = *v_axis(&p.local, a);
        double k = floor(l / size);
        l -= k * size;
        if ((float)l >= (float)size) { /* -tiny + size rounds up to size in float */
            l = 0.0;
            k += 1;
        }
        *v_axis(&p.local, a) = (float)l;
        *iv_axis(&p.cell, a) += (int32_t)k;
    }
    return p;
}

KlyGlobalPos kly_world_zone_to_global(const KlyWorld *w, KlyIVec3 anchor, KlyVec3 local) {
    return kly_world_pos_normalize(w, (KlyGlobalPos){ anchor, local });
}

KlyVec3 kly_world_global_to_zone(const KlyWorld *w, KlyIVec3 anchor, KlyGlobalPos p) {
    KlyDVec3 off = kly_world_rebase_offset(w, p.cell, anchor);
    return kly_dv3_to_v3(kly_dv3_add(off, kly_v3_to_dv3(p.local)));
}

KlyDVec3 kly_world_rebase_offset(const KlyWorld *w, KlyIVec3 from, KlyIVec3 to) {
    /* int64 products are exact; the doubles hold them exactly (< 2^53). */
    int64_t dx = ((int64_t)from.x - to.x) * w->cell_size.x;
    int64_t dy = ((int64_t)from.y - to.y) * w->cell_size.y;
    int64_t dz = ((int64_t)from.z - to.z) * w->cell_size.z;
    return kly_dv3((double)dx, (double)dy, (double)dz);
}

KlyVec3 kly_world_camera_offset(const KlyWorld *w, KlyIVec3 zone_anchor, KlyIVec3 camera_anchor) {
    return kly_dv3_to_v3(kly_world_rebase_offset(w, zone_anchor, camera_anchor));
}

/* ---- boundaries ---- */

typedef struct DBox { KlyDVec3 min, max; } DBox;

static const KlyIVec3 k_dirs[6] = {
    { -1, 0, 0 }, { 1, 0, 0 }, { 0, -1, 0 }, { 0, 1, 0 }, { 0, 0, -1 }, { 0, 0, 1 },
};

/* Does the reference own the cell? Implicit zones own just their anchor. */
static bool ref_owns(const KlyWorld *w, const Zone *z, KlyIVec3 anchor, KlyIVec3 c) {
    return z ? world_zone_at_cell(w, c) == z : kly_iv3_eq(c, anchor);
}

static float face_overlap(const KlyWorld *w, const Zone *z, int f) {
    if (z && (z->overlap_set & KLY_FACE_BIT(f))) return z->overlap[f];
    return w->overlap;
}

/* Zone-local box of cell c grown by `margin` on every face, or by the face
 * overlap on faces that leave the zone (margin < 0). */
static DBox cell_box(const KlyWorld *w, const Zone *z, KlyIVec3 anchor, KlyIVec3 c, double margin) {
    DBox b;
    b.min = kly_world_rebase_offset(w, c, anchor);
    b.max = kly_dv3_add(b.min, kly_dv3(w->cell_size.x, w->cell_size.y, w->cell_size.z));
    for (int f = 0; f < 6; ++f) {
        double g = margin;
        if (margin < 0) g = ref_owns(w, z, anchor, kly_iv3_add(c, k_dirs[f])) ? 0.0 : face_overlap(w, z, f);
        if (f & 1) *dv_axis(&b.max, f / 2) += g;
        else *dv_axis(&b.min, f / 2) -= g;
    }
    return b;
}

static bool dbox_has(DBox b, KlyDVec3 p) {
    return p.x >= b.min.x && p.x <= b.max.x && p.y >= b.min.y && p.y <= b.max.y && p.z >= b.min.z &&
           p.z <= b.max.z;
}

/* Cell (absolute) containing a zone-local point. */
static KlyIVec3 local_cell(const KlyWorld *w, KlyIVec3 anchor, KlyDVec3 p) {
    return kly_iv3_add(anchor, kly_world_cell_of(w, p));
}

static bool point_in_ref(const KlyWorld *w, const Zone *z, KlyIVec3 anchor, KlyDVec3 p, double margin) {
    KlyIVec3 c = local_cell(w, anchor, p);
    int32_t r[3];
    for (int a = 0; a < 3; ++a) r[a] = (int32_t)ceil(margin / axis_size(w, a));
    for (int32_t dz = -r[2]; dz <= r[2]; ++dz)
        for (int32_t dy = -r[1]; dy <= r[1]; ++dy)
            for (int32_t dx = -r[0]; dx <= r[0]; ++dx) {
                KlyIVec3 n = kly_iv3(c.x + dx, c.y + dy, c.z + dz);
                if (ref_owns(w, z, anchor, n) && dbox_has(cell_box(w, z, anchor, n, margin), p)) return true;
            }
    return false;
}

KlyAabb kly_world_zone_bounds(const KlyWorld *w, KlyZoneKey key, KlyZoneRegion region) {
    Zone *z = world_zone(w, key);
    if (!z || !z->cells.len) return (KlyAabb){ { 0, 0, 0 }, { 0, 0, 0 } };
    KlyIVec3 lo = z->cells.data[0], hi = lo;
    kly_vec_foreach(KlyIVec3, c, &z->cells) {
        for (int a = 0; a < 3; ++a) {
            *iv_axis(&lo, a) = KLY_MIN(iv_get(lo, a), iv_get(*c, a));
            *iv_axis(&hi, a) = KLY_MAX(iv_get(hi, a), iv_get(*c, a));
        }
    }
    KlyDVec3 mn = kly_world_rebase_offset(w, lo, z->anchor);
    KlyDVec3 mx = kly_world_rebase_offset(w, kly_iv3(hi.x + 1, hi.y + 1, hi.z + 1), z->anchor);
    if (region == KLY_REGION_LIMIT) {
        for (int a = 0; a < 3; ++a) {
            *dv_axis(&mn, a) -= face_overlap(w, z, 2 * a);
            *dv_axis(&mx, a) += face_overlap(w, z, 2 * a + 1);
        }
    }
    return (KlyAabb){ kly_dv3_to_v3(mn), kly_dv3_to_v3(mx) };
}

bool kly_world_zone_contains(const KlyWorld *w, KlyZoneKey key, KlyVec3 local, float margin) {
    Zone *z = world_zone(w, key);
    return z && point_in_ref(w, z, z->anchor, kly_v3_to_dv3(local), KLY_MAX(margin, 0.0f));
}

/* ---- placement ---- */

typedef KlyVec(double) DVec;
typedef KlyVec(DBox) DBoxVec;

static int dcmp(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

/* Is box inside the union of the zone's grown cells? Splits the box at every
 * grown-cell boundary inside it; each piece is then either inside one grown
 * cell or outside all of them, so testing its centre decides it. */
static bool box_in_limit(const KlyWorld *w, const Zone *z, DBox box) {
    KlyIVec3 c0 = local_cell(w, z->anchor, box.min), c1 = local_cell(w, z->anchor, box.max);
    DBoxVec grown = { 0 };
    DVec cuts[3] = { 0 };
    for (int a = 0; a < 3; ++a) {
        kly_vec_push(&cuts[a], *dv_axis(&box.min, a));
        kly_vec_push(&cuts[a], *dv_axis(&box.max, a));
    }
    for (int32_t x = c0.x - 1; x <= c1.x + 1; ++x)
        for (int32_t y = c0.y - 1; y <= c1.y + 1; ++y)
            for (int32_t zz = c0.z - 1; zz <= c1.z + 1; ++zz) {
                KlyIVec3 c = kly_iv3(x, y, zz);
                if (world_zone_at_cell(w, c) != z) continue;
                DBox g = cell_box(w, z, z->anchor, c, -1.0);
                kly_vec_push(&grown, g);
                for (int a = 0; a < 3; ++a) {
                    double lo = *dv_axis(&g.min, a), hi = *dv_axis(&g.max, a);
                    double bl = *dv_axis(&box.min, a), bh = *dv_axis(&box.max, a);
                    if (lo > bl && lo < bh) kly_vec_push(&cuts[a], lo);
                    if (hi > bl && hi < bh) kly_vec_push(&cuts[a], hi);
                }
            }
    for (int a = 0; a < 3; ++a) world_sort(cuts[a].data, cuts[a].len, sizeof(double), dcmp);
    bool inside = grown.len > 0;
    for (uint32_t i = 0; inside && i + 1 < cuts[0].len; ++i)
        for (uint32_t j = 0; inside && j + 1 < cuts[1].len; ++j)
            for (uint32_t k = 0; inside && k + 1 < cuts[2].len; ++k) {
                KlyDVec3 c = kly_dv3((cuts[0].data[i] + cuts[0].data[i + 1]) * 0.5,
                                     (cuts[1].data[j] + cuts[1].data[j + 1]) * 0.5,
                                     (cuts[2].data[k] + cuts[2].data[k + 1]) * 0.5);
                bool covered = false;
                kly_vec_foreach(DBox, g, &grown) covered = covered || dbox_has(*g, c);
                inside = covered;
            }
    kly_vec_free(&grown);
    for (int a = 0; a < 3; ++a) kly_vec_free(&cuts[a]);
    return inside;
}

/* Zone cell nearest to a zone-local point (ties: first in cell order). */
static KlyIVec3 nearest_cell(const KlyWorld *w, const Zone *z, KlyDVec3 p) {
    KlyIVec3 c = local_cell(w, z->anchor, p);
    if (world_zone_at_cell(w, c) == z) return c;
    KlyIVec3 best = z->cells.data[0];
    double best_d = INFINITY;
    kly_vec_foreach(KlyIVec3, cell, &z->cells) {
        DBox b = cell_box(w, z, z->anchor, *cell, 0.0);
        double d = 0;
        for (int a = 0; a < 3; ++a) {
            double v = *dv_axis(&p, a), lo = *dv_axis(&b.min, a), hi = *dv_axis(&b.max, a);
            double e = v < lo ? lo - v : v > hi ? v - hi : 0;
            d += e * e;
        }
        if (d < best_d) {
            best_d = d;
            best = *cell;
        }
    }
    return best;
}

/* Clamps the box along axis a into [lo, hi], recording blocked faces. */
static void clamp_axis(DBox *box, int a, double lo, double hi, uint32_t *blocked) {
    double *mn = dv_axis(&box->min, a), *mx = dv_axis(&box->max, a);
    double size = *mx - *mn;
    if (size > hi - lo) {
        double mid = (lo + hi) * 0.5;
        *mn = mid - size * 0.5;
        *mx = mid + size * 0.5;
        *blocked |= KLY_FACE_BIT(2 * a) | KLY_FACE_BIT(2 * a + 1);
    } else if (*mn < lo) {
        *mn = lo;
        *mx = lo + size;
        *blocked |= KLY_FACE_BIT(2 * a);
    } else if (*mx > hi) {
        *mx = hi;
        *mn = hi - size;
        *blocked |= KLY_FACE_BIT(2 * a + 1);
    }
}

/* Allowed range on axis a along the run of zone cells through c (or only c). */
static void axis_range(const KlyWorld *w, const Zone *z, KlyIVec3 c, int a, bool run, double *lo, double *hi) {
    KlyIVec3 first = c, last = c;
    if (run) {
        for (;;) {
            KlyIVec3 n = first;
            *iv_axis(&n, a) -= 1;
            if (world_zone_at_cell(w, n) != z) break;
            first = n;
        }
        for (;;) {
            KlyIVec3 n = last;
            *iv_axis(&n, a) += 1;
            if (world_zone_at_cell(w, n) != z) break;
            last = n;
        }
    }
    DBox bf = cell_box(w, z, z->anchor, first, -1.0), bl = cell_box(w, z, z->anchor, last, -1.0);
    *lo = *dv_axis(&bf.min, a);
    *hi = *dv_axis(&bl.max, a);
}

static DBox to_dbox(KlyAabb b) { return (DBox){ kly_v3_to_dv3(b.min), kly_v3_to_dv3(b.max) }; }

KlyPlacementResult kly_world_zone_place(const KlyWorld *w, KlyZoneKey key, KlyAabb local_box) {
    KlyPlacementResult r = { 0 };
    r.box = local_box;
    Zone *z = world_zone(w, key);
    if (!z || !z->cells.len) return r;
    DBox box = to_dbox(local_box);
    if (box_in_limit(w, z, box)) {
        r.inside = true;
        return r;
    }
    KlyDVec3 centre = kly_dv3((box.min.x + box.max.x) * 0.5, (box.min.y + box.max.y) * 0.5,
                              (box.min.z + box.max.z) * 0.5);
    KlyIVec3 c = nearest_cell(w, z, centre);
    for (int pass = 0; pass < 2; ++pass) {
        DBox b = box;
        uint32_t blocked = 0;
        for (int a = 0; a < 3; ++a) {
            double lo, hi;
            axis_range(w, z, c, a, pass == 0, &lo, &hi);
            clamp_axis(&b, a, lo, hi, &blocked);
        }
        if (pass == 1 || box_in_limit(w, z, b)) {
            r.box = (KlyAabb){ kly_dv3_to_v3(b.min), kly_dv3_to_v3(b.max) };
            r.blocked = blocked;
            break;
        }
    }
    return r;
}

/* ---- following a point between zones ---- */

/* Re-resolves a reference after edits: merged zones resolve to their
 * survivor, implicit cells that got a zone resolve to it. */
static KlyZoneRef refresh_ref(KlyWorld *w, KlyZoneRef ref) {
    if (!ref.implicit) {
        Zone *z = world_zone(w, ref.key);
        if (z) return (KlyZoneRef){ w, z->anchor, z->key, false };
        return (KlyZoneRef){ 0 };
    }
    Zone *z = world_zone_at_cell(w, ref.anchor);
    return z ? (KlyZoneRef){ w, z->anchor, z->key, false } : ref;
}

bool kly_world_zone_follow(KlyWorld *w, KlyZoneRef current, KlyVec3 local, float hysteresis_m,
                           KlyZoneRef *out_zone, KlyVec3 *out_local) {
    KlyZoneRef cur = refresh_ref(w, current);
    if (cur.world) {
        KlyVec3 l = kly_dv3_to_v3(kly_dv3_add(kly_v3_to_dv3(local), kly_world_rebase_offset(w, current.anchor, cur.anchor)));
        Zone *z = cur.implicit ? NULL : world_zone(w, cur.key);
        if (point_in_ref(w, z, cur.anchor, kly_v3_to_dv3(l), KLY_MAX(hysteresis_m, 0.0f))) {
            *out_zone = cur;
            *out_local = l;
            return cur.key != current.key;
        }
    }
    KlyGlobalPos g = kly_world_zone_to_global(w, current.anchor, local);
    KlyZoneRef next = kly_world_zone_ref_at_cell(w, g.cell);
    *out_zone = next;
    *out_local = kly_dv3_to_v3(kly_dv3_add(kly_v3_to_dv3(local), kly_world_rebase_offset(w, current.anchor, next.anchor)));
    return next.key != current.key;
}

/* ---- tracker ---- */

void kly_zone_tracker_init(KlyZoneTracker *t, KlyWorld *w) {
    memset(t, 0, sizeof *t);
    t->world = w;
    t->hysteresis_m = KLY_ZONE_HYSTERESIS_M;
}

void kly_zone_tracker_fini(KlyZoneTracker *t) { kly_vec_free(&t->events); }

static void tracker_switch(KlyZoneTracker *t, KlyZoneRef next) {
    if (t->has_active) {
        if (t->active.key == next.key) {
            t->active = next;
            return;
        }
        kly_vec_push(&t->events, (KlyZoneEvent){ KLY_ZONE_EXITED, t->active });
    }
    kly_vec_push(&t->events, (KlyZoneEvent){ KLY_ZONE_ENTERED, next });
    t->active = next;
    t->has_active = true;
}

bool kly_zone_tracker_update(KlyZoneTracker *t, KlyGlobalPos focus) {
    if (t->explicit_mode) return false;
    KlyZoneKey before = t->has_active ? t->active.key : 0;
    bool had = t->has_active;
    if (!t->has_active) {
        KlyGlobalPos g = kly_world_pos_normalize(t->world, focus);
        tracker_switch(t, kly_world_zone_ref_at_cell(t->world, g.cell));
    } else {
        KlyVec3 local = kly_world_global_to_zone(t->world, t->active.anchor, focus);
        KlyZoneRef next;
        KlyVec3 unused;
        kly_world_zone_follow(t->world, t->active, local, t->hysteresis_m, &next, &unused);
        tracker_switch(t, next);
    }
    return !had || t->active.key != before;
}

void kly_zone_tracker_set(KlyZoneTracker *t, KlyZoneRef zone) {
    t->explicit_mode = true;
    tracker_switch(t, zone);
}

void kly_zone_tracker_release(KlyZoneTracker *t) { t->explicit_mode = false; }

uint32_t kly_zone_tracker_drain(KlyZoneTracker *t, KlyZoneEvent *out, uint32_t cap) {
    uint32_t n = KLY_MIN(cap, t->events.len);
    if (n) memcpy(out, t->events.data, n * sizeof *out);
    memmove(t->events.data, t->events.data + n, (t->events.len - n) * sizeof *out);
    t->events.len -= n;
    return n;
}

/* ---- dynamic entity membership ---- */

uint32_t kly_world_update_membership(KlyWorld *w, const KlyEntity *entities, KlyVec3 *local,
                                     uint32_t count, KlyIVec3 fallback_anchor) {
    KlyEcs *ecs = w->project->ecs;
    if (!ecs) return 0;
    uint32_t changed = 0;
    KlyId in_zone = KLY_ID(InZone);
    for (uint32_t i = 0; i < count; ++i) {
        KlyEntity e = entities[i];
        if (!kly_entity_alive(ecs, e)) continue;
        KlyEntity zone_e = kly_target(ecs, e, in_zone, 0);
        KlyZoneRef cur;
        if (zone_e) {
            cur = kly_world_zone_ref_of_entity(w, zone_e);
            if (!cur.world) continue; /* belongs to another world */
        } else {
            cur = (KlyZoneRef){ w, fallback_anchor, kly_zone_key(w->key, fallback_anchor), true };
        }
        KlyZoneRef next;
        KlyVec3 l;
        bool moved = kly_world_zone_follow(w, cur, local[i], KLY_ZONE_HYSTERESIS_M, &next, &l);
        if (!moved && zone_e) continue;
        KlyEntity ne = kly_world_zone_ensure_entity(w, next);
        if (ne) kly_add_id(ecs, e, kly_pair(in_zone, ne));
        local[i] = l;
        changed++;
    }
    return changed;
}
