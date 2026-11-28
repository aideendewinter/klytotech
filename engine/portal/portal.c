/* Portals: components, frame math, the link registry and its files, the
 * portal table (sync) and queries. Traversal is in portal_traverse.c,
 * streaming inputs in portal_stream.c. */
#include "portal_internal.h"

#include <math.h>
#include <stdlib.h>

KLY_COMPONENT_IMPL(KlyPortal, KLY_PORTAL_FIELDS)
KLY_COMPONENT_IMPL(KlyPortalTraveller, KLY_PORTAL_TRAVELLER_FIELDS)
KLY_TAG_IMPL(KlyAttachedTo)

void kly_portal_register(KlyEcs *ecs) {
    KlyId id = kly_component_lookup(ecs, "KlyPortal");
    if (id) {
        KlyPortal__kly_type = (KlyTypeId)id;
        KlyPortalTraveller__kly_type = (KlyTypeId)kly_component_lookup(ecs, "KlyPortalTraveller");
        KlyAttachedTo__kly_type = (KlyTypeId)kly_component_lookup(ecs, "KlyAttachedTo");
        return;
    }
    kly_register(ecs, KlyPortal);
    kly_register(ecs, KlyPortalTraveller);
    kly_register_flags(ecs, KlyAttachedTo, KLY_COMPONENT_EXCLUSIVE);
}

void kly_portal_traveller_reset(KlyEcs *ecs, KlyEntity e) {
    KlyPortalTraveller *t = kly_get_mut(ecs, e, KlyPortalTraveller);
    if (t) t->prev_world = 0;
}

/* ---- rigid transforms -------------------------------------------------------- */

KlyPortalXf kly_portal_xf_mul(KlyPortalXf a, KlyPortalXf b) {
    return (KlyPortalXf){ kly_quat_norm(kly_quat_mul(a.rot, b.rot)), kly_v3_add(kly_quat_rotate(a.rot, b.pos), a.pos) };
}

KlyPortalXf kly_portal_xf_inverse(KlyPortalXf x) {
    KlyQuat r = kly_quat_conj(x.rot);
    return (KlyPortalXf){ r, kly_v3_neg(kly_quat_rotate(r, x.pos)) };
}

KlyMat4 kly_portal_xf_matrix(KlyPortalXf x) { return kly_mat4_trs(x.pos, x.rot, kly_v3(1, 1, 1)); }

KlyPortalXf portal_xf_translate(KlyVec3 t) { return (KlyPortalXf){ kly_quat_identity(), t }; }

/* Rotation from orthonormal, right-handed columns (Shepperd's method). */
static KlyQuat quat_from_axes(KlyVec3 x, KlyVec3 y, KlyVec3 z) {
    float m00 = x.x, m10 = x.y, m20 = x.z, m01 = y.x, m11 = y.y, m21 = y.z, m02 = z.x, m12 = z.y, m22 = z.z;
    float tr = m00 + m11 + m22;
    KlyQuat q;
    if (tr > 0.0f) {
        float s = sqrtf(tr + 1.0f) * 2.0f;
        q = (KlyQuat){ (m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s, 0.25f * s };
    } else if (m00 > m11 && m00 > m22) {
        float s = sqrtf(1.0f + m00 - m11 - m22) * 2.0f;
        q = (KlyQuat){ 0.25f * s, (m01 + m10) / s, (m02 + m20) / s, (m21 - m12) / s };
    } else if (m11 > m22) {
        float s = sqrtf(1.0f + m11 - m00 - m22) * 2.0f;
        q = (KlyQuat){ (m01 + m10) / s, 0.25f * s, (m12 + m21) / s, (m02 - m20) / s };
    } else {
        float s = sqrtf(1.0f + m22 - m00 - m11) * 2.0f;
        q = (KlyQuat){ (m02 + m20) / s, (m12 + m21) / s, 0.25f * s, (m10 - m01) / s };
    }
    return kly_quat_norm(q);
}

KlyPortalFrame kly_portal_frame_from(KlyTransform t, const KlyPortalFace *f) {
    KlyVec3 s = t.scale;
    if (s.x == 0 && s.y == 0 && s.z == 0) s = kly_v3(1, 1, 1);
    KlyVec3 c = kly_v3_add(t.pos, kly_quat_rotate(t.rot, kly_v3_mul(s, f->center)));
    KlyVec3 r = kly_quat_rotate(t.rot, kly_v3_mul(s, f->right));
    KlyVec3 u = kly_quat_rotate(t.rot, kly_v3_mul(s, f->up));
    /* Normals transform by the inverse transpose. */
    KlyVec3 n = kly_quat_rotate(t.rot, kly_v3(f->normal.x / s.x, f->normal.y / s.y, f->normal.z / s.z));
    KlyVec3 z = kly_v3_neg(kly_v3_norm(n));
    KlyVec3 y = kly_v3_norm(kly_v3_sub(u, kly_v3_scale(z, kly_v3_dot(u, z))));
    KlyVec3 x = kly_v3_cross(y, z);
    KlyPortalFrame fr;
    fr.pose = (KlyPortalXf){ quat_from_axes(x, y, z), c };
    fr.half_extents = kly_v2(f->half_extents.x * kly_v3_len(r), f->half_extents.y * kly_v3_len(u));
    return fr;
}

KlyPortalXf kly_portal_link_xf(KlyPortalXf src, KlyPortalXf dst) {
    /* Exact half turn about +Y: (0, 1, 0, 0). */
    KlyPortalXf turn = { { 0.0f, 1.0f, 0.0f, 0.0f }, { 0, 0, 0 } };
    return kly_portal_xf_mul(dst, kly_portal_xf_mul(turn, kly_portal_xf_inverse(src)));
}

bool kly_portal_sweep(const KlyPortalFrame *f0, const KlyPortalFrame *f1, KlyVec3 p0, KlyVec3 p1, float *t) {
    KlyVec3 l0 = kly_portal_xf_point(kly_portal_xf_inverse(f0->pose), p0);
    KlyVec3 l1 = kly_portal_xf_point(kly_portal_xf_inverse(f1->pose), p1);
    /* Front = local -Z. From the front (or on the plane) to strictly behind. */
    if (!(l0.z <= 0.0f && l1.z > 0.0f)) return false;
    float f = -l0.z / (l1.z - l0.z);
    KlyVec3 at = kly_v3_lerp(l0, l1, f);
    float hx = f0->half_extents.x + (f1->half_extents.x - f0->half_extents.x) * f;
    float hy = f0->half_extents.y + (f1->half_extents.y - f0->half_extents.y) * f;
    if (fabsf(at.x) > hx || fabsf(at.y) > hy) return false;
    if (t) *t = f;
    return true;
}

/* ---- faces -------------------------------------------------------------------- */

KlyPortalFace kly_portal_face_from_cooked(const KlyCookedPortal *p) {
    KlyPortalFace f;
    f.center = kly_v3(p->center[0], p->center[1], p->center[2]);
    f.right = kly_v3(p->right[0], p->right[1], p->right[2]);
    f.up = kly_v3(p->up[0], p->up[1], p->up[2]);
    f.normal = kly_v3(p->plane[0], p->plane[1], p->plane[2]);
    f.half_extents = kly_v2(p->half_extents[0], p->half_extents[1]);
    return f;
}

static void store_face(KlyPortal *p, const KlyPortalFace *f) {
    KlyVec3 n = kly_v3_norm(f->normal);
    p->plane = kly_v4(n.x, n.y, n.z, -kly_v3_dot(n, f->center));
    p->center = f->center;
    p->right = f->right;
    p->up = f->up;
    p->half_extents = f->half_extents;
    p->face_ready = true;
}

static KlyPortalFace load_face(const KlyPortal *p) {
    return (KlyPortalFace){ p->center, p->right, p->up, kly_v3(p->plane.x, p->plane.y, p->plane.z), p->half_extents };
}

void kly_portal_set_face(KlyEcs *ecs, KlyEntity e, const KlyPortalFace *face) {
    KlyPortal *p = kly_ensure(ecs, e, KlyPortal);
    store_face(p, face);
}

bool kly_portal_resolve_face_assets(void *user, KlyAssetRef mesh, uint32_t face, KlyPortalFace *out) {
    KlyMappedFile mf;
    if (!user || !kly_assets_map(user, mesh, &mf)) return false;
    KlyModelView v;
    bool ok = kly_cooked_model_view(mf.data, mf.size, &v) && face < v.portal_count;
    if (ok) *out = kly_portal_face_from_cooked(&v.portals[face]);
    kly_cooked_unmap(&mf);
    return ok;
}

/* ---- zones ---------------------------------------------------------------------- */

KlyVec3 portal_rebase(KlyWorld *w, KlyIVec3 from, KlyIVec3 to) {
    if (kly_iv3_eq(from, to)) return kly_v3(0, 0, 0);
    return kly_dv3_to_v3(kly_world_rebase_offset(w, from, to));
}

void portal_zone_cache_reset(KlyPortalSystem *sys) {
    kly_vec_clear(&sys->zone_cache);
    kly_map_clear(&sys->zone_slot);
}

bool portal_zone_of(KlyPortalSystem *sys, KlyEntity zone_entity, KlyWorld **world, KlyZoneRef *ref) {
    if (!zone_entity) return false;
    uint64_t slot;
    uint32_t idx = kly_entity_index(zone_entity);
    if (kly_map_get(&sys->zone_slot, idx, &slot)) {
        ZoneCache *c = &sys->zone_cache.data[slot];
        if (!c->world) return false;
        *world = c->world;
        *ref = c->ref;
        return true;
    }
    ZoneCache c = { idx, NULL, { 0 } };
    for (uint32_t i = 0, n = kly_project_world_count(sys->project); i < n; ++i) {
        KlyWorld *w = kly_project_world_at(sys->project, i);
        KlyZoneRef r = kly_world_zone_ref_of_entity(w, zone_entity);
        if (r.world) {
            c.world = w;
            c.ref = r;
            break;
        }
    }
    kly_map_set(&sys->zone_slot, idx, sys->zone_cache.len);
    kly_vec_push(&sys->zone_cache, c);
    if (!c.world) return false;
    *world = c.world;
    *ref = c.ref;
    return true;
}

bool kly_portal_entity_zone(const KlyPortalSystem *csys, KlyEntity e, KlyWorld **world, KlyZoneRef *zone) {
    KlyPortalSystem *sys = (KlyPortalSystem *)csys; /* the cache is not observable state */
    KlyEntity z = kly_target(sys->ecs, e, KLY_ID(InZone), 0);
    return portal_zone_of(sys, z, world, zone);
}

uint64_t kly_portal_guid(const KlyEcs *ecs, KlyEntity e) {
    const KlyPortal *p = kly_get(ecs, e, KlyPortal);
    if (!p) return 0;
    return p->guid ? p->guid : kly_entity_guid(ecs, e);
}

/* ---- the link registry ----------------------------------------------------------- */

static int link_cmp(const void *x, const void *y) {
    const KlyPortalLink *a = x, *b = y;
    if (a->a != b->a) return a->a < b->a ? -1 : 1;
    return a->b < b->b ? -1 : (a->b > b->b ? 1 : 0);
}

static void links_reindex(KlyPortalSystem *sys) {
    kly_map_clear(&sys->link_of);
    for (uint32_t i = 0; i < sys->links.len; ++i) {
        kly_map_set(&sys->link_of, sys->links.data[i].a, i);
        kly_map_set(&sys->link_of, sys->links.data[i].b, i);
    }
}

static bool link_edges(KlyPortalSystem *sys, const KlyPortalLink *l, bool add) {
    bool bidi = !(l->flags & KLY_PORTAL_ONE_WAY);
    return add ? kly_project_portal_edge_add(sys->project, l->zone_a, l->zone_b, KLY_EDGE_LOD, bidi)
               : kly_project_portal_edge_remove(sys->project, l->zone_a, l->zone_b, KLY_EDGE_LOD, bidi);
}

/* Validates, canonicalises and registers a link (edges included). */
static bool link_add(KlyPortalSystem *sys, KlyPortalLink l) {
    l.flags &= KLY_PORTAL_ONE_WAY;
    if (!l.a || !l.b || l.a == l.b) {
        kly_log_warn("portal: a link needs two different portal GUIDs");
        return false;
    }
    if (kly_map_has(&sys->link_of, l.a) || kly_map_has(&sys->link_of, l.b)) {
        kly_log_warn("portal: %016llx or %016llx is already linked", (unsigned long long)l.a, (unsigned long long)l.b);
        return false;
    }
    KlyWorld *wa, *wb;
    l.zone_a = kly_project_zone_resolve(sys->project, l.zone_a, &wa);
    l.zone_b = kly_project_zone_resolve(sys->project, l.zone_b, &wb);
    if (!l.zone_a || !l.zone_b) {
        kly_log_warn("portal: link %016llx-%016llx names an unknown zone", (unsigned long long)l.a,
                     (unsigned long long)l.b);
        return false;
    }
    /* Two-way links are symmetric: store them with a < b. */
    if (!(l.flags & KLY_PORTAL_ONE_WAY) && l.b < l.a) {
        uint64_t g = l.a;
        l.a = l.b;
        l.b = g;
        KlyZoneKey z = l.zone_a;
        l.zone_a = l.zone_b;
        l.zone_b = z;
    }
    if (!link_edges(sys, &l, true)) return false;
    uint32_t at = 0;
    while (at < sys->links.len && link_cmp(&sys->links.data[at], &l) < 0) at++;
    kly_vec_insert_at(&sys->links, at, l);
    links_reindex(sys);
    return true;
}

static void link_remove_at(KlyPortalSystem *sys, uint32_t i) {
    link_edges(sys, &sys->links.data[i], false);
    kly_vec_remove_at(&sys->links, i);
    links_reindex(sys);
}

/* ---- link files ------------------------------------------------------------------ */

static bool parse_link(KlyPortalSystem *sys, const KlyKdlNode *n, KlyPortalLink *out) {
    if (strcmp(n->name, "portal") != 0) return false;
    KlyPortalLink l = { 0 };
    l.a = kly_kdl_as_uint(kly_kdl_get_prop(n, "a"), 0);
    l.b = kly_kdl_as_uint(kly_kdl_get_prop(n, "b"), 0);
    const char *za = kly_kdl_as_str(kly_kdl_get_prop(n, "zone-a"), NULL);
    const char *zb = kly_kdl_as_str(kly_kdl_get_prop(n, "zone-b"), NULL);
    if (kly_kdl_as_bool(kly_kdl_get_prop(n, "one-way"), false)) l.flags |= KLY_PORTAL_ONE_WAY;
    if (!l.a || !l.b || !za || !zb) return false;
    KlyWorld *w;
    l.zone_a = kly_project_zone_find(sys->project, kly_str(za), &w);
    l.zone_b = kly_project_zone_find(sys->project, kly_str(zb), &w);
    if (!l.zone_a || !l.zone_b) return false;
    *out = l;
    return true;
}

static void read_doc(KlyPortalSystem *sys, KlyKdlDoc *doc, const char *what) {
    kly_kdl_foreach_child(&doc->root, n) {
        if (strcmp(n->name, "portal") != 0) continue;
        KlyPortalLink l;
        if (!parse_link(sys, n, &l)) {
            kly_log_warn("portal: %s:%u: malformed portal link (kept as is)", what, n->line);
            continue;
        }
        link_add(sys, l);
    }
}

/* Drops the link nodes we own (well-formed "portal" nodes) from a doc. */
static void strip_doc(KlyPortalSystem *sys, KlyKdlDoc *doc) {
    KlyKdlNode *keep_first = NULL, *keep_last = NULL;
    uint32_t count = 0;
    for (KlyKdlNode *n = doc->root.first_child, *next; n; n = next) {
        next = n->next;
        KlyPortalLink l;
        if (parse_link(sys, n, &l)) continue;
        n->next = NULL;
        if (keep_last) keep_last->next = n;
        else keep_first = n;
        keep_last = n;
        count++;
    }
    doc->root.first_child = keep_first;
    doc->root.last_child = keep_last;
    doc->root.child_count = count;
}

static void write_link(KlyPortalSystem *sys, KlyKdlDoc *doc, const KlyPortalLink *l) {
    char fa[KLY_ZONE_FQID_MAX], fb[KLY_ZONE_FQID_MAX];
    KlyWorld *wa, *wb;
    KlyZoneKey ka = kly_project_zone_resolve(sys->project, l->zone_a, &wa);
    KlyZoneKey kb = kly_project_zone_resolve(sys->project, l->zone_b, &wb);
    if (!ka || !kb) return;
    kly_world_zone_fqid(wa, ka, fa, sizeof fa);
    kly_world_zone_fqid(wb, kb, fb, sizeof fb);
    KlyKdlNode *n = kly_kdl_add(doc, NULL, "portal");
    kly_kdl_prop(doc, n, "a", kly_kdl_uint(l->a));
    kly_kdl_prop(doc, n, "b", kly_kdl_uint(l->b));
    kly_kdl_prop(doc, n, "zone-a", kly_kdl_str(doc, fa));
    kly_kdl_prop(doc, n, "zone-b", kly_kdl_str(doc, fb));
    if (l->flags & KLY_PORTAL_ONE_WAY) kly_kdl_prop(doc, n, "one-way", kly_kdl_bool(true));
}

/* Rewrites every world's and the project's link nodes from the registry
 * (links are few; edits are rare). Links sort by (a, b), so output is
 * deterministic. */
void portal_links_write(KlyPortalSystem *sys) {
    KlyProject *p = sys->project;
    kly_project_write_lock(p); /* loader jobs read the extras under the reader lock */
    for (uint32_t i = 0, n = kly_project_world_count(p); i < n; ++i) strip_doc(sys, kly_world_extras(kly_project_world_at(p, i)));
    strip_doc(sys, kly_project_link_extras(p));
    kly_vec_foreach(KlyPortalLink, l, &sys->links) {
        KlyWorld *wa = NULL, *wb = NULL;
        kly_project_zone_resolve(p, l->zone_a, &wa);
        kly_project_zone_resolve(p, l->zone_b, &wb);
        if (!wa || !wb) continue;
        write_link(sys, wa == wb ? kly_world_extras(wa) : kly_project_link_extras(p), l);
    }
    kly_project_write_unlock(p);
    sys->links_dirty = false;
}

void kly_portal_reload_links(KlyPortalSystem *sys) {
    while (sys->links.len) link_remove_at(sys, sys->links.len - 1);
    KlyProject *p = sys->project;
    for (uint32_t i = 0, n = kly_project_world_count(p); i < n; ++i) {
        KlyWorld *w = kly_project_world_at(p, i);
        read_doc(sys, kly_world_extras(w), kly_world_key(w));
    }
    read_doc(sys, kly_project_link_extras(p), "links.klinks");
    kly_portal_sync(sys);
}

/* ---- public link API ---------------------------------------------------------------- */

static KlyZoneKey entity_zone_key(KlyPortalSystem *sys, KlyEntity e) {
    KlyWorld *w;
    KlyZoneRef r;
    if (!kly_portal_entity_zone(sys, e, &w, &r) || r.implicit) return 0;
    return r.key;
}

bool kly_portal_link(KlyPortalSystem *sys, KlyEntity a, KlyEntity b, uint32_t flags) {
    portal_zone_cache_reset(sys);
    KlyPortalLink l = { kly_portal_guid(sys->ecs, a), kly_portal_guid(sys->ecs, b), entity_zone_key(sys, a),
                        entity_zone_key(sys, b), flags };
    if (!l.zone_a || !l.zone_b) {
        kly_log_warn("portal: both portals need (InZone, z) in a real zone to link");
        return false;
    }
    return kly_portal_link_guids(sys, &l);
}

bool kly_portal_link_guids(KlyPortalSystem *sys, const KlyPortalLink *link) {
    if (!link_add(sys, *link)) return false;
    portal_links_write(sys);
    kly_portal_sync(sys);
    return true;
}

bool kly_portal_unlink(KlyPortalSystem *sys, uint64_t guid) {
    uint64_t i;
    if (!kly_map_get(&sys->link_of, guid, &i)) return false;
    link_remove_at(sys, (uint32_t)i);
    portal_links_write(sys);
    kly_portal_sync(sys);
    return true;
}

uint32_t kly_portal_link_count(const KlyPortalSystem *sys) { return sys->links.len; }
KlyPortalLink kly_portal_link_at(const KlyPortalSystem *sys, uint32_t i) { return sys->links.data[i]; }

bool kly_portal_find_link(const KlyPortalSystem *sys, uint64_t guid, KlyPortalLink *out) {
    uint64_t i;
    if (!kly_map_get(&sys->link_of, guid, &i)) return false;
    if (out) *out = sys->links.data[i];
    return true;
}

/* ---- lifecycle ---------------------------------------------------------------------- */

KlyPortalSystem *kly_portal_system_create(const KlyPortalSystemDesc *desc) {
    KlyEcs *ecs = desc && desc->project ? kly_project_ecs(desc->project) : NULL;
    if (!ecs) {
        kly_log_error("portal: the portal system needs a project with an ECS");
        return NULL;
    }
    kly_portal_register(ecs);
    KlyPortalSystem *sys = KLY_NEW(KlyPortalSystem);
    sys->desc = *desc;
    if (sys->desc.promote_distance_m <= 0) sys->desc.promote_distance_m = 32.0f;
    if (sys->desc.promote_screen_fraction <= 0) sys->desc.promote_screen_fraction = 0.1f;
    sys->project = desc->project;
    sys->ecs = ecs;
    KlyId in_zone = kly_pair_wildcard(KLY_ID(InZone)), attached = kly_pair_wildcard(KLY_ID(KlyAttachedTo));
    sys->portals = kly_query_new(ecs, &(KlyQueryDesc){ .terms = {
        { KLY_ID(KlyPortal), KLY_ACCESS_WRITE, KLY_OPER_AND },
        { KLY_ID(KlyTransform), KLY_ACCESS_READ, KLY_OPER_AND },
        { in_zone, KLY_ACCESS_NONE, KLY_OPER_AND } } });
    /* Attached entities never cross on their own: their parent carries them. */
    sys->travellers = kly_query_new(ecs, &(KlyQueryDesc){ .terms = {
        { KLY_ID(KlyPortalTraveller), KLY_ACCESS_WRITE, KLY_OPER_AND },
        { KLY_ID(KlyTransform), KLY_ACCESS_WRITE, KLY_OPER_AND },
        { in_zone, KLY_ACCESS_NONE, KLY_OPER_AND },
        { attached, KLY_ACCESS_NONE, KLY_OPER_NOT } } });
    sys->attached = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { attached, KLY_ACCESS_NONE, KLY_OPER_AND } } });
    kly_portal_reload_links(sys);
    return sys;
}

void kly_portal_system_destroy(KlyPortalSystem *sys) {
    if (!sys) return;
    kly_vec_foreach(KlyPortalLink, l, &sys->links) link_edges(sys, l, false);
    kly_query_free(sys->ecs, sys->portals);
    kly_query_free(sys->ecs, sys->travellers);
    kly_query_free(sys->ecs, sys->attached);
    kly_vec_free(&sys->links);
    kly_map_free(&sys->link_of);
    kly_vec_free(&sys->recs);
    kly_vec_free(&sys->scratch);
    kly_map_free(&sys->rec_of);
    kly_vec_free(&sys->candidates);
    kly_vec_free(&sys->crossings);
    kly_vec_free(&sys->carried);
    kly_vec_free(&sys->promoted);
    kly_vec_free(&sys->surfaces);
    kly_vec_free(&sys->zone_cache);
    kly_map_free(&sys->zone_slot);
    /* Ghost bodies belong to their physics worlds, which may be gone by
     * now; kly_portal_ghosts_clear removes them while the worlds live. */
    kly_vec_free(&sys->ghosts);
    kly_vec_free(&sys->straddles);
    kly_vec_free(&sys->ghost_layered);
    kly_vec_free(&sys->prev_frames);
    kly_free(sys);
}

KlyProject *kly_portal_system_project(const KlyPortalSystem *sys) { return sys->project; }

/* ---- sync ------------------------------------------------------------------------------ */

static int rec_cmp(const void *x, const void *y) {
    const PortalRec *a = x, *b = y;
    if (a->info.guid != b->info.guid) return a->info.guid < b->info.guid ? -1 : 1;
    return a->info.entity < b->info.entity ? -1 : (a->info.entity > b->info.entity ? 1 : 0);
}

static uint32_t portal_flags(const KlyPortalLink *l, uint64_t guid) {
    uint32_t f = KLY_PORTAL_LINKED | (l->flags & KLY_PORTAL_ONE_WAY);
    if (!(l->flags & KLY_PORTAL_ONE_WAY) || l->a == guid) f |= KLY_PORTAL_SOURCE;
    return f;
}

/* Collects linked portals into sys->scratch, refreshing component caches. */
static void gather_portals(KlyPortalSystem *sys) {
    kly_vec_clear(&sys->scratch);
    KlyIter it = kly_query_iter(sys->ecs, sys->portals);
    while (kly_query_next(&it)) {
        KlyPortal *ps = kly_field(&it, KlyPortal, 0);
        const KlyTransform *ts = kly_field(&it, KlyTransform, 1);
        KlyEntity zone_e = kly_entity_from_index(sys->ecs, kly_pair_target_index(it.ids[2]));
        for (uint32_t i = 0; i < it.count; ++i) {
            KlyPortal *p = &ps[i];
            uint64_t guid = p->guid ? p->guid : kly_entity_guid(sys->ecs, it.entities[i]);
            uint64_t li;
            if (!guid || !kly_map_get(&sys->link_of, guid, &li)) {
                p->link = 0;
                p->link_flags = 0;
                continue;
            }
            const KlyPortalLink *l = &sys->links.data[li];
            p->link = l->a == guid ? l->b : l->a;
            p->link_flags = portal_flags(l, guid);
            if (!p->face_ready && sys->desc.resolve_face && p->mesh) {
                KlyPortalFace f;
                if (sys->desc.resolve_face(sys->desc.user, p->mesh, p->face, &f)) store_face(p, &f);
            }
            KlyWorld *w;
            KlyZoneRef zr;
            if (!portal_zone_of(sys, zone_e, &w, &zr)) continue;
            PortalRec *r = kly_vec_push_zero(&sys->scratch);
            r->info.entity = it.entities[i];
            r->info.guid = guid;
            r->info.partner = p->link;
            r->info.world = w;
            r->info.zone = zr;
            r->info.flags = p->link_flags;
            r->info.quality = p->quality;
            r->link = (uint32_t)li;
            r->has_face = p->face_ready;
            if (p->face_ready) {
                KlyPortalFace f = load_face(p);
                r->info.frame = kly_portal_frame_from(ts[i], &f);
            }
        }
    }
    if (sys->scratch.len > 1) qsort(sys->scratch.data, sys->scratch.len, sizeof(PortalRec), rec_cmp);
    /* One entity per portal GUID: the lowest entity id wins. */
    uint32_t w = 0;
    for (uint32_t i = 0; i < sys->scratch.len; ++i) {
        if (w && sys->scratch.data[w - 1].info.guid == sys->scratch.data[i].info.guid) {
            kly_log_warn("portal: GUID %016llx is used by several entities", (unsigned long long)sys->scratch.data[i].info.guid);
            continue;
        }
        sys->scratch.data[w++] = sys->scratch.data[i];
    }
    sys->scratch.len = w;
}

/* Keeps last step's frame for each portal, in the portal's current zone
 * (after a load, the saved frames instead of the last step's). */
static void carry_prev(KlyPortalSystem *sys) {
    if (sys->prev_restored) {
        sys->prev_restored = false;
        kly_vec_foreach(PortalRec, r, &sys->scratch) {
            kly_vec_foreach(const KlyPortalPrevFrame, f, &sys->prev_frames) {
                if (f->portal != r->info.guid || f->world != r->info.world) continue;
                r->prev = f->frame;
                r->has_prev = true;
                r->prev.pose.pos = kly_v3_add(r->prev.pose.pos, portal_rebase(r->info.world, f->anchor, r->info.zone.anchor));
                break;
            }
        }
        kly_vec_clear(&sys->prev_frames);
        return;
    }
    kly_vec_foreach(PortalRec, r, &sys->scratch) {
        uint64_t oi;
        if (!kly_map_get(&sys->rec_of, r->info.guid, &oi)) continue;
        const PortalRec *o = &sys->recs.data[oi];
        if (!o->has_prev || o->info.world != r->info.world) continue;
        r->prev = o->prev;
        r->has_prev = true;
        r->prev.pose.pos = kly_v3_add(r->prev.pose.pos, portal_rebase(r->info.world, o->info.zone.anchor, r->info.zone.anchor));
    }
}

/* A portal that moved to another zone takes its link's edges along. */
static void follow_zones(KlyPortalSystem *sys) {
    kly_vec_foreach(PortalRec, r, &sys->recs) {
        KlyPortalLink *l = &sys->links.data[r->link];
        KlyZoneKey *mine = l->a == r->info.guid ? &l->zone_a : &l->zone_b;
        if (r->info.zone.implicit || kly_world_zone_resolve(r->info.world, *mine) == r->info.zone.key) continue;
        link_edges(sys, l, false);
        *mine = r->info.zone.key;
        link_edges(sys, l, true);
        sys->links_dirty = true;
    }
}

void kly_portal_sync(KlyPortalSystem *sys) {
    portal_zone_cache_reset(sys);
    gather_portals(sys);
    carry_prev(sys);
    PortalRecVec t = sys->recs;
    sys->recs = sys->scratch;
    sys->scratch = t;
    kly_map_clear(&sys->rec_of);
    for (uint32_t i = 0; i < sys->recs.len; ++i) kly_map_set(&sys->rec_of, sys->recs.data[i].info.guid, i);
    follow_zones(sys);
    kly_vec_foreach(PortalRec, r, &sys->recs) {
        uint64_t pi;
        r->info.active = false;
        if (!r->has_face || !kly_map_get(&sys->rec_of, r->info.partner, &pi)) continue;
        const PortalRec *o = &sys->recs.data[pi];
        if (!o->has_face) continue;
        r->info.active = true;
        r->info.link = kly_portal_link_xf(r->info.frame.pose, o->info.frame.pose);
    }
    kly_vec_clear(&sys->surfaces);
    kly_vec_foreach(PortalRec, r, &sys->recs) {
        if (!r->info.active) continue;
        kly_vec_push(&sys->surfaces, (KlyPortalSurface){ r->info.guid, r->info.partner, r->info.world, r->info.zone.anchor,
                                                         kly_world_cell_size(r->info.world), r->info.frame, r->info.link,
                                                         r->info.flags, r->info.quality });
    }
    if (sys->links_dirty) portal_links_write(sys);
}

/* ---- queries -------------------------------------------------------------------------------- */

const KlyPortalSurface *kly_portal_surfaces(const KlyPortalSystem *sys, uint32_t *count) {
    *count = sys->surfaces.len;
    return sys->surfaces.data;
}

uint32_t kly_portal_count(const KlyPortalSystem *sys) { return sys->recs.len; }
const KlyPortalInfo *kly_portal_at(const KlyPortalSystem *sys, uint32_t i) {
    return i < sys->recs.len ? &sys->recs.data[i].info : NULL;
}
uint32_t kly_portal_prev_frames(const KlyPortalSystem *sys, KlyPortalPrevFrame *out, uint32_t cap) {
    if (sys->prev_restored) { /* loaded, not stepped since: still the saved frames */
        for (uint32_t i = 0; i < sys->prev_frames.len && out && i < cap; ++i) out[i] = sys->prev_frames.data[i];
        return sys->prev_frames.len;
    }
    uint32_t n = 0;
    kly_vec_foreach(const PortalRec, r, &sys->recs) {
        if (!r->has_prev) continue;
        if (out && n < cap) out[n] = (KlyPortalPrevFrame){ r->info.guid, r->info.world, r->info.zone.anchor, r->prev };
        n++;
    }
    return n;
}

void kly_portal_restore_prev_frames(KlyPortalSystem *sys, const KlyPortalPrevFrame *frames, uint32_t count) {
    kly_vec_clear(&sys->prev_frames);
    for (uint32_t i = 0; i < count; ++i) kly_vec_push(&sys->prev_frames, frames[i]);
    sys->prev_restored = true;
}

const KlyPortalInfo *kly_portal_find(const KlyPortalSystem *sys, uint64_t guid) {
    uint64_t i;
    return kly_map_get(&sys->rec_of, guid, &i) ? &sys->recs.data[i].info : NULL;
}
