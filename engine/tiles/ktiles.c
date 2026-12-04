/* .ktiles text format: parsing (with line-numbered errors) and canonical writing. */
#include "kly/fs.h"
#include "tiles/tiles_internal.h"

#include <math.h>
#include <stdlib.h>

static const char *face_names[KLY_TILE_FACE_COUNT] = { "px", "nx", "py", "ny", "pz", "nz" };
static const char *connect_names[8] = { "px", "pxnz", "nz", "nxnz", "nx", "nxpz", "pz", "pxpz" };
static const char *sym_names[] = { "symmetric", "asymmetric", "all", "rot2", "mirror", "axis", "none" };

/* ---- parsing helpers ---- */

typedef struct Parse {
    KlyTileset *ts;
    KlyTilesetError *err;
} Parse;

static bool check_props(Parse *p, const KlyKdlNode *n, const char *const *allowed, uint32_t max_args) {
    if (n->arg_count > max_args) {
        tiles_error(p->err, n->line, "%s: too many arguments", n->name);
        return false;
    }
    for (const KlyKdlEntry *e = n->entries; e; e = e->next) {
        if (!e->key) continue;
        bool ok = false;
        for (const char *const *a = allowed; a && *a; ++a)
            if (strcmp(*a, e->key) == 0) ok = true;
        if (!ok) {
            tiles_error(p->err, n->line, "%s: unknown property '%s'", n->name, e->key);
            return false;
        }
    }
    return true;
}

static const char *arg_str(Parse *p, const KlyKdlNode *n, uint32_t i) {
    const KlyKdlValue *v = kly_kdl_get_arg(n, i);
    if (!v || v->type != KLY_KDL_STRING) {
        tiles_error(p->err, n->line, "%s: argument %u must be a string", n->name, i + 1);
        return NULL;
    }
    return v->s;
}

static bool prop_int(Parse *p, const KlyKdlNode *n, const char *key, int64_t lo, int64_t hi, int64_t *out) {
    const KlyKdlValue *v = kly_kdl_get_prop(n, key);
    if (!v) return true;
    if (v->type != KLY_KDL_INT || v->i < lo || v->i > hi) {
        tiles_error(p->err, n->line, "%s: '%s' must be an integer in [%lld, %lld]", n->name, key, (long long)lo,
                    (long long)hi);
        return false;
    }
    *out = v->i;
    return true;
}

static bool prop_bool(Parse *p, const KlyKdlNode *n, const char *key, bool *out) {
    const KlyKdlValue *v = kly_kdl_get_prop(n, key);
    if (!v) return true;
    if (v->type != KLY_KDL_BOOL) {
        tiles_error(p->err, n->line, "%s: '%s' must be #true or #false", n->name, key);
        return false;
    }
    *out = v->b;
    return true;
}

static const char *prop_str(Parse *p, const KlyKdlNode *n, const char *key, bool *bad) {
    const KlyKdlValue *v = kly_kdl_get_prop(n, key);
    if (!v) return NULL;
    if (v->type != KLY_KDL_STRING) {
        tiles_error(p->err, n->line, "%s: '%s' must be a string", n->name, key);
        *bad = true;
        return NULL;
    }
    return v->s;
}

static bool name_ok(Parse *p, const KlyKdlNode *n, const char *s, const char *what) {
    if (!*s || strpbrk(s, "@'*! ")) {
        tiles_error(p->err, n->line, "%s name \"%s\" is empty or contains one of @ ' * ! space", what, s);
        return false;
    }
    return true;
}

static int parse_layer(const char *s) {
    for (uint32_t l = 0; l < KLY_TILE_LAYER_COUNT; ++l)
        if (strcmp(s, kly_tile_layer_name(l)) == 0) return (int)l;
    return -1;
}

static bool parse_socket_ref(Parse *p, const KlyKdlNode *n, const char *s, bool vertical, KlySocketRef *out) {
    char buf[128];
    size_t len = strlen(s);
    if (len == 0 || len >= sizeof buf) {
        tiles_error(p->err, n->line, "bad socket reference \"%s\"", s);
        return false;
    }
    memcpy(buf, s, len + 1);
    uint8_t orient = 0;
    if (buf[len - 1] == '\'') {
        orient |= vertical ? KLY_XFORM_MIRROR : 1u;
        buf[--len] = 0;
    }
    char *at = strchr(buf, '@');
    if (at) {
        if (!vertical || at[1] < '0' || at[1] > '3' || at[2]) {
            tiles_error(p->err, n->line, "bad socket orientation in \"%s\" (\"@0\"..\"@3\" on top/bottom only)", s);
            return false;
        }
        orient |= (uint8_t)(at[1] - '0');
        *at = 0;
    }
    int32_t id = kly_tileset_find_socket(p->ts, buf);
    if (id < 0) {
        tiles_error(p->err, n->line, "unknown socket \"%s\"", buf);
        return false;
    }
    out->socket = (uint16_t)id;
    out->orient = orient;
    return true;
}

static bool parse_face_set(Parse *p, const KlyKdlNode *n, const char *s, uint8_t *out) {
    if (strcmp(s, "all") == 0) { *out = 0x3f; return true; }
    if (strcmp(s, "horizontal") == 0) { *out = 0x33; return true; }
    if (strcmp(s, "vertical") == 0) { *out = 0x0c; return true; }
    uint8_t m = 0;
    const char *q = s;
    while (*q) {
        while (*q == ' ') q++;
        if (!*q) break;
        const char *e = q;
        while (*e && *e != ' ') e++;
        bool found = false;
        for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT; ++f)
            if ((size_t)(e - q) == 2 && strncmp(q, face_names[f], 2) == 0) { m |= (uint8_t)(1u << f); found = true; }
        if (!found) {
            tiles_error(p->err, n->line, "bad face list \"%s\"", s);
            return false;
        }
        q = e;
    }
    *out = m;
    return true;
}

static bool parse_corners(Parse *p, const KlyKdlNode *n, const char *s, KlyTileDef *t) {
    if (strcmp(s, "any") == 0) {
        t->corner_rule = KLY_CORNERS_ANY;
        t->corners = 0;
        return true;
    }
    if (strlen(s) != 9 || s[4] != '/') goto bad;
    uint8_t m = 0;
    for (int i = 0, b = 0; i < 9; ++i) {
        if (i == 4) continue;
        if (s[i] == '1') m |= (uint8_t)(1u << b);
        else if (s[i] != '0') goto bad;
        b++;
    }
    t->corner_rule = KLY_CORNERS_MASK;
    t->corners = m;
    return true;
bad:
    tiles_error(p->err, n->line, "corners must be \"any\" or \"bbbb/tttt\" with 0/1 digits, got \"%s\"", s);
    return false;
}

static bool tile_list(Parse *p, const KlyKdlNode *n, uint32_t first, KlyTileIndexList *out) {
    for (uint32_t i = first; i < n->arg_count; ++i) {
        const char *s = arg_str(p, n, i);
        if (!s) return false;
        int32_t t = kly_tileset_find_tile(p->ts, s);
        if (t < 0) {
            tiles_error(p->err, n->line, "%s: unknown tile \"%s\"", n->name, s);
            return false;
        }
        kly_vec_push(out, (uint32_t)t);
    }
    return true;
}

/* `spawn name=".." { offset x y z; <components> }`: kept as text. The
 * components are only known to the runtime that spawns them; here the node
 * must be well formed. */
static bool parse_spawn(Parse *p, const KlyKdlNode *c, KlyTileDef *t) {
    static const char *const sp[] = { "name", NULL };
    if (!check_props(p, c, sp, 0)) return false;
    bool bad = false;
    prop_str(p, c, "name", &bad);
    if (bad) return false;
    if (t->spawn) {
        tiles_error(p->err, c->line, "tile \"%s\": only one spawn", t->name);
        return false;
    }
    const KlyKdlNode *off = kly_kdl_child(c, "offset");
    if (off) {
        for (uint32_t i = 0; i < 3; ++i)
            if (!kly_kdl_is_number(kly_kdl_get_arg(off, i)) || off->arg_count != 3) {
                tiles_error(p->err, off->line, "tile \"%s\": spawn offset needs three numbers", t->name);
                return false;
            }
    }
    KlyKdlDoc tmp;
    kly_kdl_init(&tmp);
    kly_kdl_copy_node(&tmp, NULL, c);
    KlyStrBuf sb = { 0 };
    kly_kdl_write(&tmp.root, &sb);
    t->spawn = kly_strdup(kly_sb_cstr(&sb));
    kly_sb_free(&sb);
    kly_kdl_free(&tmp);
    return true;
}

static bool parse_tile_body(Parse *p, const KlyKdlNode *tn, KlyTileDef *t) {
    static const char *const tile_props[] = { "layer", "mesh", "material", "weight", "rotations", "mirror", NULL };
    if (!check_props(p, tn, tile_props, 1)) return false;
    bool bad = false;
    const char *mesh = prop_str(p, tn, "mesh", &bad);
    if (bad) return false;
    if (mesh && *mesh) t->mesh = kly_strdup(mesh);
    const char *material = prop_str(p, tn, "material", &bad);
    if (bad) return false;
    if (material && *material) t->material = kly_strdup(material);
    int64_t w = t->weight, r = t->rotations;
    if (!prop_int(p, tn, "weight", 0, 1000000000, &w)) return false;
    if (!prop_int(p, tn, "rotations", 1, 4, &r)) return false;
    if (r == 3) {
        tiles_error(p->err, tn->line, "tile \"%s\": rotations must be 1, 2 or 4", t->name);
        return false;
    }
    t->weight = (uint32_t)w;
    t->rotations = (uint8_t)r;
    if (!prop_bool(p, tn, "mirror", &t->mirror)) return false;
    bool seen_faces = false;

    kly_kdl_foreach_child(tn, c) {
        const char *nm = c->name;
        if (strcmp(nm, "faces") == 0) {
            static const char *const fp[] = { "px", "nx", "py", "ny", "pz", "nz", "sides", "top", "bottom", NULL };
            if (!check_props(p, c, fp, 0)) return false;
            seen_faces = true;
            const char *sides = prop_str(p, c, "sides", &bad);
            if (bad) return false;
            if (sides) {
                KlySocketRef s;
                if (!parse_socket_ref(p, c, sides, false, &s)) return false;
                t->faces[KLY_FACE_PX] = t->faces[KLY_FACE_NX] = t->faces[KLY_FACE_PZ] = t->faces[KLY_FACE_NZ] = s;
            }
            for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT; ++f) {
                const char *v = prop_str(p, c, face_names[f], &bad);
                if (!v && f == KLY_FACE_PY) v = prop_str(p, c, "top", &bad);
                if (!v && f == KLY_FACE_NY) v = prop_str(p, c, "bottom", &bad);
                if (bad) return false;
                if (v && !parse_socket_ref(p, c, v, kly_face_is_vertical(f), &t->faces[f])) return false;
            }
        } else if (strcmp(nm, "tags") == 0) {
            if (!check_props(p, c, NULL, 64)) return false;
            for (uint32_t i = 0; i < c->arg_count; ++i) {
                const char *s = arg_str(p, c, i);
                if (!s) return false;
                int32_t tg = kly_tileset_tag(p->ts, s);
                if (tg < 0) {
                    tiles_error(p->err, c->line, "too many tags (max %d)", KLY_TILE_MAX_TAGS);
                    return false;
                }
                t->tags |= 1u << tg;
            }
        } else if (strcmp(nm, "corners") == 0) {
            if (!check_props(p, c, NULL, 1)) return false;
            const char *s = arg_str(p, c, 0);
            if (!s || !parse_corners(p, c, s, t)) return false;
        } else if (strcmp(nm, "connects") == 0) {
            if (!check_props(p, c, NULL, 8)) return false;
            t->has_connects = true;
            t->connects = 0;
            for (uint32_t i = 0; i < c->arg_count; ++i) {
                const char *s = arg_str(p, c, i);
                if (!s) return false;
                bool found = false;
                for (uint32_t k = 0; k < 8; ++k)
                    if (strcmp(s, connect_names[k]) == 0) { t->connects |= (uint8_t)(1u << k); found = true; }
                if (!found) {
                    tiles_error(p->err, c->line, "unknown connection \"%s\"", s);
                    return false;
                }
            }
        } else if (strcmp(nm, "grounded") == 0 || strcmp(nm, "exterior-only") == 0 || strcmp(nm, "empty") == 0) {
            if (!check_props(p, c, NULL, 0)) return false;
            t->flags |= nm[0] == 'g' ? KLY_TILE_GROUNDED : nm[0] == 'e' && nm[1] == 'x' ? KLY_TILE_EXTERIOR_ONLY
                                                                                        : KLY_TILE_EMPTY;
        } else if (strcmp(nm, "height") == 0) {
            static const char *const hp[] = { "min", "max", NULL };
            if (!check_props(p, c, hp, 0)) return false;
            int64_t lo = INT32_MIN, hi = INT32_MAX;
            if (!prop_int(p, c, "min", INT32_MIN, INT32_MAX, &lo)) return false;
            if (!prop_int(p, c, "max", INT32_MIN, INT32_MAX, &hi)) return false;
            t->has_height = true;
            t->height_min = (int32_t)lo;
            t->height_max = (int32_t)hi;
        } else if (strcmp(nm, "max-count") == 0) {
            if (!check_props(p, c, NULL, 1)) return false;
            const KlyKdlValue *v = kly_kdl_get_arg(c, 0);
            if (!v || v->type != KLY_KDL_INT || v->i < 1 || v->i > UINT32_MAX) {
                tiles_error(p->err, c->line, "max-count needs a positive integer");
                return false;
            }
            t->max_count = (uint32_t)v->i;
        } else if (strcmp(nm, "needs") == 0) {
            static const char *const np[] = { "faces", NULL };
            if (!check_props(p, c, np, 64)) return false;
            if (!c->arg_count) {
                tiles_error(p->err, c->line, "needs: list at least one tile");
                return false;
            }
            if (!tile_list(p, c, 0, &t->needs)) return false;
            const char *fs = prop_str(p, c, "faces", &bad);
            if (bad) return false;
            t->needs_faces = 0x3f;
            if (fs && !parse_face_set(p, c, fs, &t->needs_faces)) return false;
        } else if (strcmp(nm, "on") == 0 || strcmp(nm, "not-on") == 0) {
            static const char *const op[] = { "align", NULL };
            bool on = nm[1] == 'n';
            if (!check_props(p, c, on ? op : NULL, 64)) return false;
            const char *ls = arg_str(p, c, 0);
            if (!ls) return false;
            int layer = parse_layer(ls);
            if (layer < 0) {
                tiles_error(p->err, c->line, "unknown layer \"%s\"", ls);
                return false;
            }
            if (t->host_layer >= 0 && t->host_layer != layer) {
                tiles_error(p->err, c->line, "tile \"%s\": host rules must all name the same layer", t->name);
                return false;
            }
            t->host_layer = (int8_t)layer;
            if (c->arg_count < 2) {
                tiles_error(p->err, c->line, "%s: list at least one tile", nm);
                return false;
            }
            if (!tile_list(p, c, 1, on ? &t->host : &t->not_host)) return false;
            if (on && !prop_bool(p, c, "align", &t->host_align)) return false;
        } else if (strcmp(nm, "spawn") == 0) {
            if (!parse_spawn(p, c, t)) return false;
        } else {
            tiles_error(p->err, c->line, "tile \"%s\": unknown node '%s'", t->name, nm);
            return false;
        }
    }
    if (!seen_faces) {
        tiles_error(p->err, tn->line, "tile \"%s\" has no faces", t->name);
        return false;
    }
    for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT; ++f) {
        if (t->faces[f].socket == 0xFFFF) {
            tiles_error(p->err, tn->line, "tile \"%s\": face %s has no socket", t->name, face_names[f]);
            return false;
        }
    }
    return true;
}

static bool parse_doc(Parse *p, const KlyKdlDoc *doc) {
    KlyTileset *ts = p->ts;
    const KlyKdlNode *root = NULL;
    kly_kdl_foreach_child(&doc->root, n) {
        if (strcmp(n->name, "tileset") != 0 || root) {
            tiles_error(p->err, n->line, "expected a single top-level 'tileset' node, got '%s'", n->name);
            return false;
        }
        root = n;
    }
    if (!root) {
        tiles_error(p->err, 1, "no 'tileset' node");
        return false;
    }
    static const char *const ts_props[] = { "version", NULL };
    if (!check_props(p, root, ts_props, 1)) return false;
    const char *name = arg_str(p, root, 0);
    if (!name) return false;
    kly_free(ts->name);
    ts->name = kly_strdup(name);
    int64_t ver = 1;
    if (!prop_int(p, root, "version", 0, UINT32_MAX, &ver)) return false;
    ts->version = (uint32_t)ver;

    /* Pass 1: declarations, so tiles may reference tiles declared later. */
    kly_kdl_foreach_child(root, n) {
        if (strcmp(n->name, "grid") == 0) {
            if (!check_props(p, n, NULL, 3)) return false;
            for (uint32_t i = 0; i < 3; ++i) {
                const KlyKdlValue *v = kly_kdl_get_arg(n, i);
                if (!v || !kly_kdl_is_number(v) || !(kly_kdl_as_float(v, 0) > 0) || !isfinite(kly_kdl_as_float(v, 0))) {
                    tiles_error(p->err, n->line, "grid needs three positive numbers");
                    return false;
                }
                if (kly_kdl_as_float(v, 0) < 1.0 / KLY_TILES_PER_CELL_MAX) {
                    tiles_error(p->err, n->line,
                                "grid unit %g is too small: a 1 m cell would hold more than %d tiles per axis",
                                kly_kdl_as_float(v, 0), KLY_TILES_PER_CELL_MAX);
                    return false;
                }
                ts->grid[i] = kly_kdl_as_float(v, 1);
            }
        } else if (strcmp(n->name, "tags") == 0) {
            if (!check_props(p, n, NULL, KLY_TILE_MAX_TAGS)) return false;
            for (uint32_t i = 0; i < n->arg_count; ++i) {
                const char *s = arg_str(p, n, i);
                if (!s || kly_tileset_tag(ts, s) < 0) return false;
            }
        } else if (strcmp(n->name, "socket") == 0) {
            static const char *const sp[] = { "vertical", "symmetry", "self", "any", NULL };
            if (!check_props(p, n, sp, 1)) return false;
            const char *s = arg_str(p, n, 0);
            if (!s || !name_ok(p, n, s, "socket")) return false;
            if (kly_tileset_find_socket(ts, s) >= 0) {
                tiles_error(p->err, n->line, "duplicate socket \"%s\"", s);
                return false;
            }
            bool vertical = false, self = true, any = false, bad = false;
            if (!prop_bool(p, n, "vertical", &vertical) || !prop_bool(p, n, "self", &self) ||
                !prop_bool(p, n, "any", &any))
                return false;
            const char *sym = prop_str(p, n, "symmetry", &bad);
            if (bad) return false;
            int symv = vertical ? KLY_SOCKET_SYM_ALL : KLY_SOCKET_SYMMETRIC;
            if (sym) {
                symv = -1;
                for (int i = 0; i < (int)KLY_ARRAY_COUNT(sym_names); ++i)
                    if (strcmp(sym, sym_names[i]) == 0) symv = i;
                if (symv < 0 || (vertical != (symv >= KLY_SOCKET_SYM_ALL))) {
                    tiles_error(p->err, n->line, "socket \"%s\": symmetry \"%s\" is not valid for a %s socket", s,
                                sym, vertical ? "vertical" : "horizontal");
                    return false;
                }
            }
            int32_t id = kly_tileset_add_socket(ts, s, vertical, (KlySocketSymmetry)symv);
            ts->sockets.data[id].self = self;
            ts->sockets.data[id].any = any;
            ts->sockets.data[id].line = n->line;
        } else if (strcmp(n->name, "tile") == 0) {
            const char *s = arg_str(p, n, 0);
            if (!s || !name_ok(p, n, s, "tile")) return false;
            if (kly_tileset_find_tile(ts, s) >= 0) {
                tiles_error(p->err, n->line, "duplicate tile \"%s\"", s);
                return false;
            }
            bool bad = false;
            const char *ls = prop_str(p, n, "layer", &bad);
            if (bad) return false;
            int layer = ls ? parse_layer(ls) : 0;
            if (layer < 0) {
                tiles_error(p->err, n->line, "tile \"%s\": unknown layer \"%s\"", s, ls);
                return false;
            }
            KlyTileDef *t = kly_tileset_add_tile(ts, s, (uint32_t)layer);
            t->line = n->line;
        } else if (strcmp(n->name, "compat") != 0) {
            tiles_error(p->err, n->line, "unknown node '%s'", n->name);
            return false;
        }
    }
    /* Pass 2: compat pairs and tile bodies. */
    uint32_t ti = 0;
    kly_kdl_foreach_child(root, n) {
        if (strcmp(n->name, "compat") == 0) {
            if (!check_props(p, n, NULL, 2)) return false;
            const char *a = arg_str(p, n, 0), *b = a ? arg_str(p, n, 1) : NULL;
            if (!a || !b) return false;
            int32_t ia = kly_tileset_find_socket(ts, a), ib = kly_tileset_find_socket(ts, b);
            if (ia < 0 || ib < 0) {
                tiles_error(p->err, n->line, "compat: unknown socket \"%s\"", ia < 0 ? a : b);
                return false;
            }
            if (ts->sockets.data[ia].vertical != ts->sockets.data[ib].vertical) {
                tiles_error(p->err, n->line, "compat \"%s\" \"%s\": vertical and horizontal sockets can't pair", a, b);
                return false;
            }
            kly_tileset_add_compat(ts, (uint32_t)ia, (uint32_t)ib);
        } else if (strcmp(n->name, "tile") == 0) {
            if (!parse_tile_body(p, n, &ts->tiles.data[ti++])) return false;
        }
    }
    return true;
}

bool kly_tileset_parse(KlyTileset *ts, KlyStr text, KlyTilesetError *err) {
    kly_tileset_init(ts, "tileset");
    if (err) { err->msg[0] = 0; err->line = 0; }
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    bool ok = kly_kdl_parse(&doc, text);
    if (!ok) {
        tiles_error(err, doc.error_line, "%s", doc.error);
    } else {
        Parse p = { ts, err };
        ok = parse_doc(&p, &doc);
        if (ok) ok = kly_tileset_compile(ts, err);
    }
    kly_kdl_free(&doc);
    return ok;
}

bool kly_tileset_load(KlyTileset *ts, const char *path, KlyTilesetError *err) {
    size_t size = 0;
    char *text = kly_fs_read(path, &size);
    if (!text) {
        kly_tileset_init(ts, "tileset");
        tiles_error(err, 0, "can't read %s", path);
        return false;
    }
    bool ok = kly_tileset_parse(ts, (KlyStr){ text, size }, err);
    if (!ok) kly_log_error("%s:%u: %s", path, err ? err->line : 0, err ? err->msg : "parse error");
    kly_free(text);
    return ok;
}

/* ---- writing ---- */

static void socket_ref_text(const KlyTileset *ts, KlySocketRef r, bool vertical, char *buf, size_t cap) {
    const char *name = r.socket < ts->sockets.len ? ts->sockets.data[r.socket].name : "?";
    if (vertical) {
        if (r.orient & 3u) snprintf(buf, cap, "%s@%u%s", name, r.orient & 3u, (r.orient & KLY_XFORM_MIRROR) ? "'" : "");
        else snprintf(buf, cap, "%s%s", name, (r.orient & KLY_XFORM_MIRROR) ? "'" : "");
    } else {
        snprintf(buf, cap, "%s%s", name, (r.orient & 1u) ? "'" : "");
    }
}

static void add_str_arg(KlyKdlDoc *doc, KlyKdlNode *n, const char *s) { kly_kdl_arg(doc, n, kly_kdl_str(doc, s)); }

static void write_face_set(char *buf, size_t cap, uint8_t m) {
    if (m == 0x3f) { snprintf(buf, cap, "all"); return; }
    if (m == 0x33) { snprintf(buf, cap, "horizontal"); return; }
    if (m == 0x0c) { snprintf(buf, cap, "vertical"); return; }
    buf[0] = 0;
    for (uint32_t f = 0; f < KLY_TILE_FACE_COUNT; ++f) {
        if (!(m & (1u << f))) continue;
        size_t l = strlen(buf);
        snprintf(buf + l, cap - l, "%s%s", l ? " " : "", face_names[f]);
    }
}

void tiles_write(const KlyTileset *ts, KlyStrBuf *out, bool spawns) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *root = kly_kdl_add(&doc, NULL, "tileset");
    add_str_arg(&doc, root, ts->name);
    kly_kdl_prop(&doc, root, "version", kly_kdl_int(ts->version));
    KlyKdlNode *g = kly_kdl_add(&doc, root, "grid");
    for (int i = 0; i < 3; ++i) kly_kdl_arg(&doc, g, kly_kdl_float(ts->grid[i]));
    if (ts->tag_count) {
        KlyKdlNode *t = kly_kdl_add(&doc, root, "tags");
        for (uint32_t i = 0; i < ts->tag_count; ++i) add_str_arg(&doc, t, ts->tags[i]);
    }
    kly_vec_foreach(const KlySocketDef, s, &ts->sockets) {
        KlyKdlNode *n = kly_kdl_add(&doc, root, "socket");
        add_str_arg(&doc, n, s->name);
        if (s->vertical) kly_kdl_prop(&doc, n, "vertical", kly_kdl_bool(true));
        uint8_t dflt = s->vertical ? KLY_SOCKET_SYM_ALL : KLY_SOCKET_SYMMETRIC;
        if (s->symmetry != dflt && s->symmetry < KLY_ARRAY_COUNT(sym_names))
            kly_kdl_prop(&doc, n, "symmetry", kly_kdl_str(&doc, sym_names[s->symmetry]));
        if (!s->self) kly_kdl_prop(&doc, n, "self", kly_kdl_bool(false));
        if (s->any) kly_kdl_prop(&doc, n, "any", kly_kdl_bool(true));
    }
    kly_vec_foreach(const KlySocketPair, c, &ts->compat) {
        KlyKdlNode *n = kly_kdl_add(&doc, root, "compat");
        add_str_arg(&doc, n, ts->sockets.data[c->a].name);
        add_str_arg(&doc, n, ts->sockets.data[c->b].name);
    }
    char buf[256];
    kly_vec_foreach(const KlyTileDef, t, &ts->tiles) {
        KlyKdlNode *n = kly_kdl_add(&doc, root, "tile");
        add_str_arg(&doc, n, t->name);
        kly_kdl_prop(&doc, n, "layer", kly_kdl_str(&doc, kly_tile_layer_name(t->layer)));
        if (t->mesh) kly_kdl_prop(&doc, n, "mesh", kly_kdl_str(&doc, t->mesh));
        if (t->material) kly_kdl_prop(&doc, n, "material", kly_kdl_str(&doc, t->material));
        kly_kdl_prop(&doc, n, "weight", kly_kdl_int(t->weight));
        if (t->rotations != 1) kly_kdl_prop(&doc, n, "rotations", kly_kdl_int(t->rotations));
        if (t->mirror) kly_kdl_prop(&doc, n, "mirror", kly_kdl_bool(true));
        KlyKdlNode *f = kly_kdl_add(&doc, n, "faces");
        for (uint32_t i = 0; i < KLY_TILE_FACE_COUNT; ++i) {
            if (t->faces[i].socket >= ts->sockets.len) continue;
            socket_ref_text(ts, t->faces[i], kly_face_is_vertical(i), buf, sizeof buf);
            kly_kdl_prop(&doc, f, face_names[i], kly_kdl_str(&doc, buf));
        }
        if (t->tags) {
            KlyKdlNode *tg = kly_kdl_add(&doc, n, "tags");
            for (uint32_t b = 0; b < ts->tag_count; ++b)
                if (t->tags & (1u << b)) add_str_arg(&doc, tg, ts->tags[b]);
        }
        if (t->corner_rule == KLY_CORNERS_ANY) {
            add_str_arg(&doc, kly_kdl_add(&doc, n, "corners"), "any");
        } else if (t->corner_rule == KLY_CORNERS_MASK) {
            char cs[10];
            for (int i = 0, b = 0; i < 9; ++i) cs[i] = i == 4 ? '/' : ((t->corners >> b++) & 1u) ? '1' : '0';
            cs[9] = 0;
            add_str_arg(&doc, kly_kdl_add(&doc, n, "corners"), cs);
        }
        if (t->has_connects) {
            KlyKdlNode *cn = kly_kdl_add(&doc, n, "connects");
            for (uint32_t k = 0; k < 8; ++k)
                if (t->connects & (1u << k)) add_str_arg(&doc, cn, connect_names[k]);
        }
        if (t->flags & KLY_TILE_GROUNDED) kly_kdl_add(&doc, n, "grounded");
        if (t->flags & KLY_TILE_EXTERIOR_ONLY) kly_kdl_add(&doc, n, "exterior-only");
        if (t->flags & KLY_TILE_EMPTY) kly_kdl_add(&doc, n, "empty");
        if (t->has_height) {
            KlyKdlNode *h = kly_kdl_add(&doc, n, "height");
            if (t->height_min != INT32_MIN) kly_kdl_prop(&doc, h, "min", kly_kdl_int(t->height_min));
            if (t->height_max != INT32_MAX) kly_kdl_prop(&doc, h, "max", kly_kdl_int(t->height_max));
        }
        if (t->max_count) kly_kdl_arg(&doc, kly_kdl_add(&doc, n, "max-count"), kly_kdl_int(t->max_count));
        if (t->needs.len) {
            KlyKdlNode *nd = kly_kdl_add(&doc, n, "needs");
            for (uint32_t i = 0; i < t->needs.len; ++i) add_str_arg(&doc, nd, ts->tiles.data[t->needs.data[i]].name);
            if (t->needs_faces != 0x3f) {
                write_face_set(buf, sizeof buf, t->needs_faces);
                kly_kdl_prop(&doc, nd, "faces", kly_kdl_str(&doc, buf));
            }
        }
        if (t->host_layer >= 0) {
            const char *ln = kly_tile_layer_name((uint32_t)t->host_layer);
            if (t->host.len) {
                KlyKdlNode *on = kly_kdl_add(&doc, n, "on");
                add_str_arg(&doc, on, ln);
                for (uint32_t i = 0; i < t->host.len; ++i) add_str_arg(&doc, on, ts->tiles.data[t->host.data[i]].name);
                if (t->host_align) kly_kdl_prop(&doc, on, "align", kly_kdl_bool(true));
            }
            if (t->not_host.len) {
                KlyKdlNode *no = kly_kdl_add(&doc, n, "not-on");
                add_str_arg(&doc, no, ln);
                for (uint32_t i = 0; i < t->not_host.len; ++i)
                    add_str_arg(&doc, no, ts->tiles.data[t->not_host.data[i]].name);
            }
        }
        if (t->spawn && spawns) {
            KlyKdlDoc tmp;
            kly_kdl_init(&tmp);
            if (kly_kdl_parse(&tmp, kly_str(t->spawn)) && tmp.root.first_child)
                kly_kdl_copy_node(&doc, n, tmp.root.first_child);
            kly_kdl_free(&tmp);
        }
    }
    kly_kdl_write(&doc.root, out);
    kly_kdl_free(&doc);
}

bool kly_tileset_save(const KlyTileset *ts, const char *path) {
    KlyStrBuf sb = { 0 };
    kly_tileset_write(ts, &sb);
    bool ok = kly_fs_write(path, sb.data, sb.len);
    kly_sb_free(&sb);
    return ok;
}

/* ---- cell tokens (grid sections) ---- */

void tiles_format_cell(const KlyTileset *ts, KlyTileCell c, KlyStrBuf *out) {
    if (c.tile == KLY_TILE_NONE || c.tile >= ts->tiles.len) {
        kly_sb_append_c(out, "-");
        return;
    }
    kly_sb_append_c(out, ts->tiles.data[c.tile].name);
    uint8_t x = c.xform & KLY_XFORM_MASK;
    if (x) kly_sb_appendf(out, "@%u%s", x & 3u, (x & KLY_XFORM_MIRROR) ? "m" : "");
    KlyTileState st = kly_tile_cell_state(c);
    if (st == KLY_TILE_STATE_PINNED) kly_sb_append_char(out, '!');
    else if (st == KLY_TILE_STATE_MANUAL) kly_sb_append_char(out, '+');
}

bool tiles_parse_cell(const KlyTileset *ts, const char *tok, KlyTileCell *out, uint32_t *repeat) {
    char buf[160];
    size_t len = strlen(tok);
    if (!len || len >= sizeof buf) return false;
    memcpy(buf, tok, len + 1);
    *repeat = 1;
    char *star = strchr(buf, '*');
    if (star) {
        char *end = NULL;
        unsigned long n = strtoul(star + 1, &end, 10);
        if (!end || *end || n == 0 || n > 1000000) return false;
        *repeat = (uint32_t)n;
        *star = 0;
    }
    if (strcmp(buf, "-") == 0) {
        *out = KLY_TILE_CELL_NONE;
        return true;
    }
    uint8_t xf = 0;
    len = strlen(buf);
    if (len && buf[len - 1] == '!') {
        xf |= KLY_TILE_PINNED;
        buf[--len] = 0;
    } else if (len && buf[len - 1] == '+') {
        xf |= KLY_TILE_MANUAL;
        buf[--len] = 0;
    }
    char *at = strchr(buf, '@');
    if (at) {
        if (at[1] < '0' || at[1] > '3') return false;
        xf |= (uint8_t)(at[1] - '0');
        if (at[2] == 'm') {
            xf |= KLY_XFORM_MIRROR;
            if (at[3]) return false;
        } else if (at[2]) {
            return false;
        }
        *at = 0;
    }
    int32_t t = kly_tileset_find_tile(ts, buf);
    if (t < 0) return false;
    *out = kly_tile_cell((uint16_t)t, xf);
    return true;
}

void kly_tileset_write(const KlyTileset *ts, KlyStrBuf *out) { tiles_write(ts, out, true); }
