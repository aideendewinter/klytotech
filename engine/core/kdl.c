#include "kly/kdl.h"
#include "kly/fs.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- document ---- */

void kly_kdl_init(KlyKdlDoc *doc) {
    memset(doc, 0, sizeof *doc);
    kly_arena_init(&doc->arena, 32 * 1024);
}

void kly_kdl_free(KlyKdlDoc *doc) {
    kly_arena_free(&doc->arena);
    memset(doc, 0, sizeof *doc);
}

static const char *doc_str(KlyKdlDoc *doc, KlyStr s) { return kly_arena_strdup(&doc->arena, s); }

KlyKdlValue kly_kdl_str(KlyKdlDoc *doc, const char *s) {
    KlyKdlValue v = { .type = KLY_KDL_STRING };
    v.s = doc_str(doc, kly_str(s ? s : ""));
    return v;
}

KlyKdlNode *kly_kdl_add(KlyKdlDoc *doc, KlyKdlNode *parent, const char *name) {
    if (!parent) parent = &doc->root;
    KlyKdlNode *n = KLY_ARENA_NEW(&doc->arena, KlyKdlNode);
    n->name = doc_str(doc, kly_str(name));
    if (parent->last_child) parent->last_child->next = n;
    else parent->first_child = n;
    parent->last_child = n;
    parent->child_count++;
    return n;
}

static void push_entry(KlyKdlDoc *doc, KlyKdlNode *n, const char *key, KlyKdlValue v) {
    KlyKdlEntry *e = KLY_ARENA_NEW(&doc->arena, KlyKdlEntry);
    e->key = key;
    e->value = v;
    if (n->entries_tail) n->entries_tail->next = e;
    else n->entries = e;
    n->entries_tail = e;
    if (key) n->prop_count++;
    else n->arg_count++;
}

void kly_kdl_arg(KlyKdlDoc *doc, KlyKdlNode *n, KlyKdlValue v) { push_entry(doc, n, NULL, v); }

void kly_kdl_prop(KlyKdlDoc *doc, KlyKdlNode *n, const char *key, KlyKdlValue v) {
    /* KDL: the last occurrence of a property wins. Replace in place. */
    for (KlyKdlEntry *e = n->entries; e; e = e->next) {
        if (e->key && strcmp(e->key, key) == 0) {
            e->value = v;
            return;
        }
    }
    push_entry(doc, n, doc_str(doc, kly_str(key)), v);
}

/* ---- reading helpers ---- */

const KlyKdlNode *kly_kdl_child(const KlyKdlNode *n, const char *name) {
    if (!n) return NULL;
    for (const KlyKdlNode *c = n->first_child; c; c = c->next)
        if (strcmp(c->name, name) == 0) return c;
    return NULL;
}

const KlyKdlValue *kly_kdl_get_arg(const KlyKdlNode *n, uint32_t index) {
    if (!n) return NULL;
    for (const KlyKdlEntry *e = n->entries; e; e = e->next)
        if (!e->key && index-- == 0) return &e->value;
    return NULL;
}

const KlyKdlValue *kly_kdl_get_prop(const KlyKdlNode *n, const char *key) {
    if (!n) return NULL;
    for (const KlyKdlEntry *e = n->entries; e; e = e->next)
        if (e->key && strcmp(e->key, key) == 0) return &e->value;
    return NULL;
}

bool kly_kdl_is_number(const KlyKdlValue *v) { return v && (v->type == KLY_KDL_INT || v->type == KLY_KDL_FLOAT); }

bool kly_kdl_as_bool(const KlyKdlValue *v, bool dflt) { return v && v->type == KLY_KDL_BOOL ? v->b : dflt; }

int64_t kly_kdl_as_int(const KlyKdlValue *v, int64_t dflt) {
    if (!v) return dflt;
    if (v->type == KLY_KDL_INT) return v->i;
    if (v->type == KLY_KDL_FLOAT && isfinite(v->f)) { /* saturating: out-of-range casts are UB */
        if (v->f >= 9223372036854775808.0) return INT64_MAX;
        if (v->f <= -9223372036854775808.0) return INT64_MIN;
        return (int64_t)v->f;
    }
    return dflt;
}

uint64_t kly_kdl_as_uint(const KlyKdlValue *v, uint64_t dflt) {
    if (!v) return dflt;
    if (v->type == KLY_KDL_INT) return (uint64_t)v->i;
    if (v->type == KLY_KDL_FLOAT && v->f >= 0 && isfinite(v->f))
        return v->f >= 18446744073709551616.0 ? UINT64_MAX : (uint64_t)v->f; /* saturating */
    return dflt;
}

double kly_kdl_as_float(const KlyKdlValue *v, double dflt) {
    if (!v) return dflt;
    if (v->type == KLY_KDL_FLOAT) return v->f;
    if (v->type == KLY_KDL_INT) return v->is_unsigned ? (double)(uint64_t)v->i : (double)v->i;
    return dflt;
}

const char *kly_kdl_as_str(const KlyKdlValue *v, const char *dflt) {
    return v && v->type == KLY_KDL_STRING ? v->s : dflt;
}

/* ---- number formatting ---- */

static void ensure_float_marker(char *buf, size_t cap) {
    if (strpbrk(buf, ".eEn")) return; /* has fraction, exponent, inf or nan */
    size_t n = strlen(buf);
    if (n + 2 < cap) memcpy(buf + n, ".0", 3);
}

/* Prefers plain decimal ("100.0", "0.0025") over exponent form for magnitudes
 * people write by hand; exponent form only for very large or small values.
 * `fits` checks the text reproduces the value at the precision being
 * formatted (double or float). */
static void format_shortest(double d, int max_prec, bool (*fits)(const char *, double), char *buf,
                            size_t cap) {
    double a = fabs(d);
    if (a == 0.0 || (a >= 1e-5 && a < 1e15)) {
        for (int decimals = 0; decimals <= 20; ++decimals) {
            snprintf(buf, cap, "%.*f", decimals, d);
            if (fits(buf, d)) {
                ensure_float_marker(buf, cap);
                return;
            }
        }
    }
    for (int prec = 1; prec <= max_prec; ++prec) {
        snprintf(buf, cap, "%.*g", prec, d);
        if (fits(buf, d)) break;
    }
    ensure_float_marker(buf, cap);
}

static bool fits_double(const char *s, double d) { return strtod(s, NULL) == d; }
static bool fits_float(const char *s, double d) { return (float)strtod(s, NULL) == (float)d; }

void kly_format_double(double d, char *buf, size_t cap) {
    if (isnan(d)) { snprintf(buf, cap, "#nan"); return; }
    if (isinf(d)) { snprintf(buf, cap, d > 0 ? "#inf" : "#-inf"); return; }
    format_shortest(d, 17, fits_double, buf, cap);
}

void kly_format_float(float f, char *buf, size_t cap) {
    if (isnan(f) || isinf(f)) { kly_format_double(f, buf, cap); return; }
    format_shortest(f, 9, fits_float, buf, cap);
}

/* ---- parser ---- */

typedef struct Parser {
    const char *p, *end;
    uint32_t line;
    KlyKdlDoc *doc;
    bool failed;
} Parser;

static bool fail(Parser *ps, const char *msg) {
    if (!ps->failed) {
        ps->failed = true;
        snprintf(ps->doc->error, sizeof ps->doc->error, "line %u: %s", ps->line, msg);
        ps->doc->error_line = ps->line;
    }
    return false;
}

static bool at_end(const Parser *ps) { return ps->p >= ps->end; }
static char peek(const Parser *ps) { return ps->p < ps->end ? *ps->p : 0; }
static char peek2(const Parser *ps) { return ps->p + 1 < ps->end ? ps->p[1] : 0; }

static bool is_newline(char c) { return c == '\n' || c == '\r'; }
static bool is_space(char c) { return c == ' ' || c == '\t' || c == '\v' || c == '\f'; }

static bool is_ident_char(char c) {
    if ((unsigned char)c <= ' ') return false;
    return !strchr("\\/(){};[]=\"#", c);
}

static void skip_block_comment(Parser *ps) {
    int depth = 0;
    while (!at_end(ps)) {
        if (peek(ps) == '/' && peek2(ps) == '*') { depth++; ps->p += 2; continue; }
        if (peek(ps) == '*' && peek2(ps) == '/') { ps->p += 2; if (--depth == 0) return; continue; }
        if (*ps->p == '\n') ps->line++;
        ps->p++;
    }
    fail(ps, "unterminated block comment");
}

static void skip_line(Parser *ps) {
    while (!at_end(ps) && !is_newline(peek(ps))) ps->p++;
}

/* Skips spaces, block comments and line continuations (not newlines). */
static void skip_inline(Parser *ps) {
    for (;;) {
        char c = peek(ps);
        if (is_space(c)) { ps->p++; continue; }
        if (c == '/' && peek2(ps) == '*') { skip_block_comment(ps); continue; }
        if (c == '\\') { /* line continuation */
            ps->p++;
            while (is_space(peek(ps))) ps->p++;
            if (peek(ps) == '/' && peek2(ps) == '/') skip_line(ps);
            if (peek(ps) == '\r') ps->p++;
            if (peek(ps) == '\n') { ps->p++; ps->line++; continue; }
            if (at_end(ps)) return;
            fail(ps, "expected newline after line continuation");
            return;
        }
        return;
    }
}

/* Skips everything between nodes: whitespace, newlines, comments, ';'. */
static void skip_between_nodes(Parser *ps) {
    for (;;) {
        skip_inline(ps);
        char c = peek(ps);
        if (c == '\n') { ps->p++; ps->line++; continue; }
        if (c == '\r' || c == ';') { ps->p++; continue; }
        if (c == '/' && peek2(ps) == '/') { skip_line(ps); continue; }
        if ((unsigned char)c == 0xEF && ps->p + 2 < ps->end && (unsigned char)ps->p[1] == 0xBB) { ps->p += 3; continue; } /* BOM */
        return;
    }
}

static void put_utf8(KlyStrBuf *sb, uint32_t cp) {
    if (cp < 0x80) kly_sb_append_char(sb, (char)cp);
    else if (cp < 0x800) {
        kly_sb_append_char(sb, (char)(0xC0 | (cp >> 6)));
        kly_sb_append_char(sb, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        kly_sb_append_char(sb, (char)(0xE0 | (cp >> 12)));
        kly_sb_append_char(sb, (char)(0x80 | ((cp >> 6) & 0x3F)));
        kly_sb_append_char(sb, (char)(0x80 | (cp & 0x3F)));
    } else {
        kly_sb_append_char(sb, (char)(0xF0 | (cp >> 18)));
        kly_sb_append_char(sb, (char)(0x80 | ((cp >> 12) & 0x3F)));
        kly_sb_append_char(sb, (char)(0x80 | ((cp >> 6) & 0x3F)));
        kly_sb_append_char(sb, (char)(0x80 | (cp & 0x3F)));
    }
}

static const char *parse_quoted(Parser *ps) {
    ps->p++; /* opening quote */
    KlyStrBuf sb = { 0 };
    kly_sb_append(&sb, KLY_STR(""));
    while (!at_end(ps) && peek(ps) != '"') {
        char c = *ps->p++;
        if (c == '\n') ps->line++;
        if (c != '\\') { kly_sb_append_char(&sb, c); continue; }
        char e = peek(ps);
        ps->p++;
        switch (e) {
        case 'n': kly_sb_append_char(&sb, '\n'); break;
        case 'r': kly_sb_append_char(&sb, '\r'); break;
        case 't': kly_sb_append_char(&sb, '\t'); break;
        case 'b': kly_sb_append_char(&sb, '\b'); break;
        case 'f': kly_sb_append_char(&sb, '\f'); break;
        case 's': kly_sb_append_char(&sb, ' '); break;
        case '\\': kly_sb_append_char(&sb, '\\'); break;
        case '"': kly_sb_append_char(&sb, '"'); break;
        case 'u': {
            if (peek(ps) != '{') { kly_sb_free(&sb); fail(ps, "bad \\u escape"); return NULL; }
            ps->p++;
            uint32_t cp = 0;
            int digits = 0;
            while (!at_end(ps) && peek(ps) != '}') {
                char h = *ps->p++;
                int v = h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : -1;
                if (v < 0 || ++digits > 6) { kly_sb_free(&sb); fail(ps, "bad \\u escape"); return NULL; }
                cp = cp * 16 + (uint32_t)v;
            }
            ps->p++;
            put_utf8(&sb, cp);
            break;
        }
        default:
            if (is_space(e) || is_newline(e)) { /* whitespace escape */
                ps->p--;
                while (!at_end(ps) && (is_space(peek(ps)) || is_newline(peek(ps)))) {
                    if (*ps->p == '\n') ps->line++;
                    ps->p++;
                }
                break;
            }
            kly_sb_free(&sb);
            fail(ps, "unknown escape");
            return NULL;
        }
    }
    if (at_end(ps)) { kly_sb_free(&sb); fail(ps, "unterminated string"); return NULL; }
    ps->p++;
    const char *s = doc_str(ps->doc, kly_sb_str(&sb));
    kly_sb_free(&sb);
    return s;
}

/* #"raw"# strings with any number of hashes. */
static const char *parse_raw(Parser *ps) {
    int hashes = 0;
    while (peek(ps) == '#') { hashes++; ps->p++; }
    if (peek(ps) != '"') { fail(ps, "bad raw string"); return NULL; }
    ps->p++;
    const char *start = ps->p;
    while (!at_end(ps)) {
        if (*ps->p == '"') {
            int h = 0;
            while (ps->p + 1 + h < ps->end && ps->p[1 + h] == '#' && h < hashes) h++;
            if (h == hashes) {
                const char *s = doc_str(ps->doc, (KlyStr){ start, (size_t)(ps->p - start) });
                ps->p += 1 + hashes;
                return s;
            }
        }
        if (*ps->p == '\n') ps->line++;
        ps->p++;
    }
    fail(ps, "unterminated raw string");
    return NULL;
}

static const char *parse_ident(Parser *ps) {
    const char *start = ps->p;
    while (!at_end(ps) && is_ident_char(peek(ps))) ps->p++;
    if (ps->p == start) { fail(ps, "expected identifier"); return NULL; }
    return doc_str(ps->doc, (KlyStr){ start, (size_t)(ps->p - start) });
}

static bool starts_number(const Parser *ps) {
    char c = peek(ps);
    if (c >= '0' && c <= '9') return true;
    if ((c == '+' || c == '-') && ps->p + 1 < ps->end) {
        char d = ps->p[1];
        return d >= '0' && d <= '9';
    }
    return false;
}

static bool parse_number(Parser *ps, KlyKdlValue *out) {
    char buf[128];
    size_t n = 0;
    const char *start = ps->p;
    while (!at_end(ps) && is_ident_char(peek(ps))) {
        if (*ps->p != '_' && n + 1 < sizeof buf) buf[n++] = *ps->p;
        ps->p++;
    }
    buf[n] = 0;
    KLY_UNUSED(start);
    const char *s = buf;
    bool neg = false;
    if (*s == '+' || *s == '-') neg = *s++ == '-';
    int base = 10;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'o' || s[1] == 'b')) {
        base = s[1] == 'x' ? 16 : s[1] == 'o' ? 8 : 2;
        s += 2;
    }
    bool is_float = base == 10 && strpbrk(s, ".eE") != NULL;
    if (is_float) {
        char *endp;
        double d = strtod(buf, &endp);
        if (*endp) return fail(ps, "malformed number");
        *out = kly_kdl_float(d);
        return true;
    }
    uint64_t mag = 0;
    if (!*s) return fail(ps, "malformed number");
    for (; *s; ++s) {
        int v = *s >= '0' && *s <= '9' ? *s - '0' : *s >= 'a' && *s <= 'f' ? *s - 'a' + 10 : *s >= 'A' && *s <= 'F' ? *s - 'A' + 10 : 99;
        if (v >= base) return fail(ps, "malformed number");
        if (mag > (UINT64_MAX - (uint64_t)v) / (uint64_t)base) return fail(ps, "integer out of range");
        mag = mag * (uint64_t)base + (uint64_t)v;
    }
    if (neg) {
        if (mag > (uint64_t)INT64_MAX + 1) return fail(ps, "integer out of range");
        *out = kly_kdl_int((int64_t)(0 - mag));
    } else {
        *out = kly_kdl_uint(mag);
    }
    return true;
}

static bool parse_keyword(Parser *ps, KlyKdlValue *out) {
    static const struct { const char *kw; int kind; } kws[] = {
        { "#true", 0 }, { "#false", 1 }, { "#null", 2 }, { "#inf", 3 }, { "#-inf", 4 }, { "#nan", 5 },
    };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(kws); ++i) {
        size_t len = strlen(kws[i].kw);
        if ((size_t)(ps->end - ps->p) >= len && memcmp(ps->p, kws[i].kw, len) == 0 &&
            (ps->p + len >= ps->end || !is_ident_char(ps->p[len]))) {
            ps->p += len;
            switch (kws[i].kind) {
            case 0: *out = kly_kdl_bool(true); break;
            case 1: *out = kly_kdl_bool(false); break;
            case 2: *out = kly_kdl_null(); break;
            case 3: *out = kly_kdl_float(INFINITY); break;
            case 4: *out = kly_kdl_float(-INFINITY); break;
            default: *out = kly_kdl_float(NAN); break;
            }
            return true;
        }
    }
    return fail(ps, "unknown keyword");
}

/* A string in any of its three forms. */
static const char *parse_string_token(Parser *ps) {
    char c = peek(ps);
    if (c == '"') return parse_quoted(ps);
    if (c == '#') return parse_raw(ps);
    return parse_ident(ps);
}

static const char *parse_annotation(Parser *ps) {
    if (peek(ps) != '(') return NULL;
    ps->p++;
    skip_inline(ps);
    const char *a = parse_string_token(ps);
    skip_inline(ps);
    if (peek(ps) != ')') { fail(ps, "expected ')'"); return NULL; }
    ps->p++;
    skip_inline(ps);
    return a;
}

static bool parse_value(Parser *ps, KlyKdlValue *out) {
    const char *annot = parse_annotation(ps);
    if (ps->failed) return false;
    char c = peek(ps);
    bool ok;
    if (starts_number(ps)) ok = parse_number(ps, out);
    else if (c == '#' && peek2(ps) != '"' && peek2(ps) != '#') ok = parse_keyword(ps, out);
    else {
        const char *s = parse_string_token(ps);
        ok = s != NULL;
        if (ok) { *out = (KlyKdlValue){ .type = KLY_KDL_STRING }; out->s = s; }
    }
    if (ok) out->annotation = annot;
    return ok;
}

static bool at_node_end(const Parser *ps) {
    char c = peek(ps);
    return at_end(ps) || is_newline(c) || c == ';' || c == '}' || (c == '/' && peek2(ps) == '/');
}

/* Nesting is walked with an explicit stack (any depth, no recursion): a
 * node's entries are parsed until the node ends or a children block opens,
 * which pushes a frame; the block's '}' pops it and the owner's entries
 * continue. Slashdashed nodes and blocks go into a scratch parent that is
 * never linked into the document. */
typedef enum EntriesEnd { ENTRIES_DONE, ENTRIES_BLOCK, ENTRIES_FAIL } EntriesEnd;

typedef struct NodeFrame {
    KlyKdlNode *node;     /* owner of the block (NULL: the document) */
    KlyKdlNode *children; /* where the block's nodes go */
    bool had_children;    /* the owner's state before the block */
    bool slashdash;       /* the block is discarded */
} NodeFrame;
typedef KlyVec(NodeFrame) NodeFrameVec;

/* Parses entries of n until the node ends or a block opens ('{' consumed;
 * *slashdash_block says whether it is discarded). */
static EntriesEnd parse_entries(Parser *ps, KlyKdlNode *n, bool had_children, bool *slashdash_block) {
    for (;;) {
        bool had_space = is_space(peek(ps)) || (peek(ps) == '/' && peek2(ps) == '*') || peek(ps) == '\\';
        skip_inline(ps);
        if (ps->failed) return ENTRIES_FAIL;
        if (at_node_end(ps)) return ENTRIES_DONE;
        bool slashdash = false;
        if (peek(ps) == '/' && peek2(ps) == '-') {
            slashdash = true;
            ps->p += 2;
            skip_inline(ps);
        }
        if (peek(ps) == '{') {
            ps->p++;
            *slashdash_block = slashdash;
            return ENTRIES_BLOCK;
        }
        if (had_children) {
            fail(ps, "entries after children block");
            return ENTRIES_FAIL;
        }
        if (!had_space && !slashdash) {
            fail(ps, "expected whitespace between entries");
            return ENTRIES_FAIL;
        }
        /* key=value or value */
        const char *save_p = ps->p;
        uint32_t save_line = ps->line;
        const char *key = NULL;
        if (!starts_number(ps) && peek(ps) != '(' && !(peek(ps) == '#' && peek2(ps) != '"' && peek2(ps) != '#')) {
            key = parse_string_token(ps);
            if (!key) return ENTRIES_FAIL;
            if (peek(ps) != '=') {
                key = NULL;
                ps->p = save_p;
                ps->line = save_line;
            } else {
                ps->p++;
            }
        }
        KlyKdlValue v;
        if (!parse_value(ps, &v)) return ENTRIES_FAIL;
        if (slashdash) continue;
        if (key) kly_kdl_prop(ps->doc, n, key, v);
        else kly_kdl_arg(ps->doc, n, v);
    }
}

/* Entries of n; a block opening pushes its frame. */
static bool node_entries(Parser *ps, NodeFrameVec *stack, KlyKdlNode *scratch, KlyKdlNode *n, bool had_children) {
    bool slashdash = false;
    switch (parse_entries(ps, n, had_children, &slashdash)) {
    case ENTRIES_DONE: return true;
    case ENTRIES_FAIL: return false;
    case ENTRIES_BLOCK: break;
    }
    kly_vec_push(stack, ((NodeFrame){ n, slashdash ? scratch : n, had_children, slashdash }));
    return true;
}

bool kly_kdl_parse(KlyKdlDoc *doc, KlyStr text) {
    Parser ps = { text.ptr, text.ptr + text.len, 1, doc, false };
    doc->error[0] = 0;
    KlyKdlNode scratch = { 0 };
    NodeFrameVec stack = { 0 };
    kly_vec_push(&stack, ((NodeFrame){ NULL, &doc->root, false, false }));
    bool ok = true;
    while (ok) {
        bool nested = stack.len > 1;
        skip_between_nodes(&ps);
        if (ps.failed) {
            ok = false;
            break;
        }
        if (at_end(&ps)) {
            if (nested) ok = fail(&ps, "unexpected end of input, expected '}'");
            break;
        }
        if (peek(&ps) == '}') {
            if (!nested) {
                ok = fail(&ps, "unexpected '}'");
                break;
            }
            ps.p++;
            NodeFrame done = stack.data[--stack.len];
            ok = node_entries(&ps, &stack, &scratch, done.node, done.slashdash ? done.had_children : true);
            continue;
        }
        KlyKdlNode *parent = stack.data[stack.len - 1].children;
        if (peek(&ps) == '/' && peek2(&ps) == '-') {
            ps.p += 2;
            skip_inline(&ps);
            parent = &scratch;
        }
        uint32_t line = ps.line;
        const char *annot = parse_annotation(&ps);
        if (ps.failed) {
            ok = false;
            break;
        }
        if (starts_number(&ps) || (peek(&ps) == '#' && peek2(&ps) != '"' && peek2(&ps) != '#')) {
            ok = fail(&ps, "node name must be a string");
            break;
        }
        const char *name = parse_string_token(&ps);
        if (!name) {
            ok = false;
            break;
        }
        KlyKdlNode *n = kly_kdl_add(doc, parent, "");
        n->name = name;
        n->annotation = annot;
        n->line = line;
        ok = node_entries(&ps, &stack, &scratch, n, false);
    }
    kly_vec_free(&stack);
    return ok && !ps.failed;
}

bool kly_kdl_parse_file(KlyKdlDoc *doc, const char *path) {
    size_t size;
    char *text = kly_fs_read(path, &size);
    if (!text) {
        snprintf(doc->error, sizeof doc->error, "cannot read %s", path);
        return false;
    }
    bool ok = kly_kdl_parse(doc, (KlyStr){ text, size });
    kly_free(text);
    return ok;
}

/* ---- writer ---- */

static bool ident_safe(const char *s) {
    if (!*s) return false;
    if ((s[0] >= '0' && s[0] <= '9') || ((s[0] == '+' || s[0] == '-' || s[0] == '.') && s[1] >= '0' && s[1] <= '9'))
        return false;
    static const char *reserved[] = { "true", "false", "null", "inf", "-inf", "nan" };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(reserved); ++i)
        if (strcmp(s, reserved[i]) == 0) return false;
    for (const char *p = s; *p; ++p)
        if (!is_ident_char(*p)) return false;
    return true;
}

static void write_quoted(KlyStrBuf *out, const char *s) {
    kly_sb_append_char(out, '"');
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        switch (*p) {
        case '"': kly_sb_append_c(out, "\\\""); break;
        case '\\': kly_sb_append_c(out, "\\\\"); break;
        case '\n': kly_sb_append_c(out, "\\n"); break;
        case '\r': kly_sb_append_c(out, "\\r"); break;
        case '\t': kly_sb_append_c(out, "\\t"); break;
        default:
            if (*p < 0x20 || *p == 0x7f) kly_sb_appendf(out, "\\u{%x}", *p);
            else kly_sb_append_char(out, (char)*p);
        }
    }
    kly_sb_append_char(out, '"');
}

static void write_name(KlyStrBuf *out, const char *s) {
    if (ident_safe(s)) kly_sb_append_c(out, s);
    else write_quoted(out, s);
}

static void write_value(KlyStrBuf *out, const KlyKdlValue *v) {
    if (v->annotation) {
        kly_sb_append_char(out, '(');
        write_name(out, v->annotation);
        kly_sb_append_char(out, ')');
    }
    char buf[64];
    switch (v->type) {
    case KLY_KDL_NULL: kly_sb_append_c(out, "#null"); break;
    case KLY_KDL_BOOL: kly_sb_append_c(out, v->b ? "#true" : "#false"); break;
    case KLY_KDL_INT:
        if (v->is_unsigned) kly_sb_appendf(out, "%llu", (unsigned long long)(uint64_t)v->i);
        else kly_sb_appendf(out, "%lld", (long long)v->i);
        break;
    case KLY_KDL_FLOAT: kly_format_double(v->f, buf, sizeof buf); kly_sb_append_c(out, buf); break;
    case KLY_KDL_STRING: write_quoted(out, v->s); break;
    }
}

/* Indentation stops growing past this depth (it is not significant in KDL),
 * so output stays linear in the node count however deep the tree is. */
#define KDL_MAX_INDENT 32u

static void write_indent(KlyStrBuf *out, size_t depth) {
    for (size_t i = 0; i < KLY_MIN(depth, (size_t)KDL_MAX_INDENT); ++i) kly_sb_append_c(out, "    ");
}

static void write_header(const KlyKdlNode *n, KlyStrBuf *out, size_t indent) {
    write_indent(out, indent);
    if (n->annotation) {
        kly_sb_append_char(out, '(');
        write_name(out, n->annotation);
        kly_sb_append_char(out, ')');
    }
    write_name(out, n->name);
    for (const KlyKdlEntry *e = n->entries; e; e = e->next) {
        kly_sb_append_char(out, ' ');
        if (e->key) {
            write_name(out, e->key);
            kly_sb_append_char(out, '=');
        }
        write_value(out, &e->value);
    }
}

/* Iterative: the stack holds the node being written at each depth. */
KlyKdlNode *kly_kdl_copy_node(KlyKdlDoc *dst, KlyKdlNode *parent, const KlyKdlNode *src) {
    KlyKdlNode *n = kly_kdl_add(dst, parent, src->name);
    if (src->annotation) n->annotation = kly_intern_c(src->annotation);
    for (const KlyKdlEntry *e = src->entries; e; e = e->next) {
        KlyKdlValue v = e->value;
        if (v.type == KLY_KDL_STRING) v = kly_kdl_str(dst, e->value.s);
        if (e->value.annotation) v.annotation = kly_intern_c(e->value.annotation);
        if (e->key) kly_kdl_prop(dst, n, e->key, v);
        else kly_kdl_arg(dst, n, v);
    }
    kly_kdl_foreach_child(src, c) kly_kdl_copy_node(dst, n, c);
    n->line = src->line;
    return n;
}

void kly_kdl_write(const KlyKdlNode *root, KlyStrBuf *out) {
    kly_sb_append(out, KLY_STR(""));
    KlyVec(const KlyKdlNode *) stack = { 0 };
    kly_vec_push(&stack, root->first_child);
    while (stack.len) {
        const KlyKdlNode *n = stack.data[stack.len - 1];
        if (!n) {
            stack.len--;
            if (!stack.len) break;
            write_indent(out, stack.len - 1);
            kly_sb_append_c(out, "}\n");
            stack.data[stack.len - 1] = stack.data[stack.len - 1]->next;
            continue;
        }
        write_header(n, out, stack.len - 1);
        if (n->first_child) {
            kly_sb_append_c(out, " {\n");
            kly_vec_push(&stack, n->first_child);
        } else {
            kly_sb_append_char(out, '\n');
            stack.data[stack.len - 1] = n->next;
        }
    }
    kly_vec_free(&stack);
}

bool kly_kdl_write_file(const KlyKdlDoc *doc, const char *path) {
    KlyStrBuf sb = { 0 };
    kly_kdl_write(&doc->root, &sb);
    bool ok = kly_fs_write(path, sb.data, sb.len);
    kly_sb_free(&sb);
    return ok;
}
