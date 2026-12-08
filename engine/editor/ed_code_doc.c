/* Klytotech editor — the code editor's text document (ed_code.h): lines,
 * the selection, edits recorded for undo, search, indentation and the C
 * highlighter. No ImGui here: the Code panel (ed_code.c) draws it.
 *
 * Undo records replacements (position, text removed, text inserted), a
 * step being one user action; typing and deleting merge into one step
 * until the cursor moves, something else happens, or a word ends. */
#include "ed_code.h"

#include <stdio.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define TAB_CELLS 4u
#define INDENT "    "
#define INDENT_LEN 4u

/* ---- lines ---- */

static void line_reserve(EdCodeLine *l, uint32_t n) {
    if (n + 1 <= l->cap) return;
    uint32_t cap = l->cap ? l->cap : 16;
    while (cap < n + 1) cap *= 2;
    l->s = kly_realloc(l->s, cap);
    l->cap = cap;
}

static EdCodeLine line_make(const char *s, uint32_t n) {
    EdCodeLine l = { 0 };
    line_reserve(&l, n);
    if (n) memcpy(l.s, s, n);
    l.s[n] = 0;
    l.len = n;
    return l;
}

static void line_insert(EdCodeLine *l, uint32_t at, const char *s, uint32_t n) {
    line_reserve(l, l->len + n);
    memmove(l->s + at + n, l->s + at, l->len - at);
    memcpy(l->s + at, s, n);
    l->len += n;
    l->s[l->len] = 0;
}

static void line_erase(EdCodeLine *l, uint32_t at, uint32_t n) {
    memmove(l->s + at, l->s + at + n, l->len - at - n);
    l->len -= n;
    l->s[l->len] = 0;
}

static KlyStr lstr(const EdCodeDoc *d, uint32_t i) { return (KlyStr){ d->lines.data[i].s, d->lines.data[i].len }; }

void ed_code_doc_init(EdCodeDoc *d) {
    memset(d, 0, sizeof *d);
    kly_vec_push(&d->lines, line_make("", 0));
    d->want_x = UINT32_MAX;
}

static void undo_step_free(EdCodeUndo *u) {
    kly_vec_foreach(EdCodeOp, op, &u->ops) {
        kly_free(op->removed);
        kly_free(op->inserted);
    }
    kly_vec_free(&u->ops);
}

static void undo_clear(EdCodeDoc *d) {
    kly_vec_foreach(EdCodeUndo, u, &d->undo) undo_step_free(u);
    kly_vec_clear(&d->undo);
    d->undo_len = 0;
}

void ed_code_doc_free(EdCodeDoc *d) {
    kly_vec_foreach(EdCodeLine, l, &d->lines) kly_free(l->s);
    kly_vec_free(&d->lines);
    undo_clear(d);
    kly_vec_free(&d->undo);
    kly_vec_free(&d->hl_state);
    memset(d, 0, sizeof *d);
}

static void lines_clear(EdCodeDoc *d) {
    kly_vec_foreach(EdCodeLine, l, &d->lines) kly_free(l->s);
    kly_vec_clear(&d->lines);
}

void ed_code_doc_set_text(EdCodeDoc *d, const char *text, size_t len) {
    lines_clear(d);
    undo_clear(d);
    d->crlf = false;
    for (size_t i = 0; i + 1 < len; i++)
        if (text[i] == '\r' && text[i + 1] == '\n') {
            d->crlf = true;
            break;
        }
    size_t start = 0;
    for (size_t i = 0; i <= len; i++) {
        if (i < len && text[i] != '\n') continue;
        size_t end = i;
        if (d->crlf && end > start && text[end - 1] == '\r') end--;
        kly_vec_push(&d->lines, line_make(text + start, (uint32_t)(end - start)));
        start = i + 1;
    }
    if (!d->lines.len) kly_vec_push(&d->lines, line_make("", 0));
    d->cur = d->anchor = (EdCodePos){ 0, 0 };
    d->want_x = UINT32_MAX;
    d->serial = d->saved_serial = 0;
    d->next_serial = 0;
    d->forced_dirty = false;
    d->merge_open = false;
    d->hl_valid = 0;
    d->version++;
}

void ed_code_doc_text(const EdCodeDoc *d, KlyStrBuf *out) {
    for (uint32_t i = 0; i < d->lines.len; i++) {
        if (i) kly_sb_append_c(out, d->crlf ? "\r\n" : "\n");
        kly_sb_append(out, lstr(d, i));
    }
}

bool ed_code_doc_dirty(const EdCodeDoc *d) { return d->forced_dirty || d->serial != d->saved_serial; }

void ed_code_doc_mark_saved(EdCodeDoc *d) {
    d->saved_serial = d->serial;
    d->forced_dirty = false;
}

uint32_t ed_code_doc_line_count(const EdCodeDoc *d) { return d->lines.len; }

KlyStr ed_code_doc_line(const EdCodeDoc *d, uint32_t line) {
    return line < d->lines.len ? lstr(d, line) : (KlyStr){ "", 0 };
}

/* ---- positions ---- */

int ed_code_pos_cmp(EdCodePos a, EdCodePos b) {
    if (a.line != b.line) return a.line < b.line ? -1 : 1;
    return a.col < b.col ? -1 : a.col > b.col ? 1 : 0;
}

static bool cont_byte(char c) { return ((unsigned char)c & 0xc0) == 0x80; }

EdCodePos ed_code_clamp(const EdCodeDoc *d, EdCodePos p) {
    if (p.line >= d->lines.len) {
        p.line = d->lines.len - 1;
        p.col = d->lines.data[p.line].len;
    }
    KlyStr l = lstr(d, p.line);
    if (p.col > l.len) p.col = (uint32_t)l.len;
    while (p.col > 0 && p.col < l.len && cont_byte(l.ptr[p.col])) p.col--;
    return p;
}

bool ed_code_has_sel(const EdCodeDoc *d) { return ed_code_pos_cmp(d->cur, d->anchor) != 0; }

void ed_code_sel_range(const EdCodeDoc *d, EdCodePos *a, EdCodePos *b) {
    bool fwd = ed_code_pos_cmp(d->anchor, d->cur) <= 0;
    *a = fwd ? d->anchor : d->cur;
    *b = fwd ? d->cur : d->anchor;
}

static void range_text(const EdCodeDoc *d, EdCodePos a, EdCodePos b, KlyStrBuf *out) {
    for (uint32_t i = a.line; i <= b.line; i++) {
        KlyStr l = lstr(d, i);
        uint32_t s = i == a.line ? a.col : 0, e = i == b.line ? b.col : (uint32_t)l.len;
        if (e > s) kly_sb_append(out, (KlyStr){ l.ptr + s, e - s });
        if (i != b.line) kly_sb_append_char(out, '\n');
    }
}

void ed_code_sel_text(const EdCodeDoc *d, KlyStrBuf *out) {
    EdCodePos a, b;
    ed_code_sel_range(d, &a, &b);
    range_text(d, a, b, out);
}

uint32_t ed_code_next_col(KlyStr line, uint32_t col) {
    if (col >= line.len) return (uint32_t)line.len;
    col++;
    while (col < line.len && cont_byte(line.ptr[col])) col++;
    return col;
}

uint32_t ed_code_prev_col(KlyStr line, uint32_t col) {
    if (col == 0) return 0;
    col--;
    while (col > 0 && cont_byte(line.ptr[col])) col--;
    return col;
}

uint32_t ed_code_col_to_x(KlyStr line, uint32_t col) {
    uint32_t x = 0;
    for (uint32_t i = 0; i < col && i < line.len; i++) {
        if (line.ptr[i] == '\t') x = (x / TAB_CELLS + 1) * TAB_CELLS;
        else if (!cont_byte(line.ptr[i])) x++;
    }
    return x;
}

uint32_t ed_code_x_to_col(KlyStr line, uint32_t x) {
    uint32_t cx = 0, i = 0;
    while (i < line.len) {
        uint32_t w = line.ptr[i] == '\t' ? (cx / TAB_CELLS + 1) * TAB_CELLS - cx : 1;
        if (cx + w > x) {
            /* nearer to this character's right edge: after it */
            if (x - cx >= (w + 1) / 2 && w > 1) return ed_code_next_col(line, i);
            return i;
        }
        cx += w;
        i = ed_code_next_col(line, i);
    }
    return (uint32_t)line.len;
}

bool ed_code_ident_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || (unsigned char)c >= 0x80;
}

uint32_t ed_code_wrap_line(KlyStr l, uint32_t width, uint32_t *starts, uint32_t cap) {
    if (cap) starts[0] = 0;
    uint32_t n = 1;
    if (!width) return 1;
    uint32_t x = 0, i = 0, start = 0, space = 0, punct = 0; /* the last breaks after a space / punctuation */
    bool text = false; /* past the indentation (no break inside it) */
    while (i < l.len) {
        char ch = l.ptr[i];
        uint32_t w = ch == '\t' ? (x / TAB_CELLS + 1) * TAB_CELLS - x : 1;
        if (x + w - start > width && x > start) {
            uint32_t at = space > start ? space : punct > start ? punct : x;
            if (n < cap) starts[n] = at;
            n++;
            start = at;
            continue; /* the same character against the new row */
        }
        x += w;
        i = ed_code_next_col(l, i);
        if (ch == ' ' || ch == '\t') {
            if (text) space = x;
        } else {
            text = true;
            if (!ed_code_ident_char(ch)) punct = x;
        }
    }
    return n;
}

/* A line's row starts (kly_alloc'd; *n rows). */
static uint32_t *row_starts(KlyStr l, uint32_t width, uint32_t *n) {
    uint32_t one = 0;
    *n = ed_code_wrap_line(l, width, &one, 1);
    uint32_t *s = kly_alloc(sizeof(uint32_t) * *n);
    ed_code_wrap_line(l, width, s, *n);
    return s;
}

static uint32_t row_holding(const uint32_t *starts, uint32_t n, uint32_t x) {
    uint32_t r = 0;
    while (r + 1 < n && starts[r + 1] <= x) r++;
    return r;
}

EdCodePos ed_code_row_move(const EdCodeDoc *d, EdCodePos p, uint32_t width, int32_t rows, uint32_t *want) {
    uint32_t lines = ed_code_doc_line_count(d), n;
    KlyStr l = ed_code_doc_line(d, p.line);
    uint32_t *st = row_starts(l, width, &n);
    uint32_t x = ed_code_col_to_x(l, p.col), r = row_holding(st, n, x);
    if (*want == UINT32_MAX) *want = x - st[r];
    for (; rows > 0; rows--) {
        if (r + 1 < n) r++;
        else if (p.line + 1 < lines) {
            p.line++;
            l = ed_code_doc_line(d, p.line);
            kly_free(st);
            st = row_starts(l, width, &n);
            r = 0;
        } else break;
    }
    for (; rows < 0; rows++) {
        if (r) r--;
        else if (p.line) {
            p.line--;
            l = ed_code_doc_line(d, p.line);
            kly_free(st);
            st = row_starts(l, width, &n);
            r = n - 1;
        } else break;
    }
    /* the wanted cell, kept on this row */
    uint32_t tx = st[r] + *want;
    if (r + 1 < n && tx >= st[r + 1]) tx = st[r + 1] - 1;
    p.col = ed_code_x_to_col(l, tx);
    while (r + 1 < n && p.col && ed_code_col_to_x(l, p.col) >= st[r + 1]) p.col = ed_code_prev_col(l, p.col);
    kly_free(st);
    return p;
}

static int char_class(char c) { return c == ' ' || c == '\t' ? 0 : ed_code_ident_char(c) ? 1 : 2; }

EdCodePos ed_code_word_left(const EdCodeDoc *d, EdCodePos p) {
    if (p.col == 0) {
        if (p.line == 0) return p;
        return (EdCodePos){ p.line - 1, d->lines.data[p.line - 1].len };
    }
    KlyStr l = lstr(d, p.line);
    uint32_t c = p.col;
    while (c > 0 && char_class(l.ptr[c - 1]) == 0) c--;
    if (c > 0) {
        int k = char_class(l.ptr[c - 1]);
        while (c > 0 && char_class(l.ptr[c - 1]) == k) c--;
    }
    return (EdCodePos){ p.line, c };
}

EdCodePos ed_code_word_right(const EdCodeDoc *d, EdCodePos p) {
    KlyStr l = lstr(d, p.line);
    if (p.col >= l.len) {
        if (p.line + 1 >= d->lines.len) return p;
        return (EdCodePos){ p.line + 1, 0 };
    }
    uint32_t c = p.col;
    int k = char_class(l.ptr[c]);
    while (c < l.len && char_class(l.ptr[c]) == k) c++;
    while (c < l.len && char_class(l.ptr[c]) == 0) c++;
    return (EdCodePos){ p.line, c };
}

void ed_code_word_at(const EdCodeDoc *d, EdCodePos p, EdCodePos *a, EdCodePos *b) {
    p = ed_code_clamp(d, p);
    KlyStr l = lstr(d, p.line);
    uint32_t s = p.col, e = p.col;
    while (s > 0 && ed_code_ident_char(l.ptr[s - 1])) s--;
    while (e < l.len && ed_code_ident_char(l.ptr[e])) e++;
    *a = (EdCodePos){ p.line, s };
    *b = (EdCodePos){ p.line, e };
}

/* ---- raw edits (no undo) ---- */

static void invalidate(EdCodeDoc *d, uint32_t line) {
    if (d->hl_valid > line) d->hl_valid = line;
    d->version++;
}

static void raw_delete(EdCodeDoc *d, EdCodePos a, EdCodePos b) {
    if (ed_code_pos_cmp(a, b) >= 0) return;
    EdCodeLine *la = &d->lines.data[a.line];
    if (a.line == b.line) {
        line_erase(la, a.col, b.col - a.col);
    } else {
        EdCodeLine *lb = &d->lines.data[b.line];
        la->len = a.col;
        line_insert(la, a.col, lb->s + b.col, lb->len - b.col);
        for (uint32_t i = a.line + 1; i <= b.line; i++) kly_free(d->lines.data[i].s);
        uint32_t n = b.line - a.line;
        memmove(&d->lines.data[a.line + 1], &d->lines.data[b.line + 1], sizeof(EdCodeLine) * (d->lines.len - b.line - 1));
        d->lines.len -= n;
    }
    invalidate(d, a.line);
}

/* Inserts text (\n separates lines, \r dropped before \n); returns its end. */
static EdCodePos raw_insert(EdCodeDoc *d, EdCodePos p, const char *text, size_t len) {
    uint32_t nl = 0;
    for (size_t i = 0; i < len; i++) nl += text[i] == '\n';
    if (!nl) {
        line_insert(&d->lines.data[p.line], p.col, text, (uint32_t)len);
        invalidate(d, p.line);
        return (EdCodePos){ p.line, p.col + (uint32_t)len };
    }
    /* make room for nl new lines after p.line */
    kly_vec_reserve(&d->lines, d->lines.len + nl);
    memmove(&d->lines.data[p.line + 1 + nl], &d->lines.data[p.line + 1], sizeof(EdCodeLine) * (d->lines.len - p.line - 1));
    d->lines.len += nl;
    EdCodeLine *first = &d->lines.data[p.line];
    EdCodeLine tail = line_make(first->s + p.col, first->len - p.col);
    first->len = p.col;
    first->s[p.col] = 0;
    size_t start = 0;
    uint32_t li = p.line;
    EdCodePos end = p;
    for (size_t i = 0; i <= len; i++) {
        if (i < len && text[i] != '\n') continue;
        size_t e = i;
        if (i < len && e > start && text[e - 1] == '\r') e--;
        if (li == p.line) {
            line_insert(first, first->len, text + start, (uint32_t)(e - start));
        } else {
            d->lines.data[li] = line_make(text + start, (uint32_t)(e - start));
        }
        end = (EdCodePos){ li, d->lines.data[li].len };
        start = i + 1;
        if (i < len) li++;
    }
    EdCodeLine *last = &d->lines.data[end.line];
    line_insert(last, last->len, tail.s, tail.len);
    kly_free(tail.s);
    invalidate(d, p.line);
    return end;
}

/* Where n bytes of (stored) text inserted at p end. */
static EdCodePos end_of_n(EdCodePos p, const char *text, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (text[i] == '\n') {
            p.line++;
            p.col = 0;
        } else {
            p.col++;
        }
    }
    return p;
}
static EdCodePos end_of(EdCodePos p, const char *text) { return end_of_n(p, text, strlen(text)); }

/* ---- undo steps ---- */

static bool mergeable(uint8_t kind) { return kind == ED_CODE_EDIT_TYPE || kind == ED_CODE_EDIT_DELETE; }

void ed_code_break_merge(EdCodeDoc *d) { d->merge_open = false; }

void ed_code_begin(EdCodeDoc *d, EdCodeEditKind kind) {
    if (d->open_group) return;
    d->open_group = true;
    if (mergeable((uint8_t)kind) && d->merge_open && d->undo_len == d->undo.len && d->undo_len) {
        EdCodeUndo *top = &d->undo.data[d->undo_len - 1];
        if (top->kind == kind && ed_code_pos_cmp(top->cur_after, d->cur) == 0 && !ed_code_has_sel(d)) return; /* continue it */
    }
    while (d->undo.len > d->undo_len) undo_step_free(&kly_vec_pop(&d->undo));
    EdCodeUndo *u = kly_vec_push_zero(&d->undo);
    u->kind = (uint8_t)kind;
    u->cur_before = d->cur;
    u->anchor_before = d->anchor;
    d->undo_len = d->undo.len;
}

void ed_code_end(EdCodeDoc *d) {
    if (!d->open_group) return;
    d->open_group = false;
    EdCodeUndo *u = &d->undo.data[d->undo_len - 1];
    if (!u->ops.len) {
        undo_step_free(u);
        d->undo.len--;
        d->undo_len--;
        return;
    }
    u->cur_after = d->cur;
    u->anchor_after = d->anchor;
    u->serial = ++d->next_serial;
    d->serial = u->serial;
    d->merge_open = mergeable(u->kind);
}

static void record(EdCodeDoc *d, EdCodePos a, const char *removed, size_t rn, const char *ins, size_t in) {
    EdCodeUndo *u = &d->undo.data[d->undo_len - 1];
    if (u->ops.len && mergeable(u->kind)) {
        EdCodeOp *last = &kly_vec_last(&u->ops);
        EdCodePos last_end = end_of(last->at, last->inserted);
        /* typing on at the end of what was typed */
        if (!rn && ed_code_pos_cmp(a, last_end) == 0) {
            size_t ln = strlen(last->inserted);
            last->inserted = kly_realloc(last->inserted, ln + in + 1);
            memcpy(last->inserted + ln, ins, in);
            last->inserted[ln + in] = 0;
            return;
        }
        if (!in && !last->inserted[0]) {
            size_t ln = strlen(last->removed);
            if (ed_code_pos_cmp(end_of_n(a, removed, rn), last->at) == 0) {
                /* backspace: what was removed now precedes */
                char *t = kly_alloc(ln + rn + 1);
                memcpy(t, removed, rn);
                memcpy(t + rn, last->removed, ln);
                t[ln + rn] = 0;
                kly_free(last->removed);
                last->removed = t;
                last->at = a;
                return;
            }
            if (ed_code_pos_cmp(a, last->at) == 0) {
                /* delete: what was removed now follows */
                last->removed = kly_realloc(last->removed, ln + rn + 1);
                memcpy(last->removed + ln, removed, rn);
                last->removed[ln + rn] = 0;
                return;
            }
        }
    }
    kly_vec_push(&u->ops, (EdCodeOp){ .at = a, .removed = kly_strndup(removed, rn), .inserted = kly_strndup(ins, in) });
}

EdCodePos ed_code_replace(EdCodeDoc *d, EdCodePos a, EdCodePos b, const char *text, size_t len) {
    a = ed_code_clamp(d, a);
    b = ed_code_clamp(d, b);
    if (ed_code_pos_cmp(a, b) > 0) {
        EdCodePos t = a;
        a = b;
        b = t;
    }
    if (!len && ed_code_pos_cmp(a, b) == 0) return a;
    bool own = !d->open_group;
    if (own) ed_code_begin(d, ED_CODE_EDIT_OTHER);
    KlyStrBuf removed = { 0 };
    range_text(d, a, b, &removed);
    /* the text as stored: no \r before \n */
    KlyStrBuf ins = { 0 };
    for (size_t i = 0; i < len; i++)
        if (!(text[i] == '\r' && i + 1 < len && text[i + 1] == '\n')) kly_sb_append_char(&ins, text[i]);
    record(d, a, kly_sb_cstr(&removed), removed.len, kly_sb_cstr(&ins), ins.len);
    raw_delete(d, a, b);
    EdCodePos end = raw_insert(d, a, kly_sb_cstr(&ins), ins.len);
    kly_sb_free(&removed);
    kly_sb_free(&ins);
    if (own) ed_code_end(d);
    return end;
}

bool ed_code_undo(EdCodeDoc *d) {
    if (d->open_group || !d->undo_len) return false;
    EdCodeUndo *u = &d->undo.data[d->undo_len - 1];
    for (uint32_t i = u->ops.len; i-- > 0;) {
        EdCodeOp *op = &u->ops.data[i];
        raw_delete(d, op->at, end_of(op->at, op->inserted));
        raw_insert(d, op->at, op->removed, strlen(op->removed));
    }
    d->cur = ed_code_clamp(d, u->cur_before);
    d->anchor = ed_code_clamp(d, u->anchor_before);
    d->undo_len--;
    d->serial = d->undo_len ? d->undo.data[d->undo_len - 1].serial : 0;
    d->merge_open = false;
    d->want_x = UINT32_MAX;
    return true;
}

bool ed_code_redo(EdCodeDoc *d) {
    if (d->open_group || d->undo_len >= d->undo.len) return false;
    EdCodeUndo *u = &d->undo.data[d->undo_len];
    for (uint32_t i = 0; i < u->ops.len; i++) {
        EdCodeOp *op = &u->ops.data[i];
        raw_delete(d, op->at, end_of(op->at, op->removed));
        raw_insert(d, op->at, op->inserted, strlen(op->inserted));
    }
    d->cur = ed_code_clamp(d, u->cur_after);
    d->anchor = ed_code_clamp(d, u->anchor_after);
    d->undo_len++;
    d->serial = u->serial;
    d->merge_open = false;
    d->want_x = UINT32_MAX;
    return true;
}

/* ---- user edits ---- */

void ed_code_move(EdCodeDoc *d, EdCodePos p, bool select) {
    d->cur = ed_code_clamp(d, p);
    if (!select) d->anchor = d->cur;
    d->merge_open = false;
}

void ed_code_select_all(EdCodeDoc *d) {
    d->anchor = (EdCodePos){ 0, 0 };
    uint32_t last = d->lines.len - 1;
    d->cur = (EdCodePos){ last, d->lines.data[last].len };
    d->merge_open = false;
}

static void put(EdCodeDoc *d, const char *text, size_t len) {
    EdCodePos a, b;
    ed_code_sel_range(d, &a, &b);
    d->cur = d->anchor = ed_code_replace(d, a, b, text, len);
    d->want_x = UINT32_MAX;
}

void ed_code_insert(EdCodeDoc *d, const char *text, EdCodeEditKind kind) {
    /* a word ends: the next typing starts a step of its own */
    bool space = kind == ED_CODE_EDIT_TYPE && (text[0] == ' ' || text[0] == '\t') && d->cur.col > 0 &&
                 d->lines.data[d->cur.line].s[d->cur.col - 1] != ' ';
    if (ed_code_has_sel(d)) d->merge_open = false;
    ed_code_begin(d, kind);
    put(d, text, strlen(text));
    ed_code_end(d);
    if (space) d->merge_open = false;
}

void ed_code_backspace(EdCodeDoc *d) {
    if (ed_code_has_sel(d)) {
        ed_code_begin(d, ED_CODE_EDIT_OTHER);
        put(d, "", 0);
        ed_code_end(d);
        return;
    }
    EdCodePos p = d->cur, a = p;
    if (p.col > 0) {
        KlyStr l = lstr(d, p.line);
        /* in leading spaces: back to the previous tab stop */
        bool lead = true;
        for (uint32_t i = 0; i < p.col; i++) lead &= l.ptr[i] == ' ';
        if (lead && p.col >= 2) a.col = (p.col - 1) / INDENT_LEN * INDENT_LEN;
        else a.col = ed_code_prev_col(l, p.col);
    } else if (p.line > 0) {
        a = (EdCodePos){ p.line - 1, d->lines.data[p.line - 1].len };
    } else {
        return;
    }
    ed_code_begin(d, ED_CODE_EDIT_DELETE);
    d->cur = d->anchor = ed_code_replace(d, a, p, "", 0);
    ed_code_end(d);
    d->want_x = UINT32_MAX;
}

void ed_code_delete(EdCodeDoc *d) {
    if (ed_code_has_sel(d)) {
        ed_code_begin(d, ED_CODE_EDIT_OTHER);
        put(d, "", 0);
        ed_code_end(d);
        return;
    }
    EdCodePos p = d->cur, b = p;
    KlyStr l = lstr(d, p.line);
    if (p.col < l.len) b.col = ed_code_next_col(l, p.col);
    else if (p.line + 1 < d->lines.len) b = (EdCodePos){ p.line + 1, 0 };
    else return;
    ed_code_begin(d, ED_CODE_EDIT_DELETE);
    ed_code_replace(d, p, b, "", 0);
    d->cur = d->anchor = p;
    ed_code_end(d);
    d->want_x = UINT32_MAX;
}

static uint32_t indent_len(KlyStr l) {
    uint32_t n = 0;
    while (n < l.len && (l.ptr[n] == ' ' || l.ptr[n] == '\t')) n++;
    return n;
}

void ed_code_newline(EdCodeDoc *d) {
    ed_code_begin(d, ED_CODE_EDIT_OTHER);
    put(d, "", 0); /* the selection goes */
    EdCodePos p = d->cur;
    KlyStr l = lstr(d, p.line);
    uint32_t ind = KLY_MIN(indent_len(l), p.col);
    KlyStrBuf s = { 0 };
    kly_sb_append_char(&s, '\n');
    kly_sb_append(&s, (KlyStr){ l.ptr, ind });
    uint32_t before = p.col;
    while (before > 0 && (l.ptr[before - 1] == ' ' || l.ptr[before - 1] == '\t')) before--;
    bool open = before > 0 && (l.ptr[before - 1] == '{' || l.ptr[before - 1] == '(' || l.ptr[before - 1] == '[');
    uint32_t after = p.col;
    while (after < l.len && l.ptr[after] == ' ') after++;
    bool close = after < l.len && (l.ptr[after] == '}' || l.ptr[after] == ')' || l.ptr[after] == ']');
    /* what's left on the line after the cursor loses its leading spaces */
    if (after > p.col) ed_code_replace(d, p, (EdCodePos){ p.line, after }, "", 0);
    if (open) {
        kly_sb_append_c(&s, INDENT);
        if (close) {
            size_t mid = s.len;
            kly_sb_append_char(&s, '\n');
            kly_sb_append(&s, (KlyStr){ lstr(d, p.line).ptr, ind });
            ed_code_replace(d, p, p, s.data, s.len);
            d->cur = d->anchor = end_of_n(p, s.data, mid);
        } else {
            d->cur = d->anchor = ed_code_replace(d, p, p, s.data, s.len);
        }
    } else {
        d->cur = d->anchor = ed_code_replace(d, p, p, s.data, s.len);
    }
    kly_sb_free(&s);
    ed_code_end(d);
    d->merge_open = false;
    d->want_x = UINT32_MAX;
}

void ed_code_type(EdCodeDoc *d, const char *utf8) {
    if (utf8[0] == '}' && !utf8[1] && !ed_code_has_sel(d)) {
        /* a closing brace on a blank line: one indent less */
        KlyStr l = lstr(d, d->cur.line);
        uint32_t ind = indent_len(l);
        if (ind == l.len && ind == d->cur.col && ind >= INDENT_LEN) {
            ed_code_begin(d, ED_CODE_EDIT_OTHER);
            ed_code_replace(d, (EdCodePos){ d->cur.line, ind - INDENT_LEN }, d->cur, "", 0);
            d->cur = d->anchor = (EdCodePos){ d->cur.line, ind - INDENT_LEN };
            put(d, "}", 1);
            ed_code_end(d);
            d->merge_open = false;
            return;
        }
    }
    ed_code_insert(d, utf8, ED_CODE_EDIT_TYPE);
}

/* The lines a selection covers (a selection ending at a line's start
 * leaves that line out). */
static void sel_lines(const EdCodeDoc *d, uint32_t *first, uint32_t *last) {
    EdCodePos a, b;
    ed_code_sel_range(d, &a, &b);
    *first = a.line;
    *last = b.line > a.line && b.col == 0 ? b.line - 1 : b.line;
}

/* Keeps a position on its text after n bytes were inserted (n > 0) or
 * removed (n < 0) at (line, col). */
static void shift(EdCodePos *p, uint32_t line, uint32_t col, int n) {
    if (p->line != line) return;
    if (n > 0) {
        if (p->col >= col && (p->col > col || col > 0)) p->col += (uint32_t)n;
    } else {
        uint32_t m = (uint32_t)-n;
        if (p->col >= col + m) p->col -= m;
        else if (p->col > col) p->col = col;
    }
}

static void lines_edit_begin(EdCodeDoc *d) {
    d->merge_open = false;
    ed_code_begin(d, ED_CODE_EDIT_OTHER);
}

void ed_code_indent(EdCodeDoc *d, bool dedent) {
    EdCodePos a, b;
    ed_code_sel_range(d, &a, &b);
    if (!dedent && a.line == b.line) {
        /* spaces to the next tab stop (replacing a selection on one line) */
        uint32_t x = ed_code_col_to_x(lstr(d, a.line), a.col);
        uint32_t n = INDENT_LEN - x % INDENT_LEN;
        ed_code_insert(d, &INDENT[INDENT_LEN - n], ED_CODE_EDIT_OTHER);
        d->merge_open = false;
        return;
    }
    uint32_t first, last;
    sel_lines(d, &first, &last);
    lines_edit_begin(d);
    for (uint32_t i = first; i <= last; i++) {
        KlyStr l = lstr(d, i);
        if (!dedent) {
            if (!l.len) continue;
            ed_code_replace(d, (EdCodePos){ i, 0 }, (EdCodePos){ i, 0 }, INDENT, INDENT_LEN);
            shift(&d->cur, i, 0, (int)INDENT_LEN);
            shift(&d->anchor, i, 0, (int)INDENT_LEN);
        } else {
            uint32_t n = 0;
            if (l.len && l.ptr[0] == '\t') n = 1;
            else
                while (n < INDENT_LEN && n < l.len && l.ptr[n] == ' ') n++;
            if (!n) continue;
            ed_code_replace(d, (EdCodePos){ i, 0 }, (EdCodePos){ i, n }, "", 0);
            shift(&d->cur, i, 0, -(int)n);
            shift(&d->anchor, i, 0, -(int)n);
        }
    }
    ed_code_end(d);
    d->merge_open = false;
}

void ed_code_toggle_comment(EdCodeDoc *d) {
    uint32_t first, last;
    sel_lines(d, &first, &last);
    bool all = true, any = false;
    uint32_t min_ind = UINT32_MAX;
    for (uint32_t i = first; i <= last; i++) {
        KlyStr l = lstr(d, i);
        uint32_t ind = indent_len(l);
        if (ind == l.len) continue; /* blank */
        any = true;
        min_ind = KLY_MIN(min_ind, ind);
        if (!(l.len >= ind + 2 && l.ptr[ind] == '/' && l.ptr[ind + 1] == '/')) all = false;
    }
    if (!any) return;
    lines_edit_begin(d);
    for (uint32_t i = first; i <= last; i++) {
        KlyStr l = lstr(d, i);
        uint32_t ind = indent_len(l);
        if (ind == l.len) continue;
        if (all) {
            uint32_t n = l.len > ind + 2 && l.ptr[ind + 2] == ' ' ? 3 : 2;
            ed_code_replace(d, (EdCodePos){ i, ind }, (EdCodePos){ i, ind + n }, "", 0);
            shift(&d->cur, i, ind, -(int)n);
            shift(&d->anchor, i, ind, -(int)n);
        } else {
            ed_code_replace(d, (EdCodePos){ i, min_ind }, (EdCodePos){ i, min_ind }, "// ", 3);
            shift(&d->cur, i, min_ind, 3);
            shift(&d->anchor, i, min_ind, 3);
        }
    }
    ed_code_end(d);
    d->merge_open = false;
}

/* ---- search ---- */

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

/* ---- a small regular-expression matcher (search with ED_CODE_FIND_REGEX)
 *
 * Within one line: literals, `.`, classes `[a-z_]` `[^...]`, escapes
 * \d \w \s \D \W \S \b and escaped punctuation, anchors ^ $, groups ( )
 * (?: ) with alternation |, and the quantifiers * + ? {m} {m,} {m,n}, greedy
 * or lazy (a trailing ?). Backtracking, by continuations; groups capture for
 * the replacement's $1 .. $9 ($0 or $&: the whole match). */

enum { RX_CHAR, RX_ANY, RX_CLASS, RX_GROUP, RX_BOL, RX_EOL, RX_WORDB, RX_NWORDB };
#define RX_MAX_NODES 256
#define RX_MAX_SEQS 128
#define RX_CAPS 10

typedef struct RxNode {
    uint8_t type;
    bool lazy;
    uint16_t min, max;       /* max 0xffff = unbounded */
    uint8_t c;               /* RX_CHAR */
    int16_t cap;             /* RX_GROUP: capture index, -1 none */
    uint16_t alt_first, alt_count; /* RX_GROUP: its alternatives (seqs) */
    uint8_t set[32];         /* RX_CLASS (and RX_CHAR folded when case-insensitive) */
} RxNode;

typedef struct RxSeq {
    uint16_t first, count;   /* nodes */
} RxSeq;

typedef struct EdRx {
    RxNode nodes[RX_MAX_NODES];
    RxSeq seqs[RX_MAX_SEQS];
    uint16_t alts[RX_MAX_SEQS]; /* alternative lists: indices into seqs */
    uint32_t nn, ns, na;
    uint16_t top_first, top_count; /* the top level's alternatives */
    int ncaps;
    bool icase, ok;
    /* matching */
    const char *s;
    uint32_t len, end, steps;
    uint32_t cap[RX_CAPS][2];
} EdRx;

static void set_add(uint8_t *set, int c) { set[(unsigned)c >> 3] |= (uint8_t)(1u << (c & 7)); }
static bool set_has(const uint8_t *set, int c) { return (set[(unsigned)c >> 3] >> (c & 7)) & 1; }
static bool rx_word(int c) { return ed_code_ident_char((char)c); }

static void set_escape(uint8_t *set, char e, bool *done) {
    *done = true;
    switch (e) {
    case 'd': for (int c = '0'; c <= '9'; c++) set_add(set, c); break;
    case 'w': for (int c = 0; c < 256; c++) if (rx_word(c)) set_add(set, c); break;
    case 's': set_add(set, ' '), set_add(set, '\t'), set_add(set, '\r'), set_add(set, '\f'), set_add(set, '\v'); break;
    case 'D': case 'W': case 'S': {
        uint8_t t[32] = { 0 };
        bool d;
        set_escape(t, (char)(e + 32), &d);
        for (int i = 0; i < 32; i++) set[i] |= (uint8_t)~t[i];
        break;
    }
    case 't': set_add(set, '\t'); break;
    case 'n': set_add(set, '\n'); break;
    default: *done = false;
    }
}

typedef struct RxParse {
    EdRx *rx;
    const char *p;
    int depth;
} RxParse;

static int rx_alternatives(RxParse *ps, int16_t cap); /* returns the alts index of the first, -1 on error */

static bool rx_atom(RxParse *ps, RxNode *n) {
    EdRx *rx = ps->rx;
    memset(n, 0, sizeof *n);
    n->min = n->max = 1;
    n->cap = -1;
    char c = *ps->p++;
    switch (c) {
    case '.': n->type = RX_ANY; return true;
    case '^': n->type = RX_BOL; return true;
    case '$': n->type = RX_EOL; return true;
    case '(': {
        int16_t cap = -1;
        if (ps->p[0] == '?' && ps->p[1] == ':') ps->p += 2;
        else if (rx->ncaps + 1 < RX_CAPS) cap = (int16_t)(++rx->ncaps);
        if (++ps->depth > 32) return false;
        int first = rx_alternatives(ps, cap);
        ps->depth--;
        if (first < 0 || *ps->p != ')') return false;
        ps->p++;
        n->type = RX_GROUP;
        n->cap = cap;
        n->alt_first = (uint16_t)first;
        n->alt_count = (uint16_t)(rx->na - (uint32_t)first); /* its own come last, after nested groups' */
        return true;
    }
    case '[': {
        n->type = RX_CLASS;
        bool neg = *ps->p == '^';
        if (neg) ps->p++;
        bool firstc = true;
        while (*ps->p && (*ps->p != ']' || firstc)) {
            firstc = false;
            int a = (unsigned char)*ps->p++;
            if (a == '\\' && *ps->p) {
                bool done;
                set_escape(n->set, *ps->p, &done);
                if (done) {
                    ps->p++;
                    continue;
                }
                a = (unsigned char)*ps->p++;
            }
            int b = a;
            if (ps->p[0] == '-' && ps->p[1] && ps->p[1] != ']') {
                ps->p++;
                b = (unsigned char)*ps->p++;
                if (b == '\\' && *ps->p) b = (unsigned char)*ps->p++;
            }
            for (int k = a; k <= b; k++) set_add(n->set, k);
        }
        if (*ps->p != ']') return false;
        ps->p++;
        if (neg)
            for (int i = 0; i < 32; i++) n->set[i] = (uint8_t)~n->set[i];
        break;
    }
    case '\\': {
        char e = *ps->p;
        if (!e) return false;
        ps->p++;
        if (e == 'b' || e == 'B') {
            n->type = e == 'b' ? RX_WORDB : RX_NWORDB;
            return true;
        }
        bool done;
        n->type = RX_CLASS;
        set_escape(n->set, e, &done);
        if (!done) {
            n->type = RX_CHAR;
            n->c = (uint8_t)e;
        }
        break;
    }
    case 0: case '*': case '+': case '?': case '{': case ')': case '|': return false;
    default: n->type = RX_CHAR; n->c = (uint8_t)c; break;
    }
    if (n->type == RX_CHAR) {
        set_add(n->set, n->c);
        if (rx->icase) set_add(n->set, (unsigned char)lower((char)n->c)), set_add(n->set, toupper(n->c));
        n->type = RX_CLASS;
    } else if (n->type == RX_CLASS && rx->icase) {
        for (int k = 'a'; k <= 'z'; k++)
            if (set_has(n->set, k) || set_has(n->set, k - 32)) set_add(n->set, k), set_add(n->set, k - 32);
    }
    return true;
}

static bool rx_quant(RxParse *ps, RxNode *n) {
    char q = *ps->p;
    if (q == '*') n->min = 0, n->max = 0xffff, ps->p++;
    else if (q == '+') n->min = 1, n->max = 0xffff, ps->p++;
    else if (q == '?') n->min = 0, n->max = 1, ps->p++;
    else if (q == '{' && ps->p[1] >= '0' && ps->p[1] <= '9') {
        char *e;
        unsigned long a = strtoul(ps->p + 1, &e, 10), b = a;
        if (*e == ',') {
            if (e[1] == '}') b = 0xffff, e++;
            else b = strtoul(e + 1, &e, 10);
        }
        if (*e != '}' || a > 1000 || b < a || (b > 1000 && b != 0xffff)) return false;
        n->min = (uint16_t)a, n->max = (uint16_t)b;
        ps->p = e + 1;
    } else {
        return true;
    }
    if (n->type == RX_BOL || n->type == RX_EOL || n->type == RX_WORDB || n->type == RX_NWORDB) return false;
    if (*ps->p == '?') n->lazy = true, ps->p++;
    return true;
}

/* One alternative: atoms up to | or ) or the end. */
static int rx_sequence(RxParse *ps) {
    EdRx *rx = ps->rx;
    RxNode tmp[64];
    uint32_t k = 0;
    while (*ps->p && *ps->p != '|' && *ps->p != ')') {
        if (k >= 64 || !rx_atom(ps, &tmp[k]) || !rx_quant(ps, &tmp[k])) return -1;
        k++;
    }
    if (rx->ns >= RX_MAX_SEQS || rx->nn + k > RX_MAX_NODES) return -1;
    RxSeq *sq = &rx->seqs[rx->ns];
    sq->first = (uint16_t)rx->nn;
    sq->count = (uint16_t)k;
    memcpy(&rx->nodes[rx->nn], tmp, sizeof(RxNode) * k);
    rx->nn += k;
    return (int)rx->ns++;
}

static int rx_alternatives(RxParse *ps, int16_t cap) {
    (void)cap;
    EdRx *rx = ps->rx;
    /* sequences first (nested groups add theirs), then the list */
    int seqs[64];
    int n = 0;
    for (;;) {
        int sq = rx_sequence(ps);
        if (sq < 0 || n >= 64) return -1;
        seqs[n++] = sq;
        if (*ps->p != '|') break;
        ps->p++;
    }
    if (rx->na + (uint32_t)n > RX_MAX_SEQS) return -1;
    int first = (int)rx->na;
    for (int i = 0; i < n; i++) rx->alts[rx->na++] = (uint16_t)seqs[i];
    return first;
}

static bool rx_compile(EdRx *rx, const char *pattern, bool icase) {
    memset(rx, 0, sizeof *rx);
    rx->icase = icase;
    RxParse ps = { rx, pattern, 0 };
    int first = rx_alternatives(&ps, 0);
    rx->ok = first >= 0 && *ps.p == 0;
    rx->top_first = (uint16_t)(first < 0 ? 0 : first);
    rx->top_count = (uint16_t)(first < 0 ? 0 : rx->na - (uint32_t)first);
    return rx->ok;
}

/* Continuations: what follows a node once it matched. */
typedef struct RxCont {
    uint8_t kind;            /* 0 the rest of a sequence, 1 a group's next repetition */
    const RxSeq *seq;
    uint32_t idx;
    const RxNode *group;     /* kind 1 */
    uint32_t done, start;    /* kind 1: repetitions so far, where this one started */
    const struct RxCont *next;
} RxCont;

static bool rx_seq(EdRx *rx, const RxSeq *sq, uint32_t i, uint32_t pos, const RxCont *k);

static bool rx_cont(EdRx *rx, uint32_t pos, const RxCont *k);

/* Tries the group's alternatives once more from pos (repetition `done`). */
static bool rx_group_once(EdRx *rx, const RxNode *g, uint32_t done, uint32_t pos, const RxCont *after) {
    RxCont rep = { .kind = 1, .group = g, .done = done + 1, .start = pos, .next = after };
    for (uint32_t a = 0; a < g->alt_count; a++) {
        const RxSeq *sq = &rx->seqs[rx->alts[g->alt_first + a]];
        if (rx_seq(rx, sq, 0, pos, &rep)) return true;
    }
    return false;
}

/* A group repeated `done` times so far, ending at pos: more, or on. */
static bool rx_group_rep(EdRx *rx, const RxNode *g, uint32_t done, uint32_t pos, uint32_t last_start, const RxCont *after) {
    bool more = done < g->max && !(done > g->min && pos == last_start); /* an empty repetition ends it */
    bool on = done >= g->min;
    if (g->lazy) {
        if (on && rx_cont(rx, pos, after)) return true;
        return more && rx_group_once(rx, g, done, pos, after);
    }
    if (more && rx_group_once(rx, g, done, pos, after)) return true;
    return on && rx_cont(rx, pos, after);
}

static bool rx_cont(EdRx *rx, uint32_t pos, const RxCont *k) {
    if (!k) {
        rx->end = pos;
        return true;
    }
    if (k->kind == 0) return rx_seq(rx, k->seq, k->idx, pos, k->next);
    /* a group repetition ended at pos: capture it, then repeat or go on */
    const RxNode *g = k->group;
    uint32_t save[2] = { 0, 0 };
    if (g->cap > 0) {
        save[0] = rx->cap[g->cap][0], save[1] = rx->cap[g->cap][1];
        rx->cap[g->cap][0] = k->start, rx->cap[g->cap][1] = pos;
    }
    if (rx_group_rep(rx, g, k->done, pos, k->start, k->next)) return true;
    if (g->cap > 0) rx->cap[g->cap][0] = save[0], rx->cap[g->cap][1] = save[1];
    return false;
}

static bool rx_one(const EdRx *rx, const RxNode *n, uint32_t pos) {
    if (pos >= rx->len) return false;
    unsigned char ch = (unsigned char)rx->s[pos];
    return n->type == RX_ANY || set_has(n->set, ch);
}

static bool rx_seq(EdRx *rx, const RxSeq *sq, uint32_t i, uint32_t pos, const RxCont *k) {
    if (++rx->steps > 100000u) return false; /* a pathological pattern: no match rather than a hang */
    if (i == sq->count) return rx_cont(rx, pos, k);
    const RxNode *n = &rx->nodes[sq->first + i];
    switch (n->type) {
    case RX_BOL: return pos == 0 && rx_seq(rx, sq, i + 1, pos, k);
    case RX_EOL: return pos == rx->len && rx_seq(rx, sq, i + 1, pos, k);
    case RX_WORDB:
    case RX_NWORDB: {
        bool a = pos > 0 && rx_word((unsigned char)rx->s[pos - 1]), b = pos < rx->len && rx_word((unsigned char)rx->s[pos]);
        return ((a != b) == (n->type == RX_WORDB)) && rx_seq(rx, sq, i + 1, pos, k);
    }
    case RX_GROUP: {
        RxCont after = { .kind = 0, .seq = sq, .idx = i + 1, .next = k };
        return rx_group_rep(rx, n, 0, pos, UINT32_MAX, &after);
    }
    default: {
        uint32_t c = 0;
        while (c < n->max && rx_one(rx, n, pos + c)) c++;
        if (c < n->min) return false;
        if (n->lazy) {
            for (uint32_t t = n->min; t <= c; t++)
                if (rx_seq(rx, sq, i + 1, pos + t, k)) return true;
        } else {
            for (uint32_t t = c + 1; t-- > n->min;)
                if (rx_seq(rx, sq, i + 1, pos + t, k)) return true;
        }
        return false;
    }
    }
}

/* A match starting exactly at `at`: its length (the first alternative that
 * matches, greedy within it). */
static bool rx_match_at(EdRx *rx, KlyStr l, uint32_t at, uint32_t *len) {
    rx->s = l.ptr;
    rx->len = (uint32_t)l.len;
    rx->steps = 0;
    memset(rx->cap, 0, sizeof rx->cap);
    for (uint32_t a = 0; a < rx->top_count; a++) {
        const RxSeq *sq = &rx->seqs[rx->alts[rx->top_first + a]];
        if (rx_seq(rx, sq, 0, at, NULL)) {
            *len = rx->end - at;
            rx->cap[0][0] = at, rx->cap[0][1] = rx->end;
            return true;
        }
    }
    return false;
}

/* What a search looks for: a literal, or a compiled pattern. */
typedef struct Finder {
    const char *w;
    size_t wn;
    uint32_t flags;
    EdRx *rx; /* ED_CODE_FIND_REGEX */
} Finder;

static bool finder_init(Finder *f, const char *what, uint32_t flags) {
    memset(f, 0, sizeof *f);
    f->w = what;
    f->wn = strlen(what);
    f->flags = flags;
    if (!f->wn || strchr(what, '\n')) return false;
    if (flags & ED_CODE_FIND_REGEX) {
        f->rx = kly_alloc(sizeof *f->rx);
        if (!rx_compile(f->rx, what, !(flags & ED_CODE_FIND_CASE))) {
            kly_free(f->rx);
            f->rx = NULL;
            return false;
        }
    }
    return true;
}

static void finder_free(Finder *f) {
    kly_free(f->rx);
    f->rx = NULL;
}

/* A match starting at `at` in line l, and its length (never empty). */
static bool find_at(Finder *f, KlyStr l, uint32_t at, uint32_t *len) {
    uint32_t n;
    if (f->rx) {
        if (at > l.len || !rx_match_at(f->rx, l, at, &n) || !n) return false;
    } else {
        n = (uint32_t)f->wn;
        if (at + n > l.len) return false;
        if (f->flags & ED_CODE_FIND_CASE) {
            if (memcmp(l.ptr + at, f->w, n) != 0) return false;
        } else {
            for (size_t i = 0; i < n; i++)
                if (lower(l.ptr[at + i]) != lower(f->w[i])) return false;
        }
    }
    if (f->flags & ED_CODE_FIND_WORD) {
        if (at > 0 && ed_code_ident_char(l.ptr[at - 1])) return false;
        if (at + n < l.len && ed_code_ident_char(l.ptr[at + n])) return false;
    }
    *len = n;
    return true;
}

EdCodeFinder *ed_code_finder_new(const char *what, uint32_t flags) {
    Finder *f = kly_alloc(sizeof *f);
    if (!finder_init(f, what, flags)) {
        finder_free(f);
        kly_free(f);
        return NULL;
    }
    return (EdCodeFinder *)f;
}

bool ed_code_finder_at(EdCodeFinder *f, KlyStr line, uint32_t at, uint32_t *len) { return f && find_at((Finder *)f, line, at, len); }

void ed_code_finder_free(EdCodeFinder *f) {
    if (!f) return;
    finder_free((Finder *)f);
    kly_free(f);
}

bool ed_code_regex_valid(const char *pattern) {
    EdRx *rx = kly_alloc(sizeof *rx);
    bool ok = pattern[0] && rx_compile(rx, pattern, false);
    kly_free(rx);
    return ok;
}

bool ed_code_is_match(const EdCodeDoc *d, const char *what, uint32_t flags, EdCodePos a, EdCodePos b) {
    Finder f;
    bool ok = false;
    uint32_t n;
    if (finder_init(&f, what, flags) && a.line == b.line && a.line < d->lines.len && b.col > a.col)
        ok = find_at(&f, lstr(d, a.line), a.col, &n) && a.col + n == b.col;
    finder_free(&f);
    return ok;
}

/* First match in line i starting at or after col (and at or before to). */
static bool find_in(const EdCodeDoc *d, uint32_t i, uint32_t from, uint32_t to, Finder *f, uint32_t *at, uint32_t *len) {
    KlyStr l = lstr(d, i);
    for (uint32_t c = from; c < l.len && c <= to; c++)
        if (find_at(f, l, c, len)) {
            *at = c;
            return true;
        }
    return false;
}

/* Last match in line i starting before `before`. */
static bool rfind_in(const EdCodeDoc *d, uint32_t i, uint32_t before, Finder *f, uint32_t *at, uint32_t *len) {
    KlyStr l = lstr(d, i);
    uint32_t c = (uint32_t)KLY_MIN((size_t)before, l.len);
    while (c-- > 0)
        if (find_at(f, l, c, len)) {
            *at = c;
            return true;
        }
    return false;
}

bool ed_code_find(const EdCodeDoc *d, const char *what, uint32_t flags, EdCodePos from, bool backwards, EdCodePos *a,
                  EdCodePos *b) {
    Finder f;
    if (!finder_init(&f, what, flags)) {
        finder_free(&f);
        return false;
    }
    from = ed_code_clamp(d, from);
    uint32_t n = d->lines.len, at = 0, len = 0;
    bool found = false;
    for (uint32_t k = 0; k <= n && !found; k++) {
        uint32_t i = backwards ? (from.line + n - k % n) % n : (from.line + k) % n;
        bool hit;
        if (!backwards) {
            uint32_t start = k == 0 ? from.col : 0;
            uint32_t to = k == n ? (from.col ? from.col - 1 : 0) : UINT32_MAX;
            if (k == n && from.col == 0) break;
            hit = find_in(d, i, start, to, &f, &at, &len);
        } else {
            uint32_t before = k == 0 ? from.col : UINT32_MAX;
            hit = rfind_in(d, i, before, &f, &at, &len);
            if (hit && k == n && at < from.col) hit = false;
        }
        if (hit) {
            *a = (EdCodePos){ i, at };
            *b = (EdCodePos){ i, at + len };
            found = true;
        }
    }
    finder_free(&f);
    return found;
}

uint32_t ed_code_count(const EdCodeDoc *d, const char *what, uint32_t flags) {
    Finder f;
    uint32_t n = 0;
    if (finder_init(&f, what, flags)) {
        for (uint32_t i = 0; i < d->lines.len; i++) {
            KlyStr l = lstr(d, i);
            uint32_t len;
            for (uint32_t c = 0; c < l.len;) {
                if (find_at(&f, l, c, &len)) n++, c += len;
                else c++;
            }
        }
    }
    finder_free(&f);
    return n;
}

/* The replacement for the match the finder just made: `with`, and with a
 * pattern $0 / $& (the match) and $1 .. $9 (its groups); $$ is a $. */
static void expand(const Finder *f, KlyStr l, const char *with, KlyStrBuf *out) {
    kly_sb_clear(out);
    if (!f->rx) {
        kly_sb_append_c(out, with);
        return;
    }
    for (const char *p = with; *p; p++) {
        if (p[0] == '$' && p[1] == '$') {
            kly_sb_append_char(out, '$');
            p++;
        } else if (p[0] == '$' && ((p[1] >= '0' && p[1] <= '9') || p[1] == '&')) {
            int g = p[1] == '&' ? 0 : p[1] - '0';
            if (g <= f->rx->ncaps && f->rx->cap[g][1] >= f->rx->cap[g][0] && f->rx->cap[g][1] <= l.len)
                kly_sb_append(out, (KlyStr){ l.ptr + f->rx->cap[g][0], f->rx->cap[g][1] - f->rx->cap[g][0] });
            p++;
        } else {
            kly_sb_append_char(out, *p);
        }
    }
}

bool ed_code_replacement(const EdCodeDoc *d, const char *what, uint32_t flags, EdCodePos a, EdCodePos b, const char *with,
                         KlyStrBuf *out) {
    Finder f;
    bool ok = false;
    uint32_t n;
    if (finder_init(&f, what, flags) && a.line == b.line && a.line < d->lines.len) {
        KlyStr l = lstr(d, a.line);
        ok = find_at(&f, l, a.col, &n) && a.col + n == b.col;
        if (ok) expand(&f, l, with, out);
    }
    finder_free(&f);
    return ok;
}

uint32_t ed_code_replace_all(EdCodeDoc *d, const char *what, const char *with, uint32_t flags) {
    Finder f;
    if (!finder_init(&f, what, flags)) {
        finder_free(&f);
        return 0;
    }
    uint32_t n = 0;
    KlyStrBuf rep = { 0 };
    lines_edit_begin(d);
    for (uint32_t i = 0; i < d->lines.len; i++) {
        uint32_t len;
        for (uint32_t c = 0; c < d->lines.data[i].len;) {
            if (find_at(&f, lstr(d, i), c, &len)) {
                expand(&f, lstr(d, i), with, &rep);
                size_t rn = rep.len;
                bool nl = rn && memchr(rep.data, '\n', rn) != NULL;
                ed_code_replace(d, (EdCodePos){ i, c }, (EdCodePos){ i, c + len }, rn ? rep.data : "", rn);
                shift(&d->cur, i, c, -(int)len);
                shift(&d->anchor, i, c, -(int)len);
                if (rn) shift(&d->cur, i, c, (int)rn), shift(&d->anchor, i, c, (int)rn);
                c += (uint32_t)rn;
                n++;
                if (nl) break; /* the rest of this line moved on */
            } else {
                c++;
            }
        }
    }
    kly_sb_free(&rep);
    finder_free(&f);
    d->cur = ed_code_clamp(d, d->cur);
    d->anchor = ed_code_clamp(d, d->anchor);
    ed_code_end(d);
    d->merge_open = false;
    return n;
}

/* ---- C highlighting ---- */

static const char *const k_keywords[] = {
    "auto", "break", "case", "const", "continue", "default", "do", "else", "enum", "extern", "for", "goto", "if",
    "inline", "register", "restrict", "return", "sizeof", "static", "struct", "switch", "typedef", "union",
    "volatile", "while", "true", "false", "NULL", "_Alignas", "_Alignof", "_Atomic", "_Generic", "_Noreturn",
    "_Static_assert", "_Thread_local", "static_assert", "alignof", "alignas",
};
static const char *const k_types[] = {
    "void", "char", "short", "int", "long", "float", "double", "signed", "unsigned", "bool", "_Bool", "size_t",
    "int8_t", "int16_t", "int32_t", "int64_t", "uint8_t", "uint16_t", "uint32_t", "uint64_t", "uintptr_t",
    "intptr_t", "ptrdiff_t",
};

static bool in_list(const char *const *list, size_t n, const char *s, size_t len) {
    for (size_t i = 0; i < n; i++)
        if (strlen(list[i]) == len && memcmp(list[i], s, len) == 0) return true;
    return false;
}

static uint8_t ident_class(const char *s, size_t n, bool after_hash) {
    if (after_hash) return ED_CODE_C_PREPROC;
    if (in_list(k_keywords, KLY_ARRAY_COUNT(k_keywords), s, n)) return ED_CODE_C_KEYWORD;
    if (in_list(k_types, KLY_ARRAY_COUNT(k_types), s, n)) return ED_CODE_C_TYPE;
    if (n > 4 && (memcmp(s, "kly_", 4) == 0 || memcmp(s, "KLY_", 4) == 0)) return ED_CODE_C_API;
    if (n > 3 && memcmp(s, "Kly", 3) == 0 && s[3] >= 'A' && s[3] <= 'Z') return ED_CODE_C_TYPE;
    return ED_CODE_C_TEXT;
}

/* Classifies one C line (out may be NULL); returns whether the next line
 * starts inside a block comment. */
static uint8_t scan_c(KlyStr l, uint8_t in_comment, uint8_t *out) {
    uint32_t i = 0, n = (uint32_t)l.len;
    const char *s = l.ptr;
#define MARK(from, to, c)                                                                          \
    do {                                                                                           \
        if (out) memset(out + (from), (c), (to) - (from));                                         \
    } while (0)
    bool hash_seen = false, directive = false, include = false;
    while (i < n) {
        if (in_comment) {
            uint32_t e = i;
            while (e + 1 < n && !(s[e] == '*' && s[e + 1] == '/')) e++;
            if (e + 1 < n) {
                MARK(i, e + 2, ED_CODE_C_COMMENT);
                i = e + 2;
                in_comment = 0;
            } else {
                MARK(i, n, ED_CODE_C_COMMENT);
                i = n;
            }
            continue;
        }
        char c = s[i];
        if (c == '/' && i + 1 < n && s[i + 1] == '/') {
            MARK(i, n, ED_CODE_C_COMMENT);
            break;
        }
        if (c == '/' && i + 1 < n && s[i + 1] == '*') {
            MARK(i, i + 2, ED_CODE_C_COMMENT);
            i += 2;
            in_comment = 1;
            continue;
        }
        if (c == '"' || c == '\'' || (include && c == '<')) {
            char close = c == '<' ? '>' : c;
            uint32_t e = i + 1;
            while (e < n && s[e] != close) e += s[e] == '\\' && e + 1 < n ? 2 : 1;
            e = KLY_MIN(e + 1, n);
            MARK(i, e, ED_CODE_C_STRING);
            i = e;
            continue;
        }
        if ((c >= '0' && c <= '9') || (c == '.' && i + 1 < n && s[i + 1] >= '0' && s[i + 1] <= '9')) {
            uint32_t e = i + 1;
            while (e < n && (ed_code_ident_char(s[e]) || s[e] == '.' ||
                             ((s[e] == '+' || s[e] == '-') && (s[e - 1] == 'e' || s[e - 1] == 'E' || s[e - 1] == 'p'))))
                e++;
            MARK(i, e, ED_CODE_C_NUMBER);
            i = e;
            continue;
        }
        if (ed_code_ident_char(c)) {
            uint32_t e = i + 1;
            while (e < n && ed_code_ident_char(s[e])) e++;
            uint8_t k = ident_class(s + i, e - i, directive && !hash_seen);
            if (directive && !hash_seen) {
                hash_seen = true;
                include = e - i == 7 && memcmp(s + i, "include", 7) == 0;
            }
            MARK(i, e, k);
            i = e;
            continue;
        }
        if (c == '#') {
            bool first = true;
            for (uint32_t k = 0; k < i; k++) first &= s[k] == ' ' || s[k] == '\t';
            if (first) {
                directive = true;
                MARK(i, i + 1, ED_CODE_C_PREPROC);
                i++;
                continue;
            }
        }
        MARK(i, i + 1, c == ' ' || c == '\t' ? ED_CODE_C_TEXT : ED_CODE_C_PUNCT);
        i++;
    }
#undef MARK
    return in_comment;
}

/* Markdown (the docs view): headings, fenced code as C, `code` spans.
 * State bit 1: inside a fence; bit 0: the C block-comment state there. */
static uint8_t scan_md(KlyStr l, uint8_t state, uint8_t *out) {
    bool fence = l.len >= 3 && memcmp(l.ptr, "```", 3) == 0;
    if (fence) {
        if (out) memset(out, ED_CODE_C_COMMENT, l.len);
        return state & 2 ? 0 : 2;
    }
    if (state & 2) return (uint8_t)(2 | scan_c(l, state & 1, out));
    if (!out) return 0;
    if (l.len && l.ptr[0] == '#') {
        memset(out, ED_CODE_C_HEADING, l.len);
        return 0;
    }
    bool code = false;
    for (uint32_t i = 0; i < l.len; i++) {
        if (l.ptr[i] == '`') {
            out[i] = ED_CODE_C_PUNCT;
            code = !code;
            continue;
        }
        out[i] = code ? ED_CODE_C_STRING : ED_CODE_C_TEXT;
    }
    return 0;
}

static uint8_t scan(KlyStr l, uint8_t st, uint8_t *out, bool md) { return md ? scan_md(l, st, out) : scan_c(l, st, out); }

void ed_code_classify(EdCodeDoc *d, uint32_t line, uint8_t *out, bool markdown) {
    if (line >= d->lines.len) return;
    if (d->hl_state.len < d->lines.len + 1) kly_vec_resize(&d->hl_state, d->lines.len + 1);
    if (d->hl_valid == 0) d->hl_state.data[0] = 0;
    while (d->hl_valid < line) {
        uint32_t i = d->hl_valid;
        d->hl_state.data[i + 1] = scan(lstr(d, i), d->hl_state.data[i], NULL, markdown);
        d->hl_valid++;
    }
    scan(lstr(d, line), d->hl_state.data[line], out, markdown);
}

static bool is_open(char c) { return c == '(' || c == '[' || c == '{'; }
static bool is_close(char c) { return c == ')' || c == ']' || c == '}'; }
static char partner(char c) {
    switch (c) {
    case '(': return ')';
    case ')': return '(';
    case '[': return ']';
    case ']': return '[';
    case '{': return '}';
    default: return '{';
    }
}

bool ed_code_match_bracket(EdCodeDoc *d, EdCodePos *at, EdCodePos *match) {
    EdCodePos p = d->cur;
    KlyStr l = lstr(d, p.line);
    uint8_t *cls = kly_alloc(l.len + 1);
    ed_code_classify(d, p.line, cls, false);
    int found = -1;
    if (p.col > 0 && (is_open(l.ptr[p.col - 1]) || is_close(l.ptr[p.col - 1])) && cls[p.col - 1] == ED_CODE_C_PUNCT)
        found = (int)p.col - 1;
    else if (p.col < l.len && (is_open(l.ptr[p.col]) || is_close(l.ptr[p.col])) && cls[p.col] == ED_CODE_C_PUNCT)
        found = (int)p.col;
    kly_free(cls);
    if (found < 0) return false;
    char c = l.ptr[found], want = partner(c);
    bool fwd = is_open(c);
    int depth = 0;
    uint32_t li = p.line, scanned = 0;
    int col = found;
    for (;;) {
        KlyStr s = lstr(d, li);
        uint8_t *k = kly_alloc(s.len + 1);
        ed_code_classify(d, li, k, false);
        bool done = false;
        if (fwd) {
            for (uint32_t i = (uint32_t)col; i < s.len; i++) {
                if (k[i] != ED_CODE_C_PUNCT) continue;
                if (s.ptr[i] == c) depth++;
                else if (s.ptr[i] == want && --depth == 0) {
                    *match = (EdCodePos){ li, i };
                    done = true;
                    break;
                }
            }
        } else {
            for (int i = col; i >= 0; i--) {
                if (k[i] != ED_CODE_C_PUNCT) continue;
                if (s.ptr[i] == c) depth++;
                else if (s.ptr[i] == want && --depth == 0) {
                    *match = (EdCodePos){ li, (uint32_t)i };
                    done = true;
                    break;
                }
            }
        }
        kly_free(k);
        if (done) {
            *at = (EdCodePos){ p.line, (uint32_t)found };
            return true;
        }
        if (++scanned > 20000) return false;
        if (fwd) {
            if (++li >= d->lines.len) return false;
            col = 0;
        } else {
            if (li == 0) return false;
            li--;
            col = (int)d->lines.data[li].len - 1;
        }
    }
}
