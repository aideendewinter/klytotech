/* Klytotech editor — the project's asset database, hot reload and the
 * Assets panel.
 *
 * Database. The editor opens the project's asset database (kly/assets.h)
 * with its own job system, so cooking never runs on the UI thread. Every
 * frame collects finished cooks; every ED_ASSET_POLL_FRAMES frames it polls
 * (scan + cook + collect), so edits made in other tools are noticed at the
 * editor's cadence. Events arrive in the database's deterministic order. A
 * fresh cook of a model or image bumps the asset generation, which the
 * viewport's renderer (ed_scene_gpu.c) uses to remap recooked models and
 * recook the zones that draw them: textures are keyed by image GUID and
 * cook key in the renderer, so a recooked image is a new texture and the
 * old one goes when the last zone using it does. Nothing needs the project
 * reopened.
 *
 * .blend files (kly_module_export_blends: Blender run headless, seconds per
 * changed file) are exported on a thread of their own, so the editor never
 * waits for Blender: after the database opens, and at each poll when no
 * export is running, one starts (it returns at once when nothing changed).
 * While it runs the polls only collect cooks and leave the scan for later,
 * because Blender writes the export folders as it goes; the first poll
 * after it ends scans them complete. Cooks therefore see exactly what a
 * synchronous export would have left (never a half-written folder), and
 * kly_editor_assets_poll / _wait (play start, tests) wait for a running
 * export before they scan.
 *
 * Assets panel. A folder view of assets/: breadcrumb, sub-folders, then
 * tiles with thumbnails (models and images rendered through the renderer
 * into small textures, cached by GUID and cook key, see ed_gpu.c), cook
 * status badges, search (across folders) and a type filter. The selected
 * asset's details show its GUID, cook state and errors, and offer Rename,
 * Move (an undo step) and Reimport (after a confirmation); renames and
 * moves carry the sidecar along, so the GUID (and every reference to it)
 * survives. Dragging a model tile onto the
 * viewport places it in the active zone (clamped to the placement limit,
 * one undo step). Double-clicking an asset of an extension's asset type
 * opens it in that type's editor. */
#include "ed_anim.h"
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/editor_modules.h"
#include "kly/anim.h"
#include "kly/anim_graph.h"
#include "kly/anim_mesh.h"
#include "kly/character.h"
#include "kly/assets.h"
#include "kly/ecs.h"
#include "kly/prefab.h"
#include "kly/editor_ext.h"
#include "kly/editor_ui.h"
#include "kly/editor_links.h"
#include "kly/editor_anim.h"
#include "kly/editor_shader.h"
#include "kly/editor_tools.h"
#include "kly/editor_undo.h"
#include "kly/fs.h"
#include "kly/job.h"
#include "kly/log.h"
#include "kly/module.h"
#include "kly/runtime.h"
#include "kly/world.h"

#include <cgltf.h>
#include <ctype.h>
#include <float.h>
#include <stdio.h>
#include <stdlib.h>

#define ED_ASSET_POLL_FRAMES 30
#define ED_ASSET_PAYLOAD "KLY_ASSET"

typedef enum EdAssetFilter { FILTER_ALL, FILTER_MODELS, FILTER_IMAGES, FILTER_AUDIO, FILTER_OTHER, FILTER_COUNT } EdAssetFilter;

typedef struct FailedCook {
    uint64_t guid;
    uint64_t frame;
} FailedCook;

enum { BLEND_IDLE, BLEND_RUNNING, BLEND_DONE };

typedef struct EdDrop {
    char rel[320]; /* the model, relative to assets/ */
    float x, y;    /* where it was dropped */
} EdDrop;

struct EdAssets {
    KlyAssetDb *db;
    KlyJobSystem *jobs;
    /* the .blend export in the background (see above) */
    KlyThread blend_thread;
    _Atomic int blend_state;   /* BLEND_*: DONE = finished, not joined yet */
    char *root;
    uint32_t blend_runs;       /* exports finished */
    uint64_t generation;   /* bumped when a cooked model or image changes */
    uint64_t list_generation; /* bumped when assets are added, moved or removed */
    uint64_t last_poll;
    uint32_t cooked_events, failed_events;
    KlyVec(FailedCook) failed;
    KlyPathList scripts;       /* scripts/ *.c, sorted, looked at every second or so */
    KlyPathList files;         /* ui/ and tilesets/ files (project-relative), sorted, polled with them */
    uint32_t scripts_poll;
    /* models dropped on the viewport from the OS, placed once cooked */
    KlyVec(EdDrop) drops;
    char blender[512];         /* the editor's Blender preference ("" = detected) */
    char blender_run[512];     /* the one the export thread runs (copied at its start) */
    /* character parts and wear compiled from their sources (ed_charsrc.c):
     * looked at after a scan that saw a change */
    EdCharSrc *charsrc;
    bool charsrc_dirty;
    /* panel */
    char folder[256];
    char search[96];
    int filter;
    uint64_t selected;
    char rename[256];
    uint64_t rename_for;
    uint64_t reimport_ask;     /* Reimport pressed: waiting for its confirmation */
    uint64_t delete_request;   /* Delete chosen in a tile's menu: done after the grid is drawn */
    uint64_t open_request;     /* Open chosen in a tile's menu */
    bool undoing_move;         /* a move run by undo / redo records no new step */
    char status[256];
};

/* ---- database ---- */

static void blend_export_run(void *arg) {
    EdAssets *a = arg;
    KlyBlendExport opt = { .blender = a->blender_run };
    kly_module_export_blends(a->root, &opt, NULL); /* logs what it exported and what failed */
    atomic_store(&a->blend_state, BLEND_DONE);
}

/* Waits for the export in flight, if any. */
static void blend_join(EdAssets *a) {
    if (atomic_load(&a->blend_state) == BLEND_IDLE) return;
    kly_thread_join(&a->blend_thread);
    atomic_store(&a->blend_state, BLEND_IDLE);
    a->blend_runs++;
}

/* Is an export running? A finished one is joined. */
static bool blend_busy(EdAssets *a) {
    int st = atomic_load(&a->blend_state);
    if (st == BLEND_DONE) blend_join(a);
    return st == BLEND_RUNNING;
}

static void blend_start(EdAssets *a) {
    if (blend_busy(a)) return;
    snprintf(a->blender_run, sizeof a->blender_run, "%s", a->blender);
    atomic_store(&a->blend_state, BLEND_RUNNING);
    if (!kly_thread_start(&a->blend_thread, "editor-blend", blend_export_run, a, KLY_THREAD_PRIORITY_LOW)) {
        atomic_store(&a->blend_state, BLEND_IDLE);
        kly_log_warn("editor: no thread for the .blend export; exporting now");
        blend_export_run(a);
        atomic_store(&a->blend_state, BLEND_IDLE);
    }
}

void ed_asset_set_blender(EdAssets *a, const char *path) {
    if (a) snprintf(a->blender, sizeof a->blender, "%s", path ? path : "");
}

uint32_t ed_asset_blend_exports(const KlyEditor *ed) { return ed->assets ? ed->assets->blend_runs : 0; }
bool ed_asset_blend_exporting(const KlyEditor *ed) {
    return ed->assets && atomic_load(&ed->assets->blend_state) == BLEND_RUNNING;
}

EdAssets *ed_asset_db_open(KlyEditor *ed) {
    EdAssets *a = KLY_NEW(EdAssets);
    a->jobs = kly_jobs_create(&(KlyJobSystemDesc){ .worker_count = 2, .name = "editor-cook",
                                                    .thread_priority = KLY_THREAD_PRIORITY_LOW });
    kly_char_register_importer(); /* .kchar files are character assets */
    kly_prefab_register_importer(); /* .kprefab files are prefabs */
    kly_shader_graph_register_importers(); /* .kgraph and .kmat */
    kly_shader_graph_set_cook_compiles(true); /* the editor's cooks compile (on cook jobs, never waited for) */
    KlyStrBuf shaders = { 0 };
    kly_path_join(&shaders, ed->root, ".klyto/shaders");
    kly_shader_graph_set_cache_dir(kly_sb_cstr(&shaders)); /* graph cooks run slangc into it */
    kly_sb_clear(&shaders);
    kly_path_join(&shaders, ed->root, "shaders/compiled");
    kly_shader_graph_set_shipped_dir(kly_sb_cstr(&shaders)); /* committed with the project */
    kly_sb_free(&shaders);
    a->root = kly_strdup(ed->root);
    ed_asset_set_blender(a, ed->blender);
    a->db = kly_assets_open(&(KlyAssetDbDesc){ .project_dir = ed->root, .jobs = a->jobs });
    if (a->db) {
        while (kly_assets_next_event(a->db, &(KlyAssetEvent){ 0 })) {
        } /* the initial scan's events describe nothing new */
        kly_assets_cook(a->db);
    } else {
        kly_log_warn("editor: no asset database for %s", ed->root);
    }
    a->generation = 1;
    a->list_generation = 1;
    a->charsrc = ed_charsrc_create(ed->root);
    a->charsrc_dirty = true; /* the sources as the project opens: compiled at the first update */
    if (a->db) blend_start(a); /* .blend files through Blender: picked up by a later poll */
    return a;
}

void ed_asset_db_close(EdAssets *a) {
    if (!a) return;
    blend_join(a);
    kly_free(a->root);
    ed_charsrc_finish(a->charsrc); /* its batch runs on the cook jobs */
    if (a->db) kly_assets_close(a->db); /* waits for cooks in flight */
    kly_jobs_destroy(a->jobs);
    ed_charsrc_destroy(a->charsrc);
    kly_vec_free(&a->failed);
    kly_vec_free(&a->drops);
    kly_fs_list_free(&a->scripts);
    kly_fs_list_free(&a->files);
    kly_free(a);
}

KlyAssetDb *kly_editor_assets(const KlyEditor *ed) { return ed->assets ? ed->assets->db : NULL; }
/* The asset selected in the Assets panel (0 = none). */
uint64_t ed_assets_selected(const KlyEditor *ed);
uint64_t ed_assets_selected(const KlyEditor *ed) { return ed->assets ? ed->assets->selected : 0; }
uint64_t kly_editor_asset_selected(const KlyEditor *ed) { return ed_assets_selected(ed); }
void kly_editor_asset_select(KlyEditor *ed, uint64_t guid) {
    if (ed->assets) ed->assets->selected = guid;
}
uint64_t ed_asset_generation(const KlyEditor *ed) { return ed->assets ? ed->assets->generation : 0; }

static void forget_failure(EdAssets *a, uint64_t guid) {
    for (uint32_t i = 0; i < a->failed.len;) {
        if (a->failed.data[i].guid == guid) kly_vec_remove_at(&a->failed, i);
        else i++;
    }
}

/* Handles the database's queued events; returns how many there were. */
static uint32_t drain_events(KlyEditor *ed) {
    EdAssets *a = ed->assets;
    KlyAssetEvent ev;
    uint32_t n = 0;
    bool regen = false;
    while (kly_assets_next_event(a->db, &ev)) {
        n++;
        KlyAssetInfo info = { 0 };
        bool known = kly_assets_info(a->db, ev.ref, &info);
        switch (ev.type) {
        case KLY_ASSET_COOKED:
            a->cooked_events++;
            forget_failure(a, ev.ref);
            if (known && kly_str_eq_c(kly_path_extension(kly_str(info.path)), KLY_PREFAB_EXTENSION))
                ed_prefab_asset_cooked(ed, ev.ref);
            if (known && (info.type == KLY_ASSET_MODEL || info.type == KLY_ASSET_IMAGE ||
                          (int)info.type == kly_shader_graph_material_type() ||
                          (int)info.type == kly_shader_graph_register_importers()))
                regen = true;
            break;
        case KLY_ASSET_COOK_FAILED:
            a->failed_events++;
            forget_failure(a, ev.ref);
            kly_vec_push(&a->failed, ((FailedCook){ ev.ref, ed->frame_index }));
            if (known && info.error) {
                char line[400];
                snprintf(line, sizeof line, "%s: %s", info.path, info.error);
                ed_console_add(ed, KLY_LOG_ERROR, line);
            } else {
                ed_console_add(ed, KLY_LOG_ERROR, known ? info.path : "asset cook failed");
            }
            break;
        case KLY_ASSET_REMOVED:
            forget_failure(a, ev.ref);
            if (a->selected == ev.ref) a->selected = 0;
            a->list_generation++;
            regen = true;
            break;
        default: a->list_generation++; break;
        }
    }
    if (regen) a->generation++;
    if (n) ed->asset_scan_frame = 0; /* pickers rescan */
    if (n) a->charsrc_dirty = true;
    return n;
}

/* The character part and wear sources: a finished batch taken, and one
 * started when a scan saw a change (on the cook jobs). */
static void charsrc_update(KlyEditor *ed) {
    EdAssets *a = ed->assets;
    if (!a->charsrc_dirty && !ed_charsrc_busy(a->charsrc)) return;
    bool dirty = a->charsrc_dirty;
    a->charsrc_dirty = false;
    ed_charsrc_update(ed, a->charsrc, a->db, a->jobs, dirty);
}

EdCharSrc *ed_asset_charsrc(const KlyEditor *ed) { return ed->assets ? ed->assets->charsrc : NULL; }

void ed_asset_charsrc_update(KlyEditor *ed) {
    if (ed->assets && ed->assets->db) charsrc_update(ed);
}

void ed_asset_charsrc_wait(KlyEditor *ed) {
    EdAssets *a = ed->assets;
    if (!a || !a->db) return;
    charsrc_update(ed);
    ed_charsrc_wait(ed, a->charsrc, a->db, a->jobs);
}

void ed_asset_charsrc_finish(KlyEditor *ed) {
    if (ed->assets) ed_charsrc_finish(ed->assets->charsrc);
}

static void place_drops(KlyEditor *ed);

void ed_asset_db_update(KlyEditor *ed) {
    EdAssets *a = ed->assets;
    if (!a || !a->db) return;
    if ((ed->frame_index - a->last_poll >= ED_ASSET_POLL_FRAMES || !a->last_poll) && !blend_busy(a)) {
        /* the scan sees the finished export complete; then the next one
         * starts (a saved .blend: its new export, seen by a later poll) */
        a->last_poll = ed->frame_index ? ed->frame_index : 1;
        kly_assets_poll(a->db);
        blend_start(a);
    } else {
        kly_assets_update(a->db); /* collect finished cooks */
    }
    drain_events(ed);
    charsrc_update(ed);
    ed_gpu_set_assets(ed->gpu, a->db, a->generation);
    place_drops(ed);
}

uint32_t kly_editor_assets_poll(KlyEditor *ed) {
    EdAssets *a = ed->assets;
    if (!a || !a->db) return 0;
    blend_join(a); /* never scan a half-written export */
    kly_assets_poll(a->db);
    uint32_t n = drain_events(ed);
    charsrc_update(ed);
    ed_gpu_set_assets(ed->gpu, a->db, a->generation);
    return n;
}

/* Collects finished cooks now (play start waits on them). */
void ed_asset_db_collect(KlyEditor *ed) {
    EdAssets *a = ed->assets;
    if (!a || !a->db) return;
    kly_assets_update(a->db);
    drain_events(ed);
    charsrc_update(ed);
    ed_gpu_set_assets(ed->gpu, a->db, a->generation);
}

uint32_t ed_asset_cooking(const KlyEditor *ed) {
    return ed->assets && ed->assets->db ? kly_assets_cooking(ed->assets->db) : 0;
}

void kly_editor_assets_wait(KlyEditor *ed) {
    EdAssets *a = ed->assets;
    if (!a || !a->db) return;
    /* everything cooked: the export in flight, then one of what changed since */
    blend_join(a);
    blend_start(a);
    blend_join(a);
    kly_assets_poll(a->db);
    kly_assets_wait(a->db);
    drain_events(ed);
    charsrc_update(ed);
    ed_charsrc_wait(ed, a->charsrc, a->db, a->jobs); /* and the character sources compiled */
    ed_gpu_set_assets(ed->gpu, a->db, a->generation);
}

/* ---- operations ---- */

static bool asset_abs(const KlyEditor *ed, const char *rel, KlyStrBuf *out) {
    kly_sb_clear(out);
    KlyStrBuf d = { 0 };
    kly_path_join(&d, ed->root, "assets");
    kly_path_join(out, kly_sb_cstr(&d), rel);
    kly_sb_free(&d);
    return true;
}

static bool valid_rel_path(const char *p) {
    if (!p || !p[0] || p[0] == '/' || p[0] == '\\') return false;
    for (const char *c = p; *c; c++) {
        if (*c == '\\' || *c == ':') return false;
        if (c[0] == '.' && c[1] == '.' && (c == p || c[-1] == '/')) return false;
    }
    return p[strlen(p) - 1] != '/';
}

/* "a/b/../c" -> "a/c" (relative to assets/); false if it climbs out. */
static bool norm_rel(const char *in, char *out, size_t cap) {
    char segs[32][128];
    uint32_t n = 0;
    for (const char *p = in; *p;) {
        const char *e = p;
        while (*e && *e != '/' && *e != '\\') e++;
        size_t len = (size_t)(e - p);
        if (len == 2 && p[0] == '.' && p[1] == '.') {
            if (!n) return false;
            n--;
        } else if (len && !(len == 1 && p[0] == '.')) {
            if (n == KLY_ARRAY_COUNT(segs) || len >= sizeof segs[0]) return false;
            memcpy(segs[n], p, len);
            segs[n++][len] = 0;
        }
        p = *e ? e + 1 : e;
    }
    size_t at = 0;
    out[0] = 0;
    for (uint32_t i = 0; i < n; i++) {
        int w = snprintf(out + at, cap - at, "%s%s", i ? "/" : "", segs[i]);
        if (w < 0 || (size_t)w >= cap - at) return false;
        at += (size_t)w;
    }
    return n > 0;
}

/* rel's folder joined with uri, normalised (relative to assets/). */
static bool beside(const char *rel, const char *uri, char *out, size_t cap) {
    KlyStr dir = kly_path_dirname(kly_str(rel));
    char joined[600];
    if (dir.len && !(dir.len == 1 && dir.ptr[0] == '.'))
        snprintf(joined, sizeof joined, "%.*s/%s", KLY_STR_ARG(dir), uri);
    else
        snprintf(joined, sizeof joined, "%s", uri);
    return norm_rel(joined, out, cap);
}

/* Moves a file and its .kmeta sidecar (when there is one). The sidecar
 * moves first: a source that turned up without one would adopt the GUID
 * by content hash anyway, but this keeps it exact. */
static bool move_with_sidecar(const KlyEditor *ed, const char *from_rel, const char *to_rel) {
    KlyStrBuf from = { 0 }, to = { 0 }, mf = { 0 }, mt = { 0 };
    asset_abs(ed, from_rel, &from);
    asset_abs(ed, to_rel, &to);
    KlyStr dir = kly_path_dirname(kly_sb_str(&to));
    char d[700];
    snprintf(d, sizeof d, "%.*s", KLY_STR_ARG(dir));
    kly_fs_mkdirs(d);
    kly_sb_appendf(&mf, "%s.kmeta", kly_sb_cstr(&from));
    kly_sb_appendf(&mt, "%s.kmeta", kly_sb_cstr(&to));
    bool ok = true;
    bool meta = kly_fs_exists(kly_sb_cstr(&mf));
    if (meta) ok = kly_fs_rename(kly_sb_cstr(&mf), kly_sb_cstr(&mt));
    if (ok && !kly_fs_rename(kly_sb_cstr(&from), kly_sb_cstr(&to))) {
        if (meta) kly_fs_rename(kly_sb_cstr(&mt), kly_sb_cstr(&mf));
        ok = false;
    }
    kly_sb_free(&from);
    kly_sb_free(&to);
    kly_sb_free(&mf);
    kly_sb_free(&mt);
    return ok;
}

typedef struct MovePlan {
    char from[512], to[512];
} MovePlan;
typedef KlyVec(MovePlan) MovePlanVec;

/* True if a model other than `self` refers to the file `rel`. */
static bool used_by_other_model(KlyEditor *ed, uint64_t self, const char *rel, char *who, size_t cap) {
    KlyAssetDb *db = ed->assets->db;
    KlyStrBuf abs = { 0 };
    bool found = false;
    for (uint32_t i = 0; i < kly_assets_count(db) && !found; i++) {
        KlyAssetInfo o;
        if (!kly_assets_at(db, i, &o) || o.ref == self || o.type != KLY_ASSET_MODEL) continue;
        asset_abs(ed, o.path, &abs);
        KlyPathList refs = { 0 };
        kly_assets_model_references(kly_sb_cstr(&abs), &refs);
        kly_vec_foreach(char *, u, &refs) {
            char r[512];
            if (beside(o.path, *u, r, sizeof r) && strcmp(r, rel) == 0) {
                snprintf(who, cap, "%s", o.path);
                found = true;
            }
        }
        kly_fs_list_free(&refs);
    }
    kly_sb_free(&abs);
    return found;
}

/* A .gltf names its buffers and images by URIs relative to itself: they
 * move with it, keeping the same relative layout, so nothing in the file
 * is rewritten. If one of them can't follow (outside assets/, in the way of
 * an existing file, used by another model), nothing moves and the status
 * says why. */
static bool plan_model_files(KlyEditor *ed, const KlyAssetInfo *info, const char *new_path, MovePlanVec *plan,
                             char *why, size_t cap) {
    KlyStrBuf abs = { 0 };
    asset_abs(ed, info->path, &abs);
    KlyPathList refs = { 0 };
    kly_assets_model_references(kly_sb_cstr(&abs), &refs);
    bool ok = true;
    kly_vec_foreach(char *, u, &refs) {
        MovePlan m;
        bool src_ok = beside(info->path, *u, m.from, sizeof m.from);
        bool dst_ok = beside(new_path, *u, m.to, sizeof m.to);
        if (src_ok && dst_ok && strcmp(m.from, m.to) == 0) continue; /* still found from the new place */
        if (!src_ok || !dst_ok) {
            snprintf(why, cap, "it refers to \"%s\", which would end up outside assets/", *u);
            ok = false;
            break;
        }
        asset_abs(ed, m.from, &abs);
        if (!kly_fs_exists(kly_sb_cstr(&abs))) continue; /* already missing: nothing to carry */
        asset_abs(ed, m.to, &abs);
        if (kly_fs_exists(kly_sb_cstr(&abs))) {
            snprintf(why, cap, "its file \"%s\" would replace the existing %s", *u, m.to);
            ok = false;
            break;
        }
        char who[512];
        if (used_by_other_model(ed, info->ref, m.from, who, sizeof who)) {
            snprintf(why, cap, "its file %s is also used by %s", m.from, who);
            ok = false;
            break;
        }
        kly_vec_push(plan, m);
    }
    kly_fs_list_free(&refs);
    kly_sb_free(&abs);
    return ok;
}

/* Rename / Move as an undo step: undo moves the file back (with its
 * sidecar and the files a .gltf carried), redo moves it again. The asset
 * is found by its path at the time, so it works whatever its GUID. */
typedef struct MoveCmd {
    KlyEditor *ed;
    char from[512], to[512];
} MoveCmd;

static void move_cmd_run(MoveCmd *c, const char *from, const char *to) {
    EdAssets *a = c->ed->assets;
    if (!a || !a->db) return;
    uint64_t g = kly_assets_find(a->db, from);
    if (!g) return;
    a->undoing_move = true;
    kly_editor_asset_move(c->ed, g, to);
    a->undoing_move = false;
}
static void move_cmd_undo(void *d) { move_cmd_run(d, ((MoveCmd *)d)->to, ((MoveCmd *)d)->from); }
static void move_cmd_redo(void *d) { move_cmd_run(d, ((MoveCmd *)d)->from, ((MoveCmd *)d)->to); }

/* ---- delete: to the project's trash, an undo step ----
 * The file and its .kmeta sidecar move to <project>/.klyto/trash/<path>
 * (a number added when one of that name is there already); undo moves
 * them back, so the GUID and every reference come back with them. A .gltf
 * takes its companions along: the .bin buffers and image files its JSON
 * names by relative path, except those another .gltf in the same folder
 * also names (shared textures stay). */
#define TRASH_MAX_FILES 32
typedef struct TrashCmd {
    KlyEditor *ed;
    char rel[512];       /* under assets/ */
    char trash[700];     /* absolute, in .klyto/trash */
    uint32_t extra;      /* companions */
    char extra_rel[TRASH_MAX_FILES][512], extra_trash[TRASH_MAX_FILES][700];
} TrashCmd;

static bool move_pair(const char *from, const char *to) {
    char mf[760], mt[760];
    snprintf(mf, sizeof mf, "%s.kmeta", from);
    snprintf(mt, sizeof mt, "%s.kmeta", to);
    KlyStr dir = kly_path_dirname(kly_str(to));
    char d[700];
    snprintf(d, sizeof d, "%.*s", KLY_STR_ARG(dir));
    kly_fs_mkdirs(d);
    bool meta = kly_fs_exists(mf);
    if (meta && !kly_fs_rename(mf, mt)) return false;
    if (!kly_fs_rename(from, to)) {
        if (meta) kly_fs_rename(mt, mf);
        return false;
    }
    return true;
}

static void trash_slot(const KlyEditor *ed, const char *rel, char *out, size_t cap) {
    snprintf(out, cap, "%s/.klyto/trash/%s", ed->root, rel);
    for (uint32_t n = 2; kly_fs_exists(out) && n < 10000; n++) snprintf(out, cap, "%s/.klyto/trash/%s.%u", ed->root, rel, n);
}

/* Whether another .gltf in `dir` (absolute) names `uri` (as written). */
static bool uri_shared(const char *dir, const char *self_name, const char *uri) {
    KlyPathList names = { 0 };
    bool shared = false;
    char quoted[600];
    snprintf(quoted, sizeof quoted, "\"%s\"", uri);
    if (kly_fs_list(dir, &names)) {
        kly_vec_foreach(char *, n, &names) {
            if (shared || !strcmp(*n, self_name) || !kly_str_eq_c(kly_path_extension(kly_str(*n)), "gltf")) continue;
            KlyStrBuf p = { 0 };
            kly_path_join(&p, dir, *n);
            size_t len;
            char *text = kly_fs_read(kly_sb_cstr(&p), &len);
            if (text) {
                char *z = kly_alloc(len + 1); /* NUL-terminated for strstr */
                memcpy(z, text, len);
                z[len] = 0;
                shared = strstr(z, quoted) != NULL;
                kly_free(z);
                kly_free(text);
            }
            kly_sb_free(&p);
        }
    }
    kly_fs_list_free(&names);
    return shared;
}

/* A .gltf's companion files (relative under assets/), into c->extra_rel. */
static void gltf_companions(KlyEditor *ed, TrashCmd *c, const char *abs) {
    if (!kly_str_eq_c(kly_path_extension(kly_str(c->rel)), "gltf")) return;
    cgltf_options opt = { 0 };
    cgltf_data *d = NULL;
    if (cgltf_parse_file(&opt, abs, &d) != cgltf_result_success) return;
    KlyStr rdir = kly_path_dirname(kly_str(c->rel)), adir = kly_path_dirname(kly_str(abs));
    char dir_abs[700];
    snprintf(dir_abs, sizeof dir_abs, "%.*s", KLY_STR_ARG(adir));
    KlyStr self = kly_path_filename(kly_str(abs));
    char self_name[256];
    snprintf(self_name, sizeof self_name, "%.*s", KLY_STR_ARG(self));
    cgltf_size total = d->buffers_count + d->images_count;
    for (cgltf_size i = 0; i < total && c->extra < TRASH_MAX_FILES; i++) {
        const char *uri = i < d->buffers_count ? d->buffers[i].uri : d->images[i - d->buffers_count].uri;
        if (!uri || !uri[0] || !strncmp(uri, "data:", 5) || strstr(uri, "://") || uri[0] == '/' || strstr(uri, "..") ||
            strchr(uri, '\\') || strchr(uri, ':'))
            continue;
        char dec[512];
        snprintf(dec, sizeof dec, "%s", uri);
        cgltf_decode_uri(dec);
        char rel[512];
        if (rdir.len) snprintf(rel, sizeof rel, "%.*s/%s", KLY_STR_ARG(rdir), dec);
        else snprintf(rel, sizeof rel, "%s", dec);
        bool dup = !strcmp(rel, c->rel);
        for (uint32_t k = 0; k < c->extra && !dup; k++) dup = !strcmp(c->extra_rel[k], rel);
        KlyStrBuf p = { 0 };
        asset_abs(ed, rel, &p);
        bool there = kly_fs_exists(kly_sb_cstr(&p)) && !kly_fs_is_dir(kly_sb_cstr(&p));
        kly_sb_free(&p);
        if (dup || !there || uri_shared(dir_abs, self_name, uri)) continue;
        snprintf(c->extra_rel[c->extra++], sizeof c->extra_rel[0], "%s", rel);
    }
    cgltf_free(d);
}

/* Moves the companions out (to the trash) or back. */
static void move_extras(TrashCmd *c, bool to_trash) {
    for (uint32_t k = 0; k < c->extra; k++) {
        KlyStrBuf abs = { 0 };
        asset_abs(c->ed, c->extra_rel[k], &abs);
        const char *from = to_trash ? kly_sb_cstr(&abs) : c->extra_trash[k], *to = to_trash ? c->extra_trash[k] : kly_sb_cstr(&abs);
        if (kly_fs_exists(from) && !kly_fs_exists(to)) move_pair(from, to);
        kly_sb_free(&abs);
    }
}


static void trash_rescan(KlyEditor *ed) {
    EdAssets *a = ed->assets;
    if (!a || !a->db) return;
    kly_assets_scan(a->db);
    drain_events(ed);
}

static void trash_undo(void *d) {
    TrashCmd *c = d;
    KlyStrBuf abs = { 0 };
    asset_abs(c->ed, c->rel, &abs);
    if (!kly_fs_exists(kly_sb_cstr(&abs)) && move_pair(c->trash, kly_sb_cstr(&abs))) {
        move_extras(c, false);
        trash_rescan(c->ed);
    }
    kly_sb_free(&abs);
}

static void trash_redo(void *d) {
    TrashCmd *c = d;
    KlyStrBuf abs = { 0 };
    asset_abs(c->ed, c->rel, &abs);
    if (!kly_fs_exists(c->trash) && move_pair(kly_sb_cstr(&abs), c->trash)) {
        move_extras(c, true);
        trash_rescan(c->ed);
    }
    kly_sb_free(&abs);
}

bool kly_editor_asset_delete(KlyEditor *ed, uint64_t guid) {
    EdAssets *a = ed->assets;
    KlyAssetInfo info;
    if (kly_builtin_guid(guid)) return false; /* no file to delete */
    if (!a || !a->db || !ed->root[0] || !kly_assets_info(a->db, guid, &info)) return false;
    TrashCmd *c = KLY_NEW(TrashCmd);
    c->ed = ed;
    snprintf(c->rel, sizeof c->rel, "%s", info.path);
    trash_slot(ed, info.path, c->trash, sizeof c->trash);
    KlyStrBuf abs = { 0 };
    asset_abs(ed, info.path, &abs);
    gltf_companions(ed, c, kly_sb_cstr(&abs)); /* before it moves */
    bool ok = move_pair(kly_sb_cstr(&abs), c->trash);
    kly_sb_free(&abs);
    if (ok) {
        for (uint32_t k = 0; k < c->extra; k++) trash_slot(ed, c->extra_rel[k], c->extra_trash[k], sizeof c->extra_trash[k]);
        move_extras(c, true);
    }
    if (!ok) {
        snprintf(a->status, sizeof a->status, "Could not delete %s", c->rel);
        ed_toast(ed, "%s", a->status);
        kly_free(c);
        return false;
    }
    if (a->selected == guid) a->selected = 0;
    if (c->extra)
        snprintf(a->status, sizeof a->status, "Deleted %s and %u file%s it uses (moved to .klyto/trash; Undo puts them back)", c->rel,
                 c->extra, c->extra == 1 ? "" : "s");
    else snprintf(a->status, sizeof a->status, "Deleted %s (moved to .klyto/trash; Undo puts it back)", c->rel);
    ed_toast(ed, "%s", a->status);
    trash_rescan(ed);
    if (ed->undo)
        kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = "Delete asset", .redo = trash_redo, .undo = trash_undo,
                                                       .free = kly_free, .data = c });
    else kly_free(c);
    return true;
}

bool kly_editor_asset_move(KlyEditor *ed, uint64_t guid, const char *new_path) {
    EdAssets *a = ed->assets;
    KlyAssetInfo info;
    if (kly_builtin_guid(guid)) return false; /* no file to move */
    if (!a || !a->db || !kly_assets_info(a->db, guid, &info)) return false;
    if (!valid_rel_path(new_path)) {
        snprintf(a->status, sizeof a->status, "Invalid path \"%s\"", new_path ? new_path : "");
        return false;
    }
    if (strcmp(info.path, new_path) == 0) return true;
    char old_path[512];
    snprintf(old_path, sizeof old_path, "%s", info.path);
    KlyStrBuf to = { 0 };
    asset_abs(ed, new_path, &to);
    bool ok = !kly_fs_exists(kly_sb_cstr(&to));
    kly_sb_free(&to);
    if (!ok) {
        snprintf(a->status, sizeof a->status, "%s already exists", new_path);
        return false;
    }
    MovePlanVec plan = { 0 };
    char why[400] = "";
    if (info.type == KLY_ASSET_MODEL && !plan_model_files(ed, &info, new_path, &plan, why, sizeof why)) {
        snprintf(a->status, sizeof a->status, "Can't move %s: %s. Nothing was moved.", old_path, why);
        ed_console_add(ed, KLY_LOG_WARN, a->status);
        ed_toast(ed, "%s", a->status);
        kly_vec_free(&plan);
        return false;
    }
    MovePlan self;
    snprintf(self.from, sizeof self.from, "%s", old_path);
    snprintf(self.to, sizeof self.to, "%s", new_path);
    kly_vec_push(&plan, self);
    uint32_t done = 0;
    for (; done < plan.len; done++)
        if (!move_with_sidecar(ed, plan.data[done].from, plan.data[done].to)) break;
    ok = done == plan.len;
    if (!ok) {
        /* Put back what already moved, so the model stays whole. */
        while (done-- > 0) move_with_sidecar(ed, plan.data[done].to, plan.data[done].from);
        snprintf(a->status, sizeof a->status, "Could not move %s to %s", old_path, new_path);
    }
    uint32_t carried = plan.len - 1;
    kly_vec_free(&plan);
    if (!ok) return false;
    kly_assets_scan(a->db);
    drain_events(ed);
    bool same = kly_assets_find(a->db, new_path) == guid;
    if (carried)
        snprintf(a->status, sizeof a->status, "Moved %s to %s with the %u file%s it uses%s", old_path, new_path, carried,
                 carried == 1 ? "" : "s", same ? " (GUIDs kept)" : "");
    else
        snprintf(a->status, sizeof a->status, same ? "Moved %s to %s (GUID kept)" : "Moved %s to %s", old_path, new_path);
    ed_toast(ed, "%s", a->status);
    if (ed->undo && !a->undoing_move) {
        MoveCmd *c = KLY_NEW(MoveCmd);
        c->ed = ed;
        snprintf(c->from, sizeof c->from, "%s", old_path);
        snprintf(c->to, sizeof c->to, "%s", new_path);
        kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = "Rename / Move asset", .redo = move_cmd_redo,
                                                       .undo = move_cmd_undo, .free = kly_free, .data = c });
    }
    return same;
}

bool kly_editor_asset_reimport(KlyEditor *ed, uint64_t guid) {
    EdAssets *a = ed->assets;
    if (!a || !a->db || !kly_assets_reimport(a->db, guid)) return false;
    KlyAssetInfo info;
    if (kly_assets_info(a->db, guid, &info)) {
        ed_charsrc_forget(a->charsrc, info.path); /* a part or wear source compiles again */
        a->charsrc_dirty = true;
    }
    kly_assets_poll(a->db);
    drain_events(ed);
    charsrc_update(ed);
    return true;
}

/* Zone-local point under a viewport ray: the nearest object, the terrain, or
 * the active zone's floor. */
bool ed_surface_ray(KlyEditor *ed, KlyVec3 ro, KlyVec3 rd, float *t_out);
bool ed_surface_ray(KlyEditor *ed, KlyVec3 ro, KlyVec3 rd, float *t_out) {
    float best = FLT_MAX;
    kly_vec_foreach(EdPickable, p, &ed->vp.pick) {
        float t;
        if (kly_ray_box(ro, rd, p->model, &t) && t > 0 && t < best) best = t;
    }
    KlyTerrain *terr = ed_terrain_current(ed);
    float t;
    if (terr && ed_terrain_ray(ed, ro, rd, &t) && t > 0 && t < best) best = t;
    KlyAabb core = ed->zones.implicit || !ed->zones.world
                       ? (KlyAabb){ kly_v3(0, 0, 0), kly_v3(1, 1, 1) }
                       : kly_world_zone_bounds(ed->zones.world, ed->zones.active, KLY_REGION_CORE);
    if (kly_ray_plane(ro, rd, kly_v3(0, core.min.y, 0), kly_v3(0, 1, 0), &t) && t > 0 && t < best) best = t;
    if (best == FLT_MAX || best > 2000.0f) return false;
    *t_out = best;
    return true;
}

KlyVec3 ed_surface_point(KlyEditor *ed, KlyVec3 ro, KlyVec3 rd) {
    float best = FLT_MAX;
    kly_vec_foreach(EdPickable, p, &ed->vp.pick) {
        float t;
        if (kly_ray_box(ro, rd, p->model, &t) && t < best) best = t;
    }
    KlyTerrain *terr = ed_terrain_current(ed);
    if (terr) {
        float t;
        if (ed_terrain_ray(ed, ro, rd, &t) && t < best) best = t;
    }
    KlyAabb core = ed->zones.implicit || !ed->zones.world
                       ? (KlyAabb){ kly_v3(0, 0, 0), kly_v3(1, 1, 1) }
                       : kly_world_zone_bounds(ed->zones.world, ed->zones.active, KLY_REGION_CORE);
    float t;
    if (best == FLT_MAX && kly_ray_plane(ro, rd, kly_v3(0, core.min.y, 0), kly_v3(0, 1, 0), &t) && t > 0) best = t;
    if (best == FLT_MAX || best > 2000.0f) best = 10.0f;
    return kly_v3_add(ro, kly_v3_scale(rd, best));
}

bool ed_mesh_bounds(KlyEditor *ed, uint64_t model, uint32_t mesh, KlyAabb *out) {
    if (ed_scene_gpu_mesh_bounds(ed_gpu_scene(ed->gpu), model, mesh, out)) return true;
    /* No GPU scene (or the model not loaded there yet): the cooked file. */
    EdAssets *a = ed->assets;
    KlyMappedFile f;
    if (!a || !a->db || !model || !kly_assets_map(a->db, model, &f)) return false;
    KlyModelView v;
    bool ok = kly_cooked_model_view(f.data, f.size, &v) && kly_cooked_mesh_bounds(&v, mesh, out);
    kly_cooked_unmap(&f);
    return ok;
}

/* A skinned model's first skinned mesh (-1: none) and its animation count. */
static int32_t skinned_mesh(EdAssets *a, uint64_t model, uint32_t *anims) {
    KlyMappedFile f;
    *anims = 0;
    if (!kly_assets_map(a->db, model, &f)) return -1;
    KlyModelView v;
    int32_t found = -1;
    if (kly_cooked_model_view(f.data, f.size, &v) && v.skin_count) {
        *anims = v.anim_count;
        for (uint32_t m = 0; m < v.mesh_count && found < 0; m++) {
            const KlyCookedMesh *cm = &v.meshes[m];
            for (uint32_t s = 0; s < cm->submesh_count; s++)
                if (v.submeshes[cm->first_submesh + s].flags & KLY_SUBMESH_SKINNED) found = (int32_t)m;
        }
    }
    kly_cooked_unmap(&f);
    return found;
}

uint64_t ed_anim_default_graph(KlyEditor *ed, const char *model_path);

/* Whether an entity of the editor is named `name`. */
static bool entity_name_used(KlyEcs *ecs, const char *name) {
    bool used = false;
    KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(KlyName), KLY_ACCESS_READ } } });
    for (KlyIter it = kly_query_iter(ecs, q); kly_query_next(&it) && !used;) {
        const KlyName *n = kly_field(&it, KlyName, 0);
        for (uint32_t i = 0; i < it.count; i++)
            if (n[i].name && strcmp(n[i].name, name) == 0) used = true;
    }
    kly_query_free(ecs, q);
    return used;
}

KlyEntity kly_editor_add_shape(KlyEditor *ed, uint32_t shape, KlyVec3 local_pos) {
    uint64_t model = kly_builtin_model((KlyBuiltinShape)shape);
    if (!ed->project || !model) return 0;
    KlyZoneKey z = ed_zones_materialize_active(ed);
    if (!z) return 0;
    const char *base = kly_builtin_shape_name((KlyBuiltinShape)shape);
    char name[64];
    snprintf(name, sizeof name, "%s", base);
    for (int i = 2; i < 10000 && entity_name_used(ed->ecs, name); i++) snprintf(name, sizeof name, "%s_%d", base, i);
    KlyEcs *ecs = ed->ecs;
    KlyEntity e = kly_entity_new(ecs);
    kly_entity_set_guid(ecs, e, kly_guid_random()); // determinism: editor authoring GUID
    kly_entity_set_name(ecs, e, name);
    KlyTransform *t = kly_ensure(ecs, e, KlyTransform);
    t->pos = local_pos;
    t->rot = kly_quat_identity();
    t->scale = kly_v3(1, 1, 1);
    KlyStaticMesh *sm = kly_ensure(ecs, e, KlyStaticMesh);
    sm->asset = model;
    sm->mesh = 0;
    sm->material = 0;
    *kly_ensure(ecs, e, KlyCollider) = kly_builtin_shape_collider((KlyBuiltinShape)shape);
    *kly_ensure(ecs, e, KlyRigidBody) = kly_rigid_body_default(KLY_MOTION_STATIC);
    kly_add_id(ecs, e, kly_pair(KLY_ID(InZone), kly_world_zone_entity(ed->zones.world, z)));
    bool blocked = false;
    ed_place_entity(ed, e, local_pos, &blocked);
    ed->vp.blocked_faces = 0;
    kly_undo_record_created(ed->undo, e);
    ed_zones_mark_dirty(ed, z);
    ed->selected = e;
    if (blocked) ed_toast(ed, "Placed %s at the edge of the placement limit", name);
    return e;
}

KlyEntity kly_editor_place_asset(KlyEditor *ed, uint64_t guid, KlyVec3 local_pos) {
    EdAssets *a = ed->assets;
    KlyAssetInfo info;
    KlyBuiltinShape shape = kly_builtin_model_shape(guid);
    if (shape) { /* a built-in shape: Add Shape, standing on the point */
        KlyAabb mb;
        KlyVec3 pos = local_pos;
        if (ed_mesh_bounds(ed, guid, 0, &mb)) pos.y -= mb.min.y;
        return kly_editor_add_shape(ed, (uint32_t)shape, pos);
    }
    if (!ed->project || !a || !a->db || !kly_assets_info(a->db, guid, &info) || info.type != KLY_ASSET_MODEL) return 0;
    KlyZoneKey z = ed_zones_materialize_active(ed);
    if (!z) return 0;
    /* Stand the mesh on the point: its bounds' bottom at local_pos.y. */
    KlyAabb mb;
    KlyVec3 pos = local_pos;
    if (ed_mesh_bounds(ed, guid, 0, &mb)) pos.y -= mb.min.y;
    KlyStr stem = kly_path_stem(kly_str(info.path));
    char name[96];
    snprintf(name, sizeof name, "%.*s", KLY_STR_ARG(stem));
    KlyEntity zent = kly_world_zone_entity(ed->zones.world, z);
    KlyEntity e = kly_entity_new(ed->ecs);
    kly_entity_set_guid(ed->ecs, e, kly_guid_random()); // determinism: editor authoring GUID
    kly_entity_set_name(ed->ecs, e, name);
    kly_ensure(ed->ecs, e, KlyTransform)->pos = pos;
    /* A skinned model becomes a rig, its skinned mesh and something to
     * drive it: an animator with the project's graph for it, else a player
     * looping its first clip, else an animator to give a graph. */
    uint32_t anims = 0;
    int32_t skinned = skinned_mesh(a, guid, &anims);
    const char *drive = NULL;
    if (skinned >= 0) {
        kly_ensure(ed->ecs, e, KlyAnimRig)->skeleton = kly_anim_model_skeleton_id(guid);
        KlySkinnedMesh *sk = kly_ensure(ed->ecs, e, KlySkinnedMesh);
        sk->mesh = kly_anim_mesh_id(guid, (uint32_t)skinned);
        sk->rig = 0;
        uint64_t graph = ed_anim_default_graph(ed, info.path);
        if (graph || !anims) {
            KlyAnimator *an = kly_ensure(ed->ecs, e, KlyAnimator);
            an->graph = graph;
            an->speed = 1.0f;
            an->playing = true;
            drive = graph ? NULL : "give its KlyAnimator a graph (Anim Graphs > New Animation Graph)";
        } else {
            KlyAnimPlayer *pl = kly_ensure(ed->ecs, e, KlyAnimPlayer);
            pl->clip = kly_anim_model_clip_id(guid, 0);
            pl->speed = 1.0f;
            pl->playing = true;
            pl->loop = true;
        }
    } else {
        KlyStaticMesh *sm = kly_ensure(ed->ecs, e, KlyStaticMesh);
        sm->asset = guid;
        sm->mesh = 0;
    }
    kly_add_id(ed->ecs, e, kly_pair(KLY_ID(InZone), zent));
    bool blocked = false;
    ed_place_entity(ed, e, pos, &blocked);
    ed->vp.blocked_faces = 0;
    kly_undo_record_created(ed->undo, e);
    ed_zones_mark_dirty(ed, z);
    ed->selected = e;
    if (blocked) ed_toast(ed, "Placed %s at the edge of the placement limit", name);
    else if (drive) ed_toast(ed, "Placed skinned %s: %s", name, drive);
    return e;
}

static const char *base_name(const char *path);

/* Viewport drop target (called right after the viewport image item). */
void ed_asset_drop_target(KlyEditor *ed) {
    if (!igBeginDragDropTarget()) return;
    const ImGuiPayload *pl = igAcceptDragDropPayload(ED_ASSET_PAYLOAD, 0);
    if (pl && pl->Delivery && pl->DataSize == (int)sizeof(uint64_t)) {
        uint64_t guid;
        memcpy(&guid, pl->Data, sizeof guid);
        ImVec2 m = igGetMousePos();
        KlyAssetInfo info;
        bool known = ed->assets && ed->assets->db && kly_assets_info(ed->assets->db, guid, &info);
        if (known && (int)info.type == kly_shader_graph_material_type()) {
            if (!kly_editor_drop_material(ed, m.x, m.y, guid)) ed_toast(ed, "Drop materials on a mesh");
        } else if (known && kly_str_eq_c(kly_path_extension(kly_str(info.path)), KLY_PREFAB_EXTENSION)) {
            KlyVec3 ro, rd;
            ed_viewport_ray(ed, m.x, m.y, &ro, &rd);
            kly_editor_place_prefab(ed, guid, ed_surface_point(ed, ro, rd));
        } else if (known && info.type != KLY_ASSET_MODEL) {
            ed_toast(ed, "Only models and prefabs can be placed; drop %s on an Inspector field", base_name(info.path));
        } else {
            KlyVec3 ro, rd;
            ed_viewport_ray(ed, m.x, m.y, &ro, &rd);
            kly_editor_place_asset(ed, guid, ed_surface_point(ed, ro, rd));
        }
    }
    igEndDragDropTarget();
}

/* ---- files dropped from the OS ---- */

static bool model_ext(KlyStr ext) {
    return kly_str_eq_c(ext, "gltf") || kly_str_eq_c(ext, "glb") || kly_str_eq_c(ext, "blend");
}

static bool over_viewport(const KlyEditor *ed, float x, float y) {
    return ed->vp.w > 0 && x >= ed->vp.x && y >= ed->vp.y && x < ed->vp.x + ed->vp.w && y < ed->vp.y + ed->vp.h;
}

bool kly_editor_drop_file(KlyEditor *ed, const char *path, float x, float y) {
    EdAssets *a = ed->assets;
    if (!ed->project || !a || !path || !path[0]) return false;
    KlyPathList rel = { 0 };
    const char *one[1] = { path };
    uint32_t n = ed_import_assets_to(ed, one, 1, a->folder, &rel);
    KlyStr ext = kly_path_extension(kly_str(path));
    if (n && rel.len && model_ext(ext) && over_viewport(ed, x, y) && a->drops.len < 16) {
        EdDrop d = { .x = x, .y = y };
        if (kly_str_eq_c(ext, "blend")) { /* the export's model, in <file>.blend.export/ */
            snprintf(d.rel, sizeof d.rel, "%s.export/", rel.data[0]);
        } else {
            snprintf(d.rel, sizeof d.rel, "%s", rel.data[0]);
        }
        kly_vec_push(&a->drops, d);
    }
    if (n) ed_toast(ed, "Imported %s", rel.len ? rel.data[0] : path);
    else ed_toast(ed, "Could not import %s", path);
    kly_fs_list_free(&rel);
    return n > 0;
}

uint32_t kly_editor_drops_pending(const KlyEditor *ed) { return ed->assets ? ed->assets->drops.len : 0; }

/* Places each dropped model whose cook has finished (a failed one is
 * dropped from the list with a message). */
static void place_drops(KlyEditor *ed) {
    EdAssets *a = ed->assets;
    for (uint32_t i = 0; i < a->drops.len;) {
        EdDrop *d = &a->drops.data[i];
        KlyAssetRef ref = 0;
        size_t dl = strlen(d->rel);
        if (dl && d->rel[dl - 1] == '/') { /* a folder: its first model */
            KlyAssetInfo m;
            for (uint32_t k = 0, n = kly_assets_count(a->db); k < n && !ref; k++)
                if (kly_assets_at(a->db, k, &m) && m.type == KLY_ASSET_MODEL && !strncmp(m.path, d->rel, dl)) ref = m.ref;
        } else {
            ref = kly_assets_find(a->db, d->rel);
        }
        KlyAssetInfo info;
        if (!ref || !kly_assets_info(a->db, ref, &info) || info.cook_state == KLY_COOK_QUEUED ||
            info.cook_state == KLY_COOK_NONE) {
            i++;
            continue;
        }
        if (info.cook_state == KLY_COOK_READY && info.type == KLY_ASSET_MODEL) {
            KlyVec3 ro, rd;
            ed_viewport_ray(ed, d->x, d->y, &ro, &rd);
            kly_editor_place_asset(ed, ref, ed_surface_point(ed, ro, rd));
        } else {
            ed_toast(ed, "%s didn't cook: not placed", d->rel);
        }
        kly_vec_remove_at(&a->drops, i);
    }
}

/* ---- panel ---- */

static const char *type_label(KlyAssetType t) {
    switch (t) {
    case KLY_ASSET_MODEL: return "Model";
    case KLY_ASSET_IMAGE: return "Image";
    case KLY_ASSET_AUDIO: return "Audio";
    default: return "File";
    }
}

static const char *state_label(KlyCookState s) {
    switch (s) {
    case KLY_COOK_QUEUED: return "Cooking";
    case KLY_COOK_READY: return "Cooked";
    case KLY_COOK_FAILED: return "Cook failed";
    default: return "Not cooked";
    }
}

static bool passes_filter(int filter, const KlyAssetInfo *info) {
    switch (filter) {
    case FILTER_MODELS: return info->type == KLY_ASSET_MODEL;
    case FILTER_IMAGES: return info->type == KLY_ASSET_IMAGE;
    case FILTER_AUDIO: return info->type == KLY_ASSET_AUDIO;
    /* everything else: materials, characters, graphs and files of no known type */
    case FILTER_OTHER:
        return info->type != KLY_ASSET_MODEL && info->type != KLY_ASSET_IMAGE && info->type != KLY_ASSET_AUDIO;
    default: return true;
    }
}

static bool contains_nocase(const char *hay, const char *needle) {
    if (!needle[0]) return true;
    for (const char *h = hay; *h; h++) {
        const char *x = h, *y = needle;
        while (*x && *y && tolower((unsigned char)*x) == tolower((unsigned char)*y)) x++, y++;
        if (!*y) return true;
    }
    return false;
}

static const char *base_name(const char *path) {
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

static int cmp_name(const void *x, const void *y) { return strcmp(*(char *const *)x, *(char *const *)y); }

/* A project file outside assets/ (a script, a UI layout, a tileset): its
 * tile, which double-click opens in its editor. */
static void file_tile(KlyEditor *ed, const char *rel, const char *icon, const char *kind, float size) {
    const EdTheme *th = ed->light ? &ed->theme_light : &ed->theme_dark;
    const char *file = base_name(rel);
    igPushID_Str(rel);
    ImVec2 p = igGetCursorScreenPos();
    float text_h = igGetTextLineHeight();
    igInvisibleButton("file", ed_v2(size, size + text_h + 4), 0);
    bool hovered = igIsItemHovered(0);
    char an[300];
    snprintf(an, sizeof an, "assets.file.%s", rel);
    ed_kui_anchor(an);
    ImDrawList *dl = igGetWindowDrawList();
    ImVec2 q = ed_v2(p.x + size, p.y + size);
    ImDrawList_AddRectFilled(dl, p, q, ed_rgba(th->colors[ED_COL_PANEL_ALT]), 4, 0);
    ImVec2 ts = igCalcTextSize(icon, NULL, false, -1);
    ImDrawList_AddText_Vec2(dl, ed_v2(p.x + (size - ts.x) * 0.5f, p.y + (size - ts.y) * 0.5f),
                            ed_rgba(th->colors[ED_COL_ACCENT]), icon, NULL);
    if (hovered) ImDrawList_AddRect(dl, p, q, ed_rgba(th->colors[ED_COL_ACCENT_HOVER]), 4, 1.0f, 0);
    ImDrawList_PushClipRect(dl, ed_v2(p.x, q.y), ed_v2(q.x, q.y + text_h + 4), true);
    ImVec2 ns = igCalcTextSize(file, NULL, false, -1);
    ImDrawList_AddText_Vec2(dl, ed_v2(p.x + KLY_MAX((size - ns.x) * 0.5f, 0.0f), q.y + 2), ed_rgba(th->colors[ED_COL_TEXT]), file, NULL);
    ImDrawList_PopClipRect(dl);
    if (hovered) snprintf(ed->tooltip, sizeof ed->tooltip, "%s\n%s: double-click to edit", rel, kind);
    if (hovered && igIsMouseDoubleClicked_Nil(0)) ed_open_project_file(ed, rel);
    igPopID();
}

/* A script tile (scripts/<Name>.c): double-click opens it in the code
 * editor (Add Component lists it under Scripts). */
static void script_tile(KlyEditor *ed, const char *file, float size) {
    const EdTheme *th = ed->light ? &ed->theme_light : &ed->theme_dark;
    igPushID_Str(file);
    ImVec2 p = igGetCursorScreenPos();
    float text_h = igGetTextLineHeight();
    igInvisibleButton("script", ed_v2(size, size + text_h + 4), 0);
    bool hovered = igIsItemHovered(0);
    char an[300];
    snprintf(an, sizeof an, "assets.script.%s", file);
    ed_kui_anchor(an);
    ImDrawList *dl = igGetWindowDrawList();
    ImVec2 q = ed_v2(p.x + size, p.y + size);
    ImDrawList_AddRectFilled(dl, p, q, ed_rgba(th->colors[ED_COL_PANEL_ALT]), 4, 0);
    ImVec2 ts = igCalcTextSize(KUI_ICON_CODE, NULL, false, -1);
    ImDrawList_AddText_Vec2(dl, ed_v2(p.x + (size - ts.x) * 0.5f, p.y + (size - ts.y) * 0.5f),
                            ed_rgba(th->colors[ED_COL_ACCENT]), KUI_ICON_CODE, NULL);
    if (hovered) ImDrawList_AddRect(dl, p, q, ed_rgba(th->colors[ED_COL_ACCENT_HOVER]), 4, 1.0f, 0);
    ImDrawList_PushClipRect(dl, ed_v2(p.x, q.y), ed_v2(q.x, q.y + text_h + 4), true);
    ImVec2 ns = igCalcTextSize(file, NULL, false, -1);
    ImDrawList_AddText_Vec2(dl, ed_v2(p.x + KLY_MAX((size - ns.x) * 0.5f, 0.0f), q.y + 2), ed_rgba(th->colors[ED_COL_TEXT]), file, NULL);
    ImDrawList_PopClipRect(dl);
    if (hovered) snprintf(ed->tooltip, sizeof ed->tooltip, "scripts/%s\nComponent script: double-click to edit", file);
    if (hovered && igIsMouseDoubleClicked_Nil(0)) {
        char rel[300];
        snprintf(rel, sizeof rel, "scripts/%s", file);
        kly_editor_open_source(ed, rel, 0);
    }
    igPopID();
}

/* A tile: thumbnail (or type colour), name, status badge. Returns true if
 * double-clicked. */
static bool asset_tile(KlyEditor *ed, const KlyAssetInfo *info, float size, bool selected) {
    EdAssets *a = ed->assets;
    const EdTheme *th = ed->light ? &ed->theme_light : &ed->theme_dark;
    igPushID_Str(info->path);
    ImVec2 p = igGetCursorScreenPos();
    float text_h = igGetTextLineHeight();
    igInvisibleButton("tile", ed_v2(size, size + text_h + 4), 0);
    bool hovered = igIsItemHovered(0);
    bool dbl = hovered && igIsMouseDoubleClicked_Nil(0);
    if (igIsItemClicked(0)) a->selected = info->ref;
    char an[300];
    snprintf(an, sizeof an, "asset.%s", info->path);
    ed_kui_anchor(an);
    bool material = (int)info->type == kly_shader_graph_material_type();
    if (igBeginDragDropSource(0)) { /* every asset: Inspector reference fields take them */
        igSetDragDropPayload(ED_ASSET_PAYLOAD, &info->ref, sizeof info->ref, 0);
        kui_text("%s %s", material ? KUI_ICON_BRUSH : info->type == KLY_ASSET_MODEL ? KUI_ICON_CUBE : KUI_ICON_FILE,
                 base_name(info->path));
        kui_text_dim(material ? "Drop on a mesh in the viewport to give it this material, or on an Inspector field"
                     : info->type == KLY_ASSET_MODEL ? "Drop on the viewport to place it in the active zone, or on an Inspector field"
                                                     : "Drop on a matching field in the Inspector");
        igEndDragDropSource();
    }
    if (igBeginPopupContextItem("asset_menu", ImGuiPopupFlags_MouseButtonRight)) {
        a->selected = info->ref;
        if (igMenuItem_Bool(KUI_ICON_FOLDER_OPEN "  Open", NULL, false, true)) a->open_request = info->ref;
        ed_kui_anchor("asset.menu.open");
        if (igMenuItem_Bool(KUI_ICON_REDO "  Reimport...", NULL, false, true)) a->reimport_ask = info->ref;
        ed_kui_anchor("asset.menu.reimport");
        if (igMenuItem_Bool(KUI_ICON_TRASH "  Delete", NULL, false, true)) a->delete_request = info->ref;
        ed_kui_anchor("asset.menu.delete");
        igEndPopup();
    }
    ImDrawList *dl = igGetWindowDrawList();
    ImVec2 q = ed_v2(p.x + size, p.y + size);
    ImDrawList_AddRectFilled(dl, p, q, ed_rgba(th->colors[ED_COL_PANEL_ALT]), 4, 0);
    uint64_t tex = 0;
    bool kmat = (int)info->type == kly_shader_graph_material_type();
    if ((info->type == KLY_ASSET_MODEL || info->type == KLY_ASSET_IMAGE || kmat) && info->cook_key)
        tex = ed_gpu_thumbnail(ed->gpu, info->ref, info->cook_key, kmat ? 3u : info->type == KLY_ASSET_MODEL ? 1u : 2u);
    uint32_t ext_rgba = 0;
    const char *ext_icon = NULL;
    bool ext = ed_ext_asset_type(ed, info->path, &ext_rgba, &ext_icon, NULL);
    if (tex) {
        ImTextureRef_c ref = { NULL, tex };
        ImDrawList_AddImage(dl, ref, ed_v2(p.x + 2, p.y + 2), ed_v2(q.x - 2, q.y - 2), ed_v2(0, 0), ed_v2(1, 1), 0xffffffff);
    } else {
        const char *icon = info->type == KLY_ASSET_MODEL ? KUI_ICON_CUBE
                           : info->type == KLY_ASSET_IMAGE ? KUI_ICON_EYE
                           : info->type == KLY_ASSET_AUDIO ? KUI_ICON_CHART
                           : ext && ext_icon ? ext_icon : KUI_ICON_FILE;
        if (ext) ImDrawList_AddRectFilled(dl, ed_v2(p.x + 6, p.y + 6), ed_v2(q.x - 6, q.y - 6), ed_rgba(ext_rgba), 4, 0);
        ImVec2 ts = igCalcTextSize(icon, NULL, false, -1);
        ImDrawList_AddText_Vec2(dl, ed_v2(p.x + (size - ts.x) * 0.5f, p.y + (size - ts.y) * 0.5f),
                                ed_rgba(th->colors[ED_COL_TEXT_DIM]), icon, NULL);
    }
    if (selected || hovered)
        ImDrawList_AddRect(dl, p, q, ed_rgba(th->colors[selected ? ED_COL_ACCENT : ED_COL_ACCENT_HOVER]), 4, selected ? 2.0f : 1.0f, 0);
    /* status badge, top right */
    if (info->cook_state == KLY_COOK_FAILED || info->cook_state == KLY_COOK_QUEUED || info->warnings) {
        bool failed = info->cook_state == KLY_COOK_FAILED;
        ImU32 col = ed_rgba(th->colors[failed ? ED_COL_ERROR : info->cook_state == KLY_COOK_QUEUED ? ED_COL_ACCENT : ED_COL_WARNING]);
        ImVec2 c = ed_v2(q.x - 9, p.y + 9);
        ImDrawList_AddCircleFilled(dl, c, 7, col, 12);
        ImDrawList_AddText_Vec2(dl, ed_v2(c.x - 3, c.y - text_h * 0.5f), 0xffffffff,
                                failed ? "!" : info->cook_state == KLY_COOK_QUEUED ? "~" : "w", NULL);
    }
    /* name, clipped to the tile */
    const char *nm = base_name(info->path);
    ImDrawList_PushClipRect(dl, ed_v2(p.x, q.y), ed_v2(q.x, q.y + text_h + 4), true);
    ImVec2 ns = igCalcTextSize(nm, NULL, false, -1);
    ImDrawList_AddText_Vec2(dl, ed_v2(p.x + KLY_MAX((size - ns.x) * 0.5f, 0.0f), q.y + 2), ed_rgba(th->colors[ED_COL_TEXT]), nm, NULL);
    ImDrawList_PopClipRect(dl);
    if (hovered) {
        snprintf(ed->tooltip, sizeof ed->tooltip, "%s\n%s, %s%s%s%s", info->path, type_label(info->type),
                 state_label(info->cook_state), info->warnings ? " (with warnings)" : "", info->error ? "\n" : "",
                 info->error ? info->error : "");
        igSetTooltip("%s", ed->tooltip);
    }
    igPopID();
    return dbl;
}

/* Equal paths, either separator. */
static bool same_path(const char *a, const char *b) {
    for (;; a++, b++) {
        char x = *a == '\\' ? '/' : *a, y = *b == '\\' ? '/' : *b;
        if (x != y) return false;
        if (!x) return true;
    }
}

/* The library id of the spline or timeline document read from abs. */
static uint64_t anim_doc_of(KlyEditor *ed, const char *abs, bool spline) {
    EdAnim *a = ed_anim(ed);
    if (!a) return 0;
    if (spline) {
        kly_vec_foreach(EdSplineDoc, d, &a->spl.docs) if (d->path && same_path(d->path, abs)) return d->guid;
    } else {
        kly_vec_foreach(EdTimelineDoc, d, &a->tl.docs) if (d->path && same_path(d->path, abs)) return d->guid;
    }
    return 0;
}

static bool ext_is(KlyStr ext, const char *a) { return kly_str_eq_c(ext, a); }

bool ed_open_project_file(KlyEditor *ed, const char *rel) {
    if (!ed->project || !rel || !rel[0]) return false;
    KlyStr ext = kly_path_extension(kly_str(rel));
    const char *in_assets = strncmp(rel, "assets/", 7) == 0 ? rel + 7 : NULL;
    KlyAssetDb *db = kly_editor_assets(ed);
    uint64_t guid = in_assets && db ? kly_assets_find(db, in_assets) : 0;
    KlyStrBuf abs = { 0 };
    kly_path_join(&abs, ed->root, rel);
    bool ok = false;
    const char *panel = NULL;
    if (ext_is(ext, KLY_PREFAB_EXTENSION) && guid) {
        ok = kly_editor_open_prefab(ed, guid);
        panel = "Inspector";
    } else if (ext_is(ext, "kui") || ext_is(ext, "kstyle") || ext_is(ext, "kstrings")) {
        ok = kly_editor_ui_open_file(ed, rel);
        panel = "UI Layout"; /* also when it was open already */
    } else if (ext_is(ext, "kfx") && in_assets) {
        ok = kly_editor_open_effect(ed, 0, in_assets);
        panel = "Effects";
    } else if (ext_is(ext, "kspline")) {
        uint64_t id = anim_doc_of(ed, kly_sb_cstr(&abs), true);
        ok = id && kly_editor_spline_open(ed, id);
        panel = "Splines";
    } else if (ext_is(ext, "ktimeline")) {
        uint64_t id = anim_doc_of(ed, kly_sb_cstr(&abs), false);
        ok = id && kly_editor_timeline_open(ed, id);
        panel = "Timeline";
    } else if (ext_is(ext, "kanim")) {
        /* a clip: opened in the Animation panel and the Dope Sheet, on the
         * selected entity (an override layer opens the clip it edits) */
        EdAnim *an = ed_anim(ed);
        uint64_t id = 0;
        if (an) kly_vec_foreach(EdAnimDoc, d, &an->docs) if (d->path && same_path(d->path, kly_sb_cstr(&abs))) id = d->id;
        ok = id && kly_editor_anim_open_clip(ed, id);
        if (ok) kly_editor_show_panel(ed, "Animation", true);
        panel = "Dope Sheet";
    } else if (ext_is(ext, "kmat") && guid) {
        ok = kly_editor_material_open(ed, guid);
        panel = "Material";
    } else if (ext_is(ext, "kgraph") && in_assets) {
        if (ed_shader_is_shader_file(ed, in_assets)) {
            ok = kly_editor_shader_graph_open(ed, in_assets);
            panel = "Shader Graph";
        } else {
            ok = kly_editor_anim_graph_open(ed, in_assets);
            panel = "Graph";
        }
    } else if (ext_is(ext, "ktiles")) {
        for (uint32_t i = 0; i < ed_build_tileset_count(ed) && !ok; i++) {
            const char *trel = NULL;
            const KlyTileset *ts = ed_build_tileset_at(ed, i, &trel);
            if (ts && ts->name && trel && same_path(trel, rel)) ok = kly_editor_open_tileset(ed, ts->name);
        }
        panel = "Tileset";
    } else if (ext_is(ext, "kchar") && guid) {
        ok = kly_editor_character_open(ed, guid);
        panel = "Character";
    } else if (ext_is(ext, "c") || ext_is(ext, "h")) {
        ok = kly_editor_open_source(ed, rel, 0); /* the Code panel */
    } else if (kly_editor_open_asset(ed, kly_sb_cstr(&abs))) {
        ok = true; /* an extension's editor */
    } else if (guid && db) {
        KlyAssetInfo info;
        bool model = kly_assets_info(db, guid, &info) && info.type == KLY_ASSET_MODEL;
        ed_toast(ed, model ? "Drag %s onto the viewport to place it" : "No editor is registered for %s", base_name(rel));
        kly_sb_free(&abs);
        return false;
    }
    if (ok && panel) kly_editor_show_panel(ed, panel, true);
    if (!ok) ed_toast(ed, "Could not open %s", rel);
    kly_sb_free(&abs);
    return ok;
}

static void open_asset(KlyEditor *ed, const KlyAssetInfo *info) {
    char rel[600];
    snprintf(rel, sizeof rel, "assets/%s", info->path);
    ed_open_project_file(ed, rel);
}

/* ui/ and tilesets/ files (project-relative), for their tiles. */
static void list_project_files(KlyEditor *ed, KlyPathList *out) {
    static const char *const dirs[] = { "ui", "ui/strings", "tilesets" };
    for (uint32_t d = 0; d < KLY_ARRAY_COUNT(dirs); d++) {
        KlyStrBuf dir = { 0 };
        kly_path_join(&dir, ed->root, dirs[d]);
        KlyPathList names = { 0 };
        if (kly_fs_list(kly_sb_cstr(&dir), &names)) {
            kly_vec_foreach(char *, n, &names) {
                KlyStr x = kly_path_extension(kly_str(*n));
                if ((*n)[0] == '.' || !(ext_is(x, "kui") || ext_is(x, "kstyle") || ext_is(x, "kstrings") || ext_is(x, "ktiles"))) continue;
                char rel[300];
                snprintf(rel, sizeof rel, "%s/%s", dirs[d], *n);
                kly_vec_push(out, kly_strdup(rel));
            }
        }
        kly_fs_list_free(&names);
        kly_sb_free(&dir);
    }
}

/* A character part or wear source (ed_charsrc.c): what it compiled to, or
 * why it didn't. */
static void charsrc_details(EdAssets *a, const KlyAssetInfo *info) {
    EdCharSrcStatus st;
    if (!ed_charsrc_status(a->charsrc, info->path, &st)) return;
    const char *what = st.wear ? "wear" : "part";
    if (st.compiling) kui_text_accent(KUI_ICON_ROTATE " Compiling the character %s%s%s%s...", what, st.id[0] ? " \"" : "", st.id,
                                      st.id[0] ? "\"" : "");
    if (st.compiling) ed_kui_anchor("asset.charsrc_compiling");
    if (st.compiling && st.has_output) kui_text_dim("The last good compile is in use meanwhile.");
    else if (st.compiled) kui_text_dim("Character %s \"%s\": compiled into the Character panel's %s.", what, st.id, st.wear ? "Wear" : "Parts");
    else if (!st.error) kui_text_dim("Character %s source: not compiled yet.", what);
    ed_kui_anchor("asset.charsrc");
    if (st.error) {
        kui_text_error(KUI_ICON_ERROR " This character %s doesn't compile.%s", what,
                       st.has_output ? " The last good compile stays in use." : "");
        igPushTextWrapPos(0);
        kui_text_dim("%s", st.error);
        igPopTextWrapPos();
        ed_kui_anchor("asset.charsrc_error");
    }
    if (st.note) {
        igPushTextWrapPos(0);
        kui_text_accent(KUI_ICON_WARNING " %s", st.note);
        igPopTextWrapPos();
    }
}

static void details(KlyEditor *ed) {
    EdAssets *a = ed->assets;
    KlyAssetInfo info;
    if (!a->selected || !kly_assets_info(a->db, a->selected, &info)) return;
    igSeparator();
    if (a->rename_for != info.ref) {
        snprintf(a->rename, sizeof a->rename, "%s", info.path);
        a->rename_for = info.ref;
    }
    if (kui_props_begin("asset")) {
        kui_prop_id("GUID", info.ref);
        kui_prop_readonly("Type", "%s", type_label(info.type));
        kui_prop_readonly("Cook", "%s%s", state_label(info.cook_state), info.warnings ? " (with warnings)" : "");
        ed_kui_anchor("asset.cook_state");
        if (info.cook_key) kui_prop_readonly("Cooked", "%016llx", (unsigned long long)info.cook_key);
        kui_prop_text("Path", a->rename, sizeof a->rename);
        ed_kui_anchor("asset.path");
        kui_props_end();
    }
    if (info.cook_state == KLY_COOK_FAILED) {
        kui_text_error(KUI_ICON_ERROR " The importer rejected this file. The last good cook stays in use.");
        igPushTextWrapPos(0);
        kui_text_dim("%s", info.error ? info.error : "No details.");
        igPopTextWrapPos();
        ed_kui_anchor("asset.cook_error");
    }
    if (info.warnings) kui_text_accent(KUI_ICON_WARNING " %u importer warning(s) in the last cook", info.warnings);
    charsrc_details(a, &info);
    if (kui_button(KUI_ICON_TAG " Rename / Move")) {
        char to[256];
        snprintf(to, sizeof to, "%s", a->rename);
        kly_editor_asset_move(ed, info.ref, to);
        a->rename_for = 0;
    }
    kui_tooltip("Moves the file with its .kmeta sidecar, so its GUID and every reference to it are kept (a .gltf takes "
                "the buffers and images it names along). Undo moves it back.");
    igSameLine(0, -1);
    if (kui_button(KUI_ICON_REDO " Reimport")) a->reimport_ask = info.ref;
    ed_kui_anchor("asset.reimport");
    kui_tooltip("Reads the file and its settings again and cooks it if they changed. Not an undo step.");
    igSameLine(0, -1);
    if (kui_button(KUI_ICON_FOLDER_OPEN " Open")) open_asset(ed, &info);
    if (a->reimport_ask == info.ref) {
        kui_text_accent(KUI_ICON_WARNING " Cook %s again from its file? This can't be undone; if the cook fails, the "
                        "last good cook stays in use.", base_name(info.path));
        if (kui_button(KUI_ICON_REDO " Reimport now")) {
            kly_editor_asset_reimport(ed, info.ref);
            a->reimport_ask = 0;
        }
        ed_kui_anchor("asset.reimport_confirm");
        igSameLine(0, -1);
        if (kui_button("Cancel##reimport")) a->reimport_ask = 0;
    }
    if (a->status[0]) kui_text_dim("%s", a->status);
}

typedef KlyVec(char *) NameVec;

void ed_asset_browser_panel(KlyEditor *ed, void *user) {
    (void)user;
    EdAssets *a = ed->assets;
    if (!ed->project || !a || !a->db) {
        kui_text_dim("No asset database.");
        return;
    }
    /* toolbar: search, type filter, cook summary */
    igSetNextItemWidth(180);
    igInputTextWithHint("##assetsearch", KUI_ICON_SEARCH " Search assets", a->search, sizeof a->search, 0, NULL, NULL);
    ed_kui_anchor("assets.search");
    igSameLine(0, 8);
    static const char *filters[FILTER_COUNT] = { "All types", "Models", "Images", "Audio", "Other" };
    igSetNextItemWidth(110);
    if (igBeginCombo("##assetfilter", filters[a->filter], 0)) {
        for (int i = 0; i < FILTER_COUNT; i++) {
            if (igSelectable_Bool(filters[i], a->filter == i, 0, ed_v2(0, 0))) a->filter = i;
            ed_kui_anchor(filters[i]);
        }
        igEndCombo();
    }
    ed_kui_anchor("assets.filter");
    igSameLine(0, 8);
    if (kui_button(KUI_ICON_CODE " New Script")) kly_editor_new_script_dialog(ed, false);
    ed_kui_anchor("assets.new_script");
    kui_tooltip("A script (scripts/<Name>.c, a component to add to entities) or a header for scripts to share");
    uint32_t n = kly_assets_count(a->db), cooked = 0, failed = 0, queued = 0;
    for (uint32_t i = 0; i < n; i++) {
        KlyAssetInfo info;
        if (!kly_assets_at(a->db, i, &info)) continue;
        cooked += info.cook_state == KLY_COOK_READY;
        failed += info.cook_state == KLY_COOK_FAILED;
        queued += info.cook_state == KLY_COOK_QUEUED;
    }
    igSameLine(0, 12);
    kui_text_dim("%u assets, %u cooked", n, cooked);
    if (queued) {
        igSameLine(0, 8);
        kui_text_accent("%u cooking", queued);
    }
    if (failed) {
        igSameLine(0, 8);
        kui_text_error(KUI_ICON_ERROR " %u failed", failed);
    }
    ed_kui_anchor("assets.summary");
    /* breadcrumb */
    bool searching = a->search[0] != 0;
    if (!searching) {
        if (igSmallButton(KUI_ICON_FOLDER " assets")) a->folder[0] = 0;
        ed_kui_anchor("assets.root");
        const char *f = a->folder;
        while (*f) {
            const char *slash = strchr(f, '/');
            size_t len = slash ? (size_t)(slash - f) : strlen(f);
            igSameLine(0, 4);
            igTextDisabled(KUI_ICON_CHEVRON);
            igSameLine(0, 4);
            char part[128];
            snprintf(part, sizeof part, "%.*s", (int)len, f);
            size_t upto = (size_t)(f - a->folder) + len;
            igPushID_Int((int)upto);
            if (igSmallButton(part)) {
                a->folder[upto] = 0;
                igPopID();
                break;
            }
            igPopID();
            f += len + (slash ? 1 : 0);
        }
    }
    /* grid */
    ImVec2 avail = igGetContentRegionAvail();
    float details_h = a->selected ? igGetFrameHeightWithSpacing() * 7.5f : 0.0f;
    igBeginChild_Str("##assetgrid", ed_v2(0, KLY_MAX(avail.y - details_h, 80.0f)), 0, 0);
    const float tile = 72.0f * ed->scale, gap = 8.0f;
    float width = igGetContentRegionAvail().x;
    int cols = KLY_MAX((int)((width + gap) / (tile + gap)), 1);
    int col = 0;
#define NEXT_CELL()                     \
    do {                                \
        if (++col < cols) igSameLine(0, gap); \
        else col = 0;                   \
    } while (0)
    size_t flen = strlen(a->folder);
    /* sub-folders (paths are sorted, so each appears as one run) */
    if (!searching) {
        char last[128] = "";
        const EdTheme *th = ed->light ? &ed->theme_light : &ed->theme_dark;
        for (uint32_t i = 0; i < n; i++) {
            KlyAssetInfo info;
            if (!kly_assets_at(a->db, i, &info)) continue;
            const char *rest = info.path;
            if (flen) {
                if (strncmp(info.path, a->folder, flen) != 0 || info.path[flen] != '/') continue;
                rest = info.path + flen + 1;
            }
            const char *slash = strchr(rest, '/');
            if (!slash) continue;
            char sub[128];
            snprintf(sub, sizeof sub, "%.*s", (int)(slash - rest), rest);
            if (strcmp(sub, last) == 0) continue;
            snprintf(last, sizeof last, "%s", sub);
            igPushID_Str(sub);
            ImVec2 p = igGetCursorScreenPos();
            float text_h = igGetTextLineHeight();
            igInvisibleButton("folder", ed_v2(tile, tile + text_h + 4), 0);
            bool open = igIsItemHovered(0) && igIsMouseDoubleClicked_Nil(0);
            char an[200];
            snprintf(an, sizeof an, "assets.folder.%s", sub);
            ed_kui_anchor(an);
            ImDrawList *dl = igGetWindowDrawList();
            ImDrawList_AddRectFilled(dl, p, ed_v2(p.x + tile, p.y + tile), ed_rgba(th->colors[ED_COL_PANEL_ALT]), 4, 0);
            ImVec2 ts = igCalcTextSize(KUI_ICON_FOLDER, NULL, false, -1);
            ImDrawList_AddText_Vec2(dl, ed_v2(p.x + (tile - ts.x) * 0.5f, p.y + (tile - ts.y) * 0.5f),
                                    ed_rgba(th->colors[ED_COL_ACCENT]), KUI_ICON_FOLDER, NULL);
            ImVec2 ns = igCalcTextSize(sub, NULL, false, -1);
            ImDrawList_AddText_Vec2(dl, ed_v2(p.x + KLY_MAX((tile - ns.x) * 0.5f, 0.0f), p.y + tile + 2),
                                    ed_rgba(th->colors[ED_COL_TEXT]), sub, NULL);
            igPopID();
            if (open) {
                size_t l = strlen(a->folder);
                snprintf(a->folder + l, sizeof a->folder - l, "%s%s", l ? "/" : "", sub);
                igEndChild();
                return;
            }
            NEXT_CELL();
        }
    }
    /* assets */
    uint32_t shown = 0;
    for (uint32_t i = 0; i < n; i++) {
        KlyAssetInfo info;
        if (!kly_assets_at(a->db, i, &info) || !passes_filter(a->filter, &info)) continue;
        if (searching) {
            if (!contains_nocase(info.path, a->search)) continue;
        } else {
            const char *rest = info.path;
            if (flen) {
                if (strncmp(info.path, a->folder, flen) != 0 || info.path[flen] != '/') continue;
                rest = info.path + flen + 1;
            }
            if (strchr(rest, '/')) continue;
        }
        shown++;
        if (asset_tile(ed, &info, tile, a->selected == info.ref)) open_asset(ed, &info);
        NEXT_CELL();
    }
    /* the project's scripts, at the top level */
    if (a->scripts_poll++ % 60 == 0) {
        kly_fs_list_free(&a->scripts);
        kly_editor_scripts(ed, &a->scripts);
        if (a->scripts.len) qsort(a->scripts.data, a->scripts.len, sizeof *a->scripts.data, cmp_name);
        kly_fs_list_free(&a->files);
        list_project_files(ed, &a->files);
        if (a->files.len) qsort(a->files.data, a->files.len, sizeof *a->files.data, cmp_name);
    }
    if ((!a->folder[0] && a->filter == FILTER_ALL) || searching)
        kly_vec_foreach(char *, f, &a->scripts) {
            if (searching && !contains_nocase(*f, a->search)) continue;
            script_tile(ed, *f, tile);
            shown++;
            NEXT_CELL();
        }
    /* the UI layouts and tilesets (ui/, tilesets/), at the top level too */
    if ((!a->folder[0] && a->filter == FILTER_ALL) || searching)
        kly_vec_foreach(char *, f, &a->files) {
            if (searching && !contains_nocase(*f, a->search)) continue;
            bool tiles = ext_is(kly_path_extension(kly_str(*f)), "ktiles");
            file_tile(ed, *f, tiles ? KUI_ICON_GRID : KUI_ICON_LAYOUT, tiles ? "Tileset" : "UI layout", tile);
            shown++;
            NEXT_CELL();
        }
#undef NEXT_CELL
    if (!shown && col == 0) kui_text_dim(searching ? "No assets match." : "No assets here. Put source files under assets/.");
    igEndChild();
    /* a tile's menu, after the grid (deleting changes the list it walks) */
    if (a->open_request) {
        KlyAssetInfo oi;
        if (kly_assets_info(a->db, a->open_request, &oi)) open_asset(ed, &oi);
        a->open_request = 0;
    }
    if (a->delete_request) {
        kly_editor_asset_delete(ed, a->delete_request);
        a->delete_request = 0;
    }
    details(ed);
}
