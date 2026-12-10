/* Klytotech editor — play mode, editor side (kly/editor_play.h).
 *
 * Starting is a fixed sequence, every step bounded:
 *
 *   Play     save the project and world files, take the snapshot (zones,
 *            unsaved terrain tiles), poll the asset database
 *   PREPARING  wait for cooks in flight and build the game modules on a
 *            worker thread with the runtime's own build (so the child's
 *            build is a zig cache hit); play_build_timeout_ms
 *   STARTING spawn the child; it reports its stage in shared memory and
 *            must reach its first tick within play_start_timeout_ms, else it
 *            is killed and the start fails naming the stage it was stuck in
 *   RUNNING  pump the message ring every frame, show the child's frames in
 *            the viewport, forward input while the viewport is hovered
 *
 * A dead child turns into a crash report with Restart. Nothing the child
 * does can change editor state: the only data coming back are log lines,
 * profiler samples, module reports and field values. Wall-clock reads here
 * are timeouts and progress display, never simulation input. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "ed_ipc.h"
#include "kly/ecs.h"
#include "kly/editor_play.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/module.h"
#include "kly/rhi.h"
#include "kly/serial.h"
#include "kly/thread.h"
#include "kly/world.h"

#include <float.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#define ED_PLAY_BUILD_TIMEOUT_MS 180000u
#define ED_PLAY_START_TIMEOUT_MS 90000u
#define ED_PLAY_KEPT_RECORDINGS 10u /* numbered recordings Record keeps beside last.krec */

typedef struct FieldValue {
    uint64_t guid;
    char comp[64];
    char *text;
} FieldValue;

/* A component of the selected entity as last sent (or seen): the baseline
 * live Inspector edits are diffed against. */
typedef struct LiveComp {
    KlyId id;
    KlyTypeId type;
    void *value;
} LiveComp;

/* A field pinned to the Play panel's Watch list. */
typedef struct EdWatch {
    uint64_t guid;
    char comp[64];
    char field[96];   /* "speed", "pos", "a.b" */
    char label[96];   /* the entity's name when it was pinned */
} EdWatch;

/* How often the live view (the Inspector's game values, the Watch list)
 * asks the game for its values. */
#define ED_PLAY_LIVE_MS 250u

/* One game module built before the child starts. */
typedef struct ModuleBuild {
    char name[64];
    bool ok;
    bool no_sources;
    KlyStrBuf output;       /* compiler output, or why it couldn't build */
    uint64_t ns;            /* presentation only */
} ModuleBuild;

/* The worker thread's job: everything it reads is copied in first. */
typedef struct BuildJob {
    char project[512];
    char include[700];
    KlyVec(ModuleBuild) modules;
    _Atomic uint32_t current;  /* module being built */
    _Atomic uint32_t done;
} BuildJob;

struct EdPlay {
    KlyEditor *ed;
    KlyZoneKey start_at;       /* Play from here: the zone the game starts in (0 = the project's) */
    KlyPlayState state;
    EdShm *shm;
    EdPlayShared *sh;
    EdProc *proc;
    char shm_name[96];
    uint64_t frames_seen, last_seq;
    uint64_t ext_frames;       /* frames that came through shared textures */
    uint32_t ext_gen[2];       /* buffer generations imported */
    uint64_t ticks;
    EdProfileSample prof[120];
    uint32_t prof_count;
    KlyStrBuf crash;
    KlyStrBuf error;
    char progress[192];
    KlyVec(FieldValue) values;
    bool forward_input;
    uint32_t session;
    int exit_code;
    uint32_t modules_ok, modules_failed;
    /* starting */
    KlyStrBuf snap, blob;      /* taken when Play was pressed */
    char include[700];
    uint64_t phase_ns;         /* start of the current phase (wall clock, timeouts only) */
    KlyThread build_thread;
    BuildJob *build;           /* in flight or finished, not yet joined */
    bool build_reported;
    /* live edits: the selected entity's components and each world's
     * environment text (hash) as the game last had them */
    KlyEntity live_entity;
    KlyVec(LiveComp) live;
    KlyVec(uint64_t) live_env;
    KlyVec(uint64_t) live_water; /* per world: hash of its wind and ocean nodes */
    bool live_started;
    /* Record / Replay: the session being started records its input (and
     * state digests) to the project's last recording, or replays it and
     * checks each tick against it; replay_status: what the child reported */
    KlyPlayRecordMode record;
    char replay_status[256];
    /* the live view: the selection's components and the watched fields,
     * read from the game every ED_PLAY_LIVE_MS */
    KlyVec(EdWatch) watches;
    uint64_t live_read_ns;
};

const char *kly_play_state_name(KlyPlayState s) {
    static const char *n[] = { "Stopped", "Preparing", "Starting", "Running", "Paused", "Crashed", "Failed" };
    return s <= KLY_PLAY_FAILED ? n[s] : "?";
}

static uint64_t now_ns(void) { return kly_time_ns(); } // determinism: play start timeouts and progress (editor only)

static uint32_t build_timeout(const KlyEditor *ed) {
    return ed->desc.play_build_timeout_ms ? ed->desc.play_build_timeout_ms : ED_PLAY_BUILD_TIMEOUT_MS;
}
static uint32_t start_timeout(const KlyEditor *ed) {
    return ed->desc.play_start_timeout_ms ? ed->desc.play_start_timeout_ms : ED_PLAY_START_TIMEOUT_MS;
}

/* Engine headers for game module builds, as every host resolves them
 * (kly_module_find_include); "" if none. */
static void engine_include(char *out, size_t cap) { kly_module_find_include(out, cap); }

/* ---- snapshot ---- */

static void snapshot(KlyEditor *ed, const char *include, KlyStrBuf *out, KlyStrBuf *blob) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *h = kly_kdl_add(&doc, &doc.root, "snapshot");
    kly_kdl_prop(&doc, h, "version", kly_kdl_int(2));
    kly_kdl_prop(&doc, h, "root", kly_kdl_str(&doc, ed->root));
    kly_kdl_prop(&doc, h, "world", kly_kdl_str(&doc, kly_world_key(ed->zones.world)));
    kly_kdl_prop(&doc, h, "engine_include", kly_kdl_str(&doc, include));
    char settings[700];
    ed_play_settings_path(ed, settings, sizeof settings);
    kly_kdl_prop(&doc, h, "settings", kly_kdl_str(&doc, settings));
    if (ed->play && ed->play->record != KLY_PLAY_RECORD_NONE) {
        char rec[700];
        ed_play_recording_path(ed, rec, sizeof rec);
        kly_kdl_prop(&doc, h, ed->play->record == KLY_PLAY_RECORD ? "record" : "replay", kly_kdl_str(&doc, rec));
    }
    if (ed->play && ed->play->start_at) {
        /* Play from here: the child starts the game in this zone */
        KlyWorld *sw = NULL;
        char fq[KLY_ZONE_FQID_MAX];
        if (kly_project_zone_resolve(ed->project, ed->play->start_at, &sw) && sw) {
            kly_world_zone_fqid(sw, ed->play->start_at, fq, sizeof fq);
            kly_kdl_prop(&doc, h, "start", kly_kdl_str(&doc, fq));
        }
    }
    KlyKdlNode *a = kly_kdl_add(&doc, &doc.root, "active");
    kly_kdl_arg(&doc, a, kly_kdl_int(ed->zones.anchor.x));
    kly_kdl_arg(&doc, a, kly_kdl_int(ed->zones.anchor.y));
    kly_kdl_arg(&doc, a, kly_kdl_int(ed->zones.anchor.z));
    KlyKdlNode *cam = kly_kdl_add(&doc, &doc.root, "camera");
    kly_kdl_arg(&doc, cam, kly_kdl_float(ed->vp.cam.pos.x));
    kly_kdl_arg(&doc, cam, kly_kdl_float(ed->vp.cam.pos.y));
    kly_kdl_arg(&doc, cam, kly_kdl_float(ed->vp.cam.pos.z));
    kly_kdl_prop(&doc, cam, "yaw", kly_kdl_float(ed->vp.cam.yaw));
    kly_kdl_prop(&doc, cam, "pitch", kly_kdl_float(ed->vp.cam.pitch));
    kly_kdl_prop(&doc, cam, "fov", kly_kdl_float(ed->vp.cam.fov_y));
    KlyStrBuf t = { 0 };
    kly_project_write_kproj(ed->project, &t);
    kly_kdl_arg(&doc, kly_kdl_add(&doc, &doc.root, "kproj"), kly_kdl_str(&doc, kly_sb_cstr(&t)));
    for (uint32_t i = 0; i < kly_project_world_count(ed->project); i++) {
        KlyWorld *w = kly_project_world_at(ed->project, i);
        kly_sb_clear(&t);
        kly_world_write_kworld(w, &t);
        KlyKdlNode *n = kly_kdl_add(&doc, &doc.root, "kworld");
        kly_kdl_arg(&doc, n, kly_kdl_str(&doc, kly_world_key(w)));
        kly_kdl_arg(&doc, n, kly_kdl_str(&doc, kly_sb_cstr(&t)));
    }
    /* the default player settings as the editor holds them (unsaved too) */
    kly_sb_clear(&t);
    ed_player_settings_text(ed, &t);
    kly_kdl_arg(&doc, kly_kdl_add(&doc, &doc.root, "settings_default"), kly_kdl_str(&doc, kly_sb_cstr(&t)));
    kly_sb_clear(&t);
    kly_project_write_links(ed->project, &t);
    kly_kdl_arg(&doc, kly_kdl_add(&doc, &doc.root, "klinks"), kly_kdl_str(&doc, kly_sb_cstr(&t)));
    /* Loaded zones as they are now (unsaved edits included). */
    kly_vec_foreach(EdResident, r, &ed->zones.resident) {
        if (!r->loaded) continue;
        KlyWorld *w = NULL;
        if (!kly_project_zone_resolve(ed->project, r->key, &w) || !w) continue;
        kly_sb_clear(&t);
        if (!kly_zone_write(w, r->key, &t)) continue;
        char fq[KLY_ZONE_FQID_MAX];
        kly_world_zone_fqid(w, r->key, fq, sizeof fq);
        KlyKdlNode *n = kly_kdl_add(&doc, &doc.root, "zone");
        kly_kdl_arg(&doc, n, kly_kdl_str(&doc, fq));
        kly_kdl_arg(&doc, n, kly_kdl_str(&doc, kly_sb_cstr(&t)));
    }
    kly_sb_free(&t);
    /* Unsaved terrain tiles (binary, after the text). */
    ed_terrain_snapshot(ed, &doc, blob);
    kly_kdl_write(&doc.root, out);
    kly_kdl_free(&doc);
}

bool kly_editor_play_snapshot(KlyEditor *ed, KlyStrBuf *out) {
    if (!ed->project) return false;
    char include[768];
    engine_include(include, sizeof include);
    KlyStrBuf blob = { 0 };
    snapshot(ed, include, out, &blob);
    kly_sb_free(&blob);
    return true;
}

/* ---- module builds (worker thread) ---- */

/* The shared project build (kly_module_project_build_init), the command
 * the child's runtime runs too, so its build is a zig cache hit. */
static void build_module(const BuildJob *job, ModuleBuild *m) {
    KlyProjectModuleBuild pb;
    if (!kly_module_project_build_init(&pb, job->project, m->name, NULL, job->include)) {
        m->no_sources = true;
        kly_sb_appendf(&m->output, "no sources under src/%s/ or src/%s.c", m->name, m->name);
        kly_module_project_build_free(&pb);
        return;
    }
    uint32_t number = 1;
    KlyBuildResult br;
    m->ok = kly_module_build(&pb.desc, &number, &br);
    if (!pb.include[0])
        kly_sb_append_c(&m->output, "no engine include directory (set KLY_INCLUDE_DIR, or install the engine headers "
                                    "next to the editor)\n");
    kly_sb_append(&m->output, kly_sb_str(&br.output));
    m->ns = br.duration_ns;
    kly_module_build_result_free(&br);
    kly_module_project_build_free(&pb);
}

static void build_thread(void *arg) {
    BuildJob *job = arg;
    for (uint32_t i = 0; i < job->modules.len; i++) {
        atomic_store(&job->current, i);
        build_module(job, &job->modules.data[i]);
    }
    atomic_store(&job->done, 1);
}

static void build_free(EdPlay *p) {
    if (!p->build) return;
    kly_thread_join(&p->build_thread);
    kly_vec_foreach(ModuleBuild, m, &p->build->modules) kly_sb_free(&m->output);
    kly_vec_free(&p->build->modules);
    kly_free(p->build);
    p->build = NULL;
}

/* ---- lifetime ---- */

EdPlay *ed_play_create(KlyEditor *ed) {
    EdPlay *p = KLY_NEW(EdPlay);
    p->ed = ed;
    return p;
}

static void values_clear(EdPlay *p) {
    kly_vec_foreach(FieldValue, v, &p->values) kly_free(v->text);
    kly_vec_clear(&p->values);
}

static void live_clear(EdPlay *p);
static void drain(EdPlay *p);

static void end_session(EdPlay *p) {
    live_clear(p);
    if (p->proc) {
        int code;
        if (!ed_proc_wait(p->proc, 2000, &code)) ed_proc_kill(p->proc);
        ed_proc_free(p->proc);
        p->proc = NULL;
    }
    if (p->shm) ed_shm_close(p->shm);
    p->shm = NULL;
    p->sh = NULL;
}

void ed_play_destroy(EdPlay *p) {
    if (!p) return;
    if (p->sh) {
        ed_ring_send(&p->sh->to_child, ED_MSG_STOP, NULL, 0);
        atomic_store(&p->sh->editor_alive, 0);
    }
    end_session(p);
    build_free(p); /* waits for a build in flight */
    values_clear(p);
    kly_vec_free(&p->values);
    kly_vec_free(&p->live);
    kly_vec_free(&p->live_env);
    kly_vec_free(&p->live_water);
    kly_vec_free(&p->watches);
    kly_sb_free(&p->crash);
    kly_sb_free(&p->error);
    kly_sb_free(&p->snap);
    kly_sb_free(&p->blob);
    kly_free(p);
}

bool ed_play_running(const KlyEditor *ed) {
    return ed->play && (ed->play->state == KLY_PLAY_PREPARING || ed->play->state == KLY_PLAY_STARTING ||
                        ed->play->state == KLY_PLAY_RUNNING || ed->play->state == KLY_PLAY_PAUSED);
}

KlyPlayState kly_editor_play_state(const KlyEditor *ed) { return ed->play ? ed->play->state : KLY_PLAY_STOPPED; }
uint64_t kly_editor_play_ticks(const KlyEditor *ed) { return ed->play ? ed->play->ticks : 0; }
uint32_t kly_editor_play_process_id(const KlyEditor *ed) { return ed->play && ed->play->proc ? ed_proc_id(ed->play->proc) : 0; }
uint64_t kly_editor_play_frames(const KlyEditor *ed) { return ed->play ? ed->play->frames_seen : 0; }
const char *kly_editor_play_crash_report(const KlyEditor *ed) { return ed->play ? kly_sb_cstr(&ed->play->crash) : ""; }
const char *kly_editor_play_error(const KlyEditor *ed) { return ed->play ? kly_sb_cstr(&ed->play->error) : ""; }
const char *kly_editor_play_progress(const KlyEditor *ed) { return ed->play ? ed->play->progress : ""; }
uint32_t kly_editor_play_modules(const KlyEditor *ed, uint32_t *failed) {
    if (failed) *failed = ed->play ? ed->play->modules_failed : 0;
    return ed->play ? ed->play->modules_ok : 0;
}

/* Ends a start that can't go on: the reason stays for the Play panel. */
static void fail_start(EdPlay *p, const char *fmt, ...) KLY_PRINTF(2, 3);
static void fail_start(EdPlay *p, const char *fmt, ...) {
    KlyEditor *ed = p->ed;
    kly_sb_clear(&p->error);
    va_list ap;
    va_start(ap, fmt);
    char buf[1024];
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    kly_sb_append_c(&p->error, buf);
    if (p->proc) ed_proc_kill(p->proc);
    end_session(p);
    p->state = KLY_PLAY_FAILED;
    p->progress[0] = 0;
    char line[300];
    snprintf(line, sizeof line, "[play] could not start: %s", buf);
    ed_console_add(ed, KLY_LOG_ERROR, line);
    snprintf(ed->message, sizeof ed->message, "Play could not start: %.200s", buf);
    EdPanel *pp = ed_find_panel(ed, "Play");
    if (pp) {
        pp->open = true;
        pp->focus = 3;
    }
}

bool ed_play_start_at(KlyEditor *ed, KlyZoneKey zone);
bool ed_play_start_at(KlyEditor *ed, KlyZoneKey zone) {
    EdPlay *p = ed->play;
    if (!p || !ed->project || ed_play_running(ed)) return false;
    p->start_at = zone;
    bool ok = kly_editor_play_start(ed);
    p->start_at = 0;
    return ok;
}

void ed_play_recording_path(const KlyEditor *ed, char *out, size_t cap) {
    snprintf(out, cap, "%s/.klyto/replays/last.krec", ed->root);
}

/* The player's settings in Play: the project's own settings.user beside
 * the editor's state (never shipped, ignored by version control), read and
 * written by the child like a game's. */
void ed_play_settings_path(const KlyEditor *ed, char *out, size_t cap) {
    snprintf(out, cap, "%s/.klyto/settings.user", ed->root);
}

/* Record keeps the recordings before: last.krec (and its .khash) moves to
 * replays/<n>.krec, n one past the highest there, and only the newest
 * ED_PLAY_KEPT_RECORDINGS numbered ones stay. last.krec is always the
 * latest, the one Replay plays (and klyto-player --replay takes). */
static void keep_last_recording(const char *rec) {
    if (!kly_fs_exists(rec)) return;
    KlyStr dir = kly_path_dirname(kly_str(rec));
    char d[700];
    snprintf(d, sizeof d, "%.*s", KLY_STR_ARG(dir));
    KlyPathList all = { 0 };
    uint64_t top = 0;
    KlyVec(uint64_t) nums = { 0 };
    if (kly_fs_list(d, &all)) {
        kly_vec_foreach(char *, n, &all) {
            char *end = NULL;
            unsigned long long v = strtoull(*n, &end, 10);
            if (end == *n || !end || strcmp(end, ".krec") != 0 || !v) continue;
            kly_vec_push(&nums, (uint64_t)v);
            top = KLY_MAX(top, (uint64_t)v);
        }
    }
    kly_fs_list_free(&all);
    char to[760], from_h[720], to_h[780];
    snprintf(to, sizeof to, "%s/%llu.krec", d, (unsigned long long)(top + 1));
    snprintf(from_h, sizeof from_h, "%s.khash", rec);
    snprintf(to_h, sizeof to_h, "%s.khash", to);
    if (!kly_fs_rename(rec, to)) {
        kly_log_warn("play: could not keep the last recording as %s; it is replaced", to);
    } else {
        if (kly_fs_exists(from_h)) kly_fs_rename(from_h, to_h);
        /* the oldest beyond the bound go */
        kly_vec_foreach(uint64_t, v, &nums) {
            if (*v + ED_PLAY_KEPT_RECORDINGS > top + 1) continue;
            char old[760], old_h[780];
            snprintf(old, sizeof old, "%s/%llu.krec", d, (unsigned long long)*v);
            snprintf(old_h, sizeof old_h, "%s.khash", old);
            kly_fs_remove(old);
            kly_fs_remove(old_h);
        }
    }
    kly_vec_free(&nums);
}

static bool start_with(KlyEditor *ed, KlyPlayRecordMode mode) {
    EdPlay *p = ed->play;
    if (!p || !ed->project || ed_play_running(ed)) return false;
    char rec[700];
    ed_play_recording_path(ed, rec, sizeof rec);
    if (mode == KLY_PLAY_REPLAY && !kly_fs_exists(rec)) {
        snprintf(p->replay_status, sizeof p->replay_status, "No recording yet: Record a session first");
        ed_toast(ed, "%s", p->replay_status);
        return false;
    }
    if (mode == KLY_PLAY_RECORD) {
        KlyStr dir = kly_path_dirname(kly_str(rec));
        char d[700];
        snprintf(d, sizeof d, "%.*s", KLY_STR_ARG(dir));
        kly_fs_mkdirs(d);
        keep_last_recording(rec);
        kly_fs_remove(rec); /* the new one, or none: never the last one by mistake */
        char hash[720];
        snprintf(hash, sizeof hash, "%s.khash", rec);
        kly_fs_remove(hash);
    }
    p->record = mode;
    p->replay_status[0] = 0;
    bool ok = kly_editor_play_start(ed);
    p->record = KLY_PLAY_RECORD_NONE; /* the snapshot carries it */
    return ok;
}

bool kly_editor_play_record(KlyEditor *ed) { return start_with(ed, KLY_PLAY_RECORD); }
bool kly_editor_play_replay(KlyEditor *ed) { return start_with(ed, KLY_PLAY_REPLAY); }
const char *kly_editor_play_replay_status(const KlyEditor *ed) { return ed->play ? ed->play->replay_status : ""; }
bool kly_editor_play_has_recording(const KlyEditor *ed) {
    char rec[700];
    ed_play_recording_path(ed, rec, sizeof rec);
    return ed->project && kly_fs_exists(rec);
}

bool kly_editor_play_start(KlyEditor *ed) {
    EdPlay *p = ed->play;
    if (!p || !ed->project || ed_play_running(ed)) return false;
    end_session(p);
    build_free(p); /* a build left over from a failed start */
    kly_sb_clear(&p->crash);
    kly_sb_clear(&p->error);
    values_clear(p);
    p->frames_seen = p->last_seq = p->ticks = 0;
    p->prof_count = 0;
    p->modules_ok = p->modules_failed = 0;
    /* The child's runtime reads the project and world files from disk, so
     * structural edits (new zones, edges, names, terrain settings), the
     * animation clips and the tilesets are saved first; zone content and
     * terrain tiles, saved or not, travel in the snapshot. */
    engine_include(p->include, sizeof p->include);
    kly_sb_clear(&p->snap);
    kly_sb_clear(&p->blob);
    snapshot(ed, p->include, &p->snap, &p->blob);
    ed_terrain_apply_settings(ed);
    ed_files_save_project(ed, NULL, NULL);   /* only the project files that changed */
    ed_anim_save(ed); /* edited clips and layers: the child's runtime loads .kanim files */
    ed_build_tilesets_save(ed); /* edited tilesets: the child's runtime loads .ktiles files */
    ed_files_adopt_all(ed);
    /* Cooks: whatever changed since the last poll is scheduled now. */
    kly_editor_assets_poll(ed);
    /* Game modules: built on a worker thread with the runtime's build. */
    BuildJob *job = KLY_NEW(BuildJob);
    snprintf(job->project, sizeof job->project, "%s", ed->root);
    snprintf(job->include, sizeof job->include, "%s", p->include);
    for (uint32_t i = 0; i < kly_project_module_count(ed->project); i++) {
        ModuleBuild *m = kly_vec_push_zero(&job->modules);
        snprintf(m->name, sizeof m->name, "%s", kly_project_module(ed->project, i));
    }
    /* the scripts module (scripts/), built the same way: the runtime loads it unlisted */
    bool scripts_listed = false;
    kly_vec_foreach(ModuleBuild, m, &job->modules) scripts_listed |= strcmp(m->name, KLY_SCRIPTS_MODULE) == 0;
    if (!scripts_listed && kly_module_project_has_scripts(ed->root))
        snprintf(kly_vec_push_zero(&job->modules)->name, sizeof job->modules.data[0].name, "%s", KLY_SCRIPTS_MODULE);
    p->build = job;
    p->build_reported = false;
    if (!kly_thread_start(&p->build_thread, "play-build", build_thread, job, KLY_THREAD_PRIORITY_NORMAL)) {
        build_thread(job); /* no thread: build here */
        p->build_thread = (KlyThread){ 0 };
    }
    p->session++;
    p->state = KLY_PLAY_PREPARING;
    p->phase_ns = now_ns();
    snprintf(p->progress, sizeof p->progress, "Preparing");
    ed_console_add(ed, KLY_LOG_INFO, "[play] preparing: cooking assets and building game modules");
    return true;
}

/* Everything is ready: shared memory, snapshot, child. */
static void launch(EdPlay *p) {
    KlyEditor *ed = p->ed;
#if defined(_WIN32)
    snprintf(p->shm_name, sizeof p->shm_name, "Local\\klyto-play-%u-%u", ed_self_pid(), p->session);
#else
    snprintf(p->shm_name, sizeof p->shm_name, "/klyto-play-%u-%u", ed_self_pid(), p->session);
#endif
    p->shm = ed_shm_create(p->shm_name, ed_play_shared_size(p->snap.len + 1, p->blob.len));
    if (!p->shm) {
        fail_start(p, "could not create shared memory (%s)", p->shm_name);
        return;
    }
    EdPlayShared *sh = ed_shm_ptr(p->shm);
    sh->magic = ED_PLAY_MAGIC;
    sh->version = ED_PLAY_VERSION;
    sh->snapshot_offset = KLY_ALIGN_UP(sizeof(EdPlayShared), (size_t)64);
    sh->snapshot_size = p->snap.len;
    sh->blob_offset = sh->snapshot_offset + KLY_ALIGN_UP(p->snap.len + 1, (size_t)64);
    sh->blob_size = p->blob.len;
    sh->frames_offset = sh->blob_offset + KLY_ALIGN_UP(p->blob.len, (size_t)64);
    memcpy((uint8_t *)sh + sh->snapshot_offset, p->snap.data, p->snap.len);
    if (p->blob.len) memcpy((uint8_t *)sh + sh->blob_offset, p->blob.data, p->blob.len);
    atomic_store(&sh->editor_alive, 1);
    /* zero-copy frames when the editor's device can import them */
    if (!ed->desc.play_no_zero_copy && ed_gpu_external_ok(ed->gpu, sh->ext_device_uuid, sh->ext_driver_uuid))
        atomic_store(&sh->ext_editor, 1);
    p->ext_gen[0] = p->ext_gen[1] = 0;
    p->ext_frames = 0;
    atomic_store(&sh->want_w, ed->vp.w > 16 ? (uint32_t)ed->vp.w : 640);
    atomic_store(&sh->want_h, ed->vp.h > 16 ? (uint32_t)ed->vp.h : 360);
    p->sh = sh;
    kly_sb_clear(&p->snap);
    kly_sb_clear(&p->blob);
    /* The child: the host's play_child_exe and args, or this executable with
     * --play-child. The shared memory name goes in KLY_PLAY_SHM. */
    char exe[1024];
    if (ed->desc.play_child_exe) snprintf(exe, sizeof exe, "%s", ed->desc.play_child_exe);
    else if (!ed_self_exe(exe, sizeof exe)) exe[0] = 0;
    const char *argv[16];
    uint32_t n = 0;
    argv[n++] = exe;
    if (ed->play_args.len) {
        for (uint32_t i = 0; i < ed->play_args.len && n < 14; i++) argv[n++] = ed->play_args.data[i];
    } else {
        argv[n++] = "--play-child";
        argv[n++] = p->shm_name;
    }
    argv[n] = NULL;
    p->proc = exe[0] ? ed_proc_spawn(exe, argv, "KLY_PLAY_SHM", p->shm_name) : NULL;
    if (!p->proc) {
        fail_start(p, "could not start the game process %s", exe[0] ? exe : "(no executable)");
        return;
    }
    p->state = KLY_PLAY_STARTING;
    p->phase_ns = now_ns();
    ed_console_add(ed, KLY_LOG_INFO, "[play] session started");
}

/* PREPARING: cooks done and modules built (or the time is up). */
static void prepare(EdPlay *p) {
    KlyEditor *ed = p->ed;
    ed_asset_db_collect(ed);
    uint32_t cooking = ed_asset_cooking(ed);
    bool built = !p->build || atomic_load(&p->build->done);
    double secs = (double)(now_ns() - p->phase_ns) / 1e9;
    if (!built) {
        uint32_t cur = atomic_load(&p->build->current);
        const char *name = cur < p->build->modules.len ? p->build->modules.data[cur].name : "?";
        snprintf(p->progress, sizeof p->progress, "Building game module %s (%u of %u), %.0f s", name, cur + 1,
                 p->build->modules.len, secs);
    } else if (cooking) {
        snprintf(p->progress, sizeof p->progress, "Cooking %u asset(s), %.0f s", cooking, secs);
    }
    if (built && p->build && !p->build_reported) {
        p->build_reported = true;
        kly_vec_foreach(ModuleBuild, m, &p->build->modules) {
            char line[256];
            if (m->ok) {
                snprintf(line, sizeof line, "[play] built game module %s (%.1f s)", m->name, (double)m->ns / 1e9);
                ed_console_add(ed, KLY_LOG_INFO, line);
            } else {
                snprintf(line, sizeof line, "[play] game module %s did not build; playing without it:", m->name);
                ed_console_add(ed, KLY_LOG_WARN, line);
                ed_console_add(ed, KLY_LOG_WARN, kly_sb_cstr(&m->output));
                ed_toast(ed, "Game module %s did not build (see the Console)", m->name);
            }
        }
    }
    if (built && !cooking) {
        build_free(p);
        snprintf(p->progress, sizeof p->progress, "Starting the game process");
        launch(p);
        return;
    }
    if (secs * 1000.0 > (double)build_timeout(ed)) {
        if (!built) {
            uint32_t cur = atomic_load(&p->build->current);
            fail_start(p, "building game module %s took longer than %u s (is the compiler stuck? set ZIG to the zig "
                       "executable)", cur < p->build->modules.len ? p->build->modules.data[cur].name : "?",
                       build_timeout(ed) / 1000);
        } else {
            fail_start(p, "%u asset(s) were still cooking after %u s", cooking, build_timeout(ed) / 1000);
        }
        /* a build still running is joined by the next start or on exit */
    }
}

void kly_editor_play_stop(KlyEditor *ed) {
    EdPlay *p = ed->play;
    if (!p) return;
    if (p->state == KLY_PLAY_PREPARING) {
        /* nothing started yet; a build in flight is joined later */
        p->state = KLY_PLAY_STOPPED;
        p->progress[0] = 0;
        ed_console_add(ed, KLY_LOG_INFO, "[play] start cancelled");
        return;
    }
    if (!p->sh) return;
    if (ed_play_running(ed)) ed_ring_send(&p->sh->to_child, ED_MSG_STOP, NULL, 0);
    /* The child saves a recording before it exits and says how it went
     * (ED_MSG_REPLAY, "Recorded N ticks: ..."): its last messages are read
     * before the shared memory goes. */
    int code;
    if (p->proc && !ed_proc_wait(p->proc, 2000, &code)) ed_proc_kill(p->proc);
    drain(p);
    end_session(p);
    if (strncmp(p->replay_status, "Recording (", 11) == 0) /* no word from the child */
        snprintf(p->replay_status, sizeof p->replay_status, "%s",
                 kly_editor_play_has_recording(ed) ? "Recorded: Replay plays the session again" : "The recording was not saved");
    if (p->state != KLY_PLAY_CRASHED && p->state != KLY_PLAY_FAILED) p->state = KLY_PLAY_STOPPED;
    p->progress[0] = 0;
    ed_console_add(ed, KLY_LOG_INFO, "[play] session stopped");
}

static bool child_live(const EdPlay *p, const KlyEditor *ed) {
    return p && p->sh && (p->state == KLY_PLAY_STARTING || p->state == KLY_PLAY_RUNNING || p->state == KLY_PLAY_PAUSED) &&
           ed_play_running(ed);
}

void kly_editor_play_pause(KlyEditor *ed, bool paused) {
    EdPlay *p = ed->play;
    if (child_live(p, ed)) ed_ring_send(&p->sh->to_child, paused ? ED_MSG_PAUSE : ED_MSG_RESUME, NULL, 0);
}

void kly_editor_play_step(KlyEditor *ed) {
    EdPlay *p = ed->play;
    if (child_live(p, ed)) ed_ring_send(&p->sh->to_child, ED_MSG_STEP, NULL, 0);
}

void kly_editor_play_debug_crash(KlyEditor *ed) {
    EdPlay *p = ed->play;
    if (child_live(p, ed)) ed_ring_send(&p->sh->to_child, ED_MSG_CRASH, NULL, 0);
}

static void send_guid_comp(EdPlay *p, uint16_t type, uint64_t guid, const char *comp, const char *extra) {
    uint8_t buf[4096];
    size_t cl = strlen(comp) + 1, el = extra ? strlen(extra) + 1 : 0;
    if (8 + cl + el > sizeof buf) return;
    memcpy(buf, &guid, 8);
    memcpy(buf + 8, comp, cl);
    if (extra) memcpy(buf + 8 + cl, extra, el);
    ed_ring_send(&p->sh->to_child, type, buf, (uint32_t)(8 + cl + el));
}

void kly_editor_play_request_component(KlyEditor *ed, uint64_t guid, const char *component) {
    EdPlay *p = ed->play;
    if (child_live(p, ed)) send_guid_comp(p, ED_MSG_READ, guid, component, NULL);
}

void kly_editor_play_write_fields(KlyEditor *ed, uint64_t guid, const char *component, const char *kdl_fields) {
    EdPlay *p = ed->play;
    if (child_live(p, ed)) send_guid_comp(p, ED_MSG_WRITE, guid, component, kdl_fields);
}

const char *kly_editor_play_component_text(const KlyEditor *ed, uint64_t guid, const char *component) {
    if (!ed->play) return NULL;
    kly_vec_foreach(FieldValue, v, &ed->play->values) if (v->guid == guid && strcmp(v->comp, component) == 0) return v->text;
    return NULL;
}

/* ---- per frame ---- */

static void last_log_lines(KlyEditor *ed, KlyStrBuf *out, uint32_t n) {
    uint32_t count = ed_console_count(ed);
    uint32_t start = count > n ? count - n : 0;
    KlyStrBuf l = { 0 };
    for (uint32_t i = start; i < count; i++) {
        kly_sb_clear(&l);
        if (ed_console_line(ed, i, NULL, &l) && strncmp(kly_sb_cstr(&l), "[play]", 6) == 0) kly_sb_appendf(out, "%s\n", kly_sb_cstr(&l));
    }
    kly_sb_free(&l);
}

/* The child's messages so far. */
static void drain(EdPlay *p) {
    KlyEditor *ed = p->ed;
    EdPlayShared *sh = p->sh;
    static uint8_t buf[64 * 1024];
    EdMsgHeader h;
    while (ed_ring_recv(&sh->to_editor, &h, buf, sizeof buf - 1)) {
        buf[h.size] = 0;
        switch (h.type) {
        case ED_MSG_LOG: {
            char line[300];
            snprintf(line, sizeof line, "[play] %s", (const char *)buf + 1);
            ed_console_add(ed, buf[0], line);
            break;
        }
        case ED_MSG_PROFILE:
            if (h.size == sizeof(EdProfileSample)) {
                if (p->prof_count == KLY_ARRAY_COUNT(p->prof)) {
                    memmove(p->prof, p->prof + 1, sizeof p->prof - sizeof p->prof[0]);
                    p->prof_count--;
                }
                memcpy(&p->prof[p->prof_count++], buf, sizeof(EdProfileSample));
            }
            break;
        case ED_MSG_VALUE: {
            uint64_t guid;
            const char *comp, *text;
            if (!ed_msg_value_parse(buf, h.size, &guid, &comp, &text)) {
                kly_log_warn("editor: malformed value message from the play process (%u bytes)", h.size);
                break;
            }
            FieldValue *slot = NULL;
            kly_vec_foreach(FieldValue, v, &p->values) if (v->guid == guid && strcmp(v->comp, comp) == 0) slot = v;
            if (!slot) {
                slot = kly_vec_push_zero(&p->values);
                slot->guid = guid;
                snprintf(slot->comp, sizeof slot->comp, "%s", comp);
            }
            kly_free(slot->text);
            slot->text = kly_strdup(text);
            break;
        }
        case ED_MSG_RELOAD: {
            const char *msg = (const char *)buf;
            size_t n = strlen(msg);
            if (n > 7 && strcmp(msg + n - 7, " loaded") == 0) p->modules_ok++;
            else if (strstr(msg, "not running")) p->modules_failed++;
            ed_toast(ed, "Hot reload: %s", msg);
            break;
        }
        case ED_MSG_READY: ed_console_add(ed, KLY_LOG_INFO, "[play] child ready"); break;
        case ED_MSG_REPLAY: {
            snprintf(p->replay_status, sizeof p->replay_status, "%s", (const char *)buf);
            bool bad = strstr(p->replay_status, "diverged") || strstr(p->replay_status, "could not");
            char line[300];
            snprintf(line, sizeof line, "[play] %s", p->replay_status);
            ed_console_add(ed, bad ? KLY_LOG_WARN : KLY_LOG_INFO, line);
            break;
        }
        case ED_MSG_SHADER_DIAGS: {
            uint64_t graph;
            uint32_t n;
            if (h.size < 12) break;
            memcpy(&graph, buf, 8);
            memcpy(&n, buf + 8, 4);
            if (n > 256 || h.size != 12 + n * (uint32_t)sizeof(KlyGraphDiag)) {
                kly_log_warn("editor: malformed shader diagnostics from the play process (%u bytes)", h.size);
                break;
            }
            KlyGraphDiag *d = kly_alloc(sizeof(KlyGraphDiag) * (n ? n : 1));
            memcpy(d, buf + 12, sizeof(KlyGraphDiag) * n);
            for (uint32_t i = 0; i < n; i++) d[i].msg[sizeof d[i].msg - 1] = 0; /* another process: terminate */
            ed_shader_runtime_diags(ed, graph, d, n);
            kly_free(d);
            ed_console_add(ed, KLY_LOG_WARN, "[play] a shader graph failed to compile in the game; see its badges");
            break;
        }
        default: break;
        }
    }
}

static void pump(EdPlay *p) {
    EdPlayShared *sh = p->sh;
    drain(p);
    uint32_t cs = atomic_load(&sh->state);
    if (cs == ED_CHILD_RUNNING) p->state = KLY_PLAY_RUNNING;
    if (cs == ED_CHILD_PAUSED) p->state = KLY_PLAY_PAUSED;
    p->ticks = atomic_load(&sh->ticks);
    uint64_t seq = atomic_load(&sh->frame_seq);
    if (seq != p->last_seq) {
        p->frames_seen += seq - p->last_seq;
        p->last_seq = seq;
    }
}

/* ---- live edits ----
 *
 * While the game runs, what is edited in the editor reaches it: the
 * selected entity's components (the Inspector: the viewport shows the
 * game, so its gizmo and editing tools are unavailable) as the fields
 * that changed since the last frame, and each world's environment node.
 * The child applies them between ticks, so the simulation stays a pure
 * function of its inputs from there on. */

static void live_comps_free(EdPlay *p) {
    const KlyTypeRegistry *reg = p->ed->ecs ? kly_ecs_types(p->ed->ecs) : NULL;
    kly_vec_foreach(LiveComp, c, &p->live) {
        if (reg && c->value) kly_value_fini(reg, c->type, c->value, 1);
        kly_free(c->value);
    }
    kly_vec_clear(&p->live);
}

static void live_clear(EdPlay *p) {
    live_comps_free(p);
    kly_vec_clear(&p->live_env);
    kly_vec_clear(&p->live_water);
    p->live_entity = KLY_ENTITY_NULL;
    p->live_started = false;
}

typedef struct LiveIds {
    KlyVec(KlyId) ids;
} LiveIds;
static void live_collect(KlyId id, void *user) { kly_vec_push(&((LiveIds *)user)->ids, id); }

/* guid, the component's name, then text (if any): a live message to the child. */
static void send_comp(EdPlay *p, uint32_t type, uint64_t guid, const char *name, const KlyStrBuf *text) {
    size_t nl = strlen(name) + 1;
    size_t tl = text ? text->len + 1 : 0;
    if (8 + nl + tl > 8000) { /* the child's message buffer */
        kly_log_warn("play: %s of the selected entity is too large to send to the game", name);
        return;
    }
    KlyStrBuf msg = { 0 };
    kly_sb_append(&msg, (KlyStr){ (const char *)&guid, 8 });
    kly_sb_append(&msg, (KlyStr){ name, nl });
    if (text) kly_sb_append(&msg, (KlyStr){ text->len ? kly_sb_cstr(text) : "", text->len + 1 });
    ed_ring_send(&p->sh->to_child, type, msg.data, (uint32_t)msg.len);
    kly_sb_free(&msg);
}

/* A component's fields as a KDL node: those that differ from base, or all
 * of them (base NULL). */
static bool comp_text(const KlyTypeRegistry *reg, KlyTypeId type, const void *v, const void *base, KlyStrBuf *out) {
    KlySerialCtx sc = kly_serial_ctx(reg);
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *n = kly_kdl_add(&doc, &doc.root, "c");
    bool ok = kly_serial_write_kdl(&sc, type, v, base, &doc, n);
    if (ok) kly_kdl_write(&doc.root, out);
    kly_kdl_free(&doc);
    return ok;
}

/* Sends the fields of the selected entity's components that differ from
 * the baseline, and the components added to it or removed from it since
 * (Add Component, Remove, undo), then makes them the baseline. A new
 * selection only takes its baseline. The child applies them between
 * ticks. */
static void live_components(EdPlay *p) {
    KlyEditor *ed = p->ed;
    KlyEcs *ecs = ed->ecs;
    KlyEntity e = ed->selected;
    bool alive = ecs && e && kly_entity_alive(ecs, e);
    bool fresh = e != p->live_entity;
    if (fresh || !alive) live_comps_free(p);
    p->live_entity = alive ? e : KLY_ENTITY_NULL;
    if (!alive) return;
    uint64_t guid = kly_entity_guid(ecs, e);
    if (!guid) return;
    const KlyTypeRegistry *reg = kly_ecs_types(ecs);
    LiveIds li = { 0 };
    kly_entity_each_id(ecs, e, live_collect, &li);
    KlyStrBuf text = { 0 };
    kly_vec_foreach(KlyId, idp, &li.ids) {
        KlyId id = *idp;
        if (kly_id_is_pair(id) || id == KLY_ID(KlyGuid) || id == KLY_ID(KlyName)) continue;
        const KlyTypeDesc *t = kly_component_type(ecs, id);
        const void *v = t && t->size ? kly_get_id(ecs, e, id) : NULL;
        if (!t || (t->size && !v)) continue;
        const char *name = t->name ? t->name : "";
        LiveComp *lc = NULL;
        kly_vec_foreach(LiveComp, c, &p->live) if (c->id == id) lc = c;
        if (!lc) {
            void *copy = NULL;
            if (t->size) {
                copy = kly_alloc(t->size);
                kly_value_init(reg, t->id, copy, 1);
                kly_value_copy(reg, t->id, copy, v, 1);
            }
            kly_vec_push(&p->live, ((LiveComp){ id, t->id, copy }));
            if (fresh || !name[0]) continue; /* the selection's baseline */
            /* added while the game runs: the whole component */
            kly_sb_clear(&text);
            if (!t->size || comp_text(reg, t->id, v, NULL, &text)) send_comp(p, ED_MSG_ADD_COMPONENT, guid, name, &text);
            continue;
        }
        if (!t->size || lc->type != t->id || kly_value_equal(reg, t->id, v, lc->value)) continue;
        kly_sb_clear(&text);
        if (comp_text(reg, t->id, v, lc->value, &text)) send_comp(p, ED_MSG_WRITE_NODE, guid, name, &text);
        kly_value_copy(reg, t->id, lc->value, v, 1);
    }
    kly_sb_free(&text);
    /* removed while the game runs */
    for (uint32_t i = p->live.len; i-- > 0;) {
        LiveComp *c = &p->live.data[i];
        bool still = false;
        kly_vec_foreach(KlyId, idp, &li.ids) still |= *idp == c->id;
        if (still) continue;
        const KlyTypeDesc *t = kly_component_type(ecs, c->id);
        if (t && t->name) send_comp(p, ED_MSG_REMOVE_COMPONENT, guid, t->name, NULL);
        if (c->value) {
            kly_value_fini(reg, c->type, c->value, 1);
            kly_free(c->value);
        }
        p->live.data[i] = p->live.data[p->live.len - 1];
        p->live.len--;
    }
    kly_vec_free(&li.ids);
}

/* Sends each world's environment node when its text changed (the first
 * pass only notes them: the game started with them). */
static void live_environments(EdPlay *p) {
    KlyEditor *ed = p->ed;
    if (!ed->project) return;
    uint32_t n = kly_project_world_count(ed->project);
    for (uint32_t i = 0; i < n; i++) {
        KlyWorld *w = kly_project_world_at(ed->project, i);
        KlyStrBuf text = { 0 };
        kly_world_read_lock(w);
        const KlyKdlNode *env = kly_kdl_child(&kly_world_extras(w)->root, "environment");
        if (env) {
            KlyKdlNode root = { 0 };
            KlyKdlNode one = *env;
            one.next = NULL;
            root.first_child = root.last_child = &one;
            root.child_count = 1;
            kly_kdl_write(&root, &text);
        }
        kly_world_read_unlock(w);
        uint64_t h = kly_hash_bytes(text.data ? text.data : "", text.len, 0x656e76u) | 1u;
        if (p->live_env.len <= i) kly_vec_push(&p->live_env, 0);
        if (p->live_started && p->live_env.data[i] != h) {
            const char *key = kly_world_key(w);
            KlyStrBuf msg = { 0 };
            kly_sb_append(&msg, (KlyStr){ key, strlen(key) + 1 });
            kly_sb_append(&msg, (KlyStr){ text.len ? kly_sb_cstr(&text) : "", text.len + 1 });
            if (msg.len <= 8000) ed_ring_send(&p->sh->to_child, ED_MSG_ENVIRONMENT, msg.data, (uint32_t)msg.len);
            kly_sb_free(&msg);
        }
        p->live_env.data[i] = h;
        kly_sb_free(&text);
    }
}

/* The wind and ocean nodes (simulation inputs: the waves, buoyancy and
 * swimming take them from the next tick). */
static void live_water(EdPlay *p) {
    KlyEditor *ed = p->ed;
    if (!ed->project) return;
    uint32_t n = kly_project_world_count(ed->project);
    for (uint32_t i = 0; i < n; i++) {
        KlyWorld *w = kly_project_world_at(ed->project, i);
        KlyStrBuf text = { 0 };
        kly_world_read_lock(w);
        const KlyKdlNode *wind = kly_kdl_child(&kly_world_extras(w)->root, "wind");
        const KlyKdlNode *ocean = kly_kdl_child(&kly_world_extras(w)->root, "ocean");
        KlyKdlNode root = { 0 }, a = { 0 }, b = { 0 };
        if (wind) a = *wind, a.next = NULL;
        if (ocean) b = *ocean, b.next = NULL;
        if (wind && ocean) a.next = &b;
        root.first_child = wind ? &a : ocean ? &b : NULL;
        root.last_child = ocean ? &b : wind ? &a : NULL;
        root.child_count = (wind != NULL) + (ocean != NULL);
        if (root.child_count) kly_kdl_write(&root, &text);
        kly_world_read_unlock(w);
        uint64_t h = kly_hash_bytes(text.data ? text.data : "", text.len, 0x77617465u) | 1u;
        if (p->live_water.len <= i) kly_vec_push(&p->live_water, 0);
        if (p->live_started && p->live_water.data[i] != h) {
            const char *key = kly_world_key(w);
            KlyStrBuf msg = { 0 };
            kly_sb_append(&msg, (KlyStr){ key, strlen(key) + 1 });
            kly_sb_append(&msg, (KlyStr){ text.len ? kly_sb_cstr(&text) : "", text.len + 1 });
            if (msg.len <= 8000) ed_ring_send(&p->sh->to_child, ED_MSG_WATER, msg.data, (uint32_t)msg.len);
            kly_sb_free(&msg);
        }
        p->live_water.data[i] = h;
        kly_sb_free(&text);
    }
}

/* ---- the live view ----
 *
 * While the game runs, the selected entity's components (the Inspector
 * shows them read-only, editable while paused) and each watched field
 * come from the game: their values are asked for every ED_PLAY_LIVE_MS
 * (each answer replaces the last). */

static void live_read(EdPlay *p) {
    KlyEditor *ed = p->ed;
    if (!child_live(p, ed) || (p->state != KLY_PLAY_RUNNING && p->state != KLY_PLAY_PAUSED)) return;
    uint64_t now = now_ns(); // determinism: editor refresh pacing only
    if (now - p->live_read_ns < (uint64_t)ED_PLAY_LIVE_MS * 1000000u) return;
    p->live_read_ns = now;
    KlyEntity e = ed->selected;
    uint64_t guid = ed->ecs && e && kly_entity_alive(ed->ecs, e) ? kly_entity_guid(ed->ecs, e) : 0;
    if (guid) {
        send_guid_comp(p, ED_MSG_READ, guid, "@components", NULL);
        /* the components the game had last time */
        const char *names = kly_editor_play_component_text(ed, guid, "@components");
        for (const char *n = names; n && *n && strcmp(n, "(missing)") != 0;) {
            const char *end = strchr(n, '\n');
            size_t len = end ? (size_t)(end - n) : strlen(n);
            char comp[64];
            if (len && len < sizeof comp) {
                memcpy(comp, n, len);
                comp[len] = 0;
                send_guid_comp(p, ED_MSG_READ, guid, comp, NULL);
            }
            n = end ? end + 1 : n + len;
        }
    }
    for (uint32_t i = 0; i < p->watches.len; i++) {
        const EdWatch *w = &p->watches.data[i];
        bool asked = w->guid == guid;
        for (uint32_t k = 0; k < i && !asked; k++)
            asked = p->watches.data[k].guid == w->guid && strcmp(p->watches.data[k].comp, w->comp) == 0;
        if (!asked) send_guid_comp(p, ED_MSG_READ, w->guid, w->comp, NULL);
    }
}

void kly_editor_play_refresh_live(KlyEditor *ed) {
    if (ed->play) ed->play->live_read_ns = 0;
}

bool kly_editor_play_watch_add(KlyEditor *ed, uint64_t guid, const char *component, const char *field) {
    EdPlay *p = ed->play;
    if (!p || !guid || !component || !component[0] || !field || !field[0]) return false;
    kly_vec_foreach(EdWatch, w, &p->watches)
        if (w->guid == guid && !strcmp(w->comp, component) && !strcmp(w->field, field)) return true;
    EdWatch w = { .guid = guid };
    snprintf(w.comp, sizeof w.comp, "%s", component);
    snprintf(w.field, sizeof w.field, "%s", field);
    KlyEntity e = ed->ecs ? kly_entity_by_guid(ed->ecs, guid) : 0;
    const char *nm = e ? kly_entity_name(ed->ecs, e) : NULL;
    if (nm && nm[0]) snprintf(w.label, sizeof w.label, "%s", nm);
    else snprintf(w.label, sizeof w.label, "%016llx", (unsigned long long)guid);
    kly_vec_push(&p->watches, w);
    p->live_read_ns = 0; /* read it now */
    return true;
}

bool kly_editor_play_watch_remove(KlyEditor *ed, uint32_t i) {
    EdPlay *p = ed->play;
    if (!p || i >= p->watches.len) return false;
    memmove(p->watches.data + i, p->watches.data + i + 1, (p->watches.len - i - 1) * sizeof *p->watches.data);
    p->watches.len--;
    return true;
}

uint32_t kly_editor_play_watch_count(const KlyEditor *ed) { return ed->play ? ed->play->watches.len : 0; }

/* A field's value in a component's KDL text: a property (speed=2.0) or a
 * child's arguments (pos 1.0 2.0 3.0), down a dotted path. */
static bool field_text(const char *kdl, const char *path, char *out, size_t cap) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    bool ok = kly_kdl_parse(&doc, kly_str(kdl)) && doc.root.first_child;
    const KlyKdlNode *n = ok ? doc.root.first_child : NULL;
    char seg[96];
    const char *at = path;
    ok = false;
    while (n && *at) {
        const char *dot = strchr(at, '.');
        size_t len = dot ? (size_t)(dot - at) : strlen(at);
        if (len >= sizeof seg) break;
        memcpy(seg, at, len);
        seg[len] = 0;
        at = dot ? dot + 1 : at + len;
        const KlyKdlValue *pv = !dot ? kly_kdl_get_prop(n, seg) : NULL;
        const KlyKdlNode *child = kly_kdl_child(n, seg);
        KlyStrBuf sb = { 0 };
        if (pv || (child && !dot)) {
            if (pv) {
                KlyKdlEntry tmp = { NULL, *pv, NULL };
                KlyKdlNode fake = { .name = "v", .entries = &tmp, .entries_tail = &tmp, .arg_count = 1 };
                KlyKdlNode root = { .first_child = &fake, .last_child = &fake, .child_count = 1 };
                kly_kdl_write(&root, &sb);
            } else {
                KlyKdlNode copy = *child;
                copy.next = NULL;
                copy.name = "v";
                KlyKdlNode root = { .first_child = &copy, .last_child = &copy, .child_count = 1 };
                kly_kdl_write(&root, &sb);
            }
            /* "v <value>..." -> "<value>..." on one line */
            const char *t = sb.len > 2 ? kly_sb_cstr(&sb) + 2 : "";
            snprintf(out, cap, "%s", t);
            for (char *c = out; *c; c++)
                if (*c == '\n') *c = ' ';
            size_t l = strlen(out);
            while (l && out[l - 1] == ' ') out[--l] = 0;
            ok = true;
            kly_sb_free(&sb);
            break;
        }
        n = child;
    }
    kly_kdl_free(&doc);
    return ok;
}

bool kly_editor_play_watch(const KlyEditor *ed, uint32_t i, const char **label, char *value, size_t cap) {
    const EdPlay *p = ed->play;
    if (!p || i >= p->watches.len) return false;
    const EdWatch *w = &p->watches.data[i];
    if (label) *label = w->label;
    if (!value || !cap) return true;
    const char *kdl = kly_editor_play_component_text(ed, w->guid, w->comp);
    if (!kdl) snprintf(value, cap, "(waiting)");
    else if (!strcmp(kdl, "(missing)")) snprintf(value, cap, "(no %s)", w->comp);
    else if (!field_text(kdl, w->field, value, cap)) snprintf(value, cap, "(no field %s)", w->field);
    return true;
}

bool kly_editor_play_watch_info(const KlyEditor *ed, uint32_t i, uint64_t *guid, const char **component,
                                const char **field) {
    const EdPlay *p = ed->play;
    if (!p || i >= p->watches.len) return false;
    const EdWatch *w = &p->watches.data[i];
    if (guid) *guid = w->guid;
    if (component) *component = w->comp;
    if (field) *field = w->field;
    return true;
}

bool kly_editor_play_debug_edit(KlyEditor *ed, uint64_t guid, const char *component, const char *kdl_node) {
    EdPlay *p = ed->play;
    if (!child_live(p, ed) || p->state != KLY_PLAY_PAUSED || !guid || !component || !kdl_node) return false;
    send_guid_comp(p, ED_MSG_WRITE_NODE, guid, component, kdl_node);
    send_guid_comp(p, ED_MSG_READ, guid, component, NULL); /* its new value */
    return true;
}

static void live_edits(EdPlay *p) {
    if (p->state != KLY_PLAY_RUNNING && p->state != KLY_PLAY_PAUSED) return;
    live_components(p);
    live_environments(p);
    live_water(p);
    p->live_started = true;
}

void ed_play_update(KlyEditor *ed) {
    EdPlay *p = ed->play;
    if (!p) return;
    if (p->state == KLY_PLAY_PREPARING) {
        prepare(p);
        return;
    }
    if (p->build && atomic_load(&p->build->done)) build_free(p); /* left over from a failed start */
    if (!p->sh || !p->proc) return;
    pump(p);
    if (ed_play_running(ed)) live_edits(p);
    live_read(p);
    /* Forward input while the play viewport has the mouse. */
    if (p->forward_input)
        kly_vec_foreach(KlyEvent, e, &ed->queued) {
            if (e->type >= KLY_EVENT_KEY_DOWN && e->type <= KLY_EVENT_MOUSE_WHEEL)
                ed_ring_send(&p->sh->to_child, ED_MSG_INPUT, e, sizeof *e);
        }
    int code = 0;
    if (ed_proc_poll(p->proc, &code)) {
        pump(p); /* last messages */
        bool starting = p->state == KLY_PLAY_STARTING;
        bool crashed = atomic_load(&p->sh->state) == ED_CHILD_CRASHED || (p->state != KLY_PLAY_STOPPED && code != 0);
        p->exit_code = code;
        if (crashed) {
            kly_sb_clear(&p->crash);
            kly_sb_appendf(&p->crash, "The play session %s (exit code %d). The editor is unaffected.\n\n",
                           starting ? "ended while starting" : "crashed", code);
            if (p->sh->crash[0]) kly_sb_append_c(&p->crash, p->sh->crash);
            else kly_sb_append_c(&p->crash, "(no stack trace captured)\n");
            kly_sb_append_c(&p->crash, "\nLast log lines:\n");
            last_log_lines(ed, &p->crash, 24);
            p->state = KLY_PLAY_CRASHED;
            ed_console_add(ed, KLY_LOG_ERROR, "[play] child crashed");
            snprintf(ed->message, sizeof ed->message, "%s", "The play session crashed. See the Play panel for the stack trace; Restart is there.");
            EdPanel *pp = ed_find_panel(ed, "Play");
            if (pp) {
                pp->open = true;
                pp->focus = 3;
            }
        } else {
            p->state = KLY_PLAY_STOPPED;
        }
        p->progress[0] = 0;
        end_session(p);
        return;
    }
    if (p->state == KLY_PLAY_STARTING) {
        uint32_t stage = atomic_load(&p->sh->stage);
        double secs = (double)(now_ns() - p->phase_ns) / 1e9;
        snprintf(p->progress, sizeof p->progress, "Starting: %s, %.0f s", ed_child_stage_name(stage), secs);
        if (secs * 1000.0 > (double)start_timeout(ed))
            fail_start(p, "the game process was not running after %u s; it was still %s", start_timeout(ed) / 1000,
                       ed_child_stage_name(stage));
    } else {
        p->progress[0] = 0;
    }
}

bool kly_editor_play_wait(KlyEditor *ed, bool (*pred)(const KlyEditor *ed), uint32_t timeout_ms) {
    uint64_t start = now_ns();
    for (;;) {
        ed_play_update(ed);
        if (pred(ed)) return true;
        if ((double)(now_ns() - start) / 1e6 >= (double)timeout_ms) break;
        kly_thread_sleep_ms(5);
    }
    ed_play_update(ed);
    return pred(ed);
}

/* ---- zero-copy frames ---- */

/* The child's latest frame from its shared textures: claim the front
 * buffer (ext_reading, re-checked so the child can't be writing it), take
 * its handle when the buffer is new, copy it on the GPU. */
static uint64_t play_external_frame(EdPlay *p, uint64_t seq) {
    EdPlayShared *sh = p->sh;
    static uint64_t shown_seq;
    uint32_t b;
    for (;;) {
        b = atomic_load(&sh->frame_front) & 1;
        atomic_store(&sh->ext_reading, b + 1);
        if ((atomic_load(&sh->frame_front) & 1) == b) break;
    }
    uint32_t gen = atomic_load(&sh->ext[b].generation);
    KlyExternalMemory mem = { -1, sh->ext[b].size, sh->ext[b].memory_type }, *mp = NULL;
    bool fresh = gen != p->ext_gen[b];
    if (fresh) {
        int64_t h;
        if (!ed_proc_take_handle(p->proc, sh->ext[b].handle, &h)) {
            kly_log_warn("play: cannot take the game's frame buffer (%s); using pixels in shared memory",
#if defined(_WIN32)
                         "DuplicateHandle"
#else
                         "pidfd_getfd"
#endif
            );
            atomic_store(&sh->ext_failed, 1);
            atomic_store(&sh->ext_reading, 0);
            return 0;
        }
        mem.handle = h;
        mp = &mem;
    }
    bool failed = false;
    uint64_t tex = ed_gpu_external_frame(p->ed->gpu, 0, b, mp, sh->ext[b].width, sh->ext[b].height, gen, &failed);
#if defined(_WIN32)
    if (mp && mp->handle >= 0) kly_rhi_external_close(mp); /* Windows: importing keeps its own reference */
#else
    if (mp && mp->handle >= 0 && failed) kly_rhi_external_close(mp); /* POSIX: a successful import owns it */
#endif
    if (failed) {
        kly_log_warn("play: importing the game's frame buffer failed; using pixels in shared memory");
        atomic_store(&sh->ext_failed, 1);
    } else {
        p->ext_gen[b] = gen;
        if (seq != shown_seq) p->ext_frames++;
        shown_seq = seq;
    }
    atomic_store(&sh->ext_reading, 0);
    return tex;
}

uint64_t kly_editor_play_zero_copy_frames(const KlyEditor *ed) { return ed->play ? ed->play->ext_frames : 0; }

/* ---- viewport and panel ---- */

bool ed_play_viewport(KlyEditor *ed, float x, float y, float w, float h) {
    EdPlay *p = ed->play;
    if (!p || (!p->sh && p->state != KLY_PLAY_PREPARING)) return false;
    EdPlayShared *sh = p->sh;
    if (sh) {
        atomic_store(&sh->want_w, (uint32_t)KLY_MIN(w, (float)ED_PLAY_MAX_W));
        atomic_store(&sh->want_h, (uint32_t)KLY_MIN(h, (float)ED_PLAY_MAX_H));
    }
    ImDrawList *dl = igGetWindowDrawList();
    uint64_t seq = sh ? atomic_load(&sh->frame_seq) : 0;
    uint64_t tex = 0;
    if (seq && atomic_load(&sh->frame_ext) && !atomic_load(&sh->ext_failed)) {
        tex = play_external_frame(p, seq);
    } else if (seq) {
        uint32_t front = atomic_load(&sh->frame_front) & 1;
        tex = ed_gpu_cpu_texture(ed->gpu, 0, ed_play_frame(sh, front), sh->frame_w[front], sh->frame_h[front], seq);
    }
    if (tex) {
        ImTextureRef_c ref = { NULL, tex };
        igImage(ref, ed_v2(w, h), ed_v2(0, 0), ed_v2(1, 1));
    } else {
        igDummy(ed_v2(w, h));
        ImDrawList_AddRectFilled(dl, ed_v2(x, y), ed_v2(x + w, y + h), ed_rgba(0x101318ff), 0, 0);
        char line[220];
        snprintf(line, sizeof line, "%s...", p->progress[0] ? p->progress : "Starting play session");
        ImDrawList_AddText_Vec2(dl, ed_v2(x + 16, y + 16), ed_rgba(0xc0c6d0ff), line, NULL);
    }
    ed_kui_anchor("viewport.play");
    p->forward_input = sh && igIsItemHovered(0);
    /* A play-mode frame around the viewport so it is never mistaken for editing. */
    const EdTheme *t = ed->light ? &ed->theme_light : &ed->theme_dark;
    ImDrawList_AddRect(dl, ed_v2(x + 1, y + 1), ed_v2(x + w - 1, y + h - 1), ed_rgba(t->colors[ED_COL_SUCCESS]), 0, 3.0f, 0);
    char label[96];
    snprintf(label, sizeof label, KUI_ICON_PLAY "  %s  tick %llu", kly_play_state_name(p->state), (unsigned long long)p->ticks);
    ImDrawList_AddText_Vec2(dl, ed_v2(x + 10, y + h - 24), ed_rgba(t->colors[ED_COL_SUCCESS]), label, NULL);
    /* The viewport shows the game: its gizmo, picking and editing tools are
     * unavailable until Stop (the Inspector still edits the selection). */
    const char *hint = "Editing tools are unavailable while the game runs: Stop to edit";
    ImVec2 hs = igCalcTextSize(hint, NULL, false, -1);
    if (hs.x + 40 < w * 0.6f) {
        igSetCursorScreenPos(ed_v2(x + w - hs.x - 10, y + h - 24));
        igPushStyleColor_U32(ImGuiCol_Text, ed_rgba(t->colors[ED_COL_SUCCESS]));
        igTextUnformatted(hint, NULL);
        igPopStyleColor(1);
        ed_kui_anchor("viewport.play.hint");
    }
    return true;
}

void ed_play_panel(KlyEditor *ed, void *user) {
    (void)user;
    EdPlay *p = ed->play;
    if (!p || !ed->project) return;
    bool running = ed_play_running(ed);
    kui_text("%s  %s", running ? KUI_ICON_PLAY : KUI_ICON_STOP, kly_play_state_name(p->state));
    ed_kui_anchor("play.state");
    igSameLine(0, 16);
    if (!running) {
        const char *label = p->state == KLY_PLAY_CRASHED ? KUI_ICON_REDO " Restart"
                            : p->state == KLY_PLAY_FAILED ? KUI_ICON_REDO " Retry"
                                                          : KUI_ICON_PLAY " Play";
        if (kui_button_primary(label)) kly_editor_play_start(ed);
        igSameLine(0, -1);
        if (kui_button("\xef\x84\x91 Record")) kly_editor_play_record(ed); /* circle */
        ed_kui_anchor("play.record");
        kui_tooltip("Play and record the session (its input and a digest of the game's state every tick) to "
                    ".klyto/replays/last.krec; the recording before is kept as .klyto/replays/<n>.krec");
        igSameLine(0, -1);
        bool can_replay = kly_editor_play_has_recording(ed);
        if (!can_replay) igBeginDisabled(true);
        if (kui_button(KUI_ICON_REDO " Replay")) kly_editor_play_replay(ed);
        if (!can_replay) igEndDisabled();
        ed_kui_anchor("play.replay");
        kui_tooltip("Play the last recording again with its input, checking every tick against the recorded state: the "
                    "game is deterministic when the replay matches");
    } else {
        if (kui_button(KUI_ICON_STOP " Stop")) kly_editor_play_stop(ed);
        if (p->state != KLY_PLAY_PREPARING) {
            igSameLine(0, -1);
            if (kui_button(p->state == KLY_PLAY_PAUSED ? KUI_ICON_PLAY " Resume" : KUI_ICON_PAUSE " Pause"))
                kly_editor_play_pause(ed, p->state != KLY_PLAY_PAUSED);
            igSameLine(0, -1);
            if (kui_button(KUI_ICON_STEP " Step")) kly_editor_play_step(ed);
            igSameLine(0, -1);
            if (kui_button(KUI_ICON_BUG " Crash child")) kly_editor_play_debug_crash(ed);
            kui_tooltip("Debug: makes the play process crash, to check that the editor survives it");
        }
    }
    if (p->progress[0]) {
        kui_text_accent("%s", p->progress);
        ed_kui_anchor("play.progress");
    }
    if (p->replay_status[0]) {
        bool bad = strstr(p->replay_status, "diverged") || strstr(p->replay_status, "could not") ||
                   strstr(p->replay_status, "No recording");
        if (bad) kui_text_error(KUI_ICON_WARNING " %s", p->replay_status);
        else kui_text_accent("%s", p->replay_status);
        ed_kui_anchor("play.replay_status");
    }
    if (running && p->proc && ed_proc_id(p->proc)) {
        /* for a native debugger (gdb -p, lldb -p, Visual Studio's Attach to Process) */
        kui_text_dim("Game process %u", ed_proc_id(p->proc));
        ed_kui_anchor("play.process");
        kui_tooltip("The game runs in its own process: attach a native debugger to this id to break in C scripts");
    }
    if (p->state == KLY_PLAY_FAILED) {
        igSeparator();
        kui_text_error(KUI_ICON_ERROR " Play could not start");
        igPushTextWrapPos(0);
        igTextUnformatted(kly_sb_cstr(&p->error), NULL);
        igPopTextWrapPos();
        ed_kui_anchor("play.error");
    }
    if (p->state == KLY_PLAY_CRASHED) {
        igSeparator();
        kui_text_error(KUI_ICON_ERROR " Play session crashed");
        igBeginChild_Str("##crash", ed_v2(0, igGetTextLineHeight() * 12), ImGuiChildFlags_Borders, 0);
        if (ed->font_mono) igPushFont(ed->font_mono, 0.0f);
        igTextUnformatted(kly_sb_cstr(&p->crash), NULL);
        if (ed->font_mono) igPopFont();
        igEndChild();
        ed_kui_anchor("play.crash");
    }
    if (p->prof_count) {
        float ms[120];
        for (uint32_t i = 0; i < p->prof_count; i++) ms[i] = p->prof[i].tick_ms;
        EdProfileSample *last = &p->prof[p->prof_count - 1];
        kui_text_dim("tick %llu  %.3f ms/tick  %u entities  frame %.2f ms  frames %llu", (unsigned long long)last->tick,
                     (double)last->tick_ms, last->entities, (double)last->frame_ms, (unsigned long long)p->frames_seen);
        igPlotLines_FloatPtr("##prof", ms, (int)p->prof_count, 0, "tick ms", 0.0f, FLT_MAX, ed_v2(-1, 60), sizeof(float));
        ed_kui_anchor("play.profiler");
    }
    /* Watch: pinned fields as the game has them (the Inspector's live
     * view pins them: right click a field while the game runs) */
    kui_heading(KUI_ICON_EYE "  Watch");
    ed_kui_anchor("play.watch");
    if (!p->watches.len) {
        kui_text_dim(running ? "Select an entity: the Inspector shows its live values. Right click a field there to watch it."
                             : "Fields watched while the game runs show here.");
    } else if (igBeginTable("##watch", 3, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg, ed_v2(0, 0), 0)) {
        uint32_t remove = UINT32_MAX;
        for (uint32_t i = 0; i < p->watches.len; i++) {
            const EdWatch *w = &p->watches.data[i];
            char value[256];
            kly_editor_play_watch(ed, i, NULL, value, sizeof value);
            igPushID_Int((int)i);
            igTableNextRow(0, 0);
            igTableSetColumnIndex(0);
            kui_text_dim("%s  %s.%s", w->label, w->comp, w->field);
            igTableSetColumnIndex(1);
            if (running) kui_text_mono("%s", value);
            else kui_text_dim("-");
            char an[64];
            snprintf(an, sizeof an, "play.watch.%u", i);
            ed_kui_anchor(an);
            igTableSetColumnIndex(2);
            if (igSmallButton(KUI_ICON_TRASH)) remove = i;
            snprintf(an, sizeof an, "play.watch.%u.remove", i);
            ed_kui_anchor(an);
            kui_tooltip("Stop watching this field");
            igPopID();
        }
        igEndTable();
        if (remove != UINT32_MAX) kly_editor_play_watch_remove(ed, remove);
    }
}

/* ---- commands ---- */

static bool c_start(KlyEditor *ed, void *u) { (void)u; return kly_editor_play_start(ed); }
static bool c_stop(KlyEditor *ed, void *u) { (void)u; kly_editor_play_stop(ed); return true; }
static bool c_pause(KlyEditor *ed, void *u) {
    (void)u;
    kly_editor_play_pause(ed, kly_editor_play_state(ed) != KLY_PLAY_PAUSED);
    return true;
}
static bool c_step(KlyEditor *ed, void *u) { (void)u; kly_editor_play_step(ed); return true; }
static bool c_crash(KlyEditor *ed, void *u) { (void)u; kly_editor_play_debug_crash(ed); return true; }
static bool c_record(KlyEditor *ed, void *u) { (void)u; return kly_editor_play_record(ed); }
static bool c_replay(KlyEditor *ed, void *u) { (void)u; return kly_editor_play_replay(ed); }

int ed_imgui_key(int kly_key);
void ed_play_commands(KlyEditor *ed);
void ed_play_commands(KlyEditor *ed) {
    struct { const char *name, *label, *sc; EdCommandFn fn; int key; uint32_t mods; } cmds[] = {
        { "play.start", KUI_ICON_PLAY "  Play", "F5", c_start, KLY_KEY_F5, 0 },
        { "play.stop", KUI_ICON_STOP "  Stop", "Shift+F5", c_stop, KLY_KEY_F5, ImGuiMod_Shift },
        { "play.pause", KUI_ICON_PAUSE "  Pause / Resume", "F6", c_pause, KLY_KEY_F6, 0 },
        { "play.step", KUI_ICON_STEP "  Step", "F7", c_step, KLY_KEY_F7, 0 },
        { "play.record", "\xef\x84\x91  Play and Record", NULL, c_record, 0, 0 },
        { "play.replay", KUI_ICON_REDO "  Replay Last Recording", NULL, c_replay, 0, 0 },
        { "play.debug_crash", KUI_ICON_BUG "  Crash Play Session (debug)", NULL, c_crash, 0, 0 },
    };
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(cmds); i++) {
        EdCommand c = { 0 };
        snprintf(c.name, sizeof c.name, "%s", cmds[i].name);
        snprintf(c.label, sizeof c.label, "%s", cmds[i].label);
        snprintf(c.menu, sizeof c.menu, "Play");
        snprintf(c.shortcut, sizeof c.shortcut, "%s", cmds[i].sc ? cmds[i].sc : "");
        c.fn = cmds[i].fn;
        c.key = cmds[i].key ? ed_imgui_key(cmds[i].key) : 0;
        c.mods = cmds[i].mods;
        ed_register_command(ed, &c);
    }
}

bool kly_editor_self_exe(char *buf, size_t cap) { return ed_self_exe(buf, cap); }
