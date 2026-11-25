/* Klytotech node graphs — .kgraph text format and copy/paste.
 *
 *   graph type="math" version=1 next-id=9 {
 *       node 1 "math.const" x=0.0 y=0.0 { props value=2.0 }
 *       node 2 "math.add" x=200.0 y=0.0 group=8
 *       link 3 from=1 out="value" to=2 in="a"
 *       comment 4 "Adds two" x=0.0 y=-40.0 w=300.0 h=30.0
 *       group 8 "Math" color=0x3366ffff x=-10.0 y=-10.0 w=400.0 h=120.0
 *       subgraph 5 "Helper" { node 6 "graph.input" ... }
 *   }
 *
 * Items are written by kind, then by id. Props only list fields that differ
 * from the node type's defaults, and floats use the shortest text that
 * round-trips, so unchanged graphs save to identical bytes. */
#include "graph_internal.h"
#include "kly/fs.h"

#include <stdarg.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>

void graph_kdl_copy(KlyKdlDoc *doc, KlyKdlNode *parent, const KlyKdlNode *src) {
    KlyKdlNode *n = kly_kdl_add(doc, parent, src->name);
    for (const KlyKdlEntry *e = src->entries; e; e = e->next) {
        KlyKdlValue v = e->value;
        if (v.type == KLY_KDL_STRING) v = kly_kdl_str(doc, e->value.s);
        v.annotation = e->value.annotation ? kly_kdl_str(doc, e->value.annotation).s : NULL;
        if (e->key) kly_kdl_prop(doc, n, e->key, v);
        else kly_kdl_arg(doc, n, v);
    }
    kly_kdl_foreach_child(src, c) graph_kdl_copy(doc, n, c);
}

/* Editor coordinates: integral values are written as integers (readable,
 * and they read back exactly); others as the shortest round-trip text. */
static KlyKdlValue fval(float f) {
    if (f == floorf(f) && fabsf(f) < 1e9f) return kly_kdl_int((int64_t)f);
    char buf[48];
    kly_format_float(f, buf, sizeof buf);
    return kly_kdl_float(strtod(buf, NULL));
}

static void put_xy(KlyKdlDoc *doc, KlyKdlNode *k, const char *kx, const char *ky, KlyVec2 v) {
    kly_kdl_prop(doc, k, kx, fval(v.x));
    kly_kdl_prop(doc, k, ky, fval(v.y));
}

static void write_node(const KlyGraph *g, KlyKdlDoc *doc, KlyKdlNode *parent, const Node *n) {
    KlyKdlNode *k = kly_kdl_add(doc, parent, "node");
    kly_kdl_arg(doc, k, kly_kdl_int(n->id));
    kly_kdl_arg(doc, k, kly_kdl_str(doc, n->type_name));
    put_xy(doc, k, "x", "y", n->pos);
    if (n->group) kly_kdl_prop(doc, k, "group", kly_kdl_int(n->group));
    if (n->raw) {
        kly_kdl_foreach_child(&n->raw->root, c) graph_kdl_copy(doc, k, c);
        return;
    }
    const NodeType *nt = graph_node_type(g->type, n->type);
    if (!nt || !nt->props || !n->props) return;
    KlyTypeRegistry *types = g->type->reg->types;
    const KlyTypeDesc *d = kly_types_get(types, nt->props);
    void *dflt = kly_alloc_aligned(d->size ? d->size : 1, d->align ? d->align : 1);
    kly_value_init(types, nt->props, dflt, 1);
    if (!kly_value_equal(types, nt->props, n->props, dflt)) {
        KlySerialCtx ctx = kly_serial_ctx(types);
        kly_serial_write_kdl(&ctx, nt->props, n->props, dflt, doc, kly_kdl_add(doc, k, "props"));
    }
    kly_value_fini(types, nt->props, dflt, 1);
    kly_free_aligned(dflt);
}

static void write_link(KlyKdlDoc *doc, KlyKdlNode *parent, const Link *l) {
    KlyKdlNode *k = kly_kdl_add(doc, parent, "link");
    kly_kdl_arg(doc, k, kly_kdl_int(l->id));
    kly_kdl_prop(doc, k, "from", kly_kdl_int(l->from));
    kly_kdl_prop(doc, k, "out", kly_kdl_str(doc, l->from_pin));
    kly_kdl_prop(doc, k, "to", kly_kdl_int(l->to));
    kly_kdl_prop(doc, k, "in", kly_kdl_str(doc, l->to_pin));
}

static void write_comment(KlyKdlDoc *doc, KlyKdlNode *parent, const Comment *c) {
    KlyKdlNode *k = kly_kdl_add(doc, parent, "comment");
    kly_kdl_arg(doc, k, kly_kdl_int(c->id));
    kly_kdl_arg(doc, k, kly_kdl_str(doc, c->text));
    put_xy(doc, k, "x", "y", c->pos);
    put_xy(doc, k, "w", "h", c->size);
}

static void write_group(KlyKdlDoc *doc, KlyKdlNode *parent, const Group *gr) {
    KlyKdlNode *k = kly_kdl_add(doc, parent, "group");
    kly_kdl_arg(doc, k, kly_kdl_int(gr->id));
    kly_kdl_arg(doc, k, kly_kdl_str(doc, gr->title));
    kly_kdl_prop(doc, k, "color", kly_kdl_uint(gr->color));
    put_xy(doc, k, "x", "y", gr->pos);
    put_xy(doc, k, "w", "h", gr->size);
}

/* sel: NULL = everything. */
static void write_body(const KlyGraph *g, KlyKdlDoc *doc, KlyKdlNode *parent, const KlyMap *sel) {
    kly_vec_foreach(Node, n, &g->nodes) if (!sel || kly_map_has(sel, n->id)) write_node(g, doc, parent, n);
    kly_vec_foreach(Link, l, &g->links) {
        if (sel && !(kly_map_has(sel, l->from) && kly_map_has(sel, l->to))) continue;
        write_link(doc, parent, l);
    }
    kly_vec_foreach(Comment, c, &g->comments) if (!sel || kly_map_has(sel, c->id)) write_comment(doc, parent, c);
    kly_vec_foreach(Group, gr, &g->groups) if (!sel || kly_map_has(sel, gr->id)) write_group(doc, parent, gr);
}

static KlyKdlNode *write_header(const KlyGraph *g, KlyKdlDoc *doc) {
    KlyKdlNode *k = kly_kdl_add(doc, NULL, "graph");
    kly_kdl_prop(doc, k, "type", kly_kdl_str(doc, g->type->name));
    kly_kdl_prop(doc, k, "version", kly_kdl_int(g->type->desc.version));
    return k;
}

void kly_graph_save(const KlyGraph *g, KlyStrBuf *out) {
    g = g->root;
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *k = write_header(g, &doc);
    kly_kdl_prop(&doc, k, "next-id", kly_kdl_int(g->next_id));
    write_body(g, &doc, k, NULL);
    kly_vec_foreach(Subgraph, s, &g->subs) {
        KlyKdlNode *sk = kly_kdl_add(&doc, k, "subgraph");
        kly_kdl_arg(&doc, sk, kly_kdl_int(s->id));
        kly_kdl_arg(&doc, sk, kly_kdl_str(&doc, kly_graph_subgraph_name(s->graph)));
        write_body(s->graph, &doc, sk, NULL);
    }
    kly_kdl_write(&doc.root, out);
    kly_kdl_free(&doc);
}

bool kly_graph_save_file(const KlyGraph *g, const char *path) {
    KlyStrBuf sb = { 0 };
    kly_graph_save(g, &sb);
    bool ok = kly_fs_write(path, sb.data, sb.len);
    kly_sb_free(&sb);
    return ok;
}

/* ---- reading ---- */

static void errf(KlyStrBuf *errors, const char *fmt, ...) KLY_PRINTF(2, 3);
static void errf(KlyStrBuf *errors, const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (errors) {
        kly_sb_append_c(errors, buf);
        kly_sb_append_char(errors, '\n');
    } else {
        kly_log_warn("kgraph: %s", buf);
    }
}

static float getf(const KlyKdlNode *k, const char *key) {
    return (float)kly_kdl_as_float(kly_kdl_get_prop(k, key), 0.0);
}
static KlyGraphId get_id(const KlyKdlNode *k) {
    uint64_t v = kly_kdl_as_uint(kly_kdl_get_arg(k, 0), 0);
    return v <= UINT32_MAX ? (KlyGraphId)v : 0;
}

typedef KlyVec(Item) ItemVec;
typedef KlyVec(const KlyKdlNode *) KdlNodeVec;

static void items_free(const KlyGraph *g, ItemVec *v) {
    kly_vec_foreach(Item, it, v) graph_item_free(g, it);
    kly_vec_free(v);
}

/* Parses body children into owned items. Subgraph nodes are returned
 * separately (root only). */
static void parse_body(const KlyGraph *g, const KlyKdlNode *body, ItemVec *out, KlyStrBuf *errors,
                       KdlNodeVec *subgraphs) {
    KlyTypeRegistry *types = g->type->reg->types;
    kly_kdl_foreach_child(body, k) {
        KlyGraphId id = get_id(k);
        if (strcmp(k->name, "subgraph") == 0 && subgraphs) {
            kly_vec_push(subgraphs, k);
            continue;
        }
        if (!id) {
            errf(errors, "line %u: '%s' needs a positive id", k->line, k->name);
            continue;
        }
        Item it = { 0 };
        if (strcmp(k->name, "node") == 0) {
            const char *type = kly_kdl_as_str(kly_kdl_get_arg(k, 1), NULL);
            if (!type) {
                errf(errors, "line %u: node %u has no type", k->line, id);
                continue;
            }
            uint32_t t = graph_find_node_type(g->type, type);
            it.kind = ITEM_NODE;
            Node *n = &it.node;
            n->id = id;
            n->type = t;
            n->type_name = kly_strdup(type);
            n->pos = kly_v2(getf(k, "x"), getf(k, "y"));
            n->group = (KlyGraphId)kly_kdl_as_uint(kly_kdl_get_prop(k, "group"), 0);
            const KlyKdlNode *props = kly_kdl_child(k, "props");
            const NodeType *nt = graph_node_type(g->type, t);
            if (!nt) {
                errf(errors, "line %u: unknown node type '%s' (kept)", k->line, type);
                n->raw = KLY_NEW(KlyKdlDoc);
                kly_kdl_init(n->raw);
                kly_kdl_foreach_child(k, c) graph_kdl_copy(n->raw, NULL, c);
            } else if (nt->props) {
                const KlyTypeDesc *d = kly_types_get(types, nt->props);
                n->props = kly_alloc_aligned(d->size ? d->size : 1, d->align ? d->align : 1);
                kly_value_init(types, nt->props, n->props, 1);
                if (props) {
                    KlyStrBuf warn = { 0 };
                    KlySerialCtx ctx = kly_serial_ctx(types);
                    ctx.warnings = &warn;
                    if (!kly_serial_read_kdl(&ctx, nt->props, n->props, props) || warn.len)
                        errf(errors, "line %u: node %u props: %s", props->line, id, kly_sb_cstr(&warn));
                    kly_sb_free(&warn);
                }
            }
        } else if (strcmp(k->name, "link") == 0) {
            it.kind = ITEM_LINK;
            it.link.id = id;
            it.link.from = (KlyGraphId)kly_kdl_as_uint(kly_kdl_get_prop(k, "from"), 0);
            it.link.to = (KlyGraphId)kly_kdl_as_uint(kly_kdl_get_prop(k, "to"), 0);
            it.link.from_pin = kly_strdup(kly_kdl_as_str(kly_kdl_get_prop(k, "out"), ""));
            it.link.to_pin = kly_strdup(kly_kdl_as_str(kly_kdl_get_prop(k, "in"), ""));
        } else if (strcmp(k->name, "comment") == 0) {
            it.kind = ITEM_COMMENT;
            it.comment = (Comment){ id, kly_strdup(kly_kdl_as_str(kly_kdl_get_arg(k, 1), "")),
                                    kly_v2(getf(k, "x"), getf(k, "y")), kly_v2(getf(k, "w"), getf(k, "h")) };
        } else if (strcmp(k->name, "group") == 0) {
            it.kind = ITEM_GROUP;
            it.group = (Group){ id, kly_strdup(kly_kdl_as_str(kly_kdl_get_arg(k, 1), "")),
                                (uint32_t)kly_kdl_as_uint(kly_kdl_get_prop(k, "color"), 0x808080ffu),
                                kly_v2(getf(k, "x"), getf(k, "y")), kly_v2(getf(k, "w"), getf(k, "h")) };
        } else {
            errf(errors, "line %u: unknown item '%s'", k->line, k->name);
            continue;
        }
        kly_vec_push(out, it);
    }
}

/* Inserts parsed items as they are (loading: ids kept, nothing recorded).
 * Ids are unique across the root, every subgraph and the subgraphs' own ids
 * (diagnostics, debug reports and flattened origins name items by id), so
 * `used` spans the whole file; a repeated id is dropped with an error. */
static void insert_items(KlyGraph *g, ItemVec *items, KlyMap *used, KlyStrBuf *errors) {
    kly_vec_foreach(Item, it, items) {
        KlyGraphId id = it->node.id; /* every item starts with its id */
        if (kly_map_has(used, id)) {
            errf(errors, "duplicate id %u dropped", id);
            continue;
        }
        kly_map_set(used, id, 1);
        graph_set_item(g, it->kind, id, it);
        graph_bump_id(g, id);
    }
}

static const KlyKdlNode *find_graph(const KlyKdlDoc *doc, KlyStrBuf *errors) {
    const KlyKdlNode *k = kly_kdl_child(&doc->root, "graph");
    if (!k) errf(errors, "no 'graph' node");
    return k;
}

KlyGraph *kly_graph_load(const KlyGraphRegistry *reg, KlyStr text, KlyStrBuf *errors) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyGraph *g = NULL;
    if (!kly_kdl_parse(&doc, text)) {
        errf(errors, "line %u: %s", doc.error_line, doc.error);
        goto done;
    }
    const KlyKdlNode *k = find_graph(&doc, errors);
    if (!k) goto done;
    const char *tname = kly_kdl_as_str(kly_kdl_get_prop(k, "type"), "");
    const KlyGraphType *t = kly_graph_type_find(reg, tname);
    if (!t) {
        errf(errors, "unknown graph type '%s'", tname);
        goto done;
    }
    int64_t version = kly_kdl_as_int(kly_kdl_get_prop(k, "version"), 0);
    if (version > (int64_t)t->desc.version)
        errf(errors, "graph version %lld is newer than type version %u", (long long)version, t->desc.version);
    g = graph_new(t, NULL, false);
    KdlNodeVec subs = { 0 };
    ItemVec items = { 0 };
    KlyMap used = { 0 };
    parse_body(g, k, &items, errors, &subs);
    insert_items(g, &items, &used, errors);
    items_free(g, &items);
    kly_vec_foreach(const KlyKdlNode *, sk, &subs) {
        KlyGraphId sid = get_id(*sk);
        if (!sid || kly_map_has(&used, sid)) {
            errf(errors, "line %u: bad or duplicate subgraph id %u", (*sk)->line, sid);
            continue;
        }
        kly_map_set(&used, sid, 1);
        KlyGraph *s = graph_new(t, g, false);
        s->sub_id = sid;
        s->name = kly_strdup(kly_kdl_as_str(kly_kdl_get_arg(*sk, 1), ""));
        kly_vec_push(&g->all_subgraphs, s);
        Item it = { .kind = ITEM_SUBGRAPH, .sub = { sid, s } };
        graph_set_item(g, ITEM_SUBGRAPH, sid, &it);
        graph_bump_id(g, sid);
        parse_body(s, *sk, &items, errors, NULL);
        insert_items(s, &items, &used, errors);
        items_free(s, &items);
    }
    kly_vec_free(&subs);
    kly_map_free(&used);
    /* Never go below the saved counter, so deleted ids are not reused. */
    uint64_t next = kly_kdl_as_uint(kly_kdl_get_prop(k, "next-id"), 0);
    if (next > g->next_id && next <= UINT32_MAX) g->next_id = (KlyGraphId)next;
    g->recording = true;
    kly_vec_foreach(KlyGraph *, s, &g->all_subgraphs)(*s)->recording = true;
done:
    kly_kdl_free(&doc);
    return g;
}

KlyGraph *kly_graph_load_file(const KlyGraphRegistry *reg, const char *path, KlyStrBuf *errors) {
    size_t size;
    char *text = kly_fs_read(path, &size);
    if (!text) {
        errf(errors, "cannot read '%s'", path);
        return NULL;
    }
    KlyGraph *g = kly_graph_load(reg, (KlyStr){ text, size }, errors);
    kly_free(text);
    return g;
}

/* ---- copy / paste ---- */

void kly_graph_copy(const KlyGraph *g, const KlyGraphId *ids, uint32_t count, KlyStrBuf *out) {
    KlyMap sel = { 0 };
    for (uint32_t i = 0; i < count; ++i) kly_map_set(&sel, ids[i], 1);
    /* A selected group brings its members. */
    kly_vec_foreach(Node, n, &g->nodes) if (n->group && kly_map_has(&sel, n->group)) kly_map_set(&sel, n->id, 1);
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *k = write_header(g, &doc);
    kly_kdl_prop(&doc, k, "clipboard", kly_kdl_bool(true));
    write_body(g, &doc, k, &sel);
    kly_kdl_write(&doc.root, out);
    kly_kdl_free(&doc);
    kly_map_free(&sel);
}

bool kly_graph_paste(KlyGraph *g, KlyStr text, KlyVec2 offset, KlyGraphIdList *out_new) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    bool ok = false;
    if (!kly_kdl_parse(&doc, text)) goto done;
    const KlyKdlNode *k = find_graph(&doc, NULL);
    if (!k || strcmp(kly_kdl_as_str(kly_kdl_get_prop(k, "type"), ""), g->type->name) != 0) {
        kly_log_warn("paste: clipboard holds a different graph type");
        goto done;
    }
    ItemVec items = { 0 };
    KlyStrBuf errors = { 0 };
    parse_body(g, k, &items, &errors, NULL);
    kly_sb_free(&errors);
    KlyMap remap = { 0 };
    kly_vec_foreach(Item, it, &items) if (it->kind != ITEM_LINK) kly_map_set(&remap, it->node.id, graph_alloc_id(g));
    kly_graph_begin(g, "Paste");
    kly_vec_foreach(Item, it, &items) {
        switch (it->kind) {
        case ITEM_NODE:
            it->node.id = (KlyGraphId)kly_map_get_or(&remap, it->node.id, 0);
            it->node.group = (KlyGraphId)kly_map_get_or(&remap, it->node.group, 0);
            it->node.pos = kly_v2(it->node.pos.x + offset.x, it->node.pos.y + offset.y);
            break;
        case ITEM_LINK:
            it->link.id = graph_alloc_id(g);
            it->link.from = (KlyGraphId)kly_map_get_or(&remap, it->link.from, 0);
            it->link.to = (KlyGraphId)kly_map_get_or(&remap, it->link.to, 0);
            if (!it->link.from || !it->link.to) continue;
            break;
        case ITEM_COMMENT:
            it->comment.id = (KlyGraphId)kly_map_get_or(&remap, it->comment.id, 0);
            it->comment.pos = kly_v2(it->comment.pos.x + offset.x, it->comment.pos.y + offset.y);
            break;
        case ITEM_GROUP:
            it->group.id = (KlyGraphId)kly_map_get_or(&remap, it->group.id, 0);
            it->group.pos = kly_v2(it->group.pos.x + offset.x, it->group.pos.y + offset.y);
            break;
        default: continue;
        }
        graph_set_item(g, it->kind, it->node.id, it);
        if (out_new && it->kind != ITEM_LINK) kly_vec_push(out_new, it->node.id);
    }
    kly_graph_end(g);
    kly_map_free(&remap);
    items_free(g, &items);
    ok = true;
done:
    kly_kdl_free(&doc);
    return ok;
}
