/* klyto-charbase: compiles the character creator's base files from the
 * MakeHuman assets, and parts and wear against a base.
 *
 *   klyto-charbase <out-dir> --mh DIR --faceunits DIR --system DIR
 *                  [--wear-list FILE [--licences DIR]] [--parts DIR] [--emit-proxy-table FILE]
 *   klyto-charbase --base DIR [--parts SRC] [--wear SRC] [--out DIR]
 *                  [--emit-proxy-table FILE] [--emit-part-guide FILE]
 *
 * Writes <out-dir>/humanoid.kcbase (KCB2: mesh, UVs, skeleton, skin and
 * the core targets), humanoid_anatomy.kcbase (KCA2: the anatomy targets,
 * read by games only when a body needs them) and humanoid_young.kcbase
 * (KCY2: the baby-age corners, read only when young ages are on); see
 * docs/character-formats.md. The files are compiled at build time (`zig
 * build charbase`), never committed; the same packages give the same bytes
 * on every platform.
 *
 * With --wear-list, it converts the listed MakeHuman clothes and hair
 * from the --system package into <out-dir>/wear (docs/character-formats.md)
 * and writes their authors and licences to
 * <licences-dir>/makehuman-assets.txt.
 *
 * With --parts, it compiles each part source directory there
 * (assets/character/parts/<id>: part.kpart and its glb) against the base
 * into <out-dir>/parts/<id>.kpb. --emit-part-guide writes what the Blender
 * scripts that make those sources read (tools/blender/parts).
 *
 * With --base DIR (a base already built: its three files), --parts SRC and
 * --wear SRC compile a project's own items against it into --out DIR, as
 * the editor does on import: SRC is one source folder (a part.kpart with
 * its glb; a folder holding .mhclo files) or a folder of them. Parts go to
 * <out>/parts/<id>.kpb, wear to <out>/wear/<id>.kwear with its textures,
 * and every item's author and licence to <out>/licences.txt and a line
 * each to <out>/credits.txt (what the editor writes into
 * .klyto/cooked/character/project).
 *
 * --emit-proxy-table writes the stand-ins' rest table
 * (engine/character/char_proxy_rest.inc, committed) from the base just
 * compiled, or from the base files in --base DIR.
 *
 * A flag that doesn't apply to the mode is an error, never ignored. */
#include "kly/character.h"
#include "kly/fs.h"
#include "kly/mem.h"
#include "character/build/mh_build.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int usage(void) {
    fprintf(stderr, "usage: klyto-charbase <out-dir> --mh DIR --faceunits DIR --system DIR [--wear-list FILE [--licences DIR]] [--parts DIR] [--emit-proxy-table FILE]\n"
                    "       klyto-charbase --base DIR [--parts SRC] [--wear SRC] [--out DIR] [--emit-proxy-table FILE] [--emit-part-guide FILE]\n");
    return 2;
}

static int bad(const char *why) {
    fprintf(stderr, "klyto-charbase: %s\n", why);
    return usage();
}

static bool write_to(const char *dir, const char *name, const KlyCharBytes *bytes) {
    KlyStrBuf p = { 0 };
    kly_path_join(&p, dir, name);
    bool ok = kly_fs_write(kly_sb_cstr(&p), bytes->data, bytes->len);
    if (!ok) fprintf(stderr, "klyto-charbase: cannot write %s\n", kly_sb_cstr(&p));
    kly_sb_free(&p);
    return ok;
}

static bool write_text(const char *dir, const char *name, const KlyStrBuf *text) {
    KlyCharBytes b = { 0 };
    kly_vec_resize(&b, (uint32_t)text->len);
    if (text->len) memcpy(b.data, text->data, text->len);
    bool ok = write_to(dir, name, &b);
    kly_vec_free(&b);
    return ok;
}

/* The listed wear converted into out/wear, the licences into licences. */
static bool build_wear(const CharBase *b, const char *system, const char *list_path, const char *out, const char *licences) {
    size_t n = 0;
    char *list = kly_fs_read(list_path, &n);
    if (!list) {
        fprintf(stderr, "klyto-charbase: cannot read %s\n", list_path);
        return false;
    }
    MhWearOut w;
    char err[512];
    bool ok = mh_wear_convert(b, b->hash, system, list, n, &w, err, sizeof err);
    kly_free(list);
    if (!ok) {
        fprintf(stderr, "klyto-charbase: wear: %s\n", err);
        return false;
    }
    KlyStrBuf dir = { 0 };
    kly_path_join(&dir, out, "wear");
    ok = kly_fs_mkdirs(kly_sb_cstr(&dir));
    for (uint32_t i = 0; ok && i < w.files.len; ++i) ok = write_to(kly_sb_cstr(&dir), w.files.data[i].name, &w.files.data[i].bytes);
    if (ok && licences) ok = kly_fs_mkdirs(licences) && write_text(licences, "makehuman-assets.txt", &w.licences);
    if (ok) printf("klyto-charbase: wear: %u files, %llu bytes -> %s\n", w.files.len, (unsigned long long)w.total, kly_sb_cstr(&dir));
    else fprintf(stderr, "klyto-charbase: wear: cannot write %s\n", kly_sb_cstr(&dir));
    kly_sb_free(&dir);
    mh_wear_out_free(&w);
    return ok;
}

/* The part sources under src compiled into out/parts. */
static bool build_parts(const CharBase *b, const char *src, const char *out) {
    KlyStrBuf dir = { 0 };
    kly_path_join(&dir, out, "parts");
    char err[512];
    int32_t n = part_compile_dir(b, src, kly_sb_cstr(&dir), err, sizeof err);
    if (n < 0) fprintf(stderr, "klyto-charbase: parts: %s\n", err);
    else printf("klyto-charbase: parts: %d -> %s\n", n, kly_sb_cstr(&dir));
    kly_sb_free(&dir);
    return n >= 0;
}

static bool build_mh(const MhBuildDesc *d, const char *out, const char *wear_list, const char *licences, const char *parts) {
    KlyCharBytes core = { 0 }, anat = { 0 }, young = { 0 };
    char err[512];
    MhBuild mb;
    bool built = mh_build_run(d, &mb, err, sizeof err), ok = built;
    if (ok && !char_base2_save(mb.base, &core, &anat, &young)) {
        snprintf(err, sizeof err, "the base could not be written (a target out of range)");
        ok = false;
    }
    if (!ok) fprintf(stderr, "klyto-charbase: %s\n", err);
    /* the limb bend correctives' shapes fitted on the base as read back
     * (over its macro corners), and the base written again with them */
    if (ok && !mh_build_fit(&core, &anat, &young, err, sizeof err)) {
        fprintf(stderr, "klyto-charbase: %s\n", err);
        ok = false;
    }
    ok = ok && write_to(out, kly_char_base_file_names[0], &core) && write_to(out, kly_char_base_file_names[1], &anat) &&
         write_to(out, kly_char_base_file_names[2], &young);
    if (built) mh_build_free(&mb);
    if (ok) {
        /* read back, as the engine will: the wear and parts are made
         * against the base as read (its MakeHuman map included), as the
         * editor makes a project's own */
        CharBase *b = char_base2_load(core.data, core.len);
        if (b && b->bfit_n && b->mh_map && char_base2_load_extra(b, anat.data, anat.len) && char_base2_load_extra(b, young.data, young.len)) {
            printf("klyto-charbase: %u + %u vertices, %u quads, %u + %u + %u targets, %u + %u + %u bytes, hash %016llx -> %s\n",
                   b->nv, b->nh, b->nf, b->nt, b->nt_anatomy, b->nt_young, core.len, anat.len, young.len,
                   (unsigned long long)b->hash, out);
        } else {
            fprintf(stderr, "klyto-charbase: the base does not read back\n");
            ok = false;
        }
        if (ok && wear_list) ok = build_wear(b, d->system, wear_list, out, licences);
        if (ok && parts) ok = build_parts(b, parts, out);
        if (b) kly_char_base_free((KlyCharBase *)b);
    }
    kly_vec_free(&core);
    kly_vec_free(&anat);
    kly_vec_free(&young);
    return ok;
}

/* The base files in dir: the core, and with all, the anatomy and young
 * files too (what the editor bakes and compiles with). */
static CharBase *read_base(const char *base_dir, bool all) {
    KlyStrBuf p = { 0 };
    kly_path_join(&p, base_dir, kly_char_base_file_names[0]);
    CharBase *b = (CharBase *)kly_char_base_read(kly_sb_cstr(&p));
    if (!b) fprintf(stderr, "klyto-charbase: cannot read %s\n", kly_sb_cstr(&p));
    for (int i = 1; b && all && i < 3; ++i) {
        kly_sb_clear(&p);
        kly_path_join(&p, base_dir, kly_char_base_file_names[i]);
        size_t n = 0;
        char *d = kly_fs_read(kly_sb_cstr(&p), &n);
        if (!d || !char_base2_load_extra(b, d, n)) {
            fprintf(stderr, "klyto-charbase: cannot read %s (or it isn't the core's)\n", kly_sb_cstr(&p));
            kly_char_base_free((KlyCharBase *)b);
            b = NULL;
        }
        kly_free(d);
    }
    kly_sb_free(&p);
    return b;
}

static bool emit_proxy_table(const char *base_dir, const char *file) {
    CharBase *b = read_base(base_dir, false);
    if (!b) return false;
    CharProxyRest *r = kly_alloc(sizeof *r);
    char_proxy_rest_compute(b, r);
    KlyStrBuf text = { 0 };
    char_proxy_rest_emit(r, &text);
    bool ok = kly_fs_write(file, text.data, text.len);
    if (!ok) fprintf(stderr, "klyto-charbase: cannot write %s\n", file);
    else printf("klyto-charbase: stand-in table -> %s\n", file);
    kly_sb_free(&text);
    kly_free(r);
    kly_char_base_free((KlyCharBase *)b);
    return ok;
}

static bool emit_part_guide(const char *base_dir, const char *file) {
    CharBase *b = read_base(base_dir, false);
    if (!b) return false;
    KlyStrBuf text = { 0 };
    part_guide_write(b, &text);
    bool ok = kly_fs_write(file, text.data, text.len);
    if (!ok) fprintf(stderr, "klyto-charbase: cannot write %s\n", file);
    else printf("klyto-charbase: part guide -> %s\n", file);
    kly_sb_free(&text);
    kly_char_base_free((KlyCharBase *)b);
    return ok;
}

/* ---- a project's own parts and wear against an existing base ---- */

typedef struct Items {
    KlyStrBuf licences, credits;
    uint32_t parts, wear, listed;
} Items;

static bool ends_with(const char *s, const char *suffix) {
    size_t n = strlen(s), m = strlen(suffix);
    return n > m && !strcmp(s + n - m, suffix);
}

static bool is_part_dir(const char *dir) {
    KlyStrBuf p = { 0 };
    kly_path_join(&p, dir, "part.kpart");
    bool yes = kly_fs_exists(kly_sb_cstr(&p));
    kly_sb_free(&p);
    return yes;
}

static void credit(Items *it, const char *label, const char *what, const char *id, const char *author, const char *licence) {
    kly_sb_appendf(&it->credits, "%s (character %s %s): %s, %s\n", label, what, id, author, licence);
    it->listed++;
}

static bool one_part(const CharBase *b, const char *dir, const char *out, Items *it) {
    KlyStrBuf bytes = { 0 }, odir = { 0 };
    PartSourceInfo info;
    char err[512];
    bool ok = part_compile_ex(b, dir, &bytes, &info, err, sizeof err);
    if (!ok) fprintf(stderr, "klyto-charbase: %s: %s\n", dir, err);
    if (ok) {
        kly_path_join(&odir, out, "parts");
        char name[96];
        snprintf(name, sizeof name, "%s.kpb", info.id);
        KlyCharBytes cb = { 0 };
        kly_vec_resize(&cb, (uint32_t)bytes.len);
        memcpy(cb.data, bytes.data, bytes.len);
        ok = kly_fs_mkdirs(kly_sb_cstr(&odir)) && write_to(kly_sb_cstr(&odir), name, &cb);
        kly_vec_free(&cb);
    }
    if (ok) {
        const char *author = info.author[0] ? info.author : "not given", *licence = info.licence[0] ? info.licence : "not given";
        if (!info.licence[0]) fprintf(stderr, "klyto-charbase: warning: %s: part.kpart names no licence (licence \"...\" author=\"...\")\n", dir);
        kly_sb_appendf(&it->licences, "%s (part): %s\n  author: %s\n  licence: %s\n  source: %s\n\n", info.label, info.id, author, licence,
                       dir);
        credit(it, info.label, "part", info.id, author, licence);
        printf("klyto-charbase: part %s -> %s/%s.kpb\n", info.id, kly_sb_cstr(&odir), info.id);
        it->parts++;
    }
    kly_sb_free(&bytes);
    kly_sb_free(&odir);
    return ok;
}

static bool one_wear(const CharBase *b, const char *dir, const char *stem, const char *out, Items *it) {
    MhWearItem w;
    MhWearOut o = { 0 };
    KlyStrBuf extra = { 0 }, odir = { 0 }, clo = { 0 };
    char err[512] = "", note[256];
    bool ok = mh_wear_source(dir, stem, &w, &extra, note, sizeof note, err, sizeof err) &&
              mh_wear_convert_item(b, b->hash, dir, stem, &w, &o, err, sizeof err);
    if (!ok) fprintf(stderr, "klyto-charbase: %s/%s.mhclo: %s\n", dir, stem, err);
    if (ok) {
        if (note[0]) fprintf(stderr, "klyto-charbase: warning: %s: %s\n", dir, note);
        kly_path_join(&odir, out, "wear");
        ok = kly_fs_mkdirs(kly_sb_cstr(&odir));
        for (uint32_t i = 0; ok && i < o.files.len; ++i) ok = write_to(kly_sb_cstr(&odir), o.files.data[i].name, &o.files.data[i].bytes);
    }
    if (ok) {
        char file[200];
        snprintf(file, sizeof file, "%s.mhclo", stem);
        kly_path_join(&clo, dir, file);
        mh_wear_licence_entry(&it->licences, w.label, mh_wear_kind_name(w.kind), w.id, w.author, w.licence, kly_sb_cstr(&clo),
                              kly_sb_cstr(&clo), kly_sb_cstr(&extra));
        credit(it, w.label, mh_wear_kind_name(w.kind), w.id, w.author, w.licence);
        printf("klyto-charbase: wear %s (%s) -> %s\n", w.id, mh_wear_kind_name(w.kind), kly_sb_cstr(&odir));
        it->wear++;
    }
    mh_wear_out_free(&o);
    kly_sb_free(&extra);
    kly_sb_free(&odir);
    kly_sb_free(&clo);
    return ok;
}

/* src: one part folder, or a folder of them (in name order). */
static bool own_parts(const CharBase *b, const char *src, const char *out, Items *it) {
    if (!kly_fs_is_dir(src)) {
        fprintf(stderr, "klyto-charbase: --parts %s: not a folder\n", src);
        return false;
    }
    if (is_part_dir(src)) return one_part(b, src, out, it);
    KlyPathList names = { 0 };
    kly_fs_list(src, &names);
    bool ok = true;
    uint32_t before = it->parts;
    KlyStrBuf d = { 0 };
    for (uint32_t i = 0; ok && i < names.len; ++i) {
        kly_sb_clear(&d);
        kly_path_join(&d, src, names.data[i]);
        if (kly_fs_is_dir(kly_sb_cstr(&d)) && is_part_dir(kly_sb_cstr(&d))) ok = one_part(b, kly_sb_cstr(&d), out, it);
    }
    kly_sb_free(&d);
    kly_fs_list_free(&names);
    if (ok && it->parts == before) {
        fprintf(stderr, "klyto-charbase: --parts %s: no part.kpart in it or in its folders\n", src);
        ok = false;
    }
    return ok;
}

/* The .mhclo files in dir and, below it, in name order. */
static bool wear_tree(const CharBase *b, const char *dir, const char *out, Items *it, uint32_t depth) {
    KlyPathList names = { 0 };
    kly_fs_list(dir, &names);
    bool ok = true;
    KlyStrBuf d = { 0 };
    for (uint32_t i = 0; ok && i < names.len; ++i) {
        const char *n = names.data[i];
        if (n[0] == '.') continue;
        kly_sb_clear(&d);
        kly_path_join(&d, dir, n);
        if (kly_fs_is_dir(kly_sb_cstr(&d))) {
            if (depth < 8) ok = wear_tree(b, kly_sb_cstr(&d), out, it, depth + 1);
        } else if (ends_with(n, ".mhclo")) {
            char stem[160];
            snprintf(stem, sizeof stem, "%.*s", (int)(strlen(n) - 6), n);
            ok = one_wear(b, dir, stem, out, it);
        }
    }
    kly_sb_free(&d);
    kly_fs_list_free(&names);
    return ok;
}

static bool own_wear(const CharBase *b, const char *src, const char *out, Items *it) {
    if (!kly_fs_is_dir(src)) {
        fprintf(stderr, "klyto-charbase: --wear %s: not a folder\n", src);
        return false;
    }
    uint32_t before = it->wear;
    bool ok = wear_tree(b, src, out, it, 0);
    if (ok && it->wear == before) {
        fprintf(stderr, "klyto-charbase: --wear %s: no .mhclo in it or below it\n", src);
        ok = false;
    }
    return ok;
}

static bool build_own(const char *base_dir, const char *parts, const char *wear, const char *out) {
    CharBase *b = read_base(base_dir, true);
    if (!b) return false;
    if (wear && !b->mh_map) {
        fprintf(stderr, "klyto-charbase: %s has no MakeHuman vertex map (a base older than version %d): build it again\n", base_dir,
                KLY_CHAR_BASE_VERSION);
        kly_char_base_free((KlyCharBase *)b);
        return false;
    }
    Items it = { 0 };
    kly_sb_append_c(&it.licences, "The project's own character parts and wear (compiled from its assets folder), with their authors\n"
                                  "and licences:\n\n");
    bool ok = kly_fs_mkdirs(out);
    if (!ok) fprintf(stderr, "klyto-charbase: cannot create %s\n", out);
    ok = ok && (!parts || own_parts(b, parts, out, &it));
    ok = ok && (!wear || own_wear(b, wear, out, &it));
    if (ok && it.listed) ok = write_text(out, KLY_CHAR_PROJECT_LICENCES_FILE, &it.licences) && write_text(out, KLY_CHAR_PROJECT_CREDITS_FILE, &it.credits);
    if (ok) printf("klyto-charbase: %u parts, %u wear items against %016llx -> %s\n", it.parts, it.wear, (unsigned long long)b->hash, out);
    kly_sb_free(&it.licences);
    kly_sb_free(&it.credits);
    kly_char_base_free((KlyCharBase *)b);
    return ok;
}

/* ---- arguments ---- */

typedef struct Flag {
    const char *name;
    const char **value;
} Flag;

int main(int argc, char **argv) {
    const char *out = NULL, *base = NULL, *proxy = NULL, *parts = NULL, *guide = NULL, *wear = NULL, *out_flag = NULL;
    MhBuildDesc mh = { 0 };
    const char *wear_list = NULL, *licences = NULL;
    const Flag flags[] = { { "--mh", &mh.mh },
                           { "--faceunits", &mh.faceunits },
                           { "--system", &mh.system },
                           { "--wear-list", &wear_list },
                           { "--licences", &licences },
                           { "--base", &base },
                           { "--emit-proxy-table", &proxy },
                           { "--parts", &parts },
                           { "--wear", &wear },
                           { "--out", &out_flag },
                           { "--emit-part-guide", &guide } };
    for (int i = 1; i < argc; ++i) {
        const Flag *f = NULL;
        for (size_t k = 0; k < sizeof flags / sizeof flags[0]; ++k)
            if (!strcmp(argv[i], flags[k].name)) f = &flags[k];
        if (f) {
            char why[160];
            if (i + 1 >= argc) {
                snprintf(why, sizeof why, "%s needs a value", f->name);
                return bad(why);
            }
            if (*f->value) {
                snprintf(why, sizeof why, "%s given twice", f->name);
                return bad(why);
            }
            *f->value = argv[++i];
        } else if (argv[i][0] == '-') {
            char why[160];
            snprintf(why, sizeof why, "unknown flag %s", argv[i]);
            return bad(why);
        } else if (!out) {
            out = argv[i];
        } else {
            return bad("one output folder only");
        }
    }
    if (base) {
        /* an existing base: its tables, or a project's own items */
        if (out) return bad("--base reads an existing base: give the output folder as --out DIR, not as an argument");
        if (mh.mh || mh.faceunits || mh.system || wear_list || licences)
            return bad("--mh, --faceunits, --system, --wear-list and --licences build a new base: not with --base");
        if ((parts || wear) && !out_flag) return bad("--parts and --wear with --base need --out DIR");
        if (out_flag && !parts && !wear) return bad("--out with --base is for --parts or --wear");
        if (!parts && !wear && !proxy && !guide) return bad("--base needs --parts, --wear, --emit-proxy-table or --emit-part-guide");
        bool ok = (!(parts || wear) || build_own(base, parts, wear, out_flag)) && (!proxy || emit_proxy_table(base, proxy)) &&
                  (!guide || emit_part_guide(base, guide));
        return ok ? 0 : 1;
    }
    if (out_flag) return bad("--out is for --base: a new base's folder is the first argument");
    if (wear) return bad("--wear compiles a project's own clothes against an existing base: use it with --base (the starter wear is --wear-list)");
    if (guide) return bad("--emit-part-guide reads an existing base: use it with --base");
    if (!out || !mh.mh) return bad("a new base needs an output folder and --mh DIR");
    if (wear_list && !mh.system) return bad("--wear-list converts from the system package: give --system DIR");
    if (licences && !wear_list) return bad("--licences lists the converted wear's licences: give --wear-list FILE");
    if (!kly_fs_mkdirs(out)) {
        fprintf(stderr, "klyto-charbase: cannot create %s\n", out);
        return 1;
    }
    if (licences && !kly_fs_mkdirs(licences)) {
        fprintf(stderr, "klyto-charbase: cannot create %s\n", licences);
        return 1;
    }
    if (!build_mh(&mh, out, wear_list, licences, parts)) return 1;
    if (proxy && !emit_proxy_table(out, proxy)) return 1;
    return 0;
}
