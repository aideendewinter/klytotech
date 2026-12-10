/* Project files: project.kproj, <World>.kworld and links.klinks.
 * Writers sort everything by location ID so the bytes depend only on the
 * model; readers report "file:line: message". */
#include "world_internal.h"

#include "kly/fs.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- KDL helpers ---- */

KlyKdlNode *kdl_copy_node(KlyKdlDoc *dst, KlyKdlNode *parent, const KlyKdlNode *src) {
    return kly_kdl_copy_node(dst, parent, src);
}

void kdl_err(KlyStrBuf *err, const char *file, uint32_t line, const char *fmt, ...) {
    if (!err) return;
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (err->len) kly_sb_append_char(err, '\n');
    kly_sb_appendf(err, "%s:%u: %s", file ? file : "<text>", line, msg);
}

bool kdl_ivec3_args(const KlyKdlNode *n, uint32_t first, KlyIVec3 *out) {
    int32_t v[3];
    for (uint32_t i = 0; i < 3; ++i) {
        const KlyKdlValue *a = kly_kdl_get_arg(n, first + i);
        if (!a || a->type != KLY_KDL_INT || a->is_unsigned || a->i < INT32_MIN || a->i > INT32_MAX) return false;
        v[i] = (int32_t)a->i;
    }
    if (n->arg_count != first + 3) return false;
    *out = kly_iv3(v[0], v[1], v[2]);
    return true;
}

bool kdl_str_arg(const KlyKdlNode *n, uint32_t i, const char **out) {
    const KlyKdlValue *a = kly_kdl_get_arg(n, i);
    if (!a || a->type != KLY_KDL_STRING) return false;
    *out = a->s;
    return true;
}

static const char *k_levels[] = { "none", "lod", "full" };
static const char *k_faces[] = { "-x", "+x", "-y", "+y", "-z", "+z" };

static bool parse_level(const KlyKdlValue *v, uint8_t *out) {
    const char *s = kly_kdl_as_str(v, NULL);
    for (uint8_t i = 0; s && i < 3; ++i)
        if (strcmp(s, k_levels[i]) == 0) {
            *out = i;
            return true;
        }
    return false;
}

static KlyKdlValue str_val(KlyKdlDoc *d, const char *s) { return kly_kdl_str(d, s); }

static void finish_doc(KlyKdlDoc *doc, KlyStrBuf *out) {
    kly_kdl_write(&doc->root, out);
    kly_kdl_free(doc);
}

/* ---- project.kproj ---- */

static void fqid_of(const KlyProject *p, KlyZoneKey key, char *buf, size_t cap) {
    KlyWorld *w;
    Zone *z = project_zone(p, key, &w);
    if (z) kly_zone_fqid_format(w->key, z->anchor, buf, cap);
    else buf[0] = 0;
}

/* A float as the shortest decimal that reads back to it (0.1f is written
 * 0.1, not its double expansion). */
static KlyKdlValue f32_val(float f) {
    char buf[32];
    for (int prec = 1; prec <= 9; ++prec) {
        snprintf(buf, sizeof buf, "%.*g", prec, (double)f);
        if ((float)strtod(buf, NULL) == f) break;
    }
    return kly_kdl_float(strtod(buf, NULL));
}

void kly_project_write_kproj(const KlyProject *p, KlyStrBuf *out) {
    KlyKdlDoc d;
    kly_kdl_init(&d);
    KlyKdlNode *n = kly_kdl_add(&d, NULL, "project");
    kly_kdl_arg(&d, n, str_val(&d, p->name));
    kly_kdl_prop(&d, n, "version", str_val(&d, p->version));
    kly_vec_foreach(KlyWorld *, w, &p->worlds) kly_kdl_arg(&d, kly_kdl_add(&d, NULL, "world"), str_val(&d, (*w)->key));
    kly_vec_foreach(PairRec, r, &p->pairs) {
        KlyKdlNode *pn = kly_kdl_add(&d, NULL, "pair");
        kly_kdl_arg(&d, pn, str_val(&d, r->a));
        kly_kdl_arg(&d, pn, str_val(&d, r->b));
        kly_kdl_prop(&d, pn, "mirror", str_val(&d, r->mirror_lod ? "lod" : "prefetch"));
    }
    kly_vec_foreach(char *, m, &p->modules) kly_kdl_arg(&d, kly_kdl_add(&d, NULL, "module"), str_val(&d, *m));
    char fq[KLY_ZONE_FQID_MAX];
    fqid_of(p, p->start_zone, fq, sizeof fq);
    if (fq[0]) kly_kdl_arg(&d, kly_kdl_add(&d, NULL, "start"), str_val(&d, fq));
    if (p->content.nudity || p->content.young_ages || p->content.underwear) {
        KlyKdlNode *cn = kly_kdl_add(&d, NULL, "content");
        if (p->content.nudity) kly_kdl_prop(&d, cn, "nudity", kly_kdl_bool(true));
        if (p->content.young_ages) kly_kdl_prop(&d, cn, "young-ages", kly_kdl_bool(true));
        if (p->content.underwear) kly_kdl_prop(&d, cn, "underwear", kly_kdl_bool(true));
    }
    if (p->player_character) kly_kdl_prop(&d, kly_kdl_add(&d, NULL, "player"), "character", kly_kdl_uint(p->player_character));
    const KlyProjectStreaming *st = &p->streaming;
    if (st->prediction_s != 0.0f || st->view_distance_m != 0.0f || st->hlod_error_m != 0.0f || st->sse_threshold_px != 0.0f ||
        st->fade_s != 0.0f || st->max_inflight || st->budget_full_mb || st->budget_prefetch_mb || st->budget_lod_mb) {
        KlyKdlNode *sn = kly_kdl_add(&d, NULL, "streaming");
        if (st->prediction_s != 0.0f) kly_kdl_prop(&d, sn, "prediction", f32_val(st->prediction_s));
        if (st->view_distance_m != 0.0f) kly_kdl_prop(&d, sn, "view-distance", f32_val(st->view_distance_m));
        if (st->hlod_error_m != 0.0f) kly_kdl_prop(&d, sn, "hlod-error", f32_val(st->hlod_error_m));
        if (st->sse_threshold_px != 0.0f) kly_kdl_prop(&d, sn, "screen-error", f32_val(st->sse_threshold_px));
        if (st->fade_s != 0.0f) kly_kdl_prop(&d, sn, "fade", f32_val(st->fade_s));
        if (st->max_inflight) kly_kdl_prop(&d, sn, "max-loads", kly_kdl_uint(st->max_inflight));
        if (st->budget_full_mb) kly_kdl_prop(&d, sn, "budget-full", kly_kdl_uint(st->budget_full_mb));
        if (st->budget_prefetch_mb) kly_kdl_prop(&d, sn, "budget-prefetch", kly_kdl_uint(st->budget_prefetch_mb));
        if (st->budget_lod_mb) kly_kdl_prop(&d, sn, "budget-lod", kly_kdl_uint(st->budget_lod_mb));
    }
    kly_kdl_foreach_child(&p->extras.root, x) kdl_copy_node(&d, NULL, x);
    finish_doc(&d, out);
}

static bool parse_text(KlyKdlDoc *d, KlyStr text, const char *file, KlyStrBuf *err) {
    kly_kdl_init(d);
    if (kly_kdl_parse(d, text)) return true;
    kdl_err(err, file, d->error_line, "%s", d->error);
    kly_kdl_free(d);
    return false;
}

bool kly_project_read_kproj(KlyProject *p, KlyStr text, const char *file, KlyStrBuf *err) {
    KlyKdlDoc d;
    if (!parse_text(&d, text, file, err)) return false;
    bool ok = true, seen_project = false;
    kly_kdl_foreach_child(&d.root, n) {
        const char *s;
        if (strcmp(n->name, "project") == 0) {
            if (!kdl_str_arg(n, 0, &s)) {
                kdl_err(err, file, n->line, "project needs a name");
                ok = false;
                continue;
            }
            kly_free(p->name);
            p->name = kly_strdup(s);
            kly_project_set_version(p, kly_kdl_as_str(kly_kdl_get_prop(n, "version"), "0.1.0"));
            seen_project = true;
        } else if (strcmp(n->name, "world") == 0) {
            if (!kdl_str_arg(n, 0, &s) || !kly_world_key_valid(kly_str(s))) {
                kdl_err(err, file, n->line, "world needs a valid key ([A-Za-z][A-Za-z0-9_-]*, at most %d)", KLY_WORLD_KEY_MAX);
                ok = false;
            } else if (kly_project_world(p, s)) {
                kdl_err(err, file, n->line, "world \"%s\" listed twice", s);
                ok = false;
            } else {
                kly_project_world_create(p, &(KlyWorldDesc){ .key = s});
            }
        } else if (strcmp(n->name, "pair") == 0) {
            const char *a, *b;
            const char *mirror = kly_kdl_as_str(kly_kdl_get_prop(n, "mirror"), "prefetch");
            bool lod = strcmp(mirror, "lod") == 0;
            if (!kdl_str_arg(n, 0, &a) || !kdl_str_arg(n, 1, &b) || (!lod && strcmp(mirror, "prefetch") != 0)) {
                kdl_err(err, file, n->line, "pair needs two world keys and mirror=\"prefetch\"|\"lod\"");
                ok = false;
            } else if (!kly_project_world(p, a) || !kly_project_world(p, b) || strcmp(a, b) == 0) {
                kdl_err(err, file, n->line, "pair \"%s\" \"%s\": worlds must be listed before and differ", a, b);
                ok = false;
            } else if (kly_project_world_partner(p, kly_project_world(p, a), NULL) ||
                       kly_project_world_partner(p, kly_project_world(p, b), NULL)) {
                kdl_err(err, file, n->line, "pair \"%s\" \"%s\": a world can only have one partner", a, b);
                ok = false;
            } else {
                /* Cell sizes are only known once the .kworld files are read;
                 * kly_project_load validates them. */
                kly_vec_push(&p->pairs, (PairRec){ kly_intern_c(a), kly_intern_c(b), lod });
            }
        } else if (strcmp(n->name, "module") == 0) {
            if (kdl_str_arg(n, 0, &s)) kly_project_add_module(p, s);
            else {
                kdl_err(err, file, n->line, "module needs a name");
                ok = false;
            }
        } else if (strcmp(n->name, "start") == 0) {
            KlyZoneKey key = kdl_str_arg(n, 0, &s) ? kly_zone_key_parse(kly_str(s)) : 0;
            if (!key) {
                kdl_err(err, file, n->line, "start needs a fully-qualified zone ID (w:<world>/x+0000.y+0000.z+0000)");
                ok = false;
            } else p->start_zone = key;
        } else if (strcmp(n->name, "content") == 0) {
            p->content.nudity = kly_kdl_as_bool(kly_kdl_get_prop(n, "nudity"), false);
            p->content.young_ages = kly_kdl_as_bool(kly_kdl_get_prop(n, "young-ages"), false);
            p->content.underwear = kly_kdl_as_bool(kly_kdl_get_prop(n, "underwear"), false);
        } else if (strcmp(n->name, "player") == 0) {
            p->player_character = kly_kdl_as_uint(kly_kdl_get_prop(n, "character"), 0);
        } else if (strcmp(n->name, "streaming") == 0) {
            KlyProjectStreaming st = {
                .prediction_s = (float)kly_kdl_as_float(kly_kdl_get_prop(n, "prediction"), 0),
                .view_distance_m = (float)kly_kdl_as_float(kly_kdl_get_prop(n, "view-distance"), 0),
                .hlod_error_m = (float)kly_kdl_as_float(kly_kdl_get_prop(n, "hlod-error"), 0),
                .sse_threshold_px = (float)kly_kdl_as_float(kly_kdl_get_prop(n, "screen-error"), 0),
                .fade_s = (float)kly_kdl_as_float(kly_kdl_get_prop(n, "fade"), 0),
                .max_inflight = (uint32_t)kly_kdl_as_uint(kly_kdl_get_prop(n, "max-loads"), 0),
                .budget_full_mb = (uint32_t)kly_kdl_as_uint(kly_kdl_get_prop(n, "budget-full"), 0),
                .budget_prefetch_mb = (uint32_t)kly_kdl_as_uint(kly_kdl_get_prop(n, "budget-prefetch"), 0),
                .budget_lod_mb = (uint32_t)kly_kdl_as_uint(kly_kdl_get_prop(n, "budget-lod"), 0),
            };
            if (!kly_project_set_streaming(p, &st)) {
                kdl_err(err, file, n->line, "streaming: a value is out of range");
                ok = false;
            }
        } else {
            /* Other nodes (platform settings) belong to other modules: kept. */
            kdl_copy_node(&p->extras, NULL, n);
        }
    }
    if (!seen_project) {
        kdl_err(err, file, 1, "missing project node");
        ok = false;
    }
    kly_kdl_free(&d);
    return ok;
}

/* ---- <World>.kworld ---- */

static int zone_ptr_cmp(const void *a, const void *b) {
    return cell_cmp((*(Zone *const *)a)->anchor, (*(Zone *const *)b)->anchor);
}

typedef struct EdgeOut {
    const Zone *from;
    const char *to_world;
    KlyIVec3 to_anchor;
    uint8_t level;
} EdgeOut;
typedef KlyVec(EdgeOut) EdgeOutVec;

static int edge_out_cmp(const void *a, const void *b) {
    const EdgeOut *x = a, *y = b;
    int r = cell_cmp(x->from->anchor, y->from->anchor);
    if (r) return r;
    r = strcmp(x->to_world, y->to_world);
    return r ? r : cell_cmp(x->to_anchor, y->to_anchor);
}

/* Authored edges of a world's zones, targets resolved to primary IDs.
 * same_world selects in-world (kworld) or cross-world (klinks) edges. */
static void collect_edges(const KlyProject *p, const KlyWorld *w, bool same_world, EdgeOutVec *out) {
    kly_vec_foreach(Zone *, zp, &w->zones) {
        const Zone *z = *zp;
        kly_vec_foreach(AuthoredEdge, e, &z->edges) {
            KlyWorld *tw;
            Zone *t = project_zone(p, e->to, &tw);
            const char *world = t ? tw->key : e->to_world;
            KlyIVec3 anchor = t ? t->anchor : e->to_anchor;
            if (t == z || (strcmp(world, w->key) == 0) != same_world) continue;
            kly_vec_push(out, (EdgeOut){ z, world, anchor, e->level });
        }
    }
    world_sort(out->data, out->len, sizeof(EdgeOut), edge_out_cmp);
}

static void write_zone_node(KlyKdlDoc *d, const KlyWorld *w, const Zone *z) {
    char id[KLY_ZONE_ID_MAX];
    kly_zone_id_format(z->anchor, id, sizeof id);
    KlyKdlNode *n = kly_kdl_add(d, NULL, "zone");
    kly_kdl_arg(d, n, str_val(d, id));
    kly_kdl_prop(d, n, "name", str_val(d, z->display_name));
    kly_vec_foreach(KlyIVec3, c, &z->cells) {
        KlyKdlNode *cn = kly_kdl_add(d, n, "cell");
        kly_kdl_arg(d, cn, kly_kdl_int(c->x));
        kly_kdl_arg(d, cn, kly_kdl_int(c->y));
        kly_kdl_arg(d, cn, kly_kdl_int(c->z));
    }
    kly_vec_foreach(KlyIVec3, a, &z->aliases) {
        kly_zone_id_format(*a, id, sizeof id);
        kly_kdl_arg(d, kly_kdl_add(d, n, "alias"), str_val(d, id));
    }
    if (z->overlap_set) {
        KlyKdlNode *on = kly_kdl_add(d, n, "overlap");
        for (int f = 0; f < KLY_FACE_COUNT; ++f)
            if (z->overlap_set & KLY_FACE_BIT(f)) kly_kdl_prop(d, on, k_faces[f], kly_kdl_float(z->overlap[f]));
    }
    /* a generated zone, so a game knows before the zone streams in */
    if (z->generator.generated) {
        KlyKdlNode *gn = kly_kdl_add(d, n, "generator");
        kly_kdl_prop(d, gn, "seed", kly_kdl_uint(z->generator.seed));
        kly_kdl_prop(d, gn, "version", kly_kdl_int(z->generator.version));
    }
}

void kly_world_write_kworld(const KlyWorld *w, KlyStrBuf *out) {
    KlyKdlDoc d;
    kly_kdl_init(&d);
    KlyKdlNode *n = kly_kdl_add(&d, NULL, "world");
    kly_kdl_arg(&d, n, str_val(&d, w->key));
    kly_kdl_prop(&d, n, "name", str_val(&d, w->display_name));
    kly_kdl_prop(&d, n, "seed", kly_kdl_uint(w->seed));
    KlyKdlNode *cs = kly_kdl_add(&d, NULL, "cell-size");
    kly_kdl_arg(&d, cs, kly_kdl_int(w->cell_size.x));
    kly_kdl_arg(&d, cs, kly_kdl_int(w->cell_size.y));
    kly_kdl_arg(&d, cs, kly_kdl_int(w->cell_size.z));
    kly_kdl_arg(&d, kly_kdl_add(&d, NULL, "overlap"), kly_kdl_float(w->overlap));
    kly_kdl_arg(&d, kly_kdl_add(&d, NULL, "hlod-levels"), kly_kdl_int(w->hlod_levels));
    kly_kdl_foreach_child(&w->extras.root, x) kdl_copy_node(&d, NULL, x);

    ZoneVec sorted = { 0 };
    kly_vec_foreach(Zone *, z, &w->zones) kly_vec_push(&sorted, *z);
    world_sort(sorted.data, sorted.len, sizeof(Zone *), zone_ptr_cmp);
    kly_vec_foreach(Zone *, z, &sorted) write_zone_node(&d, w, *z);
    kly_vec_free(&sorted);

    EdgeOutVec edges = { 0 };
    collect_edges(w->project, w, true, &edges);
    kly_vec_foreach(EdgeOut, e, &edges) {
        char a[KLY_ZONE_ID_MAX], b[KLY_ZONE_ID_MAX];
        kly_zone_id_format(e->from->anchor, a, sizeof a);
        kly_zone_id_format(e->to_anchor, b, sizeof b);
        KlyKdlNode *en = kly_kdl_add(&d, NULL, "edge");
        kly_kdl_arg(&d, en, str_val(&d, a));
        kly_kdl_arg(&d, en, str_val(&d, b));
        kly_kdl_prop(&d, en, "level", str_val(&d, k_levels[e->level]));
    }
    kly_vec_free(&edges);
    finish_doc(&d, out);
}

typedef struct ReadCtx {
    const char *file;
    KlyStrBuf *err;
    bool ok;
} ReadCtx;

#define READ_FAIL(rc, line, ...) (kdl_err((rc)->err, (rc)->file, (line), __VA_ARGS__), (rc)->ok = false)

static void read_world_header(KlyWorld *w, const KlyKdlNode *n, ReadCtx *rc) {
    const char *key;
    if (!kdl_str_arg(n, 0, &key) || strcmp(key, w->key) != 0) {
        READ_FAIL(rc, n->line, "world key must be \"%s\"", w->key);
        return;
    }
    kly_world_set_display_name(w, kly_kdl_as_str(kly_kdl_get_prop(n, "name"), w->key));
    w->seed = kly_kdl_as_uint(kly_kdl_get_prop(n, "seed"), 0);
}

static void read_world_setting(KlyWorld *w, const KlyKdlNode *n, ReadCtx *rc) {
    if (strcmp(n->name, "cell-size") == 0) {
        KlyIVec3 s;
        if (!kdl_ivec3_args(n, 0, &s) || !kly_world_cell_size_valid(s))
            READ_FAIL(rc, n->line, "cell-size needs three powers of two (metres)");
        else w->cell_size = s;
    } else if (strcmp(n->name, "overlap") == 0) {
        const KlyKdlValue *v = kly_kdl_get_arg(n, 0);
        if (!v || !kly_kdl_is_number(v) || !(kly_kdl_as_float(v, -1) >= 0) || !isfinite(kly_kdl_as_float(v, -1)))
            READ_FAIL(rc, n->line, "overlap needs a non-negative number (metres)");
        else w->overlap = (float)kly_kdl_as_float(v, 16);
    } else {
        const KlyKdlValue *v = kly_kdl_get_arg(n, 0);
        int64_t l = v && v->type == KLY_KDL_INT ? v->i : -1;
        if (l < 1 || l > 16) READ_FAIL(rc, n->line, "hlod-levels needs an integer in [1, 16]");
        else w->hlod_levels = (uint32_t)l;
    }
}

static void read_zone(KlyWorld *w, const KlyKdlNode *n, ReadCtx *rc) {
    const char *ids;
    KlyIVec3 anchor;
    if (!kdl_str_arg(n, 0, &ids) || !kly_zone_id_parse(kly_str(ids), &anchor)) {
        READ_FAIL(rc, n->line, "zone needs a location ID like x+0000.y+0000.z+0000");
        return;
    }
    CellVec cells = { 0 }, aliases = { 0 };
    const KlyKdlNode *overlap = NULL, *generator = NULL;
    kly_kdl_foreach_child(n, c) {
        KlyIVec3 v;
        const char *s;
        if (strcmp(c->name, "cell") == 0) {
            if (kdl_ivec3_args(c, 0, &v)) kly_vec_push(&cells, v);
            else READ_FAIL(rc, c->line, "cell needs three integers");
        } else if (strcmp(c->name, "alias") == 0) {
            if (kdl_str_arg(c, 0, &s) && kly_zone_id_parse(kly_str(s), &v)) kly_vec_push(&aliases, v);
            else READ_FAIL(rc, c->line, "alias needs a location ID");
        } else if (strcmp(c->name, "overlap") == 0) {
            overlap = c;
        } else if (strcmp(c->name, "generator") == 0) {
            generator = c;
        } else {
            READ_FAIL(rc, c->line, "unknown zone entry \"%s\"", c->name);
        }
    }
    KlyMap set = { 0 };
    if (!rc->ok) {
    } else if (!cells.len) {
        READ_FAIL(rc, n->line, "zone %s has no cells", ids);
    } else if (!world_claim_check(w, cells.data, cells.len, &set) || !world_cells_connected(&set)) {
        READ_FAIL(rc, n->line, "zone %s: cells must be in range, unowned and face-connected", ids);
    } else if (world_key_reserved(w, kly_zone_key(w->key, anchor))) {
        READ_FAIL(rc, n->line, "zone %s: location ID already used", ids);
    } else {
        Zone *z = world_zone_new(w, anchor, cells.data, cells.len, kly_kdl_as_str(kly_kdl_get_prop(n, "name"), NULL));
        kly_vec_foreach(KlyIVec3, a, &aliases) {
            KlyZoneKey ak = kly_zone_key(w->key, *a);
            if (world_key_reserved(w, ak)) {
                READ_FAIL(rc, n->line, "zone %s: alias already used", ids);
                continue;
            }
            world_cells_insert(&z->aliases, *a);
            kly_map_set(&w->by_alias, ak, (uint64_t)(uintptr_t)z);
        }
        for (int f = 0; overlap && f < KLY_FACE_COUNT; ++f) {
            const KlyKdlValue *v = kly_kdl_get_prop(overlap, k_faces[f]);
            if (!v) continue;
            /* A negative value means "no override" to the setter; in a file it is an error. */
            float ov = kly_kdl_is_number(v) ? (float)kly_kdl_as_float(v, -1) : -1.0f;
            if (!(ov >= 0.0f) || !kly_world_zone_set_overlap(w, z->key, (KlyFace)f, ov))
                READ_FAIL(rc, overlap->line, "zone %s: overlap %s out of range", ids, k_faces[f]);
        }
        if (generator)
            z->generator = (KlyZoneGenerator){ true, kly_kdl_as_uint(kly_kdl_get_prop(generator, "seed"), 0),
                                               (uint32_t)kly_kdl_as_int(kly_kdl_get_prop(generator, "version"), 0) };
    }
    kly_map_free(&set);
    kly_vec_free(&cells);
    kly_vec_free(&aliases);
}

/* Reads `edge from to level=` where from/to are IDs in `w` (in-world) or
 * fully-qualified (w == NULL). */
static void read_edge(KlyProject *p, KlyWorld *w, const KlyKdlNode *n, ReadCtx *rc) {
    const char *a, *b;
    uint8_t level;
    if (!kdl_str_arg(n, 0, &a) || !kdl_str_arg(n, 1, &b) || !parse_level(kly_kdl_get_prop(n, "level"), &level)) {
        READ_FAIL(rc, n->line, "edge needs two zone IDs and level=\"none\"|\"lod\"|\"full\"");
        return;
    }
    KlyZoneKey ka = 0, kb = 0;
    KlyIVec3 c;
    if (w) {
        if (kly_zone_id_parse(kly_str(a), &c)) ka = kly_world_zone_resolve(w, kly_zone_key(w->key, c));
        if (kly_zone_id_parse(kly_str(b), &c)) kb = kly_world_zone_resolve(w, kly_zone_key(w->key, c));
    } else {
        ka = kly_project_zone_find(p, kly_str(a), NULL);
        kb = kly_project_zone_find(p, kly_str(b), NULL);
    }
    if (!ka || !kb || ka == kb) {
        READ_FAIL(rc, n->line, "edge \"%s\" -> \"%s\": both zones must exist and differ", a, b);
        return;
    }
    kly_project_edge_set(p, ka, kb, (KlyEdgeLevel)level);
}

static bool read_kworld(KlyWorld *w, KlyStr text, const char *file, KlyStrBuf *err) {
    if (w->zones.len) {
        kdl_err(err, file, 0, "world %s already has zones", w->key);
        return false;
    }
    KlyKdlDoc d;
    if (!parse_text(&d, text, file, err)) return false;
    ReadCtx rc = { file, err, true };
    const KlyKdlNode *header = kly_kdl_child(&d.root, "world");
    if (!header) READ_FAIL(&rc, 1, "missing world node");
    else read_world_header(w, header, &rc);
    /* Settings first: zone validation depends on the cell size. */
    kly_kdl_foreach_child(&d.root, n) {
        if (!strcmp(n->name, "cell-size") || !strcmp(n->name, "overlap") || !strcmp(n->name, "hlod-levels"))
            read_world_setting(w, n, &rc);
    }
    if (rc.ok && (w->overlap > (float)KLY_MIN(w->cell_size.x, KLY_MIN(w->cell_size.y, w->cell_size.z)) * 0.5f))
        READ_FAIL(&rc, 1, "overlap is more than half the smallest cell side");
    kly_kdl_foreach_child(&d.root, n) {
        if (!rc.ok) break;
        if (!strcmp(n->name, "zone")) read_zone(w, n, &rc);
    }
    kly_kdl_foreach_child(&d.root, n) {
        if (!rc.ok) break;
        if (!strcmp(n->name, "edge")) read_edge(w->project, w, n, &rc);
        else if (strcmp(n->name, "world") && strcmp(n->name, "zone") && strcmp(n->name, "cell-size") &&
                 strcmp(n->name, "overlap") && strcmp(n->name, "hlod-levels"))
            kdl_copy_node(&w->extras, NULL, n);
    }
    kly_kdl_free(&d);
    return rc.ok;
}

/* Under the write lock: the zone edits take it anyway, and the extras doc
 * is filled in too. */
bool kly_world_read_kworld(KlyWorld *w, KlyStr text, const char *file, KlyStrBuf *err) {
    world_write_begin(w->project);
    bool ok = read_kworld(w, text, file, err);
    world_write_end(w->project);
    return ok;
}

/* ---- links.klinks ---- */

typedef struct LinkOut {
    char from[KLY_ZONE_FQID_MAX], to[KLY_ZONE_FQID_MAX];
    uint8_t level;
} LinkOut;

static int link_cmp(const void *a, const void *b) {
    const LinkOut *x = a, *y = b;
    int r = strcmp(x->from, y->from);
    return r ? r : strcmp(x->to, y->to);
}

void kly_project_write_links(const KlyProject *p, KlyStrBuf *out) {
    KlyVec(LinkOut) links = { 0 };
    kly_vec_foreach(KlyWorld *, w, &p->worlds) {
        EdgeOutVec edges = { 0 };
        collect_edges(p, *w, false, &edges);
        kly_vec_foreach(EdgeOut, e, &edges) {
            LinkOut *l = kly_vec_push_zero(&links);
            kly_zone_fqid_format((*w)->key, e->from->anchor, l->from, sizeof l->from);
            kly_zone_fqid_format(e->to_world, e->to_anchor, l->to, sizeof l->to);
            l->level = e->level;
        }
        kly_vec_free(&edges);
    }
    world_sort(links.data, links.len, sizeof(LinkOut), link_cmp);
    KlyKdlDoc d;
    kly_kdl_init(&d);
    kly_vec_foreach(LinkOut, l, &links) {
        KlyKdlNode *en = kly_kdl_add(&d, NULL, "edge");
        kly_kdl_arg(&d, en, str_val(&d, l->from));
        kly_kdl_arg(&d, en, str_val(&d, l->to));
        kly_kdl_prop(&d, en, "level", str_val(&d, k_levels[l->level]));
    }
    kly_vec_free(&links);
    kly_kdl_foreach_child(&p->link_extras.root, x) kdl_copy_node(&d, NULL, x);
    finish_doc(&d, out);
}

bool kly_project_read_links(KlyProject *p, KlyStr text, const char *file, KlyStrBuf *err) {
    KlyKdlDoc d;
    if (!parse_text(&d, text, file, err)) return false;
    ReadCtx rc = { file, err, true };
    world_write_begin(p);
    kly_kdl_foreach_child(&d.root, n) {
        if (!strcmp(n->name, "edge")) read_edge(p, NULL, n, &rc);
        else kdl_copy_node(&p->link_extras, NULL, n);
    }
    world_write_end(p);
    kly_kdl_free(&d);
    return rc.ok;
}

KlyKdlDoc *kly_project_link_extras(KlyProject *p) { return &p->link_extras; }

/* ---- paths, save, load ---- */

void kly_project_world_path(const KlyWorld *w, const char *root, KlyStrBuf *out) {
    kly_sb_appendf(out, "%s/worlds/%s/%s.kworld", root, w->key, w->key);
}

void kly_project_zone_path(const KlyWorld *w, KlyIVec3 anchor, const char *root, KlyStrBuf *out) {
    char id[KLY_ZONE_ID_MAX];
    kly_zone_id_format(anchor, id, sizeof id);
    kly_sb_appendf(out, "%s/worlds/%s/zones/%s.kzone", root, w->key, id);
}

static bool write_text(const char *path, const KlyStrBuf *text) {
    KlyStr dir = kly_path_dirname(kly_str(path));
    char *d = kly_strndup(dir.ptr, dir.len);
    bool ok = kly_fs_mkdirs(d) && kly_fs_write(path, text->data ? text->data : "", text->len);
    kly_free(d);
    if (!ok) kly_log_error("project: cannot write %s", path);
    return ok;
}

bool kly_project_save(const KlyProject *p, const char *root) {
    KlyStrBuf path = { 0 }, text = { 0 };
    bool ok = true;
    kly_sb_appendf(&path, "%s/project.kproj", root);
    kly_project_write_kproj(p, &text);
    ok = write_text(path.data, &text) && ok;
    kly_sb_clear(&path);
    kly_sb_clear(&text);
    kly_sb_appendf(&path, "%s/links.klinks", root);
    kly_project_write_links(p, &text);
    ok = write_text(path.data, &text) && ok;
    kly_vec_foreach(KlyWorld *, w, &p->worlds) {
        kly_sb_clear(&path);
        kly_sb_clear(&text);
        kly_project_world_path(*w, root, &path);
        kly_world_write_kworld(*w, &text);
        ok = write_text(path.data, &text) && ok;
    }
    kly_sb_free(&path);
    kly_sb_free(&text);
    return ok;
}

static bool read_file(const char *path, bool required, KlyStrBuf *err, char **out, size_t *size) {
    *out = kly_fs_read(path, size);
    if (*out || !required) return true;
    kdl_err(err, path, 0, "cannot read file");
    return false;
}

KlyProject *kly_project_load(const char *root, KlyEcs *ecs, KlyStrBuf *err) {
    KlyProject *p = kly_project_create(&(KlyProjectDesc){ .ecs = ecs });
    KlyStrBuf path = { 0 };
    char *text = NULL;
    size_t size;
    kly_sb_appendf(&path, "%s/project.kproj", root);
    bool ok = read_file(path.data, true, err, &text, &size) &&
              kly_project_read_kproj(p, (KlyStr){ text, size }, path.data, err);
    kly_free(text);
    for (uint32_t i = 0; ok && i < p->worlds.len; ++i) {
        KlyWorld *w = p->worlds.data[i];
        kly_sb_clear(&path);
        kly_project_world_path(w, root, &path);
        text = NULL;
        ok = read_file(path.data, true, err, &text, &size) &&
             kly_world_read_kworld(w, (KlyStr){ text, size }, path.data, err);
        kly_free(text);
    }
    kly_vec_foreach(PairRec, r, &p->pairs) {
        if (ok && !kly_iv3_eq(kly_project_world(p, r->a)->cell_size, kly_project_world(p, r->b)->cell_size)) {
            kdl_err(err, "project.kproj", 0, "paired worlds %s and %s must share a cell size", r->a, r->b);
            ok = false;
        }
    }
    if (ok) {
        kly_sb_clear(&path);
        kly_sb_appendf(&path, "%s/links.klinks", root);
        text = NULL;
        ok = read_file(path.data, false, err, &text, &size);
        if (ok && text) ok = kly_project_read_links(p, (KlyStr){ text, size }, path.data, err);
        kly_free(text);
    }
    kly_sb_free(&path);
    if (!ok) {
        kly_project_destroy(p);
        return NULL;
    }
    return p;
}

KlyProject *kly_project_scaffold(const char *name, const char *root, KlyEcs *ecs) {
    KlyProject *p = kly_project_create(&(KlyProjectDesc){ .name = name, .ecs = ecs });
    KlyWorld *w = kly_project_world_create(p, &(KlyWorldDesc){ .key = "Main"});
    KlyZoneKey key = 0;
    KlyIVec3 origin = kly_iv3(0, 0, 0);
    KLY_CHECK(w && kly_world_zone_create(w, &origin, 1, NULL, &key));
    p->start_zone = key;
    if (root && !kly_project_save(p, root)) {
        kly_project_destroy(p);
        return NULL;
    }
    return p;
}
