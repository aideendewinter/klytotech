/* The neighbour graph: implicit spatial edges (26 directions, cached per
 * zone until the world's cell ownership changes), authored edges (overrides
 * and explicit edges) and reference-counted portal edges. */
#include "world_internal.h"

#include <stdlib.h>

void graph_zone_free(Zone *z) {
    kly_vec_free(&z->edges);
    kly_vec_free(&z->portal_edges);
}

static int key_cmp(const void *a, const void *b) {
    KlyZoneKey x = *(const KlyZoneKey *)a, y = *(const KlyZoneKey *)b;
    return x < y ? -1 : x > y;
}

/* Spatial neighbours of a set of cells, excluding `self`, sorted, unique. */
static void spatial_neighbours(const KlyWorld *w, const KlyIVec3 *cells, uint32_t n, const Zone *self,
                               KeyVec *out) {
    kly_vec_clear(out);
    for (uint32_t i = 0; i < n; ++i)
        for (int dz = -1; dz <= 1; ++dz)
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    if (!dx && !dy && !dz) continue;
                    Zone *o = world_zone_at_cell(w, kly_iv3(cells[i].x + dx, cells[i].y + dy, cells[i].z + dz));
                    if (o && o != self && (out->len == 0 || kly_vec_last(out) != o->key))
                        kly_vec_push(out, o->key);
                }
    world_sort(out->data, out->len, sizeof(KlyZoneKey), key_cmp);
    uint32_t u = 0;
    for (uint32_t i = 0; i < out->len; ++i)
        if (u == 0 || out->data[u - 1] != out->data[i]) out->data[u++] = out->data[i];
    out->len = u;
}

const KeyVec *world_zone_adjacency(KlyWorld *w, Zone *z) {
    if (z->adj_gen != w->topo_gen) {
        spatial_neighbours(w, z->cells.data, z->cells.len, z, &z->adj);
        z->adj_gen = w->topo_gen;
    }
    return &z->adj;
}

static bool sorted_has(const KeyVec *v, KlyZoneKey k) {
    return v->len && bsearch(&k, v->data, v->len, sizeof k, key_cmp) != NULL;
}

/* ---- effective edges ---- */

enum { CAND_SPATIAL, CAND_AUTHORED, CAND_PORTAL };

typedef struct Cand {
    KlyZoneKey to;
    KlyWorld *world;
    uint8_t kind, level;
} Cand;
typedef KlyVec(Cand) CandVec;

static int cand_cmp(const void *a, const void *b) {
    const Cand *x = a, *y = b;
    if (x->to != y->to) return x->to < y->to ? -1 : 1;
    return (int)x->kind - (int)y->kind;
}

/* Folds candidates per target: authored replaces spatial, portals raise. */
static void fold_candidates(CandVec *c, KlyZoneEdgeVec *out) {
    world_sort(c->data, c->len, sizeof(Cand), cand_cmp);
    for (uint32_t i = 0; i < c->len;) {
        uint32_t j = i;
        bool spatial = false, authored = false;
        uint8_t authored_level = 0, portal_level = 0, sources = 0;
        for (; j < c->len && c->data[j].to == c->data[i].to; ++j) {
            const Cand *x = &c->data[j];
            if (x->kind == CAND_SPATIAL) spatial = true;
            else if (x->kind == CAND_AUTHORED) {
                authored_level = authored ? KLY_MAX(authored_level, x->level) : x->level;
                authored = true;
            } else {
                portal_level = KLY_MAX(portal_level, x->level);
                sources |= KLY_EDGE_PORTAL;
            }
        }
        uint8_t level = spatial ? KLY_EDGE_FULL : KLY_EDGE_NONE;
        if (spatial) sources |= KLY_EDGE_SPATIAL;
        if (authored) {
            level = authored_level;
            sources |= spatial ? KLY_EDGE_OVERRIDE : KLY_EDGE_EXPLICIT;
        }
        level = KLY_MAX(level, portal_level);
        if (level != KLY_EDGE_NONE)
            kly_vec_push(out, (KlyZoneEdge){ c->data[i].to, c->data[i].world, level, sources });
        i = j;
    }
}

static void zone_edges(KlyWorld *w, Zone *z, KlyZoneEdgeVec *out) {
    const KlyProject *p = w->project;
    const KeyVec *adj = world_zone_adjacency(w, z);
    /* Streaming asks every tick: candidates live on the stack when they fit. */
    Cand local[64];
    uint32_t need = adj->len + z->edges.len + z->portal_edges.len;
    CandVec c = { need <= 64 ? local : KLY_NEW_ARRAY(Cand, need), 0, need };
    for (uint32_t i = 0; i < adj->len; ++i) c.data[c.len++] = (Cand){ adj->data[i], w, CAND_SPATIAL, KLY_EDGE_FULL };
    kly_vec_foreach(AuthoredEdge, e, &z->edges) {
        KlyWorld *tw;
        Zone *t = project_zone(p, e->to, &tw);
        if (t && t != z) c.data[c.len++] = (Cand){ t->key, tw, CAND_AUTHORED, e->level };
    }
    kly_vec_foreach(PortalEdge, e, &z->portal_edges) {
        KlyWorld *tw;
        Zone *t = project_zone(p, e->to, &tw);
        uint8_t level = e->refs[KLY_EDGE_FULL] ? KLY_EDGE_FULL : e->refs[KLY_EDGE_LOD] ? KLY_EDGE_LOD : KLY_EDGE_NONE;
        if (t && t != z) c.data[c.len++] = (Cand){ t->key, tw, CAND_PORTAL, level };
    }
    fold_candidates(&c, out);
    if (c.data != local) kly_free(c.data);
}

bool kly_project_zone_edges(KlyProject *p, KlyZoneKey from, KlyZoneEdgeVec *out) {
    kly_vec_clear(out);
    KlyWorld *w;
    Zone *z = project_zone(p, from, &w);
    if (!z) return false;
    zone_edges(w, z, out);
    return true;
}

void kly_zone_ref_edges(KlyZoneRef from, KlyZoneEdgeVec *out) {
    kly_vec_clear(out);
    if (!from.world) return;
    Zone *z = world_zone(from.world, from.key);
    if (z) {
        zone_edges(from.world, z, out);
        return;
    }
    /* An empty cell has at most 26 neighbours. */
    KlyZoneKey keys[26];
    KeyVec adj = { keys, 0, 26 };
    spatial_neighbours(from.world, &from.anchor, 1, NULL, &adj);
    for (uint32_t i = 0; i < adj.len; ++i)
        kly_vec_push(out, (KlyZoneEdge){ adj.data[i], from.world, KLY_EDGE_FULL, KLY_EDGE_SPATIAL });
}

KlyEdgeLevel kly_project_edge_level(KlyProject *p, KlyZoneKey from, KlyZoneKey to) {
    KlyZoneEdgeVec edges = { 0 };
    KlyEdgeLevel level = KLY_EDGE_NONE;
    KlyZoneKey t = kly_project_zone_resolve(p, to, NULL);
    if (kly_project_zone_edges(p, from, &edges))
        kly_vec_foreach(KlyZoneEdge, e, &edges) if (e->to == t) level = (KlyEdgeLevel)e->level;
    kly_vec_free(&edges);
    return level;
}

bool kly_project_zones_adjacent(KlyProject *p, KlyZoneKey a, KlyZoneKey b) {
    KlyWorld *wa, *wb;
    Zone *za = project_zone(p, a, &wa), *zb = project_zone(p, b, &wb);
    if (!za || !zb || wa != wb || za == zb) return false;
    return sorted_has(world_zone_adjacency(wa, za), zb->key);
}

/* ---- authored edges ---- */

static int32_t authored_find(const Zone *z, const KlyProject *p, KlyZoneKey resolved) {
    for (uint32_t i = 0; i < z->edges.len; ++i)
        if (kly_project_zone_resolve(p, z->edges.data[i].to, NULL) == resolved) return (int32_t)i;
    return -1;
}

static bool resolve_pair(KlyProject *p, KlyZoneKey from, KlyZoneKey to, KlyWorld **wf, Zone **zf,
                         KlyWorld **wt, Zone **zt) {
    *zf = project_zone(p, from, wf);
    *zt = project_zone(p, to, wt);
    if (!*zf || !*zt) {
        kly_log_error("graph: edge between unknown zones (%016llx -> %016llx)", (unsigned long long)from,
                      (unsigned long long)to);
        return false;
    }
    if (*zf == *zt) {
        kly_log_error("graph: a zone cannot have an edge to itself");
        return false;
    }
    return true;
}

static bool edge_set(KlyProject *p, KlyZoneKey from, KlyZoneKey to, KlyEdgeLevel level) {
    KlyWorld *wf, *wt;
    Zone *zf, *zt;
    if ((unsigned)level > KLY_EDGE_FULL || !resolve_pair(p, from, to, &wf, &zf, &wt, &zt)) return false;
    int32_t i = authored_find(zf, p, zt->key);
    bool spatial = wf == wt && sorted_has(world_zone_adjacency(wf, zf), zt->key);
    if (spatial && level == KLY_EDGE_FULL) {
        if (i >= 0) kly_vec_remove_at(&zf->edges, (uint32_t)i);
        return true;
    }
    AuthoredEdge e = { zt->key, kly_intern_c(wt->key), zt->anchor, (uint8_t)level };
    if (i >= 0) zf->edges.data[i] = e;
    else kly_vec_push(&zf->edges, e);
    return true;
}

/* The edge mutators take the reader lock exclusively, like the zone edits,
 * so job threads reading edges under kly_world_read_lock see none half
 * done. */
bool kly_project_edge_set(KlyProject *p, KlyZoneKey from, KlyZoneKey to, KlyEdgeLevel level) {
    world_write_begin(p);
    bool ok = edge_set(p, from, to, level);
    world_write_end(p);
    return ok;
}

bool kly_project_edge_set_symmetric(KlyProject *p, KlyZoneKey a, KlyZoneKey b, KlyEdgeLevel level) {
    world_write_begin(p);
    bool ok = edge_set(p, a, b, level) && edge_set(p, b, a, level);
    world_write_end(p);
    return ok;
}

bool kly_project_edge_clear(KlyProject *p, KlyZoneKey from, KlyZoneKey to) {
    KlyWorld *wf, *wt;
    Zone *zf, *zt;
    world_write_begin(p);
    bool ok = resolve_pair(p, from, to, &wf, &zf, &wt, &zt);
    int32_t i = ok ? authored_find(zf, p, zt->key) : -1;
    if (i >= 0) kly_vec_remove_at(&zf->edges, (uint32_t)i);
    world_write_end(p);
    return i >= 0;
}

/* ---- portal edges ---- */

/* A stored target may name a zone merged away since (an alias): compare
 * resolved keys, and store the survivor's key once found. */
static bool portal_edge_is(const KlyProject *p, PortalEdge *e, KlyZoneKey resolved) {
    if (e->to != resolved && kly_project_zone_resolve(p, e->to, NULL) != resolved) return false;
    e->to = resolved;
    return true;
}

static bool portal_add_one(KlyProject *p, KlyZoneKey from, KlyZoneKey to, KlyEdgeLevel level) {
    KlyWorld *wf, *wt;
    Zone *zf, *zt;
    if (!resolve_pair(p, from, to, &wf, &zf, &wt, &zt)) return false;
    kly_vec_foreach(PortalEdge, e, &zf->portal_edges) if (portal_edge_is(p, e, zt->key)) {
        e->refs[level]++;
        return true;
    }
    PortalEdge e = { zt->key, { 0 } };
    e.refs[level] = 1;
    kly_vec_push(&zf->portal_edges, e);
    return true;
}

static bool portal_remove_one(KlyProject *p, KlyZoneKey from, KlyZoneKey to, KlyEdgeLevel level) {
    KlyWorld *wf, *wt;
    Zone *zf, *zt;
    if (!resolve_pair(p, from, to, &wf, &zf, &wt, &zt)) return false;
    for (uint32_t i = 0; i < zf->portal_edges.len; ++i) {
        PortalEdge *e = &zf->portal_edges.data[i];
        if (e->refs[level] == 0 || !portal_edge_is(p, e, zt->key)) continue;
        e->refs[level]--;
        if (!e->refs[0] && !e->refs[1] && !e->refs[2]) kly_vec_remove_at(&zf->portal_edges, i);
        return true;
    }
    return false;
}

bool kly_project_portal_edge_add(KlyProject *p, KlyZoneKey from, KlyZoneKey to, KlyEdgeLevel level,
                                 bool bidirectional) {
    if ((unsigned)level > KLY_EDGE_FULL) return false;
    world_write_begin(p);
    bool ok = portal_add_one(p, from, to, level);
    if (ok && bidirectional && !portal_add_one(p, to, from, level)) {
        portal_remove_one(p, from, to, level);
        ok = false;
    }
    world_write_end(p);
    return ok;
}

bool kly_project_portal_edge_remove(KlyProject *p, KlyZoneKey from, KlyZoneKey to, KlyEdgeLevel level,
                                    bool bidirectional) {
    if ((unsigned)level > KLY_EDGE_FULL) return false;
    world_write_begin(p);
    bool ok = portal_remove_one(p, from, to, level);
    if (bidirectional) ok = portal_remove_one(p, to, from, level) && ok;
    world_write_end(p);
    return ok;
}

/* ---- merging ---- */

void graph_merge_edges(Zone *s, Zone *a) {
    for (uint32_t i = 0; i < s->edges.len;) {
        if (s->edges.data[i].to == a->key) kly_vec_remove_at(&s->edges, i);
        else i++;
    }
    kly_vec_foreach(AuthoredEdge, e, &a->edges) {
        if (e->to == s->key || e->to == a->key) continue;
        bool dup = false;
        kly_vec_foreach(AuthoredEdge, x, &s->edges) dup = dup || x->to == e->to;
        if (!dup) kly_vec_push(&s->edges, *e);
    }
    for (uint32_t i = 0; i < s->portal_edges.len;) {
        if (s->portal_edges.data[i].to == a->key) kly_vec_remove_at(&s->portal_edges, i);
        else i++;
    }
    kly_vec_foreach(PortalEdge, e, &a->portal_edges) {
        if (e->to == s->key) continue;
        PortalEdge *found = NULL;
        kly_vec_foreach(PortalEdge, x, &s->portal_edges) if (x->to == e->to) found = x;
        if (found)
            for (int l = 0; l < 3; ++l) found->refs[l] += e->refs[l];
        else kly_vec_push(&s->portal_edges, *e);
    }
}
