/* Klytotech editor — the UI Layout and UI Preview panels: the project's
 * game UI files (ui/ *.kui layouts, ui/ *.kstyle style sheets; kly/kgui.h).
 *
 * Model. The open file is held as its KDL document (kly/kdl.h): edits
 * change the document and write it back in canonical form, so nodes and
 * properties the editor has no widget for survive; comments don't. A
 * gesture (a drag, typing in a field) changes the document live (the
 * preview follows every frame) and becomes one undo step, holding the
 * file's text before and after, when it ends; the file is written then.
 * API edits are one step each. A change on disk from outside is read back
 * between gestures.
 *
 * Layouts. Widgets are the document's nodes, indexed in depth-first order
 * from 1 (0 = top level). The panel shows them as a tree (add, remove,
 * move up / down) and the selected one's text, id, class, binding (path
 * picker over the editor's component types, format, bind-prop) and inline
 * style properties: typed widgets for kgui's properties (colour pickers,
 * numbers), text for the rest, and an Add property list of every kgui
 * property.
 *
 * Style sheets. Rules are the `style "<selector>"` nodes; a property is a
 * child node (`radius 6`) or a property of the rule (`radius=6`), both
 * read, child nodes written.
 *
 * Preview. A kgui context of its own, with the fonts the game gets (the
 * project's ui/fonts, else the engine's default face, as klyto-player),
 * loads the project's sheets (the open sheet's live text in place of its
 * file) and the layout (the open one, else ui/hud.kui), at a chosen
 * resolution scaled into the panel. Bindings show their field
 * ("Health <health>"): the editor has no running game. Glyphs are shaded
 * from the MSDF atlas on the CPU at the panel's scale into a text layer
 * drawn over the boxes (without a GPU: the editor's font at kgui's size and
 * position). A click selects the widget under it.
 *
 * UI anchors: ui.new_layout, ui.new_style, ui.new.name, ui.new.create,
 * ui.file, ui.tree.<i>, ui.add, ui.add.<kind>, ui.up, ui.down, ui.outdent, ui.delete,
 * ui.text, ui.prop.<key>, ui.prop.remove.<key>, ui.prop_add, ui.bind,
 * ui.bind.pick, ui.format, ui.bind_prop, ui.rule.<i>, ui.rule_add,
 * ui.rule_remove, ui.preview, ui.preview.res. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/assets.h"
#include "kly/ecs.h"
#include "kly/editor_play.h"
#include "kly/editor_ui.h"
#include "kly/editor_undo.h"
#include "kly/fs.h"
#include "kly/kdl.h"
#include "kly/kgui.h"
#include "kly/log.h"
#include "kly/reflect.h"
#include "kly/text.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include <stb_image.h>

/* A picture the preview draws: the source image decoded to RGBA8. */
typedef struct EdUiImage {
    char path[256];
    uint8_t *px;
    uint32_t w, h;
} EdUiImage;

struct EdUi {
    char rel[256];          /* project-relative path of the open file ("" none) */
    bool style;             /* a .kstyle (else a .kui) */
    bool strings;           /* a .kstrings string table (ui/strings/) */
    char new_key[128], new_lang[32];
    bool parsed;            /* the document parsed (else read-only: err) */
    KlyKdlDoc doc;
    char *text;             /* the document's text (live during a gesture) */
    uint64_t disk_hash;     /* the file's bytes as last read or written */
    uint64_t check_frame;
    char err[256];
    uint32_t sel;           /* layout: selected widget; style: selected rule (1-based) */
    char *before;           /* a gesture in progress: the text before it */
    const char *before_label;
    /* field buffers of the selection (refilled when it changes) */
    uint64_t buf_for;
    char buf_text[512], buf_id[128], buf_class[128], buf_bind[256], buf_format[256], buf_entity[64];
    char new_name[64], new_rule[128];
    /* preview */
    KlyEcs *pecs;
    KlyGuiCtx *gui;
    KlyText *fonts;            /* the preview's fonts */
    KlyGuiStrings *pstrings;   /* the preview's string table */
    uint8_t *text_px;          /* the text layer (RGBA8, straight alpha) */
    uint32_t text_w, text_h;
    uint64_t text_hash, text_gen;
    uint64_t built_hash;
    bool preview_open_layout;  /* the preview shows the open layout (selection maps) */
    KlyVec(KlyEntity) map;     /* widget index -> preview node (index 0 unused) */
    char preview_err[256];
    KlyVec(EdUiImage) images; /* image="path" pictures, decoded for the preview (texture = index + 1) */
    KlyStrBuf tree;
    int32_t res;               /* 0 panel size, 1 1280x720, 2 1920x1080, 3 1024x768 */
};

static EdUi *st(KlyEditor *ed) {
    if (!ed->ui) {
        ed->ui = KLY_NEW(EdUi);
        kly_kdl_init(&ed->ui->doc);
        snprintf(ed->ui->buf_entity, sizeof ed->ui->buf_entity, "player");
        ed->ui->res = 1;
    }
    return ed->ui;
}

static void preview_drop(EdUi *u) {
    if (u->gui) kly_gui_destroy(u->gui);
    if (u->pstrings) kly_gui_strings_destroy(u->pstrings);
    u->pstrings = NULL;
    if (u->pecs) kly_ecs_destroy(u->pecs);
    if (u->fonts) kly_text_destroy(u->fonts);
    kly_free(u->text_px);
    u->gui = NULL;
    u->pecs = NULL;
    u->fonts = NULL;
    u->text_px = NULL;
    u->text_w = u->text_h = 0;
    u->text_hash = 0;
    u->built_hash = 0;
    kly_vec_clear(&u->map);
    kly_vec_foreach(EdUiImage, im, &u->images) kly_free(im->px);
    kly_vec_clear(&u->images);
}

void ed_ui_close(KlyEditor *ed) {
    EdUi *u = ed->ui;
    if (!u) return;
    kly_kdl_free(&u->doc);
    kly_kdl_init(&u->doc);
    kly_free(u->text);
    kly_free(u->before);
    u->text = u->before = NULL;
    u->rel[0] = 0;
    u->parsed = false;
    u->sel = 0;
    u->buf_for = 0;
    preview_drop(u);
}

void ed_ui_free(KlyEditor *ed) {
    EdUi *u = ed->ui;
    if (!u) return;
    ed_ui_close(ed);
    kly_kdl_free(&u->doc);
    kly_vec_free(&u->map);
    kly_vec_free(&u->images);
    kly_sb_free(&u->tree);
    kly_free(u);
    ed->ui = NULL;
}

/* ---- files ---- */

static void abs_of(KlyEditor *ed, const char *rel, KlyStrBuf *out) {
    kly_sb_clear(out);
    kly_path_join(out, ed->root, rel);
}

static uint64_t hash_of(const char *s, size_t n) { return kly_hash_bytes(s, n, 0x6b7569ull) | 1u; }

static void serialize(EdUi *u) {
    KlyStrBuf t = { 0 };
    kly_kdl_write(&u->doc.root, &t);
    kly_free(u->text);
    u->text = kly_strdup(kly_sb_cstr(&t));
    kly_sb_free(&t);
}

/* Makes text the open document (when rel is the open file). */
static void adopt_text(EdUi *u, const char *text, size_t n) {
    kly_kdl_free(&u->doc);
    kly_kdl_init(&u->doc);
    u->parsed = kly_kdl_parse(&u->doc, (KlyStr){ text, n });
    if (!u->parsed) snprintf(u->err, sizeof u->err, "line %u: %s (fix the file; the editor won't change it)", u->doc.error_line, u->doc.error);
    else u->err[0] = 0;
    kly_free(u->text);
    u->text = kly_alloc(n + 1);
    memcpy(u->text, text, n);
    u->text[n] = 0;
    u->disk_hash = hash_of(text, n);
    u->buf_for = 0;
}

static bool put_text(KlyEditor *ed, const char *rel, const char *text) {
    KlyStrBuf full = { 0 };
    abs_of(ed, rel, &full);
    bool blocked = false;
    bool ok = ed_files_write(ed, kly_sb_cstr(&full), text, strlen(text), &blocked);
    if (blocked) ed_toast(ed, "%s changed on disk: resolve the prompt first", rel);
    kly_sb_free(&full);
    EdUi *u = ed->ui;
    if (u && !strcmp(u->rel, rel)) {
        if (!u->text || strcmp(u->text, text) != 0) adopt_text(u, text, strlen(text));
        u->disk_hash = hash_of(text, strlen(text));
    }
    return ok;
}

typedef struct UiCmd {
    KlyEditor *ed;
    char rel[256];
    char *before, *after;
} UiCmd;

static void ui_undo(void *d) {
    UiCmd *c = d;
    put_text(c->ed, c->rel, c->before);
}
static void ui_redo(void *d) {
    UiCmd *c = d;
    put_text(c->ed, c->rel, c->after);
}
static void ui_free(void *d) {
    UiCmd *c = d;
    kly_free(c->before);
    kly_free(c->after);
    kly_free(c);
}

/* The document changed since `before`: written, one undo step. Takes before. */
static void commit(KlyEditor *ed, char *before, const char *label) {
    EdUi *u = st(ed);
    serialize(u);
    if (!before || !strcmp(before, u->text)) {
        kly_free(before);
        return;
    }
    char *after = kly_strdup(u->text);
    put_text(ed, u->rel, after);
    UiCmd *c = KLY_NEW(UiCmd);
    c->ed = ed;
    snprintf(c->rel, sizeof c->rel, "%s", u->rel);
    c->before = before;
    c->after = after;
    if (ed->undo) kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = label, .redo = ui_redo, .undo = ui_undo, .free = ui_free, .data = c });
    else ui_free(c);
}

/* A gesture's change this frame (the file is written when it ends). */
static void live(EdUi *u, const char *label) {
    if (!u->before) {
        u->before = kly_strdup(u->text ? u->text : "");
        u->before_label = label;
    }
    serialize(u);
}

static void gesture_end(KlyEditor *ed) {
    EdUi *u = st(ed);
    if (u->before && !igIsAnyItemActive()) {
        char *b = u->before;
        u->before = NULL;
        commit(ed, b, u->before_label);
    }
}

/* API edits: a gesture in progress ends first. */
static bool api_begin(KlyEditor *ed, bool want_style, char **before) {
    EdUi *u = st(ed);
    if (!u->rel[0] || !u->parsed || u->style != want_style || u->strings) return false;
    if (u->before) {
        char *b = u->before;
        u->before = NULL;
        commit(ed, b, u->before_label);
    }
    *before = kly_strdup(u->text ? u->text : "");
    return true;
}

static bool load(KlyEditor *ed, const char *rel) {
    EdUi *u = st(ed);
    KlyStrBuf full = { 0 };
    abs_of(ed, rel, &full);
    size_t n = 0;
    char *text = kly_fs_read(kly_sb_cstr(&full), &n);
    kly_sb_free(&full);
    if (!text) return false;
    ed_ui_close(ed);
    snprintf(u->rel, sizeof u->rel, "%s", rel);
    u->style = kly_str_eq_c(kly_path_extension(kly_str(rel)), "kstyle");
    u->strings = kly_str_eq_c(kly_path_extension(kly_str(rel)), "kstrings");
    adopt_text(u, text, n);
    abs_of(ed, rel, &full);
    ed_files_synced(ed, kly_sb_cstr(&full)); /* the editor holds the disk's content */
    kly_sb_free(&full);
    kly_free(text);
    return true;
}

static void show_panels(KlyEditor *ed) {
    EdPanel *p = ed_find_panel(ed, "UI Layout");
    if (p) {
        p->open = true;
        p->focus = 3;
    }
    p = ed_find_panel(ed, "UI Preview"); /* shares the viewport's dock: not over a running game */
    if (p && kly_editor_play_state(ed) == KLY_PLAY_STOPPED) p->open = true;
}

bool kly_editor_ui_open_file(KlyEditor *ed, const char *project_rel) {
    if (!ed->project || !project_rel) return false;
    KlyStr x = kly_path_extension(kly_str(project_rel));
    if (!kly_str_eq_c(x, "kui") && !kly_str_eq_c(x, "kstyle") && !kly_str_eq_c(x, "kstrings")) return false;
    if (!load(ed, project_rel)) return false;
    show_panels(ed);
    return true;
}

bool ed_ui_open_path(KlyEditor *ed, const char *project_rel) { return kly_editor_ui_open_file(ed, project_rel); }

static bool create_file(KlyEditor *ed, const char *rel, const char *text) {
    if (!ed->project || !rel || !rel[0]) return false;
    KlyStrBuf full = { 0 }, dir = { 0 };
    abs_of(ed, rel, &full);
    bool ok = !kly_fs_exists(kly_sb_cstr(&full));
    if (ok) {
        kly_sb_append(&dir, kly_path_dirname(kly_sb_str(&full)));
        kly_fs_mkdirs(kly_sb_cstr(&dir));
        ok = kly_fs_write(kly_sb_cstr(&full), text, strlen(text));
        if (ok) ed_files_synced(ed, kly_sb_cstr(&full));
    }
    kly_sb_free(&full);
    kly_sb_free(&dir);
    return ok && kly_editor_ui_open_file(ed, rel);
}

bool kly_editor_ui_new_layout(KlyEditor *ed, const char *project_rel) {
    if (!project_rel || !kly_str_eq_c(kly_path_extension(kly_str(project_rel)), "kui")) return false;
    KlyStr stem = kly_path_stem(kly_path_filename(kly_str(project_rel)));
    KlyKdlDoc d;
    kly_kdl_init(&d);
    KlyKdlNode *n = kly_kdl_add(&d, NULL, "box");
    char id[128];
    snprintf(id, sizeof id, "%.*s", KLY_STR_ARG(stem));
    kly_kdl_prop(&d, n, "id", kly_kdl_str(&d, id));
    KlyStrBuf t = { 0 };
    kly_kdl_write(&d.root, &t);
    bool ok = create_file(ed, project_rel, kly_sb_cstr(&t));
    kly_sb_free(&t);
    kly_kdl_free(&d);
    if (ok) st(ed)->sel = 1;
    return ok;
}

bool kly_editor_ui_new_style(KlyEditor *ed, const char *project_rel) {
    if (!project_rel || !kly_str_eq_c(kly_path_extension(kly_str(project_rel)), "kstyle")) return false;
    return create_file(ed, project_rel, "");
}

const char *kly_editor_ui_file(const KlyEditor *ed) { return ed->ui ? ed->ui->rel : ""; }
const char *kly_editor_ui_file_text(const KlyEditor *ed) { return ed->ui && ed->ui->text ? ed->ui->text : ""; }

static void watch_disk(KlyEditor *ed) {
    EdUi *u = ed->ui;
    if (!u || !u->rel[0] || u->before || ed->frame_index - u->check_frame < 60) return;
    u->check_frame = ed->frame_index;
    KlyStrBuf full = { 0 };
    abs_of(ed, u->rel, &full);
    size_t n = 0;
    char *text = kly_fs_read(kly_sb_cstr(&full), &n);
    kly_sb_free(&full);
    if (text && hash_of(text, n) != u->disk_hash) {
        adopt_text(u, text, n);
        abs_of(ed, u->rel, &full);
        ed_files_synced(ed, kly_sb_cstr(&full));
        kly_sb_free(&full);
    }
    kly_free(text);
}

/* ---- the document ---- */

/* Depth-first walk: the node at index (1-based) and its parent. */
typedef struct Walk {
    KlyKdlNode *node, *parent;
} Walk;

static uint32_t walk_all(KlyKdlNode *root, Walk *out, uint32_t cap) {
    KlyVec(Walk) stack = { 0 };
    uint32_t n = 0;
    /* push children in reverse so the first pops first */
    KlyVec(KlyKdlNode *) kids = { 0 };
    for (KlyKdlNode *c = root->first_child; c; c = c->next) kly_vec_push(&kids, c);
    for (uint32_t i = kids.len; i-- > 0;) kly_vec_push(&stack, ((Walk){ kids.data[i], root }));
    while (stack.len) {
        Walk w = stack.data[--stack.len];
        if (out && n < cap) out[n] = w;
        n++;
        kly_vec_clear(&kids);
        for (KlyKdlNode *c = w.node->first_child; c; c = c->next) kly_vec_push(&kids, c);
        for (uint32_t i = kids.len; i-- > 0;) kly_vec_push(&stack, ((Walk){ kids.data[i], w.node }));
    }
    kly_vec_free(&kids);
    kly_vec_free(&stack);
    return n;
}

static bool walk_at(EdUi *u, uint32_t index, Walk *out) {
    if (!index) return false;
    uint32_t n = walk_all(&u->doc.root, NULL, 0);
    if (index > n) return false;
    Walk *all = kly_alloc(sizeof(Walk) * n);
    walk_all(&u->doc.root, all, n);
    *out = all[index - 1];
    kly_free(all);
    return true;
}

static uint32_t index_of(EdUi *u, const KlyKdlNode *node) {
    uint32_t n = walk_all(&u->doc.root, NULL, 0), r = 0;
    Walk *all = kly_alloc(sizeof(Walk) * (n ? n : 1));
    walk_all(&u->doc.root, all, n);
    for (uint32_t i = 0; i < n && !r; i++)
        if (all[i].node == node) r = i + 1;
    kly_free(all);
    return r;
}

static uint32_t depth_of(EdUi *u, uint32_t index) {
    Walk w;
    uint32_t d = 0;
    if (!walk_at(u, index, &w)) return 0;
    while (w.parent != &u->doc.root) {
        d++;
        uint32_t pi = index_of(u, w.parent);
        if (!walk_at(u, pi, &w)) break;
    }
    return d;
}

static KlyKdlValue copy_value(KlyKdlDoc *d, KlyKdlValue v) {
    if (v.type == KLY_KDL_STRING) {
        const char *ann = v.annotation;
        v = kly_kdl_str(d, v.s);
        if (ann) v.annotation = kly_kdl_str(d, ann).s;
    } else if (v.annotation) {
        v.annotation = kly_kdl_str(d, v.annotation).s;
    }
    return v;
}

static bool is_number_text(const char *s) {
    if (!*s) return false;
    char *end;
    strtod(s, &end);
    return *end == 0;
}

/* Values of a property from text. kdl: KDL value text ("16", "\"a\"",
 * "4 8"), else plain: numbers when every space-separated part is one,
 * #true/#false, else one string. Up to cap values; returns the count. */
static uint32_t parse_values(KlyKdlDoc *d, const char *text, bool kdl, KlyKdlValue *out, uint32_t cap) {
    if (kdl) {
        KlyKdlDoc t;
        kly_kdl_init(&t);
        KlyStrBuf s = { 0 };
        kly_sb_appendf(&s, "v %s\n", text);
        uint32_t n = 0;
        if (kly_kdl_parse(&t, kly_sb_str(&s)) && t.root.first_child && !t.root.first_child->next &&
            !t.root.first_child->prop_count && !t.root.first_child->first_child) {
            for (const KlyKdlEntry *e = t.root.first_child->entries; e && n < cap; e = e->next) out[n++] = copy_value(d, e->value);
        }
        kly_sb_free(&s);
        kly_kdl_free(&t);
        if (n) return n;
    } else {
        char buf[512];
        snprintf(buf, sizeof buf, "%s", text);
        uint32_t n = 0;
        bool numbers = true;
        for (char *tok = strtok(buf, " \t"); tok; tok = strtok(NULL, " \t")) {
            if (!is_number_text(tok) || n >= cap) {
                numbers = false;
                break;
            }
            double v = strtod(tok, NULL);
            bool integral = !strpbrk(tok, ".eE") && v >= -9e15 && v <= 9e15;
            out[n++] = integral ? kly_kdl_int((int64_t)v) : kly_kdl_float(v);
        }
        if (numbers && n) return n;
        if (!strcmp(text, "#true") || !strcmp(text, "#false")) {
            out[0] = kly_kdl_bool(text[1] == 't');
            return 1;
        }
    }
    out[0] = kly_kdl_str(d, text);
    return 1;
}

static void value_text(const KlyKdlValue *v, char *out, size_t cap) {
    switch (v->type) {
    case KLY_KDL_STRING: snprintf(out, cap, "%s", v->s); break;
    case KLY_KDL_INT: snprintf(out, cap, "%lld", (long long)v->i); break;
    case KLY_KDL_FLOAT: kly_format_double(v->f, out, cap); break;
    case KLY_KDL_BOOL: snprintf(out, cap, "%s", v->b ? "#true" : "#false"); break;
    default: snprintf(out, cap, "#null"); break;
    }
}

static void remove_entry(KlyKdlNode *n, const char *key) {
    KlyKdlEntry *prev = NULL;
    for (KlyKdlEntry *e = n->entries; e;) {
        KlyKdlEntry *next = e->next;
        bool match = key ? e->key && !strcmp(e->key, key) : e->key == NULL;
        if (match) {
            if (prev) prev->next = next;
            else n->entries = next;
            if (n->entries_tail == e) n->entries_tail = prev;
            if (e->key) n->prop_count--;
            else n->arg_count--;
            if (!key) return; /* the first argument only */
        } else {
            prev = e;
        }
        e = next;
    }
}

static void unlink_child(KlyKdlNode *parent, KlyKdlNode *c) {
    KlyKdlNode *prev = NULL;
    for (KlyKdlNode *k = parent->first_child; k; prev = k, k = k->next) {
        if (k != c) continue;
        if (prev) prev->next = c->next;
        else parent->first_child = c->next;
        if (parent->last_child == c) parent->last_child = prev;
        parent->child_count--;
        c->next = NULL;
        return;
    }
}

static void insert_child(KlyKdlNode *parent, KlyKdlNode *c, uint32_t at) {
    if (at >= parent->child_count || !parent->first_child) {
        if (parent->last_child) parent->last_child->next = c;
        else parent->first_child = c;
        parent->last_child = c;
    } else if (at == 0) {
        c->next = parent->first_child;
        parent->first_child = c;
    } else {
        KlyKdlNode *k = parent->first_child;
        for (uint32_t i = 1; i < at; i++) k = k->next;
        c->next = k->next;
        k->next = c;
    }
    parent->child_count++;
}

static uint32_t child_pos(const KlyKdlNode *parent, const KlyKdlNode *c) {
    uint32_t i = 0;
    for (const KlyKdlNode *k = parent->first_child; k; k = k->next, i++)
        if (k == c) return i;
    return UINT32_MAX;
}

/* A property of a widget (an entry) or of a rule (a child node, else an
 * entry): its values as text, space separated. */
static bool prop_get(const KlyKdlNode *n, bool style, const char *key, char *out, size_t cap) {
    out[0] = 0;
    if (style) {
        kly_kdl_foreach_child(n, c) {
            if (strcmp(c->name, key) != 0) continue;
            size_t len = 0;
            for (const KlyKdlEntry *e = c->entries; e; e = e->next) {
                if (e->key) continue;
                char v[256];
                value_text(&e->value, v, sizeof v);
                len += (size_t)snprintf(out + len, len < cap ? cap - len : 0, "%s%s", len ? " " : "", v);
                if (len >= cap) break;
            }
            return true;
        }
    }
    const KlyKdlValue *v = kly_kdl_get_prop(n, key);
    if (!v) return false;
    value_text(v, out, cap);
    return true;
}

static void prop_set(KlyKdlDoc *d, KlyKdlNode *n, bool style, const char *key, const char *value, bool kdl) {
    KlyKdlValue vals[8];
    uint32_t nv = value ? parse_values(d, value, kdl, vals, 8) : 0;
    if (style) {
        /* the child form; a property of the same name goes */
        remove_entry(n, key);
        KlyKdlNode *found = NULL;
        for (KlyKdlNode *c = n->first_child, *next; c; c = next) {
            next = c->next;
            if (strcmp(c->name, key) != 0) continue;
            if (!found && value) found = c;
            else unlink_child(n, c);
        }
        if (!value) return;
        if (!found) found = kly_kdl_add(d, n, key);
        found->entries = found->entries_tail = NULL;
        found->arg_count = found->prop_count = 0;
        for (uint32_t i = 0; i < nv; i++) kly_kdl_arg(d, found, vals[i]);
        return;
    }
    if (!value) {
        remove_entry(n, key);
        return;
    }
    KlyKdlValue v = vals[0];
    if (nv > 1) v = kly_kdl_str(d, value); /* "4 8": kgui splits the string */
    kly_kdl_prop(d, n, key, v);
}

/* The first argument (a widget's text; a rule's selector). */
static void arg_set(KlyKdlDoc *d, KlyKdlNode *n, const char *text) {
    remove_entry(n, NULL);
    if (!text) return;
    KlyKdlEntry *e = KLY_ARENA_NEW(&d->arena, KlyKdlEntry);
    e->value = kly_kdl_str(d, text);
    e->next = n->entries;
    n->entries = e;
    if (!n->entries_tail) n->entries_tail = e;
    n->arg_count++;
}

static bool is_container(const char *kind) {
    return !strcmp(kind, "box") || !strcmp(kind, "button") || !strcmp(kind, "list") || !strcmp(kind, "scroll");
}

/* ---- layout API ---- */

uint32_t kly_editor_layout_count(const KlyEditor *ed) {
    EdUi *u = ed->ui;
    return u && u->parsed && !u->style && !u->strings ? walk_all(&u->doc.root, NULL, 0) : 0;
}

static uint32_t add_node(EdUi *u, uint32_t parent, const char *kind, uint32_t at) {
    KlyGuiKind k;
    if (!kind || !kly_gui_kind_from_name(kind, &k)) return 0;
    KlyKdlNode *p = &u->doc.root;
    Walk w;
    if (parent) {
        if (!walk_at(u, parent, &w) || !is_container(w.node->name)) return 0;
        p = w.node;
    }
    KlyKdlNode *n = kly_kdl_add(&u->doc, p, kind);
    if (at < p->child_count - 1) {
        unlink_child(p, n);
        insert_child(p, n, at);
    }
    return index_of(u, n);
}

uint32_t kly_editor_layout_add(KlyEditor *ed, uint32_t parent, const char *kind, uint32_t at) {
    char *before;
    if (!api_begin(ed, false, &before)) return 0;
    EdUi *u = ed->ui;
    uint32_t i = add_node(u, parent, kind, at);
    if (i) u->sel = i;
    commit(ed, before, "Add widget");
    return i;
}

static bool remove_node(EdUi *u, uint32_t node) {
    Walk w;
    if (!walk_at(u, node, &w)) return false;
    unlink_child(w.parent, w.node);
    u->sel = 0;
    return true;
}

bool kly_editor_layout_remove(KlyEditor *ed, uint32_t node) {
    char *before;
    if (!api_begin(ed, false, &before)) return false;
    bool ok = remove_node(ed->ui, node);
    commit(ed, before, "Remove widget");
    return ok;
}

static uint32_t move_node(EdUi *u, uint32_t node, int32_t delta) {
    Walk w;
    if (!walk_at(u, node, &w)) return 0;
    uint32_t pos = child_pos(w.parent, w.node);
    int64_t to = (int64_t)pos + delta;
    if (to < 0) to = 0;
    if (to >= (int64_t)w.parent->child_count) to = (int64_t)w.parent->child_count - 1;
    unlink_child(w.parent, w.node);
    insert_child(w.parent, w.node, (uint32_t)to);
    uint32_t i = index_of(u, w.node);
    if (u->sel == node) u->sel = i;
    return i;
}

uint32_t kly_editor_layout_move(KlyEditor *ed, uint32_t node, int32_t delta) {
    char *before;
    if (!api_begin(ed, false, &before)) return 0;
    uint32_t i = move_node(ed->ui, node, delta);
    commit(ed, before, "Move widget");
    return i;
}

static bool is_within(const KlyKdlNode *node, const KlyKdlNode *maybe_child) {
    if (node == maybe_child) return true;
    for (const KlyKdlNode *c = node->first_child; c; c = c->next)
        if (is_within(c, maybe_child)) return true;
    return false;
}

static uint32_t reparent_node(EdUi *u, uint32_t node, uint32_t parent, uint32_t at) {
    Walk w, pw;
    if (!walk_at(u, node, &w)) return 0;
    KlyKdlNode *p = &u->doc.root;
    if (parent) {
        if (!walk_at(u, parent, &pw) || !is_container(pw.node->name) || is_within(w.node, pw.node)) return 0;
        p = pw.node;
    }
    unlink_child(w.parent, w.node);
    insert_child(p, w.node, at);
    uint32_t i = index_of(u, w.node);
    if (u->sel == node) u->sel = i;
    return i;
}

uint32_t kly_editor_layout_reparent(KlyEditor *ed, uint32_t node, uint32_t parent, uint32_t at) {
    char *before;
    if (!api_begin(ed, false, &before)) return 0;
    uint32_t i = reparent_node(ed->ui, node, parent, at);
    commit(ed, before, "Move widget");
    return i;
}

/* Edit > Delete (Del) with UI Layout or UI Preview focused: the selected
 * widget (or style rule, or nothing), never the selected entity. */
bool ed_ui_delete_focused(KlyEditor *ed) {
    EdUi *u = ed->ui;
    if (!u || (strcmp(ed->focused_panel, "UI Layout") != 0 && strcmp(ed->focused_panel, "UI Preview") != 0)) return false;
    if (u->rel[0] && u->parsed && !u->strings && u->sel) {
        if (!u->style) {
            kly_editor_layout_remove(ed, u->sel);
        } else {
            uint32_t i = 0;
            kly_kdl_foreach_child(&u->doc.root, r) {
                if (++i != u->sel || strcmp(r->name, "style") != 0) continue;
                const char *sel = kly_kdl_as_str(kly_kdl_get_arg(r, 0), NULL);
                if (sel) kly_editor_style_remove_rule(ed, sel);
                break;
            }
        }
    }
    return true;
}

bool kly_editor_layout_set(KlyEditor *ed, uint32_t node, const char *key, const char *value) {
    char *before;
    if (!key || !key[0] || !api_begin(ed, false, &before)) return false;
    EdUi *u = ed->ui;
    Walk w;
    bool ok = walk_at(u, node, &w);
    if (ok) prop_set(&u->doc, w.node, false, key, value, true);
    u->buf_for = 0;
    commit(ed, before, "Widget property");
    return ok;
}

bool kly_editor_layout_set_text(KlyEditor *ed, uint32_t node, const char *text) {
    char *before;
    if (!api_begin(ed, false, &before)) return false;
    EdUi *u = ed->ui;
    Walk w;
    bool ok = walk_at(u, node, &w);
    if (ok) arg_set(&u->doc, w.node, text);
    u->buf_for = 0;
    commit(ed, before, "Widget text");
    return ok;
}

bool kly_editor_layout_bind(KlyEditor *ed, uint32_t node, const char *path, const char *format) {
    char *before;
    if (!api_begin(ed, false, &before)) return false;
    EdUi *u = ed->ui;
    Walk w;
    bool ok = walk_at(u, node, &w);
    if (ok) {
        if (path && path[0]) kly_kdl_prop(&u->doc, w.node, "bind", kly_kdl_str(&u->doc, path));
        else remove_entry(w.node, "bind"), remove_entry(w.node, "bind-prop");
        if (path && path[0] && format && format[0]) kly_kdl_prop(&u->doc, w.node, "format", kly_kdl_str(&u->doc, format));
        else remove_entry(w.node, "format");
    }
    u->buf_for = 0;
    commit(ed, before, "Widget binding");
    return ok;
}

uint32_t kly_editor_layout_by_id(const KlyEditor *ed, const char *id) {
    EdUi *u = ed->ui;
    if (!u || !u->parsed || !id) return 0;
    uint32_t n = walk_all(&u->doc.root, NULL, 0), r = 0;
    Walk *all = kly_alloc(sizeof(Walk) * (n ? n : 1));
    walk_all(&u->doc.root, all, n);
    for (uint32_t i = 0; i < n && !r; i++) {
        const char *v = kly_kdl_as_str(kly_kdl_get_prop(all[i].node, "id"), NULL);
        if (v && !strcmp(v, id)) r = i + 1;
    }
    kly_free(all);
    return r;
}

void kly_editor_layout_select(KlyEditor *ed, uint32_t node) {
    st(ed)->sel = node;
    ed->ui->buf_for = 0;
}
uint32_t kly_editor_layout_selected(const KlyEditor *ed) { return ed->ui ? ed->ui->sel : 0; }

/* ---- style API ---- */

static KlyKdlNode *rule_of(EdUi *u, const char *selector, bool create) {
    for (KlyKdlNode *c = u->doc.root.first_child; c; c = c->next) {
        const char *s = kly_kdl_as_str(kly_kdl_get_arg(c, 0), NULL);
        if (!strcmp(c->name, "style") && s && !strcmp(s, selector)) return c;
    }
    if (!create) return NULL;
    KlyKdlNode *n = kly_kdl_add(&u->doc, NULL, "style");
    kly_kdl_arg(&u->doc, n, kly_kdl_str(&u->doc, selector));
    return n;
}

static uint32_t rule_index(EdUi *u, const KlyKdlNode *r) {
    uint32_t i = 1;
    for (KlyKdlNode *c = u->doc.root.first_child; c; c = c->next, i++)
        if (c == r) return i;
    return 0;
}

bool kly_editor_style_set(KlyEditor *ed, const char *selector, const char *prop, const char *value) {
    char *before;
    if (!selector || !selector[0] || !prop || !prop[0] || !api_begin(ed, true, &before)) return false;
    EdUi *u = ed->ui;
    KlyKdlNode *r = rule_of(u, selector, value != NULL);
    if (r) {
        prop_set(&u->doc, r, true, prop, value, true);
        u->sel = rule_index(u, r);
    }
    commit(ed, before, "Style property");
    return r != NULL;
}

bool kly_editor_style_remove_rule(KlyEditor *ed, const char *selector) {
    char *before;
    if (!selector || !api_begin(ed, true, &before)) return false;
    EdUi *u = ed->ui;
    KlyKdlNode *r = rule_of(u, selector, false);
    if (r) unlink_child(&u->doc.root, r);
    u->sel = 0;
    commit(ed, before, "Remove style rule");
    return r != NULL;
}

/* ---- preview ---- */

/* "Health {0:.0}" with path "player.JacVitals.health": "Health <health>". */
static void placeholder(const char *format, const char *path, char *out, size_t cap) {
    const char *field = strrchr(path, '.');
    field = field ? field + 1 : path;
    if (!format || !format[0] || format[0] == '@') {
        snprintf(out, cap, "<%s>", field);
        return;
    }
    size_t n = 0;
    for (const char *p = format; *p && n + 1 < cap;) {
        if (p[0] == '{' && p[1] == '0') {
            const char *e = strchr(p, '}');
            if (e) {
                n += (size_t)snprintf(out + n, cap - n, "<%s>", field);
                if (n >= cap) n = cap - 1;
                p = e + 1;
                continue;
            }
        }
        out[n++] = *p++;
    }
    out[n] = 0;
}

static void collect_ui_files(KlyEditor *ed, KlyPathList *out, const char *ext) {
    KlyStrBuf dir = { 0 };
    abs_of(ed, "ui", &dir);
    KlyPathList names = { 0 };
    if (kly_fs_list(kly_sb_cstr(&dir), &names)) {
        kly_vec_foreach(char *, n, &names) {
            if (!kly_str_eq_c(kly_path_extension(kly_str(*n)), ext)) continue;
            char rel[300];
            snprintf(rel, sizeof rel, "ui/%s", *n);
            kly_vec_push(out, kly_strdup(rel));
        }
    }
    kly_fs_list_free(&names);
    kly_sb_free(&dir);
}

/* ui/strings/ *.kstrings, project-relative, sorted. */
static void collect_strings(KlyEditor *ed, KlyPathList *out) {
    KlyStrBuf dir = { 0 };
    abs_of(ed, "ui/strings", &dir);
    KlyPathList names = { 0 };
    if (kly_fs_list(kly_sb_cstr(&dir), &names)) {
        kly_vec_foreach(char *, n, &names) {
            if (!kly_str_eq_c(kly_path_extension(kly_str(*n)), "kstrings")) continue;
            char rel[300];
            snprintf(rel, sizeof rel, "ui/strings/%s", *n);
            kly_vec_push(out, kly_strdup(rel));
        }
    }
    kly_fs_list_free(&names);
    kly_sb_free(&dir);
}

static void tree_line(EdUi *u, KlyEntity e, uint32_t depth) {
    const char *id = kly_gui_id(u->gui, e), *text = kly_gui_text(u->gui, e);
    KlyGuiRect r = kly_gui_rect(u->gui, e);
    kly_sb_appendf(&u->tree, "%u %s #%s \"%s\" %.0f %.0f %.0f %.0f\n", depth, kly_gui_kind_name(kly_gui_node_kind(u->gui, e)),
                   id ? id : "", text ? text : "", (double)r.x, (double)r.y, (double)r.w, (double)r.h);
}

static void map_tree(EdUi *u, KlyEntity e, uint32_t depth, bool lines) {
    KlyVec(KlyEntity) stack = { 0 };
    KlyVec(uint32_t) depths = { 0 };
    kly_vec_push(&stack, e);
    kly_vec_push(&depths, depth);
    while (stack.len) {
        KlyEntity n = stack.data[--stack.len];
        uint32_t d = depths.data[--depths.len];
        if (lines) tree_line(u, n, d);
        else kly_vec_push(&u->map, n);
        for (uint32_t i = kly_gui_child_count(u->gui, n); i-- > 0;) {
            kly_vec_push(&stack, kly_gui_child(u->gui, n, i));
            kly_vec_push(&depths, d + 1);
        }
    }
    kly_vec_free(&stack);
    kly_vec_free(&depths);
}

/* The project's ui/fonts/ *.ttf|otf (sorted, a fallback chain, as the
 * runtime loads them), else the engine's default face. hash: their names
 * and times (a change rebuilds the preview). */
static uint64_t preview_font_hash(KlyEditor *ed, KlyPathList *files) {
    KlyStrBuf dir = { 0 };
    abs_of(ed, "ui/fonts", &dir);
    KlyPathList names = { 0 };
    uint64_t h = 0x666f6e74ull;
    if (kly_fs_list(kly_sb_cstr(&dir), &names)) {
        kly_vec_foreach(char *, n, &names) {
            KlyStr ext = kly_path_extension(kly_str(*n));
            if (!kly_str_eq_c(ext, "ttf") && !kly_str_eq_c(ext, "otf")) continue;
            KlyStrBuf p = { 0 };
            kly_path_join(&p, kly_sb_cstr(&dir), *n);
            uint64_t mtime = kly_fs_mtime(kly_sb_cstr(&p));
            h = kly_hash_bytes(*n, strlen(*n), h);
            h = kly_hash_bytes(&mtime, sizeof mtime, h);
            if (files) kly_vec_push(files, kly_strdup(kly_sb_cstr(&p)));
            kly_sb_free(&p);
        }
    }
    kly_fs_list_free(&names);
    kly_sb_free(&dir);
    return h;
}

static KlyText *preview_fonts(KlyEditor *ed) {
    KlyPathList files = { 0 };
    preview_font_hash(ed, &files);
    KlyText *t = kly_text_create(NULL);
    KlyVec(uint32_t) faces = { 0 };
    kly_vec_foreach(char *, f, &files) {
        size_t n = 0;
        char *data = kly_fs_read(*f, &n);
        uint32_t face = data ? kly_text_face_add(t, data, n, 0) : KLY_TEXT_INVALID;
        if (face != KLY_TEXT_INVALID) kly_vec_push(&faces, face);
        else kly_log_warn("UI Preview: font %s did not load", *f);
        kly_free(data);
    }
    if (faces.len) kly_text_font_add(t, "default", faces.data, faces.len);
    else kly_text_add_default_font(t);
    kly_vec_free(&faces);
    kly_fs_list_free(&files);
    return t;
}

/* image="path" in the preview: the picture decoded from its source file
 * (drawn with the text layer; see text_layer), sized as the game sizes it
 * (the cooked image's size, else the source's). */
static bool preview_image(void *user, const char *path, uint32_t *texture, float *w, float *h) {
    KlyEditor *ed = user;
    EdUi *u = ed->ui;
    KlyAssetDb *db = kly_editor_assets(ed);
    uint64_t guid = db ? kly_assets_find(db, path) : 0;
    bool ok = false;
    KlyMappedFile f;
    if (guid && kly_assets_map(db, guid, &f)) {
        KlyImageView v;
        ok = kly_cooked_image_view(f.data, f.size, &v) && v.info;
        if (ok) {
            *w = (float)v.info->width;
            *h = (float)v.info->height;
        }
        kly_cooked_unmap(&f);
    }
    *texture = 0;
    if (!u) return ok;
    for (uint32_t i = 0; i < u->images.len; i++)
        if (!strcmp(u->images.data[i].path, path)) {
            *texture = i + 1;
            if (!ok) *w = (float)u->images.data[i].w, *h = (float)u->images.data[i].h;
            return true;
        }
    KlyStrBuf full = { 0 };
    kly_sb_appendf(&full, "%s/assets/%s", ed->root, path);
    size_t n = 0;
    char *data = kly_fs_read(kly_sb_cstr(&full), &n);
    kly_sb_free(&full);
    int iw = 0, ih = 0, comp = 0;
    stbi_uc *px = data && n < INT32_MAX ? stbi_load_from_memory((const stbi_uc *)data, (int)n, &iw, &ih, &comp, 4) : NULL;
    kly_free(data);
    if (px && iw > 0 && ih > 0 && iw <= 8192 && ih <= 8192) {
        EdUiImage im = { .w = (uint32_t)iw, .h = (uint32_t)ih };
        snprintf(im.path, sizeof im.path, "%s", path);
        im.px = kly_alloc((size_t)iw * (size_t)ih * 4);
        memcpy(im.px, px, (size_t)iw * (size_t)ih * 4);
        kly_vec_push(&u->images, im);
        *texture = u->images.len;
        if (!ok) *w = (float)iw, *h = (float)ih;
        ok = true;
    }
    if (px) stbi_image_free(px);
    return ok;
}

/* (Re)builds the preview context when the sheets or the layout changed. */
static void preview_build(KlyEditor *ed) {
    EdUi *u = st(ed);
    KlyPathList sheets = { 0 };
    collect_ui_files(ed, &sheets, "kstyle");
    KlyVec(char *) texts = { 0 };
    uint64_t h = 0x70726576ull;
    kly_vec_foreach(char *, rel, &sheets) {
        char *t = NULL;
        if (u->style && !strcmp(*rel, u->rel)) t = kly_strdup(u->text ? u->text : "");
        else {
            KlyStrBuf full = { 0 };
            abs_of(ed, *rel, &full);
            t = kly_fs_read(kly_sb_cstr(&full), NULL);
            kly_sb_free(&full);
        }
        if (!t) t = kly_strdup("");
        h = kly_hash_bytes(*rel, strlen(*rel), h);
        h = kly_hash_bytes(t, strlen(t), h);
        kly_vec_push(&texts, t);
    }
    char *layout = NULL;
    const char *layout_name = "ui/hud.kui";
    u->preview_open_layout = u->rel[0] && !u->style && !u->strings;
    if (u->preview_open_layout) {
        layout = kly_strdup(u->text ? u->text : "");
        layout_name = u->rel;
    } else {
        KlyStrBuf full = { 0 };
        abs_of(ed, layout_name, &full);
        layout = kly_fs_read(kly_sb_cstr(&full), NULL);
        kly_sb_free(&full);
    }
    h = layout ? kly_hash_bytes(layout, strlen(layout), h ^ 1) : h;
    h = kly_hash_bytes(layout_name, strlen(layout_name), h);
    h ^= preview_font_hash(ed, NULL);
    /* string tables: the reference language (en, else the first), and the
     * open table over it (its live text), as the game resolves loc keys */
    KlyPathList tables = { 0 };
    collect_strings(ed, &tables);
    KlyVec(char *) table_texts = { 0 };
    const char *ref = NULL;
    kly_vec_foreach(char *, f, &tables) if (!strcmp(*f, "ui/strings/en.kstrings")) ref = *f;
    if (!ref && tables.len) ref = tables.data[0];
    if (ref && !(u->strings && !strcmp(ref, u->rel))) {
        KlyStrBuf full = { 0 };
        abs_of(ed, ref, &full);
        char *t = kly_fs_read(kly_sb_cstr(&full), NULL);
        kly_sb_free(&full);
        if (t) kly_vec_push(&table_texts, t);
    }
    if (u->strings && u->text) kly_vec_push(&table_texts, kly_strdup(u->text));
    kly_vec_foreach(char *, t, &table_texts) h = kly_hash_bytes(*t, strlen(*t), h ^ 7);
    if (h != u->built_hash || !u->gui) {
        preview_drop(u);
        u->built_hash = h;
        u->preview_err[0] = 0;
        u->pecs = kly_ecs_create(&(KlyEcsDesc){ 0 });
        u->fonts = preview_fonts(ed);
        u->gui = kly_gui_create(&(KlyGuiDesc){ .ecs = u->pecs, .fonts = kly_text_backend(u->fonts) });
        kly_gui_set_image_resolver(u->gui, preview_image, ed);
        if (table_texts.len) {
            u->pstrings = kly_gui_strings_create("en", NULL);
            kly_vec_foreach(char *, t, &table_texts) kly_gui_strings_load(u->pstrings, kly_str(*t));
            kly_gui_set_strings(u->gui, u->pstrings);
        }
        for (uint32_t i = 0; i < texts.len; i++) {
            if (!kly_gui_load_style(u->gui, kly_str(texts.data[i]), sheets.data[i]) && texts.data[i][0])
                snprintf(u->preview_err, sizeof u->preview_err, "%s has errors (see the Console)", sheets.data[i]);
        }
        KlyKdlDoc d;
        kly_kdl_init(&d);
        if (layout && kly_kdl_parse(&d, kly_str(layout))) {
            /* bindings show their field: no game runs in the editor */
            uint32_t n = walk_all(&d.root, NULL, 0);
            Walk *all = kly_alloc(sizeof(Walk) * (n ? n : 1));
            walk_all(&d.root, all, n);
            for (uint32_t i = 0; i < n; i++) {
                KlyKdlNode *node = all[i].node;
                const char *bind = kly_kdl_as_str(kly_kdl_get_prop(node, "bind"), NULL);
                if (!bind) continue;
                const char *bp = kly_kdl_as_str(kly_kdl_get_prop(node, "bind-prop"), "text");
                char ph[256];
                placeholder(kly_kdl_as_str(kly_kdl_get_prop(node, "format"), NULL), bind, ph, sizeof ph);
                char bind_copy[256];
                snprintf(bind_copy, sizeof bind_copy, "%s", bind);
                remove_entry(node, "bind");
                remove_entry(node, "bind-prop");
                remove_entry(node, "format");
                if (!strcmp(bp, "text") && (!strcmp(node->name, "text") || !strcmp(node->name, "button"))) arg_set(&d, node, ph);
            }
            KlyStrBuf t = { 0 };
            kly_kdl_write(&d.root, &t);
            kly_gui_load_kui(u->gui, KLY_ENTITY_NULL, kly_sb_str(&t));
            kly_sb_free(&t);
            kly_vec_push(&u->map, KLY_ENTITY_NULL); /* index 0 */
            for (uint32_t i = 0; i < kly_gui_root_count(u->gui); i++) map_tree(u, kly_gui_root(u->gui, i), 0, false);
            if (u->map.len != n + 1) {
                snprintf(u->preview_err, sizeof u->preview_err, "%s didn't load whole (see the Console)", layout_name);
                if (u->map.len > n + 1) u->map.len = n + 1;
            }
            kly_free(all);
        } else if (layout) {
            snprintf(u->preview_err, sizeof u->preview_err, "%s: line %u: %s", layout_name, d.error_line, d.error);
        }
        kly_kdl_free(&d);
    }
    kly_vec_foreach(char *, t, &texts) kly_free(*t);
    kly_vec_free(&texts);
    kly_vec_foreach(char *, t, &table_texts) kly_free(*t);
    kly_vec_free(&table_texts);
    kly_fs_list_free(&tables);
    kly_fs_list_free(&sheets);
    kly_free(layout);
}

static void preview_size(EdUi *u, float avail_w, float avail_h, float *w, float *h) {
    static const float sizes[4][2] = { { 0, 0 }, { 1280, 720 }, { 1920, 1080 }, { 1024, 768 } };
    if (u->res <= 0 || u->res > 3) {
        *w = KLY_MAX(avail_w, 64.0f);
        *h = KLY_MAX(avail_h, 64.0f);
    } else {
        *w = sizes[u->res][0];
        *h = sizes[u->res][1];
    }
}

static void preview_update(KlyEditor *ed, float w, float h) {
    EdUi *u = st(ed);
    preview_build(ed);
    if (!u->gui) return;
    kly_gui_set_viewport(u->gui, w, h, (KlyGuiInsets){ 0 });
    kly_gui_update(u->gui, 1.0f / 60.0f); /* presentation only */
    kly_sb_clear(&u->tree);
    for (uint32_t i = 0; i < kly_gui_root_count(u->gui); i++) map_tree(u, kly_gui_root(u->gui, i), 0, true);
}

const char *kly_editor_ui_preview_tree(KlyEditor *ed) {
    EdUi *u = st(ed);
    if (!ed->project) return "";
    float w, h;
    preview_size(u, 1280, 720, &w, &h);
    preview_update(ed, w, h);
    return kly_sb_cstr(&u->tree);
}

/* "Over" in straight alpha. */
static void text_blend(uint8_t *p, uint32_t rgba, float cover) {
    float a = (float)(rgba & 0xFF) / 255.0f * cover;
    if (a <= 0) return;
    float da = (float)p[3] / 255.0f, oa = a + da * (1 - a);
    float c[3] = { (float)(rgba >> 24), (float)((rgba >> 16) & 0xFF), (float)((rgba >> 8) & 0xFF) };
    for (int i = 0; i < 3; i++) p[i] = (uint8_t)lroundf((c[i] * a + (float)p[i] * da * (1 - a)) / oa);
    p[3] = (uint8_t)lroundf(255.0f * oa);
}

/* The glyphs of the draw list shaded from the atlas at scale s into an
 * image of the panel's size (as the runtime's reference rasteriser does),
 * redrawn when they or the scale change. 0 without a GPU. */
static uint64_t text_layer(KlyEditor *ed, const KlyGuiDrawList *gl, float s, ImVec2 size) {
    EdUi *u = st(ed);
    if (!ed->gpu || !u->fonts) return 0;
    uint32_t w = (uint32_t)ceilf(size.x), h = (uint32_t)ceilf(size.y);
    if (!w || !h || w > 8192 || h > 8192) return 0;
    uint64_t hash = kly_hash_bytes(&s, sizeof s, (uint64_t)w << 32 | h);
    hash = kly_hash_bytes(&u->images.len, sizeof u->images.len, hash);
    kly_vec_foreach(const KlyGuiBatch, b, &gl->batches) {
        if (b->surface != 0) continue;
        if (b->texture && b->texture <= u->images.len) { /* pictures */
            hash = kly_hash_bytes(b, sizeof *b, hash);
            for (uint32_t i = b->first; i < b->first + b->count && i < gl->quads.len; i++)
                hash = kly_hash_bytes(&gl->quads.data[i], sizeof gl->quads.data[i], hash);
            continue;
        }
        if (b->texture < KLY_TEXT_TEXTURE_BASE) continue;
        hash = kly_hash_bytes(b, sizeof *b, hash);
        for (uint32_t i = b->first; i < b->first + b->count && i < gl->quads.len; i++)
            if (gl->quads.data[i].flags & KLY_GUI_QUAD_GLYPH) hash = kly_hash_bytes(&gl->quads.data[i], sizeof gl->quads.data[i], hash);
    }
    if (hash != u->text_hash || w != u->text_w || h != u->text_h || !u->text_px) {
        if (w != u->text_w || h != u->text_h || !u->text_px) {
            kly_free(u->text_px);
            u->text_px = kly_alloc((size_t)w * h * 4);
            u->text_w = w;
            u->text_h = h;
        }
        memset(u->text_px, 0, (size_t)w * h * 4);
        /* pictures first (bilinear, tinted), the glyphs over them */
        kly_vec_foreach(const KlyGuiBatch, b, &gl->batches) {
            if (b->surface != 0 || !b->texture || b->texture > u->images.len) continue;
            const EdUiImage *im = &u->images.data[b->texture - 1];
            float cx0 = b->clip.x * s, cy0 = b->clip.y * s, cx1 = (b->clip.x + b->clip.w) * s, cy1 = (b->clip.y + b->clip.h) * s;
            for (uint32_t i = b->first; i < b->first + b->count && i < gl->quads.len; i++) {
                const KlyGuiQuad *q = &gl->quads.data[i];
                if (!(q->flags & KLY_GUI_QUAD_TEXTURED) || (q->flags & (KLY_GUI_QUAD_SOLID | KLY_GUI_QUAD_GLYPH))) continue;
                float x0 = q->x0 * s, y0 = q->y0 * s, x1 = q->x1 * s, y1 = q->y1 * s, qw = x1 - x0, qh = y1 - y0;
                if (!(qw > 0) || !(qh > 0)) continue;
                int ix0 = (int)floorf(fmaxf(fmaxf(x0, cx0), 0)), iy0 = (int)floorf(fmaxf(fmaxf(y0, cy0), 0));
                int ix1 = (int)ceilf(fminf(fminf(x1, cx1), (float)w)), iy1 = (int)ceilf(fminf(fminf(y1, cy1), (float)h));
                float tr = (float)(q->color >> 24) / 255.0f, tg = (float)((q->color >> 16) & 0xff) / 255.0f,
                      tb = (float)((q->color >> 8) & 0xff) / 255.0f, ta = (float)(q->color & 0xff) / 255.0f;
                for (int y = iy0; y < iy1; y++)
                    for (int x = ix0; x < ix1; x++) {
                        float sx = (float)x + 0.5f, sy = (float)y + 0.5f;
                        float uu = q->u0 + (q->u1 - q->u0) * (sx - x0) / qw, vv = q->v0 + (q->v1 - q->v0) * (sy - y0) / qh;
                        float fx = KLY_CLAMP(uu, 0.0f, 1.0f) * (float)im->w - 0.5f, fy = KLY_CLAMP(vv, 0.0f, 1.0f) * (float)im->h - 0.5f;
                        int x_0 = (int)floorf(fx), y_0 = (int)floorf(fy);
                        float ax = fx - (float)x_0, ay = fy - (float)y_0;
                        float c[4] = { 0, 0, 0, 0 };
                        for (int k = 0; k < 4; k++) {
                            int px_ = KLY_CLAMP(x_0 + (k & 1), 0, (int)im->w - 1), py_ = KLY_CLAMP(y_0 + (k >> 1), 0, (int)im->h - 1);
                            float wt = ((k & 1) ? ax : 1.0f - ax) * ((k >> 1) ? ay : 1.0f - ay);
                            const uint8_t *sp = &im->px[((size_t)py_ * im->w + (size_t)px_) * 4];
                            for (int ch = 0; ch < 4; ch++) c[ch] += wt * (float)sp[ch];
                        }
                        uint32_t rgba = ((uint32_t)lroundf(c[0] * tr) << 24) | ((uint32_t)lroundf(c[1] * tg) << 16) |
                                        ((uint32_t)lroundf(c[2] * tb) << 8) | 0xffu;
                        text_blend(&u->text_px[((size_t)y * w + (size_t)x) * 4], rgba, c[3] / 255.0f * ta);
                    }
            }
        }
        kly_vec_foreach(const KlyGuiBatch, b, &gl->batches) {
            KlyTextAtlasPage page;
            if (b->surface != 0 || b->texture < KLY_TEXT_TEXTURE_BASE ||
                !kly_text_atlas_page(u->fonts, b->texture - KLY_TEXT_TEXTURE_BASE, &page))
                continue;
            float cx0 = b->clip.x * s, cy0 = b->clip.y * s, cx1 = (b->clip.x + b->clip.w) * s, cy1 = (b->clip.y + b->clip.h) * s;
            for (uint32_t i = b->first; i < b->first + b->count && i < gl->quads.len; i++) {
                const KlyGuiQuad *q = &gl->quads.data[i];
                if (!(q->flags & KLY_GUI_QUAD_GLYPH)) continue;
                float x0 = q->x0 * s, y0 = q->y0 * s, x1 = q->x1 * s, y1 = q->y1 * s, qw = x1 - x0, qh = y1 - y0;
                if (!(qw > 0) || !(qh > 0)) continue;
                float range = kly_text_screen_px_range(u->fonts, qh);
                int ix0 = (int)floorf(fmaxf(fmaxf(x0, cx0), 0)), iy0 = (int)floorf(fmaxf(fmaxf(y0, cy0), 0));
                int ix1 = (int)ceilf(fminf(fminf(x1, cx1), (float)w)), iy1 = (int)ceilf(fminf(fminf(y1, cy1), (float)h));
                for (int y = iy0; y < iy1; y++)
                    for (int x = ix0; x < ix1; x++) {
                        float sx = (float)x + 0.5f, sy = (float)y + 0.5f;
                        if (sx < x0 || sx >= x1 || sy < y0 || sy >= y1 || sx < cx0 || sx >= cx1 || sy < cy0 || sy >= cy1) continue;
                        float uu = q->u0 + (q->u1 - q->u0) * (sx - x0) / qw, vv = q->v0 + (q->v1 - q->v0) * (sy - y0) / qh;
                        text_blend(&u->text_px[((size_t)y * w + (size_t)x) * 4], q->color, kly_text_sdf_coverage(&page, uu, vv, range));
                    }
            }
        }
        u->text_hash = hash;
        u->text_gen++;
    }
    return ed_gpu_cpu_texture(ed->gpu, ED_CPU_SLOT_UI_PREVIEW, u->text_px, w, h, u->text_gen);
}

void ed_ui_preview_panel(KlyEditor *ed, void *user) {
    KLY_UNUSED(user);
    EdUi *u = st(ed);
    if (!ed->project) {
        kui_text_dim("Open a project to preview its UI.");
        return;
    }
    static const char *res_names[] = { "Panel size", "1280 x 720", "1920 x 1080", "1024 x 768" };
    int64_t res = u->res;
    static const int64_t res_values[] = { 0, 1, 2, 3 };
    if (kui_props_begin("uipreview")) {
        if (kui_prop_enum("Resolution", &res, res_names, res_values, 4)) u->res = (int32_t)res;
        ed_kui_anchor("ui.preview.res");
        kui_props_end();
    }
    ImVec2 avail = igGetContentRegionAvail();
    float vw, vh;
    preview_size(u, avail.x, avail.y - 24, &vw, &vh);
    preview_update(ed, vw, vh);
    if (u->preview_err[0]) kui_text_error("%s", u->preview_err);
    else kui_text_dim(u->preview_open_layout ? "%s" : "%s (open a layout to edit it)", u->preview_open_layout ? u->rel : "ui/hud.kui");
    avail = igGetContentRegionAvail();
    float s = KLY_MIN(avail.x / vw, avail.y / vh);
    if (!(s > 0)) return;
    ImVec2 o = igGetCursorScreenPos();
    ImVec2 size = ed_v2(vw * s, vh * s);
    igInvisibleButton("##uipreview", size, 0);
    ed_kui_anchor("ui.preview");
    bool clicked = igIsItemClicked(0);
    ImDrawList *dl = igGetWindowDrawList();
    ImDrawList_PushClipRect(dl, o, ed_v2_add(o, size), true);
    /* a dusky backdrop standing in for the game's frame */
    ImDrawList_AddRectFilledMultiColor(dl, o, ed_v2_add(o, size), ed_rgba(0x3a4a5cffu), ed_rgba(0x3a4a5cffu), ed_rgba(0x1c2028ffu),
                                       ed_rgba(0x1c2028ffu));
    const KlyGuiDrawList *gl = u->gui ? kly_gui_draw(u->gui) : NULL;
    if (gl) {
        kly_vec_foreach(const KlyGuiBatch, b, &gl->batches) {
            if (b->surface != 0) continue;
            for (uint32_t i = b->first; i < b->first + b->count && i < gl->quads.len; i++) {
                const KlyGuiQuad *q = &gl->quads.data[i];
                if (q->flags & KLY_GUI_QUAD_GLYPH) continue; /* text runs below */
                ImVec2 a = ed_v2(o.x + q->x0 * s, o.y + q->y0 * s), c = ed_v2(o.x + q->x1 * s, o.y + q->y1 * s);
                if ((q->flags & KLY_GUI_QUAD_TEXTURED) && !(q->flags & KLY_GUI_QUAD_SOLID)) {
                    /* pictures are drawn with the text layer; a grey box
                     * without a GPU or for an image that didn't load */
                    if (!ed->gpu || !b->texture || b->texture > u->images.len)
                        ImDrawList_AddRectFilled(dl, a, c, ed_rgba(0x80808080u), 0, 0);
                    continue;
                }
                if (q->color & 0xff) ImDrawList_AddRectFilled(dl, a, c, ed_rgba(q->color), q->radius * s, 0);
                if (q->border > 0 && (q->border_color & 0xff))
                    ImDrawList_AddRect(dl, a, c, ed_rgba(q->border_color), q->radius * s, KLY_MAX(q->border * s, 1.0f), 0);
            }
        }
        uint64_t tex = text_layer(ed, gl, s, size);
        if (tex) {
            ImTextureRef_c ref = { NULL, tex };
            ImDrawList_AddImage(dl, ref, o, ed_v2_add(o, size), ed_v2(0, 0), ed_v2(1, 1), 0xffffffff);
        } else {
            ImFont *font = igGetFont();
            kly_vec_foreach(const KlyGuiTextRun, r, &gl->runs) {
                float fs = r->size * s;
                const char *t = gl->text.data + r->text_offset;
                ImDrawList_AddText_FontPtr(dl, font, fs, ed_v2(o.x + r->x * s, o.y + r->y * s - fs * 0.8f), ed_rgba(r->color), t,
                                           t + r->text_len, 0, NULL);
            }
        }
    }
    /* the selected widget */
    if (u->preview_open_layout && u->sel && u->sel < u->map.len && u->map.data[u->sel]) {
        KlyGuiRect r = kly_gui_rect(u->gui, u->map.data[u->sel]);
        ImDrawList_AddRect(dl, ed_v2(o.x + r.x * s, o.y + r.y * s), ed_v2(o.x + (r.x + r.w) * s, o.y + (r.y + r.h) * s),
                           ed_rgba((ed->light ? &ed->theme_light : &ed->theme_dark)->colors[ED_COL_ACCENT]), 0, 2, 0);
    }
    ImDrawList_PopClipRect(dl);
    if (clicked && u->preview_open_layout && u->gui) {
        ImVec2 m = igGetMousePos();
        float x = (m.x - o.x) / s, y = (m.y - o.y) / s;
        uint32_t hit = 0;
        for (uint32_t i = 1; i < u->map.len; i++) {
            KlyGuiRect r = kly_gui_rect(u->gui, u->map.data[i]);
            if (x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h) hit = i; /* deepest / last drawn */
        }
        if (hit) kly_editor_layout_select(ed, hit);
    }
}

/* ---- the panel ---- */

static const char *const g_kinds[] = { "box", "text", "image", "button", "slider", "list", "scroll", "edit", "custom" };

/* kgui's style properties: name and kind (kly/kgui.h). */
typedef struct PropInfo {
    const char *name, *kind;
} PropInfo;
static const PropInfo g_props[] = {
#define KLY_ED_PROP_(E, f, n, k, i) { n, #k },
    KLY_GUI_PROPS(KLY_ED_PROP_)
#undef KLY_ED_PROP_
    { "padding", "SHORT" }, { "margin", "SHORT" }, { "inset", "SHORT" },
};
/* Reserved .kui properties the widget section shows itself. */
static const char *const g_reserved[] = { "id", "class", "bind", "bind-prop", "format" };

/* The runtime properties kgui reads besides style (builder_attr in
 * kgui_build.c), by widget kind ("*": any), with typed editors:
 * b bool, f number, i whole number, s text, a image asset, n nav target. */
typedef struct BehaviourProp {
    const char *key, *label, *kinds;
    char type;
} BehaviourProp;
static const BehaviourProp g_behaviour[] = {
    { "loc", "Loc key", "text button edit", 's' },
    { "on-click", "On click", "*", 's' },
    { "image", "Image", "image", 'a' },
    { "texture", "Texture id", "image", 'i' },
    { "u0", "U0", "image", 'f' },
    { "v0", "V0", "image", 'f' },
    { "u1", "U1", "image", 'f' },
    { "v1", "V1", "image", 'f' },
    { "natural-width", "Natural width", "image", 'f' },
    { "natural-height", "Natural height", "image", 'f' },
    { "min", "Min", "slider", 'f' },
    { "max", "Max", "slider", 'f' },
    { "value", "Value", "slider", 'f' },
    { "step", "Step", "slider", 'f' },
    { "max-len", "Max length", "edit", 'i' },
    { "type", "Custom type", "custom", 's' },
    { "hidden", "Hidden", "*", 'b' },
    { "disabled", "Disabled", "*", 'b' },
    { "focusable", "Focusable", "*", 'b' },
    { "toggle", "Toggle", "*", 'b' },
    { "checked", "Checked", "*", 'b' },
    { "no-hit", "No hit", "*", 'b' },
    { "wheel", "Takes the wheel", "*", 'b' },
    { "rtl", "Right to left", "*", 'b' },
    { "nav-up", "Focus up", "*", 'n' },
    { "nav-down", "Focus down", "*", 'n' },
    { "nav-left", "Focus left", "*", 'n' },
    { "nav-right", "Focus right", "*", 'n' },
};

static const PropInfo *prop_info(const char *name) {
    for (size_t i = 0; i < KLY_ARRAY_COUNT(g_props); i++)
        if (!strcmp(g_props[i].name, name)) return &g_props[i];
    return NULL;
}

static bool is_reserved(const char *k) {
    for (size_t i = 0; i < KLY_ARRAY_COUNT(g_reserved); i++)
        if (!strcmp(g_reserved[i], k)) return true;
    for (size_t i = 0; i < KLY_ARRAY_COUNT(g_behaviour); i++)
        if (!strcmp(g_behaviour[i].key, k)) return true;
    return false;
}

static bool kind_has(const char *kinds, const char *kind) {
    if (!strcmp(kinds, "*")) return true;
    size_t n = strlen(kind);
    for (const char *k = kinds; *k;) {
        const char *e = strchr(k, ' ');
        size_t len = e ? (size_t)(e - k) : strlen(k);
        if (len == n && !strncmp(k, kind, n)) return true;
        if (!e) break;
        k = e + 1;
    }
    return false;
}

/* Image assets for the picker. */
typedef struct ImageList {
    KlyVec(const char *) names;
    KlyVec(uint64_t) ids;
} ImageList;
static uint32_t il_count(void *u) { return ((ImageList *)u)->names.len; }
static const char *il_name(void *u, uint32_t i) { return ((ImageList *)u)->names.data[i]; }
static uint64_t il_id(void *u, uint32_t i) { return ((ImageList *)u)->ids.data[i]; }

/* One runtime property row; true when the document changed (committed). */
static bool behaviour_row(KlyEditor *ed, KlyKdlNode *n, const BehaviourProp *bp, char (*buf)[256]) {
    EdUi *u = ed->ui;
    const KlyKdlValue *cur = kly_kdl_get_prop(n, bp->key);
    char an[96];
    snprintf(an, sizeof an, "ui.prop.%s", bp->key);
    bool changed = false;
    switch (bp->type) {
    case 'b': {
        bool v = cur && kly_kdl_as_bool(cur, false);
        if (kui_prop_bool(bp->label, &v)) {
            char *before = kly_strdup(u->text ? u->text : "");
            if (v) kly_kdl_prop(&u->doc, n, bp->key, kly_kdl_bool(true));
            else remove_entry(n, bp->key);
            commit(ed, before, "Widget property");
            changed = true;
        }
        break;
    }
    case 'f': {
        double v = cur ? kly_kdl_as_float(cur, 0) : 0;
        if (kui_prop_float(bp->label, &v, 0.01, -1e9, 1e9, NULL)) {
            kly_kdl_prop(&u->doc, n, bp->key, kly_kdl_float(v));
            live(u, "Widget property");
        }
        break;
    }
    case 'i': {
        int64_t v = cur ? kly_kdl_as_int(cur, 0) : 0;
        if (kui_prop_int(bp->label, &v, 0, INT32_MAX, NULL)) {
            kly_kdl_prop(&u->doc, n, bp->key, kly_kdl_int(v));
            live(u, "Widget property");
        }
        break;
    }
    case 'a': {
        static ImageList list;
        kly_vec_clear(&list.names);
        kly_vec_clear(&list.ids);
        ed_assets_scan(ed);
        uint64_t sel = 0;
        const char *path = cur ? kly_kdl_as_str(cur, NULL) : NULL;
        for (uint32_t i = 0; i < ed->asset_names.len; i++) {
            KlyStr x = kly_path_extension(kly_str(ed->asset_names.data[i]));
            if (!kly_str_eq_c(x, "png") && !kly_str_eq_c(x, "jpg") && !kly_str_eq_c(x, "jpeg") && !kly_str_eq_c(x, "tga") &&
                !kly_str_eq_c(x, "hdr") && !kly_str_eq_c(x, "ktx2"))
                continue;
            kly_vec_push(&list.names, ed->asset_names.data[i]);
            kly_vec_push(&list.ids, ed->asset_guids.data[i]);
            if (path && !strcmp(path, ed->asset_names.data[i])) sel = ed->asset_guids.data[i];
        }
        KuiPickSource src = { il_count, il_name, il_id, &list, NULL };
        if (kui_prop_asset(bp->label, &sel, &src)) {
            const char *pick = NULL;
            for (uint32_t i = 0; i < list.ids.len; i++)
                if (list.ids.data[i] == sel) pick = list.names.data[i];
            char *before = kly_strdup(u->text ? u->text : "");
            if (pick) kly_kdl_prop(&u->doc, n, "image", kly_kdl_str(&u->doc, pick));
            else remove_entry(n, "image");
            commit(ed, before, "Widget image");
            changed = true;
        }
        break;
    }
    default: { /* text: an id ("#id") for the nav targets */
        if (kui_prop_text(bp->label, *buf, sizeof *buf)) {
            if ((*buf)[0]) kly_kdl_prop(&u->doc, n, bp->key, kly_kdl_str(&u->doc, *buf));
            else remove_entry(n, bp->key);
            live(u, "Widget property");
        }
        break;
    }
    }
    ed_kui_anchor(an);
    return changed;
}

/* The widget's runtime properties for its kind: what it does, not how it
 * looks (Style below). Text fields keep their buffers per selection. */
static void behaviour_section(KlyEditor *ed, KlyKdlNode *n, uint64_t key) {
    static char bufs[KLY_ARRAY_COUNT(g_behaviour)][256];
    static uint64_t bufs_for;
    if (bufs_for != key && !igIsAnyItemActive()) {
        bufs_for = key;
        for (size_t i = 0; i < KLY_ARRAY_COUNT(g_behaviour); i++)
            snprintf(bufs[i], sizeof bufs[i], "%s", kly_kdl_as_str(kly_kdl_get_prop(n, g_behaviour[i].key), ""));
    }
    kui_text_accent("Behaviour");
    if (!kui_props_begin("ui_behaviour")) return;
    for (size_t i = 0; i < KLY_ARRAY_COUNT(g_behaviour); i++) {
        if (!kind_has(g_behaviour[i].kinds, n->name)) continue;
        if (behaviour_row(ed, n, &g_behaviour[i], &bufs[i])) break; /* the document changed */
    }
    kui_props_end();
}

static bool parse_color(const char *s, float rgba[4]) {
    if (s[0] != '#') return false;
    size_t n = strlen(s + 1);
    if (n != 6 && n != 8) return false;
    char *end;
    unsigned long v = strtoul(s + 1, &end, 16);
    if (*end) return false;
    if (n == 6) v = (v << 8) | 0xff;
    for (int i = 0; i < 4; i++) rgba[i] = (float)((v >> (24 - 8 * i)) & 0xff) / 255.0f;
    return true;
}

/* One property row: typed widget, live change, remove button. Returns
 * false when the property was removed. */
static bool prop_row(KlyEditor *ed, KlyKdlNode *n, bool style, const char *key) {
    EdUi *u = ed->ui;
    char val[256];
    prop_get(n, style, key, val, sizeof val);
    const PropInfo *pi = prop_info(key);
    const char *kind = pi ? pi->kind : "";
    igPushID_Str(key);
    bool changed = false;
    char nv[256];
    float rgba[4];
    const char *enames[16];
    KlyGuiProp gp;
    uint32_t ne = kly_gui_prop_from_name(key, &gp) ? kly_gui_prop_values(gp, enames, 16) : 0;
    int64_t evals[16];
    int64_t ecur = -1;
    for (uint32_t i = 0; i < ne && i < 16; i++) {
        evals[i] = (int64_t)i;
        if (!strcmp(enames[i], val)) ecur = (int64_t)i;
    }
    if (ne && ne <= 16 && (ecur >= 0 || !val[0])) {
        /* a fixed set of values: a combo of them */
        if (ecur < 0) ecur = 0;
        if ((changed = kui_prop_enum(key, &ecur, enames, evals, ne))) snprintf(nv, sizeof nv, "%s", enames[ecur]);
    } else if (!strcmp(kind, "BOOL") && (!strcmp(val, "#true") || !strcmp(val, "#false") || !val[0])) {
        bool b = !strcmp(val, "#true");
        if ((changed = kui_prop_bool(key, &b))) snprintf(nv, sizeof nv, "%s", b ? "#true" : "#false");
    } else if (!strcmp(kind, "COLOR") && parse_color(val, rgba)) {
        if ((changed = kui_prop_color(key, rgba, true))) {
            uint32_t c = 0;
            for (int i = 0; i < 4; i++) c = (c << 8) | (uint32_t)lroundf(KLY_CLAMP(rgba[i], 0.0f, 1.0f) * 255.0f);
            snprintf(nv, sizeof nv, "#%08x", c);
        }
    } else if (!strcmp(kind, "FLOAT") && is_number_text(val)) {
        double d = strtod(val, NULL);
        if ((changed = kui_prop_float(key, &d, 0.5, -1e6, 1e6, NULL))) {
            if (d == (double)(int64_t)d) snprintf(nv, sizeof nv, "%lld", (long long)d);
            else kly_format_double(d, nv, sizeof nv);
        }
    } else {
        snprintf(nv, sizeof nv, "%s", val);
        changed = kui_prop_text(key, nv, sizeof nv);
    }
    char an[160];
    snprintf(an, sizeof an, "ui.prop.%s", key);
    ed_kui_anchor(an);
    if (changed) {
        prop_set(&u->doc, n, style, key, nv, false);
        live(u, style ? "Style property" : "Widget property");
    }
    igSameLine(0, 4);
    bool removed = igSmallButton(KUI_ICON_TRASH "##rm");
    if (igIsItemHovered(0)) igSetTooltip("Remove %s", key);
    snprintf(an, sizeof an, "ui.prop.remove.%s", key);
    ed_kui_anchor(an);
    if (removed) {
        prop_set(&u->doc, n, style, key, NULL, false);
        live(u, "Remove property");
    }
    igPopID();
    return !removed;
}

/* Every property of a widget (entries but the reserved ones) or rule
 * (child nodes and entries), and Add property. */
static void props_section(KlyEditor *ed, KlyKdlNode *n, bool style) {
    char keys[64][64];
    uint32_t nk = 0;
    for (const KlyKdlEntry *e = n->entries; e && nk < 64; e = e->next)
        if (e->key && !is_reserved(e->key)) snprintf(keys[nk++], 64, "%s", e->key);
    if (style)
        kly_kdl_foreach_child(n, c) if (nk < 64) snprintf(keys[nk++], 64, "%s", c->name);
    if (kui_props_begin(style ? "ui_rule_props" : "ui_widget_props")) {
        for (uint32_t i = 0; i < nk; i++)
            if (!prop_row(ed, n, style, keys[i])) break; /* the list changed */
        kui_props_end();
    }
    igSetNextItemWidth(220);
    if (igBeginCombo("##addprop", KUI_ICON_PLUS " Add property", 0)) {
        for (size_t i = 0; i < KLY_ARRAY_COUNT(g_props); i++) {
            char tmp[8];
            if (prop_get(n, style, g_props[i].name, tmp, sizeof tmp)) continue;
            if (igSelectable_Bool(g_props[i].name, false, 0, ed_v2(0, 0))) {
                const char *k = g_props[i].kind;
                const char *dflt = !strcmp(k, "COLOR") ? "#ffffffff" : !strcmp(k, "FLOAT") || !strcmp(k, "LEN") || !strcmp(k, "SHORT") ? "0"
                                   : !strcmp(k, "BOOL")                                                                         ? "#false"
                                                                                                                                 : "";
                const char *first[1];
                KlyGuiProp gp;
                if (kly_gui_prop_from_name(g_props[i].name, &gp) && kly_gui_prop_values(gp, first, 1)) dflt = first[0];
                if (!strcmp(g_props[i].name, "position")) dflt = "absolute";
                if (!strcmp(g_props[i].name, "direction")) dflt = "column";
                char *before = kly_strdup(ed->ui->text ? ed->ui->text : "");
                prop_set(&ed->ui->doc, n, style, g_props[i].name, dflt, false);
                commit(ed, before, "Add property");
            }
        }
        igEndCombo();
    }
    ed_kui_anchor("ui.prop_add");
}

/* Binding path picker: the editor's component types and their fields. */
static void bind_picker(KlyEditor *ed, KlyKdlNode *n) {
    EdUi *u = ed->ui;
    if (kui_button(KUI_ICON_LINK " Pick field")) igOpenPopup_Str("ui_bind_pick", 0);
    ed_kui_anchor("ui.bind.pick");
    if (!igBeginPopup("ui_bind_pick", 0)) return;
    igSetNextItemWidth(160);
    igInputText("Entity", u->buf_entity, sizeof u->buf_entity, 0, NULL, NULL);
    kui_text_dim("The runtime names the player entity \"player\".");
    KlyTypeRegistry *reg = kly_ecs_types(ed->ecs);
    uint32_t count = kly_types_count(reg);
    for (KlyTypeId id = KLY_TYPE_BUILTIN_COUNT; id < KLY_TYPE_BUILTIN_COUNT + count + 64; id++) {
        const KlyTypeDesc *t = kly_types_get(reg, id);
        if (!t || t->kind != KLY_KIND_STRUCT || !kly_component_lookup(ed->ecs, t->name)) continue;
        bool any = false;
        for (uint32_t f = 0; f < t->field_count && !any; f++) any = !t->fields[f].hidden && t->fields[f].type < KLY_TYPE_STRING && t->fields[f].type;
        if (!any || !igBeginMenu(t->name, true)) continue;
        for (uint32_t f = 0; f < t->field_count; f++) {
            const KlyFieldDesc *fd = &t->fields[f];
            if (fd->hidden || !fd->type || fd->type > KLY_TYPE_STRING) continue;
            if (igMenuItem_Bool(fd->name, NULL, false, true)) {
                char path[256];
                snprintf(path, sizeof path, "%s.%s.%s", u->buf_entity[0] ? u->buf_entity : "player", t->name, fd->name);
                char *before = kly_strdup(u->text ? u->text : "");
                kly_kdl_prop(&u->doc, n, "bind", kly_kdl_str(&u->doc, path));
                if (!kly_kdl_get_prop(n, "format")) {
                    char fmt[128];
                    snprintf(fmt, sizeof fmt, "%s {0}", fd->name);
                    if (fmt[0] >= 'a' && fmt[0] <= 'z') fmt[0] = (char)(fmt[0] - 'a' + 'A');
                    kly_kdl_prop(&u->doc, n, "format", kly_kdl_str(&u->doc, fmt));
                }
                u->buf_for = 0;
                commit(ed, before, "Widget binding");
            }
        }
        igEndMenu();
    }
    igEndPopup();
}

/* A text field bound to an entry (or the text argument when key is NULL). */
static void entry_field(KlyEditor *ed, KlyKdlNode *n, const char *label, const char *key, char *buf, size_t cap,
                        const char *anchor) {
    EdUi *u = ed->ui;
    if (kui_prop_text(label, buf, cap)) {
        if (key) {
            if (buf[0]) kly_kdl_prop(&u->doc, n, key, kly_kdl_str(&u->doc, buf));
            else remove_entry(n, key);
        } else {
            arg_set(&u->doc, n, buf[0] ? buf : NULL);
        }
        live(u, key ? "Widget property" : "Widget text");
    }
    ed_kui_anchor(anchor);
}

static void widget_section(KlyEditor *ed, uint32_t index) {
    EdUi *u = ed->ui;
    Walk w;
    if (!walk_at(u, index, &w)) return;
    KlyKdlNode *n = w.node;
    uint64_t key = ((uint64_t)index << 32) ^ (uint64_t)(uintptr_t)n;
    if (u->buf_for != key && !igIsAnyItemActive()) {
        u->buf_for = key;
        snprintf(u->buf_text, sizeof u->buf_text, "%s", kly_kdl_as_str(kly_kdl_get_arg(n, 0), ""));
        snprintf(u->buf_id, sizeof u->buf_id, "%s", kly_kdl_as_str(kly_kdl_get_prop(n, "id"), ""));
        snprintf(u->buf_class, sizeof u->buf_class, "%s", kly_kdl_as_str(kly_kdl_get_prop(n, "class"), ""));
        snprintf(u->buf_bind, sizeof u->buf_bind, "%s", kly_kdl_as_str(kly_kdl_get_prop(n, "bind"), ""));
        snprintf(u->buf_format, sizeof u->buf_format, "%s", kly_kdl_as_str(kly_kdl_get_prop(n, "format"), ""));
    }
    kui_heading(n->name);
    if (kui_props_begin("ui_widget")) {
        if (!strcmp(n->name, "text") || !strcmp(n->name, "button") || !strcmp(n->name, "edit"))
            entry_field(ed, n, "Text", NULL, u->buf_text, sizeof u->buf_text, "ui.text");
        entry_field(ed, n, "id", "id", u->buf_id, sizeof u->buf_id, "ui.prop.id");
        entry_field(ed, n, "class", "class", u->buf_class, sizeof u->buf_class, "ui.prop.class");
        kui_props_end();
    }
    kui_text_accent("Binding");
    if (kui_props_begin("ui_bind")) {
        entry_field(ed, n, "bind", "bind", u->buf_bind, sizeof u->buf_bind, "ui.bind");
        entry_field(ed, n, "format", "format", u->buf_format, sizeof u->buf_format, "ui.format");
        static const char *bps[] = { "text", "value", "visible", "enabled", "checked" };
        static const int64_t bpv[] = { 0, 1, 2, 3, 4 };
        const char *cur = kly_kdl_as_str(kly_kdl_get_prop(n, "bind-prop"), "text");
        int64_t v = 0;
        for (int i = 0; i < 5; i++)
            if (!strcmp(bps[i], cur)) v = i;
        if (kui_prop_enum("bind-prop", &v, bps, bpv, 5)) {
            char *before = kly_strdup(u->text ? u->text : "");
            if (v) kly_kdl_prop(&u->doc, n, "bind-prop", kly_kdl_str(&u->doc, bps[v]));
            else remove_entry(n, "bind-prop");
            commit(ed, before, "Widget binding");
        }
        ed_kui_anchor("ui.bind_prop");
        kui_props_end();
    }
    bind_picker(ed, n);
    behaviour_section(ed, n, key);
    kui_text_accent("Style");
    props_section(ed, n, false);
}

/* A tree row dropped on another (see tree_rows). */
static void ed_ui_drop_widget(KlyEditor *ed, uint32_t node, uint32_t target) {
    EdUi *u = ed->ui;
    Walk w, t;
    if (!walk_at(u, node, &w) || !walk_at(u, target, &t)) return;
    if (is_within(w.node, t.node)) {
        ed_toast(ed, "A widget can't go inside itself or its own children");
        return;
    }
    uint32_t r;
    if (is_container(t.node->name)) {
        r = kly_editor_layout_reparent(ed, node, target, UINT32_MAX);
    } else {
        uint32_t parent = t.parent == &u->doc.root ? 0 : index_of(u, t.parent);
        uint32_t at = child_pos(t.parent, t.node) + 1;
        if (w.parent == t.parent && child_pos(w.parent, w.node) < at) at--; /* its own place goes first */
        r = kly_editor_layout_reparent(ed, node, parent, at);
    }
    if (r) u->sel = r;
}

static void tree_rows(KlyEditor *ed) {
    EdUi *u = ed->ui;
    uint32_t drag_node = 0, drop_on = 0;
    uint32_t n = walk_all(&u->doc.root, NULL, 0);
    Walk *all = kly_alloc(sizeof(Walk) * (n ? n : 1));
    walk_all(&u->doc.root, all, n);
    for (uint32_t i = 0; i < n; i++) {
        KlyKdlNode *node = all[i].node;
        uint32_t depth = depth_of(u, i + 1);
        const char *id = kly_kdl_as_str(kly_kdl_get_prop(node, "id"), NULL);
        const char *text = kly_kdl_as_str(kly_kdl_get_arg(node, 0), NULL);
        const char *bind = kly_kdl_as_str(kly_kdl_get_prop(node, "bind"), NULL);
        char label[256];
        snprintf(label, sizeof label, "%*s%s%s%s%s%.40s%s%s##w%u", (int)depth * 3, "", node->name, id ? " #" : "", id ? id : "",
                 text ? " \"" : "", text ? text : "", text ? "\"" : "", bind ? " " KUI_ICON_LINK : "", i + 1);
        if (kui_selectable(label, u->sel == i + 1)) kly_editor_layout_select(ed, i + 1);
        char an[48];
        snprintf(an, sizeof an, "ui.tree.%u", i + 1);
        ed_kui_anchor(an);
        /* drag a row onto another: into it when it is a container, else
         * after it, under its parent */
        if (igBeginDragDropSource(0)) {
            uint32_t idx = i + 1;
            igSetDragDropPayload("KLY_UI_WIDGET", &idx, sizeof idx, 0);
            kui_text("%s", node->name);
            kui_text_dim(is_container(node->name) ? "Drop on a container to move it inside, on a widget to move it after"
                                                  : "Drop on a container to move it inside, on a widget to move it after");
            igEndDragDropSource();
        }
        if (igBeginDragDropTarget()) {
            const ImGuiPayload *pl = igAcceptDragDropPayload("KLY_UI_WIDGET", 0);
            if (pl && pl->DataSize == (int)sizeof(uint32_t)) {
                drag_node = *(const uint32_t *)pl->Data;
                drop_on = i + 1;
            }
            igEndDragDropTarget();
        }
    }
    kly_free(all);
    if (drag_node && drop_on && drag_node != drop_on) ed_ui_drop_widget(ed, drag_node, drop_on);
}

static void layout_ui(KlyEditor *ed) {
    EdUi *u = ed->ui;
    Walk w;
    bool have = walk_at(u, u->sel, &w);
    if (!have) u->sel = 0;
    /* toolbar: add (into the selected container, else after the selection), move, delete */
    if (kui_button(KUI_ICON_PLUS " Add")) igOpenPopup_Str("ui_add", 0);
    ed_kui_anchor("ui.add");
    if (igBeginPopup("ui_add", 0)) {
        for (size_t k = 0; k < KLY_ARRAY_COUNT(g_kinds); k++) {
            char an[48];
            bool pick = igSelectable_Bool(g_kinds[k], false, 0, ed_v2(0, 0));
            snprintf(an, sizeof an, "ui.add.%s", g_kinds[k]);
            ed_kui_anchor(an);
            if (!pick) continue;
            uint32_t parent = 0, at = UINT32_MAX;
            if (have && is_container(w.node->name)) parent = u->sel;
            else if (have) {
                parent = w.parent == &u->doc.root ? 0 : index_of(u, w.parent);
                at = child_pos(w.parent, w.node) + 1;
            }
            kly_editor_layout_add(ed, parent, g_kinds[k], at);
        }
        igEndPopup();
    }
    kui_same_line();
    igBeginDisabled(!have);
    if (kui_icon_button(KUI_ICON_ARROW_UP, "Move up", false)) kly_editor_layout_move(ed, u->sel, -1);
    ed_kui_anchor("ui.up");
    kui_same_line();
    if (kui_icon_button(KUI_ICON_ARROW_DOWN, "Move down", false)) kly_editor_layout_move(ed, u->sel, 1);
    ed_kui_anchor("ui.down");
    kui_same_line();
    if (kui_icon_button(KUI_ICON_ARROW_LEFT, "Move out of its parent (after it)", false) && have && w.parent != &u->doc.root) {
        Walk pw;
        uint32_t pi = index_of(u, w.parent);
        if (walk_at(u, pi, &pw)) {
            uint32_t gp = pw.parent == &u->doc.root ? 0 : index_of(u, pw.parent);
            kly_editor_layout_reparent(ed, u->sel, gp, child_pos(pw.parent, pw.node) + 1);
        }
    }
    ed_kui_anchor("ui.outdent");
    kui_same_line();
    if (kui_icon_button(KUI_ICON_TRASH, "Delete the widget and its children", false)) kly_editor_layout_remove(ed, u->sel);
    ed_kui_anchor("ui.delete");
    igEndDisabled();
    if (igBeginChild_Str("ui_tree", ed_v2(0, 160), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeY, 0)) tree_rows(ed);
    igEndChild();
    if (u->sel && walk_at(u, u->sel, &w)) widget_section(ed, u->sel);
    else kui_text_dim("Select a widget, or Add one.");
}

static void style_ui(KlyEditor *ed) {
    EdUi *u = ed->ui;
    igSetNextItemWidth(200);
    igInputTextWithHint("##newrule", "selector: #hud, text, .row:hover", u->new_rule, sizeof u->new_rule, 0, NULL, NULL);
    kui_same_line();
    igBeginDisabled(!u->new_rule[0]);
    if (kui_button(KUI_ICON_PLUS " Add rule")) {
        char *before = kly_strdup(u->text ? u->text : "");
        KlyKdlNode *r = rule_of(u, u->new_rule, true);
        u->sel = rule_index(u, r);
        u->new_rule[0] = 0;
        commit(ed, before, "Add style rule");
    }
    igEndDisabled();
    ed_kui_anchor("ui.rule_add");
    uint32_t i = 1;
    KlyKdlNode *selected = NULL;
    if (igBeginChild_Str("ui_rules", ed_v2(0, 140), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeY, 0)) {
        for (KlyKdlNode *c = u->doc.root.first_child; c; c = c->next, i++) {
            const char *sel = kly_kdl_as_str(kly_kdl_get_arg(c, 0), "?");
            char label[200];
            snprintf(label, sizeof label, "%s %s##r%u", strcmp(c->name, "style") ? c->name : "style", sel, i);
            if (kui_selectable(label, u->sel == i)) u->sel = i;
            char an[48];
            snprintf(an, sizeof an, "ui.rule.%u", i);
            ed_kui_anchor(an);
            if (u->sel == i) selected = c;
        }
    }
    igEndChild();
    if (!selected) {
        kui_text_dim("Select a rule, or add one.");
        return;
    }
    const char *sel = kly_kdl_as_str(kly_kdl_get_arg(selected, 0), "?");
    kui_heading(sel);
    kui_same_line();
    if (kui_icon_button(KUI_ICON_TRASH, "Remove the rule", false)) {
        char s[128];
        snprintf(s, sizeof s, "%s", sel);
        kly_editor_style_remove_rule(ed, s);
        return;
    }
    ed_kui_anchor("ui.rule_remove");
    props_section(ed, selected, true);
}


/* ---- string tables ----
 * ui/strings/<lang>.kstrings: `strings lang="fr" name="Français" { "key"
 * "text" ... }` (kly_gui_strings_load). The panel shows the open table's
 * keys beside the reference table's text (the default language: en, else
 * the first), so missing translations show; an empty text removes the
 * key (the game falls back to the reference, then the key). */

static KlyKdlNode *strings_table(EdUi *u) {
    for (KlyKdlNode *c = u->doc.root.first_child; c; c = c->next)
        if (!strcmp(c->name, "strings")) return c;
    return NULL;
}

static KlyKdlNode *strings_entry(KlyKdlNode *t, const char *key) {
    for (KlyKdlNode *c = t ? t->first_child : NULL; c; c = c->next)
        if (!strcmp(c->name, key)) return c;
    return NULL;
}

static bool valid_lang(const char *lang) {
    if (!lang || !lang[0] || strlen(lang) > 16) return false;
    for (const char *c = lang; *c; c++)
        if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '-' || *c == '_')) return false;
    return true;
}

bool kly_editor_ui_new_strings(KlyEditor *ed, const char *lang, const char *name) {
    if (!valid_lang(lang)) return false;
    KlyKdlDoc d;
    kly_kdl_init(&d);
    KlyKdlNode *n = kly_kdl_add(&d, NULL, "strings");
    kly_kdl_prop(&d, n, "lang", kly_kdl_str(&d, lang));
    if (name && name[0]) kly_kdl_prop(&d, n, "name", kly_kdl_str(&d, name));
    KlyStrBuf t = { 0 };
    kly_kdl_write(&d.root, &t);
    char rel[96];
    snprintf(rel, sizeof rel, "ui/strings/%s.kstrings", lang);
    bool ok = create_file(ed, rel, kly_sb_cstr(&t));
    kly_sb_free(&t);
    kly_kdl_free(&d);
    return ok;
}

bool kly_editor_ui_strings_set(KlyEditor *ed, const char *key, const char *text) {
    EdUi *u = st(ed);
    if (!u->rel[0] || !u->parsed || !u->strings || !key || !key[0]) return false;
    if (u->before) {
        char *b = u->before;
        u->before = NULL;
        commit(ed, b, u->before_label);
    }
    KlyKdlNode *t = strings_table(u);
    if (!t) t = kly_kdl_add(&u->doc, NULL, "strings");
    char *before = kly_strdup(u->text ? u->text : "");
    KlyKdlNode *e = strings_entry(t, key);
    if (text && text[0]) {
        if (!e) e = kly_kdl_add(&u->doc, t, key);
        arg_set(&u->doc, e, text);
    } else if (e) {
        unlink_child(t, e);
    }
    commit(ed, before, text && text[0] ? "Set string" : "Remove string");
    return true;
}

const char *kly_editor_ui_strings_get(const KlyEditor *ed, const char *key) {
    EdUi *u = ed->ui;
    if (!u || !u->strings || !key) return NULL;
    KlyKdlNode *e = strings_entry(strings_table(u), key);
    return e ? kly_kdl_as_str(kly_kdl_get_arg(e, 0), NULL) : NULL;
}

/* The reference table (en, else the first) other than the open one, parsed. */
static bool reference_doc(KlyEditor *ed, KlyKdlDoc *out, char *lang, size_t cap) {
    EdUi *u = ed->ui;
    KlyPathList files = { 0 };
    collect_strings(ed, &files);
    const char *pick = NULL;
    kly_vec_foreach(char *, f, &files) if (!strcmp(*f, "ui/strings/en.kstrings")) pick = *f;
    if (!pick && files.len) pick = files.data[0];
    bool ok = false;
    if (pick && strcmp(pick, u->rel) != 0) {
        KlyStrBuf full = { 0 };
        abs_of(ed, pick, &full);
        ok = kly_kdl_parse_file(out, kly_sb_cstr(&full));
        kly_sb_free(&full);
        KlyStr stem = kly_path_stem(kly_str(pick));
        snprintf(lang, cap, "%.*s", KLY_STR_ARG(stem));
    }
    kly_fs_list_free(&files);
    return ok;
}

static void strings_ui(KlyEditor *ed) {
    EdUi *u = ed->ui;
    KlyKdlNode *t = strings_table(u);
    if (!t) {
        kui_text_error("No `strings` node in this file.");
        return;
    }
    kui_text_dim("Language %s. Keys used by loc= in layouts; an empty text removes the key.",
                 kly_kdl_as_str(kly_kdl_get_prop(t, "lang"), "?"));
    igSetNextItemWidth(220);
    igInputTextWithHint("##newkey", "key: menu.play", u->new_key, sizeof u->new_key, 0, NULL, NULL);
    ed_kui_anchor("ui.str.new_key");
    kui_same_line();
    igBeginDisabled(!u->new_key[0] || strings_entry(t, u->new_key));
    if (kui_button(KUI_ICON_PLUS " Add key")) {
        char key[128];
        snprintf(key, sizeof key, "%s", u->new_key);
        kly_editor_ui_strings_set(ed, key, key);
        u->new_key[0] = 0;
    }
    igEndDisabled();
    ed_kui_anchor("ui.str.add");
    t = strings_table(u);
    KlyKdlDoc ref;
    kly_kdl_init(&ref);
    char ref_lang[32] = "";
    bool have_ref = reference_doc(ed, &ref, ref_lang, sizeof ref_lang);
    const KlyKdlNode *rt = have_ref ? kly_kdl_child(&ref.root, "strings") : NULL;
    /* the keys: this table's, then the reference's it lacks */
    KlyVec(const char *) keys = { 0 };
    for (KlyKdlNode *c = t->first_child; c; c = c->next) kly_vec_push(&keys, c->name);
    if (rt) kly_kdl_foreach_child(rt, c) if (!strings_entry(t, c->name)) kly_vec_push(&keys, c->name);
    int cols = rt ? 4 : 3;
    if (igBeginTable("ui_strings", cols, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable, ed_v2(0, 0), 0)) {
        igTableSetupColumn("Key", 0, 0, 0);
        if (rt) {
            char h[48];
            snprintf(h, sizeof h, "Reference (%s)", ref_lang);
            igTableSetupColumn(h, 0, 0, 0);
        }
        igTableSetupColumn("Text", ImGuiTableColumnFlags_WidthStretch, 0, 0);
        igTableSetupColumn("##rm", ImGuiTableColumnFlags_WidthFixed, 24, 0);
        igTableHeadersRow();
        static char buf[1024];
        static char buf_key[128];
        for (uint32_t i = 0; i < keys.len; i++) {
            const char *key = keys.data[i];
            KlyKdlNode *e = strings_entry(t, key);
            igPushID_Str(key);
            igTableNextRow(0, 0);
            igTableNextColumn();
            igTextUnformatted(key, NULL);
            if (rt) {
                igTableNextColumn();
                const KlyKdlNode *re = kly_kdl_child(rt, key);
                kui_text_dim("%s", re ? kly_kdl_as_str(kly_kdl_get_arg(re, 0), "") : "");
            }
            igTableNextColumn();
            const char *cur = e ? kly_kdl_as_str(kly_kdl_get_arg(e, 0), "") : "";
            bool editing = !strcmp(buf_key, key);
            char local[1024];
            snprintf(local, sizeof local, "%s", editing ? buf : cur);
            igSetNextItemWidth(-FLT_MIN);
            if (igInputTextWithHint("##text", e ? "" : "missing: falls back", local, sizeof local, 0, NULL, NULL)) {
                snprintf(buf_key, sizeof buf_key, "%s", key);
                snprintf(buf, sizeof buf, "%s", local);
            }
            if (igIsItemDeactivatedAfterEdit() && !strcmp(buf_key, key)) {
                char k[128], v[1024];
                snprintf(k, sizeof k, "%s", key);
                snprintf(v, sizeof v, "%s", buf);
                buf_key[0] = 0;
                kly_editor_ui_strings_set(ed, k, v);
                igPopID();
                break; /* the document changed */
            }
            char an[200];
            snprintf(an, sizeof an, "ui.str.%s", key);
            ed_kui_anchor(an);
            igTableNextColumn();
            igBeginDisabled(!e);
            if (kui_icon_button(KUI_ICON_TRASH, "Remove the key", false)) {
                char k[128];
                snprintf(k, sizeof k, "%s", key);
                kly_editor_ui_strings_set(ed, k, NULL);
                igEndDisabled();
                igPopID();
                break;
            }
            igEndDisabled();
            snprintf(an, sizeof an, "ui.str.remove.%s", key);
            ed_kui_anchor(an);
            igPopID();
        }
        igEndTable();
    }
    kly_vec_free(&keys);
    kly_kdl_free(&ref);
}

static void new_strings_popup(KlyEditor *ed) {
    EdUi *u = ed->ui;
    if (!igBeginPopup("ui_new_strings", 0)) return;
    kui_text_dim("A string table in ui/strings/ for a language code (en, fr, pt-BR).");
    igSetNextItemWidth(120);
    igInputText("Language", u->new_lang, sizeof u->new_lang, 0, NULL, NULL);
    ed_kui_anchor("ui.new_strings.lang");
    igBeginDisabled(!valid_lang(u->new_lang));
    if (kui_button_primary("Create")) {
        if (kly_editor_ui_new_strings(ed, u->new_lang, NULL)) ed_toast(ed, "Created ui/strings/%s.kstrings", u->new_lang);
        else ed_toast(ed, "Could not create ui/strings/%s.kstrings (does it exist?)", u->new_lang);
        igCloseCurrentPopup();
    }
    igEndDisabled();
    ed_kui_anchor("ui.new_strings.create");
    igEndPopup();
}

static void new_popup(KlyEditor *ed, bool style) {
    EdUi *u = ed->ui;
    const char *id = style ? "ui_new_style" : "ui_new_layout";
    if (!igBeginPopup(id, 0)) return;
    kui_text_dim(style ? "A style sheet in ui/ (all of them load before the HUD)." : "A layout in ui/ (the runtime shows ui/hud.kui).");
    igSetNextItemWidth(180);
    igInputText("Name", u->new_name, sizeof u->new_name, 0, NULL, NULL);
    ed_kui_anchor("ui.new.name");
    igBeginDisabled(!u->new_name[0]);
    if (kui_button_primary("Create")) {
        char rel[200];
        snprintf(rel, sizeof rel, "ui/%s.%s", u->new_name, style ? "kstyle" : "kui");
        bool ok = style ? kly_editor_ui_new_style(ed, rel) : kly_editor_ui_new_layout(ed, rel);
        if (ok) ed_toast(ed, "Created %s", rel);
        else ed_toast(ed, "Could not create %s (does it exist?)", rel);
        igCloseCurrentPopup();
    }
    igEndDisabled();
    ed_kui_anchor("ui.new.create");
    igEndPopup();
}

static void ed_ui_panel_body(KlyEditor *ed, void *user) {
    KLY_UNUSED(user);
    EdUi *u = st(ed);
    if (!ed->project) {
        kui_text_dim("Open a project to edit its UI.");
        return;
    }
    watch_disk(ed);
    if (kui_button(KUI_ICON_PLUS " New layout")) {
        snprintf(u->new_name, sizeof u->new_name, "hud");
        igOpenPopup_Str("ui_new_layout", 0);
    }
    ed_kui_anchor("ui.new_layout");
    new_popup(ed, false);
    kui_same_line();
    if (kui_button(KUI_ICON_PLUS " New style")) {
        snprintf(u->new_name, sizeof u->new_name, "hud");
        igOpenPopup_Str("ui_new_style", 0);
    }
    ed_kui_anchor("ui.new_style");
    new_popup(ed, true);
    kui_same_line();
    if (kui_button(KUI_ICON_PLUS " New strings")) {
        snprintf(u->new_lang, sizeof u->new_lang, "en");
        igOpenPopup_Str("ui_new_strings", 0);
    }
    ed_kui_anchor("ui.new_strings");
    new_strings_popup(ed);
    kui_same_line();
    if (kui_button(KUI_ICON_PLUS " Add font")) ed_dialog_request(ed, ED_DIALOG_UI_FONT);
    if (igIsItemHovered(0)) igSetTooltip("Copy a .ttf or .otf into ui/fonts/: the game UI's fonts (font=\"default\" in styles)");
    ed_kui_anchor("ui.add_font");
    kui_same_line();
    KlyPathList files = { 0 };
    collect_ui_files(ed, &files, "kui");
    collect_ui_files(ed, &files, "kstyle");
    collect_strings(ed, &files);
    igSetNextItemWidth(-1);
    if (igBeginCombo("##uifile", u->rel[0] ? u->rel : "Open a UI file...", 0)) {
        kly_vec_foreach(char *, f, &files) if (igSelectable_Bool(*f, !strcmp(*f, u->rel), 0, ed_v2(0, 0))) kly_editor_ui_open_file(ed, *f);
        if (!files.len) kui_text_dim("No .kui, .kstyle or .kstrings files in ui/ yet.");
        igEndCombo();
    }
    ed_kui_anchor("ui.file");
    kly_fs_list_free(&files);
    if (!u->rel[0]) {
        kui_separator();
        kui_text_dim("New layout makes ui/hud.kui, the HUD the game shows over the 3D view.");
        return;
    }
    if (u->err[0]) {
        kui_text_error("%s", u->err);
        return;
    }
    kui_separator();
    if (u->strings) strings_ui(ed);
    else if (u->style) style_ui(ed);
    else layout_ui(ed);
    gesture_end(ed);
}

/* The panel's own property rows read like the Inspector's. */
void ed_ui_panel(KlyEditor *ed, void *user) {
    ed_kui_humanise_labels(true);
    ed_ui_panel_body(ed, user);
    ed_kui_humanise_labels(false);
}
