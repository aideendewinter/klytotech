/* Klytotech assets — JSON (glTF extras) to KDL.
 *
 * Blender exports custom properties as glTF "extras" JSON. Engine data is
 * KDL, so consumers (tile kits, portals, editor inspectors) get extras as a
 * KDL subtree instead of parsing JSON themselves. Object member order is
 * preserved, so the conversion is deterministic. */
#include "assets_internal.h"

#include <stdlib.h>

typedef struct JsonParser {
    const char *p, *end;
    KlyKdlDoc *doc;
    KlyStrBuf scratch;
    int depth;
    bool failed;
} JsonParser;

static void skip_ws(JsonParser *j) {
    while (j->p < j->end && (*j->p == ' ' || *j->p == '\t' || *j->p == '\n' || *j->p == '\r')) j->p++;
}

static bool expect(JsonParser *j, char c) {
    skip_ws(j);
    if (j->p < j->end && *j->p == c) {
        j->p++;
        return true;
    }
    j->failed = true;
    return false;
}

static void append_utf8(KlyStrBuf *sb, uint32_t cp) {
    if (cp < 0x80) {
        kly_sb_append_char(sb, (char)cp);
    } else if (cp < 0x800) {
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

static bool hex4(JsonParser *j, uint32_t *out) {
    if (j->end - j->p < 4) return false;
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
        char c = *j->p++;
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (uint32_t)(c - 'A' + 10);
        else return false;
    }
    *out = v;
    return true;
}

/* Parses a string into j->scratch (cleared first). */
static bool parse_string(JsonParser *j) {
    kly_sb_clear(&j->scratch);
    kly_sb_append(&j->scratch, KLY_STR(""));
    if (!expect(j, '"')) return false;
    while (j->p < j->end && *j->p != '"') {
        char c = *j->p++;
        if (c != '\\') {
            kly_sb_append_char(&j->scratch, c);
            continue;
        }
        if (j->p >= j->end) break;
        char e = *j->p++;
        switch (e) {
        case '"': kly_sb_append_char(&j->scratch, '"'); break;
        case '\\': kly_sb_append_char(&j->scratch, '\\'); break;
        case '/': kly_sb_append_char(&j->scratch, '/'); break;
        case 'b': kly_sb_append_char(&j->scratch, '\b'); break;
        case 'f': kly_sb_append_char(&j->scratch, '\f'); break;
        case 'n': kly_sb_append_char(&j->scratch, '\n'); break;
        case 'r': kly_sb_append_char(&j->scratch, '\r'); break;
        case 't': kly_sb_append_char(&j->scratch, '\t'); break;
        case 'u': {
            uint32_t cp;
            if (!hex4(j, &cp)) return j->failed = true, false;
            if (cp >= 0xD800 && cp < 0xDC00 && j->end - j->p >= 6 && j->p[0] == '\\' && j->p[1] == 'u') {
                uint32_t lo;
                j->p += 2;
                if (!hex4(j, &lo) || lo < 0xDC00 || lo > 0xDFFF) return j->failed = true, false;
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            }
            append_utf8(&j->scratch, cp);
            break;
        }
        default: return j->failed = true, false;
        }
    }
    if (j->p >= j->end) return j->failed = true, false;
    j->p++;
    return true;
}

static bool literal(JsonParser *j, const char *word) {
    size_t n = strlen(word);
    if ((size_t)(j->end - j->p) >= n && memcmp(j->p, word, n) == 0) {
        j->p += n;
        return true;
    }
    return false;
}

/* Scalar into v; returns false if the next value isn't a scalar. */
static bool parse_scalar(JsonParser *j, KlyKdlValue *v) {
    skip_ws(j);
    if (j->p >= j->end) return false;
    char c = *j->p;
    if (c == '"') {
        if (!parse_string(j)) return false;
        *v = kly_kdl_str(j->doc, kly_sb_cstr(&j->scratch));
        return true;
    }
    if (literal(j, "true")) return *v = kly_kdl_bool(true), true;
    if (literal(j, "false")) return *v = kly_kdl_bool(false), true;
    if (literal(j, "null")) return *v = kly_kdl_null(), true;
    if (c == '-' || (c >= '0' && c <= '9')) {
        const char *s = j->p;
        bool is_float = false;
        while (j->p < j->end && strchr("+-0123456789.eE", *j->p)) {
            if (*j->p == '.' || *j->p == 'e' || *j->p == 'E') is_float = true;
            j->p++;
        }
        char buf[64];
        size_t n = (size_t)(j->p - s);
        if (n >= sizeof buf) return j->failed = true, false;
        memcpy(buf, s, n);
        buf[n] = 0;
        char *endp;
        if (!is_float) {
            long long i = strtoll(buf, &endp, 10);
            if (*endp == 0) return *v = kly_kdl_int(i), true;
        }
        double f = strtod(buf, &endp);
        if (*endp != 0) return j->failed = true, false;
        *v = kly_kdl_float(f);
        return true;
    }
    return false;
}

static void parse_value(JsonParser *j, KlyKdlNode *parent, const char *name);

static void parse_object_members(JsonParser *j, KlyKdlNode *node) {
    if (!expect(j, '{')) return;
    skip_ws(j);
    if (j->p < j->end && *j->p == '}') {
        j->p++;
        return;
    }
    for (;;) {
        skip_ws(j);
        if (!parse_string(j)) return;
        char *key = kly_strdup(kly_sb_cstr(&j->scratch));
        if (expect(j, ':')) parse_value(j, node, key);
        kly_free(key);
        if (j->failed) return;
        skip_ws(j);
        if (j->p < j->end && *j->p == ',') {
            j->p++;
            continue;
        }
        expect(j, '}');
        return;
    }
}

/* Arrays of scalars become arguments; anything else becomes "-" children. */
static void parse_array(JsonParser *j, KlyKdlNode *node) {
    if (!expect(j, '[')) return;
    skip_ws(j);
    if (j->p < j->end && *j->p == ']') {
        j->p++;
        return;
    }
    for (;;) {
        KlyKdlValue v;
        const char *save = j->p;
        if (parse_scalar(j, &v)) {
            kly_kdl_arg(j->doc, node, v);
        } else {
            if (j->failed) return;
            j->p = save;
            parse_value(j, node, "-");
        }
        if (j->failed) return;
        skip_ws(j);
        if (j->p < j->end && *j->p == ',') {
            j->p++;
            continue;
        }
        expect(j, ']');
        return;
    }
}

static void parse_value(JsonParser *j, KlyKdlNode *parent, const char *name) {
    if (++j->depth > 64) {
        j->failed = true;
        return;
    }
    skip_ws(j);
    KlyKdlNode *node = kly_kdl_add(j->doc, parent, name);
    if (j->p < j->end && *j->p == '{') {
        parse_object_members(j, node);
    } else if (j->p < j->end && *j->p == '[') {
        parse_array(j, node);
    } else {
        KlyKdlValue v;
        if (parse_scalar(j, &v)) kly_kdl_arg(j->doc, node, v);
        else j->failed = true;
    }
    j->depth--;
}

bool kly_assets_json_to_kdl(const char *json, KlyKdlDoc *doc, KlyKdlNode *parent) {
    if (!json) return false;
    JsonParser j = { json, json + strlen(json), doc, { 0 }, 0, false };
    skip_ws(&j);
    if (j.p < j.end && *j.p == '{') parse_object_members(&j, parent);
    else parse_value(&j, parent, "value");
    skip_ws(&j);
    if (j.p != j.end) j.failed = true;
    kly_sb_free(&j.scratch);
    return !j.failed;
}
