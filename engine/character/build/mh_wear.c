/* Authored wear: MakeHuman .mhclo assets converted into wear/<id>.kwear
 * files (KCW1, char_wear.c) and their textures, copied beside them as PNG
 * files named <id>_diffuse.png, <id>_normal.png and <id>_opacity.png.
 *
 * Each item is the asset's .mhclo bindings and OBJ faces (mh_asset_read and
 * mh_asset_mesh), its delete_verts as the body faces it hides (a face with
 * any deleted corner), its z_depth as the layer, and the textures its
 * .mhmat names (diffuseTexture, normalmapTexture, transparencymapTexture).
 * An item converts against a base alone: the .mhclo's original vertex
 * numbers go through the base's MakeHuman vertex map (its MHMAP chunk), so
 * a cooked base converts an item to the same bytes the full build does.
 *
 * The starter items (tools/charbase/wear.list, from the MakeHuman system
 * package) take their label, author and licence from the package's
 * manifest.json; the licences text lists every item with them and the
 * copyright lines of its .mhclo header, after the base's sources and the
 * system meshes it carries (eyes, teeth, tongue, eyelashes). A project's
 * own item (mh_wear_source) takes them from a `licence` file beside its
 * .mhclo. */
#include "mh_build.h"
#include "kly/fs.h"

#include <stdio.h>
#include <string.h>

#define FAIL(...)                                         \
    do {                                                  \
        if (err) snprintf(err, errn, __VA_ARGS__);        \
        goto fail;                                        \
    } while (0)

void mh_wear_out_free(MhWearOut *o) {
    for (uint32_t i = 0; i < o->files.len; ++i) kly_vec_free(&o->files.data[i].bytes);
    kly_vec_free(&o->files);
    kly_sb_free(&o->licences);
    memset(o, 0, sizeof *o);
}

static const char *const g_kinds[KLY_CHAR_WEAR_KIND_COUNT] = { "clothing", "hair", "eyebrows", "eyelashes" };

const char *mh_wear_kind_name(int kind) { return kind >= 0 && kind < KLY_CHAR_WEAR_KIND_COUNT ? g_kinds[kind] : "clothing"; }

int mh_wear_kind_find(const char *name) {
    for (int k = 0; name && k < KLY_CHAR_WEAR_KIND_COUNT; ++k)
        if (!strcmp(name, g_kinds[k])) return k;
    return -1;
}

/* The next whitespace-separated word of [*p, end) on the current line. */
static bool word(const char **p, const char *end, char *out, size_t cap) {
    while (*p < end && (**p == ' ' || **p == '\t' || **p == '\r')) (*p)++;
    const char *s = *p;
    while (*p < end && **p != ' ' && **p != '\t' && **p != '\r' && **p != '\n') (*p)++;
    size_t n = (size_t)(*p - s);
    if (!n || n >= cap) return false;
    memcpy(out, s, n);
    out[n] = 0;
    return true;
}

/* manifest.json's entry for asset folder `name` (NULL if none). */
static const MhJson *manifest_entry(const MhJson *man, const char *name) {
    const MhJson *assets = mh_json_get(man, "assets");
    for (uint32_t i = 0; assets && assets->kind == MJ_ARR && i < assets->n; ++i) {
        const MhJson *id = mh_json_get(&assets->items[i], "id");
        if (id && id->kind == MJ_STR && !strcmp(id->str, name)) return &assets->items[i];
    }
    return NULL;
}

static const char *json_str(const MhJson *o, const char *key, const char *def) {
    const MhJson *v = o ? mh_json_get(o, key) : NULL;
    return v && v->kind == MJ_STR && v->str[0] ? v->str : def;
}

static void add_file(MhWearOut *o, const char *name, const void *data, size_t n) {
    MhWearFile *f = kly_vec_push_zero(&o->files);
    snprintf(f->name, sizeof f->name, "%s", name);
    kly_vec_resize(&f->bytes, (uint32_t)n);
    if (n) memcpy(f->bytes.data, data, n);
    o->total += n;
}

/* The texture the .mhmat names under key, copied as <id>_<role>.png into
 * name ("" when the material names none). */
static bool texture(const char *mat, size_t mat_n, const char *dir, const char *key, const char *id, const char *role,
                    MhWearOut *o, char *name, size_t cap, char *err, size_t errn) {
    name[0] = 0;
    size_t kn = strlen(key);
    for (const char *p = mat, *end = mat + mat_n; p < end;) {
        const char *e = memchr(p, '\n', (size_t)(end - p));
        if (!e) e = end;
        const char *q = p;
        p = e < end ? e + 1 : end;
        while (q < e && (*q == ' ' || *q == '\t')) q++;
        if ((size_t)(e - q) <= kn || memcmp(q, key, kn) != 0 || (q[kn] != ' ' && q[kn] != '\t')) continue;
        q += kn;
        char file[160];
        if (!word(&q, e, file, sizeof file) || strchr(file, '/') || strchr(file, '\\')) {
            if (err) snprintf(err, errn, "%s: bad %s line", id, key);
            return false;
        }
        KlyStrBuf path = { 0 };
        kly_path_join(&path, dir, file);
        size_t n = 0;
        char *d = kly_fs_read(kly_sb_cstr(&path), &n);
        bool png = d && n > 8 && !memcmp(d, "\x89PNG\r\n\x1a\n", 8);
        if (!png && err) snprintf(err, errn, "%s: texture %s missing or not a PNG", id, kly_sb_cstr(&path));
        kly_sb_free(&path);
        if (png) {
            snprintf(name, cap, "%s_%s.png", id, role);
            add_file(o, name, d, n);
        }
        kly_free(d);
        return png;
    }
    return true;
}

/* The asset's folder name: rel's last directory. */
static void folder_of(const char *rel, char *out, size_t cap) {
    const char *slash = strrchr(rel, '/');
    if (!slash) {
        snprintf(out, cap, "%s", rel);
        return;
    }
    const char *s = slash;
    while (s > rel && s[-1] != '/') s--;
    snprintf(out, cap, "%.*s", (int)(slash - s), s);
}

void mh_wear_licence_entry(KlyStrBuf *out, const char *label, const char *kind, const char *id, const char *author,
                           const char *licence, const char *source, const char *mhclo_path, const char *extra) {
    kly_sb_appendf(out, "%s (%s): %s\n  author: %s\n  licence: %s\n  source: %s\n", label, kind, id, author, licence, source);
    size_t cn = 0;
    char *clo = mhclo_path ? kly_fs_read(mhclo_path, &cn) : NULL;
    for (const char *p = clo, *end = clo ? clo + cn : NULL; p && p < end;) {
        const char *ln = memchr(p, '\n', (size_t)(end - p));
        if (!ln) ln = end;
        const char *q = p;
        p = ln < end ? ln + 1 : end;
        while (q < ln && (*q == '#' || *q == ' ')) q++;
        size_t len = (size_t)(ln - q);
        while (len && q[len - 1] == '\r') len--;
        if (len > 10 && !memcmp(q, "Copyright", 9)) kly_sb_appendf(out, "  %.*s\n", (int)len, q);
    }
    kly_free(clo);
    /* the item's own notes (a licence file's other lines) */
    for (const char *p = extra, *end = extra ? extra + strlen(extra) : NULL; p && p < end;) {
        const char *ln = memchr(p, '\n', (size_t)(end - p));
        if (!ln) ln = end;
        if (ln > p) kly_sb_appendf(out, "  %.*s\n", (int)(ln - p), p);
        p = ln < end ? ln + 1 : end;
    }
    kly_sb_appendf(out, "\n");
}

/* A starter item's lines in the licences text: its label, kind, id,
 * author, licence and source, and the copyright lines of its .mhclo
 * header. */
static void licence_entry(MhWearOut *o, const char *root, const char *label, const char *kind, const char *id, const char *author,
                          const char *licence, const char *rel) {
    KlyStrBuf path = { 0 }, src = { 0 };
    char file[200];
    snprintf(file, sizeof file, "%s.mhclo", rel);
    kly_path_join(&path, root, file);
    kly_sb_appendf(&src, "assets/%s.mhclo", rel);
    mh_wear_licence_entry(&o->licences, label, kind, id, author, licence, kly_sb_cstr(&src), kly_sb_cstr(&path), NULL);
    kly_sb_free(&path);
    kly_sb_free(&src);
}

bool mh_wear_convert_item(const CharBase *b, uint64_t core_hash, const char *dir, const char *stem, MhWearItem *it, MhWearOut *o,
                          char *err, size_t errn) {
    const char *id = it->id;
    MhAsset a = { 0 };
    CharSysMesh m = { 0 };
    CharWear w = { 0 };
    char *mat = NULL;
    KlyStrBuf path = { 0 }, bytes = { 0 };
    uint8_t *del = NULL;
    U32Vec hide = { 0 };
    /* the base first: without its map no item converts, whatever it is */
    if (!b->mh_map || !b->mh_no) FAIL("the base has no MakeHuman vertex map (MHMAP): build it again with klyto-charbase");
    if (!kly_char_id_valid(id, KLY_CHAR_WEAR_ID_MAX)) FAIL("bad id \"%s\" (a-z, 0-9 and _)", id);
    if (it->kind < 0 || it->kind >= KLY_CHAR_WEAR_KIND_COUNT) FAIL("%s: unknown kind", id);
    if (!mh_asset_read(dir, stem, b->mh_map, b->mh_no, b->v0, NULL, &a, err, errn)) goto fail;
    if (!mh_asset_mesh(b, &a, NULL, -1, -1, &m)) FAIL("%s: no faces", id);
    /* hidden body faces: any corner in delete_verts */
    del = kly_calloc(b->nv ? b->nv : 1, 1);
    for (uint32_t i = 0; i < a.clo.del.len; ++i) {
        uint32_t v = a.clo.del.data[i];
        if (v < b->mh_no && b->mh_map[v] >= 0 && (uint32_t)b->mh_map[v] < b->nv) del[b->mh_map[v]] = 1;
    }
    for (uint32_t f = 0; f < b->nf; ++f) {
        const uint32_t *q = &b->quads[4 * f];
        if (del[q[0]] | del[q[1]] | del[q[2]] | del[q[3]]) kly_vec_push(&hide, f);
    }
    /* the description (what the caller left empty: the .mhclo's name,
     * MakeHuman and CC0, as the system package's are) */
    if (!it->label[0]) snprintf(it->label, sizeof it->label, "%s", a.clo.name[0] ? a.clo.name : id);
    if (!it->author[0]) snprintf(it->author, sizeof it->author, "MakeHuman");
    if (!it->licence[0]) snprintf(it->licence, sizeof it->licence, "CC0");
    KlyCharWearDesc *d = &w.desc;
    snprintf(d->id, sizeof d->id, "%s", id);
    snprintf(d->label, sizeof d->label, "%s", it->label);
    d->kind = (uint8_t)it->kind;
    d->layer = (uint8_t)(a.clo.z_depth < 0 ? 0 : a.clo.z_depth);
    snprintf(d->author, sizeof d->author, "%s", it->author);
    snprintf(d->licence, sizeof d->licence, "%s", it->licence);
    d->core_hash = core_hash;
    if (a.clo.material[0]) {
        kly_path_join(&path, dir, a.clo.material);
        size_t n = 0;
        mat = kly_fs_read(kly_sb_cstr(&path), &n);
        if (!mat) FAIL("%s: cannot read %s", id, kly_sb_cstr(&path));
        /* textures sit beside the material */
        char mdir[512];
        snprintf(mdir, sizeof mdir, "%s", kly_sb_cstr(&path));
        char *ms = strrchr(mdir, '/');
        if (ms) *ms = 0;
        if (!texture(mat, n, mdir, "diffuseTexture", id, "diffuse", o, d->diffuse, sizeof d->diffuse, err, errn) ||
            !texture(mat, n, mdir, "normalmapTexture", id, "normal", o, d->normal, sizeof d->normal, err, errn) ||
            !texture(mat, n, mdir, "transparencymapTexture", id, "opacity", o, d->opacity, sizeof d->opacity, err, errn))
            goto fail;
    }
    /* the item's file */
    w.scale = m.scale;
    w.nv = m.nv, w.ntri = m.ntri, w.nhide = hide.len;
    w.bind = m.bind, w.uv = m.uv, w.tri = m.tri, w.hide = hide.data;
    char_wear_write(&w, &bytes);
    {
        /* what the engine reads back: the item must load */
        const char *why = NULL;
        CharWear *back = char_wear_load(bytes.data, bytes.len, core_hash, b->nv + b->nh, b->nf, &why);
        char_wear_free(back);
        if (!back) FAIL("%s: the converted item doesn't read back (%s)", id, why ? why : "invalid");
    }
    char name[96];
    snprintf(name, sizeof name, "%s.kwear", id);
    add_file(o, name, bytes.data, bytes.len);
    kly_free(mat);
    kly_free(del);
    kly_vec_free(&hide);
    kly_sb_free(&path);
    kly_sb_free(&bytes);
    kly_free(m.bind);
    kly_free(m.uv);
    kly_free(m.tri);
    mh_asset_free(&a);
    return true;
fail:
    kly_free(mat);
    kly_free(del);
    kly_vec_free(&hide);
    kly_sb_free(&path);
    kly_sb_free(&bytes);
    kly_free(m.bind);
    kly_free(m.uv);
    kly_free(m.tri);
    mh_asset_free(&a);
    return false;
}

bool mh_wear_convert(const CharBase *b, uint64_t core_hash, const char *system_dir, const char *list, size_t list_len,
                     MhWearOut *out, char *err, size_t errn) {
    memset(out, 0, sizeof *out);
    KlyStrBuf root = { 0 }, mpath = { 0 }, dir = { 0 };
    MhJson man = { 0 };
    bool have_man = false;
    char *mtext = NULL;
    kly_path_join(&root, system_dir, "assets");
    if (!kly_fs_is_dir(kly_sb_cstr(&root))) {
        kly_sb_clear(&root);
        kly_sb_append(&root, kly_str(system_dir));
    }
    kly_path_join(&mpath, system_dir, "manifest.json");
    size_t mn = 0;
    mtext = kly_fs_read(kly_sb_cstr(&mpath), &mn);
    if (mtext) {
        have_man = mh_json_parse(mtext, mn, &man);
        if (!have_man) FAIL("%s: invalid JSON", kly_sb_cstr(&mpath));
    }
    kly_sb_appendf(&out->licences,
                   "MakeHuman assets in Klytotech's character files (share/klytotech/character).\n\n"
                   "The base body (humanoid.kcbase, humanoid_anatomy.kcbase, humanoid_young.kcbase) is built from the\n"
                   "MakeHuman 1.x base mesh, targets, skeleton and skin weights (The MakeHuman team,\n"
                   "https://github.com/makehumancommunity/makehuman, assets CC0 1.0) and the face units of the\n"
                   "MakeHuman extra targets (faceunits01, The MakeHuman community,\n"
                   "https://github.com/makehumancommunity/extra-targets, CC0 1.0).\n\n"
                   "From the MakeHuman system assets package (CC0 1.0): the meshes the base carries (eyes, teeth,\n"
                   "tongue, eyelashes) and the wear converted into share/klytotech/character/wear. Each item, its\n"
                   "author and licence:\n\n");
    /* the system meshes in the base (mh_system.c) */
    static const char *const sys[][3] = { { "eyes", "high-poly", "eyes/high-poly/high-poly" },
                                          { "teeth", "teeth_base", "teeth/teeth_base/teeth_base" },
                                          { "tongue", "tongue01", "tongue/tongue01/tongue01" },
                                          { "eyelashes", "eyelashes01", "eyelashes/eyelashes01/eyelashes01" } };
    for (size_t i = 0; i < sizeof sys / sizeof sys[0]; ++i) {
        const MhJson *e = have_man ? manifest_entry(&man, sys[i][1]) : NULL;
        char kind[48];
        snprintf(kind, sizeof kind, "%s, in the base", sys[i][0]);
        licence_entry(out, kly_sb_cstr(&root), json_str(e, "name", sys[i][1]), kind, sys[i][1], json_str(e, "author", "MakeHuman"),
                      json_str(e, "license", "CC0"), sys[i][2]);
    }
    uint32_t lineno = 0;
    for (const char *p = list, *end = list + list_len; p < end;) {
        const char *e = memchr(p, '\n', (size_t)(end - p));
        if (!e) e = end;
        const char *q = p;
        p = e < end ? e + 1 : end;
        lineno++;
        while (q < e && (*q == ' ' || *q == '\t' || *q == '\r')) q++;
        if (q == e || *q == '#') continue;
        char id[KLY_CHAR_WEAR_ID_MAX], kw[32], rel[160], extra[8];
        if (!word(&q, e, id, sizeof id) || !word(&q, e, kw, sizeof kw) || !word(&q, e, rel, sizeof rel) || word(&q, e, extra, sizeof extra))
            FAIL("wear.list:%u: expected \"<id> <kind> <asset>\"", lineno);
        if (!kly_char_id_valid(id, KLY_CHAR_WEAR_ID_MAX)) FAIL("wear.list:%u: bad id \"%s\" (a-z, 0-9, _)", lineno, id);
        int kind = mh_wear_kind_find(kw);
        if (kind < 0) FAIL("wear.list:%u: unknown kind \"%s\"", lineno, kw);
        if (strstr(rel, "..") || rel[0] == '/') FAIL("wear.list:%u: bad asset path", lineno);
        for (uint32_t i = 0; i < out->files.len; ++i) {
            char want[96];
            snprintf(want, sizeof want, "%s.kwear", id);
            if (!strcmp(out->files.data[i].name, want)) FAIL("wear.list:%u: id \"%s\" listed twice", lineno, id);
        }
        /* the item as the manifest describes it, from the folder of its .mhclo */
        char folder[96];
        folder_of(rel, folder, sizeof folder);
        const MhJson *me = have_man ? manifest_entry(&man, folder) : NULL;
        MhWearItem it = { .kind = kind };
        snprintf(it.id, sizeof it.id, "%s", id);
        snprintf(it.label, sizeof it.label, "%s", json_str(me, "name", ""));
        snprintf(it.author, sizeof it.author, "%s", json_str(me, "author", ""));
        snprintf(it.licence, sizeof it.licence, "%s", json_str(me, "license", ""));
        const char *slash = strrchr(rel, '/');
        kly_sb_clear(&dir);
        if (slash) {
            char sub[160];
            snprintf(sub, sizeof sub, "%.*s", (int)(slash - rel), rel);
            kly_path_join(&dir, kly_sb_cstr(&root), sub);
        } else {
            kly_sb_append(&dir, kly_str(kly_sb_cstr(&root)));
        }
        if (!mh_wear_convert_item(b, core_hash, kly_sb_cstr(&dir), slash ? slash + 1 : rel, &it, out, err, errn)) goto fail;
        licence_entry(out, kly_sb_cstr(&root), it.label, g_kinds[kind], id, it.author, it.licence, rel);
    }
    if (have_man) mh_json_free(&man);
    kly_free(mtext);
    kly_sb_free(&root);
    kly_sb_free(&mpath);
    kly_sb_free(&dir);
    return true;
fail:
    if (have_man) mh_json_free(&man);
    kly_free(mtext);
    kly_sb_free(&root);
    kly_sb_free(&mpath);
    kly_sb_free(&dir);
    mh_wear_out_free(out);
    return false;
}

/* ---- a project's own item ---- */

static bool ieq_prefix(const char *s, const char *end, const char *word_) {
    size_t n = strlen(word_);
    if ((size_t)(end - s) < n) return false;
    for (size_t i = 0; i < n; ++i) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != word_[i]) return false;
    }
    return true;
}

/* A line's value after "key" (case-insensitive) and a ':' or spaces, trimmed. */
static bool key_value(const char *s, const char *e, const char *key, char *out, size_t cap) {
    if (!ieq_prefix(s, e, key)) return false;
    s += strlen(key);
    if (s < e && *s != ':' && *s != ' ' && *s != '\t') return false;
    while (s < e && (*s == ':' || *s == ' ' || *s == '\t')) s++;
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) e--;
    if (e == s) return false;
    snprintf(out, cap, "%.*s", (int)(e - s), s);
    return true;
}

/* The kind a word names (hair, eyebrow(s), eyelash(es)), else -1. */
static int kind_word(const char *s, const char *e) {
    if (ieq_prefix(s, e, "hair")) return KLY_CHAR_WEAR_HAIR;
    if (ieq_prefix(s, e, "eyebrow")) return KLY_CHAR_WEAR_EYEBROWS;
    if (ieq_prefix(s, e, "eyelash")) return KLY_CHAR_WEAR_EYELASHES;
    return -1;
}

bool mh_wear_source(const char *dir, const char *stem, MhWearItem *it, KlyStrBuf *extra, char *note, size_t noten, char *err,
                    size_t errn) {
    memset(it, 0, sizeof *it);
    it->kind = -1;
    if (note && noten) note[0] = 0;
    if (!kly_char_id_valid(stem, KLY_CHAR_WEAR_ID_MAX)) {
        if (err) snprintf(err, errn, "%s.mhclo: the file's name is the item's id: lowercase a-z, 0-9 and _ only, under %u characters",
                          stem, KLY_CHAR_WEAR_ID_MAX);
        return false;
    }
    snprintf(it->id, sizeof it->id, "%s", stem);
    /* the .mhclo: its name and tags */
    KlyStrBuf path = { 0 };
    char file[200];
    snprintf(file, sizeof file, "%s.mhclo", stem);
    kly_path_join(&path, dir, file);
    size_t n = 0;
    char *clo = kly_fs_read(kly_sb_cstr(&path), &n);
    if (!clo) {
        if (err) snprintf(err, errn, "cannot read %s", kly_sb_cstr(&path));
        kly_sb_free(&path);
        return false;
    }
    int tag_kind = -1;
    for (const char *p = clo, *end = clo + n; p < end;) {
        const char *e = memchr(p, '\n', (size_t)(end - p));
        if (!e) e = end;
        char v[KLY_CHAR_LABEL_MAX];
        if (key_value(p, e, "tag", v, sizeof v) && tag_kind < 0) tag_kind = kind_word(v, v + strlen(v));
        p = e < end ? e + 1 : end;
    }
    kly_free(clo);
    /* the licence file beside it: "licence:", "author:", "label:", "kind:"
     * lines; any other line goes into the licences text as it is */
    static const char *const names[] = { "licence", "licence.txt", "license", "license.txt", "LICENCE", "LICENSE" };
    char *lic = NULL;
    size_t ln = 0;
    for (size_t i = 0; !lic && i < sizeof names / sizeof names[0]; ++i) {
        kly_sb_clear(&path);
        kly_path_join(&path, dir, names[i]);
        if (!kly_fs_is_dir(kly_sb_cstr(&path))) lic = kly_fs_read(kly_sb_cstr(&path), &ln);
    }
    bool ok = true;
    for (const char *p = lic, *end = lic ? lic + ln : NULL; ok && p && p < end;) {
        const char *e = memchr(p, '\n', (size_t)(end - p));
        if (!e) e = end;
        const char *s = p;
        p = e < end ? e + 1 : end;
        while (s < e && (*s == ' ' || *s == '\t')) s++;
        const char *t = e;
        while (t > s && (t[-1] == ' ' || t[-1] == '\t' || t[-1] == '\r')) t--;
        if (s == t || *s == '#') continue;
        char kw[32];
        if (key_value(s, t, "licence", it->licence, sizeof it->licence) || key_value(s, t, "license", it->licence, sizeof it->licence) ||
            key_value(s, t, "author", it->author, sizeof it->author) || key_value(s, t, "label", it->label, sizeof it->label))
            continue;
        if (key_value(s, t, "kind", kw, sizeof kw)) {
            it->kind = mh_wear_kind_find(kw);
            if (it->kind < 0) {
                if (err) snprintf(err, errn, "%s: kind \"%s\": clothing, hair, eyebrows or eyelashes", kly_sb_cstr(&path), kw);
                ok = false;
            }
            continue;
        }
        if (extra) kly_sb_appendf(extra, "%.*s\n", (int)(t - s), s);
    }
    kly_free(lic);
    /* the kind: the licence file's, a tag's, else the folder's or its
     * parent's name (hair/, eyebrows/, eyelashes/), else clothing */
    if (ok && it->kind < 0) it->kind = tag_kind;
    if (ok && it->kind < 0) {
        const char *e = dir + strlen(dir);
        while (e > dir && e[-1] == '/') e--;
        for (int up = 0; up < 2 && it->kind < 0 && e > dir; ++up) {
            const char *s = e;
            while (s > dir && s[-1] != '/' && s[-1] != '\\') s--;
            it->kind = kind_word(s, e);
            e = s;
            while (e > dir && (e[-1] == '/' || e[-1] == '\\')) e--;
        }
    }
    if (ok && it->kind < 0) it->kind = KLY_CHAR_WEAR_CLOTHING;
    if (ok && !it->licence[0]) {
        snprintf(it->licence, sizeof it->licence, "not given");
        if (note && noten)
            snprintf(note, noten, "no licence beside %s.mhclo: add a `licence` file with lines such as \"licence: CC0 1.0\" and "
                                  "\"author: Your Name\"",
                     stem);
    }
    if (ok && !it->author[0]) snprintf(it->author, sizeof it->author, "not given");
    kly_sb_free(&path);
    return ok;
}
