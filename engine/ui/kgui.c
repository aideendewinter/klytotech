/* kgui — context, component registration, tree structure and the runtime mirror. */
#include "kgui_internal.h"

#include <stdlib.h>

KlyTypeId KlyGuiNode__kly_type, KlyGuiStyle__kly_type, KlyGuiText__kly_type, KlyGuiImage__kly_type,
    KlyGuiSlider__kly_type, KlyGuiScroll__kly_type, KlyGuiList__kly_type, KlyGuiEdit__kly_type,
    KlyGuiCustom__kly_type, KlyGuiAction__kly_type, KlyGuiNav__kly_type, KlyGuiPanel__kly_type,
    KlyGuiSetting__kly_type;

static const char *const g_kind_names[KLY_GUI_KIND_COUNT] = {
    "box", "text", "image", "button", "slider", "list", "scroll", "edit", "custom",
};

const char *kly_gui_kind_name(KlyGuiKind kind) {
    return (unsigned)kind < KLY_GUI_KIND_COUNT ? g_kind_names[kind] : "?";
}

bool kly_gui_kind_from_name(const char *name, KlyGuiKind *out) {
    for (int i = 0; i < KLY_GUI_KIND_COUNT; ++i)
        if (strcmp(name, g_kind_names[i]) == 0) {
            *out = (KlyGuiKind)i;
            return true;
        }
    return false;
}

/* ---- component descriptors ---- */

#define FLD(S, n, t) { .name = #n, .type = (t), .offset = (uint32_t)offsetof(S, n) }
#define FLD_ATTR(S, n, t, ...) { .name = #n, .type = (t), .offset = (uint32_t)offsetof(S, n), __VA_ARGS__ }
#define DESC(S, f)                                                                              \
    { .name = #S, .kind = KLY_KIND_STRUCT, .size = sizeof(S), .align = _Alignof(S), .fields = (f), \
      .field_count = KLY_ARRAY_COUNT(f) }

static const KlyFieldDesc node_fields[] = {
    FLD_ATTR(KlyGuiNode, kind, KLY_TYPE_U8, .read_only = true),
    FLD(KlyGuiNode, flags, KLY_TYPE_U32),
    FLD_ATTR(KlyGuiNode, order, KLY_TYPE_U32, .read_only = true),
    FLD(KlyGuiNode, id, KLY_TYPE_STRING),
    FLD(KlyGuiNode, classes, KLY_TYPE_STRING),
};
static const KlyFieldDesc text_fields[] = {
    FLD(KlyGuiText, text, KLY_TYPE_STRING), FLD(KlyGuiText, loc, KLY_TYPE_STRING),
    FLD(KlyGuiText, rtl, KLY_TYPE_BOOL),
};
static const KlyFieldDesc image_fields[] = {
    FLD_ATTR(KlyGuiImage, texture, KLY_TYPE_U32, .asset_ref = false), FLD(KlyGuiImage, u0, KLY_TYPE_F32),
    FLD(KlyGuiImage, v0, KLY_TYPE_F32), FLD(KlyGuiImage, u1, KLY_TYPE_F32), FLD(KlyGuiImage, v1, KLY_TYPE_F32),
    FLD(KlyGuiImage, natural_w, KLY_TYPE_F32), FLD(KlyGuiImage, natural_h, KLY_TYPE_F32),
};
static const KlyFieldDesc slider_fields[] = {
    FLD(KlyGuiSlider, min, KLY_TYPE_F32), FLD(KlyGuiSlider, max, KLY_TYPE_F32),
    FLD(KlyGuiSlider, value, KLY_TYPE_F32), FLD(KlyGuiSlider, step, KLY_TYPE_F32),
};
static const KlyFieldDesc scroll_fields[] = {
    FLD(KlyGuiScroll, x, KLY_TYPE_F32), FLD(KlyGuiScroll, y, KLY_TYPE_F32),
};
static const KlyFieldDesc list_fields[] = { FLD(KlyGuiList, selected, KLY_TYPE_I32) };
static const KlyFieldDesc edit_fields[] = {
    FLD(KlyGuiEdit, text, KLY_TYPE_STRING), FLD(KlyGuiEdit, cursor, KLY_TYPE_U32),
    FLD(KlyGuiEdit, max_len, KLY_TYPE_U32), FLD(KlyGuiEdit, rtl, KLY_TYPE_BOOL),
};
static const KlyFieldDesc custom_fields[] = { FLD(KlyGuiCustom, type, KLY_TYPE_STRING) };
static const KlyFieldDesc action_fields[] = { FLD(KlyGuiAction, action, KLY_TYPE_STRING) };
static const KlyFieldDesc nav_fields[] = {
    FLD_ATTR(KlyGuiNav, up, KLY_TYPE_ENTITY, .entity_ref = true),
    FLD_ATTR(KlyGuiNav, down, KLY_TYPE_ENTITY, .entity_ref = true),
    FLD_ATTR(KlyGuiNav, left, KLY_TYPE_ENTITY, .entity_ref = true),
    FLD_ATTR(KlyGuiNav, right, KLY_TYPE_ENTITY, .entity_ref = true),
};
static const KlyFieldDesc panel_fields[] = {
    FLD(KlyGuiPanel, surface, KLY_TYPE_U32), FLD(KlyGuiPanel, width, KLY_TYPE_F32),
    FLD(KlyGuiPanel, height, KLY_TYPE_F32), FLD(KlyGuiPanel, origin, KLY_TYPE_VEC3),
    FLD(KlyGuiPanel, axis_x, KLY_TYPE_VEC3), FLD(KlyGuiPanel, axis_y, KLY_TYPE_VEC3),
};
static const KlyFieldDesc setting_fields[] = {
    FLD(KlyGuiSetting, key, KLY_TYPE_STRING), FLD(KlyGuiSetting, value, KLY_TYPE_F64),
};

static const KlyTypeDesc node_desc = DESC(KlyGuiNode, node_fields);
static const KlyTypeDesc text_desc = DESC(KlyGuiText, text_fields);
static const KlyTypeDesc image_desc = DESC(KlyGuiImage, image_fields);
static const KlyTypeDesc slider_desc = DESC(KlyGuiSlider, slider_fields);
static const KlyTypeDesc scroll_desc = DESC(KlyGuiScroll, scroll_fields);
static const KlyTypeDesc list_desc = DESC(KlyGuiList, list_fields);
static const KlyTypeDesc edit_desc = DESC(KlyGuiEdit, edit_fields);
static const KlyTypeDesc custom_desc = DESC(KlyGuiCustom, custom_fields);
static const KlyTypeDesc action_desc = DESC(KlyGuiAction, action_fields);
static const KlyTypeDesc nav_desc = DESC(KlyGuiNav, nav_fields);
static const KlyTypeDesc panel_desc = DESC(KlyGuiPanel, panel_fields);
static const KlyTypeDesc setting_desc = DESC(KlyGuiSetting, setting_fields);

static KlyTypeId reg(KlyEcs *ecs, const KlyTypeDesc *d, KlyComponentObserver on_remove, void *user) {
    return (KlyTypeId)kly_component_register(ecs, &(KlyComponentDesc){ .type = d, .on_remove = on_remove, .user = user });
}

/* ---- mirror helpers ---- */

NodeRt *gui_rt(const KlyGuiCtx *ctx, KlyEntity e) {
    uint32_t idx = kly_entity_index(e);
    if (!e || idx >= ctx->nodes.len) return NULL;
    NodeRt *n = &ctx->nodes.data[idx];
    return n->e == e ? n : NULL;
}

static uint32_t idx_of(const NodeRt *n) { return n ? kly_entity_index(n->e) : NONE_IDX; }

void gui_mark_style(KlyGuiCtx *ctx, NodeRt *n) {
    if (!n) return;
    n->dirty |= DIRTY_STYLE;
    ctx->any_style_dirty = true;
    for (NodeRt *p = gui_at(ctx, n->parent); p && !(p->dirty & DIRTY_STYLE_DESC); p = gui_at(ctx, p->parent))
        p->dirty |= DIRTY_STYLE_DESC;
}

void gui_mark_style_subtree(KlyGuiCtx *ctx, NodeRt *n) {
    if (!n) return;
    gui_mark_style(ctx, n);
    for (NodeRt *c = n; c; c = gui_walk_next(ctx, n, c, true)) {
        c->dirty |= DIRTY_STYLE;
        if (c->first) c->dirty |= DIRTY_STYLE_DESC;
    }
}

void gui_mark_layout(KlyGuiCtx *ctx, NodeRt *n) {
    ctx->any_layout_dirty = true;
    for (; n && !(n->dirty & DIRTY_LAYOUT); n = gui_at(ctx, n->parent)) {
        n->dirty |= DIRTY_LAYOUT;
        for (int i = 0; i < MEASURE_SLOTS; ++i) n->measure[i].valid = false;
        n->perform.valid = false;
    }
}

void gui_mark_text(KlyGuiCtx *ctx, NodeRt *n) {
    if (!n) return;
    n->dirty |= DIRTY_TEXT;
    gui_mark_style(ctx, n); /* text is resolved during the style pass */
}

void gui_set_state(KlyGuiCtx *ctx, NodeRt *n, uint32_t state, bool on) {
    if (!n) return;
    uint32_t s = on ? (n->state | state) : (n->state & ~state);
    if (s == n->state) return;
    n->state = s;
    if (ctx->index.valid && ctx->index.descendant) gui_mark_style_subtree(ctx, n);
    else gui_mark_style(ctx, n);
}

void gui_push_event(KlyGuiCtx *ctx, KlyGuiEventType type, KlyEntity node, const char *action, double value) {
    KlyGuiEvent ev = { .type = type, .node = node, .action = action, .value = value };
    kly_vec_push(&ctx->events, ev);
}

bool gui_is_focusable(const KlyGuiCtx *ctx, const NodeRt *n) {
    if (!n || !n->visible || (n->state & KLY_GUI_STATE_DISABLED)) return false;
    if (n->flags & KLY_GUI_FOCUSABLE) return true;
    if (n->kind == KLY_GUI_BUTTON || n->kind == KLY_GUI_SLIDER || n->kind == KLY_GUI_EDIT) return true;
    const NodeRt *p = gui_at(ctx, n->parent);
    return p && p->kind == KLY_GUI_LIST;
}

KlyGuiStyle *gui_inline_style(KlyGuiCtx *ctx, KlyEntity e) {
    bool had = kly_has_id(ctx->ecs, e, KlyGuiStyle__kly_type);
    KlyGuiStyle *s = kly_ensure_id(ctx->ecs, e, KlyGuiStyle__kly_type);
    if (!had) memset(s, 0, sizeof *s);
    return s;
}

/* ---- string pool ---- */

typedef struct PoolEntry {
    const char *str;
    size_t len;
    struct PoolEntry *next;
} PoolEntry;

const char *gui_intern_find(const KlyGuiCtx *ctx, KlyStr s) {
    uint64_t head = 0;
    kly_map_get(&ctx->pool_map, kly_hash_str(s), &head);
    for (PoolEntry *e = (PoolEntry *)(uintptr_t)head; e; e = e->next)
        if (e->len == s.len && memcmp(e->str, s.ptr, s.len) == 0) return e->str;
    return NULL;
}

const char *gui_intern(KlyGuiCtx *ctx, KlyStr s) {
    const char *found = gui_intern_find(ctx, s);
    if (found) return found;
    uint64_t h = kly_hash_str(s), head = 0;
    kly_map_get(&ctx->pool_map, h, &head);
    PoolEntry *e = KLY_ARENA_NEW(&ctx->pool_arena, PoolEntry);
    e->str = kly_arena_strdup(&ctx->pool_arena, s);
    e->len = s.len;
    e->next = (PoolEntry *)(uintptr_t)head;
    kly_map_set(&ctx->pool_map, h, (uint64_t)(uintptr_t)e);
    return e->str;
}

static void rt_parse_classes(KlyGuiCtx *ctx, NodeRt *n, const char *classes) {
    kly_free((void *)n->classes);
    n->classes = NULL;
    n->class_count = 0;
    if (!classes) return;
    uint32_t cap = 0;
    for (const char *p = classes; *p;) {
        while (*p == ' ' || *p == '\t') p++;
        const char *s = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        if (p == s) break;
        const char *c = gui_intern(ctx, (KlyStr){ s, (size_t)(p - s) });
        bool dup = false;
        for (uint32_t i = 0; i < n->class_count; ++i) dup |= n->classes[i] == c;
        if (dup) continue;
        if (n->class_count == cap) {
            cap = cap ? cap * 2 : 4;
            n->classes = kly_realloc((void *)n->classes, sizeof(char *) * cap);
        }
        n->classes[n->class_count++] = c;
    }
}

static NodeRt *rt_create(KlyGuiCtx *ctx, KlyEntity e, KlyGuiKind kind) {
    uint32_t idx = kly_entity_index(e);
    if (idx >= ctx->nodes.len) kly_vec_resize(&ctx->nodes, idx + 1);
    NodeRt *n = &ctx->nodes.data[idx];
    memset(n, 0, sizeof *n);
    n->e = e;
    n->kind = (uint8_t)kind;
    n->visible = true;
    ctx->node_count++;
    gui_mark_style(ctx, n);
    n->dirty |= DIRTY_TEXT;
    gui_mark_layout(ctx, n);
    ctx->positions_dirty = true;
    return n;
}

static void rt_release(KlyGuiCtx *ctx, NodeRt *n) {
    kly_free((void *)n->classes);
    kly_free(n->anc);
    if (n->text) {
        gui_text_free(n->text);
        kly_free(n->text);
    }
    kly_free(n->display);
    memset(n, 0, sizeof *n);
    ctx->node_count--;
}

/* Rewrites KlyGuiNode.order for parent's children (or the roots). */
static void renumber_children(KlyGuiCtx *ctx, NodeRt *parent) {
    uint32_t i = 0;
    if (parent) {
        for (NodeRt *c = gui_at(ctx, parent->first); c; c = gui_at(ctx, c->next), ++i) {
            KlyGuiNode *cn = kly_get_mut_id(ctx->ecs, c->e, KlyGuiNode__kly_type);
            if (cn) cn->order = i;
        }
    } else {
        for (uint32_t r = 0; r < ctx->roots.len; ++r) {
            KlyGuiNode *cn = kly_get_mut_id(ctx->ecs, ctx->roots.data[r], KlyGuiNode__kly_type);
            if (cn) cn->order = r;
        }
    }
}

static void rt_unlink(KlyGuiCtx *ctx, NodeRt *n) {
    NodeRt *p = gui_at(ctx, n->parent);
    if (p) {
        NodeRt *prev = gui_at(ctx, n->prev), *next = gui_at(ctx, n->next);
        if (prev) prev->next = n->next;
        else p->first = n->next;
        if (next) next->prev = n->prev;
        else p->last = n->prev;
        p->child_count--;
        gui_mark_layout(ctx, p);
    } else {
        for (uint32_t i = 0; i < ctx->roots.len; ++i)
            if (ctx->roots.data[i] == n->e) {
                kly_vec_remove_at(&ctx->roots, i);
                break;
            }
    }
    n->parent = n->next = n->prev = NONE_IDX;
    ctx->positions_dirty = true;
}

/* Links n (already unlinked) under parent before `before` (NULL = append). */
static void rt_link(KlyGuiCtx *ctx, NodeRt *parent, NodeRt *n, NodeRt *before) {
    if (!parent) {
        uint32_t at = ctx->roots.len;
        if (before)
            for (uint32_t i = 0; i < ctx->roots.len; ++i)
                if (ctx->roots.data[i] == before->e) at = i;
        kly_vec_insert_at(&ctx->roots, at, n->e);
        n->parent = NONE_IDX;
        gui_mark_layout(ctx, n);
        gui_mark_style_subtree(ctx, n);
        ctx->positions_dirty = true;
        return;
    }
    n->parent = idx_of(parent);
    if (before) {
        n->next = idx_of(before);
        n->prev = before->prev;
        NodeRt *prev = gui_at(ctx, before->prev);
        if (prev) prev->next = idx_of(n);
        else parent->first = idx_of(n);
        before->prev = idx_of(n);
    } else {
        n->prev = parent->last;
        n->next = NONE_IDX;
        NodeRt *last = gui_at(ctx, parent->last);
        if (last) last->next = idx_of(n);
        else parent->first = idx_of(n);
        parent->last = idx_of(n);
    }
    parent->child_count++;
    gui_mark_layout(ctx, parent);
    gui_mark_style_subtree(ctx, n); /* inherited properties and selectors */
    ctx->positions_dirty = true;
}

static void node_on_remove(KlyEcs *ecs, KlyEntity e, KlyId id, void *data, void *user) {
    KlyGuiCtx *ctx = user;
    NodeRt *n = gui_rt(ctx, e);
    if (!n) return;
    gui_input_node_removed(ctx, idx_of(n)); /* while the parent chain is intact */
    /* Children normally go first (ChildOf cascade). Any left over (the
     * component was removed while the entity lives) become roots. */
    while (n->first) {
        NodeRt *c = gui_at(ctx, n->first);
        rt_unlink(ctx, c);
        rt_link(ctx, NULL, c, NULL);
    }
    NodeRt *parent = gui_at(ctx, n->parent);
    rt_unlink(ctx, n);
    renumber_children(ctx, parent);
    gui_bindings_drop_node(ctx, e);
    rt_release(ctx, n);
}

/* ---- lifecycle ---- */

KlyGuiCtx *kly_gui_create(const KlyGuiDesc *desc) {
    KLY_CHECK(desc && desc->ecs);
    KlyGuiCtx *ctx = KLY_NEW(KlyGuiCtx);
    ctx->ecs = desc->ecs;
    ctx->types = kly_ecs_types(desc->ecs);
    ctx->data_ecs = desc->data_ecs ? desc->data_ecs : desc->ecs;
    ctx->data_types = kly_ecs_types(ctx->data_ecs);
    ctx->fonts = desc->fonts ? *desc->fonts : *kly_gui_builtin_font();
    ctx->next_sheet_id = 1;
    kly_arena_init(&ctx->pool_arena, 8192);
    kly_vec_push(&ctx->nodes, (NodeRt){ 0 }); /* index 0 is never a node */
    gui_register_style_types(ctx->types);
    KlyEcs *ecs = ctx->ecs;
    KlyGuiNode__kly_type = reg(ecs, &node_desc, node_on_remove, ctx);
    KlyGuiStyle__kly_type = reg(ecs, gui_style_desc(), NULL, NULL);
    KlyGuiText__kly_type = reg(ecs, &text_desc, NULL, NULL);
    KlyGuiImage__kly_type = reg(ecs, &image_desc, NULL, NULL);
    KlyGuiSlider__kly_type = reg(ecs, &slider_desc, NULL, NULL);
    KlyGuiScroll__kly_type = reg(ecs, &scroll_desc, NULL, NULL);
    KlyGuiList__kly_type = reg(ecs, &list_desc, NULL, NULL);
    KlyGuiEdit__kly_type = reg(ecs, &edit_desc, NULL, NULL);
    KlyGuiCustom__kly_type = reg(ecs, &custom_desc, NULL, NULL);
    KlyGuiAction__kly_type = reg(ecs, &action_desc, NULL, NULL);
    KlyGuiNav__kly_type = reg(ecs, &nav_desc, NULL, NULL);
    KlyGuiPanel__kly_type = reg(ecs, &panel_desc, NULL, NULL);
    KlyGuiSetting__kly_type = reg(ecs, &setting_desc, NULL, NULL);
    ctx->name_query = kly_query_new(ctx->data_ecs, &(KlyQueryDesc){ .terms = { { .id = KlyName__kly_type } } });
    ctx->vw = 1280;
    ctx->vh = 720;
    ctx->positions_dirty = true;
    kly_gui_sync_from_ecs(ctx);
    return ctx;
}

void kly_gui_destroy(KlyGuiCtx *ctx) {
    if (!ctx) return;
    /* Stop observing: node entities outlive the context. */
    reg(ctx->ecs, &node_desc, NULL, NULL);
    for (uint32_t i = 0; i < ctx->nodes.len; ++i)
        if (ctx->nodes.data[i].e) rt_release(ctx, &ctx->nodes.data[i]);
    kly_vec_free(&ctx->nodes);
    kly_vec_free(&ctx->roots);
    gui_sheets_free(ctx);
    gui_rule_index_free(&ctx->index);
    kly_map_free(&ctx->font_names);
    kly_map_free(&ctx->font_ids);
    kly_vec_free(&ctx->customs);
    gui_bindings_free(ctx);
    kly_query_free(ctx->data_ecs, ctx->name_query);
    kly_vec_free(&ctx->events);
    kly_sb_free(&ctx->composition);
    gui_draw_list_free(&ctx->dl);
    kly_vec_free(&ctx->scratch_glyphs);
    kly_vec_free(&ctx->scratch_rules);
    kly_vec_free(&ctx->flex_items);
    kly_vec_free(&ctx->flex_starts);
    kly_vec_free(&ctx->flex_line_cross);
    kly_vec_free(&ctx->layout_frames);
    kly_vec_free(&ctx->draw_ops);
    kly_vec_free(&ctx->scratch_lines);
    kly_map_free(&ctx->pool_map);
    kly_arena_free(&ctx->pool_arena);
    kly_free(ctx);
}

KlyEcs *kly_gui_ecs(KlyGuiCtx *ctx) { return ctx->ecs; }

void kly_gui_set_viewport(KlyGuiCtx *ctx, float width, float height, KlyGuiInsets safe_area) {
    if (ctx->vw == width && ctx->vh == height && memcmp(&ctx->safe, &safe_area, sizeof safe_area) == 0) return;
    ctx->vw = width;
    ctx->vh = height;
    ctx->safe = safe_area;
    for (uint32_t i = 0; i < ctx->roots.len; ++i) gui_mark_layout(ctx, gui_rt(ctx, ctx->roots.data[i]));
}

void kly_gui_update(KlyGuiCtx *ctx, float dt) {
    KLY_CHECK(!kly_ecs_is_deferred(ctx->ecs));
    ctx->stats = (KlyGuiStats){ .nodes = ctx->node_count };
    gui_bindings_update(ctx);
    gui_styles_update(ctx);
    gui_layout_update(ctx);
    gui_positions_update(ctx);
    gui_transitions_advance(ctx, dt);
}

KlyGuiStats kly_gui_stats(const KlyGuiCtx *ctx) { return ctx->stats; }

/* ---- sync from the ECS ---- */

typedef struct SyncItem {
    KlyEntity e;
    uint32_t parent_index; /* entity index or 0 */
    uint32_t order;
} SyncItem;

static int cmp_sync(const void *a, const void *b) {
    const SyncItem *x = a, *y = b;
    if (x->parent_index != y->parent_index) return x->parent_index < y->parent_index ? -1 : 1;
    if (x->order != y->order) return x->order < y->order ? -1 : 1;
    uint32_t ix = kly_entity_index(x->e), iy = kly_entity_index(y->e);
    return ix < iy ? -1 : ix > iy;
}

void kly_gui_sync_from_ecs(KlyGuiCtx *ctx) {
    /* Pointers and focus name nodes by mirror index, and the rebuild resets
     * hover counts and states: carry them over by entity. */
    GuiInputRefs refs;
    gui_input_detach(ctx, &refs);
    for (uint32_t i = 0; i < ctx->nodes.len; ++i)
        if (ctx->nodes.data[i].e) rt_release(ctx, &ctx->nodes.data[i]);
    kly_vec_clear(&ctx->roots);
    KlyQuery *q = kly_query_new(ctx->ecs, &(KlyQueryDesc){ .terms = { { .id = KlyGuiNode__kly_type } } });
    KlyVec(SyncItem) items = { 0 };
    for (KlyIter it = kly_query_iter(ctx->ecs, q); kly_query_next(&it);) {
        const KlyGuiNode *gn = kly_field(&it, KlyGuiNode, 0);
        for (uint32_t r = 0; r < it.count; ++r) {
            KlyEntity e = it.entities[r];
            KlyEntity p = kly_target(ctx->ecs, e, ChildOf__kly_type, 0);
            SyncItem si = { e, p && kly_has_id(ctx->ecs, p, KlyGuiNode__kly_type) ? kly_entity_index(p) : 0, gn[r].order };
            kly_vec_push(&items, si);
            NodeRt *n = rt_create(ctx, e, (KlyGuiKind)gn[r].kind);
            n->flags = gn[r].flags;
            n->id = gn[r].id && gn[r].id[0] ? gui_intern_c(ctx, gn[r].id) : NULL;
            rt_parse_classes(ctx, n, gn[r].classes);
            n->has_action = kly_has_id(ctx->ecs, e, KlyGuiAction__kly_type);
        }
    }
    kly_query_free(ctx->ecs, q);
    if (items.len > 1) qsort(items.data, items.len, sizeof(SyncItem), cmp_sync);
    for (uint32_t i = 0; i < items.len; ++i) {
        NodeRt *n = gui_rt(ctx, items.data[i].e);
        rt_link(ctx, gui_at(ctx, items.data[i].parent_index), n, NULL);
    }
    for (uint32_t i = 0; i < ctx->roots.len; ++i) {
        NodeRt *r = gui_rt(ctx, ctx->roots.data[i]);
        const KlyGuiPanel *panel = kly_get_id(ctx->ecs, r->e, KlyGuiPanel__kly_type);
        if (panel) r->surface = panel->surface;
    }
    kly_vec_free(&items);
    gui_input_attach(ctx, &refs);
}

/* ---- tree API ---- */

KlyEntity kly_gui_node_new(KlyGuiCtx *ctx, KlyGuiKind kind, KlyEntity parent) {
    KLY_CHECK(!kly_ecs_is_deferred(ctx->ecs));
    KLY_CHECK((unsigned)kind < KLY_GUI_KIND_COUNT);
    NodeRt *p = parent ? gui_rt(ctx, parent) : NULL;
    if (parent && !p) {
        kly_log_error("kgui: parent is not a live node");
        return KLY_ENTITY_NULL;
    }
    KlyEcs *ecs = ctx->ecs;
    KlyEntity e = kly_entity_new(ecs);
    KlyGuiNode *gn = kly_ensure_id(ecs, e, KlyGuiNode__kly_type);
    gn->kind = (uint8_t)kind;
    if (parent) kly_add_id(ecs, e, kly_pair(ChildOf__kly_type, parent));
    switch (kind) {
    case KLY_GUI_TEXT: kly_ensure_id(ecs, e, KlyGuiText__kly_type); break;
    case KLY_GUI_IMAGE: {
        KlyGuiImage *im = kly_ensure_id(ecs, e, KlyGuiImage__kly_type);
        im->u1 = im->v1 = 1;
        break;
    }
    case KLY_GUI_SLIDER: {
        KlyGuiSlider *s = kly_ensure_id(ecs, e, KlyGuiSlider__kly_type);
        s->max = 1;
        break;
    }
    case KLY_GUI_SCROLL: kly_ensure_id(ecs, e, KlyGuiScroll__kly_type); break;
    case KLY_GUI_LIST: ((KlyGuiList *)kly_ensure_id(ecs, e, KlyGuiList__kly_type))->selected = -1; break;
    case KLY_GUI_EDIT: kly_ensure_id(ecs, e, KlyGuiEdit__kly_type); break;
    case KLY_GUI_CUSTOM: kly_ensure_id(ecs, e, KlyGuiCustom__kly_type); break;
    default: break;
    }
    NodeRt *n = rt_create(ctx, e, kind);
    p = parent ? gui_rt(ctx, parent) : NULL; /* the mirror may have grown */
    rt_link(ctx, p, n, NULL);
    KlyGuiNode *gm = kly_get_mut_id(ecs, e, KlyGuiNode__kly_type);
    gm->order = p ? p->child_count - 1 : ctx->roots.len - 1;
    return e;
}

void kly_gui_node_destroy(KlyGuiCtx *ctx, KlyEntity node) {
    KLY_CHECK(!kly_ecs_is_deferred(ctx->ecs));
    if (gui_rt(ctx, node)) kly_entity_delete(ctx->ecs, node);
}

bool kly_gui_node_insert(KlyGuiCtx *ctx, KlyEntity parent, KlyEntity node, uint32_t index) {
    NodeRt *n = gui_rt(ctx, node), *p = parent ? gui_rt(ctx, parent) : NULL;
    if (!n || (parent && !p)) return false;
    for (NodeRt *a = p; a; a = gui_at(ctx, a->parent))
        if (a == n) return false; /* would create a cycle */
    NodeRt *old_parent = gui_at(ctx, n->parent);
    gui_input_subtree_moving(ctx, n, -1);
    rt_unlink(ctx, n);
    if (old_parent != p) renumber_children(ctx, old_parent);
    NodeRt *before = NULL;
    if (p) {
        uint32_t i = 0;
        for (NodeRt *c = gui_at(ctx, p->first); c; c = gui_at(ctx, c->next), ++i)
            if (i == index) {
                before = c;
                break;
            }
    } else if (index < ctx->roots.len) {
        before = gui_rt(ctx, ctx->roots.data[index]);
    }
    rt_link(ctx, p, n, before);
    gui_input_subtree_moving(ctx, n, +1);
    if (p) kly_add_id(ctx->ecs, node, kly_pair(ChildOf__kly_type, parent));
    else kly_remove_id(ctx->ecs, node, kly_pair(ChildOf__kly_type, kly_target(ctx->ecs, node, ChildOf__kly_type, 0)));
    renumber_children(ctx, p);
    return true;
}

bool kly_gui_is_node(const KlyGuiCtx *ctx, KlyEntity e) { return gui_rt(ctx, e) != NULL; }

KlyGuiKind kly_gui_node_kind(const KlyGuiCtx *ctx, KlyEntity node) {
    NodeRt *n = gui_rt(ctx, node);
    return n ? (KlyGuiKind)n->kind : KLY_GUI_BOX;
}

KlyEntity kly_gui_parent(const KlyGuiCtx *ctx, KlyEntity node) {
    NodeRt *n = gui_rt(ctx, node), *p = n ? gui_at(ctx, n->parent) : NULL;
    return p ? p->e : KLY_ENTITY_NULL;
}

uint32_t kly_gui_child_count(const KlyGuiCtx *ctx, KlyEntity node) {
    NodeRt *n = gui_rt(ctx, node);
    return n ? n->child_count : 0;
}

KlyEntity kly_gui_child(const KlyGuiCtx *ctx, KlyEntity node, uint32_t index) {
    NodeRt *n = gui_rt(ctx, node);
    uint32_t i = 0;
    for (NodeRt *c = n ? gui_at(ctx, n->first) : NULL; c; c = gui_at(ctx, c->next), ++i)
        if (i == index) return c->e;
    return KLY_ENTITY_NULL;
}

uint32_t kly_gui_root_count(const KlyGuiCtx *ctx) { return ctx->roots.len; }
KlyEntity kly_gui_root(const KlyGuiCtx *ctx, uint32_t index) {
    return index < ctx->roots.len ? ctx->roots.data[index] : KLY_ENTITY_NULL;
}

/* ---- identity, classes, flags ---- */

void kly_gui_set_id(KlyGuiCtx *ctx, KlyEntity node, const char *id) {
    NodeRt *n = gui_rt(ctx, node);
    if (!n) return;
    const char *iid = id && id[0] ? gui_intern_c(ctx, id) : NULL;
    if (iid == n->id) return;
    KlyGuiNode *gn = kly_get_mut_id(ctx->ecs, node, KlyGuiNode__kly_type);
    kly_free(gn->id);
    gn->id = iid ? kly_strdup(iid) : NULL;
    n->id = iid;
    if (ctx->index.descendant) gui_mark_style_subtree(ctx, n);
    else gui_mark_style(ctx, n);
}

const char *kly_gui_id(const KlyGuiCtx *ctx, KlyEntity node) {
    NodeRt *n = gui_rt(ctx, node);
    return n ? n->id : NULL;
}

static NodeRt *find_in(const KlyGuiCtx *ctx, NodeRt *root, const char *iid) {
    for (NodeRt *n = root; n; n = gui_walk_next(ctx, root, n, true))
        if (n->id == iid) return n;
    return NULL;
}

KlyEntity kly_gui_find(const KlyGuiCtx *ctx, KlyEntity root, const char *id) {
    NodeRt *n = gui_rt(ctx, root);
    if (!n || !id) return KLY_ENTITY_NULL;
    const char *iid = gui_intern_find(ctx, kly_str(id));
    NodeRt *r = iid ? find_in(ctx, n, iid) : NULL;
    return r ? r->e : KLY_ENTITY_NULL;
}

static void write_classes(KlyGuiCtx *ctx, NodeRt *n) {
    KlyStrBuf sb = { 0 };
    for (uint32_t i = 0; i < n->class_count; ++i) {
        if (i) kly_sb_append_char(&sb, ' ');
        kly_sb_append_c(&sb, n->classes[i]);
    }
    KlyGuiNode *gn = kly_get_mut_id(ctx->ecs, n->e, KlyGuiNode__kly_type);
    kly_free(gn->classes);
    gn->classes = sb.len ? kly_strdup(sb.data) : NULL;
    kly_sb_free(&sb);
    if (ctx->index.descendant) gui_mark_style_subtree(ctx, n);
    else gui_mark_style(ctx, n);
}

void kly_gui_add_class(KlyGuiCtx *ctx, KlyEntity node, const char *cls) {
    NodeRt *n = gui_rt(ctx, node);
    if (!n || !cls || !cls[0] || kly_gui_has_class(ctx, node, cls)) return;
    const KlyGuiNode *gn = kly_get_id(ctx->ecs, node, KlyGuiNode__kly_type);
    KlyStrBuf sb = { 0 };
    if (gn->classes && gn->classes[0]) {
        kly_sb_append_c(&sb, gn->classes);
        kly_sb_append_char(&sb, ' ');
    }
    kly_sb_append_c(&sb, cls);
    rt_parse_classes(ctx, n, sb.data);
    kly_sb_free(&sb);
    write_classes(ctx, n);
}

void kly_gui_remove_class(KlyGuiCtx *ctx, KlyEntity node, const char *cls) {
    NodeRt *n = gui_rt(ctx, node);
    if (!n || !cls) return;
    const char *c = gui_intern_find(ctx, kly_str(cls));
    if (!c) return;
    for (uint32_t i = 0; i < n->class_count; ++i)
        if (n->classes[i] == c) {
            memmove(&n->classes[i], &n->classes[i + 1], sizeof(char *) * (n->class_count - i - 1));
            n->class_count--;
            write_classes(ctx, n);
            return;
        }
}

bool kly_gui_has_class(const KlyGuiCtx *ctx, KlyEntity node, const char *cls) {
    NodeRt *n = gui_rt(ctx, node);
    if (!n || !cls) return false;
    const char *c = gui_intern_find(ctx, kly_str(cls));
    if (!c) return false;
    for (uint32_t i = 0; i < n->class_count; ++i)
        if (n->classes[i] == c) return true;
    return false;
}

void gui_node_flags_changed(KlyGuiCtx *ctx, NodeRt *n, uint32_t old_flags) {
    uint32_t changed = old_flags ^ n->flags;
    if (!changed) return;
    KlyGuiNode *gn = kly_get_mut_id(ctx->ecs, n->e, KlyGuiNode__kly_type);
    if (gn) gn->flags = n->flags;
    if (changed & KLY_GUI_HIDDEN) {
        gui_mark_layout(ctx, n);
        NodeRt *p = gui_at(ctx, n->parent);
        if (p) gui_mark_layout(ctx, p);
        ctx->positions_dirty = true;
    }
    if (changed & KLY_GUI_DISABLED) gui_mark_style_subtree(ctx, n); /* :disabled inherits */
    if (changed & (KLY_GUI_CHECKED | KLY_GUI_SELECTED)) {
        if (ctx->index.descendant) gui_mark_style_subtree(ctx, n);
        else gui_mark_style(ctx, n);
    }
}

void kly_gui_set_flags(KlyGuiCtx *ctx, KlyEntity node, uint32_t flags, bool on) {
    NodeRt *n = gui_rt(ctx, node);
    if (!n) return;
    uint32_t old = n->flags;
    n->flags = on ? (n->flags | flags) : (n->flags & ~flags);
    gui_node_flags_changed(ctx, n, old);
}

uint32_t kly_gui_flags(const KlyGuiCtx *ctx, KlyEntity node) {
    NodeRt *n = gui_rt(ctx, node);
    return n ? n->flags : 0;
}

uint32_t kly_gui_state(const KlyGuiCtx *ctx, KlyEntity node) {
    NodeRt *n = gui_rt(ctx, node);
    return n ? n->state : 0;
}

/* ---- per-kind data ---- */

static void replace_str(char **dst, const char *src) {
    kly_free(*dst);
    *dst = src && src[0] ? kly_strdup(src) : NULL;
}

static bool str_same(const char *a, const char *b) {
    if (!a || !a[0]) return !b || !b[0];
    return b && strcmp(a, b) == 0;
}

void kly_gui_set_text(KlyGuiCtx *ctx, KlyEntity node, const char *text) {
    NodeRt *n = gui_rt(ctx, node);
    if (!n) return;
    if (n->kind == KLY_GUI_EDIT) {
        KlyGuiEdit *ed = kly_get_mut_id(ctx->ecs, node, KlyGuiEdit__kly_type);
        if (str_same(ed->text, text)) return;
        replace_str(&ed->text, text);
        ed->cursor = ed->text ? (uint32_t)strlen(ed->text) : 0;
        n->sel_active = false;
    } else {
        KlyGuiText *t = kly_ensure_id(ctx->ecs, node, KlyGuiText__kly_type);
        if (str_same(t->text, text)) return;
        replace_str(&t->text, text);
    }
    gui_mark_text(ctx, n);
}

const char *kly_gui_text(const KlyGuiCtx *ctx, KlyEntity node) {
    NodeRt *n = gui_rt(ctx, node);
    if (!n) return NULL;
    if (n->display) return n->display;
    if (n->kind == KLY_GUI_EDIT) {
        const KlyGuiEdit *ed = kly_get_id(ctx->ecs, node, KlyGuiEdit__kly_type);
        return ed && ed->text ? ed->text : "";
    }
    const KlyGuiText *t = kly_get_id(ctx->ecs, node, KlyGuiText__kly_type);
    return t && t->text ? t->text : "";
}

void kly_gui_set_loc(KlyGuiCtx *ctx, KlyEntity node, const char *key) {
    NodeRt *n = gui_rt(ctx, node);
    if (!n) return;
    KlyGuiText *t = kly_ensure_id(ctx->ecs, node, KlyGuiText__kly_type);
    if (str_same(t->loc, key)) return;
    replace_str(&t->loc, key);
    gui_mark_text(ctx, n);
}

void kly_gui_set_rtl(KlyGuiCtx *ctx, KlyEntity node, bool rtl) {
    NodeRt *n = gui_rt(ctx, node);
    if (!n) return;
    if (n->kind == KLY_GUI_EDIT) ((KlyGuiEdit *)kly_get_mut_id(ctx->ecs, node, KlyGuiEdit__kly_type))->rtl = rtl;
    else ((KlyGuiText *)kly_ensure_id(ctx->ecs, node, KlyGuiText__kly_type))->rtl = rtl;
    gui_mark_text(ctx, n);
    gui_mark_layout(ctx, n);
}

void kly_gui_set_image(KlyGuiCtx *ctx, KlyEntity node, uint32_t texture, float natural_w, float natural_h) {
    NodeRt *n = gui_rt(ctx, node);
    if (!n) return;
    bool had = kly_has_id(ctx->ecs, node, KlyGuiImage__kly_type);
    KlyGuiImage *im = kly_ensure_id(ctx->ecs, node, KlyGuiImage__kly_type);
    if (!had) im->u1 = im->v1 = 1;
    bool size_changed = im->natural_w != natural_w || im->natural_h != natural_h;
    im->texture = texture;
    im->natural_w = natural_w;
    im->natural_h = natural_h;
    if (size_changed) gui_mark_layout(ctx, n);
}

static float slider_quantize(const KlyGuiSlider *s, float v) {
    float lo = KLY_MIN(s->min, s->max), hi = KLY_MAX(s->min, s->max);
    if (s->step > 0) v = s->min + roundf((v - s->min) / s->step) * s->step;
    return KLY_CLAMP(v, lo, hi);
}

void kly_gui_set_slider(KlyGuiCtx *ctx, KlyEntity node, float min, float max, float step) {
    KlyGuiSlider *s = kly_get_mut_id(ctx->ecs, node, KlyGuiSlider__kly_type);
    if (!s) return;
    s->min = min;
    s->max = max;
    s->step = step;
    s->value = slider_quantize(s, s->value);
}

void kly_gui_set_value(KlyGuiCtx *ctx, KlyEntity node, float value) {
    KlyGuiSlider *s = kly_get_mut_id(ctx->ecs, node, KlyGuiSlider__kly_type);
    if (!s) return;
    s->value = slider_quantize(s, value); /* paint only: the thumb moves, layout doesn't */
}

float kly_gui_value(const KlyGuiCtx *ctx, KlyEntity node) {
    const KlyGuiSlider *s = kly_get_id(ctx->ecs, node, KlyGuiSlider__kly_type);
    return s ? s->value : 0;
}

void kly_gui_set_scroll(KlyGuiCtx *ctx, KlyEntity node, float x, float y) {
    KlyGuiScroll *s = kly_ensure_id(ctx->ecs, node, KlyGuiScroll__kly_type);
    if (s->x == x && s->y == y) return;
    s->x = x;
    s->y = y;
    ctx->positions_dirty = true;
}

KlyVec2 kly_gui_scroll(const KlyGuiCtx *ctx, KlyEntity node) {
    const KlyGuiScroll *s = kly_get_id(ctx->ecs, node, KlyGuiScroll__kly_type);
    return s ? kly_v2(s->x, s->y) : kly_v2(0, 0);
}

void kly_gui_list_select(KlyGuiCtx *ctx, KlyEntity list, int32_t index) {
    NodeRt *n = gui_rt(ctx, list);
    KlyGuiList *l = kly_get_mut_id(ctx->ecs, list, KlyGuiList__kly_type);
    if (!n || !l || l->selected == index) return;
    l->selected = index;
    int32_t i = 0;
    for (NodeRt *c = gui_at(ctx, n->first); c; c = gui_at(ctx, c->next), ++i) {
        uint32_t old = c->flags;
        c->flags = i == index ? (c->flags | KLY_GUI_SELECTED) : (c->flags & ~(uint32_t)KLY_GUI_SELECTED);
        gui_node_flags_changed(ctx, c, old);
    }
}

int32_t kly_gui_list_selected(const KlyGuiCtx *ctx, KlyEntity list) {
    const KlyGuiList *l = kly_get_id(ctx->ecs, list, KlyGuiList__kly_type);
    return l ? l->selected : -1;
}

void kly_gui_set_action(KlyGuiCtx *ctx, KlyEntity node, const char *action) {
    NodeRt *n = gui_rt(ctx, node);
    if (!n) return;
    if (!action || !action[0]) {
        kly_remove_id(ctx->ecs, node, KlyGuiAction__kly_type);
        n->has_action = false;
        return;
    }
    KlyGuiAction *a = kly_ensure_id(ctx->ecs, node, KlyGuiAction__kly_type);
    replace_str(&a->action, action);
    n->has_action = true;
}

void kly_gui_set_nav(KlyGuiCtx *ctx, KlyEntity node, KlyEntity up, KlyEntity down, KlyEntity left, KlyEntity right) {
    if (!gui_rt(ctx, node)) return;
    KlyGuiNav *nv = kly_ensure_id(ctx->ecs, node, KlyGuiNav__kly_type);
    nv->up = up;
    nv->down = down;
    nv->left = left;
    nv->right = right;
}

/* ---- inline style ---- */

static void inline_changed(KlyGuiCtx *ctx, NodeRt *n, uint64_t bits) {
    gui_mark_style(ctx, n);
    if (bits & ~PAINT_ONLY_PROPS) gui_mark_layout(ctx, n);
    if (bits & INHERITED_PROPS) gui_mark_style_subtree(ctx, n);
}

bool kly_gui_set_prop(KlyGuiCtx *ctx, KlyEntity node, const char *name, const char *value) {
    NodeRt *n = gui_rt(ctx, node);
    if (!n) return false;
    KlyGuiStyle tmp = { 0 };
    KlyKdlValue v = { .type = KLY_KDL_STRING };
    v.s = value;
    char err[128];
    if (!gui_parse_prop(ctx, &tmp, name, &v, 1, err, sizeof err)) {
        kly_log_warn("kgui: %s", err);
        return false;
    }
    kly_gui_style_apply(gui_inline_style(ctx, node), &tmp);
    inline_changed(ctx, n, tmp.set);
    return true;
}

#define SET_TYPED(fn, T, KIND_CHECK)                                                            \
    void fn(KlyGuiCtx *ctx, KlyEntity node, KlyGuiProp p, T v) {                                \
        NodeRt *n = gui_rt(ctx, node);                                                          \
        if (!n) return;                                                                         \
        KlyGuiStyle *s = gui_inline_style(ctx, node);                                           \
        switch (p) { KIND_CHECK default: kly_log_warn("kgui: %s has another type", kly_gui_prop_name(p)); return; } \
        s->set |= KLY_GUI_BIT(p);                                                               \
        inline_changed(ctx, n, KLY_GUI_BIT(p));                                                 \
    }

#define CASE_FLOAT(E, f, nm, k, i) CASE_FLOAT_##k(E, f)
#define CASE_FLOAT_FLOAT(E, f) case KLY_GUI_P_##E: s->f = v; break;
#define CASE_LEN(E, f, nm, k, i) CASE_LEN_##k(E, f)
#define CASE_LEN_LEN(E, f) case KLY_GUI_P_##E: s->f = v; break;
#define CASE_COLOR(E, f, nm, k, i) CASE_COLOR_##k(E, f)
#define CASE_COLOR_COLOR(E, f) case KLY_GUI_P_##E: s->f = v; break;
#define CASE_ENUM(E, f, nm, k, i) CASE_ENUM_##k(E, f)
#define NOCASE(E, f)
#define CASE_ENUMV(E, f) case KLY_GUI_P_##E: s->f = (uint8_t)v; break;
/* Kinds a typed setter ignores. */
#define CASE_FLOAT_LEN NOCASE
#define CASE_FLOAT_COLOR NOCASE
#define CASE_FLOAT_BOOL NOCASE
#define CASE_FLOAT_FONT NOCASE
#define CASE_FLOAT_MASK NOCASE
#define CASE_LEN_FLOAT NOCASE
#define CASE_LEN_COLOR NOCASE
#define CASE_LEN_BOOL NOCASE
#define CASE_LEN_FONT NOCASE
#define CASE_LEN_MASK NOCASE
#define CASE_COLOR_FLOAT NOCASE
#define CASE_COLOR_LEN NOCASE
#define CASE_COLOR_BOOL NOCASE
#define CASE_COLOR_FONT NOCASE
#define CASE_COLOR_MASK NOCASE
#define CASE_ENUM_FLOAT NOCASE
#define CASE_ENUM_LEN NOCASE
#define CASE_ENUM_COLOR NOCASE
#define CASE_ENUM_FONT NOCASE
#define CASE_ENUM_MASK NOCASE
#define CASE_ENUM_BOOL CASE_ENUMV
#define CASE_ENUM_ENUM_KlyGuiDirection CASE_ENUMV
#define CASE_ENUM_ENUM_KlyGuiWrap CASE_ENUMV
#define CASE_ENUM_ENUM_KlyGuiJustify CASE_ENUMV
#define CASE_ENUM_ENUM_KlyGuiAlign CASE_ENUMV
#define CASE_ENUM_ENUM_KlyGuiPosition CASE_ENUMV
#define CASE_ENUM_ENUM_KlyGuiOverflow CASE_ENUMV
#define CASE_ENUM_ENUM_KlyGuiTextAlign CASE_ENUMV
#define CASE_ENUM_ENUM_KlyGuiEasing CASE_ENUMV
#define CASE_FLOAT_ENUM_KlyGuiDirection NOCASE
#define CASE_FLOAT_ENUM_KlyGuiWrap NOCASE
#define CASE_FLOAT_ENUM_KlyGuiJustify NOCASE
#define CASE_FLOAT_ENUM_KlyGuiAlign NOCASE
#define CASE_FLOAT_ENUM_KlyGuiPosition NOCASE
#define CASE_FLOAT_ENUM_KlyGuiOverflow NOCASE
#define CASE_FLOAT_ENUM_KlyGuiTextAlign NOCASE
#define CASE_FLOAT_ENUM_KlyGuiEasing NOCASE
#define CASE_LEN_ENUM_KlyGuiDirection NOCASE
#define CASE_LEN_ENUM_KlyGuiWrap NOCASE
#define CASE_LEN_ENUM_KlyGuiJustify NOCASE
#define CASE_LEN_ENUM_KlyGuiAlign NOCASE
#define CASE_LEN_ENUM_KlyGuiPosition NOCASE
#define CASE_LEN_ENUM_KlyGuiOverflow NOCASE
#define CASE_LEN_ENUM_KlyGuiTextAlign NOCASE
#define CASE_LEN_ENUM_KlyGuiEasing NOCASE
#define CASE_COLOR_ENUM_KlyGuiDirection NOCASE
#define CASE_COLOR_ENUM_KlyGuiWrap NOCASE
#define CASE_COLOR_ENUM_KlyGuiJustify NOCASE
#define CASE_COLOR_ENUM_KlyGuiAlign NOCASE
#define CASE_COLOR_ENUM_KlyGuiPosition NOCASE
#define CASE_COLOR_ENUM_KlyGuiOverflow NOCASE
#define CASE_COLOR_ENUM_KlyGuiTextAlign NOCASE
#define CASE_COLOR_ENUM_KlyGuiEasing NOCASE

SET_TYPED(kly_gui_set_float, float, KLY_GUI_PROPS(CASE_FLOAT))
SET_TYPED(kly_gui_set_len, KlyGuiLen, KLY_GUI_PROPS(CASE_LEN))
SET_TYPED(kly_gui_set_color, uint32_t, KLY_GUI_PROPS(CASE_COLOR))
SET_TYPED(kly_gui_set_enum, int, KLY_GUI_PROPS(CASE_ENUM))

void kly_gui_unset(KlyGuiCtx *ctx, KlyEntity node, KlyGuiProp p) {
    NodeRt *n = gui_rt(ctx, node);
    KlyGuiStyle *s = n ? kly_get_mut_id(ctx->ecs, node, KlyGuiStyle__kly_type) : NULL;
    if (!s || !(s->set & KLY_GUI_BIT(p))) return;
    s->set &= ~KLY_GUI_BIT(p);
    inline_changed(ctx, n, KLY_GUI_BIT(p));
}

const KlyGuiStyle *kly_gui_computed(const KlyGuiCtx *ctx, KlyEntity node) {
    NodeRt *n = gui_rt(ctx, node);
    return n && n->styled ? &n->cs : kly_gui_style_defaults();
}

uint32_t kly_gui_displayed_color(const KlyGuiCtx *ctx, KlyEntity node, KlyGuiProp p) {
    NodeRt *n = gui_rt(ctx, node);
    if (!n) return 0;
    switch (p) {
    case KLY_GUI_P_BACKGROUND: return n->vis.background;
    case KLY_GUI_P_BORDER_COLOR: return n->vis.border_color;
    case KLY_GUI_P_COLOR: return n->vis.color;
    case KLY_GUI_P_ACCENT: return n->vis.accent;
    case KLY_GUI_P_TINT: return n->vis.tint;
    default: return 0;
    }
}

float kly_gui_displayed_opacity(const KlyGuiCtx *ctx, KlyEntity node) {
    NodeRt *n = gui_rt(ctx, node);
    return n ? n->vis.opacity : 0;
}

KlyGuiRect kly_gui_rect(const KlyGuiCtx *ctx, KlyEntity node) {
    NodeRt *n = gui_rt(ctx, node);
    return n ? (KlyGuiRect){ n->ax, n->ay, n->w, n->h } : (KlyGuiRect){ 0 };
}

KlyGuiRect kly_gui_local_rect(const KlyGuiCtx *ctx, KlyEntity node) {
    NodeRt *n = gui_rt(ctx, node);
    return n ? (KlyGuiRect){ n->x, n->y, n->w, n->h } : (KlyGuiRect){ 0 };
}

void kly_gui_mark_dirty(KlyGuiCtx *ctx, KlyEntity node) {
    NodeRt *n = gui_rt(ctx, node);
    if (!n) return;
    const KlyGuiNode *gn = kly_get_id(ctx->ecs, node, KlyGuiNode__kly_type);
    if (gn) {
        uint32_t old = n->flags;
        n->flags = gn->flags;
        n->id = gn->id && gn->id[0] ? gui_intern_c(ctx, gn->id) : NULL;
        rt_parse_classes(ctx, n, gn->classes);
        gui_node_flags_changed(ctx, n, old);
    }
    n->has_action = kly_has_id(ctx->ecs, node, KlyGuiAction__kly_type);
    gui_mark_text(ctx, n);
    gui_mark_style_subtree(ctx, n);
    gui_mark_layout(ctx, n);
}

/* ---- hashing ---- */

static const KlyTypeId *hashed_components(uint32_t *count) {
    static KlyTypeId ids[13];
    ids[0] = KlyGuiNode__kly_type;
    ids[1] = KlyGuiStyle__kly_type;
    ids[2] = KlyGuiText__kly_type;
    ids[3] = KlyGuiImage__kly_type;
    ids[4] = KlyGuiSlider__kly_type;
    ids[5] = KlyGuiScroll__kly_type;
    ids[6] = KlyGuiList__kly_type;
    ids[7] = KlyGuiEdit__kly_type;
    ids[8] = KlyGuiCustom__kly_type;
    ids[9] = KlyGuiAction__kly_type;
    ids[10] = KlyGuiPanel__kly_type;
    ids[11] = KlyGuiSetting__kly_type;
    ids[12] = KlyGuiNav__kly_type;
    *count = 13;
    return ids;
}

static uint64_t hash_node(KlyGuiCtx *ctx, NodeRt *n, uint64_t h, KlyEntity root) {
    uint32_t count;
    const KlyTypeId *ids = hashed_components(&count);
    for (uint32_t i = 0; i < count; ++i) {
        const void *v = kly_get_id(ctx->ecs, n->e, ids[i]);
        h = kly_hash_combine(h, v ? 1 + i : 0);
        if (!v) continue;
        if (ids[i] == KlyGuiNav__kly_type) {
            /* Entity values differ between trees; hash the targets' ids. */
            const KlyGuiNav *nv = v;
            KlyEntity t[4] = { nv->up, nv->down, nv->left, nv->right };
            for (int k = 0; k < 4; ++k) {
                NodeRt *tn = gui_rt(ctx, t[k]);
                h = kly_hash_combine(h, tn && tn->id ? kly_hash_cstr(tn->id) : (uint64_t)(tn != NULL));
            }
            continue;
        }
        if (ids[i] == KlyGuiNode__kly_type && n->e == root) {
            /* The root's order depends on where it was attached. */
            KlyGuiNode copy = *(const KlyGuiNode *)v;
            copy.order = 0;
            h = kly_value_hash(ctx->types, ids[i], &copy, h);
            continue;
        }
        h = kly_value_hash(ctx->types, ids[i], v, h);
    }
    h = gui_bindings_hash(ctx, n->e, h);
    return kly_hash_combine(h, n->child_count);
}

/* Preorder, as the recursive version hashed. */
uint64_t kly_gui_tree_hash(KlyGuiCtx *ctx, KlyEntity root) {
    NodeRt *r = gui_rt(ctx, root);
    if (!r) return 0;
    uint64_t h = 0x6b677569ull;
    for (NodeRt *n = r; n; n = gui_walk_next(ctx, r, n, true)) h = hash_node(ctx, n, h, root);
    return h;
}

uint64_t kly_gui_layout_hash(const KlyGuiCtx *ctx, KlyEntity root) {
    NodeRt *r = gui_rt(ctx, root);
    if (!r) return 0;
    uint64_t h = 0x6c61796full;
    for (NodeRt *n = r; n; n = gui_walk_next(ctx, r, n, true)) {
        float v[4] = { n->ax, n->ay, n->w, n->h };
        h = kly_hash_bytes(v, sizeof v, h);
    }
    return h;
}

/* ---- custom node types ---- */

void kly_gui_register_custom(KlyGuiCtx *ctx, const char *name, const KlyGuiCustomType *type) {
    const char *iname = gui_intern_c(ctx, name);
    for (uint32_t i = 0; i < ctx->customs.len; ++i)
        if (ctx->customs.data[i].name == iname) {
            ctx->customs.data[i].type = *type;
            return;
        }
    kly_vec_push(&ctx->customs, (CustomEntry){ iname, *type });
}

void kly_gui_remove_module(KlyGuiCtx *ctx, uint32_t module) {
    if (!module) return;
    for (uint32_t i = 0; i < ctx->customs.len;) {
        if (ctx->customs.data[i].type.module == module) kly_vec_remove_at(&ctx->customs, i);
        else ++i;
    }
    /* Custom nodes change size when their measure callback goes away. */
    for (uint32_t i = 1; i < ctx->nodes.len; ++i) {
        NodeRt *n = &ctx->nodes.data[i];
        if (n->e && n->kind == KLY_GUI_CUSTOM) gui_mark_layout(ctx, n);
    }
}
