/* Save slots (kly/save_slots.h): game code's saves, loads and deletes,
 * queued during a tick and carried out at its end, and the list of slots.
 *
 * Where in the tick: rt_slots_tick_end runs after the tick counter moved
 * on and before the session records or verifies the tick's digest, so the
 * digest of a tick that loaded is the loaded game's, in the recording and
 * in its replay alike.
 *
 * Files are input. Recording, each request's outcome is noted in the
 * session (rt_session_record_io): a save's and a delete's result, a load's
 * file bytes, each list of slots read. Replaying, the same requests come
 * in the same order and take those notes instead of the disk, and nothing
 * is written or removed (a save is still serialised, for what saving does
 * to the game: the streaming settle, GUIDs given to saveable entities). */
#include "runtime_internal.h"

#include <stdarg.h>
#include <time.h>

#define SLOT_QUEUE_MAX 8u
#define RT_IO_LIST 4u /* a list of slots read (session event op) */

typedef struct SlotReq {
    uint32_t op;
    char slot[KLY_SAVE_SLOT_NAME_MAX];
    char meta[KLY_SAVE_SLOT_META_MAX];
} SlotReq;

struct RtSlots {
    char *dir;                     /* "" = none */
    KlyVec(SlotReq) queue;
    KlySaveStatus status;
    KlyVec(KlySaveSlot) list;
    bool list_valid;
};

bool kly_save_slot_name_valid(const char *name) {
    if (!name || !name[0]) return false;
    size_t n = 0;
    for (const char *p = name; *p; p++, n++) {
        char c = *p;
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!ok || n + 1 >= KLY_SAVE_SLOT_NAME_MAX) return false;
    }
    return true;
}

void rt_slots_init(KlyRuntime *rt) {
    RtSlots *s = KLY_NEW(RtSlots);
    rt->slots = s;
    const char *d = rt->desc.save_dir;
    KlyStrBuf sb = { 0 };
    if (!d && rt->project_path) {
        kly_path_join(&sb, rt->project_path, ".klyto/saves");
        d = kly_sb_cstr(&sb);
    }
    s->dir = kly_strdup(d ? d : "");
    kly_sb_free(&sb);
}

void rt_slots_fini(KlyRuntime *rt) {
    RtSlots *s = rt->slots;
    if (!s) return;
    kly_vec_free(&s->queue);
    kly_vec_free(&s->list);
    kly_free(s->dir);
    kly_free(s);
    rt->slots = NULL;
}

const char *kly_runtime_save_dir(const KlyRuntime *rt) { return rt->slots ? rt->slots->dir : ""; }

bool kly_runtime_save_request(KlyRuntime *rt, uint32_t op, const char *slot, const char *meta) {
    RtSlots *s = rt->slots;
    if (!s || op < KLY_SAVE_OP_SAVE || op > KLY_SAVE_OP_DELETE || !kly_save_slot_name_valid(slot)) return false;
    if (s->queue.len >= SLOT_QUEUE_MAX) return false;
    SlotReq r = { .op = op };
    snprintf(r.slot, sizeof r.slot, "%s", slot);
    snprintf(r.meta, sizeof r.meta, "%s", meta ? meta : "");
    kly_vec_push(&s->queue, r);
    return true;
}

void kly_runtime_save_status(const KlyRuntime *rt, KlySaveStatus *out) {
    if (!rt->slots) {
        memset(out, 0, sizeof *out);
        return;
    }
    *out = rt->slots->status;
    out->pending = rt->slots->queue.len;
}

/* A load made by the host (kly_runtime_load*): the next tick sees it. */
void rt_slots_note_load(KlyRuntime *rt, bool ok, const char *error) {
    RtSlots *s = rt->slots;
    if (!s) return;
    s->status = (KlySaveStatus){ .op = KLY_SAVE_OP_LOAD, .finished = true, .ok = ok };
    snprintf(s->status.error, sizeof s->status.error, "%s", ok ? "" : error && error[0] ? error : "the save could not be loaded");
}

static void slot_path(const RtSlots *s, const char *slot, const char *ext, KlyStrBuf *out) {
    kly_sb_clear(out);
    kly_sb_appendf(out, "%s/%s%s", s->dir, slot, ext);
}

/* ---- the list ---- */

static void list_write(const KlySaveSlot *list, uint32_t n, KlyBinWriter *w) {
    kly_bin_varu(w, n);
    for (uint32_t i = 0; i < n; i++) {
        const KlySaveSlot *e = &list[i];
        kly_bin_str(w, e->name);
        kly_bin_str(w, e->meta);
        kly_bin_u64(w, (uint64_t)e->saved_at);
        kly_bin_u64(w, e->tick);
        kly_bin_f64(w, e->seconds);
    }
}

static bool list_read(RtSlots *s, const void *data, size_t size) {
    KlyBinReader r = kly_bin_reader(data, size);
    kly_vec_clear(&s->list);
    uint64_t n = kly_bin_read_varu(&r);
    for (uint64_t i = 0; i < n && !r.failed; i++) {
        KlySaveSlot e = { 0 };
        KlyStr name = kly_bin_read_str(&r), meta = kly_bin_read_str(&r);
        e.saved_at = (int64_t)kly_bin_read_u64(&r);
        e.tick = kly_bin_read_u64(&r);
        e.seconds = kly_bin_read_f64(&r);
        if (r.failed) break;
        snprintf(e.name, sizeof e.name, KLY_STR_FMT, (int)KLY_MIN(name.len, sizeof e.name - 1), name.ptr);
        snprintf(e.meta, sizeof e.meta, KLY_STR_FMT, (int)KLY_MIN(meta.len, sizeof e.meta - 1), meta.ptr);
        kly_vec_push(&s->list, e);
    }
    return !r.failed;
}

static int slot_cmp(const void *a, const void *b) {
    const KlySaveSlot *x = a, *y = b;
    if (x->saved_at != y->saved_at) return x->saved_at > y->saved_at ? -1 : 1;
    return strcmp(x->name, y->name);
}

/* <slot>.kslot: `slot meta="..." saved_at=... tick=... seconds=...` */
static void read_info(const RtSlots *s, KlySaveSlot *e) {
    KlyStrBuf p = { 0 };
    slot_path(s, e->name, ".kslot", &p);
    KlyKdlDoc d;
    kly_kdl_init(&d);
    if (kly_kdl_parse_file(&d, kly_sb_cstr(&p))) {
        const KlyKdlNode *n = kly_kdl_child(&d.root, "slot");
        if (n) {
            snprintf(e->meta, sizeof e->meta, "%s", kly_kdl_as_str(kly_kdl_get_prop(n, "meta"), ""));
            e->saved_at = (int64_t)kly_kdl_as_int(kly_kdl_get_prop(n, "saved_at"), 0);
            e->tick = kly_kdl_as_uint(kly_kdl_get_prop(n, "tick"), 0);
            e->seconds = kly_kdl_as_float(kly_kdl_get_prop(n, "seconds"), 0);
        }
    }
    kly_kdl_free(&d);
    kly_sb_free(&p);
}

static void scan(RtSlots *s) {
    kly_vec_clear(&s->list);
    KlyPathList names = { 0 };
    if (s->dir[0] && kly_fs_list(s->dir, &names)) {
        kly_vec_foreach(char *, n, &names) {
            KlyStr ext = kly_path_extension(kly_str(*n));
            if (!kly_str_eq_c(ext, "ksave")) continue;
            KlyStr stem = kly_path_stem(kly_str(*n));
            KlySaveSlot e = { 0 };
            if (stem.len >= sizeof e.name) continue;
            memcpy(e.name, stem.ptr, stem.len);
            if (!kly_save_slot_name_valid(e.name)) continue;
            read_info(s, &e);
            kly_vec_push(&s->list, e);
        }
    }
    kly_fs_list_free(&names);
    if (s->list.len > 1) qsort(s->list.data, s->list.len, sizeof(KlySaveSlot), slot_cmp);
}

uint32_t kly_runtime_save_slots(KlyRuntime *rt, KlySaveSlot *out, uint32_t cap) {
    RtSlots *s = rt->slots;
    if (!s) return 0;
    if (!s->list_valid) {
        RtIoEvent ev;
        if (rt_session_take_io(rt, RT_IO_LIST, "", &ev) && list_read(s, ev.data, ev.size)) {
            /* the list the recording read */
        } else {
            scan(s);
        }
        if (rt_session_recording(rt)) {
            KlyBinWriter w = { 0 };
            list_write(s->list.data, s->list.len, &w);
            rt_session_record_io(rt, RT_IO_LIST, "", true, "", w.bytes.data, w.bytes.len);
            kly_bin_free(&w);
        }
        s->list_valid = true;
    }
    for (uint32_t i = 0; i < s->list.len && i < cap; i++) out[i] = s->list.data[i];
    return s->list.len;
}

/* ---- the requests ---- */

static void fail(KlySaveStatus *st, const char *fmt, ...) KLY_PRINTF(2, 3);
static void fail(KlySaveStatus *st, const char *fmt, ...) {
    st->ok = false;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(st->error, sizeof st->error, fmt, ap);
    va_end(ap);
}

static void do_save(KlyRuntime *rt, RtSlots *s, const SlotReq *q, KlySaveStatus *st) {
    KlyBinWriter w = { 0 };
    kly_runtime_save_mem(rt, &w); /* settles streaming first: simulation, so the replay does it too */
    RtIoEvent ev;
    if (rt_session_take_io(rt, KLY_SAVE_OP_SAVE, q->slot, &ev)) {
        st->ok = ev.ok;
        snprintf(st->error, sizeof st->error, "%s", ev.error);
        kly_bin_free(&w);
        return;
    }
    st->ok = true;
    KlyStrBuf p = { 0 };
    if (!s->dir[0]) {
        fail(st, "this game keeps no saves");
    } else if (!kly_fs_is_dir(s->dir) && !kly_fs_mkdirs(s->dir)) {
        fail(st, "the save folder could not be made");
    } else {
        slot_path(s, q->slot, ".ksave", &p);
        if (!kly_fs_write(kly_sb_cstr(&p), w.bytes.data, w.bytes.len)) {
            fail(st, "slot %s could not be written", q->slot);
        } else {
            /* what a save menu lists (wall clock: presentation, and input
             * to a replay, which reads it from the recording) */
            KlyKdlDoc d;
            kly_kdl_init(&d);
            KlyKdlNode *n = kly_kdl_add(&d, NULL, "slot");
            kly_kdl_prop(&d, n, "meta", kly_kdl_str(&d, q->meta));
            kly_kdl_prop(&d, n, "saved_at", kly_kdl_int((int64_t)time(NULL))); // determinism: the slot's date, shown in menus only
            kly_kdl_prop(&d, n, "tick", kly_kdl_uint(rt->tick));
            kly_kdl_prop(&d, n, "seconds", kly_kdl_float((double)rt->tick / rt->hz));
            slot_path(s, q->slot, ".kslot", &p);
            if (!kly_kdl_write_file(&d, kly_sb_cstr(&p))) fail(st, "slot %s could not be written", q->slot);
            kly_kdl_free(&d);
        }
    }
    kly_sb_free(&p);
    kly_bin_free(&w);
    rt_session_record_io(rt, KLY_SAVE_OP_SAVE, q->slot, st->ok, st->error, NULL, 0);
}

static void do_load(KlyRuntime *rt, RtSlots *s, const SlotReq *q, KlySaveStatus *st) {
    RtIoEvent ev;
    char *bytes = NULL;
    size_t size = 0;
    bool from_session = rt_session_take_io(rt, KLY_SAVE_OP_LOAD, q->slot, &ev);
    if (from_session) {
        if (ev.ok) {
            bytes = kly_alloc(ev.size ? ev.size : 1);
            memcpy(bytes, ev.data, ev.size);
            size = ev.size;
        }
    } else if (s->dir[0]) {
        KlyStrBuf p = { 0 };
        slot_path(s, q->slot, ".ksave", &p);
        bytes = kly_fs_read(kly_sb_cstr(&p), &size);
        kly_sb_free(&p);
    }
    if (!from_session) rt_session_record_io(rt, KLY_SAVE_OP_LOAD, q->slot, bytes != NULL, "", bytes, bytes ? size : 0);
    if (!bytes) {
        fail(st, "there is no save in slot %s", q->slot);
        return;
    }
    KlySaveReport rep = { 0 };
    st->ok = kly_runtime_load_mem(rt, bytes, size, &rep);
    snprintf(st->error, sizeof st->error, "%s", st->ok ? "" : rep.error[0] ? rep.error : "the save could not be loaded");
    kly_save_report_free(&rep);
    kly_free(bytes);
}

static void do_delete(KlyRuntime *rt, RtSlots *s, const SlotReq *q, KlySaveStatus *st) {
    RtIoEvent ev;
    if (rt_session_take_io(rt, KLY_SAVE_OP_DELETE, q->slot, &ev)) {
        st->ok = ev.ok;
        snprintf(st->error, sizeof st->error, "%s", ev.error);
        return;
    }
    st->ok = true;
    KlyStrBuf p = { 0 };
    if (s->dir[0]) slot_path(s, q->slot, ".ksave", &p);
    if (!s->dir[0] || !kly_fs_exists(kly_sb_cstr(&p))) {
        fail(st, "there is no save in slot %s", q->slot);
    } else if (!kly_fs_remove(kly_sb_cstr(&p))) {
        fail(st, "slot %s could not be deleted", q->slot);
    } else {
        slot_path(s, q->slot, ".kslot", &p);
        if (kly_fs_exists(kly_sb_cstr(&p))) kly_fs_remove(kly_sb_cstr(&p));
    }
    kly_sb_free(&p);
    rt_session_record_io(rt, KLY_SAVE_OP_DELETE, q->slot, st->ok, st->error, NULL, 0);
}

/* End of a tick: the tick's requests, in the order they came. */
void rt_slots_tick_end(KlyRuntime *rt) {
    RtSlots *s = rt->slots;
    if (!s) return;
    s->status.finished = false; /* the tick that saw it is over */
    if (!s->queue.len) return;
    /* the queue is taken first: a load replaces the game, not the requests */
    uint32_t n = s->queue.len;
    SlotReq *reqs = KLY_NEW_ARRAY(SlotReq, n);
    memcpy(reqs, s->queue.data, n * sizeof *reqs);
    kly_vec_clear(&s->queue);
    for (uint32_t i = 0; i < n; i++) {
        const SlotReq *q = &reqs[i];
        KlySaveStatus st = { .op = q->op, .finished = true };
        snprintf(st.slot, sizeof st.slot, "%s", q->slot);
        if (q->op == KLY_SAVE_OP_SAVE) do_save(rt, s, q, &st);
        else if (q->op == KLY_SAVE_OP_LOAD) do_load(rt, s, q, &st);
        else do_delete(rt, s, q, &st);
        if (q->op != KLY_SAVE_OP_LOAD) s->list_valid = false;
        s->status = st;
    }
    kly_free(reqs);
}

void rt_slots_api_init(KlyGameApi *g) {
    g->save_request = kly_runtime_save_request;
    g->save_slots = kly_runtime_save_slots;
    g->save_status = kly_runtime_save_status;
}
