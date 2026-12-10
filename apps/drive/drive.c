/* klyto-drive: the step file parser and the runner (drive.h). */
#include "drive.h"

#include "kly/editor.h"
#include "kly/editor_modules.h"
#include "kly/editor_play.h"
#include "kly/fs.h"
#include "kly/platform.h"
#include "kly/thread.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <direct.h>
#define drive_getcwd _getcwd
#else
#include <unistd.h>
#define drive_getcwd getcwd
#endif

/* ======================================================================
 * Verbs
 * ====================================================================== */

typedef struct VerbInfo {
    const char *name;
    uint8_t min, max;
    const char *usage;
} VerbInfo;

static const VerbInfo verbs[DRIVE_VERB_COUNT] = {
    [DRIVE_START] = { "start", 1, 1, "start PROJECT_DIR" },
    [DRIVE_START_WELCOME] = { "start-welcome", 0, 0, "start-welcome" },
    [DRIVE_CLICK] = { "click", 1, 1, "click ANCHOR" },
    [DRIVE_DCLICK] = { "dclick", 1, 1, "dclick ANCHOR" },
    [DRIVE_RCLICK] = { "rclick", 1, 1, "rclick ANCHOR" },
    [DRIVE_HOVER] = { "hover", 1, 1, "hover ANCHOR" },
    [DRIVE_TYPE] = { "type", 1, 1, "type \"TEXT\"" },
    [DRIVE_PASTE] = { "paste", 1, 1, "paste FILE  (the file's text on the clipboard, then Ctrl+V)" },
    [DRIVE_KEY] = { "key", 1, DRIVE_MAX_ARGS, "key KEY [KEY...]  (CTRL+S, ENTER, ESC, TAB, DELETE, ...)" },
    [DRIVE_HOLD] = { "hold", 2, 2, "hold KEY TICKS | hold KEY SECONDSs  (down for that many game ticks, or that long: walking in a game)" },
    [DRIVE_WAIT_TICKS] = { "wait-ticks", 1, 1, "wait-ticks TICKS  (until the running game has done that many more ticks)" },
    [DRIVE_LOOK] = { "look", 2, 2, "look DX DY  (the mouse moved by that many pixels where it is: turning in a game)" },
    [DRIVE_DRAG] = { "drag", 2, 2, "drag FROM_ANCHOR TO_ANCHOR" },
    [DRIVE_DRAG_XY] = { "drag-xy", 4, 4, "drag-xy X0 Y0 X1 Y1" },
    [DRIVE_SCROLL_TO] = { "scroll-to", 1, 1, "scroll-to ANCHOR" },
    [DRIVE_SCROLL] = { "scroll", 2, 2, "scroll ANCHOR NOTCHES  (positive: away from the user)" },
    [DRIVE_MENU] = { "menu", 1, 1, "menu \"File/Save\"" },
    [DRIVE_WAIT] = { "wait", 1, 1, "wait FRAMES | wait SECONDSs" },
    [DRIVE_WAIT_UNTIL] = { "wait-until", 1, 2, "wait-until ANCHOR [FRAMES | SECONDSs]" },
    [DRIVE_WAIT_GONE] = { "wait-gone", 1, 2, "wait-gone ANCHOR [FRAMES | SECONDSs]" },
    [DRIVE_WAIT_BUILD] = { "wait-build", 0, 1, "wait-build [SECONDSs]" },
    [DRIVE_SHOT] = { "shot", 1, 1, "shot NAME" },
    [DRIVE_EXPECT_ANCHOR] = { "expect-anchor", 1, 1, "expect-anchor ANCHOR" },
    [DRIVE_EXPECT_NO_ANCHOR] = { "expect-no-anchor", 1, 1, "expect-no-anchor ANCHOR" },
    [DRIVE_EXPECT_TEXT] = { "expect-text", 2, 2, "expect-text ANCHOR \"SUBSTRING\"" },
    [DRIVE_EXPECT_MESSAGE] = { "expect-message", 1, 1, "expect-message \"SUBSTRING\"" },
    [DRIVE_EXPECT_NO_PROBLEMS] = { "expect-no-problems", 0, 0, "expect-no-problems" },
    [DRIVE_EXPECT_SAVED] = { "expect-saved", 0, 0, "expect-saved" },
    [DRIVE_LIST_ANCHORS] = { "list-anchors", 0, 1, "list-anchors [PREFIX]" },
    [DRIVE_QUIT] = { "quit", 0, 0, "quit" },
};

const char *drive_verb_name(DriveVerb v) { return v < DRIVE_VERB_COUNT ? verbs[v].name : "?"; }

/* ======================================================================
 * Small helpers
 * ====================================================================== */

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

static bool eq_ci(const char *a, const char *b) {
    for (; *a && *b; a++, b++)
        if (lower(*a) != lower(*b)) return false;
    return !*a && !*b;
}

static bool contains_ci(const char *hay, const char *needle) {
    if (!needle[0]) return true;
    for (const char *h = hay; *h; h++) {
        const char *a = h, *b = needle;
        while (*a && *b && lower(*a) == lower(*b)) a++, b++;
        if (!*b) return true;
    }
    return false;
}

/* Edit distance, case-insensitive, of the first 63 characters. */
static uint32_t distance(const char *a, const char *b) {
    size_t n = KLY_MIN(strlen(a), (size_t)63), m = KLY_MIN(strlen(b), (size_t)63);
    uint32_t row[64];
    for (size_t j = 0; j <= m; j++) row[j] = (uint32_t)j;
    for (size_t i = 1; i <= n; i++) {
        uint32_t diag = row[0];
        row[0] = (uint32_t)i;
        for (size_t j = 1; j <= m; j++) {
            uint32_t up = row[j];
            uint32_t cost = lower(a[i - 1]) == lower(b[j - 1]) ? 0u : 1u;
            uint32_t best = KLY_MIN(row[j] + 1, row[j - 1] + 1);
            row[j] = KLY_MIN(best, diag + cost);
            diag = up;
        }
    }
    return row[m];
}

static bool is_abs(const char *p) {
    if (p[0] == '/' || p[0] == '\\') return true;
    return ((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) && p[1] == ':';
}

/* base/rel, or rel when absolute (kly_alloc'd). */
static char *path_resolve(const char *base, const char *rel) {
    KlyStrBuf sb = { 0 };
    if (is_abs(rel) || !base || !base[0]) kly_sb_append_c(&sb, rel);
    else kly_sb_appendf(&sb, "%s/%s", base, rel);
    char *out = kly_strdup(kly_sb_cstr(&sb));
    kly_sb_free(&sb);
    return out;
}

static char *path_absolute(const char *p) {
    char cwd[1024];
    if (is_abs(p) || !drive_getcwd(cwd, sizeof cwd)) return kly_strdup(p);
    return path_resolve(cwd, p);
}

static char *dir_of(const char *path) {
    KlyStr d = kly_path_dirname(kly_str(path));
    KlyStrBuf sb = { 0 };
    kly_sb_append(&sb, d);
    char *out = kly_strdup(kly_sb_cstr(&sb));
    kly_sb_free(&sb);
    return out;
}

/* "12" frames or "2.5s" seconds. */
static bool parse_duration(const char *s, uint32_t *frames, double *seconds) {
    char *end = NULL;
    double v = strtod(s, &end);
    if (end == s || v < 0) return false;
    if (*end == 's' && !end[1]) {
        *frames = 0;
        *seconds = v;
        return true;
    }
    if (*end || v != (double)(uint32_t)v) return false;
    *frames = (uint32_t)v;
    *seconds = 0;
    return true;
}

static bool parse_float(const char *s, float *out) {
    char *end = NULL;
    double v = strtod(s, &end);
    if (end == s || *end) return false;
    *out = (float)v;
    return true;
}

/* ---- keys ---- */

typedef struct KeyCombo {
    KlyKey key;
    uint32_t mods;
} KeyCombo;

static KlyKey key_named(const char *name) {
    static const struct { const char *alias, *name; } aliases[] = {
        { "DEL", "Delete" },     { "BKSP", "Backspace" }, { "PGUP", "PageUp" }, { "PGDN", "PageDown" },
        { "INS", "Insert" },     { "SPACEBAR", "Space" }, { ".", "Period" },     { ",", "Comma" },
        { "-", "Minus" },        { "=", "Equals" },       { "/", "Slash" },      { ";", "Semicolon" },
        { "[", "LeftBracket" }, { "]", "RightBracket" }, { "`", "Grave" },      { "'", "Apostrophe" },
    };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(aliases); i++)
        if (eq_ci(name, aliases[i].alias)) return kly_key_from_name(aliases[i].name);
    return kly_key_from_name(name);
}

static bool parse_combo(const char *s, KeyCombo *out, char *why, size_t cap) {
    memset(out, 0, sizeof *out);
    char buf[64];
    snprintf(buf, sizeof buf, "%s", s);
    char *p = buf;
    for (;;) {
        char *plus = strchr(p, '+');
        if (plus && plus[1] == 0 && plus == p) plus = NULL; /* "+" alone is not a key here */
        if (!plus) break;
        *plus = 0;
        if (eq_ci(p, "CTRL") || eq_ci(p, "CONTROL")) out->mods |= KLY_MOD_CTRL;
        else if (eq_ci(p, "SHIFT")) out->mods |= KLY_MOD_SHIFT;
        else if (eq_ci(p, "ALT") || eq_ci(p, "OPTION")) out->mods |= KLY_MOD_ALT;
        else if (eq_ci(p, "SUPER") || eq_ci(p, "GUI") || eq_ci(p, "CMD") || eq_ci(p, "META")) out->mods |= KLY_MOD_GUI;
        else {
            snprintf(why, cap, "'%s' is not a modifier (CTRL, SHIFT, ALT, SUPER)", p);
            return false;
        }
        p = plus + 1;
    }
    out->key = key_named(p);
    if (out->key == KLY_KEY_UNKNOWN) {
        snprintf(why, cap, "unknown key '%s' (letters, digits, ENTER, ESC, TAB, SPACE, BACKSPACE, DELETE, F1-F12, UP, ...)", p);
        return false;
    }
    return true;
}

/* ======================================================================
 * Parsing
 * ====================================================================== */

typedef struct ParseCtx {
    DriveScript *s;
    const DriveVar *vars;
    uint32_t var_count;
    uint32_t depth;
    char include_trail[1024]; /* "  included from a.steps:3" lines */
} ParseCtx;

static bool perr(ParseCtx *c, const char *file, uint32_t line, const char *fmt, ...) KLY_PRINTF(4, 5);
static bool perr(ParseCtx *c, const char *file, uint32_t line, const char *fmt, ...) {
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (line) snprintf(c->s->error, sizeof c->s->error, "%s:%u: %s%s", file, line, msg, c->include_trail);
    else snprintf(c->s->error, sizeof c->s->error, "%s: %s%s", file, msg, c->include_trail);
    return false;
}

/* ${NAME} and $$ in one argument (kly_alloc'd result, NULL on error). */
static char *expand(ParseCtx *c, const char *file, uint32_t line, const char *steps_dir, const char *in) {
    KlyStrBuf sb = { 0 };
    for (const char *p = in; *p; p++) {
        if (p[0] == '$' && p[1] == '$') {
            kly_sb_append_char(&sb, '$');
            p++;
            continue;
        }
        if (p[0] == '$' && p[1] == '{') {
            const char *end = strchr(p + 2, '}');
            if (!end) {
                perr(c, file, line, "'${' without a closing '}'");
                kly_sb_free(&sb);
                return NULL;
            }
            char name[128];
            snprintf(name, sizeof name, "%.*s", (int)(end - p - 2), p + 2);
            const char *value = NULL;
            if (!strcmp(name, "STEPS_DIR")) value = steps_dir;
            for (uint32_t i = 0; i < c->var_count && !value; i++)
                if (!strcmp(c->vars[i].name, name)) value = c->vars[i].value;
            if (!value) {
                KlyStrBuf known = { 0 };
                kly_sb_append_c(&known, "STEPS_DIR");
                for (uint32_t i = 0; i < c->var_count; i++) kly_sb_appendf(&known, ", %s", c->vars[i].name);
                perr(c, file, line, "unknown variable ${%s} (known: %s; more with --set NAME=VALUE)", name, kly_sb_cstr(&known));
                kly_sb_free(&known);
                kly_sb_free(&sb);
                return NULL;
            }
            kly_sb_append_c(&sb, value);
            p = end;
            continue;
        }
        kly_sb_append_char(&sb, *p);
    }
    char *out = kly_strdup(kly_sb_cstr(&sb));
    kly_sb_free(&sb);
    return out;
}

/* Splits a line into words: quotes, escapes, comments. Words are
 * kly_alloc'd into out (count in *n). */
static bool tokenize(ParseCtx *c, const char *file, uint32_t line, const char *text, char **out, uint32_t cap, uint32_t *n) {
    *n = 0;
    const char *p = text;
    for (;;) {
        while (*p == ' ' || *p == '\t' || *p == '\r') p++;
        if (!*p || *p == '#') return true;
        if (*n == cap) return perr(c, file, line, "too many arguments (at most %u)", cap - 1);
        KlyStrBuf w = { 0 };
        if (*p == '"') {
            p++;
            for (;;) {
                if (!*p) {
                    kly_sb_free(&w);
                    return perr(c, file, line, "a quote that is never closed");
                }
                if (*p == '"') {
                    p++;
                    break;
                }
                if (*p == '\\' && p[1]) {
                    char e = p[1];
                    kly_sb_append_char(&w, e == 'n' ? '\n' : e == 't' ? '\t' : e);
                    p += 2;
                    continue;
                }
                kly_sb_append_char(&w, *p++);
            }
            if (*p && *p != ' ' && *p != '\t' && *p != '\r') {
                kly_sb_free(&w);
                return perr(c, file, line, "text right after a closing quote (put a space between arguments)");
            }
        } else {
            while (*p && *p != ' ' && *p != '\t' && *p != '\r') kly_sb_append_char(&w, *p++);
        }
        out[(*n)++] = kly_strdup(kly_sb_cstr(&w));
        kly_sb_free(&w);
    }
}

static bool parse_into(ParseCtx *c, const char *text, const char *file, const char *base_dir);

static int find_verb(const char *w) {
    for (int v = 0; v < DRIVE_VERB_COUNT; v++)
        if (!strcmp(verbs[v].name, w)) return v;
    return -1;
}

/* Checks what can be checked before running: arguments' forms. */
static bool check_step(ParseCtx *c, const DriveStep *st) {
    char why[256];
    switch (st->verb) {
    case DRIVE_KEY:
        for (uint32_t i = 0; i < st->argc; i++) {
            KeyCombo k;
            if (!parse_combo(st->argv[i], &k, why, sizeof why)) return perr(c, st->file, st->line, "%s", why);
        }
        break;
    case DRIVE_HOLD: {
        KeyCombo k;
        uint32_t fr;
        double sec;
        if (!parse_combo(st->argv[0], &k, why, sizeof why)) return perr(c, st->file, st->line, "%s", why);
        if (!parse_duration(st->argv[1], &fr, &sec))
            return perr(c, st->file, st->line, "'%s' is not a tick count or a time in seconds like 1.5s (%s)", st->argv[1], verbs[st->verb].usage);
        break;
    }
    case DRIVE_WAIT_TICKS: {
        uint32_t fr;
        double sec;
        if (!parse_duration(st->argv[0], &fr, &sec) || !fr)
            return perr(c, st->file, st->line, "'%s' is not a tick count (%s)", st->argv[0], verbs[st->verb].usage);
        break;
    }
    case DRIVE_LOOK:
        for (uint32_t i = 0; i < 2; i++) {
            float f;
            if (!parse_float(st->argv[i], &f)) return perr(c, st->file, st->line, "'%s' is not a number (%s)", st->argv[i], verbs[st->verb].usage);
        }
        break;
    case DRIVE_DRAG_XY:
        for (uint32_t i = 0; i < 4; i++) {
            float f;
            if (!parse_float(st->argv[i], &f)) return perr(c, st->file, st->line, "'%s' is not a number (%s)", st->argv[i], verbs[st->verb].usage);
        }
        break;
    case DRIVE_SCROLL: {
        float f;
        if (!parse_float(st->argv[1], &f)) return perr(c, st->file, st->line, "'%s' is not a number (%s)", st->argv[1], verbs[st->verb].usage);
        break;
    }
    case DRIVE_WAIT:
    case DRIVE_WAIT_UNTIL:
    case DRIVE_WAIT_GONE:
    case DRIVE_WAIT_BUILD: {
        /* the duration: wait's and wait-build's first argument, the others' second */
        uint32_t at = st->verb == DRIVE_WAIT || st->verb == DRIVE_WAIT_BUILD ? 0u : 1u;
        const char *d = st->argc > at ? st->argv[at] : NULL;
        uint32_t fr;
        double sec;
        if (d && !parse_duration(d, &fr, &sec))
            return perr(c, st->file, st->line, "'%s' is not a frame count or a time in seconds like 2.5s (%s)", d, verbs[st->verb].usage);
        if (d && st->verb == DRIVE_WAIT_BUILD && fr) return perr(c, st->file, st->line, "wait-build takes seconds, like 300s");
        break;
    }
    case DRIVE_MENU:
        if (!strchr(st->argv[0], '/')) return perr(c, st->file, st->line, "a menu path names the menu and the item: \"File/Save\"");
        break;
    case DRIVE_SHOT:
        if (!st->argv[0][0] || strstr(st->argv[0], "..")) return perr(c, st->file, st->line, "a shot's name is a file name inside the output folder");
        break;
    default: break;
    }
    return true;
}

static bool parse_line(ParseCtx *c, const char *file, const char *base_dir, uint32_t line, const char *raw) {
    char *words[DRIVE_MAX_ARGS + 2];
    uint32_t n = 0;
    if (!tokenize(c, file, line, raw, words, DRIVE_MAX_ARGS + 2, &n)) {
        for (uint32_t i = 0; i < n; i++) kly_free(words[i]); /* the words before the error */
        return false;
    }
    if (!n) return true;
    bool ok = true;
    for (uint32_t i = 0; i < n && ok; i++) {
        char *e = expand(c, file, line, base_dir, words[i]);
        if (!e) ok = false;
        else {
            kly_free(words[i]);
            words[i] = e;
        }
    }
    if (ok && !strcmp(words[0], "include")) {
        /* include FILE [NAME=VALUE...]: the values are variables inside FILE only */
        DriveVar params[DRIVE_MAX_ARGS];
        uint32_t np = 0;
        for (uint32_t i = 2; ok && i < n; i++) {
            char *eq = strchr(words[i], '=');
            if (!eq || eq == words[i]) {
                ok = perr(c, file, line, "include's arguments are NAME=VALUE, not '%s': include FILE [NAME=VALUE...]", words[i]);
                break;
            }
            *eq = 0; /* the word becomes the name, the rest the value */
            params[np++] = (DriveVar){ words[i], eq + 1 };
        }
        if (!ok) {
        } else if (n < 2) ok = perr(c, file, line, "include takes a file: include FILE [NAME=VALUE...]");
        else {
            const DriveVar *outer = c->vars;
            uint32_t outer_n = c->var_count;
            DriveVar *scope = NULL;
            if (np) { /* the parameters first: they shadow the outer variables */
                scope = kly_alloc(sizeof *scope * (np + outer_n));
                memcpy(scope, params, sizeof *scope * np);
                if (outer_n) memcpy(scope + np, outer, sizeof *scope * outer_n);
                c->vars = scope;
                c->var_count = np + outer_n;
            }
            char *path = path_resolve(base_dir, words[1]);
            size_t used = strlen(c->include_trail);
            char saved[1024];
            snprintf(saved, sizeof saved, "%s", c->include_trail);
            snprintf(c->include_trail + used, sizeof c->include_trail - used, "\n  included from %s:%u", file, line);
            if (c->depth >= 16) ok = perr(c, file, line, "includes nested more than 16 deep (does a file include itself?)");
            else {
                size_t size = 0;
                char *text = kly_fs_read(path, &size);
                if (!text) {
                    snprintf(c->include_trail, sizeof c->include_trail, "%s", saved);
                    ok = perr(c, file, line, "cannot read %s", path);
                } else {
                    char *dir = dir_of(path);
                    c->depth++;
                    ok = parse_into(c, text, path, dir);
                    c->depth--;
                    kly_free(dir);
                    kly_free(text);
                }
            }
            if (ok) snprintf(c->include_trail, sizeof c->include_trail, "%s", saved);
            kly_free(path);
            c->vars = outer;
            c->var_count = outer_n;
            kly_free(scope);
        }
    } else if (ok) {
        int v = find_verb(words[0]);
        if (v < 0) {
            const char *best = NULL;
            uint32_t bd = UINT32_MAX;
            for (int k = 0; k < DRIVE_VERB_COUNT; k++) {
                uint32_t d = distance(words[0], verbs[k].name);
                if (d < bd) bd = d, best = verbs[k].name;
            }
            if (bd <= 3) ok = perr(c, file, line, "unknown step '%s' (did you mean %s?)", words[0], best);
            else ok = perr(c, file, line, "unknown step '%s'", words[0]);
        } else if (n - 1 < verbs[v].min || n - 1 > verbs[v].max) {
            ok = perr(c, file, line, "%s takes %s%u argument%s, not %u: %s", verbs[v].name,
                      verbs[v].min == verbs[v].max ? "" : verbs[v].min < n - 1 ? "at most " : "at least ",
                      verbs[v].min < n - 1 ? verbs[v].max : verbs[v].min, (verbs[v].min < n - 1 ? verbs[v].max : verbs[v].min) == 1 ? "" : "s",
                      n - 1, verbs[v].usage);
        } else {
            DriveStep st = { .verb = (DriveVerb)v, .line = line, .argc = n - 1 };
            /* the file name: interned in the script */
            const char *fname = NULL;
            kly_vec_foreach(char *, f, &c->s->files) if (!strcmp(*f, file)) fname = *f;
            if (!fname) {
                kly_vec_push(&c->s->files, kly_strdup(file));
                fname = kly_vec_last(&c->s->files);
            }
            st.file = fname;
            for (uint32_t i = 1; i < n; i++) {
                st.argv[i - 1] = words[i];
                words[i] = NULL;
            }
            if (st.verb == DRIVE_START || st.verb == DRIVE_PASTE) { /* relative to the step file */
                char *abs = path_resolve(base_dir, st.argv[0]);
                kly_free(st.argv[0]);
                st.argv[0] = abs;
            }
            const char *t = raw;
            while (*t == ' ' || *t == '\t') t++;
            size_t tl = strlen(t);
            while (tl && (t[tl - 1] == ' ' || t[tl - 1] == '\t' || t[tl - 1] == '\r')) tl--;
            st.text = kly_alloc(tl + 1);
            memcpy(st.text, t, tl);
            st.text[tl] = 0;
            ok = check_step(c, &st);
            kly_vec_push(&c->s->steps, st);
        }
    }
    for (uint32_t i = 0; i < n; i++) kly_free(words[i]);
    return ok;
}

static bool parse_into(ParseCtx *c, const char *text, const char *file, const char *base_dir) {
    uint32_t line = 0;
    const char *p = text;
    while (*p) {
        line++;
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char *row = kly_alloc(len + 1);
        memcpy(row, p, len);
        row[len] = 0;
        bool ok = parse_line(c, file, base_dir, line, row);
        kly_free(row);
        if (!ok) return false;
        p += len;
        if (*p == '\n') p++;
    }
    return true;
}

bool drive_parse_text(DriveScript *s, const char *text, const char *name, const char *base_dir, const DriveVar *vars,
                      uint32_t var_count) {
    ParseCtx c = { .s = s, .vars = vars, .var_count = var_count };
    s->error[0] = 0;
    char *dir = path_absolute(base_dir && base_dir[0] ? base_dir : ".");
    bool ok = parse_into(&c, text, name, dir);
    kly_free(dir);
    return ok;
}

bool drive_parse_file(DriveScript *s, const char *path, const DriveVar *vars, uint32_t var_count) {
    ParseCtx c = { .s = s, .vars = vars, .var_count = var_count };
    s->error[0] = 0;
    char *abs = path_absolute(path);
    size_t size = 0;
    char *text = kly_fs_read(abs, &size);
    bool ok;
    if (!text) ok = perr(&c, path, 0, "cannot read the step file");
    else {
        char *dir = dir_of(abs);
        ok = parse_into(&c, text, path, dir);
        kly_free(dir);
    }
    kly_free(text);
    kly_free(abs);
    return ok;
}

void drive_script_free(DriveScript *s) {
    kly_vec_foreach(DriveStep, st, &s->steps) {
        for (uint32_t i = 0; i < st->argc; i++) kly_free(st->argv[i]);
        kly_free(st->text);
    }
    kly_vec_foreach(char *, f, &s->files) kly_free(*f);
    kly_vec_free(&s->steps);
    kly_vec_free(&s->files);
}

/* ======================================================================
 * Running
 * ====================================================================== */

typedef struct Run {
    const DriveOptions *o;
    FILE *log;
    KlyRhi *rhi;
    KlyEditor *ed;
    bool quit;             /* the editor ended (closed by a step) */
    uint32_t w, h;
    float mx, my;          /* where the mouse is */
    char cfg[1024], projects[1024];
    char why[4096];        /* the failing step's reason */
    KlyStrBuf clipboard;   /* the editor's clipboard (the driver is its host) */
} Run;

/* The clipboard, held by the driver: paste puts text on it, as a person
 * copying it from elsewhere would. */
static void host_set_clipboard(void *user, const char *utf8) {
    Run *r = user;
    kly_sb_clear(&r->clipboard);
    kly_sb_append_c(&r->clipboard, utf8);
}

static char *host_get_clipboard(void *user) {
    Run *r = user;
    if (!r->clipboard.len) return NULL;
    size_t n = r->clipboard.len;
    char *t = kly_alloc(n + 1);
    memcpy(t, kly_sb_cstr(&r->clipboard), n + 1);
    return t;
}

static bool fail(Run *r, const char *fmt, ...) KLY_PRINTF(2, 3);
static bool fail(Run *r, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(r->why, sizeof r->why, fmt, ap);
    va_end(ap);
    return false;
}

static void frames(Run *r, uint32_t n) {
    for (uint32_t i = 0; i < n && r->ed && !r->quit; i++)
        if (!kly_editor_frame(r->ed, 1.0f / 60.0f, r->w, r->h)) r->quit = true;
}

static void settle(Run *r) { frames(r, r->o->settle_frames ? r->o->settle_frames : 3); }

static void feed(Run *r, KlyEvent e) {
    if (r->ed) kly_editor_feed(r->ed, &e);
}

static void move_to(Run *r, float x, float y) {
    KlyEvent e = { .type = KLY_EVENT_MOUSE_MOTION };
    e.motion.x = x;
    e.motion.y = y;
    e.motion.dx = x - r->mx;
    e.motion.dy = y - r->my;
    r->mx = x;
    r->my = y;
    feed(r, e);
}

static void button(Run *r, KlyMouseButton b, bool down, uint8_t clicks) {
    KlyEvent e = { .type = down ? KLY_EVENT_MOUSE_BUTTON_DOWN : KLY_EVENT_MOUSE_BUTTON_UP };
    e.button.button = b;
    e.button.x = r->mx;
    e.button.y = r->my;
    e.button.clicks = clicks;
    feed(r, e);
}

static void wheel(Run *r, float dy) {
    KlyEvent e = { .type = KLY_EVENT_MOUSE_WHEEL };
    e.wheel.y = dy;
    feed(r, e);
}

/* Visible anchors whose names are closest to `want`, for messages. */
static void nearest(Run *r, const char *want, KlyStrBuf *out) {
    enum { N = 8 };
    const char *best[N];
    uint32_t score[N], nb = 0;
    uint32_t count = kly_editor_ui_anchor_count(r->ed);
    for (uint32_t i = 0; i < count; i++) {
        const char *name = kly_editor_ui_anchor_at(r->ed, i, NULL);
        if (!name || !name[0]) continue;
        uint32_t d = distance(want, name);
        if (contains_ci(name, want) || contains_ci(want, name)) d = d / 4;
        bool dup = false;
        for (uint32_t k = 0; k < nb; k++) dup |= !strcmp(best[k], name);
        if (dup) continue;
        uint32_t at = nb < N ? nb : N;
        while (at > 0 && score[at - 1] > d) at--;
        if (at >= N) continue;
        if (nb < N) nb++;
        for (uint32_t k = nb - 1; k > at; k--) best[k] = best[k - 1], score[k] = score[k - 1];
        best[at] = name;
        score[at] = d;
    }
    if (!nb) {
        kly_sb_append_c(out, "\n  (no anchors in this frame)");
        return;
    }
    kly_sb_appendf(out, "\n  closest of the %u anchors in this frame:", count);
    for (uint32_t k = 0; k < nb; k++) kly_sb_appendf(out, "\n    %s", best[k]);
    kly_sb_append_c(out, "\n  (list-anchors [PREFIX] prints them all)");
}

static bool need_editor(Run *r) {
    if (r->quit) return fail(r, "the editor has quit (a step after quit)");
    if (!r->ed) return fail(r, "the editor is not started: begin with start PROJECT_DIR or start-welcome");
    return true;
}

static bool centre_visible(const KlyEditorRect *a, const KlyEditorRect *clip) {
    float cx = a->x + a->w * 0.5f, cy = a->y + a->h * 0.5f;
    return clip->w <= 0 || (cx >= clip->x && cx <= clip->x + clip->w && cy >= clip->y && cy <= clip->y + clip->h);
}

/* An anchor of the current frame, waiting up to find_frames for it. */
static bool find(Run *r, const char *name, KlyEditorRect *out) {
    if (!need_editor(r)) return false;
    uint32_t limit = r->o->find_frames ? r->o->find_frames : 30;
    for (uint32_t i = 0;; i++) {
        if (kly_editor_ui_find(r->ed, name, out)) return true;
        if (i >= limit || r->quit) break;
        frames(r, 1);
    }
    KlyStrBuf sb = { 0 };
    kly_sb_appendf(&sb, "no anchor '%s' in the editor's UI", name);
    nearest(r, name, &sb);
    fail(r, "%s", kly_sb_cstr(&sb));
    kly_sb_free(&sb);
    return false;
}

/* find, and the anchor must be on screen (not scrolled away). */
static bool find_visible(Run *r, const char *name, KlyEditorRect *out) {
    if (!find(r, name, out)) return false;
    KlyEditorRect clip;
    if (kly_editor_ui_clip(r->ed, name, &clip) && !centre_visible(out, &clip))
        return fail(r, "anchor '%s' is scrolled out of view (at %.0f,%.0f; its panel shows %.0f,%.0f to %.0f,%.0f): scroll-to %s first",
                    name, out->x, out->y, clip.x, clip.y, clip.x + clip.w, clip.y + clip.h, name);
    float cx = out->x + out->w * 0.5f, cy = out->y + out->h * 0.5f;
    if (cx < 0 || cy < 0 || cx >= (float)r->w || cy >= (float)r->h)
        return fail(r, "anchor '%s' is outside the window (at %.0f,%.0f)", name, cx, cy);
    return true;
}

static void centre(const KlyEditorRect *a, float *x, float *y) {
    *x = a->x + a->w * 0.5f;
    *y = a->y + a->h * 0.5f;
}

static void click_at(Run *r, float x, float y, KlyMouseButton b) {
    move_to(r, x, y);
    frames(r, 1);
    button(r, b, true, 1);
    frames(r, 1);
    button(r, b, false, 1);
    settle(r);
}

static void drag_xy(Run *r, float x0, float y0, float x1, float y1) {
    move_to(r, x0, y0);
    frames(r, 1);
    button(r, KLY_MOUSE_LEFT, true, 1);
    frames(r, 1);
    for (int i = 1; i <= 6; i++) {
        move_to(r, x0 + (x1 - x0) * (float)i / 6, y0 + (y1 - y0) * (float)i / 6);
        frames(r, 1);
    }
    button(r, KLY_MOUSE_LEFT, false, 1);
    frames(r, 2);
    settle(r);
}

static void press(Run *r, KeyCombo k) {
    KlyEvent e = { .type = KLY_EVENT_KEY_DOWN };
    e.key.key = k.key;
    e.key.mods = k.mods;
    feed(r, e);
    frames(r, 1);
    e.type = KLY_EVENT_KEY_UP;
    e.key.mods = 0;
    feed(r, e);
    frames(r, 1);
}

static bool write_shot(Run *r, const char *name, bool quiet) {
    if (!r->ed || !r->rhi) {
        if (!quiet) fprintf(r->log, "klyto-drive: no GPU: shot %s skipped\n", name);
        return true;
    }
    frames(r, 2);
    if (r->ed && !r->quit) kly_editor_wait_resident(r->ed);
    frames(r, 1);
    if (!r->ed || r->quit) return fail(r, "the editor has quit: no shot");
    uint8_t *px = kly_alloc((size_t)r->w * r->h * 4);
    char path[1400];
    snprintf(path, sizeof path, "%s/%s%s", r->o->out_dir, name, strstr(name, ".png") ? "" : ".png");
    KlyStr d = kly_path_dirname(kly_str(path));
    char dir[1400];
    snprintf(dir, sizeof dir, "%.*s", (int)d.len, d.ptr);
    kly_fs_mkdirs(dir);
    bool ok = kly_editor_render_offscreen(r->ed, px) && kly_editor_write_png(path, px, r->w, r->h);
    kly_free(px);
    if (!ok) return fail(r, "could not write %s", path);
    if (!quiet && r->o->verbose) fprintf(r->log, "  wrote %s\n", path);
    return true;
}

static void editor_end(Run *r) {
    if (r->ed) kly_editor_destroy(r->ed);
    r->ed = NULL;
}

static bool start(Run *r, const char *project) {
    if (r->ed && !r->quit) return fail(r, "the editor is already running (one start per run)");
    editor_end(r);
    r->quit = false;
    KlyEditorDesc d = { .config_dir = r->cfg, .rhi = r->rhi, .projects_dir = r->projects, .no_game_modules = !r->o->game_modules };
    KlyEditorHost host = { .user = r, .set_clipboard = host_set_clipboard, .get_clipboard = host_get_clipboard };
    d.host = &host;
    char exe[1024], ext[1100];
    const char *dirs[1];
    if (kly_editor_self_exe(exe, sizeof exe)) {
        KlyStr dd = kly_path_dirname(kly_str(exe));
        snprintf(ext, sizeof ext, "%.*s/../extensions", (int)dd.len, dd.ptr);
        dirs[0] = ext;
        d.extension_dirs = dirs;
        d.extension_dir_count = 1;
    }
    r->ed = kly_editor_create(&d);
    if (!r->ed) return fail(r, "the editor did not start");
    kly_editor_ui_record_names(r->ed, true);
    r->mx = r->my = -1;
    if (project) {
        if (!kly_fs_is_dir(project)) return fail(r, "no project folder %s", project);
        if (!kly_editor_open_project(r->ed, project)) return fail(r, "the editor could not open %s", project);
        kly_editor_assets_wait(r->ed);
    }
    frames(r, 4);
    return true;
}

/* "  Save" / "\xef\x83\x87  Save...##x" -> "Save" (icon, spaces, id, dots). */
static void menu_text(const char *in, char *out, size_t cap) {
    const unsigned char *u = (const unsigned char *)in;
    if (u[0] == 0xef && u[1] && u[2]) in += 3;
    while (*in == ' ') in++;
    const char *hash = strstr(in, "##");
    size_t n = hash ? (size_t)(hash - in) : strlen(in);
    while (n && (in[n - 1] == ' ' || in[n - 1] == '.')) n--;
    snprintf(out, cap, "%.*s", (int)n, in);
}

typedef KlyVec(char *) NameList;

static void names_now(Run *r, NameList *out) {
    uint32_t n = kly_editor_ui_anchor_count(r->ed);
    for (uint32_t i = 0; i < n; i++) {
        const char *s = kly_editor_ui_anchor_at(r->ed, i, NULL);
        if (s) kly_vec_push(out, kly_strdup(s));
    }
}

static void names_free(NameList *l) {
    kly_vec_foreach(char *, s, l) kly_free(*s);
    kly_vec_free(l);
}

static bool listed(const NameList *l, const char *s) {
    kly_vec_foreach(char *, x, l) if (!strcmp(*x, s)) return true;
    return false;
}

/* The anchor of a menu item: one that appeared since the menu opened
 * (not in before) whose text matches, else any anchor named so. */
static bool menu_item(Run *r, const NameList *before, const char *want, char *out, size_t cap) {
    char w[256];
    menu_text(want, w, sizeof w);
    const char *fallback = NULL;
    uint32_t n = kly_editor_ui_anchor_count(r->ed);
    for (uint32_t i = 0; i < n; i++) {
        const char *s = kly_editor_ui_anchor_at(r->ed, i, NULL);
        if (!s) continue;
        char t[256];
        menu_text(s, t, sizeof t);
        if (!eq_ci(t, w) && strcmp(s, want) != 0) continue;
        if (!listed(before, s)) {
            snprintf(out, cap, "%s", s);
            return true;
        }
        if (!fallback) fallback = s;
    }
    if (fallback) snprintf(out, cap, "%s", fallback);
    return fallback != NULL;
}

static bool do_menu(Run *r, const char *path) {
    char buf[512];
    snprintf(buf, sizeof buf, "%s", path);
    char *parts[16];
    uint32_t np = 0;
    for (char *p = buf; p && np < 16;) {
        char *slash = strchr(p, '/');
        if (slash) *slash = 0;
        parts[np++] = p;
        p = slash ? slash + 1 : NULL;
    }
    KlyEditorRect a;
    if (!find_visible(r, parts[0], &a)) return false;
    NameList before = { 0 };
    names_now(r, &before);
    float x, y;
    centre(&a, &x, &y);
    click_at(r, x, y, KLY_MOUSE_LEFT);
    bool ok = true;
    for (uint32_t i = 1; i < np && ok; i++) {
        char an[512];
        bool found = false;
        for (uint32_t k = 0; k < 10 && !found; k++) {
            found = menu_item(r, &before, parts[i], an, sizeof an);
            if (!found) frames(r, 1);
        }
        if (!found) {
            KlyStrBuf sb = { 0 };
            kly_sb_appendf(&sb, "menu %s: no item '%s' (open menu items:", path, parts[i]);
            uint32_t n = kly_editor_ui_anchor_count(r->ed);
            for (uint32_t k = 0; k < n; k++) {
                const char *s = kly_editor_ui_anchor_at(r->ed, k, NULL);
                if (s && !listed(&before, s)) kly_sb_appendf(&sb, "\n    %s", s);
            }
            kly_sb_append_c(&sb, ")");
            ok = fail(r, "%s", kly_sb_cstr(&sb));
            kly_sb_free(&sb);
            break;
        }
        if (!find_visible(r, an, &a)) {
            ok = false;
            break;
        }
        centre(&a, &x, &y);
        if (i + 1 < np) { /* a submenu opens on hover */
            names_free(&before);
            names_now(r, &before);
            move_to(r, x, y);
            settle(r);
            frames(r, 3);
        } else {
            click_at(r, x, y, KLY_MOUSE_LEFT);
        }
    }
    names_free(&before);
    return ok;
}

static bool scroll_to(Run *r, const char *name) {
    KlyEditorRect a, clip;
    float last_y = -1e9f;
    uint32_t stuck = 0;
    for (int i = 0; i < 400; i++) {
        if (!find(r, name, &a)) return false;
        if (!kly_editor_ui_clip(r->ed, name, &clip)) return true;
        float cy = a.y + a.h * 0.5f, top = clip.y, bottom = clip.y + clip.h;
        float margin = KLY_MIN(a.h, clip.h * 0.25f);
        if (cy - a.h * 0.5f >= top - 0.5f && cy + a.h * 0.5f <= bottom + 0.5f) return true;
        if (cy >= top + margin && cy <= bottom - margin) return true; /* taller than its panel */
        /* as far as the wheel goes, its middle in view: the last row of a
         * list can reach into the panel's bottom padding (clicks land) */
        if (a.y == last_y && stuck >= 2 && cy >= top && cy <= bottom) return true;
        if (a.y == last_y && ++stuck > 8)
            return fail(r, "scroll-to %s: the wheel does not move it (at y %.0f; its panel shows y %.0f to %.0f)", name, cy, top, bottom);
        if (a.y != last_y) stuck = 0;
        last_y = a.y;
        /* the wheel over the panel, in the anchor's column */
        float x = KLY_CLAMP(a.x + a.w * 0.5f, clip.x + 2, clip.x + clip.w - 2);
        move_to(r, x, top + clip.h * 0.5f);
        float dist = cy < top ? top - cy : cy - bottom;
        float notches = KLY_CLAMP(dist / 60.0f, 0.25f, 5.0f);
        wheel(r, cy < top ? notches : -notches);
        frames(r, 2);
    }
    return fail(r, "scroll-to %s: still out of view after 400 wheel steps", name);
}

/* Steps frames until done(r) or the limit (frames, else seconds). */
typedef bool (*DonePred)(Run *r, const char *arg);

static bool wait_for(Run *r, DonePred done, const char *arg, uint32_t limit_frames, double limit_s) {
    uint64_t t0 = kly_time_ns(); // determinism: a real-time limit for waits in seconds (tooling)
    for (uint32_t i = 0;; i++) {
        if (done(r, arg)) return true;
        if (r->quit) return false;
        if (limit_frames && i >= limit_frames) return false;
        if (!limit_frames && (double)(kly_time_ns() - t0) / 1e9 >= limit_s) return false; // determinism: as above
        frames(r, 1);
        if (!limit_frames) kly_thread_sleep_ms(5);
    }
}

static bool has_anchor(Run *r, const char *a) { return kly_editor_ui_find(r->ed, a, NULL); }
static bool lacks_anchor(Run *r, const char *a) { return !kly_editor_ui_find(r->ed, a, NULL); }
static bool builds_idle(Run *r, const char *a) {
    (void)a;
    return !kly_editor_modules_busy(r->ed) && !kly_editor_scripts_pending(r->ed) && !kly_editor_generate_busy(r->ed) &&
           kly_editor_game_build_status(r->ed).state != KLY_EDITOR_GAME_BUILD_RUNNING;
}

static void limit_of(const DriveStep *st, uint32_t idx, uint32_t def_frames, double def_s, uint32_t *fr, double *s) {
    *fr = def_frames;
    *s = def_s;
    if (st->argc > idx) parse_duration(st->argv[idx], fr, s);
}

static void list_anchors(Run *r, const char *prefix) {
    uint32_t n = kly_editor_ui_anchor_count(r->ed), shown = 0;
    FILE *f = stdout;
    for (uint32_t i = 0; i < n; i++) {
        KlyEditorRect a, clip;
        const char *s = kly_editor_ui_anchor_at(r->ed, i, &a);
        if (!s || (prefix && strncmp(s, prefix, strlen(prefix)) != 0)) continue;
        bool vis = !kly_editor_ui_clip(r->ed, s, &clip) || centre_visible(&a, &clip);
        const char *v = kly_editor_ui_value(r->ed, s);
        fprintf(f, "%-48s %5.0f %5.0f %5.0f %4.0f%s", s, a.x, a.y, a.w, a.h, vis ? "" : "  (scrolled out of view)");
        if (v && v[0]) fprintf(f, "  = \"%s\"", v);
        fputc('\n', f);
        shown++;
    }
    fprintf(f, "(%u anchor%s%s%s)\n", shown, shown == 1 ? "" : "s", prefix ? " starting with " : "", prefix ? prefix : "");
    fflush(f);
}

static bool expect_text(Run *r, const char *anchor, const char *want) {
    KlyEditorRect a;
    if (!find(r, anchor, &a)) return false;
    const char *v = kly_editor_ui_value(r->ed, anchor);
    if (v && v[0]) {
        if (strstr(v, want)) return true;
        return fail(r, "anchor '%s' shows \"%s\", without \"%s\"", anchor, v, want);
    }
    if (strstr(anchor, want)) return true; /* a text anchor is named by its text */
    return fail(r, "anchor '%s' shows no text to compare (only fields record values; text anchors are named by their text)", anchor);
}

/* Runs editor frames until the game in Play has done n more ticks (a
 * game runs at its own pace: on a slow machine a second holds fewer). */
static bool game_ticks(Run *r, uint32_t n) {
    if (!r->ed) return fail(r, "the editor isn't running");
    uint64_t start = kly_time_ns(); // determinism: a timeout in real time (tooling)
    /* a game still starting is waited for */
    while (!r->quit && kly_editor_play_state(r->ed) != KLY_PLAY_RUNNING) {
        KlyPlayState ps = kly_editor_play_state(r->ed);
        if (ps == KLY_PLAY_STOPPED || ps == KLY_PLAY_CRASHED || ps == KLY_PLAY_FAILED) return fail(r, "no game is running (start one with F5 first)");
        frames(r, 1);
        kly_thread_sleep_ms(5);
        if ((double)(kly_time_ns() - start) / 1e9 > 300.0) return fail(r, "the game did not start in five minutes"); // determinism: as above
    }
    uint64_t t0 = kly_editor_play_ticks(r->ed);
    start = kly_time_ns(); // determinism: as above
    while (!r->quit && kly_editor_play_ticks(r->ed) < t0 + n) {
        frames(r, 1);
        kly_thread_sleep_ms(2);
        if ((double)(kly_time_ns() - start) / 1e9 > 120.0) // determinism: as above
            return fail(r, "the game did %llu of %u ticks in two minutes", (unsigned long long)(kly_editor_play_ticks(r->ed) - t0), n);
    }
    return true;
}

static bool step_run(Run *r, const DriveStep *st, const char *project_override) {
    KlyEditorRect a, b;
    float x, y, x1, y1;
    switch (st->verb) {
    case DRIVE_START: return start(r, project_override ? project_override : st->argv[0]);
    case DRIVE_START_WELCOME: return start(r, NULL);
    case DRIVE_CLICK:
    case DRIVE_RCLICK:
        if (!find_visible(r, st->argv[0], &a)) return false;
        centre(&a, &x, &y);
        click_at(r, x, y, st->verb == DRIVE_RCLICK ? KLY_MOUSE_RIGHT : KLY_MOUSE_LEFT);
        return true;
    case DRIVE_DCLICK:
        if (!find_visible(r, st->argv[0], &a)) return false;
        centre(&a, &x, &y);
        move_to(r, x, y);
        frames(r, 1);
        for (uint8_t i = 1; i <= 2; i++) {
            button(r, KLY_MOUSE_LEFT, true, i);
            frames(r, 1);
            button(r, KLY_MOUSE_LEFT, false, i);
            frames(r, 1);
        }
        settle(r);
        return true;
    case DRIVE_HOVER:
        if (!find_visible(r, st->argv[0], &a)) return false;
        centre(&a, &x, &y);
        move_to(r, x, y);
        settle(r);
        frames(r, 30); /* tooltips show after a delay */
        return true;
    case DRIVE_TYPE:
        if (!need_editor(r)) return false;
        if (!kly_editor_wants_text_input(r->ed))
            return fail(r, "no text field has the keyboard: click (or dclick, for a number) the field first");
        kly_editor_ui_type(r->ed, st->argv[0]);
        settle(r);
        return true;
    case DRIVE_HOLD: {
        if (!need_editor(r)) return false;
        KeyCombo k;
        char why[256];
        uint32_t fr;
        double sec;
        parse_combo(st->argv[0], &k, why, sizeof why);
        parse_duration(st->argv[1], &fr, &sec);
        KlyEvent e = { .type = KLY_EVENT_KEY_DOWN };
        e.key.key = k.key;
        e.key.mods = k.mods;
        feed(r, e);
        if (fr) {
            if (!game_ticks(r, fr)) return false;
        } else {
            uint64_t t0 = kly_time_ns(); // determinism: a hold in seconds is real time (tooling)
            while (!r->quit && (double)(kly_time_ns() - t0) / 1e9 < sec) { // determinism: as above
                frames(r, 1);
                kly_thread_sleep_ms(5);
            }
        }
        e.type = KLY_EVENT_KEY_UP;
        e.key.mods = 0;
        feed(r, e);
        settle(r);
        return true;
    }
    case DRIVE_WAIT_TICKS: {
        if (!need_editor(r)) return false;
        uint32_t fr;
        double sec;
        parse_duration(st->argv[0], &fr, &sec);
        if (!game_ticks(r, fr)) return false;
        settle(r);
        return true;
    }
    case DRIVE_LOOK: {
        if (!need_editor(r)) return false;
        float d[2];
        parse_float(st->argv[0], &d[0]);
        parse_float(st->argv[1], &d[1]);
        /* in ten steps, the pointer left where it is (a game reads the motion) */
        for (int i = 0; i < 10 && !r->quit; i++) {
            KlyEvent e = { .type = KLY_EVENT_MOUSE_MOTION };
            e.motion.x = r->mx;
            e.motion.y = r->my;
            e.motion.dx = d[0] / 10.0f;
            e.motion.dy = d[1] / 10.0f;
            feed(r, e);
            frames(r, 1);
            kly_thread_sleep_ms(16);
        }
        settle(r);
        return true;
    }
    case DRIVE_PASTE: {
        if (!need_editor(r)) return false;
        if (!kly_editor_wants_text_input(r->ed))
            return fail(r, "no text field has the keyboard: click the field (or the code) first");
        size_t size = 0;
        char *text = kly_fs_read(st->argv[0], &size);
        if (!text) return fail(r, "cannot read %s", st->argv[0]);
        kly_sb_clear(&r->clipboard);
        kly_sb_append(&r->clipboard, (KlyStr){ text, size });
        kly_free(text);
        KeyCombo k;
        char why[256];
        parse_combo("CTRL+V", &k, why, sizeof why);
        press(r, k);
        settle(r);
        return true;
    }
    case DRIVE_KEY:
        if (!need_editor(r)) return false;
        for (uint32_t i = 0; i < st->argc; i++) {
            KeyCombo k;
            char why[256];
            if (!parse_combo(st->argv[i], &k, why, sizeof why)) return fail(r, "%s", why);
            press(r, k);
        }
        settle(r);
        return true;
    case DRIVE_DRAG:
        if (!find_visible(r, st->argv[0], &a) || !find_visible(r, st->argv[1], &b)) return false;
        centre(&a, &x, &y);
        centre(&b, &x1, &y1);
        drag_xy(r, x, y, x1, y1);
        return true;
    case DRIVE_DRAG_XY: {
        if (!need_editor(r)) return false;
        float v[4];
        for (int i = 0; i < 4; i++) parse_float(st->argv[i], &v[i]);
        drag_xy(r, v[0], v[1], v[2], v[3]);
        return true;
    }
    case DRIVE_SCROLL_TO:
        if (!scroll_to(r, st->argv[0])) return false;
        settle(r);
        return true;
    case DRIVE_SCROLL: {
        float notches = 0;
        parse_float(st->argv[1], &notches);
        if (!find_visible(r, st->argv[0], &a)) return false;
        centre(&a, &x, &y);
        move_to(r, x, y);
        frames(r, 1);
        wheel(r, notches);
        settle(r);
        return true;
    }
    case DRIVE_MENU: return need_editor(r) && do_menu(r, st->argv[0]);
    case DRIVE_WAIT: {
        if (!need_editor(r)) return false;
        uint32_t fr;
        double s;
        parse_duration(st->argv[0], &fr, &s);
        if (fr) frames(r, fr);
        else {
            uint64_t t0 = kly_time_ns(); // determinism: a wait in seconds is real time (tooling)
            while (!r->quit && (double)(kly_time_ns() - t0) / 1e9 < s) { // determinism: as above
                frames(r, 1);
                kly_thread_sleep_ms(5);
            }
        }
        return true;
    }
    case DRIVE_WAIT_UNTIL:
    case DRIVE_WAIT_GONE: {
        if (!need_editor(r)) return false;
        uint32_t fr;
        double s;
        limit_of(st, 1, 600, 0, &fr, &s);
        bool until = st->verb == DRIVE_WAIT_UNTIL;
        if (wait_for(r, until ? has_anchor : lacks_anchor, st->argv[0], fr, s)) return true;
        KlyStrBuf sb = { 0 };
        if (fr) kly_sb_appendf(&sb, "after %u frames, ", fr);
        else kly_sb_appendf(&sb, "after %.1f s, ", s);
        kly_sb_appendf(&sb, until ? "still no anchor '%s'" : "anchor '%s' is still there", st->argv[0]);
        if (until && r->ed && !r->quit) nearest(r, st->argv[0], &sb);
        fail(r, "%s", kly_sb_cstr(&sb));
        kly_sb_free(&sb);
        return false;
    }
    case DRIVE_WAIT_BUILD: {
        if (!need_editor(r)) return false;
        uint32_t fr;
        double s;
        limit_of(st, 0, 0, 600, &fr, &s);
        frames(r, 2); /* a save or a new script starts its build in a frame */
        if (!wait_for(r, builds_idle, NULL, fr, s)) return fail(r, "builds still running after %.0f s", s);
        kly_editor_assets_wait(r->ed);
        settle(r);
        return true;
    }
    case DRIVE_SHOT: return need_editor(r) && write_shot(r, st->argv[0], false);
    case DRIVE_EXPECT_ANCHOR: return find(r, st->argv[0], &a);
    case DRIVE_EXPECT_NO_ANCHOR:
        if (!need_editor(r)) return false;
        if (kly_editor_ui_find(r->ed, st->argv[0], NULL)) return fail(r, "anchor '%s' is in the editor's UI", st->argv[0]);
        return true;
    case DRIVE_EXPECT_TEXT: return expect_text(r, st->argv[0], st->argv[1]);
    case DRIVE_EXPECT_MESSAGE: {
        if (!need_editor(r)) return false;
        const char *m = kly_editor_ui_message(r->ed);
        if (strstr(m, st->argv[0])) return true;
        return fail(r, m[0] ? "the editor's message is \"%s\", without \"%s\"" : "the editor shows no message%s (wanted \"%s\")",
                    m[0] ? m : "", st->argv[0]);
    }
    case DRIVE_EXPECT_NO_PROBLEMS: {
        if (!need_editor(r)) return false;
        uint32_t errors = 0, n = kly_editor_problem_count(r->ed, &errors);
        if (!n) return true;
        return fail(r, "the Problems panel lists %u problem%s (%u error%s)", n, n == 1 ? "" : "s", errors, errors == 1 ? "" : "s");
    }
    case DRIVE_EXPECT_SAVED: {
        if (!need_editor(r)) return false;
        frames(r, 10); /* the title is refreshed every few frames */
        const char *t = kly_editor_window_title(r->ed);
        if (!strchr(t, '*')) return true;
        KlyStrBuf names = { 0 };
        kly_editor_unsaved(r->ed, &names);
        fail(r, "unsaved changes (the title reads \"%s\"):\n%s", t, kly_sb_cstr(&names));
        kly_sb_free(&names);
        return false;
    }
    case DRIVE_LIST_ANCHORS:
        if (!need_editor(r)) return false;
        list_anchors(r, st->argc ? st->argv[0] : NULL);
        return true;
    case DRIVE_QUIT: {
        if (!need_editor(r)) return false;
        KlyEvent e = { .type = KLY_EVENT_WINDOW_CLOSE }; /* the window's close button */
        feed(r, e);
        settle(r);
        return true;
    }
    default: return fail(r, "unknown step");
    }
}

static bool run_init(Run *r, const DriveOptions *o) {
    memset(r, 0, sizeof *r);
    r->o = o;
    r->log = o->log ? o->log : stderr;
    r->w = o->width ? o->width : 1600;
    r->h = o->height ? o->height : 900;
    kly_fs_mkdirs(o->out_dir);
    if (o->config_dir) snprintf(r->cfg, sizeof r->cfg, "%s", o->config_dir);
    else {
        snprintf(r->cfg, sizeof r->cfg, "%s/config", o->out_dir);
        kly_fs_remove_tree(r->cfg); /* every run starts from the editor's defaults */
    }
    kly_fs_mkdirs(r->cfg);
    if (o->projects_dir) snprintf(r->projects, sizeof r->projects, "%s", o->projects_dir);
    else snprintf(r->projects, sizeof r->projects, "%s/projects", o->out_dir);
    kly_fs_mkdirs(r->projects);
    if (!o->no_gpu) {
        r->rhi = kly_editor_rhi_create(0, false); /* offscreen: never a window */
        if (!r->rhi) fprintf(r->log, "klyto-drive: no Vulkan device: frames are built without rendering, shots are skipped\n");
    }
    return true;
}

static void run_fini(Run *r) {
    editor_end(r);
    kly_sb_free(&r->clipboard);
    if (r->rhi) kly_editor_rhi_destroy(r->rhi);
    r->rhi = NULL;
}

int drive_run(const DriveScript *s, const DriveOptions *o) {
    Run r;
    run_init(&r, o);
    bool has_start = false;
    kly_vec_foreach(DriveStep, st, &s->steps) has_start |= st->verb == DRIVE_START || st->verb == DRIVE_START_WELCOME;
    int rc = 0;
    if (!has_start && o->project) {
        if (o->verbose) fprintf(r.log, "(start %s)\n", o->project);
        if (!start(&r, o->project)) {
            fprintf(r.log, "klyto-drive: start %s: %s\n", o->project, r.why);
            rc = 1;
        }
    }
    for (uint32_t i = 0; i < s->steps.len && !rc; i++) {
        const DriveStep *st = &s->steps.data[i];
        if (o->verbose) fprintf(r.log, "%s:%u: %s\n", st->file, st->line, st->text);
        r.why[0] = 0;
        if (step_run(&r, st, st->verb == DRIVE_START ? o->project : NULL)) continue;
        fprintf(r.log, "%s:%u: step failed: %s\n  %s\n", st->file, st->line, st->text, r.why);
        if (r.ed && !r.quit) {
            char why[sizeof r.why];
            snprintf(why, sizeof why, "%s", r.why);
            if (r.rhi && write_shot(&r, "failure", true)) fprintf(r.log, "  the editor at that moment: %s/failure.png\n", o->out_dir);
            snprintf(r.why, sizeof r.why, "%s", why);
        }
        rc = 1;
    }
    if (!rc && o->verbose) fprintf(r.log, "klyto-drive: %u step%s passed\n", s->steps.len, s->steps.len == 1 ? "" : "s");
    run_fini(&r);
    return rc;
}

int drive_list_anchors_mode(const DriveOptions *o, const char *prefix) {
    Run r;
    run_init(&r, o);
    int rc = 0;
    if (!start(&r, o->project)) {
        fprintf(r.log, "klyto-drive: %s\n", r.why);
        rc = 1;
    } else {
        frames(&r, 4);
        list_anchors(&r, prefix);
    }
    run_fini(&r);
    return rc;
}
