/* Requests and residency: loader jobs, completion queue, applying changes at
 * tick boundaries in key order, priority scheduling, HLOD staleness and
 * presentation fades. */
#include "stream_internal.h"

#include <math.h>

/* ---- jobs ---- */

static void run_request(void *arg) {
    Request *r = arg;
    KlyStreamer *s = r->s;
    const KlyStreamLoader *L = &s->desc.loader;
    switch ((ReqKind)r->kind) {
    case REQ_READ: r->ok = L->read_zone(L->user, &r->zone, &r->blob); break;
    case REQ_GENERATE: r->ok = L->generate(L->user, &r->zone, &r->blob); break;
    case REQ_HLOD: r->ok = L->load_hlod && L->load_hlod(L->user, r->node, &r->handle, &r->size); break;
    case REQ_BAKE: r->ok = L->bake_hlod(L->user, r->node, r->seed); break;
    }
    kly_mutex_lock(&s->lock);
    kly_vec_push(&s->done, r);
    kly_mutex_unlock(&s->lock);
}

static bool zone_request(const Request *r) { return r->kind == REQ_READ || r->kind == REQ_GENERATE; }

static void submit(KlyStreamer *s, Request *r) {
    s->inflight++;
    s->zone_inflight += zone_request(r);
    r->s = s;
    if (!s->desc.jobs) {
        run_request(r);
        return;
    }
    KlyJobPriority prio = r->klass == CLASS_BAKE ? KLY_JOB_LOW : r->klass <= CLASS_FULL_NEIGHBOUR ? KLY_JOB_HIGH : KLY_JOB_NORMAL;
    kly_job_submit(s->desc.jobs, run_request, r, prio, &s->counter);
}

/* ---- completions ---- */

static int request_cmp(const void *a, const void *b) {
    const Request *x = *(Request *const *)a, *y = *(Request *const *)b;
    if (x->kind != y->kind) return x->kind < y->kind ? -1 : 1;
    return x->id < y->id ? -1 : x->id > y->id;
}

static void free_zone_blob(KlyStreamer *s, ZoneRec *z, KlyZoneBlob *blob) {
    if (s->desc.loader.free_blob && (blob->data || blob->size)) s->desc.loader.free_blob(s->desc.loader.user, &z->ref, blob);
    *blob = (KlyZoneBlob){ 0 };
}

static void unload_node(KlyStreamer *s, NodeRec *n) {
    if (s->desc.loader.unload_hlod) s->desc.loader.unload_hlod(s->desc.loader.user, n->key, n->handle);
    n->handle = NULL;
    n->size = 0;
    n->state = NODE_NONE;
}

static void stale_remove(KlyStreamer *s, uint64_t id) {
    if (!kly_map_remove(&s->stale_by_id, id)) return;
    for (uint32_t i = 0; i < s->stale.len; ++i)
        if (s->stale.data[i].id == id) {
            kly_vec_remove_at(&s->stale, i);
            return;
        }
}

static void apply_zone_completion(KlyStreamer *s, Request *r) {
    ZoneRec *z = stream_zone(s, r->id);
    KLY_CHECK(z);
    if (!r->ok) {
        kly_log_warn("stream: %s failed for zone %016llx", r->kind == REQ_READ ? "read" : "generate",
                     (unsigned long long)r->id);
        free_zone_blob(s, z, &r->blob);
        z->blob_state = BLOB_FAILED;
        return;
    }
    z->blob = r->blob;
    z->known_size = r->blob.size;
    z->blob_state = r->kind == REQ_READ ? BLOB_READ : BLOB_GENERATED;
}

static void apply_node_completion(KlyStreamer *s, Request *r) {
    NodeRec *n = stream_node(s, r->node);
    KLY_CHECK(n);
    if (r->kind == REQ_BAKE) {
        n->baking = false;
        /* An edit made while the bake ran may be missing from it. */
        bool again = n->restale;
        n->restale = false;
        if (r->ok) {
            if (!again) stale_remove(s, n->id);
            if (n->state == NODE_RESIDENT) unload_node(s, n); /* reload the fresh bake */
            else if (n->state == NODE_LOADING) n->reload = true;
        }
        return;
    }
    if (!r->ok) {
        n->state = NODE_FAILED;
        return;
    }
    n->state = NODE_RESIDENT;
    n->handle = r->handle;
    n->size = n->known_size = r->size;
    n->alpha = s->desc.presentation ? 0.0f : 1.0f;
    n->rendered = !s->desc.presentation;
    if (n->reload) {
        n->reload = false;
        unload_node(s, n);
    }
}

void stream_drain_completions(KlyStreamer *s) {
    RequestVec done = s->scratch.done;
    kly_vec_clear(&done);
    kly_mutex_lock(&s->lock);
    if (!s->done.len) {
        kly_mutex_unlock(&s->lock);
        return;
    }
    s->scratch.done = s->done; /* swap buffers: neither side reallocates once grown */
    s->done = done;
    done = s->scratch.done;
    kly_mutex_unlock(&s->lock);
    /* Applied in key order, never in the order the jobs finished. */
    if (done.len > 1) qsort(done.data, done.len, sizeof(Request *), request_cmp);
    kly_vec_foreach(Request *, rp, &done) {
        Request *r = *rp;
        s->inflight--;
        s->zone_inflight -= zone_request(r);
        if (r->kind == REQ_READ || r->kind == REQ_GENERATE) apply_zone_completion(s, r);
        else apply_node_completion(s, r);
        kly_free(r);
    }
    kly_vec_clear(&done);
    s->scratch.done = done;
}

/* ---- residency ---- */

static bool zone_needs_inst(const KlyStreamer *s, const ZoneRec *z) {
    return stream_wanted(s, z) && z->desired >= KLY_TIER_FULL && z->content == 1;
}

static bool zone_needs_blob(const KlyStreamer *s, const ZoneRec *z) {
    return stream_wanted(s, z) && z->content == 1 && (z->desired >= KLY_TIER_FULL || z->want_file);
}

static void apply_zone(KlyStreamer *s, ZoneRec *z) {
    const KlyStreamLoader *L = &s->desc.loader;
    bool need_inst = zone_needs_inst(s, z);
    if (z->inst && !need_inst) {
        if (L->uninstantiate) L->uninstantiate(L->user, &z->ref);
        z->inst = false;
        z->full_alpha = 0;
        s->stats.uninstantiations++;
        if (stream_wanted(s, z) && z->denied) s->stats.evictions++;
    }
    if (!z->inst && need_inst && stream_blob_ready_for_full(z)) {
        if (!L->instantiate || L->instantiate(L->user, &z->ref, &z->blob)) {
            z->inst = true;
            z->full_alpha = s->desc.presentation && s->desc.fade_s > 0 ? 0.0f : 1.0f;
            z->full_rendered = !s->desc.presentation;
            s->stats.instantiations++;
        } else {
            kly_log_warn("stream: instantiate failed for zone %016llx", (unsigned long long)z->ref.key);
            free_zone_blob(s, z, &z->blob);
            z->blob_state = BLOB_FAILED;
        }
    }
    bool resident = z->blob_state == BLOB_READ || z->blob_state == BLOB_GENERATED;
    if (resident && !z->inst && !zone_needs_blob(s, z)) {
        if (stream_wanted(s, z) && z->denied) s->stats.evictions++;
        free_zone_blob(s, z, &z->blob);
        z->blob_state = BLOB_NONE;
    }
}

static bool zone_disposable(const KlyStreamer *s, const ZoneRec *z) {
    return !stream_wanted(s, z) && !z->inst && (z->blob_state == BLOB_NONE || z->blob_state == BLOB_FAILED);
}

/* Presentation: a resident node that is no longer wanted stays until every
 * replacement overlapping it is ready: wanted nodes (ancestors or
 * descendants) resident, rendered once and faded in, and Full zones inside
 * it instantiated, rendered once and faded in. */
typedef struct Retire {
    KlyMap unready;           /* wanted, not ready */
    KlyMap unready_below;     /* ancestors of unready replacements */
} Retire;

static void mark_ancestors(KlyMap *m, KlyHlodKey k, bool self) {
    uint32_t max = kly_world_hlod_levels(k.world);
    if (self) kly_map_set(m, kly_hlod_id(k), 1);
    while (k.level < max) {
        k = kly_hlod_parent(k);
        kly_map_set(m, kly_hlod_id(k), 1);
    }
}

static void retire_init(KlyStreamer *s, Retire *rt) {
    rt->unready = s->scratch.unready;
    rt->unready_below = s->scratch.unready_below;
    kly_map_clear(&rt->unready);
    kly_map_clear(&rt->unready_below);
    if (!s->desc.presentation) return;
    kly_vec_foreach(ZoneRec *, zp, &s->wants) {
        const ZoneRec *z = *zp;
        bool shown = z->inst && z->full_rendered && z->full_alpha >= 1.0f;
        if (z->desired >= KLY_TIER_FULL && z->content == 1 && !shown)
            mark_ancestors(&rt->unready_below, kly_hlod_key(z->ref.world, z->ref.anchor, 0), true);
    }
    kly_vec_foreach(NodeRec *, np, &s->nodes) {
        NodeRec *n = *np;
        if (n->want_tick != s->tick || stream_node_ready(s, n)) continue;
        kly_map_set(&rt->unready, n->id, 1);
        mark_ancestors(&rt->unready_below, n->key, false);
    }
}

static bool retire_blocked(const KlyStreamer *s, const Retire *rt, const NodeRec *n) {
    if (!s->desc.presentation) return false;
    if (kly_map_has(&rt->unready_below, n->id)) return true;
    uint32_t max = kly_world_hlod_levels(n->key.world);
    for (KlyHlodKey k = n->key; k.level < max;) {
        k = kly_hlod_parent(k);
        if (kly_map_has(&rt->unready, kly_hlod_id(k))) return true;
    }
    return false;
}

static int node_rec_cmp(const void *a, const void *b) {
    uint64_t x = (*(NodeRec *const *)a)->id, y = (*(NodeRec *const *)b)->id;
    return x < y ? -1 : x > y;
}

static void apply_nodes(KlyStreamer *s) {
    Retire rt;
    retire_init(s, &rt);
    NodeRecVec sorted = s->scratch.nodes;
    kly_vec_clear(&sorted);
    kly_vec_foreach(NodeRec *, n, &s->nodes) kly_vec_push(&sorted, *n);
    if (sorted.len > 1) qsort(sorted.data, sorted.len, sizeof(NodeRec *), node_rec_cmp);
    kly_vec_clear(&s->nodes);
    kly_vec_foreach(NodeRec *, np, &sorted) {
        NodeRec *n = *np;
        bool wanted = n->want_tick == s->tick;
        if (n->state == NODE_RESIDENT && !wanted) {
            if (retire_blocked(s, &rt, n)) kly_vec_push(&s->selected, n->key); /* still drawn */
            else unload_node(s, n);
        }
        if (!wanted && (n->state == NODE_NONE || n->state == NODE_FAILED) && !n->baking) {
            kly_map_remove(&s->node_by_id, n->id);
            kly_free(n);
            continue;
        }
        kly_vec_push(&s->nodes, n);
    }
    s->scratch.nodes = sorted;
    stream_sort_selected(s);
    s->scratch.unready = rt.unready;
    s->scratch.unready_below = rt.unready_below;
}

void stream_apply_residency(KlyStreamer *s) {
    ZoneRecVec sorted = s->scratch.zones;
    stream_zones_sorted(s, &sorted);
    kly_vec_clear(&s->zones);
    kly_vec_foreach(ZoneRec *, zp, &sorted) {
        ZoneRec *z = *zp;
        apply_zone(s, z);
        if (zone_disposable(s, z)) {
            kly_map_remove(&s->zone_by_key, z->ref.key);
            kly_free(z);
            continue;
        }
        kly_vec_push(&s->zones, z);
    }
    s->scratch.zones = sorted;
    apply_nodes(s);
}

/* ---- scheduling ---- */


static int want_cmp(const void *a, const void *b) {
    const Want *x = a, *y = b;
    if (x->klass != y->klass) return x->klass < y->klass ? -1 : 1;
    if (x->sub != y->sub) return x->sub < y->sub ? -1 : 1;
    if (x->kind != y->kind) return x->kind < y->kind ? -1 : 1;
    return x->id < y->id ? -1 : x->id > y->id;
}

static void collect_zone_requests(KlyStreamer *s, WantVec *out) {
    kly_vec_foreach(ZoneRec *, zp, &s->wants) {
        ZoneRec *z = *zp;
        if (z->blob_state == BLOB_NONE && zone_needs_blob(s, z))
            kly_vec_push(out, (Want){ REQ_READ, z->klass, z->sub, z->ref.key, z, NULL });
        else if (z->blob_state == BLOB_READ && z->generated && zone_needs_inst(s, z) && s->desc.loader.generate)
            kly_vec_push(out, (Want){ REQ_GENERATE, z->klass, z->sub, z->ref.key, z, NULL });
    }
}

static void collect_node_requests(KlyStreamer *s, WantVec *out) {
    kly_vec_foreach(NodeRec *, np, &s->nodes) {
        NodeRec *n = *np;
        if (n->want_tick == s->tick && n->state == NODE_NONE && s->desc.loader.load_hlod) {
            int64_t sub = isfinite(n->dist) ? (int64_t)llround(n->dist * 100.0) : INT64_MAX / 8;
            kly_vec_push(out, (Want){ REQ_HLOD, CLASS_LOD, sub, n->id, NULL, n });
        }
    }
    if (!s->desc.loader.bake_hlod || !s->stale.len) return;
    /* Children before parents: only the lowest stale level bakes. */
    uint8_t level = UINT8_MAX;
    kly_vec_foreach(StaleNode, st, &s->stale) level = KLY_MIN(level, st->key.level);
    kly_vec_foreach(StaleNode, st, &s->stale) {
        if (st->key.level != level) continue;
        NodeRec *n = stream_node_ensure(s, st->key);
        if (!n->baking) kly_vec_push(out, (Want){ REQ_BAKE, CLASS_BAKE, 0, n->id, NULL, n });
    }
}

static void submit_want(KlyStreamer *s, const Want *w) {
    Request *r = KLY_NEW(Request);
    r->kind = w->kind;
    r->klass = w->klass;
    r->sub = w->sub;
    r->id = w->id;
    switch ((ReqKind)w->kind) {
    case REQ_READ:
        r->zone = w->zone->ref;
        w->zone->blob_state = BLOB_READING;
        s->stats.zone_reads++;
        break;
    case REQ_GENERATE:
        r->zone = w->zone->ref;
        r->blob = w->zone->blob;
        w->zone->blob = (KlyZoneBlob){ 0 };
        w->zone->blob_state = BLOB_GENERATING;
        s->stats.generates++;
        break;
    case REQ_HLOD:
        r->node = w->node->key;
        w->node->state = NODE_LOADING;
        s->stats.hlod_loads++;
        break;
    case REQ_BAKE:
        r->node = w->node->key;
        r->seed = kly_hash_combine(kly_world_seed(w->node->key.world), w->node->id);
        w->node->baking = true;
        s->stats.bakes++;
        break;
    }
    submit(s, r);
}

void stream_schedule(KlyStreamer *s) {
    WantVec wants = s->scratch.wants;
    kly_vec_clear(&wants);
    collect_zone_requests(s, &wants);
    collect_node_requests(s, &wants);
    if (wants.len > 1) qsort(wants.data, wants.len, sizeof(Want), want_cmp);
    kly_vec_foreach(Want, w, &wants) {
        if (s->inflight >= s->desc.max_inflight) break;
        submit_want(s, w);
    }
    s->scratch.wants = wants;
}

/* ---- staleness ---- */

void kly_stream_zone_changed(KlyStreamer *s, KlyWorld *w, KlyZoneKey key) {
    KlyZoneKey k = kly_world_zone_resolve(w, key);
    if (!k) return;
    ZoneRec *z = stream_zone(s, k);
    if (z) z->content = CONTENT_UNKNOWN;
    KlyIVec3 anchor = kly_world_zone_anchor(w, k);
    for (uint32_t l = 0; l <= kly_world_hlod_levels(w); ++l) {
        KlyHlodKey hk = kly_hlod_key(w, anchor, l);
        uint64_t id = kly_hlod_id(hk);
        if (kly_map_set(&s->stale_by_id, id, 1)) kly_vec_push(&s->stale, (StaleNode){ hk, id });
        NodeRec *n = stream_node(s, hk);
        if (n && n->baking) n->restale = true;
    }
}

bool kly_stream_hlod_stale(const KlyStreamer *s, KlyHlodKey node) {
    return node.world && kly_map_has(&s->stale_by_id, kly_hlod_id(node));
}

uint32_t kly_stream_stale_count(const KlyStreamer *s) { return s->stale.len; }

static int stale_cmp(const void *a, const void *b) {
    const StaleNode *x = a, *y = b;
    if (x->key.level != y->key.level) return x->key.level < y->key.level ? -1 : 1;
    return x->id < y->id ? -1 : x->id > y->id;
}

uint32_t kly_stream_stale_nodes(const KlyStreamer *s, KlyHlodKey *out, uint32_t cap) {
    KlyVec(StaleNode) sorted = { 0 };
    kly_vec_foreach(StaleNode, st, &s->stale) kly_vec_push(&sorted, *st);
    if (sorted.len > 1) qsort(sorted.data, sorted.len, sizeof(StaleNode), stale_cmp);
    for (uint32_t i = 0; i < sorted.len && i < cap; ++i) out[i] = sorted.data[i].key;
    uint32_t n = sorted.len;
    kly_vec_free(&sorted);
    return n;
}

/* ---- presentation ---- */

static void advance(float *alpha, bool *rendered, float step) {
    if (!*rendered) *rendered = true; /* shown for one frame; fade starts next */
    else if (*alpha < 1.0f) *alpha = KLY_MIN(1.0f, *alpha + step);
}

void kly_stream_present(KlyStreamer *s, float dt) {
    if (!s->desc.presentation) return;
    float step = s->desc.fade_s > 0 ? dt / s->desc.fade_s : 1.0f;
    kly_vec_foreach(ZoneRec *, zp, &s->zones) if ((*zp)->inst) advance(&(*zp)->full_alpha, &(*zp)->full_rendered, step);
    kly_vec_foreach(NodeRec *, np, &s->nodes) if ((*np)->state == NODE_RESIDENT) advance(&(*np)->alpha, &(*np)->rendered, step);
}

/* ---- shutdown ---- */

void stream_release_all(KlyStreamer *s) {
    ZoneRecVec sorted = { 0 };
    stream_zones_sorted(s, &sorted);
    kly_vec_foreach(ZoneRec *, zp, &sorted) {
        ZoneRec *z = *zp;
        if (z->inst && s->desc.loader.uninstantiate) s->desc.loader.uninstantiate(s->desc.loader.user, &z->ref);
        z->inst = false;
        free_zone_blob(s, z, &z->blob);
        z->blob_state = BLOB_NONE;
    }
    kly_vec_free(&sorted);
    kly_vec_foreach(NodeRec *, np, &s->nodes) if ((*np)->state == NODE_RESIDENT) unload_node(s, *np);
}
