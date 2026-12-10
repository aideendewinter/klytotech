/* The editor's code editor (kly/editor_code.h): the document model (undo,
 * auto-indent, indentation, comments, search, brackets, UTF-8, line
 * endings, a large file), the Code panel driven through fed events (open,
 * type, undo/redo, find/replace, save, close with unsaved text, external
 * changes, completion, the external-editor preference), and with the
 * project's scripts built and hosted: saving hot-reloads them, a compile
 * error is a marker at its line, the Problems panel opens it there.
 *
 * Screenshots (KLY_EDITOR_SCREENSHOTS keeps them): code-editor-jac,
 * code-editor-completion, code-editor-error, code-editor-close-prompt. */
#include "test_editor_util.h"
#include "runtime_fixtures.h"

#include "../engine/editor/ed_code.h"
#include "../engine/editor/ed_internal.h"
#include "kly/ecs.h"
#include "kly/editor_code.h"
#include "kly/editor_modules.h"
#include "kly/editor_undo.h"
#include "kly/module.h"
#include "kly/platform.h"
#include "kly/reflect.h"
#include "kly/runtime.h"

#define MODULE_WAIT_MS 300000u

/* ---- helpers ---- */

static char *doc_text(const EdCodeDoc *d) {
    KlyStrBuf s = { 0 };
    ed_code_doc_text(d, &s);
    return s.data ? s.data : kly_strdup("");
}

#define EXPECT_DOC(d, want)                                                                        \
    do {                                                                                           \
        char *got_ = doc_text(d);                                                                  \
        if (strcmp(got_, (want)) != 0) fprintf(stderr, "    text:\n%s\n    wanted:\n%s\n", got_, (want)); \
        KLY_EXPECT_STR(got_, (want));                                                           \
        kly_free(got_);                                                                            \
    } while (0)

static void set(EdCodeDoc *d, const char *text) { ed_code_doc_set_text(d, text, strlen(text)); }

static void type(EdCodeDoc *d, const char *s) {
    for (const char *p = s; *p; p++) {
        if (*p == '\n') {
            ed_code_newline(d);
            continue;
        }
        char one[2] = { *p, 0 };
        ed_code_type(d, one);
    }
}

static const char *engine_headers(void) {
    static char inc[700];
    KlyStr tests = kly_path_dirname(kly_str(__FILE__));
    KlyStr root = kly_path_dirname(tests);
    snprintf(inc, sizeof inc, "%.*s%sinclude", (int)root.len, root.ptr, root.len ? "/" : "");
#if defined(_WIN32)
    _putenv_s("KLY_INCLUDE_DIR", inc);
#else
    setenv("KLY_INCLUDE_DIR", inc, 1);
#endif
    return inc;
}

static bool zig_runs(void) {
    static int st;
    if (!st) {
        char zig[1024];
        kly_module_find_zig(zig, sizeof zig);
        const char *argv[] = { zig, "version", NULL };
        KlyStrBuf out = { 0 };
        int code = -1;
        st = kly_module_run_process(argv, &out, &code) && code == 0 ? 1 : 2;
        kly_sb_free(&out);
    }
    return st == 1;
}

static char *current_text(KlyEditor *ed) {
    KlyStrBuf s = { 0 };
    kly_editor_code_text(ed, &s);
    return s.data ? s.data : kly_strdup("");
}

static char *read_rel(const char *root, const char *rel) {
    size_t n;
    return rf_read_rel(root, rel, &n);
}

/* ---- the document ---- */

KLY_TEST(code_doc_typing_merges_into_word_steps_and_undoes) {
    EdCodeDoc d;
    ed_code_doc_init(&d);
    type(&d, "int answer = 42;");
    EXPECT_DOC(&d, "int answer = 42;");
    KLY_EXPECT(ed_code_doc_dirty(&d));
    /* a step per word */
    KLY_EXPECT(ed_code_undo(&d));
    EXPECT_DOC(&d, "int answer = ");
    KLY_EXPECT(ed_code_undo(&d));
    EXPECT_DOC(&d, "int answer "); /* a word with the spaces after it */
    while (ed_code_undo(&d)) {}
    EXPECT_DOC(&d, "");
    KLY_EXPECT(!ed_code_doc_dirty(&d)); /* back where it was loaded */
    while (ed_code_redo(&d)) {}
    EXPECT_DOC(&d, "int answer = 42;");
    /* backspaces merge too, and undo restores the cursor */
    for (int i = 0; i < 3; i++) ed_code_backspace(&d);
    EXPECT_DOC(&d, "int answer = ");
    KLY_EXPECT(ed_code_undo(&d));
    EXPECT_DOC(&d, "int answer = 42;");
    KLY_EXPECT_EQ_INT(d.cur.col, 16);
    /* a new edit drops the redo steps */
    ed_code_undo(&d);
    type(&d, "7;");
    KLY_EXPECT(!ed_code_redo(&d));
    ed_code_doc_mark_saved(&d);
    KLY_EXPECT(!ed_code_doc_dirty(&d));
    ed_code_doc_free(&d);
}

KLY_TEST(code_doc_auto_indent_braces_and_dedent) {
    EdCodeDoc d;
    ed_code_doc_init(&d);
    type(&d, "void f(void) {\nint x;\nif (x) {\nx++;\n}\n}");
    EXPECT_DOC(&d, "void f(void) {\n    int x;\n    if (x) {\n        x++;\n    }\n}");
    /* Enter between braces puts the closing one on a line of its own */
    set(&d, "{}");
    ed_code_move(&d, (EdCodePos){ 0, 1 }, false);
    ed_code_newline(&d);
    EXPECT_DOC(&d, "{\n    \n}");
    KLY_EXPECT_EQ_INT(d.cur.line, 1);
    KLY_EXPECT_EQ_INT(d.cur.col, 4);
    /* one undo step */
    ed_code_undo(&d);
    EXPECT_DOC(&d, "{}");
    /* backspace in leading spaces goes back to the tab stop */
    set(&d, "        x");
    ed_code_move(&d, (EdCodePos){ 0, 8 }, false);
    ed_code_backspace(&d);
    EXPECT_DOC(&d, "    x");
    ed_code_doc_free(&d);
}

KLY_TEST(code_doc_indent_selection_and_toggle_comment) {
    EdCodeDoc d;
    ed_code_doc_init(&d);
    set(&d, "a();\n\n    b();\nc();");
    d.anchor = (EdCodePos){ 0, 1 };
    d.cur = (EdCodePos){ 2, 3 };
    ed_code_indent(&d, false);
    EXPECT_DOC(&d, "    a();\n\n        b();\nc();"); /* blank lines stay blank; the last line isn't selected */
    KLY_EXPECT_EQ_INT(d.anchor.col, 5);
    KLY_EXPECT_EQ_INT(d.cur.col, 7);
    ed_code_indent(&d, true);
    ed_code_indent(&d, true);
    EXPECT_DOC(&d, "a();\n\nb();\nc();");
    ed_code_undo(&d);
    EXPECT_DOC(&d, "a();\n\n    b();\nc();");
    /* a tab without a selection: spaces to the next stop */
    set(&d, "ab");
    ed_code_move(&d, (EdCodePos){ 0, 1 }, false);
    ed_code_indent(&d, false);
    EXPECT_DOC(&d, "a   b");
    /* comments: in at the lines' common indent, out again */
    set(&d, "    x = 1;\n        y = 2;\n\n    z();");
    ed_code_select_all(&d);
    ed_code_toggle_comment(&d);
    EXPECT_DOC(&d, "    // x = 1;\n    //     y = 2;\n\n    // z();");
    ed_code_toggle_comment(&d);
    EXPECT_DOC(&d, "    x = 1;\n        y = 2;\n\n    z();");
    /* one commented line among others: all get commented */
    set(&d, "// a\nb");
    ed_code_select_all(&d);
    ed_code_toggle_comment(&d);
    EXPECT_DOC(&d, "// // a\n// b");
    ed_code_doc_free(&d);
}

KLY_TEST(code_doc_find_and_replace_with_case_and_whole_word) {
    EdCodeDoc d;
    ed_code_doc_init(&d);
    set(&d, "speed Speed speedy\nself->speed = SPEED;");
    KLY_EXPECT_EQ_INT(ed_code_count(&d, "speed", 0), 5);
    KLY_EXPECT_EQ_INT(ed_code_count(&d, "speed", ED_CODE_FIND_CASE), 3);
    KLY_EXPECT_EQ_INT(ed_code_count(&d, "speed", ED_CODE_FIND_WORD), 4);
    KLY_EXPECT_EQ_INT(ed_code_count(&d, "speed", ED_CODE_FIND_CASE | ED_CODE_FIND_WORD), 2);
    EdCodePos a, b;
    KLY_REQUIRE(ed_code_find(&d, "speed", ED_CODE_FIND_CASE | ED_CODE_FIND_WORD, (EdCodePos){ 0, 1 }, false, &a, &b));
    KLY_EXPECT_EQ_INT(a.line, 1);
    KLY_EXPECT_EQ_INT(a.col, 6);
    /* wraps around */
    KLY_REQUIRE(ed_code_find(&d, "speed", ED_CODE_FIND_CASE | ED_CODE_FIND_WORD, (EdCodePos){ 1, 8 }, false, &a, &b));
    KLY_EXPECT(a.line == 0 && a.col == 0);
    /* backwards */
    KLY_REQUIRE(ed_code_find(&d, "speed", 0, (EdCodePos){ 1, 0 }, true, &a, &b));
    KLY_EXPECT(a.line == 0 && a.col == 12);
    KLY_EXPECT_EQ_INT(ed_code_replace_all(&d, "speed", "pace", ED_CODE_FIND_WORD), 4);
    EXPECT_DOC(&d, "pace pace speedy\nself->pace = pace;");
    ed_code_undo(&d); /* one step */
    EXPECT_DOC(&d, "speed Speed speedy\nself->speed = SPEED;");
    KLY_EXPECT(!ed_code_find(&d, "nothing", 0, (EdCodePos){ 0, 0 }, false, &a, &b));
    ed_code_doc_free(&d);
}

KLY_TEST(code_doc_brackets_utf8_line_endings_and_highlighting) {
    EdCodeDoc d;
    ed_code_doc_init(&d);
    set(&d, "f(a, \"(\", g(b)) /* ) */\n{\n}");
    ed_code_move(&d, (EdCodePos){ 0, 2 }, false); /* after the '(' */
    EdCodePos at, m;
    KLY_REQUIRE(ed_code_match_bracket(&d, &at, &m));
    KLY_EXPECT(m.line == 0 && m.col == 14); /* not the one in the string or the comment */
    ed_code_move(&d, (EdCodePos){ 2, 1 }, false);
    KLY_REQUIRE(ed_code_match_bracket(&d, &at, &m));
    KLY_EXPECT(m.line == 1 && m.col == 0);
    /* a code point at a time */
    set(&d, "a\xc3\xa9\xe2\x82\xac" "b");
    KlyStr l = ed_code_doc_line(&d, 0);
    KLY_EXPECT_EQ_INT(ed_code_next_col(l, 1), 3);
    KLY_EXPECT_EQ_INT(ed_code_next_col(l, 3), 6);
    KLY_EXPECT_EQ_INT(ed_code_prev_col(l, 6), 3);
    KLY_EXPECT_EQ_INT(ed_code_col_to_x(l, 6), 3);
    ed_code_move(&d, (EdCodePos){ 0, 3 }, false);
    ed_code_delete(&d);
    EXPECT_DOC(&d, "a\xc3\xa9" "b");
    ed_code_backspace(&d);
    EXPECT_DOC(&d, "ab");
    /* CRLF files are written back with CRLF */
    set(&d, "x\r\ny\r\n");
    KLY_EXPECT_EQ_INT(ed_code_doc_line_count(&d), 3);
    ed_code_move(&d, (EdCodePos){ 1, 1 }, false);
    ed_code_newline(&d);
    EXPECT_DOC(&d, "x\r\ny\r\n\r\n");
    /* classes */
    set(&d, "#include \"kly/script.h\"\nstatic float x = 1.5f; // c\n/* a\n b */ kly_get(s, e, KlyTransform);");
    uint8_t c[80];
    ed_code_classify(&d, 0, c, false);
    KLY_EXPECT_EQ_INT(c[1], ED_CODE_C_PREPROC);
    KLY_EXPECT_EQ_INT(c[10], ED_CODE_C_STRING);
    ed_code_classify(&d, 1, c, false);
    KLY_EXPECT_EQ_INT(c[0], ED_CODE_C_KEYWORD);
    KLY_EXPECT_EQ_INT(c[7], ED_CODE_C_TYPE);
    KLY_EXPECT_EQ_INT(c[17], ED_CODE_C_NUMBER);
    KLY_EXPECT_EQ_INT(c[23], ED_CODE_C_COMMENT);
    ed_code_classify(&d, 3, c, false);
    KLY_EXPECT_EQ_INT(c[1], ED_CODE_C_COMMENT); /* still in the block comment */
    KLY_EXPECT_EQ_INT(c[6], ED_CODE_C_API);
    KLY_EXPECT_EQ_INT(c[21], ED_CODE_C_TYPE);
    ed_code_doc_free(&d);
}

KLY_TEST(code_doc_large_file) {
    KlyStrBuf big = { 0 };
    for (int i = 0; i < 200000; i++) kly_sb_appendf(&big, "    value_%d = kly_get(s, e, KlyTransform)->pos.x + %d;\n", i, i);
    EdCodeDoc d;
    ed_code_doc_init(&d);
    uint64_t t0 = kly_time_ns(); // determinism: test timing only
    ed_code_doc_set_text(&d, big.data, big.len);
    KLY_EXPECT_EQ_INT(ed_code_doc_line_count(&d), 200001);
    /* an edit near the end, highlighting the last line, a search */
    ed_code_move(&d, (EdCodePos){ 199990, 4 }, false);
    type(&d, "x");
    uint8_t cls[200];
    ed_code_classify(&d, 199999, cls, false);
    EdCodePos a, b;
    KLY_EXPECT(ed_code_find(&d, "value_199999 ", ED_CODE_FIND_CASE, (EdCodePos){ 0, 0 }, false, &a, &b));
    KLY_EXPECT_EQ_INT(a.line, 199999);
    ed_code_undo(&d);
    KlyStrBuf back = { 0 };
    ed_code_doc_text(&d, &back);
    KLY_EXPECT(back.len == big.len && memcmp(back.data, big.data, big.len) == 0);
    double ms = (double)(kly_time_ns() - t0) / 1e6; // determinism: test timing only
    fprintf(stderr, "    200k lines: load, edit, highlight, search, undo in %.0f ms\n", ms);
    KLY_EXPECT(ms < 20000);
    kly_sb_free(&back);
    kly_sb_free(&big);
    ed_code_doc_free(&d);
}

KLY_TEST(code_api_index_from_script_h) {
    const char *sig = NULL, *doc = NULL;
    KLY_REQUIRE(kly_editor_code_help("kly_find", &sig, &doc));
    KLY_EXPECT(strstr(sig, "KlyEntity kly_find(KlyScript *s, const char *name)") != NULL);
    KLY_EXPECT(strstr(doc, "first live entity") != NULL);
    KLY_REQUIRE(kly_editor_code_help("kly_get", &sig, &doc));
    KLY_EXPECT_STR(sig, "kly_get(s, e, T)");
    KLY_EXPECT(strstr(doc, "NULL if e has none") != NULL);
    KLY_EXPECT(kly_editor_code_help("on_update", &sig, NULL) && strstr(sig, "on_update(s, self, dt)"));
    KLY_EXPECT(kly_editor_code_help("on_trigger_exit", NULL, NULL));
    KLY_EXPECT(kly_editor_code_help("on_collision_stay", NULL, NULL));
    KLY_EXPECT(kly_editor_code_help("KLY_SCRIPT", NULL, NULL));
    KLY_EXPECT(kly_editor_code_help("KLY_RANGE", NULL, NULL));
    KLY_EXPECT(!kly_editor_code_help("kly_script_get_id_", NULL, NULL)); /* internals stay out */
    KLY_EXPECT(!kly_editor_code_help("kly_scripts_load", NULL, NULL));
    /* fields from a script's source */
    EdCodeDoc d;
    ed_code_doc_init(&d);
    set(&d, "#define DOOR_FIELDS(F)  \\\n    F(float, radius, KLY_RANGE(0, 9)) \\\n    F(uint32_t, count, KLY_NONE)\n"
            "KLY_SCRIPT(Door, DOOR_FIELDS, on_update)\n");
    KlyPathList f = { 0 };
    ed_code_parse_fields(&d, &f);
    KLY_REQUIRE(f.len == 2);
    KLY_EXPECT_STR(f.data[0], "float radius");
    KLY_EXPECT_STR(f.data[1], "uint32_t count");
    kly_fs_list_free(&f);
    ed_code_doc_free(&d);
    ed_code_api_free();
}

/* ---- the panel ---- */

#define MOVER_SRC                                                                                  \
    "/* Mover: slides its entity along x. */\n"                                                    \
    "#include \"kly/script.h\"\n"                                                                  \
    "\n"                                                                                           \
    "#define MOVER_FIELDS(F) \\\n"                                                                 \
    "    F(float, speed, KLY_RANGE(0, 10)) \\\n"                                                   \
    "    F(float, travelled, KLY_READ_ONLY)\n"                                                     \
    "KLY_SCRIPT(Mover, MOVER_FIELDS, on_update)\n"                                                 \
    "KLY_DEFAULTS(Mover, .speed = 1)\n"                                                            \
    "\n"                                                                                           \
    "static void Mover_on_update(KlyScript *s, Mover *self, float dt) {\n"                         \
    "    (void)s, (void)self, (void)dt;\n"                                                         \
    "}\n"

static void focus_text(EdT *t) {
    edt_frames(t, 2);
    KLY_EXPECT(edt_click(t, "code.text", false));
    edt_frames(t, 2);
}

static void type_ui(EdT *t, const char *s) {
    kly_editor_ui_type(t->ed, s);
    edt_frames(t, 2);
}

static void key(EdT *t, KlyKey k, uint32_t mods) {
    edt_key(t, k, mods);
    edt_frames(t, 2);
}

KLY_TEST(code_panel_edits_saves_and_asks_before_closing_unsaved_text) {
    char root[512];
    rf_line_project(rf_dir("edcode-panel", root, sizeof root));
    rf_write(root, "scripts/Mover.c", MOVER_SRC);
    EdT t;
    edt_init(&t, "edcode_panel", 1280, 800, true);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    edt_frames(&t, 2);
    /* the opener the editor uses for sources: this panel */
    KLY_REQUIRE(kly_editor_open_source(t.ed, "scripts/Mover.c", 11));
    KLY_EXPECT_EQ_INT(kly_editor_code_tab_count(t.ed), 1);
    KLY_EXPECT(kly_editor_panel_open(t.ed, "Code"));
    uint32_t line, col;
    kly_editor_code_cursor(t.ed, &line, &col);
    KLY_EXPECT_EQ_INT(line, 11);
    KLY_EXPECT_EQ_INT(col, 5); /* the line's first character */
    /* the same file again: the same tab */
    KLY_REQUIRE(kly_editor_code_open(t.ed, "scripts/Mover.c", 0));
    KLY_EXPECT_EQ_INT(kly_editor_code_tab_count(t.ed), 1);
    focus_text(&t);
    kly_editor_code_set_cursor(t.ed, 11, 5);
    edt_frames(&t, 1);

    /* typing, with auto-indent and the closing brace dedented */
    key(&t, KLY_KEY_END, 0);
    key(&t, KLY_KEY_RETURN, 0);
    type_ui(&t, "if (self->speed > 0) {");
    key(&t, KLY_KEY_RETURN, 0);
    type_ui(&t, "self->travelled += self->speed * dt;");
    key(&t, KLY_KEY_RETURN, 0);
    type_ui(&t, "}");
    char *text = current_text(t.ed);
    bool typed = strstr(text, "    (void)s, (void)self, (void)dt;\n    if (self->speed > 0) {\n"
                              "        self->travelled += self->speed * dt;\n    }\n}\n") != NULL;
    if (!typed) fprintf(stderr, "    typed:\n%s\n", text);
    KLY_EXPECT(typed);
    kly_free(text);
    KLY_EXPECT(kly_editor_code_dirty(t.ed, 0));
    KlyStrBuf names = { 0 };
    kly_editor_unsaved(t.ed, &names);
    KLY_EXPECT(strstr(kly_sb_cstr(&names), "scripts/Mover.c") != NULL); /* the quit prompt lists it */
    kly_sb_free(&names);

    /* undo / redo from the keyboard (the scene's undo doesn't see these keys) */
    key(&t, KLY_KEY_Z, KLY_MOD_CTRL);
    text = current_text(t.ed);
    bool undone = strstr(text, "        self->travelled += self->speed * dt;\n        \n}") != NULL; /* the brace and its dedent */
    if (!undone) fprintf(stderr, "    after undo:\n%s\n", text);
    KLY_EXPECT(undone);
    kly_free(text);
    key(&t, KLY_KEY_Y, KLY_MOD_CTRL);
    text = current_text(t.ed);
    KLY_EXPECT(strstr(text, "\n    }\n}\n") != NULL);
    kly_free(text);

    /* find / replace: Ctrl+F opens the bar */
    key(&t, KLY_KEY_F, KLY_MOD_CTRL);
    KlyEditorRect r;
    KLY_EXPECT(kly_editor_ui_find(t.ed, "code.find.text", &r));
    KLY_EXPECT_EQ_INT(kly_editor_code_find(t.ed, "travelled", KLY_EDITOR_FIND_MATCH_CASE | KLY_EDITOR_FIND_WHOLE_WORD), 2);
    KLY_EXPECT(kly_editor_code_replace(t.ed, "travelled", "distance", KLY_EDITOR_FIND_WHOLE_WORD));
    KLY_EXPECT_EQ_INT(kly_editor_code_replace_all(t.ed, "travelled", "distance", KLY_EDITOR_FIND_WHOLE_WORD), 1);
    text = current_text(t.ed);
    KLY_EXPECT(!strstr(text, "travelled") && strstr(text, "F(float, distance, KLY_READ_ONLY)") &&
               strstr(text, "self->distance += self->speed * dt;"));
    kly_free(text);
    KLY_EXPECT(kly_editor_code_undo(t.ed)); /* replace all: one step */
    text = current_text(t.ed);
    KLY_EXPECT(strstr(text, "travelled") != NULL);
    kly_free(text);
    kly_editor_code_redo(t.ed);

    /* comment toggle */
    focus_text(&t);
    kly_editor_code_set_cursor(t.ed, 12, 1);
    key(&t, KLY_KEY_SLASH, KLY_MOD_CTRL);
    text = current_text(t.ed);
    KLY_EXPECT(strstr(text, "    // if (self->speed > 0) {") != NULL);
    kly_free(text);
    key(&t, KLY_KEY_SLASH, KLY_MOD_CTRL);

    /* Ctrl+S writes the file */
    key(&t, KLY_KEY_S, KLY_MOD_CTRL);
    KLY_EXPECT(!kly_editor_code_dirty(t.ed, 0));
    char *disk = read_rel(root, "scripts/Mover.c");
    text = current_text(t.ed);
    KLY_REQUIRE(disk != NULL);
    KLY_EXPECT_STR(disk, text);
    KLY_EXPECT(strstr(disk, "self->distance += self->speed * dt;") != NULL);
    kly_free(text);
    kly_free(disk);

    /* the clipboard: copy a line */
    kly_editor_code_set_cursor(t.ed, 1, 1);
    key(&t, KLY_KEY_C, KLY_MOD_CTRL);
    KLY_EXPECT_STR(kly_editor_clipboard(t.ed), "/* Mover: slides its entity along x. */\n");

    /* closing with unsaved text asks: Cancel keeps it, Discard closes it */
    type_ui(&t, "// scratch");
    KLY_REQUIRE(kly_editor_code_dirty(t.ed, 0));
    KLY_EXPECT(!kly_editor_code_close(t.ed, 0));
    edt_frames(&t, 2);
    KLY_EXPECT_EQ_INT(kly_editor_prompt(t.ed), KLY_EDITOR_PROMPT_UNSAVED);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "prompt.unsaved", &r));
    edt_shot(&t, "code-editor-close-prompt");
    KLY_EXPECT(edt_click(&t, "prompt.cancel", false));
    edt_frames(&t, 2);
    KLY_EXPECT_EQ_INT(kly_editor_prompt(t.ed), KLY_EDITOR_PROMPT_NONE);
    KLY_EXPECT_EQ_INT(kly_editor_code_tab_count(t.ed), 1);
    KLY_EXPECT(!kly_editor_code_close(t.ed, 0));
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_prompt_choose(t.ed, KLY_EDITOR_CHOICE_DISCARD));
    KLY_EXPECT_EQ_INT(kly_editor_code_tab_count(t.ed), 0);
    disk = read_rel(root, "scripts/Mover.c");
    KLY_EXPECT(disk && !strstr(disk, "scratch"));
    kly_free(disk);
    /* ... and Save writes only that file, then closes it */
    KLY_REQUIRE(kly_editor_code_open(t.ed, "scripts/Mover.c", 1));
    kly_editor_code_set_cursor(t.ed, 1, 1);
    kly_editor_code_insert(t.ed, "// kept\n");
    KLY_EXPECT(!kly_editor_code_close(t.ed, 0));
    KLY_EXPECT(kly_editor_prompt_choose(t.ed, KLY_EDITOR_CHOICE_SAVE));
    KLY_EXPECT_EQ_INT(kly_editor_code_tab_count(t.ed), 0);
    disk = read_rel(root, "scripts/Mover.c");
    KLY_EXPECT(disk && strncmp(disk, "// kept\n", 8) == 0);
    kly_free(disk);
    edt_fini(&t);
}

KLY_TEST(code_panel_reloads_external_changes_and_prompts_when_both_changed) {
    char root[512];
    rf_line_project(rf_dir("edcode-ext", root, sizeof root));
    rf_write(root, "scripts/Mover.c", MOVER_SRC);
    EdT t;
    edt_init(&t, "edcode_ext", 1280, 800, false);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    KLY_REQUIRE(kly_editor_code_open(t.ed, "scripts/Mover.c", 0));
    edt_frames(&t, 2);
    /* a clean tab follows the file */
    kly_thread_sleep_ms(20);
    rf_write(root, "scripts/Mover.c", "/* changed elsewhere */\n");
    kly_editor_files_poll(t.ed);
    char *text = current_text(t.ed);
    KLY_EXPECT_STR(text, "/* changed elsewhere */\n");
    kly_free(text);
    KLY_EXPECT(!kly_editor_code_dirty(t.ed, 0));
    /* an unsaved one is a prompt, and the file isn't written over */
    kly_editor_code_set_cursor(t.ed, 1, 1);
    kly_editor_code_insert(t.ed, "// mine\n");
    kly_thread_sleep_ms(20);
    rf_write(root, "scripts/Mover.c", "/* theirs */\n");
    kly_editor_files_poll(t.ed);
    KLY_EXPECT_EQ_INT(kly_editor_prompt(t.ed), KLY_EDITOR_PROMPT_FILE_CHANGED);
    KLY_EXPECT(strstr(kly_editor_prompt_subject(t.ed), "scripts/Mover.c") != NULL);
    KLY_EXPECT(!kly_editor_code_save(t.ed));
    char *disk = read_rel(root, "scripts/Mover.c");
    KLY_EXPECT_STR(disk, "/* theirs */\n");
    kly_free(disk);
    /* Keep Mine: the next save writes the tab */
    KLY_EXPECT(kly_editor_prompt_choose(t.ed, KLY_EDITOR_CHOICE_KEEP_MINE));
    KLY_EXPECT(kly_editor_code_dirty(t.ed, 0));
    KLY_EXPECT(kly_editor_code_save(t.ed));
    disk = read_rel(root, "scripts/Mover.c");
    KLY_EXPECT(disk && strncmp(disk, "// mine\n", 8) == 0);
    kly_free(disk);
    edt_fini(&t);
}

/* The project root as it was given: on Windows %TEMP% gives backslashes
 * and the code panel's paths have forward slashes; anywhere a doubled
 * separator. The tab is still the ledger's file: a save over an external
 * change is refused. */
KLY_TEST(code_panel_refuses_saving_over_a_change_whatever_the_root_separators) {
    char dir[512], root[520];
    rf_line_project(rf_dir("edcode-sep", dir, sizeof dir));
    rf_write(dir, "scripts/Mover.c", MOVER_SRC);
    /* <parent>//edcode-sep, and with backslashes on Windows */
    const char *last = strrchr(dir, '/');
    KLY_REQUIRE(last != NULL);
    snprintf(root, sizeof root, "%.*s//%s", (int)(last - dir), dir, last + 1);
#if defined(_WIN32)
    for (char *c = root; *c; c++)
        if (*c == '/') *c = '\\';
#endif
    EdT t;
    edt_init(&t, "edcode_sep", 1280, 800, false);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    KLY_REQUIRE(kly_editor_code_open(t.ed, "scripts/Mover.c", 0));
    edt_frames(&t, 2);
    kly_editor_code_set_cursor(t.ed, 1, 1);
    kly_editor_code_insert(t.ed, "// mine\n");
    kly_thread_sleep_ms(20);
    rf_write(dir, "scripts/Mover.c", "/* theirs */\n");
    kly_editor_files_poll(t.ed);
    KLY_EXPECT_EQ_INT(kly_editor_prompt(t.ed), KLY_EDITOR_PROMPT_FILE_CHANGED);
    KLY_EXPECT(!kly_editor_code_save(t.ed));
    char *disk = read_rel(dir, "scripts/Mover.c");
    KLY_EXPECT_STR(disk, "/* theirs */\n");
    kly_free(disk);
    edt_fini(&t);
}

KLY_TEST(code_panel_completes_api_names_and_script_fields) {
    char root[512];
    rf_line_project(rf_dir("edcode-comp", root, sizeof root));
    rf_write(root, "scripts/Mover.c", MOVER_SRC);
    EdT t;
    edt_init(&t, "edcode_comp", 1280, 800, true);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    KLY_REQUIRE(kly_editor_code_open(t.ed, "scripts/Mover.c", 11));
    focus_text(&t);
    kly_editor_code_set_cursor(t.ed, 11, 36);
    edt_frames(&t, 1);
    key(&t, KLY_KEY_RETURN, 0);
    type_ui(&t, "kly_ge");
    KlyPathList items = { 0 };
    KLY_EXPECT(kly_editor_code_popup(t.ed, &items) > 0);
    bool has_get = false;
    kly_vec_foreach(char *, n, &items) has_get |= strcmp(*n, "kly_get") == 0;
    KLY_EXPECT(has_get);
    kly_fs_list_free(&items);
    KlyEditorRect r;
    KLY_EXPECT(kly_editor_ui_find(t.ed, "code.completion", &r));
    edt_shot(&t, "code-editor-completion");
    /* the API: the same list, any prefix */
    KLY_EXPECT(kly_editor_code_completions(t.ed, "kly_tra", false, &items) >= 2);
    KLY_EXPECT(items.len && strcmp(items.data[0], "kly_transform") == 0);
    kly_fs_list_free(&items);
    /* "kly_get" first, then Enter takes it with its parenthesis: the signature shows */
    type_ui(&t, "t");
    KLY_EXPECT(kly_editor_code_popup(t.ed, &items) > 0);
    KLY_EXPECT(items.len && strcmp(items.data[0], "kly_get") == 0);
    kly_fs_list_free(&items);
    key(&t, KLY_KEY_RETURN, 0);
    char *text = current_text(t.ed);
    KLY_EXPECT(strstr(text, "    kly_get(\n") != NULL);
    kly_free(text);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "code.signature", &r));
    KLY_EXPECT(strstr(kly_editor_ui_tooltip(t.ed), "kly_get(s, e, T)") != NULL);
    /* fields after self-> */
    for (int i = 0; i < 8; i++) key(&t, KLY_KEY_BACKSPACE, 0);
    type_ui(&t, "self->");
    KLY_EXPECT(kly_editor_code_popup(t.ed, &items) >= 2);
    bool speed = false, travelled = false;
    kly_vec_foreach(char *, n, &items) {
        speed |= strcmp(*n, "speed") == 0;
        travelled |= strcmp(*n, "travelled") == 0;
    }
    KLY_EXPECT(speed && travelled);
    kly_fs_list_free(&items);
    type_ui(&t, "tr");
    key(&t, KLY_KEY_TAB, 0);
    text = current_text(t.ed);
    bool took = strstr(text, "    self->travelled\n") != NULL;
    if (!took) fprintf(stderr, "    text:\n%s\n", text);
    KLY_EXPECT(took);
    kly_free(text);
    KLY_EXPECT_EQ_INT(kly_editor_code_popup(t.ed, NULL), 0);
    /* the docs, offline */
    KLY_REQUIRE(kly_editor_code_open_docs(t.ed));
    KLY_EXPECT_EQ_INT(kly_editor_code_tab_count(t.ed), 2);
    text = current_text(t.ed);
    KLY_EXPECT(strncmp(text, "# Scripting", 11) == 0);
    kly_free(text);
    edt_frames(&t, 2);
    edt_fini(&t);
}

KLY_TEST(code_editor_preference_runs_an_external_editor) {
    char root[512];
    rf_line_project(rf_dir("edcode-pref", root, sizeof root));
    rf_write(root, "scripts/Mover.c", MOVER_SRC);
    EdT t;
    edt_init(&t, "edcode_pref", 960, 640, false);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    KLY_EXPECT_STR(kly_editor_code_external(t.ed), ""); /* built-in by default */
#if !defined(_WIN32)
    char marker[700];
    snprintf(marker, sizeof marker, "%s/opened.txt", root);
    char cmd[900];
    snprintf(cmd, sizeof cmd, "printf '%%s:%%s' \"{file}\" {line} > '%s'", marker);
    kly_editor_code_set_external(t.ed, cmd);
    KLY_REQUIRE(kly_editor_open_source(t.ed, "scripts/Mover.c", 7));
    KLY_EXPECT_EQ_INT(kly_editor_code_tab_count(t.ed), 0); /* not here */
    char *got = NULL;
    for (int i = 0; i < 400 && !(got && got[0]); i++) {
        kly_free(got);
        kly_thread_sleep_ms(10);
        got = kly_fs_read(marker, NULL);
    }
    KLY_REQUIRE(got != NULL);
    KLY_EXPECT(strstr(got, "scripts/Mover.c:7") != NULL);
    kly_free(got);
#else
    kly_editor_code_set_external(t.ed, "notepad \"{file}\"");
#endif
    char cfg[600];
    snprintf(cfg, sizeof cfg, "%s/config", t.dir);
    edt_fini(&t);
    /* kept in editor.kdl */
    KlyEditor *ed = kly_editor_create(&(KlyEditorDesc){ .config_dir = cfg, .no_game_modules = true });
    KLY_REQUIRE(ed != NULL);
    KLY_EXPECT(kly_editor_code_external(ed)[0] != 0);
    kly_editor_code_set_external(ed, NULL);
    KLY_EXPECT_STR(kly_editor_code_external(ed), "");
    kly_editor_destroy(ed);
}

/* A Jac script in the panel (the screenshot of the docs). */
KLY_TEST(code_panel_shows_a_jac_script) {
    char root[512];
    rf_copy_example(rf_dir("edcode-jac", root, sizeof root));
    EdT t;
    edt_init(&t, "edcode_jac", 1280, 800, true);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    KLY_REQUIRE(kly_editor_open_source(t.ed, "scripts/JacDoor.c", 14));
    KLY_REQUIRE(kly_editor_code_open(t.ed, "scripts/JacController.c", 0));
    KLY_REQUIRE(kly_editor_code_select(t.ed, 0));
    focus_text(&t);
    kly_editor_code_set_cursor(t.ed, 16, 30);
    edt_frames(&t, 3);
    if (t.px) {
        KlyEditorRect r;
        KLY_REQUIRE(kly_editor_ui_find(t.ed, "code.text", &r));
        KLY_EXPECT(edt_ink(&t, r.x + 60, r.y, r.w - 60, r.h, 40) > 2000); /* highlighted text was drawn */
    }
    edt_shot(&t, "code-editor-jac");
    edt_fini(&t);
}

/* ---- with the scripts built and hosted ---- */

#define MARKER_GUID 7100u

static bool wait_for(EdT *t, bool (*cond)(EdT *, void *), void *u) {
    for (int i = 0; i < 6000; i++) {
        if (cond(t, u)) return true;
        edt_frames(t, 1);
        kly_editor_modules_wait(t->ed, MODULE_WAIT_MS);
        kly_thread_sleep_ms(10);
    }
    return cond(t, u);
}

static uint32_t scripts_index(const KlyEditor *ed) {
    for (uint32_t i = 0; i < kly_editor_module_count(ed); i++) {
        KlyEditorModuleInfo mi;
        if (kly_editor_module_info(ed, i, &mi) && strcmp(mi.name, KLY_SCRIPTS_MODULE) == 0) return i;
    }
    return UINT32_MAX;
}

static bool loaded_after(EdT *t, void *u) {
    uint32_t gen = *(uint32_t *)u;
    KlyEditorModuleInfo mi = { 0 };
    uint32_t i = scripts_index(t->ed);
    return i != UINT32_MAX && kly_editor_module_info(t->ed, i, &mi) && mi.loaded && mi.generation > gen && !mi.building &&
           !kly_editor_modules_busy(t->ed);
}

static bool has_error(EdT *t, void *u) {
    (void)u;
    uint32_t errors = 0;
    kly_editor_problem_count(t->ed, &errors);
    return errors > 0 && !kly_editor_modules_busy(t->ed);
}

static bool has_field(KlyEcs *ecs, const char *comp, const char *field) {
    KlyId id = kly_component_lookup(ecs, comp);
    const KlyTypeDesc *td = id ? kly_component_type(ecs, id) : NULL;
    if (td)
        for (uint32_t i = 0; i < td->field_count; i++)
            if (strcmp(td->fields[i].name, field) == 0) return true;
    return false;
}

static uint32_t scripts_generation(const KlyEditor *ed) {
    KlyEditorModuleInfo mi = { 0 };
    kly_editor_module_info(ed, scripts_index(ed), &mi);
    return mi.generation;
}

KLY_TEST(code_editor_save_hot_reloads_and_errors_are_markers) {
    if (!zig_runs()) {
        fprintf(stderr, "    skip: zig doesn't run here (set ZIG)\n");
        return;
    }
    char root[512];
    rf_line_project(rf_dir("edcode-reload", root, sizeof root));
    {   /* an entity for the script */
        size_t zn;
        char *z = rf_read_rel(root, "worlds/Main/zones/x+0000.y+0000.z+0000.kzone", &zn);
        KLY_REQUIRE(z != NULL);
        KlyStrBuf zb = { 0 };
        kly_sb_append_c(&zb, z);
        kly_sb_appendf(&zb, "entity %u {\n    KlyName name=\"marker\"\n"
                            "    KlyTransform { pos 20.0 1.0 20.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n}\n", MARKER_GUID);
        rf_write(root, "worlds/Main/zones/x+0000.y+0000.z+0000.kzone", kly_sb_cstr(&zb));
        kly_sb_free(&zb);
        kly_free(z);
    }
    EdT t;
    KlyEditorDesc desc = { 0 };
    edt_init_desc(&t, "edcode_reload", 1280, 800, true, &desc);
    desc.no_game_modules = false;
    engine_headers();
    t.ed = kly_editor_create(&desc);
    if (t.rhi) t.px = kly_alloc((size_t)t.w * t.h * 4);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity marker = kly_entity_by_guid(ecs, MARKER_GUID);
    KLY_REQUIRE(marker != 0);
    /* New Script opens the new file in the code editor */
    char why[160];
    KLY_REQUIRE(kly_editor_new_script(t.ed, "Mover", marker, why, sizeof why));
    KLY_REQUIRE(kly_editor_code_tab_count(t.ed) == 1);
    KLY_EXPECT(strstr(kly_editor_code_path(t.ed, 0), "scripts/Mover.c") != NULL);
    uint32_t gen = 0;
    KLY_REQUIRE(wait_for(&t, loaded_after, &gen));
    edt_frames(&t, 2);
    KLY_REQUIRE(kly_component_lookup(ecs, "Mover") != 0);
    KLY_EXPECT(!has_field(ecs, "Mover", "boost"));
    /* the Inspector offers Edit Script for it */
    kly_editor_select(t.ed, kly_entity_by_guid(ecs, MARKER_GUID));
    kly_editor_show_panel(t.ed, "Inspector", true);
    edt_frames(&t, 4);
    KlyEditorRect r;
    KLY_EXPECT(kly_editor_ui_find(t.ed, "edit_script.Mover", &r));
    kly_editor_show_panel(t.ed, "Code", true);
    edt_frames(&t, 3);

    /* typed in the panel: a field and a behaviour, then Ctrl+S */
    gen = scripts_generation(t.ed);
    focus_text(&t);
    KLY_REQUIRE(kly_editor_code_find(t.ed, "    F(float, speed", KLY_EDITOR_FIND_MATCH_CASE) == 1);
    key(&t, KLY_KEY_HOME, 0);
    key(&t, KLY_KEY_HOME, 0);
    type_ui(&t, "    F(float, boost, KLY_NONE) \\");
    key(&t, KLY_KEY_RETURN, 0);
    char *src = current_text(t.ed);
    const char *body = strstr(src, "Mover_on_update(");
    KLY_REQUIRE(body != NULL);
    kly_free(src);
    KLY_REQUIRE(kly_editor_code_find(t.ed, "on_update(KlyScript *s, Mover *self, float dt) {", KLY_EDITOR_FIND_MATCH_CASE) >= 1);
    key(&t, KLY_KEY_END, 0);
    key(&t, KLY_KEY_RETURN, 0);
    type_ui(&t, "kly_transform(s)->pos.x += (self->speed + self->boost) * dt;");
    key(&t, KLY_KEY_S, KLY_MOD_CTRL);
    KLY_EXPECT(!kly_editor_code_dirty(t.ed, 0));
    KLY_REQUIRE(wait_for(&t, loaded_after, &gen));
    if (kly_editor_problem_count(t.ed, NULL)) {
        KlyEditorModuleInfo mi;
        kly_editor_module_info(t.ed, scripts_index(t.ed), &mi);
        fprintf(stderr, "    build output:\n%s\n", mi.output);
    }
    KLY_EXPECT(has_field(ecs, "Mover", "boost")); /* hot reloaded into the editor */
    KLY_EXPECT_EQ_INT(kly_editor_problem_count(t.ed, NULL), 0);
    marker = kly_entity_by_guid(ecs, MARKER_GUID);
    KlyId mover = kly_component_lookup(ecs, "Mover");
    float boost = 2.0f;
    KLY_REQUIRE(kly_undo_set_field(kly_editor_undo_stack(t.ed), marker, mover, "boost", &boost));
    KLY_REQUIRE(kly_editor_save(t.ed));

    /* a compile error: a marker at its line, the message on hover */
    focus_text(&t);
    KLY_REQUIRE(kly_editor_code_find(t.ed, "kly_transform(s)->pos.x", KLY_EDITOR_FIND_MATCH_CASE) == 1);
    key(&t, KLY_KEY_END, 0);
    key(&t, KLY_KEY_RETURN, 0);
    type_ui(&t, "self->speed = undeclared_thing;");
    uint32_t err_line;
    kly_editor_code_cursor(t.ed, &err_line, NULL);
    key(&t, KLY_KEY_S, KLY_MOD_CTRL);
    KLY_REQUIRE(wait_for(&t, has_error, NULL));
    edt_frames(&t, 3);
    KlyEditorCodeMarker mk[8];
    uint32_t nm = kly_editor_code_markers(t.ed, mk, 8);
    bool at_line = false;
    for (uint32_t i = 0; i < nm && i < 8; i++)
        at_line |= mk[i].line == err_line && mk[i].severity == KLY_DIAG_ERROR && strstr(mk[i].message, "undeclared_thing");
    if (!at_line)
        for (uint32_t i = 0; i < nm && i < 8; i++) fprintf(stderr, "    marker %u: %s\n", mk[i].line, mk[i].message);
    KLY_EXPECT(at_line);
    char an[48];
    snprintf(an, sizeof an, "code.marker.%u", err_line);
    KLY_REQUIRE(kly_editor_ui_find(t.ed, an, &r));
    KlyEvent mv = { .type = KLY_EVENT_MOUSE_MOTION };
    mv.motion.x = r.x + r.w * 0.5f;
    mv.motion.y = r.y + r.h * 0.5f;
    kly_editor_feed(t.ed, &mv);
    edt_frames(&t, 3);
    bool tipped = strstr(kly_editor_ui_tooltip(t.ed), "undeclared_thing") != NULL;
    if (!tipped) {
        KlyEditorRect tr;
        kly_editor_ui_find(t.ed, "code.text", &tr);
        fprintf(stderr, "    marker at %.0f,%.0f %.0fx%.0f, text %.0f,%.0f %.0fx%.0f, tooltip '%s'\n", r.x, r.y, r.w, r.h, tr.x, tr.y, tr.w,
                tr.h, kly_editor_ui_tooltip(t.ed));
    }
    KLY_EXPECT(tipped);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "code.status", &r));
    edt_shot(&t, "code-editor-error");
    /* the Problems panel: a click opens the file at the line */
    kly_editor_code_set_cursor(t.ed, 1, 1);
    kly_editor_show_panel(t.ed, "Problems", true);
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "problem.0", false));
    edt_frames(&t, 3);
    uint32_t line;
    kly_editor_code_cursor(t.ed, &line, NULL);
    KLY_EXPECT_EQ_INT(line, err_line);
    /* fixed: the error goes */
    KLY_REQUIRE(kly_editor_code_find(t.ed, "self->speed = undeclared_thing;", KLY_EDITOR_FIND_MATCH_CASE) == 1);
    gen = scripts_generation(t.ed);
    kly_editor_code_insert(t.ed, "");
    KLY_REQUIRE(kly_editor_code_save(t.ed));
    KLY_REQUIRE(wait_for(&t, loaded_after, &gen));
    KLY_EXPECT_EQ_INT(kly_editor_problem_count(t.ed, NULL), 0);
    KLY_EXPECT_EQ_INT(kly_editor_code_markers(t.ed, mk, 8), 0);
    edt_fini(&t);

    /* what Play runs moves the entity by speed + boost */
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .build_modules = true, .engine_include = engine_headers() });
    KLY_REQUIRE(rt != NULL);
    kly_runtime_new_game(rt);
    KlyEcs *pe = kly_runtime_ecs(rt);
    float x0 = kly_get(pe, kly_entity_by_guid(pe, MARKER_GUID), KlyTransform)->pos.x;
    kly_runtime_run_ticks(rt, 60);
    float x1 = kly_get(pe, kly_entity_by_guid(pe, MARKER_GUID), KlyTransform)->pos.x;
    KLY_EXPECT_NEAR(x1 - x0, 3.0, 1e-3); /* (speed 1 + boost 2) m/s for a second */
    kly_runtime_destroy(rt);
}

/* Regular-expression search: classes, groups, anchors, alternation, lazy
 * repeats; replacements with $1; an invalid pattern matches nothing. */
KLY_TEST(code_doc_regex_find_and_replace) {
    EdCodeDoc d;
    ed_code_doc_init(&d);
    set(&d, "kly_speed_get(a);\nkly_turn_get(b); x = 12 + 345;\n// done");
    const uint32_t R = ED_CODE_FIND_REGEX, RC = ED_CODE_FIND_REGEX | ED_CODE_FIND_CASE;
    KLY_EXPECT_EQ_INT(ed_code_count(&d, "kly_\\w+_get\\(", R), 2);
    KLY_EXPECT_EQ_INT(ed_code_count(&d, "\\d+", R), 2);
    KLY_EXPECT_EQ_INT(ed_code_count(&d, "^kly", R), 2);
    KLY_EXPECT_EQ_INT(ed_code_count(&d, ";$", R), 2);
    KLY_EXPECT_EQ_INT(ed_code_count(&d, "speed|turn", R), 2);
    KLY_EXPECT_EQ_INT(ed_code_count(&d, "[a-c]\\)", R), 2);
    KLY_EXPECT_EQ_INT(ed_code_count(&d, "\\bx\\b", R), 1);
    KLY_EXPECT_EQ_INT(ed_code_count(&d, "KLY", RC), 0);
    KLY_EXPECT_EQ_INT(ed_code_count(&d, "KLY", R), 2); /* case-insensitive without Aa */
    KLY_EXPECT_EQ_INT(ed_code_count(&d, "x*", R), 1);  /* never an empty match */
    KLY_EXPECT_EQ_INT(ed_code_count(&d, "\\d{3}", R), 1);
    KLY_EXPECT_EQ_INT(ed_code_count(&d, "(?:ab", R), 0); /* invalid */
    KLY_EXPECT(!ed_code_regex_valid("(?:ab"));
    KLY_EXPECT(!ed_code_regex_valid("*a"));
    KLY_EXPECT(ed_code_regex_valid("a(b|c)*?d"));
    /* greedy and lazy */
    EdCodePos a, b;
    KLY_REQUIRE(ed_code_find(&d, "k.*\\(", R, (EdCodePos){ 0, 0 }, false, &a, &b));
    KLY_EXPECT(a.col == 0 && b.col == 14);
    KLY_REQUIRE(ed_code_find(&d, "\\d+?", R, (EdCodePos){ 1, 0 }, false, &a, &b));
    KLY_EXPECT_EQ_INT(b.col - a.col, 1);
    /* replace with groups: one undo step */
    KLY_EXPECT_EQ_INT(ed_code_replace_all(&d, "kly_(\\w+)_get\\((\\w)\\)", "get_$1($2, $$)", R), 2);
    EXPECT_DOC(&d, "get_speed(a, $);\nget_turn(b, $); x = 12 + 345;\n// done");
    ed_code_undo(&d);
    EXPECT_DOC(&d, "kly_speed_get(a);\nkly_turn_get(b); x = 12 + 345;\n// done");
    /* one replacement: the selected match */
    KlyStrBuf rep = { 0 };
    KLY_REQUIRE(ed_code_find(&d, "(\\d+) \\+ (\\d+)", R, (EdCodePos){ 0, 0 }, false, &a, &b));
    KLY_REQUIRE(ed_code_replacement(&d, "(\\d+) \\+ (\\d+)", R, a, b, "$2 + $1 ($0)", &rep));
    KLY_EXPECT_STR(kly_sb_cstr(&rep), "345 + 12 (12 + 345)");
    kly_sb_free(&rep);
    /* a pathological pattern gives up rather than hang */
    set(&d, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab");
    KLY_EXPECT_EQ_INT(ed_code_count(&d, "(a*)*c", R), 0);
    ed_code_doc_free(&d);
}

/* Word wrap breaks after a space, else after punctuation, else mid-word;
 * Up and Down move a row at a time, keeping the cell within the row. */
KLY_TEST(code_doc_word_wrap_and_rows) {
    uint32_t st[16];
    /* "alpha beta gamma" at 12: "alpha beta " / "gamma" */
    KLY_EXPECT_EQ_INT(ed_code_wrap_line(kly_str("alpha beta gamma"), 12, st, 16), 2);
    KLY_EXPECT_EQ_INT(st[0], 0);
    KLY_EXPECT_EQ_INT(st[1], 11);
    /* fits: one row; width 0: one row */
    KLY_EXPECT_EQ_INT(ed_code_wrap_line(kly_str("alpha"), 12, st, 16), 1);
    KLY_EXPECT_EQ_INT(ed_code_wrap_line(kly_str("alpha beta gamma"), 0, st, 16), 1);
    /* no space: after punctuation */
    KLY_EXPECT_EQ_INT(ed_code_wrap_line(kly_str("kly_get(self,other)"), 10, st, 16), 3);
    KLY_EXPECT(st[1] == 8 && st[2] == 13); /* after "(", after "," */
    /* no break at all: mid-word, at the width */
    KLY_EXPECT_EQ_INT(ed_code_wrap_line(kly_str("abcdefghijklmnopqrstuvwxy"), 10, st, 16), 3);
    KLY_EXPECT(st[1] == 10 && st[2] == 20);
    /* tabs count their cells; never a break inside the indentation */
    KLY_EXPECT_EQ_INT(ed_code_wrap_line(kly_str("\tab cd ef"), 8, st, 16), 2);
    KLY_EXPECT_EQ_INT(st[1], 7);
    KLY_EXPECT_EQ_INT(ed_code_wrap_line(kly_str("\t\tabcdefgh"), 10, st, 16), 2);
    KLY_EXPECT_EQ_INT(st[1], 10);
    /* the count when cap is short */
    KLY_EXPECT_EQ_INT(ed_code_wrap_line(kly_str("aa bb cc dd ee ff"), 3, st, 1), 6);

    EdCodeDoc d;
    ed_code_doc_init(&d);
    set(&d, "alpha beta gamma\nxy\nalpha beta gamma");
    uint32_t want = UINT32_MAX;
    /* from "beta" (col 8, row 0 cell 8) down: row 1 of the same line */
    EdCodePos p = ed_code_row_move(&d, (EdCodePos){ 0, 8 }, 12, 1, &want);
    KLY_EXPECT_EQ_INT(want, 8);
    KLY_EXPECT(p.line == 0 && p.col == 16); /* "gamma" is 5 cells: its end */
    p = ed_code_row_move(&d, p, 12, 1, &want);
    KLY_EXPECT(p.line == 1 && p.col == 2);
    p = ed_code_row_move(&d, p, 12, 1, &want);
    KLY_EXPECT(p.line == 2 && p.col == 8); /* the wanted cell, back on a long row */
    p = ed_code_row_move(&d, p, 12, -3, &want);
    KLY_EXPECT(p.line == 0 && p.col == 8);
    /* past the end of a row that breaks: its last cell, not the next row */
    p = ed_code_row_move(&d, (EdCodePos){ 0, 14 }, 12, -1, &(uint32_t){ 11 });
    KLY_EXPECT(p.line == 0 && p.col == 10);
    p = ed_code_row_move(&d, (EdCodePos){ 2, 3 }, 12, -1, &(uint32_t){ 20 });
    KLY_EXPECT(p.line == 1 && p.col == 2);
    /* unwrapped: a line at a time */
    want = UINT32_MAX;
    p = ed_code_row_move(&d, (EdCodePos){ 0, 8 }, 0, 1, &want);
    KLY_EXPECT(p.line == 1 && p.col == 2);
    p = ed_code_row_move(&d, p, 0, 5, &want);
    KLY_EXPECT(p.line == 2 && p.col == 8);
    ed_code_doc_free(&d);
}

/* The panel: the regex check box through the API flag; word wrap (toolbar,
 * Alt+Z, kept in editor.kdl); {column} for an external editor; Ctrl+Shift+P
 * reaches the palette while the text has the keys. */
KLY_TEST(code_panel_regex_wrap_column_and_passthrough) {
    char root[512];
    rf_line_project(rf_dir("edcode-v1", root, sizeof root));
    rf_write(root, "scripts/Mover.c", MOVER_SRC);
    EdT t;
    edt_init(&t, "edcode_v1", 1280, 800, false);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    KLY_REQUIRE(kly_editor_open_source(t.ed, "scripts/Mover.c", 1));
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_code_find(t.ed, "kly_\\w+", KLY_EDITOR_FIND_REGEX) > 0);
    KLY_EXPECT_EQ_INT(kly_editor_code_find(t.ed, "kly_\\w+", 0), 0); /* as plain text */
    /* word wrap */
    KLY_EXPECT(!kly_editor_code_wrap(t.ed));
    KLY_REQUIRE(edt_click(&t, "code.wrap", false));
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_code_wrap(t.ed));
    focus_text(&t);
    key(&t, KLY_KEY_Z, KLY_MOD_ALT);
    KLY_EXPECT(!kly_editor_code_wrap(t.ed));
    key(&t, KLY_KEY_Z, KLY_MOD_ALT);
    KLY_EXPECT(kly_editor_code_wrap(t.ed));
    KLY_EXPECT(!kly_editor_code_dirty(t.ed, 0)); /* Alt+Z typed nothing */
    /* a long line wraps: the cursor at its end is below its first row */
    kly_editor_code_set_cursor(t.ed, 1, 1);
    char longline[400];
    memset(longline, 'w', sizeof longline - 2);
    longline[sizeof longline - 2] = '\n';
    longline[sizeof longline - 1] = 0;
    KLY_REQUIRE(kly_editor_code_insert(t.ed, longline));
    edt_frames(&t, 3);
    KLY_REQUIRE(kly_editor_code_undo(t.ed));
    /* Ctrl+Shift+P while the text has the keys */
    focus_text(&t);
    key(&t, KLY_KEY_P, KLY_MOD_CTRL | KLY_MOD_SHIFT);
    edt_frames(&t, 2);
    KLY_EXPECT(t.ed->palette_open);
    key(&t, KLY_KEY_ESCAPE, 0);
    /* {column}: a problem's column reaches the external editor */
#if !defined(_WIN32)
    char marker[700];
    snprintf(marker, sizeof marker, "%s/opened.txt", root);
    char cmd[900];
    snprintf(cmd, sizeof cmd, "printf '%%s:%%s:%%s' \"{file}\" {line} {column} > '%s'", marker);
    kly_editor_code_set_external(t.ed, cmd);
    KLY_REQUIRE(kly_editor_open_source_at(t.ed, "scripts/Mover.c", 7, 13));
    char *got = NULL;
    for (int i = 0; i < 400 && !(got && got[0]); i++) {
        kly_free(got);
        kly_thread_sleep_ms(10);
        got = kly_fs_read(marker, NULL);
    }
    KLY_REQUIRE(got != NULL);
    KLY_EXPECT(strstr(got, "scripts/Mover.c:7:13") != NULL);
    kly_free(got);
    kly_editor_code_set_external(t.ed, NULL);
#endif
    /* the built-in editor puts its cursor at the column (line 4: line 3 is empty) */
    KLY_REQUIRE(kly_editor_open_source_at(t.ed, "scripts/Mover.c", 4, 5));
    uint32_t line, col;
    kly_editor_code_cursor(t.ed, &line, &col);
    KLY_EXPECT_EQ_INT(line, 4);
    KLY_EXPECT_EQ_INT(col, 5);
    char cfg[600];
    snprintf(cfg, sizeof cfg, "%s/config", t.dir);
    edt_fini(&t);
    KlyEditor *ed = kly_editor_create(&(KlyEditorDesc){ .config_dir = cfg, .no_game_modules = true });
    KLY_REQUIRE(ed != NULL);
    KLY_EXPECT(kly_editor_code_wrap(ed));
    kly_editor_destroy(ed);
}

/* With the text focused, one click on the menu bar opens the menu (the
 * text keeps ImGui's active item while typing; it must not block the rest
 * of the editor). */
KLY_TEST(code_panel_lets_the_menu_bar_open_at_the_first_click) {
    char root[512];
    rf_line_project(rf_dir("edcode-menu", root, sizeof root));
    rf_write(root, "scripts/Mover.c", MOVER_SRC);
    EdT t;
    edt_init(&t, "edcode_menu", 1280, 800, true);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    edt_frames(&t, 2);
    KLY_REQUIRE(kly_editor_open_source(t.ed, "scripts/Mover.c", 1));
    focus_text(&t);
    KLY_EXPECT(kly_editor_wants_text_input(t.ed));
    KLY_EXPECT(edt_click(&t, "File", false));
    bool open = false;
    for (int i = 0; i < 6 && !open; i++) {
        edt_frames(&t, 1);
        open = kly_editor_ui_find(t.ed, "file.save_all", NULL) || kly_editor_ui_find(t.ed, "Save All", NULL);
    }
    KLY_EXPECT(open);
    edt_fini(&t);
}
