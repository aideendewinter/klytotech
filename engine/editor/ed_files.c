/* Klytotech editor — project files: what the editor last read or wrote,
 * what it hasn't saved, and what changed on disk behind its back.
 *
 * The ledger. For every project file of a kind the editor reads or writes
 * (zones, worlds, links, the project, clips, timelines, graphs, terrain
 * tiles, materials, C sources ...; never sidecars or cooked data) it keeps the content
 * hash and mtime of the file as the editor last saw it: when the project
 * opened, when the editor wrote it, or when it adopted a change. For the
 * files the editor itself serializes (project.kproj, links.klinks, every
 * .kworld and every loaded zone) it also keeps the hash of its own
 * serialization at that moment ("gen").
 *
 * Unsaved changes. A serialized file is unsaved when the editor's
 * serialization now hashes differently from its gen (or a zone is flagged
 * dirty by an edit); documents (clips, timelines, the open graph, rigs,
 * terrain tiles) report their own dirty state. Save writes only those,
 * and a write whose bytes equal the file on disk is skipped.
 *
 * External changes. The ledger is compared with the disk every second
 * (and whenever the window gets focus back, and before every save). A file
 * that changed while the editor has no unsaved changes to it is reloaded
 * (a zone in place, a document in place, project files by reopening the
 * project); when both changed the change becomes a conflict, shown as a
 * prompt: reload (discard the editor's changes), keep mine (the next save
 * writes the editor's version over it), or show both side by side. Until
 * it is resolved the editor never writes that file. */
#include "ed_internal.h"
#include "kly/ecs.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/world.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct FileRec {
    char *rel;
    uint64_t mtime;
    uint64_t hash;         /* disk content as last synced; 0 = missing */
    uint64_t gen;          /* the editor's serialization then; 0 = none (unsaved) */
    bool exists;
} FileRec;

struct EdFiles {
    KlyVec(FileRec) recs;
    KlyMap by_path;        /* hash(rel) -> index + 1 */
    KlyVec(EdConflict) conflicts;
    uint64_t next_poll;    /* frame of the next scheduled poll */
    bool reload_project;   /* a clean project reload is due at the end of this poll */
    EdFilesStats stats;
    /* Show both */
    char *both_disk, *both_mine;
};

static const char *const k_watched[] = { "kproj", "klinks", "kworld", "kzone", "kanim", "ktimeline", "kgraph", "kterr",
                                         "kmat",  "kchar",  "kspline", "kfx",  "kui",   "kstyle",    "ktiles", "kdl",
                                         "c",     "h" };

static bool watched(KlyStr name) {
    if (kly_str_eq_c(name, "settings.default")) return true; /* Default player settings */
    KlyStr ext = kly_path_extension(name);
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(k_watched); i++)
        if (kly_str_eq_c(ext, k_watched[i])) return true;
    return false;
}

static bool skip_dir(const char *name) {
    return name[0] == '.' || !strcmp(name, "zig-out") || !strcmp(name, "zig-cache") || !strcmp(name, "build") ||
           !strcmp(name, "node_modules");
}

static void abs_path(const KlyEditor *ed, const char *rel, KlyStrBuf *out) {
    kly_sb_clear(out);
    kly_path_join(out, ed->root, rel);
}

/* Paths reach the editor in either separator style (Windows: a root from
 * %TEMP% or a dialog has backslashes, the code panel's paths forward
 * slashes): '/' and '\\' are the same separator here, a run of them is one,
 * and on Windows letters match in either case. */
static bool is_sep(char c) { return c == '/' || c == '\\'; }

static bool same_char(char a, char b) {
#if defined(_WIN32)
    return tolower((unsigned char)a) == tolower((unsigned char)b);
#else
    return a == b;
#endif
}

const char *ed_files_rel(const KlyEditor *ed, const char *abs) {
    const char *r = ed->root, *a = abs;
    if (!*r) return abs;
    bool sep = false; /* the root's last character was a separator */
    while (*r) {
        if (is_sep(*r)) {
            if (!is_sep(*a)) return abs;
            while (is_sep(*r)) r++;
            while (is_sep(*a)) a++;
            sep = true;
            continue;
        }
        if (!same_char(*r, *a)) return abs;
        r++, a++;
        sep = false;
    }
    if (!sep) {
        if (!is_sep(*a)) return abs;
        while (is_sep(*a)) a++;
    }
    return *a ? a : abs;
}

const char *ed_files_key(const KlyEditor *ed, const char *abs, char *out, size_t cap) {
    const char *rel = ed_files_rel(ed, abs);
    size_t n = 0;
    for (size_t i = 0; rel[i] && n + 1 < cap; i++) {
        char c = is_sep(rel[i]) ? '/' : rel[i];
        if (c == '/' && n > 1 && out[n - 1] == '/') continue;
        out[n++] = c;
    }
    out[n] = 0;
    return out;
}

static FileRec *rec_find(EdFiles *f, const char *rel) {
    uint64_t i = kly_map_get_or(&f->by_path, kly_hash_cstr(rel), 0);
    return i ? &f->recs.data[i - 1] : NULL;
}

static FileRec *rec_get(EdFiles *f, const char *rel) {
    FileRec *r = rec_find(f, rel);
    if (r) return r;
    kly_vec_push(&f->recs, (FileRec){ .rel = kly_strdup(rel) });
    kly_map_set(&f->by_path, kly_hash_cstr(rel), f->recs.len);
    return &kly_vec_last(&f->recs);
}

static uint64_t hash_bytes(const void *p, size_t n) { return kly_hash_bytes(p, n, 0x6b6c7966696c65ull) | 1u; }

/* Current disk state of a file: content hash (0 = missing) and mtime. */
static uint64_t disk_hash(const KlyEditor *ed, const char *rel, uint64_t *mtime, char **text, size_t *len) {
    KlyStrBuf p = { 0 };
    abs_path(ed, rel, &p);
    size_t n = 0;
    char *t = kly_fs_read(kly_sb_cstr(&p), &n);
    if (mtime) *mtime = t ? kly_fs_mtime(kly_sb_cstr(&p)) : 0;
    kly_sb_free(&p);
    uint64_t h = t ? hash_bytes(t, n) : 0;
    if (text) {
        *text = t;
        if (len) *len = n;
    } else {
        kly_free(t);
    }
    return h;
}

static void sync_rec(KlyEditor *ed, FileRec *r) {
    r->hash = disk_hash(ed, r->rel, &r->mtime, NULL, NULL);
    r->exists = r->hash != 0;
}

void ed_files_synced(KlyEditor *ed, const char *abs) {
    if (!ed->files) return;
    char key[ED_FILES_KEY];
    sync_rec(ed, rec_get(ed->files, ed_files_key(ed, abs, key, sizeof key)));
}

void ed_files_set_gen(KlyEditor *ed, const char *abs, uint64_t gen) {
    char key[ED_FILES_KEY];
    if (ed->files) rec_get(ed->files, ed_files_key(ed, abs, key, sizeof key))->gen = gen;
}

uint64_t ed_files_gen(KlyEditor *ed, const char *abs) {
    char key[ED_FILES_KEY];
    FileRec *r = ed->files ? rec_find(ed->files, ed_files_key(ed, abs, key, sizeof key)) : NULL;
    return r ? r->gen : 0;
}

uint64_t ed_files_text_hash(const KlyStrBuf *text) { return hash_bytes(text->data ? text->data : "", text->len); }

/* ---- the editor's own serializations ---- */

typedef enum GenKind { GEN_NONE, GEN_PROJECT, GEN_LINKS, GEN_INPUT, GEN_SETTINGS, GEN_WORLD, GEN_ZONE } GenKind;

/* What a project-relative path is to the editor. */
static GenKind classify(KlyEditor *ed, const char *rel, KlyWorld **world, KlyZoneKey *zone) {
    if (!strcmp(rel, "project.kproj")) return GEN_PROJECT;
    if (!strcmp(rel, "links.klinks")) return GEN_LINKS;
    if (!strcmp(rel, "input.kdl")) return GEN_INPUT;
    if (!strcmp(rel, "settings.default")) return GEN_SETTINGS;
    if (strncmp(rel, "worlds/", 7) != 0 || !ed->project) return GEN_NONE;
    const char *wk = rel + 7, *slash = strchr(wk, '/');
    if (!slash) return GEN_NONE;
    char key[64];
    snprintf(key, sizeof key, "%.*s", (int)(slash - wk), wk);
    KlyWorld *w = kly_project_world(ed->project, key);
    if (!w) return GEN_NONE;
    if (world) *world = w;
    const char *rest = slash + 1;
    size_t kl = strlen(key);
    if (!strncmp(rest, key, kl) && !strcmp(rest + kl, ".kworld")) return GEN_WORLD;
    if (strncmp(rest, "zones/", 6) != 0) return GEN_NONE;
    KlyStr id = kly_path_stem(kly_str(rest + 6));
    KlyIVec3 anchor;
    if (!kly_str_eq_c(kly_path_extension(kly_str(rest)), "kzone") || !kly_zone_id_parse(id, &anchor)) return GEN_NONE;
    if (zone) {
        KlyZoneKey k = kly_world_zone_at_cell(w, anchor);
        *zone = k && kly_iv3_eq(kly_world_zone_anchor(w, k), anchor) ? k : 0;
    }
    return GEN_ZONE;
}

/* The editor's serialization of a file it writes; false if it has none
 * (a zone that isn't loaded). */
static bool gen_text(KlyEditor *ed, const char *rel, KlyStrBuf *out) {
    kly_sb_clear(out);
    KlyWorld *w = NULL;
    KlyZoneKey z = 0;
    switch (classify(ed, rel, &w, &z)) {
    case GEN_PROJECT: kly_project_write_kproj(ed->project, out); return true;
    case GEN_LINKS: kly_project_write_links(ed->project, out); return true;
    case GEN_INPUT: return ed_input_text(ed, out); /* none: the runtime's built-in map */
    case GEN_SETTINGS: return ed_player_settings_text(ed, out); /* none: the engine's defaults */
    case GEN_WORLD: kly_world_write_kworld(w, out); return true;
    case GEN_ZONE: {
        EdResident *r = z ? ed_zones_find(ed, z) : NULL;
        return r && r->loaded && kly_zone_write(w, z, out);
    }
    default: return false;
    }
}

static void project_file_rels(KlyEditor *ed, KlyVec(char *) *out) {
    kly_vec_push(out, kly_strdup("project.kproj"));
    kly_vec_push(out, kly_strdup("links.klinks"));
    kly_vec_push(out, kly_strdup("input.kdl"));
    kly_vec_push(out, kly_strdup("settings.default"));
    for (uint32_t i = 0; i < kly_project_world_count(ed->project); i++) {
        KlyStrBuf p = { 0 };
        kly_project_world_path(kly_project_world_at(ed->project, i), "", &p);
        kly_vec_push(out, kly_strdup(kly_sb_cstr(&p) + 1)); /* "/worlds/..." */
        kly_sb_free(&p);
    }
}

static void free_rels(KlyVec(char *) *v) {
    kly_vec_foreach(char *, s, v) kly_free(*s);
    kly_vec_free(v);
}

/* ---- open / close ---- */

static void scan(KlyEditor *ed, const char *dir, const char *rel, int depth, void (*fn)(KlyEditor *, const char *, void *),
                 void *user) {
    KlyPathList list = { 0 };
    if (depth > 12 || !kly_fs_list(dir, &list)) return;
    kly_vec_foreach(char *, n, &list) {
        KlyStrBuf full = { 0 }, r = { 0 };
        kly_path_join(&full, dir, *n);
        if (rel[0]) kly_path_join(&r, rel, *n);
        else kly_sb_append_c(&r, *n);
        if (kly_fs_is_dir(kly_sb_cstr(&full))) {
            if (!skip_dir(*n)) scan(ed, kly_sb_cstr(&full), kly_sb_cstr(&r), depth + 1, fn, user);
        } else if (watched(kly_str(*n))) {
            fn(ed, kly_sb_cstr(&r), user);
        }
        kly_sb_free(&full);
        kly_sb_free(&r);
    }
    kly_fs_list_free(&list);
}

static void baseline_one(KlyEditor *ed, const char *rel, void *user) {
    (void)user;
    sync_rec(ed, rec_get(ed->files, rel));
}

void ed_files_open(KlyEditor *ed) {
    ed_files_close(ed);
    ed->files = KLY_NEW(EdFiles);
    scan(ed, ed->root, "", 0, baseline_one, NULL);
    ed_files_regen_project(ed);
    ed->files->next_poll = ed->frame_index + 60;
}

static void world_rel(KlyWorld *w, KlyStrBuf *out) {
    kly_sb_clear(out);
    kly_project_world_path(w, "", out);
}

bool ed_files_world_clean(KlyEditor *ed, KlyWorld *w) {
    if (!ed->files) return false;
    KlyStrBuf rel = { 0 }, t = { 0 };
    world_rel(w, &rel);
    FileRec *r = rec_find(ed->files, kly_sb_cstr(&rel) + 1);
    bool clean = false;
    if (r) {
        kly_world_write_kworld(w, &t);
        clean = r->gen == ed_files_text_hash(&t);
    }
    kly_sb_free(&rel);
    kly_sb_free(&t);
    return clean;
}

void ed_files_world_rebase(KlyEditor *ed, KlyWorld *w) {
    if (!ed->files) return;
    KlyStrBuf rel = { 0 }, t = { 0 };
    world_rel(w, &rel);
    kly_world_write_kworld(w, &t);
    rec_get(ed->files, kly_sb_cstr(&rel) + 1)->gen = ed_files_text_hash(&t);
    kly_sb_free(&rel);
    kly_sb_free(&t);
}

void ed_files_regen_project(KlyEditor *ed) {
    if (!ed->files || !ed->project) return;
    ed_terrain_apply_settings(ed);
    KlyVec(char *) rels = { 0 };
    project_file_rels(ed, (void *)&rels);
    KlyStrBuf t = { 0 };
    kly_vec_foreach(char *, rel, &rels) {
        if (gen_text(ed, *rel, &t)) rec_get(ed->files, *rel)->gen = ed_files_text_hash(&t);
    }
    kly_sb_free(&t);
    free_rels((void *)&rels);
}

static void conflicts_clear(EdFiles *f) {
    kly_vec_foreach(EdConflict, c, &f->conflicts) kly_free(c->rel);
    kly_vec_clear(&f->conflicts);
    kly_free(f->both_disk);
    kly_free(f->both_mine);
    f->both_disk = f->both_mine = NULL;
}

void ed_files_close(KlyEditor *ed) {
    EdFiles *f = ed->files;
    if (!f) return;
    kly_vec_foreach(FileRec, r, &f->recs) kly_free(r->rel);
    kly_vec_free(&f->recs);
    kly_map_free(&f->by_path);
    conflicts_clear(f);
    kly_vec_free(&f->conflicts);
    kly_free(f);
    ed->files = NULL;
}

/* ---- writing ---- */

static bool is_conflicted(EdFiles *f, const char *rel) {
    kly_vec_foreach(EdConflict, c, &f->conflicts) if (!strcmp(c->rel, rel)) return true;
    return false;
}

bool ed_files_blocked(KlyEditor *ed, const char *abs) {
    char key[ED_FILES_KEY];
    return ed->files && is_conflicted(ed->files, ed_files_key(ed, abs, key, sizeof key));
}

bool ed_files_blocked_ext(KlyEditor *ed, const char *ext) {
    if (!ed->files) return false;
    kly_vec_foreach(EdConflict, c, &ed->files->conflicts) if (kly_str_eq_c(kly_path_extension(kly_str(c->rel)), ext)) return true;
    return false;
}

static void add_conflict(KlyEditor *ed, const char *rel, EdConflictKind kind, bool dirty, KlyZoneKey zone);

bool ed_files_may_write(KlyEditor *ed, const char *abs) {
    EdFiles *f = ed->files;
    if (!f) return true;
    char key[ED_FILES_KEY];
    const char *rel = ed_files_key(ed, abs, key, sizeof key);
    if (is_conflicted(f, rel)) return false;
    FileRec *r = rec_find(f, rel);
    uint64_t now = disk_hash(ed, rel, NULL, NULL, NULL);
    uint64_t was = r ? r->hash : 0;
    if (now == was || !watched(kly_str(rel))) return true;
    /* Changed on disk since the editor last synced it, and it is about to
     * write its own version: the user decides. */
    KlyWorld *w = NULL;
    KlyZoneKey z = 0;
    GenKind g = classify(ed, rel, &w, &z);
    add_conflict(ed, rel, g == GEN_ZONE ? ED_CONFLICT_ZONE : g != GEN_NONE ? ED_CONFLICT_PROJECT : ED_CONFLICT_DOC, true, z);
    return false;
}

bool ed_files_write(KlyEditor *ed, const char *abs, const void *data, size_t len, bool *blocked) {
    if (blocked) *blocked = false;
    if (!ed_files_may_write(ed, abs)) {
        if (blocked) *blocked = true;
        kly_log_warn("editor: not writing %s: it changed on disk (resolve the prompt first)", ed_files_rel(ed, abs));
        return false;
    }
    size_t n = 0;
    char *cur = kly_fs_read(abs, &n);
    bool same = cur && n == len && memcmp(cur, data, len) == 0;
    kly_free(cur);
    bool ok = true;
    if (!same) {
        KlyStr dir = kly_path_dirname(kly_str(abs));
        char *d = kly_strndup(dir.ptr, dir.len);
        kly_fs_mkdirs(d);
        kly_free(d);
        ok = kly_fs_write(abs, data, len);
        if (ok && ed->files) ed->files->stats.writes++;
        if (!ok) kly_log_error("editor: cannot write %s", abs);
    }
    if (ok) ed_files_synced(ed, abs);
    return ok;
}

bool ed_files_save_project(KlyEditor *ed, uint32_t *written, uint32_t *blocked) {
    if (!ed->project) return false;
    ed_settings_flush_deleted(ed); /* deleted worlds' folders go to the trash */
    ed_terrain_apply_settings(ed); /* terrain settings live in the world files */
    KlyVec(char *) rels = { 0 };
    project_file_rels(ed, (void *)&rels);
    bool ok = true;
    KlyStrBuf t = { 0 }, p = { 0 };
    kly_vec_foreach(char *, rel, &rels) {
        if (!gen_text(ed, *rel, &t)) continue;
        uint64_t h = ed_files_text_hash(&t);
        FileRec *r = ed->files ? rec_find(ed->files, *rel) : NULL;
        if (r && r->gen == h && r->exists) continue; /* unchanged */
        abs_path(ed, *rel, &p);
        uint64_t before = ed->files ? ed->files->stats.writes : 0;
        bool b = false;
        if (ed_files_write(ed, kly_sb_cstr(&p), t.data ? t.data : "", t.len, &b)) {
            ed_files_set_gen(ed, kly_sb_cstr(&p), h);
            if (written && ed->files && ed->files->stats.writes != before) (*written)++;
        } else {
            ok = false;
            if (b && blocked) (*blocked)++;
        }
    }
    kly_sb_free(&t);
    kly_sb_free(&p);
    free_rels((void *)&rels);
    return ok;
}

/* ---- unsaved changes ---- */

static void add_name(KlyStrBuf *names, const char *fmt, const char *s) {
    if (!names) return;
    if (names->len) kly_sb_append_char(names, '\n');
    kly_sb_appendf(names, fmt, s);
}

bool ed_zone_unsaved(KlyEditor *ed, EdResident *r, bool deep) {
    if (!r->loaded) return false;
    if (r->dirty) return true;
    if (!deep || !ed->files) return false;
    KlyWorld *w = NULL;
    if (!kly_project_zone_resolve(ed->project, r->key, &w) || !w) return false;
    KlyStrBuf path = { 0 }, t = { 0 };
    kly_project_zone_path(w, r->anchor, ed->root, &path);
    bool unsaved = false;
    if (kly_zone_write(w, r->key, &t)) {
        char key[ED_FILES_KEY];
        FileRec *rec = rec_find(ed->files, ed_files_key(ed, kly_sb_cstr(&path), key, sizeof key));
        unsaved = !rec || rec->gen != ed_files_text_hash(&t);
    }
    kly_sb_free(&path);
    kly_sb_free(&t);
    return unsaved;
}

uint32_t ed_unsaved(KlyEditor *ed, KlyStrBuf *names, bool deep) {
    if (!ed->project) return 0;
    uint32_t n = 0;
    KlyStrBuf p = { 0 }, t = { 0 };
    kly_vec_foreach(EdResident, r, &ed->zones.resident) {
        if (!ed_zone_unsaved(ed, r, deep)) continue;
        KlyWorld *w = NULL;
        if (!kly_project_zone_resolve(ed->project, r->key, &w) || !w) continue;
        kly_sb_clear(&p);
        kly_project_zone_path(w, r->anchor, ed->root, &p);
        add_name(names, "%s", ed_files_rel(ed, kly_sb_cstr(&p)));
        n++;
    }
    if (ed->files) {
        ed_terrain_apply_settings(ed);
        KlyVec(char *) rels = { 0 };
        project_file_rels(ed, (void *)&rels);
        kly_vec_foreach(char *, rel, &rels) {
            if (!gen_text(ed, *rel, &t)) continue;
            FileRec *r = rec_find(ed->files, *rel);
            if (r && r->gen == ed_files_text_hash(&t) && r->exists) continue;
            add_name(names, "%s", *rel);
            n++;
        }
        free_rels((void *)&rels);
    }
    n += ed_terrain_unsaved(ed, names);
    n += ed_anim_unsaved(ed, names);
    n += ed_graph_view_unsaved(ed, names);
    n += ed_fx_unsaved(ed, names);
    n += ed_build_tilesets_unsaved(ed, names);
    n += ed_char_doc_unsaved(ed, names);
    n += ed_code_unsaved(ed, names);
    if (ed->settings) {
        n += ed_settings_deleted_count(ed, names);
    }
    kly_sb_free(&p);
    kly_sb_free(&t);
    return n;
}

/* ---- external changes ---- */

static void add_conflict(KlyEditor *ed, const char *rel, EdConflictKind kind, bool dirty, KlyZoneKey zone) {
    EdFiles *f = ed->files;
    if (is_conflicted(f, rel)) return;
    kly_vec_push(&f->conflicts, (EdConflict){ .rel = kly_strdup(rel), .kind = kind, .dirty = dirty, .zone = zone });
    f->stats.conflicts++;
    kly_log_warn("editor: %s changed on disk while the editor has %s", rel, dirty ? "unsaved changes to it" : "unsaved changes");
}

static void adopt(KlyEditor *ed, FileRec *r) { sync_rec(ed, r); }

/* One file that differs from the ledger. */
static void changed(KlyEditor *ed, FileRec *rec) {
    EdFiles *f = ed->files;
    if (is_conflicted(f, rec->rel)) return; /* waiting for the user */
    /* Reloads add ledger records (the vector moves): look it up by name. */
    char rel[512];
    snprintf(rel, sizeof rel, "%s", rec->rel);
    uint64_t gen = rec->gen;
    f->stats.changes++;
    KlyWorld *w = NULL;
    KlyZoneKey z = 0;
    GenKind g = classify(ed, rel, &w, &z);
    KlyStrBuf t = { 0 }, p = { 0 };
    abs_path(ed, rel, &p);
    if (g == GEN_ZONE) {
        EdResident *res = z ? ed_zones_find(ed, z) : NULL;
        if (!res || !res->loaded) {
            adopt(ed, rec_get(f, rel)); /* read fresh whenever it loads */
        } else {
            uint64_t now = disk_hash(ed, rel, NULL, NULL, NULL);
            bool same = gen_text(ed, rel, &t) && ed_files_text_hash(&t) == now;
            if (same) {
                adopt(ed, rec_get(f, rel)); /* the disk holds what the editor has */
            } else if (ed_zone_unsaved(ed, res, true)) {
                add_conflict(ed, rel, ED_CONFLICT_ZONE, true, z);
            } else {
                ed_zones_reload(ed, z);
                adopt(ed, rec_get(f, rel));
                f->stats.reloads++;
                ed_toast(ed, "Reloaded %s (changed on disk)", rel);
            }
        }
    } else if (g != GEN_NONE) {
        uint64_t now = disk_hash(ed, rel, NULL, NULL, NULL);
        bool have = gen_text(ed, rel, &t);
        if (have && ed_files_text_hash(&t) == now) {
            adopt(ed, rec_get(f, rel));
        } else if (have && ed_files_text_hash(&t) != gen) {
            add_conflict(ed, rel, ED_CONFLICT_PROJECT, true, 0);
        } else if (!ed_unsaved(ed, NULL, true)) {
            f->reload_project = true;
        } else {
            add_conflict(ed, rel, ED_CONFLICT_PROJECT, false, 0);
        }
    } else {
        bool dirty = false;
        if (ed_anim_holds(ed, kly_sb_cstr(&p), &dirty) || ed_graph_view_holds(ed, kly_sb_cstr(&p), &dirty) ||
            ed_char_doc_holds(ed, kly_sb_cstr(&p), &dirty) || ed_code_holds(ed, kly_sb_cstr(&p), &dirty)) {
            if (dirty) {
                add_conflict(ed, rel, ED_CONFLICT_DOC, true, 0);
            } else {
                bool ok = ed_anim_reload_file(ed, kly_sb_cstr(&p)) || ed_graph_view_reload(ed, kly_sb_cstr(&p)) ||
                          ed_char_doc_reload(ed, kly_sb_cstr(&p)) || ed_code_reload(ed, kly_sb_cstr(&p));
                adopt(ed, rec_get(f, rel));
                if (ok) {
                    f->stats.reloads++;
                    ed_toast(ed, "Reloaded %s (changed on disk)", rel);
                }
            }
        } else if (kly_str_eq_c(kly_path_extension(kly_str(rel)), "kterr") && ed_terrain_holds(ed)) {
            if (ed_terrain_unsaved(ed, NULL)) add_conflict(ed, rel, ED_CONFLICT_TERRAIN, true, 0);
            else if (!ed_unsaved(ed, NULL, true)) f->reload_project = true;
            else add_conflict(ed, rel, ED_CONFLICT_TERRAIN, false, 0);
        } else {
            adopt(ed, rec_get(f, rel)); /* not held: the asset database hot-reloads it */
        }
    }
    kly_sb_free(&t);
    kly_sb_free(&p);
}

typedef struct PollCtx {
    bool force;
    KlyVec(char *) found;
} PollCtx;

static void poll_one(KlyEditor *ed, const char *rel, void *user) {
    PollCtx *c = user;
    kly_vec_push(&c->found, kly_strdup(rel));
    (void)ed;
}

uint32_t ed_files_poll(KlyEditor *ed, bool force) {
    EdFiles *f = ed->files;
    if (!f || !ed->project) return 0;
    f->stats.polls++;
    uint32_t before = f->stats.changes;
    PollCtx c = { .force = force };
    scan(ed, ed->root, "", 0, poll_one, &c);
    /* Files that went away. */
    for (uint32_t i = 0; i < f->recs.len; i++) {
        FileRec *r = &f->recs.data[i];
        if (!r->exists) continue;
        bool seen = false;
        kly_vec_foreach(char *, s, &c.found) if (!strcmp(*s, r->rel)) seen = true;
        if (!seen) {
            KlyStrBuf p = { 0 };
            abs_path(ed, r->rel, &p);
            bool gone = !kly_fs_exists(kly_sb_cstr(&p));
            kly_sb_free(&p);
            if (gone) changed(ed, &f->recs.data[i]);
        }
    }
    kly_vec_foreach(char *, s, &c.found) {
        FileRec *r = rec_find(f, *s);
        if (!r) {
            uint32_t idx = f->recs.len;
            rec_get(f, *s);
            KlyStrBuf p = { 0 };
            abs_path(ed, *s, &p);
            bool held = ed_anim_holds(ed, kly_sb_cstr(&p), NULL) || ed_graph_view_holds(ed, kly_sb_cstr(&p), NULL) ||
                        ed_code_holds(ed, kly_sb_cstr(&p), NULL);
            kly_sb_free(&p);
            if (held) adopt(ed, &f->recs.data[idx]); /* a new file the editor holds: one it just made */
            else changed(ed, &f->recs.data[idx]);
            continue;
        }
        KlyStrBuf p = { 0 };
        abs_path(ed, *s, &p);
        uint64_t mt = kly_fs_mtime(kly_sb_cstr(&p));
        kly_sb_free(&p);
        if (!force && r->exists && mt == r->mtime) continue;
        if (disk_hash(ed, *s, NULL, NULL, NULL) != r->hash) changed(ed, rec_find(f, *s));
        else rec_find(f, *s)->mtime = mt;
    }
    free_rels((void *)&c.found);
    if (f->reload_project) {
        f->reload_project = false;
        f->stats.reloads++;
        ed_project_reload(ed);
        ed_toast(ed, "Reloaded the project (files changed on disk)");
        return 1;
    }
    return ed->files ? ed->files->stats.changes - before : 0;
}

void ed_files_adopt_all(KlyEditor *ed) {
    EdFiles *f = ed->files;
    if (!f) return;
    PollCtx c = { 0 };
    scan(ed, ed->root, "", 0, poll_one, &c);
    kly_vec_foreach(char *, s, &c.found) {
        if (is_conflicted(f, *s)) continue;
        FileRec *r = rec_get(f, *s);
        sync_rec(ed, r);
    }
    kly_vec_foreach(FileRec, r, &f->recs) {
        if (!r->exists || is_conflicted(f, r->rel)) continue;
        KlyStrBuf p = { 0 };
        abs_path(ed, r->rel, &p);
        if (!kly_fs_exists(kly_sb_cstr(&p))) r->exists = false, r->hash = 0;
        kly_sb_free(&p);
    }
    free_rels((void *)&c.found);
}

void ed_files_update(KlyEditor *ed) {
    EdFiles *f = ed->files;
    if (!f || ed->frame_index < f->next_poll) return;
    f->next_poll = ed->frame_index + 60;
    if (ed_play_running(ed)) return; /* the play child may be cooking into the project */
    ed_files_poll(ed, false);
}

void ed_files_poll_soon(KlyEditor *ed) {
    if (ed->files) ed->files->next_poll = ed->frame_index;
}

/* ---- conflicts ---- */

uint32_t ed_files_conflict_count(const KlyEditor *ed) { return ed->files ? ed->files->conflicts.len : 0; }

const EdConflict *ed_files_conflict(const KlyEditor *ed) {
    return ed->files && ed->files->conflicts.len ? &ed->files->conflicts.data[0] : NULL;
}

EdFilesStats ed_files_stats(const KlyEditor *ed) { return ed->files ? ed->files->stats : (EdFilesStats){ 0 }; }

static void pop_conflict(EdFiles *f) {
    if (!f->conflicts.len) return;
    kly_free(f->conflicts.data[0].rel);
    kly_vec_remove_at(&f->conflicts, 0);
    kly_free(f->both_disk);
    kly_free(f->both_mine);
    f->both_disk = f->both_mine = NULL;
}

bool ed_files_show_both(KlyEditor *ed, const char **disk, const char **mine) {
    EdFiles *f = ed->files;
    const EdConflict *c = ed_files_conflict(ed);
    if (!c) return false;
    if (!f->both_disk) {
        char *t = NULL;
        size_t n = 0;
        disk_hash(ed, c->rel, NULL, &t, &n);
        f->both_disk = t ? t : kly_strdup("(the file was deleted)");
        KlyStrBuf g = { 0 };
        KlyStrBuf ap = { 0 };
        abs_path(ed, c->rel, &ap);
        char *code = ed_code_text_of(ed, kly_sb_cstr(&ap));
        kly_sb_free(&ap);
        if (code) f->both_mine = code;
        else if (gen_text(ed, c->rel, &g)) f->both_mine = kly_strdup(kly_sb_cstr(&g));
        else f->both_mine = kly_strdup(c->dirty ? "(the editor's version is written when you save)" : "(no unsaved changes to this file)");
        kly_sb_free(&g);
    }
    if (disk) *disk = f->both_disk;
    if (mine) *mine = f->both_mine;
    return true;
}

bool ed_files_resolve(KlyEditor *ed, EdResolve how) {
    EdFiles *f = ed->files;
    const EdConflict *cc = ed_files_conflict(ed);
    if (!cc) return false;
    EdConflict c = *cc;
    c.rel = kly_strdup(cc->rel);
    KlyStrBuf p = { 0 };
    abs_path(ed, c.rel, &p);
    bool ok = true;
    switch (how) {
    case ED_RESOLVE_RELOAD:
        pop_conflict(f);
        if (c.kind == ED_CONFLICT_ZONE && c.zone) {
            ed_zones_reload(ed, c.zone);
            adopt(ed, rec_get(f, c.rel));
        } else if (c.kind == ED_CONFLICT_DOC &&
                   (ed_anim_reload_file(ed, kly_sb_cstr(&p)) || ed_graph_view_reload(ed, kly_sb_cstr(&p)) ||
                    ed_code_reload(ed, kly_sb_cstr(&p)))) {
            adopt(ed, rec_get(f, c.rel));
        } else {
            f->stats.reloads++;
            ed_project_reload(ed); /* everything comes from disk again */
            f = NULL;
        }
        if (f) f->stats.reloads++;
        ed_toast(ed, "Reloaded %s from disk", c.rel);
        break;
    case ED_RESOLVE_KEEP_MINE: {
        pop_conflict(f);
        FileRec *r = rec_get(f, c.rel);
        adopt(ed, r); /* writes are allowed again ... */
        /* ... and the next save writes the editor's version over it. */
        if (c.kind == ED_CONFLICT_ZONE && c.zone) ed_zones_mark_dirty(ed, c.zone);
        else if (c.kind == ED_CONFLICT_PROJECT) r->gen = 0;
        else if (c.kind == ED_CONFLICT_DOC) {
            ed_anim_mark_unsaved(ed, kly_sb_cstr(&p));
            ed_graph_view_mark_unsaved(ed, kly_sb_cstr(&p));
            ed_code_mark_unsaved(ed, kly_sb_cstr(&p));
        }
        ed_toast(ed, "Keeping the editor's %s (Save writes it)", c.rel);
        break;
    }
    case ED_RESOLVE_SAVE_THEN_RELOAD:
        pop_conflict(f);
        adopt(ed, rec_get(f, c.rel)); /* the save mustn't ask about it again: the reload reads it */
        ok = kly_editor_save(ed);
        if (ok && ed->project) {
            if (ed->files) ed->files->stats.reloads++;
            ed_project_reload(ed);
        }
        break;
    case ED_RESOLVE_SHOW_BOTH: ok = ed_files_show_both(ed, NULL, NULL); break;
    }
    kly_free(c.rel);
    kly_sb_free(&p);
    return ok;
}
