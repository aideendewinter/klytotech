/* kgui — incremental flexbox layout and the absolute-position pass.
 *
 * layout_node(n, avail, fixed, perform) returns n's border-box size.
 *   avail  space offered by the parent (percent reference and the width text
 *          wraps at when the node is auto-sized); NAN = unbounded.
 *   fixed  size imposed by the parent (flexed main size, stretched cross
 *          size); NAN = the node decides.
 *   perform  also position the children (otherwise measure only).
 *
 * Every node caches its last perform and two measures, keyed by those
 * inputs. Caches are cleared only when the node (or a descendant) is marked
 * dirty, so a clean subtree asked the same question again is not visited:
 * that is what keeps relayout proportional to what changed. Child positions
 * are relative to the parent, so moving a parent never touches its subtree. */
#include "kgui_internal.h"

typedef struct Size {
    float w, h;
} Size;

static Size layout_node(KlyGuiCtx *ctx, NodeRt *n, float aw, float ah, float fw, float fh, bool perform);

static bool is_row(uint8_t dir) { return dir == KLY_GUI_ROW || dir == KLY_GUI_ROW_REVERSE; }
static bool is_reverse(uint8_t dir) { return dir == KLY_GUI_ROW_REVERSE || dir == KLY_GUI_COLUMN_REVERSE; }
static bool is_container(uint8_t kind) {
    return kind == KLY_GUI_BOX || kind == KLY_GUI_BUTTON || kind == KLY_GUI_LIST || kind == KLY_GUI_SCROLL;
}

static KlyGuiLen size_len(const KlyGuiStyle *s, int axis) { return axis ? s->height : s->width; }
static KlyGuiLen min_len(const KlyGuiStyle *s, int axis) { return axis ? s->min_height : s->min_width; }
static KlyGuiLen max_len(const KlyGuiStyle *s, int axis) { return axis ? s->max_height : s->max_width; }

static float min_of(const KlyGuiStyle *s, int axis, float ref) {
    float v = gui_resolve_len(min_len(s, axis), ref);
    return isnan(v) ? 0 : v;
}
static float max_of(const KlyGuiStyle *s, int axis, float ref) {
    float v = gui_resolve_len(max_len(s, axis), ref);
    return isnan(v) ? INFINITY : v;
}
/* min wins over max, as in CSS. */
static float clamp_axis(const KlyGuiStyle *s, int axis, float v, float ref) {
    return fmaxf(min_of(s, axis, ref), fminf(v, max_of(s, axis, ref)));
}

/* Padding in [left, top, right, bottom] order, plus safe-area insets. */
static void paddings(const KlyGuiCtx *ctx, const NodeRt *n, float pad[4]) {
    const KlyGuiStyle *s = &n->cs;
    pad[0] = s->padding_left;
    pad[1] = s->padding_top;
    pad[2] = s->padding_right;
    pad[3] = s->padding_bottom;
    if (s->safe_area && ctx->layout_surface == 0) {
        pad[0] += ctx->safe.left;
        pad[1] += ctx->safe.top;
        pad[2] += ctx->safe.right;
        pad[3] += ctx->safe.bottom;
    }
}

static void margins(const KlyGuiStyle *s, float m[4]) {
    m[0] = s->margin_left;
    m[1] = s->margin_top;
    m[2] = s->margin_right;
    m[3] = s->margin_bottom;
}

float gui_line_height(const NodeRt *n) {
    if (n->text && n->text->line_height > 0) return n->text->line_height;
    return n->cs.font_size * n->cs.line_height;
}

static const char *edit_text(KlyGuiCtx *ctx, NodeRt *n) {
    const KlyGuiEdit *ed = kly_get_id(ctx->ecs, n->e, KlyGuiEdit__kly_type);
    return ed && ed->text ? ed->text : "";
}

/* ---- leaves ---- */

static Size measure_leaf(KlyGuiCtx *ctx, NodeRt *n, float own_w, float own_h, float aw, float ah, const float pad[4],
                         bool perform) {
    float ph = pad[0] + pad[2], pv = pad[1] + pad[3];
    float cw = 0, ch = 0;
    switch (n->kind) {
    case KLY_GUI_TEXT: {
        float wrap = !isnan(own_w) ? fmaxf(0, own_w - ph) : isnan(aw) ? NAN : fmaxf(0, aw - ph);
        uint32_t lines = 0;
        gui_text_layout(ctx, n, n->display ? n->display : "", wrap, perform, &cw, &lines);
        ch = (float)lines * gui_line_height(n);
        break;
    }
    case KLY_GUI_EDIT:
        gui_text_layout(ctx, n, edit_text(ctx, n), NAN, perform, NULL, NULL);
        cw = 160;
        ch = gui_line_height(n);
        break;
    case KLY_GUI_SLIDER:
        cw = 160;
        ch = 20;
        break;
    case KLY_GUI_IMAGE: {
        const KlyGuiImage *im = kly_get_id(ctx->ecs, n->e, KlyGuiImage__kly_type);
        cw = im ? im->natural_w : 0;
        ch = im ? im->natural_h : 0;
        /* Keep the aspect ratio when only one side is given. */
        if (cw > 0 && ch > 0) {
            if (!isnan(own_w) && isnan(own_h)) ch = (own_w - ph) * ch / cw;
            else if (isnan(own_w) && !isnan(own_h)) cw = (own_h - pv) * cw / ch;
        }
        break;
    }
    case KLY_GUI_CUSTOM: {
        const KlyGuiCustom *cu = kly_get_id(ctx->ecs, n->e, KlyGuiCustom__kly_type);
        const char *type = cu && cu->type ? gui_intern_find(ctx, kly_str(cu->type)) : NULL;
        for (uint32_t i = 0; type && i < ctx->customs.len; ++i)
            if (ctx->customs.data[i].name == type && ctx->customs.data[i].type.measure) {
                float iw = !isnan(own_w) ? own_w - ph : isnan(aw) ? NAN : aw - ph;
                float ih = !isnan(own_h) ? own_h - pv : isnan(ah) ? NAN : ah - pv;
                KlyVec2 v = ctx->customs.data[i].type.measure(ctx->customs.data[i].type.user, ctx, n->e, iw, ih);
                cw = v.x;
                ch = v.y;
            }
        break;
    }
    default: break;
    }
    Size r;
    r.w = !isnan(own_w) ? own_w : clamp_axis(&n->cs, 0, cw + ph, aw);
    r.h = !isnan(own_h) ? own_h : clamp_axis(&n->cs, 1, ch + pv, ah);
    return r;
}

/* ---- absolute children ---- */

static void layout_absolute(KlyGuiCtx *ctx, NodeRt *c, float pw, float ph) {
    const KlyGuiStyle *s = &c->cs;
    float m[4];
    margins(s, m);
    float l = gui_resolve_len(s->left, pw), r = gui_resolve_len(s->right, pw);
    float t = gui_resolve_len(s->top, ph), b = gui_resolve_len(s->bottom, ph);
    float w = gui_resolve_len(s->width, pw), h = gui_resolve_len(s->height, ph);
    if (isnan(w) && !isnan(l) && !isnan(r)) w = fmaxf(0, pw - l - r - m[0] - m[2]);
    if (isnan(h) && !isnan(t) && !isnan(b)) h = fmaxf(0, ph - t - b - m[1] - m[3]);
    if (!isnan(w)) w = clamp_axis(s, 0, w, pw);
    if (!isnan(h)) h = clamp_axis(s, 1, h, ph);
    Size sz = layout_node(ctx, c, pw, ph, w, h, true);
    c->x = !isnan(l) ? l + m[0] : !isnan(r) ? pw - r - m[2] - sz.w : (pw - sz.w) * s->anchor_x;
    c->y = !isnan(t) ? t + m[1] : !isnan(b) ? ph - b - m[3] - sz.h : (ph - sz.h) * s->anchor_y;
}

/* ---- flex containers ---- */

static FlexItem *item(KlyGuiCtx *ctx, uint32_t i) { return &ctx->flex_items.data[i]; }

/* Resolves flexible lengths for items [first, end) on a line of inner main
 * size `inner` (CSS flexbox §9.7, without the min-content minimum). */
static void resolve_flex(KlyGuiCtx *ctx, uint32_t first, uint32_t end, float inner, float gap, bool no_shrink) {
    float used = gap * (float)(end - first - 1);
    for (uint32_t i = first; i < end; ++i) used += item(ctx, i)->hyp + item(ctx, i)->mm0 + item(ctx, i)->mm1;
    bool grow = inner - used > 0;
    for (uint32_t i = first; i < end; ++i) {
        FlexItem *it = item(ctx, i);
        NodeRt *c = gui_at(ctx, it->node);
        float factor = grow ? c->cs.grow : c->cs.shrink;
        it->target = it->hyp;
        it->frozen = factor <= 0 || (!grow && no_shrink) || inner - used == 0;
    }
    for (uint32_t iter = 0; iter <= end - first; ++iter) {
        float space = inner - gap * (float)(end - first - 1), sum = 0;
        bool any = false;
        for (uint32_t i = first; i < end; ++i) {
            FlexItem *it = item(ctx, i);
            NodeRt *c = gui_at(ctx, it->node);
            space -= it->mm0 + it->mm1 + (it->frozen ? it->target : it->basis);
            if (!it->frozen) {
                any = true;
                sum += grow ? c->cs.grow : c->cs.shrink * it->basis;
            }
        }
        if (!any) break;
        float violation = 0;
        for (uint32_t i = first; i < end; ++i) {
            FlexItem *it = item(ctx, i);
            if (it->frozen) continue;
            NodeRt *c = gui_at(ctx, it->node);
            float share = grow ? c->cs.grow : c->cs.shrink * it->basis;
            float t = it->basis + (sum > 0 ? space * share / sum : 0);
            float cl = fmaxf(it->min_main, fminf(t, it->max_main));
            violation += cl - t;
            it->target = cl;
        }
        for (uint32_t i = first; i < end; ++i) {
            FlexItem *it = item(ctx, i);
            if (it->frozen) continue;
            if (violation == 0) it->frozen = true;
            else if (violation > 0 && it->target <= it->min_main) it->frozen = true;
            else if (violation < 0 && it->target >= it->max_main) it->frozen = true;
        }
        if (violation == 0) break;
    }
}

static Size layout_flex(KlyGuiCtx *ctx, NodeRt *n, float own_w, float own_h, float aw, float ah, const float pad[4],
                        bool perform) {
    const KlyGuiStyle *s = &n->cs;
    int mx = is_row(s->direction) ? 0 : 1, cx = 1 - mx;
    float own[2] = { own_w, own_h }, avail[2] = { aw, ah };
    float padd[2] = { pad[0] + pad[2], pad[1] + pad[3] };
    bool scroll_main = (s->overflow == KLY_GUI_SCROLL_Y && mx == 1) || (s->overflow == KLY_GUI_SCROLL_X && mx == 0);
    bool scroll_cross = (s->overflow == KLY_GUI_SCROLL_Y && cx == 1) || (s->overflow == KLY_GUI_SCROLL_X && cx == 0);
    float inner_def[2], inner_avail[2];
    for (int a = 0; a < 2; ++a) {
        inner_def[a] = isnan(own[a]) ? NAN : fmaxf(0, own[a] - padd[a]);
        inner_avail[a] = !isnan(inner_def[a]) ? inner_def[a] : isnan(avail[a]) ? NAN : fmaxf(0, avail[a] - padd[a]);
    }
    float child_avail[2] = { inner_avail[0], inner_avail[1] };
    if (scroll_main) child_avail[mx] = NAN;
    if (scroll_cross) child_avail[cx] = NAN;
    bool wrap = s->wrap == KLY_GUI_WRAP;
    float gap = s->gap;

    /* 1. Items and their hypothetical main sizes. */
    uint32_t base = ctx->flex_items.len;
    for (NodeRt *c = gui_at(ctx, n->first); c; c = gui_at(ctx, c->next)) {
        if ((c->flags & KLY_GUI_HIDDEN) || c->cs.position == KLY_GUI_ABSOLUTE) continue;
        FlexItem it = { .node = kly_entity_index(c->e) };
        float m[4];
        margins(&c->cs, m);
        it.mm0 = m[mx];
        it.mm1 = m[mx + 2];
        it.mc0 = m[cx];
        it.mc1 = m[cx + 2];
        uint8_t al = c->cs.align_self != KLY_GUI_ALIGN_AUTO ? c->cs.align_self : s->align_items;
        if (al == KLY_GUI_ALIGN_AUTO) al = KLY_GUI_ALIGN_STRETCH;
        it.align = al;
        it.stretch = al == KLY_GUI_ALIGN_STRETCH && size_len(&c->cs, cx).unit == KLY_GUI_AUTO;
        float cross_fixed = it.stretch && !wrap && !isnan(inner_def[cx]) && !scroll_cross
                                ? fmaxf(0, inner_def[cx] - it.mc0 - it.mc1)
                                : NAN;
        if (!isnan(cross_fixed)) cross_fixed = clamp_axis(&c->cs, cx, cross_fixed, inner_avail[cx]);
        float basis = gui_resolve_len(c->cs.basis, inner_avail[mx]);
        if (isnan(basis)) basis = gui_resolve_len(size_len(&c->cs, mx), inner_avail[mx]);
        if (isnan(basis)) {
            /* Content size; nested layouts use the item stack above ours. */
            float fx[2];
            fx[mx] = NAN;
            fx[cx] = cross_fixed;
            Size sz = layout_node(ctx, c, child_avail[0], child_avail[1], fx[0], fx[1], false);
            basis = mx ? sz.h : sz.w;
        }
        it.basis = basis;
        it.min_main = min_of(&c->cs, mx, inner_avail[mx]);
        it.max_main = max_of(&c->cs, mx, inner_avail[mx]);
        it.hyp = fmaxf(it.min_main, fminf(basis, it.max_main));
        it.cross = cross_fixed;
        kly_vec_push(&ctx->flex_items, it);
    }
    uint32_t end = ctx->flex_items.len, count = end - base;

    /* 2. Lines. Line l covers items [starts[l], starts[l + 1]). */
    KlyVec(uint32_t) starts = { 0 };
    float limit = wrap ? (!isnan(inner_def[mx]) ? inner_def[mx] : child_avail[mx]) : NAN;
    kly_vec_push(&starts, base);
    float line_main = 0, max_line = 0;
    for (uint32_t i = base; i < end; ++i) {
        FlexItem *it = item(ctx, i);
        float sz = it->hyp + it->mm0 + it->mm1;
        bool first_in_line = i == kly_vec_last(&starts);
        if (!first_in_line && !isnan(limit) && line_main + gap + sz > limit + 0.001f) {
            max_line = fmaxf(max_line, line_main);
            kly_vec_push(&starts, i);
            line_main = sz;
        } else {
            line_main += (first_in_line ? 0 : gap) + sz;
        }
    }
    max_line = fmaxf(max_line, line_main);
    uint32_t lines = starts.len;
    kly_vec_push(&starts, end);

    /* 3. Own main size, then flexible lengths per line. */
    if (isnan(own[mx])) {
        float content = count ? max_line : 0;
        own[mx] = clamp_axis(s, mx, content + padd[mx], avail[mx]);
        inner_def[mx] = fmaxf(0, own[mx] - padd[mx]);
    }
    for (uint32_t l = 0; l < lines; ++l)
        resolve_flex(ctx, starts.data[l], starts.data[l + 1], inner_def[mx], gap, scroll_main);

    /* 4. Cross sizes. */
    KlyVec(float) line_cross = { 0 };
    float cross_total = 0;
    for (uint32_t l = 0; l < lines; ++l) {
        float lc = 0;
        for (uint32_t i = starts.data[l]; i < starts.data[l + 1]; ++i) {
            FlexItem *it = item(ctx, i);
            NodeRt *c = gui_at(ctx, it->node);
            float fx[2];
            fx[mx] = it->target;
            fx[cx] = it->cross; /* stretched size when already known, else NAN */
            float fixed_cross = it->cross;
            Size sz = layout_node(ctx, c, child_avail[0], child_avail[1], fx[0], fx[1], false);
            it = item(ctx, i); /* the stack may have grown */
            it->cross = isnan(fixed_cross) ? (cx ? sz.h : sz.w) : fixed_cross;
            lc = fmaxf(lc, it->cross + it->mc0 + it->mc1);
        }
        kly_vec_push(&line_cross, lc);
        cross_total += lc + (l ? gap : 0);
    }
    if (isnan(own[cx])) {
        own[cx] = clamp_axis(s, cx, (count ? cross_total : 0) + padd[cx], avail[cx]);
        inner_def[cx] = fmaxf(0, own[cx] - padd[cx]);
    }
    if (lines == 1 && !wrap && !scroll_cross) line_cross.data[0] = inner_def[cx];

    /* 5. Positions. */
    if (perform) {
        bool rev = is_reverse(s->direction);
        float cross_pos = pad[cx];
        float extent[2] = { 0, 0 };
        for (uint32_t l = 0; l < lines; ++l) {
            uint32_t a = starts.data[l], b = starts.data[l + 1], k = b - a;
            float used = gap * (float)(k ? k - 1 : 0);
            for (uint32_t i = a; i < b; ++i) used += item(ctx, i)->target + item(ctx, i)->mm0 + item(ctx, i)->mm1;
            float free = inner_def[mx] - used, lead = 0, between = 0;
            switch (s->justify) {
            case KLY_GUI_JUSTIFY_END: lead = free; break;
            case KLY_GUI_JUSTIFY_CENTER: lead = free / 2; break;
            case KLY_GUI_JUSTIFY_SPACE_BETWEEN: between = k > 1 && free > 0 ? free / (float)(k - 1) : 0; break;
            case KLY_GUI_JUSTIFY_SPACE_AROUND:
                if (free > 0 && k) { between = free / (float)k; lead = between / 2; }
                break;
            case KLY_GUI_JUSTIFY_SPACE_EVENLY:
                if (free > 0) { between = free / (float)(k + 1); lead = between; }
                break;
            default: break;
            }
            float pos = pad[mx] + lead, lc = line_cross.data[l];
            for (uint32_t i = a; i < b; ++i) {
                FlexItem it = *item(ctx, i);
                NodeRt *c = gui_at(ctx, it.node);
                float main_pos = pos + it.mm0;
                pos += it.mm0 + it.target + it.mm1 + gap + between;
                float cs = it.cross;
                if (it.stretch)
                    cs = clamp_axis(&c->cs, cx, fmaxf(0, lc - it.mc0 - it.mc1), inner_avail[cx]);
                float cpos;
                switch (it.align) {
                case KLY_GUI_ALIGN_END: cpos = lc - cs - it.mc1; break;
                case KLY_GUI_ALIGN_CENTER: cpos = it.mc0 + (lc - cs - it.mc0 - it.mc1) / 2; break;
                default: cpos = it.mc0; break;
                }
                float fx[2];
                fx[mx] = it.target;
                fx[cx] = cs;
                layout_node(ctx, c, child_avail[0], child_avail[1], fx[0], fx[1], true);
                if (rev) main_pos = own[mx] - main_pos - it.target;
                float p[2];
                p[mx] = main_pos;
                p[cx] = cross_pos + cpos;
                c->x = p[0];
                c->y = p[1];
                extent[mx] = fmaxf(extent[mx], (rev ? own[mx] - main_pos : main_pos + it.target) + it.mm1);
                extent[cx] = fmaxf(extent[cx], p[cx] + cs + it.mc1);
            }
            cross_pos += lc + gap;
        }
        n->content_w = fmaxf(own[0], extent[0] + pad[2]);
        n->content_h = fmaxf(own[1], extent[1] + pad[3]);
        for (NodeRt *c = gui_at(ctx, n->first); c; c = gui_at(ctx, c->next))
            if (!(c->flags & KLY_GUI_HIDDEN) && c->cs.position == KLY_GUI_ABSOLUTE) layout_absolute(ctx, c, own[0], own[1]);
    }
    kly_vec_free(&starts);
    kly_vec_free(&line_cross);
    ctx->flex_items.len = base;
    return (Size){ own[0], own[1] };
}

/* ---- nodes ---- */

static bool cache_hit(const LayoutCache *c, float aw, float ah, float fw, float fh) {
    return c->valid && gui_feq(c->aw, aw) && gui_feq(c->ah, ah) && gui_feq(c->fw, fw) && gui_feq(c->fh, fh);
}

static Size layout_node(KlyGuiCtx *ctx, NodeRt *n, float aw, float ah, float fw, float fh, bool perform) {
    if (cache_hit(&n->perform, aw, ah, fw, fh)) {
        ctx->stats.layout_cached++;
        return (Size){ n->perform.w, n->perform.h };
    }
    if (!perform)
        for (int i = 0; i < MEASURE_SLOTS; ++i)
            if (cache_hit(&n->measure[i], aw, ah, fw, fh)) {
                ctx->stats.layout_cached++;
                return (Size){ n->measure[i].w, n->measure[i].h };
            }
    const KlyGuiStyle *s = &n->cs;
    float pad[4];
    paddings(ctx, n, pad);
    float w = fw, h = fh;
    if (isnan(w)) {
        w = gui_resolve_len(s->width, aw);
        if (!isnan(w)) w = clamp_axis(s, 0, w, aw);
    }
    if (isnan(h)) {
        h = gui_resolve_len(s->height, ah);
        if (!isnan(h)) h = clamp_axis(s, 1, h, ah);
    }
    Size r = is_container(n->kind) ? layout_flex(ctx, n, w, h, aw, ah, pad, perform)
                                   : measure_leaf(ctx, n, w, h, aw, ah, pad, perform);
    LayoutCache entry = { aw, ah, fw, fh, r.w, r.h, true };
    ctx->stats.layout_computed++;
    if (perform) {
        n->perform = entry;
        n->w = r.w;
        n->h = r.h;
        if (!is_container(n->kind)) {
            n->content_w = r.w;
            n->content_h = r.h;
        }
        n->dirty &= (uint8_t)~DIRTY_LAYOUT;
        ctx->positions_dirty = true;
    } else {
        n->measure[n->measure_next] = entry;
        n->measure_next = (uint8_t)((n->measure_next + 1) % MEASURE_SLOTS);
    }
    return r;
}

static void layout_root(KlyGuiCtx *ctx, NodeRt *n) {
    if (n->flags & KLY_GUI_HIDDEN) return;
    const KlyGuiPanel *panel = kly_get_id(ctx->ecs, n->e, KlyGuiPanel__kly_type);
    ctx->layout_surface = panel ? panel->surface : 0;
    if (panel) {
        layout_node(ctx, n, panel->width, panel->height, panel->width, panel->height, true);
        n->x = n->y = 0;
    } else if (n->cs.position == KLY_GUI_ABSOLUTE) {
        layout_absolute(ctx, n, ctx->vw, ctx->vh);
    } else {
        layout_node(ctx, n, ctx->vw, ctx->vh, ctx->vw, ctx->vh, true);
        n->x = n->y = 0;
    }
}

void gui_layout_update(KlyGuiCtx *ctx) {
    if (!ctx->any_layout_dirty) return;
    ctx->any_layout_dirty = false;
    for (uint32_t i = 0; i < ctx->roots.len; ++i) {
        NodeRt *n = gui_rt(ctx, ctx->roots.data[i]);
        /* A clean root keeps everything; a dirty one re-runs from its cache. */
        if (n->dirty & DIRTY_LAYOUT) layout_root(ctx, n);
    }
    ctx->layout_surface = 0;
}

/* ---- absolute positions, clips and visibility ---- */

static KlyGuiRect rect_intersect(KlyGuiRect a, KlyGuiRect b) {
    float x0 = fmaxf(a.x, b.x), y0 = fmaxf(a.y, b.y);
    float x1 = fminf(a.x + a.w, b.x + b.w), y1 = fminf(a.y + a.h, b.y + b.h);
    return (KlyGuiRect){ x0, y0, fmaxf(0, x1 - x0), fmaxf(0, y1 - y0) };
}

static void positions_rec(KlyGuiCtx *ctx, NodeRt *n, float px, float py, KlyGuiRect clip, uint32_t surface,
                          bool visible) {
    n->ax = px + n->x;
    n->ay = py + n->y;
    n->clip = clip;
    n->surface = surface;
    n->visible = visible && !(n->flags & KLY_GUI_HIDDEN);
    float sx = 0, sy = 0;
    if (n->cs.overflow == KLY_GUI_SCROLL_X || n->cs.overflow == KLY_GUI_SCROLL_Y) {
        KlyGuiScroll *sc = kly_get_mut_id(ctx->ecs, n->e, KlyGuiScroll__kly_type);
        if (sc) {
            float mx = fmaxf(0, n->content_w - n->w), my = fmaxf(0, n->content_h - n->h);
            float cx = KLY_CLAMP(sc->x, 0, mx), cy = KLY_CLAMP(sc->y, 0, my);
            if (cx != sc->x || cy != sc->y) {
                sc->x = cx;
                sc->y = cy;
            }
            sx = cx;
            sy = cy;
        }
    }
    KlyGuiRect child_clip = clip;
    if (n->cs.overflow != KLY_GUI_VISIBLE) child_clip = rect_intersect(clip, (KlyGuiRect){ n->ax, n->ay, n->w, n->h });
    for (NodeRt *c = gui_at(ctx, n->first); c; c = gui_at(ctx, c->next))
        positions_rec(ctx, c, n->ax - sx, n->ay - sy, child_clip, surface, n->visible);
}

void gui_positions_update(KlyGuiCtx *ctx) {
    if (!ctx->positions_dirty) return;
    ctx->positions_dirty = false;
    for (uint32_t i = 0; i < ctx->roots.len; ++i) {
        NodeRt *n = gui_rt(ctx, ctx->roots.data[i]);
        const KlyGuiPanel *panel = kly_get_id(ctx->ecs, n->e, KlyGuiPanel__kly_type);
        KlyGuiRect clip = panel ? (KlyGuiRect){ 0, 0, panel->width, panel->height } : (KlyGuiRect){ 0, 0, ctx->vw, ctx->vh };
        positions_rec(ctx, n, 0, 0, clip, panel ? panel->surface : 0, true);
    }
}
