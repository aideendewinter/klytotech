/* kgui — incremental flexbox layout and the absolute-position pass.
 *
 * Laying out a node with (avail, fixed, perform) yields its border-box size.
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
 * are relative to the parent, so moving a parent never touches its subtree.
 * Nothing here recurses (see "the layout machine"), so tree depth is bounded
 * by memory, not by the C stack. */
#include "kgui_internal.h"

typedef struct Size {
    float w, h;
} Size;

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

/* ---- the layout machine ----
 *
 * A node's layout asks for its children's sizes, and theirs, as deep as the
 * tree goes. Doing that by recursion would put a few hundred bytes of C
 * stack per level and overflow on deep trees, so each node in progress is a
 * frame on ctx->layout_frames holding what the recursive version kept in
 * locals: a phase to resume at and the state of its flex algorithm. A frame
 * that needs a child's size records the request and yields; the driver
 * pushes the child frame, runs it to completion and hands its size back in
 * `ret`. Flex items, line starts and line cross sizes live on shared scratch
 * stacks: a child always finishes (and truncates its part) before its parent
 * pushes more. */

enum {
    PH_START,
    PH_BASIS,    /* collecting items; waiting on a content-size measure */
    PH_CROSS,    /* cross sizes per item */
    PH_PLACE,    /* positioning items (perform) */
    PH_ABSOLUTE, /* absolutely positioned children (perform) */
};

typedef struct LayoutCall {
    uint32_t node;
    float aw, ah, fw, fh;
    bool perform;
} LayoutCall;

struct LayoutFrame {
    uint32_t node;
    float aw, ah, fw, fh;
    bool perform;
    uint8_t phase;
    bool waiting; /* the current step's child call has returned into ret */
    Size ret;     /* the last child call's result */
    Size result;  /* this frame's result, once done */
    float pad[4];
    /* flex state */
    int mx, cx;
    float own[2], avail[2], padd[2], inner_def[2], inner_avail[2], child_avail[2];
    bool scroll_main, scroll_cross, wrap, rev;
    float gap;
    uint32_t base, end, count, lines;
    uint32_t starts_base, cross_base; /* into ctx->flex_starts / flex_line_cross */
    uint32_t cur;                     /* child node (basis, absolute) or item index */
    uint32_t line;
    float lc, cross_total, cross_pos, pos, between, extent[2];
    float pend_main_pos, pend_cpos, pend_cs; /* placement of the item being performed */
    FlexItem pending;                        /* item waiting for its content size */
};

static uint32_t start_at(KlyGuiCtx *ctx, const LayoutFrame *f, uint32_t l) {
    return ctx->flex_starts.data[f->starts_base + l];
}

static void abs_inputs(const NodeRt *c, float pw, float ph, float *ow, float *oh) {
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
    *ow = w;
    *oh = h;
}

static void abs_place(NodeRt *c, float pw, float ph, Size sz) {
    const KlyGuiStyle *s = &c->cs;
    float m[4];
    margins(s, m);
    float l = gui_resolve_len(s->left, pw), r = gui_resolve_len(s->right, pw);
    float t = gui_resolve_len(s->top, ph), b = gui_resolve_len(s->bottom, ph);
    c->x = !isnan(l) ? l + m[0] : !isnan(r) ? pw - r - m[2] - sz.w : (pw - sz.w) * s->anchor_x;
    c->y = !isnan(t) ? t + m[1] : !isnan(b) ? ph - b - m[3] - sz.h : (ph - sz.h) * s->anchor_y;
}

static bool cache_hit(const LayoutCache *c, float aw, float ah, float fw, float fh) {
    return c->valid && gui_feq(c->aw, aw) && gui_feq(c->ah, ah) && gui_feq(c->fw, fw) && gui_feq(c->fh, fh);
}

static void flex_init(KlyGuiCtx *ctx, LayoutFrame *f, const NodeRt *n, float own_w, float own_h) {
    const KlyGuiStyle *s = &n->cs;
    f->mx = is_row(s->direction) ? 0 : 1;
    f->cx = 1 - f->mx;
    int mx = f->mx, cx = f->cx;
    f->own[0] = own_w;
    f->own[1] = own_h;
    f->avail[0] = f->aw;
    f->avail[1] = f->ah;
    f->padd[0] = f->pad[0] + f->pad[2];
    f->padd[1] = f->pad[1] + f->pad[3];
    f->scroll_main = (s->overflow == KLY_GUI_SCROLL_Y && mx == 1) || (s->overflow == KLY_GUI_SCROLL_X && mx == 0);
    f->scroll_cross = (s->overflow == KLY_GUI_SCROLL_Y && cx == 1) || (s->overflow == KLY_GUI_SCROLL_X && cx == 0);
    for (int a = 0; a < 2; ++a) {
        f->inner_def[a] = isnan(f->own[a]) ? NAN : fmaxf(0, f->own[a] - f->padd[a]);
        f->inner_avail[a] = !isnan(f->inner_def[a]) ? f->inner_def[a]
                            : isnan(f->avail[a])    ? NAN
                                                    : fmaxf(0, f->avail[a] - f->padd[a]);
        f->child_avail[a] = f->inner_avail[a];
    }
    if (f->scroll_main) f->child_avail[mx] = NAN;
    if (f->scroll_cross) f->child_avail[cx] = NAN;
    f->wrap = s->wrap == KLY_GUI_WRAP;
    f->gap = s->gap;
    f->base = ctx->flex_items.len;
    f->starts_base = ctx->flex_starts.len;
    f->cross_base = ctx->flex_line_cross.len;
    f->cur = n->first;
}

/* Builds the item for child c up to its basis; false when the basis needs
 * a content measure (f->pending holds the item). */
static bool item_begin(LayoutFrame *f, const NodeRt *n, const NodeRt *c, LayoutCall *call) {
    const KlyGuiStyle *s = &n->cs;
    int mx = f->mx, cx = f->cx;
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
    float cross_fixed = it.stretch && !f->wrap && !isnan(f->inner_def[cx]) && !f->scroll_cross
                            ? fmaxf(0, f->inner_def[cx] - it.mc0 - it.mc1)
                            : NAN;
    if (!isnan(cross_fixed)) cross_fixed = clamp_axis(&c->cs, cx, cross_fixed, f->inner_avail[cx]);
    it.cross = cross_fixed;
    float basis = gui_resolve_len(c->cs.basis, f->inner_avail[mx]);
    if (isnan(basis)) basis = gui_resolve_len(size_len(&c->cs, mx), f->inner_avail[mx]);
    it.basis = basis;
    f->pending = it;
    if (!isnan(basis)) return true;
    /* Content size; nested layouts use the item stack above ours. */
    float fx[2];
    fx[mx] = NAN;
    fx[cx] = cross_fixed;
    *call = (LayoutCall){ it.node, f->child_avail[0], f->child_avail[1], fx[0], fx[1], false };
    return false;
}

static void item_end(KlyGuiCtx *ctx, LayoutFrame *f, const NodeRt *c) {
    FlexItem it = f->pending;
    it.min_main = min_of(&c->cs, f->mx, f->inner_avail[f->mx]);
    it.max_main = max_of(&c->cs, f->mx, f->inner_avail[f->mx]);
    it.hyp = fmaxf(it.min_main, fminf(it.basis, it.max_main));
    kly_vec_push(&ctx->flex_items, it);
}

/* Steps 2 and 3: lines, own main size, flexible lengths. */
static void flex_lines(KlyGuiCtx *ctx, LayoutFrame *f, const NodeRt *n) {
    const KlyGuiStyle *s = &n->cs;
    int mx = f->mx;
    f->end = ctx->flex_items.len;
    f->count = f->end - f->base;
    float limit = f->wrap ? (!isnan(f->inner_def[mx]) ? f->inner_def[mx] : f->child_avail[mx]) : NAN;
    kly_vec_push(&ctx->flex_starts, f->base);
    float line_main = 0, max_line = 0;
    for (uint32_t i = f->base; i < f->end; ++i) {
        FlexItem *it = item(ctx, i);
        float sz = it->hyp + it->mm0 + it->mm1;
        bool first_in_line = i == kly_vec_last(&ctx->flex_starts);
        if (!first_in_line && !isnan(limit) && line_main + f->gap + sz > limit + 0.001f) {
            max_line = fmaxf(max_line, line_main);
            kly_vec_push(&ctx->flex_starts, i);
            line_main = sz;
        } else {
            line_main += (first_in_line ? 0 : f->gap) + sz;
        }
    }
    max_line = fmaxf(max_line, line_main);
    f->lines = ctx->flex_starts.len - f->starts_base;
    kly_vec_push(&ctx->flex_starts, f->end);
    if (isnan(f->own[mx])) {
        float content = f->count ? max_line : 0;
        f->own[mx] = clamp_axis(s, mx, content + f->padd[mx], f->avail[mx]);
        f->inner_def[mx] = fmaxf(0, f->own[mx] - f->padd[mx]);
    }
    for (uint32_t l = 0; l < f->lines; ++l)
        resolve_flex(ctx, start_at(ctx, f, l), start_at(ctx, f, l + 1), f->inner_def[mx], f->gap, f->scroll_main);
}

/* Line l's leading space and spacing for justify. */
static void line_justify(KlyGuiCtx *ctx, LayoutFrame *f, const NodeRt *n) {
    uint32_t a = start_at(ctx, f, f->line), b = start_at(ctx, f, f->line + 1), k = b - a;
    float used = f->gap * (float)(k ? k - 1 : 0);
    for (uint32_t i = a; i < b; ++i) used += item(ctx, i)->target + item(ctx, i)->mm0 + item(ctx, i)->mm1;
    float free = f->inner_def[f->mx] - used, lead = 0, between = 0;
    switch (n->cs.justify) {
    case KLY_GUI_JUSTIFY_END: lead = free; break;
    case KLY_GUI_JUSTIFY_CENTER: lead = free / 2; break;
    case KLY_GUI_JUSTIFY_SPACE_BETWEEN: between = k > 1 && free > 0 ? free / (float)(k - 1) : 0; break;
    case KLY_GUI_JUSTIFY_SPACE_AROUND:
        if (free > 0 && k) {
            between = free / (float)k;
            lead = between / 2;
        }
        break;
    case KLY_GUI_JUSTIFY_SPACE_EVENLY:
        if (free > 0) {
            between = free / (float)(k + 1);
            lead = between;
        }
        break;
    default: break;
    }
    f->pos = f->pad[f->mx] + lead;
    f->between = between;
    f->lc = ctx->flex_line_cross.data[f->cross_base + f->line];
    f->cur = a;
}

/* Runs frame f until it needs a child's size (returns false with *call
 * set) or finishes (returns true with f->result set). */
static bool layout_step(KlyGuiCtx *ctx, LayoutFrame *f, LayoutCall *call) {
    NodeRt *n = gui_at(ctx, f->node);
    int mx = f->mx, cx = f->cx;
    Size r;
    switch (f->phase) {
    case PH_START: break;
    case PH_BASIS: goto basis_ret;
    case PH_CROSS: goto cross_ret;
    case PH_PLACE: goto place_ret;
    case PH_ABSOLUTE: goto absolute_ret;
    default: KLY_ASSERT(false); break;
    }

    if (cache_hit(&n->perform, f->aw, f->ah, f->fw, f->fh)) {
        ctx->stats.layout_cached++;
        f->result = (Size){ n->perform.w, n->perform.h };
        return true;
    }
    if (!f->perform)
        for (int i = 0; i < MEASURE_SLOTS; ++i)
            if (cache_hit(&n->measure[i], f->aw, f->ah, f->fw, f->fh)) {
                ctx->stats.layout_cached++;
                f->result = (Size){ n->measure[i].w, n->measure[i].h };
                return true;
            }
    {
        const KlyGuiStyle *s = &n->cs;
        paddings(ctx, n, f->pad);
        float w = f->fw, h = f->fh;
        if (isnan(w)) {
            w = gui_resolve_len(s->width, f->aw);
            if (!isnan(w)) w = clamp_axis(s, 0, w, f->aw);
        }
        if (isnan(h)) {
            h = gui_resolve_len(s->height, f->ah);
            if (!isnan(h)) h = clamp_axis(s, 1, h, f->ah);
        }
        if (!is_container(n->kind)) {
            r = measure_leaf(ctx, n, w, h, f->aw, f->ah, f->pad, f->perform);
            goto finish;
        }
        flex_init(ctx, f, n, w, h);
        mx = f->mx;
        cx = f->cx;
    }

    /* 1. Items and their hypothetical main sizes. */
    f->phase = PH_BASIS;
    for (NodeRt *c = gui_at(ctx, f->cur); c; c = gui_at(ctx, f->cur)) {
        if ((c->flags & KLY_GUI_HIDDEN) || c->cs.position == KLY_GUI_ABSOLUTE) {
            f->cur = c->next;
            continue;
        }
        if (!item_begin(f, n, c, call)) return false;
        goto basis_have;
    basis_ret:
        c = gui_at(ctx, f->cur);
        f->pending.basis = mx ? f->ret.h : f->ret.w;
    basis_have:
        item_end(ctx, f, c);
        f->cur = c->next;
    }

    /* 2-3. Lines and flexible lengths. */
    flex_lines(ctx, f, n);

    /* 4. Cross sizes. */
    f->phase = PH_CROSS;
    f->cross_total = 0;
    for (f->line = 0; f->line < f->lines; ++f->line) {
        f->lc = 0;
        for (f->cur = start_at(ctx, f, f->line); f->cur < start_at(ctx, f, f->line + 1); ++f->cur) {
            {
                FlexItem *it = item(ctx, f->cur);
                float fx[2];
                fx[mx] = it->target;
                fx[cx] = it->cross; /* stretched size when already known, else NAN */
                *call = (LayoutCall){ it->node, f->child_avail[0], f->child_avail[1], fx[0], fx[1], false };
                return false;
            }
        cross_ret: {
            FlexItem *it = item(ctx, f->cur); /* the stack may have grown */
            if (isnan(it->cross)) it->cross = cx ? f->ret.h : f->ret.w;
            f->lc = fmaxf(f->lc, it->cross + it->mc0 + it->mc1);
        }
        }
        kly_vec_push(&ctx->flex_line_cross, f->lc);
        f->cross_total += f->lc + (f->line ? f->gap : 0);
    }
    if (isnan(f->own[cx])) {
        f->own[cx] = clamp_axis(&n->cs, cx, (f->count ? f->cross_total : 0) + f->padd[cx], f->avail[cx]);
        f->inner_def[cx] = fmaxf(0, f->own[cx] - f->padd[cx]);
    }
    if (f->lines == 1 && !f->wrap && !f->scroll_cross) ctx->flex_line_cross.data[f->cross_base] = f->inner_def[cx];

    /* 5. Positions. */
    if (f->perform) {
        f->phase = PH_PLACE;
        f->rev = is_reverse(n->cs.direction);
        f->cross_pos = f->pad[cx];
        f->extent[0] = f->extent[1] = 0;
        for (f->line = 0; f->line < f->lines; ++f->line) {
            line_justify(ctx, f, n);
            for (; f->cur < start_at(ctx, f, f->line + 1); ++f->cur) {
                {
                    FlexItem it = *item(ctx, f->cur);
                    NodeRt *c = gui_at(ctx, it.node);
                    f->pend_main_pos = f->pos + it.mm0;
                    f->pos += it.mm0 + it.target + it.mm1 + f->gap + f->between;
                    float cs = it.cross;
                    if (it.stretch)
                        cs = clamp_axis(&c->cs, cx, fmaxf(0, f->lc - it.mc0 - it.mc1), f->inner_avail[cx]);
                    float cpos;
                    switch (it.align) {
                    case KLY_GUI_ALIGN_END: cpos = f->lc - cs - it.mc1; break;
                    case KLY_GUI_ALIGN_CENTER: cpos = it.mc0 + (f->lc - cs - it.mc0 - it.mc1) / 2; break;
                    default: cpos = it.mc0; break;
                    }
                    f->pend_cs = cs;
                    f->pend_cpos = cpos;
                    float fx[2];
                    fx[mx] = it.target;
                    fx[cx] = cs;
                    *call = (LayoutCall){ it.node, f->child_avail[0], f->child_avail[1], fx[0], fx[1], true };
                    return false;
                }
            place_ret: {
                FlexItem it = *item(ctx, f->cur);
                NodeRt *c = gui_at(ctx, it.node);
                float main_pos = f->pend_main_pos;
                if (f->rev) main_pos = f->own[mx] - main_pos - it.target;
                float p[2];
                p[mx] = main_pos;
                p[cx] = f->cross_pos + f->pend_cpos;
                c->x = p[0];
                c->y = p[1];
                f->extent[mx] =
                    fmaxf(f->extent[mx], (f->rev ? f->own[mx] - main_pos : main_pos + it.target) + it.mm1);
                f->extent[cx] = fmaxf(f->extent[cx], p[cx] + f->pend_cs + it.mc1);
            }
            }
            f->cross_pos += f->lc + f->gap;
        }
        n->content_w = fmaxf(f->own[0], f->extent[0] + f->pad[2]);
        n->content_h = fmaxf(f->own[1], f->extent[1] + f->pad[3]);

        f->phase = PH_ABSOLUTE;
        for (f->cur = n->first; f->cur; f->cur = gui_at(ctx, f->cur)->next) {
            {
                NodeRt *c = gui_at(ctx, f->cur);
                if ((c->flags & KLY_GUI_HIDDEN) || c->cs.position != KLY_GUI_ABSOLUTE) continue;
                float w, h;
                abs_inputs(c, f->own[0], f->own[1], &w, &h);
                *call = (LayoutCall){ f->cur, f->own[0], f->own[1], w, h, true };
                return false;
            }
        absolute_ret:
            abs_place(gui_at(ctx, f->cur), f->own[0], f->own[1], f->ret);
        }
    }
    ctx->flex_starts.len = f->starts_base;
    ctx->flex_line_cross.len = f->cross_base;
    ctx->flex_items.len = f->base;
    r = (Size){ f->own[0], f->own[1] };

finish: {
    LayoutCache entry = { f->aw, f->ah, f->fw, f->fh, r.w, r.h, true };
    ctx->stats.layout_computed++;
    if (f->perform) {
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
    f->result = r;
    return true;
}
}

/* Lays out n (and whatever of its subtree the inputs require) without
 * recursing: the frames live on the heap. */
static Size layout_run(KlyGuiCtx *ctx, NodeRt *n, float aw, float ah, float fw, float fh, bool perform) {
    uint32_t bottom = ctx->layout_frames.len;
    LayoutCall call = { kly_entity_index(n->e), aw, ah, fw, fh, perform };
    Size result = { 0, 0 };
    for (;;) {
        kly_vec_push(&ctx->layout_frames, (LayoutFrame){ .node = call.node, .aw = call.aw, .ah = call.ah,
                                                         .fw = call.fw, .fh = call.fh, .perform = call.perform });
        for (;;) {
            LayoutFrame *f = &kly_vec_last(&ctx->layout_frames);
            if (!layout_step(ctx, f, &call)) break; /* push the child */
            result = f->result;
            ctx->layout_frames.len--;
            if (ctx->layout_frames.len == bottom) return result;
            kly_vec_last(&ctx->layout_frames).ret = result;
        }
    }
}

static void layout_root(KlyGuiCtx *ctx, NodeRt *n) {
    if (n->flags & KLY_GUI_HIDDEN) return;
    const KlyGuiPanel *panel = kly_get_id(ctx->ecs, n->e, KlyGuiPanel__kly_type);
    ctx->layout_surface = panel ? panel->surface : 0;
    if (panel) {
        layout_run(ctx, n, panel->width, panel->height, panel->width, panel->height, true);
        n->x = n->y = 0;
    } else if (n->cs.position == KLY_GUI_ABSOLUTE) {
        float w, h;
        abs_inputs(n, ctx->vw, ctx->vh, &w, &h);
        Size sz = layout_run(ctx, n, ctx->vw, ctx->vh, w, h, true);
        abs_place(n, ctx->vw, ctx->vh, sz);
    } else {
        layout_run(ctx, n, ctx->vw, ctx->vh, ctx->vw, ctx->vh, true);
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

/* Preorder over the tree: a node's inputs come from its parent, which is
 * always placed first. Scroll offsets are stored on the parent so the
 * children don't look them up again. */
static void position_node(KlyGuiCtx *ctx, NodeRt *n, const NodeRt *parent, KlyGuiRect root_clip, uint32_t root_surface) {
    float px = 0, py = 0;
    KlyGuiRect clip = root_clip;
    uint32_t surface = root_surface;
    bool visible = true;
    if (parent) {
        px = parent->ax - parent->scroll_x;
        py = parent->ay - parent->scroll_y;
        clip = parent->clip;
        if (parent->cs.overflow != KLY_GUI_VISIBLE)
            clip = rect_intersect(clip, (KlyGuiRect){ parent->ax, parent->ay, parent->w, parent->h });
        surface = parent->surface;
        visible = parent->visible;
    }
    n->ax = px + n->x;
    n->ay = py + n->y;
    n->clip = clip;
    n->surface = surface;
    n->visible = visible && !(n->flags & KLY_GUI_HIDDEN);
    n->scroll_x = n->scroll_y = 0;
    if (n->cs.overflow == KLY_GUI_SCROLL_X || n->cs.overflow == KLY_GUI_SCROLL_Y) {
        KlyGuiScroll *sc = kly_get_mut_id(ctx->ecs, n->e, KlyGuiScroll__kly_type);
        if (sc) {
            float mx = fmaxf(0, n->content_w - n->w), my = fmaxf(0, n->content_h - n->h);
            float cx = KLY_CLAMP(sc->x, 0, mx), cy = KLY_CLAMP(sc->y, 0, my);
            if (cx != sc->x || cy != sc->y) {
                sc->x = cx;
                sc->y = cy;
            }
            n->scroll_x = cx;
            n->scroll_y = cy;
        }
    }
}

void gui_positions_update(KlyGuiCtx *ctx) {
    if (!ctx->positions_dirty) return;
    ctx->positions_dirty = false;
    for (uint32_t i = 0; i < ctx->roots.len; ++i) {
        NodeRt *r = gui_rt(ctx, ctx->roots.data[i]);
        const KlyGuiPanel *panel = kly_get_id(ctx->ecs, r->e, KlyGuiPanel__kly_type);
        KlyGuiRect clip = panel ? (KlyGuiRect){ 0, 0, panel->width, panel->height } : (KlyGuiRect){ 0, 0, ctx->vw, ctx->vh };
        uint32_t surface = panel ? panel->surface : 0;
        for (NodeRt *n = r; n; n = gui_walk_next(ctx, r, n, true))
            position_node(ctx, n, n == r ? NULL : gui_at(ctx, n->parent), clip, surface);
    }
}
