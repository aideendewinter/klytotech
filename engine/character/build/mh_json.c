/* A minimal JSON reader for MakeHuman's skeleton, weight and modifier
 * files: objects keep their members in file order, numbers stay decimal
 * (MhNum). Strict enough to reject malformed input; depth limited. */
#include "mh_build.h"

#include <string.h>

typedef struct JP {
    const char *p, *end;
    int depth;
} JP;

static void skip_ws(JP *s) {
    while (s->p < s->end && (*s->p == ' ' || *s->p == '\t' || *s->p == '\n' || *s->p == '\r')) s->p++;
}

typedef KlyVec(char) CharVec;

static void put_utf8(CharVec *o, uint32_t c) {
    if (c < 0x80) {
        kly_vec_push(o, (char)c);
    } else if (c < 0x800) {
        kly_vec_push(o, (char)(0xc0 | (c >> 6)));
        kly_vec_push(o, (char)(0x80 | (c & 0x3f)));
    } else if (c < 0x10000) {
        kly_vec_push(o, (char)(0xe0 | (c >> 12)));
        kly_vec_push(o, (char)(0x80 | ((c >> 6) & 0x3f)));
        kly_vec_push(o, (char)(0x80 | (c & 0x3f)));
    } else {
        kly_vec_push(o, (char)(0xf0 | (c >> 18)));
        kly_vec_push(o, (char)(0x80 | ((c >> 12) & 0x3f)));
        kly_vec_push(o, (char)(0x80 | ((c >> 6) & 0x3f)));
        kly_vec_push(o, (char)(0x80 | (c & 0x3f)));
    }
}

static bool hex4(JP *s, uint32_t *out) {
    if (s->end - s->p < 4) return false;
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
        char c = *s->p++;
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (uint32_t)(c - 'A' + 10);
        else return false;
    }
    *out = v;
    return true;
}

static char *parse_str(JP *s) {
    if (s->p >= s->end || *s->p != '"') return NULL;
    s->p++;
    CharVec o = { 0 };
    while (s->p < s->end && *s->p != '"') {
        unsigned char c = (unsigned char)*s->p++;
        if (c < 0x20) goto fail;
        if (c != '\\') {
            kly_vec_push(&o, (char)c);
            continue;
        }
        if (s->p >= s->end) goto fail;
        char e = *s->p++;
        switch (e) {
        case '"': kly_vec_push(&o, '"'); break;
        case '\\': kly_vec_push(&o, '\\'); break;
        case '/': kly_vec_push(&o, '/'); break;
        case 'b': kly_vec_push(&o, '\b'); break;
        case 'f': kly_vec_push(&o, '\f'); break;
        case 'n': kly_vec_push(&o, '\n'); break;
        case 'r': kly_vec_push(&o, '\r'); break;
        case 't': kly_vec_push(&o, '\t'); break;
        case 'u': {
            uint32_t u;
            if (!hex4(s, &u)) goto fail;
            if (u >= 0xd800 && u < 0xdc00) {
                uint32_t lo;
                if (s->end - s->p < 2 || s->p[0] != '\\' || s->p[1] != 'u') goto fail;
                s->p += 2;
                if (!hex4(s, &lo) || lo < 0xdc00 || lo >= 0xe000) goto fail;
                u = 0x10000 + ((u - 0xd800) << 10) + (lo - 0xdc00);
            } else if (u >= 0xdc00 && u < 0xe000) {
                goto fail;
            }
            put_utf8(&o, u);
            break;
        }
        default: goto fail;
        }
    }
    if (s->p >= s->end) goto fail;
    s->p++;
    kly_vec_push(&o, 0);
    return o.data;
fail:
    kly_vec_free(&o);
    return NULL;
}

static bool lit(JP *s, const char *w) {
    size_t n = strlen(w);
    if ((size_t)(s->end - s->p) < n || memcmp(s->p, w, n) != 0) return false;
    s->p += n;
    return true;
}

static bool parse_value(JP *s, MhJson *out);

static bool parse_items(JP *s, MhJson *out, bool obj) {
    KlyVec(MhJson) items = { 0 };
    KlyVec(char *) keys = { 0 };
    char close = obj ? '}' : ']';
    s->p++;
    skip_ws(s);
    if (s->p < s->end && *s->p == close) {
        s->p++;
        out->kind = obj ? MJ_OBJ : MJ_ARR;
        return true;
    }
    for (;;) {
        skip_ws(s);
        if (obj) {
            char *k = parse_str(s);
            if (!k) goto fail;
            kly_vec_push(&keys, k);
            skip_ws(s);
            if (s->p >= s->end || *s->p != ':') goto fail;
            s->p++;
        }
        MhJson v;
        memset(&v, 0, sizeof v);
        if (!parse_value(s, &v)) {
            mh_json_free(&v);
            goto fail;
        }
        kly_vec_push(&items, v);
        skip_ws(s);
        if (s->p < s->end && *s->p == ',') {
            s->p++;
            continue;
        }
        if (s->p < s->end && *s->p == close) {
            s->p++;
            break;
        }
        goto fail;
    }
    out->kind = obj ? MJ_OBJ : MJ_ARR;
    out->n = items.len;
    out->items = items.data;
    out->keys = keys.data;
    return true;
fail:
    for (uint32_t i = 0; i < items.len; ++i) mh_json_free(&items.data[i]);
    for (uint32_t i = 0; i < keys.len; ++i) kly_free(keys.data[i]);
    kly_vec_free(&items);
    kly_vec_free(&keys);
    return false;
}

static bool parse_value(JP *s, MhJson *out) {
    memset(out, 0, sizeof *out);
    skip_ws(s);
    if (s->p >= s->end) return false;
    char c = *s->p;
    if (c == '{' || c == '[') {
        if (++s->depth > 64) return false;
        bool ok = parse_items(s, out, c == '{');
        s->depth--;
        return ok;
    }
    if (c == '"') {
        out->str = parse_str(s);
        out->kind = MJ_STR;
        return out->str != NULL;
    }
    if (lit(s, "true")) {
        out->kind = MJ_BOOL, out->b = true;
        return true;
    }
    if (lit(s, "false")) {
        out->kind = MJ_BOOL;
        return true;
    }
    if (lit(s, "null")) {
        out->kind = MJ_NULL;
        return true;
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
        out->kind = MJ_NUM;
        return mh_parse_num(&s->p, s->end, &out->num);
    }
    return false;
}

bool mh_json_parse(const char *text, size_t len, MhJson *out) {
    JP s = { text, text + len, 0 };
    if (len >= 3 && (unsigned char)text[0] == 0xef && (unsigned char)text[1] == 0xbb && (unsigned char)text[2] == 0xbf)
        s.p += 3; /* a UTF-8 byte order mark */
    if (!parse_value(&s, out)) {
        mh_json_free(out);
        return false;
    }
    skip_ws(&s);
    if (s.p != s.end) {
        mh_json_free(out);
        return false;
    }
    return true;
}

void mh_json_free(MhJson *j) {
    if (!j) return;
    for (uint32_t i = 0; i < j->n; ++i) {
        mh_json_free(&j->items[i]);
        if (j->keys) kly_free(j->keys[i]);
    }
    kly_free(j->items);
    kly_free(j->keys);
    kly_free(j->str);
    memset(j, 0, sizeof *j);
}

const MhJson *mh_json_get(const MhJson *obj, const char *key) {
    if (!obj || obj->kind != MJ_OBJ) return NULL;
    for (uint32_t i = 0; i < obj->n; ++i)
        if (strcmp(obj->keys[i], key) == 0) return &obj->items[i];
    return NULL;
}
