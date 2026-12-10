/* Klytotech editor — portals and links (kly/editor_links.h).
 *
 * The portal index lists every portal of the project: zones loaded in the
 * editor from their entities (so unsaved edits count), every other zone
 * from its file (parsed again only when the file changes). Links are read
 * and written where the runtime reads them (kly/portal.h): `portal` nodes
 * in a world's extras (its .kworld) when both portals are in that world,
 * in the project's link extras (links.klinks) otherwise. The editor never
 * runs a portal system: link edits are file edits, undone and redone as
 * such, and Play hands the runtime the files.
 *
 * In the viewport each portal of a loaded zone shows its face (the
 * rectangle, the arrow of its front, where it leads); the link tool takes
 * the next portal clicked; Look through carries the camera through the
 * link. The Inspector's KlyPortal section, the Links panel and the Zone
 * Map edit and show the same links. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/assets.h"
#include "kly/ecs.h"
#include "kly/editor_links.h"
#include "kly/editor_undo.h"
#include "kly/fs.h"
#include "kly/physics.h"
#include "kly/portal.h"
#include "kly/runtime.h"
#include "kly/world.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* Zone Map's undoable edge edits (ed_zonemap.c). */
void ed_set_edge(KlyEditor *ed, KlyZoneKey a, KlyZoneKey b, KlyEdgeLevel level, bool symmetric);
void ed_clear_edge(KlyEditor *ed, KlyZoneKey a, KlyZoneKey b);

static const EdTheme *th(const KlyEditor *ed) { return ed->light ? &ed->theme_light : &ed->theme_dark; }
static ImU32 tc(const KlyEditor *ed, EdColor c) { return ed_rgba(th(ed)->colors[c]); }

typedef struct EdPortalEntry {
    uint64_t guid, entity_guid;
    KlyZoneKey zone;
    char name[96];
    char world[64];
    bool loaded;
    KlyTransform xf;          /* zone-local */
    uint64_t mesh;
    uint32_t face;
} EdPortalEntry;
typedef KlyVec(EdPortalEntry) EntryVec;

typedef struct FileCache {
    KlyZoneKey zone;
    uint64_t mtime;
    EntryVec portals;
} FileCache;

typedef struct FaceCache {
    uint64_t mesh;
    uint32_t face;
    bool ok;
    KlyPortalFace f;
} FaceCache;

struct EdPortals {
    EntryVec index;
    uint64_t index_frame;     /* frame_index + 1 of the last rebuild */
    KlyVec(FileCache) files;
    KlyVec(FaceCache) faces;
    uint64_t faces_gen;       /* asset generation + 1 the face caches are for */
    KlyMap model_faces;       /* model GUID -> portal faces + 1 (same generation) */
    /* link tool */
    uint64_t link_from;
    bool link_one_way;
    /* Add Portal */
    bool add_request;
    uint64_t add_model;
    uint32_t add_face;
    /* Links panel: Link Portals */
    uint64_t pick_a, pick_b;
    bool pick_one_way;
};

static EdPortals *state(KlyEditor *ed) {
    if (!ed->portals) ed->portals = KLY_NEW(EdPortals);
    return ed->portals;
}

void ed_portals_free(KlyEditor *ed) {
    EdPortals *s = ed->portals;
    if (!s) return;
    kly_vec_free(&s->index);
    kly_vec_foreach(FileCache, f, &s->files) kly_vec_free(&f->portals);
    kly_vec_free(&s->files);
    kly_vec_free(&s->faces);
    kly_map_free(&s->model_faces);
    kly_free(s);
    ed->portals = NULL;
}

/* ---- faces ---- */

static void faces_check_gen(KlyEditor *ed, EdPortals *s) {
    if (s->faces_gen == ed_asset_generation(ed) + 1) return;
    kly_vec_clear(&s->faces);
    kly_map_clear(&s->model_faces);
    s->faces_gen = ed_asset_generation(ed) + 1;
}

uint32_t kly_editor_model_portal_faces(KlyEditor *ed, uint64_t model) {
    KlyAssetDb *db = kly_editor_assets(ed);
    if (!db || !model) return 0;
    EdPortals *s = state(ed);
    faces_check_gen(ed, s);
    uint64_t v;
    if (kly_map_get(&s->model_faces, model, &v)) return (uint32_t)v - 1;
    KlyAssetInfo info;
    uint32_t n = 0;
    if (kly_assets_info(db, model, &info) && info.type == KLY_ASSET_MODEL) {
        KlyMappedFile mf;
        if (kly_assets_map(db, model, &mf)) {
            KlyModelView mv;
            if (kly_cooked_model_view(mf.data, mf.size, &mv)) n = mv.portal_count;
            kly_cooked_unmap(&mf);
        }
    }
    /* not cooked yet: ask again next generation */
    kly_map_set(&s->model_faces, model, (uint64_t)n + 1);
    return n;
}

static bool portal_face(KlyEditor *ed, uint64_t mesh, uint32_t face, KlyPortalFace *out) {
    KlyAssetDb *db = kly_editor_assets(ed);
    if (!db || !mesh) return false;
    EdPortals *s = state(ed);
    faces_check_gen(ed, s);
    kly_vec_foreach(FaceCache, c, &s->faces) if (c->mesh == mesh && c->face == face) {
        *out = c->f;
        return c->ok;
    }
    FaceCache c = { .mesh = mesh, .face = face };
    c.ok = kly_portal_resolve_face_assets(db, mesh, face, &c.f);
    kly_vec_push(&s->faces, c);
    *out = c.f;
    return c.ok;
}

/* ---- the index ---- */

static void read_floats(const KlyKdlNode *n, float *out, uint32_t count) {
    for (uint32_t i = 0; i < count && n; i++) out[i] = (float)kly_kdl_as_float(kly_kdl_get_arg(n, i), out[i]);
}

static void parse_zone_file(KlyWorld *w, KlyZoneKey zone, const char *path, EntryVec *out) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    if (kly_kdl_parse_file(&doc, path)) {
        kly_kdl_foreach_child(&doc.root, n) {
            if (strcmp(n->name, "entity") != 0) continue;
            const KlyKdlNode *pn = kly_kdl_child(n, "KlyPortal");
            if (!pn) continue;
            EdPortalEntry e = { .zone = zone, .xf = kly_transform_identity() };
            e.entity_guid = kly_kdl_as_uint(kly_kdl_get_arg(n, 0), 0);
            uint64_t g = kly_kdl_as_uint(kly_kdl_get_prop(pn, "guid"), 0);
            e.guid = g ? g : e.entity_guid;
            e.mesh = kly_kdl_as_uint(kly_kdl_get_prop(pn, "mesh"), 0);
            e.face = (uint32_t)kly_kdl_as_uint(kly_kdl_get_prop(pn, "face"), 0);
            const KlyKdlNode *nm = kly_kdl_child(n, "KlyName");
            snprintf(e.name, sizeof e.name, "%s", nm ? kly_kdl_as_str(kly_kdl_get_prop(nm, "name"), "") : "");
            snprintf(e.world, sizeof e.world, "%s", kly_world_key(w));
            const KlyKdlNode *t = kly_kdl_child(n, "KlyTransform");
            if (t) {
                read_floats(kly_kdl_child(t, "pos"), &e.xf.pos.x, 3);
                read_floats(kly_kdl_child(t, "rot"), &e.xf.rot.x, 4);
                read_floats(kly_kdl_child(t, "scale"), &e.xf.scale.x, 3);
            }
            if (e.guid) kly_vec_push(out, e);
        }
    }
    kly_kdl_free(&doc);
}

static const EntryVec *file_portals(KlyEditor *ed, KlyWorld *w, KlyZoneKey zone) {
    EdPortals *s = state(ed);
    KlyStrBuf p = { 0 };
    kly_project_zone_path(w, kly_world_zone_anchor(w, zone), ed->root, &p);
    uint64_t mt = kly_fs_mtime(kly_sb_cstr(&p));
    FileCache *c = NULL;
    kly_vec_foreach(FileCache, f, &s->files) if (f->zone == zone) c = f;
    if (!c) {
        kly_vec_push(&s->files, ((FileCache){ .zone = zone, .mtime = mt + 1 }));
        c = &kly_vec_last(&s->files);
    }
    if (c->mtime != mt) {
        kly_vec_clear(&c->portals);
        if (mt) parse_zone_file(w, zone, kly_sb_cstr(&p), &c->portals);
        c->mtime = mt;
    }
    kly_sb_free(&p);
    return &c->portals;
}

static void index_rebuild(KlyEditor *ed) {
    EdPortals *s = state(ed);
    if (s->index_frame == ed->frame_index + 1) return;
    s->index_frame = ed->frame_index + 1;
    kly_vec_clear(&s->index);
    if (!ed->project) return;
    /* loaded zones: the editor's entities */
    EntryVec live = { 0 };
    KlyQuery *q = kly_query_new(ed->ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(KlyPortal), KLY_ACCESS_READ },
                                                                    { KLY_ID(KlyTransform), KLY_ACCESS_READ } } });
    for (KlyIter it = kly_query_iter(ed->ecs, q); kly_query_next(&it);) {
        const KlyPortal *pt = kly_field(&it, KlyPortal, 0);
        const KlyTransform *t = kly_field(&it, KlyTransform, 1);
        for (uint32_t i = 0; i < it.count; i++) {
            KlyEntity e = it.entities[i];
            KlyZoneKey z = ed_entity_zone(ed, e);
            KlyWorld *w = NULL;
            if (!z || !kly_project_zone_resolve(ed->project, z, &w) || !w) continue;
            EdPortalEntry pe = { .guid = kly_portal_guid(ed->ecs, e), .entity_guid = kly_entity_guid(ed->ecs, e), .zone = z,
                                 .loaded = true, .xf = t[i], .mesh = pt[i].mesh, .face = pt[i].face };
            const char *nm = kly_entity_name(ed->ecs, e);
            snprintf(pe.name, sizeof pe.name, "%s", nm ? nm : "");
            snprintf(pe.world, sizeof pe.world, "%s", kly_world_key(w));
            kly_vec_push(&live, pe);
        }
    }
    kly_query_free(ed->ecs, q);
    for (uint32_t wi = 0; wi < kly_project_world_count(ed->project); wi++) {
        KlyWorld *w = kly_project_world_at(ed->project, wi);
        for (uint32_t zi = 0; zi < kly_world_zone_count(w); zi++) {
            KlyZoneKey z = kly_world_zone_at(w, zi);
            EdResident *r = ed_zones_find(ed, z);
            if (r && r->loaded) {
                /* a zone of another world, loaded read-only for a portal
                 * view, isn't loaded for editing */
                kly_vec_foreach(EdPortalEntry, e, &live) if (e->zone == z) {
                    EdPortalEntry pe = *e;
                    pe.loaded = !r->foreign;
                    kly_vec_push(&s->index, pe);
                }
            } else {
                const EntryVec *fp = file_portals(ed, w, z);
                kly_vec_foreach(const EdPortalEntry, e, fp) kly_vec_push(&s->index, *e);
            }
        }
    }
    kly_vec_free(&live);
}

static const EdPortalEntry *entry_find(KlyEditor *ed, uint64_t guid) {
    index_rebuild(ed);
    kly_vec_foreach(EdPortalEntry, e, &state(ed)->index) if (e->guid == guid) return e;
    return NULL;
}

static void fill_public(const EdPortalEntry *e, KlyEditorPortal *out) {
    *out = (KlyEditorPortal){ e->guid, e->entity_guid, e->zone, e->name, e->world, e->loaded };
}

uint32_t kly_editor_portal_count(KlyEditor *ed) {
    state(ed)->index_frame = 0; /* API calls see this moment's entities */
    index_rebuild(ed);
    return state(ed)->index.len;
}

bool kly_editor_portal_at(KlyEditor *ed, uint32_t i, KlyEditorPortal *out) {
    state(ed)->index_frame = 0; /* API calls see this moment's entities */
    index_rebuild(ed);
    EdPortals *s = state(ed);
    if (i >= s->index.len) return false;
    fill_public(&s->index.data[i], out);
    return true;
}

bool kly_editor_portal_find(KlyEditor *ed, uint64_t guid, KlyEditorPortal *out) {
    state(ed)->index_frame = 0; /* API calls see this moment's entities */
    const EdPortalEntry *e = entry_find(ed, guid);
    if (e && out) fill_public(e, out);
    return e != NULL;
}

/* "World / Zone name" of a zone ("World / x+0000.y+0000.z+0000" without a name). */
static void zone_label(KlyEditor *ed, KlyZoneKey z, char *buf, size_t cap) {
    KlyWorld *w = NULL;
    if (!z || !kly_project_zone_resolve(ed->project, z, &w) || !w) {
        snprintf(buf, cap, "?");
        return;
    }
    const char *dn = kly_world_zone_display_name(w, z);
    char id[KLY_ZONE_ID_MAX];
    kly_zone_id_format(kly_world_zone_anchor(w, z), id, sizeof id);
    snprintf(buf, cap, "%s / %s", kly_world_display_name(w), dn && dn[0] ? dn : id);
}

const char *ed_portal_label(KlyEditor *ed, uint64_t guid, char *buf, size_t cap) {
    const EdPortalEntry *e = entry_find(ed, guid);
    if (!e) {
        snprintf(buf, cap, "portal %llu (not found)", (unsigned long long)guid);
        return buf;
    }
    char zl[160];
    zone_label(ed, e->zone, zl, sizeof zl);
    if (e->name[0]) snprintf(buf, cap, "%s (%s)", e->name, zl);
    else snprintf(buf, cap, "%llu (%s)", (unsigned long long)e->guid, zl);
    return buf;
}

/* ---- links in the files' extras ---- */

static bool parse_link(KlyEditor *ed, const KlyKdlNode *n, EdPortalLink *out) {
    if (strcmp(n->name, "portal") != 0) return false;
    EdPortalLink l = { 0 };
    l.a = kly_kdl_as_uint(kly_kdl_get_prop(n, "a"), 0);
    l.b = kly_kdl_as_uint(kly_kdl_get_prop(n, "b"), 0);
    const char *za = kly_kdl_as_str(kly_kdl_get_prop(n, "zone-a"), NULL);
    const char *zb = kly_kdl_as_str(kly_kdl_get_prop(n, "zone-b"), NULL);
    l.one_way = kly_kdl_as_bool(kly_kdl_get_prop(n, "one-way"), false);
    if (!l.a || !l.b || !za || !zb) return false;
    KlyWorld *w;
    l.za = kly_project_zone_find(ed->project, kly_str(za), &w);
    l.zb = kly_project_zone_find(ed->project, kly_str(zb), &w);
    if (!l.za || !l.zb) return false;
    *out = l;
    return true;
}

static void doc_links(KlyEditor *ed, KlyKdlDoc *doc, EdPortalLinkVec *out) {
    kly_kdl_foreach_child(&doc->root, n) {
        EdPortalLink l;
        if (parse_link(ed, n, &l)) kly_vec_push(out, l);
    }
}

void ed_portal_links(KlyEditor *ed, EdPortalLinkVec *out) {
    kly_vec_clear(out);
    if (!ed->project) return;
    for (uint32_t i = 0; i < kly_project_world_count(ed->project); i++)
        doc_links(ed, kly_world_extras(kly_project_world_at(ed->project, i)), out);
    doc_links(ed, kly_project_link_extras(ed->project), out);
}

static bool link_find(KlyEditor *ed, uint64_t guid, EdPortalLink *out) {
    EdPortalLinkVec v = { 0 };
    ed_portal_links(ed, &v);
    bool found = false;
    kly_vec_foreach(EdPortalLink, l, &v) if (l->a == guid || l->b == guid) {
        if (out) *out = *l;
        found = true;
        break;
    }
    kly_vec_free(&v);
    return found;
}

static KlyKdlDoc *link_doc(KlyEditor *ed, KlyZoneKey za, KlyZoneKey zb) {
    KlyWorld *wa = NULL, *wb = NULL;
    kly_project_zone_resolve(ed->project, za, &wa);
    kly_project_zone_resolve(ed->project, zb, &wb);
    if (!wa || !wb) return NULL;
    return wa == wb ? kly_world_extras(wa) : kly_project_link_extras(ed->project);
}

/* Two-way links are symmetric: stored with a < b (as the runtime writes them). */
static EdPortalLink canonical(EdPortalLink l) {
    if (!l.one_way && l.b < l.a) {
        uint64_t g = l.a;
        l.a = l.b;
        l.b = g;
        KlyZoneKey z = l.za;
        l.za = l.zb;
        l.zb = z;
    }
    return l;
}

static void write_link(KlyEditor *ed, EdPortalLink l) {
    l = canonical(l);
    KlyKdlDoc *doc = link_doc(ed, l.za, l.zb);
    KlyWorld *wa = NULL, *wb = NULL;
    kly_project_zone_resolve(ed->project, l.za, &wa);
    kly_project_zone_resolve(ed->project, l.zb, &wb);
    if (!doc || !wa || !wb) return;
    char fa[KLY_ZONE_FQID_MAX], fb[KLY_ZONE_FQID_MAX];
    kly_world_zone_fqid(wa, l.za, fa, sizeof fa);
    kly_world_zone_fqid(wb, l.zb, fb, sizeof fb);
    kly_project_write_lock(ed->project); /* loader jobs read the extras */
    KlyKdlNode *n = kly_kdl_add(doc, NULL, "portal");
    kly_kdl_prop(doc, n, "a", kly_kdl_uint(l.a));
    kly_kdl_prop(doc, n, "b", kly_kdl_uint(l.b));
    kly_kdl_prop(doc, n, "zone-a", kly_kdl_str(doc, fa));
    kly_kdl_prop(doc, n, "zone-b", kly_kdl_str(doc, fb));
    if (l.one_way) kly_kdl_prop(doc, n, "one-way", kly_kdl_bool(true));
    kly_project_write_unlock(ed->project);
}

static bool remove_from(KlyEditor *ed, KlyKdlDoc *doc, uint64_t guid) {
    KlyKdlNode *prev = NULL;
    for (KlyKdlNode *n = doc->root.first_child; n; prev = n, n = n->next) {
        EdPortalLink l;
        if (!parse_link(ed, n, &l) || (l.a != guid && l.b != guid)) continue;
        kly_project_write_lock(ed->project);
        if (prev) prev->next = n->next;
        else doc->root.first_child = n->next;
        if (doc->root.last_child == n) doc->root.last_child = prev;
        doc->root.child_count--;
        n->next = NULL;
        kly_project_write_unlock(ed->project);
        return true;
    }
    return false;
}

static bool erase_link(KlyEditor *ed, uint64_t guid) {
    for (uint32_t i = 0; i < kly_project_world_count(ed->project); i++)
        if (remove_from(ed, kly_world_extras(kly_project_world_at(ed->project, i)), guid)) return true;
    return remove_from(ed, kly_project_link_extras(ed->project), guid);
}

/* ---- undoable link edits ---- */

typedef struct LinkCmd {
    KlyEditor *ed;
    bool had_before, has_after;
    EdPortalLink before, after;
} LinkCmd;

static void link_apply(KlyEditor *ed, bool rm, EdPortalLink r, bool add, EdPortalLink a) {
    if (rm) erase_link(ed, r.a);
    if (add) write_link(ed, a);
    if (ed->portals) ed->portals->index_frame = 0;
}
static void link_redo(void *d) {
    LinkCmd *c = d;
    link_apply(c->ed, c->had_before, c->before, c->has_after, c->after);
}
static void link_undo(void *d) {
    LinkCmd *c = d;
    link_apply(c->ed, c->has_after, c->after, c->had_before, c->before);
}

static void link_edit(KlyEditor *ed, const char *label, const EdPortalLink *before, const EdPortalLink *after) {
    LinkCmd *c = KLY_NEW(LinkCmd);
    c->ed = ed;
    if (before) c->had_before = true, c->before = *before;
    if (after) c->has_after = true, c->after = *after;
    link_redo(c);
    kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = label, .redo = link_redo, .undo = link_undo, .free = kly_free,
                                                   .data = c });
}

bool kly_editor_link_portals(KlyEditor *ed, uint64_t a, uint64_t b, bool one_way) {
    if (!ed->project) return false;
    if (!a || !b || a == b) {
        ed_toast(ed, "A link needs two different portals");
        return false;
    }
    const EdPortalEntry *ea = entry_find(ed, a);
    KlyZoneKey za = ea ? ea->zone : 0;
    const EdPortalEntry *eb = entry_find(ed, b);
    KlyZoneKey zb = eb ? eb->zone : 0;
    if (!za || !zb) {
        ed_toast(ed, "Both portals must be in a zone of the project (save a new zone first)");
        return false;
    }
    if (link_find(ed, a, NULL) || link_find(ed, b, NULL)) {
        ed_toast(ed, "A portal takes part in one link: unlink it first");
        return false;
    }
    EdPortalLink l = { a, b, za, zb, one_way };
    link_edit(ed, "Link portals", NULL, &l);
    char la[200], lb[200];
    ed_toast(ed, KUI_ICON_LINK " Linked %s %s %s", ed_portal_label(ed, a, la, sizeof la), one_way ? "->" : "<->",
             ed_portal_label(ed, b, lb, sizeof lb));
    return true;
}

bool kly_editor_unlink_portal(KlyEditor *ed, uint64_t portal) {
    EdPortalLink l;
    if (!ed->project || !link_find(ed, portal, &l)) return false;
    link_edit(ed, "Unlink portals", &l, NULL);
    return true;
}

bool kly_editor_portal_set_one_way(KlyEditor *ed, uint64_t portal, bool one_way) {
    EdPortalLink l;
    if (!ed->project || !link_find(ed, portal, &l)) return false;
    if (l.one_way == one_way && (!one_way || l.a == portal)) return true;
    EdPortalLink n = l;
    n.one_way = one_way;
    if (one_way && n.a != portal) { /* the source is the portal asked for */
        n.b = n.a;
        n.zb = n.za;
        n.a = portal;
        n.za = l.a == portal ? l.za : l.zb;
    }
    link_edit(ed, one_way ? "One-way link" : "Two-way link", &l, &n);
    return true;
}

uint32_t kly_editor_portal_link_count(KlyEditor *ed) {
    EdPortalLinkVec v = { 0 };
    ed_portal_links(ed, &v);
    uint32_t n = v.len;
    kly_vec_free(&v);
    return n;
}

bool kly_editor_portal_link_at(KlyEditor *ed, uint32_t i, KlyEditorPortalLink *out) {
    EdPortalLinkVec v = { 0 };
    ed_portal_links(ed, &v);
    bool ok = i < v.len;
    if (ok) *out = (KlyEditorPortalLink){ v.data[i].a, v.data[i].b, v.data[i].za, v.data[i].zb, v.data[i].one_way };
    kly_vec_free(&v);
    return ok;
}

bool kly_editor_portal_link_find(KlyEditor *ed, uint64_t portal, KlyEditorPortalLink *out) {
    EdPortalLink l;
    if (!ed->project || !link_find(ed, portal, &l)) return false;
    if (out) *out = (KlyEditorPortalLink){ l.a, l.b, l.za, l.zb, l.one_way };
    return true;
}

/* ---- the link tool ---- */

static uint64_t selected_portal(KlyEditor *ed) {
    if (!ed->selected || !kly_entity_alive(ed->ecs, ed->selected) || !kly_has(ed->ecs, ed->selected, KlyPortal)) return 0;
    return kly_portal_guid(ed->ecs, ed->selected);
}

bool kly_editor_portal_link_tool(KlyEditor *ed, uint64_t from, bool one_way) {
    if (!ed->project) return false;
    if (!from) from = selected_portal(ed);
    if (!from || !entry_find(ed, from)) {
        ed_toast(ed, "Select a portal to link first");
        return false;
    }
    EdPortals *s = state(ed);
    s->link_from = from;
    s->link_one_way = one_way;
    return true;
}

uint64_t kly_editor_portal_link_tool_from(const KlyEditor *ed) { return ed->portals ? ed->portals->link_from : 0; }

bool ed_portal_link_picking(const KlyEditor *ed) { return ed->portals && ed->portals->link_from; }

void ed_portal_link_pick(KlyEditor *ed, KlyEntity e) {
    EdPortals *s = state(ed);
    if (!s->link_from || !e) return;
    if (!kly_has(ed->ecs, e, KlyPortal)) {
        ed_toast(ed, "That isn't a portal: pick an entity with KlyPortal (Esc cancels)");
        return;
    }
    uint64_t b = kly_portal_guid(ed->ecs, e);
    if (b == s->link_from) return;
    uint64_t a = s->link_from;
    s->link_from = 0;
    kly_editor_link_portals(ed, a, b, s->link_one_way);
}

/* ---- Add Portal ---- */

KlyEntity kly_editor_add_portal(KlyEditor *ed, uint64_t model, uint32_t face, KlyVec3 local_pos) {
    if (!ed->project || face >= kly_editor_model_portal_faces(ed, model)) {
        ed_toast(ed, "That model has no portal face %u (is it cooked?)", face);
        return 0;
    }
    KlyZoneKey z = ed_zones_materialize_active(ed);
    if (!z) return 0;
    /* Stand the frame on the point: its bounds' bottom at local_pos.y. */
    KlyAabb mb;
    KlyVec3 pos = local_pos;
    if (ed_mesh_bounds(ed, model, 0, &mb)) pos.y -= mb.min.y;
    KlyEcs *ecs = ed->ecs;
    KlyEntity e = kly_entity_new(ecs);
    kly_entity_set_guid(ecs, e, kly_guid_random()); // determinism: editor authoring GUID
    kly_entity_set_name(ecs, e, "portal");
    kly_ensure(ecs, e, KlyTransform)->pos = pos;
    KlyPortal *pt = kly_ensure(ecs, e, KlyPortal);
    pt->mesh = model;
    pt->face = face;
    KlyStaticMesh *sm = kly_ensure(ecs, e, KlyStaticMesh);
    sm->asset = model;
    sm->mesh = 0;
    /* a static body of the frame's triangles: you walk round the stones and
     * through the opening (the face is a portal, never a wall) */
    KlyRigidBody *rb = kly_ensure(ecs, e, KlyRigidBody);
    rb->motion = KLY_MOTION_STATIC;
    rb->friction = 0.5f;
    rb->gravity_factor = 1.0f;
    rb->allow_sleeping = true;
    KlyCollider *col = kly_ensure(ecs, e, KlyCollider);
    col->type = KLY_SHAPE_MESH;
    col->asset = model;
    kly_add_id(ecs, e, kly_pair(KLY_ID(InZone), kly_world_zone_entity(ed->zones.world, z)));
    bool blocked = false;
    ed_place_entity(ed, e, pos, &blocked);
    ed->vp.blocked_faces = 0;
    kly_undo_record_created(ed->undo, e);
    ed_zones_mark_dirty(ed, z);
    ed->selected = e;
    if (ed->portals) ed->portals->index_frame = 0;
    if (blocked) ed_toast(ed, "Placed the portal at the edge of the placement limit");
    return e;
}

/* ---- Look through ---- */

static bool entry_frame(KlyEditor *ed, const EdPortalEntry *e, KlyPortalFrame *out) {
    KlyPortalFace f;
    if (!portal_face(ed, e->mesh, e->face, &f)) return false;
    *out = kly_portal_frame_from(e->xf, &f);
    return true;
}

static KlyVec3 frame_front(const KlyPortalFrame *f) { return kly_quat_rotate(f->pose.rot, kly_v3(0, 0, -1)); }

bool kly_editor_portal_look_through(KlyEditor *ed, uint64_t portal) {
    EdPortalLink l;
    if (!ed->project || !link_find(ed, portal, &l)) {
        ed_toast(ed, "This portal isn't linked");
        return false;
    }
    uint64_t other = l.a == portal ? l.b : l.a;
    const EdPortalEntry *src = entry_find(ed, portal);
    EdPortalEntry dst_copy;
    const EdPortalEntry *dst = entry_find(ed, other);
    if (!src || !dst) {
        ed_toast(ed, "The linked portal isn't in any zone of the project");
        return false;
    }
    dst_copy = *dst;
    KlyPortalFrame fs, fd;
    if (!entry_frame(ed, src, &fs) || !entry_frame(ed, &dst_copy, &fd)) {
        ed_toast(ed, "The portals' models aren't cooked yet");
        return false;
    }
    /* Stand 4 m in front of the portal, looking into it, and carry that
     * view through the link: the virtual camera the runtime renders the
     * portal with. It starts behind the partner, so move it forward to
     * just in front of the partner's face. */
    KlyVec3 fr = frame_front(&fs);
    KlyVec3 eye = kly_v3_add(fs.pose.pos, kly_v3_scale(fr, 4.0f));
    KlyVec3 dir = kly_v3_neg(fr);
    KlyPortalXf xf = kly_portal_link_xf(fs.pose, fd.pose);
    KlyVec3 p = kly_portal_xf_point(xf, eye), d = kly_v3_norm(kly_portal_xf_dir(xf, dir));
    KlyVec3 nd = frame_front(&fd);
    float sdist = kly_v3_dot(kly_v3_sub(p, fd.pose.pos), nd), along = kly_v3_dot(d, nd);
    if (sdist < 0.3f && along > 1e-3f) p = kly_v3_add(p, kly_v3_scale(d, (0.3f - sdist) / along));
    KlyWorld *w = kly_project_world(ed->project, dst_copy.world);
    if (!w) return false;
    if (!kly_editor_set_active_zone(ed, kly_world_key(w), kly_world_zone_anchor(w, dst_copy.zone))) return false;
    ed->vp.cam.pos = p;
    ed->vp.cam.pitch = asinf(KLY_CLAMP(d.y, -1.0f, 1.0f));
    ed->vp.cam.yaw = atan2f(-d.x, -d.z);
    char lb[200];
    ed_toast(ed, KUI_ICON_EYE " Through the portal: %s", ed_portal_label(ed, other, lb, sizeof lb));
    return true;
}

/* ---- viewport ---- */

static int surface_cmp(const void *a, const void *b) {
    uint64_t x = ((const KlyPortalSurface *)a)->guid, y = ((const KlyPortalSurface *)b)->guid;
    return x < y ? -1 : x > y;
}

static bool entry_surface(KlyEditor *ed, const EdPortalEntry *e, KlyWorld **w, KlyIVec3 *anchor, KlyPortalFrame *f) {
    *w = ed->project ? kly_project_world(ed->project, e->world) : NULL;
    KlyZoneKey z = *w ? kly_world_zone_resolve(*w, e->zone) : 0;
    if (!z || !entry_frame(ed, e, f)) return false;
    *anchor = kly_world_zone_anchor(*w, z);
    return true;
}

void ed_portal_surfaces(KlyEditor *ed, EdPortalSurfaceVec *out) {
    kly_vec_clear(out);
    if (!ed->project || !ed->zones.world) return;
    index_rebuild(ed);
    EdPortalLinkVec links = { 0 };
    ed_portal_links(ed, &links);
    kly_vec_foreach(EdPortalLink, l, &links) {
        for (int end = 0; end < 2; end++) {
            uint64_t me = end ? l->b : l->a, other = end ? l->a : l->b;
            const EdPortalEntry *src = entry_find(ed, me);
            if (!src || !src->loaded) continue;
            EdPortalEntry s_copy = *src; /* entry_find may rebuild the index */
            const EdPortalEntry *dst = entry_find(ed, other);
            if (!dst) continue;
            EdPortalEntry d_copy = *dst;
            KlyWorld *sw, *dw;
            KlyIVec3 sa, da;
            KlyPortalFrame fs, fd;
            if (!entry_surface(ed, &s_copy, &sw, &sa, &fs) || sw != ed->zones.world) continue;
            if (!entry_surface(ed, &d_copy, &dw, &da, &fd)) continue;
            if (!ed_zones_find(ed, kly_world_zone_resolve(sw, s_copy.zone))) continue;
            uint32_t flags = KLY_PORTAL_LINKED | (l->one_way ? KLY_PORTAL_ONE_WAY : 0u);
            if (!l->one_way || end == 0) flags |= KLY_PORTAL_SOURCE;
            kly_vec_push(out, ((KlyPortalSurface){ me, other, sw, sa, kly_world_cell_size(sw), fs,
                                                   kly_portal_link_xf(fs.pose, fd.pose), flags, KLY_PORTAL_QUALITY_DEFAULT }));
            /* a partner in another world: its surface is the exit the view
             * looks out of (its zone is loaded read-only for it); views are
             * never planned from there */
            if (dw != sw) {
                bool have = false;
                kly_vec_foreach(KlyPortalSurface, x, out) have |= x->guid == other;
                if (!have)
                    kly_vec_push(out, ((KlyPortalSurface){ other, me, dw, da, kly_world_cell_size(dw), fd,
                                                           kly_portal_link_xf(fd.pose, fs.pose), KLY_PORTAL_LINKED,
                                                           KLY_PORTAL_QUALITY_DEFAULT }));
            }
        }
    }
    kly_vec_free(&links);
    if (out->len > 1) qsort(out->data, out->len, sizeof out->data[0], surface_cmp);
}

static int key_cmp(const void *a, const void *b) {
    KlyZoneKey x = *(const KlyZoneKey *)a, y = *(const KlyZoneKey *)b;
    return x < y ? -1 : x > y;
}

void ed_portal_foreign_zones(KlyEditor *ed, EdZoneKeyVec *out) {
    kly_vec_clear(out);
    if (!ed->project || !ed->zones.world) return;
    /* zones may have loaded since this frame's index (ed_zones_refresh) */
    if (ed->portals) ed->portals->index_frame = 0;
    index_rebuild(ed);
    EdPortalLinkVec links = { 0 };
    ed_portal_links(ed, &links);
    kly_vec_foreach(EdPortalLink, l, &links) {
        for (int end = 0; end < 2; end++) {
            const EdPortalEntry *src = entry_find(ed, end ? l->b : l->a);
            if (!src || !src->loaded || strcmp(src->world, kly_world_key(ed->zones.world)) != 0) continue;
            if (l->one_way && end == 1) continue; /* only the source end looks through */
            KlyWorld *sw = ed->zones.world;
            KlyZoneKey sz = kly_world_zone_resolve(sw, src->zone);
            EdResident *sr = sz ? ed_zones_find(ed, sz) : NULL;
            if (!sr || sr->foreign) continue;
            const EdPortalEntry *dst = entry_find(ed, end ? l->a : l->b);
            KlyWorld *dw = dst ? kly_project_world(ed->project, dst->world) : NULL;
            KlyZoneKey dz = dw && dw != sw ? kly_world_zone_resolve(dw, dst->zone) : 0;
            if (!dz) continue;
            bool have = false;
            kly_vec_foreach(KlyZoneKey, k, out) have |= *k == dz;
            if (!have) kly_vec_push(out, dz);
        }
    }
    kly_vec_free(&links);
    if (out->len > 1) qsort(out->data, out->len, sizeof out->data[0], key_cmp);
}

void ed_portal_overlay(KlyEditor *ed, void *draw_list) {
    ImDrawList *dl = draw_list;
    if (!ed->project || !ed->zones.world) return;
    EdPortalLinkVec links = { 0 };
    ed_portal_links(ed, &links);
    KlyQuery *q = kly_query_new(ed->ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(KlyPortal), KLY_ACCESS_READ },
                                                                    { KLY_ID(KlyTransform), KLY_ACCESS_READ } } });
    for (KlyIter it = kly_query_iter(ed->ecs, q); kly_query_next(&it);) {
        const KlyPortal *pt = kly_field(&it, KlyPortal, 0);
        const KlyTransform *t = kly_field(&it, KlyTransform, 1);
        for (uint32_t i = 0; i < it.count; i++) {
            KlyEntity e = it.entities[i];
            KlyZoneKey z = ed_entity_zone(ed, e);
            KlyWorld *w = NULL;
            if (!z || !kly_project_zone_resolve(ed->project, z, &w) || w != ed->zones.world) continue;
            EdResident *r = ed_zones_find(ed, z);
            if (!r || !r->loaded) continue;
            KlyPortalFace f;
            if (!portal_face(ed, pt[i].mesh, pt[i].face, &f)) continue;
            KlyPortalFrame fr = kly_portal_frame_from(t[i], &f);
            KlyVec3 off = ed_zone_offset(ed, r->anchor);
            KlyVec3 c = kly_v3_add(fr.pose.pos, off);
            KlyVec3 rx = kly_quat_rotate(fr.pose.rot, kly_v3(fr.half_extents.x, 0, 0));
            KlyVec3 uy = kly_quat_rotate(fr.pose.rot, kly_v3(0, fr.half_extents.y, 0));
            uint64_t guid = kly_portal_guid(ed->ecs, e);
            const EdPortalLink *lk = NULL;
            kly_vec_foreach(EdPortalLink, l, &links) if (l->a == guid || l->b == guid) lk = l;
            bool sel = e == ed->selected, picking = ed->portals && ed->portals->link_from == guid;
            ImU32 col = lk ? tc(ed, ED_COL_SUCCESS) : tc(ed, ED_COL_WARNING);
            if (sel || picking) col = tc(ed, ED_COL_ACCENT_HOVER);
            KlyVec3 q4[4] = { kly_v3_sub(kly_v3_sub(c, rx), uy), kly_v3_sub(kly_v3_add(c, rx), uy),
                              kly_v3_add(kly_v3_add(c, rx), uy), kly_v3_add(kly_v3_sub(c, rx), uy) };
            float thick = sel ? 3.0f : 2.0f;
            for (int k = 0; k < 4; k++) ed_viewport_line(ed, dl, q4[k], q4[(k + 1) % 4], col, thick);
            /* the front: where you walk in */
            KlyVec3 front = kly_quat_rotate(fr.pose.rot, kly_v3(0, 0, -1));
            KlyVec3 tip = kly_v3_add(c, kly_v3_scale(front, 0.9f));
            ed_viewport_line(ed, dl, c, tip, col, thick);
            ed_viewport_line(ed, dl, tip, kly_v3_add(kly_v3_sub(tip, kly_v3_scale(front, 0.25f)), kly_v3_scale(rx, 0.15f / KLY_MAX(fr.half_extents.x, 0.01f))), col, thick);
            ed_viewport_line(ed, dl, tip, kly_v3_sub(kly_v3_sub(tip, kly_v3_scale(front, 0.25f)), kly_v3_scale(rx, 0.15f / KLY_MAX(fr.half_extents.x, 0.01f))), col, thick);
            if (lk && lk->one_way && lk->b == guid) /* the far end of a window: a cross */
                ed_viewport_line(ed, dl, q4[0], q4[2], col, 1.0f), ed_viewport_line(ed, dl, q4[1], q4[3], col, 1.0f);
            /* where it leads */
            float sx, sy;
            if (ed_viewport_project(ed, kly_v3_add(c, uy), &sx, &sy)) {
                char text[256], lb[200];
                if (lk) {
                    uint64_t other = lk->a == guid ? lk->b : lk->a;
                    const char *arrow = lk->one_way ? (lk->a == guid ? "-> " : "<- ") : "<-> ";
                    snprintf(text, sizeof text, "%s%s", arrow, ed_portal_label(ed, other, lb, sizeof lb));
                } else {
                    snprintf(text, sizeof text, "not linked");
                }
                ImVec2 ts = igCalcTextSize(text, NULL, false, -1);
                ImDrawList_AddRectFilled(dl, ed_v2(sx - ts.x * 0.5f - 4, sy - ts.y - 6), ed_v2(sx + ts.x * 0.5f + 4, sy - 2),
                                         ed_alpha(tc(ed, ED_COL_BG), 0.75f), 3, 0);
                ImDrawList_AddText_Vec2(dl, ed_v2(sx - ts.x * 0.5f, sy - ts.y - 4), col, text, NULL);
                char an[64];
                snprintf(an, sizeof an, "viewport.portal.%llu", (unsigned long long)guid);
                ed_kui_anchor_rect(an, sx - ts.x * 0.5f, sy - ts.y - 6, ts.x, ts.y);
            }
        }
    }
    kly_query_free(ed->ecs, q);
    kly_vec_free(&links);
    if (ed->portals && ed->portals->link_from) {
        char lb[200], text[300];
        snprintf(text, sizeof text, KUI_ICON_LINK "  Linking %s: click the portal to link it to (any zone or world; Esc cancels)",
                 ed_portal_label(ed, ed->portals->link_from, lb, sizeof lb));
        ImDrawList_AddText_Vec2(dl, ed_v2(ed->vp.x + 10, ed->vp.y + ed->vp.h - igGetTextLineHeight() - 10),
                                tc(ed, ED_COL_ACCENT_HOVER), text, NULL);
        if (igIsKeyPressed_Bool(ImGuiKey_Escape, false)) ed->portals->link_from = 0;
    }
}

/* ---- pickers ---- */

typedef struct PortalSrc {
    KlyVec(uint64_t) ids;
    KlyVec(char *) names;
} PortalSrc;
static uint32_t ps_count(void *u) { return ((PortalSrc *)u)->ids.len; }
static const char *ps_name(void *u, uint32_t i) { return ((PortalSrc *)u)->names.data[i]; }
static uint64_t ps_id(void *u, uint32_t i) { return ((PortalSrc *)u)->ids.data[i]; }
static void ps_fill(KlyEditor *ed, PortalSrc *s, uint64_t except) {
    index_rebuild(ed);
    kly_vec_foreach(EdPortalEntry, e, &state(ed)->index) {
        if (e->guid == except) continue;
        char lb[200];
        kly_vec_push(&s->ids, e->guid);
        kly_vec_push(&s->names, kly_strdup(ed_portal_label(ed, e->guid, lb, sizeof lb)));
    }
}
static void ps_free(PortalSrc *s) {
    kly_vec_foreach(char *, n, &s->names) kly_free(*n);
    kly_vec_free(&s->names);
    kly_vec_free(&s->ids);
}

/* ---- Inspector: the KlyPortal section's link ---- */

void ed_portal_inspector(KlyEditor *ed, KlyEntity e, bool locked) {
    uint64_t guid = kly_portal_guid(ed->ecs, e);
    if (!guid) return;
    EdPortalLink l;
    bool linked = link_find(ed, guid, &l);
    uint64_t partner = linked ? (l.a == guid ? l.b : l.a) : 0;
    igPushID_Str("portal_link");
    if (kui_props_begin("link")) {
        PortalSrc src = { 0 };
        ps_fill(ed, &src, guid);
        KuiPickSource ks = { ps_count, ps_name, ps_id, &src };
        uint64_t v = partner;
        if (locked) igBeginDisabled(true);
        if (kui_prop_asset("Linked to", &v, &ks) && v != partner) {
            kly_undo_begin(ed->undo, "Link portals");
            if (linked) kly_editor_unlink_portal(ed, guid);
            if (v) kly_editor_link_portals(ed, guid, v, linked && l.one_way);
            kly_undo_end(ed->undo);
        }
        ed_kui_anchor("inspector.portal.link");
        if (linked) {
            bool ow = l.one_way;
            if (kui_prop_bool(l.one_way && l.b == guid ? "One-way (from the partner)" : "One-way", &ow))
                kly_editor_portal_set_one_way(ed, guid, ow);
            ed_kui_anchor("inspector.portal.one_way");
        }
        if (locked) igEndDisabled();
        ps_free(&src);
        kui_props_end();
    }
    if (!locked) {
        bool armed = ed->portals && ed->portals->link_from == guid;
        if (kui_button(armed ? KUI_ICON_CROSSHAIRS " Picking... (Esc)" : KUI_ICON_CROSSHAIRS " Pick partner")) {
            if (armed) ed->portals->link_from = 0;
            else if (linked) ed_toast(ed, "Unlink this portal first");
            else kly_editor_portal_link_tool(ed, guid, false);
        }
        ed_kui_anchor("inspector.portal.pick");
        if (igIsItemHovered(0)) igSetTooltip("Click the portal to link this one to, in the viewport or the outliner (switch zone or world first as needed)");
        if (linked) {
            igSameLine(0, 4);
            if (kui_button(KUI_ICON_TRASH " Unlink")) kly_editor_unlink_portal(ed, guid);
            ed_kui_anchor("inspector.portal.unlink");
        }
    }
    if (linked) {
        igSameLine(0, 4);
        if (kui_button(KUI_ICON_EYE " Look through")) kly_editor_portal_look_through(ed, guid);
        ed_kui_anchor("inspector.portal.look");
    }
    igPopID();
}

/* ---- Add Portal (Edit menu) ---- */

void ed_portal_add_request(KlyEditor *ed) { state(ed)->add_request = true; }

typedef struct ModelSrc {
    KlyVec(uint64_t) ids;
    KlyVec(char *) names;
} ModelSrc;

void ed_portals_frame(KlyEditor *ed) {
    EdPortals *s = ed->portals;
    if (!s || !ed->project) return;
    if (s->add_request) {
        igOpenPopup_Str("Add Portal##portal", 0);
        s->add_request = false;
    }
    if (!igBeginPopupModal("Add Portal##portal", NULL, ImGuiWindowFlags_AlwaysAutoResize)) return;
    kui_text_dim("A model with a portal face (a glTF primitive marked KLY_PORTAL) becomes a portal\n"
                 "in the active zone, in front of the camera: its frame, a static collider of its\n"
                 "mesh (the opening stays open), and the face that shows the linked view.");
    /* models with portal faces */
    PortalSrc src = { 0 };
    KlyAssetDb *db = kly_editor_assets(ed);
    for (uint32_t i = 0; db && i < kly_assets_count(db); i++) {
        KlyAssetInfo info;
        if (!kly_assets_at(db, i, &info) || info.type != KLY_ASSET_MODEL) continue;
        if (!kly_editor_model_portal_faces(ed, info.ref)) continue;
        kly_vec_push(&src.ids, info.ref);
        kly_vec_push(&src.names, kly_strdup(info.path));
    }
    if (!s->add_model && src.ids.len) s->add_model = src.ids.data[0];
    if (kui_props_begin("add_portal")) {
        KuiPickSource ks = { ps_count, ps_name, ps_id, &src };
        kui_prop_asset("Model", &s->add_model, &ks);
        ed_kui_anchor("portal.add.model");
        uint32_t faces = kly_editor_model_portal_faces(ed, s->add_model);
        int64_t f = s->add_face;
        if (faces > 1 && kui_prop_int("Face", &f, 0, (int64_t)faces - 1, NULL)) s->add_face = (uint32_t)f;
        if (s->add_face >= KLY_MAX(faces, 1u)) s->add_face = 0;
        kui_props_end();
    }
    if (!src.ids.len) kui_text_accent(KUI_ICON_WARNING " No cooked model has a portal face yet.");
    bool ok = s->add_model && kly_editor_model_portal_faces(ed, s->add_model) > 0;
    if (!ok) igBeginDisabled(true);
    if (kui_button(KUI_ICON_PLUS " Add Portal")) {
        KlyVec3 ro = ed->vp.cam.pos, rd;
        ed_viewport_ray(ed, ed->vp.x + ed->vp.w * 0.5f, ed->vp.y + ed->vp.h * 0.5f, &ro, &rd);
        kly_editor_add_portal(ed, s->add_model, s->add_face, ed_surface_point(ed, ro, rd));
        igCloseCurrentPopup();
    }
    ed_kui_anchor("portal.add.ok");
    if (!ok) igEndDisabled();
    igSameLine(0, 6);
    if (kui_button("Cancel")) igCloseCurrentPopup();
    ps_free(&src);
    igEndPopup();
}

/* ---- Links panel ---- */

void ed_links_panel(KlyEditor *ed, void *user) {
    (void)user;
    if (!ed->project) return;
    EdPortals *s = state(ed);
    kui_heading(KUI_ICON_LINK "  Portal links");
    kui_text_dim("Two portals seen through and walked through, in any zones and worlds.");
    PortalSrc src = { 0 };
    ps_fill(ed, &src, 0);
    if (kui_props_begin("link_portals")) {
        KuiPickSource ks = { ps_count, ps_name, ps_id, &src };
        kui_prop_asset("Portal A", &s->pick_a, &ks);
        ed_kui_anchor("links.portal_a");
        kui_prop_asset("Portal B", &s->pick_b, &ks);
        ed_kui_anchor("links.portal_b");
        kui_prop_bool("One-way (A shows B)", &s->pick_one_way);
        kui_props_end();
    }
    if (kui_button(KUI_ICON_LINK " Link portals") && kly_editor_link_portals(ed, s->pick_a, s->pick_b, s->pick_one_way))
        s->pick_a = s->pick_b = 0;
    ed_kui_anchor("links.link");
    ps_free(&src);
    EdPortalLinkVec links = { 0 };
    ed_portal_links(ed, &links);
    if (!links.len) kui_text_dim("No portal links yet.");
    kly_vec_foreach(EdPortalLink, l, &links) {
        char la[200], lb[200], an[96];
        igPushID_Int((int)(l->a ^ (l->a >> 32)));
        if (igSmallButton(KUI_ICON_TRASH)) {
            kly_editor_unlink_portal(ed, l->a);
            igPopID();
            break;
        }
        snprintf(an, sizeof an, "links.unlink.%llu", (unsigned long long)l->a);
        ed_kui_anchor(an);
        igSameLine(0, 4);
        if (igSmallButton(l->one_way ? "One-way" : "Two-way")) {
            kly_editor_portal_set_one_way(ed, l->a, !l->one_way);
            igPopID();
            break;
        }
        igSameLine(0, 4);
        if (igSmallButton(KUI_ICON_EYE)) kly_editor_portal_look_through(ed, l->a);
        igSameLine(0, 8);
        igPushStyleColor_U32(ImGuiCol_Text, tc(ed, ED_COL_SUCCESS));
        kui_text("%s %s %s", ed_portal_label(ed, l->a, la, sizeof la), l->one_way ? "->" : "<->",
                 ed_portal_label(ed, l->b, lb, sizeof lb));
        igPopStyleColor(1);
        igPopID();
    }
    kly_vec_free(&links);

    igSpacing();
    kui_heading(KUI_ICON_LINK "  Zone links");
    kui_text_dim("Explicit edges of the zone graph: what loads with what (the Zone Map's Add link).");
    bool any = false;
    for (uint32_t wi = 0; wi < kly_project_world_count(ed->project); wi++) {
        KlyWorld *w = kly_project_world_at(ed->project, wi);
        for (uint32_t zi = 0; zi < kly_world_zone_count(w); zi++) {
            KlyZoneKey z = kly_world_zone_at(w, zi);
            KlyZoneEdgeVec v = { 0 };
            kly_project_zone_edges(ed->project, z, &v);
            bool stop = false;
            kly_vec_foreach(KlyZoneEdge, e, &v) {
                if (!(e->sources & KLY_EDGE_EXPLICIT)) continue;
                any = true;
                char fa[KLY_ZONE_FQID_MAX], fb[KLY_ZONE_FQID_MAX], an[KLY_ZONE_FQID_MAX * 2 + 32];
                kly_world_zone_fqid(w, z, fa, sizeof fa);
                if (e->to_world) kly_world_zone_fqid(e->to_world, e->to, fb, sizeof fb);
                else snprintf(fb, sizeof fb, "?");
                igPushID_Str(fa);
                igPushID_Str(fb);
                KlyZoneKey to = e->to;
                bool full = e->level == KLY_EDGE_FULL;
                if (igSmallButton(KUI_ICON_TRASH)) {
                    ed_clear_edge(ed, z, to);
                    stop = true;
                }
                snprintf(an, sizeof an, "links.zone.remove.%s.%s", fa, fb);
                ed_kui_anchor(an);
                if (!stop) {
                    igSameLine(0, 4);
                    if (igSmallButton(full ? "Full" : "LOD")) {
                        ed_set_edge(ed, z, to, full ? KLY_EDGE_LOD : KLY_EDGE_FULL, false);
                        stop = true;
                    }
                }
                if (!stop) {
                    igSameLine(0, 8);
                    igPushStyleColor_U32(ImGuiCol_Text, tc(ed, ED_COL_EDGE_OVERRIDE));
                    kui_text("%s -> %s", fa, fb);
                    igPopStyleColor(1);
                }
                igPopID();
                igPopID();
                if (stop) break;
            }
            kly_vec_free(&v);
            if (stop) return;
        }
    }
    if (!any) kui_text_dim("No explicit zone links.");
}
