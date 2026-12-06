/* Authored wear: the starter items of the MakeHuman system package
 * (tools/charbase/wear.list) converted into wear/<id>.kwear files (KCW1,
 * char_wear.c) and their textures, copied beside them as PNG files named
 * <id>_diffuse.png, <id>_normal.png and <id>_opacity.png.
 *
 * Each item is the asset's .mhclo bindings and OBJ faces (mh_asset_read and
 * mh_asset_mesh), its delete_verts as the body faces it hides (a face with
 * any deleted corner), its z_depth as the layer, and the textures its
 * .mhmat names (diffuseTexture, normalmapTexture, transparencymapTexture).
 * The label, author and licence come from the package's manifest.json; the
 * licences text lists every item with them and the copyright lines of its
 * .mhclo header, after the base's sources and the system meshes it
 * carries (eyes, teeth, tongue, eyelashes). */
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

/* An item's lines in the licences text: its label, kind, id, author,
 * licence and source, and the copyright lines of its .mhclo header. */
static void licence_entry(MhWearOut *o, const char *root, const char *label, const char *kind, const char *id, const char *author,
                          const char *licence, const char *rel) {
    kly_sb_appendf(&o->licences, "%s (%s): %s\n  author: %s\n  licence: %s\n  source: assets/%s.mhclo\n", label, kind, id, author,
                   licence, rel);
    KlyStrBuf path = { 0 };
    char file[200];
    snprintf(file, sizeof file, "%s.mhclo", rel);
    kly_path_join(&path, root, file);
    size_t cn = 0;
    char *clo = kly_fs_read(kly_sb_cstr(&path), &cn);
    for (const char *p = clo, *end = clo ? clo + cn : NULL; p && p < end;) {
        const char *ln = memchr(p, '\n', (size_t)(end - p));
        if (!ln) ln = end;
        const char *q = p;
        p = ln < end ? ln + 1 : end;
        while (q < ln && (*q == '#' || *q == ' ')) q++;
        size_t len = (size_t)(ln - q);
        while (len && q[len - 1] == '\r') len--;
        if (len > 10 && !memcmp(q, "Copyright", 9)) kly_sb_appendf(&o->licences, "  %.*s\n", (int)len, q);
    }
    kly_sb_appendf(&o->licences, "\n");
    kly_free(clo);
    kly_sb_free(&path);
}

static bool convert_item(const MhBuild *mb, uint64_t core_hash, const char *root, const MhJson *man, const char *id, int kind,
                         const char *rel, MhWearOut *o, char *err, size_t errn) {
    const CharBase *b = mb->base;
    MhAsset a = { 0 };
    CharSysMesh m = { 0 };
    CharWear w = { 0 };
    char *mat = NULL;
    KlyStrBuf dir = { 0 }, path = { 0 }, bytes = { 0 };
    uint8_t *del = NULL;
    U32Vec hide = { 0 };
    if (!mh_asset_read(root, rel, mb->map, mb->obj.nv, b->v0, NULL, &a, err, errn)) goto fail;
    if (!mh_asset_mesh(b, &a, NULL, -1, -1, &m)) FAIL("%s: no faces", id);
    /* the folder of the .mhclo */
    const char *slash = strrchr(rel, '/');
    if (slash) {
        char sub[160];
        snprintf(sub, sizeof sub, "%.*s", (int)(slash - rel), rel);
        kly_path_join(&dir, root, sub);
    } else {
        kly_sb_append(&dir, kly_str(root));
    }
    /* hidden body faces: any corner in delete_verts */
    del = kly_calloc(b->nv ? b->nv : 1, 1);
    for (uint32_t i = 0; i < a.clo.del.len; ++i) {
        uint32_t v = a.clo.del.data[i];
        if (v < mb->obj.nv && mb->map[v] >= 0 && (uint32_t)mb->map[v] < b->nv) del[mb->map[v]] = 1;
    }
    for (uint32_t f = 0; f < b->nf; ++f) {
        const uint32_t *q = &b->quads[4 * f];
        if (del[q[0]] | del[q[1]] | del[q[2]] | del[q[3]]) kly_vec_push(&hide, f);
    }
    /* the description */
    char folder[96];
    folder_of(rel, folder, sizeof folder);
    const MhJson *e = manifest_entry(man, folder);
    KlyCharWearDesc *d = &w.desc;
    snprintf(d->id, sizeof d->id, "%s", id);
    snprintf(d->label, sizeof d->label, "%s", json_str(e, "name", a.clo.name[0] ? a.clo.name : id));
    d->kind = (uint8_t)kind;
    d->layer = (uint8_t)(a.clo.z_depth < 0 ? 0 : a.clo.z_depth);
    snprintf(d->author, sizeof d->author, "%s", json_str(e, "author", "MakeHuman"));
    snprintf(d->licence, sizeof d->licence, "%s", json_str(e, "license", "CC0"));
    d->core_hash = core_hash;
    if (a.clo.material[0]) {
        kly_path_join(&path, kly_sb_cstr(&dir), a.clo.material);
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
    licence_entry(o, root, d->label, g_kinds[kind], id, d->author, d->licence, rel);
    kly_free(mat);
    kly_free(del);
    kly_vec_free(&hide);
    kly_sb_free(&dir);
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
    kly_sb_free(&dir);
    kly_sb_free(&path);
    kly_sb_free(&bytes);
    kly_free(m.bind);
    kly_free(m.uv);
    kly_free(m.tri);
    mh_asset_free(&a);
    return false;
}

bool mh_wear_convert(const MhBuild *mb, uint64_t core_hash, const char *system_dir, const char *list, size_t list_len,
                     MhWearOut *out, char *err, size_t errn) {
    memset(out, 0, sizeof *out);
    KlyStrBuf root = { 0 }, mpath = { 0 };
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
        int kind = -1;
        for (int k = 0; k < KLY_CHAR_WEAR_KIND_COUNT; ++k)
            if (!strcmp(kw, g_kinds[k])) kind = k;
        if (kind < 0) FAIL("wear.list:%u: unknown kind \"%s\"", lineno, kw);
        if (strstr(rel, "..") || rel[0] == '/') FAIL("wear.list:%u: bad asset path", lineno);
        for (uint32_t i = 0; i < out->files.len; ++i) {
            char want[96];
            snprintf(want, sizeof want, "%s.kwear", id);
            if (!strcmp(out->files.data[i].name, want)) FAIL("wear.list:%u: id \"%s\" listed twice", lineno, id);
        }
        if (!convert_item(mb, core_hash, kly_sb_cstr(&root), have_man ? &man : NULL, id, kind, rel, out, err, errn)) goto fail;
    }
    if (have_man) mh_json_free(&man);
    kly_free(mtext);
    kly_sb_free(&root);
    kly_sb_free(&mpath);
    return true;
fail:
    if (have_man) mh_json_free(&man);
    kly_free(mtext);
    kly_sb_free(&root);
    kly_sb_free(&mpath);
    mh_wear_out_free(out);
    return false;
}
