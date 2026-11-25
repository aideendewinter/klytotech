/* kgui — backend-neutral draw list: quads in painter's order merged into
 * batches by (surface, texture, clip). Solid quads join any batch. */
#include "kgui_internal.h"

void gui_draw_list_free(KlyGuiDrawList *dl) {
    kly_vec_free(&dl->quads);
    kly_vec_free(&dl->batches);
    kly_vec_free(&dl->runs);
    kly_sb_free(&dl->text);
}

static bool rect_eq(KlyGuiRect a, KlyGuiRect b) { return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h; }

void kly_gui_draw_quad(KlyGuiDrawList *dl, const KlyGuiQuad *q, uint32_t texture) {
    const KlyGuiRect c = dl->cur_clip;
    if (q->x1 <= c.x || q->y1 <= c.y || q->x0 >= c.x + c.w || q->y0 >= c.y + c.h) return; /* culled */
    if ((q->color & 0xFF) == 0 && (q->border <= 0 || (q->border_color & 0xFF) == 0)) return; /* invisible */
    KlyGuiBatch *b = dl->batches.len ? &kly_vec_last(&dl->batches) : NULL;
    bool solid = (q->flags & KLY_GUI_QUAD_SOLID) != 0;
    if (!b || b->surface != dl->cur_surface || !rect_eq(b->clip, c) ||
        (!solid && b->texture && b->texture != texture)) {
        KlyGuiBatch nb = { dl->cur_surface, solid ? 0 : texture, c, dl->quads.len, 0 };
        kly_vec_push(&dl->batches, nb);
        b = &kly_vec_last(&dl->batches);
    } else if (!solid && !b->texture) {
        b->texture = texture;
    }
    kly_vec_push(&dl->quads, *q);
    b->count++;
}

static uint32_t with_alpha(uint32_t rgba, float opacity) {
    float a = (float)(rgba & 0xFF) * KLY_CLAMP(opacity, 0.0f, 1.0f);
    return (rgba & 0xFFFFFF00u) | (uint32_t)lroundf(a);
}

static void draw_glyph(KlyGuiCtx *ctx, KlyGuiDrawList *dl, const TextLayout *t, const KlyGuiGlyph *g, float pen,
                       float base, uint32_t color) {
    KlyGuiGlyphImage im;
    if (!ctx->fonts.glyph(ctx->fonts.user, t->font, t->size, g->glyph, &im)) return;
    float gx = pen + g->x_offset + im.x, gy = base + g->y_offset + im.y;
    KlyGuiQuad q = { gx, gy, gx + im.w, gy + im.h, im.u0, im.v0, im.u1, im.v1, color, 0, 0, 0, KLY_GUI_QUAD_GLYPH };
    kly_gui_draw_quad(dl, &q, im.texture);
}

/* A line whose glyphs are not all at the paragraph level, in visual order
 * (gui_line_visual), drawn left to right from left. Returns the left edge
 * used. */
static float draw_line_bidi(KlyGuiCtx *ctx, KlyGuiDrawList *dl, const TextLayout *t, const TextLine *ln, float left,
                            float base, uint32_t color) {
    uint32_t cnt = ln->count;
    const KlyGuiGlyph *gs = t->glyphs.data + ln->first;
    uint32_t *ord = (uint32_t *)kly_alloc(sizeof(uint32_t) * (cnt ? cnt : 1));
    float pen = left + gui_line_visual(t, ln, ord, NULL);
    float start = pen;
    for (uint32_t k = 0; k < cnt; ++k) {
        draw_glyph(ctx, dl, t, &gs[ord[k]], pen, base, color);
        pen += gs[ord[k]].advance;
    }
    kly_free(ord);
    return start;
}

static bool line_mixed(const TextLayout *t, const TextLine *ln) {
    uint8_t para = t->rtl ? 1 : 0;
    for (uint32_t i = ln->first; i < ln->first + ln->count; ++i)
        if (t->glyphs.data[i].level != para) return true;
    return false;
}

static void draw_glyphs(KlyGuiCtx *ctx, KlyGuiDrawList *dl, NodeRt *n, const TextLayout *t, float x0, float y0, float cw,
                        uint32_t color) {
    float lh = t->line_height;
    for (uint32_t li = 0; li < t->lines.len; ++li) {
        const TextLine *ln = &t->lines.data[li];
        float base = y0 + (float)li * lh + (lh - (t->ascent + t->descent)) / 2 + t->ascent;
        float off = gui_line_offset(n->cs.text_align, t->rtl, cw, ln->width);
        float pen = x0 + off + (t->rtl ? ln->width : 0);
        KlyGuiTextRun run = { .node = n->e, .font = t->font, .size = t->size, .x = pen, .y = base, .color = color,
                              .first_quad = dl->quads.len, .rtl = t->rtl };
        uint32_t b0 = ln->count ? t->glyphs.data[ln->first].cluster : 0;
        uint32_t b1 = ln->first + ln->count < t->glyphs.len ? t->glyphs.data[ln->first + ln->count].cluster
                                                             : (uint32_t)strlen(t->source);
        if (line_mixed(t, ln)) {
            run.x = draw_line_bidi(ctx, dl, t, ln, x0 + off, base, color);
        } else {
            for (uint32_t gi = ln->first; gi < ln->first + ln->count; ++gi) {
                const KlyGuiGlyph *g = &t->glyphs.data[gi];
                if (t->rtl) pen -= g->advance;
                draw_glyph(ctx, dl, t, g, pen, base, color);
                if (!t->rtl) pen += g->advance;
            }
        }
        run.quad_count = dl->quads.len - run.first_quad;
        run.text_offset = (uint32_t)dl->text.len;
        if (b1 > b0) kly_sb_append(&dl->text, (KlyStr){ t->source + b0, b1 - b0 });
        run.text_len = (uint32_t)dl->text.len - run.text_offset;
        kly_vec_push(&dl->runs, run);
    }
}

/* x of a byte offset on the first line (edits are single-line), bidi-aware. */
static float caret_x(const NodeRt *n, const TextLayout *t, float x0, float cw, uint32_t byte) {
    float lw = t->lines.len ? t->lines.data[0].width : 0;
    return x0 + gui_line_offset(n->cs.text_align, t->rtl, cw, lw) + gui_caret_x(t, byte);
}

static void draw_edit(KlyGuiCtx *ctx, KlyGuiDrawList *dl, NodeRt *n, float x0, float y0, float cw, float ch,
                      float op) {
    const KlyGuiEdit *ed = kly_get_id(ctx->ecs, n->e, KlyGuiEdit__kly_type);
    const char *text = ed && ed->text ? ed->text : "";
    bool focused = ctx->focus == kly_entity_index(n->e);
    uint32_t cursor = ed ? KLY_MIN(ed->cursor, (uint32_t)strlen(text)) : 0;
    const char *comp = focused ? kly_sb_cstr(&ctx->composition) : "";
    uint32_t comp_len = (uint32_t)strlen(comp);
    /* The IME pre-edit text shows at the cursor, underlined. */
    KlyStrBuf shown = { 0 };
    kly_sb_append(&shown, (KlyStr){ text, cursor });
    kly_sb_append_c(&shown, comp);
    kly_sb_append_c(&shown, text + cursor);
    gui_text_layout(ctx, n, kly_sb_cstr(&shown), NAN, true, NULL, NULL);
    kly_sb_free(&shown);
    uint32_t color = with_alpha(n->vis.color, op);
    /* Selection behind the text: one quad per visually contiguous span (a
     * logical range crossing direction runs can show as several). */
    uint32_t sel0, sel1;
    if (!comp_len && kly_gui_edit_selection(ctx, n->e, &sel0, &sel1)) {
        float spans[2 * 8];
        float lw = n->text->lines.len ? n->text->lines.data[0].width : 0;
        float left = x0 + gui_line_offset(n->cs.text_align, n->text->rtl, cw, lw);
        uint32_t k = gui_selection_spans(n->text, sel0, sel1, spans, 8);
        uint32_t hl = with_alpha((n->vis.accent & 0xFFFFFF00u) | 0x60u, op);
        for (uint32_t i = 0; i < k; ++i) {
            KlyGuiQuad q = { left + spans[2 * i], y0, left + spans[2 * i + 1], y0 + ch, 0, 0, 0, 0, hl, 0, 0, 0,
                             KLY_GUI_QUAD_SOLID };
            kly_gui_draw_quad(dl, &q, 0);
        }
    }
    draw_glyphs(ctx, dl, n, n->text, x0, y0, cw, color);
    float cx = caret_x(n, n->text, x0, cw, cursor + comp_len);
    if (comp_len) {
        float c0 = caret_x(n, n->text, x0, cw, cursor);
        KlyGuiQuad u = { fminf(c0, cx), y0 + ch - 2, fmaxf(c0, cx), y0 + ch - 1, 0, 0, 0, 0, color, 0, 0, 0, KLY_GUI_QUAD_SOLID };
        kly_gui_draw_quad(dl, &u, 0);
    }
    if (focused) {
        KlyGuiQuad c = { cx, y0, cx + 1, y0 + ch, 0, 0, 0, 0, color, 0, 0, 0, KLY_GUI_QUAD_SOLID };
        kly_gui_draw_quad(dl, &c, 0);
    }
}

static void draw_slider(KlyGuiCtx *ctx, KlyGuiDrawList *dl, NodeRt *n, float x0, float y0, float cw, float ch, float op) {
    const KlyGuiSlider *s = kly_get_id(ctx->ecs, n->e, KlyGuiSlider__kly_type);
    if (!s) return;
    float t = s->max != s->min ? KLY_CLAMP((s->value - s->min) / (s->max - s->min), 0.0f, 1.0f) : 0;
    float cy = y0 + ch / 2, tx = x0 + cw * t;
    uint32_t track = n->vis.border_color ? n->vis.border_color : 0xFFFFFF40u;
    uint32_t accent = with_alpha(n->vis.accent, op);
    KlyGuiQuad q = { x0, cy - 2, x0 + cw, cy + 2, 0, 0, 0, 0, with_alpha(track, op), 0, 2, 0, KLY_GUI_QUAD_SOLID };
    kly_gui_draw_quad(dl, &q, 0);
    q = (KlyGuiQuad){ x0, cy - 2, tx, cy + 2, 0, 0, 0, 0, accent, 0, 2, 0, KLY_GUI_QUAD_SOLID };
    kly_gui_draw_quad(dl, &q, 0);
    float r = KLY_MIN(ch / 2, 8.0f);
    q = (KlyGuiQuad){ tx - r, cy - r, tx + r, cy + r, 0, 0, 0, 0, with_alpha(n->vis.color, op), 0, r, 0, KLY_GUI_QUAD_SOLID };
    kly_gui_draw_quad(dl, &q, 0);
}

/* Draws n (opacity = its ancestors' product) and returns its own product
 * for the children; 0 skips the subtree. */
static float draw_node(KlyGuiCtx *ctx, KlyGuiDrawList *dl, NodeRt *n, float opacity) {
    if (!n->visible) return 0;
    float op = opacity * n->vis.opacity;
    if (op <= 0) return 0;
    dl->cur_surface = n->surface;
    dl->cur_clip = n->clip;
    const Visual *v = &n->vis;
    float x1 = n->ax + n->w, y1 = n->ay + n->h;
    if ((v->background & 0xFF) || (v->border_width > 0 && (v->border_color & 0xFF))) {
        KlyGuiQuad q = { n->ax, n->ay, x1, y1, 0, 0, 0, 0, with_alpha(v->background, op), with_alpha(v->border_color, op),
                         v->radius, v->border_width, KLY_GUI_QUAD_SOLID };
        kly_gui_draw_quad(dl, &q, 0);
    }
    const KlyGuiStyle *s = &n->cs;
    float cx = n->ax + s->padding_left, cy = n->ay + s->padding_top;
    float cw = n->w - s->padding_left - s->padding_right, ch = n->h - s->padding_top - s->padding_bottom;
    switch (n->kind) {
    case KLY_GUI_TEXT:
        if (n->text) draw_glyphs(ctx, dl, n, n->text, cx, cy, cw, with_alpha(v->color, op));
        break;
    case KLY_GUI_IMAGE: {
        const KlyGuiImage *im = kly_get_id(ctx->ecs, n->e, KlyGuiImage__kly_type);
        if (im) {
            KlyGuiQuad q = { cx, cy, cx + cw, cy + ch, im->u0, im->v0, im->u1, im->v1, with_alpha(v->tint, op), 0, v->radius,
                             0, KLY_GUI_QUAD_TEXTURED };
            kly_gui_draw_quad(dl, &q, im->texture);
        }
        break;
    }
    case KLY_GUI_SLIDER: draw_slider(ctx, dl, n, cx, cy, cw, ch, op); break;
    case KLY_GUI_EDIT: draw_edit(ctx, dl, n, cx, cy, cw, ch, op); break;
    case KLY_GUI_CUSTOM: {
        const KlyGuiCustom *cu = kly_get_id(ctx->ecs, n->e, KlyGuiCustom__kly_type);
        const char *type = cu && cu->type ? gui_intern_find(ctx, kly_str(cu->type)) : NULL;
        for (uint32_t i = 0; type && i < ctx->customs.len; ++i)
            if (ctx->customs.data[i].name == type && ctx->customs.data[i].type.draw)
                ctx->customs.data[i].type.draw(ctx->customs.data[i].type.user, ctx, n->e, (KlyGuiRect){ cx, cy, cw, ch }, dl);
        break;
    }
    default: break;
    }
    return op;
}

/* Preorder (children paint over their parent, later siblings over earlier
 * ones). The opacity product is carried on a stack: one entry per open
 * ancestor, popped as the walk climbs back out. */
static void draw_tree(KlyGuiCtx *ctx, KlyGuiDrawList *dl, NodeRt *root) {
    FloatVec *ops = &ctx->draw_ops;
    ops->len = 0;
    NodeRt *n = root;
    float parent_op = 1.0f;
    while (n) {
        float op = draw_node(ctx, dl, n, parent_op);
        if (op > 0 && n->first) {
            kly_vec_push(ops, parent_op);
            parent_op = op;
            n = gui_at(ctx, n->first);
            continue;
        }
        /* Climb to the next sibling, closing finished ancestors. */
        while (n != root && !n->next) {
            n = gui_at(ctx, n->parent);
            parent_op = kly_vec_pop(ops);
        }
        n = n == root ? NULL : gui_at(ctx, n->next);
    }
}

const KlyGuiDrawList *kly_gui_draw(KlyGuiCtx *ctx) {
    KlyGuiDrawList *dl = &ctx->dl;
    kly_vec_clear(&dl->quads);
    kly_vec_clear(&dl->batches);
    kly_vec_clear(&dl->runs);
    kly_sb_clear(&dl->text);
    gui_positions_update(ctx);
    /* Screen first, then panels: each surface's batches stay contiguous. */
    for (int pass = 0; pass < 2; ++pass)
        for (uint32_t i = 0; i < ctx->roots.len; ++i) {
            NodeRt *r = gui_rt(ctx, ctx->roots.data[i]);
            if ((r->surface == 0) == (pass == 0)) draw_tree(ctx, dl, r);
        }
    return dl;
}
