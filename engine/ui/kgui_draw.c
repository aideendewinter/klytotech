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

/* Horizontal start of a line inside a content box of width cw. */
static float line_offset(uint8_t align, bool rtl, float cw, float lw) {
    if (align == KLY_GUI_TEXT_START) align = rtl ? KLY_GUI_TEXT_RIGHT : KLY_GUI_TEXT_LEFT;
    else if (align == KLY_GUI_TEXT_END) align = rtl ? KLY_GUI_TEXT_LEFT : KLY_GUI_TEXT_RIGHT;
    switch (align) {
    case KLY_GUI_TEXT_RIGHT: return cw - lw;
    case KLY_GUI_TEXT_CENTER: return (cw - lw) / 2;
    default: return 0;
    }
}

static void draw_glyph(KlyGuiCtx *ctx, KlyGuiDrawList *dl, const TextLayout *t, const KlyGuiGlyph *g, float pen,
                       float base, uint32_t color) {
    KlyGuiGlyphImage im;
    if (!ctx->fonts.glyph(ctx->fonts.user, t->font, t->size, g->glyph, &im)) return;
    float gx = pen + g->x_offset + im.x, gy = base + g->y_offset + im.y;
    KlyGuiQuad q = { gx, gy, gx + im.w, gy + im.h, im.u0, im.v0, im.u1, im.v1, color, 0, 0, 0, KLY_GUI_QUAD_GLYPH };
    kly_gui_draw_quad(dl, &q, im.texture);
}

static bool is_space_glyph(const TextLayout *t, const KlyGuiGlyph *g) {
    char c = t->source[g->cluster];
    return c == ' ' || c == '\t';
}

/* A line whose glyphs are not all at the paragraph level, in visual order
 * (UAX #9 L1 for trailing whitespace, then L2), drawn left to right from
 * left. Returns the left edge used. */
static float draw_line_bidi(KlyGuiCtx *ctx, KlyGuiDrawList *dl, const TextLayout *t, const TextLine *ln, float left,
                            float base, uint32_t color) {
    uint32_t cnt = ln->count;
    const KlyGuiGlyph *gs = t->glyphs.data + ln->first;
    uint32_t *ord = (uint32_t *)kly_alloc(sizeof(uint32_t) * cnt);
    uint8_t *lv = (uint8_t *)kly_alloc(cnt);
    uint8_t para = t->rtl ? 1 : 0, maxl = 0, minodd = UINT8_MAX;
    for (uint32_t i = 0; i < cnt; ++i) lv[i] = gs[i].level;
    float trailing = 0;
    for (uint32_t i = cnt; i-- > 0 && is_space_glyph(t, &gs[i]);) {
        lv[i] = para;
        trailing += gs[i].advance;
    }
    for (uint32_t i = 0; i < cnt; ++i) {
        ord[i] = i;
        if (lv[i] > maxl) maxl = lv[i];
        if ((lv[i] & 1) && lv[i] < minodd) minodd = lv[i];
    }
    for (uint32_t lev = maxl; lev >= minodd && lev > 0; --lev)
        for (uint32_t k = 0; k < cnt;) {
            if (lv[ord[k]] < lev) { k++; continue; }
            uint32_t e = k;
            while (e < cnt && lv[ord[e]] >= lev) e++;
            for (uint32_t a = k, b = e - 1; a < b; ++a, --b) {
                uint32_t tmp = ord[a];
                ord[a] = ord[b];
                ord[b] = tmp;
            }
            k = e;
        }
    /* Trailing spaces sit at the paragraph's end: on the left in RTL. */
    float pen = t->rtl ? left - trailing : left;
    float start = pen;
    for (uint32_t k = 0; k < cnt; ++k) {
        draw_glyph(ctx, dl, t, &gs[ord[k]], pen, base, color);
        pen += gs[ord[k]].advance;
    }
    kly_free(ord);
    kly_free(lv);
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
        float off = line_offset(n->cs.text_align, t->rtl, cw, ln->width);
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

/* x of a byte offset on the first line (edits are single-line). */
static float caret_x(const NodeRt *n, const TextLayout *t, float x0, float cw, uint32_t byte) {
    const TextLine *ln = t->lines.len ? &t->lines.data[0] : NULL;
    float lw = ln ? ln->width : 0, pen = 0;
    for (uint32_t gi = 0; ln && gi < ln->count && t->glyphs.data[ln->first + gi].cluster < byte; ++gi)
        pen += t->glyphs.data[ln->first + gi].advance;
    float off = line_offset(n->cs.text_align, t->rtl, cw, lw);
    return t->rtl ? x0 + off + lw - pen : x0 + off + pen;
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

static void draw_rec(KlyGuiCtx *ctx, KlyGuiDrawList *dl, NodeRt *n, float opacity) {
    if (!n->visible) return;
    float op = opacity * n->vis.opacity;
    if (op <= 0) return;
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
    for (NodeRt *c = gui_at(ctx, n->first); c; c = gui_at(ctx, c->next)) draw_rec(ctx, dl, c, op);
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
            if ((r->surface == 0) == (pass == 0)) draw_rec(ctx, dl, r, 1.0f);
        }
    return dl;
}
