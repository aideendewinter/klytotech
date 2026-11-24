/* kgui — hit testing, pointers, focus, spatial navigation, text input and
 * world-space panel raycasts. Input is processed immediately against the
 * last layout; events queue up for kly_gui_poll in the order they happen. */
#include "kgui_internal.h"

#define DRAG_THRESHOLD 4.0f
#define WHEEL_STEP 40.0f

static bool point_in(float x, float y, float rx, float ry, float rw, float rh) {
    return x >= rx && y >= ry && x < rx + rw && y < ry + rh;
}

/* ---- hit testing ---- */

static NodeRt *hit_rec(KlyGuiCtx *ctx, NodeRt *n, float x, float y) {
    if (!n->visible) return NULL;
    bool inside = point_in(x, y, n->ax, n->ay, n->w, n->h);
    bool clip_ok = point_in(x, y, n->clip.x, n->clip.y, n->clip.w, n->clip.h);
    /* Children paint on top: test them last to first. Clipping containers
     * hide children outside themselves; non-clipping ones don't. */
    if (inside || n->cs.overflow == KLY_GUI_VISIBLE)
        for (NodeRt *c = gui_at(ctx, n->last); c; c = gui_at(ctx, c->prev)) {
            NodeRt *h = hit_rec(ctx, c, x, y);
            if (h) return h;
        }
    if (inside && clip_ok && !(n->flags & KLY_GUI_NO_HIT)) return n;
    return NULL;
}

static NodeRt *hit(KlyGuiCtx *ctx, uint32_t surface, float x, float y) {
    for (uint32_t i = ctx->roots.len; i-- > 0;) {
        NodeRt *r = gui_rt(ctx, ctx->roots.data[i]);
        if (r->surface != surface) continue;
        NodeRt *h = hit_rec(ctx, r, x, y);
        if (h) return h;
    }
    return NULL;
}

KlyEntity kly_gui_hit_test(KlyGuiCtx *ctx, uint32_t surface, float x, float y) {
    NodeRt *n = hit(ctx, surface, x, y);
    return n ? n->e : KLY_ENTITY_NULL;
}

/* The node that reacts to a press on n: n or its nearest interactive
 * ancestor (buttons, sliders, edits, focusables, action holders, list items). */
static NodeRt *interactive(KlyGuiCtx *ctx, NodeRt *n) {
    for (; n; n = gui_at(ctx, n->parent)) {
        if (n->state & KLY_GUI_STATE_DISABLED) return NULL;
        NodeRt *p = gui_at(ctx, n->parent);
        if (n->kind == KLY_GUI_BUTTON || n->kind == KLY_GUI_SLIDER || n->kind == KLY_GUI_EDIT ||
            (n->flags & (KLY_GUI_FOCUSABLE | KLY_GUI_TOGGLE)) || n->has_action || (p && p->kind == KLY_GUI_LIST))
            return n;
    }
    return NULL;
}

static NodeRt *scroll_ancestor(KlyGuiCtx *ctx, NodeRt *n) {
    for (; n; n = gui_at(ctx, n->parent))
        if (n->cs.overflow == KLY_GUI_SCROLL_X || n->cs.overflow == KLY_GUI_SCROLL_Y) return n;
    return NULL;
}

/* ---- hover ---- */

static void hover_chain(KlyGuiCtx *ctx, uint32_t idx, int delta) {
    for (NodeRt *n = gui_at(ctx, idx); n; n = gui_at(ctx, n->parent)) {
        n->hover_count = (uint8_t)(n->hover_count + delta);
        gui_set_state(ctx, n, KLY_GUI_STATE_HOVER, n->hover_count > 0);
    }
}

/* Whether p hovers node idx or one of its descendants. */
static bool hovers_within(const KlyGuiCtx *ctx, const Pointer *p, uint32_t idx) {
    for (NodeRt *a = gui_at(ctx, p->hover); a; a = gui_at(ctx, a->parent))
        if (kly_entity_index(a->e) == idx) return true;
    return false;
}

static void set_hover(KlyGuiCtx *ctx, Pointer *p, NodeRt *n) {
    uint32_t idx = n ? kly_entity_index(n->e) : NONE_IDX;
    if (p->hover == idx) return;
    hover_chain(ctx, p->hover, -1);
    p->hover = idx;
    hover_chain(ctx, idx, +1);
}

KlyEntity kly_gui_hovered(const KlyGuiCtx *ctx) {
    for (int i = 0; i < MAX_POINTERS; ++i)
        if (ctx->pointers[i].used && ctx->pointers[i].id == 0) {
            NodeRt *n = gui_at(ctx, ctx->pointers[i].hover);
            return n ? n->e : KLY_ENTITY_NULL;
        }
    return KLY_ENTITY_NULL;
}

/* ---- focus ---- */

KlyEntity kly_gui_focused(const KlyGuiCtx *ctx) {
    NodeRt *n = gui_at(ctx, ctx->focus);
    return n ? n->e : KLY_ENTITY_NULL;
}

static void set_focus(KlyGuiCtx *ctx, NodeRt *n) {
    uint32_t idx = n ? kly_entity_index(n->e) : NONE_IDX;
    if (idx == ctx->focus) return;
    NodeRt *old = gui_at(ctx, ctx->focus);
    if (old) {
        gui_set_state(ctx, old, KLY_GUI_STATE_FOCUS, false);
        gui_push_event(ctx, KLY_GUI_EV_BLUR, old->e, NULL, 0);
    }
    ctx->focus = idx;
    kly_sb_clear(&ctx->composition);
    if (n) {
        gui_set_state(ctx, n, KLY_GUI_STATE_FOCUS, true);
        gui_push_event(ctx, KLY_GUI_EV_FOCUS, n->e, NULL, 0);
        gui_scroll_into_view(ctx, n);
    }
}

void kly_gui_focus(KlyGuiCtx *ctx, KlyEntity node) {
    NodeRt *n = gui_rt(ctx, node);
    set_focus(ctx, n && gui_is_focusable(ctx, n) ? n : NULL);
}

void gui_scroll_into_view(KlyGuiCtx *ctx, NodeRt *n) {
    for (NodeRt *s = scroll_ancestor(ctx, gui_at(ctx, n->parent)); s; s = scroll_ancestor(ctx, gui_at(ctx, s->parent))) {
        KlyGuiScroll *sc = kly_get_mut_id(ctx->ecs, s->e, KlyGuiScroll__kly_type);
        if (!sc) continue;
        /* n's rect in s's content coordinates. */
        float x = n->ax - s->ax + sc->x, y = n->ay - s->ay + sc->y;
        float nx = sc->x, ny = sc->y;
        if (s->cs.overflow == KLY_GUI_SCROLL_Y) {
            if (y < ny) ny = y;
            else if (y + n->h > ny + s->h) ny = y + n->h - s->h;
        } else {
            if (x < nx) nx = x;
            else if (x + n->w > nx + s->w) nx = x + n->w - s->w;
        }
        if (nx != sc->x || ny != sc->y) {
            sc->x = nx;
            sc->y = ny;
            ctx->positions_dirty = true;
            gui_positions_update(ctx); /* keep rects current for the next query */
        }
    }
}

/* Tree order over every root on a surface; used for Tab and tie-breaks. */
typedef KlyVec(NodeRt *) NodeList;

static void collect_focusable(KlyGuiCtx *ctx, NodeRt *n, uint32_t surface, NodeList *out) {
    if (!n->visible) return;
    if (n->surface == surface && gui_is_focusable(ctx, n)) kly_vec_push(out, n);
    for (NodeRt *c = gui_at(ctx, n->first); c; c = gui_at(ctx, c->next)) collect_focusable(ctx, c, surface, out);
}

static void focusables(KlyGuiCtx *ctx, uint32_t surface, NodeList *out) {
    for (uint32_t i = 0; i < ctx->roots.len; ++i) collect_focusable(ctx, gui_rt(ctx, ctx->roots.data[i]), surface, out);
}

static void focus_step(KlyGuiCtx *ctx, int dir) {
    NodeRt *cur = gui_at(ctx, ctx->focus);
    NodeList list = { 0 };
    focusables(ctx, cur ? cur->surface : 0, &list);
    if (list.len) {
        uint32_t at = 0;
        bool found = false;
        for (uint32_t i = 0; i < list.len; ++i)
            if (list.data[i] == cur) {
                at = i;
                found = true;
            }
        uint32_t next = !found ? (dir > 0 ? 0 : list.len - 1) : (at + list.len + (uint32_t)(dir > 0 ? 1 : list.len - 1)) % list.len;
        set_focus(ctx, list.data[next]);
    }
    kly_vec_free(&list);
}

static float interval_gap(float a0, float a1, float b0, float b1) {
    if (b0 > a1) return b0 - a1;
    if (a0 > b1) return a0 - b1;
    return 0;
}

KlyEntity kly_gui_nav_target(KlyGuiCtx *ctx, KlyEntity from, KlyGuiNavDir dir) {
    NodeRt *cur = gui_rt(ctx, from);
    if (!cur) return KLY_ENTITY_NULL;
    const KlyGuiNav *nav = kly_get_id(ctx->ecs, from, KlyGuiNav__kly_type);
    if (nav) {
        KlyEntity t = dir == KLY_GUI_NAV_UP ? nav->up : dir == KLY_GUI_NAV_DOWN ? nav->down
                    : dir == KLY_GUI_NAV_LEFT ? nav->left : nav->right;
        NodeRt *tn = gui_rt(ctx, t);
        if (tn && gui_is_focusable(ctx, tn)) return t;
    }
    NodeList list = { 0 };
    focusables(ctx, cur->surface, &list);
    bool horiz = dir == KLY_GUI_NAV_LEFT || dir == KLY_GUI_NAV_RIGHT;
    float sign = (dir == KLY_GUI_NAV_RIGHT || dir == KLY_GUI_NAV_DOWN) ? 1.0f : -1.0f;
    float c0 = horiz ? cur->ax : cur->ay, c1 = c0 + (horiz ? cur->w : cur->h);
    float p0 = horiz ? cur->ay : cur->ax, p1 = p0 + (horiz ? cur->h : cur->w);
    float cc = (c0 + c1) / 2, pc = (p0 + p1) / 2;
    NodeRt *best = NULL;
    float best_score = INFINITY;
    for (uint32_t i = 0; i < list.len; ++i) {
        NodeRt *n = list.data[i];
        if (n == cur) continue;
        float n0 = horiz ? n->ax : n->ay, n1 = n0 + (horiz ? n->w : n->h);
        float q0 = horiz ? n->ay : n->ax, q1 = q0 + (horiz ? n->h : n->w);
        float nc = (n0 + n1) / 2, qc = (q0 + q1) / 2;
        if ((nc - cc) * sign <= 0) continue; /* centre must lie strictly ahead */
        float along = sign > 0 ? fmaxf(0, n0 - c1) : fmaxf(0, c0 - n1);
        float across = interval_gap(p0, p1, q0, q1);
        float score = along + 2 * across + 0.001f * fabsf(qc - pc);
        if (score < best_score) { /* strict: ties keep the earlier node in tree order */
            best_score = score;
            best = n;
        }
    }
    kly_vec_free(&list);
    return best ? best->e : KLY_ENTITY_NULL;
}

static void navigate(KlyGuiCtx *ctx, KlyGuiNavDir dir) {
    NodeRt *cur = gui_at(ctx, ctx->focus);
    if (!cur) {
        focus_step(ctx, 1);
        return;
    }
    NodeRt *t = gui_rt(ctx, kly_gui_nav_target(ctx, cur->e, dir));
    if (t) set_focus(ctx, t);
}

/* ---- activation ---- */

static void slider_set(KlyGuiCtx *ctx, NodeRt *n, float v) {
    float before = kly_gui_value(ctx, n->e);
    kly_gui_set_value(ctx, n->e, v);
    float after = kly_gui_value(ctx, n->e);
    if (after != before) {
        gui_push_event(ctx, KLY_GUI_EV_CHANGED, n->e, NULL, after);
        gui_setting_changed(ctx, n, after);
    }
}

static void slider_from_x(KlyGuiCtx *ctx, NodeRt *n, float x) {
    const KlyGuiSlider *s = kly_get_id(ctx->ecs, n->e, KlyGuiSlider__kly_type);
    if (!s) return;
    float x0 = n->ax + n->cs.padding_left, w = n->w - n->cs.padding_left - n->cs.padding_right;
    float t = w > 0 ? KLY_CLAMP((x - x0) / w, 0.0f, 1.0f) : 0;
    slider_set(ctx, n, s->min + (s->max - s->min) * t);
}

static void slider_nudge(KlyGuiCtx *ctx, NodeRt *n, int dir) {
    const KlyGuiSlider *s = kly_get_id(ctx->ecs, n->e, KlyGuiSlider__kly_type);
    if (!s) return;
    float step = s->step > 0 ? s->step : (s->max - s->min) / 20.0f;
    slider_set(ctx, n, s->value + step * (float)dir);
}

static const char *action_of(KlyGuiCtx *ctx, NodeRt *n) {
    const KlyGuiAction *a = n->has_action ? kly_get_id(ctx->ecs, n->e, KlyGuiAction__kly_type) : NULL;
    return a && a->action ? gui_intern_c(ctx, a->action) : NULL;
}

void gui_activate(KlyGuiCtx *ctx, NodeRt *n) {
    if (!n || (n->state & KLY_GUI_STATE_DISABLED)) return;
    NodeRt *p = gui_at(ctx, n->parent);
    if (n->flags & KLY_GUI_TOGGLE) {
        kly_gui_set_flags(ctx, n->e, KLY_GUI_CHECKED, !(n->flags & KLY_GUI_CHECKED));
        bool on = (n->flags & KLY_GUI_CHECKED) != 0;
        gui_push_event(ctx, KLY_GUI_EV_CHANGED, n->e, NULL, on);
        gui_setting_changed(ctx, n, on);
    } else if (p && p->kind == KLY_GUI_LIST) {
        int32_t i = 0;
        for (NodeRt *c = gui_at(ctx, p->first); c && c != n; c = gui_at(ctx, c->next)) i++;
        if (kly_gui_list_selected(ctx, p->e) != i) {
            kly_gui_list_select(ctx, p->e, i);
            gui_push_event(ctx, KLY_GUI_EV_CHANGED, p->e, NULL, i);
        }
    } else if (kly_has_id(ctx->ecs, n->e, KlyGuiSetting__kly_type)) {
        gui_setting_changed(ctx, n, NAN); /* enum: cycle */
    }
    gui_push_event(ctx, KLY_GUI_EV_CLICK, n->e, action_of(ctx, n), 0);
}

/* ---- pointers ---- */

static Pointer *pointer_get(KlyGuiCtx *ctx, uint32_t id, bool create) {
    for (int i = 0; i < MAX_POINTERS; ++i)
        if (ctx->pointers[i].used && ctx->pointers[i].id == id) return &ctx->pointers[i];
    if (!create) return NULL;
    for (int i = 0; i < MAX_POINTERS; ++i)
        if (!ctx->pointers[i].used) {
            ctx->pointers[i] = (Pointer){ .used = true, .id = id };
            return &ctx->pointers[i];
        }
    return NULL;
}

static void push_pointer_event(KlyGuiCtx *ctx, KlyGuiEventType t, NodeRt *n, const Pointer *p, float dx, float dy) {
    KlyGuiEvent ev = { .type = t, .node = n->e, .x = p->x, .y = p->y, .dx = dx, .dy = dy };
    kly_vec_push(&ctx->events, ev);
}

static void pointer_release(KlyGuiCtx *ctx, Pointer *p, bool cancelled) {
    NodeRt *pr = gui_at(ctx, p->pressed);
    if (pr) {
        gui_set_state(ctx, pr, KLY_GUI_STATE_PRESSED, false);
        if (p->dragging) push_pointer_event(ctx, KLY_GUI_EV_DRAG_END, pr, p, 0, 0);
        else if (!cancelled && pr->kind != KLY_GUI_SLIDER) {
            NodeRt *over = interactive(ctx, hit(ctx, p->surface, p->x, p->y));
            if (over == pr) gui_activate(ctx, pr);
        }
    }
    p->pressed = NONE_IDX;
    p->down = p->dragging = false;
}

static void pointer_event(KlyGuiCtx *ctx, const KlyGuiInput *in) {
    Pointer *p = pointer_get(ctx, in->pointer, in->type != KLY_GUI_IN_POINTER_LEAVE);
    if (!p) return;
    if (in->type == KLY_GUI_IN_POINTER_LEAVE) {
        if (p->down) pointer_release(ctx, p, true);
        set_hover(ctx, p, NULL);
        p->used = in->pointer == 0; /* the mouse slot stays; touches end */
        return;
    }
    if (p->surface != in->surface) {
        /* Moving to another surface leaves the old one. */
        if (p->down) pointer_release(ctx, p, true);
        set_hover(ctx, p, NULL);
        p->surface = in->surface;
    }
    p->last_x = p->x;
    p->last_y = p->y;
    p->x = in->x;
    p->y = in->y;
    NodeRt *h = hit(ctx, p->surface, in->x, in->y);
    set_hover(ctx, p, h);
    switch (in->type) {
    case KLY_GUI_IN_POINTER_DOWN: {
        if (in->button != 0) break;
        NodeRt *t = interactive(ctx, h);
        p->down = true;
        p->dragging = false;
        p->down_x = in->x;
        p->down_y = in->y;
        p->pressed = t ? kly_entity_index(t->e) : NONE_IDX;
        if (!t) {
            /* Touch drags on plain content still scroll its scroll view. */
            NodeRt *sv = in->pointer ? scroll_ancestor(ctx, h) : NULL;
            p->pressed = sv ? kly_entity_index(sv->e) : NONE_IDX;
            if (!sv) set_focus(ctx, NULL);
            break;
        }
        gui_set_state(ctx, t, KLY_GUI_STATE_PRESSED, true);
        if (gui_is_focusable(ctx, t)) set_focus(ctx, t);
        if (t->kind == KLY_GUI_SLIDER) slider_from_x(ctx, t, in->x);
        if (t->kind == KLY_GUI_EDIT) {
            KlyGuiEdit *ed = kly_get_mut_id(ctx->ecs, t->e, KlyGuiEdit__kly_type);
            if (ed) ed->cursor = ed->text ? (uint32_t)strlen(ed->text) : 0;
        }
        break;
    }
    case KLY_GUI_IN_POINTER_MOVE: {
        NodeRt *pr = gui_at(ctx, p->pressed);
        if (!p->down || !pr) break;
        float dx = in->x - p->last_x, dy = in->y - p->last_y;
        if (!p->dragging && hypotf(in->x - p->down_x, in->y - p->down_y) >= DRAG_THRESHOLD) {
            p->dragging = true;
            push_pointer_event(ctx, KLY_GUI_EV_DRAG_START, pr, p, in->x - p->down_x, in->y - p->down_y);
            dx = in->x - p->down_x;
            dy = in->y - p->down_y;
        }
        if (!p->dragging) break;
        push_pointer_event(ctx, KLY_GUI_EV_DRAG, pr, p, dx, dy);
        if (pr->kind == KLY_GUI_SLIDER) slider_from_x(ctx, pr, in->x);
        else if (in->pointer != 0) {
            NodeRt *sv = scroll_ancestor(ctx, pr);
            if (sv) {
                KlyVec2 o = kly_gui_scroll(ctx, sv->e);
                kly_gui_set_scroll(ctx, sv->e, o.x - (sv->cs.overflow == KLY_GUI_SCROLL_X ? dx : 0),
                                   o.y - (sv->cs.overflow == KLY_GUI_SCROLL_Y ? dy : 0));
            }
        }
        break;
    }
    case KLY_GUI_IN_POINTER_UP:
        if (in->button == 0 && p->down) pointer_release(ctx, p, false);
        if (in->pointer != 0) {
            set_hover(ctx, p, NULL);
            p->used = false;
        }
        break;
    default: break;
    }
}

static void wheel_event(KlyGuiCtx *ctx, const KlyGuiInput *in) {
    NodeRt *sv = scroll_ancestor(ctx, hit(ctx, in->surface, in->x, in->y));
    if (!sv) return;
    KlyVec2 o = kly_gui_scroll(ctx, sv->e);
    if (sv->cs.overflow == KLY_GUI_SCROLL_Y) o.y -= in->wheel_y * WHEEL_STEP;
    else o.x -= (in->wheel_x != 0 ? in->wheel_x : in->wheel_y) * WHEEL_STEP;
    kly_gui_set_scroll(ctx, sv->e, o.x, o.y);
}

/* ---- keyboard, gamepad, text ---- */

static KlyGuiEdit *focused_edit(KlyGuiCtx *ctx, NodeRt **out) {
    NodeRt *n = gui_at(ctx, ctx->focus);
    *out = n;
    return n && n->kind == KLY_GUI_EDIT ? kly_get_mut_id(ctx->ecs, n->e, KlyGuiEdit__kly_type) : NULL;
}

static void edit_changed(KlyGuiCtx *ctx, NodeRt *n) {
    gui_mark_layout(ctx, n);
    gui_push_event(ctx, KLY_GUI_EV_TEXT_CHANGED, n->e, NULL, 0);
}

static void edit_insert(KlyGuiCtx *ctx, NodeRt *n, KlyGuiEdit *ed, const char *text) {
    size_t len = ed->text ? strlen(ed->text) : 0, add = strlen(text);
    if (ed->max_len && len + add > ed->max_len) {
        add = ed->max_len > len ? ed->max_len - len : 0;
        while (add > 0 && ((unsigned char)text[add] & 0xC0) == 0x80) add--; /* whole codepoints only */
    }
    if (!add) return;
    uint32_t cur = KLY_MIN(ed->cursor, (uint32_t)len);
    char *s = kly_alloc(len + add + 1);
    memcpy(s, ed->text ? ed->text : "", cur);
    memcpy(s + cur, text, add);
    memcpy(s + cur + add, (ed->text ? ed->text : "") + cur, len - cur + 1);
    kly_free(ed->text);
    ed->text = s;
    ed->cursor = cur + (uint32_t)add;
    edit_changed(ctx, n);
}

static bool edit_key(KlyGuiCtx *ctx, uint32_t key) {
    NodeRt *n;
    KlyGuiEdit *ed = focused_edit(ctx, &n);
    if (!ed) return false;
    size_t len = ed->text ? strlen(ed->text) : 0;
    uint32_t cur = KLY_MIN(ed->cursor, (uint32_t)len);
    switch (key) {
    case KLY_GUI_KEY_LEFT: ed->cursor = (uint32_t)gui_utf8_prev(ed->text ? ed->text : "", cur); return true;
    case KLY_GUI_KEY_RIGHT: ed->cursor = (uint32_t)gui_utf8_next(ed->text ? ed->text : "", len, cur); return true;
    case KLY_GUI_KEY_HOME: ed->cursor = 0; return true;
    case KLY_GUI_KEY_END: ed->cursor = (uint32_t)len; return true;
    case KLY_GUI_KEY_BACKSPACE:
    case KLY_GUI_KEY_DELETE: {
        size_t a = key == KLY_GUI_KEY_BACKSPACE ? gui_utf8_prev(ed->text ? ed->text : "", cur) : cur;
        size_t b = key == KLY_GUI_KEY_BACKSPACE ? cur : gui_utf8_next(ed->text ? ed->text : "", len, cur);
        if (a == b) return true;
        memmove(ed->text + a, ed->text + b, len - b + 1);
        ed->cursor = (uint32_t)a;
        edit_changed(ctx, n);
        return true;
    }
    case KLY_GUI_KEY_ENTER: gui_push_event(ctx, KLY_GUI_EV_SUBMIT, n->e, NULL, 0); return true;
    case KLY_GUI_KEY_SPACE: edit_insert(ctx, n, ed, " "); return true;
    default: return false;
    }
}

static void key_event(KlyGuiCtx *ctx, const KlyGuiInput *in) {
    if (edit_key(ctx, in->key)) return;
    NodeRt *f = gui_at(ctx, ctx->focus);
    switch (in->key) {
    case KLY_GUI_KEY_TAB: focus_step(ctx, (in->mods & KLY_GUI_MOD_SHIFT) ? -1 : 1); break;
    case KLY_GUI_KEY_ENTER:
    case KLY_GUI_KEY_SPACE: gui_activate(ctx, f); break;
    case KLY_GUI_KEY_ESCAPE: gui_push_event(ctx, KLY_GUI_EV_CANCEL, f ? f->e : KLY_ENTITY_NULL, NULL, 0); break;
    case KLY_GUI_KEY_LEFT:
    case KLY_GUI_KEY_RIGHT:
        if (f && f->kind == KLY_GUI_SLIDER) slider_nudge(ctx, f, in->key == KLY_GUI_KEY_RIGHT ? 1 : -1);
        else navigate(ctx, in->key == KLY_GUI_KEY_RIGHT ? KLY_GUI_NAV_RIGHT : KLY_GUI_NAV_LEFT);
        break;
    case KLY_GUI_KEY_UP: navigate(ctx, KLY_GUI_NAV_UP); break;
    case KLY_GUI_KEY_DOWN: navigate(ctx, KLY_GUI_NAV_DOWN); break;
    default: break;
    }
}

static void pad_event(KlyGuiCtx *ctx, const KlyGuiInput *in) {
    NodeRt *f = gui_at(ctx, ctx->focus);
    switch (in->button) {
    case KLY_GUI_PAD_ACCEPT: gui_activate(ctx, f); break;
    case KLY_GUI_PAD_BACK: gui_push_event(ctx, KLY_GUI_EV_CANCEL, f ? f->e : KLY_ENTITY_NULL, NULL, 0); break;
    case KLY_GUI_PAD_LEFT:
    case KLY_GUI_PAD_RIGHT:
        if (f && f->kind == KLY_GUI_SLIDER) slider_nudge(ctx, f, in->button == KLY_GUI_PAD_RIGHT ? 1 : -1);
        else navigate(ctx, in->button == KLY_GUI_PAD_RIGHT ? KLY_GUI_NAV_RIGHT : KLY_GUI_NAV_LEFT);
        break;
    case KLY_GUI_PAD_UP: navigate(ctx, KLY_GUI_NAV_UP); break;
    case KLY_GUI_PAD_DOWN: navigate(ctx, KLY_GUI_NAV_DOWN); break;
    default: break;
    }
}

void kly_gui_input(KlyGuiCtx *ctx, const KlyGuiInput *in) {
    KLY_CHECK(!kly_ecs_is_deferred(ctx->ecs));
    gui_positions_update(ctx);
    switch (in->type) {
    case KLY_GUI_IN_POINTER_MOVE:
    case KLY_GUI_IN_POINTER_DOWN:
    case KLY_GUI_IN_POINTER_UP:
    case KLY_GUI_IN_POINTER_LEAVE: pointer_event(ctx, in); break;
    case KLY_GUI_IN_WHEEL: wheel_event(ctx, in); break;
    case KLY_GUI_IN_KEY_DOWN: key_event(ctx, in); break;
    case KLY_GUI_IN_KEY_UP: break;
    case KLY_GUI_IN_GAMEPAD: pad_event(ctx, in); break;
    case KLY_GUI_IN_TEXT: {
        NodeRt *n;
        KlyGuiEdit *ed = focused_edit(ctx, &n);
        kly_sb_clear(&ctx->composition);
        if (ed && in->text) edit_insert(ctx, n, ed, in->text);
        break;
    }
    case KLY_GUI_IN_COMPOSITION: {
        NodeRt *n;
        if (!focused_edit(ctx, &n)) break;
        kly_sb_clear(&ctx->composition);
        if (in->text) kly_sb_append_c(&ctx->composition, in->text);
        break;
    }
    }
}

bool kly_gui_poll(KlyGuiCtx *ctx, KlyGuiEvent *out) {
    if (ctx->event_read >= ctx->events.len) {
        kly_vec_clear(&ctx->events);
        ctx->event_read = 0;
        return false;
    }
    *out = ctx->events.data[ctx->event_read++];
    return true;
}

bool kly_gui_text_input_active(const KlyGuiCtx *ctx, KlyGuiRect *rect) {
    NodeRt *n = gui_at(ctx, ctx->focus);
    if (!n || n->kind != KLY_GUI_EDIT) return false;
    if (rect) *rect = (KlyGuiRect){ n->ax, n->ay, n->w, n->h };
    return true;
}

const char *kly_gui_composition(const KlyGuiCtx *ctx) { return kly_sb_cstr(&ctx->composition); }

void gui_input_node_removed(KlyGuiCtx *ctx, uint32_t idx) {
    if (ctx->focus == idx) ctx->focus = NONE_IDX;
    if (ctx->last_ray_panel == idx) ctx->last_ray_panel = NONE_IDX;
    for (int i = 0; i < MAX_POINTERS; ++i) {
        Pointer *p = &ctx->pointers[i];
        if (!p->used) continue;
        if (p->pressed == idx) {
            p->pressed = NONE_IDX;
            p->dragging = false;
        }
        /* The removed node or a hovered descendant: the pointer leaves the
         * whole chain, so nodes below the removed one that survive (children
         * promoted to roots) don't keep a stale count. */
        if (p->hover && hovers_within(ctx, p, idx)) {
            hover_chain(ctx, p->hover, -1);
            p->hover = NONE_IDX;
        }
    }
}

void gui_input_subtree_moving(KlyGuiCtx *ctx, NodeRt *n, int delta) {
    uint32_t idx = kly_entity_index(n->e);
    for (int i = 0; i < MAX_POINTERS; ++i) {
        Pointer *p = &ctx->pointers[i];
        if (p->used && p->hover && hovers_within(ctx, p, idx)) hover_chain(ctx, n->parent, delta);
    }
}

void gui_input_detach(KlyGuiCtx *ctx, GuiInputRefs *out) {
    memset(out, 0, sizeof *out);
    for (int i = 0; i < MAX_POINTERS; ++i) {
        Pointer *p = &ctx->pointers[i];
        NodeRt *h = gui_at(ctx, p->hover), *pr = gui_at(ctx, p->pressed);
        out->hover[i] = h ? h->e : KLY_ENTITY_NULL;
        out->pressed[i] = pr ? pr->e : KLY_ENTITY_NULL;
        p->hover = p->pressed = NONE_IDX;
    }
    NodeRt *f = gui_at(ctx, ctx->focus);
    out->focus = f ? f->e : KLY_ENTITY_NULL;
    ctx->focus = NONE_IDX;
}

void gui_input_attach(KlyGuiCtx *ctx, const GuiInputRefs *in) {
    for (int i = 0; i < MAX_POINTERS; ++i) {
        Pointer *p = &ctx->pointers[i];
        if (!p->used) continue;
        NodeRt *h = gui_rt(ctx, in->hover[i]), *pr = gui_rt(ctx, in->pressed[i]);
        if (h) {
            p->hover = kly_entity_index(h->e);
            hover_chain(ctx, p->hover, +1);
        }
        if (pr) {
            p->pressed = kly_entity_index(pr->e);
            gui_set_state(ctx, pr, KLY_GUI_STATE_PRESSED, true);
        } else {
            p->dragging = false;
        }
    }
    NodeRt *f = gui_rt(ctx, in->focus);
    if (f) {
        ctx->focus = kly_entity_index(f->e);
        gui_set_state(ctx, f, KLY_GUI_STATE_FOCUS, true);
    }
}

/* ---- world-space panels ---- */

KlyEntity kly_gui_panel_new(KlyGuiCtx *ctx, uint32_t surface, float width, float height) {
    KlyEntity e = kly_gui_node_new(ctx, KLY_GUI_BOX, KLY_ENTITY_NULL);
    KlyGuiPanel *p = kly_ensure_id(ctx->ecs, e, KlyGuiPanel__kly_type);
    p->surface = surface;
    p->width = width;
    p->height = height;
    p->axis_x = kly_v3(1, 0, 0);
    p->axis_y = kly_v3(0, -1, 0);
    gui_rt(ctx, e)->surface = surface;
    ctx->positions_dirty = true;
    return e;
}

void kly_gui_panel_place(KlyGuiCtx *ctx, KlyEntity panel, KlyVec3 origin, KlyVec3 axis_x, KlyVec3 axis_y) {
    KlyGuiPanel *p = kly_get_mut_id(ctx->ecs, panel, KlyGuiPanel__kly_type);
    if (!p) return;
    p->origin = origin;
    p->axis_x = axis_x;
    p->axis_y = axis_y;
}

bool kly_gui_panel_raycast(const KlyGuiCtx *ctx, KlyEntity panel, KlyVec3 origin, KlyVec3 dir, float *out_t,
                           KlyVec2 *out_uv) {
    const KlyGuiPanel *p = kly_get_id(ctx->ecs, panel, KlyGuiPanel__kly_type);
    if (!p) return false;
    KlyVec3 n = kly_v3_cross(p->axis_x, p->axis_y);
    float denom = kly_v3_dot(n, dir);
    if (fabsf(denom) < 1e-8f) return false;
    float t = kly_v3_dot(n, kly_v3_sub(p->origin, origin)) / denom;
    if (t < 0) return false;
    KlyVec3 q = kly_v3_sub(kly_v3_add(origin, kly_v3_scale(dir, t)), p->origin);
    /* Solve q = u * ax + v * ay through the Gram matrix (axes need not be orthogonal). */
    float a = kly_v3_dot(p->axis_x, p->axis_x), b = kly_v3_dot(p->axis_x, p->axis_y), c = kly_v3_dot(p->axis_y, p->axis_y);
    float d0 = kly_v3_dot(q, p->axis_x), d1 = kly_v3_dot(q, p->axis_y);
    float det = a * c - b * b;
    if (fabsf(det) < 1e-12f) return false;
    float u = (d0 * c - d1 * b) / det, v = (d1 * a - d0 * b) / det;
    if (u < 0 || u > 1 || v < 0 || v > 1) return false;
    if (out_t) *out_t = t;
    if (out_uv) *out_uv = kly_v2(u, v);
    return true;
}

KlyEntity kly_gui_input_ray(KlyGuiCtx *ctx, KlyVec3 origin, KlyVec3 dir, KlyGuiInputType type, uint32_t pointer,
                            uint32_t button) {
    NodeRt *best = NULL;
    float best_t = INFINITY;
    KlyVec2 best_uv = { 0, 0 };
    for (uint32_t i = 0; i < ctx->roots.len; ++i) {
        NodeRt *r = gui_rt(ctx, ctx->roots.data[i]);
        float t;
        KlyVec2 uv;
        if (!(r->flags & KLY_GUI_HIDDEN) && kly_gui_panel_raycast(ctx, r->e, origin, dir, &t, &uv) && t < best_t) {
            best = r;
            best_t = t;
            best_uv = uv;
        }
    }
    if (!best) {
        NodeRt *last = gui_at(ctx, ctx->last_ray_panel);
        if (last) {
            KlyGuiInput leave = { .type = KLY_GUI_IN_POINTER_LEAVE, .surface = last->surface, .pointer = pointer };
            kly_gui_input(ctx, &leave);
        }
        ctx->last_ray_panel = NONE_IDX;
        return KLY_ENTITY_NULL;
    }
    const KlyGuiPanel *p = kly_get_id(ctx->ecs, best->e, KlyGuiPanel__kly_type);
    KlyGuiInput in = { .type = type, .surface = p->surface, .pointer = pointer, .button = button,
                       .x = best_uv.x * p->width, .y = best_uv.y * p->height };
    ctx->last_ray_panel = kly_entity_index(best->e);
    kly_gui_input(ctx, &in);
    return best->e;
}
