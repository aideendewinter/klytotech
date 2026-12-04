/* Klytotech editor — help while typing a script (ed_code.h): the script
 * API read out of kly/script.h as embedded in the editor (the header the
 * editor was built with, so it always matches the engine): every kly_*
 * function and macro with its signature and comment, the callbacks, the
 * KLY_ declaration macros and field attributes. The Code panel completes
 * from it, shows signatures and hover help, and jumps to a declaration in
 * the embedded header. Also the embedded docs/scripting.md (the offline
 * docs) and a script's fields parsed from its source. */
#include "ed_code.h"

#include <stdio.h>
#include <string.h>

extern const unsigned char kly_editor_script_h[], kly_editor_scripting_md[];
extern const size_t kly_editor_script_h_size, kly_editor_scripting_md_size;

static char *g_script_h, *g_scripting_md;
static EdCodeItems g_api;
static bool g_parsed;

static char *terminated(const unsigned char *p, size_t n) {
    char *s = kly_alloc(n + 1);
    memcpy(s, p, n);
    s[n] = 0;
    return s;
}

const char *ed_code_script_h(void) {
    if (!g_script_h) g_script_h = terminated(kly_editor_script_h, kly_editor_script_h_size);
    return g_script_h;
}

const char *ed_code_scripting_md(void) {
    if (!g_scripting_md) g_scripting_md = terminated(kly_editor_scripting_md, kly_editor_scripting_md_size);
    return g_scripting_md;
}

/* ---- parsing kly/script.h ---- */

typedef KlyVec(KlyStr) StrList;

static KlyStr trim(KlyStr s) {
    while (s.len && (s.ptr[0] == ' ' || s.ptr[0] == '\t')) s.ptr++, s.len--;
    while (s.len && (s.ptr[s.len - 1] == ' ' || s.ptr[s.len - 1] == '\t' || s.ptr[s.len - 1] == '\r')) s.len--;
    return s;
}

static bool starts(KlyStr s, const char *p) {
    size_t n = strlen(p);
    return s.len >= n && memcmp(s.ptr, p, n) == 0;
}

/* A comment line's text: without its slash-star, star-slash, leading star. */
static KlyStr comment_text(KlyStr s) {
    s = trim(s);
    if (starts(s, "/*")) s.ptr += 2, s.len -= 2;
    if (s.len >= 2 && s.ptr[s.len - 2] == '*' && s.ptr[s.len - 1] == '/') s.len -= 2;
    s = trim(s);
    if (s.len && s.ptr[0] == '*') s.ptr++, s.len--;
    if (s.len && s.ptr[0] == ' ') s.ptr++, s.len--;
    while (s.len && (s.ptr[s.len - 1] == ' ' || s.ptr[s.len - 1] == '\t')) s.len--;
    return s;
}

static bool have(const char *name) {
    kly_vec_foreach(EdCodeItem, it, &g_api) if (strcmp(it->name, name) == 0) return true;
    return false;
}

static void add(const char *name, size_t nn, const char *sig, const char *doc, uint32_t line, EdCodeItemKind kind) {
    char *n = kly_strndup(name, nn);
    if (have(n)) {
        kly_free(n);
        return;
    }
    kly_vec_push(&g_api, (EdCodeItem){ .name = n, .signature = kly_strdup(sig), .doc = kly_strdup(doc ? doc : ""),
                                       .line = line, .kind = (uint8_t)kind });
}

/* Collapses runs of whitespace (signatures spanning lines). */
static void squeeze(KlyStr s, KlyStrBuf *out) {
    bool sp = false;
    for (size_t i = 0; i < s.len; i++) {
        char c = s.ptr[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            sp = out->len > 0;
            continue;
        }
        if (sp && c != ')' && c != ',' && !(out->len && out->data[out->len - 1] == '(')) kly_sb_append_char(out, ' ');
        sp = false;
        kly_sb_append_char(out, c);
    }
}

/* A line of some comment in the header that starts with "name(": the
 * reference lines of macro groups ("kly_get(s, e, T)   const T *, ..."). */
static bool reference_line(const StrList *lines, const char *name, KlyStrBuf *sig, KlyStrBuf *doc) {
    size_t nn = strlen(name);
    kly_vec_foreach(KlyStr, l, lines) {
        KlyStr t = trim(*l);
        if (!starts(t, "*") && !starts(t, "/*")) continue;
        KlyStr c = comment_text(*l);
        if (c.len <= nn || memcmp(c.ptr, name, nn) != 0 || c.ptr[nn] != '(') continue;
        size_t close = nn;
        int depth = 0;
        for (; close < c.len; close++) {
            if (c.ptr[close] == '(') depth++;
            else if (c.ptr[close] == ')' && --depth == 0) break;
        }
        if (close >= c.len) continue;
        kly_sb_append(sig, (KlyStr){ c.ptr, close + 1 });
        kly_sb_append(doc, trim((KlyStr){ c.ptr + close + 1, c.len - close - 1 }));
        return true;
    }
    return false;
}

/* The comment block just before a declaration, as one paragraph; section
 * rulers ("---- entities ----") dropped. */
static void doc_of(const StrList *comment, KlyStrBuf *out) {
    kly_vec_foreach(KlyStr, l, comment) {
        KlyStr c = comment_text(*l);
        if (starts(c, "----") || starts(c, "====")) continue;
        if (!c.len) continue;
        if (out->len) kly_sb_append_char(out, '\n');
        kly_sb_append(out, c);
    }
}

static const struct {
    const char *name, *sig, *doc;
} k_extras[] = {
    { "KLY_RANGE", "KLY_RANGE(lo, hi)", "Field attribute: the Inspector's slider range." },
    { "KLY_UNITS", "KLY_UNITS(\"m\")", "Field attribute: the unit shown beside the value." },
    { "KLY_HIDDEN", "KLY_HIDDEN", "Field attribute: not shown in the Inspector (still saved)." },
    { "KLY_READ_ONLY", "KLY_READ_ONLY", "Field attribute: shown, not editable." },
    { "KLY_TRANSIENT", "KLY_TRANSIENT", "Field attribute: never saved." },
    { "KLY_ENUM", "KLY_ENUM(\"Idle Patrol Chase\")", "Field attribute: names for an integer field's values (0, 1, 2; \"Name=5\" sets one), a list in the Inspector." },
    { "KLY_COLOR", "KLY_COLOR", "Field attribute: a KlyVec3/KlyVec4 edited as a colour." },
    { "KLY_ENTITY_REF", "KLY_ENTITY_REF", "Field attribute: a KlyEntity picked in the editor, saved by GUID." },
    { "KLY_ENTITY_GUID", "KLY_ENTITY_GUID", "Field attribute: a uint64_t entity GUID with a picker." },
    { "KLY_ASSET_REF_OF", "KLY_ASSET_REF_OF(kinds)", "Field attribute: an asset GUID of the kinds given (\"kmat\", \"model\" ...)." },
    { "KLY_ZONE_REF", "KLY_ZONE_REF", "Field attribute: a zone key with a picker." },
    { "KLY_NONE", "KLY_NONE", "No field attributes." },
    { "KlyEntity", "KlyEntity", "An entity handle (0 = none)." },
    { "KlyTransform", "KlyTransform { KlyVec3 pos; KlyQuat rot; KlyVec3 scale; }", "An entity's zone-local transform." },
    { "KlyVec3", "KlyVec3 { float x, y, z; }", "A 3D vector (kly/math.h: kly_v3, kly_v3_add ...)." },
    { "KlyDVec3", "KlyDVec3 { double x, y, z; }", "A double-precision position (world coordinates)." },
};

static void parse(void) {
    g_parsed = true;
    const char *text = ed_code_script_h();
    StrList lines = { 0 };
    for (const char *s = text; *s;) {
        const char *e = strchr(s, '\n');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        kly_vec_push(&lines, (KlyStr){ s, n });
        s += n + (e ? 1 : 0);
    }
    StrList comment = { 0 };
    bool in_comment = false;
    KlyStrBuf sig = { 0 }, doc = { 0 };
    for (uint32_t i = 0; i < lines.len; i++) {
        KlyStr t = trim(lines.data[i]);
        if (in_comment || starts(t, "/*")) {
            if (!in_comment) kly_vec_clear(&comment);
            kly_vec_push(&comment, lines.data[i]);
            in_comment = !(t.len >= 2 && t.ptr[t.len - 2] == '*' && t.ptr[t.len - 1] == '/');
            /* the callbacks of the header's opening comment */
            KlyStr c = trim(comment_text(lines.data[i]));
            if (starts(c, "on_")) {
                size_t p = 0;
                while (p < c.len && c.ptr[p] != '(') p++;
                size_t close = p;
                while (close < c.len && c.ptr[close] != ')') close++;
                if (p < c.len && close < c.len) {
                    KlyStr name = { c.ptr, p }, args = { c.ptr + p, close + 1 - p };
                    KlyStr what = trim((KlyStr){ c.ptr + close + 1, c.len - close - 1 });
                    /* "on_trigger_enter/stay/exit": three names */
                    const char *slash = memchr(name.ptr, '/', name.len);
                    size_t stem = slash ? (size_t)(slash - name.ptr) : name.len;
                    while (slash && stem > 0 && name.ptr[stem - 1] != '_') stem--;
                    KlyStr rest = name;
                    for (;;) {
                        const char *e = memchr(rest.ptr, '/', rest.len);
                        size_t seg = e ? (size_t)(e - rest.ptr) : rest.len;
                        kly_sb_clear(&sig);
                        char full[96];
                        if (rest.ptr == name.ptr) snprintf(full, sizeof full, "%.*s", (int)seg, rest.ptr);
                        else snprintf(full, sizeof full, "%.*s%.*s", (int)stem, name.ptr, (int)seg, rest.ptr);
                        kly_sb_appendf(&sig, "%s%.*s", full, KLY_STR_ARG(args));
                        kly_sb_clear(&doc);
                        kly_sb_append(&doc, what);
                        add(full, strlen(full), kly_sb_cstr(&sig), kly_sb_cstr(&doc), i + 1, ED_CODE_ITEM_CALLBACK);
                        if (!e) break;
                        rest.ptr += seg + 1;
                        rest.len -= seg + 1;
                    }
                }
            }
            continue;
        }
        if (!t.len) {
            kly_vec_clear(&comment);
            continue;
        }
        kly_sb_clear(&sig);
        kly_sb_clear(&doc);
        if (starts(t, "static inline ")) {
            /* the signature, up to its closing parenthesis (may span lines) */
            KlyStrBuf decl = { 0 };
            int depth = 0;
            bool open = false, done = false;
            for (uint32_t k = i; k < lines.len && k < i + 8 && !done; k++) {
                KlyStr l = k == i ? (KlyStr){ t.ptr + 14, t.len - 14 } : lines.data[k];
                for (size_t c = 0; c < l.len; c++) {
                    kly_sb_append_char(&decl, l.ptr[c]);
                    if (l.ptr[c] == '(') depth++, open = true;
                    else if (l.ptr[c] == ')' && --depth == 0 && open) {
                        done = true;
                        break;
                    }
                }
                kly_sb_append_char(&decl, ' ');
            }
            const char *paren = strchr(kly_sb_cstr(&decl), '(');
            if (done && paren) {
                const char *ne = paren;
                const char *nb = ne;
                while (nb > decl.data && ed_code_ident_char(nb[-1])) nb--;
                size_t nn = (size_t)(ne - nb);
                bool internal = nn && (nb[nn - 1] == '_' || (nn > 11 && memcmp(nb, "kly_script_", 11) == 0) ||
                                       (nn > 12 && memcmp(nb, "kly_scripts_", 12) == 0));
                if (nn > 4 && memcmp(nb, "kly_", 4) == 0 && !internal) {
                    squeeze(kly_sb_str(&decl), &sig);
                    doc_of(&comment, &doc);
                    add(nb, nn, kly_sb_cstr(&sig), kly_sb_cstr(&doc), i + 1, ED_CODE_ITEM_FUNCTION);
                }
            }
            kly_sb_free(&decl);
            kly_vec_clear(&comment);
            continue;
        }
        if (starts(t, "#define kly_") || starts(t, "#define KLY_")) {
            KlyStr d = { t.ptr + 8, t.len - 8 };
            size_t nn = 0;
            while (nn < d.len && ed_code_ident_char(d.ptr[nn])) nn++;
            bool internal = nn && (d.ptr[nn - 1] == '_' || starts(d, "KLY__"));
            if (!internal) {
                char name[96];
                snprintf(name, sizeof name, "%.*s", (int)nn, d.ptr);
                if (!reference_line(&lines, name, &sig, &doc)) {
                    size_t e = nn;
                    if (e < d.len && d.ptr[e] == '(') {
                        while (e < d.len && d.ptr[e] != ')') e++;
                        e = KLY_MIN(e + 1, d.len);
                    }
                    kly_sb_append(&sig, (KlyStr){ d.ptr, e });
                    doc_of(&comment, &doc);
                }
                add(name, nn, kly_sb_cstr(&sig), kly_sb_cstr(&doc), i + 1, ED_CODE_ITEM_MACRO);
            }
            kly_vec_clear(&comment);
            continue;
        }
        if (starts(t, "typedef struct Kly") || starts(t, "struct Kly")) {
            KlyStr d = t;
            d.ptr += starts(t, "typedef") ? 15 : 7;
            d.len -= starts(t, "typedef") ? 15 : 7;
            size_t nn = 0;
            while (nn < d.len && ed_code_ident_char(d.ptr[nn])) nn++;
            doc_of(&comment, &doc);
            kly_sb_appendf(&sig, "struct %.*s", (int)nn, d.ptr);
            add(d.ptr, nn, kly_sb_cstr(&sig), kly_sb_cstr(&doc), i + 1, ED_CODE_ITEM_TYPE);
        }
        kly_vec_clear(&comment);
    }
    for (size_t i = 0; i < KLY_ARRAY_COUNT(k_extras); i++)
        add(k_extras[i].name, strlen(k_extras[i].name), k_extras[i].sig, k_extras[i].doc, 0,
            k_extras[i].name[0] == 'K' && k_extras[i].name[1] == 'l' ? ED_CODE_ITEM_TYPE : ED_CODE_ITEM_MACRO);
    kly_sb_free(&sig);
    kly_sb_free(&doc);
    kly_vec_free(&comment);
    kly_vec_free(&lines);
}

const EdCodeItems *ed_code_api(void) {
    if (!g_parsed) parse();
    return &g_api;
}

const EdCodeItem *ed_code_api_find(const char *name) {
    const EdCodeItems *api = ed_code_api();
    kly_vec_foreach(EdCodeItem, it, api) if (strcmp(it->name, name) == 0) return it;
    return NULL;
}

void ed_code_api_free(void) {
    kly_vec_foreach(EdCodeItem, it, &g_api) {
        kly_free(it->name);
        kly_free(it->signature);
        kly_free(it->doc);
    }
    kly_vec_free(&g_api);
    g_parsed = false;
    kly_free(g_script_h);
    kly_free(g_scripting_md);
    g_script_h = g_scripting_md = NULL;
}

/* ---- a script's fields, from its source ---- */

void ed_code_parse_fields(const EdCodeDoc *d, KlyPathList *out) {
    bool in_fields = false;
    for (uint32_t i = 0; i < ed_code_doc_line_count(d); i++) {
        KlyStr l = trim(ed_code_doc_line(d, i));
        bool cont = l.len && l.ptr[l.len - 1] == '\\';
        if (starts(l, "#define ") && cont) {
            /* a FIELDS(F) macro */
            const char *p = memchr(l.ptr, '(', l.len);
            in_fields = p && (size_t)(p - l.ptr) + 3 <= l.len && p[1] == 'F' && p[2] == ')';
            continue;
        }
        if (!in_fields) continue;
        /* F(type, name, attributes) */
        const char *f = l.ptr;
        const char *end = l.ptr + l.len;
        while (f + 1 < end && !(f[0] == 'F' && f[1] == '(')) f++;
        if (f + 1 < end) {
            const char *a = f + 2, *c1 = a;
            while (c1 < end && *c1 != ',') c1++;
            const char *b = c1 + 1, *c2 = b;
            while (c2 < end && *c2 != ',' && *c2 != ')') c2++;
            if (c1 < end && c2 <= end) {
                KlyStr type = trim((KlyStr){ a, (size_t)(c1 - a) }), name = trim((KlyStr){ b, (size_t)(c2 - b) });
                if (type.len && name.len) {
                    char buf[160];
                    snprintf(buf, sizeof buf, "%.*s %.*s", KLY_STR_ARG(type), KLY_STR_ARG(name));
                    kly_vec_push(out, kly_strdup(buf));
                }
            }
        }
        if (!cont) in_fields = false;
    }
}
