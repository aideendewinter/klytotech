/* Klytotech editor — the Code panel: a code editor for scripts and other
 * project sources (kly/editor_code.h), in-process and drawn with ImGui.
 *
 * Tabs hold documents (ed_code_doc.c). The text area is one ImGui item
 * that, once clicked, stays the active item and owns the keyboard (its
 * keys never reach the editor's shortcuts); typed characters come from
 * ImGui's input queue. Only the visible lines are classified and drawn,
 * so large files cost what fits on screen. Popups (completion, the
 * signature being typed) are drawn on the foreground list, so the text
 * area keeps the keyboard while they show.
 *
 * Files: a tab's file is in the editor's file ledger (ed_files.c): saving
 * goes through it (a file changed on disk is a prompt, never overwritten),
 * a clean tab reloads when its file changes, an unsaved one is a conflict.
 * Saving a source the editor's game modules use rebuilds them at once
 * (they would also notice through their own watcher). */
#include "ed_code.h"
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/ecs.h"
#include "kly/editor_code.h"
#include "kly/editor_modules.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/platform.h"
#include "kly/reflect.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <spawn.h>
#include <sys/types.h>
#include <sys/wait.h>
extern char **environ;
#endif

#define PANEL "Code"
#define MAX_COMPLETIONS 60

typedef enum TabKind { TAB_FILE, TAB_DOCS, TAB_HEADER } TabKind;

typedef struct CodeTab {
    char path[1024];        /* normalized absolute path; "" for built-in texts */
    char title[160];
    uint8_t kind;           /* TabKind */
    bool readonly, markdown;
    EdCodeDoc doc;
    bool scroll_to_cursor;
    bool center_cursor;     /* go to line: the line in the middle */
    uint64_t width_version; /* doc version max_cells is for */
    uint32_t max_cells;
    /* word wrap: the first row of each line (lines + 1 entries) */
    KlyVec(uint32_t) row0;
    KlyVec(uint32_t) rowx;  /* each row's first cell within its line */
    uint64_t row_version;   /* doc version row0 is for */
    uint32_t row_width;     /* the wrap width (cells) it is for */
} CodeTab;

typedef struct CodeMarker {
    uint32_t line, col;     /* 0-based */
    uint8_t severity;
    char *message;
} CodeMarker;

typedef struct EdCode {
    KlyVec(CodeTab *) tabs;
    int32_t current;
    int32_t select;         /* tab to bring forward next frame, -1 = none */
    bool focus_text;        /* make the text area active next frame */
    bool active;            /* the text area owns the keyboard */
    bool dragging;
    /* find / replace / go to line */
    bool find_open, replace_open, find_focus, goto_open, goto_focus;
    char find[256], replace[256], goto_line[16];
    bool match_case, whole_word, regex;
    /* completion */
    bool comp_open, comp_member;
    KlyPathList comp;       /* names */
    KlyPathList comp_detail;/* type / signature, same order */
    uint32_t comp_sel;
    EdCodePos comp_start;
    /* markers of the current tab */
    KlyVec(CodeMarker) markers;
    uint64_t markers_rev;
    int32_t markers_tab;
    uint64_t markers_version;
    /* external editor processes (POSIX: reaped as they end) */
    KlyVec(int64_t) procs;
    /* settings popup */
    bool settings_open;
    char ext_edit[512];
} EdCode;

/* Editors with a code state: the API index and the embedded docs are
 * parsed once and freed with the last of them. */
static uint32_t g_code_states;

static EdCode *state(KlyEditor *ed) {
    if (!ed->code) {
        g_code_states++;
        ed->code = KLY_NEW(EdCode);
        ed->code->current = -1;
        ed->code->select = -1;
        ed->code->markers_tab = -1;
    }
    return ed->code;
}

static CodeTab *cur_tab(const KlyEditor *ed) {
    EdCode *c = ed->code;
    return c && c->current >= 0 && (uint32_t)c->current < c->tabs.len ? c->tabs.data[c->current] : NULL;
}

/* ---- paths ---- */

/* Forward slashes, no doubled ones, no "./" segments. */
static void normalize(const char *in, char *out, size_t cap) {
    size_t n = 0;
    for (size_t i = 0; in[i] && n + 1 < cap; i++) {
        char c = in[i] == '\\' ? '/' : in[i];
        if (c == '/' && n > 0 && out[n - 1] == '/' && n > 1) continue;
        if (c == '.' && (n == 0 || out[n - 1] == '/') && (in[i + 1] == '/' || in[i + 1] == '\\')) {
            i++;
            continue;
        }
        out[n++] = c;
    }
    out[n] = 0;
}

static void abs_of(const KlyEditor *ed, const char *path, char *out, size_t cap) {
    char tmp[1100];
    if (path[0] == '/' || path[0] == '\\' || (path[0] && path[1] == ':')) snprintf(tmp, sizeof tmp, "%s", path);
    else snprintf(tmp, sizeof tmp, "%s/%s", ed->root, path);
    normalize(tmp, out, cap);
}

static bool same_path(const char *a, const char *b) {
    char x[1100], y[1100];
    normalize(a, x, sizeof x);
    normalize(b, y, sizeof y);
#if defined(_WIN32)
    return _stricmp(x, y) == 0;
#else
    return strcmp(x, y) == 0;
#endif
}

static int32_t find_tab(const KlyEditor *ed, const char *abs) {
    EdCode *c = ed->code;
    if (!c) return -1;
    for (uint32_t i = 0; i < c->tabs.len; i++)
        if (c->tabs.data[i]->path[0] && same_path(c->tabs.data[i]->path, abs)) return (int32_t)i;
    return -1;
}

static const char *rel_of(const KlyEditor *ed, const char *abs) { return ed_files_rel(ed, abs); }

/* ---- tabs ---- */

static void tab_free(CodeTab *t) {
    ed_code_doc_free(&t->doc);
    kly_vec_free(&t->row0);
    kly_vec_free(&t->rowx);
    kly_free(t);
}

static void show_panel(KlyEditor *ed) {
    EdPanel *p = ed_find_panel(ed, PANEL);
    if (p) {
        p->open = true;
        p->focus = 2;
    }
}

static void select_tab(KlyEditor *ed, int32_t i) {
    EdCode *c = state(ed);
    if (i < 0 || (uint32_t)i >= c->tabs.len) return;
    if (c->current != i) c->comp_open = false;
    c->current = i;
    c->select = i;
}

static void go_to(CodeTab *t, uint32_t line) {
    if (!line) return;
    EdCodeDoc *d = &t->doc;
    uint32_t l = KLY_MIN(line - 1, ed_code_doc_line_count(d) - 1);
    KlyStr s = ed_code_doc_line(d, l);
    uint32_t c = 0;
    while (c < s.len && (s.ptr[c] == ' ' || s.ptr[c] == '\t')) c++;
    ed_code_move(d, (EdCodePos){ l, c }, false);
    d->want_x = UINT32_MAX;
    t->scroll_to_cursor = t->center_cursor = true;
}

static CodeTab *add_tab(KlyEditor *ed, const char *path, const char *title, TabKind kind, const char *text, size_t len) {
    EdCode *c = state(ed);
    CodeTab *t = KLY_NEW(CodeTab);
    snprintf(t->path, sizeof t->path, "%s", path);
    snprintf(t->title, sizeof t->title, "%s", title);
    t->kind = (uint8_t)kind;
    t->readonly = kind != TAB_FILE;
    t->markdown = kind == TAB_DOCS;
    ed_code_doc_init(&t->doc);
    ed_code_doc_set_text(&t->doc, text, len);
    kly_vec_push(&c->tabs, t);
    select_tab(ed, (int32_t)c->tabs.len - 1);
    return t;
}

bool kly_editor_code_open(KlyEditor *ed, const char *path, uint32_t line) {
    if (!path || !path[0]) return false;
    char abs[1024];
    abs_of(ed, path, abs, sizeof abs);
    int32_t i = find_tab(ed, abs);
    CodeTab *t;
    if (i >= 0) {
        select_tab(ed, i);
        t = ed->code->tabs.data[i];
    } else {
        size_t n = 0;
        char *text = kly_fs_read(abs, &n);
        if (!text) {
            ed_toast(ed, "Could not open %s", abs);
            return false;
        }
        t = add_tab(ed, abs, kly_path_filename(kly_str(abs)).ptr, TAB_FILE, text, n);
        kly_free(text);
        if (ed->files) ed_files_synced(ed, abs); /* the ledger knows what the tab holds */
    }
    go_to(t, line);
    if (!line) t->scroll_to_cursor = true;
    state(ed)->focus_text = true;
    show_panel(ed);
    return true;
}

bool kly_editor_code_open_docs(KlyEditor *ed) {
    EdCode *c = state(ed);
    for (uint32_t i = 0; i < c->tabs.len; i++)
        if (c->tabs.data[i]->kind == TAB_DOCS) {
            select_tab(ed, (int32_t)i);
            show_panel(ed);
            return true;
        }
    const char *md = ed_code_scripting_md();
    add_tab(ed, "", "Script API docs", TAB_DOCS, md, strlen(md));
    show_panel(ed);
    return true;
}

/* kly/script.h (as embedded) at a line: go to definition. */
static void open_header(KlyEditor *ed, uint32_t line) {
    EdCode *c = state(ed);
    CodeTab *t = NULL;
    for (uint32_t i = 0; i < c->tabs.len; i++)
        if (c->tabs.data[i]->kind == TAB_HEADER) {
            select_tab(ed, (int32_t)i);
            t = c->tabs.data[i];
        }
    if (!t) {
        const char *h = ed_code_script_h();
        t = add_tab(ed, "", "kly/script.h", TAB_HEADER, h, strlen(h));
    }
    go_to(t, line);
    c->focus_text = true;
    show_panel(ed);
}

static void close_now(KlyEditor *ed, uint32_t i) {
    EdCode *c = ed->code;
    tab_free(c->tabs.data[i]);
    kly_vec_remove_at(&c->tabs, i);
    if (c->current >= (int32_t)c->tabs.len || (c->current > (int32_t)i)) c->current--;
    if (c->current < 0 && c->tabs.len) c->current = 0;
    c->select = c->current;
    c->comp_open = false;
    c->markers_tab = -1;
}

bool kly_editor_code_close(KlyEditor *ed, uint32_t i) {
    EdCode *c = ed->code;
    if (!c || i >= c->tabs.len) return false;
    CodeTab *t = c->tabs.data[i];
    if (ed_code_doc_dirty(&t->doc) && t->kind == TAB_FILE) {
        ed_prompt_close_code(ed, t->path);
        return false;
    }
    close_now(ed, i);
    return true;
}

void ed_code_close_file(KlyEditor *ed, const char *abs) {
    int32_t i = find_tab(ed, abs);
    if (i >= 0) close_now(ed, (uint32_t)i);
}

void ed_code_close_all(KlyEditor *ed) {
    EdCode *c = ed->code;
    if (!c) return;
    while (c->tabs.len) close_now(ed, c->tabs.len - 1);
    c->current = -1;
}

/* ---- saving and the file ledger ---- */

static void mark_modules_due(KlyEditor *ed, const char *abs);

static bool save_tab(KlyEditor *ed, CodeTab *t) {
    if (t->kind != TAB_FILE) return true;
    KlyStrBuf text = { 0 };
    ed_code_doc_text(&t->doc, &text);
    bool blocked = false;
    bool ok;
    if (ed->files) {
        ok = ed_files_write(ed, t->path, text.data ? text.data : "", text.len, &blocked);
    } else {
        ok = kly_fs_write(t->path, text.data ? text.data : "", text.len);
    }
    kly_sb_free(&text);
    if (!ok) {
        ed_toast(ed, blocked ? "%s changed on disk: answer the prompt first" : "Could not save %s", rel_of(ed, t->path));
        return false;
    }
    ed_code_doc_mark_saved(&t->doc);
    mark_modules_due(ed, t->path);
    return true;
}

bool ed_code_save_file(KlyEditor *ed, const char *abs) {
    int32_t i = find_tab(ed, abs);
    return i < 0 || save_tab(ed, ed->code->tabs.data[i]);
}

bool ed_code_save_current(KlyEditor *ed) {
    CodeTab *t = cur_tab(ed);
    if (!t) return false;
    bool ok = save_tab(ed, t);
    if (ok && t->kind == TAB_FILE) ed_toast(ed, "Saved %s", rel_of(ed, t->path));
    return ok;
}

bool ed_code_save_all(KlyEditor *ed) {
    EdCode *c = ed->code;
    bool ok = true;
    if (c) kly_vec_foreach(CodeTab *, t, &c->tabs) if (ed_code_doc_dirty(&(*t)->doc)) ok &= save_tab(ed, *t);
    return ok;
}

uint32_t ed_code_unsaved(KlyEditor *ed, KlyStrBuf *names) {
    EdCode *c = ed->code;
    uint32_t n = 0;
    if (c)
        kly_vec_foreach(CodeTab *, t, &c->tabs) {
            if ((*t)->kind != TAB_FILE || !ed_code_doc_dirty(&(*t)->doc)) continue;
            if (names) {
                if (names->len) kly_sb_append_char(names, '\n');
                kly_sb_append_c(names, rel_of(ed, (*t)->path));
            }
            n++;
        }
    return n;
}

bool ed_code_holds(KlyEditor *ed, const char *abs, bool *dirty) {
    int32_t i = find_tab(ed, abs);
    if (i < 0) return false;
    if (dirty) *dirty = ed_code_doc_dirty(&ed->code->tabs.data[i]->doc);
    return true;
}

bool ed_code_reload(KlyEditor *ed, const char *abs) {
    int32_t i = find_tab(ed, abs);
    if (i < 0) return false;
    CodeTab *t = ed->code->tabs.data[i];
    size_t n = 0;
    char *text = kly_fs_read(t->path, &n);
    if (!text) return false; /* deleted: the tab keeps its text */
    EdCodePos cur = t->doc.cur;
    ed_code_doc_set_text(&t->doc, text, n);
    kly_free(text);
    ed_code_move(&t->doc, cur, false);
    ed->code->comp_open = false;
    return true;
}

void ed_code_mark_unsaved(KlyEditor *ed, const char *abs) {
    int32_t i = find_tab(ed, abs);
    if (i >= 0) ed->code->tabs.data[i]->doc.forced_dirty = true;
}

char *ed_code_text_of(KlyEditor *ed, const char *abs) {
    int32_t i = find_tab(ed, abs);
    if (i < 0) return NULL;
    KlyStrBuf s = { 0 };
    ed_code_doc_text(&ed->code->tabs.data[i]->doc, &s);
    return s.data ? s.data : kly_strdup("");
}

/* ---- modules: build state and diagnostics ---- */

static void mark_modules_due(KlyEditor *ed, const char *abs) {
    /* Sources of a game module or the scripts: rebuild now (the module
     * watcher would notice too, after its debounce). */
    char key[ED_FILES_KEY];
    const char *rel = ed_files_key(ed, abs, key, sizeof key);
    if (strncmp(rel, "scripts/", 8) == 0 || strncmp(rel, "src/", 4) == 0) ed_modules_source_saved(ed, abs);
}

static void markers_free(EdCode *c) {
    kly_vec_foreach(CodeMarker, m, &c->markers) kly_free(m->message);
    kly_vec_clear(&c->markers);
}

static void refresh_markers(KlyEditor *ed) {
    EdCode *c = state(ed);
    CodeTab *t = cur_tab(ed);
    uint64_t rev = kly_editor_modules_revision(ed);
    if (c->markers_tab == c->current && c->markers_rev == rev && t && c->markers_version == t->doc.version) return;
    c->markers_tab = c->current;
    c->markers_rev = rev;
    c->markers_version = t ? t->doc.version : 0;
    markers_free(c);
    if (!t || t->kind != TAB_FILE) return;
    for (uint32_t m = 0; m < kly_editor_module_count(ed); m++) {
        const KlyModuleDiagnostic *d = NULL;
        uint32_t n = kly_editor_module_diagnostics(ed, m, &d);
        for (uint32_t k = 0; k < n; k++) {
            if (!d[k].file || !d[k].file[0] || !d[k].line || d[k].severity == KLY_DIAG_NOTE) continue;
            char abs[1024];
            abs_of(ed, d[k].file, abs, sizeof abs);
            if (!same_path(abs, t->path)) continue;
            uint32_t line = KLY_MIN(d[k].line - 1, ed_code_doc_line_count(&t->doc) - 1);
            kly_vec_push(&c->markers, (CodeMarker){ .line = line, .col = d[k].column ? d[k].column - 1 : 0,
                                                    .severity = (uint8_t)d[k].severity,
                                                    .message = kly_strdup(d[k].message ? d[k].message : "") });
        }
    }
}

/* The build state of the modules for the panel's header. */
static void build_status(KlyEditor *ed, char *out, size_t cap, int *level) {
    /* the modules' own diagnostics: a Build Game's problems are its panel's */
    uint32_t errors = 0, n = 0;
    for (uint32_t i = 0; i < kly_editor_module_count(ed); i++) {
        const KlyModuleDiagnostic *d = NULL;
        uint32_t nd = kly_editor_module_diagnostics(ed, i, &d);
        for (uint32_t k = 0; k < nd; k++) {
            if (d[k].severity == KLY_DIAG_NOTE) continue;
            n++;
            errors += d[k].severity == KLY_DIAG_ERROR;
        }
    }
    *level = 0;
    if (!kly_editor_module_count(ed)) {
        snprintf(out, cap, "No scripts built yet");
        return;
    }
    if (kly_editor_modules_busy(ed)) {
        snprintf(out, cap, "Building...");
        *level = 1;
        return;
    }
    bool failed = false;
    for (uint32_t i = 0; i < kly_editor_module_count(ed); i++) {
        KlyEditorModuleInfo mi;
        if (kly_editor_module_info(ed, i, &mi)) failed |= mi.failed;
    }
    if (errors || failed) {
        snprintf(out, cap, KUI_ICON_ERROR " Build failed: %u error%s", errors, errors == 1 ? "" : "s");
        *level = 3;
    } else if (n) {
        snprintf(out, cap, KUI_ICON_WARNING " Built, %u warning%s", n, n == 1 ? "" : "s");
        *level = 2;
    } else {
        snprintf(out, cap, "Built: hot reloaded");
        *level = 4;
    }
}

/* ---- completion ---- */

static const char *const k_member_extras[] = { "pos", "rot", "scale", "x", "y", "z", "w" };

/* The script this tab is: its file name's stem. */
static void script_name(const CodeTab *t, char *out, size_t cap) {
    KlyStr stem = kly_path_stem(kly_str(t->path));
    snprintf(out, cap, "%.*s", KLY_STR_ARG(stem));
}

static bool list_has(const KlyPathList *l, const char *s) {
    kly_vec_foreach(char *, x, l) if (strcmp(*x, s) == 0) return true;
    return false;
}

/* The script's fields: reflection when its component is registered, and
 * what its source declares (fields typed since the last build). */
static void script_fields(KlyEditor *ed, CodeTab *t, KlyPathList *names, KlyPathList *types) {
    char name[128];
    script_name(t, name, sizeof name);
    KlyEcs *ecs = ed->ecs;
    KlyId id = ecs && name[0] ? kly_component_lookup(ecs, name) : 0;
    const KlyTypeDesc *td = id ? kly_component_type(ecs, id) : NULL;
    if (td)
        for (uint32_t i = 0; i < td->field_count; i++) {
            const KlyFieldDesc *f = &td->fields[i];
            if (!strcmp(f->name, "script_flags") || list_has(names, f->name)) continue;
            const KlyTypeDesc *ft = f->type ? kly_types_get(kly_ecs_types(ecs), f->type) : NULL;
            kly_vec_push(names, kly_strdup(f->name));
            kly_vec_push(types, kly_strdup(ft ? ft->name : f->type_name ? f->type_name : ""));
        }
    KlyPathList parsed = { 0 };
    ed_code_parse_fields(&t->doc, &parsed);
    kly_vec_foreach(char *, p, &parsed) {
        const char *sp = strrchr(*p, ' ');
        if (!sp || list_has(names, sp + 1)) continue;
        kly_vec_push(names, kly_strdup(sp + 1));
        kly_vec_push(types, kly_strndup(*p, (size_t)(sp - *p)));
    }
    kly_fs_list_free(&parsed);
    if (!list_has(names, "enabled")) {
        kly_vec_push(names, kly_strdup("enabled"));
        kly_vec_push(types, kly_strdup("bool"));
    }
}

static bool prefix_match(const char *name, const char *prefix, bool exact_case) {
    size_t n = strlen(prefix);
    if (exact_case) return strncmp(name, prefix, n) == 0;
    for (size_t i = 0; i < n; i++) {
        char a = name[i], b = prefix[i];
        if (!a) return false;
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

typedef struct Cand {
    char *name, *detail;
    int rank;
} Cand;

static int cand_cmp(const void *a, const void *b) {
    const Cand *x = a, *y = b;
    if (x->rank != y->rank) return x->rank - y->rank;
    size_t xl = strlen(x->name), yl = strlen(y->name);
    if (xl != yl) return xl < yl ? -1 : 1; /* the nearest completion first */
    return strcmp(x->name, y->name);
}

static void complete(KlyEditor *ed, CodeTab *t, const char *prefix, bool member, KlyPathList *names, KlyPathList *details) {
    KlyVec(Cand) cands = { 0 };
    KlyPathList fn = { 0 }, ft = { 0 };
    script_fields(ed, t, &fn, &ft);
    for (uint32_t i = 0; i < fn.len; i++) {
        bool exact = prefix_match(fn.data[i], prefix, true);
        if (!exact && !prefix_match(fn.data[i], prefix, false)) continue;
        if (!member && strlen(prefix) < 2) continue;
        int rank = strcmp(fn.data[i], prefix) == 0 ? 0 : (exact ? 10 : 20) - (member ? 5 : 0);
        kly_vec_push(&cands, (Cand){ kly_strdup(fn.data[i]), kly_strdup(ft.data[i]), rank });
    }
    if (member) {
        for (size_t i = 0; i < KLY_ARRAY_COUNT(k_member_extras); i++)
            if (prefix_match(k_member_extras[i], prefix, false) && !list_has(&fn, k_member_extras[i]))
                kly_vec_push(&cands, (Cand){ kly_strdup(k_member_extras[i]), kly_strdup("engine field"), 30 });
    } else {
        const EdCodeItems *api = ed_code_api();
        kly_vec_foreach(EdCodeItem, it, api) {
            bool exact = prefix_match(it->name, prefix, true);
            if (!exact && !prefix_match(it->name, prefix, false)) continue;
            int rank = strcmp(it->name, prefix) == 0 ? 0 : (exact ? 10 : 20) + (it->kind == ED_CODE_ITEM_CALLBACK ? 2 : 0);
            kly_vec_push(&cands, (Cand){ kly_strdup(it->name), kly_strdup(it->signature), rank });
        }
    }
    if (cands.len) qsort(cands.data, cands.len, sizeof *cands.data, cand_cmp);
    for (uint32_t i = 0; i < cands.len; i++) {
        bool keep = names->len < MAX_COMPLETIONS && !list_has(names, cands.data[i].name);
        if (keep) {
            kly_vec_push(names, cands.data[i].name);
            if (details) kly_vec_push(details, cands.data[i].detail);
            else kly_free(cands.data[i].detail);
        } else {
            kly_free(cands.data[i].name);
            kly_free(cands.data[i].detail);
        }
    }
    kly_vec_free(&cands);
    kly_fs_list_free(&fn);
    kly_fs_list_free(&ft);
}

/* The identifier being typed before the cursor, and whether it follows
 * "->" or ".". */
static void typed_prefix(const EdCodeDoc *d, EdCodePos *start, char *prefix, size_t cap, bool *member) {
    KlyStr l = ed_code_doc_line(d, d->cur.line);
    uint32_t s = d->cur.col;
    while (s > 0 && ed_code_ident_char(l.ptr[s - 1])) s--;
    *start = (EdCodePos){ d->cur.line, s };
    snprintf(prefix, cap, "%.*s", (int)(d->cur.col - s), l.ptr + s);
    *member = (s >= 2 && l.ptr[s - 2] == '-' && l.ptr[s - 1] == '>') || (s >= 1 && l.ptr[s - 1] == '.');
}

static void comp_close(EdCode *c) {
    c->comp_open = false;
    kly_fs_list_free(&c->comp);
    kly_fs_list_free(&c->comp_detail);
}

/* Opens or refreshes the popup for what is typed (force: Ctrl+Space). */
static void comp_update(KlyEditor *ed, CodeTab *t, bool force) {
    EdCode *c = state(ed);
    char prefix[128];
    bool member;
    EdCodePos start;
    typed_prefix(&t->doc, &start, prefix, sizeof prefix, &member);
    if (t->readonly || (!force && !member && strlen(prefix) < 2 && !c->comp_open) || (!member && !prefix[0] && !force)) {
        comp_close(c);
        return;
    }
    /* digits only: a number, nothing to complete */
    if (prefix[0] >= '0' && prefix[0] <= '9') {
        comp_close(c);
        return;
    }
    kly_fs_list_free(&c->comp);
    kly_fs_list_free(&c->comp_detail);
    complete(ed, t, prefix, member, &c->comp, &c->comp_detail);
    c->comp_open = c->comp.len > 0;
    c->comp_member = member;
    c->comp_start = start;
    if (c->comp_sel >= c->comp.len) c->comp_sel = 0;
}

static void comp_accept(KlyEditor *ed, CodeTab *t) {
    EdCode *c = state(ed);
    if (!c->comp_open || c->comp_sel >= c->comp.len) return;
    const char *name = c->comp.data[c->comp_sel];
    const EdCodeItem *it = c->comp_member ? NULL : ed_code_api_find(name);
    KlyStrBuf s = { 0 };
    kly_sb_append_c(&s, name);
    /* a call: the parenthesis too, so the signature shows */
    KlyStr l = ed_code_doc_line(&t->doc, t->doc.cur.line);
    bool paren_next = t->doc.cur.col < l.len && l.ptr[t->doc.cur.col] == '(';
    if (it && strchr(it->signature, '(') && it->kind != ED_CODE_ITEM_CALLBACK && !paren_next) kly_sb_append_char(&s, '(');
    t->doc.anchor = c->comp_start;
    ed_code_insert(&t->doc, kly_sb_cstr(&s), ED_CODE_EDIT_OTHER);
    kly_sb_free(&s);
    comp_close(c);
    t->scroll_to_cursor = true;
}

uint32_t kly_editor_code_completions(KlyEditor *ed, const char *prefix, bool member, KlyPathList *names) {
    CodeTab *t = cur_tab(ed);
    if (!t) return 0;
    uint32_t before = names->len;
    complete(ed, t, prefix, member, names, NULL);
    return names->len - before;
}

uint32_t kly_editor_code_popup(const KlyEditor *ed, KlyPathList *names) {
    EdCode *c = ed->code;
    if (!c || !c->comp_open) return 0;
    if (names) kly_vec_foreach(char *, n, &c->comp) kly_vec_push(names, kly_strdup(*n));
    return c->comp.len;
}

bool kly_editor_code_help(const char *name, const char **signature, const char **doc) {
    const EdCodeItem *it = name ? ed_code_api_find(name) : NULL;
    if (!it) return false;
    if (signature) *signature = it->signature;
    if (doc) *doc = it->doc;
    return true;
}

/* The API call the cursor is inside: its item and the argument index. */
static const EdCodeItem *call_at(const EdCodeDoc *d, uint32_t *arg) {
    KlyStr l = ed_code_doc_line(d, d->cur.line);
    int depth = 0;
    uint32_t commas = 0;
    for (uint32_t i = d->cur.col; i-- > 0;) {
        char ch = l.ptr[i];
        if (ch == ')' || ch == ']') depth++;
        else if ((ch == '(' || ch == '[') && depth > 0) depth--;
        else if (ch == ',' && depth == 0) commas++;
        else if (ch == '(' && depth == 0) {
            uint32_t e = i;
            while (e > 0 && l.ptr[e - 1] == ' ') e--;
            uint32_t s = e;
            while (s > 0 && ed_code_ident_char(l.ptr[s - 1])) s--;
            if (s == e) return NULL;
            char name[96];
            snprintf(name, sizeof name, "%.*s", (int)(e - s), l.ptr + s);
            *arg = commas;
            return ed_code_api_find(name);
        }
    }
    return NULL;
}

/* ---- external editor ---- */

static void reap(EdCode *c) {
#if !defined(_WIN32)
    for (uint32_t i = 0; i < c->procs.len;) {
        int st;
        if (waitpid((pid_t)c->procs.data[i], &st, WNOHANG) != 0) kly_vec_remove_at(&c->procs, i);
        else i++;
    }
#else
    (void)c;
#endif
}

/* Runs the external editor's command with {file} {line} {column} filled
 * in, without waiting for it. */
static bool launch_external(KlyEditor *ed, const char *abs, uint32_t line, uint32_t column) {
    KlyStrBuf cmd = { 0 };
    char num[16];
    for (const char *s = ed->code_external; *s;) {
        if (!strncmp(s, "{file}", 6)) {
#if defined(_WIN32)
            for (const char *p = abs; *p; p++) kly_sb_append_char(&cmd, *p == '/' ? '\\' : *p);
#else
            kly_sb_append_c(&cmd, abs);
#endif
            s += 6;
        } else if (!strncmp(s, "{line}", 6)) {
            snprintf(num, sizeof num, "%u", line ? line : 1);
            kly_sb_append_c(&cmd, num);
            s += 6;
        } else if (!strncmp(s, "{column}", 8)) {
            snprintf(num, sizeof num, "%u", column ? column : 1);
            kly_sb_append_c(&cmd, num);
            s += 8;
        } else {
            kly_sb_append_char(&cmd, *s++);
        }
    }
    bool ok = false;
#if defined(_WIN32)
    STARTUPINFOA si = { .cb = sizeof si };
    PROCESS_INFORMATION pi;
    if (CreateProcessA(NULL, cmd.data, NULL, NULL, FALSE, DETACHED_PROCESS, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        ok = true;
    }
#else
    pid_t pid;
    char *argv[] = { "sh", "-c", cmd.data, NULL };
    if (posix_spawn(&pid, "/bin/sh", NULL, NULL, argv, environ) == 0) {
        kly_vec_push(&state(ed)->procs, (int64_t)pid);
        ok = true;
    }
#endif
    if (ok) ed_console_add(ed, KLY_LOG_INFO, kly_sb_cstr(&cmd));
    kly_sb_free(&cmd);
    return ok;
}

bool ed_code_open_source(void *user, KlyEditor *ed, const char *path, uint32_t line) {
    (void)user;
    uint32_t column = ed->open_column; /* kly_editor_open_source_at's, 0 = none */
    if (ed->code_external[0]) {
        if (launch_external(ed, path, line, column)) return true;
        ed_toast(ed, "Could not run the external editor; opening it here");
    }
    bool ok = kly_editor_code_open(ed, path, line);
    if (ok && line && column > 1) kly_editor_code_set_cursor(ed, line, column);
    return ok;
}

void kly_editor_code_set_wrap(KlyEditor *ed, bool wrap) {
    if (ed->code_wrap == wrap) return;
    ed->code_wrap = wrap;
    ed_recents_save(ed);
}

bool kly_editor_code_wrap(const KlyEditor *ed) { return ed->code_wrap; }

void kly_editor_code_set_external(KlyEditor *ed, const char *command) {
    snprintf(ed->code_external, sizeof ed->code_external, "%s", command ? command : "");
    ed_recents_save(ed);
}

const char *kly_editor_code_external(const KlyEditor *ed) { return ed->code_external; }

/* ---- API on the current tab ---- */

uint32_t kly_editor_code_tab_count(const KlyEditor *ed) { return ed->code ? ed->code->tabs.len : 0; }
int32_t kly_editor_code_current(const KlyEditor *ed) { return cur_tab(ed) ? ed->code->current : -1; }

bool kly_editor_code_select(KlyEditor *ed, uint32_t i) {
    if (!ed->code || i >= ed->code->tabs.len) return false;
    select_tab(ed, (int32_t)i);
    return true;
}

const char *kly_editor_code_path(const KlyEditor *ed, uint32_t i) {
    return ed->code && i < ed->code->tabs.len ? ed->code->tabs.data[i]->path : "";
}

bool kly_editor_code_dirty(const KlyEditor *ed, uint32_t i) {
    return ed->code && i < ed->code->tabs.len && ed_code_doc_dirty(&ed->code->tabs.data[i]->doc);
}

void kly_editor_code_text(const KlyEditor *ed, KlyStrBuf *out) {
    CodeTab *t = cur_tab(ed);
    if (t) ed_code_doc_text(&t->doc, out);
}

void kly_editor_code_cursor(const KlyEditor *ed, uint32_t *line, uint32_t *column) {
    CodeTab *t = cur_tab(ed);
    if (line) *line = t ? t->doc.cur.line + 1 : 0;
    if (column) *column = t ? t->doc.cur.col + 1 : 0;
}

bool kly_editor_code_set_cursor(KlyEditor *ed, uint32_t line, uint32_t column) {
    CodeTab *t = cur_tab(ed);
    if (!t || !line) return false;
    ed_code_move(&t->doc, (EdCodePos){ line - 1, column ? column - 1 : 0 }, false);
    t->doc.want_x = UINT32_MAX;
    t->scroll_to_cursor = true;
    return true;
}

bool kly_editor_code_select_all(KlyEditor *ed) {
    CodeTab *t = cur_tab(ed);
    if (!t) return false;
    ed_code_select_all(&t->doc);
    return true;
}

bool kly_editor_code_insert(KlyEditor *ed, const char *utf8) {
    CodeTab *t = cur_tab(ed);
    if (!t || t->readonly) return false;
    ed_code_insert(&t->doc, utf8, ED_CODE_EDIT_OTHER);
    return true;
}

bool kly_editor_code_undo(KlyEditor *ed) {
    CodeTab *t = cur_tab(ed);
    return t && ed_code_undo(&t->doc);
}

bool kly_editor_code_redo(KlyEditor *ed) {
    CodeTab *t = cur_tab(ed);
    return t && ed_code_redo(&t->doc);
}

bool kly_editor_code_save(KlyEditor *ed) { return ed_code_save_current(ed); }

static uint32_t find_flags(uint32_t f) {
    return (f & KLY_EDITOR_FIND_MATCH_CASE ? ED_CODE_FIND_CASE : 0) | (f & KLY_EDITOR_FIND_WHOLE_WORD ? ED_CODE_FIND_WORD : 0) |
           (f & KLY_EDITOR_FIND_REGEX ? ED_CODE_FIND_REGEX : 0);
}

/* The find bar's options as search flags. */
static uint32_t bar_flags(const EdCode *c) {
    return (c->match_case ? ED_CODE_FIND_CASE : 0) | (c->whole_word ? ED_CODE_FIND_WORD : 0) | (c->regex ? ED_CODE_FIND_REGEX : 0);
}

static bool find_next(CodeTab *t, const char *what, uint32_t flags, bool back) {
    EdCodePos a, b, from;
    EdCodePos sa, sb;
    ed_code_sel_range(&t->doc, &sa, &sb);
    from = back ? sa : sb;
    if (!ed_code_find(&t->doc, what, flags, from, back, &a, &b)) return false;
    t->doc.anchor = a;
    t->doc.cur = b;
    t->doc.merge_open = false;
    t->scroll_to_cursor = t->center_cursor = true;
    return true;
}

uint32_t kly_editor_code_find(KlyEditor *ed, const char *what, uint32_t flags) {
    CodeTab *t = cur_tab(ed);
    if (!t) return 0;
    find_next(t, what, find_flags(flags), false);
    return ed_code_count(&t->doc, what, find_flags(flags));
}

static bool replace_one(CodeTab *t, const char *what, const char *with, uint32_t flags) {
    EdCodePos a, b;
    ed_code_sel_range(&t->doc, &a, &b);
    bool replaced = false;
    KlyStrBuf rep = { 0 };
    if (!t->readonly && ed_code_replacement(&t->doc, what, flags, a, b, with, &rep)) {
        ed_code_insert(&t->doc, kly_sb_cstr(&rep), ED_CODE_EDIT_OTHER);
        replaced = true;
    }
    kly_sb_free(&rep);
    find_next(t, what, flags, false);
    return replaced;
}

bool kly_editor_code_replace(KlyEditor *ed, const char *what, const char *with, uint32_t flags) {
    CodeTab *t = cur_tab(ed);
    return t && replace_one(t, what, with, find_flags(flags));
}

uint32_t kly_editor_code_replace_all(KlyEditor *ed, const char *what, const char *with, uint32_t flags) {
    CodeTab *t = cur_tab(ed);
    return t && !t->readonly ? ed_code_replace_all(&t->doc, what, with, find_flags(flags)) : 0;
}

uint32_t kly_editor_code_markers(const KlyEditor *ed, KlyEditorCodeMarker *out, uint32_t cap) {
    KlyEditor *e = (KlyEditor *)ed;
    if (!cur_tab(e)) return 0;
    refresh_markers(e);
    EdCode *c = e->code;
    for (uint32_t i = 0; i < c->markers.len && i < cap; i++)
        out[i] = (KlyEditorCodeMarker){ c->markers.data[i].line + 1, c->markers.data[i].col + 1,
                                        (KlyDiagSeverity)c->markers.data[i].severity, c->markers.data[i].message };
    return c->markers.len;
}

/* ---- drawing ---- */

typedef struct Palette {
    ImU32 cls[ED_CODE_C_COUNT];
    ImU32 bg, gutter, line_no, line_no_cur, cur_line, sel, find, bracket, caret, error, warning;
} Palette;

static Palette palette(const KlyEditor *ed) {
    const EdTheme *th = ed->light ? &ed->theme_light : &ed->theme_dark;
    Palette p;
    if (ed->light) {
        uint32_t c[ED_CODE_C_COUNT] = { 0x24292eff, 0xa626a4ff, 0x0b6e99ff, 0x986801ff, 0x50a14fff,
                                        0xb76b01ff, 0x8a929aff, 0x4078f2ff, 0x5c6370ff, 0xc2185bff };
        for (int i = 0; i < ED_CODE_C_COUNT; i++) p.cls[i] = ed_rgba(c[i]);
        p.bg = ed_rgba(0xfafafaff);
        p.gutter = ed_rgba(0xf0f0f0ff);
        p.cur_line = ed_rgba(0x0000000c);
        p.find = ed_rgba(0xf2c94c80);
    } else {
        uint32_t c[ED_CODE_C_COUNT] = { 0xd4d7ddff, 0xc792eaff, 0x7fdbcaff, 0xf78c6cff, 0xc3e88dff,
                                        0xf9a35fff, 0x697098ff, 0x82aaffff, 0xa6accdff, 0xffcb6bff };
        for (int i = 0; i < ED_CODE_C_COUNT; i++) p.cls[i] = ed_rgba(c[i]);
        p.bg = ed_rgba(0x1b1e26ff);
        p.gutter = ed_rgba(0x1f232cff);
        p.cur_line = ed_rgba(0xffffff0d);
        p.find = ed_rgba(0xe5c07b55);
    }
    p.line_no = ed_rgba((th->colors[ED_COL_TEXT_DIM] & 0xffffff00) | 0xa0);
    p.line_no_cur = ed_rgba(th->colors[ED_COL_TEXT]);
    p.sel = ed_rgba((th->colors[ED_COL_ACCENT] & 0xffffff00) | 0x55);
    p.bracket = ed_rgba((th->colors[ED_COL_ACCENT] & 0xffffff00) | 0xc0);
    p.caret = ed_rgba(th->colors[ED_COL_ACCENT]);
    p.error = ed_rgba(th->colors[ED_COL_ERROR]);
    p.warning = ed_rgba(th->colors[ED_COL_WARNING]);
    return p;
}

typedef struct View {
    ImVec2 origin;          /* screen position of line 0, cell 0 of the text (scrolled) */
    ImVec2 win_pos, win_size;
    float lh, cw, gutter_w, fs;
    ImFont *font;
    /* word wrap: rows of at most `wrap` cells (0 = off); row0[i] is line i's
     * first row, rowx[r] row r's first cell within its line */
    uint32_t wrap;
    const uint32_t *row0, *rowx;
    uint32_t lines;
} View;

/* The x of a column within its (unwrapped) line. Drawing a wrapped line
 * shifts the origin left to each row's first cell (draw_text). */
static float cell_x(const View *v, KlyStr line, uint32_t col) {
    return v->origin.x + v->gutter_w + (float)ed_code_col_to_x(line, col) * v->cw;
}

/* The first row of a line (its line number without wrap). */
static uint32_t row_of(const View *v, uint32_t line) { return v->row0 ? v->row0[KLY_MIN(line, v->lines)] : line; }
static uint32_t rows_in(const View *v, uint32_t line) { return v->row0 ? v->row0[line + 1] - v->row0[line] : 1; }
static float line_y(const View *v, uint32_t line) { return v->origin.y + (float)row_of(v, line) * v->lh; }

/* A row's first cell within its line, and its width in cells (the last
 * row: the wrap width). */
static uint32_t row_x(const View *v, uint32_t line, uint32_t r) { return v->rowx ? v->rowx[row_of(v, line) + r] : 0; }
static uint32_t row_w(const View *v, uint32_t line, uint32_t r) {
    return r + 1 < rows_in(v, line) ? row_x(v, line, r + 1) - row_x(v, line, r) : v->wrap;
}

/* The row within its line a column sits on (a column at a break is the
 * next row's start). */
static uint32_t sub_row(const View *v, uint32_t line, KlyStr l, uint32_t col) {
    if (!v->wrap || !v->rowx) return 0;
    uint32_t x = ed_code_col_to_x(l, col), r = 0, n = rows_in(v, line);
    while (r + 1 < n && row_x(v, line, r + 1) <= x) r++;
    return r;
}

/* Where a column's cell starts on screen. */
static ImVec2 cell_pos(const View *v, uint32_t line, KlyStr l, uint32_t col) {
    uint32_t r = sub_row(v, line, l, col);
    return ed_v2(cell_x(v, l, col) - (float)row_x(v, line, r) * v->cw, line_y(v, line) + (float)r * v->lh);
}

/* The line on a row (wrap: the last line starting at or before it). */
static uint32_t line_at_row(const View *v, uint32_t row) {
    if (!v->row0) return row;
    uint32_t lo = 0, hi = v->lines; /* row0[lo] <= row < row0[hi] */
    while (hi - lo > 1) {
        uint32_t mid = (lo + hi) / 2;
        if (v->row0[mid] <= row) lo = mid;
        else hi = mid;
    }
    return lo;
}

static EdCodePos pos_at(const View *v, const EdCodeDoc *d, ImVec2 m) {
    float fy = (m.y - v->origin.y) / v->lh;
    uint32_t row = fy < 0 ? 0 : (uint32_t)fy;
    uint32_t line = line_at_row(v, row);
    if (line >= ed_code_doc_line_count(d) || (v->row0 && row >= v->row0[v->lines])) {
        line = ed_code_doc_line_count(d) - 1;
        return (EdCodePos){ line, (uint32_t)ed_code_doc_line(d, line).len };
    }
    uint32_t r = row - row_of(v, line);
    float fx = (m.x - v->origin.x - v->gutter_w) / v->cw + 0.5f;
    if (v->wrap) fx = KLY_MIN(fx, (float)row_w(v, line, r) - 0.01f) + (float)row_x(v, line, r);
    uint32_t x = fx < 0 ? 0 : (uint32_t)fx;
    return (EdCodePos){ line, ed_code_x_to_col(ed_code_doc_line(d, line), x) };
}

/* Each line's first row and each row's first cell at a wrap width (cached
 * per doc version). */
static void wrap_rows(CodeTab *t, uint32_t width) {
    if (t->row0.len && t->row_version == t->doc.version && t->row_width == width) return;
    uint32_t n = ed_code_doc_line_count(&t->doc);
    kly_vec_resize(&t->row0, n + 1);
    t->rowx.len = 0;
    uint32_t row = 0, buf[64];
    for (uint32_t i = 0; i < n; i++) {
        KlyStr l = ed_code_doc_line(&t->doc, i);
        uint32_t k = ed_code_wrap_line(l, width, buf, 64);
        uint32_t at = t->rowx.len;
        kly_vec_resize(&t->rowx, at + k);
        if (k <= 64) memcpy(t->rowx.data + at, buf, k * sizeof(uint32_t));
        else ed_code_wrap_line(l, width, t->rowx.data + at, k);
        t->row0.data[i] = row;
        row += k;
    }
    t->row0.data[n] = row;
    t->row_version = t->doc.version;
    t->row_width = width;
}

static void wavy(ImDrawList *dl, float x0, float x1, float y, ImU32 col) {
    ImVec2 pts[256];
    int n = 0;
    for (float x = x0; x <= x1 && n < 256; x += 2.0f, n++) pts[n] = ed_v2(x, y + ((n & 1) ? 1.5f : -1.0f));
    if (n >= 2) ImDrawList_AddPolyline(dl, pts, n, col, 1.2f, 0);
}

static uint32_t max_cells(CodeTab *t) {
    if (t->width_version == t->doc.version && t->max_cells) return t->max_cells;
    uint32_t m = 0;
    for (uint32_t i = 0; i < ed_code_doc_line_count(&t->doc); i++) {
        KlyStr l = ed_code_doc_line(&t->doc, i);
        m = KLY_MAX(m, ed_code_col_to_x(l, (uint32_t)l.len));
    }
    t->max_cells = m;
    t->width_version = t->doc.version;
    return m;
}

static void copy_selection(KlyEditor *ed, CodeTab *t, bool cut) {
    EdCodeDoc *d = &t->doc;
    KlyStrBuf s = { 0 };
    if (!ed_code_has_sel(d)) {
        /* nothing selected: the whole line */
        KlyStr l = ed_code_doc_line(d, d->cur.line);
        kly_sb_append(&s, l);
        kly_sb_append_char(&s, '\n');
        if (cut && !t->readonly) {
            EdCodePos a = { d->cur.line, 0 }, b = { d->cur.line + 1, 0 };
            if (b.line >= ed_code_doc_line_count(d)) b = (EdCodePos){ d->cur.line, (uint32_t)l.len };
            ed_code_replace(d, a, b, "", 0);
            ed_code_move(d, a, false);
        }
    } else {
        ed_code_sel_text(d, &s);
        if (cut && !t->readonly) ed_code_insert(d, "", ED_CODE_EDIT_OTHER);
    }
    igSetClipboardText(kly_sb_cstr(&s));
    kly_sb_free(&s);
    (void)ed;
}

static bool pressed(ImGuiKey k, ImGuiID id) { return igIsKeyPressed_InputFlags(k, ImGuiInputFlags_Repeat, id); }

/* Keyboard while the text area is active. */
/* Global shortcuts the text area lets through while it owns the keyboard:
 * the command palette, Save All and Play's keys (Ctrl+S is the tab's own
 * save, below). Returns the command to run after the keys are handled. */
static const char *passthrough(KlyEditor *ed, ImGuiID id) {
    static const char *const names[] = { "edit.command_palette", "play.start", "play.stop", "play.pause", "play.step" };
    for (uint32_t i = 0; i < ed->commands.len; i++) {
        const EdCommand *cm = &ed->commands.data[i];
        if (!cm->key) continue;
        bool listed = false;
        for (uint32_t k = 0; k < KLY_ARRAY_COUNT(names) && !listed; k++) listed = !strcmp(cm->name, names[k]);
        if (listed && igIsKeyChordPressed_InputFlags((ImGuiKeyChord)(cm->key | (int)cm->mods), 0, id)) return cm->name;
    }
    return NULL;
}

static void handle_keys(KlyEditor *ed, CodeTab *t, const View *v, ImGuiID id) {
    EdCode *c = state(ed);
    EdCodeDoc *d = &t->doc;
    ImGuiIO *io = igGetIO_Nil();
    bool ctrl = io->KeyCtrl || io->KeySuper, shift = io->KeyShift;
    bool ro = t->readonly;
    bool moved = false, edited = false, typed = false;
    uint32_t page = (uint32_t)KLY_MAX(1.0f, v->win_size.y / v->lh - 1);

    /* completion popup navigation first */
    if (c->comp_open) {
        if (pressed(ImGuiKey_Escape, id)) {
            comp_close(c);
            return;
        }
        if (pressed(ImGuiKey_DownArrow, id)) {
            c->comp_sel = (c->comp_sel + 1) % c->comp.len;
            return;
        }
        if (pressed(ImGuiKey_UpArrow, id)) {
            c->comp_sel = (c->comp_sel + c->comp.len - 1) % c->comp.len;
            return;
        }
        if (pressed(ImGuiKey_Enter, id) || pressed(ImGuiKey_KeypadEnter, id) || pressed(ImGuiKey_Tab, id)) {
            comp_accept(ed, t);
            return;
        }
    }

    EdCodePos p = d->cur;
    KlyStr line = ed_code_doc_line(d, p.line);
    if (pressed(ImGuiKey_LeftArrow, id)) {
        EdCodePos a, b;
        ed_code_sel_range(d, &a, &b);
        if (ed_code_has_sel(d) && !shift) p = a;
        else if (ctrl) p = ed_code_word_left(d, p);
        else if (p.col) p.col = ed_code_prev_col(line, p.col);
        else if (p.line) p = (EdCodePos){ p.line - 1, (uint32_t)ed_code_doc_line(d, p.line - 1).len };
        ed_code_move(d, p, shift);
        d->want_x = UINT32_MAX;
        moved = true;
    }
    if (pressed(ImGuiKey_RightArrow, id)) {
        EdCodePos a, b;
        ed_code_sel_range(d, &a, &b);
        if (ed_code_has_sel(d) && !shift) p = b;
        else if (ctrl) p = ed_code_word_right(d, p);
        else if (p.col < line.len) p.col = ed_code_next_col(line, p.col);
        else if (p.line + 1 < ed_code_doc_line_count(d)) p = (EdCodePos){ p.line + 1, 0 };
        ed_code_move(d, p, shift);
        d->want_x = UINT32_MAX;
        moved = true;
    }
    bool up = pressed(ImGuiKey_UpArrow, id), down = pressed(ImGuiKey_DownArrow, id);
    bool pgup = pressed(ImGuiKey_PageUp, id), pgdn = pressed(ImGuiKey_PageDown, id);
    if (up || down || pgup || pgdn) {
        uint32_t step = (pgup || pgdn) ? page : 1;
        if (ctrl && (up || down)) {
            /* Ctrl+Up/Down scrolls without moving */
            igSetScrollY_Float(igGetScrollY() + (up ? -v->lh : v->lh));
        } else {
            /* by row: a wrapped line's rows one at a time */
            p = ed_code_row_move(d, p, v->wrap, (up || pgup) ? -(int32_t)step : (int32_t)step, &d->want_x);
            uint32_t keep = d->want_x;
            ed_code_move(d, p, shift);
            d->want_x = keep;
            moved = true;
        }
    }
    if (pressed(ImGuiKey_Home, id)) {
        if (ctrl) p = (EdCodePos){ 0, 0 };
        else {
            uint32_t ind = 0;
            while (ind < line.len && (line.ptr[ind] == ' ' || line.ptr[ind] == '\t')) ind++;
            p.col = p.col == ind ? 0 : ind; /* first non-blank, then the line's start */
        }
        ed_code_move(d, p, shift);
        d->want_x = UINT32_MAX;
        moved = true;
    }
    if (pressed(ImGuiKey_End, id)) {
        uint32_t n = ed_code_doc_line_count(d);
        p = ctrl ? (EdCodePos){ n - 1, (uint32_t)ed_code_doc_line(d, n - 1).len } : (EdCodePos){ p.line, (uint32_t)line.len };
        ed_code_move(d, p, shift);
        d->want_x = UINT32_MAX;
        moved = true;
    }
    if (!ro && pressed(ImGuiKey_Backspace, id)) {
        if (ctrl && !ed_code_has_sel(d)) d->anchor = ed_code_word_left(d, d->cur);
        ed_code_backspace(d);
        edited = true;
        if (c->comp_open) typed = true;
    }
    if (!ro && pressed(ImGuiKey_Delete, id)) {
        if (shift && !ed_code_has_sel(d)) copy_selection(ed, t, true);
        else {
            if (ctrl && !ed_code_has_sel(d)) d->anchor = ed_code_word_right(d, d->cur);
            ed_code_delete(d);
        }
        edited = true;
    }
    if (!ro && (pressed(ImGuiKey_Enter, id) || pressed(ImGuiKey_KeypadEnter, id))) {
        ed_code_newline(d);
        edited = true;
    }
    if (!ro && pressed(ImGuiKey_Tab, id)) {
        ed_code_indent(d, shift);
        edited = true;
    }
    if (pressed(ImGuiKey_Escape, id)) {
        if (c->find_open) c->find_open = c->replace_open = false;
        else ed_code_move(d, d->cur, false);
    }
    if (pressed(ImGuiKey_F3, id) && c->find[0]) {
        uint32_t f = bar_flags(c);
        find_next(t, c->find, f, shift);
    }
    if (pressed(ImGuiKey_F12, id)) {
        EdCodePos a, b;
        ed_code_word_at(d, d->cur, &a, &b);
        char w[96];
        KlyStr l = ed_code_doc_line(d, a.line);
        snprintf(w, sizeof w, "%.*s", (int)(b.col - a.col), l.ptr + a.col);
        const EdCodeItem *it = ed_code_api_find(w);
        if (it && it->line) open_header(ed, it->line);
    }
    if (ctrl) {
        if (pressed(ImGuiKey_Z, id) && !ro) {
            if (shift ? ed_code_redo(d) : ed_code_undo(d)) edited = true;
        }
        if (pressed(ImGuiKey_Y, id) && !ro && ed_code_redo(d)) edited = true;
        if (pressed(ImGuiKey_A, id)) ed_code_select_all(d);
        if (pressed(ImGuiKey_C, id) || pressed(ImGuiKey_Insert, id)) copy_selection(ed, t, false);
        if (pressed(ImGuiKey_X, id) && !ro) {
            copy_selection(ed, t, true);
            edited = true;
        }
        if (pressed(ImGuiKey_V, id) && !ro) {
            const char *clip = igGetClipboardText();
            if (clip && clip[0]) ed_code_insert(d, clip, ED_CODE_EDIT_OTHER);
            edited = true;
        }
        if (pressed(ImGuiKey_S, id)) {
            if (shift) kly_editor_save_all(ed);
            else ed_code_save_current(ed);
        }
        if (pressed(ImGuiKey_F, id) || pressed(ImGuiKey_H, id)) {
            c->find_open = true;
            c->replace_open = igIsKeyDown_Nil(ImGuiKey_H) || c->replace_open;
            c->find_focus = true;
            if (ed_code_has_sel(d)) {
                KlyStrBuf s = { 0 };
                ed_code_sel_text(d, &s);
                if (!strchr(kly_sb_cstr(&s), '\n')) snprintf(c->find, sizeof c->find, "%s", kly_sb_cstr(&s));
                kly_sb_free(&s);
            }
        }
        if (pressed(ImGuiKey_G, id)) {
            c->goto_open = true;
            c->goto_focus = true;
            c->goto_line[0] = 0;
        }
        if (pressed(ImGuiKey_Slash, id) && !ro) {
            ed_code_toggle_comment(d);
            edited = true;
        }
        if (pressed(ImGuiKey_Space, id)) comp_update(ed, t, true);
        if (pressed(ImGuiKey_W, id)) {
            kly_editor_code_close(ed, (uint32_t)c->current);
            return;
        }
    } else if (shift && pressed(ImGuiKey_Insert, id) && !ro) {
        const char *clip = igGetClipboardText();
        if (clip && clip[0]) ed_code_insert(d, clip, ED_CODE_EDIT_OTHER);
        edited = true;
    }

    /* Alt+Z: word wrap on or off (the Z it may also type is dropped) */
    bool alt_z = io->KeyAlt && !ctrl && pressed(ImGuiKey_Z, id);
    if (alt_z) kly_editor_code_set_wrap(ed, !ed->code_wrap);
    /* typed characters */
    if ((!ctrl || io->KeyAlt) && !alt_z) {
        for (int i = 0; i < io->InputQueueCharacters.Size; i++) {
            unsigned int ch = io->InputQueueCharacters.Data[i];
            if (ch < 32 || ch == 127 || ro) continue;
            char u[5] = { 0 };
            igImTextCharToUtf8(u, ch);
            ed_code_type(d, u);
            edited = typed = true;
        }
    }
    io->InputQueueCharacters.Size = 0;

    if (moved) {
        if (c->comp_open) {
            EdCodePos s;
            char prefix[128];
            bool member;
            typed_prefix(d, &s, prefix, sizeof prefix, &member);
            if (ed_code_pos_cmp(s, c->comp_start) != 0 || ed_code_pos_cmp(d->cur, s) < 0) comp_close(c);
        }
        t->scroll_to_cursor = true;
    }
    if (edited) {
        t->scroll_to_cursor = true;
        if (typed) comp_update(ed, t, false);
        else comp_close(c);
    }
}

static void handle_mouse(KlyEditor *ed, CodeTab *t, const View *v, ImGuiID id, bool hovered) {
    EdCode *c = state(ed);
    EdCodeDoc *d = &t->doc;
    ImVec2 m = igGetMousePos();
    ImGuiIO *io = igGetIO_Nil();
    if (hovered && igIsMouseClicked_Bool(0, false)) {
        igSetActiveID(id, igGetCurrentWindow());
        igSetFocusID(id, igGetCurrentWindow());
        comp_close(c);
        EdCodePos p = pos_at(v, d, m);
        int clicks = igGetMouseClickedCount(0);
        bool in_gutter = m.x < v->win_pos.x + v->gutter_w;
        if (in_gutter) {
            /* the whole line */
            d->anchor = (EdCodePos){ p.line, 0 };
            uint32_t n = ed_code_doc_line_count(d);
            d->cur = p.line + 1 < n ? (EdCodePos){ p.line + 1, 0 } : (EdCodePos){ p.line, (uint32_t)ed_code_doc_line(d, p.line).len };
        } else if (clicks == 2) {
            ed_code_word_at(d, p, &d->anchor, &d->cur);
        } else if (clicks >= 3) {
            d->anchor = (EdCodePos){ p.line, 0 };
            d->cur = (EdCodePos){ p.line, (uint32_t)ed_code_doc_line(d, p.line).len };
        } else if (io->KeyCtrl) {
            /* Ctrl+click: go to the API declaration */
            EdCodePos a, b;
            ed_code_word_at(d, p, &a, &b);
            char w[96];
            snprintf(w, sizeof w, "%.*s", (int)(b.col - a.col), ed_code_doc_line(d, a.line).ptr + a.col);
            const EdCodeItem *it = ed_code_api_find(w);
            ed_code_move(d, p, false);
            if (it && it->line) open_header(ed, it->line);
        } else {
            ed_code_move(d, p, io->KeyShift);
        }
        d->want_x = UINT32_MAX;
        d->merge_open = false;
        c->dragging = clicks == 1 && !in_gutter;
    }
    if (c->dragging) {
        if (!igIsMouseDown_Nil(0)) {
            c->dragging = false;
        } else {
            EdCodePos p = pos_at(v, d, m);
            d->cur = ed_code_clamp(d, p);
            /* dragging past an edge scrolls */
            if (m.y < v->win_pos.y) igSetScrollY_Float(igGetScrollY() - v->lh);
            if (m.y > v->win_pos.y + v->win_size.y) igSetScrollY_Float(igGetScrollY() + v->lh);
        }
    }
}

static void draw_popups(KlyEditor *ed, CodeTab *t, const View *v, const Palette *pal) {
    EdCode *c = state(ed);
    EdCodeDoc *d = &t->doc;
    KlyStr line = ed_code_doc_line(d, d->cur.line);
    ImVec2 cp = cell_pos(v, d->cur.line, line, d->cur.col);
    float cx = cp.x, cy = cp.y;
    ImDrawList *fg = igGetForegroundDrawList_ViewportPtr(igGetMainViewport());
    const EdTheme *th = ed->light ? &ed->theme_light : &ed->theme_dark;
    ImU32 bg = ed_rgba(th->colors[ED_COL_PANEL_ALT]), border = ed_rgba(th->colors[ED_COL_BORDER]);
    ImU32 text = ed_rgba(th->colors[ED_COL_TEXT]), dim = ed_rgba(th->colors[ED_COL_TEXT_DIM]);

    /* the signature of the call being typed, above the line */
    uint32_t arg = 0;
    const EdCodeItem *call = c->active ? call_at(d, &arg) : NULL;
    if (call) {
        const char *sig = call->signature;
        ImVec2 sz = ImFont_CalcTextSizeA(v->font, v->fs, 1e9f, 0, sig, NULL, NULL);
        float x = KLY_MAX(v->win_pos.x, cx - v->cw * 4), y = cy - v->lh * 1.4f - 4;
        if (y < v->win_pos.y) y = cy + v->lh + 2 + (c->comp_open ? v->lh * 9 : 0);
        ImDrawList_AddRectFilled(fg, ed_v2(x - 6, y - 3), ed_v2(x + sz.x + 6, y + v->lh + 3), bg, 4, 0);
        ImDrawList_AddRect(fg, ed_v2(x - 6, y - 3), ed_v2(x + sz.x + 6, y + v->lh + 3), border, 4, 1, 0);
        ImDrawList_AddText_FontPtr(fg, v->font, v->fs, ed_v2(x, y), text, sig, NULL, 0, NULL);
        /* the argument being typed */
        const char *open = strchr(sig, '(');
        if (open) {
            const char *a = open + 1;
            int depth = 0;
            uint32_t k = 0;
            for (const char *s = a; *s; s++) {
                if (*s == '(') depth++;
                else if (*s == ')' && depth-- == 0) {
                    if (k == arg) {
                        float x0 = x + ImFont_CalcTextSizeA(v->font, v->fs, 1e9f, 0, sig, a, NULL).x;
                        float x1 = x + ImFont_CalcTextSizeA(v->font, v->fs, 1e9f, 0, sig, s, NULL).x;
                        ImDrawList_AddLine(fg, ed_v2(x0, y + v->lh), ed_v2(x1, y + v->lh), pal->caret, 2);
                    }
                    break;
                } else if (*s == ',' && depth == 0) {
                    if (k == arg) {
                        float x0 = x + ImFont_CalcTextSizeA(v->font, v->fs, 1e9f, 0, sig, a, NULL).x;
                        float x1 = x + ImFont_CalcTextSizeA(v->font, v->fs, 1e9f, 0, sig, s, NULL).x;
                        ImDrawList_AddLine(fg, ed_v2(x0, y + v->lh), ed_v2(x1, y + v->lh), pal->caret, 2);
                        break;
                    }
                    k++;
                    a = s + 1;
                    while (*a == ' ') a++;
                }
            }
        }
        ed_kui_anchor_rect("code.signature", x - 6, y - 3, sz.x + 12, v->lh + 6);
        snprintf(ed->tooltip, sizeof ed->tooltip, "%s", sig);
    }

    /* completion, below the cursor */
    if (c->comp_open && c->comp.len) {
        uint32_t show = KLY_MIN(c->comp.len, 8u);
        uint32_t first = c->comp_sel >= show ? c->comp_sel - show + 1 : 0;
        float w = 0, dw = 0;
        for (uint32_t i = first; i < first + show; i++) {
            w = KLY_MAX(w, ImFont_CalcTextSizeA(v->font, v->fs, 1e9f, 0, c->comp.data[i], NULL, NULL).x);
            const char *det = c->comp_detail.data[i];
            dw = KLY_MAX(dw, KLY_MIN(ImFont_CalcTextSizeA(v->font, v->fs, 1e9f, 0, det, NULL, NULL).x, v->cw * 48));
        }
        float x = KLY_MAX(v->win_pos.x, cell_pos(v, d->cur.line, line, c->comp_start.col).x), y = cy + v->lh + 2;
        float bw = w + dw + v->cw * 4, bh = (float)show * v->lh + 6;
        if (y + bh > v->win_pos.y + v->win_size.y && cy - bh - 2 > v->win_pos.y) y = cy - bh - 2;
        ImDrawList_AddRectFilled(fg, ed_v2(x, y), ed_v2(x + bw, y + bh), bg, 4, 0);
        ImDrawList_AddRect(fg, ed_v2(x, y), ed_v2(x + bw, y + bh), border, 4, 1, 0);
        ImGuiIO *io = igGetIO_Nil();
        for (uint32_t i = first; i < first + show; i++) {
            float ry = y + 3 + (float)(i - first) * v->lh;
            bool hover = io->MousePos.x >= x && io->MousePos.x < x + bw && io->MousePos.y >= ry && io->MousePos.y < ry + v->lh;
            if (i == c->comp_sel) ImDrawList_AddRectFilled(fg, ed_v2(x + 2, ry), ed_v2(x + bw - 2, ry + v->lh), pal->sel, 3, 0);
            ImDrawList_AddText_FontPtr(fg, v->font, v->fs, ed_v2(x + v->cw, ry), text, c->comp.data[i], NULL, 0, NULL);
            ImVec4 clip = { x + w + v->cw * 2.5f, ry, x + bw - v->cw * 0.5f, ry + v->lh };
            ImDrawList_AddText_FontPtr(fg, v->font, v->fs, ed_v2(x + w + v->cw * 2.5f, ry), dim, c->comp_detail.data[i], NULL, 0,
                                       &clip);
            if (hover && igIsMouseClicked_Bool(0, false)) {
                c->comp_sel = i;
                comp_accept(ed, t);
                c->focus_text = true;
                break;
            }
        }
        ed_kui_anchor_rect("code.completion", x, y, bw, bh);
    }
}

static void draw_text(KlyEditor *ed, CodeTab *t, const View *view, const Palette *pal, bool focused) {
    const View *v = view;
    EdCode *c = state(ed);
    EdCodeDoc *d = &t->doc;
    ImDrawList *dl = igGetWindowDrawList();
    uint32_t n = ed_code_doc_line_count(d);
    float sy = igGetScrollY();
    uint32_t first_row = (uint32_t)KLY_MAX(0.0f, sy / v->lh);
    uint32_t first = KLY_MIN(line_at_row(v, first_row), n ? n - 1 : 0);
    uint32_t last = KLY_MIN(n, line_at_row(v, first_row + (uint32_t)(v->win_size.y / v->lh) + 2) + 1);
    EdCodePos sa, sb;
    ed_code_sel_range(d, &sa, &sb);
    bool has_sel = ed_code_has_sel(d);
    EdCodePos ba = { 0 }, bb = { 0 };
    bool bracket = focused && !t->markdown && ed_code_match_bracket(d, &ba, &bb);
    uint32_t ff = bar_flags(c);
    EdCodeFinder *finder = c->find_open ? ed_code_finder_new(c->find, ff) : NULL;
    KlyVec(uint8_t) cls = { 0 };
    ImDrawList_AddRectFilled(dl, v->win_pos, ed_v2_add(v->win_pos, v->win_size), pal->bg, 0, 0);
    for (uint32_t i = first; i < last; i++) {
        KlyStr l = ed_code_doc_line(d, i);
        if (i == d->cur.line && !has_sel) {
            float y0 = line_y(v, i);
            ImDrawList_AddRectFilled(dl, ed_v2(v->win_pos.x, y0), ed_v2(v->win_pos.x + v->win_size.x, y0 + (float)rows_in(v, i) * v->lh),
                                     pal->cur_line, 0, 0);
        }
        kly_vec_resize(&cls, (uint32_t)l.len + 1);
        ed_code_classify(d, i, cls.data, t->markdown);
        /* each row draws the whole line shifted left to the row's first cell,
         * clipped to the row (without wrap: one row, unshifted) */
        uint32_t rows = rows_in(v, i);
        for (uint32_t r = 0; r < rows; r++) {
            View rv = *v;
            rv.origin.x -= (float)row_x(v, i, r) * v->cw;
            float y = line_y(v, i) + (float)r * v->lh;
            float tx = v->origin.x + v->gutter_w;
            ImVec4 fine = { v->wrap ? tx : -1e9f, y, v->wrap ? tx + (float)row_w(v, i, r) * v->cw + 1 : 1e9f, y + v->lh };
            if (v->wrap) ImDrawList_PushClipRect(dl, ed_v2(fine.x, fine.y), ed_v2(fine.z, fine.w), true);
            v = &rv;
            /* selection */
            if (has_sel && i >= sa.line && i <= sb.line) {
                uint32_t a = i == sa.line ? sa.col : 0, b = i == sb.line ? sb.col : (uint32_t)l.len;
                float x0 = cell_x(v, l, a), x1 = cell_x(v, l, b) + (i < sb.line ? v->cw * 0.5f : 0);
                ImDrawList_AddRectFilled(dl, ed_v2(x0, y), ed_v2(x1, y + v->lh), pal->sel, 0, 0);
            }
            /* find matches */
            if (finder)
                for (uint32_t col = 0, fl; col < l.len; col++)
                    if (ed_code_finder_at(finder, l, col, &fl)) {
                        ImDrawList_AddRectFilled(dl, ed_v2(cell_x(v, l, col), y), ed_v2(cell_x(v, l, col + fl), y + v->lh),
                                                 pal->find, 2, 0);
                        col += fl - 1;
                    }
            if (bracket && (ba.line == i || bb.line == i)) {
                EdCodePos bp[2] = { ba, bb };
                for (int k = 0; k < 2; k++)
                    if (bp[k].line == i)
                        ImDrawList_AddRect(dl, ed_v2(cell_x(v, l, bp[k].col), y), ed_v2(cell_x(v, l, bp[k].col + 1), y + v->lh),
                                           pal->bracket, 2, 1.0f, 0);
            }
            /* the text, a run per class */
            uint32_t s = 0;
            while (s < l.len) {
                if (l.ptr[s] == '\t') {
                    s++;
                    continue;
                }
                uint32_t e = s + 1;
                while (e < l.len && cls.data[e] == cls.data[s] && l.ptr[e] != '\t') e++;
                ImDrawList_AddText_FontPtr(dl, v->font, v->fs, ed_v2(cell_x(v, l, s), y + (v->lh - v->fs) * 0.5f),
                                           pal->cls[cls.data[s]], l.ptr + s, l.ptr + e, 0, v->wrap ? &fine : NULL);
                s = e;
            }
            if (v->wrap) ImDrawList_PopClipRect(dl);
            v = view;
        }
    }
    kly_vec_free(&cls);
    ed_code_finder_free(finder);
    /* diagnostics: an underline from the column to the end of its token */
    refresh_markers(ed);
    kly_vec_foreach(CodeMarker, m, &c->markers) {
        if (m->line < first || m->line >= last) continue;
        KlyStr l = ed_code_doc_line(d, m->line);
        uint32_t a = KLY_MIN(m->col, (uint32_t)l.len), b = a;
        while (b < l.len && ed_code_ident_char(l.ptr[b])) b++;
        if (b == a) b = l.len > a ? ed_code_next_col(l, a) : a;
        if (b == a) { /* at the end of a line: its last character */
            a = a ? ed_code_prev_col(l, a) : 0;
            b = (uint32_t)l.len;
        }
        if (a == b) {
            a = 0;
            b = (uint32_t)l.len;
        }
        ImVec2 pa = cell_pos(v, m->line, l, a), pb = cell_pos(v, m->line, l, b);
        if (pb.y != pa.y) pb.x = cell_x(v, l, a) + (float)(b - a) * v->cw; /* wrapped: to the row's end */
        wavy(dl, pa.x, KLY_MAX(pb.x, pa.x + v->cw), pa.y + v->lh - 2, m->severity == KLY_DIAG_ERROR ? pal->error : pal->warning);
    }
    /* the caret */
    if (focused) {
        KlyStr l = ed_code_doc_line(d, d->cur.line);
        ImVec2 cp = cell_pos(v, d->cur.line, l, d->cur.col);
        float x = cp.x, y = cp.y;
        ImDrawList_AddRectFilled(dl, ed_v2(x, y + 1), ed_v2(x + 2, y + v->lh - 1), pal->caret, 0, 0);
    }
    /* the gutter: fixed while the text scrolls sideways */
    float gx = v->win_pos.x;
    ImDrawList_AddRectFilled(dl, ed_v2(gx, v->win_pos.y), ed_v2(gx + v->gutter_w - v->cw * 0.5f, v->win_pos.y + v->win_size.y),
                             pal->gutter, 0, 0);
    for (uint32_t i = first; i < last; i++) {
        float y = line_y(v, i);
        char num[16];
        int len = snprintf(num, sizeof num, "%u", i + 1);
        float w = (float)len * v->cw;
        ImDrawList_AddText_FontPtr(dl, v->font, v->fs, ed_v2(gx + v->gutter_w - v->cw * 1.5f - w, y + (v->lh - v->fs) * 0.5f),
                                   i == d->cur.line ? pal->line_no_cur : pal->line_no, num, NULL, 0, NULL);
    }
    kly_vec_foreach(CodeMarker, m, &c->markers) {
        if (m->line < first || m->line >= last) continue;
        float y = line_y(v, m->line) + v->lh * 0.5f, x = gx + v->cw * 0.9f, r = v->lh * 0.28f;
        if (m->severity == KLY_DIAG_ERROR) ImDrawList_AddCircleFilled(dl, ed_v2(x, y), r, pal->error, 12);
        else ImDrawList_AddTriangleFilled(dl, ed_v2(x, y - r), ed_v2(x + r, y + r), ed_v2(x - r, y + r), pal->warning);
        char an[48];
        snprintf(an, sizeof an, "code.marker.%u", m->line + 1);
        ed_kui_anchor_rect(an, x - r, y - r, 2 * r, 2 * r);
    }
}

/* Hover help: a diagnostic's message, an API name's signature. */
static void hover_help(KlyEditor *ed, CodeTab *t, const View *v, bool hovered) {
    if (!hovered || igIsMouseDown_Nil(0)) return;
    EdCode *c = state(ed);
    EdCodeDoc *d = &t->doc;
    ImVec2 m = igGetMousePos();
    EdCodePos p = pos_at(v, d, m);
    float fy = (m.y - v->origin.y) / v->lh;
    if (fy < 0 || (uint32_t)fy >= (v->row0 ? v->row0[v->lines] : ed_code_doc_line_count(d))) return;
    bool gutter = m.x < v->win_pos.x + v->gutter_w;
    KlyStrBuf tip = { 0 };
    kly_vec_foreach(CodeMarker, mk, &c->markers) {
        if (mk->line != p.line) continue;
        KlyStr l = ed_code_doc_line(d, mk->line);
        uint32_t b = mk->col;
        while (b < l.len && ed_code_ident_char(l.ptr[b])) b++;
        if (gutter || (p.col + 1 >= mk->col && p.col <= b + 1)) {
            if (tip.len) kly_sb_append_char(&tip, '\n');
            kly_sb_appendf(&tip, "%s: %s", mk->severity == KLY_DIAG_ERROR ? "error" : "warning", mk->message);
        }
    }
    if (!tip.len && !gutter) {
        EdCodePos a, b;
        ed_code_word_at(d, p, &a, &b);
        if (b.col > a.col) {
            char w[96];
            snprintf(w, sizeof w, "%.*s", (int)(b.col - a.col), ed_code_doc_line(d, a.line).ptr + a.col);
            const EdCodeItem *it = ed_code_api_find(w);
            if (it) kly_sb_appendf(&tip, "%s%s%s", it->signature, it->doc[0] ? "\n\n" : "", it->doc);
        }
    }
    if (tip.len) {
        igSetTooltip("%s", kly_sb_cstr(&tip));
        snprintf(ed->tooltip, sizeof ed->tooltip, "%s", kly_sb_cstr(&tip));
    }
    kly_sb_free(&tip);
}

static void text_area(KlyEditor *ed, CodeTab *t, float height) {
    EdCode *c = state(ed);
    EdTheme *th = ed->light ? &ed->theme_light : &ed->theme_dark;
    View v = { 0 };
    v.font = ed->font_mono ? ed->font_mono : igGetFont();
    v.fs = th->mono_size * ed->scale;
    igPushFont(v.font, v.fs);
    v.cw = ImFont_CalcTextSizeA(v.font, v.fs, 1e9f, 0, "M", NULL, NULL).x;
    v.lh = floorf(v.fs * 1.4f);
    uint32_t n = ed_code_doc_line_count(&t->doc);
    int digits = 1;
    for (uint32_t k = n; k >= 10; k /= 10) digits++;
    v.gutter_w = (float)(KLY_MAX(digits, 3) + 3) * v.cw;
    ImVec2 avail = igGetContentRegionAvail();
    v.lines = n;
    if (ed->code_wrap) {
        /* rows as wide as the text area (less the gutter and a scrollbar) */
        v.wrap = (uint32_t)KLY_MAX(20.0f, (avail.x - v.gutter_w - igGetStyle()->ScrollbarSize - v.cw) / v.cw);
        wrap_rows(t, v.wrap);
        v.row0 = t->row0.data;
        v.rowx = t->rowx.data;
        igSetNextWindowContentSize(ed_v2(0, (float)t->row0.data[n] * v.lh + avail.y * 0.5f));
    } else {
        igSetNextWindowContentSize(ed_v2(v.gutter_w + (float)(max_cells(t) + 8) * v.cw, (float)n * v.lh + avail.y * 0.5f));
    }
    igPushStyleColor_U32(ImGuiCol_ChildBg, palette(ed).bg);
    igBeginChild_Str("##code_text", ed_v2(0, height), ImGuiChildFlags_None,
                     (v.wrap ? 0 : ImGuiWindowFlags_HorizontalScrollbar) | ImGuiWindowFlags_NoNavInputs | ImGuiWindowFlags_NoMove);
    igPopStyleColor(1);
    v.win_pos = igGetWindowPos();
    v.win_size = igGetWindowSize();
    v.origin = igGetCursorScreenPos();
    ImGuiID id = igGetID_Str("##code_text_area");
    ImRect_c bb = { v.win_pos, ed_v2_add(v.win_pos, v.win_size) };
    igItemAdd(bb, id, NULL, 0);
    ed_kui_anchor_rect("code.text", v.win_pos.x, v.win_pos.y, v.win_size.x, v.win_size.y);
    ImVec2 m = igGetMousePos();
    /* hovered while it is the active item too (it is, while typing) */
    ImGuiHoveredFlags hf = igGetActiveID() == id ? ImGuiHoveredFlags_AllowWhenBlockedByActiveItem : 0;
    bool hovered = igIsWindowHovered(hf) && m.x >= bb.Min.x && m.y >= bb.Min.y && m.x < bb.Max.x && m.y < bb.Max.y;
    if (c->focus_text && !ed_prompt_open(ed)) {
        igSetActiveID(id, igGetCurrentWindow());
        igSetFocusID(id, igGetCurrentWindow());
        c->focus_text = false;
    }
    /* a click anywhere else lets go of the keyboard, as a text field does:
     * while the text is the active item, ImGui blocks every other item's
     * hover (the menu bar, the other panels' buttons) */
    if (igGetActiveID() == id && !hovered &&
        (igIsMouseClicked_Bool(ImGuiMouseButton_Left, false) || igIsMouseClicked_Bool(ImGuiMouseButton_Right, false) ||
         igIsMouseClicked_Bool(ImGuiMouseButton_Middle, false)))
        igClearActiveID();
    handle_mouse(ed, t, &v, id, hovered);
    c->active = igGetActiveID() == id && !ed_prompt_open(ed);
    if (c->active) {
        /* the rest of the editor stays hoverable (and so clickable at the
         * first click: the menu bar is drawn before this panel) */
        igGetCurrentContext()->ActiveIdAllowOverlap = true;
        igSetActiveIdUsingAllKeyboardKeys();
        igGetCurrentContext()->WantTextInputNextFrame = 1;
        ed->code_keys = true;
        if (hovered) igSetMouseCursor(ImGuiMouseCursor_TextInput);
        const char *global = passthrough(ed, id);
        char run[64] = "";
        if (global) snprintf(run, sizeof run, "%s", global);
        else handle_keys(ed, t, &v, id);
        if (run[0]) kly_editor_run_command(ed, run);
        t = cur_tab(ed); /* Ctrl+W may close it */
    } else if (hovered) {
        igSetMouseCursor(ImGuiMouseCursor_TextInput);
    }
    if (t && t == cur_tab(ed)) {
        /* keep the cursor in view */
        if (t->scroll_to_cursor) {
            KlyStr l = ed_code_doc_line(&t->doc, t->doc.cur.line);
            ImVec2 cp = cell_pos(&v, t->doc.cur.line, l, t->doc.cur.col);
            float y = cp.y - v.origin.y, x = cp.x - v.origin.x - v.gutter_w;
            float sy = igGetScrollY(), sx = igGetScrollX(), vh = v.win_size.y - igGetStyle()->ScrollbarSize;
            float vw = v.win_size.x - v.gutter_w - igGetStyle()->ScrollbarSize;
            if (t->center_cursor && (y < sy || y + v.lh > sy + vh)) igSetScrollY_Float(KLY_MAX(0.0f, y - vh * 0.4f));
            else if (y < sy) igSetScrollY_Float(y);
            else if (y + v.lh > sy + vh) igSetScrollY_Float(y + v.lh - vh);
            if (x < sx) igSetScrollX_Float(KLY_MAX(0.0f, x - v.cw * 4));
            else if (x + v.cw > sx + vw) igSetScrollX_Float(x + v.cw * 4 - vw);
            t->scroll_to_cursor = t->center_cursor = false;
        }
        Palette pal = palette(ed);
        draw_text(ed, t, &v, &pal, c->active);
        hover_help(ed, t, &v, hovered);
        if (c->active) draw_popups(ed, t, &v, &pal);
    }
    igEndChild();
    igPopFont();
}

/* ---- the panel ---- */

static void find_bar(KlyEditor *ed, CodeTab *t) {
    EdCode *c = state(ed);
    uint32_t f = bar_flags(c);
    igPushID_Str("find");
    igSetNextItemWidth(220);
    if (c->find_focus) {
        igSetKeyboardFocusHere(0);
        c->find_focus = false;
    }
    bool enter = igInputTextWithHint("##find", "Find", c->find, sizeof c->find, ImGuiInputTextFlags_EnterReturnsTrue, NULL, NULL);
    ed_kui_anchor("code.find.text");
    if (enter) {
        find_next(t, c->find, f, igGetIO_Nil()->KeyShift);
        igSetKeyboardFocusHere(-1);
    }
    if (igIsItemActive() && igIsKeyPressed_Bool(ImGuiKey_Escape, false)) {
        c->find_open = c->replace_open = false;
        c->focus_text = true;
    }
    igSameLine(0, 4);
    igCheckbox("Aa", &c->match_case);
    if (igIsItemHovered(0)) igSetTooltip("Match case");
    ed_kui_anchor("code.find.case");
    igSameLine(0, 4);
    igCheckbox("Word", &c->whole_word);
    if (igIsItemHovered(0)) igSetTooltip("Whole word");
    ed_kui_anchor("code.find.word");
    igSameLine(0, 4);
    igCheckbox(".*", &c->regex);
    if (igIsItemHovered(0))
        igSetTooltip("Regular expression: . [a-z] \\d \\w \\s \\b ^ $ ( ) | * + ? {m,n}; Replace takes $0 and $1 .. $9");
    ed_kui_anchor("code.find.regex");
    igSameLine(0, 8);
    if (igSmallButton("Prev")) find_next(t, c->find, f, true);
    igSameLine(0, 4);
    if (igSmallButton("Next")) find_next(t, c->find, f, false);
    ed_kui_anchor("code.find.next");
    igSameLine(0, 8);
    uint32_t count = c->find[0] ? ed_code_count(&t->doc, c->find, f) : 0;
    if (c->find[0] && c->regex && !ed_code_regex_valid(c->find)) {
        kui_text_dim("not a valid pattern");
        ed_kui_anchor("code.find.invalid");
    } else if (c->find[0]) {
        kui_text_dim("%u match%s", count, count == 1 ? "" : "es");
    }
    igSameLine(0, 8);
    if (igSmallButton(c->replace_open ? "Hide Replace" : "Replace...")) c->replace_open = !c->replace_open;
    igSameLine(0, 8);
    if (igSmallButton("x")) c->find_open = c->replace_open = false;
    if (c->replace_open && !t->readonly) {
        igSetNextItemWidth(220);
        bool r = igInputTextWithHint("##replace", "Replace with", c->replace, sizeof c->replace,
                                     ImGuiInputTextFlags_EnterReturnsTrue, NULL, NULL);
        ed_kui_anchor("code.replace.text");
        igSameLine(0, 4);
        if (igSmallButton("Replace") || r) replace_one(t, c->find, c->replace, f);
        ed_kui_anchor("code.replace.one");
        igSameLine(0, 4);
        if (igSmallButton("Replace All")) {
            uint32_t k = ed_code_replace_all(&t->doc, c->find, c->replace, f);
            ed_toast(ed, "Replaced %u", k);
        }
        ed_kui_anchor("code.replace.all");
    }
    igPopID();
}

static void goto_bar(KlyEditor *ed, CodeTab *t) {
    EdCode *c = state(ed);
    igSetNextItemWidth(120);
    if (c->goto_focus) {
        igSetKeyboardFocusHere(0);
        c->goto_focus = false;
    }
    bool enter = igInputTextWithHint("##goto", "Line", c->goto_line, sizeof c->goto_line,
                                     ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CharsDecimal, NULL, NULL);
    ed_kui_anchor("code.goto.text");
    igSameLine(0, 4);
    if (igSmallButton("Go") || enter) {
        uint32_t line = (uint32_t)strtoul(c->goto_line, NULL, 10);
        if (line) go_to(t, line);
        c->goto_open = false;
        c->focus_text = true;
    }
    igSameLine(0, 4);
    kui_text_dim("of %u", ed_code_doc_line_count(&t->doc));
    if (igIsKeyPressed_Bool(ImGuiKey_Escape, false)) c->goto_open = false;
}

static void settings_popup(KlyEditor *ed) {
    EdCode *c = state(ed);
    if (c->settings_open) {
        igOpenPopup_Str("Code editor settings##code", 0);
        snprintf(c->ext_edit, sizeof c->ext_edit, "%s", ed->code_external[0] ? ed->code_external : "code -g \"{file}:{line}\"");
        c->settings_open = false;
    }
    if (!igBeginPopup("Code editor settings##code", 0)) return;
    ed_kui_anchor("code.settings");
    kui_text_accent("Open scripts in");
    bool external = ed->code_external[0] != 0;
    if (igRadioButton_Bool("The built-in code editor", !external)) kly_editor_code_set_external(ed, "");
    ed_kui_anchor("code.settings.builtin");
    if (igRadioButton_Bool("An external editor:", external)) kly_editor_code_set_external(ed, c->ext_edit);
    ed_kui_anchor("code.settings.external");
    igSetNextItemWidth(420);
    if (igInputText("##cmd", c->ext_edit, sizeof c->ext_edit, 0, NULL, NULL) && external)
        kly_editor_code_set_external(ed, c->ext_edit);
    kui_text_dim("{file}, {line} and {column} are filled in; quote {file} for paths with spaces.");
    kui_text_dim("Examples: code -g \"{file}:{line}\"   subl \"{file}:{line}\"   gvim +{line} \"{file}\"");
    igEndPopup();
}

void ed_code_panel(KlyEditor *ed, void *user) {
    KLY_UNUSED(user);
    EdCode *c = state(ed);
    reap(c);
    /* toolbar */
    CodeTab *t = cur_tab(ed);
    bool file = t && t->kind == TAB_FILE;
    igBeginDisabled(!file || !ed_code_doc_dirty(&t->doc));
    if (kui_button(KUI_ICON_SAVE " Save")) ed_code_save_current(ed);
    ed_kui_anchor("code.save");
    igEndDisabled();
    igSameLine(0, 4);
    igBeginDisabled(!t);
    if (kui_button(KUI_ICON_SEARCH " Find")) {
        c->find_open = !c->find_open;
        c->find_focus = c->find_open;
    }
    ed_kui_anchor("code.find");
    igSameLine(0, 4);
    if (kui_button("Go to Line")) {
        c->goto_open = !c->goto_open;
        c->goto_focus = c->goto_open;
        c->goto_line[0] = 0;
    }
    igEndDisabled();
    igSameLine(0, 4);
    bool wrap = ed->code_wrap;
    if (kui_checkbox("Wrap", &wrap)) kly_editor_code_set_wrap(ed, wrap);
    ed_kui_anchor("code.wrap");
    if (igIsItemHovered(0)) igSetTooltip("Word wrap: long lines continue on the next row at the panel's edge (Alt+Z)");
    igSameLine(0, 4);
    if (kui_button(KUI_ICON_PLUS " New")) kly_editor_new_script_dialog(ed, false);
    ed_kui_anchor("code.new");
    if (igIsItemHovered(0)) igSetTooltip("A new script or header in scripts/");
    igSameLine(0, 4);
    if (kui_button(KUI_ICON_FILE " API Docs")) kly_editor_code_open_docs(ed);
    ed_kui_anchor("code.docs");
    if (igIsItemHovered(0)) igSetTooltip("The script API (docs/scripting.md), offline");
    igSameLine(0, 4);
    if (kui_button(KUI_ICON_GLOBE)) kly_platform_open_url("https://klytotech.dev/");
    if (igIsItemHovered(0)) igSetTooltip("klytotech.dev: the manual online");
    igSameLine(0, 4);
    if (kui_button(KUI_ICON_GEAR)) c->settings_open = true;
    if (igIsItemHovered(0)) igSetTooltip("Code editor settings (built-in or external editor)");
    ed_kui_anchor("code.settings.button");
    settings_popup(ed);
    /* build status, right aligned */
    char status[96];
    int level;
    build_status(ed, status, sizeof status, &level);
    float sw = igCalcTextSize(status, NULL, false, -1).x;
    igSameLine(KLY_MAX(igGetCursorPosX() + 8, igGetWindowWidth() - sw - 16), -1);
    const EdTheme *th = ed->light ? &ed->theme_light : &ed->theme_dark;
    uint32_t col = level == 3 ? th->colors[ED_COL_ERROR] : level == 2 ? th->colors[ED_COL_WARNING]
                   : level == 4 ? th->colors[ED_COL_SUCCESS] : th->colors[ED_COL_TEXT_DIM];
    igTextColored(ed_rgba_v4(col), "%s", status);
    ed_kui_anchor("code.status");
    if (igIsItemHovered(0)) igSetTooltip("Scripts build when saved; click for the Problems panel");
    if (igIsItemClicked(0)) kly_editor_show_panel(ed, "Problems", true);

    if (!c->tabs.len) {
        igSpacing();
        kui_text_dim("No files open.");
        kui_text_dim("Double-click a script in Assets, use Edit Script in the Inspector, or click a problem.");
        return;
    }
    /* tabs */
    if (igBeginTabBar("##code_tabs", ImGuiTabBarFlags_Reorderable | ImGuiTabBarFlags_FittingPolicyScroll)) {
        int32_t close = -1;
        for (uint32_t i = 0; i < c->tabs.len; i++) {
            CodeTab *ti = c->tabs.data[i];
            bool open = true;
            ImGuiTabItemFlags fl = ed_code_doc_dirty(&ti->doc) ? ImGuiTabItemFlags_UnsavedDocument : 0;
            if (c->select == (int32_t)i) fl |= ImGuiTabItemFlags_SetSelected;
            char label[220];
            snprintf(label, sizeof label, "%s%s###codetab%p", ti->title, ti->readonly ? " (read-only)" : "", (void *)ti);
            bool shown = igBeginTabItem(label, &open, fl);
            char an[200];
            snprintf(an, sizeof an, "code.tab.%s", ti->title);
            ed_kui_anchor(an);
            if (igIsItemHovered(0) && ti->path[0]) igSetTooltip("%s", ti->path);
            if (shown) {
                if (c->select < 0 && c->current != (int32_t)i) {
                    c->current = (int32_t)i;
                    comp_close(c);
                    c->focus_text = true;
                }
                igEndTabItem();
            }
            if (!open) close = (int32_t)i;
        }
        c->select = -1;
        igEndTabBar();
        if (close >= 0) kly_editor_code_close(ed, (uint32_t)close);
    }
    t = cur_tab(ed);
    if (!t) return;
    if (c->find_open) find_bar(ed, t);
    if (c->goto_open) goto_bar(ed, t);
    float status_h = igGetFrameHeight();
    text_area(ed, t, -status_h);
    t = cur_tab(ed);
    if (!t) return;
    /* status line */
    KlyStr l = ed_code_doc_line(&t->doc, t->doc.cur.line);
    kui_text_dim("Ln %u, Col %u   %s   %s%s", t->doc.cur.line + 1, ed_code_col_to_x(l, t->doc.cur.col) + 1,
                 t->doc.crlf ? "CRLF" : "LF", t->path[0] ? rel_of(ed, t->path) : t->title,
                 ed_code_doc_dirty(&t->doc) ? "  (unsaved)" : "");
}

void ed_code_frame_begin(KlyEditor *ed) { ed->code_keys = false; }

void ed_code_free(KlyEditor *ed) {
    EdCode *c = ed->code;
    if (!c) return;
    ed_code_close_all(ed);
    kly_vec_free(&c->tabs);
    markers_free(c);
    kly_vec_free(&c->markers);
    comp_close(c);
    reap(c);
    kly_vec_free(&c->procs); /* editors still running are left to run */
    kly_free(c);
    ed->code = NULL;
    if (--g_code_states == 0) ed_code_api_free();
}
