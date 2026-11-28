/* Klytotech save — the .ksave file.
 *
 *   "KSAV"  u32 version  u64 type_registry_hash
 *   varu type_count { str name, u64 layout_hash, u32 version }   (types the file uses, by name)
 *   chunks { u32 id, u64 key, u32 size, payload[size] }            (canonical order)
 *   u32 0                                                          (end of chunks)
 *   u64 checksum of every byte before it
 *
 * Chunk order: STAT, GLOB, ZONE (ascending zone key), then extension chunks
 * by id. Unknown chunk ids are kept and written back, so a save passing
 * through a build without some module doesn't lose that module's data.
 *
 * Reading parses and validates everything (checksum, structure, every value
 * decoded against the current types) before changing any state. */
#include "save_internal.h"

#include "kly/fs.h"

#include <stdio.h>
#include <stdlib.h>

#define KSAVE_MAGIC KLY_SAVE_FOURCC('K', 'S', 'A', 'V')
#define KSAVE_CHECK_SEED 0x6b736176652d6331ull

void kly_save_report_free(KlySaveReport *report) {
    if (!report) return;
    kly_sb_free(&report->warnings);
    memset(report, 0, sizeof *report);
}

/* ---- writing ---- */

typedef struct NameSet {
    KlyMap index;
    KlyVec(char *) names;
} NameSet;

static void name_add(KlyStr name, void *u) {
    NameSet *ns = u;
    if (kly_map_set(&ns->index, kly_hash_str(name), 1)) kly_vec_push(&ns->names, kly_strndup(name.ptr, name.len));
}

static void names_from_payload(NameSet *ns, const uint8_t *p, size_t n, bool global) {
    SavePayload pl;
    bool ok = global ? save_payload_parse_global(p, n, &pl) : save_payload_parse_zone(p, n, &pl);
    if (!ok) return;
    for (uint32_t i = 0; i < pl.recs.len; ++i) save_ops_names(pl.recs.data[i].ops, pl.recs.data[i].ops_len, name_add, ns);
    save_payload_free(&pl);
}

static int cmp_cstr(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static uint32_t chunk_begin(KlyBinWriter *w, uint32_t id, uint64_t key) {
    kly_bin_u32(w, id);
    kly_bin_u64(w, key);
    return kly_bin_reserve_u32(w);
}

static void chunk_end(KlyBinWriter *w, uint32_t size_at) {
    kly_bin_patch_u32(w, size_at, w->bytes.len - (size_at + 4));
}

typedef struct RngOut { const char *name; KlyRng st; } RngOut;
static int cmp_rng(const void *a, const void *b) { return strcmp(((const RngOut *)a)->name, ((const RngOut *)b)->name); }

typedef struct ExtOut { uint32_t id; uint64_t key; int32_t reg; int32_t unk; } ExtOut;
static int cmp_ext(const void *a, const void *b) {
    const ExtOut *x = a, *y = b;
    if (x->id != y->id) return x->id < y->id ? -1 : 1;
    return x->key < y->key ? -1 : x->key > y->key;
}

void kly_save_write_mem(KlySave *s, KlyBinWriter *out) {
    KlyBinWriter body = { 0 };
    NameSet names = { 0 };

    /* State: world seed, GUID generator, designer RNG streams. */
    uint32_t at = chunk_begin(&body, KLY_SAVE_CHUNK_STATE, 0);
    uint64_t seed, counter;
    kly_guid_get_seed(s->ecs, &seed, &counter);
    kly_bin_u64(&body, kly_rng_world_seed());
    kly_bin_u64(&body, seed);
    kly_bin_u64(&body, counter);
    KlyVec(RngOut) rngs = { 0 };
    for (uint32_t i = 0; i < s->rngs.len; ++i) kly_vec_push(&rngs, ((RngOut){ s->rngs.data[i].name, *s->rngs.data[i].rng }));
    for (uint32_t i = 0; i < s->pending_rngs.len; ++i)
        kly_vec_push(&rngs, ((RngOut){ s->pending_rngs.data[i].name, s->pending_rngs.data[i].state }));
    if (rngs.len > 1) qsort(rngs.data, rngs.len, sizeof(RngOut), cmp_rng);
    kly_bin_varu(&body, rngs.len);
    for (uint32_t i = 0; i < rngs.len; ++i) {
        kly_bin_str(&body, rngs.data[i].name);
        kly_bin_u64(&body, rngs.data[i].st.state);
        kly_bin_u64(&body, rngs.data[i].st.inc);
    }
    kly_vec_free(&rngs);
    chunk_end(&body, at);

    /* Global entities. */
    at = chunk_begin(&body, KLY_SAVE_CHUNK_GLOBAL, 0);
    uint32_t start = body.bytes.len;
    save_globals_snapshot(s, &body);
    if (body.bytes.len == start) body.bytes.len = start - 16; /* empty: drop the chunk */
    else {
        names_from_payload(&names, body.bytes.data + start, body.bytes.len - start, true);
        chunk_end(&body, at);
    }

    /* Zones, ascending key. */
    uint32_t nz = kly_save_zones(s, NULL, 0);
    uint64_t *keys = kly_alloc(sizeof(uint64_t) * (nz ? nz : 1));
    kly_save_zones(s, keys, nz);
    for (uint32_t i = 0; i < nz; ++i) {
        at = chunk_begin(&body, KLY_SAVE_CHUNK_ZONE, keys[i]);
        start = body.bytes.len;
        save_zone_snapshot(s, save_zone_get(s, keys[i], false), &body, NULL);
        if (body.bytes.len == start) {
            body.bytes.len = start - 16;
            continue;
        }
        names_from_payload(&names, body.bytes.data + start, body.bytes.len - start, false);
        chunk_end(&body, at);
    }
    kly_free(keys);

    /* Extension chunks (registered modules, then preserved unknown ones). */
    KlyVec(ExtOut) ext = { 0 };
    for (uint32_t i = 0; i < s->chunks.len; ++i) kly_vec_push(&ext, ((ExtOut){ s->chunks.data[i].id, 0, (int32_t)i, -1 }));
    for (uint32_t i = 0; i < s->unknown.len; ++i) {
        bool registered = false;
        for (uint32_t k = 0; k < s->chunks.len; ++k) registered |= s->chunks.data[k].id == s->unknown.data[i].id;
        if (!registered) kly_vec_push(&ext, ((ExtOut){ s->unknown.data[i].id, s->unknown.data[i].key, -1, (int32_t)i }));
    }
    if (ext.len > 1) qsort(ext.data, ext.len, sizeof(ExtOut), cmp_ext);
    for (uint32_t i = 0; i < ext.len; ++i) {
        at = chunk_begin(&body, ext.data[i].id, ext.data[i].key);
        if (ext.data[i].reg >= 0) {
            const KlySaveChunkDesc *d = &s->chunks.data[ext.data[i].reg];
            d->write(d->user, &body);
        } else {
            const SaveUnknownChunk *u = &s->unknown.data[ext.data[i].unk];
            kly_bin_bytes(&body, u->bytes.data, u->bytes.len);
        }
        chunk_end(&body, at);
    }
    kly_vec_free(&ext);

    /* Header, then body, end marker and checksum. */
    uint32_t base = out->bytes.len;
    kly_bin_u32(out, KSAVE_MAGIC);
    kly_bin_u32(out, KLY_SAVE_VERSION);
    kly_bin_u64(out, kly_types_registry_hash(kly_ecs_types(s->ecs)));
    if (names.names.len > 1) qsort(names.names.data, names.names.len, sizeof(char *), cmp_cstr);
    kly_bin_varu(out, names.names.len);
    for (uint32_t i = 0; i < names.names.len; ++i) {
        KlyId id = kly_component_lookup(s->ecs, names.names.data[i]);
        const KlyTypeDesc *t = id ? kly_component_type(s->ecs, id) : NULL;
        kly_bin_str(out, names.names.data[i]);
        kly_bin_u64(out, t ? t->layout_hash : 0);
        kly_bin_u32(out, t ? t->version : 0);
        kly_free(names.names.data[i]);
    }
    kly_vec_free(&names.names);
    kly_map_free(&names.index);
    kly_bin_bytes(out, body.bytes.data, body.bytes.len);
    kly_bin_u32(out, 0);
    kly_bin_u64(out, kly_hash_bytes(out->bytes.data + base, out->bytes.len - base, KSAVE_CHECK_SEED));
    kly_bin_free(&body);
}

bool kly_save_write_file(KlySave *s, const char *path) {
    KlyBinWriter w = { 0 };
    kly_save_write_mem(s, &w);
    bool ok = kly_fs_write(path, w.bytes.data, w.bytes.len);
    if (!ok) kly_log_error("save: cannot write '%s'", path);
    kly_bin_free(&w);
    return ok;
}

/* ---- reading ---- */

typedef struct FileChunk {
    uint32_t id;
    uint64_t key;
    const uint8_t *p;
    uint32_t n;
} FileChunk;

typedef struct Loader {
    KlySave *s;
    KlySaveReport *rep;
    KlyMap seen_lines;
    KlyStrBuf scratch;
    bool rolling_back; /* loading the pre-load snapshot: no snapshot of its own */
} Loader;

/* Appends each distinct line of `text` to the report once. */
static void report_lines(Loader *L, const char *text, size_t len) {
    size_t i = 0;
    while (i < len) {
        size_t j = i;
        while (j < len && text[j] != '\n') j++;
        if (j > i && kly_map_set(&L->seen_lines, kly_hash_bytes(text + i, j - i, 0), 1)) {
            kly_sb_append(&L->rep->warnings, (KlyStr){ text + i, j - i });
            kly_sb_append_char(&L->rep->warnings, '\n');
            L->rep->warning_count++;
        }
        i = j + 1;
    }
}

static void warnf(Loader *L, const char *fmt, const char *a) {
    char buf[512];
    snprintf(buf, sizeof buf, fmt, a);
    report_lines(L, buf, strlen(buf));
}

static bool fail(Loader *L, const char *msg) {
    snprintf(L->rep->error, sizeof L->rep->error, "%s", msg);
    return false;
}

static bool validate_payload(Loader *L, const FileChunk *c, bool global) {
    SavePayload pl;
    bool ok = global ? save_payload_parse_global(c->p, c->n, &pl) : save_payload_parse_zone(c->p, c->n, &pl);
    if (!ok) return false;
    kly_sb_clear(&L->scratch);
    for (uint32_t i = 0; i < pl.recs.len && ok; ++i)
        ok = save_ops_validate(L->s, pl.recs.data[i].ops, pl.recs.data[i].ops_len, &L->scratch);
    report_lines(L, kly_sb_cstr(&L->scratch), L->scratch.len);
    save_payload_free(&pl);
    return ok;
}

/* Rollback, before its commit: saved entities that the failed load
 * recreated (a handle other than the one their GUID had before it), or that
 * sit on an index a pre-load entity held, are deleted, so the rollback
 * recreates every saved entity at its old handle (save_new_entity). */
static void drop_moved_entities(KlySave *s) {
    EntityVec ents = { 0 };
    save_gather_saved(s, &ents);
    for (uint32_t i = 0; i < ents.len; ++i) {
        KlyEntity e = ents.data[i];
        if (!kly_entity_alive(s->ecs, e)) continue;
        uint64_t g = kly_entity_guid(s->ecs, e), h;
        bool moved = g && kly_map_get(&s->restore_handles, g, &h) && h != e;
        bool squatting = kly_map_get(&s->restore_index, kly_entity_index(e), &h) && h != e;
        if (moved || squatting) kly_entity_delete(s->ecs, e);
    }
    kly_vec_free(&ents);
}

static bool load(Loader *L, const uint8_t *data, size_t size) {
    KlySave *s = L->s;
    if (size < 4 + 4 + 8 + 1 + 4 + 8) return fail(L, "save file is truncated");
    uint64_t stored = 0;
    for (int i = 0; i < 8; ++i) stored |= (uint64_t)data[size - 8 + i] << (8 * i);
    KlyBinReader r = kly_bin_reader(data, size - 8);
    if (kly_bin_read_u32(&r) != KSAVE_MAGIC) return fail(L, "not a save file");
    if (kly_hash_bytes(data, size - 8, KSAVE_CHECK_SEED) != stored) return fail(L, "save file is corrupt or truncated");
    uint32_t version = kly_bin_read_u32(&r);
    if (version == 0 || version > KLY_SAVE_VERSION) return fail(L, "save file version is not supported");
    kly_bin_read_u64(&r); /* registry hash: informational; the per-type table is authoritative */
    uint64_t ntypes = kly_bin_read_varu(&r);
    if (r.failed || ntypes > kly_bin_remaining(&r)) return fail(L, "save header is corrupt");
    for (uint64_t i = 0; i < ntypes && !r.failed; ++i) {
        KlyStr name = kly_bin_read_str(&r);
        uint64_t layout = kly_bin_read_u64(&r);
        kly_bin_read_u32(&r);
        char cname[256];
        snprintf(cname, sizeof cname, "%.*s", KLY_STR_ARG(name));
        KlyId id = kly_component_lookup(s->ecs, cname);
        if (!id) warnf(L, "component '%s' is not registered; its saved data is skipped", cname);
        else if (layout && kly_component_type(s->ecs, id)->layout_hash != layout)
            warnf(L, "component '%s' changed layout since the save; migrating by field name", cname);
    }
    KlyVec(FileChunk) chunks = { 0 };
    for (;;) {
        uint32_t id = kly_bin_read_u32(&r);
        if (r.failed || id == 0) break;
        FileChunk c = { .id = id };
        c.key = kly_bin_read_u64(&r);
        c.n = kly_bin_read_u32(&r);
        c.p = kly_bin_read_bytes(&r, c.n);
        if (r.failed) break;
        kly_vec_push(&chunks, c);
    }
    bool ok = !r.failed && r.p == r.end;
    if (!ok) fail(L, "save chunks are corrupt");

    /* Validate every chunk before touching any state. */
    const FileChunk *state = NULL, *global = NULL;
    KlyMap zone_keys = { 0 };
    for (uint32_t i = 0; i < chunks.len && ok; ++i) {
        const FileChunk *c = &chunks.data[i];
        if (c->id == KLY_SAVE_CHUNK_STATE) {
            if (state) ok = fail(L, "duplicate state chunk");
            state = c;
        } else if (c->id == KLY_SAVE_CHUNK_GLOBAL) {
            if (global) ok = fail(L, "duplicate global chunk");
            else if (!validate_payload(L, c, true)) ok = fail(L, "global chunk is corrupt");
            global = c;
        } else if (c->id == KLY_SAVE_CHUNK_ZONE) {
            if (!kly_map_set(&zone_keys, c->key, i)) ok = fail(L, "duplicate zone chunk");
            else if (!validate_payload(L, c, false)) ok = fail(L, "zone chunk is corrupt");
        }
    }
    uint64_t world_seed = 0, guid_seed = 0, guid_counter = 0;
    KlyVec(SaveRngPending) rng_states = { 0 };
    if (ok && state) {
        KlyBinReader sr = kly_bin_reader(state->p, state->n);
        world_seed = kly_bin_read_u64(&sr);
        guid_seed = kly_bin_read_u64(&sr);
        guid_counter = kly_bin_read_u64(&sr);
        uint64_t n = kly_bin_read_varu(&sr);
        if (sr.failed || n > kly_bin_remaining(&sr)) n = 0, sr.failed = true;
        for (uint64_t i = 0; i < n && !sr.failed; ++i) {
            KlyStr name = kly_bin_read_str(&sr);
            KlyRng st;
            st.state = kly_bin_read_u64(&sr);
            st.inc = kly_bin_read_u64(&sr);
            if (!sr.failed) kly_vec_push(&rng_states, ((SaveRngPending){ kly_strndup(name.ptr, name.len), st }));
        }
        if (sr.failed || sr.p != sr.end) ok = fail(L, "state chunk is corrupt");
    } else if (ok) {
        ok = fail(L, "save file has no state chunk");
    }
    /* Registered chunks check their payloads too, so a chunk that would fail
     * to read stops the load here rather than after the commit. */
    for (uint32_t k = 0; k < s->chunks.len && ok; ++k) {
        const KlySaveChunkDesc *d = &s->chunks.data[k];
        if (!d->validate) continue;
        for (uint32_t i = 0; i < chunks.len && ok; ++i) {
            if (chunks.data[i].id != d->id) continue;
            KlyBinReader cr = kly_bin_reader(chunks.data[i].p, chunks.data[i].n);
            kly_sb_clear(&L->scratch);
            if (!d->validate(d->user, &cr, &L->scratch)) {
                snprintf(L->rep->error, sizeof L->rep->error, "chunk '%s' is invalid: %s", d->name,
                         kly_sb_cstr(&L->scratch));
                ok = false;
            }
            break;
        }
    }
    if (!ok) {
        for (uint32_t i = 0; i < rng_states.len; ++i) kly_free(rng_states.data[i].name);
        kly_vec_free(&rng_states);
        kly_map_free(&zone_keys);
        kly_vec_free(&chunks);
        return false;
    }

    /* Registered chunks are read after the commit, and a read can still fail
     * (no validate hook, or one that disagrees with read). A snapshot of the
     * current state, taken first, is loaded back in that case, so a failed
     * load never leaves the save partly applied. */
    KlyBinWriter undo = { 0 };
    bool has_undo = false;
    for (uint32_t k = 0; k < s->chunks.len && !L->rolling_back && !has_undo; ++k)
        for (uint32_t i = 0; i < chunks.len && !has_undo; ++i) has_undo = chunks.data[i].id == s->chunks.data[k].id;
    KlyMap handles = { 0 }; /* guid -> handle before the commit, for the rollback */
    if (has_undo) {
        kly_save_write_mem(s, &undo);
        EntityVec before = { 0 };
        save_gather_saved(s, &before);
        for (uint32_t i = 0; i < before.len; ++i) {
            uint64_t g = kly_entity_guid(s->ecs, before.data[i]);
            if (g) kly_map_set(&handles, g, before.data[i]);
        }
        kly_vec_free(&before);
    }
    if (L->rolling_back && s->restore_handles.count) drop_moved_entities(s);

    /* ---- commit ---- */
    SavePayload gl = { 0 };
    if (global) save_payload_parse_global(global->p, global->n, &gl);
    KlyMap file_globals = { 0 };
    for (uint32_t i = 0; i < gl.tombs.len; ++i) kly_map_set(&file_globals, gl.tombs.data[i], 1);
    for (uint32_t i = 0; i < gl.recs.len; ++i) kly_map_set(&file_globals, gl.recs.data[i].guid, 1);

    kly_save_drop_unresolved(s); /* the state they belong to is replaced */
    save_revert_loaded_zones(s);
    /* Live global entities are replaced by the file's, except authored ones
     * of loaded zones the file never heard of. */
    EntityVec ents = { 0 };
    save_gather_profiled(s, &ents);
    kly_map_clear(&s->known_globals);
    for (uint32_t i = 0; i < ents.len; ++i) {
        KlyEntity e = ents.data[i];
        if (!kly_entity_alive(s->ecs, e) || !save_is_global(s, e)) continue;
        uint64_t g = kly_entity_guid(s->ecs, e);
        bool authored = false;
        for (uint32_t zi = 0; zi < s->zones.len && !authored; ++zi)
            authored = s->zones.data[zi]->loaded && kly_map_has(&s->zones.data[zi]->authored_globals, g);
        if (g && authored && !kly_map_has(&file_globals, g)) kly_map_set(&s->known_globals, g, e);
        else kly_entity_delete(s->ecs, e);
    }
    kly_vec_free(&ents);

    for (uint32_t zi = 0; zi < s->zones.len; ++zi) kly_vec_clear(&s->zones.data[zi]->chunk);
    for (uint32_t i = 0; i < zone_keys.count; ++i) {
        const FileChunk *c = &chunks.data[zone_keys.values[i]];
        SaveZone *z = save_zone_get(s, c->key, true);
        kly_vec_reserve(&z->chunk, c->n);
        memcpy(z->chunk.data, c->p, c->n);
        z->chunk.len = c->n;
    }
    save_parked_clear(s);
    for (uint32_t i = 0; i < gl.recs.len; ++i)
        save_parked_add(s, gl.recs.data[i].guid, gl.recs.data[i].zone, gl.recs.data[i].ops, gl.recs.data[i].ops_len);
    kly_map_clear(&s->global_tombs);
    for (uint32_t i = 0; i < gl.tombs.len; ++i) kly_map_set(&s->global_tombs, gl.tombs.data[i], 1);

    kly_rng_set_world_seed(world_seed);
    kly_guid_set_seed(s->ecs, guid_seed, guid_counter);
    for (uint32_t i = 0; i < s->pending_rngs.len; ++i) kly_free(s->pending_rngs.data[i].name);
    kly_vec_clear(&s->pending_rngs);
    for (uint32_t i = 0; i < rng_states.len; ++i) {
        bool tracked = false;
        for (uint32_t k = 0; k < s->rngs.len && !tracked; ++k)
            if (strcmp(s->rngs.data[k].name, rng_states.data[i].name) == 0) {
                *s->rngs.data[k].rng = rng_states.data[i].state;
                tracked = true;
            }
        if (tracked) kly_free(rng_states.data[i].name);
        else kly_vec_push(&s->pending_rngs, rng_states.data[i]);
    }
    kly_vec_free(&rng_states);

    save_materialize_and_apply(s, 0, true, NULL); /* every loaded zone, plus their globals */
    save_retry_pending(s);

    for (uint32_t i = 0; i < s->unknown.len; ++i) kly_vec_free(&s->unknown.data[i].bytes);
    kly_vec_clear(&s->unknown);
    for (uint32_t i = 0; i < chunks.len; ++i) {
        const FileChunk *c = &chunks.data[i];
        if (c->id == KLY_SAVE_CHUNK_STATE || c->id == KLY_SAVE_CHUNK_GLOBAL || c->id == KLY_SAVE_CHUNK_ZONE) continue;
        bool registered = false;
        for (uint32_t k = 0; k < s->chunks.len; ++k) registered |= s->chunks.data[k].id == c->id;
        if (registered) continue;
        char idbuf[16];
        snprintf(idbuf, sizeof idbuf, "%08x", c->id);
        warnf(L, "unknown chunk %s kept as is", idbuf);
        SaveUnknownChunk u = { .id = c->id, .key = c->key };
        kly_vec_reserve(&u.bytes, c->n);
        if (c->n) memcpy(u.bytes.data, c->p, c->n);
        u.bytes.len = c->n;
        kly_vec_push(&s->unknown, u);
    }
    for (uint32_t k = 0; k < s->chunks.len && ok; ++k) {
        const KlySaveChunkDesc *d = &s->chunks.data[k];
        const FileChunk *found = NULL;
        for (uint32_t i = 0; i < chunks.len && !found; ++i)
            if (chunks.data[i].id == d->id) found = &chunks.data[i];
        if (!found) {
            if (d->clear) d->clear(d->user);
            continue;
        }
        KlyBinReader cr = kly_bin_reader(found->p, found->n);
        kly_sb_clear(&L->scratch);
        if (!d->read(d->user, &cr, &L->scratch)) {
            /* Only chunks without a validate hook (or with one that
             * disagrees with read) get here: rolled back below. */
            snprintf(L->rep->error, sizeof L->rep->error, "chunk '%s' failed to load: %s", d->name,
                     kly_sb_cstr(&L->scratch));
            ok = false;
        } else {
            report_lines(L, kly_sb_cstr(&L->scratch), L->scratch.len);
        }
    }
    kly_map_free(&file_globals);
    save_payload_free(&gl);
    kly_map_free(&zone_keys);
    kly_vec_free(&chunks);
    if (!ok && has_undo) {
        KlySaveReport back_rep = { 0 };
        Loader back = { .s = s, .rep = &back_rep, .rolling_back = true };
        kly_map_free(&s->restore_handles);
        kly_map_free(&s->restore_index);
        s->restore_handles = handles;
        handles = (KlyMap){ 0 };
        for (uint32_t i = 0; i < s->restore_handles.count; ++i)
            kly_map_set(&s->restore_index, kly_entity_index(s->restore_handles.values[i]),
                        s->restore_handles.values[i]);
        if (!load(&back, undo.bytes.data, undo.bytes.len))
            kly_log_error("save: restoring the state before a failed load failed too: %s", back_rep.error);
        kly_map_free(&s->restore_handles);
        kly_map_free(&s->restore_index);
        kly_map_free(&back.seen_lines);
        kly_sb_free(&back.scratch);
        kly_save_report_free(&back_rep);
    }
    kly_map_free(&handles);
    kly_bin_free(&undo);
    return ok;
}

bool kly_save_read_mem(KlySave *s, const void *data, size_t size, KlySaveReport *report) {
    KlySaveReport local = { 0 };
    Loader L = { .s = s, .rep = report ? report : &local };
    L.rep->error[0] = 0;
    bool ok = load(&L, data, size);
    if (!ok) kly_log_debug("save: load failed: %s", L.rep->error);
    kly_map_free(&L.seen_lines);
    kly_sb_free(&L.scratch);
    kly_save_report_free(&local);
    return ok;
}

bool kly_save_read_file(KlySave *s, const char *path, KlySaveReport *report) {
    size_t n = 0;
    char *data = kly_fs_read(path, &n);
    if (!data) {
        if (report) snprintf(report->error, sizeof report->error, "cannot read '%s'", path);
        return false;
    }
    bool ok = kly_save_read_mem(s, data, n, report);
    kly_free(data);
    return ok;
}
