/* kgui — data binding to reflected component fields, and localization. */
#include "kgui_internal.h"

#include <stdio.h>
#include <stdlib.h>

/* ---- plural rules ---- */

static bool is_int(double n) { return n == floor(n) && fabs(n) < 9e15; }

KlyGuiPlural kly_gui_plural_en(double n) { return n == 1 ? KLY_GUI_PLURAL_ONE : KLY_GUI_PLURAL_OTHER; }
KlyGuiPlural kly_gui_plural_fr(double n) { return n >= 0 && n < 2 ? KLY_GUI_PLURAL_ONE : KLY_GUI_PLURAL_OTHER; }
KlyGuiPlural kly_gui_plural_ja(double n) {
    KLY_UNUSED(n);
    return KLY_GUI_PLURAL_OTHER;
}
KlyGuiPlural kly_gui_plural_ru(double n) {
    if (!is_int(n)) return KLY_GUI_PLURAL_OTHER;
    long long i = (long long)fabs(n), m10 = i % 10, m100 = i % 100;
    if (m10 == 1 && m100 != 11) return KLY_GUI_PLURAL_ONE;
    if (m10 >= 2 && m10 <= 4 && (m100 < 12 || m100 > 14)) return KLY_GUI_PLURAL_FEW;
    return KLY_GUI_PLURAL_MANY;
}

KlyGuiPluralRule kly_gui_plural_rule(const char *lang) {
    if (!lang) return kly_gui_plural_en;
    char base[8] = { 0 };
    for (int i = 0; i < 7 && lang[i] && lang[i] != '-' && lang[i] != '_'; ++i) base[i] = lang[i];
    if (!strcmp(base, "fr") || !strcmp(base, "pt")) return kly_gui_plural_fr;
    if (!strcmp(base, "ru") || !strcmp(base, "uk") || !strcmp(base, "be")) return kly_gui_plural_ru;
    if (!strcmp(base, "ja") || !strcmp(base, "zh") || !strcmp(base, "ko") || !strcmp(base, "th")) return kly_gui_plural_ja;
    return kly_gui_plural_en;
}

static const char *const g_plural_names[KLY_GUI_PLURAL_COUNT] = { "zero", "one", "two", "few", "many", "other" };
const char *kly_gui_plural_name(KlyGuiPlural p) { return (unsigned)p < KLY_GUI_PLURAL_COUNT ? g_plural_names[p] : "?"; }

/* ---- string tables ---- */

typedef struct StrEntry {
    char *key;
    char *forms[KLY_GUI_PLURAL_COUNT];
} StrEntry;

struct KlyGuiStrings {
    char *lang;
    KlyGuiPluralRule rule;
    KlyVec(StrEntry) entries;
    KlyMap index; /* key hash -> entry index */
};

KlyGuiStrings *kly_gui_strings_create(const char *lang, KlyGuiPluralRule rule) {
    KlyGuiStrings *s = KLY_NEW(KlyGuiStrings);
    s->lang = kly_strdup(lang ? lang : "en");
    s->rule = rule ? rule : kly_gui_plural_rule(lang);
    return s;
}

void kly_gui_strings_destroy(KlyGuiStrings *s) {
    if (!s) return;
    kly_vec_foreach(StrEntry, e, &s->entries) {
        kly_free(e->key);
        for (int i = 0; i < KLY_GUI_PLURAL_COUNT; ++i) kly_free(e->forms[i]);
    }
    kly_vec_free(&s->entries);
    kly_map_free(&s->index);
    kly_free(s->lang);
    kly_free(s);
}

static StrEntry *find_entry(const KlyGuiStrings *s, const char *key) {
    uint64_t i;
    if (!kly_map_get(&s->index, kly_hash_cstr(key), &i)) return NULL;
    StrEntry *e = &s->entries.data[i];
    return strcmp(e->key, key) == 0 ? e : NULL;
}

void kly_gui_strings_set(KlyGuiStrings *s, const char *key, KlyGuiPlural form, const char *text) {
    if ((unsigned)form >= KLY_GUI_PLURAL_COUNT) return;
    StrEntry *e = find_entry(s, key);
    if (!e) {
        KLY_CHECK(!kly_map_has(&s->index, kly_hash_cstr(key))); /* 64-bit key hash collision */
        kly_map_set(&s->index, kly_hash_cstr(key), s->entries.len);
        e = kly_vec_push_zero(&s->entries);
        e->key = kly_strdup(key);
    }
    /* Copy before freeing: text may be this very form (from strings_get). */
    char *copy = kly_strdup(text ? text : "");
    kly_free(e->forms[form]);
    e->forms[form] = copy;
}

const char *kly_gui_strings_get(const KlyGuiStrings *s, const char *key, KlyGuiPlural form) {
    StrEntry *e = s && key ? find_entry(s, key) : NULL;
    if (!e) return NULL;
    if ((unsigned)form < KLY_GUI_PLURAL_COUNT && e->forms[form]) return e->forms[form];
    if (e->forms[KLY_GUI_PLURAL_OTHER]) return e->forms[KLY_GUI_PLURAL_OTHER];
    for (int i = 0; i < KLY_GUI_PLURAL_COUNT; ++i)
        if (e->forms[i]) return e->forms[i];
    return NULL;
}

const char *kly_gui_strings_lang(const KlyGuiStrings *s) { return s->lang; }

bool kly_gui_strings_load(KlyGuiStrings *s, KlyStr text) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    if (!kly_kdl_parse(&doc, text)) {
        kly_log_error("kgui: strings:%u: %s", doc.error_line, doc.error);
        kly_kdl_free(&doc);
        return false;
    }
    bool ok = true;
    kly_kdl_foreach_child(&doc.root, tbl) {
        if (strcmp(tbl->name, "strings") != 0) {
            kly_log_error("kgui: strings:%u: expected 'strings', got '%s'", tbl->line, tbl->name);
            ok = false;
            break;
        }
        const char *lang = kly_kdl_as_str(kly_kdl_get_prop(tbl, "lang"), NULL);
        if (lang) {
            kly_free(s->lang);
            s->lang = kly_strdup(lang);
            s->rule = kly_gui_plural_rule(lang);
        }
        kly_kdl_foreach_child(tbl, e) {
            const char *one = kly_kdl_as_str(kly_kdl_get_arg(e, 0), NULL);
            if (one) kly_gui_strings_set(s, e->name, KLY_GUI_PLURAL_OTHER, one);
            for (const KlyKdlEntry *en = e->entries; en; en = en->next) {
                if (!en->key) continue;
                int form = -1;
                for (int i = 0; i < KLY_GUI_PLURAL_COUNT; ++i)
                    if (strcmp(en->key, g_plural_names[i]) == 0) form = i;
                const char *v = kly_kdl_as_str(&en->value, NULL);
                if (form < 0 || !v) {
                    kly_log_error("kgui: strings:%u: '%s' is not a plural form", e->line, en->key);
                    ok = false;
                    continue;
                }
                kly_gui_strings_set(s, e->name, (KlyGuiPlural)form, v);
            }
        }
    }
    kly_kdl_free(&doc);
    return ok;
}

/* ---- formatting ---- */

static void format_num(KlyStrBuf *out, double v, int prec) {
    char buf[64];
    if (prec >= 0) snprintf(buf, sizeof buf, "%.*f", prec, v);
    else if (is_int(v)) snprintf(buf, sizeof buf, "%lld", (long long)v);
    else snprintf(buf, sizeof buf, "%g", v);
    kly_sb_append_c(out, buf);
}

void kly_gui_format(KlyStrBuf *out, const char *fmt, const KlyGuiArg *args, uint32_t count) {
    if (!out->data) kly_sb_append_c(out, ""); /* always NUL-terminated */
    for (const char *p = fmt; p && *p; ++p) {
        if ((p[0] == '{' && p[1] == '{') || (p[0] == '}' && p[1] == '}')) {
            kly_sb_append_char(out, *p++);
            continue;
        }
        if (*p != '{') {
            kly_sb_append_char(out, *p);
            continue;
        }
        const char *q = p + 1;
        char *end;
        long idx = strtol(q, &end, 10);
        int prec = -1;
        if (end != q && *end == ':' && end[1] == '.') {
            prec = (int)strtol(end + 2, &end, 10);
            prec = KLY_CLAMP(prec, 0, 12);
        }
        if (end == q || *end != '}') {
            kly_sb_append_char(out, *p); /* not a placeholder: keep it */
            continue;
        }
        if (idx >= 0 && (uint32_t)idx < count) {
            const KlyGuiArg *a = &args[idx];
            if (a->is_str) kly_sb_append_c(out, a->str ? a->str : "");
            else format_num(out, a->num, prec);
        }
        p = end;
    }
}

void kly_gui_tr(const KlyGuiStrings *s, KlyStrBuf *out, const char *key, const KlyGuiArg *args, uint32_t count) {
    double n = NAN;
    for (uint32_t i = 0; i < count; ++i)
        if (!args[i].is_str) {
            n = args[i].num;
            break;
        }
    KlyGuiPlural form = isnan(n) || !s ? KLY_GUI_PLURAL_OTHER : s->rule(n);
    const char *fmt = kly_gui_strings_get(s, key, form);
    kly_gui_format(out, fmt ? fmt : key, args, count);
}

void kly_gui_set_strings(KlyGuiCtx *ctx, const KlyGuiStrings *strings) {
    ctx->strings = strings;
    for (uint32_t i = 1; i < ctx->nodes.len; ++i) {
        NodeRt *n = &ctx->nodes.data[i];
        if (n->e && n->kind == KLY_GUI_TEXT) gui_mark_text(ctx, n);
    }
    /* Bindings formatted through "@key" re-apply on the next update. */
    kly_vec_foreach(Binding, b, &ctx->bindings) b->has_last = false;
}

const char *gui_resolve_loc(KlyGuiCtx *ctx, const char *key, KlyStrBuf *tmp) {
    kly_gui_tr(ctx->strings, tmp, key, NULL, 0);
    return kly_sb_cstr(tmp);
}

/* ---- bindings ---- */

bool kly_gui_bind_prop_from_name(const char *name, KlyGuiBindProp *out) {
    static const char *const names[] = { "text", "value", "visible", "enabled", "checked" };
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(names); ++i)
        if (strcmp(name, names[i]) == 0) {
            *out = (KlyGuiBindProp)i;
            return true;
        }
    return false;
}

static void binding_free(Binding *b) {
    kly_free(b->path);
    kly_free(b->format);
    kly_free(b->entity_name);
    kly_free(b->component);
    kly_vec_foreach(char *, f, &b->fields) kly_free(*f);
    kly_vec_free(&b->fields);
}

KlyGuiBindId kly_gui_bind(KlyGuiCtx *ctx, KlyEntity node, KlyGuiBindProp prop, const char *path, const char *format) {
    if (!gui_rt(ctx, node) || !path) return 0;
    Binding b = { .id = ctx->bindings.len + 1, .node = node, .prop = (uint8_t)prop };
    b.path = kly_strdup(path);
    b.format = format && format[0] ? kly_strdup(format) : NULL;
    /* entity.Component.field[.field...] */
    const char *p = path, *dot = strchr(p, '.');
    const char *dot2 = dot ? strchr(dot + 1, '.') : NULL;
    if (!dot || !dot2 || dot == p || dot2 == dot + 1) {
        kly_log_error("kgui: binding path '%s' must be entity.Component.field", path);
        binding_free(&b);
        return 0;
    }
    b.entity_name = kly_strndup(p, (size_t)(dot - p));
    b.component = kly_strndup(dot + 1, (size_t)(dot2 - dot - 1));
    for (const char *f = dot2 + 1;;) {
        const char *e = strchr(f, '.');
        size_t len = e ? (size_t)(e - f) : strlen(f);
        if (!len) {
            kly_log_error("kgui: binding path '%s' has an empty field", path);
            binding_free(&b);
            return 0;
        }
        kly_vec_push(&b.fields, kly_strndup(f, len));
        if (!e) break;
        f = e + 1;
    }
    kly_vec_push(&ctx->bindings, b);
    return b.id;
}

void kly_gui_unbind(KlyGuiCtx *ctx, KlyGuiBindId id) {
    if (id && id <= ctx->bindings.len) ctx->bindings.data[id - 1].removed = true;
}

bool kly_gui_bind_resolved(const KlyGuiCtx *ctx, KlyGuiBindId id) {
    return id && id <= ctx->bindings.len && ctx->bindings.data[id - 1].resolved;
}

void gui_bindings_drop_node(KlyGuiCtx *ctx, KlyEntity node) {
    kly_vec_foreach(Binding, b, &ctx->bindings) if (b->node == node) b->removed = true;
}

void gui_bindings_free(KlyGuiCtx *ctx) {
    kly_vec_foreach(Binding, b, &ctx->bindings) binding_free(b);
    kly_vec_free(&ctx->bindings);
}

uint64_t gui_bindings_hash(const KlyGuiCtx *ctx, KlyEntity node, uint64_t h) {
    kly_vec_foreach(Binding, b, &ctx->bindings) {
        if (b->removed || b->node != node) continue;
        h = kly_hash_combine(h, b->prop);
        h = kly_hash_combine(h, kly_hash_cstr(b->path));
        h = kly_hash_combine(h, b->format ? kly_hash_cstr(b->format) : 0);
    }
    return h;
}

static KlyEntity entity_by_name(KlyGuiCtx *ctx, const char *name) {
    /* Lowest entity index wins, so duplicates resolve the same way every run. */
    KlyEntity best = KLY_ENTITY_NULL;
    for (KlyIter it = kly_query_iter(ctx->data_ecs, ctx->name_query); kly_query_next(&it);) {
        const KlyName *nm = kly_field(&it, KlyName, 0);
        for (uint32_t r = 0; r < it.count; ++r)
            if (nm[r].name && strcmp(nm[r].name, name) == 0 &&
                (!best || kly_entity_index(it.entities[r]) < kly_entity_index(best)))
                best = it.entities[r];
    }
    return best;
}

static bool resolve(KlyGuiCtx *ctx, Binding *b) {
    b->resolved = false;
    if (!b->target || !kly_entity_alive(ctx->data_ecs, b->target)) b->target = entity_by_name(ctx, b->entity_name);
    if (!b->target) return false;
    KlyId comp = kly_component_lookup(ctx->data_ecs, b->component);
    if (!comp) return false;
    const KlyTypeDesc *d = kly_component_type(ctx->data_ecs, comp);
    if (!d) return false;
    uint32_t offset = 0;
    KlyTypeId type = d->id;
    const KlyTypeDesc *cur = d;
    for (uint32_t i = 0; i < b->fields.len; ++i) {
        const char *f = b->fields.data[i];
        if (type == KLY_TYPE_VEC2 || type == KLY_TYPE_VEC3 || type == KLY_TYPE_VEC4 || type == KLY_TYPE_QUAT) {
            uint32_t lanes = type == KLY_TYPE_VEC2 ? 2 : type == KLY_TYPE_VEC3 ? 3 : 4;
            const char *names = "xyzw";
            if (strlen(f) != 1 || !strchr(names, f[0]) || (uint32_t)(strchr(names, f[0]) - names) >= lanes) return false;
            offset += 4 * (uint32_t)(strchr(names, f[0]) - names);
            type = KLY_TYPE_F32;
            cur = kly_types_get(ctx->data_types, type);
            continue;
        }
        if (!cur || cur->kind != KLY_KIND_STRUCT) return false;
        const KlyFieldDesc *fd = NULL;
        for (uint32_t k = 0; k < cur->field_count; ++k)
            if (strcmp(cur->fields[k].name, f) == 0) fd = &cur->fields[k];
        if (!fd) return false;
        offset += fd->offset;
        type = fd->type;
        cur = fd->type_desc;
    }
    if (type == d->id) return false; /* a path must end at a field */
    b->comp = comp;
    b->comp_type = d;
    b->offset = offset;
    b->field_type = type;
    b->field_desc = cur;
    b->resolved = true;
    b->has_last = false;
    return true;
}

static void apply(KlyGuiCtx *ctx, Binding *b, NodeRt *n, bool numeric, double num, const char *str) {
    ctx->stats.bindings_applied++;
    switch (b->prop) {
    case KLY_GUI_BIND_TEXT: {
        KlyStrBuf sb = { 0 };
        KlyGuiArg arg = numeric ? kly_gui_arg_num(num) : kly_gui_arg_str(str);
        if (b->format && b->format[0] == '@') kly_gui_tr(ctx->strings, &sb, b->format + 1, &arg, 1);
        else kly_gui_format(&sb, b->format ? b->format : "{0}", &arg, 1);
        kly_gui_set_text(ctx, n->e, kly_sb_cstr(&sb));
        kly_sb_free(&sb);
        break;
    }
    case KLY_GUI_BIND_VALUE: kly_gui_set_value(ctx, n->e, (float)num); break;
    case KLY_GUI_BIND_VISIBLE: kly_gui_set_flags(ctx, n->e, KLY_GUI_HIDDEN, numeric ? num == 0 : !str || !str[0]); break;
    case KLY_GUI_BIND_ENABLED: kly_gui_set_flags(ctx, n->e, KLY_GUI_DISABLED, numeric ? num == 0 : !str || !str[0]); break;
    case KLY_GUI_BIND_CHECKED: kly_gui_set_flags(ctx, n->e, KLY_GUI_CHECKED, numeric ? num != 0 : str && str[0]); break;
    }
}

void gui_bindings_update(KlyGuiCtx *ctx) {
    for (uint32_t i = 0; i < ctx->bindings.len; ++i) {
        Binding *b = &ctx->bindings.data[i];
        if (b->removed) continue;
        NodeRt *n = gui_rt(ctx, b->node);
        if (!n) {
            b->removed = true;
            continue;
        }
        /* Re-resolve after hot reload (new descriptor) or when the target died. */
        bool stale = !b->resolved || !kly_entity_alive(ctx->data_ecs, b->target) ||
                     kly_component_type(ctx->data_ecs, b->comp) != b->comp_type;
        if (stale && !resolve(ctx, b)) continue;
        const unsigned char *base = kly_get_id(ctx->data_ecs, b->target, b->comp);
        if (!base) {
            b->resolved = false;
            continue;
        }
        const void *p = base + b->offset;
        bool numeric = false;
        double num = 0;
        const char *str = NULL;
        uint64_t h;
        if (kly_prim_is_numeric(b->field_type)) {
            numeric = true;
            num = kly_prim_get_f64(b->field_type, p);
            memcpy(&h, &num, sizeof h);
        } else if (b->field_type == KLY_TYPE_STRING) {
            str = *(const char *const *)p;
            h = str ? kly_hash_cstr(str) : 0;
        } else if (b->field_desc && b->field_desc->kind == KLY_KIND_ENUM) {
            int64_t v = kly_prim_get_i64(b->field_desc->underlying, p);
            str = kly_enum_name(b->field_desc, v);
            numeric = !str;
            num = (double)v;
            h = (uint64_t)v;
        } else {
            h = kly_value_hash(ctx->data_types, b->field_type, p, 0);
            str = "";
        }
        if (b->has_last && h == b->last_hash) continue; /* unchanged: touch nothing */
        b->has_last = true;
        b->last_hash = h;
        b->last_num = num;
        apply(ctx, b, n, numeric, num, str);
    }
}
