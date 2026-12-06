/* The system assets (the MakeHuman system package, CC0): eyes, teeth,
 * tongue and eyelashes as the base's system meshes (CharSysMesh, the
 * SYSM chunk of docs/character-formats.md).
 *
 * Each asset is an OBJ (its faces and texture coordinates; its own
 * positions are only the authoring shape) and an .mhclo file binding
 * every OBJ vertex to the base mesh, read from the data:
 *   - "x_scale a b d", "y_scale ...", "z_scale ...": the offsets' scale on
 *     each axis is the distance along it between base vertices a and b
 *     over d (decimetres);
 *   - after "verts 0", one line per OBJ vertex: "a b c wa wb wc dx dy dz"
 *     (weights on three base vertices plus a scaled offset, decimetres)
 *     or a single "a" (the vertex itself);
 *   - "delete_verts" and its index lines: the base vertices the asset
 *     hides (none for these assets; read past);
 *   - other keywords (name, uuid, material, z_depth, tags...): unused.
 * Base indices are MakeHuman's own numbering; they become KCB2 indices
 * (the helpers they name are kept).
 *
 * The eyes are made rigid on J_EYE_L/R: the bake places them about the
 * eye joint (the helper eyeball's centre, within a few micrometres) and
 * their texture coordinates are the engine's eye map (a disk about the
 * front pole, as part_sphere maps it), not MakeHuman's. Eyebrows stay
 * painted on the skin. */
#include "mh_build.h"
#include "kly/fs.h"

#include <stdio.h>
#include <string.h>

#define FAIL(...)                                                \
    do {                                                         \
        if (s->err) snprintf(s->err, s->errn, __VA_ARGS__);       \
        goto fail;                                               \
    } while (0)

/* ---- lines and numbers ---- */

typedef struct Line {
    const char *p, *end;
} Line;

static void skip_sp(Line *l) {
    while (l->p < l->end && (*l->p == ' ' || *l->p == '\t' || *l->p == '\r')) l->p++;
}

static bool next_line(const char **p, const char *end, Line *l) {
    if (*p >= end) return false;
    const char *e = memchr(*p, '\n', (size_t)(end - *p));
    if (!e) e = end;
    l->p = *p, l->end = e;
    *p = e < end ? e + 1 : end;
    skip_sp(l);
    return true;
}

static bool word_is(Line *l, const char *w) {
    size_t n = strlen(w);
    if ((size_t)(l->end - l->p) < n || memcmp(l->p, w, n) != 0) return false;
    if (l->p + n < l->end && l->p[n] != ' ' && l->p[n] != '\t' && l->p[n] != '\r') return false;
    l->p += n;
    return true;
}

static bool line_num(Line *l, MhNum *n) {
    skip_sp(l);
    return mh_parse_num(&l->p, l->end, n) && (l->p == l->end || *l->p == ' ' || *l->p == '\t' || *l->p == '\r');
}

static bool line_uint(Line *l, uint32_t *out) {
    MhNum n;
    if (!line_num(l, &n) || n.exp10 != 0 || n.mant < 0 || n.mant > 0x7fffffff) return false;
    *out = (uint32_t)n.mant;
    return true;
}

static bool line_end(Line *l) {
    skip_sp(l);
    return l->p == l->end;
}

static char *read_hashed(const MhStage *s, const char *path, size_t *n) {
    char *d = kly_fs_read(path, n);
    if (d) *s->hash = kly_hash_bytes(d, *n, *s->hash);
    return d;
}

/* ---- the .mhclo binding ---- */

typedef struct Mhclo {
    char obj[128];
    CharBindScale scale;
    KlyVec(CharBind) bind; /* original numbering until mapped */
} Mhclo;

static bool mhclo_parse(const char *text, size_t len, Mhclo *m) {
    memset(m, 0, sizeof *m);
    const char *p = text, *end = text + len;
    int section = 0; /* 1 verts, 2 delete_verts */
    bool scales[3] = { false, false, false };
    Line l;
    while (next_line(&p, end, &l)) {
        if (l.p == l.end || *l.p == '#') continue;
        bool numeric = (*l.p >= '0' && *l.p <= '9') || *l.p == '-' || *l.p == '+' || *l.p == '.';
        if (numeric) {
            if (section == 2) continue;
            if (section != 1) return false;
            CharBind bd = { 0 };
            bd.kind = BIND_MHCLO;
            uint32_t v[3];
            if (!line_uint(&l, &v[0])) return false;
            if (line_end(&l)) {
                bd.a = bd.b = bd.c = v[0];
                bd.u = 1.0f;
            } else {
                MhNum n[6];
                if (!line_uint(&l, &v[1]) || !line_uint(&l, &v[2])) return false;
                for (int k = 0; k < 6; ++k)
                    if (!line_num(&l, &n[k])) return false;
                if (!line_end(&l)) return false;
                double w[3];
                for (int k = 0; k < 3; ++k)
                    if (!mh_num_scaled(n[k], 0, &w[k])) return false;
                bd.a = v[0], bd.b = v[1], bd.c = v[2];
                bd.u = (float)w[0], bd.v = (float)w[1], bd.w = (float)w[2];
                bd.off = kly_v3(mh_num_metres(n[3]), mh_num_metres(n[4]), mh_num_metres(n[5]));
            }
            kly_vec_push(&m->bind, bd);
            continue;
        }
        int axis = word_is(&l, "x_scale") ? 0 : word_is(&l, "y_scale") ? 1 : word_is(&l, "z_scale") ? 2 : -1;
        if (axis >= 0) {
            MhNum d;
            if (!line_uint(&l, &m->scale.a[axis]) || !line_uint(&l, &m->scale.b[axis]) || !line_num(&l, &d) || !line_end(&l))
                return false;
            m->scale.d0[axis] = mh_num_metres(d);
            if (!(m->scale.d0[axis] > 0)) return false;
            scales[axis] = true;
        } else if (word_is(&l, "obj_file")) {
            skip_sp(&l);
            const char *e = l.end;
            while (e > l.p && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) e--;
            size_t n = (size_t)(e - l.p);
            if (!n || n >= sizeof m->obj || memchr(l.p, '/', n) || memchr(l.p, '\\', n)) return false;
            memcpy(m->obj, l.p, n);
            m->obj[n] = 0;
        } else if (word_is(&l, "verts")) {
            section = 1;
        } else if (word_is(&l, "delete_verts")) {
            section = 2;
        } else {
            section = section == 2 ? 0 : section; /* another keyword */
        }
    }
    return m->obj[0] && m->bind.len && scales[0] && scales[1] && scales[2];
}

/* Original indices -> KCB2 (false if one is out of range or dropped). */
static bool mhclo_map(const MhStage *s, Mhclo *m) {
#define MAP_(x)                                                         \
    do {                                                                \
        if ((x) >= s->no || s->map[(x)] < 0) return false;              \
        (x) = (uint32_t)s->map[(x)];                                    \
    } while (0)
    for (int k = 0; k < 3; ++k) {
        MAP_(m->scale.a[k]);
        MAP_(m->scale.b[k]);
    }
    for (uint32_t i = 0; i < m->bind.len; ++i) {
        CharBind *bd = &m->bind.data[i];
        MAP_(bd->a);
        MAP_(bd->b);
        MAP_(bd->c);
    }
#undef MAP_
    return true;
}

/* ---- the asset's OBJ: vertex count, texture vertices, faces ---- */

typedef struct AssetObj {
    uint32_t nv;
    KlyVec(KlyVec2) uv;
    U32Vec fstart, fv, fvt; /* fvt: UINT32_MAX none */
} AssetObj;

static void asset_obj_free(AssetObj *o) {
    kly_vec_free(&o->uv);
    kly_vec_free(&o->fstart);
    kly_vec_free(&o->fv);
    kly_vec_free(&o->fvt);
}

static bool asset_obj_parse(const char *text, size_t len, AssetObj *o) {
    memset(o, 0, sizeof *o);
    kly_vec_push(&o->fstart, 0);
    const char *p = text, *end = text + len;
    Line l;
    while (next_line(&p, end, &l)) {
        if (word_is(&l, "v")) {
            o->nv++;
        } else if (word_is(&l, "vt")) {
            MhNum n[2];
            double d[2];
            for (int k = 0; k < 2; ++k)
                if (!line_num(&l, &n[k]) || !mh_num_scaled(n[k], 0, &d[k])) return false;
            kly_vec_push(&o->uv, kly_v2((float)d[0], (float)d[1]));
        } else if (word_is(&l, "f")) {
            uint32_t n = 0;
            for (;;) {
                skip_sp(&l);
                if (l.p == l.end) break;
                uint32_t vi = 0, ti = 0;
                int dv = 0, dt = 0;
                while (l.p < l.end && *l.p >= '0' && *l.p <= '9' && dv < 9) vi = vi * 10 + (uint32_t)(*l.p++ - '0'), dv++;
                if (!dv || !vi) return false;
                if (l.p < l.end && *l.p == '/') {
                    l.p++;
                    while (l.p < l.end && *l.p >= '0' && *l.p <= '9' && dt < 9) ti = ti * 10 + (uint32_t)(*l.p++ - '0'), dt++;
                    if (l.p < l.end && *l.p == '/') {
                        l.p++;
                        while (l.p < l.end && *l.p >= '0' && *l.p <= '9') l.p++;
                    }
                }
                if (l.p < l.end && *l.p != ' ' && *l.p != '\t' && *l.p != '\r') return false;
                kly_vec_push(&o->fv, vi - 1);
                kly_vec_push(&o->fvt, dt && ti ? ti - 1 : UINT32_MAX);
                n++;
            }
            if (n < 3) return false;
            kly_vec_push(&o->fstart, o->fv.len);
        }
        /* o, g, s, usemtl, mtllib, vn: unused */
    }
    for (uint32_t i = 0; i < o->fv.len; ++i)
        if (o->fv.data[i] >= o->nv || (o->fvt.data[i] != UINT32_MAX && o->fvt.data[i] >= o->uv.len)) return false;
    return o->nv > 0 && o->fstart.len > 1;
}

/* ---- meshes ---- */

typedef struct Asset {
    Mhclo clo;
    AssetObj obj;
    KlyVec3 *rest; /* per OBJ vertex: the binding on the base */
} Asset;

static void asset_free(Asset *a) {
    kly_vec_free(&a->clo.bind);
    asset_obj_free(&a->obj);
    kly_free(a->rest);
    memset(a, 0, sizeof *a);
}

/* Reads <root>/<rel>.mhclo and its OBJ. */
static bool asset_read(const MhStage *s, const char *root, const char *rel, Asset *a) {
    memset(a, 0, sizeof *a);
    KlyStrBuf path = { 0 }, dirp = { 0 };
    char file[160];
    snprintf(file, sizeof file, "%s.mhclo", rel);
    kly_path_join(&path, root, file);
    size_t n = 0;
    char *text = read_hashed(s, kly_sb_cstr(&path), &n);
    bool ok = text && mhclo_parse(text, n, &a->clo) && mhclo_map(s, &a->clo);
    kly_free(text);
    if (ok) {
        /* the OBJ beside the .mhclo */
        const char *slash = strrchr(rel, '/');
        snprintf(file, sizeof file, "%.*s%s", slash ? (int)(slash - rel + 1) : 0, rel, a->clo.obj);
        kly_path_join(&dirp, root, file);
        text = read_hashed(s, kly_sb_cstr(&dirp), &n);
        ok = text && asset_obj_parse(text, n, &a->obj) && a->obj.nv == a->clo.bind.len;
        kly_free(text);
    }
    if (ok) {
        a->rest = kly_alloc(sizeof(KlyVec3) * a->obj.nv);
        for (uint32_t v = 0; v < a->obj.nv; ++v) a->rest[v] = attach_mhclo_eval(&a->clo.bind.data[v], &a->clo.scale, s->b->v0);
    }
    if (!ok && s->err) snprintf(s->err, s->errn, "system asset %s: cannot read or invalid", kly_sb_cstr(&path));
    kly_sb_free(&path);
    kly_sb_free(&dirp);
    if (!ok) asset_free(a);
    return ok;
}

/* The asset's faces whose vertices all bind (their first base vertex) to
 * group g of base.obj (kgroup: per KCB2 vertex; g -1: any) as mesh m: a
 * vertex per (OBJ vertex, texture vertex) pair in order of first use (one
 * per OBJ vertex where eye_joint >= 0, with the eye map about that joint),
 * quads split along their shorter diagonal on the rest positions. False if
 * no face is left. */
static bool asset_mesh(const MhStage *s, const Asset *a, const int32_t *kgroup, int32_t g, int eye_joint, CharSysMesh *m) {
    const CharBase *b = s->b;
    const AssetObj *o = &a->obj;
    uint32_t nf = o->fstart.len - 1;
    KlyVec(int32_t) head = { 0 }, next = { 0 };
    U32Vec src_v = { 0 }, src_t = { 0 }, tri = { 0 };
    kly_vec_resize(&head, o->nv);
    for (uint32_t v = 0; v < o->nv; ++v) head.data[v] = -1;
    for (uint32_t f = 0; f < nf; ++f) {
        uint32_t f0 = o->fstart.data[f], fn = o->fstart.data[f + 1] - f0;
        bool keep = true;
        for (uint32_t k = 0; k < fn && keep && g >= 0; ++k) keep = kgroup[a->clo.bind.data[o->fv.data[f0 + k]].a] == g;
        if (!keep) continue;
        uint32_t corner[64];
        if (fn > 64) fn = 64;
        for (uint32_t k = 0; k < fn; ++k) {
            uint32_t v = o->fv.data[f0 + k], t = eye_joint >= 0 ? UINT32_MAX : o->fvt.data[f0 + k];
            int32_t r = head.data[v];
            while (r >= 0 && src_t.data[r] != t) r = next.data[r];
            if (r < 0) {
                r = (int32_t)src_v.len;
                kly_vec_push(&src_v, v);
                kly_vec_push(&src_t, t);
                kly_vec_push(&next, head.data[v]);
                head.data[v] = r;
            }
            corner[k] = (uint32_t)r;
        }
        if (fn == 4) {
            /* the shorter diagonal (0-2 on a tie) */
            float d02 = kly_v3_dist(a->rest[src_v.data[corner[0]]], a->rest[src_v.data[corner[2]]]);
            float d13 = kly_v3_dist(a->rest[src_v.data[corner[1]]], a->rest[src_v.data[corner[3]]]);
            uint32_t t6[6] = { corner[0], corner[1], corner[2], corner[0], corner[2], corner[3] };
            if (d13 < d02) {
                uint32_t u6[6] = { corner[0], corner[1], corner[3], corner[1], corner[2], corner[3] };
                memcpy(t6, u6, sizeof t6);
            }
            for (int k = 0; k < 6; ++k) kly_vec_push(&tri, t6[k]);
        } else {
            for (uint32_t k = 1; k + 1 < fn; ++k) {
                kly_vec_push(&tri, corner[0]);
                kly_vec_push(&tri, corner[k]);
                kly_vec_push(&tri, corner[k + 1]);
            }
        }
    }
    bool ok = tri.len > 0;
    if (ok) {
        m->nv = src_v.len;
        m->ntri = tri.len / 3;
        m->bind = kly_alloc(sizeof(CharBind) * m->nv);
        m->uv = kly_alloc(sizeof(KlyVec2) * m->nv);
        m->tri = tri.data;
        tri.data = NULL;
        m->scale = a->clo.scale;
        for (uint32_t i = 0; i < m->nv; ++i) {
            uint32_t v = src_v.data[i];
            m->bind[i] = a->clo.bind.data[v];
            if (eye_joint >= 0) {
                /* the eye map: a disk about the front pole (part_sphere's
                 * mapping), the left eye's in u 0..0.5, the right's in 0.5..1 */
                KlyVec3 d = kly_v3_sub(a->rest[v], b->j0[eye_joint]);
                float r = kly_v3_len(d);
                float th = r > 0 ? cm_acos(cm_clamp(d.z / r, -1.0f, 1.0f)) : 0.0f, ph = cm_atan2(d.y, d.x);
                float rr = th / KLY_PI, u0 = eye_joint == J_EYE_R ? 0.5f : 0.0f;
                m->uv[i] = kly_v2(u0 + 0.25f + 0.25f * rr * cm_cos(ph), 0.5f + 0.5f * rr * cm_sin(ph));
            } else {
                uint32_t t = src_t.data[i];
                m->uv[i] = t == UINT32_MAX ? kly_v2(0, 0) : o->uv.data[t];
            }
        }
    }
    kly_vec_free(&head);
    kly_vec_free(&next);
    kly_vec_free(&src_v);
    kly_vec_free(&src_t);
    kly_vec_free(&tri);
    return ok;
}

static void set_mesh(CharSysMesh *m, int part_kind, int material, int joint) {
    m->part_kind = (uint8_t)part_kind;
    m->material = (uint8_t)material;
    m->joint = (uint16_t)joint;
}

/* The assets, by path under the package's assets folder. */
#define PATH_EYES "eyes/high-poly/high-poly"
#define PATH_TEETH "teeth/teeth_base/teeth_base"
#define PATH_TONGUE "tongue/tongue01/tongue01"
#define PATH_LASHES "eyelashes/eyelashes01/eyelashes01"

bool mh_system(const MhStage *s, const char *dir) {
    CharBase *b = s->b;
    KlyStrBuf root = { 0 };
    Asset a = { 0 };
    uint32_t nvh = b->nv + b->nh;
    int32_t *kgroup = kly_alloc(sizeof(int32_t) * (nvh ? nvh : 1));
    kly_path_join(&root, dir, "assets");
    if (!kly_fs_is_dir(kly_sb_cstr(&root))) {
        kly_sb_clear(&root);
        kly_sb_append(&root, kly_str(dir));
    }
    for (uint32_t i = 0; i < nvh; ++i) kgroup[i] = -1;
    for (uint32_t v = 0; v < s->no; ++v)
        if (s->map[v] >= 0) kgroup[s->map[v]] = s->obj->vgroup[v];
    char_sys_free(b);
    b->sys = kly_calloc(SYS_COUNT, sizeof(CharSysMesh));
    static const struct {
        const char *group;
        int id, kind, material, joint;
    } eyes[2] = { { "helper-l-eye", SYS_EYE_L, PART_RIGID, MAT_EYES, J_EYE_L }, { "helper-r-eye", SYS_EYE_R, PART_RIGID, MAT_EYES, J_EYE_R } },
      teeth[2] = { { "helper-upper-teeth", SYS_TEETH_UPPER, PART_RIGID, MAT_TEETH, J_HEAD },
                   { "helper-lower-teeth", SYS_TEETH_LOWER, PART_JAW, MAT_TEETH, J_JAW } };
    if (!asset_read(s, kly_sb_cstr(&root), PATH_EYES, &a)) goto fail;
    for (int k = 0; k < 2; ++k) {
        int32_t g = mh_obj_group(s->obj, eyes[k].group);
        CharSysMesh *m = &b->sys[eyes[k].id];
        if (g < 0 || !asset_mesh(s, &a, kgroup, g, eyes[k].joint, m)) FAIL("system asset " PATH_EYES ": no faces on %s", eyes[k].group);
        set_mesh(m, eyes[k].kind, eyes[k].material, eyes[k].joint);
    }
    asset_free(&a);
    if (!asset_read(s, kly_sb_cstr(&root), PATH_TEETH, &a)) goto fail;
    for (int k = 0; k < 2; ++k) {
        int32_t g = mh_obj_group(s->obj, teeth[k].group);
        CharSysMesh *m = &b->sys[teeth[k].id];
        if (g < 0 || !asset_mesh(s, &a, kgroup, g, -1, m)) FAIL("system asset " PATH_TEETH ": no faces on %s", teeth[k].group);
        set_mesh(m, teeth[k].kind, teeth[k].material, teeth[k].joint);
    }
    asset_free(&a);
    if (!asset_read(s, kly_sb_cstr(&root), PATH_TONGUE, &a)) goto fail;
    if (!asset_mesh(s, &a, kgroup, -1, -1, &b->sys[SYS_TONGUE])) FAIL("system asset " PATH_TONGUE ": no faces");
    set_mesh(&b->sys[SYS_TONGUE], PART_TONGUE, MAT_TONGUE, J_JAW);
    asset_free(&a);
    if (!asset_read(s, kly_sb_cstr(&root), PATH_LASHES, &a)) goto fail;
    if (!asset_mesh(s, &a, kgroup, -1, -1, &b->sys[SYS_EYELASHES])) FAIL("system asset " PATH_LASHES ": no faces");
    set_mesh(&b->sys[SYS_EYELASHES], PART_BOUND, MAT_HAIR_CARDS, J_HEAD);
    asset_free(&a);
    char_sys_rest(b);
    kly_sb_free(&root);
    kly_free(kgroup);
    return true;
fail:
    asset_free(&a);
    kly_sb_free(&root);
    kly_free(kgroup);
    return false;
}
