/* Klytotech settings — registry, values, presets, capabilities, callbacks,
 * pending changes, settings.user and the options-screen description. The
 * engine's v1 table is in settings_defaults.c. */
#include "settings_internal.h"

#include "kly/fs.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define SETTINGS_FILE_VERSION 1

static const char *const g_preset_names[] = { "low", "medium", "high", "ultra", "custom" };
static const char *const g_apply_names[] = { "immediate", "next_frame", "restart" };
static const char *const g_type_names[] = { "bool", "int", "float", "enum" };

const char *kly_preset_name(KlyPreset p) { return p <= KLY_PRESET_CUSTOM ? g_preset_names[p] : "custom"; }

bool kly_preset_from_name(const char *name, KlyPreset *out) {
    if (!name) return false;
    for (int p = 0; p <= KLY_PRESET_CUSTOM; ++p) {
        const char *a = name, *b = g_preset_names[p];
        while (*a && *b && tolower((unsigned char)*a) == *b) a++, b++;
        if (!*a && !*b) {
            *out = (KlyPreset)p;
            return true;
        }
    }
    return false;
}

/* ---- lifecycle ---- */

KlySettings *kly_settings_create(void) {
    KlySettings *s = KLY_NEW(KlySettings);
    s->types = kly_types_create();
    s->preset = KLY_PRESET_CUSTOM;
    s->next_handle = 1;
    return s;
}

static void free_setting(Setting *st) {
    kly_free((char *)st->d.key);
    kly_free((char *)st->d.label);
    kly_free((char *)st->d.description);
    kly_free((char *)st->d.category);
    kly_free((char *)st->d.units);
    kly_free((char *)st->d.cap);
    kly_free((char *)st->d.cap_max);
    for (uint32_t i = 0; i < st->d.option_count; ++i) {
        kly_free((char *)st->options[i].name);
        kly_free((char *)st->options[i].label);
        kly_free((char *)st->options[i].cap);
    }
    kly_free(st->options);
}

void kly_settings_destroy(KlySettings *s) {
    if (!s) return;
    for (uint32_t i = 0; i < s->settings.len; ++i) free_setting(&s->settings.data[i]);
    kly_vec_free(&s->settings);
    kly_map_free(&s->index);
    for (uint32_t i = 0; i < s->categories.len; ++i) kly_free(s->categories.data[i]);
    kly_vec_free(&s->categories);
    for (uint32_t i = 0; i < s->caps.len; ++i) kly_free(s->caps.data[i].name);
    kly_vec_free(&s->caps);
    for (uint32_t i = 0; i < s->callbacks.len; ++i) kly_free(s->callbacks.data[i].prefix);
    kly_vec_free(&s->callbacks);
    for (int c = 0; c < KLY_APPLY_COUNT; ++c) kly_vec_free(&s->pending[c]);
    kly_types_destroy(s->types);
    kly_free(s);
}

KlyTypeRegistry *kly_settings_types(KlySettings *s) { return s->types; }

/* ---- lookup ---- */

int32_t kly_settings_find(const KlySettings *s, const char *key) {
    if (!key) return -1;
    uint64_t idx;
    if (kly_map_get(&s->index, kly_hash_cstr(key), &idx) && strcmp(s->settings.data[idx].d.key, key) == 0)
        return (int32_t)idx;
    for (uint32_t i = 0; i < s->settings.len; ++i) /* hash collision fallback */
        if (strcmp(s->settings.data[i].d.key, key) == 0) return (int32_t)i;
    return -1;
}

static Setting *find(const KlySettings *s, const char *key) {
    int32_t i = kly_settings_find(s, key);
    return i < 0 ? NULL : &s->settings.data[i];
}

/* ---- capabilities and constraints ---- */

int64_t kly_settings_cap(const KlySettings *s, const char *name, int64_t dflt) {
    for (uint32_t i = 0; i < s->caps.len; ++i)
        if (strcmp(s->caps.data[i].name, name) == 0) return s->caps.data[i].value;
    return dflt;
}

static bool has_cap(const KlySettings *s, const char *cap) { return !cap || kly_settings_cap(s, cap, 0) >= 1; }

static bool supported(const KlySettings *s, const Setting *st) { return has_cap(s, st->d.cap); }

static bool option_supported(const KlySettings *s, const Setting *st, uint32_t o) {
    return o < st->d.option_count && has_cap(s, st->options[o].cap);
}

static double effective_max(const KlySettings *s, const Setting *st) {
    double mx = st->d.max;
    if (st->d.cap_max) {
        int64_t c = kly_settings_cap(s, st->d.cap_max, INT64_MAX);
        if (c != INT64_MAX && (double)c < mx) mx = (double)c;
    }
    return mx < st->d.min ? st->d.min : mx;
}

/* Brings a value into range. False if it can't be represented. */
static bool constrain(const KlySettings *s, const Setting *st, double v, double *out) {
    if (!isfinite(v)) return false;
    switch (st->d.type) {
    case KLY_SETTING_BOOL: *out = v != 0 ? 1 : 0; return true;
    case KLY_SETTING_ENUM: {
        double r = floor(v + 0.5);
        if (r < 0 || r >= st->d.option_count || !option_supported(s, st, (uint32_t)r)) return false;
        *out = r;
        return true;
    }
    case KLY_SETTING_INT:
    case KLY_SETTING_FLOAT: {
        double lo = st->d.min, hi = effective_max(s, st);
        if (st->d.step > 0) v = lo + floor((v - lo) / st->d.step + 0.5) * st->d.step;
        if (st->d.type == KLY_SETTING_INT) v = floor(v + 0.5);
        v = KLY_CLAMP(v, lo, hi);
        /* Snapped values land on the nearest double to the decimal step, so
         * settings.user shows 0.95 rather than 0.9500000000000001. */
        if (st->d.type == KLY_SETTING_FLOAT && st->d.step > 0) v = KLY_CLAMP(floor(v * 1e9 + 0.5) / 1e9, lo, hi);
        *out = v;
        return true;
    }
    }
    return false;
}

/* A representable value for a setting whose current one became invalid. */
static double fallback(const KlySettings *s, const Setting *st) {
    double v;
    if (st->d.type == KLY_SETTING_ENUM) {
        if (constrain(s, st, st->d.default_value, &v)) return v;
        for (uint32_t o = 0; o < st->d.option_count; ++o)
            if (option_supported(s, st, o)) return o;
        return 0;
    }
    if (!supported(s, st) && st->d.type == KLY_SETTING_BOOL) return 0;
    return constrain(s, st, st->d.default_value, &v) ? v : st->d.min;
}

/* ---- callbacks and the pending queues ---- */

static void compact_callbacks(KlySettings *s) {
    for (uint32_t i = 0; i < s->callbacks.len;) {
        if (s->callbacks.data[i].fn) {
            i++;
            continue;
        }
        kly_free(s->callbacks.data[i].prefix);
        kly_vec_remove_at(&s->callbacks, i);
    }
}

static void fire(KlySettings *s, uint32_t idx, double old_v, double new_v) {
    /* The key string is owned by the setting and never moves; the Setting
     * itself may (a callback can register settings). */
    const char *key = s->settings.data[idx].d.key;
    s->dispatching++;
    for (uint32_t i = 0; i < s->callbacks.len; ++i) {
        SettingCallback cb = s->callbacks.data[i];
        if (!cb.fn) continue;
        if (cb.prefix[0] && strncmp(key, cb.prefix, strlen(cb.prefix)) != 0) continue;
        cb.fn(s, key, old_v, new_v, cb.user);
    }
    if (--s->dispatching == 0) compact_callbacks(s);
}

static void apply_now(KlySettings *s, uint32_t idx) {
    Setting *st = &s->settings.data[idx];
    double old_v = st->applied, new_v = st->value;
    if (old_v == new_v) return;
    st->applied = new_v;
    fire(s, idx, old_v, new_v);
}

static void pending_remove(KlySettings *s, KlySettingApply cost, uint32_t idx) {
    SettingIdxVec *q = &s->pending[cost];
    for (uint32_t i = 0; i < q->len; ++i)
        if (q->data[i] == idx) {
            kly_vec_remove_at(q, i);
            break;
        }
}

static double preset_target(const Setting *st, KlyPreset p) {
    return st->d.has_presets && p < KLY_PRESET_CUSTOM ? st->d.presets[p] : st->d.default_value;
}

/* Every value change goes through here. `by_user`: an individual choice
 * (switches a preset-controlled setting's preset to Custom). */
static void change(KlySettings *s, uint32_t idx, double v, bool by_user) {
    Setting *st = &s->settings.data[idx];
    if (by_user) s->touched = true;
    if (v == st->value) return;
    st->value = v;
    s->revision++;
    if (by_user && st->d.has_presets && s->preset != KLY_PRESET_CUSTOM) {
        double target;
        if (!constrain(s, st, preset_target(st, s->preset), &target) || target != v) s->preset = KLY_PRESET_CUSTOM;
    }
    if (st->d.apply == KLY_APPLY_IMMEDIATE) {
        apply_now(s, idx);
        return;
    }
    if (st->value == st->applied) {
        if (st->pending) pending_remove(s, st->d.apply, idx);
        st->pending = false;
    } else if (!st->pending) {
        kly_vec_push(&s->pending[st->d.apply], idx);
        st->pending = true;
    }
}

uint32_t kly_settings_on_change(KlySettings *s, const char *prefix, KlySettingChangeFn fn, void *user) {
    if (!fn) return 0;
    uint32_t h = s->next_handle++;
    kly_vec_push(&s->callbacks, ((SettingCallback){ h, kly_strdup(prefix ? prefix : ""), fn, user }));
    return h;
}

void kly_settings_remove_callback(KlySettings *s, uint32_t handle) {
    for (uint32_t i = 0; i < s->callbacks.len; ++i) {
        if (s->callbacks.data[i].handle != handle) continue;
        if (s->dispatching) {
            s->callbacks.data[i].fn = NULL; /* compacted later */
        } else {
            kly_free(s->callbacks.data[i].prefix);
            kly_vec_remove_at(&s->callbacks, i);
        }
        return;
    }
}

uint32_t kly_settings_pending_count(const KlySettings *s, KlySettingApply cost) {
    return cost < KLY_APPLY_COUNT ? s->pending[cost].len : 0;
}

const char *kly_settings_pending_key(const KlySettings *s, KlySettingApply cost, uint32_t i) {
    if (cost >= KLY_APPLY_COUNT || i >= s->pending[cost].len) return NULL;
    return s->settings.data[s->pending[cost].data[i]].d.key;
}

uint32_t kly_settings_apply_pending(KlySettings *s, KlySettingApply cost) {
    if (cost >= KLY_APPLY_COUNT) return 0;
    /* Take the queue first: callbacks may queue new changes. */
    SettingIdxVec q = s->pending[cost];
    memset(&s->pending[cost], 0, sizeof s->pending[cost]);
    for (uint32_t i = 0; i < q.len; ++i) s->settings.data[q.data[i]].pending = false;
    for (uint32_t i = 0; i < q.len; ++i) apply_now(s, q.data[i]);
    uint32_t n = q.len;
    kly_vec_free(&q);
    return n;
}

/* ---- registration ---- */

static char *dup_or_null(const char *x) { return x ? kly_strdup(x) : NULL; }

static void detect_preset(KlySettings *s) {
    for (int p = KLY_PRESET_LOW; p < KLY_PRESET_CUSTOM; ++p) {
        bool match = false, all = true;
        for (uint32_t i = 0; i < s->settings.len && all; ++i) {
            const Setting *st = &s->settings.data[i];
            if (!st->d.has_presets || !supported(s, st)) continue;
            double t;
            all = constrain(s, st, st->d.presets[p], &t) && t == st->value;
            match = true;
        }
        if (match && all) {
            s->preset = (KlyPreset)p;
            return;
        }
    }
    s->preset = KLY_PRESET_CUSTOM;
}

bool kly_settings_register(KlySettings *s, const KlySettingDesc *d) {
    if (!d || !d->key || !d->key[0] || !d->category || (unsigned)d->type > KLY_SETTING_ENUM ||
        (unsigned)d->apply >= KLY_APPLY_COUNT) {
        kly_log_error("settings: invalid setting description");
        return false;
    }
    if (kly_settings_find(s, d->key) >= 0) {
        kly_log_error("settings: '%s' already registered", d->key);
        return false;
    }
    if (d->type == KLY_SETTING_ENUM && (!d->options || !d->option_count)) {
        kly_log_error("settings: enum '%s' has no options", d->key);
        return false;
    }
    if ((d->type == KLY_SETTING_INT || d->type == KLY_SETTING_FLOAT) && !(d->min <= d->max)) {
        kly_log_error("settings: '%s' has an empty range", d->key);
        return false;
    }
    Setting st = { .d = *d };
    st.d.key = kly_strdup(d->key);
    st.d.label = kly_strdup(d->label ? d->label : d->key);
    st.d.description = kly_strdup(d->description ? d->description : "");
    st.d.category = kly_strdup(d->category);
    st.d.units = dup_or_null(d->units);
    st.d.cap = dup_or_null(d->cap);
    st.d.cap_max = dup_or_null(d->cap_max);
    if (d->type == KLY_SETTING_ENUM) {
        st.options = kly_calloc(d->option_count, sizeof(KlySettingOption));
        KlyEnumConst *consts = kly_calloc(d->option_count, sizeof(KlyEnumConst));
        for (uint32_t i = 0; i < d->option_count; ++i) {
            st.options[i].name = kly_strdup(d->options[i].name);
            st.options[i].label = kly_strdup(d->options[i].label ? d->options[i].label : d->options[i].name);
            st.options[i].cap = dup_or_null(d->options[i].cap);
            consts[i] = (KlyEnumConst){ st.options[i].name, (int64_t)i };
        }
        char name[192];
        snprintf(name, sizeof name, "Setting.%s", d->key);
        st.rtype = kly_types_register(s->types, &(KlyTypeDesc){ .name = name, .kind = KLY_KIND_ENUM,
                                                                .constants = consts,
                                                                .constant_count = d->option_count });
        kly_free(consts);
    } else {
        st.rtype = d->type == KLY_SETTING_BOOL ? KLY_TYPE_BOOL : d->type == KLY_SETTING_INT ? KLY_TYPE_I32 : KLY_TYPE_F64;
    }
    st.d.options = st.options;
    uint32_t cat = s->categories.len;
    for (uint32_t i = 0; i < s->categories.len; ++i)
        if (strcmp(s->categories.data[i], d->category) == 0) cat = i;
    if (cat == s->categories.len) kly_vec_push(&s->categories, kly_strdup(d->category));
    st.category = cat;
    uint32_t idx = s->settings.len;
    kly_vec_push(&s->settings, st);
    Setting *p = &s->settings.data[idx];
    double v;
    if (!constrain(s, p, d->default_value, &v)) v = fallback(s, p);
    p->d.default_value = v;
    if (!supported(s, p)) v = fallback(s, p);
    p->value = p->applied = v;
    kly_map_set(&s->index, kly_hash_cstr(p->d.key), idx);
    if (!s->touched) detect_preset(s);
    return true;
}

/* ---- capabilities ---- */

static void revalidate(KlySettings *s) {
    for (uint32_t i = 0; i < s->settings.len; ++i) {
        Setting *st = &s->settings.data[i];
        double v;
        if (!supported(s, st)) v = fallback(s, st);
        else if (!constrain(s, st, st->value, &v)) v = fallback(s, st);
        change(s, i, v, false);
    }
}

void kly_settings_set_caps(KlySettings *s, const KlySettingCap *caps, uint32_t count) {
    for (uint32_t i = 0; i < s->caps.len; ++i) kly_free(s->caps.data[i].name);
    kly_vec_clear(&s->caps);
    for (uint32_t i = 0; i < count; ++i)
        if (caps[i].name) kly_vec_push(&s->caps, ((SettingCapEntry){ kly_strdup(caps[i].name), caps[i].value }));
    revalidate(s);
}

/* ---- values ---- */

bool kly_setting_get(const KlySettings *s, const char *key, double *out) {
    const Setting *st = find(s, key);
    if (st && out) *out = st->value;
    return st != NULL;
}

bool kly_setting_applied(const KlySettings *s, const char *key, double *out) {
    const Setting *st = find(s, key);
    if (st && out) *out = st->applied;
    return st != NULL;
}

bool kly_setting_set(KlySettings *s, const char *key, double value) {
    int32_t idx = kly_settings_find(s, key);
    if (idx < 0) {
        kly_log_warn("settings: unknown setting '%s'", key ? key : "(null)");
        return false;
    }
    Setting *st = &s->settings.data[idx];
    double v;
    if (!supported(s, st) || !constrain(s, st, value, &v)) return false;
    change(s, (uint32_t)idx, v, true);
    return true;
}

bool kly_setting_get_bool(const KlySettings *s, const char *key) {
    double v = 0;
    return kly_setting_get(s, key, &v) && v != 0;
}
int64_t kly_setting_get_int(const KlySettings *s, const char *key) {
    double v = 0;
    kly_setting_get(s, key, &v);
    return (int64_t)v;
}
double kly_setting_get_float(const KlySettings *s, const char *key) {
    double v = 0;
    kly_setting_get(s, key, &v);
    return v;
}
const char *kly_setting_get_enum(const KlySettings *s, const char *key) {
    const Setting *st = find(s, key);
    if (!st || st->d.type != KLY_SETTING_ENUM) return NULL;
    return st->options[(uint32_t)st->value].name;
}
bool kly_setting_set_bool(KlySettings *s, const char *key, bool v) { return kly_setting_set(s, key, v ? 1 : 0); }
bool kly_setting_set_int(KlySettings *s, const char *key, int64_t v) { return kly_setting_set(s, key, (double)v); }
bool kly_setting_set_float(KlySettings *s, const char *key, double v) { return kly_setting_set(s, key, v); }

static int32_t option_index(const Setting *st, const char *name) {
    for (uint32_t o = 0; o < st->d.option_count; ++o)
        if (strcmp(st->options[o].name, name) == 0) return (int32_t)o;
    return -1;
}

bool kly_setting_set_enum(KlySettings *s, const char *key, const char *option) {
    const Setting *st = find(s, key);
    if (!st || st->d.type != KLY_SETTING_ENUM || !option) return false;
    int32_t o = option_index(st, option);
    return o >= 0 && kly_setting_set(s, key, o);
}

void kly_settings_reset(KlySettings *s) {
    for (uint32_t i = 0; i < s->settings.len; ++i) {
        Setting *st = &s->settings.data[i];
        change(s, i, supported(s, st) ? st->d.default_value : fallback(s, st), false);
    }
    s->touched = false;
    detect_preset(s);
}

/* ---- presets ---- */

bool kly_settings_apply_preset(KlySettings *s, const char *name) {
    KlyPreset p;
    if (!kly_preset_from_name(name, &p)) {
        kly_log_warn("settings: unknown preset '%s'", name ? name : "(null)");
        return false;
    }
    s->touched = true;
    if (p != KLY_PRESET_CUSTOM) {
        for (uint32_t i = 0; i < s->settings.len; ++i) {
            Setting *st = &s->settings.data[i];
            double v;
            if (!st->d.has_presets || !supported(s, st)) continue;
            if (!constrain(s, st, st->d.presets[p], &v)) v = fallback(s, st);
            change(s, i, v, false);
        }
    }
    if (s->preset != p) s->revision++;
    s->preset = p;
    return true;
}

uint64_t kly_settings_revision(const KlySettings *s) { return s->revision; }

KlyPreset kly_settings_preset(const KlySettings *s) { return s->preset; }

/* ---- settings.user ---- */

static int cmp_key(const void *a, const void *b) {
    return strcmp((*(const Setting *const *)a)->d.key, (*(const Setting *const *)b)->d.key);
}

static KlyKdlValue value_kdl(KlyKdlDoc *doc, const Setting *st, double v) {
    switch (st->d.type) {
    case KLY_SETTING_BOOL: return kly_kdl_bool(v != 0);
    case KLY_SETTING_INT: return kly_kdl_int((int64_t)v);
    case KLY_SETTING_FLOAT: return kly_kdl_float(v);
    case KLY_SETTING_ENUM: return kly_kdl_str(doc, st->options[(uint32_t)v].name);
    }
    return kly_kdl_null();
}

void kly_settings_write_kdl(const KlySettings *s, KlyStrBuf *out) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *head = kly_kdl_add(&doc, NULL, "settings");
    kly_kdl_prop(&doc, head, "version", kly_kdl_int(SETTINGS_FILE_VERSION));
    kly_kdl_prop(&doc, head, "preset", kly_kdl_str(&doc, kly_preset_name(s->preset)));
    const Setting **sorted = kly_alloc(sizeof(Setting *) * (s->settings.len ? s->settings.len : 1));
    for (uint32_t i = 0; i < s->settings.len; ++i) sorted[i] = &s->settings.data[i];
    if (s->settings.len > 1) qsort(sorted, s->settings.len, sizeof(Setting *), cmp_key);
    for (uint32_t i = 0; i < s->settings.len; ++i) {
        const Setting *st = sorted[i];
        double base;
        if (!constrain(s, st, preset_target(st, s->preset), &base)) base = st->d.default_value;
        if (st->value == base) continue;
        KlyKdlNode *n = kly_kdl_add(&doc, NULL, st->d.key);
        kly_kdl_arg(&doc, n, value_kdl(&doc, st, st->value));
    }
    kly_free(sorted);
    kly_kdl_write(&doc.root, out);
    kly_kdl_free(&doc);
}

bool kly_settings_read_kdl(KlySettings *s, KlyStr text, KlyStrBuf *warnings) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    if (!kly_kdl_parse(&doc, text)) {
        if (warnings) kly_sb_appendf(warnings, "settings.user:%u: %s\n", doc.error_line, doc.error);
        kly_kdl_free(&doc);
        return false;
    }
    const KlyKdlNode *head = kly_kdl_child(&doc.root, "settings");
    KlyPreset preset = KLY_PRESET_CUSTOM;
    bool have_preset = false;
    if (head) {
        int64_t version = kly_kdl_as_int(kly_kdl_get_prop(head, "version"), SETTINGS_FILE_VERSION);
        if (version > SETTINGS_FILE_VERSION && warnings)
            kly_sb_appendf(warnings, "settings.user: version %lld is newer than this build\n", (long long)version);
        const char *pn = kly_kdl_as_str(kly_kdl_get_prop(head, "preset"), NULL);
        have_preset = pn && kly_preset_from_name(pn, &preset);
        if (pn && !have_preset && warnings) kly_sb_appendf(warnings, "settings.user: unknown preset '%s'\n", pn);
    }
    kly_settings_reset(s);
    if (have_preset && preset != KLY_PRESET_CUSTOM) kly_settings_apply_preset(s, kly_preset_name(preset));
    kly_kdl_foreach_child(&doc.root, n) {
        if (n == head) continue;
        int32_t idx = kly_settings_find(s, n->name);
        if (idx < 0) {
            if (warnings) kly_sb_appendf(warnings, "settings.user:%u: unknown setting '%s' ignored\n", n->line, n->name);
            continue;
        }
        const Setting *st = &s->settings.data[idx];
        const KlyKdlValue *v = kly_kdl_get_arg(n, 0);
        double val = 0;
        bool ok = v != NULL;
        if (ok && st->d.type == KLY_SETTING_BOOL) {
            ok = v->type == KLY_KDL_BOOL;
            val = ok && v->b;
        } else if (ok && st->d.type == KLY_SETTING_ENUM) {
            const char *name = kly_kdl_as_str(v, NULL);
            int32_t o = name ? option_index(st, name) : -1;
            ok = o >= 0;
            val = o;
        } else if (ok) {
            ok = kly_kdl_is_number(v);
            val = kly_kdl_as_float(v, 0);
        }
        if (!ok || !kly_setting_set(s, n->name, val)) {
            if (warnings) kly_sb_appendf(warnings, "settings.user:%u: bad value for '%s' ignored\n", n->line, n->name);
        }
    }
    if (have_preset && preset == KLY_PRESET_CUSTOM) s->preset = KLY_PRESET_CUSTOM;
    if (!head) detect_preset(s);
    kly_kdl_free(&doc);
    return true;
}

bool kly_settings_save_user(const KlySettings *s, const char *path) {
    KlyStrBuf sb = { 0 };
    kly_settings_write_kdl(s, &sb);
    KlyStr dir = kly_path_dirname(kly_str(path)); /* a game's folder in the user's config dir */
    if (dir.len) {
        char *d = kly_strndup(dir.ptr, dir.len);
        kly_fs_mkdirs(d);
        kly_free(d);
    }
    bool ok = kly_fs_write(path, sb.data ? sb.data : "", sb.len);
    if (!ok) kly_log_error("settings: cannot write '%s'", path);
    kly_sb_free(&sb);
    return ok;
}

bool kly_settings_load_user(KlySettings *s, const char *path, KlyStrBuf *warnings) {
    size_t n = 0;
    char *text = kly_fs_read(path, &n);
    if (!text) return false;
    bool ok = kly_settings_read_kdl(s, (KlyStr){ text, n }, warnings);
    kly_free(text);
    return ok;
}

/* ---- description ---- */

uint32_t kly_settings_count(const KlySettings *s) { return s->settings.len; }

bool kly_settings_info(const KlySettings *s, uint32_t index, KlySettingInfo *out) {
    if (index >= s->settings.len) return false;
    const Setting *st = &s->settings.data[index];
    *out = (KlySettingInfo){
        .key = st->d.key, .label = st->d.label, .description = st->d.description, .category = st->d.category,
        .units = st->d.units, .type = st->d.type, .reflect_type = st->rtype, .min = st->d.min,
        .max = effective_max(s, st), .step = st->d.step, .default_value = st->d.default_value,
        .option_count = st->d.option_count, .apply = st->d.apply, .preset_controlled = st->d.has_presets,
        .supported = supported(s, st),
    };
    return true;
}

bool kly_settings_option(const KlySettings *s, uint32_t index, uint32_t option, KlySettingOptionInfo *out) {
    if (index >= s->settings.len) return false;
    const Setting *st = &s->settings.data[index];
    if (option >= st->d.option_count) return false;
    *out = (KlySettingOptionInfo){ st->options[option].name, st->options[option].label,
                                   option_supported(s, st, option) };
    return true;
}

uint32_t kly_settings_category_count(const KlySettings *s) { return s->categories.len; }
const char *kly_settings_category(const KlySettings *s, uint32_t i) {
    return i < s->categories.len ? s->categories.data[i] : NULL;
}

uint32_t kly_settings_visible(const KlySettings *s, uint32_t category, uint32_t *indices, uint32_t cap) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < s->settings.len; ++i) {
        const Setting *st = &s->settings.data[i];
        if (st->category != category || !supported(s, st)) continue;
        if (indices && n < cap) indices[n] = i;
        n++;
    }
    return n;
}

void kly_settings_describe(const KlySettings *s, KlyKdlDoc *doc) {
    for (uint32_t c = 0; c < s->categories.len; ++c) {
        KlyKdlNode *cat = kly_kdl_add(doc, NULL, "category");
        kly_kdl_arg(doc, cat, kly_kdl_str(doc, s->categories.data[c]));
        for (uint32_t i = 0; i < s->settings.len; ++i) {
            const Setting *st = &s->settings.data[i];
            if (st->category != c || !supported(s, st)) continue;
            KlyKdlNode *n = kly_kdl_add(doc, cat, "setting");
            kly_kdl_arg(doc, n, kly_kdl_str(doc, st->d.key));
            kly_kdl_prop(doc, n, "type", kly_kdl_str(doc, g_type_names[st->d.type]));
            kly_kdl_prop(doc, n, "label", kly_kdl_str(doc, st->d.label));
            kly_kdl_prop(doc, n, "description", kly_kdl_str(doc, st->d.description));
            kly_kdl_prop(doc, n, "apply", kly_kdl_str(doc, g_apply_names[st->d.apply]));
            kly_kdl_prop(doc, n, "default", value_kdl(doc, st, st->d.default_value));
            if (st->d.type == KLY_SETTING_INT || st->d.type == KLY_SETTING_FLOAT) {
                bool is_int = st->d.type == KLY_SETTING_INT;
                double mx = effective_max(s, st);
                kly_kdl_prop(doc, n, "min", is_int ? kly_kdl_int((int64_t)st->d.min) : kly_kdl_float(st->d.min));
                kly_kdl_prop(doc, n, "max", is_int ? kly_kdl_int((int64_t)mx) : kly_kdl_float(mx));
                if (st->d.step > 0)
                    kly_kdl_prop(doc, n, "step", is_int ? kly_kdl_int((int64_t)st->d.step) : kly_kdl_float(st->d.step));
            }
            if (st->d.units) kly_kdl_prop(doc, n, "units", kly_kdl_str(doc, st->d.units));
            if (st->d.has_presets) kly_kdl_prop(doc, n, "presets", kly_kdl_bool(true));
            for (uint32_t o = 0; o < st->d.option_count; ++o) {
                if (!option_supported(s, st, o)) continue;
                KlyKdlNode *on = kly_kdl_add(doc, n, "option");
                kly_kdl_arg(doc, on, kly_kdl_str(doc, st->options[o].name));
                kly_kdl_prop(doc, on, "label", kly_kdl_str(doc, st->options[o].label));
            }
        }
    }
}
