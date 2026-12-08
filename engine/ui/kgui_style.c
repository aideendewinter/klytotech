/* kgui — style properties, .kstyle sheets, the cascade and transitions. */
#include "kgui_internal.h"
#include "kly/fs.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- enums ---- */

static const KlyEnumConst e_direction[] = { { "column", 0 }, { "row", 1 }, { "column-reverse", 2 }, { "row-reverse", 3 } };
static const KlyEnumConst e_wrap[] = { { "nowrap", 0 }, { "wrap", 1 } };
static const KlyEnumConst e_justify[] = { { "start", 0 }, { "end", 1 }, { "center", 2 },
                                          { "space-between", 3 }, { "space-around", 4 }, { "space-evenly", 5 } };
static const KlyEnumConst e_align[] = { { "auto", 0 }, { "start", 1 }, { "end", 2 }, { "center", 3 }, { "stretch", 4 } };
static const KlyEnumConst e_position[] = { { "relative", 0 }, { "absolute", 1 } };
static const KlyEnumConst e_overflow[] = { { "visible", 0 }, { "clip", 1 }, { "scroll-y", 2 }, { "scroll-x", 3 } };
static const KlyEnumConst e_text_align[] = { { "start", 0 }, { "center", 1 }, { "end", 2 }, { "left", 3 }, { "right", 4 } };
static const KlyEnumConst e_easing[] = { { "linear", 0 }, { "ease-in", 1 }, { "ease-out", 2 }, { "ease-in-out", 3 } };

#define ENUM_DESC(N, c) { .name = #N, .kind = KLY_KIND_ENUM, .constants = (c), .constant_count = KLY_ARRAY_COUNT(c), .underlying = KLY_TYPE_U8 }
static const KlyTypeDesc enum_descs[] = {
    ENUM_DESC(KlyGuiDirection, e_direction), ENUM_DESC(KlyGuiWrap, e_wrap),
    ENUM_DESC(KlyGuiJustify, e_justify),     ENUM_DESC(KlyGuiAlign, e_align),
    ENUM_DESC(KlyGuiPosition, e_position),   ENUM_DESC(KlyGuiOverflow, e_overflow),
    ENUM_DESC(KlyGuiTextAlign, e_text_align), ENUM_DESC(KlyGuiEasing, e_easing),
};

static const KlyFieldDesc len_fields[] = {
    { .name = "value", .type = KLY_TYPE_F32, .offset = offsetof(KlyGuiLen, value) },
    { .name = "unit", .type = KLY_TYPE_U8, .offset = offsetof(KlyGuiLen, unit) },
};
static const KlyTypeDesc len_desc = { .name = "KlyGuiLen", .kind = KLY_KIND_STRUCT, .size = sizeof(KlyGuiLen),
                                      .align = _Alignof(KlyGuiLen), .fields = len_fields, .field_count = 2 };

/* ---- property table ---- */

typedef enum PKind { PK_FLOAT, PK_LEN, PK_COLOR, PK_BOOL, PK_FONT, PK_MASK, PK_ENUM } PKind;

typedef struct PropInfo {
    const char *name;
    PKind kind;
    uint32_t offset;
    const KlyEnumConst *consts;
    uint32_t const_count;
    const char *type_name;  /* reflection: enum or KlyGuiLen */
    KlyTypeId type;         /* reflection: builtin */
} PropInfo;

#define PK_OF_FLOAT PK_FLOAT, NULL, 0, NULL, KLY_TYPE_F32
#define PK_OF_LEN PK_LEN, NULL, 0, "KlyGuiLen", 0
#define PK_OF_COLOR PK_COLOR, NULL, 0, NULL, KLY_TYPE_U32
#define PK_OF_BOOL PK_BOOL, NULL, 0, NULL, KLY_TYPE_BOOL
#define PK_OF_FONT PK_FONT, NULL, 0, NULL, KLY_TYPE_U32
#define PK_OF_MASK PK_MASK, NULL, 0, NULL, KLY_TYPE_U64
#define PK_OF_ENUM_KlyGuiDirection PK_ENUM, e_direction, KLY_ARRAY_COUNT(e_direction), "KlyGuiDirection", 0
#define PK_OF_ENUM_KlyGuiWrap PK_ENUM, e_wrap, KLY_ARRAY_COUNT(e_wrap), "KlyGuiWrap", 0
#define PK_OF_ENUM_KlyGuiJustify PK_ENUM, e_justify, KLY_ARRAY_COUNT(e_justify), "KlyGuiJustify", 0
#define PK_OF_ENUM_KlyGuiAlign PK_ENUM, e_align, KLY_ARRAY_COUNT(e_align), "KlyGuiAlign", 0
#define PK_OF_ENUM_KlyGuiPosition PK_ENUM, e_position, KLY_ARRAY_COUNT(e_position), "KlyGuiPosition", 0
#define PK_OF_ENUM_KlyGuiOverflow PK_ENUM, e_overflow, KLY_ARRAY_COUNT(e_overflow), "KlyGuiOverflow", 0
#define PK_OF_ENUM_KlyGuiTextAlign PK_ENUM, e_text_align, KLY_ARRAY_COUNT(e_text_align), "KlyGuiTextAlign", 0
#define PK_OF_ENUM_KlyGuiEasing PK_ENUM, e_easing, KLY_ARRAY_COUNT(e_easing), "KlyGuiEasing", 0
#define PROP_INFO_(E, f, nm, k, i) PROP_INFO2_(nm, offsetof(KlyGuiStyle, f), KLY_CONCAT(PK_OF_, k))
#define PROP_INFO2_(nm, off, ...) PROP_INFO3_(nm, off, __VA_ARGS__)
#define PROP_INFO3_(nm, off, pk, c, cc, tn, t) { nm, pk, (uint32_t)(off), c, (uint32_t)(cc), tn, t },

static const PropInfo g_props[KLY_GUI_PROP_COUNT] = { KLY_GUI_PROPS(PROP_INFO_) };

const char *kly_gui_prop_name(KlyGuiProp p) { return (unsigned)p < KLY_GUI_PROP_COUNT ? g_props[p].name : "?"; }

bool kly_gui_prop_from_name(const char *name, KlyGuiProp *out) {
    for (int i = 0; i < KLY_GUI_PROP_COUNT; ++i)
        if (strcmp(g_props[i].name, name) == 0) {
            *out = (KlyGuiProp)i;
            return true;
        }
    return false;
}

uint32_t kly_gui_prop_values(KlyGuiProp p, const char **names, uint32_t cap) {
    if ((unsigned)p >= KLY_GUI_PROP_COUNT || g_props[p].kind != PK_ENUM) return 0;
    const PropInfo *pi = &g_props[p];
    for (uint32_t i = 0; i < pi->const_count && i < cap; ++i) names[i] = pi->consts[i].name;
    return pi->const_count;
}

const char *gui_enum_name(KlyGuiProp p, int v) {
    const PropInfo *pi = &g_props[p];
    for (uint32_t i = 0; i < pi->const_count; ++i)
        if (pi->consts[i].value == v) return pi->consts[i].name;
    return "?";
}

/* Reflection of KlyGuiStyle, generated from the same table. */
static KlyFieldDesc g_style_fields[KLY_GUI_PROP_COUNT + 1];
static KlyTypeDesc g_style_desc;

const KlyTypeDesc *gui_style_desc(void) {
    if (!g_style_desc.name) {
        g_style_fields[0] = (KlyFieldDesc){ .name = "set", .type = KLY_TYPE_U64, .offset = offsetof(KlyGuiStyle, set) };
        /* Field names are the C member names. */
        static const char *const names[] = {
#define PROP_CNAME_(E, f, nm, k, i) #f,
            KLY_GUI_PROPS(PROP_CNAME_)
#undef PROP_CNAME_
        };
        for (int i = 0; i < KLY_GUI_PROP_COUNT; ++i) {
            const PropInfo *pi = &g_props[i];
            g_style_fields[i + 1] = (KlyFieldDesc){ .name = names[i], .type = pi->type, .type_name = pi->type_name,
                                                    .offset = pi->offset, .color = pi->kind == PK_COLOR };
        }
        g_style_desc = (KlyTypeDesc){ .name = "KlyGuiStyle", .kind = KLY_KIND_STRUCT, .size = sizeof(KlyGuiStyle),
                                      .align = _Alignof(KlyGuiStyle), .fields = g_style_fields,
                                      .field_count = KLY_GUI_PROP_COUNT + 1 };
    }
    return &g_style_desc;
}

void gui_register_style_types(KlyTypeRegistry *types) {
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(enum_descs); ++i)
        if (!kly_types_find(types, enum_descs[i].name)) kly_types_register(types, &enum_descs[i]);
    if (!kly_types_find(types, len_desc.name)) kly_types_register(types, &len_desc);
}

static KlyGuiStyle g_defaults;

const KlyGuiStyle *kly_gui_style_defaults(void) {
    if (!g_defaults.set) {
        KlyGuiStyle d = { 0 };
        d.set = ~0ull >> (64 - KLY_GUI_PROP_COUNT);
        d.direction = KLY_GUI_COLUMN;
        d.align_items = KLY_GUI_ALIGN_STRETCH;
        d.align_self = KLY_GUI_ALIGN_AUTO;
        d.shrink = 1;
        d.color = 0xFFFFFFFFu;
        d.accent = 0x4C8DFFFFu;
        d.tint = 0xFFFFFFFFu;
        d.opacity = 1;
        d.font_size = 16;
        d.line_height = 1.2f;
        d.text_wrap = true;
        g_defaults = d; /* idempotent: concurrent first calls write identical bytes */
    }
    return &g_defaults;
}

void kly_gui_style_apply(KlyGuiStyle *dst, const KlyGuiStyle *src) {
    uint64_t set = src->set;
    for (int i = 0; i < KLY_GUI_PROP_COUNT; ++i) {
        if (!(set & KLY_GUI_BIT(i))) continue;
        const PropInfo *pi = &g_props[i];
        size_t sz = pi->kind == PK_LEN ? sizeof(KlyGuiLen)
                    : pi->kind == PK_MASK ? sizeof(uint64_t)
                    : pi->kind == PK_ENUM || pi->kind == PK_BOOL ? 1 : 4;
        memcpy((char *)dst + pi->offset, (const char *)src + pi->offset, sz);
    }
    dst->set |= set;
}

/* ---- value parsing ---- */

typedef struct Tok {
    bool is_num;
    double num;
    KlyStr str;
    const KlyKdlValue *v; /* source (bools, ints) */
} Tok;

#define MAX_TOKS 8

static bool tok_sep(char c) { return c == ' ' || c == '\t' || c == ','; }

/* Splits string values at spaces and commas. A part in single or double
 * quotes is one token without its quotes ("'Noto Sans' 14"); an unclosed
 * quote runs to the end of the value. */
static uint32_t tokenize(const KlyKdlValue *values, uint32_t count, Tok *out) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < count && n < MAX_TOKS; ++i) {
        const KlyKdlValue *v = &values[i];
        if (v->type == KLY_KDL_STRING) {
            const char *p = v->s;
            while (*p && n < MAX_TOKS) {
                while (tok_sep(*p)) p++;
                if (!*p) break;
                const char *s = p;
                if (*p == '"' || *p == '\'') {
                    char q = *p++;
                    s = p;
                    while (*p && *p != q) p++;
                    out[n++] = (Tok){ false, 0, { s, (size_t)(p - s) }, v };
                    if (*p) p++;
                    continue;
                }
                while (*p && !tok_sep(*p)) p++;
                out[n++] = (Tok){ false, 0, { s, (size_t)(p - s) }, v };
            }
        } else {
            out[n++] = (Tok){ kly_kdl_is_number(v), kly_kdl_as_float(v, 0), { NULL, 0 }, v };
        }
    }
    return n;
}

static bool tok_eq(const Tok *t, const char *s) { return t->str.ptr && kly_str_eq_c(t->str, s); }

static bool tok_number(const Tok *t, double *out, KlyStr *suffix) {
    if (t->is_num) {
        *out = t->num;
        if (suffix) *suffix = (KlyStr){ "", 0 };
        return true;
    }
    if (!t->str.ptr) return false;
    char buf[64];
    if (t->str.len >= sizeof buf) return false;
    memcpy(buf, t->str.ptr, t->str.len);
    buf[t->str.len] = 0;
    char *end;
    double d = strtod(buf, &end);
    if (end == buf) return false;
    if (suffix) *suffix = (KlyStr){ t->str.ptr + (end - buf), t->str.len - (size_t)(end - buf) };
    else if (*end) return false;
    *out = d;
    return true;
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool parse_color(const Tok *t, uint32_t *out) {
    if (t->is_num) {
        *out = (uint32_t)kly_kdl_as_uint(t->v, 0);
        return true;
    }
    if (!t->str.ptr) return false;
    if (tok_eq(t, "transparent") || tok_eq(t, "none")) { *out = 0; return true; }
    if (tok_eq(t, "white")) { *out = 0xFFFFFFFFu; return true; }
    if (tok_eq(t, "black")) { *out = 0x000000FFu; return true; }
    KlyStr s = t->str;
    if (s.len < 2 || s.ptr[0] != '#') return false;
    uint32_t digits = (uint32_t)s.len - 1, v = 0;
    for (uint32_t i = 0; i < digits; ++i) {
        int h = hexval(s.ptr[1 + i]);
        if (h < 0) return false;
        v = v << 4 | (uint32_t)h;
    }
    switch (digits) {
    case 3: /* #rgb */
        *out = ((v >> 8 & 0xF) * 0x11u) << 24 | ((v >> 4 & 0xF) * 0x11u) << 16 | ((v & 0xF) * 0x11u) << 8 | 0xFFu;
        return true;
    case 4: /* #rgba */
        *out = ((v >> 12 & 0xF) * 0x11u) << 24 | ((v >> 8 & 0xF) * 0x11u) << 16 | ((v >> 4 & 0xF) * 0x11u) << 8 |
               (v & 0xF) * 0x11u;
        return true;
    case 6: *out = v << 8 | 0xFFu; return true;
    case 8: *out = v; return true;
    default: return false;
    }
}

static bool parse_len(const Tok *t, KlyGuiLen *out) {
    if (tok_eq(t, "auto")) {
        *out = kly_gui_auto();
        return true;
    }
    double d;
    KlyStr suffix;
    if (!tok_number(t, &d, &suffix)) return false;
    if (suffix.len == 0 || kly_str_eq_c(suffix, "px")) *out = kly_gui_px((float)d);
    else if (kly_str_eq_c(suffix, "%")) *out = kly_gui_pct((float)d);
    else return false;
    return true;
}

static bool parse_one(KlyGuiStyle *s, int p, const Tok *t, char *err, size_t cap) {
    const PropInfo *pi = &g_props[p];
    char *dst = (char *)s + pi->offset;
    bool ok = false;
    switch (pi->kind) {
    case PK_FLOAT: {
        double d;
        if ((ok = tok_number(t, &d, NULL))) *(float *)dst = (float)d;
        break;
    }
    case PK_LEN: ok = parse_len(t, (KlyGuiLen *)dst); break;
    case PK_COLOR: ok = parse_color(t, (uint32_t *)dst); break;
    case PK_BOOL:
        if (t->v && t->v->type == KLY_KDL_BOOL) { *(bool *)dst = t->v->b; ok = true; }
        else if (tok_eq(t, "true") || tok_eq(t, "on")) { *(bool *)dst = true; ok = true; }
        else if (tok_eq(t, "false") || tok_eq(t, "off")) { *(bool *)dst = false; ok = true; }
        break;
    case PK_FONT:
        if (t->str.ptr) {
            *(uint32_t *)dst = tok_eq(t, "default") ? 0 : (uint32_t)kly_hash_str(t->str);
            ok = true;
        }
        break;
    case PK_ENUM:
        for (uint32_t i = 0; i < pi->const_count && t->str.ptr; ++i)
            if (tok_eq(t, pi->consts[i].name)) {
                *(uint8_t *)dst = (uint8_t)pi->consts[i].value;
                ok = true;
            }
        break;
    case PK_MASK: ok = false; break; /* handled by the caller */
    }
    if (ok) s->set |= KLY_GUI_BIT(p);
    else if (err) {
        if (t->str.ptr) snprintf(err, cap, "invalid value '" KLY_STR_FMT "' for %s", KLY_STR_ARG(t->str), pi->name);
        else snprintf(err, cap, "invalid value for %s", pi->name);
    }
    return ok;
}

static bool parse_box(KlyGuiStyle *s, int first, const Tok *t, uint32_t n, char *err, size_t cap) {
    /* first is the LEFT property; order in the struct: left, top, right, bottom. CSS order: top right bottom left. */
    const Tok *top, *right, *bottom, *left;
    switch (n) {
    case 1: top = right = bottom = left = &t[0]; break;
    case 2: top = bottom = &t[0]; right = left = &t[1]; break;
    case 3: top = &t[0]; right = left = &t[1]; bottom = &t[2]; break;
    case 4: top = &t[0]; right = &t[1]; bottom = &t[2]; left = &t[3]; break;
    default: snprintf(err, cap, "expected 1 to 4 values"); return false;
    }
    return parse_one(s, first, left, err, cap) && parse_one(s, first + 1, top, err, cap) &&
           parse_one(s, first + 2, right, err, cap) && parse_one(s, first + 3, bottom, err, cap);
}

/* Font names may contain spaces: a font property given one string takes it
 * whole (trimmed, surrounding quotes removed), "Noto Sans" included. */
static bool font_value(const char *name, const KlyKdlValue *values, uint32_t count, KlyStr *out) {
    KlyGuiProp p;
    if (count != 1 || values[0].type != KLY_KDL_STRING || !kly_gui_prop_from_name(name, &p) ||
        g_props[p].kind != PK_FONT)
        return false;
    const char *s = values[0].s, *e = s + strlen(s);
    while (s < e && tok_sep(*s)) s++;
    while (e > s && tok_sep(e[-1])) e--;
    if (e - s >= 2 && (*s == '"' || *s == '\'') && e[-1] == *s) {
        s++;
        e--;
    }
    *out = (KlyStr){ s, (size_t)(e - s) };
    return true;
}

bool kly_gui_style_parse(KlyGuiStyle *style, const char *name, const KlyKdlValue *values, uint32_t count,
                         char *err, size_t err_cap) {
    char dummy[8];
    if (!err) {
        err = dummy;
        err_cap = sizeof dummy;
    }
    Tok t[MAX_TOKS];
    KlyStr font;
    uint32_t n;
    if (font_value(name, values, count, &font)) {
        t[0] = (Tok){ false, 0, font, &values[0] };
        n = font.len ? 1 : 0;
    } else {
        n = tokenize(values, count, t);
    }
    if (n == 0) {
        snprintf(err, err_cap, "%s: missing value", name);
        return false;
    }
    if (strcmp(name, "padding") == 0) return parse_box(style, KLY_GUI_P_PADDING_LEFT, t, n, err, err_cap);
    if (strcmp(name, "margin") == 0) return parse_box(style, KLY_GUI_P_MARGIN_LEFT, t, n, err, err_cap);
    if (strcmp(name, "inset") == 0) return parse_box(style, KLY_GUI_P_LEFT, t, n, err, err_cap);
    if (strcmp(name, "size") == 0 && n == 2)
        return parse_one(style, KLY_GUI_P_WIDTH, &t[0], err, err_cap) &&
               parse_one(style, KLY_GUI_P_HEIGHT, &t[1], err, err_cap);
    KlyGuiProp p;
    if (!kly_gui_prop_from_name(name, &p)) {
        snprintf(err, err_cap, "unknown property '%s'", name);
        return false;
    }
    if (p == KLY_GUI_P_TRANSITION) {
        /* transition "background color" [duration] [easing] */
        uint64_t mask = 0;
        for (uint32_t i = 0; i < n; ++i) {
            double d;
            KlyGuiProp q;
            char nb[64];
            if (tok_number(&t[i], &d, NULL)) {
                style->transition_duration = (float)d;
                style->set |= KLY_GUI_BIT(KLY_GUI_P_TRANSITION_DURATION);
                continue;
            }
            if (!t[i].str.ptr || t[i].str.len >= sizeof nb) goto bad;
            memcpy(nb, t[i].str.ptr, t[i].str.len);
            nb[t[i].str.len] = 0;
            if (strcmp(nb, "all") == 0) mask |= VISUAL_PROPS;
            else if (strcmp(nb, "none") == 0) mask = 0;
            else if (kly_gui_prop_from_name(nb, &q) && (VISUAL_PROPS & KLY_GUI_BIT(q))) mask |= KLY_GUI_BIT(q);
            else if (parse_one(style, KLY_GUI_P_TRANSITION_EASING, &t[i], NULL, 0)) continue;
            else goto bad;
        }
        style->transition = mask;
        style->set |= KLY_GUI_BIT(KLY_GUI_P_TRANSITION);
        return true;
    bad:
        snprintf(err, err_cap, "transition: '" KLY_STR_FMT "' is not a tweenable property", KLY_STR_ARG(t[0].str));
        return false;
    }
    if (n != 1) {
        snprintf(err, err_cap, "%s takes one value", name);
        return false;
    }
    return parse_one(style, (int)p, &t[0], err, err_cap);
}

void gui_note_font(KlyGuiCtx *ctx, KlyStr name) {
    if (!name.len || kly_str_eq_c(name, "default")) return;
    uint64_t h = (uint32_t)kly_hash_str(name);
    if (!kly_map_has(&ctx->font_names, h)) kly_map_set(&ctx->font_names, h, (uint64_t)(uintptr_t)gui_intern(ctx, name));
}

bool gui_parse_prop(KlyGuiCtx *ctx, KlyGuiStyle *style, const char *name, const KlyKdlValue *values,
                    uint32_t count, char *err, size_t err_cap) {
    if (!kly_gui_style_parse(style, name, values, count, err, err_cap)) return false;
    KlyStr font;
    if (font_value(name, values, count, &font)) gui_note_font(ctx, font);
    return true;
}

uint32_t gui_font_id(KlyGuiCtx *ctx, uint32_t name_hash) {
    if (!name_hash) return ctx->fonts.find ? ctx->fonts.find(ctx->fonts.user, NULL) : 0;
    uint64_t v;
    if (kly_map_get(&ctx->font_ids, name_hash, &v)) return (uint32_t)(v - 1);
    const char *name = (const char *)(uintptr_t)kly_map_get_or(&ctx->font_names, name_hash, 0);
    uint32_t id = ctx->fonts.find ? ctx->fonts.find(ctx->fonts.user, name) : 0;
    kly_map_set(&ctx->font_ids, name_hash, (uint64_t)id + 1);
    return id;
}

/* ---- selectors ---- */

static uint32_t state_bit(KlyStr s) {
    static const char *const names[] = { "hover", "focus", "pressed", "disabled", "checked", "selected" };
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(names); ++i)
        if (kly_str_eq_c(s, names[i])) return 1u << i;
    return 0;
}

static bool sel_char(char c) { return c && c != '.' && c != '#' && c != ':' && c != ' ' && c != '\t'; }

static bool parse_compound(KlyGuiCtx *ctx, Sheet *sh, const char **pp, Compound *out, char *err, size_t cap) {
    const char *p = *pp;
    memset(out, 0, sizeof *out);
    out->kind = -1;
    KlyVec(const char *) classes = { 0 };
    if (*p == '*') {
        p++;
    } else if (sel_char(*p)) {
        const char *s = p;
        while (sel_char(*p)) p++;
        char nb[32];
        size_t len = (size_t)(p - s);
        KlyGuiKind k;
        if (len >= sizeof nb) goto bad_type;
        memcpy(nb, s, len);
        nb[len] = 0;
        if (!kly_gui_kind_from_name(nb, &k)) {
        bad_type:
            snprintf(err, cap, "unknown node type '%.*s'", (int)len, s);
            kly_vec_free(&classes);
            return false;
        }
        out->kind = (int32_t)k;
    }
    while (*p == '.' || *p == '#' || *p == ':') {
        char c = *p++;
        const char *s = p;
        while (sel_char(*p)) p++;
        KlyStr name = { s, (size_t)(p - s) };
        if (!name.len) {
            snprintf(err, cap, "empty name after '%c'", c);
            kly_vec_free(&classes);
            return false;
        }
        if (c == '.') kly_vec_push(&classes, gui_intern(ctx, name));
        else if (c == '#') out->id = gui_intern(ctx, name);
        else {
            uint32_t b = state_bit(name);
            if (!b) {
                snprintf(err, cap, "unknown state ':" KLY_STR_FMT "'", KLY_STR_ARG(name));
                kly_vec_free(&classes);
                return false;
            }
            out->states |= b;
        }
    }
    if (classes.len) {
        out->classes = KLY_ARENA_ARRAY(&sh->arena, const char *, classes.len);
        memcpy(out->classes, classes.data, sizeof(char *) * classes.len);
        out->class_count = classes.len;
    }
    kly_vec_free(&classes);
    if (p == *pp) {
        snprintf(err, cap, "expected a selector at '%s'", p);
        return false;
    }
    *pp = p;
    return true;
}

static uint32_t popcount32(uint32_t x) {
    uint32_t c = 0;
    for (; x; x &= x - 1) c++;
    return c;
}

static bool parse_selector(KlyGuiCtx *ctx, Sheet *sh, const char *sel, Rule *r, char *err, size_t cap) {
    Compound parts[16];
    uint32_t n = 0;
    const char *p = sel;
    for (;;) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (n == KLY_ARRAY_COUNT(parts)) {
            snprintf(err, cap, "selector too long");
            return false;
        }
        if (!parse_compound(ctx, sh, &p, &parts[n], err, cap)) return false;
        n++;
        if (*p && *p != ' ' && *p != '\t') {
            snprintf(err, cap, "unexpected '%c' in selector", *p);
            return false;
        }
    }
    if (!n) {
        snprintf(err, cap, "empty selector");
        return false;
    }
    uint32_t ids = 0, cls = 0, types = 0;
    for (uint32_t i = 0; i < n; ++i) {
        ids += parts[i].id != NULL;
        cls += parts[i].class_count + popcount32(parts[i].states);
        types += parts[i].kind >= 0;
    }
    r->parts = KLY_ARENA_ARRAY(&sh->arena, Compound, n);
    memcpy(r->parts, parts, sizeof(Compound) * n);
    r->part_count = n;
    r->specificity = KLY_MIN(ids, 1023u) << 20 | KLY_MIN(cls, 1023u) << 10 | KLY_MIN(types, 1023u);
    return true;
}

/* ---- sheets ---- */

static void sheet_free(Sheet *sh) {
    kly_arena_free(&sh->arena);
    kly_vec_free(&sh->rules);
    kly_free(sh->name);
    kly_free(sh);
}

static bool sheet_parse(KlyGuiCtx *ctx, Sheet *sh, KlyStr text) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    bool ok = kly_kdl_parse(&doc, text);
    if (!ok) {
        kly_log_error("kgui: %s:%u: %s", sh->name, doc.error_line, doc.error);
        kly_kdl_free(&doc);
        return false;
    }
    char err[192];
    kly_kdl_foreach_child(&doc.root, node) {
        if (strcmp(node->name, "style") != 0) {
            kly_log_error("kgui: %s:%u: expected 'style', got '%s'", sh->name, node->line, node->name);
            ok = false;
            break;
        }
        const char *sel = kly_kdl_as_str(kly_kdl_get_arg(node, 0), NULL);
        Rule r = { 0 };
        if (!sel || !parse_selector(ctx, sh, sel, &r, err, sizeof err)) {
            kly_log_error("kgui: %s:%u: %s", sh->name, node->line, sel ? err : "style needs a selector");
            ok = false;
            break;
        }
        for (const KlyKdlEntry *en = node->entries; en && ok; en = en->next) {
            if (!en->key) continue;
            if (!gui_parse_prop(ctx, &r.style, en->key, &en->value, 1, err, sizeof err)) {
                kly_log_error("kgui: %s:%u: %s", sh->name, node->line, err);
                ok = false;
            }
        }
        kly_kdl_foreach_child(node, pn) {
            if (!ok) break;
            KlyKdlValue vals[MAX_TOKS];
            uint32_t nv = 0;
            for (const KlyKdlEntry *en = pn->entries; en && nv < MAX_TOKS; en = en->next)
                if (!en->key) vals[nv++] = en->value;
            if (!gui_parse_prop(ctx, &r.style, pn->name, vals, nv, err, sizeof err)) {
                kly_log_error("kgui: %s:%u: %s", sh->name, pn->line, err);
                ok = false;
            }
        }
        if (!ok) break;
        kly_vec_push(&sh->rules, r);
    }
    kly_kdl_free(&doc);
    return ok;
}

static void index_invalidate(KlyGuiCtx *ctx) {
    ctx->index.valid = false;
    for (uint32_t i = 0; i < ctx->roots.len; ++i) gui_mark_style_subtree(ctx, gui_rt(ctx, ctx->roots.data[i]));
}

KlyGuiSheetId kly_gui_load_style(KlyGuiCtx *ctx, KlyStr text, const char *name) {
    Sheet *sh = KLY_NEW(Sheet);
    sh->name = kly_strdup(name ? name : "<style>");
    kly_arena_init(&sh->arena, 4096);
    if (!sheet_parse(ctx, sh, text)) {
        sheet_free(sh);
        return 0;
    }
    sh->id = ctx->next_sheet_id++;
    kly_vec_push(&ctx->sheets, sh);
    index_invalidate(ctx);
    return sh->id;
}

KlyGuiSheetId kly_gui_load_style_file(KlyGuiCtx *ctx, const char *path) {
    size_t size;
    char *text = kly_fs_read(path, &size);
    if (!text) {
        kly_log_error("kgui: can't read %s", path);
        return 0;
    }
    KlyGuiSheetId id = kly_gui_load_style(ctx, (KlyStr){ text, size }, path);
    kly_free(text);
    return id;
}

bool kly_gui_reload_style(KlyGuiCtx *ctx, KlyGuiSheetId sheet, KlyStr text) {
    for (uint32_t i = 0; i < ctx->sheets.len; ++i) {
        Sheet *old = ctx->sheets.data[i];
        if (old->id != sheet) continue;
        Sheet *sh = KLY_NEW(Sheet);
        sh->name = kly_strdup(old->name);
        kly_arena_init(&sh->arena, 4096);
        if (!sheet_parse(ctx, sh, text)) {
            sheet_free(sh); /* keep the old rules on errors */
            return false;
        }
        sh->id = old->id;
        ctx->sheets.data[i] = sh;
        sheet_free(old);
        index_invalidate(ctx);
        return true;
    }
    return false;
}

void kly_gui_unload_style(KlyGuiCtx *ctx, KlyGuiSheetId sheet) {
    for (uint32_t i = 0; i < ctx->sheets.len; ++i)
        if (ctx->sheets.data[i]->id == sheet) {
            sheet_free(ctx->sheets.data[i]);
            kly_vec_remove_at(&ctx->sheets, i);
            index_invalidate(ctx);
            return;
        }
}

void gui_sheets_free(KlyGuiCtx *ctx) {
    for (uint32_t i = 0; i < ctx->sheets.len; ++i) sheet_free(ctx->sheets.data[i]);
    kly_vec_free(&ctx->sheets);
}

void gui_rule_index_free(RuleIndex *ri) {
    kly_vec_free(&ri->rules);
    kly_map_free(&ri->bucket_of);
    for (uint32_t i = 0; i < ri->buckets.len; ++i) kly_vec_free(&ri->buckets.data[i]);
    kly_vec_free(&ri->buckets);
    kly_vec_free(&ri->universal);
    kly_vec_free(&ri->desc_rules);
    memset(ri, 0, sizeof *ri);
}

/* Bucket keys for a rule's subject: id > first class > type > universal. */
static uint64_t key_id(const char *id) { return kly_hash_combine(1, (uint64_t)kly_hash_cstr(id)); }
static uint64_t key_class(const char *c) { return kly_hash_combine(2, (uint64_t)kly_hash_cstr(c)); }
static uint64_t key_kind(int32_t k) { return kly_hash_combine(3, (uint64_t)k); }

static void bucket_add(RuleIndex *ri, uint64_t key, uint32_t rule) {
    uint64_t b;
    if (!kly_map_get(&ri->bucket_of, key, &b)) {
        b = ri->buckets.len;
        kly_vec_push(&ri->buckets, (U32List){ 0 });
        kly_map_set(&ri->bucket_of, key, b);
    }
    kly_vec_push(&ri->buckets.data[b], rule);
}

static void index_build(KlyGuiCtx *ctx) {
    RuleIndex *ri = &ctx->index;
    gui_rule_index_free(ri);
    uint32_t seq = 0;
    for (uint32_t s = 0; s < ctx->sheets.len; ++s) {
        Sheet *sh = ctx->sheets.data[s];
        for (uint32_t r = 0; r < sh->rules.len; ++r) {
            Rule *rule = &sh->rules.data[r];
            rule->seq = seq++;
            uint32_t ri_idx = ri->rules.len;
            kly_vec_push(&ri->rules, (const Rule *)rule);
            if (rule->part_count > 1) {
                ri->descendant = true;
                rule->prefix_base = ri->prefix_bits;
                ri->prefix_bits += rule->part_count - 1;
                kly_vec_push(&ri->desc_rules, (const Rule *)rule);
            }
            const Compound *c = &rule->parts[rule->part_count - 1];
            if (c->id) bucket_add(ri, key_id(c->id), ri_idx);
            else if (c->class_count) bucket_add(ri, key_class(c->classes[0]), ri_idx);
            else if (c->kind >= 0) bucket_add(ri, key_kind(c->kind), ri_idx);
            else kly_vec_push(&ri->universal, ri_idx);
        }
    }
    ri->valid = true;
}

static bool compound_matches(const Compound *c, const NodeRt *n) {
    if (c->kind >= 0 && c->kind != n->kind) return false;
    if (c->id && c->id != n->id) return false;
    if ((n->state & c->states) != c->states) return false;
    for (uint32_t i = 0; i < c->class_count; ++i) {
        bool found = false;
        for (uint32_t k = 0; k < n->class_count && !found; ++k) found = n->classes[k] == c->classes[i];
        if (!found) return false;
    }
    return true;
}

static inline bool anc_bit(const NodeRt *n, uint32_t bit) {
    return n && bit / 64 < n->anc_words && (n->anc[bit / 64] >> (bit % 64)) & 1u;
}

/* The ancestor states of n from its parent's (styles are computed parents
 * first, and a change an ancestor's match depends on restyles its whole
 * subtree when descendant rules exist). Every combinator is "descendant",
 * so "some ordered chain of ancestors matches parts 0..j" is exactly what
 * the old right-to-left greedy walk decided, in O(prefixes) per node
 * instead of O(depth) per rule. */
static void compute_ancestor_states(const KlyGuiCtx *ctx, NodeRt *n, const NodeRt *parent) {
    const RuleIndex *ri = &ctx->index;
    uint32_t words = (ri->prefix_bits + 63) / 64;
    if (n->anc_words != words) {
        kly_free(n->anc);
        n->anc = words ? kly_alloc(sizeof(uint64_t) * words) : NULL;
        n->anc_words = words;
    }
    if (!words) return;
    for (uint32_t w = 0; w < words; ++w) n->anc[w] = parent && w < parent->anc_words ? parent->anc[w] : 0;
    for (uint32_t i = 0; i < ri->desc_rules.len; ++i) {
        const Rule *r = ri->desc_rules.data[i];
        for (uint32_t j = 0; j + 1 < r->part_count; ++j) {
            uint32_t bit = r->prefix_base + j;
            if (anc_bit(n, bit)) continue;
            if ((j == 0 || anc_bit(parent, bit - 1)) && compound_matches(&r->parts[j], n))
                n->anc[bit / 64] |= 1ull << (bit % 64);
        }
    }
}

static bool rule_matches(const KlyGuiCtx *ctx, const Rule *r, const NodeRt *n) {
    if (!compound_matches(&r->parts[r->part_count - 1], n)) return false;
    if (r->part_count == 1) return true;
    return anc_bit(gui_at(ctx, n->parent), r->prefix_base + r->part_count - 2);
}

static void collect_bucket(KlyGuiCtx *ctx, const U32List *b, const NodeRt *n) {
    for (uint32_t i = 0; b && i < b->len; ++i) {
        const Rule *r = ctx->index.rules.data[b->data[i]];
        if (rule_matches(ctx, r, n)) kly_vec_push(&ctx->scratch_rules, r);
    }
}

static const U32List *bucket_get(const RuleIndex *ri, uint64_t key) {
    uint64_t b;
    return kly_map_get(&ri->bucket_of, key, &b) ? &ri->buckets.data[b] : NULL;
}

static int cmp_rules(const void *a, const void *b) {
    const Rule *x = *(const Rule *const *)a, *y = *(const Rule *const *)b;
    if (x->specificity != y->specificity) return x->specificity < y->specificity ? -1 : 1;
    return x->seq < y->seq ? -1 : x->seq > y->seq;
}

/* ---- cascade ---- */

Visual gui_visual_of(const KlyGuiStyle *s) {
    return (Visual){ s->background, s->border_color, s->color, s->accent, s->tint, s->opacity, s->border_width, s->radius };
}

static void kind_defaults(KlyGuiStyle *s, KlyGuiKind kind) {
    switch (kind) {
    case KLY_GUI_SCROLL: s->overflow = KLY_GUI_SCROLL_Y; break;
    case KLY_GUI_BUTTON:
        s->direction = KLY_GUI_ROW;
        s->align_items = KLY_GUI_ALIGN_CENTER;
        s->justify = KLY_GUI_JUSTIFY_CENTER;
        break;
    default: break;
    }
}

static void resolve_text(KlyGuiCtx *ctx, NodeRt *n) {
    if (n->kind != KLY_GUI_TEXT) return;
    const KlyGuiText *t = kly_get_id(ctx->ecs, n->e, KlyGuiText__kly_type);
    const char *src = t && t->text ? t->text : "";
    KlyStrBuf tmp = { 0 };
    if (t && t->loc && t->loc[0]) src = gui_resolve_loc(ctx, t->loc, &tmp);
    if (!n->display || strcmp(n->display, src) != 0) {
        char *s = kly_strdup(src);
        kly_free(n->display);
        n->display = s;
        gui_mark_layout(ctx, n);
    }
    kly_sb_free(&tmp);
}

static void compute_style(KlyGuiCtx *ctx, NodeRt *n, const NodeRt *parent) {
    ctx->stats.styles_computed++;
    if (n->dirty & DIRTY_TEXT) {
        resolve_text(ctx, n);
        n->dirty &= (uint8_t)~DIRTY_TEXT;
    }
    /* Derived states. */
    bool disabled = (n->flags & KLY_GUI_DISABLED) || (parent && (parent->state & KLY_GUI_STATE_DISABLED));
    uint32_t st = n->state & ~(uint32_t)(KLY_GUI_STATE_DISABLED | KLY_GUI_STATE_CHECKED | KLY_GUI_STATE_SELECTED);
    if (disabled) st |= KLY_GUI_STATE_DISABLED;
    if (n->flags & KLY_GUI_CHECKED) st |= KLY_GUI_STATE_CHECKED;
    if (n->flags & KLY_GUI_SELECTED) st |= KLY_GUI_STATE_SELECTED;
    if (st != n->state) {
        n->state = st;
        /* Children inherit :disabled; descendant selectors may see the change. */
        for (NodeRt *c = gui_at(ctx, n->first); c; c = gui_at(ctx, c->next)) gui_mark_style(ctx, c);
    }

    KlyGuiStyle s = *kly_gui_style_defaults();
    if (parent) {
        s.color = parent->cs.color;
        s.accent = parent->cs.accent;
        s.font = parent->cs.font;
        s.font_size = parent->cs.font_size;
        s.line_height = parent->cs.line_height;
        s.text_align = parent->cs.text_align;
        s.text_wrap = parent->cs.text_wrap;
    }
    kind_defaults(&s, (KlyGuiKind)n->kind);
    compute_ancestor_states(ctx, n, parent);
    RuleIndex *ri = &ctx->index;
    kly_vec_clear(&ctx->scratch_rules);
    collect_bucket(ctx, &ri->universal, n);
    collect_bucket(ctx, bucket_get(ri, key_kind(n->kind)), n);
    if (n->id) collect_bucket(ctx, bucket_get(ri, key_id(n->id)), n);
    for (uint32_t i = 0; i < n->class_count; ++i) collect_bucket(ctx, bucket_get(ri, key_class(n->classes[i])), n);
    if (ctx->scratch_rules.len > 1)
        qsort(ctx->scratch_rules.data, ctx->scratch_rules.len, sizeof(const Rule *), cmp_rules);
    for (uint32_t i = 0; i < ctx->scratch_rules.len; ++i) kly_gui_style_apply(&s, &ctx->scratch_rules.data[i]->style);
    const KlyGuiStyle *inl = kly_get_id(ctx->ecs, n->e, KlyGuiStyle__kly_type);
    if (inl) kly_gui_style_apply(&s, inl);
    s.set = kly_gui_style_defaults()->set;

    if (!n->styled) {
        n->cs = s;
        n->styled = true;
        n->vis = n->to = gui_visual_of(&s);
        n->font = gui_font_id(ctx, s.font);
        gui_mark_layout(ctx, n);
        return;
    }
    /* Which properties changed decides what else gets dirty. */
    uint64_t changed = 0;
    for (int p = 0; p < KLY_GUI_PROP_COUNT; ++p) {
        const PropInfo *pi = &g_props[p];
        size_t sz = pi->kind == PK_LEN ? sizeof(KlyGuiLen)
                    : pi->kind == PK_MASK ? 8
                    : pi->kind == PK_ENUM || pi->kind == PK_BOOL ? 1 : 4;
        if (memcmp((char *)&s + pi->offset, (char *)&n->cs + pi->offset, sz) != 0) changed |= KLY_GUI_BIT(p);
    }
    n->cs = s;
    if (!changed) return;
    if (changed & KLY_GUI_BIT(KLY_GUI_P_FONT)) n->font = gui_font_id(ctx, s.font);
    if (changed & ~PAINT_ONLY_PROPS) gui_mark_layout(ctx, n);
    if (changed & INHERITED_PROPS)
        for (NodeRt *c = gui_at(ctx, n->first); c; c = gui_at(ctx, c->next)) gui_mark_style(ctx, c);
    if (changed & VISUAL_PROPS) {
        Visual target = gui_visual_of(&s);
        if (s.transition && s.transition_duration > 0) {
            n->from = n->vis;
            n->to = target;
            n->tw_t = 0;
            n->tw_dur = s.transition_duration;
            n->tw_ease = s.transition_easing;
            n->tweening = true;
        } else {
            n->vis = n->to = target;
            n->tweening = false;
        }
    }
}

/* Preorder over the dirty part of each tree: a node is computed after its
 * parent, and children are entered only when the node has dirty
 * descendants (compute_style may dirty children directly). */
static void style_tree(KlyGuiCtx *ctx, NodeRt *root) {
    for (NodeRt *n = root; n;) {
        bool descend = false;
        if (n == root || (n->dirty & (DIRTY_STYLE | DIRTY_STYLE_DESC))) {
            if (n->dirty & DIRTY_STYLE) {
                compute_style(ctx, n, n == root ? NULL : gui_at(ctx, n->parent));
                n->dirty &= (uint8_t)~DIRTY_STYLE;
            }
            descend = (n->dirty & DIRTY_STYLE_DESC) != 0;
            n->dirty &= (uint8_t)~DIRTY_STYLE_DESC;
        }
        n = gui_walk_next(ctx, root, n, descend);
    }
}

void gui_styles_update(KlyGuiCtx *ctx) {
    if (!ctx->index.valid) index_build(ctx);
    if (!ctx->any_style_dirty) return;
    ctx->any_style_dirty = false;
    for (uint32_t i = 0; i < ctx->roots.len; ++i) style_tree(ctx, gui_rt(ctx, ctx->roots.data[i]));
}

/* ---- transitions ---- */

static float ease(uint8_t e, float t) {
    switch (e) {
    case KLY_GUI_EASE_IN: return t * t;
    case KLY_GUI_EASE_OUT: return 1 - (1 - t) * (1 - t);
    case KLY_GUI_EASE_IN_OUT: return t < 0.5f ? 2 * t * t : 1 - 2 * (1 - t) * (1 - t);
    default: return t;
    }
}

static uint32_t lerp_color(uint32_t a, uint32_t b, float t) {
    uint32_t r = 0;
    for (int sh = 0; sh < 32; sh += 8) {
        float ca = (float)(a >> sh & 0xFF), cb = (float)(b >> sh & 0xFF);
        uint32_t c = (uint32_t)lroundf(ca + (cb - ca) * t);
        r |= KLY_MIN(c, 255u) << sh;
    }
    return r;
}

static void tween_node(NodeRt *n, float dt) {
    n->tw_t += dt;
    float t = n->tw_dur > 0 ? KLY_MIN(n->tw_t / n->tw_dur, 1.0f) : 1.0f;
    float k = ease(n->tw_ease, t);
    uint64_t m = n->cs.transition;
    Visual *v = &n->vis, *a = &n->from, *b = &n->to;
#define TW_C(P, f) v->f = (m & KLY_GUI_BIT(KLY_GUI_P_##P)) ? lerp_color(a->f, b->f, k) : b->f
#define TW_F(P, f) v->f = (m & KLY_GUI_BIT(KLY_GUI_P_##P)) ? a->f + (b->f - a->f) * k : b->f
    TW_C(BACKGROUND, background);
    TW_C(BORDER_COLOR, border_color);
    TW_C(COLOR, color);
    TW_C(ACCENT, accent);
    TW_C(TINT, tint);
    TW_F(OPACITY, opacity);
    TW_F(BORDER_WIDTH, border_width);
    TW_F(RADIUS, radius);
#undef TW_C
#undef TW_F
    if (t >= 1.0f) {
        n->vis = n->to;
        n->tweening = false;
    }
}

void gui_transitions_advance(KlyGuiCtx *ctx, float dt) {
    /* Index order: deterministic, and independent of tree shape. */
    for (uint32_t i = 1; i < ctx->nodes.len; ++i) {
        NodeRt *n = &ctx->nodes.data[i];
        if (n->e && n->tweening) tween_node(n, dt);
    }
}
