/* Klytotech — a project's own character parts and wear, compiled from
 * their sources (char_sources.h). */
#include "char_sources.h"
#include "mh_build.h"
#include "kly/assets.h"
#include "kly/character.h"
#include "kly/fs.h"
#include "kly/kdl.h"
#include "kly/log.h"
#include "kly/module.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STATE_FILE KLY_CHAR_PROJECT_STATE_FILE

typedef struct SrcItem {
    char rel[320];      /* the source file, relative to assets/ */
    char folder[320];   /* its folder, relative to assets/ ("" at the top) */
    bool wear;
    bool seen;
    bool ok;            /* the last compile succeeded */
    bool has_output;    /* an output of it is in the cooked folder (the last good one) */
    bool compiling;     /* in the batch out now */
    bool forced;        /* compiles at the next pass whatever its fingerprint */
    char id[KLY_CHAR_WEAR_ID_MAX];
    uint64_t key;       /* the fingerprint the last compile was of (0: none yet) */
    char error[512];
    char note[256];     /* a warning of the last good compile (no licence) */
    char *licence;      /* its entry in licences.txt */
    char *credit;       /* its line in credits.txt */
} SrcItem;

struct CharSources {
    char *root;
    char who[32];
    KlyVec(SrcItem *) items; /* in rel order */
    bool loaded;
    bool batch_out;
    bool quiet;
    uint32_t compiles, failures;
};

/* One compile of a batch: its inputs (copied at the plan) and results. */
typedef struct Task {
    char rel[320], folder[320];
    bool wear;
    uint64_t key;
    char old_id[KLY_CHAR_WEAR_ID_MAX];
    bool ok;
    char id[KLY_CHAR_WEAR_ID_MAX];
    char error[512];
    char note[256];
    char *licence, *credit;
} Task;

/* An output id in use, by its source: the ids a compile can't take. */
typedef struct Taken {
    char rel[320];
    bool wear;
    char id[KLY_CHAR_WEAR_ID_MAX];
} Taken;

struct CharBatch {
    char *root;
    const CharBase *b;
    KlyVec(Task) tasks; /* in rel order */
    KlyVec(Taken) taken;
};

CharSources *char_sources_create(const char *project_root, const char *who) {
    CharSources *s = KLY_NEW(CharSources);
    s->root = kly_strdup(project_root ? project_root : ".");
    snprintf(s->who, sizeof s->who, "%s", who ? who : "characters");
    return s;
}

static void item_free(SrcItem *it) {
    kly_free(it->licence);
    kly_free(it->credit);
    kly_free(it);
}

void char_sources_destroy(CharSources *s) {
    if (!s) return;
    kly_vec_foreach(SrcItem *, p, &s->items) item_free(*p);
    kly_vec_free(&s->items);
    kly_free(s->root);
    kly_free(s);
}

static void out_dir(const char *root, KlyStrBuf *sb) {
    kly_sb_clear(sb);
    kly_sb_appendf(sb, "%s/.klyto/cooked/character/" KLY_CHAR_PROJECT_ITEMS_DIR, root);
}

static bool ends_with(const char *s, const char *suffix) {
    size_t n = strlen(s), m = strlen(suffix);
    return n >= m && !strcmp(s + n - m, suffix);
}

int char_source_kind(const char *rel) {
    if (!rel) return 0;
    const char *name = strrchr(rel, '/');
    name = name ? name + 1 : rel;
    if (!strcmp(name, "part.kpart")) return 1;
    return ends_with(rel, ".mhclo") && strlen(name) > 6 ? 2 : 0;
}

bool char_sources_any(const KlyAssetDb *db) {
    for (uint32_t i = 0, n = db ? kly_assets_count(db) : 0; i < n; ++i) {
        KlyAssetInfo info;
        if (kly_assets_at(db, i, &info) && char_source_kind(info.path)) return true;
    }
    return false;
}

static SrcItem *find_item(const CharSources *s, const char *rel) {
    kly_vec_foreach(SrcItem *, p, &s->items) if (!strcmp((*p)->rel, rel)) return *p;
    return NULL;
}

static int cmp_item(const void *a, const void *b) { return strcmp((*(SrcItem *const *)a)->rel, (*(SrcItem *const *)b)->rel); }

static SrcItem *add_item(CharSources *s, const char *rel, bool wear) {
    SrcItem *it = KLY_NEW(SrcItem);
    snprintf(it->rel, sizeof it->rel, "%s", rel);
    const char *slash = strrchr(rel, '/');
    snprintf(it->folder, sizeof it->folder, "%.*s", slash ? (int)(slash - rel) : 0, rel);
    it->wear = wear;
    kly_vec_push(&s->items, it);
    qsort(s->items.data, s->items.len, sizeof *s->items.data, cmp_item);
    return it;
}

static void set_str(char **dst, const char *v) {
    kly_free(*dst);
    *dst = v ? kly_strdup(v) : NULL;
}
/* ---- the state file ---- */

static void load_state(CharSources *s) {
    s->loaded = true;
    KlyStrBuf p = { 0 };
    out_dir(s->root, &p);
    kly_sb_append_c(&p, "/" STATE_FILE);
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    if (kly_fs_exists(kly_sb_cstr(&p)) && kly_kdl_parse_file(&doc, kly_sb_cstr(&p))) {
        for (const KlyKdlNode *n = doc.root.first_child; n; n = n->next) {
            if (strcmp(n->name, "item") != 0) continue;
            const char *rel = kly_kdl_as_str(kly_kdl_get_arg(n, 0), NULL);
            const char *id = kly_kdl_as_str(kly_kdl_get_prop(n, "id"), "");
            int kind = char_source_kind(rel);
            if (!kind || find_item(s, rel) || strlen(id) >= KLY_CHAR_WEAR_ID_MAX) continue;
            SrcItem *it = add_item(s, rel, kind == 2);
            snprintf(it->id, sizeof it->id, "%s", id);
            it->key = kly_kdl_as_uint(kly_kdl_get_prop(n, "key"), 0);
            it->ok = kly_kdl_as_bool(kly_kdl_get_prop(n, "ok"), false);
            it->has_output = id[0] && kly_kdl_as_bool(kly_kdl_get_prop(n, "output"), false);
            snprintf(it->error, sizeof it->error, "%s", kly_kdl_as_str(kly_kdl_get_prop(n, "error"), ""));
            snprintf(it->note, sizeof it->note, "%s", kly_kdl_as_str(kly_kdl_get_prop(n, "note"), ""));
            const char *lic = kly_kdl_as_str(kly_kdl_get_prop(n, "licence"), NULL);
            const char *cred = kly_kdl_as_str(kly_kdl_get_prop(n, "credit"), NULL);
            set_str(&it->licence, lic && lic[0] ? lic : NULL);
            set_str(&it->credit, cred && cred[0] ? cred : NULL);
        }
    }
    kly_kdl_free(&doc);
    kly_sb_free(&p);
}

/* sources.kdl, licences.txt and credits.txt (items in path order). */
static void save_state(CharSources *s) {
    KlyStrBuf dir = { 0 }, p = { 0 }, lic = { 0 }, cred = { 0 };
    out_dir(s->root, &dir);
    if (!s->items.len) {
        /* nothing of the project's: no folder (a game ships none) */
        kly_fs_remove_tree(kly_sb_cstr(&dir));
        kly_sb_free(&dir);
        return;
    }
    kly_fs_mkdirs(kly_sb_cstr(&dir));
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *h = kly_kdl_add(&doc, &doc.root, "ksources");
    kly_kdl_prop(&doc, h, "version", kly_kdl_int(1));
    kly_sb_append_c(&lic, "The project's own character parts and wear (compiled from its assets folder), with their authors\n"
                          "and licences:\n\n");
    uint32_t listed = 0;
    kly_vec_foreach(SrcItem *, ip, &s->items) {
        SrcItem *it = *ip;
        KlyKdlNode *n = kly_kdl_add(&doc, &doc.root, "item");
        kly_kdl_arg(&doc, n, kly_kdl_str(&doc, it->rel));
        kly_kdl_prop(&doc, n, "id", kly_kdl_str(&doc, it->id));
        kly_kdl_prop(&doc, n, "key", kly_kdl_uint(it->key));
        kly_kdl_prop(&doc, n, "ok", kly_kdl_bool(it->ok));
        kly_kdl_prop(&doc, n, "output", kly_kdl_bool(it->has_output));
        if (it->error[0]) kly_kdl_prop(&doc, n, "error", kly_kdl_str(&doc, it->error));
        if (it->note[0]) kly_kdl_prop(&doc, n, "note", kly_kdl_str(&doc, it->note));
        if (it->licence) kly_kdl_prop(&doc, n, "licence", kly_kdl_str(&doc, it->licence));
        if (it->credit) kly_kdl_prop(&doc, n, "credit", kly_kdl_str(&doc, it->credit));
        if (!it->has_output) continue;
        if (it->licence) kly_sb_appendf(&lic, "%s\n", it->licence);
        if (it->credit) kly_sb_appendf(&cred, "%s\n", it->credit);
        listed++;
    }
    kly_path_join(&p, kly_sb_cstr(&dir), STATE_FILE);
    if (!kly_kdl_write_file(&doc, kly_sb_cstr(&p))) kly_log_warn("%s: cannot write %s", s->who, kly_sb_cstr(&p));
    kly_kdl_free(&doc);
    for (int f = 0; f < 2; ++f) {
        kly_sb_clear(&p);
        kly_path_join(&p, kly_sb_cstr(&dir), f ? KLY_CHAR_PROJECT_CREDITS_FILE : KLY_CHAR_PROJECT_LICENCES_FILE);
        const KlyStrBuf *t = f ? &cred : &lic;
        if (!listed) kly_fs_remove(kly_sb_cstr(&p));
        else if (!kly_fs_write(kly_sb_cstr(&p), t->data, t->len)) kly_log_warn("%s: cannot write %s", s->who, kly_sb_cstr(&p));
    }
    kly_sb_free(&dir);
    kly_sb_free(&p);
    kly_sb_free(&lic);
    kly_sb_free(&cred);
}

/* ---- outputs ---- */

static const char *const g_roles[3] = { "diffuse", "normal", "opacity" };

static void remove_file(const char *dir, const char *name) {
    KlyStrBuf p = { 0 };
    kly_path_join(&p, dir, name);
    kly_fs_remove(kly_sb_cstr(&p));
    kly_sb_free(&p);
}

/* Removes an item's files from the cooked folder (wear: keep, the files
 * of it not to remove: those just written). */
static void remove_output(const char *root, bool wear, const char *id, const MhWearOut *keep) {
    if (!id || !id[0]) return;
    KlyStrBuf dir = { 0 };
    char name[128];
    out_dir(root, &dir);
    if (wear) {
        kly_sb_append_c(&dir, "/wear");
        for (int r = -1; r < 3; ++r) {
            if (r < 0) snprintf(name, sizeof name, "%s.kwear", id);
            else snprintf(name, sizeof name, "%s_%s.png", id, g_roles[r]);
            bool kept = false;
            for (uint32_t i = 0; keep && i < keep->files.len; ++i) kept |= !strcmp(keep->files.data[i].name, name);
            if (!kept) remove_file(kly_sb_cstr(&dir), name);
        }
    } else {
        kly_sb_append_c(&dir, "/parts");
        snprintf(name, sizeof name, "%s.kpb", id);
        remove_file(kly_sb_cstr(&dir), name);
    }
    kly_sb_free(&dir);
}

/* The fingerprint of a source's inputs: every asset under its folder (path
 * and content hash, in path order), the base and the compilers. */
static uint64_t fingerprint(const KlyAssetDb *db, const SrcItem *it, uint64_t base_hash) {
    uint64_t h = kly_hash_combine(kly_hash_cstr(it->rel), ((uint64_t)CHAR_SOURCES_VERSION << 8) | (it->wear ? 2u : 1u));
    h = kly_hash_combine(h, base_hash);
    h = kly_hash_combine(h, ((uint64_t)KLY_CHAR_BASE_VERSION << 32) | MH_WEAR_VERSION << 16 | PART_COMPILE_VERSION);
    size_t fl = strlen(it->folder);
    for (uint32_t i = 0, n = kly_assets_count(db); i < n; ++i) {
        KlyAssetInfo info;
        if (!kly_assets_at(db, i, &info)) continue;
        if (fl && (strncmp(info.path, it->folder, fl) != 0 || info.path[fl] != '/')) continue;
        if (!fl && it->wear && strchr(info.path, '/')) continue; /* a top-level .mhclo: the top-level files */
        h = kly_hash_combine(kly_hash_combine(h, kly_hash_cstr(info.path)), info.content_hash);
    }
    return h;
}

/* Another source whose output has the id. */
static const Taken *id_taken(const CharBatch *bt, const Task *t, bool wear, const char *id) {
    kly_vec_foreach(Taken, k, &bt->taken) if (k->wear == wear && !strcmp(k->id, id) && strcmp(k->rel, t->rel) != 0) return k;
    return NULL;
}

static void take(CharBatch *bt, const Task *t) {
    kly_vec_foreach(Taken, k, &bt->taken) if (!strcmp(k->rel, t->rel)) {
        snprintf(k->id, sizeof k->id, "%s", t->id);
        return;
    }
    Taken k = { .wear = t->wear };
    snprintf(k.rel, sizeof k.rel, "%s", t->rel);
    snprintf(k.id, sizeof k.id, "%s", t->id);
    kly_vec_push(&bt->taken, k);
}

static bool write_file(const char *dir, const char *name, const void *data, size_t n, char *err, size_t errn) {
    KlyStrBuf p = { 0 };
    kly_path_join(&p, dir, name);
    bool ok = kly_fs_mkdirs(dir) && kly_fs_write(kly_sb_cstr(&p), data, n);
    if (!ok) snprintf(err, errn, "cannot write %s", kly_sb_cstr(&p));
    kly_sb_free(&p);
    return ok;
}

static bool compile_part(CharBatch *bt, Task *t, const char *src_dir) {
    KlyStrBuf bytes = { 0 }, dir = { 0 }, line = { 0 };
    PartSourceInfo info;
    bool ok = part_compile_ex(bt->b, src_dir, &bytes, &info, t->error, sizeof t->error);
    const Taken *other = ok ? id_taken(bt, t, false, info.id) : NULL;
    if (other) {
        snprintf(t->error, sizeof t->error, "the part id \"%s\" is already assets/%s's", info.id, other->rel);
        ok = false;
    }
    if (ok) {
        out_dir(bt->root, &dir);
        kly_sb_append_c(&dir, "/parts");
        char name[96];
        snprintf(name, sizeof name, "%s.kpb", info.id);
        ok = write_file(kly_sb_cstr(&dir), name, bytes.data, bytes.len, t->error, sizeof t->error);
    }
    if (ok) {
        if (strcmp(t->old_id, info.id) != 0) remove_output(bt->root, false, t->old_id, NULL);
        snprintf(t->id, sizeof t->id, "%s", info.id);
        const char *author = info.author[0] ? info.author : "not given";
        const char *licence = info.licence[0] ? info.licence : "not given";
        if (!info.licence[0])
            snprintf(t->note, sizeof t->note, "part.kpart names no licence (add a line such as: licence \"CC0 1.0\" author=\"Your Name\")");
        kly_sb_appendf(&line, "%s (part): %s\n  author: %s\n  licence: %s\n  source: assets/%s\n", info.label, info.id, author,
                       licence, t->rel);
        set_str(&t->licence, kly_sb_cstr(&line));
        kly_sb_clear(&line);
        kly_sb_appendf(&line, "%s (character part %s): %s, %s", info.label, info.id, author, licence);
        set_str(&t->credit, kly_sb_cstr(&line));
    }
    kly_sb_free(&bytes);
    kly_sb_free(&dir);
    kly_sb_free(&line);
    return ok;
}

static bool compile_wear(CharBatch *bt, Task *t, const char *src_dir) {
    const char *name = strrchr(t->rel, '/');
    name = name ? name + 1 : t->rel;
    char stem[160];
    snprintf(stem, sizeof stem, "%.*s", (int)(strlen(name) - strlen(".mhclo")), name);
    MhWearItem w;
    KlyStrBuf extra = { 0 }, dir = { 0 }, text = { 0 }, src = { 0 }, full = { 0 };
    MhWearOut out = { 0 };
    char *err = t->error;
    size_t errn = sizeof t->error;
    bool ok = mh_wear_source(src_dir, stem, &w, &extra, t->note, sizeof t->note, err, errn);
    const Taken *other = ok ? id_taken(bt, t, true, w.id) : NULL;
    if (other) {
        snprintf(err, errn, "the wear id \"%s\" is already assets/%s's", w.id, other->rel);
        ok = false;
    }
    ok = ok && mh_wear_convert_item(bt->b, kly_char_base_hash((const KlyCharBase *)bt->b), src_dir, stem, &w, &out, err, errn);
    if (ok) {
        /* the textures first and the item last: a library listing the
         * folder meanwhile finds the old item whole or the new one */
        out_dir(bt->root, &dir);
        kly_sb_append_c(&dir, "/wear");
        for (int pass = 0; pass < 2 && ok; ++pass)
            for (uint32_t i = 0; ok && i < out.files.len; ++i) {
                const MhWearFile *f = &out.files.data[i];
                if (ends_with(f->name, ".kwear") != (pass == 1)) continue;
                ok = write_file(kly_sb_cstr(&dir), f->name, f->bytes.data, f->bytes.len, err, errn);
            }
    }
    if (ok) {
        /* a texture the item no longer has goes, and the old id's files */
        remove_output(bt->root, true, w.id, &out);
        if (strcmp(t->old_id, w.id) != 0) remove_output(bt->root, true, t->old_id, NULL);
        snprintf(t->id, sizeof t->id, "%s", w.id);
        kly_sb_appendf(&src, "assets/%s", t->rel);
        kly_path_join(&full, src_dir, name);
        mh_wear_licence_entry(&text, w.label, mh_wear_kind_name(w.kind), w.id, w.author, w.licence, kly_sb_cstr(&src),
                              kly_sb_cstr(&full), kly_sb_cstr(&extra));
        set_str(&t->licence, kly_sb_cstr(&text));
        kly_sb_clear(&text);
        kly_sb_appendf(&text, "%s (character %s %s): %s, %s", w.label, mh_wear_kind_name(w.kind), w.id, w.author, w.licence);
        set_str(&t->credit, kly_sb_cstr(&text));
    }
    mh_wear_out_free(&out);
    kly_sb_free(&extra);
    kly_sb_free(&dir);
    kly_sb_free(&text);
    kly_sb_free(&src);
    kly_sb_free(&full);
    return ok;
}

/* ---- a pass ---- */

static void batch_free(CharBatch *bt) {
    if (!bt) return;
    kly_vec_foreach(Task, t, &bt->tasks) {
        kly_free(t->licence);
        kly_free(t->credit);
    }
    kly_vec_free(&bt->tasks);
    kly_vec_free(&bt->taken);
    kly_free(bt->root);
    kly_free(bt);
}

CharBatch *char_sources_plan(CharSources *s, const KlyAssetDb *db, const CharBase *b, bool force, bool *changed) {
    if (changed) *changed = false;
    if (!s || !db || s->batch_out) return NULL;
    if (!s->loaded) load_state(s);
    kly_vec_foreach(SrcItem *, p, &s->items) (*p)->seen = false;
    bool any = false;
    for (uint32_t i = 0, n = kly_assets_count(db); i < n; ++i) {
        KlyAssetInfo info;
        if (!kly_assets_at(db, i, &info)) continue;
        int kind = char_source_kind(info.path);
        if (!kind) continue;
        SrcItem *it = find_item(s, info.path);
        if (!it) it = add_item(s, info.path, kind == 2);
        it->seen = true;
        any = true;
    }
    bool dirty = false, gone = false;
    /* sources gone: their outputs go */
    for (uint32_t i = 0; i < s->items.len;) {
        SrcItem *it = s->items.data[i];
        if (it->seen) {
            i++;
            continue;
        }
        if (it->has_output) {
            kly_log_info("%s: assets/%s removed: its character %s %s goes", s->who, it->rel, it->wear ? "wear" : "part", it->id);
            gone = true;
        }
        remove_output(s->root, it->wear, it->id, NULL);
        item_free(it);
        kly_vec_remove_at(&s->items, i);
        dirty = true;
    }
    /* (a failure may have been an id another, now gone, source had) */
    if (dirty) kly_vec_foreach(SrcItem *, p, &s->items) if (!(*p)->ok) (*p)->key = 0;
    if (changed) *changed = gone;
    if (!b) {
        kly_vec_foreach(SrcItem *, p, &s->items) {
            SrcItem *it = *p;
            if (!strcmp(it->error, "no character base")) continue;
            snprintf(it->error, sizeof it->error, "no character base");
            kly_log_impl(s->quiet ? KLY_LOG_WARN : KLY_LOG_ERROR, __FILE__, __LINE__, "%s: assets/%s: cannot compile without a character base (.klyto/cooked/character, "
                          "$KLY_CHAR_BASE_DIR or the install's share/klytotech/character)",
                          s->who, it->rel);
            it->ok = false;
            dirty = true;
        }
        if (dirty) save_state(s);
        return NULL;
    }
    (void)any;
    uint64_t base_hash = kly_char_base_hash((const KlyCharBase *)b);
    CharBatch *bt = KLY_NEW(CharBatch);
    bt->root = kly_strdup(s->root);
    bt->b = b;
    kly_vec_foreach(SrcItem *, p, &s->items) {
        SrcItem *it = *p;
        if (it->has_output && it->id[0]) {
            Taken k = { .wear = it->wear };
            snprintf(k.rel, sizeof k.rel, "%s", it->rel);
            snprintf(k.id, sizeof k.id, "%s", it->id);
            kly_vec_push(&bt->taken, k);
        }
        uint64_t key = fingerprint(db, it, base_hash);
        if (key == it->key && !force && !it->forced) {
            /* unchanged; an output deleted by hand is made again */
            if (!it->has_output || !it->ok || !it->id[0]) continue;
            KlyStrBuf f = { 0 };
            out_dir(s->root, &f);
            kly_sb_appendf(&f, it->wear ? "/wear/%s.kwear" : "/parts/%s.kpb", it->id);
            bool there = kly_fs_exists(kly_sb_cstr(&f));
            kly_sb_free(&f);
            if (there) continue;
        }
        Task t = { .wear = it->wear, .key = key };
        snprintf(t.rel, sizeof t.rel, "%s", it->rel);
        snprintf(t.folder, sizeof t.folder, "%s", it->folder);
        if (it->has_output) snprintf(t.old_id, sizeof t.old_id, "%s", it->id);
        kly_vec_push(&bt->tasks, t);
        it->compiling = true;
        it->forced = false;
    }
    if (!bt->tasks.len) {
        batch_free(bt);
        if (dirty) save_state(s);
        return NULL;
    }
    if (dirty) save_state(s);
    s->batch_out = true;
    return bt;
}

uint32_t char_batch_count(const CharBatch *bt) { return bt ? bt->tasks.len : 0; }
const char *char_batch_rel(const CharBatch *bt, uint32_t i) { return bt && i < bt->tasks.len ? bt->tasks.data[i].rel : NULL; }

void char_batch_run(CharBatch *bt) {
    if (!bt) return;
    kly_vec_foreach(Task, t, &bt->tasks) {
        KlyStrBuf src = { 0 };
        kly_sb_appendf(&src, "%s/assets", bt->root);
        if (t->folder[0]) kly_sb_appendf(&src, "/%s", t->folder);
        t->ok = t->wear ? compile_wear(bt, t, kly_sb_cstr(&src)) : compile_part(bt, t, kly_sb_cstr(&src));
        if (t->ok) take(bt, t);
        else if (!t->error[0]) snprintf(t->error, sizeof t->error, "failed");
        kly_sb_free(&src);
    }
}

bool char_sources_apply(CharSources *s, CharBatch *bt, uint32_t *failed) {
    if (failed) *failed = 0;
    if (!s || !bt) return false;
    bool outputs = false;
    kly_vec_foreach(Task, t, &bt->tasks) {
        SrcItem *it = find_item(s, t->rel);
        if (!it) continue;
        it->compiling = false;
        it->key = t->key;
        it->ok = t->ok;
        s->compiles++;
        snprintf(it->note, sizeof it->note, "%s", t->note);
        if (t->ok) {
            it->has_output = true;
            it->error[0] = 0;
            snprintf(it->id, sizeof it->id, "%s", t->id);
            set_str(&it->licence, t->licence);
            set_str(&it->credit, t->credit);
            outputs = true;
            kly_log_info("%s: assets/%s: compiled the character %s \"%s\"", s->who, it->rel, it->wear ? "wear" : "part", it->id);
            if (it->note[0]) kly_log_warn("%s: assets/%s: %s", s->who, it->rel, it->note);
        } else {
            s->failures++;
            if (failed) (*failed)++;
            snprintf(it->error, sizeof it->error, "%s", t->error);
            kly_log_impl(s->quiet ? KLY_LOG_WARN : KLY_LOG_ERROR, __FILE__, __LINE__, "%s: assets/%s: %s%s", s->who, it->rel, it->error,
                          it->has_output ? " (the last good compile stays in use)" : "");
        }
    }
    save_state(s);
    s->batch_out = false;
    batch_free(bt);
    return outputs;
}

void char_sources_drop(CharSources *s, CharBatch *bt) {
    if (!s || !bt) return;
    kly_vec_foreach(Task, t, &bt->tasks) {
        SrcItem *it = find_item(s, t->rel);
        if (it) it->compiling = false;
    }
    s->batch_out = false;
    batch_free(bt);
}

bool char_sources_run(CharSources *s, const KlyAssetDb *db, const CharBase *b, bool force, uint32_t *failed) {
    bool changed = false;
    uint32_t f = 0;
    CharBatch *bt = char_sources_plan(s, db, b, force, &changed);
    if (bt) {
        char_batch_run(bt);
        changed |= char_sources_apply(s, bt, &f);
    }
    if (failed) *failed = f;
    return changed;
}

void char_sources_forget(CharSources *s, const char *rel) {
    if (!s || !rel) return;
    /* a reimport: the next pass compiles it whatever its fingerprint */
    SrcItem *it = find_item(s, rel);
    if (it) it->forced = true;
}

bool char_sources_status(const CharSources *s, const char *rel, CharSourceStatus *out) {
    memset(out, 0, sizeof *out);
    if (!s || !rel) return false;
    const SrcItem *it = find_item(s, rel);
    if (!it) return false;
    out->wear = it->wear;
    out->compiled = it->ok;
    out->has_output = it->has_output;
    out->compiling = it->compiling;
    out->id = it->id;
    out->error = it->error[0] ? it->error : NULL;
    out->note = it->note[0] ? it->note : NULL;
    return true;
}

uint32_t char_sources_stats(const CharSources *s, uint32_t *failures) {
    if (failures) *failures = s ? s->failures : 0;
    return s ? s->compiles : 0;
}

uint32_t char_sources_errors(const CharSources *s) {
    uint32_t n = 0;
    if (s) kly_vec_foreach(SrcItem *, p, &s->items) n += (*p)->error[0] != 0;
    return n;
}

void char_sources_errors_text(const CharSources *s, KlyStrBuf *out) {
    if (s) kly_vec_foreach(SrcItem *, p, &s->items) if ((*p)->error[0]) kly_sb_appendf(out, "assets/%s: %s\n", (*p)->rel, (*p)->error);
}

void char_sources_set_quiet(CharSources *s, bool quiet) {
    if (s) s->quiet = quiet;
}

bool char_sources_game_build_step(void *user, const char *project, KlyAssetDb *db, uint32_t *compiled, KlyStrBuf *err) {
    KLY_UNUSED(user);
    if (compiled) *compiled = 0;
    CharSources *s = char_sources_create(project, "klyto-build");
    s->quiet = true; /* the build logs the errors */
    CharBase *b = NULL;
    if (char_sources_any(db)) {
        char inst[700];
        b = char_sources_load_base(project, kly_module_install_path("share/klytotech/character", true, inst, sizeof inst) ? inst : NULL);
    }
    CharBatch *bt = char_sources_plan(s, db, b, false, NULL);
    if (bt) {
        uint32_t n = char_batch_count(bt);
        char_batch_run(bt);
        char_sources_apply(s, bt, NULL);
        if (compiled) *compiled = n;
    }
    uint32_t errors = char_sources_errors(s);
    char_sources_errors_text(s, err);
    char_sources_destroy(s);
    if (b) kly_char_base_free((KlyCharBase *)b);
    return errors == 0;
}

CharBase *char_sources_load_base(const char *project_root, const char *install_dir) {
    char dir[1024], path[1200];
    if (!kly_char_base_find(project_root, install_dir, dir, sizeof dir)) return NULL;
    snprintf(path, sizeof path, "%s/%s", dir, kly_char_base_file_names[0]);
    KlyCharBase *b = kly_char_base_read(path);
    for (int i = 1; b && i < 3; ++i) {
        snprintf(path, sizeof path, "%s/%s", dir, kly_char_base_file_names[i]);
        size_t n = 0;
        char *d = kly_fs_read(path, &n);
        if (d) (void)(i == 1 ? kly_char_base_load_anatomy(b, d, n) : kly_char_base_load_young(b, d, n));
        kly_free(d);
    }
    return (CharBase *)b;
}
