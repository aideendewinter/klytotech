/* Klytotech editor — the code editor's internals: the text document
 * (ed_code_doc.c: lines, selection, edits with undo, search, indentation,
 * the C highlighter) and the script API index (ed_code_help.c: completion,
 * signatures, the offline docs). The Code panel (ed_code.c) draws and
 * drives them; none of these files needs ImGui except the panel.
 *
 * Positions are (line, column), both 0-based, the column a byte offset into
 * the line's UTF-8 text (always at a code point boundary). Lines hold no
 * line terminator: a document remembers whether its file used CRLF and
 * whether it ended with one, and writes them back the same way. */
#ifndef KLY_ED_CODE_H
#define KLY_ED_CODE_H

#include "kly/base.h"
#include "kly/fs.h"
#include "kly/mem.h"

typedef struct EdCodePos {
    uint32_t line, col;
} EdCodePos;

typedef struct EdCodeLine {
    char *s;
    uint32_t len, cap;
} EdCodeLine;

/* One replacement: at `at`, `removed` was taken out and `inserted` put in. */
typedef struct EdCodeOp {
    EdCodePos at;
    char *removed, *inserted;
} EdCodeOp;
typedef KlyVec(EdCodeOp) EdCodeOps;

typedef enum EdCodeEditKind {
    ED_CODE_EDIT_OTHER,
    ED_CODE_EDIT_TYPE,      /* typed characters: merged while typing goes on */
    ED_CODE_EDIT_DELETE,    /* backspace / delete: merged too */
} EdCodeEditKind;

typedef struct EdCodeUndo {
    EdCodeOps ops;
    EdCodePos cur_before, anchor_before, cur_after, anchor_after;
    uint8_t kind;
    uint64_t serial;        /* the document state this step leads to */
} EdCodeUndo;

typedef struct EdCodeDoc {
    KlyVec(EdCodeLine) lines;   /* never empty */
    EdCodePos cur, anchor;      /* the selection is anchor..cur (empty when equal) */
    uint32_t want_x;            /* column (in cells) vertical moves keep, UINT32_MAX = from cur */
    KlyVec(EdCodeUndo) undo;
    uint32_t undo_len;          /* steps applied (the rest are redo) */
    uint64_t serial, next_serial;
    uint64_t saved_serial;      /* serial when last saved / loaded */
    bool forced_dirty;          /* unsaved even at saved_serial (Keep Mine) */
    bool crlf, final_newline;
    bool open_group;            /* between doc_begin and doc_end */
    bool merge_open;            /* the last step may take more typing */
    uint64_t version;           /* bumps on every change (caches key on it) */
    /* highlighter: whether a line starts inside a block comment */
    KlyVec(uint8_t) hl_state;
    uint32_t hl_valid;          /* lines [0, hl_valid] have a valid state */
} EdCodeDoc;

void ed_code_doc_init(EdCodeDoc *d);
void ed_code_doc_free(EdCodeDoc *d);
/* Replaces the content (no undo; the document is then saved). */
void ed_code_doc_set_text(EdCodeDoc *d, const char *text, size_t len);
/* The text with the file's line endings. */
void ed_code_doc_text(const EdCodeDoc *d, KlyStrBuf *out);
bool ed_code_doc_dirty(const EdCodeDoc *d);
void ed_code_doc_mark_saved(EdCodeDoc *d);
uint32_t ed_code_doc_line_count(const EdCodeDoc *d);
KlyStr ed_code_doc_line(const EdCodeDoc *d, uint32_t line);

/* ---- positions ---- */
EdCodePos ed_code_clamp(const EdCodeDoc *d, EdCodePos p);
int ed_code_pos_cmp(EdCodePos a, EdCodePos b);
bool ed_code_has_sel(const EdCodeDoc *d);
void ed_code_sel_range(const EdCodeDoc *d, EdCodePos *a, EdCodePos *b);
void ed_code_sel_text(const EdCodeDoc *d, KlyStrBuf *out);
/* Next / previous code point boundary in a line. */
uint32_t ed_code_next_col(KlyStr line, uint32_t col);
uint32_t ed_code_prev_col(KlyStr line, uint32_t col);
/* Display cells (tabs to multiples of 4) up to a column, and back. */
uint32_t ed_code_col_to_x(KlyStr line, uint32_t col);
uint32_t ed_code_x_to_col(KlyStr line, uint32_t x);
/* Word wrap: splits a line into rows at most `width` cells wide, breaking
 * after a space where it can, else after punctuation, else mid-word.
 * Writes each row's first cell to starts[0..cap) (starts[0] = 0) and
 * returns the number of rows (at least 1; 1 when width is 0). */
uint32_t ed_code_wrap_line(KlyStr line, uint32_t width, uint32_t *starts, uint32_t cap);
/* Moves p by `rows` rows (negative: up) with the lines wrapped at `width`
 * cells (0: unwrapped, a row per line). *want is the cell within the row to
 * keep across moves (UINT32_MAX: p's own, set on return). */
EdCodePos ed_code_row_move(const EdCodeDoc *d, EdCodePos p, uint32_t width, int32_t rows, uint32_t *want);
EdCodePos ed_code_word_left(const EdCodeDoc *d, EdCodePos p);
EdCodePos ed_code_word_right(const EdCodeDoc *d, EdCodePos p);
/* The identifier around p (a..b on p's line; empty when none). */
void ed_code_word_at(const EdCodeDoc *d, EdCodePos p, EdCodePos *a, EdCodePos *b);
bool ed_code_ident_char(char c);

/* ---- edits (each a step of undo unless inside a group) ---- */
void ed_code_begin(EdCodeDoc *d, EdCodeEditKind kind);
void ed_code_end(EdCodeDoc *d);
/* Replaces a..b with text; returns the end of the inserted text. */
EdCodePos ed_code_replace(EdCodeDoc *d, EdCodePos a, EdCodePos b, const char *text, size_t len);
/* What typing does: replaces the selection with text (one step). */
void ed_code_insert(EdCodeDoc *d, const char *text, EdCodeEditKind kind);
void ed_code_backspace(EdCodeDoc *d);
void ed_code_delete(EdCodeDoc *d);
/* Enter with auto-indent (the line's indent, one more after '{', a '}'
 * right after the cursor goes to a line of its own). */
void ed_code_newline(EdCodeDoc *d);
/* A typed character with the C conveniences ('}' dedents a blank line). */
void ed_code_type(EdCodeDoc *d, const char *utf8);
/* Tab / Shift+Tab: indents or dedents the selected lines, or inserts
 * spaces to the next tab stop. */
void ed_code_indent(EdCodeDoc *d, bool dedent);
/* Ctrl+/: comments the selected lines out with //, or back in. */
void ed_code_toggle_comment(EdCodeDoc *d);
bool ed_code_undo(EdCodeDoc *d);
bool ed_code_redo(EdCodeDoc *d);
/* Breaks typing merges (a click or a cursor move ends the step). */
void ed_code_break_merge(EdCodeDoc *d);
/* Moves the cursor (select: the anchor stays). */
void ed_code_move(EdCodeDoc *d, EdCodePos p, bool select);
void ed_code_select_all(EdCodeDoc *d);

/* ---- search ---- */
enum { ED_CODE_FIND_CASE = 1, ED_CODE_FIND_WORD = 2, ED_CODE_FIND_REGEX = 4 };
/* With ED_CODE_FIND_REGEX `what` is a pattern (one line): . [a-z] [^ ] \d
 * \w \s \b ^ $ ( ) (?: ) | * + ? {m,n}, lazy with a trailing ?. A pattern
 * that doesn't compile matches nothing (ed_code_regex_valid tells). */
bool ed_code_regex_valid(const char *pattern);
/* A compiled search, for testing many positions (drawing the matches). */
typedef struct EdCodeFinder EdCodeFinder;
EdCodeFinder *ed_code_finder_new(const char *what, uint32_t flags); /* NULL: nothing to find */
bool ed_code_finder_at(EdCodeFinder *f, KlyStr line, uint32_t at, uint32_t *len);
void ed_code_finder_free(EdCodeFinder *f);
/* The text replacing the match a..b: `with`, with a pattern's $0 / $& and
 * $1 .. $9 filled in. False when a..b isn't a match. */
bool ed_code_replacement(const EdCodeDoc *d, const char *what, uint32_t flags, EdCodePos a, EdCodePos b, const char *with,
                         KlyStrBuf *out);
/* The next match of `what` (one line of text) from `from` (backwards: the
 * one before), wrapping around; false if there is none. */
bool ed_code_find(const EdCodeDoc *d, const char *what, uint32_t flags, EdCodePos from, bool backwards, EdCodePos *a,
                  EdCodePos *b);
uint32_t ed_code_count(const EdCodeDoc *d, const char *what, uint32_t flags);
/* Replaces every match (one undo step); returns how many. */
uint32_t ed_code_replace_all(EdCodeDoc *d, const char *what, const char *with, uint32_t flags);
/* Whether a..b holds a match of `what`. */
bool ed_code_is_match(const EdCodeDoc *d, const char *what, uint32_t flags, EdCodePos a, EdCodePos b);

/* ---- C highlighting ---- */
typedef enum EdCodeClass {
    ED_CODE_C_TEXT,
    ED_CODE_C_KEYWORD,
    ED_CODE_C_TYPE,
    ED_CODE_C_PREPROC,
    ED_CODE_C_STRING,
    ED_CODE_C_NUMBER,
    ED_CODE_C_COMMENT,
    ED_CODE_C_API,          /* kly_* functions, KLY_* macros */
    ED_CODE_C_PUNCT,
    ED_CODE_C_HEADING,      /* Markdown headings (the docs view) */
    ED_CODE_C_COUNT,
} EdCodeClass;
/* Classes of a line's bytes (out: len bytes); markdown: the docs view. */
void ed_code_classify(EdCodeDoc *d, uint32_t line, uint8_t *out, bool markdown);
/* The bracket matching the one at or just before the cursor. */
bool ed_code_match_bracket(EdCodeDoc *d, EdCodePos *at, EdCodePos *match);

/* ---- the script API index (ed_code_help.c) ---- */
typedef enum EdCodeItemKind {
    ED_CODE_ITEM_FUNCTION,
    ED_CODE_ITEM_MACRO,
    ED_CODE_ITEM_CALLBACK,
    ED_CODE_ITEM_TYPE,
    ED_CODE_ITEM_FIELD,
    ED_CODE_ITEM_KEYWORD,
} EdCodeItemKind;
typedef struct EdCodeItem {
    char *name;
    char *signature;        /* "float kly_action(KlyScript *s, const char *action)" */
    char *doc;              /* its comment, may be "" */
    uint32_t line;          /* 1-based line in script.h, 0 = none */
    uint8_t kind;
} EdCodeItem;
typedef KlyVec(EdCodeItem) EdCodeItems;

/* The API of kly/script.h (as embedded in the editor), parsed once. */
const EdCodeItems *ed_code_api(void);
const EdCodeItem *ed_code_api_find(const char *name);
const char *ed_code_script_h(void);      /* the embedded kly/script.h */
const char *ed_code_scripting_md(void);  /* the embedded docs/scripting.md */
void ed_code_api_free(void);
/* The fields a script declares, from its source (F(type, name, ...) lines
 * of the FIELDS macro KLY_SCRIPT names); appended as "type name". */
void ed_code_parse_fields(const EdCodeDoc *d, KlyPathList *out);

#endif
