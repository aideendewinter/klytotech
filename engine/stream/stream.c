/* Streamer lifecycle, simulation inputs, hints and queries. */
#include "stream_internal.h"

#include <math.h>

/* ---- records ---- */

ZoneRec *stream_zone(const KlyStreamer *s, KlyZoneKey key) {
    uint64_t v;
    return kly_map_get(&s->zone_by_key, key, &v) ? (ZoneRec *)(uintptr_t)v : NULL;
}

ZoneRec *stream_zone_ensure(KlyStreamer *s, KlyZoneRef ref) {
    ZoneRec *z = stream_zone(s, ref.key);
    if (z) {
        /* An empty cell that got a zone with that anchor keeps the key (or a
         * zone went away and left an empty cell): what was known no longer holds. */
        if (z->ref.implicit != ref.implicit) z->content = CONTENT_UNKNOWN;
        z->ref = ref;
        return z;
    }
    z = KLY_NEW(ZoneRec);
    z->ref = ref;
    z->content = CONTENT_UNKNOWN;
    z->desired = KLY_TIER_UNLOADED;
    z->klass = CLASS_NONE;
    kly_map_set(&s->zone_by_key, ref.key, (uint64_t)(uintptr_t)z);
    kly_vec_push(&s->zones, z);
    return z;
}

static int zone_rec_cmp(const void *a, const void *b) {
    KlyZoneKey x = (*(ZoneRec *const *)a)->ref.key, y = (*(ZoneRec *const *)b)->ref.key;
    return x < y ? -1 : x > y;
}

void stream_zones_sorted(const KlyStreamer *s, ZoneRecVec *out) {
    kly_vec_clear(out);
    kly_vec_foreach(ZoneRec *, z, &s->zones) kly_vec_push(out, *z);
    if (out->len > 1) qsort(out->data, out->len, sizeof(ZoneRec *), zone_rec_cmp);
}

bool stream_zone_has_content(KlyStreamer *s, ZoneRec *z) {
    if (z->content == CONTENT_UNKNOWN) {
        if (z->ref.implicit || !z->ref.world) z->content = 0;
        else if (s->desc.loader.has_content) z->content = s->desc.loader.has_content(s->desc.loader.user, &z->ref) ? 1 : 0;
        else z->content = 1;
        /* Without a generate callback the read blob is the full content. */
        z->generated = s->desc.loader.generate && z->ref.world && !z->ref.implicit &&
                       kly_world_zone_generator(z->ref.world, z->ref.key).generated;
    }
    return z->content == 1;
}

bool stream_blob_resident(const ZoneRec *z) {
    return z->blob_state == BLOB_READ || z->blob_state == BLOB_GENERATING || z->blob_state == BLOB_GENERATED;
}

bool stream_blob_ready_for_full(const ZoneRec *z) {
    return z->generated ? z->blob_state == BLOB_GENERATED : z->blob_state == BLOB_READ;
}

KlyTier stream_resident_tier(const KlyStreamer *s, const ZoneRec *z) {
    if (z->content == 0) return stream_wanted(s, z) ? (KlyTier)z->desired : KLY_TIER_UNLOADED;
    if (z->inst) return z->desired == KLY_TIER_ACTIVE && stream_wanted(s, z) ? KLY_TIER_ACTIVE : KLY_TIER_FULL;
    for (uint32_t l = 0; z->ref.world && l <= kly_world_hlod_levels(z->ref.world); ++l) {
        NodeRec *n = stream_node(s, kly_hlod_key(z->ref.world, z->ref.anchor, l));
        if (n && n->state == NODE_RESIDENT) return KLY_TIER_LOD;
    }
    return stream_blob_resident(z) ? KLY_TIER_PREFETCH : KLY_TIER_UNLOADED;
}

/* ---- geometry ---- */

KlyDVec3 stream_view_camera(const KlyStreamView *v, KlyWorld *w) {
    return kly_world_pos_to_d(w, v->has_camera ? v->camera : v->focus);
}

double stream_zone_distance(KlyWorld *w, KlyZoneKey zone, KlyDVec3 p) {
    KlyIVec3 anchor = kly_world_zone_anchor(w, zone);
    KlyAabb b = kly_world_zone_bounds(w, zone, KLY_REGION_CORE);
    KlyDVec3 o = kly_world_cell_origin(w, anchor);
    double lo[3] = { o.x + b.min.x, o.y + b.min.y, o.z + b.min.z };
    double hi[3] = { o.x + b.max.x, o.y + b.max.y, o.z + b.max.z };
    double q[3] = { p.x, p.y, p.z }, d2 = 0;
    for (int a = 0; a < 3; ++a) {
        double e = q[a] < lo[a] ? lo[a] - q[a] : q[a] > hi[a] ? q[a] - hi[a] : 0;
        d2 += e * e;
    }
    return sqrt(d2);
}

/* ---- lifecycle ---- */

const KlyStreamDesc *kly_stream_desc(const KlyStreamer *s) { return &s->desc; }

KlyStreamer *kly_stream_create(const KlyStreamDesc *desc) {
    KLY_CHECK(desc && desc->project && desc->loader.read_zone);
    KlyStreamer *s = KLY_NEW(KlyStreamer);
    s->desc = *desc;
    KlyStreamDesc *d = &s->desc;
    if (!d->max_inflight) d->max_inflight = 4;
    if (d->prediction_s == 0) d->prediction_s = 2.0f;
    if (d->prediction_step_s <= 0) d->prediction_step_s = 0.25f;
    if (d->view_distance_m <= 0) d->view_distance_m = 2048.0f;
    if (d->hlod_error_m <= 0) d->hlod_error_m = 1.0;
    if (d->sse_threshold_px <= 0) d->sse_threshold_px = 2.0f;
    if (d->fade_s == 0) d->fade_s = 0.25f;
    s->project = d->project;
    s->next_hint = 1;
    kly_mutex_init(&s->lock);
    return s;
}

void kly_stream_destroy(KlyStreamer *s) {
    if (!s) return;
    kly_stream_wait_idle(s);
    stream_drain_completions(s);
    stream_release_all(s);
    kly_vec_foreach(ZoneRec *, z, &s->zones) kly_free(*z);
    kly_vec_free(&s->zones);
    kly_map_free(&s->zone_by_key);
    kly_vec_free(&s->wants);
    kly_vec_foreach(NodeRec *, n, &s->nodes) kly_free(*n);
    kly_vec_free(&s->nodes);
    kly_map_free(&s->node_by_id);
    kly_vec_free(&s->selected);
    kly_vec_free(&s->stale);
    kly_map_free(&s->stale_by_id);
    kly_vec_foreach(Hint, h, &s->hints) kly_vec_free(&h->zones);
    kly_vec_free(&s->hints);
    kly_vec_free(&s->views);
    kly_vec_free(&s->portal_zones);
    kly_vec_free(&s->done);
    kly_vec_free(&s->edges);
    StreamScratch *sc = &s->scratch;
    kly_vec_free(&sc->zones);
    kly_vec_free(&sc->nodes);
    kly_vec_free(&sc->ranked);
    kly_vec_free(&sc->full);
    kly_vec_free(&sc->prefetch);
    kly_map_free(&sc->hops);
    kly_map_free(&sc->cut_nodes);
    kly_map_free(&sc->cut_full);
    kly_map_free(&sc->unready);
    kly_map_free(&sc->unready_below);
    kly_vec_free(&sc->cut_keys);
    kly_vec_free(&sc->cut_out);
    kly_vec_free(&sc->cut_stack);
    kly_vec_free(&sc->cut_pairs);
    kly_vec_free(&sc->wants);
    kly_vec_free(&sc->done);
    kly_mutex_destroy(&s->lock);
    kly_free(s);
}

void kly_stream_wait_idle(KlyStreamer *s) {
    if (s->desc.jobs) kly_job_wait(s->desc.jobs, &s->counter);
}

/* ---- inputs ---- */

void kly_stream_set_view(KlyStreamer *s, uint32_t index, const KlyStreamView *view) {
    while (s->views.len <= index) *kly_vec_push_zero(&s->views) = (ViewSlot){ 0 };
    s->views.data[index].used = true;
    s->views.data[index].view = *view;
}

void kly_stream_clear_view(KlyStreamer *s, uint32_t index) {
    if (index < s->views.len) s->views.data[index].used = false;
}

void kly_stream_set_sse_threshold(KlyStreamer *s, float px) { s->desc.sse_threshold_px = px > 0 ? px : 2.0f; }

void kly_stream_set_portal_zones(KlyStreamer *s, const KlyZoneKey *zones, uint32_t count) {
    kly_vec_clear(&s->portal_zones);
    for (uint32_t i = 0; i < count; ++i) kly_vec_push(&s->portal_zones, zones[i]);
}

uint32_t kly_stream_portal_zones(const KlyStreamer *s, KlyZoneKey *out, uint32_t cap) {
    for (uint32_t i = 0; i < s->portal_zones.len && i < cap; ++i) out[i] = s->portal_zones.data[i];
    return s->portal_zones.len;
}

/* ---- hints ---- */

static int64_t hint_sub(const KlyStreamer *s, float deadline_s, KlyHintPriority prio) {
    /* Deadline in absolute simulation milliseconds; priority breaks ties. */
    int64_t ms = deadline_s > 0 ? (int64_t)llround((s->now + deadline_s) * 1000.0) : INT64_MAX / 8;
    return ms * 4 + (KLY_HINT_HIGH - (int)KLY_CLAMP((int)prio, (int)KLY_HINT_LOW, (int)KLY_HINT_HIGH));
}

static Hint *hint_new(KlyStreamer *s, KlyHintDesc desc) {
    Hint *h = kly_vec_push_zero(&s->hints);
    h->id = s->next_hint++;
    h->tier = desc.tier == KLY_TIER_UNLOADED ? KLY_TIER_FULL : desc.tier;
    if (h->tier == KLY_TIER_ACTIVE) h->tier = KLY_TIER_FULL;
    return h;
}

static void hint_add_zone(Hint *h, KlyZoneRef ref, int64_t sub) {
    kly_vec_foreach(HintZone, z, &h->zones) if (z->ref.key == ref.key) {
        z->sub = KLY_MIN(z->sub, sub);
        return;
    }
    kly_vec_push(&h->zones, (HintZone){ ref, sub });
}

/* Real zones whose core intersects the sphere. */
static void hint_add_sphere(Hint *h, KlyWorld *w, KlyGlobalPos centre, float radius, int64_t sub) {
    KlyDVec3 c = kly_world_pos_to_d(w, centre);
    double r = KLY_MAX(radius, 0.0f);
    KlyIVec3 lo = kly_world_cell_of(w, kly_dv3(c.x - r, c.y - r, c.z - r));
    KlyIVec3 hi = kly_world_cell_of(w, kly_dv3(c.x + r, c.y + r, c.z + r));
    for (int32_t x = lo.x; x <= hi.x; ++x)
        for (int32_t y = lo.y; y <= hi.y; ++y)
            for (int32_t z = lo.z; z <= hi.z; ++z) {
                KlyZoneRef ref = kly_world_zone_ref_at_cell(w, kly_iv3(x, y, z));
                if (ref.implicit) continue;
                if (stream_zone_distance(w, ref.key, c) <= r) hint_add_zone(h, ref, sub);
            }
}

KlyStreamHint kly_stream_hint_point(KlyStreamer *s, KlyWorld *w, KlyGlobalPos target, KlyHintDesc desc) {
    Hint *h = hint_new(s, desc);
    hint_add_sphere(h, w, target, desc.radius_m, hint_sub(s, desc.deadline_s, desc.priority));
    return h->id;
}

KlyStreamHint kly_stream_hint_zone_key(KlyStreamer *s, KlyZoneKey zone, KlyHintDesc desc) {
    KlyWorld *w;
    KlyZoneKey key = kly_project_zone_resolve(s->project, zone, &w);
    if (!key) return 0;
    Hint *h = hint_new(s, desc);
    hint_add_zone(h, kly_world_zone_ref(w, key), hint_sub(s, desc.deadline_s, desc.priority));
    return h->id;
}

KlyStreamHint kly_stream_hint_zone(KlyStreamer *s, const char *fqid, KlyHintDesc desc) {
    KlyStr wk;
    KlyIVec3 anchor;
    if (!fqid || !kly_zone_fqid_parse(kly_str(fqid), &wk, &anchor)) {
        kly_log_error("stream: bad zone ID in hint \"%s\"", fqid ? fqid : "");
        return 0;
    }
    char key[KLY_WORLD_KEY_MAX + 1];
    memcpy(key, wk.ptr, wk.len);
    key[wk.len] = 0;
    KlyWorld *w = kly_project_world(s->project, key);
    if (!w) return 0;
    KlyZoneKey zk = kly_world_zone_resolve(w, kly_zone_key(key, anchor));
    Hint *h = hint_new(s, desc);
    /* An unknown ID names an empty cell: an implicit zone, ready at once. */
    KlyZoneRef ref = zk ? kly_world_zone_ref(w, zk) : kly_world_zone_ref_at_cell(w, anchor);
    hint_add_zone(h, ref, hint_sub(s, desc.deadline_s, desc.priority));
    return h->id;
}

KlyStreamHint kly_stream_hint_path(KlyStreamer *s, KlyWorld *w, const KlyGlobalPos *points, const float *times,
                                   uint32_t count, KlyHintDesc desc) {
    Hint *h = hint_new(s, desc);
    for (uint32_t i = 0; i < count; ++i) {
        float t = times ? times[i] : desc.deadline_s;
        hint_add_sphere(h, w, points[i], desc.radius_m, hint_sub(s, t, desc.priority));
    }
    return h->id;
}

static const Hint *hint_find(const KlyStreamer *s, KlyStreamHint id) {
    kly_vec_foreach(Hint, h, &s->hints) if (h->id == id) return h;
    return NULL;
}

static bool zone_ready_for(const KlyStreamer *s, KlyZoneRef ref, KlyTier tier) {
    ZoneRec *z = stream_zone(s, ref.key);
    if (ref.implicit) return true;
    if (!z || z->content == CONTENT_UNKNOWN) return false;
    if (z->content == 0) return true;
    KlyTier have = stream_resident_tier(s, z);
    if (tier == KLY_TIER_PREFETCH) return stream_blob_resident(z) || z->inst;
    if (tier == KLY_TIER_LOD) return have >= KLY_TIER_LOD;
    return z->inst;
}

bool kly_stream_hint_ready(const KlyStreamer *s, KlyStreamHint id) {
    const Hint *h = hint_find(s, id);
    if (!h) return false;
    kly_vec_foreach(HintZone, z, &h->zones) if (!zone_ready_for(s, z->ref, h->tier)) return false;
    return true;
}

void kly_stream_hint_release(KlyStreamer *s, KlyStreamHint id) {
    for (uint32_t i = 0; i < s->hints.len; ++i)
        if (s->hints.data[i].id == id) {
            kly_vec_free(&s->hints.data[i].zones);
            kly_vec_remove_at(&s->hints, i);
            return;
        }
}

void kly_stream_hint_set_saved(KlyStreamer *s, KlyStreamHint id, bool saved) {
    kly_vec_foreach(Hint, h, &s->hints) if (h->id == id) h->unsaved = !saved;
}

/* ---- hints in saves ----
 * A hint is simulation input (a Full hint instantiates its zones), held by
 * game code across ticks, so saves carry them: id, tier and each zone (by
 * world key and zone key, with its deadline-derived priority, which is in
 * absolute simulation time). A load brings them back with their ids, so the
 * handles game code kept stay valid. */

#define HINTS_SAVE_VERSION 1u

void kly_stream_hints_write(const KlyStreamer *s, KlyBinWriter *w) {
    uint32_t n = 0;
    kly_vec_foreach(const Hint, h, &s->hints) n += !h->unsaved;
    kly_bin_varu(w, HINTS_SAVE_VERSION);
    kly_bin_varu(w, s->next_hint);
    kly_bin_varu(w, n);
    kly_vec_foreach(const Hint, h, &s->hints) {
        if (h->unsaved) continue;
        kly_bin_varu(w, h->id);
        kly_bin_varu(w, (uint64_t)h->tier);
        kly_bin_varu(w, h->zones.len);
        kly_vec_foreach(const HintZone, z, &h->zones) {
            kly_bin_str(w, z->ref.world ? kly_world_key(z->ref.world) : "");
            kly_bin_u64(w, z->ref.key);
            kly_bin_vari(w, z->ref.anchor.x);
            kly_bin_vari(w, z->ref.anchor.y);
            kly_bin_vari(w, z->ref.anchor.z);
            kly_bin_u8(w, z->ref.implicit);
            kly_bin_vari(w, z->sub);
        }
    }
}

bool kly_stream_hints_read(KlyStreamer *s, KlyBinReader *r) {
    if (kly_bin_read_varu(r) != HINTS_SAVE_VERSION) return false;
    uint64_t next = kly_bin_read_varu(r), n = kly_bin_read_varu(r);
    if (r->failed || n > kly_bin_remaining(r) || next > UINT32_MAX) return false;
    HintVec read = { 0 };
    uint64_t prev = 0;
    for (uint64_t i = 0; i < n && !r->failed; ++i) {
        Hint h = { 0 };
        uint64_t id = kly_bin_read_varu(r), tier = kly_bin_read_varu(r), nz = kly_bin_read_varu(r);
        /* ids grow in creation order and stay below the counter */
        if (!id || id <= prev || id >= next || tier >= KLY_TIER_COUNT || nz > kly_bin_remaining(r)) {
            r->failed = true;
            break;
        }
        prev = id;
        h.id = (KlyStreamHint)id, h.tier = (KlyTier)tier;
        for (uint64_t k = 0; k < nz && !r->failed; ++k) {
            KlyStr wk = kly_bin_read_str(r);
            HintZone z = { 0 };
            z.ref.key = kly_bin_read_u64(r);
            z.ref.anchor.x = (int32_t)kly_bin_read_vari(r);
            z.ref.anchor.y = (int32_t)kly_bin_read_vari(r);
            z.ref.anchor.z = (int32_t)kly_bin_read_vari(r);
            z.ref.implicit = kly_bin_read_u8(r) != 0;
            z.sub = kly_bin_read_vari(r);
            if (!s || r->failed) continue;
            char key[KLY_WORLD_KEY_MAX + 1] = { 0 };
            memcpy(key, wk.ptr, KLY_MIN(wk.len, (size_t)KLY_WORLD_KEY_MAX));
            z.ref.world = kly_project_world(s->project, key);
            if (z.ref.world) kly_vec_push(&h.zones, z); /* a world the project lost: that zone goes */
        }
        if (s) kly_vec_push(&read, h);
        else kly_vec_free(&h.zones);
    }
    bool ok = !r->failed;
    if (!ok || !s) {
        kly_vec_foreach(Hint, h, &read) kly_vec_free(&h->zones);
        kly_vec_free(&read);
        return ok;
    }
    /* the saved hints replace the running game's; unsaved ones (their
     * owners release and make them again) stay */
    uint32_t keep = 0;
    KlyStreamHint top = 0;
    for (uint32_t i = 0; i < s->hints.len; ++i) {
        Hint *h = &s->hints.data[i];
        if (!h->unsaved) {
            kly_vec_free(&h->zones);
            continue;
        }
        top = KLY_MAX(top, h->id);
        s->hints.data[keep++] = *h;
    }
    s->hints.len = keep;
    kly_vec_foreach(Hint, h, &read) kly_vec_push(&s->hints, *h);
    kly_vec_free(&read);
    s->next_hint = KLY_MAX((KlyStreamHint)next, top + 1);
    return true;
}

/* ---- tick ---- */

void kly_stream_tick(KlyStreamer *s, double sim_time_s) {
    s->now = sim_time_s;
    s->tick++;
    stream_drain_completions(s);
    stream_compute_desired(s);
    stream_apply_budgets(s);
    stream_select_hlod(s);
    stream_apply_residency(s);
    stream_schedule(s);
}

/* ---- queries ---- */

static KlyZoneFade zone_fade(const KlyStreamer *s, const ZoneRec *z) {
    KlyZoneFade f = { 0 };
    f.draw_full = z->inst;
    f.full_alpha = z->inst ? (s->desc.presentation ? z->full_alpha : 1.0f) : 0.0f;
    f.draw_lod = !z->inst || f.full_alpha < 1.0f;
    return f;
}

KlyZoneStreamState kly_stream_zone_state(const KlyStreamer *s, KlyZoneKey key) {
    KlyZoneStreamState st = { 0 };
    ZoneRec *z = stream_zone(s, key);
    if (!z) {
        st.fade.draw_lod = true;
        return st;
    }
    st.desired = stream_wanted(s, z) ? (KlyTier)z->desired : KLY_TIER_UNLOADED;
    st.resident = stream_resident_tier(s, z);
    st.has_content = z->content == 1;
    st.blob_resident = stream_blob_resident(z);
    st.instantiated = z->inst;
    st.loading = z->blob_state == BLOB_READING || z->blob_state == BLOB_GENERATING;
    st.fade = zone_fade(s, z);
    return st;
}

KlyTier kly_stream_zone_tier(const KlyStreamer *s, KlyZoneKey key) { return kly_stream_zone_state(s, key).desired; }

uint32_t kly_stream_desired(const KlyStreamer *s, KlyZoneKey *keys, KlyTier *tiers, uint32_t cap) {
    ZoneRecVec sorted = { 0 };
    stream_zones_sorted(s, &sorted);
    uint32_t n = 0;
    kly_vec_foreach(ZoneRec *, zp, &sorted) {
        const ZoneRec *z = *zp;
        if (!stream_wanted(s, z) || z->desired == KLY_TIER_UNLOADED) continue;
        if (n < cap) {
            if (keys) keys[n] = z->ref.key;
            if (tiers) tiers[n] = (KlyTier)z->desired;
        }
        n++;
    }
    kly_vec_free(&sorted);
    return n;
}

uint32_t kly_stream_hlod_selected(const KlyStreamer *s, KlyHlodKey *out, uint32_t cap) {
    uint32_t n = KLY_MIN(cap, s->selected.len);
    if (n) memcpy(out, s->selected.data, n * sizeof *out);
    return s->selected.len;
}

bool kly_stream_hlod_resident(const KlyStreamer *s, KlyHlodKey key) {
    NodeRec *n = stream_node(s, key);
    return n && n->state == NODE_RESIDENT;
}

float kly_stream_hlod_alpha(const KlyStreamer *s, KlyHlodKey key) {
    NodeRec *n = stream_node(s, key);
    if (!n || n->state != NODE_RESIDENT) return 0.0f;
    return s->desc.presentation ? n->alpha : 1.0f;
}

KlyStreamStats kly_stream_stats(const KlyStreamer *s) {
    KlyStreamStats st = s->stats;
    st.inflight = s->inflight;
    st.zone_inflight = s->zone_inflight;
    for (int t = 0; t < KLY_TIER_COUNT; ++t) st.bytes[t] = 0;
    st.desired_zones = st.resident_zones = st.hlod_nodes = 0;
    kly_vec_foreach(ZoneRec *, zp, &s->zones) {
        const ZoneRec *z = *zp;
        if (stream_wanted(s, z) && z->desired != KLY_TIER_UNLOADED) st.desired_zones++;
        if (z->inst) {
            st.bytes[KLY_TIER_FULL] += z->blob.size;
            st.resident_zones++;
        } else if (stream_blob_resident(z)) {
            st.bytes[KLY_TIER_PREFETCH] += z->blob.size;
            st.resident_zones++;
        }
    }
    kly_vec_foreach(NodeRec *, np, &s->nodes) if ((*np)->state == NODE_RESIDENT) {
        st.bytes[KLY_TIER_LOD] += (*np)->size;
        st.hlod_nodes++;
    }
    return st;
}

static int node_id_cmp(const void *a, const void *b) {
    uint64_t x = (*(NodeRec *const *)a)->id, y = (*(NodeRec *const *)b)->id;
    return x < y ? -1 : x > y;
}

uint64_t kly_stream_state_hash(const KlyStreamer *s) {
    ZoneRecVec sorted = { 0 };
    stream_zones_sorted(s, &sorted);
    uint64_t h = 0x5354524541ull;
    kly_vec_foreach(ZoneRec *, zp, &sorted) {
        const ZoneRec *z = *zp;
        uint64_t v = (uint64_t)(stream_wanted(s, z) ? z->desired : 0) | (uint64_t)stream_blob_resident(z) << 8 |
                     (uint64_t)z->inst << 9 | (uint64_t)(z->content == 1) << 10;
        h = kly_hash_combine(kly_hash_combine(h, z->ref.key), v);
    }
    kly_vec_free(&sorted);
    NodeRecVec nodes = { 0 };
    kly_vec_foreach(NodeRec *, n, &s->nodes) kly_vec_push(&nodes, *n);
    if (nodes.len > 1) qsort(nodes.data, nodes.len, sizeof(NodeRec *), node_id_cmp);
    kly_vec_foreach(NodeRec *, np, &nodes) {
        const NodeRec *n = *np;
        uint64_t v = (uint64_t)(n->want_tick == s->tick) | (uint64_t)n->selected << 1 |
                     (uint64_t)(n->state == NODE_RESIDENT) << 2;
        h = kly_hash_combine(kly_hash_combine(h, n->id), v);
    }
    kly_vec_free(&nodes);
    return h;
}
