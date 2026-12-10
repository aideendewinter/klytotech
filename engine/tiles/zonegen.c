/* Zone generator registry: lookup by world key and cell, deterministic inputs. */
#include "kly/thread.h"
#include "kly/zonegen.h"
#include "tiles/tiles_internal.h"

typedef struct GenEntry {
    KlyZoneGenId id;
    KlyZoneGenDesc desc;      /* name and world_key owned */
    uint32_t running;         /* calls of its functions in progress */
} GenEntry;

struct KlyZoneGenRegistry {
    KlyMutex lock;
    KlyCond idle;             /* a call ended */
    KlyVec(GenEntry) gens;    /* registration order */
    KlyZoneGenId next_id;
};

KlyZoneGenRegistry *kly_zone_gen_registry_create(void) {
    KlyZoneGenRegistry *r = KLY_NEW(KlyZoneGenRegistry);
    kly_mutex_init(&r->lock);
    kly_cond_init(&r->idle);
    r->next_id = 1;
    return r;
}

static void entry_free(GenEntry *e) {
    kly_free((char *)e->desc.name);
    kly_free((char *)e->desc.world_key);
}

void kly_zone_gen_registry_destroy(KlyZoneGenRegistry *r) {
    if (!r) return;
    kly_vec_foreach(GenEntry, e, &r->gens) entry_free(e);
    kly_vec_free(&r->gens);
    kly_cond_destroy(&r->idle);
    kly_mutex_destroy(&r->lock);
    kly_free(r);
}

KlyZoneGenId kly_zone_generator_register(KlyZoneGenRegistry *r, const KlyZoneGenDesc *desc) {
    if (!desc->generate || !desc->world_key) {
        kly_log_error("zone generator needs a world key and a generate function");
        return 0;
    }
    if (!desc->whole_world && kly_cell_box_empty(desc->region)) {
        kly_log_error("zone generator \"%s\": empty region", desc->name ? desc->name : "?");
        return 0;
    }
    GenEntry e = { 0 };
    e.desc = *desc;
    e.desc.name = kly_strdup(desc->name ? desc->name : "");
    e.desc.world_key = kly_strdup(desc->world_key);
    kly_mutex_lock(&r->lock);
    e.id = r->next_id++;
    kly_vec_push(&r->gens, e);
    kly_mutex_unlock(&r->lock);
    return e.id;
}

/* Waits for the generator's running calls to end: its code may be about
 * to be unloaded (a module reload), so none may still be inside it. */
bool kly_zone_generator_unregister(KlyZoneGenRegistry *r, KlyZoneGenId id) {
    bool found = false;
    kly_mutex_lock(&r->lock);
    for (uint32_t i = 0; i < r->gens.len; ++i) {
        if (r->gens.data[i].id != id) continue;
        if (r->gens.data[i].running) {
            kly_cond_wait(&r->idle, &r->lock);
            i = (uint32_t)-1; /* the list may have changed: look again */
            continue;
        }
        entry_free(&r->gens.data[i]);
        kly_vec_remove_at(&r->gens, i);
        found = true;
        break;
    }
    kly_mutex_unlock(&r->lock);
    return found;
}

static const GenEntry *find_entry(const KlyZoneGenRegistry *r, KlyZoneGenId id) {
    for (uint32_t i = 0; i < r->gens.len; ++i)
        if (r->gens.data[i].id == id) return &r->gens.data[i];
    return NULL;
}

/* Caller holds the lock. */
static KlyZoneGenId find_locked(const KlyZoneGenRegistry *r, const char *world_key, int32_t cx, int32_t cy,
                                int32_t cz) {
    KlyZoneGenId best = 0;
    uint64_t best_vol = UINT64_MAX;
    for (uint32_t i = 0; i < r->gens.len; ++i) {
        const GenEntry *e = &r->gens.data[i];
        if (strcmp(e->desc.world_key, world_key) != 0) continue;
        uint64_t vol = UINT64_MAX;
        if (!e->desc.whole_world) {
            if (!kly_cell_box_contains(e->desc.region, cx, cy, cz)) continue;
            vol = kly_cell_box_volume(e->desc.region);
        }
        /* smallest region wins; on a tie the later registration */
        if (vol <= best_vol) {
            best_vol = vol;
            best = e->id;
        }
    }
    return best;
}

KlyZoneGenId kly_zone_generator_find(const KlyZoneGenRegistry *r, const char *world_key, int32_t cx, int32_t cy,
                                     int32_t cz) {
    KlyZoneGenRegistry *mr = (KlyZoneGenRegistry *)r;
    kly_mutex_lock(&mr->lock);
    KlyZoneGenId best = find_locked(r, world_key, cx, cy, cz);
    kly_mutex_unlock(&mr->lock);
    return best;
}

const KlyZoneGenDesc *kly_zone_generator_desc(const KlyZoneGenRegistry *r, KlyZoneGenId id) {
    const GenEntry *e = find_entry(r, id);
    return e ? &e->desc : NULL;
}

bool kly_zone_generator_info(const KlyZoneGenRegistry *r, KlyZoneGenId id, char *name, size_t name_cap, uint32_t *version) {
    KlyZoneGenRegistry *mr = (KlyZoneGenRegistry *)r;
    kly_mutex_lock(&mr->lock);
    const GenEntry *e = find_entry(r, id);
    if (e && name && name_cap) snprintf(name, name_cap, "%s", e->desc.name);
    if (e && version) *version = e->desc.version;
    kly_mutex_unlock(&mr->lock);
    return e != NULL;
}

uint32_t kly_zone_generator_running(const KlyZoneGenRegistry *r) {
    KlyZoneGenRegistry *mr = (KlyZoneGenRegistry *)r;
    uint32_t n = 0;
    kly_mutex_lock(&mr->lock);
    kly_vec_foreach(GenEntry, e, &mr->gens) n += e->running;
    kly_mutex_unlock(&mr->lock);
    return n;
}

static bool run(const KlyZoneGenRegistry *r, const KlyZoneGenRequest *req, KlyZoneSink *out, KlyZoneGenId *used,
                bool coarse) {
    /* Lookup and copy under one lock: a generator unregistered in between
     * (another thread, a module reload) must not leave us a dangling entry.
     * The call is counted as running, so unregistering it (and unloading
     * its module) waits until the function has returned. */
    KlyZoneGenRegistry *mr = (KlyZoneGenRegistry *)r;
    kly_mutex_lock(&mr->lock);
    KlyZoneGenId id = find_locked(r, req->world_key, req->cell.x, req->cell.y, req->cell.z);
    GenEntry *e = id ? (GenEntry *)find_entry(r, id) : NULL;
    KlyZoneGenDesc d = e ? e->desc : (KlyZoneGenDesc){ 0 }; /* copy: the function runs unlocked */
    KlyZoneGenFn fn = coarse ? d.coarse : d.generate;
    if (e && fn) e->running++;
    kly_mutex_unlock(&mr->lock);
    if (used) *used = id;
    if (!id || !fn) return false;
    KlyZoneGenInput in = { 0 };
    in.world_key = req->world_key;
    in.world_seed = req->world_seed;
    in.zone_key = req->zone_key;
    in.seed = kly_wfc_zone_seed(req->world_seed, req->zone_key);
    in.cell = req->cell;
    in.tiles = req->tiles;
    in.seams = req->seams;
    in.params = req->params;
    in.version = d.version;
    bool ok = fn(&in, out, d.user);
    kly_mutex_lock(&mr->lock);
    e = (GenEntry *)find_entry(r, id); /* still there: unregistering waits for us */
    if (e) e->running--;
    kly_cond_broadcast(&mr->idle);
    kly_mutex_unlock(&mr->lock);
    return ok;
}

bool kly_zone_generate(const KlyZoneGenRegistry *r, const KlyZoneGenRequest *req, KlyZoneSink *out,
                       KlyZoneGenId *used) {
    return run(r, req, out, used, false);
}

bool kly_zone_generate_coarse(const KlyZoneGenRegistry *r, const KlyZoneGenRequest *req, KlyZoneSink *out,
                              KlyZoneGenId *used) {
    return run(r, req, out, used, true);
}

/* ---- sink ---- */

void kly_zone_sink_init(KlyZoneSink *s, KlyTileGrid *tiles) {
    memset(s, 0, sizeof *s);
    s->tiles = tiles;
}

void kly_zone_sink_free(KlyZoneSink *s) {
    kly_vec_foreach(KlyZoneSpawn, sp, &s->spawns) kly_free((char *)sp->type);
    kly_vec_free(&s->spawns);
    kly_free(s->coarse);
    memset(s, 0, sizeof *s);
}

void kly_zone_sink_spawn(KlyZoneSink *s, const KlyZoneSpawn *sp) {
    KlyZoneSpawn c = *sp;
    c.type = kly_strdup(sp->type ? sp->type : "");
    kly_vec_push(&s->spawns, c);
}

uint8_t *kly_zone_sink_coarse(KlyZoneSink *s, int32_t sx, int32_t sy, int32_t sz) {
    kly_free(s->coarse);
    s->coarse_size[0] = sx;
    s->coarse_size[1] = sy;
    s->coarse_size[2] = sz;
    s->coarse = (uint8_t *)kly_calloc((size_t)sx * (size_t)sy * (size_t)sz, 1);
    return s->coarse;
}
