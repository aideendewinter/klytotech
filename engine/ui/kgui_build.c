/* kgui — immediate-style builder and the .kui loader built on top of it.
 * Both paths go through builder_attr, so a .kui file and the equivalent
 * builder calls produce the same components. */
#include "kgui_internal.h"
#include "kly/fs.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

static void fail(KlyGuiBuilder *b, const char *fmt, ...) KLY_PRINTF(2, 3);
static void fail(KlyGuiBuilder *b, const char *fmt, ...) {
    if (b->failed) return; /* keep the first error */
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b->error, sizeof b->error, fmt, ap);
    va_end(ap);
    b->failed = true;
}

void kly_gui_build_begin(KlyGuiBuilder *b, KlyGuiCtx *ctx, KlyEntity parent) {
    memset(b, 0, sizeof *b);
    b->ctx = ctx;
    b->parent = parent;
    if (parent && !gui_rt(ctx, parent)) fail(b, "builder parent is not a node");
}

static KlyEntity create(KlyGuiBuilder *b, KlyGuiKind kind, const char *id, bool open) {
    if (b->failed) return KLY_ENTITY_NULL;
    KlyEntity parent = b->depth ? b->stack.data[b->depth - 1] : b->parent;
    KlyEntity e = kly_gui_node_new(b->ctx, kind, parent);
    if (!e) {
        fail(b, "can't create node");
        return KLY_ENTITY_NULL;
    }
    if (!b->depth) kly_vec_push(&b->tops, e);
    if (id) kly_gui_set_id(b->ctx, e, id);
    b->last = e;
    if (open) {
        kly_vec_push(&b->stack, e);
        b->depth = b->stack.len;
    }
    return e;
}

KlyEntity kly_gui_b_open(KlyGuiBuilder *b, KlyGuiKind kind, const char *id) {
    if (kind != KLY_GUI_BOX && kind != KLY_GUI_BUTTON && kind != KLY_GUI_LIST && kind != KLY_GUI_SCROLL) {
        fail(b, "%s is not a container", kly_gui_kind_name(kind));
        return KLY_ENTITY_NULL;
    }
    return create(b, kind, id, true);
}

void kly_gui_b_close(KlyGuiBuilder *b) {
    if (b->failed) return;
    if (!b->depth) {
        fail(b, "close without open");
        return;
    }
    b->last = b->stack.data[--b->depth];
    b->stack.len = b->depth;
}

KlyEntity kly_gui_b_leaf(KlyGuiBuilder *b, KlyGuiKind kind, const char *id) {
    if (kind == KLY_GUI_BOX || kind == KLY_GUI_BUTTON || kind == KLY_GUI_LIST || kind == KLY_GUI_SCROLL) {
        fail(b, "%s is a container", kly_gui_kind_name(kind));
        return KLY_ENTITY_NULL;
    }
    return create(b, kind, id, false);
}

KlyEntity kly_gui_b_text(KlyGuiBuilder *b, const char *text) {
    KlyEntity e = kly_gui_b_leaf(b, KLY_GUI_TEXT, NULL);
    if (e && text) kly_gui_set_text(b->ctx, e, text);
    return e;
}

KlyEntity kly_gui_b_button(KlyGuiBuilder *b, const char *id, const char *label) {
    KlyEntity e = kly_gui_b_open(b, KLY_GUI_BUTTON, id);
    if (e && label) {
        kly_gui_b_text(b, label);
        b->last = e; /* property calls keep applying to the button */
    }
    return e;
}

KlyEntity kly_gui_b_slider(KlyGuiBuilder *b, const char *id, float min, float max, float value, float step) {
    KlyEntity e = kly_gui_b_leaf(b, KLY_GUI_SLIDER, id);
    KlyGuiSlider *s = e ? kly_get_mut_id(b->ctx->ecs, e, KlyGuiSlider__kly_type) : NULL;
    if (s) *s = (KlyGuiSlider){ min, max, value, step };
    return e;
}

KlyEntity kly_gui_b_image(KlyGuiBuilder *b, uint32_t texture, float natural_w, float natural_h) {
    KlyEntity e = kly_gui_b_leaf(b, KLY_GUI_IMAGE, NULL);
    if (e) kly_gui_set_image(b->ctx, e, texture, natural_w, natural_h);
    return e;
}

static bool has_last(KlyGuiBuilder *b) {
    if (b->failed) return false;
    if (!b->last) fail(b, "property set before any node");
    return !b->failed;
}

void kly_gui_b_id(KlyGuiBuilder *b, const char *id) {
    if (has_last(b)) kly_gui_set_id(b->ctx, b->last, id);
}

void kly_gui_b_class(KlyGuiBuilder *b, const char *classes) {
    if (!has_last(b) || !classes) return;
    /* Add each name so duplicates collapse the same way in every path. */
    const char *p = classes;
    char name[128];
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        size_t n = 0;
        while (p[n] && p[n] != ' ' && p[n] != '\t') n++;
        if (!n) break;
        if (n >= sizeof name) {
            fail(b, "class name too long");
            return;
        }
        memcpy(name, p, n);
        name[n] = 0;
        kly_gui_add_class(b->ctx, b->last, name);
        p += n;
    }
}

void kly_gui_b_flags(KlyGuiBuilder *b, uint32_t flags) {
    if (has_last(b)) kly_gui_set_flags(b->ctx, b->last, flags, true);
}

void kly_gui_b_loc(KlyGuiBuilder *b, const char *key) {
    if (has_last(b)) kly_gui_set_loc(b->ctx, b->last, key);
}

void kly_gui_b_action(KlyGuiBuilder *b, const char *action) {
    if (has_last(b)) kly_gui_set_action(b->ctx, b->last, action);
}

static int nav_dir(const char *d) {
    static const char *const names[] = { "up", "down", "left", "right" };
    for (int i = 0; i < 4; ++i)
        if (strcmp(d, names[i]) == 0) return i;
    return -1;
}

void kly_gui_b_nav(KlyGuiBuilder *b, const char *dir, const char *target_id) {
    if (!has_last(b)) return;
    int d = nav_dir(dir);
    if (d < 0 || !target_id) {
        fail(b, "bad navigation direction '%s'", dir);
        return;
    }
    if (target_id[0] == '#') target_id++;
    KlyGuiPendingNav pn = { b->last, (uint8_t)d, kly_strdup(target_id) };
    kly_vec_push(&b->pending_nav, pn);
}

void kly_gui_b_bind(KlyGuiBuilder *b, const char *prop, const char *path, const char *format) {
    if (!has_last(b)) return;
    KlyGuiBindProp p;
    if (prop) {
        if (!kly_gui_bind_prop_from_name(prop, &p)) {
            fail(b, "unknown bind-prop '%s'", prop);
            return;
        }
    } else {
        p = kly_gui_node_kind(b->ctx, b->last) == KLY_GUI_SLIDER ? KLY_GUI_BIND_VALUE : KLY_GUI_BIND_TEXT;
    }
    if (!kly_gui_bind(b->ctx, b->last, p, path, format)) fail(b, "bad binding '%s'", path ? path : "");
}

/* Reserved attributes and per-kind data; anything else is a style property. */
static void builder_attr(KlyGuiBuilder *b, const char *name, const KlyKdlValue *v, uint32_t count) {
    if (!has_last(b)) return;
    KlyGuiCtx *ctx = b->ctx;
    KlyEntity e = b->last;
    KlyEcs *ecs = ctx->ecs;
    const char *str = count ? kly_kdl_as_str(&v[0], NULL) : NULL;
    double num = count ? kly_kdl_as_float(&v[0], NAN) : NAN;
    if (count && v[0].type == KLY_KDL_STRING && isnan(num)) {
        char *end;
        double d = strtod(v[0].s, &end);
        if (end != v[0].s && !*end) num = d;
    }
    bool flag = count && (v[0].type == KLY_KDL_BOOL ? v[0].b : str && strcmp(str, "true") == 0);
    static const struct { const char *name; uint32_t flag; } flags[] = {
        { "disabled", KLY_GUI_DISABLED }, { "hidden", KLY_GUI_HIDDEN },   { "focusable", KLY_GUI_FOCUSABLE },
        { "toggle", KLY_GUI_TOGGLE },     { "checked", KLY_GUI_CHECKED }, { "no-hit", KLY_GUI_NO_HIT },
        { "wheel", KLY_GUI_WHEEL },
    };
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(flags); ++i)
        if (strcmp(name, flags[i].name) == 0) {
            kly_gui_set_flags(ctx, e, flags[i].flag, flag);
            return;
        }
    if (strcmp(name, "id") == 0) { kly_gui_set_id(ctx, e, str); return; }
    if (strcmp(name, "class") == 0) { kly_gui_b_class(b, str); return; }
    if (strcmp(name, "loc") == 0) { kly_gui_set_loc(ctx, e, str); return; }
    if (strcmp(name, "text") == 0) { kly_gui_set_text(ctx, e, str); return; }
    if (strcmp(name, "on-click") == 0) { kly_gui_set_action(ctx, e, str); return; }
    if (strcmp(name, "rtl") == 0) { kly_gui_set_rtl(ctx, e, flag); return; }
    if (strncmp(name, "nav-", 4) == 0) { kly_gui_b_nav(b, name + 4, str); return; }
    if (strcmp(name, "bind") == 0) { kly_gui_b_bind(b, NULL, str, NULL); return; }
    KlyGuiKind kind = kly_gui_node_kind(ctx, e);
    if (kind == KLY_GUI_SLIDER) {
        KlyGuiSlider *s = kly_get_mut_id(ecs, e, KlyGuiSlider__kly_type);
        float *dst = !strcmp(name, "min") ? &s->min : !strcmp(name, "max") ? &s->max
                   : !strcmp(name, "value") ? &s->value : !strcmp(name, "step") ? &s->step : NULL;
        if (dst) {
            if (isnan(num)) fail(b, "%s needs a number", name);
            else *dst = (float)num;
            return;
        }
    }
    if (kind == KLY_GUI_IMAGE) {
        KlyGuiImage *im = kly_get_mut_id(ecs, e, KlyGuiImage__kly_type);
        if (!strcmp(name, "texture")) {
            im->texture = (uint32_t)kly_kdl_as_uint(&v[0], isnan(num) ? 0 : (uint64_t)num);
            return;
        }
        if (!strcmp(name, "image")) { /* an asset path, through the host */
            uint32_t tex = 0;
            float w = 0, h = 0;
            if (str && str[0] && ctx->image_fn && ctx->image_fn(ctx->image_user, str, &tex, &w, &h)) {
                im = kly_get_mut_id(ecs, e, KlyGuiImage__kly_type);
                im->texture = tex;
                if (im->natural_w == 0) im->natural_w = w;
                if (im->natural_h == 0) im->natural_h = h;
                kly_gui_mark_dirty(ctx, e);
            }
            return;
        }
        float *dst = !strcmp(name, "u0") ? &im->u0 : !strcmp(name, "v0") ? &im->v0 : !strcmp(name, "u1") ? &im->u1
                   : !strcmp(name, "v1") ? &im->v1 : !strcmp(name, "natural-width") ? &im->natural_w
                   : !strcmp(name, "natural-height") ? &im->natural_h : NULL;
        if (dst) {
            if (isnan(num)) fail(b, "%s needs a number", name);
            else {
                *dst = (float)num;
                kly_gui_mark_dirty(ctx, e);
            }
            return;
        }
    }
    if (kind == KLY_GUI_EDIT && !strcmp(name, "max-len")) {
        ((KlyGuiEdit *)kly_get_mut_id(ecs, e, KlyGuiEdit__kly_type))->max_len = isnan(num) ? 0 : (uint32_t)num;
        return;
    }
    if (kind == KLY_GUI_CUSTOM && !strcmp(name, "type")) {
        KlyGuiCustom *cu = kly_get_mut_id(ecs, e, KlyGuiCustom__kly_type);
        kly_free(cu->type);
        cu->type = str ? kly_strdup(str) : NULL;
        return;
    }
    KlyGuiStyle tmp = { 0 };
    char err[160];
    if (!gui_parse_prop(ctx, &tmp, name, v, count, err, sizeof err)) {
        fail(b, "%s", err);
        return;
    }
    NodeRt *n = gui_rt(ctx, e);
    kly_gui_style_apply(gui_inline_style(ctx, e), &tmp);
    gui_mark_style(ctx, n);
    gui_mark_layout(ctx, n);
}

void kly_gui_set_image_resolver(KlyGuiCtx *ctx, KlyGuiImageFn fn, void *user) {
    ctx->image_fn = fn;
    ctx->image_user = user;
}

void kly_gui_b_prop(KlyGuiBuilder *b, const char *name, const char *value) {
    KlyKdlValue v = { .type = KLY_KDL_STRING };
    v.s = value ? value : "";
    builder_attr(b, name, &v, 1);
}

void kly_gui_b_propf(KlyGuiBuilder *b, KlyGuiProp p, float f) {
    KlyKdlValue v = kly_kdl_float(f);
    builder_attr(b, kly_gui_prop_name(p), &v, 1);
}

static KlyEntity find_in_tops(KlyGuiBuilder *b, const char *id) {
    for (uint32_t i = 0; i < b->tops.len; ++i) {
        KlyEntity e = kly_gui_find(b->ctx, b->tops.data[i], id);
        if (e) return e;
    }
    return KLY_ENTITY_NULL;
}

KlyEntity kly_gui_build_end(KlyGuiBuilder *b) {
    if (!b->failed && b->depth) fail(b, "%u node(s) left open", b->depth);
    for (uint32_t i = 0; i < b->pending_nav.len && !b->failed; ++i) {
        KlyGuiPendingNav *pn = &b->pending_nav.data[i];
        KlyEntity t = find_in_tops(b, pn->id);
        if (!t) {
            fail(b, "navigation target '#%s' not found", pn->id);
            break;
        }
        bool had = kly_has_id(b->ctx->ecs, pn->node, KlyGuiNav__kly_type);
        KlyGuiNav *nv = kly_ensure_id(b->ctx->ecs, pn->node, KlyGuiNav__kly_type);
        if (!had) memset(nv, 0, sizeof *nv);
        KlyEntity *slot = pn->dir == 0 ? &nv->up : pn->dir == 1 ? &nv->down : pn->dir == 2 ? &nv->left : &nv->right;
        *slot = t;
    }
    kly_vec_foreach(KlyGuiPendingNav, pn, &b->pending_nav) kly_free(pn->id);
    kly_vec_free(&b->pending_nav);
    KlyEntity first = b->tops.len ? b->tops.data[0] : KLY_ENTITY_NULL;
    if (b->failed) {
        kly_log_error("kgui: build failed: %s", b->error);
        for (uint32_t i = 0; i < b->tops.len; ++i) kly_gui_node_destroy(b->ctx, b->tops.data[i]);
        first = KLY_ENTITY_NULL;
    }
    kly_vec_free(&b->tops);
    kly_vec_free(&b->stack);
    b->depth = 0;
    return first;
}

/* ---- .kui ---- */

static bool is_container_kind(KlyGuiKind k) {
    return k == KLY_GUI_BOX || k == KLY_GUI_BUTTON || k == KLY_GUI_LIST || k == KLY_GUI_SCROLL;
}

/* Prefixes the builder's error with the file and line it came from. */
static void locate(KlyGuiBuilder *b, const char *file, uint32_t line) {
    char msg[sizeof b->error];
    int n = snprintf(msg, sizeof msg, "%s:%u: ", file, line);
    if (n < 0 || (size_t)n >= sizeof msg) return;
    size_t rest = sizeof msg - (size_t)n - 1;
    strncpy(msg + n, b->error, rest);
    msg[sizeof msg - 1] = 0;
    memcpy(b->error, msg, sizeof msg);
}

/* One node's own work: create it, its attributes and binding. True when
 * its children should be walked (then a container is closed after them). */
static bool node_begin(KlyGuiBuilder *b, const KlyKdlNode *node, const char *file, bool *container_out) {
    if (b->failed) return false;
    KlyGuiKind kind;
    if (!kly_gui_kind_from_name(node->name, &kind)) {
        fail(b, "%s:%u: unknown node type '%s'", file, node->line, node->name);
        return false;
    }
    const char *arg = kly_kdl_as_str(kly_kdl_get_arg(node, 0), NULL);
    bool container = is_container_kind(kind);
    KlyEntity e;
    if (kind == KLY_GUI_BUTTON) e = kly_gui_b_button(b, NULL, arg);
    else if (container) e = kly_gui_b_open(b, kind, NULL);
    else if (kind == KLY_GUI_TEXT) e = kly_gui_b_text(b, arg);
    else {
        e = kly_gui_b_leaf(b, kind, NULL);
        if (e && arg && kind == KLY_GUI_EDIT) kly_gui_set_text(b->ctx, e, arg);
    }
    if (!e) return false;
    const char *bind = NULL, *bind_prop = NULL, *format = NULL;
    for (const KlyKdlEntry *en = node->entries; en && !b->failed; en = en->next) {
        if (!en->key) continue;
        if (!strcmp(en->key, "bind")) bind = kly_kdl_as_str(&en->value, NULL);
        else if (!strcmp(en->key, "bind-prop")) bind_prop = kly_kdl_as_str(&en->value, NULL);
        else if (!strcmp(en->key, "format")) format = kly_kdl_as_str(&en->value, NULL);
        else {
            builder_attr(b, en->key, &en->value, 1);
            if (b->failed) locate(b, file, node->line);
        }
    }
    if (bind) {
        kly_gui_b_bind(b, bind_prop, bind, format);
        if (b->failed) locate(b, file, node->line);
    } else if (bind_prop || format) {
        fail(b, "%s:%u: bind-prop/format without bind", file, node->line);
    }
    if (node->first_child && !container) {
        fail(b, "%s:%u: %s can't have children", file, node->line, node->name);
        return false;
    }
    *container_out = container;
    return true;
}

/* Depth-first over the document with an explicit stack, so any nesting
 * depth loads without recursion. */
typedef struct KuiFrame {
    const KlyKdlNode *next;  /* next child to load */
    bool container;
} KuiFrame;

static void load_nodes(KlyGuiBuilder *b, const KlyKdlNode *first, const char *file) {
    KlyVec(KuiFrame) stack = { 0 };
    kly_vec_push(&stack, ((KuiFrame){ first, false }));
    while (stack.len) {
        KuiFrame *f = &stack.data[stack.len - 1];
        if (!f->next || b->failed) {
            bool container = f->container;
            stack.len--;
            if (container && stack.len) kly_gui_b_close(b);
            continue;
        }
        const KlyKdlNode *node = f->next;
        f->next = node->next;
        bool container = false;
        if (node_begin(b, node, file, &container)) kly_vec_push(&stack, ((KuiFrame){ node->first_child, container }));
    }
    kly_vec_free(&stack);
}

static KlyEntity load_kui(KlyGuiCtx *ctx, KlyEntity parent, KlyStr text, const char *file) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    if (!kly_kdl_parse(&doc, text)) {
        kly_log_error("kgui: %s:%u: %s", file, doc.error_line, doc.error);
        kly_kdl_free(&doc);
        return KLY_ENTITY_NULL;
    }
    KlyGuiBuilder b;
    kly_gui_build_begin(&b, ctx, parent);
    load_nodes(&b, doc.root.first_child, file);
    KlyEntity first = kly_gui_build_end(&b);
    kly_kdl_free(&doc);
    return first;
}

KlyEntity kly_gui_load_kui(KlyGuiCtx *ctx, KlyEntity parent, KlyStr text) { return load_kui(ctx, parent, text, "<kui>"); }

KlyEntity kly_gui_load_kui_file(KlyGuiCtx *ctx, KlyEntity parent, const char *path) {
    size_t size;
    char *text = kly_fs_read(path, &size);
    if (!text) {
        kly_log_error("kgui: can't read %s", path);
        return KLY_ENTITY_NULL;
    }
    KlyEntity e = load_kui(ctx, parent, (KlyStr){ text, size }, path);
    kly_free(text);
    return e;
}
