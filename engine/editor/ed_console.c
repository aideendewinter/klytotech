/* Klytotech editor — console: engine log lines and play-mode output.
 *
 * A log sink copies every engine message into a ring the Console panel
 * shows; play-mode children send theirs over IPC into the same ring. Lines
 * are kept whole (no length limit) and wrap in the panel; the ring keeps
 * the last `console_history` lines (default ED_LOG_LINES_DEFAULT, set in the
 * panel and kept in editor.kdl). A sink may run on any thread: the ring is
 * guarded by a mutex.
 *
 * The panel filters by level (Errors, Warnings, Info, Debug: trace and
 * debug) and by a search text (case-insensitive), selects lines with a click
 * (Shift+click: a range), and copies the selection (Copy, Ctrl+C) or every
 * line shown (Copy All) to the clipboard.
 *
 * UI anchors: console.clear, console.copy, console.copy_all,
 * console.search, console.level.<error|warn|info|debug>, console.history,
 * console.line.<n> (n: the line's position among those shown, from 0). */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/log.h"
#include "kly/thread.h"

#include <ctype.h>
#include <stdio.h>

struct EdConsole {
    KlyMutex lock;
    EdLogLine *lines; /* ring of cap */
    uint32_t cap, head, count;
    uint64_t seq;     /* lines ever added: ring line i is number seq - count + i */
    /* view */
    bool show[4];     /* error, warn, info, debug (and trace) */
    char search[128];
    uint64_t sel_a, sel_b; /* selected line numbers (inclusive); sel_a = UINT64_MAX: none */
    int64_t history_edit;
    KlyStrBuf copied; /* what Copy / Copy All put on the clipboard last */
};

static void sink(KlyLogLevel level, const char *file, int line, const char *msg, void *user) {
    (void)file;
    (void)line;
    ed_console_add(user, (int)level, msg);
}

static uint32_t history_of(const KlyEditor *ed) {
    uint32_t n = ed->console_history ? ed->console_history : ED_LOG_LINES_DEFAULT;
    return KLY_CLAMP(n, ED_LOG_LINES_MIN, ED_LOG_LINES_MAX);
}

void ed_console_init(KlyEditor *ed) {
    EdConsole *c = KLY_NEW(EdConsole);
    kly_mutex_init(&c->lock);
    c->cap = history_of(ed);
    c->lines = KLY_NEW_ARRAY(EdLogLine, c->cap);
    for (int i = 0; i < 4; i++) c->show[i] = true;
    c->sel_a = c->sel_b = UINT64_MAX;
    c->history_edit = c->cap;
    ed->console = c;
    ed->log_sink = kly_log_add_sink(sink, ed);
}

static void clear_lines(EdConsole *c) {
    for (uint32_t i = 0; i < c->count; i++) {
        EdLogLine *l = &c->lines[(c->head + i) % c->cap];
        kly_free(l->text);
        l->text = NULL;
    }
    c->head = c->count = 0;
}

void ed_console_fini(KlyEditor *ed) {
    kly_log_remove_sink(ed->log_sink);
    EdConsole *c = ed->console;
    if (!c) return;
    clear_lines(c);
    kly_free(c->lines);
    kly_sb_free(&c->copied);
    kly_mutex_destroy(&c->lock);
    kly_free(c);
    ed->console = NULL;
}

void ed_console_add(KlyEditor *ed, int level, const char *text) {
    EdConsole *c = ed->console;
    if (!c || !text) return;
    char *copy = kly_strdup(text);
    kly_mutex_lock(&c->lock);
    EdLogLine *l = &c->lines[(c->head + c->count) % c->cap];
    if (c->count == c->cap) {
        kly_free(l->text); /* the oldest goes */
        c->head = (c->head + 1) % c->cap;
    } else {
        c->count++;
    }
    l->level = (uint8_t)level;
    l->text = copy;
    c->seq++;
    kly_mutex_unlock(&c->lock);
}

uint32_t ed_console_count(KlyEditor *ed) {
    EdConsole *c = ed->console;
    if (!c) return 0;
    kly_mutex_lock(&c->lock);
    uint32_t n = c->count;
    kly_mutex_unlock(&c->lock);
    return n;
}

bool ed_console_line(KlyEditor *ed, uint32_t i, int *level, KlyStrBuf *out) {
    EdConsole *c = ed->console;
    if (!c) return false;
    kly_mutex_lock(&c->lock);
    bool ok = i < c->count;
    if (ok) {
        const EdLogLine *l = &c->lines[(c->head + i) % c->cap];
        if (level) *level = l->level;
        if (out) kly_sb_append_c(out, l->text ? l->text : "");
    }
    kly_mutex_unlock(&c->lock);
    return ok;
}

void ed_console_set_history(KlyEditor *ed, uint32_t lines) {
    ed->console_history = KLY_CLAMP(lines, ED_LOG_LINES_MIN, ED_LOG_LINES_MAX);
    EdConsole *c = ed->console;
    if (c && c->cap != ed->console_history) {
        uint32_t cap = ed->console_history;
        EdLogLine *nl = KLY_NEW_ARRAY(EdLogLine, cap);
        kly_mutex_lock(&c->lock);
        uint32_t keep = KLY_MIN(c->count, cap), drop = c->count - keep;
        for (uint32_t i = 0; i < c->count; i++) {
            EdLogLine *l = &c->lines[(c->head + i) % c->cap];
            if (i < drop) kly_free(l->text);
            else nl[i - drop] = *l;
        }
        kly_free(c->lines);
        c->lines = nl;
        c->cap = cap;
        c->head = 0;
        c->count = keep;
        kly_mutex_unlock(&c->lock);
    }
    if (c) c->history_edit = ed->console_history;
    ed_recents_save(ed);
}

/* ---- the panel ---- */

static int level_slot(int level) { return level >= KLY_LOG_ERROR ? 0 : level >= KLY_LOG_WARN ? 1 : level >= KLY_LOG_INFO ? 2 : 3; }

static bool contains_ci(const char *hay, const char *needle) {
    if (!needle[0]) return true;
    size_t n = strlen(needle);
    for (const char *h = hay; *h; h++) {
        size_t k = 0;
        while (k < n && h[k] && tolower((unsigned char)h[k]) == tolower((unsigned char)needle[k])) k++;
        if (k == n) return true;
    }
    return false;
}

static const char *const g_level_names[] = { "trace", "debug", "info", "warn", "error" };

static bool shown(const EdConsole *c, const EdLogLine *l) {
    return c->show[level_slot(l->level)] && contains_ci(l->text ? l->text : "", c->search);
}

/* The shown lines (or the selected ones among them) as text, one per line,
 * to the clipboard. */
static void copy_lines(KlyEditor *ed, bool all) {
    EdConsole *c = ed->console;
    kly_sb_clear(&c->copied);
    kly_mutex_lock(&c->lock);
    uint64_t first = c->seq - c->count;
    for (uint32_t i = 0; i < c->count; i++) {
        const EdLogLine *l = &c->lines[(c->head + i) % c->cap];
        uint64_t no = first + i;
        if (!shown(c, l)) continue;
        if (!all && (c->sel_a == UINT64_MAX || no < KLY_MIN(c->sel_a, c->sel_b) || no > KLY_MAX(c->sel_a, c->sel_b))) continue;
        kly_sb_appendf(&c->copied, "[%s] %s\n", g_level_names[l->level < 5 ? l->level : 4], l->text ? l->text : "");
    }
    kly_mutex_unlock(&c->lock);
    igSetClipboardText(kly_sb_cstr(&c->copied));
}

const char *ed_console_copied(const KlyEditor *ed) { return ed->console ? kly_sb_cstr(&ed->console->copied) : ""; }

static void level_toggle(EdConsole *c, int slot, const char *label, const char *anchor, uint32_t count) {
    char l[64];
    snprintf(l, sizeof l, "%s %u##%s", label, count, anchor);
    if (kui_checkbox(l, &c->show[slot])) c->sel_a = c->sel_b = UINT64_MAX;
    ed_kui_anchor(anchor);
}

void ed_console_panel(KlyEditor *ed, void *user) {
    (void)user;
    EdConsole *c = ed->console;
    if (!c) return;
    const EdTheme *t = ed->light ? &ed->theme_light : &ed->theme_dark;
    uint32_t per[4] = { 0 };
    kly_mutex_lock(&c->lock);
    for (uint32_t i = 0; i < c->count; i++) per[level_slot(c->lines[(c->head + i) % c->cap].level)]++;
    kly_mutex_unlock(&c->lock);
    /* toolbar */
    if (kui_button(KUI_ICON_TRASH " Clear")) {
        kly_mutex_lock(&c->lock);
        clear_lines(c);
        kly_mutex_unlock(&c->lock);
        c->sel_a = c->sel_b = UINT64_MAX;
    }
    ed_kui_anchor("console.clear");
    kui_same_line();
    bool have_sel = c->sel_a != UINT64_MAX;
    if (!have_sel) igBeginDisabled(true);
    if (kui_button(KUI_ICON_FILE " Copy")) copy_lines(ed, false);
    if (!have_sel) igEndDisabled();
    ed_kui_anchor("console.copy");
    kui_tooltip("Copies the selected lines (click a line; Shift+click for a range). Ctrl+C does the same");
    kui_same_line();
    if (kui_button("Copy All")) copy_lines(ed, true);
    ed_kui_anchor("console.copy_all");
    kui_tooltip("Copies every line shown (the filters apply)");
    kui_same_line();
    level_toggle(c, 0, "Errors", "console.level.error", per[0]);
    kui_same_line();
    level_toggle(c, 1, "Warnings", "console.level.warn", per[1]);
    kui_same_line();
    level_toggle(c, 2, "Info", "console.level.info", per[2]);
    kui_same_line();
    level_toggle(c, 3, "Debug", "console.level.debug", per[3]);
    kui_same_line();
    igSetNextItemWidth(KLY_MAX(igGetContentRegionAvail().x - 170.0f, 80.0f));
    if (igInputTextWithHint("##consearch", "Search", c->search, sizeof c->search, 0, NULL, NULL)) c->sel_a = c->sel_b = UINT64_MAX;
    ed_kui_anchor("console.search");
    kui_same_line();
    igSetNextItemWidth(90);
    int hist = (int)c->history_edit;
    if (igInputInt("##conhist", &hist, 0, 0, 0)) c->history_edit = hist;
    if (igIsItemDeactivatedAfterEdit())
        ed_console_set_history(ed, (uint32_t)KLY_CLAMP(c->history_edit, (int64_t)ED_LOG_LINES_MIN, (int64_t)ED_LOG_LINES_MAX));
    ed_kui_anchor("console.history");
    kui_tooltip("How many lines the Console keeps (100 to 1000000); the oldest go first");
    kui_same_line();
    kui_text_dim("lines");
    /* the log */
    igBeginChild_Str("##log", ed_v2(0, 0), ImGuiChildFlags_Borders, 0);
    bool focused = igIsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (ed->font_mono) igPushFont(ed->font_mono, 0.0f);
    float wrap_w = igGetContentRegionAvail().x;
    ImDrawList *dl = igGetWindowDrawList();
    ImGuiIO *io = igGetIO_Nil();
    float top = igGetScrollY(), bottom = top + igGetWindowHeight();
    kly_mutex_lock(&c->lock);
    uint64_t first = c->seq - c->count;
    uint32_t shown_n = 0;
    KlyStrBuf line = { 0 };
    for (uint32_t i = 0; i < c->count; i++) {
        const EdLogLine *l = &c->lines[(c->head + i) % c->cap];
        if (!shown(c, l)) continue;
        uint64_t no = first + i;
        kly_sb_clear(&line);
        kly_sb_appendf(&line, "[%s] %s", g_level_names[l->level < 5 ? l->level : 4], l->text ? l->text : "");
        ImVec2 p = igGetCursorScreenPos();
        float y = igGetCursorPosY();
        ImVec2 sz = igCalcTextSize(kly_sb_cstr(&line), NULL, false, wrap_w);
        if (y + sz.y < top - 200.0f || y > bottom + 200.0f) {
            igDummy(ed_v2(wrap_w, sz.y)); /* off screen: its height only */
            shown_n++;
            continue;
        }
        bool sel = c->sel_a != UINT64_MAX && no >= KLY_MIN(c->sel_a, c->sel_b) && no <= KLY_MAX(c->sel_a, c->sel_b);
        if (sel)
            ImDrawList_AddRectFilled(dl, p, ed_v2(p.x + wrap_w, p.y + sz.y), ed_rgba((t->colors[ED_COL_ACCENT] & 0xffffff00u) | 0x50u), 0, 0);
        uint32_t col = l->level >= KLY_LOG_ERROR ? t->colors[ED_COL_ERROR]
                       : l->level >= KLY_LOG_WARN ? t->colors[ED_COL_WARNING]
                                                  : t->colors[ED_COL_TEXT];
        igPushStyleColor_U32(ImGuiCol_Text, ed_rgba(col));
        igPushTextWrapPos(0.0f);
        igTextUnformatted(kly_sb_cstr(&line), NULL);
        igPopTextWrapPos();
        igPopStyleColor(1);
        char an[48];
        snprintf(an, sizeof an, "console.line.%u", shown_n);
        ed_kui_anchor(an);
        if (igIsItemHovered(0) && igIsMouseClicked_Bool(0, false)) {
            if (io->KeyShift && c->sel_a != UINT64_MAX) c->sel_b = no;
            else c->sel_a = c->sel_b = no;
        }
        shown_n++;
    }
    kly_sb_free(&line);
    uint32_t total = c->count;
    kly_mutex_unlock(&c->lock);
    if (!shown_n) igTextDisabled(total ? "No lines match the filters." : "No messages.");
    if (ed->font_mono) igPopFont();
    if (igBeginPopupContextWindow("##conmenu", ImGuiPopupFlags_MouseButtonRight)) {
        if (igMenuItem_Bool("Copy", "Ctrl+C", false, c->sel_a != UINT64_MAX)) copy_lines(ed, false);
        if (igMenuItem_Bool("Copy All", NULL, false, true)) copy_lines(ed, true);
        igEndPopup();
    }
    if (focused && io->KeyCtrl && igIsKeyPressed_Bool(ImGuiKey_C, false) && c->sel_a != UINT64_MAX) copy_lines(ed, false);
    if (igGetScrollY() >= igGetScrollMaxY()) igSetScrollHereY(1.0f);
    igEndChild();
}
