/* Klytotech editor — the built-in code editor (the Code panel).
 *
 * Scripts and other project sources open in tabs: line numbers, C syntax
 * highlighting, undo/redo, find/replace, go to line, auto-indent, bracket
 * matching, comment toggling, the system clipboard. Saving a script writes
 * it, and the editor's module watcher rebuilds and hot-reloads it
 * (kly/editor_modules.h); the last build's errors and warnings show as
 * gutter markers and underlines in the files they point at, and the
 * Problems panel opens them at their line.
 *
 * Help while typing comes from kly/script.h as the editor was built with
 * it: completion of kly_* names and the script's own fields (`self->`),
 * the signature of the call being typed, hover help, and the API docs
 * (docs/scripting.md) offline in a tab of their own.
 *
 * kly_editor_open_source (kly/editor_modules.h) opens files here unless
 * the editor preference says to use an external editor: a command line
 * with {file}, {line} and {column} replaced, run without waiting
 * ("code -g {file}:{line}"; quote {file} if paths may hold spaces). The
 * preference lives with the recent projects in <config_dir>/editor.kdl.
 *
 * Unsaved tabs count as unsaved changes (the quit / close prompts list
 * them, Save All writes them); closing one asks first; a file changed on
 * disk is reloaded when its tab has nothing unsaved and is a "changed on
 * disk" prompt otherwise.
 *
 * Lines and columns in this API are 1-based; a column counts bytes, as
 * compilers do. */
#ifndef KLY_EDITOR_CODE_H
#define KLY_EDITOR_CODE_H

#include "editor.h"
#include "fs.h"
#include "module.h"

KLY_EXTERN_C_BEGIN

/* Opens a file in a tab of the Code panel (or brings its tab forward) at a
 * line (0: where it was), whatever the external-editor preference. */
bool kly_editor_code_open(KlyEditor *ed, const char *path, uint32_t line);
/* The script API docs, offline, in a read-only tab. */
bool kly_editor_code_open_docs(KlyEditor *ed);

uint32_t kly_editor_code_tab_count(const KlyEditor *ed);
/* The tab shown, -1 if none. */
int32_t kly_editor_code_current(const KlyEditor *ed);
bool kly_editor_code_select(KlyEditor *ed, uint32_t tab);
/* Absolute path ("" for the docs tab). */
const char *kly_editor_code_path(const KlyEditor *ed, uint32_t tab);
bool kly_editor_code_dirty(const KlyEditor *ed, uint32_t tab);
/* Closes a tab; one with unsaved text asks first (Save / Discard / Cancel,
 * kly_editor_prompt): false then, and the prompt's answer closes it. */
bool kly_editor_code_close(KlyEditor *ed, uint32_t tab);

/* ---- the current tab ---- */
void kly_editor_code_text(const KlyEditor *ed, KlyStrBuf *out);
void kly_editor_code_cursor(const KlyEditor *ed, uint32_t *line, uint32_t *column);
bool kly_editor_code_set_cursor(KlyEditor *ed, uint32_t line, uint32_t column);
/* Selects the whole text (Ctrl+A). */
bool kly_editor_code_select_all(KlyEditor *ed);
/* Inserts text at the cursor as one edit (replacing the selection). */
bool kly_editor_code_insert(KlyEditor *ed, const char *utf8);
bool kly_editor_code_undo(KlyEditor *ed);
bool kly_editor_code_redo(KlyEditor *ed);
/* Writes the tab's file (the module watcher rebuilds what uses it). */
bool kly_editor_code_save(KlyEditor *ed);

enum {
    KLY_EDITOR_FIND_MATCH_CASE = 1u << 0,
    KLY_EDITOR_FIND_WHOLE_WORD = 1u << 1,
    /* `what` is a regular expression (one line): . [a-z] [^a-z] \d \w \s
     * \b ^ $ ( ) (?: ) | * + ? {m,n}, lazy with a trailing ?. Replacements
     * take $0 (the match) and $1 .. $9 (its groups). */
    KLY_EDITOR_FIND_REGEX = 1u << 2,
};
/* Selects the next match after the cursor (wrapping); returns how many
 * matches the text has. */
uint32_t kly_editor_code_find(KlyEditor *ed, const char *what, uint32_t flags);
/* Replaces the selection when it is a match, then selects the next one. */
bool kly_editor_code_replace(KlyEditor *ed, const char *what, const char *with, uint32_t flags);
/* Every match, as one edit; returns how many. */
uint32_t kly_editor_code_replace_all(KlyEditor *ed, const char *what, const char *with, uint32_t flags);

/* The last build's diagnostics in the current tab's file. */
typedef struct KlyEditorCodeMarker {
    uint32_t line, column;
    KlyDiagSeverity severity;
    const char *message;
} KlyEditorCodeMarker;
uint32_t kly_editor_code_markers(const KlyEditor *ed, KlyEditorCodeMarker *out, uint32_t cap);

/* What completion offers for a prefix in the current tab ("self->" before
 * it: the script's fields), names appended. Returns how many. */
uint32_t kly_editor_code_completions(KlyEditor *ed, const char *prefix, bool member, KlyPathList *names);
/* The completion popup's entries while it is open (0 when closed). */
uint32_t kly_editor_code_popup(const KlyEditor *ed, KlyPathList *names);
/* A script API name's signature and description ("" doc when none);
 * false for a name the API doesn't have. */
bool kly_editor_code_help(const char *name, const char **signature, const char **doc);

/* ---- preference ---- */
/* The external editor's command template; NULL or "" = the built-in
 * editor (the default). Saved in editor.kdl. */
void kly_editor_code_set_external(KlyEditor *ed, const char *command);
const char *kly_editor_code_external(const KlyEditor *ed);
/* Word wrap: long lines continue on the next row at the panel's edge
 * (Alt+Z in the text, Wrap on the toolbar). Off by default; saved in
 * editor.kdl. */
void kly_editor_code_set_wrap(KlyEditor *ed, bool wrap);
bool kly_editor_code_wrap(const KlyEditor *ed);

KLY_EXTERN_C_END

#endif
