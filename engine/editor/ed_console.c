/* Klytotech editor — console: engine log lines and play-mode output.
 *
 * A log sink copies every engine message into a ring the Console panel
 * shows; play-mode children send theirs over IPC into the same ring. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/log.h"

#include <stdio.h>

static void sink(KlyLogLevel level, const char *file, int line, const char *msg, void *user) {
    (void)file;
    (void)line;
    ed_console_add(user, (int)level, msg);
}

void ed_console_init(KlyEditor *ed) {
    ed->log = KLY_NEW_ARRAY(EdLogLine, ED_LOG_LINES);
    ed->log_sink = kly_log_add_sink(sink, ed);
}

void ed_console_fini(KlyEditor *ed) {
    kly_log_remove_sink(ed->log_sink);
    kly_free(ed->log);
    ed->log = NULL;
}

void ed_console_add(KlyEditor *ed, int level, const char *text) {
    if (!ed->log) return;
    EdLogLine *l = &ed->log[(ed->log_head + ed->log_count) % ED_LOG_LINES];
    if (ed->log_count == ED_LOG_LINES) ed->log_head = (ed->log_head + 1) % ED_LOG_LINES;
    else ed->log_count++;
    l->level = (uint8_t)level;
    snprintf(l->text, sizeof l->text, "%s", text);
}

void ed_console_panel(KlyEditor *ed, void *user) {
    (void)user;
    static const char *names[] = { "trace", "debug", "info", "warn", "error" };
    if (kui_button(KUI_ICON_TRASH " Clear")) ed->log_count = 0;
    igSameLine(0, -1);
    kui_text_dim("%u lines", ed->log_count);
    igBeginChild_Str("##log", ed_v2(0, 0), ImGuiChildFlags_Borders, 0);
    if (ed->font_mono) igPushFont(ed->font_mono, 0.0f);
    for (uint32_t i = 0; i < ed->log_count; i++) {
        const EdLogLine *l = &ed->log[(ed->log_head + i) % ED_LOG_LINES];
        const EdTheme *t = ed->light ? &ed->theme_light : &ed->theme_dark;
        uint32_t c = l->level >= KLY_LOG_ERROR ? t->colors[ED_COL_ERROR]
                     : l->level >= KLY_LOG_WARN ? t->colors[ED_COL_WARNING]
                                                : t->colors[ED_COL_TEXT];
        igPushStyleColor_U32(ImGuiCol_Text, ed_rgba(c));
        igText("[%s] %s", names[l->level < 5 ? l->level : 4], l->text);
        igPopStyleColor(1);
    }
    if (ed->font_mono) igPopFont();
    if (igGetScrollY() >= igGetScrollMaxY()) igSetScrollHereY(1.0f);
    igEndChild();
}
