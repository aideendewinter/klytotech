/* Projects, worlds and the zone/cell model: creation, cell edits with
 * connectivity checks, merges and aliases, zone entities. */
#include "world_internal.h"

#include <stdlib.h>

/* ---- sorted cell vectors ---- */

int world_cell_qsort_cmp(const void *a, const void *b) {
    return cell_cmp(*(const KlyIVec3 *)a, *(const KlyIVec3 *)b);
}

int32_t world_cells_find(const CellVec *cells, KlyIVec3 c) {
    uint32_t lo = 0, hi = cells->len;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        int r = cell_cmp(cells->data[mid], c);
        if (r == 0) return (int32_t)mid;
        if (r < 0) lo = mid + 1;
        else hi = mid;
    }
    return -1;
}

void world_cells_insert(CellVec *cells, KlyIVec3 c) {
    uint32_t lo = 0, hi = cells->len;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (cell_cmp(cells->data[mid], c) < 0) lo = mid + 1;
        else hi = mid;
    }
    if (lo < cells->len && cell_cmp(cells->data[lo], c) == 0) return;
    kly_vec_insert_at(cells, lo, c);
}

static const KlyIVec3 k_face_dirs[6] = {
    { -1, 0, 0 }, { 1, 0, 0 }, { 0, -1, 0 }, { 0, 1, 0 }, { 0, 0, -1 }, { 0, 0, 1 },
};

/* Are the cells in `set` (packed cell -> anything) face-connected? */
bool world_cells_connected(const KlyMap *set) {
    if (set->count <= 1) return true;
    KlyMap seen = { 0 };
    KlyVec(uint64_t) stack = { 0 };
    kly_vec_push(&stack, set->keys[0]);
    kly_map_set(&seen, set->keys[0], 1);
    while (stack.len) {
        KlyIVec3 c = cell_unpack(kly_vec_pop(&stack));
        for (int f = 0; f < 6; ++f) {
            KlyIVec3 n = kly_iv3_add(c, k_face_dirs[f]);
            if (!cell_in_range(n)) continue;
            uint64_t pk = cell_pack(n);
            if (kly_map_has(set, pk) && kly_map_set(&seen, pk, 1)) kly_vec_push(&stack, pk);
        }
    }
    bool ok = seen.count == set->count;
    kly_map_free(&seen);
    kly_vec_free(&stack);
    return ok;
}

/* ---- lookups ---- */

Zone *world_zone(const KlyWorld *w, KlyZoneKey key) {
    uint64_t v;
    if (kly_map_get(&w->by_key, key, &v)) return (Zone *)(uintptr_t)v;
    if (kly_map_get(&w->by_alias, key, &v)) return (Zone *)(uintptr_t)v;
    return NULL;
}

Zone *world_zone_at_cell(const KlyWorld *w, KlyIVec3 c) {
    if (!cell_in_range(c)) return NULL;
    uint64_t v;
    return kly_map_get(&w->cells, cell_pack(c), &v) ? (Zone *)(uintptr_t)v : NULL;
}

Zone *project_zone(const KlyProject *p, KlyZoneKey key, KlyWorld **out_world) {
    for (uint32_t i = 0; i < p->worlds.len; ++i) {
        Zone *z = world_zone(p->worlds.data[i], key);
        if (z) {
            if (out_world) *out_world = p->worlds.data[i];
            return z;
        }
    }
    if (out_world) *out_world = NULL;
    return NULL;
}

/* ---- the reader lock ---- */

/* Per thread: the project this thread is writing (and how deep), and how
 * many read locks it skipped because it holds the write. */
static _Thread_local const KlyProject *tls_writing;
static _Thread_local uint32_t tls_write_depth, tls_read_skips;

void world_write_begin(KlyProject *p) {
    if (tls_writing == p) {
        tls_write_depth++;
        return;
    }
    kly_mutex_lock(&p->lock.m);
    while (p->lock.writer || p->lock.readers) kly_cond_wait(&p->lock.c, &p->lock.m);
    p->lock.writer = true;
    kly_mutex_unlock(&p->lock.m);
    tls_writing = p;
    tls_write_depth = 1;
}

void world_write_end(KlyProject *p) {
    KLY_CHECK(tls_writing == p && tls_write_depth);
    if (--tls_write_depth) return;
    tls_writing = NULL;
    kly_mutex_lock(&p->lock.m);
    p->lock.writer = false;
    kly_cond_broadcast(&p->lock.c);
    kly_mutex_unlock(&p->lock.m);
}

void kly_project_write_lock(KlyProject *p) { world_write_begin(p); }
void kly_project_write_unlock(KlyProject *p) { world_write_end(p); }

void kly_world_read_lock(KlyWorld *w) {
    KlyProject *p = w->project;
    if (tls_writing == p) {
        tls_read_skips++;
        return;
    }
    kly_mutex_lock(&p->lock.m);
    while (p->lock.writer) kly_cond_wait(&p->lock.c, &p->lock.m);
    p->lock.readers++;
    kly_mutex_unlock(&p->lock.m);
}

void kly_world_read_unlock(KlyWorld *w) {
    KlyProject *p = w->project;
    if (tls_writing == p && tls_read_skips) {
        tls_read_skips--;
        return;
    }
    kly_mutex_lock(&p->lock.m);
    KLY_CHECK(p->lock.readers);
    if (--p->lock.readers == 0) kly_cond_broadcast(&p->lock.c);
    kly_mutex_unlock(&p->lock.m);
}

/* ---- project ---- */

KlyProject *kly_project_create(const KlyProjectDesc *desc) {
    KlyProject *p = KLY_NEW(KlyProject);
    kly_mutex_init(&p->lock.m);
    kly_cond_init(&p->lock.c);
    p->name = kly_strdup(desc && desc->name ? desc->name : "Untitled");
    p->version = kly_strdup(desc && desc->version ? desc->version : "0.1.0");
    p->ecs = desc ? desc->ecs : NULL;
    kly_kdl_init(&p->link_extras);
    kly_kdl_init(&p->extras);
    return p;
}

static void zone_free(Zone *z) {
    kly_free(z->display_name);
    kly_vec_free(&z->cells);
    kly_vec_free(&z->aliases);
    graph_zone_free(z);
    kly_vec_foreach(SectionText, s, &z->unknown_sections) {
        kly_free(s->name);
        kly_free(s->text);
    }
    kly_vec_free(&z->unknown_sections);
    kly_vec_free(&z->adj);
    kly_free(z);
}

static void world_free(KlyWorld *w) {
    kly_vec_foreach(Zone *, z, &w->zones) zone_free(*z);
    kly_vec_free(&w->zones);
    kly_map_free(&w->by_key);
    kly_map_free(&w->by_alias);
    kly_map_free(&w->cells);
    kly_map_free(&w->implicit);
    kly_kdl_free(&w->extras);
    kly_free(w->display_name);
    kly_free(w);
}

void kly_project_destroy(KlyProject *p) {
    if (!p) return;
    kly_vec_foreach(KlyWorld *, w, &p->worlds) world_free(*w);
    kly_vec_free(&p->worlds);
    kly_vec_foreach(char *, m, &p->modules) kly_free(*m);
    kly_vec_free(&p->modules);
    kly_vec_free(&p->pairs);
    kly_vec_free(&p->sections);
    kly_kdl_free(&p->link_extras);
    kly_kdl_free(&p->extras);
    kly_cond_destroy(&p->lock.c);
    kly_mutex_destroy(&p->lock.m);
    kly_free(p->name);
    kly_free(p->version);
    kly_free(p);
}

const char *kly_project_name(const KlyProject *p) { return p->name; }
void kly_project_set_name(KlyProject *p, const char *name) {
    kly_free(p->name);
    p->name = kly_strdup(name && name[0] ? name : "Untitled");
}
const char *kly_project_version(const KlyProject *p) { return p->version; }
void kly_project_set_version(KlyProject *p, const char *version) {
    kly_free(p->version);
    p->version = kly_strdup(version ? version : "0.1.0");
}
KlyEcs *kly_project_ecs(const KlyProject *p) { return p->ecs; }

void kly_project_add_module(KlyProject *p, const char *name) {
    kly_vec_foreach(char *, m, &p->modules) if (strcmp(*m, name) == 0) return;
    kly_vec_push(&p->modules, kly_strdup(name));
}
bool kly_project_remove_module(KlyProject *p, uint32_t i) {
    if (i >= p->modules.len) return false;
    kly_free(p->modules.data[i]);
    kly_vec_remove_at(&p->modules, i);
    return true;
}
bool kly_project_set_module(KlyProject *p, uint32_t i, const char *name) {
    if (i >= p->modules.len || !name || !name[0]) return false;
    for (uint32_t k = 0; k < p->modules.len; ++k)
        if (k != i && strcmp(p->modules.data[k], name) == 0) return false;
    kly_free(p->modules.data[i]);
    p->modules.data[i] = kly_strdup(name);
    return true;
}
bool kly_project_move_module(KlyProject *p, uint32_t from, uint32_t to) {
    if (from >= p->modules.len || to >= p->modules.len) return false;
    char *m = p->modules.data[from];
    kly_vec_remove_at(&p->modules, from);
    kly_vec_insert_at(&p->modules, to, m);
    return true;
}
uint32_t kly_project_module_count(const KlyProject *p) { return p->modules.len; }
const char *kly_project_module(const KlyProject *p, uint32_t i) {
    return i < p->modules.len ? p->modules.data[i] : NULL;
}

void kly_project_set_start_zone(KlyProject *p, KlyZoneKey zone) { p->start_zone = zone; }
void kly_project_set_content(KlyProject *p, KlyProjectContent c) { p->content = c; }
KlyProjectContent kly_project_content(const KlyProject *p) { return p->content; }

bool kly_project_set_streaming(KlyProject *p, const KlyProjectStreaming *s) {
    bool ok = s->prediction_s <= 30.0f && s->view_distance_m >= 0.0f && s->view_distance_m <= 1e6f &&
              (s->hlod_error_m == 0.0f || (s->hlod_error_m >= 0.01f && s->hlod_error_m <= 1000.0f)) &&
              (s->sse_threshold_px == 0.0f || (s->sse_threshold_px >= 0.1f && s->sse_threshold_px <= 100.0f)) &&
              s->fade_s <= 10.0f && s->max_inflight <= 64 && s->budget_full_mb <= (1u << 20) &&
              s->budget_prefetch_mb <= (1u << 20) && s->budget_lod_mb <= (1u << 20);
    /* NaN fails every comparison above but the negative-allowed ones */
    ok = ok && s->prediction_s == s->prediction_s && s->fade_s == s->fade_s;
    if (ok) p->streaming = *s;
    return ok;
}
KlyProjectStreaming kly_project_streaming(const KlyProject *p) { return p->streaming; }
KlyZoneKey kly_project_start_zone(const KlyProject *p) { return p->start_zone; }
void kly_project_set_player_character(KlyProject *p, uint64_t guid) { p->player_character = guid; }
uint64_t kly_project_player_character(const KlyProject *p) { return p->player_character; }
KlyKdlDoc *kly_project_extras(KlyProject *p) { return &p->extras; }

void kly_project_set_merge_hook(KlyProject *p, KlyZoneMergeFn fn, void *user) {
    p->merge_fn = fn;
    p->merge_user = user;
}

/* ---- worlds ---- */

bool kly_world_cell_size_valid(KlyIVec3 s) {
    const int32_t v[3] = { s.x, s.y, s.z };
    for (int i = 0; i < 3; ++i)
        if (v[i] < 1 || v[i] > 65536 || (v[i] & (v[i] - 1)) != 0) return false;
    return true;
}

static bool overlap_valid(KlyIVec3 cell, float ov) {
    int32_t smallest = KLY_MIN(cell.x, KLY_MIN(cell.y, cell.z));
    return ov >= 0.0f && ov <= (float)smallest * 0.5f;
}

KlyWorld *kly_project_world_create(KlyProject *p, const KlyWorldDesc *desc) {
    KlyStr key = kly_str(desc->key);
    if (!kly_world_key_valid(key)) {
        kly_log_error("world: invalid world key \"%s\"", desc->key ? desc->key : "");
        return NULL;
    }
    if (kly_project_world(p, desc->key)) {
        kly_log_error("world: duplicate world key \"%s\"", desc->key);
        return NULL;
    }
    KlyIVec3 cell = desc->cell_size;
    if (cell.x == 0 && cell.y == 0 && cell.z == 0) cell = kly_iv3(128, 64, 128);
    if (!kly_world_cell_size_valid(cell)) {
        kly_log_error("world %s: cell size %d x %d x %d must be powers of two", desc->key, cell.x,
                      cell.y, cell.z);
        return NULL;
    }
    float ov = desc->overlap_m == 0.0f ? 16.0f : desc->overlap_m < 0.0f ? 0.0f : desc->overlap_m;
    if (!overlap_valid(cell, ov)) {
        kly_log_error("world %s: overlap %g m must be within [0, half the smallest cell side]",
                      desc->key, (double)ov);
        return NULL;
    }
    uint32_t levels = desc->hlod_levels ? desc->hlod_levels : 4;
    if (levels > 16) {
        kly_log_error("world %s: at most 16 HLOD levels", desc->key);
        return NULL;
    }
    KlyWorld *w = KLY_NEW(KlyWorld);
    w->project = p;
    memcpy(w->key, key.ptr, key.len);
    w->display_name = kly_strdup(desc->display_name ? desc->display_name : desc->key);
    w->cell_size = cell;
    w->overlap = ov;
    w->seed = desc->seed;
    w->hlod_levels = levels;
    kly_kdl_init(&w->extras);
    if (p->ecs) {
        w->entity = kly_entity_new(p->ecs);
        kly_entity_set_guid(p->ecs, w->entity, kly_world_guid(w->key));
        kly_entity_set_name(p->ecs, w->entity, w->key);
    }
    kly_vec_push(&p->worlds, w);
    return w;
}

KlyWorld *kly_project_world_detach(KlyProject *p, const char *key) {
    KlyWorld *w = kly_project_world(p, key);
    if (!w) return NULL;
    world_write_begin(p);
    kly_project_unpair_world(p, key);
    /* Edges of other worlds' zones into this one (authored and portal). */
    kly_vec_foreach(KlyWorld *, ow, &p->worlds) {
        if (*ow == w) continue;
        kly_vec_foreach(Zone *, zp, &(*ow)->zones) {
            Zone *z = *zp;
            for (uint32_t i = 0; i < z->edges.len;) {
                if (strcmp(z->edges.data[i].to_world, w->key) == 0) kly_vec_remove_at(&z->edges, i);
                else i++;
            }
            for (uint32_t i = 0; i < z->portal_edges.len;) {
                KlyWorld *tw = NULL;
                if (project_zone(p, z->portal_edges.data[i].to, &tw) && tw == w) kly_vec_remove_at(&z->portal_edges, i);
                else i++;
            }
        }
    }
    if (p->start_zone) {
        KlyWorld *sw = NULL;
        if (project_zone(p, p->start_zone, &sw) && sw == w) p->start_zone = 0;
    }
    for (uint32_t i = 0; i < p->worlds.len; ++i)
        if (p->worlds.data[i] == w) {
            kly_vec_remove_at(&p->worlds, i);
            break;
        }
    if (p->ecs) {
        kly_vec_foreach(Zone *, zp, &w->zones) {
            if ((*zp)->entity && kly_entity_alive(p->ecs, (*zp)->entity)) kly_entity_delete(p->ecs, (*zp)->entity);
            (*zp)->entity = KLY_ENTITY_NULL;
        }
        for (uint32_t i = 0; i < w->implicit.count; ++i) {
            KlyEntity ie = kly_entity_by_guid(p->ecs, w->implicit.keys[i]);
            if (ie) kly_entity_delete(p->ecs, ie);
        }
        kly_map_clear(&w->implicit);
        if (w->entity && kly_entity_alive(p->ecs, w->entity)) kly_entity_delete(p->ecs, w->entity);
        w->entity = KLY_ENTITY_NULL;
    }
    world_write_end(p);
    return w;
}

bool kly_project_world_attach(KlyProject *p, KlyWorld *w, uint32_t index) {
    if (!w || w->project != p || kly_project_world(p, w->key)) return false;
    world_write_begin(p);
    if (index > p->worlds.len) index = p->worlds.len;
    kly_vec_insert_at(&p->worlds, index, w);
    if (p->ecs) {
        w->entity = kly_entity_new(p->ecs);
        kly_entity_set_guid(p->ecs, w->entity, kly_world_guid(w->key));
        kly_entity_set_name(p->ecs, w->entity, w->key);
        kly_vec_foreach(Zone *, zp, &w->zones) (*zp)->entity = world_make_zone_entity(w, (*zp)->key);
    }
    w->topo_gen++;
    world_write_end(p);
    return true;
}

void kly_world_destroy_detached(KlyWorld *w) {
    if (!w) return;
    kly_vec_foreach(KlyWorld *, ow, &w->project->worlds) KLY_CHECK(*ow != w);
    world_free(w);
}

bool kly_project_world_remove(KlyProject *p, const char *key) {
    KlyWorld *w = kly_project_world_detach(p, key);
    if (!w) return false;
    world_free(w);
    return true;
}

bool kly_project_world_move(KlyProject *p, const char *key, uint32_t index) {
    KlyWorld *w = kly_project_world(p, key);
    if (!w || index >= p->worlds.len) return false;
    for (uint32_t i = 0; i < p->worlds.len; ++i)
        if (p->worlds.data[i] == w) {
            kly_vec_remove_at(&p->worlds, i);
            break;
        }
    kly_vec_insert_at(&p->worlds, index, w);
    return true;
}

KlyWorld *kly_project_world(const KlyProject *p, const char *key) {
    if (!key) return NULL;
    kly_vec_foreach(KlyWorld *, w, &p->worlds) if (strcmp((*w)->key, key) == 0) return *w;
    return NULL;
}
uint32_t kly_project_world_count(const KlyProject *p) { return p->worlds.len; }
KlyWorld *kly_project_world_at(const KlyProject *p, uint32_t i) {
    return i < p->worlds.len ? p->worlds.data[i] : NULL;
}

KlyProject *kly_world_project(const KlyWorld *w) { return w->project; }
const char *kly_world_key(const KlyWorld *w) { return w->key; }
const char *kly_world_display_name(const KlyWorld *w) { return w->display_name; }
void kly_world_set_display_name(KlyWorld *w, const char *name) {
    kly_free(w->display_name);
    w->display_name = kly_strdup(name ? name : w->key);
}
KlyIVec3 kly_world_cell_size(const KlyWorld *w) { return w->cell_size; }
float kly_world_overlap(const KlyWorld *w) { return w->overlap; }
uint64_t kly_world_seed(const KlyWorld *w) { return w->seed; }
uint32_t kly_world_hlod_levels(const KlyWorld *w) { return w->hlod_levels; }
KlyEntity kly_world_entity(const KlyWorld *w) { return w->entity; }
KlyKdlDoc *kly_world_extras(KlyWorld *w) { return &w->extras; }

bool kly_world_set_seed(KlyWorld *w, uint64_t seed) {
    world_write_begin(w->project);
    w->seed = seed;
    world_write_end(w->project);
    return true;
}

bool kly_world_set_cell_size(KlyWorld *w, KlyIVec3 size) {
    if (!kly_world_cell_size_valid(size) || !overlap_valid(size, w->overlap)) return false;
    world_write_begin(w->project);
    w->cell_size = size;
    w->topo_gen++;
    world_write_end(w->project);
    return true;
}

bool kly_world_set_overlap(KlyWorld *w, float overlap_m) {
    if (!(overlap_m == overlap_m) || !overlap_valid(w->cell_size, overlap_m)) return false;
    world_write_begin(w->project);
    w->overlap = overlap_m;
    world_write_end(w->project);
    return true;
}

bool kly_world_set_hlod_levels(KlyWorld *w, uint32_t levels) {
    if (levels < 1 || levels > 16) return false;
    world_write_begin(w->project);
    w->hlod_levels = levels;
    world_write_end(w->project);
    return true;
}

/* Rebuilds a doc's top-level nodes into a fresh arena (an edit replacing a
 * node over and over doesn't grow the old one). */
void kdl_set_top_node(KlyKdlDoc *doc, const char *name, const KlyKdlNode *node, const char *const *after, uint32_t after_count) {
    KlyKdlDoc fresh;
    kly_kdl_init(&fresh);
    /* where it goes: its old place, else after the last `after` node, else first */
    int32_t at = -1, i = 0, last_after = -1;
    kly_kdl_foreach_child(&doc->root, c) {
        if (at < 0 && strcmp(c->name, name) == 0) at = i;
        for (uint32_t k = 0; k < after_count; ++k)
            if (strcmp(c->name, after[k]) == 0) last_after = i;
        i++;
    }
    int32_t insert = at >= 0 ? at : last_after + 1;
    i = 0;
    bool placed = false;
    kly_kdl_foreach_child(&doc->root, c) {
        if (i == insert && node && !placed) {
            kdl_copy_node(&fresh, NULL, node);
            placed = true;
        }
        if (strcmp(c->name, name) != 0) kdl_copy_node(&fresh, NULL, c);
        i++;
    }
    if (node && !placed) kdl_copy_node(&fresh, NULL, node);
    kly_kdl_free(doc);
    *doc = fresh;
}

void kly_world_extras_set(KlyWorld *w, const char *name, const KlyKdlNode *node, const char *const *after, uint32_t after_count) {
    world_write_begin(w->project);
    kdl_set_top_node(&w->extras, name, node, after, after_count);
    world_write_end(w->project);
}

void kly_project_extras_set(KlyProject *p, const char *name, const KlyKdlNode *node) {
    kdl_set_top_node(&p->extras, name, node, NULL, 0);
}

/* ---- pairs ---- */

bool kly_project_pair_worlds(KlyProject *p, const char *a, const char *b, bool mirror_lod) {
    KlyWorld *wa = kly_project_world(p, a), *wb = kly_project_world(p, b);
    if (!wa || !wb || wa == wb) {
        kly_log_error("world pair %s/%s: both worlds must exist and differ", a ? a : "", b ? b : "");
        return false;
    }
    if (!kly_iv3_eq(wa->cell_size, wb->cell_size)) {
        kly_log_error("world pair %s/%s: paired worlds must share a cell size", a, b);
        return false;
    }
    if (kly_project_world_partner(p, wa, NULL) || kly_project_world_partner(p, wb, NULL)) {
        kly_log_error("world pair %s/%s: a world can only have one partner", a, b);
        return false;
    }
    kly_vec_push(&p->pairs, (PairRec){ kly_intern_c(wa->key), kly_intern_c(wb->key), mirror_lod });
    return true;
}
bool kly_project_unpair_world(KlyProject *p, const char *key) {
    for (uint32_t i = 0; i < p->pairs.len; ++i)
        if (strcmp(p->pairs.data[i].a, key) == 0 || strcmp(p->pairs.data[i].b, key) == 0) {
            kly_vec_remove_at(&p->pairs, i);
            return true;
        }
    return false;
}
uint32_t kly_project_pair_count(const KlyProject *p) { return p->pairs.len; }
KlyWorldPair kly_project_pair(const KlyProject *p, uint32_t i) {
    PairRec r = p->pairs.data[i];
    return (KlyWorldPair){ r.a, r.b, r.mirror_lod };
}
KlyWorld *kly_project_world_partner(const KlyProject *p, const KlyWorld *w, bool *mirror_lod) {
    kly_vec_foreach(PairRec, r, &p->pairs) {
        const char *other = NULL;
        if (strcmp(r->a, w->key) == 0) other = r->b;
        else if (strcmp(r->b, w->key) == 0) other = r->a;
        if (other) {
            if (mirror_lod) *mirror_lod = r->mirror_lod;
            return kly_project_world(p, other);
        }
    }
    return NULL;
}

/* ---- zone entities ---- */

KlyEntity world_make_zone_entity(KlyWorld *w, KlyZoneKey key) {
    KlyEcs *ecs = w->project->ecs;
    if (!ecs) return KLY_ENTITY_NULL;
    KlyEntity e = kly_entity_by_guid(ecs, key);
    if (e) return e;
    e = kly_entity_new(ecs);
    kly_entity_set_guid(ecs, e, key);
    if (w->entity) kly_add_id(ecs, e, kly_pair(KLY_ID(InWorld), w->entity));
    return e;
}

/* ---- zones ---- */

bool world_key_reserved(const KlyWorld *w, KlyZoneKey key) {
    return kly_map_has(&w->by_key, key) || kly_map_has(&w->by_alias, key);
}

/* Validates cells to claim: in range, unique, unowned. Fills set. */
bool world_claim_check(const KlyWorld *w, const KlyIVec3 *cells, uint32_t count, KlyMap *set) {
    for (uint32_t i = 0; i < count; ++i) {
        KlyIVec3 c = cells[i];
        if (!cell_in_range(c)) {
            kly_log_error("world %s: cell (%d, %d, %d) is out of range", w->key, c.x, c.y, c.z);
            return false;
        }
        if (world_zone_at_cell(w, c)) {
            kly_log_error("world %s: cell (%d, %d, %d) already belongs to a zone", w->key, c.x, c.y, c.z);
            return false;
        }
        if (!kly_map_set(set, cell_pack(c), 1)) {
            kly_log_error("world %s: cell (%d, %d, %d) listed twice", w->key, c.x, c.y, c.z);
            return false;
        }
    }
    return true;
}

Zone *world_zone_new(KlyWorld *w, KlyIVec3 anchor, const KlyIVec3 *cells, uint32_t count, const char *name) {
    Zone *z = KLY_NEW(Zone);
    for (uint32_t i = 0; i < count; ++i) kly_vec_push(&z->cells, cells[i]);
    world_sort(z->cells.data, z->cells.len, sizeof(KlyIVec3), world_cell_qsort_cmp);
    z->anchor = anchor;
    z->key = kly_zone_key(w->key, z->anchor);
    char id[KLY_ZONE_ID_MAX];
    kly_zone_id_format(z->anchor, id, sizeof id);
    z->display_name = kly_strdup(name && name[0] ? name : id);
    for (uint32_t i = 0; i < z->cells.len; ++i)
        kly_map_set(&w->cells, cell_pack(z->cells.data[i]), (uint64_t)(uintptr_t)z);
    kly_map_set(&w->by_key, z->key, (uint64_t)(uintptr_t)z);
    kly_map_remove(&w->implicit, z->key);
    z->entity = world_make_zone_entity(w, z->key);
    kly_vec_push(&w->zones, z);
    w->topo_gen++;
    return z;
}

static bool zone_create_unlocked(KlyWorld *w, const KlyIVec3 *cells, uint32_t count, const char *name,
                                 KlyZoneKey *out_key) {
    if (count == 0) {
        kly_log_error("world %s: a zone needs at least one cell", w->key);
        return false;
    }
    KlyMap set = { 0 };
    bool ok = world_claim_check(w, cells, count, &set);
    if (ok && !world_cells_connected(&set)) {
        kly_log_error("world %s: zone cells must be face-connected", w->key);
        ok = false;
    }
    kly_map_free(&set);
    if (!ok) return false;
    KlyIVec3 anchor = cells[0];
    for (uint32_t i = 1; i < count; ++i)
        if (cell_cmp(cells[i], anchor) < 0) anchor = cells[i];
    if (world_key_reserved(w, kly_zone_key(w->key, anchor))) {
        char id[KLY_ZONE_ID_MAX];
        kly_zone_id_format(anchor, id, sizeof id);
        kly_log_error("world %s: location ID %s is already used by a zone or alias", w->key, id);
        return false;
    }
    Zone *z = world_zone_new(w, anchor, cells, count, name);
    if (out_key) *out_key = z->key;
    return true;
}

bool kly_world_zone_create(KlyWorld *w, const KlyIVec3 *cells, uint32_t count, const char *name,
                           KlyZoneKey *out_key) {
    world_write_begin(w->project);
    bool r = zone_create_unlocked(w, cells, count, name, out_key);
    world_write_end(w->project);
    return r;
}

static void zone_unlink(KlyWorld *w, Zone *z) {
    kly_vec_foreach(KlyIVec3, c, &z->cells) kly_map_remove(&w->cells, cell_pack(*c));
    kly_vec_foreach(KlyIVec3, a, &z->aliases) kly_map_remove(&w->by_alias, kly_zone_key(w->key, *a));
    kly_map_remove(&w->by_key, z->key);
    for (uint32_t i = 0; i < w->zones.len; ++i)
        if (w->zones.data[i] == z) {
            kly_vec_remove_at(&w->zones, i);
            break;
        }
    w->topo_gen++;
}

static bool zone_destroy_unlocked(KlyWorld *w, KlyZoneKey key) {
    Zone *z = world_zone(w, key);
    if (!z) return false;
    zone_unlink(w, z);
    if (w->project->ecs && z->entity) kly_entity_delete(w->project->ecs, z->entity);
    zone_free(z);
    return true;
}

bool kly_world_zone_destroy(KlyWorld *w, KlyZoneKey key) {
    world_write_begin(w->project);
    bool r = zone_destroy_unlocked(w, key);
    world_write_end(w->project);
    return r;
}

static bool zone_add_cells_unlocked(KlyWorld *w, KlyZoneKey key, const KlyIVec3 *cells, uint32_t count) {
    Zone *z = world_zone(w, key);
    if (!z) return false;
    KlyMap set = { 0 };
    bool ok = world_claim_check(w, cells, count, &set);
    if (ok) {
        kly_vec_foreach(KlyIVec3, c, &z->cells) kly_map_set(&set, cell_pack(*c), 1);
        if (!world_cells_connected(&set)) {
            kly_log_error("world %s: added cells must keep the zone face-connected", w->key);
            ok = false;
        }
    }
    kly_map_free(&set);
    if (!ok) return false;
    for (uint32_t i = 0; i < count; ++i) {
        world_cells_insert(&z->cells, cells[i]);
        kly_map_set(&w->cells, cell_pack(cells[i]), (uint64_t)(uintptr_t)z);
    }
    w->topo_gen++;
    return true;
}

bool kly_world_zone_add_cells(KlyWorld *w, KlyZoneKey key, const KlyIVec3 *cells, uint32_t count) {
    world_write_begin(w->project);
    bool r = zone_add_cells_unlocked(w, key, cells, count);
    world_write_end(w->project);
    return r;
}

static bool zone_remove_cells_unlocked(KlyWorld *w, KlyZoneKey key, const KlyIVec3 *cells, uint32_t count) {
    Zone *z = world_zone(w, key);
    if (!z) return false;
    KlyMap set = { 0 };
    kly_vec_foreach(KlyIVec3, c, &z->cells) kly_map_set(&set, cell_pack(*c), 1);
    bool ok = true;
    for (uint32_t i = 0; i < count && ok; ++i) {
        if (!cell_in_range(cells[i]) || !kly_map_remove(&set, cell_pack(cells[i]))) {
            kly_log_error("world %s: cell (%d, %d, %d) is not in the zone", w->key, cells[i].x,
                          cells[i].y, cells[i].z);
            ok = false;
        }
    }
    if (ok && set.count == 0) {
        kly_log_error("world %s: removing every cell would leave an empty zone (destroy it instead)",
                      w->key);
        ok = false;
    }
    if (ok && !world_cells_connected(&set)) {
        kly_log_error("world %s: removing these cells would split the zone", w->key);
        ok = false;
    }
    kly_map_free(&set);
    if (!ok) return false;
    for (uint32_t i = 0; i < count; ++i) {
        int32_t idx = world_cells_find(&z->cells, cells[i]);
        kly_vec_remove_at(&z->cells, (uint32_t)idx);
        kly_map_remove(&w->cells, cell_pack(cells[i]));
    }
    /* The anchor (and so the ID and origin) stays even if its cell went;
     * the key stays in by_key, which keeps that location ID reserved. */
    w->topo_gen++;
    return true;
}

bool kly_world_zone_remove_cells(KlyWorld *w, KlyZoneKey key, const KlyIVec3 *cells, uint32_t count) {
    world_write_begin(w->project);
    bool r = zone_remove_cells_unlocked(w, key, cells, count);
    world_write_end(w->project);
    return r;
}

static bool zones_share_face(const KlyWorld *w, const Zone *a, const Zone *b) {
    kly_vec_foreach(KlyIVec3, c, &a->cells) {
        for (int f = 0; f < 6; ++f)
            if (world_zone_at_cell(w, kly_iv3_add(*c, k_face_dirs[f])) == b) return true;
    }
    return false;
}

/* Moves every (InZone, absorbed) entity to (InZone, survivor). */
static void merge_members(KlyEcs *ecs, KlyEntity from, KlyEntity to) {
    KlyQueryDesc qd = { 0 };
    qd.terms[0] = (KlyTerm){ kly_pair(KLY_ID(InZone), from), KLY_ACCESS_NONE, KLY_OPER_AND };
    KlyQuery *q = kly_query_new(ecs, &qd);
    KlyVec(KlyEntity) members = { 0 };
    for (KlyIter it = kly_query_iter(ecs, q); kly_query_next(&it);)
        for (uint32_t i = 0; i < it.count; ++i) kly_vec_push(&members, it.entities[i]);
    kly_query_free(ecs, q);
    kly_vec_foreach(KlyEntity, e, &members) kly_add_id(ecs, *e, kly_pair(KLY_ID(InZone), to));
    kly_vec_free(&members);
}

static bool zone_merge_unlocked(KlyWorld *w, KlyZoneKey survivor_key, KlyZoneKey absorbed_key) {
    Zone *s = world_zone(w, survivor_key), *a = world_zone(w, absorbed_key);
    if (!s || !a || s == a) {
        kly_log_error("world %s: merge needs two different zones of this world", w->key);
        return false;
    }
    if (!zones_share_face(w, a, s)) {
        kly_log_error("world %s: merged zones must share a face", w->key);
        return false;
    }
    KlyProject *p = w->project;
    if (p->merge_fn) p->merge_fn(p->merge_user, w, s->key, a->key, kly_world_rebase_offset(w, a->anchor, s->anchor));
    if (p->ecs && a->entity && s->entity) {
        merge_members(p->ecs, a->entity, s->entity);
        kly_entity_delete(p->ecs, a->entity);
        a->entity = KLY_ENTITY_NULL;
    }
    kly_vec_foreach(KlyIVec3, c, &a->cells) {
        world_cells_insert(&s->cells, *c);
        kly_map_set(&w->cells, cell_pack(*c), (uint64_t)(uintptr_t)s);
    }
    kly_vec_clear(&a->cells);
    world_cells_insert(&s->aliases, a->anchor);
    kly_vec_foreach(KlyIVec3, al, &a->aliases) world_cells_insert(&s->aliases, *al);
    graph_merge_edges(s, a);
    kly_map_remove(&w->by_key, a->key);
    for (uint32_t i = 0; i < w->zones.len; ++i)
        if (w->zones.data[i] == a) {
            kly_vec_remove_at(&w->zones, i);
            break;
        }
    kly_map_set(&w->by_alias, a->key, (uint64_t)(uintptr_t)s);
    kly_vec_foreach(KlyIVec3, al, &a->aliases)
        kly_map_set(&w->by_alias, kly_zone_key(w->key, *al), (uint64_t)(uintptr_t)s);
    kly_vec_clear(&a->aliases);
    zone_free(a);
    w->topo_gen++;
    return true;
}

bool kly_world_zone_merge(KlyWorld *w, KlyZoneKey survivor_key, KlyZoneKey absorbed_key) {
    world_write_begin(w->project);
    bool r = zone_merge_unlocked(w, survivor_key, absorbed_key);
    world_write_end(w->project);
    return r;
}

static bool zone_split_unlocked(KlyWorld *w, KlyZoneKey key, const KlyIVec3 *cells, uint32_t count, const char *name,
                                KlyZoneKey *out_key) {
    Zone *z = world_zone(w, key);
    if (!z || !count) return false;
    KlyIVec3 anchor = cells[0];
    for (uint32_t i = 1; i < count; ++i)
        if (cell_cmp(cells[i], anchor) < 0) anchor = cells[i];
    /* An alias of this zone (a zone merged into it) may name the new zone
     * again; any other zone's ID or alias may not. */
    KlyZoneKey nk = kly_zone_key(w->key, anchor);
    int32_t alias = world_zone(w, nk) == z ? world_cells_find(&z->aliases, anchor) : -1;
    if (world_key_reserved(w, nk) && alias < 0) {
        char id[KLY_ZONE_ID_MAX];
        kly_zone_id_format(anchor, id, sizeof id);
        kly_log_error("world %s: the split-off cells would be named %s, which is already a zone's or an alias", w->key, id);
        return false;
    }
    if (!zone_remove_cells_unlocked(w, z->key, cells, count)) return false;
    if (alias >= 0) {
        kly_vec_remove_at(&z->aliases, (uint32_t)alias);
        kly_map_remove(&w->by_alias, nk);
    }
    if (zone_create_unlocked(w, cells, count, name, out_key)) return true;
    if (alias >= 0) {
        world_cells_insert(&z->aliases, anchor);
        kly_map_set(&w->by_alias, nk, (uint64_t)(uintptr_t)z);
    }
    zone_add_cells_unlocked(w, z->key, cells, count); /* put them back */
    return false;
}

bool kly_world_zone_split(KlyWorld *w, KlyZoneKey zone, const KlyIVec3 *cells, uint32_t count, const char *name,
                          KlyZoneKey *out_key) {
    world_write_begin(w->project);
    bool r = zone_split_unlocked(w, zone, cells, count, name, out_key);
    world_write_end(w->project);
    return r;
}

/* ---- zone snapshots ---- */

typedef struct ZoneSnap {
    Zone rec;                 /* owned copies; entity and adj unused */
    uint32_t index;           /* in the creation order */
} ZoneSnap;

struct KlyZoneSnapshot {
    KlyVec(ZoneSnap) zones;
};

static void zone_copy(Zone *dst, const Zone *src) {
    memset(dst, 0, sizeof *dst);
    dst->key = src->key;
    dst->anchor = src->anchor;
    dst->display_name = kly_strdup(src->display_name ? src->display_name : "");
    kly_vec_foreach(const KlyIVec3, c, &src->cells) kly_vec_push(&dst->cells, *c);
    kly_vec_foreach(const KlyIVec3, c, &src->aliases) kly_vec_push(&dst->aliases, *c);
    memcpy(dst->overlap, src->overlap, sizeof dst->overlap);
    dst->overlap_set = src->overlap_set;
    kly_vec_foreach(const AuthoredEdge, e, &src->edges) kly_vec_push(&dst->edges, *e);
    kly_vec_foreach(const PortalEdge, e, &src->portal_edges) kly_vec_push(&dst->portal_edges, *e);
    dst->generator = src->generator;
    kly_vec_foreach(const SectionText, t, &src->unknown_sections)
        kly_vec_push(&dst->unknown_sections, ((SectionText){ kly_strdup(t->name), kly_strdup(t->text) }));
}

/* The record's fields without the pointers to the zone (cells, aliases,
 * names, edges, sections), freed before a copy replaces them. */
static void zone_fields_free(Zone *z) {
    kly_free(z->display_name);
    kly_vec_free(&z->cells);
    kly_vec_free(&z->aliases);
    graph_zone_free(z);
    kly_vec_foreach(SectionText, t, &z->unknown_sections) {
        kly_free(t->name);
        kly_free(t->text);
    }
    kly_vec_free(&z->unknown_sections);
    kly_vec_free(&z->adj);
}

KlyZoneSnapshot *kly_world_zones_snapshot(KlyWorld *w, const KlyZoneKey *zones, uint32_t count) {
    KlyZoneSnapshot *s = KLY_NEW(KlyZoneSnapshot);
    for (uint32_t i = 0; i < count; ++i) {
        Zone *z = world_zone(w, zones[i]);
        if (!z) continue;
        bool dup = false;
        kly_vec_foreach(ZoneSnap, x, &s->zones) dup = dup || x->rec.key == z->key;
        if (dup) continue;
        ZoneSnap zs = { .index = 0 };
        zone_copy(&zs.rec, z);
        for (uint32_t k = 0; k < w->zones.len; ++k)
            if (w->zones.data[k] == z) zs.index = k;
        kly_vec_push(&s->zones, zs);
    }
    return s;
}

static int snap_index_cmp(const void *a, const void *b) {
    const ZoneSnap *x = *(const ZoneSnap *const *)a, *y = *(const ZoneSnap *const *)b;
    return x->index < y->index ? -1 : x->index > y->index;
}

void kly_world_zones_restore(KlyWorld *w, const KlyZoneSnapshot *s, const KlyZoneKey *drop, uint32_t drop_count) {
    world_write_begin(w->project);
    for (uint32_t i = 0; i < drop_count; ++i) {
        uint64_t v;
        if (!kly_map_get(&w->by_key, drop[i], &v)) continue;
        Zone *z = (Zone *)(uintptr_t)v;
        zone_unlink(w, z);
        if (w->project->ecs && z->entity) kly_entity_delete(w->project->ecs, z->entity);
        zone_free(z);
    }
    /* Take every snapshot zone out first (a restored alias may name a
     * zone of the snapshot), then put them back in creation order. */
    uint32_t n = s->zones.len;
    const ZoneSnap **order = kly_alloc(sizeof *order * (n ? n : 1));
    Zone **live = kly_alloc(sizeof *live * (n ? n : 1));
    for (uint32_t i = 0; i < n; ++i) {
        order[i] = &s->zones.data[i];
        uint64_t v;
        live[i] = kly_map_get(&w->by_key, order[i]->rec.key, &v) ? (Zone *)(uintptr_t)v : NULL;
        if (live[i]) zone_unlink(w, live[i]);
    }
    for (uint32_t i = 0; i < n; ++i) {
        const ZoneSnap *zs = order[i];
        Zone *z = NULL;
        for (uint32_t k = 0; k < n; ++k)
            if (live[k] && live[k]->key == zs->rec.key) z = live[k];
        if (!z) z = KLY_NEW(Zone);
        KlyEntity e = z->entity;
        zone_fields_free(z);
        zone_copy(z, &zs->rec);
        z->entity = e ? e : world_make_zone_entity(w, z->key);
        live[i] = z;
    }
    /* linked in creation order, each back at its index */
    world_sort((void *)order, n, sizeof *order, snap_index_cmp);
    for (uint32_t i = 0; i < n; ++i) {
        const ZoneSnap *zs = order[i];
        Zone *z = NULL;
        for (uint32_t k = 0; k < n; ++k)
            if (live[k]->key == zs->rec.key) z = live[k];
        kly_vec_foreach(KlyIVec3, c, &z->cells) kly_map_set(&w->cells, cell_pack(*c), (uint64_t)(uintptr_t)z);
        kly_vec_foreach(KlyIVec3, a, &z->aliases) kly_map_set(&w->by_alias, kly_zone_key(w->key, *a), (uint64_t)(uintptr_t)z);
        kly_map_set(&w->by_key, z->key, (uint64_t)(uintptr_t)z);
        kly_map_remove(&w->implicit, z->key);
        kly_vec_insert_at(&w->zones, KLY_MIN(zs->index, w->zones.len), z);
    }
    kly_free(order);
    kly_free(live);
    w->topo_gen++;
    world_write_end(w->project);
}

void kly_zone_snapshot_free(KlyZoneSnapshot *s) {
    if (!s) return;
    kly_vec_foreach(ZoneSnap, zs, &s->zones) zone_fields_free(&zs->rec);
    kly_vec_free(&s->zones);
    kly_free(s);
}

uint32_t kly_world_zone_count(const KlyWorld *w) { return w->zones.len; }
KlyZoneKey kly_world_zone_at(const KlyWorld *w, uint32_t i) {
    return i < w->zones.len ? w->zones.data[i]->key : 0;
}
bool kly_world_zone_exists(const KlyWorld *w, KlyZoneKey key) { return world_zone(w, key) != NULL; }
KlyZoneKey kly_world_zone_at_anchor(const KlyWorld *w, KlyIVec3 anchor) {
    Zone *z = world_zone(w, kly_zone_key(w->key, anchor));
    return z && kly_iv3_eq(z->anchor, anchor) ? z->key : 0;
}

KlyZoneKey kly_world_zone_resolve(const KlyWorld *w, KlyZoneKey key) {
    Zone *z = world_zone(w, key);
    return z ? z->key : 0;
}
KlyZoneKey kly_project_zone_resolve(const KlyProject *p, KlyZoneKey key, KlyWorld **out_world) {
    Zone *z = project_zone(p, key, out_world);
    return z ? z->key : 0;
}
KlyZoneKey kly_project_zone_find(const KlyProject *p, KlyStr fqid, KlyWorld **out_world) {
    KlyZoneKey key = kly_zone_key_parse(fqid);
    if (!key) {
        if (out_world) *out_world = NULL;
        return 0;
    }
    return kly_project_zone_resolve(p, key, out_world);
}
KlyZoneKey kly_world_zone_at_cell(const KlyWorld *w, KlyIVec3 cell) {
    Zone *z = world_zone_at_cell(w, cell);
    return z ? z->key : 0;
}

KlyIVec3 kly_world_zone_anchor(const KlyWorld *w, KlyZoneKey key) {
    Zone *z = world_zone(w, key);
    return z ? z->anchor : kly_iv3(0, 0, 0);
}
const char *kly_world_zone_display_name(const KlyWorld *w, KlyZoneKey key) {
    Zone *z = world_zone(w, key);
    return z ? z->display_name : NULL;
}
static bool zone_set_display_name_unlocked(KlyWorld *w, KlyZoneKey key, const char *name) {
    Zone *z = world_zone(w, key);
    if (!z) return false;
    char id[KLY_ZONE_ID_MAX];
    kly_zone_id_format(z->anchor, id, sizeof id);
    kly_free(z->display_name);
    z->display_name = kly_strdup(name && name[0] ? name : id);
    return true;
}

bool kly_world_zone_set_display_name(KlyWorld *w, KlyZoneKey key, const char *name) {
    world_write_begin(w->project);
    bool r = zone_set_display_name_unlocked(w, key, name);
    world_write_end(w->project);
    return r;
}
const KlyIVec3 *kly_world_zone_cells(const KlyWorld *w, KlyZoneKey key, uint32_t *count) {
    Zone *z = world_zone(w, key);
    if (count) *count = z ? z->cells.len : 0;
    return z ? z->cells.data : NULL;
}
const KlyIVec3 *kly_world_zone_aliases(const KlyWorld *w, KlyZoneKey key, uint32_t *count) {
    Zone *z = world_zone(w, key);
    if (count) *count = z ? z->aliases.len : 0;
    return z ? z->aliases.data : NULL;
}
void kly_world_zone_fqid(const KlyWorld *w, KlyZoneKey key, char *buf, size_t cap) {
    Zone *z = world_zone(w, key);
    if (!z) {
        if (cap) buf[0] = 0;
        return;
    }
    kly_zone_fqid_format(w->key, z->anchor, buf, cap);
}
KlyEntity kly_world_zone_entity(const KlyWorld *w, KlyZoneKey key) {
    Zone *z = world_zone(w, key);
    return z ? z->entity : KLY_ENTITY_NULL;
}

float kly_world_zone_overlap(const KlyWorld *w, KlyZoneKey key, KlyFace face) {
    Zone *z = world_zone(w, key);
    if (!z || (unsigned)face >= KLY_FACE_COUNT) return w->overlap;
    return (z->overlap_set & KLY_FACE_BIT(face)) ? z->overlap[face] : w->overlap;
}
bool kly_world_zone_overlap_overridden(const KlyWorld *w, KlyZoneKey key, KlyFace face) {
    Zone *z = world_zone(w, key);
    return z && (unsigned)face < KLY_FACE_COUNT && (z->overlap_set & KLY_FACE_BIT(face));
}
static bool zone_set_overlap_unlocked(KlyWorld *w, KlyZoneKey key, KlyFace face, float ov) {
    Zone *z = world_zone(w, key);
    if (!z || (unsigned)face >= KLY_FACE_COUNT) return false;
    if (ov < 0.0f) {
        z->overlap_set &= (uint8_t)~KLY_FACE_BIT(face);
        return true;
    }
    if (!overlap_valid(w->cell_size, ov)) {
        kly_log_error("world %s: overlap %g m must be within [0, half the smallest cell side]", w->key,
                      (double)ov);
        return false;
    }
    z->overlap[face] = ov;
    z->overlap_set |= (uint8_t)KLY_FACE_BIT(face);
    return true;
}

bool kly_world_zone_set_overlap(KlyWorld *w, KlyZoneKey key, KlyFace face, float ov) {
    world_write_begin(w->project);
    bool r = zone_set_overlap_unlocked(w, key, face, ov);
    world_write_end(w->project);
    return r;
}

KlyZoneGenerator kly_world_zone_generator(const KlyWorld *w, KlyZoneKey key) {
    Zone *z = world_zone(w, key);
    return z ? z->generator : (KlyZoneGenerator){ 0 };
}
static void zone_set_generator_unlocked(KlyWorld *w, KlyZoneKey key, KlyZoneGenerator gen) {
    Zone *z = world_zone(w, key);
    if (z) z->generator = gen;
}

void kly_world_zone_set_generator(KlyWorld *w, KlyZoneKey key, KlyZoneGenerator gen) {
    world_write_begin(w->project);
    zone_set_generator_unlocked(w, key, gen);
    world_write_end(w->project);
}
uint64_t kly_world_zone_seed(const KlyWorld *w, KlyZoneKey key) {
    Zone *z = world_zone(w, key);
    return kly_hash_combine(w->seed, z ? z->key : key);
}

/* ---- references ---- */

KlyZoneRef kly_world_zone_ref_at_cell(KlyWorld *w, KlyIVec3 cell) {
    Zone *z = world_zone_at_cell(w, cell);
    if (z) return (KlyZoneRef){ w, z->anchor, z->key, false };
    return (KlyZoneRef){ w, cell, kly_zone_key(w->key, cell), true };
}

KlyZoneRef kly_world_zone_ref(KlyWorld *w, KlyZoneKey key) {
    Zone *z = world_zone(w, key);
    if (!z) return (KlyZoneRef){ 0 };
    return (KlyZoneRef){ w, z->anchor, z->key, false };
}

KlyEntity kly_world_zone_ensure_entity(KlyWorld *w, KlyZoneRef ref) {
    if (!w->project->ecs || !ref.world) return KLY_ENTITY_NULL;
    if (!ref.implicit) return kly_world_zone_entity(w, ref.key);
    /* An implicit zone may have become real since the ref was taken. */
    Zone *z = world_zone(w, ref.key);
    if (z) return z->entity;
    /* Only recording a new implicit zone writes the tables (the main thread
     * reads them without the lock), so gameplay rarely waits on readers. */
    if (!kly_map_has(&w->implicit, ref.key)) {
        world_write_begin(w->project);
        kly_map_set(&w->implicit, ref.key, cell_pack(ref.anchor));
        world_write_end(w->project);
    }
    return world_make_zone_entity(w, ref.key);
}

KlyZoneRef kly_world_zone_ref_of_entity(KlyWorld *w, KlyEntity e) {
    KlyEcs *ecs = w->project->ecs;
    if (!ecs || !e) return (KlyZoneRef){ 0 };
    uint64_t guid = kly_entity_guid(ecs, e), packed;
    Zone *z = world_zone(w, guid);
    if (z) return (KlyZoneRef){ w, z->anchor, z->key, false };
    if (kly_map_get(&w->implicit, guid, &packed)) {
        KlyIVec3 c = cell_unpack(packed);
        return kly_world_zone_ref_at_cell(w, c);
    }
    return (KlyZoneRef){ 0 };
}
