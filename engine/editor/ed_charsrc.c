/* Klytotech editor — the project's own character parts and wear, compiled
 * from their sources under assets/ like any other asset.
 *
 * A part source is a folder holding part.kpart and the glb it names (the
 * folder's name is the part's id); a wear source is a MakeHuman .mhclo with
 * its OBJ, .mhmat and textures (the file's stem is the item's id), and
 * optionally a `licence` file beside it. After every asset scan that saw a
 * change (and once when the project opens), each source's inputs are
 * fingerprinted from the asset database (the paths and content hashes of
 * every file in its folder, the loaded base's core hash and the compilers'
 * versions); a source whose fingerprint changed is compiled against the
 * editor's base (part_compile.c, mh_wear.c: the same code klyto-charbase
 * runs) into the project's cooked character folder:
 *
 *   .klyto/cooked/character/project/parts/<id>.kpb
 *   .klyto/cooked/character/project/wear/<id>.kwear (+ <id>_<role>.png)
 *   .klyto/cooked/character/project/licences.txt   (every item's licence)
 *   .klyto/cooked/character/project/credits.txt    (a line per item)
 *   .klyto/cooked/character/project/sources.kdl    (this file's state)
 *
 * A failed compile keeps the last good output and reports why in the
 * console and in the asset's details; a removed source takes its output
 * with it. When any output changed, the Character panel's library is
 * opened again, so new items show in the panel at once and characters
 * re-bake. The runtime (and so the in-game creator and a game build, which
 * copies the cooked character folder) lists the project's items before the
 * installed ones.
 *
 * Compiles run on the UI thread, only for sources that changed, in path
 * order: outputs are a pure function of the sources and the base. */
#include "ed_internal.h"
#include "character/build/mh_build.h"
#include "kly/assets.h"
#include "kly/character.h"
#include "kly/fs.h"
#include "kly/kdl.h"
#include "kly/log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Bump when the outputs for the same sources change (a compiler change). */
#define CHARSRC_VERSION 1u
#define STATE_FILE "sources.kdl"

typedef struct SrcItem {
    char rel[320];      /* the source file, relative to assets/ */
    char folder[320];   /* its folder, relative to assets/ ("" at the top) */
    bool wear;
    bool seen;
    bool ok;            /* the last compile succeeded */
    bool has_output;    /* an output of it is in the cooked folder (the last good one) */
    char id[KLY_CHAR_WEAR_ID_MAX];
    uint64_t key;       /* the fingerprint the last compile was of (0: none yet) */
    char error[512];
    char note[256];     /* a warning of the last good compile (no licence) */
    char *licence;      /* its entry in licences.txt */
    char *credit;       /* its line in credits.txt */
} SrcItem;

struct EdCharSrc {
    KlyVec(SrcItem *) items; /* in rel order */
    bool loaded;
    uint32_t compiles, failures;
    uint64_t generation;
};

EdCharSrc *ed_charsrc_create(void) { return KLY_NEW(EdCharSrc); }

static void item_free(SrcItem *it) {
    kly_free(it->licence);
    kly_free(it->credit);
    kly_free(it);
}

void ed_charsrc_destroy(EdCharSrc *s) {
    if (!s) return;
    kly_vec_foreach(SrcItem *, p, &s->items) item_free(*p);
    kly_vec_free(&s->items);
    kly_free(s);
}

static void out_dir(const KlyEditor *ed, KlyStrBuf *sb) {
    kly_sb_clear(sb);
    kly_sb_appendf(sb, "%s/.klyto/cooked/character/" KLY_CHAR_PROJECT_ITEMS_DIR, ed->root);
}

static bool ends_with(const char *s, const char *suffix) {
    size_t n = strlen(s), m = strlen(suffix);
    return n >= m && !strcmp(s + n - m, suffix);
}

/* The source kind of an asset path: 1 part (.../part.kpart), 2 wear
 * (.mhclo), 0 neither. */
static int source_kind(const char *rel) {
    const char *name = strrchr(rel, '/');
    name = name ? name + 1 : rel;
    if (!strcmp(name, "part.kpart")) return 1;
    return ends_with(rel, ".mhclo") && strlen(name) > 6 ? 2 : 0;
}

static SrcItem *find_item(EdCharSrc *s, const char *rel) {
    kly_vec_foreach(SrcItem *, p, &s->items) if (!strcmp((*p)->rel, rel)) return *p;
    return NULL;
}

static int cmp_item(const void *a, const void *b) { return strcmp((*(SrcItem *const *)a)->rel, (*(SrcItem *const *)b)->rel); }

static SrcItem *add_item(EdCharSrc *s, const char *rel, bool wear) {
    SrcItem *it = KLY_NEW(SrcItem);
    snprintf(it->rel, sizeof it->rel, "%s", rel);
    const char *slash = strrchr(rel, '/');
    snprintf(it->folder, sizeof it->folder, "%.*s", slash ? (int)(slash - rel) : 0, rel);
    it->wear = wear;
    kly_vec_push(&s->items, it);
    qsort(s->items.data, s->items.len, sizeof *s->items.data, cmp_item);
    return it;
}

static void set_str(char **dst, const char *s) {
    kly_free(*dst);
    *dst = s ? kly_strdup(s) : NULL;
}

/* ---- the state file ---- */

static void load_state(KlyEditor *ed, EdCharSrc *s) {
    s->loaded = true;
    KlyStrBuf p = { 0 };
    out_dir(ed, &p);
    kly_sb_append_c(&p, "/" STATE_FILE);
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    if (kly_fs_exists(kly_sb_cstr(&p)) && kly_kdl_parse_file(&doc, kly_sb_cstr(&p))) {
        for (const KlyKdlNode *n = doc.root.first_child; n; n = n->next) {
            if (strcmp(n->name, "item") != 0) continue;
            const char *rel = kly_kdl_as_str(kly_kdl_get_arg(n, 0), NULL);
            const char *id = kly_kdl_as_str(kly_kdl_get_prop(n, "id"), "");
            int kind = rel ? source_kind(rel) : 0;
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
static void save_state(KlyEditor *ed, EdCharSrc *s) {
    KlyStrBuf dir = { 0 }, p = { 0 }, lic = { 0 }, cred = { 0 };
    out_dir(ed, &dir);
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
    if (!kly_kdl_write_file(&doc, kly_sb_cstr(&p))) kly_log_warn("editor: cannot write %s", kly_sb_cstr(&p));
    kly_kdl_free(&doc);
    for (int f = 0; f < 2; ++f) {
        kly_sb_clear(&p);
        kly_path_join(&p, kly_sb_cstr(&dir), f ? KLY_CHAR_PROJECT_CREDITS_FILE : KLY_CHAR_PROJECT_LICENCES_FILE);
        const KlyStrBuf *t = f ? &cred : &lic;
        if (!listed) kly_fs_remove(kly_sb_cstr(&p));
        else if (!kly_fs_write(kly_sb_cstr(&p), t->data, t->len)) kly_log_warn("editor: cannot write %s", kly_sb_cstr(&p));
    }
    kly_sb_free(&dir);
    kly_sb_free(&p);
    kly_sb_free(&lic);
    kly_sb_free(&cred);
}

/* ---- outputs ---- */

static const char *const g_roles[3] = { "diffuse", "normal", "opacity" };

/* Removes an item's files from the cooked folder. */
static void remove_output(KlyEditor *ed, const SrcItem *it) {
    if (!it->id[0]) return;
    KlyStrBuf dir = { 0 }, p = { 0 };
    out_dir(ed, &dir);
    if (it->wear) {
        kly_sb_appendf(&p, "%s/wear/%s.kwear", kly_sb_cstr(&dir), it->id);
        kly_fs_remove(kly_sb_cstr(&p));
        for (int r = 0; r < 3; ++r) {
            kly_sb_clear(&p);
            kly_sb_appendf(&p, "%s/wear/%s_%s.png", kly_sb_cstr(&dir), it->id, g_roles[r]);
            kly_fs_remove(kly_sb_cstr(&p));
        }
    } else {
        kly_sb_appendf(&p, "%s/parts/%s.kpb", kly_sb_cstr(&dir), it->id);
        kly_fs_remove(kly_sb_cstr(&p));
    }
    kly_sb_free(&dir);
    kly_sb_free(&p);
}

/* The fingerprint of a source's inputs: every asset under its folder (path
 * and content hash, in path order), the base and the compilers. */
static uint64_t fingerprint(const KlyAssetDb *db, const SrcItem *it, uint64_t base_hash) {
    uint64_t h = kly_hash_combine(kly_hash_cstr(it->rel), ((uint64_t)CHARSRC_VERSION << 8) | (it->wear ? 2u : 1u));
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

/* Whether another item already compiled to the same output id. */
static const SrcItem *id_taken(const EdCharSrc *s, const SrcItem *self, bool wear, const char *id) {
    kly_vec_foreach(SrcItem *, p, &s->items) {
        const SrcItem *o = *p;
        if (o != self && o->seen && o->wear == wear && o->has_output && !strcmp(o->id, id)) return o;
    }
    return NULL;
}

static bool write_file(const char *dir, const char *name, const void *data, size_t n, char *err, size_t errn) {
    KlyStrBuf p = { 0 };
    kly_path_join(&p, dir, name);
    bool ok = kly_fs_mkdirs(dir) && kly_fs_write(kly_sb_cstr(&p), data, n);
    if (!ok) snprintf(err, errn, "cannot write %s", kly_sb_cstr(&p));
    kly_sb_free(&p);
    return ok;
}

static bool compile_part(KlyEditor *ed, EdCharSrc *s, SrcItem *it, const CharBase *b, const char *src_dir, char *err, size_t errn) {
    KlyStrBuf bytes = { 0 }, dir = { 0 }, line = { 0 };
    PartSourceInfo info;
    bool ok = part_compile_ex(b, src_dir, &bytes, &info, err, errn);
    const SrcItem *other = ok ? id_taken(s, it, false, info.id) : NULL;
    if (other) {
        snprintf(err, errn, "the part id \"%s\" is already assets/%s's", info.id, other->rel);
        ok = false;
    }
    if (ok) {
        if (strcmp(it->id, info.id) != 0) remove_output(ed, it);
        out_dir(ed, &dir);
        kly_sb_append_c(&dir, "/parts");
        char name[96];
        snprintf(name, sizeof name, "%s.kpb", info.id);
        ok = write_file(kly_sb_cstr(&dir), name, bytes.data, bytes.len, err, errn);
    }
    if (ok) {
        snprintf(it->id, sizeof it->id, "%s", info.id);
        const char *author = info.author[0] ? info.author : "not given";
        const char *licence = info.licence[0] ? info.licence : "not given";
        if (!info.licence[0])
            snprintf(it->note, sizeof it->note, "part.kpart names no licence (add a line such as: licence \"CC0 1.0\" author=\"Your Name\")");
        kly_sb_appendf(&line, "%s (part): %s\n  author: %s\n  licence: %s\n  source: assets/%s\n", info.label, info.id, author,
                       licence, it->rel);
        set_str(&it->licence, kly_sb_cstr(&line));
        kly_sb_clear(&line);
        kly_sb_appendf(&line, "%s (character part %s): %s, %s", info.label, info.id, author, licence);
        set_str(&it->credit, kly_sb_cstr(&line));
    }
    kly_sb_free(&bytes);
    kly_sb_free(&dir);
    kly_sb_free(&line);
    return ok;
}

static bool compile_wear(KlyEditor *ed, EdCharSrc *s, SrcItem *it, const CharBase *b, const char *src_dir, char *err, size_t errn) {
    const char *name = strrchr(it->rel, '/');
    name = name ? name + 1 : it->rel;
    char stem[160];
    snprintf(stem, sizeof stem, "%.*s", (int)(strlen(name) - strlen(".mhclo")), name);
    MhWearItem w;
    KlyStrBuf extra = { 0 }, dir = { 0 }, text = { 0 }, src = { 0 };
    MhWearOut out = { 0 };
    bool ok = mh_wear_source(src_dir, stem, &w, &extra, it->note, sizeof it->note, err, errn);
    const SrcItem *other = ok ? id_taken(s, it, true, w.id) : NULL;
    if (other) {
        snprintf(err, errn, "the wear id \"%s\" is already assets/%s's", w.id, other->rel);
        ok = false;
    }
    ok = ok && mh_wear_convert_item(b, kly_char_base_hash((const KlyCharBase *)b), src_dir, stem, &w, &out, err, errn);
    if (ok) {
        remove_output(ed, it); /* a texture the item no longer has goes too */
        out_dir(ed, &dir);
        kly_sb_append_c(&dir, "/wear");
        for (uint32_t i = 0; ok && i < out.files.len; ++i)
            ok = write_file(kly_sb_cstr(&dir), out.files.data[i].name, out.files.data[i].bytes.data, out.files.data[i].bytes.len, err,
                            errn);
    }
    if (ok) {
        snprintf(it->id, sizeof it->id, "%s", w.id);
        KlyStrBuf full = { 0 };
        kly_sb_appendf(&src, "assets/%s", it->rel);
        kly_path_join(&full, src_dir, name);
        mh_wear_licence_entry(&text, w.label, mh_wear_kind_name(w.kind), w.id, w.author, w.licence, kly_sb_cstr(&src),
                              kly_sb_cstr(&full), kly_sb_cstr(&extra));
        kly_sb_free(&full);
        set_str(&it->licence, kly_sb_cstr(&text));
        kly_sb_clear(&text);
        kly_sb_appendf(&text, "%s (character %s %s): %s, %s", w.label, mh_wear_kind_name(w.kind), w.id, w.author, w.licence);
        set_str(&it->credit, kly_sb_cstr(&text));
    }
    mh_wear_out_free(&out);
    kly_sb_free(&extra);
    kly_sb_free(&dir);
    kly_sb_free(&text);
    kly_sb_free(&src);
    return ok;
}

/* ---- the pass ---- */

bool ed_charsrc_sync(KlyEditor *ed, EdCharSrc *s, KlyAssetDb *db, bool force) {
    if (!s || !db) return false;
    if (!s->loaded) load_state(ed, s);
    kly_vec_foreach(SrcItem *, p, &s->items) (*p)->seen = false;
    bool any = false;
    for (uint32_t i = 0, n = kly_assets_count(db); i < n; ++i) {
        KlyAssetInfo info;
        if (!kly_assets_at(db, i, &info)) continue;
        int kind = source_kind(info.path);
        if (!kind) continue;
        SrcItem *it = find_item(s, info.path);
        if (!it) it = add_item(s, info.path, kind == 2);
        it->seen = true;
        any = true;
    }
    bool changed = false, removed = false;
    /* sources gone: their outputs go */
    for (uint32_t i = 0; i < s->items.len;) {
        SrcItem *it = s->items.data[i];
        if (it->seen) {
            i++;
            continue;
        }
        if (it->has_output) kly_log_info("editor: %s removed: its character %s %s goes", it->rel, it->wear ? "wear" : "part", it->id);
        removed |= it->has_output;
        remove_output(ed, it);
        item_free(it);
        kly_vec_remove_at(&s->items, i);
        changed = true;
    }
    /* (a failure may have been an id another, now gone, source had) */
    if (changed) kly_vec_foreach(SrcItem *, p, &s->items) if (!(*p)->ok) (*p)->key = 0;
    const CharBase *b = any ? (const CharBase *)ed_char_base(ed) : NULL;
    uint64_t base_hash = b ? kly_char_base_hash((const KlyCharBase *)b) : 0;
    bool outputs = false;
    kly_vec_foreach(SrcItem *, p, &s->items) {
        SrcItem *it = *p;
        if (!b) {
            if (strcmp(it->error, "no character base") != 0) {
                snprintf(it->error, sizeof it->error, "no character base");
                kly_log_error("editor: assets/%s: cannot compile without a character base (.klyto/cooked/character, "
                              "$KLY_CHAR_BASE_DIR or the install's share/klytotech/character)",
                              it->rel);
                it->ok = false;
                changed = true;
            }
            continue;
        }
        uint64_t key = fingerprint(db, it, base_hash);
        if (key == it->key && !force) {
            /* unchanged; an output deleted by hand is made again */
            if (!it->has_output || !it->ok || !it->id[0]) continue;
            KlyStrBuf f = { 0 };
            out_dir(ed, &f);
            kly_sb_appendf(&f, it->wear ? "/wear/%s.kwear" : "/parts/%s.kpb", it->id);
            bool there = kly_fs_exists(kly_sb_cstr(&f));
            kly_sb_free(&f);
            if (there) continue;
        }
        KlyStrBuf src = { 0 };
        kly_sb_appendf(&src, "%s/assets", ed->root);
        if (it->folder[0]) kly_sb_appendf(&src, "/%s", it->folder);
        char err[512] = "";
        it->note[0] = 0;
        s->compiles++;
        bool ok = it->wear ? compile_wear(ed, s, it, b, kly_sb_cstr(&src), err, sizeof err)
                           : compile_part(ed, s, it, b, kly_sb_cstr(&src), err, sizeof err);
        kly_sb_free(&src);
        it->key = key;
        it->ok = ok;
        changed = true;
        if (ok) {
            it->has_output = true;
            it->error[0] = 0;
            outputs = true;
            kly_log_info("editor: assets/%s: compiled the character %s \"%s\"", it->rel, it->wear ? "wear" : "part", it->id);
            if (it->note[0]) kly_log_warn("editor: assets/%s: %s", it->rel, it->note);
        } else {
            s->failures++;
            snprintf(it->error, sizeof it->error, "%s", err[0] ? err : "failed");
            kly_log_error("editor: assets/%s: %s%s", it->rel, it->error,
                          it->has_output ? " (the last good compile stays in use)" : "");
        }
    }
    if (changed) save_state(ed, s);
    if (outputs || removed) {
        /* the panel's library again: new items listed, characters re-baked */
        s->generation++;
        ed_char_library_reload(ed);
    }
    return outputs;
}

void ed_charsrc_forget(EdCharSrc *s, const char *rel) {
    if (!s || !rel) return;
    /* a reimport: the next pass compiles it whatever its fingerprint */
    SrcItem *it = find_item(s, rel);
    if (it) it->key = 0;
}

bool ed_charsrc_status(const EdCharSrc *s, const char *rel, EdCharSrcStatus *out) {
    memset(out, 0, sizeof *out);
    if (!s || !rel) return false;
    kly_vec_foreach(SrcItem *, p, &s->items) {
        const SrcItem *it = *p;
        if (strcmp(it->rel, rel) != 0) continue;
        out->wear = it->wear;
        out->compiled = it->ok;
        out->has_output = it->has_output;
        out->id = it->id;
        out->error = it->error[0] ? it->error : NULL;
        out->note = it->note[0] ? it->note : NULL;
        return true;
    }
    return false;
}

uint32_t ed_charsrc_stats(const EdCharSrc *s, uint32_t *failures, uint64_t *generation) {
    if (failures) *failures = s ? s->failures : 0;
    if (generation) *generation = s ? s->generation : 0;
    return s ? s->compiles : 0;
}
