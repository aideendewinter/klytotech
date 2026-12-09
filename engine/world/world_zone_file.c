/* Zone files (.kzone): the entities of one zone through reflection, plus
 * generator state and named sections owned by other modules.
 *
 *   zone "x+0000.y+0000.z+0000" world="Main"
 *   generator seed=42 version=3
 *   entity 7311 {
 *       Health current=50.0 max=100.0 invulnerable=#false
 *       Enemy
 *       pair "ChildOf" 9120
 *   }
 *   section "tiles" { ... }
 *
 * Nothing a file holds is lost by reading and writing it back: components
 * and relationships this ECS can't read (an unregistered type, a pair
 * whose target isn't loaded) stay on their entity as KDL (KlyZoneRaw) and
 * are written back in their place; sections nobody registered stay with
 * the zone.
 */
#include "world_internal.h"

#include <stdlib.h>

bool kly_project_register_zone_section(KlyProject *p, const KlyZoneSectionDesc *desc) {
    if (!desc->name || !desc->name[0]) return false;
    kly_vec_foreach(KlyZoneSectionDesc, s, &p->sections) if (strcmp(s->name, desc->name) == 0) {
        kly_log_error("zone sections: \"%s\" registered twice", desc->name);
        return false;
    }
    KlyZoneSectionDesc d = *desc;
    d.name = kly_intern_c(desc->name);
    kly_vec_push(&p->sections, d);
    return true;
}

static const KlyZoneSectionDesc *find_section(const KlyProject *p, const char *name) {
    kly_vec_foreach(KlyZoneSectionDesc, s, &p->sections) if (strcmp(s->name, name) == 0) return s;
    return NULL;
}

typedef KlyVec(KlyEntity) EntityVec;

/* ---- kept data (KlyZoneRaw) ---- */

static const KlyFieldDesc raw_fields[] = { { .name = "kdl", .type = KLY_TYPE_STRING, .offset = 0, .read_only = true } };
static const KlyTypeDesc raw_desc = { .name = "KlyZoneRaw", .kind = KLY_KIND_STRUCT, .size = sizeof(KlyZoneRaw),
                                      .align = _Alignof(KlyZoneRaw), .fields = raw_fields, .field_count = 1 };

KlyId kly_zone_raw_component(KlyEcs *ecs, bool create) {
    KlyId id = kly_component_lookup(ecs, raw_desc.name);
    if (!id && create) id = kly_component_register(ecs, &(KlyComponentDesc){ .type = &raw_desc });
    return id;
}

static void node_text(const KlyKdlNode *n, KlyStrBuf *out) {
    KlyKdlDoc tmp;
    kly_kdl_init(&tmp);
    kdl_copy_node(&tmp, NULL, n);
    kly_kdl_write(&tmp.root, out);
    kly_kdl_free(&tmp);
}

/* Parses e's kept nodes into doc; false if it has none. */
static bool raw_parse(KlyEcs *ecs, KlyId raw_id, KlyEntity e, KlyKdlDoc *doc) {
    const KlyZoneRaw *r = raw_id ? kly_get_id(ecs, e, raw_id) : NULL;
    if (!r || !r->kdl || !r->kdl[0]) return false;
    if (!kly_kdl_parse(doc, kly_str(r->kdl))) {
        kly_log_error("zone file: kept data of entity %llu doesn't parse: %s",
                      (unsigned long long)kly_entity_guid(ecs, e), doc->error);
        return false;
    }
    return true;
}

static void raw_set(KlyEcs *ecs, KlyId raw_id, KlyEntity e, const KlyStrBuf *text) {
    if (!text->len) {
        if (kly_has_id(ecs, e, raw_id)) kly_remove_id(ecs, e, raw_id);
        return;
    }
    KlyZoneRaw *r = kly_ensure_id(ecs, e, raw_id);
    kly_free(r->kdl);
    r->kdl = kly_strdup(kly_sb_cstr(text));
}

uint32_t kly_zone_raw_names(KlyEcs *ecs, KlyEntity e, KlyPathList *out) {
    KlyId raw_id = kly_zone_raw_component(ecs, false);
    KlyKdlDoc d;
    kly_kdl_init(&d);
    uint32_t n = 0;
    if (raw_parse(ecs, raw_id, e, &d)) {
        kly_kdl_foreach_child(&d.root, c) {
            const char *rel;
            KlyStrBuf name = { 0 };
            if (strcmp(c->name, "pair") == 0 && kdl_str_arg(c, 0, &rel)) kly_sb_appendf(&name, "pair %s", rel);
            else kly_sb_append_c(&name, c->name);
            kly_vec_push(out, kly_strdup(kly_sb_cstr(&name)));
            kly_sb_free(&name);
            n++;
        }
    }
    kly_kdl_free(&d);
    return n;
}

/* Entities holding (InZone, zone_entity), in table order. */
static void zone_members(KlyEcs *ecs, KlyEntity zone_entity, EntityVec *out) {
    KlyQueryDesc qd = { 0 };
    qd.terms[0] = (KlyTerm){ kly_pair(KLY_ID(InZone), zone_entity), KLY_ACCESS_NONE, KLY_OPER_AND };
    KlyQuery *q = kly_query_new(ecs, &qd);
    for (KlyIter it = kly_query_iter(ecs, q); kly_query_next(&it);)
        for (uint32_t i = 0; i < it.count; ++i) kly_vec_push(out, it.entities[i]);
    kly_query_free(ecs, q);
}

static bool zone_io_begin(KlyWorld *w, KlyZoneKey key, Zone **z, KlyEcs **ecs) {
    *z = world_zone(w, key);
    *ecs = w->project->ecs;
    if (!*z) {
        kly_log_error("zone file: unknown zone %016llx in world %s", (unsigned long long)key, w->key);
        return false;
    }
    if (!*ecs || !(*z)->entity) {
        kly_log_error("zone file: the project has no ECS bound");
        return false;
    }
    return true;
}

/* ---- writing ---- */

typedef struct GuidEnt {
    uint64_t guid;
    KlyEntity e;
} GuidEnt;

static int guid_cmp(const void *a, const void *b) {
    uint64_t x = ((const GuidEnt *)a)->guid, y = ((const GuidEnt *)b)->guid;
    return x < y ? -1 : x > y;
}

typedef struct IdName {
    KlyId id;                 /* 0 for kept data */
    const char *name;         /* component or relation type name */
    uint64_t target_guid;     /* pairs */
    bool pair;
    const KlyKdlNode *raw;    /* kept data: the node to write back */
} IdName;
typedef KlyVec(IdName) IdNameVec;

static int id_name_cmp(const void *a, const void *b) {
    const IdName *x = a, *y = b;
    if (x->pair != y->pair) return x->pair ? 1 : -1;  /* components, then pairs */
    int r = strcmp(x->name, y->name);
    if (r) return r;
    return x->target_guid < y->target_guid ? -1 : x->target_guid > y->target_guid;
}

typedef struct CollectCtx {
    KlyEcs *ecs;
    IdNameVec *ids;
    KlyId raw_id;
} CollectCtx;

static void collect_id(KlyId id, void *user) {
    CollectCtx *c = user;
    KlyEcs *ecs = c->ecs;
    if (id == KLY_ID(KlyGuid) || (c->raw_id && id == c->raw_id)) return;
    if (kly_id_is_pair(id)) {
        KlyId rel = kly_pair_rel(id);
        if (rel == KLY_ID(InZone) || rel == KLY_ID(InWorld)) return;
        const KlyTypeDesc *t = kly_component_type(ecs, rel);
        KlyEntity target = kly_entity_from_index(ecs, kly_pair_target_index(id));
        uint64_t guid = target ? kly_entity_guid(ecs, target) : 0;
        if (!t || !guid) {
            kly_log_warn("zone file: dropping a relationship whose target has no GUID");
            return;
        }
        kly_vec_push(c->ids, (IdName){ id, t->name, guid, true, NULL });
        return;
    }
    const KlyTypeDesc *t = kly_component_type(ecs, id);
    if (t) kly_vec_push(c->ids, (IdName){ id, t->name, 0, false, NULL });
}

/* Kept nodes go where the writer would have put them (the file they came
 * from was sorted the same way), except where the entity holds the real
 * thing now: a component of that name, or an exclusive relationship. */
static void collect_raw(KlyEcs *ecs, KlyEntity e, const KlyKdlDoc *raw, IdNameVec *ids) {
    kly_kdl_foreach_child(&raw->root, n) {
        if (strcmp(n->name, "pair") == 0) {
            const char *rel;
            const KlyKdlValue *tv = kly_kdl_get_arg(n, 1);
            if (!kdl_str_arg(n, 0, &rel)) continue;
            KlyId rid = kly_component_lookup(ecs, rel);
            if (rid && (kly_component_flags(ecs, rid) & KLY_COMPONENT_EXCLUSIVE) && kly_target(ecs, e, rid, 0)) {
                kly_log_warn("zone file: entity %llu: kept pair \"%s\" replaced by the one it holds now",
                             (unsigned long long)kly_entity_guid(ecs, e), rel);
                continue;
            }
            kly_vec_push(ids, (IdName){ 0, rel, tv ? kly_kdl_as_uint(tv, 0) : 0, true, n });
            continue;
        }
        KlyId cid = kly_component_lookup(ecs, n->name);
        if (cid && kly_has_id(ecs, e, cid)) {
            kly_log_warn("zone file: entity %llu: kept component \"%s\" replaced by the one it holds now",
                         (unsigned long long)kly_entity_guid(ecs, e), n->name);
            continue;
        }
        kly_vec_push(ids, (IdName){ 0, n->name, 0, false, n });
    }
}

static uint64_t remap_to_guid(void *user, uint64_t e) {
    return e ? kly_entity_guid((KlyEcs *)user, e) : 0;
}

/* Whether a child's sibling order is the one a load gives it anyway: every
 * child of its parent is in this zone, and their orders are 0, 1, 2... in
 * GUID order, which is file order. Such orders are left out of the file, so
 * zones from before sibling orders save unchanged and a read-then-write
 * stays byte-identical. Otherwise every child of that parent writes its own. */
typedef struct SibImplied {
    KlyEntity parent;
    bool implied;
} SibImplied;
typedef KlyVec(SibImplied) SibImpliedVec;

static bool sibling_implied(KlyEcs *ecs, KlyEntity zone_entity, KlyEntity e, SibImpliedVec *cache) {
    KlyEntity parent = kly_target(ecs, e, KLY_ID(ChildOf), 0);
    if (!parent || !kly_has_id(ecs, e, KLY_ID(KlySibling))) return false;
    kly_vec_foreach(SibImplied, c, cache) if (c->parent == parent) return c->implied;
    uint32_t n = kly_children_of(ecs, parent, NULL, 0);
    KlyEntity *kids = n ? kly_alloc(sizeof(KlyEntity) * n) : NULL;
    if (n) kly_children_of(ecs, parent, kids, n);
    bool implied = true;
    uint64_t prev = 0;
    for (uint32_t i = 0; i < n && implied; i++) {
        const KlySibling *sb = kly_get_id(ecs, kids[i], KLY_ID(KlySibling));
        uint64_t g = kly_entity_guid(ecs, kids[i]);
        implied = sb && sb->order == i && g && (i == 0 || g > prev) &&
                  kly_target(ecs, kids[i], KLY_ID(InZone), 0) == zone_entity;
        prev = g;
    }
    kly_free(kids);
    kly_vec_push(cache, ((SibImplied){ parent, implied }));
    return implied;
}

static void write_entity(KlyEcs *ecs, const KlySerialCtx *ctx, KlyKdlDoc *d, GuidEnt ge, bool skip_sibling) {
    KlyKdlNode *n = kly_kdl_add(d, NULL, "entity");
    kly_kdl_arg(d, n, kly_kdl_uint(ge.guid));
    IdNameVec ids = { 0 };
    KlyId raw_id = kly_zone_raw_component(ecs, false);
    CollectCtx cc = { ecs, &ids, raw_id };
    kly_entity_each_id(ecs, ge.e, collect_id, &cc);
    if (skip_sibling)
        for (uint32_t i = 0; i < ids.len; i++)
            if (ids.data[i].id == KLY_ID(KlySibling)) ids.data[i--] = ids.data[--ids.len];
    KlyKdlDoc raw;
    kly_kdl_init(&raw);
    if (raw_parse(ecs, raw_id, ge.e, &raw)) collect_raw(ecs, ge.e, &raw, &ids);
    world_sort(ids.data, ids.len, sizeof(IdName), id_name_cmp);
    kly_vec_foreach(IdName, in, &ids) {
        if (in->raw) {
            kdl_copy_node(d, n, in->raw);
            continue;
        }
        const KlyTypeDesc *t = kly_component_type(ecs, kly_id_is_pair(in->id) ? kly_pair_rel(in->id) : in->id);
        KlyKdlNode *cn;
        if (kly_id_is_pair(in->id)) {
            cn = kly_kdl_add(d, n, "pair");
            kly_kdl_arg(d, cn, kly_kdl_str(d, in->name));
            kly_kdl_arg(d, cn, kly_kdl_uint(in->target_guid));
        } else {
            cn = kly_kdl_add(d, n, in->name);
        }
        const void *data = t->size ? kly_get_id(ecs, ge.e, in->id) : NULL;
        if (data) kly_serial_write_kdl(ctx, t->id, data, NULL, d, cn);
    }
    kly_vec_free(&ids);
    kly_kdl_free(&raw);
}

static void write_sections(KlyWorld *w, Zone *z, KlyKdlDoc *d) {
    kly_vec_foreach(KlyZoneSectionDesc, s, &w->project->sections) {
        KlyKdlNode *n = kly_kdl_add(d, NULL, "section");
        kly_kdl_arg(d, n, kly_kdl_str(d, s->name));
        if (s->write) s->write(s->user, w, z->key, d, n);
    }
    kly_vec_foreach(SectionText, st, &z->unknown_sections) {
        if (find_section(w->project, st->name)) continue;
        KlyKdlDoc tmp;
        kly_kdl_init(&tmp);
        if (kly_kdl_parse(&tmp, kly_str(st->text)))
            kly_kdl_foreach_child(&tmp.root, c) kdl_copy_node(d, NULL, c);
        kly_kdl_free(&tmp);
    }
}

bool kly_zone_write(KlyWorld *w, KlyZoneKey key, KlyStrBuf *out) {
    Zone *z;
    KlyEcs *ecs;
    if (!zone_io_begin(w, key, &z, &ecs)) return false;
    EntityVec members = { 0 };
    zone_members(ecs, z->entity, &members);
    KlyVec(GuidEnt) sorted = { 0 };
    kly_vec_foreach(KlyEntity, e, &members) {
        uint64_t g = kly_entity_guid(ecs, *e);
        if (!g) {
            g = kly_guid_next(ecs);
            kly_entity_set_guid(ecs, *e, g);
        }
        kly_vec_push(&sorted, (GuidEnt){ g, *e });
    }
    kly_vec_free(&members);
    world_sort(sorted.data, sorted.len, sizeof(GuidEnt), guid_cmp);

    KlyKdlDoc d;
    kly_kdl_init(&d);
    char id[KLY_ZONE_ID_MAX];
    kly_zone_id_format(z->anchor, id, sizeof id);
    KlyKdlNode *hn = kly_kdl_add(&d, NULL, "zone");
    kly_kdl_arg(&d, hn, kly_kdl_str(&d, id));
    kly_kdl_prop(&d, hn, "world", kly_kdl_str(&d, w->key));
    if (z->generator.generated) {
        KlyKdlNode *gn = kly_kdl_add(&d, NULL, "generator");
        kly_kdl_prop(&d, gn, "seed", kly_kdl_uint(z->generator.seed));
        kly_kdl_prop(&d, gn, "version", kly_kdl_int(z->generator.version));
    }
    KlySerialCtx ctx = kly_serial_ctx(kly_ecs_types(ecs));
    ctx.remap_entity = remap_to_guid;
    ctx.remap_user = ecs;
    SibImpliedVec sib = { 0 };
    kly_vec_foreach(GuidEnt, ge, &sorted) write_entity(ecs, &ctx, &d, *ge, sibling_implied(ecs, z->entity, ge->e, &sib));
    kly_vec_free(&sib);
    kly_vec_free(&sorted);
    write_sections(w, z, &d);
    kly_kdl_write(&d.root, out);
    kly_kdl_free(&d);
    return true;
}

/* ---- reading ---- */

typedef struct LoadCtx {
    KlyEcs *ecs;
    KlyMap local;             /* guid -> entity created by this file */
    const char *file;
    KlyStrBuf *err;
    bool ok;
    KlyStrBuf kept;           /* the entity being read: nodes kept as KDL */
} LoadCtx;

static KlyEntity guid_lookup(LoadCtx *lc, uint64_t guid) {
    uint64_t e;
    if (!guid) return KLY_ENTITY_NULL;
    if (kly_map_get(&lc->local, guid, &e)) return e;
    return kly_entity_by_guid(lc->ecs, guid);
}

static uint64_t remap_from_guid(void *user, uint64_t guid) {
    LoadCtx *lc = user;
    KlyEntity e = guid_lookup(lc, guid);
    if (guid && !e) kly_log_warn("zone file %s: reference to entity %llu that is not loaded", lc->file, (unsigned long long)guid);
    return e;
}

/* Reads a value of `t` from node and sets it on e under id. */
static void read_value(LoadCtx *lc, KlyEntity e, KlyId id, const KlyTypeDesc *t, const KlyKdlNode *node) {
    KlySerialCtx ctx = kly_serial_ctx(kly_ecs_types(lc->ecs));
    ctx.remap_entity = remap_from_guid;
    ctx.remap_user = lc;
    void *tmp = kly_alloc_aligned(t->size, t->align);
    kly_value_init(ctx.types, t->id, tmp, 1);
    if (kly_serial_read_kdl(&ctx, t->id, tmp, node)) kly_set_id(lc->ecs, e, id, tmp);
    else {
        kdl_err(lc->err, lc->file, node->line, "invalid value for %s", t->name);
        lc->ok = false;
    }
    kly_value_fini(ctx.types, t->id, tmp, 1);
    kly_free_aligned(tmp);
}

static void read_pair(LoadCtx *lc, KlyEntity e, const KlyKdlNode *c) {
    const char *rel_name;
    const KlyKdlValue *tv = kly_kdl_get_arg(c, 1);
    if (!kdl_str_arg(c, 0, &rel_name) || !tv || tv->type != KLY_KDL_INT) {
        kdl_err(lc->err, lc->file, c->line, "pair needs a relation name and a target GUID");
        lc->ok = false;
        return;
    }
    KlyId rel = kly_component_lookup(lc->ecs, rel_name);
    KlyEntity target = guid_lookup(lc, kly_kdl_as_uint(tv, 0));
    if (!rel || !target) {
        kly_log_warn("%s:%u: pair \"%s\" kept as written (%s)", lc->file, c->line, rel_name,
                     rel ? "its target is not loaded" : "unknown relation");
        node_text(c, &lc->kept);
        return;
    }
    KlyId id = kly_pair(rel, target);
    const KlyTypeDesc *t = kly_component_type(lc->ecs, rel);
    if (t && t->size) read_value(lc, e, id, t, c);
    else kly_add_id(lc->ecs, e, id);
}

static void read_entity_components(LoadCtx *lc, KlyEntity e, const KlyKdlNode *n) {
    kly_sb_clear(&lc->kept);
    kly_kdl_foreach_child(n, c) {
        if (strcmp(c->name, "pair") == 0) {
            read_pair(lc, e, c);
            continue;
        }
        KlyId id = kly_component_lookup(lc->ecs, c->name);
        const KlyTypeDesc *t = id ? kly_component_type(lc->ecs, id) : NULL;
        if (!t || strcmp(c->name, raw_desc.name) == 0) {
            kly_log_warn("%s:%u: unknown component \"%s\" kept as written", lc->file, c->line, c->name);
            node_text(c, &lc->kept);
            continue;
        }
        if (t->size) read_value(lc, e, id, t, c);
        else kly_add_id(lc->ecs, e, id);
    }
    if (lc->kept.len) raw_set(lc->ecs, kly_zone_raw_component(lc->ecs, true), e, &lc->kept);
}

/* Takes ownership of text: replaces the zone's section of that name or adds it. */
static void keep_unknown_section(Zone *z, char *name, char *text) {
    kly_vec_foreach(SectionText, st, &z->unknown_sections) if (strcmp(st->name, name) == 0) {
        kly_free(st->text);
        st->text = text;
        kly_free(name);
        return;
    }
    kly_vec_push(&z->unknown_sections, (SectionText){ name, text });
}

static char *section_text(const KlyKdlNode *n) {
    KlyKdlDoc tmp;
    kly_kdl_init(&tmp);
    kdl_copy_node(&tmp, NULL, n);
    KlyStrBuf sb = { 0 };
    kly_kdl_write(&tmp.root, &sb);
    kly_kdl_free(&tmp);
    char *text = kly_strdup(kly_sb_cstr(&sb));
    kly_sb_free(&sb);
    return text;
}

static void read_header(LoadCtx *lc, KlyWorld *w, Zone *z, const KlyKdlDoc *d) {
    const KlyKdlNode *hn = kly_kdl_child(&d->root, "zone");
    const char *ids;
    KlyIVec3 anchor;
    if (!hn || !kdl_str_arg(hn, 0, &ids) || !kly_zone_id_parse(kly_str(ids), &anchor)) {
        kdl_err(lc->err, lc->file, hn ? hn->line : 1, "missing zone node with a location ID");
        lc->ok = false;
        return;
    }
    if (kly_world_zone_resolve(w, kly_zone_key(w->key, anchor)) != z->key) {
        kdl_err(lc->err, lc->file, hn->line, "file is for zone %s, not this zone", ids);
        lc->ok = false;
    }
}

bool kly_zone_read(KlyWorld *w, KlyZoneKey key, KlyStr text, const char *file, KlyStrBuf *err) {
    Zone *z;
    KlyEcs *ecs;
    if (!zone_io_begin(w, key, &z, &ecs)) return false;
    KlyKdlDoc d;
    kly_kdl_init(&d);
    if (!kly_kdl_parse(&d, text)) {
        kdl_err(err, file, d.error_line, "%s", d.error);
        kly_kdl_free(&d);
        return false;
    }
    LoadCtx lc = { ecs, { 0 }, file ? file : "<zone>", err, true };
    read_header(&lc, w, z, &d);
    EntityVec created = { 0 };
    /* Pass 1: entities and GUIDs, so references in any order resolve. */
    kly_kdl_foreach_child(&d.root, n) {
        if (!lc.ok) break;
        if (strcmp(n->name, "entity") != 0) continue;
        const KlyKdlValue *gv = kly_kdl_get_arg(n, 0);
        uint64_t guid = gv && gv->type == KLY_KDL_INT ? kly_kdl_as_uint(gv, 0) : 0;
        if (!guid || kly_map_has(&lc.local, guid) || kly_entity_by_guid(ecs, guid)) {
            kdl_err(err, lc.file, n->line, guid ? "entity GUID %llu is already in use" : "entity needs a GUID", (unsigned long long)guid);
            lc.ok = false;
            break;
        }
        KlyEntity e = kly_entity_new(ecs);
        kly_entity_set_guid(ecs, e, guid);
        kly_map_set(&lc.local, guid, e);
        kly_vec_push(&created, e);
    }
    /* Pass 2: components; the generator and unknown sections are staged. */
    uint32_t idx = 0;
    KlyZoneGenerator gen = z->generator;
    SectionTextVec unknown = { 0 };
    kly_kdl_foreach_child(&d.root, n) {
        if (!lc.ok) break;
        if (strcmp(n->name, "entity") == 0) {
            KlyEntity e = created.data[idx++];
            read_entity_components(&lc, e, n);
            kly_add_id(ecs, e, kly_pair(KLY_ID(InZone), z->entity));
        } else if (strcmp(n->name, "generator") == 0) {
            gen.generated = true;
            gen.seed = kly_kdl_as_uint(kly_kdl_get_prop(n, "seed"), 0);
            gen.version = (uint32_t)kly_kdl_as_int(kly_kdl_get_prop(n, "version"), 0);
        } else if (strcmp(n->name, "section") == 0) {
            const char *name;
            if (!kdl_str_arg(n, 0, &name)) {
                kdl_err(err, lc.file, n->line, "section needs a name");
                lc.ok = false;
                break;
            }
            if (!find_section(w->project, name))
                kly_vec_push(&unknown, ((SectionText){ kly_strdup(name), section_text(n) }));
        }
    }
    /* Pass 3: registered sections, last, so they only run on an otherwise
     * good file; a failing one discards those read before it. */
    KlyVec(const KlyZoneSectionDesc *) done = { 0 };
    kly_kdl_foreach_child(&d.root, n) {
        if (!lc.ok) break;
        const char *name;
        if (strcmp(n->name, "section") != 0 || !kdl_str_arg(n, 0, &name)) continue;
        const KlyZoneSectionDesc *s = find_section(w->project, name);
        if (!s || !s->read) continue;
        if (s->read(s->user, w, z->key, n, err)) kly_vec_push(&done, s);
        else lc.ok = false;
    }
    if (lc.ok) {
        z->generator = gen;
        /* children without a sibling order (files from before it): file order */
        kly_vec_foreach(KlyEntity, e, &created)
            if (kly_entity_alive(ecs, *e) && !kly_has_id(ecs, *e, KLY_ID(KlySibling)) && kly_target(ecs, *e, KLY_ID(ChildOf), 0))
                kly_sibling_append(ecs, *e);
        kly_vec_foreach(SectionText, st, &unknown) keep_unknown_section(z, st->name, st->text);
    } else {
        /* leave nothing half-loaded */
        for (uint32_t i = done.len; i-- > 0;)
            if (done.data[i]->discard) done.data[i]->discard(done.data[i]->user, w, z->key);
        kly_vec_foreach(SectionText, st, &unknown) {
            kly_free(st->name);
            kly_free(st->text);
        }
        kly_vec_foreach(KlyEntity, e, &created) if (kly_entity_alive(ecs, *e)) kly_entity_delete(ecs, *e);
    }
    kly_vec_free(&done);
    kly_vec_free(&unknown);
    kly_vec_free(&created);
    kly_map_free(&lc.local);
    kly_sb_free(&lc.kept);
    kly_kdl_free(&d);
    return lc.ok;
}

/* ---- adopting kept data ---- */

static uint64_t remap_loaded(void *user, uint64_t guid) {
    return guid ? kly_entity_by_guid((KlyEcs *)user, guid) : 0;
}

/* One kept node onto e, if its type is registered (and a pair's target
 * loaded) now. */
static bool adopt_node(KlyEcs *ecs, KlyEntity e, const KlyKdlNode *c) {
    KlyId id;
    const KlyTypeDesc *t;
    if (strcmp(c->name, "pair") == 0) {
        const char *rel;
        const KlyKdlValue *tv = kly_kdl_get_arg(c, 1);
        if (!kdl_str_arg(c, 0, &rel) || !tv || tv->type != KLY_KDL_INT) return false;
        KlyId rid = kly_component_lookup(ecs, rel);
        KlyEntity target = kly_entity_by_guid(ecs, kly_kdl_as_uint(tv, 0));
        if (!rid || !target) return false;
        id = kly_pair(rid, target);
        t = kly_component_type(ecs, rid);
    } else {
        if (strcmp(c->name, raw_desc.name) == 0) return false;
        id = kly_component_lookup(ecs, c->name);
        t = id ? kly_component_type(ecs, id) : NULL;
        if (t && kly_has_id(ecs, e, id)) return false; /* the writer drops it in favour of the live one */
    }
    if (!t) return false;
    if (!t->size) {
        kly_add_id(ecs, e, id);
        return true;
    }
    KlySerialCtx ctx = kly_serial_ctx(kly_ecs_types(ecs));
    ctx.remap_entity = remap_loaded;
    ctx.remap_user = ecs;
    void *tmp = kly_alloc_aligned(t->size, t->align);
    kly_value_init(ctx.types, t->id, tmp, 1);
    bool ok = kly_serial_read_kdl(&ctx, t->id, tmp, c);
    if (ok) kly_set_id(ecs, e, id, tmp);
    else kly_log_warn("zone file: entity %llu: kept %s doesn't read as the registered type; still kept",
                      (unsigned long long)kly_entity_guid(ecs, e), c->name);
    kly_value_fini(ctx.types, t->id, tmp, 1);
    kly_free_aligned(tmp);
    return ok;
}

uint32_t kly_zone_raw_resolve(KlyEcs *ecs) {
    KlyId raw_id = kly_zone_raw_component(ecs, false);
    if (!raw_id) return 0;
    EntityVec ents = { 0 };
    KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { raw_id, KLY_ACCESS_NONE, KLY_OPER_AND } } });
    for (KlyIter it = kly_query_iter(ecs, q); kly_query_next(&it);)
        for (uint32_t i = 0; i < it.count; ++i) kly_vec_push(&ents, it.entities[i]);
    kly_query_free(ecs, q);
    uint32_t adopted = 0;
    kly_vec_foreach(KlyEntity, e, &ents) {
        KlyKdlDoc d;
        kly_kdl_init(&d);
        if (raw_parse(ecs, raw_id, *e, &d)) {
            KlyStrBuf left = { 0 };
            uint32_t n = 0;
            kly_kdl_foreach_child(&d.root, c) {
                if (adopt_node(ecs, *e, c)) n++;
                else node_text(c, &left);
            }
            if (n) raw_set(ecs, raw_id, *e, &left);
            adopted += n;
            kly_sb_free(&left);
        }
        kly_kdl_free(&d);
    }
    kly_vec_free(&ents);
    return adopted;
}

uint32_t kly_zone_despawn(KlyWorld *w, KlyZoneKey key) {
    Zone *z;
    KlyEcs *ecs;
    if (!zone_io_begin(w, key, &z, &ecs)) return 0;
    EntityVec members = { 0 };
    zone_members(ecs, z->entity, &members);
    kly_vec_foreach(KlyEntity, e, &members) if (kly_entity_alive(ecs, *e)) kly_entity_delete(ecs, *e);
    uint32_t n = members.len; /* some went with a cascading parent */
    kly_vec_free(&members);
    return n;
}
