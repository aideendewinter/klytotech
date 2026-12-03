/* klyto-docs-site: builds the documentation site (klytotech.dev/docs) from
 * docs/manual/ (docs/manual/README.md describes the source format).
 *
 *   klyto-docs-site --repo DIR --out DIR [--version main] [--base /docs]
 *                   [--image-ext png|webp] [--github URL] [--strict]
 *
 * Writes OUT/<version>/: one index.html per page, images/, api.json (the C
 * API from the headers in include/kly/) and search-sections.json (one entry per section
 * and API symbol, loaded into the site's search). A broken link to a page or
 * heading fails the build; with --strict so does a missing screenshot.
 *
 * Self-contained C17 (libc only), so it builds in seconds and never needs
 * the engine or a GPU. */
#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#define MKDIR(p) _mkdir(p)
#else
#include <dirent.h>
#define MKDIR(p) mkdir(p, 0755)
#endif

/* ------------------------------------------------------------------------ */
/* buffers                                                                   */

typedef struct Buf { char *p; size_t n, cap; } Buf;

static void *xrealloc(void *p, size_t n) {
    void *q = realloc(p, n ? n : 1);
    if (!q) { fputs("docs-site: out of memory\n", stderr); exit(2); }
    return q;
}
static void buf_put(Buf *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        size_t c = b->cap ? b->cap * 2 : 256;
        while (c < b->n + n + 1) c *= 2;
        b->p = xrealloc(b->p, c);
        b->cap = c;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}
static void buf_puts(Buf *b, const char *s) { buf_put(b, s, strlen(s)); }
static void buf_putc(Buf *b, char c) { buf_put(b, &c, 1); }
static void buf_printf(Buf *b, const char *fmt, ...) {
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n < sizeof tmp) { buf_put(b, tmp, (size_t)n); return; }
    char *big = xrealloc(NULL, (size_t)n + 1);
    va_start(ap, fmt);
    vsnprintf(big, (size_t)n + 1, fmt, ap);
    va_end(ap);
    buf_put(b, big, (size_t)n);
    free(big);
}
static void buf_esc(Buf *b, const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        switch (s[i]) {
        case '&': buf_puts(b, "&amp;"); break;
        case '<': buf_puts(b, "&lt;"); break;
        case '>': buf_puts(b, "&gt;"); break;
        case '"': buf_puts(b, "&quot;"); break;
        default: buf_putc(b, s[i]);
        }
    }
}
static void buf_escs(Buf *b, const char *s) { buf_esc(b, s, strlen(s)); }
static void buf_json(Buf *b, const char *s, size_t n) {
    buf_putc(b, '"');
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') { buf_putc(b, '\\'); buf_putc(b, (char)c); }
        else if (c == '\n') buf_puts(b, "\\n");
        else if (c == '\t') buf_puts(b, "\\t");
        else if (c < 0x20) buf_printf(b, "\\u%04x", c);
        else buf_putc(b, (char)c);
    }
    buf_putc(b, '"');
}
static void buf_jsons(Buf *b, const char *s) { buf_json(b, s, s ? strlen(s) : 0); }
static char *buf_take(Buf *b) { char *p = b->p ? b->p : strdup(""); b->p = NULL; b->n = b->cap = 0; return p; }
static const char *buf_str(const Buf *b) { return b->p ? b->p : ""; }

static char *xstrndup(const char *s, size_t n) {
    char *p = xrealloc(NULL, n + 1);
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}
static char *xstrdup(const char *s) { return xstrndup(s, strlen(s)); }
static char *fmt(const char *f, ...) {
    Buf b = {0};
    char tmp[2048];
    va_list ap;
    va_start(ap, f);
    vsnprintf(tmp, sizeof tmp, f, ap);
    va_end(ap);
    buf_puts(&b, tmp);
    return buf_take(&b);
}
static bool starts(const char *s, const char *p) { return strncmp(s, p, strlen(p)) == 0; }
static bool ends(const char *s, const char *p) {
    size_t a = strlen(s), b = strlen(p);
    return a >= b && memcmp(s + a - b, p, b) == 0;
}
static const char *skip_ws(const char *s) { while (*s == ' ' || *s == '\t') s++; return s; }
static char *trim_dup(const char *s, size_t n) {
    while (n && isspace((unsigned char)*s)) { s++; n--; }
    while (n && isspace((unsigned char)s[n - 1])) n--;
    return xstrndup(s, n);
}

/* ------------------------------------------------------------------------ */
/* files                                                                     */

static char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    Buf b = {0};
    char tmp[65536];
    size_t n;
    while ((n = fread(tmp, 1, sizeof tmp, f)) > 0) buf_put(&b, tmp, n);
    fclose(f);
    if (len) *len = b.n;
    return buf_take(&b);
}
static bool file_exists(const char *path) { struct stat st; return stat(path, &st) == 0 && !(st.st_mode & S_IFDIR); }
static void mkdirs(const char *path) {
    char *p = xstrdup(path);
    for (char *s = p + 1; *s; s++) {
        if (*s == '/' || *s == '\\') { char c = *s; *s = 0; MKDIR(p); *s = c; }
    }
    MKDIR(p);
    free(p);
}
static bool write_file(const char *path, const char *data, size_t n) {
    char *dir = xstrdup(path);
    char *slash = strrchr(dir, '/');
    if (slash) { *slash = 0; mkdirs(dir); }
    free(dir);
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "docs-site: can't write %s: %s\n", path, strerror(errno)); return false; }
    bool ok = fwrite(data, 1, n, f) == n;
    ok = fclose(f) == 0 && ok;
    return ok;
}
static bool copy_file(const char *from, const char *to) {
    size_t n;
    char *d = read_file(from, &n);
    if (!d) return false;
    bool ok = write_file(to, d, n);
    free(d);
    return ok;
}

typedef struct Names { char **v; int n, cap; } Names;
static void names_add(Names *ns, char *s) {
    if (ns->n == ns->cap) { ns->cap = ns->cap ? ns->cap * 2 : 16; ns->v = xrealloc(ns->v, sizeof(char *) * (size_t)ns->cap); }
    ns->v[ns->n++] = s;
}
static bool names_has(const Names *ns, const char *s) {
    for (int i = 0; i < ns->n; i++) if (strcmp(ns->v[i], s) == 0) return true;
    return false;
}
static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* Files in dir ending in ext, sorted. */
static Names list_dir(const char *dir, const char *ext) {
    Names out = {0};
#ifdef _WIN32
    char *pat = fmt("%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    free(pat);
    if (h != INVALID_HANDLE_VALUE) {
        do { if (ends(fd.cFileName, ext)) names_add(&out, xstrdup(fd.cFileName)); } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
#else
    DIR *d = opendir(dir);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) if (e->d_name[0] != '.' && ends(e->d_name, ext)) names_add(&out, xstrdup(e->d_name));
        closedir(d);
    }
#endif
    if (out.n) qsort(out.v, (size_t)out.n, sizeof(char *), cmp_str);
    return out;
}

/* PNG size from its IHDR. */
static bool png_size(const char *path, unsigned *w, unsigned *h) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    unsigned char hd[24];
    bool ok = fread(hd, 1, 24, f) == 24 && memcmp(hd + 1, "PNG", 3) == 0;
    fclose(f);
    if (!ok) return false;
    *w = (unsigned)hd[16] << 24 | (unsigned)hd[17] << 16 | (unsigned)hd[18] << 8 | hd[19];
    *h = (unsigned)hd[20] << 24 | (unsigned)hd[21] << 16 | (unsigned)hd[22] << 8 | hd[23];
    return true;
}

/* ------------------------------------------------------------------------ */
/* lines                                                                     */

typedef struct Lines { char **v; int n, cap; } Lines;
static void lines_add(Lines *L, char *s) {
    if (L->n == L->cap) { L->cap = L->cap ? L->cap * 2 : 64; L->v = xrealloc(L->v, sizeof(char *) * (size_t)L->cap); }
    L->v[L->n++] = s;
}
static Lines split_lines(const char *text) {
    Lines L = {0};
    const char *s = text;
    while (*s) {
        const char *e = strchr(s, '\n');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        size_t m = n;
        if (m && s[m - 1] == '\r') m--;
        /* tabs to four spaces */
        Buf b = {0};
        for (size_t i = 0; i < m; i++) { if (s[i] == '\t') buf_puts(&b, "    "); else buf_putc(&b, s[i]); }
        lines_add(&L, buf_take(&b));
        s += n;
        if (*s == '\n') s++;
    }
    return L;
}
static bool blank(const char *l) { return *skip_ws(l) == 0; }
static int indent_of(const char *l) { int i = 0; while (l[i] == ' ') i++; return i; }

/* ------------------------------------------------------------------------ */
/* the site model                                                            */

typedef struct Heading { char *id; int level; } Heading;

typedef struct Page {
    char *id;          /* "worlds/portals", "walkthrough/index", "index" */
    char *section;     /* section id, or NULL for the home page */
    char *nav_title;
    char *src_rel;     /* source path relative to the repo */
    char *src;         /* absolute-ish path */
    char *url;         /* "/docs/main/worlds/portals/" */
    char *out;         /* output file */
    char *generated;   /* "api" for the API index */
    char *api_header;  /* for a generated API header page: "rng" */
    bool in_nav;
    /* front matter */
    char *title, *summary, *time, *needs, *platforms;
    char *body;        /* markdown after front matter */
    Heading *heads; int nheads, capheads;
} Page;

typedef struct Section { char *id, *myth, *plain; int first, last; } Section;

typedef struct SearchEntry { char *path, *anchor, *page_title, *heading, *kind; Buf text; } SearchEntry;

typedef struct ApiEntry {
    char *name, *kind, *header, *group, *doc, *sig;
} ApiEntry;

typedef struct ApiHeader { char *name, *title, *doc, *category; int first, count; } ApiHeader;

typedef struct Ctx {
    const char *repo, *out, *version, *base, *ext, *github;
    char *root;        /* out/version */
    char *url_root;    /* /docs/main/ */
    bool strict;
    int errors, warnings;
    Page *pages; int npages, cappages;
    Section *secs; int nsecs;
    Names images_used;
    SearchEntry *search; int nsearch, capsearch;
    ApiEntry *api; int napi, capapi;
    ApiHeader *hdrs; int nhdrs, caphdrs;
    /* while rendering a page */
    Page *cur;
    bool pass2;
    SearchEntry *sec_cur;
    int step_no;
} Ctx;

static void err(Ctx *c, const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    fprintf(stderr, "error: %s: ", c->cur ? c->cur->src_rel : "docs-site");
    vfprintf(stderr, f, ap);
    fputc('\n', stderr);
    va_end(ap);
    c->errors++;
}
static void warn(Ctx *c, const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    fprintf(stderr, "warning: %s: ", c->cur ? c->cur->src_rel : "docs-site");
    vfprintf(stderr, f, ap);
    fputc('\n', stderr);
    va_end(ap);
    c->warnings++;
}

static Page *add_page(Ctx *c) {
    if (c->npages == c->cappages) { c->cappages = c->cappages ? c->cappages * 2 : 64; c->pages = xrealloc(c->pages, sizeof(Page) * (size_t)c->cappages); }
    Page *p = &c->pages[c->npages++];
    memset(p, 0, sizeof *p);
    return p;
}
static Page *find_page(Ctx *c, const char *id) {
    for (int i = 0; i < c->npages; i++) if (strcmp(c->pages[i].id, id) == 0) return &c->pages[i];
    return NULL;
}
static Page *find_page_by_src(Ctx *c, const char *src_rel) {
    for (int i = 0; i < c->npages; i++) if (c->pages[i].src_rel && strcmp(c->pages[i].src_rel, src_rel) == 0) return &c->pages[i];
    return NULL;
}

static char *page_url(Ctx *c, const char *id) {
    if (strcmp(id, "index") == 0) return xstrdup(c->url_root);
    if (ends(id, "/index")) return fmt("%s%.*s/", c->url_root, (int)(strlen(id) - 6), id);
    return fmt("%s%s/", c->url_root, id);
}

/* ------------------------------------------------------------------------ */
/* manual.kdl: a small KDL subset                                            */
/*   name "arg" "arg" key="value" { children }                               */

typedef struct KNode {
    char *name;
    char *args[4]; int nargs;
    char *keys[6], *vals[6]; int nprops;
    struct KNode *child, *next;
} KNode;

static const char *kdl_ws(const char *s) {
    for (;;) {
        while (*s == ' ' || *s == '\t' || *s == '\r') s++;
        if (s[0] == '/' && s[1] == '/') { while (*s && *s != '\n') s++; continue; }
        if (s[0] == '/' && s[1] == '*') { const char *e = strstr(s + 2, "*/"); s = e ? e + 2 : s + strlen(s); continue; }
        return s;
    }
}
static char *kdl_token(const char **ps) {
    const char *s = *ps;
    Buf b = {0};
    if (*s == '"') {
        s++;
        while (*s && *s != '"') {
            if (*s == '\\' && s[1]) { s++; buf_putc(&b, *s == 'n' ? '\n' : *s); s++; }
            else buf_putc(&b, *s++);
        }
        if (*s == '"') s++;
    } else {
        while (*s && !isspace((unsigned char)*s) && *s != '=' && *s != '{' && *s != '}' && *s != ';') buf_putc(&b, *s++);
    }
    *ps = s;
    return buf_take(&b);
}
static KNode *kdl_parse_nodes(const char **ps, int *line) {
    KNode *first = NULL, **tail = &first;
    const char *s = *ps;
    for (;;) {
        s = kdl_ws(s);
        if (*s == '\n' || *s == ';') { if (*s == '\n') (*line)++; s++; continue; }
        if (!*s || *s == '}') break;
        KNode *n = xrealloc(NULL, sizeof *n);
        memset(n, 0, sizeof *n);
        n->name = kdl_token(&s);
        for (;;) {
            s = kdl_ws(s);
            if (!*s || *s == '\n' || *s == ';' || *s == '}') break;
            if (*s == '{') {
                s++;
                n->child = kdl_parse_nodes(&s, line);
                if (*s == '}') s++;
                break;
            }
            char *t = kdl_token(&s);
            if (*s == '=') {
                s++;
                char *v = kdl_token(&s);
                if (n->nprops < 6) { n->keys[n->nprops] = t; n->vals[n->nprops++] = v; }
            } else if (n->nargs < 4) n->args[n->nargs++] = t;
        }
        *tail = n;
        tail = &n->next;
    }
    *ps = s;
    return first;
}
static const char *kprop(const KNode *n, const char *k) {
    for (int i = 0; i < n->nprops; i++) if (strcmp(n->keys[i], k) == 0) return n->vals[i];
    return NULL;
}

/* ------------------------------------------------------------------------ */
/* front matter, headings                                                    */

static void parse_front(Page *p, char *text) {
    p->body = text;
    if (!starts(text, "---")) return;
    char *s = strchr(text, '\n');
    if (!s) return;
    s++;
    for (;;) {
        char *e = strchr(s, '\n');
        if (!e) return;
        size_t n = (size_t)(e - s);
        if (n >= 3 && starts(s, "---")) { p->body = e + 1; return; }
        char *colon = memchr(s, ':', n);
        if (colon) {
            char *k = trim_dup(s, (size_t)(colon - s));
            char *v = trim_dup(colon + 1, (size_t)(e - colon - 1));
            if (strcmp(k, "title") == 0) p->title = v;
            else if (strcmp(k, "summary") == 0) p->summary = v;
            else if (strcmp(k, "time") == 0) p->time = v;
            else if (strcmp(k, "needs") == 0) p->needs = v;
            else if (strcmp(k, "platforms") == 0) p->platforms = v;
            else free(v);
            free(k);
        }
        s = e + 1;
    }
}

static char *slugify(const char *s, size_t n) {
    Buf b = {0};
    bool dash = false;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (isalnum(ch) || ch == '_') {
            if (dash && b.n) buf_putc(&b, '-');
            dash = false;
            buf_putc(&b, (char)tolower(ch));
        } else if (ch == ' ' || ch == '-' || ch == '.' || ch == '/') dash = true;
        else if (ch >= 0x80) { if (dash && b.n) buf_putc(&b, '-'); dash = false; buf_putc(&b, (char)ch); }
    }
    if (!b.n) buf_puts(&b, "section");
    return buf_take(&b);
}

static bool page_has_anchor(const Page *p, const char *id) {
    for (int i = 0; i < p->nheads; i++) if (strcmp(p->heads[i].id, id) == 0) return true;
    return false;
}
static char *page_add_heading(Page *p, char *id, int level) {
    if (page_has_anchor(p, id)) {
        for (int k = 2;; k++) {
            char *alt = fmt("%s-%d", id, k);
            if (!page_has_anchor(p, alt)) { free(id); id = alt; break; }
            free(alt);
        }
    }
    if (p->nheads == p->capheads) { p->capheads = p->capheads ? p->capheads * 2 : 16; p->heads = xrealloc(p->heads, sizeof(Heading) * (size_t)p->capheads); }
    p->heads[p->nheads].id = id;
    p->heads[p->nheads].level = level;
    p->nheads++;
    return id;
}

/* ------------------------------------------------------------------------ */
/* search entries                                                            */

static void search_begin(Ctx *c, const char *anchor, const char *heading) {
    if (!c->pass2) return;
    if (c->nsearch == c->capsearch) { c->capsearch = c->capsearch ? c->capsearch * 2 : 256; c->search = xrealloc(c->search, sizeof(SearchEntry) * (size_t)c->capsearch); }
    SearchEntry *e = &c->search[c->nsearch++];
    memset(e, 0, sizeof *e);
    Page *p = c->cur;
    e->path = xstrdup(p->url);
    e->anchor = xstrdup(anchor ? anchor : "");
    e->page_title = xstrdup(p->title ? p->title : p->nav_title);
    e->heading = xstrdup(heading ? heading : "");
    const char *sec = p->section ? p->section : "";
    e->kind = xstrdup(strcmp(sec, "reference") == 0 ? "reference"
                    : strcmp(sec, "contrib") == 0 ? "doc"
                    : strcmp(sec, "") == 0 ? "doc" : "guide");
    c->sec_cur = e;
}
static void search_text(Ctx *c, const char *s, size_t n) {
    if (!c->pass2 || !c->sec_cur) return;
    Buf *t = &c->sec_cur->text;
    if (t->n > 6000) return;
    for (size_t i = 0; i < n; i++) {
        char ch = s[i] == '\n' ? ' ' : s[i];
        if (ch == ' ' && t->n && t->p[t->n - 1] == ' ') continue;
        buf_putc(t, ch);
    }
}

 /* a block ends: the next text starts after a space */
static void search_sep(Ctx *c) {
    if (!c->pass2 || !c->sec_cur) return;
    Buf *t = &c->sec_cur->text;
    if (t->n && t->p[t->n - 1] != ' ') buf_putc(t, ' ');
}

/* ------------------------------------------------------------------------ */
/* syntax highlighting                                                       */

static bool in_list(const char *w, size_t n, const char *const *list) {
    for (; *list; list++) if (strlen(*list) == n && memcmp(*list, w, n) == 0) return true;
    return false;
}
static const char *const c_kw[] = { "if", "else", "for", "while", "do", "switch", "case", "default", "break", "continue", "return",
    "goto", "sizeof", "typedef", "struct", "union", "enum", "static", "const", "extern", "inline", "volatile", "register",
    "restrict", "_Static_assert", "static_assert", "true", "false", "NULL", "alignof", "_Alignof", NULL };
static const char *const c_ty[] = { "void", "char", "short", "int", "long", "float", "double", "signed", "unsigned", "bool",
    "_Bool", "size_t", NULL };
static const char *const zig_kw[] = { "const", "var", "fn", "pub", "return", "if", "else", "for", "while", "switch", "try",
    "catch", "orelse", "struct", "enum", "union", "comptime", "inline", "defer", "errdefer", "break", "continue", "null",
    "undefined", "true", "false", "and", "or", "test", NULL };
static const char *const ps_kw[] = { "if", "else", "foreach", "function", "param", "return", "in", NULL };

static void tok(Buf *o, const char *cls, const char *s, size_t n) {
    if (cls) buf_printf(o, "<span class=\"tok-%s\">", cls);
    buf_esc(o, s, n);
    if (cls) buf_puts(o, "</span>");
}

static void highlight(Buf *o, const char *lang, const char *s, size_t n) {
    bool is_c = strcmp(lang, "c") == 0 || strcmp(lang, "h") == 0;
    bool is_zig = strcmp(lang, "zig") == 0;
    bool is_kdl = strcmp(lang, "kdl") == 0;
    bool is_sh = strcmp(lang, "sh") == 0 || strcmp(lang, "bash") == 0 || strcmp(lang, "shell") == 0;
    bool is_ps = strcmp(lang, "powershell") == 0 || strcmp(lang, "ps1") == 0;
    if (!(is_c || is_zig || is_kdl || is_sh || is_ps)) { buf_esc(o, s, n); return; }
    bool slash_comments = is_c || is_zig || is_kdl;
    bool hash_comments = is_sh || is_ps;
    size_t i = 0;
    bool line_start = true;
    bool kdl_node_next = true; /* KDL: the next identifier on the line is a node name */
    while (i < n) {
        char ch = s[i];
        if (ch == '\n') { buf_putc(o, '\n'); i++; line_start = true; kdl_node_next = true; continue; }
        if (ch == ' ' || ch == '\t') { buf_putc(o, ch); i++; continue; }
        if (slash_comments && ch == '/' && i + 1 < n && s[i + 1] == '/') {
            size_t e = i; while (e < n && s[e] != '\n') e++;
            tok(o, "c", s + i, e - i); i = e; continue;
        }
        if ((is_c || is_kdl) && ch == '/' && i + 1 < n && s[i + 1] == '*') {
            size_t e = i + 2; while (e + 1 < n && !(s[e] == '*' && s[e + 1] == '/')) e++;
            e = e + 2 <= n ? e + 2 : n;
            tok(o, "c", s + i, e - i); i = e; continue;
        }
        if (hash_comments && ch == '#' && (i == 0 || isspace((unsigned char)s[i - 1]))) {
            size_t e = i; while (e < n && s[e] != '\n') e++;
            tok(o, "c", s + i, e - i); i = e; continue;
        }
        if (is_c && ch == '#' && line_start) {
            size_t e = i + 1; while (e < n && isalpha((unsigned char)s[e])) e++;
            tok(o, "m", s + i, e - i); i = e; line_start = false; continue;
        }
        line_start = false;
        if (ch == '"' || (ch == '\'' && (is_c || is_sh || is_ps))) {
            size_t e = i + 1;
            while (e < n && s[e] != ch && s[e] != '\n') { if (s[e] == '\\' && ch == '"') e++; e++; }
            if (e < n && s[e] == ch) e++;
            tok(o, "s", s + i, e - i); i = e; kdl_node_next = false; continue;
        }
        if (isdigit((unsigned char)ch) || (ch == '-' && i + 1 < n && isdigit((unsigned char)s[i + 1]) && (is_kdl || is_c) && (i == 0 || !isalnum((unsigned char)s[i - 1])))) {
            size_t e = i + 1;
            while (e < n && (isalnum((unsigned char)s[e]) || s[e] == '.' || s[e] == '_')) e++;
            if (i > 0 && (isalpha((unsigned char)s[i - 1]) || s[i - 1] == '_')) { buf_esc(o, s + i, e - i); i = e; continue; }
            tok(o, "p", s + i, e - i); i = e; continue;
        }
        if (isalpha((unsigned char)ch) || ch == '_' || ((is_sh || is_ps) && ch == '$') || (is_kdl && ch == '#')) {
            size_t e = i + 1;
            while (e < n && (isalnum((unsigned char)s[e]) || s[e] == '_' || ((is_kdl || is_sh) && s[e] == '-') || (is_kdl && (s[e] == '.' || s[e] == '+')))) e++;
            const char *w = s + i;
            size_t wn = e - i;
            const char *cls = NULL;
            if (is_c) {
                if (in_list(w, wn, c_kw)) cls = "k";
                else if (in_list(w, wn, c_ty) || (wn > 2 && w[wn - 2] == '_' && w[wn - 1] == 't') ||
                         (wn > 3 && w[0] == 'K' && w[1] == 'l' && w[2] == 'y' && isupper((unsigned char)w[3]))) cls = "t";
                else {
                    bool caps = wn > 1;
                    for (size_t k = 0; k < wn; k++) if (islower((unsigned char)w[k])) { caps = false; break; }
                    if (caps) cls = "n";
                }
            } else if (is_zig) {
                if (in_list(w, wn, zig_kw)) cls = "k";
                else if (w[0] == '@' || isupper((unsigned char)w[0])) cls = "t";
            } else if (is_kdl) {
                if (w[0] == '#') cls = "k";
                else if (e < n && s[e] == '=') cls = "p";
                else if (kdl_node_next) cls = "n";
                kdl_node_next = false;
            } else if (is_sh || is_ps) {
                if (w[0] == '$') cls = "t";
                else if (is_ps && in_list(w, wn, ps_kw)) cls = "k";
            }
            tok(o, cls, w, wn);
            i = e;
            continue;
        }
        if ((is_sh || is_ps) && ch == '-' && (i == 0 || s[i - 1] == ' ') && i + 1 < n && (s[i + 1] == '-' || isalpha((unsigned char)s[i + 1]))) {
            size_t e = i + 1; while (e < n && (isalnum((unsigned char)s[e]) || s[e] == '-' || s[e] == '_')) e++;
            tok(o, "p", s + i, e - i); i = e; continue;
        }
        if (is_kdl && (ch == '{' || ch == '}' || ch == ';')) kdl_node_next = true;
        buf_esc(o, s + i, 1);
        i++;
    }
}

static const char *lang_label(const char *lang) {
    if (!*lang || strcmp(lang, "text") == 0) return "";
    if (strcmp(lang, "c") == 0 || strcmp(lang, "h") == 0) return "C";
    if (strcmp(lang, "powershell") == 0 || strcmp(lang, "ps1") == 0) return "PowerShell";
    if (strcmp(lang, "kdl") == 0) return "KDL";
    if (strcmp(lang, "zig") == 0) return "Zig";
    if (strcmp(lang, "sh") == 0 || strcmp(lang, "bash") == 0 || strcmp(lang, "shell") == 0) return "sh";
    return lang;
}

static void code_block(Ctx *c, Buf *o, const char *lang, const char *text, size_t n) {
    const char *label = lang_label(lang);
    buf_puts(o, "<div class=\"code-block\">");
    if (*label) { buf_puts(o, "<span class=\"lang\">"); buf_escs(o, label); buf_puts(o, "</span>"); }
    buf_puts(o, "<button class=\"copy\" type=\"button\" aria-label=\"Copy code\" hidden>Copy</button>");
    buf_puts(o, "<pre><code>");
    highlight(o, lang, text, n);
    buf_puts(o, "</code></pre></div>\n");
    search_sep(c);
    search_text(c, text, n < 400 ? n : 400);
    search_sep(c);
}

/* ------------------------------------------------------------------------ */
/* links                                                                     */

static char *dirname_of(const char *path) {
    const char *s = strrchr(path, '/');
    return s ? xstrndup(path, (size_t)(s - path)) : xstrdup("");
}
/* Normalises "a/b/../c" to "a/c". */
static char *norm_path(const char *p) {
    Names parts = {0};
    const char *s = p;
    while (*s) {
        const char *e = strchr(s, '/');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        if (n == 0 || (n == 1 && s[0] == '.')) {}
        else if (n == 2 && s[0] == '.' && s[1] == '.') { if (parts.n) free(parts.v[--parts.n]); }
        else names_add(&parts, xstrndup(s, n));
        s += n;
        if (*s == '/') s++;
    }
    Buf b = {0};
    for (int i = 0; i < parts.n; i++) { if (i) buf_putc(&b, '/'); buf_puts(&b, parts.v[i]); free(parts.v[i]); }
    free(parts.v);
    return buf_take(&b);
}

static void resolve_link(Ctx *c, Buf *o, const char *href) {
    Page *p = c->cur;
    if (starts(href, "http://") || starts(href, "https://") || starts(href, "mailto:") || href[0] == '/') { buf_escs(o, href); return; }
    const char *hash = strchr(href, '#');
    char *target = hash ? xstrndup(href, (size_t)(hash - href)) : xstrdup(href);
    const char *anchor = hash ? hash + 1 : NULL;
    Page *tp = NULL;
    if (!*target) tp = p;
    else if (ends(target, ".md") || strchr(target, '.') || starts(target, "../")) {
        /* a repository path, relative to the source file */
        char *dir = dirname_of(p->src_rel);
        char *joined = *dir ? fmt("%s/%s", dir, target) : xstrdup(target);
        char *rel = norm_path(joined);
        tp = find_page_by_src(c, rel);
        if (!tp) {
            Buf u = {0};
            buf_printf(&u, "%s/%s/%s", c->github, ends(rel, "/") || !strchr(rel, '.') ? "tree/main" : "blob/main", rel);
            if (anchor) buf_printf(&u, "#%s", anchor);
            buf_escs(o, buf_str(&u));
            free(u.p);
        }
        free(dir); free(joined); free(rel);
        if (!tp) { free(target); return; }
    } else {
        tp = find_page(c, target);
        if (!tp) { char *alt = fmt("%s/index", target); tp = find_page(c, alt); free(alt); }
        if (!tp && c->pass2) err(c, "link to a page that doesn't exist: %s", href);
    }
    if (tp) {
        if (tp != p || !anchor) buf_escs(o, tp->url);
        if (anchor) {
            if (c->pass2 && !page_has_anchor(tp, anchor) && !tp->generated && !tp->api_header)
                err(c, "link to a heading that doesn't exist: %s (page %s)", href, tp->id);
            buf_putc(o, '#');
            buf_escs(o, anchor);
        }
    } else buf_escs(o, href);
    free(target);
}

/* ------------------------------------------------------------------------ */
/* inline markdown                                                           */

static void inline_md(Ctx *c, Buf *o, const char *s, size_t n);

static size_t find_close(const char *s, size_t n, size_t from, const char *mark) {
    size_t ml = strlen(mark);
    for (size_t i = from; i + ml <= n; i++) {
        if (s[i] == '`') { size_t e = i + 1; while (e < n && s[e] != '`') e++; i = e; continue; }
        if (memcmp(s + i, mark, ml) == 0) return i;
    }
    return (size_t)-1;
}

static void inline_md(Ctx *c, Buf *o, const char *s, size_t n) {
    size_t i = 0;
    while (i < n) {
        char ch = s[i];
        if (ch == '\\' && i + 1 < n && ispunct((unsigned char)s[i + 1])) { buf_esc(o, s + i + 1, 1); i += 2; continue; }
        if (ch == '`') {
            size_t run = 0; while (i + run < n && s[i + run] == '`') run++;
            size_t e = i + run;
            while (e < n) {
                if (s[e] == '`') { size_t r = 0; while (e + r < n && s[e + r] == '`') r++; if (r == run) break; e += r; } else e++;
            }
            if (e < n) {
                size_t a = i + run, b = e;
                if (b > a + 1 && s[a] == ' ' && s[b - 1] == ' ') { a++; b--; }
                buf_puts(o, "<code>"); buf_esc(o, s + a, b - a); buf_puts(o, "</code>");
                search_text(c, s + a, b - a);
                i = e + run; continue;
            }
        }
        if (ch == '*' && i + 1 < n && s[i + 1] == '*') {
            size_t e = find_close(s, n, i + 2, "**");
            if (e != (size_t)-1 && e > i + 2) {
                buf_puts(o, "<strong>"); inline_md(c, o, s + i + 2, e - i - 2); buf_puts(o, "</strong>");
                i = e + 2; continue;
            }
        }
        if ((ch == '*' || ch == '_') && i + 1 < n && !isspace((unsigned char)s[i + 1]) &&
            (ch == '*' || i == 0 || !isalnum((unsigned char)s[i - 1]))) {
            char mk[2] = { ch, 0 };
            size_t e = find_close(s, n, i + 1, mk);
            while (e != (size_t)-1 && ch == '_' && e + 1 < n && isalnum((unsigned char)s[e + 1])) e = find_close(s, n, e + 1, mk);
            if (e != (size_t)-1 && e > i + 1 && !isspace((unsigned char)s[e - 1]) && !(ch == '*' && e + 1 < n && s[e + 1] == '*')) {
                buf_puts(o, "<em>"); inline_md(c, o, s + i + 1, e - i - 1); buf_puts(o, "</em>");
                i = e + 1; continue;
            }
        }
        bool img = ch == '!' && i + 1 < n && s[i + 1] == '[';
        if (ch == '[' || img) {
            size_t lb = img ? i + 1 : i;
            int depth = 0;
            size_t e = lb;
            for (; e < n; e++) {
                if (s[e] == '`') { while (++e < n && s[e] != '`') {} continue; }
                if (s[e] == '[') depth++;
                else if (s[e] == ']' && --depth == 0) break;
            }
            if (e < n && e + 1 < n && s[e + 1] == '(') {
                size_t pe = e + 2;
                int pd = 1;
                for (; pe < n; pe++) { if (s[pe] == '(') pd++; else if (s[pe] == ')' && --pd == 0) break; }
                if (pe < n) {
                    char *href = trim_dup(s + e + 2, pe - e - 2);
                    char *sp = strchr(href, ' '); /* drop a "title" */
                    if (sp) *sp = 0;
                    if (img) {
                        /* only in imported docs: an image in the repository */
                        char *dir = dirname_of(c->cur->src_rel);
                        char *rel0 = fmt("%s/%s", dir, href);
                        char *rel = norm_path(rel0);
                        const char *base = strrchr(rel, '/');
                        base = base ? base + 1 : rel;
                        char *name = xstrndup(base, strcspn(base, "."));
                        if (!names_has(&c->images_used, name)) names_add(&c->images_used, xstrdup(name));
                        buf_printf(o, "<img src=\"%simages/%s.%s\" alt=\"", c->url_root, name, c->ext);
                        buf_esc(o, s + lb + 1, e - lb - 1);
                        buf_puts(o, "\" loading=\"lazy\">");
                        free(dir); free(rel0); free(rel); free(name);
                    } else {
                        buf_puts(o, "<a href=\"");
                        resolve_link(c, o, href);
                        buf_puts(o, "\">");
                        inline_md(c, o, s + lb + 1, e - lb - 1);
                        buf_puts(o, "</a>");
                    }
                    free(href);
                    i = pe + 1; continue;
                }
            }
        }
        if (ch == '<' && i + 4 < n && memcmp(s + i, "<br>", 4) == 0) { buf_puts(o, "<br>"); i += 4; continue; }
        if (ch == '&' && i + 1 < n && (isalpha((unsigned char)s[i + 1]) || s[i + 1] == '#')) {
            size_t e = i + 1; while (e < n && e < i + 10 && isalnum((unsigned char)s[e])) e++;
            if (e < n && s[e] == ';') { buf_put(o, s + i, e - i + 1); i = e + 1; continue; }
        }
        buf_esc(o, s + i, 1);
        search_text(c, s + i, 1);
        i++;
    }
}

/* ------------------------------------------------------------------------ */
/* blocks                                                                    */

static void blocks(Ctx *c, Buf *o, char **L, int n, bool tight);

static bool is_fence(const char *l) { const char *s = skip_ws(l); return indent_of(l) < 4 && (starts(s, "```") || starts(s, "~~~")); }
static int heading_level(const char *l) {
    int k = 0;
    while (l[k] == '#') k++;
    return (k >= 1 && k <= 6 && (l[k] == ' ' || l[k] == 0)) ? k : 0;
}
static bool is_dir_open(const char *l) { return starts(l, ":::") && isalpha((unsigned char)l[3]); }
static bool is_dir_close(const char *l) { return starts(l, ":::") && blank(l + 3); }
static int list_marker(const char *l, bool *ordered, int *start) {
    int ind = indent_of(l);
    const char *s = l + ind;
    if ((s[0] == '-' || s[0] == '*' || s[0] == '+') && (s[1] == ' ' || s[1] == 0)) {
        if (s[0] == '*' && s[1] == ' ' && s[2] == '*') return 0;
        *ordered = false;
        int w = 2; while (s[w] == ' ' && w < 5) w++;
        return ind + w;
    }
    int d = 0;
    while (isdigit((unsigned char)s[d]) && d < 9) d++;
    if (d && (s[d] == '.' || s[d] == ')') && (s[d + 1] == ' ' || s[d + 1] == 0)) {
        *ordered = true;
        if (start) *start = atoi(s);
        int w = d + 2; while (s[w] == ' ' && w < d + 5) w++;
        return ind + w;
    }
    return 0;
}
static bool is_table_sep(const char *l) {
    const char *s = skip_ws(l);
    if (*s != '|' && *s != ':' && *s != '-') return false;
    bool dash = false;
    for (; *s; s++) {
        if (*s == '-') dash = true;
        else if (*s != '|' && *s != ':' && *s != ' ') return false;
    }
    return dash;
}
static bool is_hr(const char *l) {
    const char *s = skip_ws(l);
    char m = *s;
    if (m != '-' && m != '*' && m != '_') return false;
    int k = 0;
    for (; *s; s++) { if (*s == m) k++; else if (*s != ' ') return false; }
    return k >= 3;
}
static bool block_start(char **L, int i, int n) {
    const char *l = L[i];
    bool o;
    return is_fence(l) || heading_level(l) || is_dir_open(l) || is_dir_close(l) || list_marker(l, &o, NULL) ||
           starts(skip_ws(l), ">") || (starts(skip_ws(l), "|") && i + 1 < n && is_table_sep(L[i + 1])) || is_hr(l) ||
           starts(skip_ws(l), "<!--");
}

static void heading(Ctx *c, Buf *o, int level, const char *text) {
    /* explicit id: "Heading {#id}" */
    const char *brace = strstr(text, " {#");
    char *id;
    size_t tn = strlen(text);
    while (tn && (text[tn - 1] == ' ' || text[tn - 1] == '#')) tn--;
    if (brace && ends(text, "}")) {
        id = xstrndup(brace + 3, strlen(brace + 3) - 1);
        tn = (size_t)(brace - text);
    } else {
        Buf plain = {0};
        /* slug from the text without markup */
        for (size_t i = 0; i < tn; i++) if (text[i] != '`' && text[i] != '*') buf_putc(&plain, text[i]);
        id = slugify(buf_str(&plain), plain.n);
        free(plain.p);
    }
    if (!c->pass2) id = page_add_heading(c->cur, id, level);
    else {
        /* pass 2 reuses pass 1's ids, in order */
        static int next_idx;
        static Page *for_page;
        if (for_page != c->cur) { for_page = c->cur; next_idx = 0; }
        free(id);
        id = next_idx < c->cur->nheads ? c->cur->heads[next_idx].id : "x";
        next_idx++;
    }
    int hl = level < 2 ? 2 : level; /* the page title is the only h1 */
    Buf inner = {0};
    SearchEntry *keep = c->sec_cur;
    c->sec_cur = NULL;
    inline_md(c, &inner, text, tn);
    c->sec_cur = keep;
    buf_printf(o, "<h%d id=\"%s\">%s<a class=\"anchor\" href=\"#%s\" aria-label=\"Link to this section\">#</a></h%d>\n", hl, id,
               buf_str(&inner), id, hl);
    if (level <= 3) {
        /* the search entry's heading: plain text */
        Buf plain = {0};
        for (size_t i = 0; i < tn; i++) if (text[i] != '`' && text[i] != '*') buf_putc(&plain, text[i]);
        search_begin(c, id, buf_str(&plain));
        free(plain.p);
    }
    free(inner.p);
}

static void table(Ctx *c, Buf *o, char **L, int from, int to) {
    char align[32] = {0};
    int ncols = 0;
    {
        const char *s = skip_ws(L[from + 1]);
        if (*s == '|') s++;
        while (*s && ncols < 32) {
            const char *e = strchr(s, '|');
            size_t n = e ? (size_t)(e - s) : strlen(s);
            char *cell = trim_dup(s, n);
            if (*cell) {
                bool l = cell[0] == ':', r = cell[strlen(cell) - 1] == ':';
                align[ncols++] = l && r ? 'c' : r ? 'r' : 'l';
            }
            free(cell);
            if (!e) break;
            s = e + 1;
        }
    }
    buf_puts(o, "<div class=\"table-wrap\"><table>\n");
    for (int r = from; r < to; r++) {
        if (r == from + 1) continue;
        bool head = r == from;
        if (head) buf_puts(o, "<thead>");
        if (r == from + 2) buf_puts(o, "<tbody>");
        buf_puts(o, "<tr>");
        const char *s = skip_ws(L[r]);
        if (*s == '|') s++;
        int col = 0;
        while (*s) {
            /* a cell ends at a | outside backticks */
            const char *e = s;
            bool tick = false;
            while (*e && (tick || *e != '|')) { if (*e == '`') tick = !tick; if (*e == '\\' && e[1]) e++; e++; }
            if (!*e && blank(s)) break;
            char *cell = trim_dup(s, (size_t)(e - s));
            const char *tag = head ? "th" : "td";
            char a = col < ncols ? align[col] : 'l';
            if (a == 'l') buf_printf(o, "<%s>", tag);
            else buf_printf(o, "<%s style=\"text-align:%s\">", tag, a == 'c' ? "center" : "right");
            search_sep(c);
            inline_md(c, o, cell, strlen(cell));
            buf_printf(o, "</%s>", tag);
            free(cell);
            col++;
            if (!*e) break;
            s = e + 1;
        }
        buf_puts(o, "</tr>");
        if (head) buf_puts(o, "</thead>\n");
        else buf_putc(o, '\n');
    }
    if (to - from > 2) buf_puts(o, "</tbody>");
    buf_puts(o, "</table></div>\n");
}

/* Finds the end of a directive starting at line i (the index of its closing
 * ":::"), counting nested directives and skipping fenced code. */
static int dir_end(char **L, int i, int n) {
    int depth = 0;
    bool fence = false;
    for (int k = i; k < n; k++) {
        if (is_fence(L[k])) { fence = !fence; continue; }
        if (fence) continue;
        if (is_dir_open(L[k])) depth++;
        else if (is_dir_close(L[k])) { if (--depth == 0) return k; }
    }
    return n;
}

static bool find_image(Ctx *c, const char *name, char **path) {
    const char *dirs[] = { "docs/manual/images", "docs/images" };
    for (int i = 0; i < 2; i++) {
        char *p = fmt("%s/%s/%s.png", c->repo, dirs[i], name);
        if (file_exists(p)) { *path = p; return true; }
        free(p);
    }
    return false;
}

static void shot_img(Ctx *c, Buf *o, const char *name, const char *alt, bool *found) {
    char *path = NULL;
    *found = find_image(c, name, &path);
    if (!names_has(&c->images_used, name)) names_add(&c->images_used, xstrdup(name));
    if (!*found) {
        if (c->pass2) {
            if (c->strict) err(c, "screenshot not captured yet: %s", name);
            else warn(c, "screenshot not captured yet: %s", name);
        }
        buf_puts(o, "<div class=\"shot-missing\" role=\"img\" aria-label=\"");
        buf_escs(o, alt);
        buf_puts(o, "\"><span>Screenshot to come</span><code>");
        buf_escs(o, name);
        buf_puts(o, "</code><p>");
        buf_escs(o, alt);
        buf_puts(o, "</p></div>");
        return;
    }
    unsigned w = 0, h = 0;
    png_size(path, &w, &h);
    free(path);
    buf_printf(o, "<img src=\"%simages/%s.%s\" width=\"%u\" height=\"%u\" loading=\"lazy\" alt=\"", c->url_root, name, c->ext, w, h);
    buf_escs(o, alt);
    buf_puts(o, "\">");
}

static void directive(Ctx *c, Buf *o, const char *open, char **L, int n) {
    char name[32] = {0};
    const char *s = open + 3;
    int k = 0;
    while ((isalnum((unsigned char)*s) || *s == '-') && k < 31) name[k++] = *s++;
    s = skip_ws(s);
    char *arg = trim_dup(s, strlen(s));

    if (strcmp(name, "steps") == 0) {
        buf_puts(o, "<ol class=\"steps\">\n");
        int i = 0;
        bool open_li = false;
        bool fence = false;
        int body_from = 0;
        for (; i <= n; i++) {
            bool at_end = i == n;
            if (!at_end && is_fence(L[i])) fence = !fence;
            bool is_step = !at_end && !fence && starts(L[i], "### ");
            if (is_step || at_end) {
                if (open_li) {
                    blocks(c, o, L + body_from, i - body_from, false);
                    buf_puts(o, "</li>\n");
                }
                if (at_end) break;
                buf_puts(o, "<li>");
                heading(c, o, 3, L[i] + 4);
                open_li = true;
                body_from = i + 1;
            } else if (!open_li && !blank(L[i]) && !fence) {
                /* text before the first step */
                if (c->pass2) warn(c, ":::steps content before the first ### step is ignored");
            }
        }
        buf_puts(o, "</ol>\n");
    } else if (strcmp(name, "shot") == 0 || strcmp(name, "compare") == 0) {
        const char *alt = "";
        const char *cap = NULL;
        Names extra = {0};
        for (int i = 0; i < n; i++) {
            const char *l = skip_ws(L[i]);
            if (!*l) continue;
            if (starts(l, "caption:")) cap = skip_ws(l + 8);
            else if (!*alt) alt = l;
            else names_add(&extra, xstrdup(l));
        }
        if (!*alt && c->pass2) err(c, ":::%s %s has no alt text", name, arg);
        if (strcmp(name, "shot") == 0) {
            bool found;
            buf_puts(o, "<figure class=\"shot\">");
            shot_img(c, o, arg, alt, &found);
        } else {
            char *b = xstrdup(arg);
            char *sp = strchr(b, ' ');
            const char *after = "";
            if (sp) { *sp = 0; after = skip_ws(sp + 1); }
            else if (c->pass2) err(c, ":::compare needs two shot names");
            bool f1, f2;
            buf_puts(o, "<figure class=\"shot compare-figure\"><shot-compare class=\"compare\">");
            char *alt1 = fmt("Before: %s", alt), *alt2 = fmt("After: %s", alt);
            shot_img(c, o, b, alt1, &f1);
            shot_img(c, o, after, alt2, &f2);
            buf_puts(o, "</shot-compare>");
            free(alt1); free(alt2); free(b);
        }
        if (cap) { search_sep(c); buf_puts(o, "<figcaption>"); inline_md(c, o, cap, strlen(cap)); buf_puts(o, "</figcaption>"); }
        buf_puts(o, "</figure>\n");
        for (int i = 0; i < extra.n; i++) free(extra.v[i]);
        free(extra.v);
    } else if (strcmp(name, "snippet") == 0) {
        char *file = xstrdup(arg);
        char *hash = strchr(file, '#');
        const char *region = NULL;
        if (hash) { *hash = 0; region = hash + 1; }
        char *path = fmt("%s/docs/manual/%s", c->repo, file);
        char *text = read_file(path, NULL);
        if (!text) {
            if (c->pass2) err(c, "snippet file not found: %s", file);
        } else {
            Lines sl = split_lines(text);
            Buf code = {0};
            bool on = region == NULL;
            bool found = region == NULL;
            char *open_m = region ? fmt("// [%s]", region) : NULL;
            char *close_m = region ? fmt("// [/%s]", region) : NULL;
            /* common indentation of the region, removed */
            for (int i = 0; i < sl.n; i++) {
                const char *l = skip_ws(sl.v[i]);
                if (region && starts(l, open_m) && blank(l + strlen(open_m))) { on = true; found = true; continue; }
                if (region && starts(l, close_m)) { on = false; continue; }
                if (starts(l, "// [")) continue; /* other regions' markers */
                if (on) { buf_puts(&code, sl.v[i]); buf_putc(&code, '\n'); }
            }
            while (code.n && code.p[code.n - 1] == '\n') code.p[--code.n] = 0;
            if (!found && c->pass2) err(c, "snippet region not found: %s#%s", file, region);
            code_block(c, o, "c", buf_str(&code), code.n);
            free(code.p); free(open_m); free(close_m);
            for (int i = 0; i < sl.n; i++) free(sl.v[i]);
            free(sl.v);
            free(text);
        }
        free(path); free(file);
    } else if (strcmp(name, "note") == 0 || strcmp(name, "warn") == 0 || strcmp(name, "tip") == 0) {
        buf_printf(o, "<div class=\"callout%s\">", strcmp(name, "warn") == 0 ? " warn" : "");
        blocks(c, o, L, n, false);
        buf_puts(o, "</div>\n");
    } else {
        if (c->pass2) err(c, "unknown directive :::%s", name);
        blocks(c, o, L, n, false);
    }
    free(arg);
}

static void paragraph(Ctx *c, Buf *o, char **L, int from, int to, bool tight) {
    Buf t = {0};
    for (int i = from; i < to; i++) {
        if (i > from) buf_putc(&t, '\n');
        const char *l = skip_ws(L[i]);
        size_t n = strlen(l);
        /* a hard break: two trailing spaces */
        bool br = n >= 2 && l[n - 1] == ' ' && l[n - 2] == ' ';
        while (n && l[n - 1] == ' ') n--;
        buf_put(&t, l, n);
        if (br && i + 1 < to) buf_puts(&t, "<br>");
    }
    if (!tight) buf_puts(o, "<p>");
    search_sep(c);
    inline_md(c, o, buf_str(&t), t.n);
    if (!tight) buf_puts(o, "</p>\n");
    free(t.p);
}

static void list(Ctx *c, Buf *o, char **L, int from, int to, bool ordered, int start) {
    /* items: [from, to) holds the whole list; each item starts at a marker
     * with the list's indentation */
    int base = indent_of(L[from]);
    bool loose = false;
    for (int i = from; i < to - 1; i++) if (blank(L[i]) && !blank(L[i + 1])) { loose = true; break; }
    if (ordered && start != 1) buf_printf(o, "<ol start=\"%d\">\n", start);
    else buf_puts(o, ordered ? "<ol>\n" : "<ul>\n");
    int i = from;
    while (i < to) {
        bool o2; int st;
        int cw = list_marker(L[i], &o2, &st);
        int e = i + 1;
        while (e < to) {
            bool o3;
            if (!blank(L[e]) && indent_of(L[e]) <= base + 1 && list_marker(L[e], &o3, NULL)) break;
            e++;
        }
        /* item lines, dedented */
        int m = e - i;
        char **IL = xrealloc(NULL, sizeof(char *) * (size_t)m);
        IL[0] = xstrdup(L[i] + cw);
        for (int k = 1; k < m; k++) {
            const char *l = L[i + k];
            int ind = indent_of(l);
            IL[k] = xstrdup(l + (ind < cw ? ind : cw));
        }
        while (m > 1 && blank(IL[m - 1])) { free(IL[m - 1]); m--; }
        buf_puts(o, "<li>");
        blocks(c, o, IL, m, !loose);
        buf_puts(o, "</li>\n");
        for (int k = 0; k < m; k++) free(IL[k]);
        free(IL);
        i = e;
    }
    buf_puts(o, ordered ? "</ol>\n" : "</ul>\n");
}

static void blocks(Ctx *c, Buf *o, char **L, int n, bool tight) {
    int i = 0;
    while (i < n) {
        const char *l = L[i];
        if (blank(l)) { i++; continue; }
        if (is_fence(l)) {
            const char *s = skip_ws(l);
            char fch = s[0];
            int ind = indent_of(l);
            char *lang = trim_dup(s + 3, strlen(s + 3));
            for (char *q = lang; *q; q++) *q = (char)tolower((unsigned char)*q);
            Buf code = {0};
            int k = i + 1;
            for (; k < n; k++) {
                const char *t = skip_ws(L[k]);
                if (t[0] == fch && t[1] == fch && t[2] == fch && blank(t + 3)) break;
                int li = indent_of(L[k]);
                buf_puts(&code, L[k] + (li < ind ? li : ind));
                buf_putc(&code, '\n');
            }
            while (code.n && code.p[code.n - 1] == '\n') code.p[--code.n] = 0;
            code_block(c, o, lang, buf_str(&code), code.n);
            free(code.p); free(lang);
            i = k + 1;
            continue;
        }
        if (starts(skip_ws(l), "<!--")) {
            int k = i;
            while (k < n && !strstr(L[k], "-->")) k++;
            i = k + 1;
            continue;
        }
        int hl = heading_level(l);
        if (hl) {
            const char *t = skip_ws(l + hl);
            heading(c, o, hl, t);
            i++;
            continue;
        }
        if (is_dir_open(l)) {
            int e = dir_end(L, i, n);
            directive(c, o, l, L + i + 1, e - i - 1);
            i = e + 1;
            continue;
        }
        if (is_dir_close(l)) { i++; continue; }
        if (is_hr(l)) { buf_puts(o, "<hr>\n"); i++; continue; }
        if (starts(skip_ws(l), "|") && i + 1 < n && is_table_sep(L[i + 1])) {
            int k = i + 2;
            while (k < n && starts(skip_ws(L[k]), "|")) k++;
            table(c, o, L, i, k);
            i = k;
            continue;
        }
        if (starts(skip_ws(l), ">")) {
            int k = i;
            Lines q = {0};
            while (k < n && starts(skip_ws(L[k]), ">")) {
                const char *t = skip_ws(L[k]) + 1;
                if (*t == ' ') t++;
                lines_add(&q, xstrdup(t));
                k++;
            }
            buf_puts(o, "<blockquote>");
            blocks(c, o, q.v, q.n, false);
            buf_puts(o, "</blockquote>\n");
            for (int z = 0; z < q.n; z++) free(q.v[z]);
            free(q.v);
            i = k;
            continue;
        }
        bool ordered;
        int start = 1;
        if (list_marker(l, &ordered, &start)) {
            int base = indent_of(l);
            int k = i + 1;
            while (k < n) {
                if (blank(L[k])) {
                    /* the list goes on after a blank line only with an
                     * indented line or another item */
                    int nx = k + 1;
                    while (nx < n && blank(L[nx])) nx++;
                    bool o2;
                    if (nx < n && (indent_of(L[nx]) > base || (indent_of(L[nx]) == base && list_marker(L[nx], &o2, NULL) && o2 == ordered))) { k = nx; continue; }
                    break;
                }
                bool o2;
                if (indent_of(L[k]) <= base && list_marker(L[k], &o2, NULL)) { if (o2 != ordered) break; k++; continue; }
                if (indent_of(L[k]) > base) { k++; continue; }
                /* a lazy continuation of the previous line's paragraph */
                if (!block_start(L, k, n) && !blank(L[k - 1])) { k++; continue; }
                break;
            }
            list(c, o, L, i, k, ordered, start);
            i = k;
            continue;
        }
        /* paragraph */
        int k = i + 1;
        while (k < n && !blank(L[k]) && !block_start(L, k, n)) k++;
        paragraph(c, o, L, i, k, tight);
        i = k;
    }
}

static char *render_md(Ctx *c, const char *md) {
    Lines L = split_lines(md);
    Buf o = {0};
    blocks(c, &o, L.v, L.n, false);
    for (int i = 0; i < L.n; i++) free(L.v[i]);
    free(L.v);
    return buf_take(&o);
}

/* ------------------------------------------------------------------------ */
/* the C API: the headers in include/kly/                                     */

static const struct { const char *cat; const char *headers; } api_categories[] = {
    { "Core", "base mem math fs log thread job rng kdl reflect serial settings platform" },
    { "Simulation", "ecs module runtime world stream save agents physics audio" },
    { "Portals and world shifts", "portal portal_types portal_render shift shift_fx shift_render" },
    { "Procedural content", "tiles tilebuild wfc zonegen procgen terrain terrain_render" },
    { "Rendering", "rhi render_graph render render_assets render_view render_ui material shader_graph graph" },
    { "Assets", "assets" },
    { "Animation and cameras", "anim anim_clip anim_curve anim_pose anim_graph anim_mesh anim_gpu anim_chain camera timeline" },
    { "Characters", "character char_anim char_creator" },
    { "UI and text", "kgui text" },
    { "Editor", "editor editor_anim editor_ext editor_kui editor_play editor_shader editor_tools editor_undo" },
};
static const char *api_category(const char *h) {
    for (size_t i = 0; i < sizeof api_categories / sizeof api_categories[0]; i++) {
        const char *s = api_categories[i].headers;
        size_t n = strlen(h);
        while (*s) {
            const char *e = strchr(s, ' ');
            size_t m = e ? (size_t)(e - s) : strlen(s);
            if (m == n && memcmp(s, h, n) == 0) return api_categories[i].cat;
            s += m;
            if (*s) s++;
        }
    }
    return "Other";
}

/* Comment text without its markers. */
static char *clean_comment(const char *s, size_t n) {
    Buf b = {0};
    Lines L;
    char *t = xstrndup(s, n);
    L = split_lines(t);
    free(t);
    for (int i = 0; i < L.n; i++) {
        const char *l = skip_ws(L.v[i]);
        if (starts(l, "/*")) l += 2;
        else if (starts(l, "//")) l += 2;
        else if (*l == '*' && l[1] != '/') l++;
        size_t m = strlen(l);
        const char *end = strstr(l, "*/");
        if (end) m = (size_t)(end - l);
        if (m && l[0] == ' ') { l++; m--; }
        while (m && l[m - 1] == ' ') m--;
        if (b.n) buf_putc(&b, '\n');
        buf_put(&b, l, m);
        free(L.v[i]);
    }
    free(L.v);
    while (b.n && b.p[b.n - 1] == '\n') b.p[--b.n] = 0;
    char *r = buf_take(&b);
    /* leading blank lines */
    char *q = r;
    while (*q == '\n') q++;
    if (q != r) memmove(r, q, strlen(q) + 1);
    return r;
}

static void api_add(Ctx *c, const char *header, const char *group, const char *name, const char *kind, const char *doc,
                    const char *sig) {
    if (strstr(name, "__")) return; /* generated internals (Name__kly_type) */
    for (int i = c->napi - 1; i >= 0 && strcmp(c->api[i].header, header) == 0; i--) {
        if (strcmp(c->api[i].name, name) == 0) {
            /* a forward declaration and the definition: keep the fuller one */
            if (strlen(sig) > strlen(c->api[i].sig)) { free(c->api[i].sig); c->api[i].sig = xstrdup(sig); c->api[i].kind = xstrdup(kind); }
            if (doc && *doc && !*c->api[i].doc) { free(c->api[i].doc); c->api[i].doc = xstrdup(doc); }
            return;
        }
    }
    if (c->napi == c->capapi) { c->capapi = c->capapi ? c->capapi * 2 : 512; c->api = xrealloc(c->api, sizeof(ApiEntry) * (size_t)c->capapi); }
    ApiEntry *e = &c->api[c->napi++];
    e->name = xstrdup(name);
    e->kind = xstrdup(kind);
    e->header = xstrdup(header);
    e->group = xstrdup(group ? group : "");
    e->doc = xstrdup(doc ? doc : "");
    e->sig = xstrdup(sig);
}

static bool ident_ch(char ch) { return isalnum((unsigned char)ch) || ch == '_'; }

/* The identifier ending right before position p (skipping spaces). */
static char *ident_before(const char *s, size_t p) {
    while (p && (s[p - 1] == ' ' || s[p - 1] == '\n')) p--;
    size_t e = p;
    while (p && ident_ch(s[p - 1])) p--;
    return e > p ? xstrndup(s + p, e - p) : NULL;
}

/* Strips comments from a declaration for scanning (keeps length: comments
 * become spaces). */
static char *mask_comments(const char *s) {
    char *m = xstrdup(s);
    for (size_t i = 0; m[i]; i++) {
        if (m[i] == '/' && m[i + 1] == '*') {
            size_t e = i + 2;
            while (m[e] && !(m[e] == '*' && m[e + 1] == '/')) e++;
            size_t stop = m[e] ? e + 2 : e;
            for (size_t k = i; k < stop; k++) if (m[k] != '\n') m[k] = ' ';
            i = stop ? stop - 1 : 0;
        } else if (m[i] == '/' && m[i + 1] == '/') {
            while (m[i] && m[i] != '\n') m[i++] = ' ';
            if (!m[i]) break;
        } else if (m[i] == '"') {
            size_t e = i + 1;
            while (m[e] && m[e] != '"') { if (m[e] == '\\' && m[e + 1]) e++; e++; }
            for (size_t k = i + 1; k < e; k++) m[k] = ' ';
            i = m[e] ? e : e - 1;
        }
    }
    return m;
}

static void api_decl(Ctx *c, const char *header, const char *group, const char *decl, const char *doc) {
    char *m = mask_comments(decl);
    const char *t = skip_ws(m);
    char *name = NULL;
    const char *kind = "function";
    char *sig = NULL;
    size_t len = strlen(m);
    if (starts(t, "typedef")) {
        const char *p = strstr(t, "(*");
        const char *brace = strchr(t, '{');
        if (starts(t, "typedef struct") || starts(t, "typedef union")) kind = "struct";
        else if (starts(t, "typedef enum")) kind = "enum";
        else kind = "type";
        if (p && (!brace || p < brace)) {
            const char *q = p + 2;
            while (*q == ' ') q++;
            size_t e = 0; while (ident_ch(q[e])) e++;
            name = xstrndup(q, e);
            kind = "type";
        } else {
            size_t semi = len;
            while (semi && m[semi - 1] != ';') semi--;
            if (semi) {
                size_t p2 = semi - 1;
                /* "} Name;" or "Name[...];" */
                while (p2 && m[p2 - 1] == ']') { while (p2 && m[p2 - 1] != '[') p2--; if (p2) p2--; }
                name = ident_before(m, p2);
            }
        }
        sig = xstrdup(decl);
    } else if ((starts(t, "struct ") || starts(t, "enum ") || starts(t, "union ")) && strchr(t, '{')) {
        const char *q = strchr(t, ' ');
        q = skip_ws(q);
        size_t e = 0; while (ident_ch(q[e])) e++;
        name = xstrndup(q, e);
        kind = starts(t, "enum") ? "enum" : "struct";
        sig = xstrdup(decl);
    } else {
        const char *paren = strchr(t, '(');
        const char *eq = strchr(t, '=');
        if (paren && (!eq || paren < eq)) {
            name = ident_before(m, (size_t)(paren - m));
            /* "static inline T f(...) { body }": the prototype only */
            const char *brace = strchr(paren, '{');
            if (brace) {
                size_t n2 = (size_t)(brace - m);
                while (n2 && isspace((unsigned char)decl[n2 - 1])) n2--;
                Buf b = {0};
                buf_put(&b, decl, n2);
                buf_putc(&b, ';');
                sig = buf_take(&b);
            } else sig = xstrdup(decl);
            /* "KLY_TAG(Name)": a tag component */
            if (name && strcmp(name, "KLY_TAG") == 0) {
                free(name);
                const char *a = skip_ws(paren + 1);
                size_t e = 0; while (ident_ch(a[e])) e++;
                name = xstrndup(a, e);
                kind = "component";
            }
        } else {
            size_t semi = len;
            while (semi && m[semi - 1] != ';') semi--;
            size_t p2 = semi ? semi - 1 : len;
            if (eq) p2 = (size_t)(eq - m);
            while (p2 && m[p2 - 1] == ']') { while (p2 && m[p2 - 1] != '[') p2--; if (p2) p2--; }
            name = ident_before(m, p2);
            kind = "variable";
            sig = xstrdup(decl);
        }
    }
    if (name && *name && !starts(name, "_")) {
        /* very long definitions are cut */
        Lines sl = split_lines(sig);
        if (sl.n > 60) {
            Buf b = {0};
            for (int i = 0; i < 56; i++) { buf_puts(&b, sl.v[i]); buf_putc(&b, '\n'); }
            buf_puts(&b, "    /* ... */\n");
            buf_puts(&b, sl.v[sl.n - 1]);
            free(sig);
            sig = buf_take(&b);
        }
        for (int i = 0; i < sl.n; i++) free(sl.v[i]);
        free(sl.v);
        api_add(c, header, group, name, kind, doc, sig);
    }
    free(name);
    free(sig);
    free(m);
}

static void api_header(Ctx *c, const char *file, const char *name) {
    char *text = read_file(file, NULL);
    if (!text) return;
    Lines L = split_lines(text);
    free(text);
    if (c->nhdrs == c->caphdrs) { c->caphdrs = c->caphdrs ? c->caphdrs * 2 : 64; c->hdrs = xrealloc(c->hdrs, sizeof(ApiHeader) * (size_t)c->caphdrs); }
    ApiHeader *H = &c->hdrs[c->nhdrs++];
    memset(H, 0, sizeof *H);
    H->name = xstrdup(name);
    H->category = xstrdup(api_category(name));
    H->first = c->napi;
    char *pending = NULL;
    char *group = NULL;
    char *fields_name = NULL, *fields_text = NULL, *fields_doc = NULL;
    bool file_doc_done = false;
    int i = 0;
#define FLUSH_FIELDS() do { if (fields_name) { api_add(c, name, group, fields_name, "macro", fields_doc, fields_text); \
    free(fields_name); free(fields_text); free(fields_doc); fields_name = fields_text = fields_doc = NULL; } } while (0)
    while (i < L.n) {
        const char *l = L.v[i];
        if (blank(l)) { free(pending); pending = NULL; i++; continue; }
        if (starts(l, "/*") || starts(l, "//")) {
            Buf cm = {0};
            bool block = starts(l, "/*");
            int k = i;
            if (block) {
                for (; k < L.n; k++) { buf_puts(&cm, L.v[k]); buf_putc(&cm, '\n'); if (strstr(L.v[k], "*/")) break; }
                k++;
            } else {
                for (; k < L.n && starts(L.v[k], "//"); k++) { buf_puts(&cm, L.v[k]); buf_putc(&cm, '\n'); }
            }
            char *txt = clean_comment(cm.p, cm.n);
            free(cm.p);
            i = k;
            if (!file_doc_done) {
                file_doc_done = true;
                /* "Klytotech — ECS. Rest": the title is the first sentence
                 * of the first paragraph, which may wrap */
                const char *dash = strstr(txt, "— ");
                const char *body = dash ? dash + 4 : txt;
                const char *para_end = strstr(body, "\n\n");
                size_t pn = para_end ? (size_t)(para_end - body) : strlen(body);
                size_t tl = pn;
                for (size_t z = 0; z + 1 <= pn; z++) {
                    if (body[z] == '.' && (z + 1 == pn || body[z + 1] == ' ' || body[z + 1] == '\n')) { tl = z; break; }
                }
                Buf tb = {0};
                for (size_t z = 0; z < tl; z++) buf_putc(&tb, body[z] == '\n' ? ' ' : body[z]);
                H->title = buf_take(&tb);
                if (H->title[0]) H->title[0] = (char)toupper((unsigned char)H->title[0]);
                const char *rest = body + tl;
                if (*rest == '.') rest++;
                while (*rest == ' ' || *rest == '\n') rest++;
                H->doc = xstrdup(rest);
                free(txt);
                continue;
            }
            if (txt[0] == '-' || txt[0] == '=') {
                /* "---- section ----" */
                const char *a = txt;
                while (*a == '-' || *a == '=' || *a == ' ') a++;
                size_t e = strlen(a);
                const char *nl = strchr(a, '\n');
                if (nl) e = (size_t)(nl - a);
                while (e && (a[e - 1] == '-' || a[e - 1] == '=' || a[e - 1] == ' ')) e--;
                FLUSH_FIELDS();
                free(group);
                group = xstrndup(a, e);
                if (group[0]) group[0] = (char)toupper((unsigned char)group[0]);
                /* text after the title line documents the group: ignored */
                free(txt);
                free(pending); pending = NULL;
                continue;
            }
            free(pending);
            pending = txt;
            continue;
        }
        if (l[0] == '#') {
            /* collect continuation lines */
            Buf d = {0};
            int k = i;
            for (; k < L.n; k++) {
                buf_puts(&d, L.v[k]);
                size_t ln = strlen(L.v[k]);
                if (!(ln && L.v[k][ln - 1] == '\\')) break;
                buf_putc(&d, '\n');
            }
            i = k + 1;
            const char *s = skip_ws(d.p + 1);
            if (starts(s, "define")) {
                s = skip_ws(s + 6);
                size_t e = 0; while (ident_ch(s[e])) e++;
                char *mn = xstrndup(s, e);
                bool public_macro = (starts(mn, "KLY_") || starts(mn, "kly_")) && !ends(mn, "_H") &&
                                    strcmp(mn, "KLY_EXTERN_C_BEGIN") && strcmp(mn, "KLY_EXTERN_C_END");
                if (public_macro) {
                    FLUSH_FIELDS();
                    if (ends(mn, "_FIELDS")) {
                        fields_name = xstrdup(mn);
                        fields_text = xstrdup(d.p);
                        fields_doc = pending ? xstrdup(pending) : NULL;
                    } else {
                        /* a function-like macro shows its parameters; an
                         * object-like one its whole line */
                        Buf sig = {0};
                        if (s[e] == '(') {
                            const char *pe = strchr(s + e, ')');
                            buf_puts(&sig, "#define ");
                            buf_put(&sig, s, pe ? (size_t)(pe - s) + 1 : e);
                        } else {
                            const char *nl = strchr(d.p, '\n');
                            buf_put(&sig, d.p, nl ? (size_t)(nl - d.p) : d.n);
                            if (nl) buf_puts(&sig, " ...");
                        }
                        api_add(c, name, group, mn, "macro", pending, buf_str(&sig));
                        free(sig.p);
                    }
                }
                free(mn);
            }
            free(d.p);
            free(pending); pending = NULL;
            continue;
        }
        if (starts(l, "KLY_EXTERN_C") || l[0] == ' ' || l[0] == '}') { i++; continue; }
        /* a declaration: until ';' at depth 0, or a function body's '}' */
        Buf d = {0};
        int depth = 0;
        bool body = false, done = false;
        int k = i;
        bool in_block_comment = false;
        for (; k < L.n && !done; k++) {
            if (d.n) buf_putc(&d, '\n');
            buf_puts(&d, L.v[k]);
            const char *s = L.v[k];
            for (size_t z = 0; s[z]; z++) {
                if (in_block_comment) { if (s[z] == '*' && s[z + 1] == '/') { in_block_comment = false; z++; } continue; }
                if (s[z] == '/' && s[z + 1] == '*') { in_block_comment = true; z++; continue; }
                if (s[z] == '/' && s[z + 1] == '/') break;
                if (s[z] == '"') { z++; while (s[z] && s[z] != '"') { if (s[z] == '\\' && s[z + 1]) z++; z++; } if (!s[z]) break; continue; }
                if (s[z] == '{' || s[z] == '(') { if (s[z] == '{' && depth == 0) body = true; depth++; }
                else if (s[z] == '}' || s[z] == ')') {
                    depth--;
                    if (depth == 0 && s[z] == '}' && body) {
                        /* the end of a function body or a struct; a struct
                         * goes on to its "Name;" */
                        const char *rest = skip_ws(s + z + 1);
                        if (!*rest || starts(rest, "//") || starts(rest, "/*")) {
                            const char *m2 = mask_comments(d.p);
                            const char *open = strchr(m2, '{');
                            const char *par = strchr(m2, '(');
                            if (par && open && par < open && !starts(skip_ws(m2), "typedef")) done = true;
                            free((void *)m2);
                        }
                    }
                } else if (s[z] == ';' && depth == 0) { done = true; break; }
            }
            /* a top-level macro invocation without ';' (KLY_COMPONENT(...)) */
            if (!done && depth == 0 && k == i && isupper((unsigned char)s[0]) && strchr(s, '(') && ends(skip_ws(s), ")")) done = true;
        }
        i = k;
        /* KLY_COMPONENT(Name, NAME_FIELDS) after its fields */
        const char *dt = skip_ws(d.p);
        if (starts(dt, "KLY_COMPONENT(")) {
            const char *a = dt + 14;
            size_t e = 0; while (ident_ch(a[e])) e++;
            char *cn = xstrndup(a, e);
            Buf sig = {0};
            if (fields_name && strstr(dt, fields_name)) { buf_puts(&sig, fields_text); buf_putc(&sig, '\n'); }
            buf_puts(&sig, d.p);
            const char *cdoc = fields_doc ? fields_doc : pending;
            api_add(c, name, group, cn, "component", cdoc, buf_str(&sig));
            free(sig.p);
            free(cn);
            if (fields_name && strstr(dt, fields_name)) { free(fields_name); free(fields_text); free(fields_doc); fields_name = fields_text = fields_doc = NULL; }
        } else if (starts(dt, "KLY_") && !strchr(dt, ';') && !starts(dt, "KLY_TAG")) {
            /* other top-level macro uses (KLY_STATIC_ASSERT...) */
        } else {
            FLUSH_FIELDS();
            api_decl(c, name, group, d.p, pending);
        }
        free(d.p);
        free(pending); pending = NULL;
    }
    FLUSH_FIELDS();
#undef FLUSH_FIELDS
    free(pending);
    free(group);
    for (int z = 0; z < L.n; z++) free(L.v[z]);
    free(L.v);
    H->count = c->napi - H->first;
    if (!H->title) H->title = xstrdup(name);
    if (!H->doc) H->doc = xstrdup("");
}

/* ------------------------------------------------------------------------ */
/* layout                                                                    */

static char *layout;

static void sidebar(Ctx *c, Buf *o, const Page *cur) {
    buf_puts(o, "<label class=\"version\">Version <version-switch data-current=\"");
    buf_escs(o, c->version);
    buf_puts(o, "\"><select aria-label=\"Documentation version\"><option>");
    buf_escs(o, c->version);
    buf_puts(o, "</option></select></version-switch></label>\n");
    for (int s = 0; s < c->nsecs; s++) {
        Section *S = &c->secs[s];
        bool open = cur->section && strcmp(cur->section, S->id) == 0;
        buf_printf(o, "<details%s><summary><span class=\"myth\">", open ? " open" : "");
        buf_escs(o, S->myth);
        buf_puts(o, "</span><span class=\"plain\">");
        buf_escs(o, S->plain);
        buf_puts(o, "</span></summary><ol>\n");
        for (int i = S->first; i < S->last; i++) {
            Page *p = &c->pages[i];
            if (!p->in_nav) continue;
            bool here = p == cur || (cur->api_header && p->generated);
            buf_printf(o, "<li><a href=\"%s\"%s>", p->url, here ? " aria-current=\"page\"" : "");
            buf_escs(o, p->nav_title);
            buf_puts(o, "</a></li>\n");
        }
        buf_puts(o, "</ol></details>\n");
    }
}

static void toc(Ctx *c, Buf *o, const Page *p, const char *html) {
    (void)c;
    /* the page's h2 headings, from the rendered html */
    Buf items = {0};
    int count = 0;
    const char *s = html;
    while ((s = strstr(s, "<h2 id=\""))) {
        s += 8;
        const char *qe = strchr(s, '"');
        if (!qe) break;
        char *id = xstrndup(s, (size_t)(qe - s));
        const char *gt = strchr(qe, '>');
        const char *end = strstr(gt, "<a class=\"anchor\"");
        if (!gt || !end) { free(id); break; }
        buf_printf(&items, "<li><a href=\"#%s\">", id);
        /* the heading's inner html without tags */
        for (const char *q = gt + 1; q < end; q++) {
            if (*q == '<') { while (q < end && *q != '>') q++; continue; }
            buf_putc(&items, *q);
        }
        buf_puts(&items, "</a></li>\n");
        free(id);
        count++;
        s = end;
    }
    if (count >= 2) {
        buf_puts(o, "<h2>On this page</h2><ol>\n");
        buf_puts(o, buf_str(&items));
        buf_puts(o, "</ol>");
    }
    (void)p;
    free(items.p);
}

static void pager(Ctx *c, Buf *o, const Page *p) {
    int idx = (int)(p - c->pages);
    const Page *prev = NULL, *next = NULL;
    for (int i = idx - 1; i >= 0; i--) if (c->pages[i].in_nav) { prev = &c->pages[i]; break; }
    for (int i = idx + 1; i < c->npages; i++) if (c->pages[i].in_nav) { next = &c->pages[i]; break; }
    if (p->api_header) prev = next = NULL;
    buf_puts(o, "<nav class=\"pager\" aria-label=\"Previous and next\">");
    if (prev) { buf_printf(o, "<a class=\"prev\" href=\"%s\"><small>Previous</small>", prev->url); buf_escs(o, prev->nav_title); buf_puts(o, "</a>"); }
    else buf_puts(o, "<span></span>");
    if (next) { buf_printf(o, "<a class=\"next\" href=\"%s\"><small>Next</small>", next->url); buf_escs(o, next->nav_title); buf_puts(o, "</a>"); }
    buf_puts(o, "</nav>");
}

static void subst(Buf *o, const char *tpl, const char *const *keys, const char *const *vals, int n) {
    const char *s = tpl;
    while (*s) {
        const char *b = strstr(s, "{{");
        if (!b) { buf_puts(o, s); break; }
        buf_put(o, s, (size_t)(b - s));
        const char *e = strstr(b, "}}");
        if (!e) { buf_puts(o, b); break; }
        bool hit = false;
        for (int i = 0; i < n; i++) {
            if (strlen(keys[i]) == (size_t)(e - b - 2) && memcmp(keys[i], b + 2, (size_t)(e - b - 2)) == 0) { buf_puts(o, vals[i]); hit = true; break; }
        }
        if (!hit) buf_put(o, b, (size_t)(e - b + 2));
        s = e + 2;
    }
}

static void write_page(Ctx *c, Page *p, const char *content_html) {
    Buf head = {0}, side = {0}, tocb = {0}, pg = {0}, crumbs = {0}, edit = {0}, title = {0}, desc = {0}, ver = {0};
    const char *t = p->title ? p->title : p->nav_title;
    buf_escs(&title, t);
    if (p->section) {
        for (int s = 0; s < c->nsecs; s++) if (strcmp(c->secs[s].id, p->section) == 0) {
            buf_puts(&title, " · "); buf_escs(&title, c->secs[s].myth);
            buf_printf(&crumbs, "<a href=\"%s\">Docs</a> / ", c->url_root);
            buf_escs(&crumbs, c->secs[s].myth);
            if (p->api_header) { buf_printf(&crumbs, " / <a href=\"%sreference/api/\">C API</a>", c->url_root); }
        }
    }
    buf_puts(&title, " · Klytotech docs");
    if (p->summary) buf_escs(&desc, p->summary);
    else buf_printf(&desc, "Klytotech documentation: %s", t);
    buf_printf(&head, "<h1>");
    buf_escs(&head, t);
    buf_puts(&head, "</h1>\n");
    if (p->summary) {
        buf_puts(&head, "<p class=\"summary\">");
        inline_md(c, &head, p->summary, strlen(p->summary));
        buf_puts(&head, "</p>\n");
    }
    if (p->time || p->needs || p->platforms) {
        buf_puts(&head, "<div class=\"meta\">");
        if (p->time) { buf_puts(&head, "<span><b>Time</b> "); buf_escs(&head, p->time); buf_puts(&head, "</span>"); }
        if (p->platforms) { buf_puts(&head, "<span><b>Platforms</b> "); buf_escs(&head, p->platforms); buf_puts(&head, "</span>"); }
        if (p->needs) { buf_puts(&head, "<span><b>You need</b> "); inline_md(c, &head, p->needs, strlen(p->needs)); buf_puts(&head, "</span>"); }
        buf_puts(&head, "</div>\n");
    }
    buf_puts(&head, content_html);
    sidebar(c, &side, p);
    toc(c, &tocb, p, content_html);
    pager(c, &pg, p);
    if (p->src_rel) {
        buf_printf(&edit, "<p class=\"edit\">Built from <code>%s</code>. <a href=\"%s/edit/main/%s\">Edit this page on GitHub</a></p>",
                   c->version, c->github, p->src_rel);
    } else if (p->api_header) {
        buf_printf(&edit, "<p class=\"edit\">Generated from <a href=\"%s/blob/main/include/kly/%s.h\"><code>include/kly/%s.h</code></a> on <code>%s</code>.</p>",
                   c->github, p->api_header, p->api_header, c->version);
    }
    buf_escs(&ver, c->version);
    const char *keys[] = { "title", "description", "crumbs", "content", "sidebar", "toc", "pager", "edit", "version", "root" };
    const char *vals[] = { buf_str(&title), buf_str(&desc), buf_str(&crumbs), buf_str(&head), buf_str(&side), buf_str(&tocb),
                           buf_str(&pg), buf_str(&edit), buf_str(&ver), c->url_root };
    Buf out = {0};
    subst(&out, layout, keys, vals, 10);
    if (!write_file(p->out, out.p, out.n)) c->errors++;
    free(out.p); free(head.p); free(side.p); free(tocb.p); free(pg.p); free(crumbs.p); free(edit.p); free(title.p); free(desc.p); free(ver.p);
}

/* ------------------------------------------------------------------------ */
/* API pages                                                                 */

static void api_doc_html(Ctx *c, Buf *o, const char *doc) {
    if (!doc || !*doc) return;
    /* header comments are plain text with blank-line paragraphs and
     * indented examples */
    Lines L = split_lines(doc);
    int i = 0;
    while (i < L.n) {
        if (blank(L.v[i])) { i++; continue; }
        if (indent_of(L.v[i]) >= 2) {
            Buf code = {0};
            int k = i;
            while (k < L.n && (indent_of(L.v[k]) >= 2 || (blank(L.v[k]) && k + 1 < L.n && indent_of(L.v[k + 1]) >= 2))) {
                buf_puts(&code, L.v[k] + (indent_of(L.v[k]) >= 2 ? 2 : 0));
                buf_putc(&code, '\n');
                k++;
            }
            while (code.n && code.p[code.n - 1] == '\n') code.p[--code.n] = 0;
            code_block(c, o, "text", buf_str(&code), code.n);
            free(code.p);
            i = k;
            continue;
        }
        Buf t = {0};
        int k = i;
        while (k < L.n && !blank(L.v[k]) && indent_of(L.v[k]) < 2) { if (t.n) buf_putc(&t, ' '); buf_puts(&t, L.v[k]); k++; }
        buf_puts(o, "<p>");
        buf_esc(o, t.p, t.n);
        search_sep(c);
        search_text(c, t.p, t.n);
        buf_puts(o, "</p>\n");
        free(t.p);
        i = k;
    }
    for (int z = 0; z < L.n; z++) free(L.v[z]);
    free(L.v);
}

static void build_api(Ctx *c, Page *index_page) {
    char *dir = fmt("%s/include/kly", c->repo);
    Names hs = list_dir(dir, ".h");
    for (int i = 0; i < hs.n; i++) {
        char *path = fmt("%s/%s", dir, hs.v[i]);
        char *nm = xstrndup(hs.v[i], strlen(hs.v[i]) - 2);
        api_header(c, path, nm);
        free(path); free(nm);
    }
    free(dir);

    /* one page per header */
    for (int h = 0; h < c->nhdrs; h++) {
        ApiHeader *H = &c->hdrs[h];
        Page *p = add_page(c);
        p->id = fmt("reference/api/%s", H->name);
        p->section = xstrdup("reference");
        p->nav_title = fmt("%s.h", H->name);
        p->title = fmt("kly/%s.h", H->name);
        p->summary = xstrdup(H->title);
        p->api_header = xstrdup(H->name);
        p->url = page_url(c, p->id);
        p->out = fmt("%s/%s/index.html", c->root, p->id);
    }
    (void)index_page;
}

static void render_api_pages(Ctx *c) {
    for (int h = 0; h < c->nhdrs; h++) {
        ApiHeader *H = &c->hdrs[h];
        char *id = fmt("reference/api/%s", H->name);
        Page *p = find_page(c, id);
        free(id);
        c->cur = p;
        Buf o = {0};
        search_begin(c, "", H->title);
        api_doc_html(c, &o, H->doc);
        buf_printf(&o, "<div class=\"code-block\"><pre><code>#include <span class=\"tok-s\">\"kly/%s.h\"</span></code></pre></div>\n", H->name);
        const char *group = NULL;
        for (int i = H->first; i < H->first + H->count; i++) {
            ApiEntry *e = &c->api[i];
            if (!group || strcmp(group, e->group) != 0) {
                group = e->group;
                if (*group) {
                    char *gid = slugify(group, strlen(group));
                    buf_printf(&o, "<h2 id=\"g-%s\">", gid);
                    buf_escs(&o, group);
                    buf_printf(&o, "<a class=\"anchor\" href=\"#g-%s\" aria-label=\"Link to this section\">#</a></h2>\n", gid);
                    free(gid);
                }
            }
            buf_printf(&o, "<section class=\"api-entry\" id=\"%s\"><h3><code>", e->name);
            buf_escs(&o, e->name);
            buf_printf(&o, "</code> <span class=\"kind\">%s</span><a class=\"anchor\" href=\"#%s\" aria-label=\"Link to %s\">#</a></h3>\n",
                       e->kind, e->name, e->name);
            buf_puts(&o, "<div class=\"code-block\"><button class=\"copy\" type=\"button\" aria-label=\"Copy code\" hidden>Copy</button><pre><code>");
            highlight(&o, "c", e->sig, strlen(e->sig));
            buf_puts(&o, "</code></pre></div>\n");
            if (c->pass2) {
                /* each symbol is its own search entry */
                search_begin(c, e->name, e->name);
                c->sec_cur->kind = xstrdup("api");
                free(c->sec_cur->page_title);
                c->sec_cur->page_title = fmt("kly/%s.h", H->name);
            }
            api_doc_html(c, &o, e->doc);
            search_sep(c);
            search_text(c, e->sig, strlen(e->sig) < 300 ? strlen(e->sig) : 300);
            buf_puts(&o, "</section>\n");
        }
        write_page(c, p, buf_str(&o));
        free(o.p);
    }
}

static void render_api_index(Ctx *c, Page *p, Buf *o) {
    buf_puts(o, "<p>Every public header under <code>include/kly/</code>, generated from its comments. Game modules see the "
                "engine through these headers; a module links no engine symbols and reaches the ECS and runtime through "
                "<code>ctx-&gt;api</code> and the game API (see <a href=\"");
    buf_printf(o, "%sgameplay/first-module/", c->url_root);
    buf_puts(o, "\">Your first game module</a>).</p>\n");
    buf_printf(o, "<api-browser data-src=\"%sapi.json\" data-base=\"%sreference/api/\"></api-browser>\n", c->url_root, c->url_root);
    const char *cat = NULL;
    for (size_t k = 0; k < sizeof api_categories / sizeof api_categories[0] + 1; k++) {
        const char *want = k < sizeof api_categories / sizeof api_categories[0] ? api_categories[k].cat : "Other";
        bool any = false;
        for (int h = 0; h < c->nhdrs; h++) {
            ApiHeader *H = &c->hdrs[h];
            if (strcmp(H->category, want) != 0) continue;
            if (!any) {
                if (cat) buf_puts(o, "</dl>\n");
                char *gid = slugify(want, strlen(want));
                buf_printf(o, "<h2 id=\"%s\">", gid);
                buf_escs(o, want);
                buf_printf(o, "<a class=\"anchor\" href=\"#%s\" aria-label=\"Link to this section\">#</a></h2>\n<dl class=\"api-headers\">\n", gid);
                if (!c->pass2) page_add_heading(p, xstrdup(gid), 2);
                free(gid);
                cat = want;
                any = true;
            }
            buf_printf(o, "<dt><a href=\"%sreference/api/%s/\"><code>kly/%s.h</code></a></dt><dd>", c->url_root, H->name, H->name);
            buf_escs(o, H->title);
            buf_printf(o, " <span class=\"count\">%d symbols</span></dd>\n", H->count);
        }
    }
    if (cat) buf_puts(o, "</dl>\n");
}

static void write_api_json(Ctx *c) {
    Buf j = {0};
    buf_puts(&j, "{\"version\":");
    buf_jsons(&j, c->version);
    buf_puts(&j, ",\"headers\":[");
    for (int h = 0; h < c->nhdrs; h++) {
        ApiHeader *H = &c->hdrs[h];
        if (h) buf_putc(&j, ',');
        buf_puts(&j, "{\"name\":"); buf_jsons(&j, H->name);
        buf_puts(&j, ",\"title\":"); buf_jsons(&j, H->title);
        buf_puts(&j, ",\"category\":"); buf_jsons(&j, H->category);
        buf_puts(&j, "}");
    }
    buf_puts(&j, "],\"symbols\":[\n");
    for (int i = 0; i < c->napi; i++) {
        ApiEntry *e = &c->api[i];
        if (i) buf_puts(&j, ",\n");
        buf_puts(&j, "{\"name\":"); buf_jsons(&j, e->name);
        buf_puts(&j, ",\"kind\":"); buf_jsons(&j, e->kind);
        buf_puts(&j, ",\"header\":"); buf_jsons(&j, e->header);
        buf_puts(&j, ",\"group\":"); buf_jsons(&j, e->group);
        /* the first sentence of the doc, for the browser */
        const char *d = e->doc;
        size_t n = strlen(d);
        const char *dot = strstr(d, ". ");
        if (dot && (size_t)(dot - d) < n) n = (size_t)(dot - d) + 1;
        if (n > 240) n = 240;
        Buf one = {0};
        for (size_t k = 0; k < n; k++) buf_putc(&one, d[k] == '\n' ? ' ' : d[k]);
        buf_puts(&j, ",\"doc\":"); buf_json(&j, buf_str(&one), one.n);
        free(one.p);
        /* signature: first line */
        const char *nl = strchr(e->sig, '\n');
        buf_puts(&j, ",\"sig\":"); buf_json(&j, e->sig, nl ? (size_t)(nl - e->sig) : strlen(e->sig));
        buf_puts(&j, "}");
    }
    buf_puts(&j, "\n]}\n");
    char *path = fmt("%s/api.json", c->root);
    if (!write_file(path, j.p, j.n)) c->errors++;
    free(path);
    free(j.p);
}

static void write_search_json(Ctx *c) {
    Buf j = {0};
    buf_puts(&j, "{\"site\":\"klytotech.dev\",\"version\":");
    buf_jsons(&j, c->version);
    buf_puts(&j, ",\"sections\":[\n");
    int written = 0;
    for (int i = 0; i < c->nsearch; i++) {
        SearchEntry *e = &c->search[i];
        if (!e->text.n && !*e->heading) continue;
        if (written++) buf_puts(&j, ",\n");
        buf_puts(&j, "{\"path\":"); buf_jsons(&j, e->path);
        buf_puts(&j, ",\"anchor\":"); buf_jsons(&j, e->anchor);
        buf_puts(&j, ",\"page_title\":"); buf_jsons(&j, e->page_title);
        buf_puts(&j, ",\"heading\":"); buf_jsons(&j, e->heading);
        buf_puts(&j, ",\"kind\":"); buf_jsons(&j, e->kind);
        buf_puts(&j, ",\"text\":"); buf_json(&j, buf_str(&e->text), e->text.n);
        buf_puts(&j, "}");
    }
    buf_puts(&j, "\n]}\n");
    char *path = fmt("%s/search-sections.json", c->root);
    if (!write_file(path, j.p, j.n)) c->errors++;
    free(path);
    free(j.p);
    printf("docs-site: %d search sections, %d API symbols in %d headers\n", written, c->napi, c->nhdrs);
}

/* ------------------------------------------------------------------------ */

static void usage(void) {
    fputs("usage: klyto-docs-site --repo DIR --out DIR [--version main] [--base /docs] [--image-ext png|webp]\n"
          "                       [--github https://github.com/OWNER/REPO] [--strict]\n", stderr);
    exit(2);
}

int main(int argc, char **argv) {
    Ctx c = {0};
    c.version = "main";
    c.base = "/docs";
    c.ext = "png";
    c.github = "https://github.com/aideendewinter/klytotech";
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (strcmp(a, "--repo") == 0 && v) { c.repo = v; i++; }
        else if (strcmp(a, "--out") == 0 && v) { c.out = v; i++; }
        else if (strcmp(a, "--version") == 0 && v) { c.version = v; i++; }
        else if (strcmp(a, "--base") == 0 && v) { c.base = v; i++; }
        else if (strcmp(a, "--image-ext") == 0 && v) { c.ext = v; i++; }
        else if (strcmp(a, "--github") == 0 && v) { c.github = v; i++; }
        else if (strcmp(a, "--strict") == 0) c.strict = true;
        else usage();
    }
    if (!c.repo || !c.out) usage();
    c.root = fmt("%s/%s", c.out, c.version);
    c.url_root = fmt("%s/%s/", c.base, c.version);

    char *tpl_path = fmt("%s/tools/docs-site/layout.html", c.repo);
    layout = read_file(tpl_path, NULL);
    if (!layout) { fprintf(stderr, "docs-site: can't read %s\n", tpl_path); return 1; }
    free(tpl_path);

    /* the navigation */
    char *nav_path = fmt("%s/docs/manual/manual.kdl", c.repo);
    char *nav_text = read_file(nav_path, NULL);
    if (!nav_text) { fprintf(stderr, "docs-site: can't read %s\n", nav_path); return 1; }
    const char *np = nav_text;
    int line = 1;
    KNode *nav = kdl_parse_nodes(&np, &line);
    c.secs = xrealloc(NULL, sizeof(Section) * 32);
    Page *api_index = NULL;
    for (KNode *n = nav; n; n = n->next) {
        if (strcmp(n->name, "home") == 0) {
            Page *p = add_page(&c);
            p->id = xstrdup("index");
            p->nav_title = xstrdup(n->nargs ? n->args[0] : "Documentation");
            const char *src = kprop(n, "source");
            p->src_rel = fmt("docs/manual/%s", src ? src : "index.md");
        } else if (strcmp(n->name, "section") == 0 && n->nargs && c.nsecs < 32) {
            Section *S = &c.secs[c.nsecs++];
            S->id = n->args[0];
            S->myth = xstrdup(kprop(n, "myth") ? kprop(n, "myth") : n->args[0]);
            S->plain = xstrdup(kprop(n, "plain") ? kprop(n, "plain") : "");
            S->first = c.npages;
            for (KNode *ch = n->child; ch; ch = ch->next) {
                if (strcmp(ch->name, "page") != 0 || ch->nargs < 2) continue;
                Page *p = add_page(&c);
                p->id = fmt("%s/%s", S->id, ch->args[0]);
                p->section = xstrdup(S->id);
                p->nav_title = xstrdup(ch->args[1]);
                p->in_nav = true;
                const char *gen = kprop(ch, "generated");
                const char *src = kprop(ch, "source");
                if (gen) { p->generated = xstrdup(gen); p->title = xstrdup(ch->args[1]); api_index = p; }
                else if (src) {
                    char *j = fmt("docs/manual/%s", src);
                    p->src_rel = norm_path(j);
                    free(j);
                } else p->src_rel = fmt("docs/manual/%s/%s.md", S->id, ch->args[0]);
            }
            S->last = c.npages;
        }
    }
    for (int i = 0; i < c.npages; i++) {
        Page *p = &c.pages[i];
        p->url = page_url(&c, p->id);
        p->out = strcmp(p->id, "index") == 0 ? fmt("%s/index.html", c.root)
               : ends(p->id, "/index") ? fmt("%s/%.*s/index.html", c.root, (int)(strlen(p->id) - 6), p->id)
               : fmt("%s/%s/index.html", c.root, p->id);
        if (p->src_rel) {
            p->src = fmt("%s/%s", c.repo, p->src_rel);
            char *text = read_file(p->src, NULL);
            if (!text) {
                c.cur = p;
                warn(&c, "page source missing (listed in manual.kdl): rendered as a stub");
                text = fmt("---\ntitle: %s\n---\n\n:::note\n**This page is being written.** See the [design document](contrib/design) for now.\n:::\n", p->nav_title);
                c.cur = NULL;
            }
            parse_front(p, text);
            if (!p->title) {
                /* an imported doc: its first "# Title" */
                const char *b = p->body;
                while (*b == '\n') b++;
                if (starts(b, "# ")) {
                    const char *e = strchr(b, '\n');
                    p->title = trim_dup(b + 2, e ? (size_t)(e - b - 2) : strlen(b + 2));
                    p->body = (char *)(e ? e + 1 : b + strlen(b));
                } else p->title = xstrdup(p->nav_title);
            }
        }
    }
    build_api(&c, api_index);

    /* pass 1: headings and anchors; pass 2: the pages */
    for (int pass = 0; pass < 2; pass++) {
        c.pass2 = pass == 1;
        for (int i = 0; i < c.npages; i++) {
            Page *p = &c.pages[i];
            if (p->api_header) continue;
            c.cur = p;
            c.sec_cur = NULL;
            search_begin(&c, "", "");
            Buf o = {0};
            if (p->generated) render_api_index(&c, p, &o);
            else {
                char *h = render_md(&c, p->body);
                buf_puts(&o, h);
                free(h);
            }
            if (c.pass2) write_page(&c, p, buf_str(&o));
            free(o.p);
        }
    }
    c.pass2 = true;
    render_api_pages(&c);
    c.cur = NULL;

    /* images: the ones pages use are copied; unused ones are reported */
    char *img_out = fmt("%s/images", c.root);
    mkdirs(img_out);
    for (int i = 0; i < c.images_used.n; i++) {
        char *src = NULL;
        if (!find_image(&c, c.images_used.v[i], &src)) continue;
        char *dst = fmt("%s/%s.png", img_out, c.images_used.v[i]);
        if (!copy_file(src, dst)) { fprintf(stderr, "error: can't copy %s\n", src); c.errors++; }
        free(src); free(dst);
    }
    char *mimg = fmt("%s/docs/manual/images", c.repo);
    Names avail = list_dir(mimg, ".png");
    for (int i = 0; i < avail.n; i++) {
        char *nm = xstrndup(avail.v[i], strlen(avail.v[i]) - 4);
        if (!names_has(&c.images_used, nm)) warn(&c, "image not used by any page: docs/manual/images/%s", avail.v[i]);
        free(nm);
    }
    free(mimg); free(img_out);

    write_api_json(&c);
    write_search_json(&c);
    printf("docs-site: %d pages written to %s (%d warnings, %d errors)\n", c.npages, c.root, c.warnings, c.errors);
    return c.errors ? 1 : 0;
}
