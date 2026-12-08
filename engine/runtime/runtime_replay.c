/* Session recording and replay verification.
 *
 * A session is two files: `path`, the platform's input recording (the
 * per-tick action states), and `path`.khash, the digest stream: a header,
 * then per tick the digest cells that changed since the previous tick:
 *
 *   header   "KLYH" u32, version u32, tick_hz, digest flags, input map hash
 *            u64, project name, tick count u32 and (version 2) the offset of
 *            the event list u32 (both patched when recording stops)
 *   per tick new names (strings, appended to the name table), removed cells
 *            (guid u64, name index), changed cells (guid u64, name index,
 *            hash u64), the digest hash u64
 *   events   (version 2) count varu, then per event: tick u64, kind varu.
 *            Simulation-affecting runtime events that are not input: a
 *            streaming settle made by a save (kind 1) after that tick. A
 *            replay repeats them at the same tick boundary. (Version 3)
 *            the tick the character base became visible (kind 2): the
 *            switch from stand-ins to real bakes, which a replay makes at
 *            the same tick whatever its own base generation's timing.
 *            (Version 4) a game UI event a tick saw (kind 3), at that
 *            tick's start: type varu, id, action and text strings, value
 *            f32; a replay delivers these instead of its live UI's.
 *            (Version 5) save slot file input (kind 4, runtime_slots.c):
 *            op varu (1 save, 2 load, 3 delete, 4 a list of slots read),
 *            slot string, ok u8, error string, data (varu size, bytes: a
 *            load's save file, a list's slots); a replay takes them in
 *            order instead of touching the save folder. From version 5
 *            every event's tick is the session clock, the ticks run since
 *            recording began, which a load (turning the game's tick back)
 *            doesn't move back; older versions' ticks are the game's
 *            ticks, turned into the clock when the replay starts.
 *            (Version 6) the input bindings when recording started (kind
 *            5, at clock 0): the map as input.kdl text, applied when the
 *            replay starts; a debug edit (kind 6, kly_runtime_debug_edit):
 *            op varu, guid u64, component and KDL strings, made again
 *            after that clock tick (clock 0: when the replay starts).
 *            Version 5 streams read as they are (no kinds 5 and 6).
 *
 * Verifying rebuilds the recorded digest tick by tick and compares it with
 * the live one; the first mismatch names its tick and cell. */
#include "runtime_internal.h"

#define KHASH_MAGIC 0x48594c4bu /* "KLYH" */
#define KHASH_VERSION 6u

enum { EVENT_SETTLE = 1, EVENT_CHAR_BASE = 2, EVENT_UI = 3, EVENT_IO = 4, EVENT_BINDINGS = 5, EVENT_EDIT = 6 };

typedef struct RtSessionIo {
    uint32_t op;
    char *slot, *error;
    bool ok;
    uint8_t *data;
    size_t size;
} RtSessionIo;

typedef struct RtSessionEvent {
    uint64_t tick;            /* the session clock */
    uint32_t kind;
    RtUiEvent ui; /* EVENT_UI (owned strings) */
    RtSessionIo io; /* EVENT_IO (owned) */
    /* EVENT_BINDINGS (text), EVENT_EDIT (op, guid, comp, text); owned */
    uint32_t op;
    uint64_t guid;
    char *comp, *text;
} RtSessionEvent;

static void event_free(RtSessionEvent *ev) {
    if (ev->kind == EVENT_UI) rt_ui_event_free(&ev->ui);
    if (ev->kind == EVENT_IO) {
        kly_free(ev->io.slot);
        kly_free(ev->io.error);
        kly_free(ev->io.data);
    }
    kly_free(ev->comp);
    kly_free(ev->text);
}

typedef KlyVec(const char *) NameVec;

struct RtSession {
    bool recording, replaying, verify, verify_done;
    uint32_t flags;
    char *path;
    KlyInputRecording *rec;
    /* digest stream */
    KlyBinWriter out;
    uint32_t count_at, events_at;
    KlyVec(RtSessionEvent) events;
    uint32_t next_event;
    uint32_t next_io;         /* replay: the next EVENT_IO to take */
    uint64_t clock;           /* ticks since the session began */
    bool io_mismatch;         /* warned once */
    uint32_t version;         /* of the replayed digest stream */
    bool char_base_marked;
    uint32_t ticks;
    KlyMap name_index;        /* interned name -> index */
    NameVec names;
    KlyStateDigest prev, cur, next;
    /* verify */
    char *file;
    size_t file_size;
    KlyBinReader rd;
    uint32_t file_ticks;
    KlyReplayResult result;
};

static RtSession *session_new(KlyRuntime *rt, const char *path) {
    rt_session_free(rt);
    RtSession *s = KLY_NEW(RtSession);
    s->path = kly_strdup(path);
    rt->session = s;
    return s;
}

void rt_session_free(KlyRuntime *rt) {
    RtSession *s = rt->session;
    if (!s) return;
    if (s->recording) kly_input_record(rt->input, NULL);
    if (s->replaying) kly_input_replay(rt->input, NULL);
    kly_input_recording_destroy(s->rec);
    kly_bin_free(&s->out);
    kly_map_free(&s->name_index);
    kly_vec_free(&s->names);
    kly_vec_foreach(RtSessionEvent, ev, &s->events) event_free(ev);
    kly_vec_free(&s->events);
    kly_digest_free(&s->prev);
    kly_digest_free(&s->cur);
    kly_digest_free(&s->next);
    kly_free(s->file);
    kly_free(s->path);
    kly_free(s);
    rt->session = NULL;
}

static void hash_path(const char *path, KlyStrBuf *sb) {
    kly_sb_append_c(sb, path);
    kly_sb_append_c(sb, ".khash");
}

/* ---- recording ---- */

static int cell_cmp(const KlyDigestCell *x, const KlyDigestCell *y) {
    if (x->guid != y->guid) return x->guid < y->guid ? -1 : 1;
    return strcmp(x->name, y->name);
}

static uint32_t name_id(RtSession *s, const char *name, uint32_t *new_names) {
    uint64_t v;
    if (kly_map_get(&s->name_index, (uint64_t)(uintptr_t)name, &v)) return (uint32_t)v;
    kly_map_set(&s->name_index, (uint64_t)(uintptr_t)name, s->names.len);
    kly_vec_push(&s->names, name);
    (*new_names)++;
    return s->names.len - 1;
}

/* Writes the difference between prev and cur. */
static void write_delta(RtSession *s) {
    KlyBinWriter *w = &s->out;
    const KlyStateDigest *a = &s->prev, *b = &s->cur;
    /* Names first, so every index below is defined when read. */
    uint32_t first_new = s->names.len, added = 0;
    kly_vec_foreach(KlyDigestCell, c, &b->cells) name_id(s, c->name, &added);
    kly_bin_varu(w, added);
    for (uint32_t i = first_new; i < s->names.len; ++i) kly_bin_str(w, s->names.data[i]);
    uint32_t removed = 0, changed = 0;
    for (int pass = 0; pass < 2; ++pass) {
        uint32_t at = kly_bin_reserve_u32(w);
        uint32_t i = 0, j = 0, n = 0;
        while (i < a->cells.len || j < b->cells.len) {
            const KlyDigestCell *x = i < a->cells.len ? &a->cells.data[i] : NULL;
            const KlyDigestCell *y = j < b->cells.len ? &b->cells.data[j] : NULL;
            int c = !x ? 1 : !y ? -1 : cell_cmp(x, y);
            if (c < 0) { /* removed */
                if (pass == 0) {
                    kly_bin_u64(w, x->guid);
                    kly_bin_varu(w, name_id(s, x->name, &added));
                    n++;
                }
                i++;
            } else if (c > 0 || x->hash != y->hash) { /* added or changed */
                if (pass == 1) {
                    kly_bin_u64(w, y->guid);
                    kly_bin_varu(w, name_id(s, y->name, &added));
                    kly_bin_u64(w, y->hash);
                    n++;
                }
                if (c == 0) i++;
                j++;
            } else {
                i++, j++;
            }
        }
        kly_bin_patch_u32(w, at, n);
        if (pass == 0) removed = n;
        else changed = n;
    }
    KLY_UNUSED(removed), KLY_UNUSED(changed);
    kly_bin_u64(w, b->hash);
}

bool kly_runtime_record_start(KlyRuntime *rt, const char *path, uint32_t flags) {
    RtSession *s = session_new(rt, path);
    s->recording = true;
    s->flags = flags ? flags : KLY_DIGEST_ALL;
    s->rec = kly_input_recording_create();
    kly_input_record(rt->input, s->rec);
    KlyBinWriter *w = &s->out;
    kly_bin_u32(w, KHASH_MAGIC);
    kly_bin_u32(w, KHASH_VERSION);
    kly_bin_varu(w, rt->hz);
    kly_bin_varu(w, s->flags);
    kly_bin_u64(w, kly_input_map_hash(rt->input_map));
    kly_bin_str(w, kly_project_name(rt->project));
    s->count_at = kly_bin_reserve_u32(w);
    s->events_at = kly_bin_reserve_u32(w);
    /* the bindings the session starts with (the player's input.user) */
    kly_vec_push(&s->events, ((RtSessionEvent){ .tick = s->clock, .kind = EVENT_BINDINGS, .text = rt_rebind_text(rt) }));
    return true;
}

void rt_session_mark_settle(KlyRuntime *rt) {
    RtSession *s = rt->session;
    if (s && s->recording) kly_vec_push(&s->events, ((RtSessionEvent){ s->clock, EVENT_SETTLE }));
}

void rt_session_mark_char_base(KlyRuntime *rt) {
    RtSession *s = rt->session;
    if (!s || !s->recording || s->char_base_marked) return;
    s->char_base_marked = true;
    kly_vec_push(&s->events, ((RtSessionEvent){ s->clock, EVENT_CHAR_BASE }));
}

bool rt_session_recording(const KlyRuntime *rt) { return rt->session && rt->session->recording; }
bool rt_session_replaying(const KlyRuntime *rt) { return rt->session && rt->session->replaying; }

static RtUiEvent ui_copy(const RtUiEvent *e) {
    return (RtUiEvent){ e->type, kly_strdup(e->id ? e->id : ""), kly_strdup(e->action ? e->action : ""),
                        kly_strdup(e->text ? e->text : ""), e->value };
}

/* At the start of the tick after rt->tick: recorded with that tick, as
 * the replay takes them back at the same point. */
void rt_session_record_ui(KlyRuntime *rt, const RtUiEvent *e) {
    RtSession *s = rt->session;
    if (!s || !s->recording) return;
    kly_vec_push(&s->events, ((RtSessionEvent){ s->clock, EVENT_UI, ui_copy(e) }));
}

void rt_session_take_ui(KlyRuntime *rt, RtUiEventVec *out) {
    RtSession *s = rt->session;
    if (!s || !s->replaying) return;
    kly_vec_foreach(const RtSessionEvent, ev, &s->events)
        if (ev->kind == EVENT_UI && ev->tick == s->clock) kly_vec_push(out, ui_copy(&ev->ui));
}

bool rt_session_char_base_tick(const KlyRuntime *rt, uint64_t *tick) {
    const RtSession *s = rt->session;
    if (!s || !s->replaying || s->version < 3) return false;
    *tick = UINT64_MAX;
    /* in the game's ticks (the clock's offset from them now) */
    kly_vec_foreach(const RtSessionEvent, ev, &s->events) if (ev->kind == EVENT_CHAR_BASE) {
        *tick = ev->tick + (rt->tick - s->clock);
        break;
    }
    return true;
}

void rt_session_advance(KlyRuntime *rt) {
    if (rt->session) rt->session->clock++;
}

void rt_session_record_io(KlyRuntime *rt, uint32_t op, const char *slot, bool ok, const char *error, const void *data,
                          size_t size) {
    RtSession *s = rt->session;
    if (!s || !s->recording) return;
    RtSessionEvent ev = { .tick = s->clock, .kind = EVENT_IO };
    ev.io = (RtSessionIo){ op, kly_strdup(slot ? slot : ""), kly_strdup(error ? error : ""), ok, NULL, size };
    if (size) {
        ev.io.data = kly_alloc(size);
        memcpy(ev.io.data, data, size);
    }
    kly_vec_push(&s->events, ev);
}

bool rt_session_take_io(KlyRuntime *rt, uint32_t op, const char *slot, RtIoEvent *out) {
    RtSession *s = rt->session;
    if (!s || !s->replaying) return false;
    while (s->next_io < s->events.len && s->events.data[s->next_io].kind != EVENT_IO) s->next_io++;
    if (s->next_io >= s->events.len) return false;
    const RtSessionEvent *ev = &s->events.data[s->next_io];
    if (ev->tick != s->clock || ev->io.op != op || strcmp(ev->io.slot, slot ? slot : "") != 0) {
        /* the replay asks for something else than the recording did: it
         * has diverged already (the digest says where); go on live */
        if (!s->io_mismatch)
            kly_log_warn("runtime: replay asked for save slot input the recording doesn't have (tick %llu)",
                         (unsigned long long)s->clock);
        s->io_mismatch = true;
        return false;
    }
    s->next_io++;
    *out = (RtIoEvent){ ev->io.op, ev->io.slot, ev->io.error, ev->io.ok, ev->io.data, ev->io.size };
    return true;
}

bool kly_runtime_record_stop(KlyRuntime *rt) {
    RtSession *s = rt->session;
    if (!s || !s->recording) return false;
    kly_input_record(rt->input, NULL);
    s->recording = false;
    kly_bin_patch_u32(&s->out, s->count_at, s->ticks);
    kly_bin_patch_u32(&s->out, s->events_at, s->out.bytes.len);
    kly_bin_varu(&s->out, s->events.len);
    kly_vec_foreach(RtSessionEvent, ev, &s->events) {
        kly_bin_u64(&s->out, ev->tick);
        kly_bin_varu(&s->out, ev->kind);
        if (ev->kind == EVENT_UI) {
            kly_bin_varu(&s->out, ev->ui.type);
            kly_bin_str(&s->out, ev->ui.id);
            kly_bin_str(&s->out, ev->ui.action);
            kly_bin_str(&s->out, ev->ui.text);
            kly_bin_f32(&s->out, ev->ui.value);
        } else if (ev->kind == EVENT_BINDINGS) {
            kly_bin_str(&s->out, ev->text ? ev->text : "");
        } else if (ev->kind == EVENT_EDIT) {
            kly_bin_varu(&s->out, ev->op);
            kly_bin_u64(&s->out, ev->guid);
            kly_bin_str(&s->out, ev->comp ? ev->comp : "");
            kly_bin_str(&s->out, ev->text ? ev->text : "");
        }
        if (ev->kind == EVENT_IO) {
            kly_bin_varu(&s->out, ev->io.op);
            kly_bin_str(&s->out, ev->io.slot);
            kly_bin_u8(&s->out, ev->io.ok);
            kly_bin_str(&s->out, ev->io.error);
            kly_bin_varu(&s->out, ev->io.size);
            kly_bin_bytes(&s->out, ev->io.data, ev->io.size);
        }
    }
    bool ok = kly_input_recording_save(s->rec, s->path);
    KlyStrBuf hp = { 0 };
    hash_path(s->path, &hp);
    ok = ok && kly_fs_write(kly_sb_cstr(&hp), s->out.bytes.data, s->out.bytes.len);
    if (!ok) kly_log_error("runtime: could not write session %s", s->path);
    kly_sb_free(&hp);
    rt_session_free(rt);
    return ok;
}

/* ---- replay ---- */

static bool read_header(KlyRuntime *rt, RtSession *s) {
    KlyBinReader *r = &s->rd;
    if (kly_bin_read_u32(r) != KHASH_MAGIC) return false;
    uint32_t version = kly_bin_read_u32(r);
    if (version < 1 || version > KHASH_VERSION) return false;
    uint64_t hz = kly_bin_read_varu(r);
    s->flags = (uint32_t)kly_bin_read_varu(r);
    uint64_t map_hash = kly_bin_read_u64(r);
    KlyStr project = kly_bin_read_str(r);
    s->file_ticks = kly_bin_read_u32(r);
    uint32_t events_at = version >= 2 ? kly_bin_read_u32(r) : 0;
    s->version = version;
    if (r->failed) return false;
    if (events_at) {
        if (events_at > s->file_size) return false;
        KlyBinReader er = kly_bin_reader(s->file + events_at, s->file_size - events_at);
        uint64_t n = kly_bin_read_varu(&er);
        for (uint64_t i = 0; i < n && !er.failed; ++i) {
            RtSessionEvent ev = { 0 };
            ev.tick = kly_bin_read_u64(&er);
            ev.kind = (uint32_t)kly_bin_read_varu(&er);
            if (ev.kind == EVENT_UI) {
                ev.ui.type = (uint32_t)kly_bin_read_varu(&er);
                KlyStr id = kly_bin_read_str(&er), action = kly_bin_read_str(&er), text = kly_bin_read_str(&er);
                ev.ui.value = kly_bin_read_f32(&er);
                if (er.failed) break;
                ev.ui.id = kly_strndup(id.ptr, id.len);
                ev.ui.action = kly_strndup(action.ptr, action.len);
                ev.ui.text = kly_strndup(text.ptr, text.len);
            } else if (ev.kind == EVENT_BINDINGS) {
                KlyStr text = kly_bin_read_str(&er);
                if (er.failed) break;
                ev.text = kly_strndup(text.ptr, text.len);
            } else if (ev.kind == EVENT_EDIT) {
                ev.op = (uint32_t)kly_bin_read_varu(&er);
                ev.guid = kly_bin_read_u64(&er);
                KlyStr comp = kly_bin_read_str(&er), text = kly_bin_read_str(&er);
                if (er.failed) break;
                ev.comp = kly_strndup(comp.ptr, comp.len);
                ev.text = kly_strndup(text.ptr, text.len);
            }
            if (ev.kind == EVENT_IO) {
                ev.io.op = (uint32_t)kly_bin_read_varu(&er);
                KlyStr slot = kly_bin_read_str(&er);
                ev.io.ok = kly_bin_read_u8(&er) != 0;
                KlyStr error = kly_bin_read_str(&er);
                uint64_t size = kly_bin_read_varu(&er);
                const void *data = size && size <= kly_bin_remaining(&er) ? kly_bin_read_bytes(&er, (size_t)size) : NULL;
                if (er.failed || (size && !data)) {
                    er.failed = true;
                    break;
                }
                ev.io.slot = kly_strndup(slot.ptr, slot.len);
                ev.io.error = kly_strndup(error.ptr, error.len);
                ev.io.size = (size_t)size;
                if (size) {
                    ev.io.data = kly_alloc((size_t)size);
                    memcpy(ev.io.data, data, (size_t)size);
                }
            }
            /* before version 5, ticks are the game's: the clock counts
             * from the tick the replay starts at, as the recording did */
            if (version < 5) ev.tick = ev.tick >= rt->tick ? ev.tick - rt->tick : 0;
            if (!er.failed) kly_vec_push(&s->events, ev);
        }
        if (er.failed) return false;
        /* the recorded session's bindings, before the map hash is compared */
        kly_vec_foreach(const RtSessionEvent, ev, &s->events) if (ev->kind == EVENT_BINDINGS) {
            if (!rt_rebind_apply_text(rt, ev->text)) kly_log_warn("runtime: the session's input bindings don't parse");
            break;
        }
    }
    if (hz != rt->hz) {
        kly_log_error("runtime: session was recorded at %llu Hz, the runtime ticks at %u Hz", (unsigned long long)hz, rt->hz);
        return false;
    }
    if (map_hash != kly_input_map_hash(rt->input_map)) kly_log_warn("runtime: session input map differs; actions are matched by name");
    if (!kly_str_eq_c(project, kly_project_name(rt->project)))
        kly_log_warn("runtime: session was recorded with project \"" KLY_STR_FMT "\"", KLY_STR_ARG(project));
    return true;
}

static bool debug_edit_apply(KlyRuntime *rt, uint32_t op, uint64_t guid, const char *comp, const char *kdl);

bool kly_runtime_replay_start(KlyRuntime *rt, const char *path, bool verify) {
    KlyInputRecording *rec = kly_input_recording_load(path);
    if (!rec) return false;
    RtSession *s = session_new(rt, path);
    s->rec = rec;
    s->replaying = true;
    if (!kly_input_replay(rt->input, rec)) {
        kly_log_error("runtime: no recorded action matches the input map");
        rt_session_free(rt);
        return false;
    }
    /* The digest stream also carries the session's events, so it is read
     * (when present) even without verification. */
    KlyStrBuf hp = { 0 };
    hash_path(path, &hp);
    s->file = kly_fs_read(kly_sb_cstr(&hp), &s->file_size);
    kly_sb_free(&hp);
    s->rd = kly_bin_reader(s->file, s->file ? s->file_size : 0);
    bool header = s->file && read_header(rt, s);
    if (verify && !header) {
        kly_log_error("runtime: missing or invalid digest stream for %s", path);
        rt_session_free(rt);
        return false;
    }
    if (!header) kly_vec_clear(&s->events);
    /* debug edits made before the session's first tick: now, as then */
    kly_vec_foreach(RtSessionEvent, ev, &s->events) if (ev->kind == EVENT_EDIT && ev->tick <= s->clock) {
        debug_edit_apply(rt, ev->op, ev->guid, ev->comp, ev->text);
        ev->kind = 0; /* done */
    }
    s->verify = verify;
    return true;
}

/* Applies one tick record to prev (the recorded digest so far) into next. */
static bool read_delta(RtSession *s, uint64_t *total) {
    KlyBinReader *r = &s->rd;
    uint64_t added = kly_bin_read_varu(r);
    for (uint64_t i = 0; i < added && !r->failed; ++i) {
        KlyStr n = kly_bin_read_str(r);
        if (!r->failed) kly_vec_push(&s->names, kly_intern(n));
    }
    uint32_t removed = kly_bin_read_u32(r);
    if (r->failed) return false;
    /* Removals and changes are both in cell order; merge them with prev. */
    const uint8_t *rm = r->p;
    for (uint32_t i = 0; i < removed && !r->failed; ++i) {
        kly_bin_read_u64(r);
        kly_bin_read_varu(r);
    }
    uint32_t changed = kly_bin_read_u32(r);
    const uint8_t *ch = r->p;
    if (r->failed) return false;
    KlyBinReader rr = { rm, r->end, false }, cr = { ch, r->end, false };
    kly_vec_clear(&s->next.cells);
    uint32_t i = 0, nr = 0, nc = 0;
    KlyDigestCell rcell = { 0 }, ccell = { 0 };
    bool have_r = false, have_c = false;
    for (;;) {
        if (!have_r && nr < removed) {
            rcell.guid = kly_bin_read_u64(&rr);
            uint64_t ni = kly_bin_read_varu(&rr);
            if (ni >= s->names.len) return false;
            rcell.name = s->names.data[ni];
            have_r = true, nr++;
        }
        if (!have_c && nc < changed) {
            ccell.guid = kly_bin_read_u64(&cr);
            uint64_t ni = kly_bin_read_varu(&cr);
            if (ni >= s->names.len) return false;
            ccell.name = s->names.data[ni];
            ccell.hash = kly_bin_read_u64(&cr);
            have_c = true, nc++;
        }
        const KlyDigestCell *p = i < s->prev.cells.len ? &s->prev.cells.data[i] : NULL;
        if (!p && !have_c) break;
        if (p && have_r && cell_cmp(p, &rcell) == 0) { /* removed */
            i++;
            have_r = false;
            continue;
        }
        int c = !p ? 1 : !have_c ? -1 : cell_cmp(p, &ccell);
        if (c < 0) {
            kly_vec_push(&s->next.cells, *p);
            i++;
        } else {
            kly_vec_push(&s->next.cells, ccell);
            have_c = false;
            if (c == 0) i++;
        }
    }
    r->p = cr.p;
    *total = kly_bin_read_u64(r);
    if (r->failed || rr.failed || cr.failed) return false;
    /* next becomes prev */
    KlyStateDigest t = s->prev;
    s->prev = s->next;
    s->next = t;
    return true;
}

static void diverge(RtSession *s, uint64_t tick, const KlyDigestCell *expected, const KlyDigestCell *actual) {
    s->result.diverged = true;
    s->result.tick = tick;
    const KlyDigestCell *c = expected->name ? expected : actual;
    s->result.guid = c->guid;
    snprintf(s->result.component, sizeof s->result.component, "%s", c->name ? c->name : "?");
    s->result.expected = expected->hash;
    s->result.actual = actual->hash;
    s->verify_done = true;
}

static void verify_tick(KlyRuntime *rt, RtSession *s);

/* ---- debug edits ---- */

static bool debug_edit_apply(KlyRuntime *rt, uint32_t op, uint64_t guid, const char *comp, const char *kdl) {
    KlyEcs *ecs = rt->ecs;
    KlyEntity e = guid ? kly_entity_by_guid(ecs, guid) : 0;
    KlyId id = comp ? kly_component_lookup(ecs, comp) : 0;
    const KlyTypeDesc *t = id ? kly_component_type(ecs, id) : NULL;
    if (!e || !t) return false;
    if (op == KLY_DEBUG_EDIT_REMOVE) {
        if (kly_has_id(ecs, e, id)) kly_remove_id(ecs, e, id);
        return true;
    }
    void *v = NULL;
    if (op == KLY_DEBUG_EDIT_ADD) {
        if (!t->size) {
            if (!kly_has_id(ecs, e, id)) kly_add_id(ecs, e, id);
            return true;
        }
        v = kly_ensure_id(ecs, e, id);
    } else {
        v = t->size ? kly_get_mut_id(ecs, e, id) : NULL;
    }
    if (!v) return false;
    if (!kdl || !kdl[0]) return op == KLY_DEBUG_EDIT_ADD;
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    bool ok = kly_kdl_parse(&doc, kly_str(kdl)) && doc.root.first_child;
    if (ok) {
        KlySerialCtx sc = kly_serial_ctx(kly_ecs_types(ecs));
        ok = kly_serial_read_kdl(&sc, t->id, v, doc.root.first_child);
    }
    kly_kdl_free(&doc);
    return ok;
}

bool kly_runtime_debug_edit(KlyRuntime *rt, KlyDebugEditOp op, uint64_t guid, const char *component, const char *kdl) {
    if (!rt || rt_session_replaying(rt) || op > KLY_DEBUG_EDIT_REMOVE) return false;
    if (!debug_edit_apply(rt, op, guid, component, kdl)) return false;
    RtSession *s = rt->session;
    if (s && s->recording)
        kly_vec_push(&s->events, ((RtSessionEvent){ .tick = s->clock, .kind = EVENT_EDIT, .op = op, .guid = guid,
                                                    .comp = kly_strdup(component), .text = kly_strdup(kdl ? kdl : "") }));
    return true;
}

void rt_session_tick(KlyRuntime *rt) {
    RtSession *s = rt->session;
    if (s->recording) {
        rt_digest_compute(rt, s->flags, &s->cur);
        write_delta(s);
        KlyStateDigest t = s->prev;
        s->prev = s->cur;
        s->cur = t;
        s->ticks++;
        return;
    }
    if (!s->replaying) return;
    s->result.ticks++;
    verify_tick(rt, s);
    /* events recorded after this tick, repeated at the same boundary */
    while (s->next_event < s->events.len && s->events.data[s->next_event].tick <= s->clock) {
        RtSessionEvent ev = s->events.data[s->next_event++];
        if (ev.tick == s->clock && ev.kind == EVENT_SETTLE) rt_settle_streaming(rt, 0);
        if (ev.kind == EVENT_EDIT) debug_edit_apply(rt, ev.op, ev.guid, ev.comp, ev.text);
    }
}

static void verify_tick(KlyRuntime *rt, RtSession *s) {
    if (!s->verify || s->verify_done) return;
    if (s->result.verified >= s->file_ticks) {
        s->verify_done = true;
        return;
    }
    uint64_t total = 0;
    if (!read_delta(s, &total)) {
        kly_log_error("runtime: digest stream is corrupt at tick %llu", (unsigned long long)rt->tick);
        s->verify_done = true;
        s->result.diverged = true;
        s->result.tick = rt->tick;
        snprintf(s->result.component, sizeof s->result.component, "#corrupt");
        return;
    }
    rt_digest_compute(rt, s->flags, &s->cur);
    s->result.verified++;
    if (s->cur.hash == total) return;
    KlyDigestCell e = { 0 }, a = { 0 };
    if (!kly_digest_first_diff(&s->prev, &s->cur, &e, &a)) e.name = "#digest";
    diverge(s, rt->tick, &e, &a);
}

bool kly_runtime_replay_finished(const KlyRuntime *rt) {
    const RtSession *s = rt->session;
    return !s || !s->replaying || kly_input_replay_finished(rt->input);
}

void kly_runtime_replay_result(const KlyRuntime *rt, KlyReplayResult *out) {
    if (rt->session) *out = rt->session->result;
    else memset(out, 0, sizeof *out);
}

void kly_runtime_replay_stop(KlyRuntime *rt) {
    if (rt->session && rt->session->replaying) rt_session_free(rt);
}
