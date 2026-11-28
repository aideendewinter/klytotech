/* Klytotech save — context, save profiles, zone baselines and chunks, global
 * entities. File reading and writing live in save_file.c. */
#include "save_internal.h"

#include <stdio.h>
#include <stdlib.h>

KlyTypeId KlySaveProfile__kly_type;

/* ---- profiles ---- */

void kly_save_register_types(KlyEcs *ecs) {
    KlyId existing = kly_component_lookup(ecs, "SaveProfile");
    if (existing) {
        KlySaveProfile__kly_type = (KlyTypeId)existing;
        return;
    }
    static const KlyEnumConst kinds[] = {
        { "None", KLY_SAVE_NONE }, { "ZoneLocal", KLY_SAVE_ZONE_LOCAL }, { "Global", KLY_SAVE_GLOBAL } };
    static const KlyTypeDesc kind_desc = { .name = "SaveProfileKind", .kind = KLY_KIND_ENUM, .constants = kinds,
                                           .constant_count = KLY_ARRAY_COUNT(kinds) };
    _Static_assert(sizeof(KlySaveProfileKind) == sizeof(int32_t), "enum must be 32-bit");
    kly_types_register(kly_ecs_types(ecs), &kind_desc);
    static const KlyFieldDesc fields[] = {
        { .name = "kind", .type_name = "SaveProfileKind", .offset = offsetof(KlySaveProfile, kind) },
        { .name = "agent", .type = KLY_TYPE_BOOL, .offset = offsetof(KlySaveProfile, agent) },
    };
    static const KlyTypeDesc desc = { .name = "SaveProfile", .kind = KLY_KIND_STRUCT, .size = sizeof(KlySaveProfile),
                                      .align = _Alignof(KlySaveProfile), .fields = fields,
                                      .field_count = KLY_ARRAY_COUNT(fields) };
    KlySaveProfile__kly_type = (KlyTypeId)kly_component_register(ecs, &(KlyComponentDesc){ .type = &desc });
}

void kly_save_set_profile(KlyEcs *ecs, KlyEntity e, KlySaveProfileKind kind) {
    KlyId id = kly_component_lookup(ecs, "SaveProfile");
    KLY_CHECK(id);
    KlySaveProfile *p = kly_ensure_id(ecs, e, id);
    p->kind = kind;
}

KlySaveProfileKind kly_save_profile(const KlyEcs *ecs, KlyEntity e) {
    KlyId id = kly_component_lookup(ecs, "SaveProfile");
    const KlySaveProfile *p = id ? kly_get_id(ecs, e, id) : NULL;
    return p ? p->kind : KLY_SAVE_NONE;
}

/* ---- context ---- */

KlySave *kly_save_create(KlyEcs *ecs) {
    kly_save_register_types(ecs);
    KlySave *s = KLY_NEW(KlySave);
    s->ecs = ecs;
    s->profile_id = kly_component_lookup(ecs, "SaveProfile");
    s->profile_query = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { s->profile_id, KLY_ACCESS_READ } } });
    return s;
}

static void zone_free_baseline(SaveZone *z) {
    kly_vec_free(&z->base);
    kly_bin_free(&z->base_bytes);
    kly_map_free(&z->base_index);
    kly_map_free(&z->displaced);
    kly_map_free(&z->authored_globals);
}

void save_parked_clear(KlySave *s) {
    for (uint32_t i = 0; i < s->parked.len; ++i) kly_vec_free(&s->parked.data[i].ops);
    kly_vec_clear(&s->parked);
    kly_map_clear(&s->parked_index);
}

void kly_save_destroy(KlySave *s) {
    if (!s) return;
    for (uint32_t i = 0; i < s->zones.len; ++i) {
        zone_free_baseline(s->zones.data[i]);
        kly_vec_free(&s->zones.data[i]->chunk);
        kly_free(s->zones.data[i]);
    }
    kly_vec_free(&s->zones);
    kly_map_free(&s->zone_index);
    save_parked_clear(s);
    kly_vec_free(&s->parked);
    kly_map_free(&s->parked_index);
    kly_map_free(&s->global_tombs);
    kly_map_free(&s->known_globals);
    kly_map_free(&s->live_guid);
    kly_map_free(&s->restore_handles);
    kly_map_free(&s->restore_index);
    kly_map_free(&s->excluded);
    kly_save_drop_unresolved(s);
    kly_vec_free(&s->pending);
    for (uint32_t i = 0; i < s->rngs.len; ++i) kly_free(s->rngs.data[i].name);
    kly_vec_free(&s->rngs);
    for (uint32_t i = 0; i < s->pending_rngs.len; ++i) kly_free(s->pending_rngs.data[i].name);
    kly_vec_free(&s->pending_rngs);
    for (uint32_t i = 0; i < s->chunks.len; ++i) kly_free((char *)s->chunks.data[i].name);
    kly_vec_free(&s->chunks);
    for (uint32_t i = 0; i < s->unknown.len; ++i) kly_vec_free(&s->unknown.data[i].bytes);
    kly_vec_free(&s->unknown);
    kly_bin_free(&s->scratch);
    kly_query_free(s->ecs, s->profile_query);
    kly_free(s);
}

KlyEcs *kly_save_ecs(const KlySave *s) { return s->ecs; }

void kly_save_exclude_component(KlySave *s, KlyId component) { kly_map_set(&s->excluded, component, 1); }
bool kly_save_component_excluded(const KlySave *s, KlyId component) { return kly_map_has(&s->excluded, component); }

void kly_save_track_rng(KlySave *s, const char *name, KlyRng *rng) {
    kly_save_untrack_rng(s, name);
    kly_vec_push(&s->rngs, ((SaveRngTrack){ kly_strdup(name), rng }));
    for (uint32_t i = 0; i < s->pending_rngs.len; ++i) {
        if (strcmp(s->pending_rngs.data[i].name, name) != 0) continue;
        *rng = s->pending_rngs.data[i].state;
        kly_free(s->pending_rngs.data[i].name);
        kly_vec_remove_at(&s->pending_rngs, i);
        break;
    }
}

void kly_save_untrack_rng(KlySave *s, const char *name) {
    for (uint32_t i = 0; i < s->rngs.len; ++i) {
        if (strcmp(s->rngs.data[i].name, name) != 0) continue;
        kly_free(s->rngs.data[i].name);
        kly_vec_remove_at(&s->rngs, i);
        return;
    }
}

bool kly_save_register_chunk(KlySave *s, const KlySaveChunkDesc *desc) {
    if (!desc || !desc->id || desc->id == KLY_SAVE_CHUNK_STATE || desc->id == KLY_SAVE_CHUNK_GLOBAL ||
        desc->id == KLY_SAVE_CHUNK_ZONE || !desc->write || !desc->read) {
        kly_log_error("save: invalid chunk registration");
        return false;
    }
    for (uint32_t i = 0; i < s->chunks.len; ++i)
        if (s->chunks.data[i].id == desc->id) {
            kly_log_error("save: chunk id %08x already registered", desc->id);
            return false;
        }
    KlySaveChunkDesc d = *desc;
    d.name = kly_strdup(desc->name ? desc->name : "");
    kly_vec_push(&s->chunks, d);
    return true;
}

void kly_save_unregister_chunk(KlySave *s, uint32_t id) {
    for (uint32_t i = 0; i < s->chunks.len; ++i) {
        if (s->chunks.data[i].id != id) continue;
        kly_free((char *)s->chunks.data[i].name);
        kly_vec_remove_at(&s->chunks, i);
        return;
    }
}

/* ---- helpers ---- */

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}
void save_sort_u64(uint64_t *v, uint32_t n) {
    if (n > 1) qsort(v, n, sizeof(uint64_t), cmp_u64);
}

SaveZone *save_zone_get(KlySave *s, uint64_t key, bool create) {
    uint64_t idx;
    if (kly_map_get(&s->zone_index, key, &idx)) return s->zones.data[idx];
    if (!create) return NULL;
    SaveZone *z = KLY_NEW(SaveZone);
    z->key = key;
    kly_map_set(&s->zone_index, key, s->zones.len);
    kly_vec_push(&s->zones, z);
    return z;
}

uint64_t save_zone_of(const KlySave *s, KlyEntity e) {
    KlyEntity z = kly_target(s->ecs, e, KLY_ID(InZone), 0);
    return z ? kly_entity_guid(s->ecs, z) : 0;
}

void save_gather_zone(KlySave *s, KlyEntity zone_ent, EntityVec *out) {
    if (!zone_ent) return;
    KlyQuery *q = kly_query_new(
        s->ecs, &(KlyQueryDesc){ .terms = { { kly_pair(KLY_ID(InZone), zone_ent), KLY_ACCESS_NONE } } });
    KlyIter it = kly_query_iter(s->ecs, q);
    while (kly_query_next(&it))
        for (uint32_t i = 0; i < it.count; ++i) kly_vec_push(out, it.entities[i]);
    kly_query_free(s->ecs, q);
}

void save_gather_profiled(KlySave *s, EntityVec *out) {
    KlyIter it = kly_query_iter(s->ecs, s->profile_query);
    while (kly_query_next(&it))
        for (uint32_t i = 0; i < it.count; ++i) kly_vec_push(out, it.entities[i]);
}

void save_gather_saved(KlySave *s, EntityVec *out) {
    save_gather_profiled(s, out);
    /* Static content of loaded zones has baselines too (no profile). */
    EntityVec ents = { 0 };
    for (uint32_t zi = 0; zi < s->zones.len; ++zi) {
        SaveZone *z = s->zones.data[zi];
        if (!z->loaded) continue;
        kly_vec_clear(&ents);
        save_gather_zone(s, kly_entity_by_guid(s->ecs, z->key), &ents);
        for (uint32_t i = 0; i < ents.len; ++i) {
            KlyEntity e = ents.data[i];
            uint64_t g = kly_entity_guid(s->ecs, e);
            if (g && !kly_has_id(s->ecs, e, s->profile_id) && kly_map_has(&z->base_index, g)) kly_vec_push(out, e);
        }
    }
    kly_vec_free(&ents);
}

bool save_is_global(const KlySave *s, KlyEntity e) {
    bool agent;
    return save_entity_profile(s, e, &agent) == KLY_SAVE_GLOBAL && !agent;
}

static bool is_saved_local(const KlySave *s, KlyEntity e) {
    bool agent;
    return save_entity_profile(s, e, &agent) == KLY_SAVE_ZONE_LOCAL && !agent;
}

/* Saved outside zone chunks: a global entity, or one the agents own. */
static bool is_saved_elsewhere(const KlySave *s, KlyEntity e) {
    bool agent;
    return save_entity_profile(s, e, &agent) == KLY_SAVE_GLOBAL || agent;
}

static void add_in_zone(KlySave *s, KlyEntity e, uint64_t zone_key) {
    KlyEntity z = zone_key ? kly_entity_by_guid(s->ecs, zone_key) : 0;
    if (z) kly_add_id(s->ecs, e, kly_pair(KLY_ID(InZone), z));
}

/* ---- payloads ---- */

void save_payload_free(SavePayload *pl) {
    kly_vec_free(&pl->tombs);
    kly_vec_free(&pl->recs);
}

static bool parse_tombs(KlyBinReader *r, SavePayload *out) {
    uint64_t n = kly_bin_read_varu(r);
    if (r->failed || n > kly_bin_remaining(r) / 8) return false;
    uint64_t prev = 0;
    for (uint64_t i = 0; i < n; ++i) {
        uint64_t g = kly_bin_read_u64(r);
        if (i && g <= prev) return false; /* canonical: strictly ascending */
        prev = g;
        kly_vec_push(&out->tombs, g);
    }
    return !r->failed;
}

static bool parse_payload(const uint8_t *p, size_t n, SavePayload *out, bool global) {
    memset(out, 0, sizeof *out);
    if (n == 0) return true;
    KlyBinReader r = kly_bin_reader(p, n);
    if (!parse_tombs(&r, out)) return false;
    uint64_t count = kly_bin_read_varu(&r);
    if (r.failed || count > kly_bin_remaining(&r)) return false;
    for (uint64_t i = 0; i < count; ++i) {
        SaveRec rec = { 0 };
        rec.guid = kly_bin_read_u64(&r);
        if (global) rec.zone = kly_bin_read_u64(&r);
        else rec.flags = kly_bin_read_u8(&r);
        rec.ops_len = kly_bin_read_u32(&r);
        rec.ops = kly_bin_read_bytes(&r, rec.ops_len);
        if (r.failed || !rec.guid) return false;
        if (out->recs.len && rec.guid <= kly_vec_last(&out->recs).guid) return false;
        kly_vec_push(&out->recs, rec);
    }
    return !r.failed && r.p == r.end;
}

bool save_payload_parse_zone(const uint8_t *p, size_t n, SavePayload *out) {
    if (parse_payload(p, n, out, false)) return true;
    save_payload_free(out);
    return false;
}

bool save_payload_parse_global(const uint8_t *p, size_t n, SavePayload *out) {
    if (parse_payload(p, n, out, true)) return true;
    save_payload_free(out);
    return false;
}

/* Record staged in a scratch writer before sorting. */
typedef struct Staged {
    uint64_t guid, zone;
    uint8_t flags;
    uint32_t off, len;
} Staged;
typedef KlyVec(Staged) StagedVec;

static int cmp_staged(const void *a, const void *b) {
    const Staged *x = a, *y = b;
    return x->guid < y->guid ? -1 : x->guid > y->guid;
}

static void emit_payload(KlyBinWriter *w, U64Vec *tombs, StagedVec *recs, const KlyBinWriter *src,
                         bool global) {
    save_sort_u64(tombs->data, tombs->len);
    if (recs->len > 1) qsort(recs->data, recs->len, sizeof(Staged), cmp_staged);
    if (!tombs->len && !recs->len) return; /* empty payload = no chunk */
    kly_bin_varu(w, tombs->len);
    for (uint32_t i = 0; i < tombs->len; ++i) kly_bin_u64(w, tombs->data[i]);
    kly_bin_varu(w, recs->len);
    for (uint32_t i = 0; i < recs->len; ++i) {
        const Staged *st = &recs->data[i];
        kly_bin_u64(w, st->guid);
        if (global) kly_bin_u64(w, st->zone);
        else kly_bin_u8(w, st->flags);
        kly_bin_u32(w, st->len);
        kly_bin_bytes(w, src->bytes.data + st->off, st->len);
    }
}

/* ---- zone snapshots ---- */

/* Two saved zone-local entities of one zone, or two global entities, share a
 * GUID (a copy that kept its source's GUID): a chunk can hold one record per
 * GUID, so the one the save placed or saw under that GUID keeps it (else the
 * one the GUID index names, else the first seen) and the other is given a
 * fresh deterministic GUID, which makes it a runtime spawn (or a new global).
 * z is NULL for globals. Returns the entity now holding g. */
static KlyEntity split_duplicate_guid(KlySave *s, SaveZone *z, uint64_t g, KlyEntity first, KlyEntity second) {
    uint64_t live = kly_map_get_or(&s->live_guid, g, 0);
    KlyEntity indexed = kly_entity_by_guid(s->ecs, g);
    KlyEntity keep = live == first || live == second ? (KlyEntity)live
                     : indexed == first || indexed == second ? indexed
                                                             : first;
    KlyEntity moved = keep == first ? second : first;
    uint64_t ng = kly_guid_next(s->ecs);
    char where[40];
    if (z) snprintf(where, sizeof where, "in zone %016llx", (unsigned long long)z->key);
    else snprintf(where, sizeof where, "(global)");
    kly_log_error("save: entities %u and %u %s share GUID %016llx; entity %u now has GUID %016llx",
                  kly_entity_index(first), kly_entity_index(second), where, (unsigned long long)g,
                  kly_entity_index(moved), (unsigned long long)ng);
    kly_entity_set_guid(s->ecs, moved, ng);
    kly_entity_set_guid(s->ecs, keep, g); /* re-index: moving the other dropped g from the index */
    if (live == moved) kly_map_set(&s->live_guid, g, keep);
    kly_map_set(&s->live_guid, ng, moved);
    return keep;
}

void save_zone_snapshot(KlySave *s, SaveZone *z, KlyBinWriter *w, KlySaveZoneInfo *info) {
    KlySaveZoneInfo inf = { .loaded = z->loaded };
    uint32_t start = w->bytes.len;
    if (!z->loaded) {
        kly_bin_bytes(w, z->chunk.data, z->chunk.len);
        SavePayload pl;
        if (save_payload_parse_zone(z->chunk.data, z->chunk.len, &pl)) {
            inf.tombstones = pl.tombs.len;
            for (uint32_t i = 0; i < pl.recs.len; ++i) {
                if (pl.recs.data[i].flags & REC_SPAWN) inf.spawns++;
                else inf.deltas++;
            }
            save_payload_free(&pl);
        }
        inf.bytes = w->bytes.len - start;
        if (info) *info = inf;
        return;
    }
    EntityVec ents = { 0 };
    save_gather_zone(s, kly_entity_by_guid(s->ecs, z->key), &ents);
    KlyMap local = { 0 }, saved = { 0 }; /* guid -> entity; saved: zone-local records only */
    for (uint32_t i = 0; i < ents.len; ++i) {
        KlyEntity e = ents.data[i];
        bool rec = is_saved_local(s, e);
        uint64_t g = rec ? save_ensure_guid(s, e) : kly_entity_guid(s->ecs, e);
        /* An authored entity that game code made global (or handed to the
         * agents) left the zone's records: its baseline copy is tombstoned,
         * or a reload would bring it back beside the global one. */
        if (!rec && g && kly_map_has(&z->base_index, g) && is_saved_elsewhere(s, e)) continue;
        uint64_t other;
        if (rec && kly_map_get(&saved, g, &other) && other != e) {
            KlyEntity keep = split_duplicate_guid(s, z, g, (KlyEntity)other, e);
            KlyEntity moved = keep == e ? (KlyEntity)other : e;
            uint64_t ng = kly_entity_guid(s->ecs, moved);
            kly_map_set(&saved, g, keep);
            kly_map_set(&local, g, keep);
            kly_map_set(&saved, ng, moved);
            kly_map_set(&local, ng, moved);
            continue;
        }
        if (rec) kly_map_set(&saved, g, e);
        if (g && (rec || !kly_map_has(&local, g))) kly_map_set(&local, g, e); /* a saved one names the GUID */
    }
    kly_map_free(&saved);
    SavePayload prior;
    if (!save_payload_parse_zone(z->chunk.data, z->chunk.len, &prior)) memset(&prior, 0, sizeof prior);
    U64Vec tombs = { 0 };
    for (uint32_t i = 0; i < z->base.len; ++i)
        if (!kly_map_has(&local, z->base.data[i].guid)) kly_vec_push(&tombs, z->base.data[i].guid);
    for (uint32_t i = 0; i < prior.tombs.len; ++i)
        if (!kly_map_has(&z->base_index, prior.tombs.data[i])) kly_vec_push(&tombs, prior.tombs.data[i]);
    KlyBinWriter rw = { 0 }, full = { 0 };
    StagedVec recs = { 0 };
    for (uint32_t i = 0; i < ents.len; ++i) {
        KlyEntity e = ents.data[i];
        bool agent;
        KlySaveProfileKind kind = save_entity_profile(s, e, &agent);
        if (agent || kind == KLY_SAVE_GLOBAL) continue;
        uint64_t g = kly_entity_guid(s->ecs, e);
        uint64_t bi;
        bool authored = g && kly_map_get(&z->base_index, g, &bi);
        if (kind != KLY_SAVE_ZONE_LOCAL && (!authored || kly_map_get_or(&local, g, 0) != e))
            continue; /* static content made at run time isn't saved */
        Staged st = { .guid = g, .off = rw.bytes.len };
        if (authored) {
            /* Zone-local or static, whatever its profile is now: a delta
             * when its record differs from the baseline's. */
            const SaveBase *b = &z->base.data[bi];
            const uint8_t *base = z->base_bytes.bytes.data + b->off;
            kly_vec_clear(&full.bytes);
            save_write_full(s, e, &full);
            if (full.bytes.len == b->len && memcmp(full.bytes.data, base, b->len) == 0) continue;
            if (!save_write_delta(s, e, base, b->len, &rw, &inf.fields)) continue;
            inf.deltas++;
        } else {
            save_write_full(s, e, &rw);
            st.flags = REC_SPAWN;
            inf.spawns++;
        }
        st.len = rw.bytes.len - st.off;
        kly_vec_push(&recs, st);
    }
    for (uint32_t i = 0; i < prior.recs.len; ++i) {
        const SaveRec *r = &prior.recs.data[i];
        if (kly_map_has(&local, r->guid)) continue; /* the live entity supersedes it */
        Staged st = { .guid = r->guid, .flags = r->flags, .off = rw.bytes.len, .len = r->ops_len };
        kly_bin_bytes(&rw, r->ops, r->ops_len);
        kly_vec_push(&recs, st);
        inf.orphans++;
    }
    inf.tombstones = tombs.len;
    emit_payload(w, &tombs, &recs, &rw, false);
    inf.bytes = w->bytes.len - start;
    if (info) *info = inf;
    kly_vec_free(&tombs);
    kly_vec_free(&recs);
    kly_bin_free(&rw);
    kly_bin_free(&full);
    save_payload_free(&prior);
    kly_map_free(&local);
    kly_vec_free(&ents);
}

void save_globals_snapshot(KlySave *s, KlyBinWriter *w) {
    EntityVec ents = { 0 };
    save_gather_profiled(s, &ents);
    KlyMap live = { 0 };
    /* Duplicate GUIDs are split first (in entity order, so deterministic),
     * then every global is written under its own GUID. */
    for (uint32_t i = 0; i < ents.len; ++i) {
        KlyEntity e = ents.data[i];
        if (!save_is_global(s, e)) continue;
        uint64_t g = save_ensure_guid(s, e), other;
        if (kly_map_get(&live, g, &other) && other != e) {
            KlyEntity keep = split_duplicate_guid(s, NULL, g, (KlyEntity)other, e);
            KlyEntity moved = keep == e ? (KlyEntity)other : e;
            kly_map_set(&live, g, keep);
            kly_map_set(&live, kly_entity_guid(s->ecs, moved), moved);
            continue;
        }
        kly_map_set(&live, g, e);
    }
    KlyBinWriter rw = { 0 };
    StagedVec recs = { 0 };
    for (uint32_t i = 0; i < ents.len; ++i) {
        KlyEntity e = ents.data[i];
        if (!save_is_global(s, e)) continue;
        uint64_t g = kly_entity_guid(s->ecs, e);
        Staged st = { .guid = g, .zone = save_zone_of(s, e), .off = rw.bytes.len };
        save_write_full(s, e, &rw);
        st.len = rw.bytes.len - st.off;
        kly_vec_push(&recs, st);
    }
    for (uint32_t i = 0; i < s->parked.len; ++i) {
        const SaveParked *p = &s->parked.data[i];
        if (kly_map_has(&live, p->guid)) continue;
        Staged st = { .guid = p->guid, .zone = p->zone, .off = rw.bytes.len, .len = p->ops.len };
        kly_bin_bytes(&rw, p->ops.data, p->ops.len);
        kly_vec_push(&recs, st);
    }
    /* Tombstones: globals destroyed this session, plus earlier ones. */
    U64Vec tombs = { 0 };
    for (uint32_t i = 0; i < s->global_tombs.count; ++i) kly_vec_push(&tombs, s->global_tombs.keys[i]);
    for (uint32_t i = 0; i < s->known_globals.count; ++i) {
        uint64_t g = s->known_globals.keys[i];
        if (kly_map_has(&live, g) || kly_map_has(&s->parked_index, g) || kly_map_has(&s->global_tombs, g)) continue;
        kly_vec_push(&tombs, g);
    }
    emit_payload(w, &tombs, &recs, &rw, true);
    kly_vec_free(&tombs);
    kly_vec_free(&recs);
    kly_bin_free(&rw);
    kly_map_free(&live);
    kly_vec_free(&ents);
}

/* ---- parked globals ---- */

void save_parked_add(KlySave *s, uint64_t guid, uint64_t zone, const uint8_t *ops, uint32_t len) {
    uint64_t idx;
    SaveParked *p;
    if (kly_map_get(&s->parked_index, guid, &idx)) {
        p = &s->parked.data[idx];
        kly_vec_clear(&p->ops);
    } else {
        kly_map_set(&s->parked_index, guid, s->parked.len);
        p = kly_vec_push_zero(&s->parked);
        p->guid = guid;
    }
    p->zone = zone;
    kly_vec_reserve(&p->ops, len);
    if (len) memcpy(p->ops.data, ops, len);
    p->ops.len = len;
}

void save_materialize_and_apply(KlySave *s, uint64_t zone_key, bool zone_zero_too, KlyStrBuf *warnings) {
    /* Order matters for entity references: global shells first, then zone
     * records (which may point at globals), then the globals' own state
     * (which may point at zone entities). */
    EntityVec made = { 0 };
    KlyVec(uint32_t) which = { 0 };
    for (uint32_t i = 0; i < s->parked.len; ++i) {
        const SaveParked *p = &s->parked.data[i];
        bool match = p->zone == zone_key || (zone_zero_too && p->zone == 0) ||
                     (zone_zero_too && p->zone && save_zone_get(s, p->zone, false) &&
                      save_zone_get(s, p->zone, false)->loaded);
        if (!match) continue;
        /* Create every entity first so references between them resolve. */
        KlyEntity e = save_new_entity(s, p->guid);
        add_in_zone(s, e, p->zone);
        kly_map_set(&s->known_globals, p->guid, e);
        kly_vec_push(&made, e);
        kly_vec_push(&which, i);
    }
    for (uint32_t zi = 0; zi < s->zones.len; ++zi) {
        SaveZone *z = s->zones.data[zi];
        if (z->loaded && (zone_zero_too || z->key == zone_key)) save_zone_apply(s, z, warnings);
    }
    for (uint32_t k = 0; k < made.len; ++k) {
        const SaveParked *p = &s->parked.data[which.data[k]];
        save_ops_apply(s, made.data[k], p->ops.data, p->ops.len, warnings);
    }
    if (made.len) {
        /* Compact the parked list, keeping order. */
        uint32_t out = 0, k = 0;
        for (uint32_t i = 0; i < s->parked.len; ++i) {
            if (k < which.len && which.data[k] == i) {
                kly_vec_free(&s->parked.data[i].ops);
                k++;
                continue;
            }
            s->parked.data[out++] = s->parked.data[i];
        }
        s->parked.len = out;
        kly_map_clear(&s->parked_index);
        for (uint32_t i = 0; i < s->parked.len; ++i) kly_map_set(&s->parked_index, s->parked.data[i].guid, i);
    }
    kly_vec_free(&made);
    kly_vec_free(&which);
}

uint32_t kly_save_offline_global_count(const KlySave *s) { return s->parked.len; }

/* ---- zone lifecycle ---- */

static bool capture(KlySave *s, uint64_t zone_key) {
    KlyEntity zent = kly_entity_by_guid(s->ecs, zone_key);
    if (!zent) {
        kly_log_error("save: zone %016llx has no zone entity", (unsigned long long)zone_key);
        return false;
    }
    SaveZone *z = save_zone_get(s, zone_key, true);
    zone_free_baseline(z);
    EntityVec ents = { 0 };
    save_gather_zone(s, zent, &ents);
    for (uint32_t i = 0; i < ents.len; ++i) {
        KlyEntity e = ents.data[i];
        bool agent;
        KlySaveProfileKind kind = save_entity_profile(s, e, &agent);
        if (agent) continue;
        /* Static content (no profile) has a baseline too, so what game code
         * does to it (a component added or removed, a field changed, the
         * entity deleted) is saved as a delta like a zone-local entity's;
         * untouched, it stores nothing. Without a GUID it can't be named. */
        uint64_t g = kind == KLY_SAVE_NONE ? kly_entity_guid(s->ecs, e) : save_ensure_guid(s, e);
        if (!g) continue;
        if (kind == KLY_SAVE_GLOBAL) {
            kly_map_set(&z->authored_globals, g, 1);
            continue;
        }
        if (kly_map_has(&z->base_index, g)) {
            kly_log_warn("save: duplicate GUID %016llx in zone %016llx", (unsigned long long)g,
                         (unsigned long long)zone_key);
            continue;
        }
        uint64_t prev;
        if (kind == KLY_SAVE_ZONE_LOCAL) {
            if (kly_map_get(&s->live_guid, g, &prev) && prev != e && kly_entity_alive(s->ecs, prev) &&
                kly_entity_guid(s->ecs, prev) == g)
                kly_map_set(&z->displaced, g, prev);
            kly_map_set(&s->live_guid, g, e);
        }
        SaveBase b = { .guid = g, .off = z->base_bytes.bytes.len };
        save_write_full(s, e, &z->base_bytes);
        b.len = z->base_bytes.bytes.len - b.off;
        kly_map_set(&z->base_index, g, z->base.len);
        kly_vec_push(&z->base, b);
    }
    z->loaded = true;
    kly_vec_free(&ents);
    return true;
}

void kly_save_capture_baseline(KlySave *s, uint64_t zone_key) { capture(s, zone_key); }

static void restore_displaced(KlySave *s, SaveZone *z, uint64_t g) {
    uint64_t h;
    if (!kly_map_get(&z->displaced, g, &h)) return;
    if (kly_entity_alive(s->ecs, h) && kly_entity_guid(s->ecs, h) == g) {
        kly_entity_set_guid(s->ecs, h, g); /* re-index: the stale authored copy held the index */
        kly_map_set(&s->live_guid, g, h);
    }
    kly_map_remove(&z->displaced, g);
}

void save_zone_apply(KlySave *s, SaveZone *z, KlyStrBuf *warnings) {
    SavePayload pl;
    if (!save_payload_parse_zone(z->chunk.data, z->chunk.len, &pl)) {
        kly_log_error("save: zone %016llx chunk is corrupt; dropped", (unsigned long long)z->key);
        kly_vec_clear(&z->chunk);
        return;
    }
    KlyEntity zent = kly_entity_by_guid(s->ecs, z->key);
    EntityVec ents = { 0 };
    save_gather_zone(s, zent, &ents);
    KlyMap local = { 0 };
    for (uint32_t i = 0; i < ents.len; ++i) {
        KlyEntity e = ents.data[i];
        uint64_t g = kly_entity_guid(s->ecs, e);
        /* Global entities (and the shells of those being materialized,
         * whose profile comes with their state, after this) never have
         * zone records: a tombstone or delta under their GUID is the zone's
         * own (authored) copy's. */
        if (!g || is_saved_elsewhere(s, e) || (kly_map_get_or(&s->known_globals, g, 0) == e && !is_saved_local(s, e)))
            continue;
        kly_map_set(&local, g, e);
    }
    for (uint32_t i = 0; i < pl.tombs.len; ++i) {
        uint64_t g = pl.tombs.data[i], e, h;
        if (kly_map_get(&local, g, &e) && kly_entity_alive(s->ecs, e)) {
            kly_entity_delete(s->ecs, e);
            kly_map_remove(&local, g);
            if (kly_map_get_or(&s->live_guid, g, 0) == e) kly_map_remove(&s->live_guid, g);
            /* An authored entity made global: the global copy keeps the GUID. */
            if (kly_map_get(&s->known_globals, g, &h) && kly_entity_alive(s->ecs, h) && kly_entity_guid(s->ecs, h) == g)
                kly_entity_set_guid(s->ecs, h, g);
        }
        restore_displaced(s, z, g);
    }
    /* Pass 1: create spawned entities so references between records resolve. */
    KlyVec(uint8_t) orphan = { 0 };
    kly_vec_resize(&orphan, pl.recs.len);
    for (uint32_t i = 0; i < pl.recs.len; ++i) {
        const SaveRec *r = &pl.recs.data[i];
        uint64_t e;
        if (kly_map_get(&local, r->guid, &e) && kly_entity_alive(s->ecs, e)) continue;
        if (!(r->flags & REC_SPAWN)) {
            /* The zone no longer provides this entity (e.g. a new generator
             * version): keep the delta so a later version can bring it back. */
            kly_log_info("save: zone %016llx has no entity %016llx; keeping its delta", (unsigned long long)z->key,
                         (unsigned long long)r->guid);
            orphan.data[i] = 1;
            continue;
        }
        KlyEntity ne = save_new_entity(s, r->guid);
        if (zent) kly_add_id(s->ecs, ne, kly_pair(KLY_ID(InZone), zent));
        kly_map_set(&local, r->guid, ne);
        kly_map_set(&s->live_guid, r->guid, ne);
    }
    for (uint32_t i = 0; i < pl.recs.len; ++i) {
        if (orphan.data[i]) continue;
        const SaveRec *r = &pl.recs.data[i];
        save_ops_apply(s, kly_map_get_or(&local, r->guid, 0), r->ops, r->ops_len, warnings);
    }
    /* Remaining GUID conflicts: the stale copy was not tombstoned. */
    for (uint32_t i = 0; i < z->displaced.count; ++i)
        kly_log_warn("save: entity %016llx exists in zone %016llx and elsewhere",
                     (unsigned long long)z->displaced.keys[i], (unsigned long long)z->key);
    kly_map_clear(&z->displaced);
    /* Keep only what still matters: tombstones and orphaned deltas. */
    U64Vec tombs = { 0 };
    for (uint32_t i = 0; i < pl.tombs.len; ++i) kly_vec_push(&tombs, pl.tombs.data[i]);
    KlyBinWriter rw = { 0 };
    StagedVec recs = { 0 };
    for (uint32_t i = 0; i < pl.recs.len; ++i) {
        if (!orphan.data[i]) continue;
        const SaveRec *r = &pl.recs.data[i];
        Staged st = { .guid = r->guid, .flags = r->flags, .off = rw.bytes.len, .len = r->ops_len };
        kly_bin_bytes(&rw, r->ops, r->ops_len);
        kly_vec_push(&recs, st);
    }
    KlyBinWriter out = { 0 };
    emit_payload(&out, &tombs, &recs, &rw, false);
    kly_vec_free(&z->chunk);
    z->chunk.data = out.bytes.data;
    z->chunk.len = out.bytes.len;
    z->chunk.cap = out.bytes.cap;
    kly_vec_free(&tombs);
    kly_vec_free(&recs);
    kly_bin_free(&rw);
    kly_vec_free(&orphan);
    kly_map_free(&local);
    kly_vec_free(&ents);
    save_payload_free(&pl);
}

/* Authored global entities in a freshly loaded zone: the save's copy wins. */
static void resolve_authored_globals(KlySave *s, SaveZone *z) {
    EntityVec ents = { 0 };
    save_gather_zone(s, kly_entity_by_guid(s->ecs, z->key), &ents);
    for (uint32_t i = 0; i < ents.len; ++i) {
        KlyEntity e = ents.data[i];
        if (!save_is_global(s, e)) continue;
        uint64_t g = kly_entity_guid(s->ecs, e), h;
        if (kly_map_has(&s->global_tombs, g) || kly_map_has(&s->parked_index, g)) {
            kly_entity_delete(s->ecs, e);
            continue;
        }
        if (kly_map_get(&s->known_globals, g, &h) && h != e && kly_entity_alive(s->ecs, h) &&
            kly_entity_guid(s->ecs, h) == g) {
            kly_entity_delete(s->ecs, e); /* the live one roamed elsewhere */
            kly_entity_set_guid(s->ecs, h, g);
            continue;
        }
        if (kly_map_has(&s->known_globals, g) && !(kly_map_get(&s->known_globals, g, &h) && h == e)) {
            /* Known but gone, and never parked: destroyed this session. */
            kly_entity_delete(s->ecs, e);
            continue;
        }
        kly_map_set(&s->known_globals, g, e);
    }
    kly_vec_free(&ents);
}

bool kly_save_zone_loaded(KlySave *s, uint64_t zone_key) {
    if (!capture(s, zone_key)) return false;
    SaveZone *z = save_zone_get(s, zone_key, false);
    resolve_authored_globals(s, z);
    save_materialize_and_apply(s, zone_key, false, NULL); /* applies the zone's chunk too */
    save_retry_pending(s); /* references to this zone of records applied before it */
    return true;
}

void kly_save_zone_unloading(KlySave *s, uint64_t zone_key) {
    SaveZone *z = save_zone_get(s, zone_key, false);
    if (!z || !z->loaded) return;
    save_pending_drop_zone(s, zone_key);
    KlyBinWriter w = { 0 };
    save_zone_snapshot(s, z, &w, NULL);
    kly_vec_free(&z->chunk);
    z->chunk.data = w.bytes.data;
    z->chunk.len = w.bytes.len;
    z->chunk.cap = w.bytes.cap;
    EntityVec ents = { 0 };
    save_gather_zone(s, kly_entity_by_guid(s->ecs, zone_key), &ents);
    KlyBinWriter rw = { 0 };
    for (uint32_t i = 0; i < ents.len; ++i) {
        KlyEntity e = ents.data[i];
        uint64_t g = kly_entity_guid(s->ecs, e);
        if (g && kly_map_get_or(&s->live_guid, g, 0) == e) kly_map_remove(&s->live_guid, g);
        if (!save_is_global(s, e)) continue;
        g = save_ensure_guid(s, e);
        kly_vec_clear(&rw.bytes);
        save_write_full(s, e, &rw);
        save_parked_add(s, g, zone_key, rw.bytes.data, rw.bytes.len);
    }
    kly_bin_free(&rw);
    kly_vec_free(&ents);
    zone_free_baseline(z);
    z->loaded = false;
}

bool kly_save_zone_is_loaded(const KlySave *s, uint64_t zone_key) {
    SaveZone *z = save_zone_get((KlySave *)s, zone_key, false);
    return z && z->loaded;
}

bool kly_save_zone_info(KlySave *s, uint64_t zone_key, KlySaveZoneInfo *out) {
    SaveZone *z = save_zone_get(s, zone_key, false);
    if (!z) {
        if (out) memset(out, 0, sizeof *out);
        return false;
    }
    KlyBinWriter w = { 0 };
    save_zone_snapshot(s, z, &w, out);
    kly_bin_free(&w);
    return true;
}

uint32_t kly_save_zones(const KlySave *s, uint64_t *keys, uint32_t cap) {
    KlyVec(uint64_t) v = { 0 };
    for (uint32_t i = 0; i < s->zones.len; ++i)
        if (s->zones.data[i]->loaded || s->zones.data[i]->chunk.len) kly_vec_push(&v, s->zones.data[i]->key);
    save_sort_u64(v.data, v.len);
    for (uint32_t i = 0; i < v.len && i < cap; ++i) keys[i] = v.data[i];
    uint32_t n = v.len;
    kly_vec_free(&v);
    return n;
}

/* During a rollback, an entity that isn't one of the saved entities (made
 * by a chunk reader or an observer during the failed load, or during the
 * rollback itself) sits on the index of saved handle h: it is moved to
 * another index, so the saved entity gets its exact handle back. */
static bool squatter_moved(KlySave *s, KlyEntity h) {
    KlyEntity squat = kly_entity_from_index(s->ecs, kly_entity_index(h));
    if (!squat || squat == h) return false;
    uint64_t g = kly_entity_guid(s->ecs, squat), held;
    if (g && kly_map_get(&s->restore_handles, g, &held) && held == squat) return false;
    KlyEntity moved = kly_entity_relocate(s->ecs, squat);
    if (!moved) {
        kly_log_warn("save: entity %016llx made during a failed load holds a saved entity's index and can't move "
                     "now (deferred); the saved entity gets a new handle",
                     (unsigned long long)squat);
        return false;
    }
    if (g && kly_map_get_or(&s->live_guid, g, 0) == squat) kly_map_set(&s->live_guid, g, moved);
    if (g && kly_map_get_or(&s->known_globals, g, 0) == squat) kly_map_set(&s->known_globals, g, moved);
    return true;
}

KlyEntity save_new_entity(KlySave *s, uint64_t guid) {
    uint64_t h;
    KlyEntity e = 0;
    if (!s->restore_handles.count) {
        e = kly_entity_new(s->ecs);
    } else if (kly_map_get(&s->restore_handles, guid, &h) && !kly_entity_alive(s->ecs, h) &&
               (kly_entity_new_at(s->ecs, h) || (squatter_moved(s, h) && kly_entity_new_at(s->ecs, h)))) {
        e = h;
    } else {
        /* Entities the rollback makes on the way (reverted baselines that
         * a tombstone deletes again) stay off indices a pre-load entity
         * will take back. */
        EntityVec held = { 0 };
        for (;;) {
            e = kly_entity_new(s->ecs);
            if (!kly_map_has(&s->restore_index, kly_entity_index(e))) break;
            kly_vec_push(&held, e);
        }
        for (uint32_t i = 0; i < held.len; ++i) kly_entity_delete(s->ecs, held.data[i]);
        kly_vec_free(&held);
    }
    kly_entity_set_guid(s->ecs, e, guid);
    return e;
}

/* ---- reverting loaded zones (loading a save over a running world) ---- */

void save_revert_loaded_zones(KlySave *s) {
    /* Phase A: delete zone-local entities that aren't part of their zone's
     * baseline (runtime spawns, entities that wandered in). */
    for (uint32_t zi = 0; zi < s->zones.len; ++zi) {
        SaveZone *z = s->zones.data[zi];
        if (!z->loaded) continue;
        EntityVec ents = { 0 };
        save_gather_zone(s, kly_entity_by_guid(s->ecs, z->key), &ents);
        for (uint32_t i = 0; i < ents.len; ++i) {
            KlyEntity e = ents.data[i];
            if (!kly_entity_alive(s->ecs, e) || !is_saved_local(s, e)) continue;
            uint64_t g = kly_entity_guid(s->ecs, e);
            if (!g || !kly_map_has(&z->base_index, g)) kly_entity_delete(s->ecs, e);
        }
        kly_vec_free(&ents);
    }
    /* Phase B: recreate missing baseline entities, then reset every baseline
     * entity to its captured record. */
    typedef struct Pending { KlyEntity e; SaveZone *z; uint32_t base; } Pending;
    KlyVec(Pending) todo = { 0 };
    for (uint32_t zi = 0; zi < s->zones.len; ++zi) {
        SaveZone *z = s->zones.data[zi];
        if (!z->loaded) continue;
        KlyEntity zent = kly_entity_by_guid(s->ecs, z->key);
        EntityVec ents = { 0 };
        save_gather_zone(s, zent, &ents);
        KlyMap local = { 0 };
        for (uint32_t i = 0; i < ents.len; ++i) {
            uint64_t g = kly_entity_guid(s->ecs, ents.data[i]);
            if (g) kly_map_set(&local, g, ents.data[i]);
        }
        for (uint32_t b = 0; b < z->base.len; ++b) {
            uint64_t g = z->base.data[b].guid;
            KlyEntity e = kly_map_get_or(&local, g, 0);
            if (!e) {
                e = save_new_entity(s, g);
                if (zent) kly_add_id(s->ecs, e, kly_pair(KLY_ID(InZone), zent));
            }
            kly_map_set(&s->live_guid, g, e);
            kly_vec_push(&todo, ((Pending){ e, z, b }));
        }
        kly_map_free(&local);
        kly_vec_free(&ents);
    }
    for (uint32_t i = 0; i < todo.len; ++i) {
        const Pending *p = &todo.data[i];
        const SaveBase *b = &p->z->base.data[p->base];
        const uint8_t *ops = p->z->base_bytes.bytes.data + b->off;
        save_strip_to(s, p->e, ops, b->len);
        save_ops_apply(s, p->e, ops, b->len, NULL);
    }
    kly_vec_free(&todo);
}

/* ---- verification hashes ---- */

uint64_t kly_save_entity_hash(KlySave *s, KlyEntity e) {
    if (!kly_entity_alive(s->ecs, e)) return 0;
    kly_vec_clear(&s->scratch.bytes);
    save_write_full(s, e, &s->scratch);
    uint64_t h = kly_hash_combine(kly_entity_guid(s->ecs, e), save_zone_of(s, e));
    return kly_hash_bytes(s->scratch.bytes.data, s->scratch.bytes.len, h);
}

typedef struct HashEnt { uint64_t guid, h; } HashEnt;
static int cmp_hash_ent(const void *a, const void *b) {
    const HashEnt *x = a, *y = b;
    if (x->guid != y->guid) return x->guid < y->guid ? -1 : 1;
    return x->h < y->h ? -1 : x->h > y->h;
}

uint64_t kly_save_state_hash(KlySave *s) {
    /* Live saveable entities, independent of baselines. */
    EntityVec ents = { 0 };
    save_gather_profiled(s, &ents);
    KlyVec(HashEnt) hs = { 0 };
    for (uint32_t i = 0; i < ents.len; ++i) {
        KlyEntity e = ents.data[i];
        bool local = is_saved_local(s, e) && save_zone_of(s, e);
        if (!local && !save_is_global(s, e)) continue;
        save_ensure_guid(s, e);
    }
    for (uint32_t i = 0; i < ents.len; ++i) {
        KlyEntity e = ents.data[i];
        bool local = is_saved_local(s, e) && save_zone_of(s, e);
        if (!local && !save_is_global(s, e)) continue;
        kly_vec_push(&hs, ((HashEnt){ kly_entity_guid(s->ecs, e), kly_save_entity_hash(s, e) }));
    }
    if (hs.len > 1) qsort(hs.data, hs.len, sizeof(HashEnt), cmp_hash_ent);
    uint64_t h = 0x5a7e5a7eull;
    for (uint32_t i = 0; i < hs.len; ++i) h = kly_hash_combine(kly_hash_combine(h, hs.data[i].guid), hs.data[i].h);
    /* Everything a save would write: globals chunk, zone chunks, state. */
    KlyBinWriter w = { 0 };
    save_globals_snapshot(s, &w);
    h = kly_hash_bytes(w.bytes.data, w.bytes.len, h);
    uint64_t nz = kly_save_zones(s, NULL, 0);
    uint64_t *keys = kly_alloc(sizeof(uint64_t) * (nz ? nz : 1));
    kly_save_zones(s, keys, (uint32_t)nz);
    for (uint64_t i = 0; i < nz; ++i) {
        kly_vec_clear(&w.bytes);
        save_zone_snapshot(s, save_zone_get(s, keys[i], false), &w, NULL);
        if (w.bytes.len) h = kly_hash_bytes(w.bytes.data, w.bytes.len, kly_hash_combine(h, keys[i]));
    }
    uint64_t seed, counter;
    kly_guid_get_seed(s->ecs, &seed, &counter);
    h = kly_hash_combine(kly_hash_combine(h, seed), counter);
    for (uint32_t i = 0; i < s->rngs.len; ++i)
        h = kly_hash_combine(kly_hash_combine(h, s->rngs.data[i].rng->state), s->rngs.data[i].rng->inc);
    kly_free(keys);
    kly_bin_free(&w);
    kly_vec_free(&hs);
    kly_vec_free(&ents);
    return h;
}
