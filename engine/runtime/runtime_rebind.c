/* Klytotech runtime — the player's bindings: rebinding at runtime.
 *
 * The project's input.kdl is the default map. The player's changes (a
 * script's kly_input_rebind, a listen the player answered, a reset) go
 * into input.user beside settings.user: the actions whose bindings differ
 * from the defaults, in input.kdl's format, read over the map at startup.
 * They are not part of saves.
 *
 * Determinism: the simulation only sees action states, which a recording
 * keeps. Bindings matter to it only through what scripts read
 * (kly_input_binding), so a recording also keeps the bindings in effect
 * when it started (rt_rebind_text, a session event) and every change: a
 * script's own calls repeat in a replay, and a listen's answer (a device
 * event, which a replay doesn't have) is a game UI event
 * (KLY_GAME_UI_REBIND), recorded and applied at the start of a tick like
 * the UI's. A replay applies the recorded bindings, never the player's
 * file, and writes nothing. */
#include "runtime_internal.h"

#include "kly/fs.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Mouse motion (window pixels) that counts as an answer to a listen. */
#define LISTEN_MOTION_PX 40.0f

typedef struct RtRebind {
    char *defaults;            /* the project's map as KDL (reset) */
    char *path;                /* input.user, NULL: none (no settings path) */
    bool dirty;                /* the map differs from input.user */
    bool listening;
    char action[64];
    uint32_t slot, sources;
    float motion_x, motion_y;  /* mouse motion since listening began */
} RtRebind;

static RtRebind *rb_of(const KlyRuntime *rt) { return rt->rebind; }

/* ---- bindings as text ---- */

static const char *source_label(KlyBindingSource src) {
    switch (src) {
    case KLY_BIND_KEY: return "";
    case KLY_BIND_MOUSE_BUTTON: return "Mouse ";
    case KLY_BIND_MOUSE_AXIS: return "Mouse ";
    case KLY_BIND_MOUSE_WHEEL: return "Wheel ";
    case KLY_BIND_GAMEPAD_BUTTON: return "Gamepad ";
    case KLY_BIND_GAMEPAD_AXIS: return "Gamepad ";
    }
    return "";
}

static bool binding_label(const KlyRuntime *rt, const KlyBinding *b, char *buf, uint32_t cap) {
    KLY_UNUSED(rt);
    if (!b || !buf || !cap) return false;
    const char *code = kly_binding_code_name(b->source, b->code);
    if (!code[0]) return false;
    char name[64];
    snprintf(name, sizeof name, "%s", code);
    /* "left" -> "Left", "left_x" -> "Left X" */
    bool up = true;
    for (char *c = name; *c; c++) {
        if (*c == '_') {
            *c = ' ';
            up = true;
            continue;
        }
        if (up && *c >= 'a' && *c <= 'z') *c = (char)(*c - 'a' + 'A');
        up = false;
    }
    bool axis = b->source == KLY_BIND_MOUSE_AXIS || b->source == KLY_BIND_GAMEPAD_AXIS || b->source == KLY_BIND_MOUSE_WHEEL;
    snprintf(buf, cap, "%s%s%s", axis && b->scale < 0 ? "-" : "", source_label(b->source), name);
    return true;
}

/* One binding as an input.kdl node ("key \"F\"", "mouse-axis \"x\" scale=-0.1"). */
static void binding_text(const KlyBinding *b, KlyStrBuf *out) {
    char f[32];
    kly_sb_appendf(out, "%s \"%s\"", kly_binding_source_name(b->source), kly_binding_code_name(b->source, b->code));
    if (b->scale != 0 && b->scale != 1.0f) {
        kly_format_float(b->scale, f, sizeof f);
        kly_sb_appendf(out, " scale=%s", f);
    }
    if (b->deadzone != 0) {
        kly_format_float(b->deadzone, f, sizeof f);
        kly_sb_appendf(out, " deadzone=%s", f);
    }
    if (b->threshold != 0 && b->threshold != 0.5f) {
        kly_format_float(b->threshold, f, sizeof f);
        kly_sb_appendf(out, " threshold=%s", f);
    }
    if (b->gamepad >= 0 && (b->source == KLY_BIND_GAMEPAD_AXIS || b->source == KLY_BIND_GAMEPAD_BUTTON))
        kly_sb_appendf(out, " gamepad=%d", b->gamepad);
}

/* A binding from its node's text, read by the input map's own loader. */
static bool binding_parse(const char *text, KlyBinding *out) {
    KlyStrBuf t = { 0 };
    kly_sb_appendf(&t, "action \"b\" kind=\"axis\" {\n    %s\n}\n", text);
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyInputMap *m = kly_input_map_create();
    char err[128];
    bool ok = kly_kdl_parse(&doc, kly_sb_str(&t)) && kly_input_map_load_kdl(m, &doc.root, err, sizeof err) &&
              kly_input_map_action_count(m) == 1 && kly_input_map_binding_count(m, 0) == 1;
    if (ok) *out = kly_input_map_binding(m, 0, 0);
    kly_input_map_destroy(m);
    kly_kdl_free(&doc);
    kly_sb_free(&t);
    return ok;
}

/* ---- maps ---- */

static KlyInputMap *map_from_text(const char *text) {
    KlyInputMap *m = kly_input_map_create();
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    char err[128];
    if (!text || !kly_kdl_parse(&doc, kly_str(text)) || !kly_input_map_load_kdl(m, &doc.root, err, sizeof err)) {
        kly_input_map_destroy(m);
        m = NULL;
    }
    kly_kdl_free(&doc);
    return m;
}

static char *map_text(const KlyInputMap *m) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    kly_input_map_write_kdl(m, &doc, &doc.root);
    KlyStrBuf out = { 0 };
    kly_kdl_write(&doc.root, &out);
    kly_kdl_free(&doc);
    char *s = kly_strdup(out.len ? kly_sb_cstr(&out) : "");
    kly_sb_free(&out);
    return s;
}

static bool same_bindings(const KlyInputMap *a, uint32_t ia, const KlyInputMap *b, uint32_t ib) {
    uint32_t n = kly_input_map_binding_count(a, ia);
    if (n != kly_input_map_binding_count(b, ib)) return false;
    for (uint32_t i = 0; i < n; i++) {
        KlyBinding x = kly_input_map_binding(a, ia, i), y = kly_input_map_binding(b, ib, i);
        if (memcmp(&x, &y, sizeof x) != 0) return false;
    }
    return true;
}

/* Action `a` of dst takes the bindings of action `as` of src. */
static void copy_bindings(KlyInputMap *dst, uint32_t a, const KlyInputMap *src, uint32_t as) {
    while (kly_input_map_binding_count(dst, a)) kly_input_map_remove_binding(dst, a, kly_input_map_binding_count(dst, a) - 1);
    for (uint32_t i = 0; i < kly_input_map_binding_count(src, as); i++) {
        KlyBinding b = kly_input_map_binding(src, as, i);
        kly_input_map_bind(dst, a, &b);
    }
}

/* The bindings of src's actions (by name, same kind) into the runtime's map. */
static uint32_t apply_map(KlyRuntime *rt, const KlyInputMap *src, const char *action) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < kly_input_map_action_count(src); i++) {
        const char *name = kly_input_map_action_name(src, i);
        if (action && strcmp(action, name) != 0) continue;
        uint32_t a = kly_input_map_find(rt->input_map, name);
        if (a == KLY_ACTION_NONE || kly_input_map_action_kind(rt->input_map, a) != kly_input_map_action_kind(src, i)) continue;
        copy_bindings(rt->input_map, a, src, i);
        n++;
    }
    return n;
}

bool rt_rebind_apply_text(KlyRuntime *rt, const char *text) {
    KlyInputMap *m = map_from_text(text);
    if (!m) return false;
    apply_map(rt, m, NULL);
    kly_input_map_destroy(m);
    return true;
}

char *rt_rebind_text(const KlyRuntime *rt) { return map_text(rt->input_map); }

/* ---- the player's file ---- */

static void changed(KlyRuntime *rt) {
    RtRebind *r = rb_of(rt);
    if (r && !rt_session_replaying(rt)) r->dirty = true;
}

void rt_rebind_save(KlyRuntime *rt) {
    RtRebind *r = rb_of(rt);
    if (!r || !r->dirty || !r->path) return;
    r->dirty = false;
    KlyInputMap *def = map_from_text(r->defaults);
    if (!def) return;
    /* the actions whose bindings differ from the project's */
    KlyInputMap *diff = kly_input_map_create();
    for (uint32_t a = 0; a < kly_input_map_action_count(rt->input_map); a++) {
        const char *name = kly_input_map_action_name(rt->input_map, a);
        uint32_t d = kly_input_map_find(def, name);
        if (d != KLY_ACTION_NONE && same_bindings(rt->input_map, a, def, d)) continue;
        uint32_t x = kly_input_map_add_action(diff, name, kly_input_map_action_kind(rt->input_map, a));
        kly_input_map_set_clamp(diff, x, kly_input_map_action_clamp(rt->input_map, a));
        copy_bindings(diff, x, rt->input_map, a);
    }
    if (!kly_input_map_action_count(diff)) {
        if (kly_fs_exists(r->path)) kly_fs_remove(r->path);
    } else {
        char *text = map_text(diff);
        KlyStrBuf out = { 0 };
        kly_sb_append_c(&out, "// The player's bindings over the game's input.kdl (written by the game).\n");
        kly_sb_append_c(&out, text);
        if (!kly_fs_write(r->path, out.data, out.len)) kly_log_warn("runtime: could not write %s", r->path);
        kly_sb_free(&out);
        kly_free(text);
    }
    kly_input_map_destroy(diff);
    kly_input_map_destroy(def);
}

void rt_rebind_init(KlyRuntime *rt) {
    RtRebind *r = KLY_NEW(RtRebind);
    rt->rebind = r;
    r->defaults = map_text(rt->input_map);
    if (rt->settings_path && rt->settings_path[0]) {
        KlyStr dir = kly_path_dirname(kly_str(rt->settings_path));
        KlyStrBuf p = { 0 };
        if (dir.len) kly_sb_appendf(&p, KLY_STR_FMT "/", KLY_STR_ARG(dir));
        kly_sb_append_c(&p, "input.user");
        r->path = kly_strdup(kly_sb_cstr(&p));
        kly_sb_free(&p);
    }
    if (r->path && kly_fs_exists(r->path)) {
        size_t n = 0;
        char *text = kly_fs_read(r->path, &n);
        if (!text || !rt_rebind_apply_text(rt, text)) kly_log_warn("runtime: %s is not a valid input map; ignored", r->path);
        kly_free(text);
    }
}

void rt_rebind_free(KlyRuntime *rt) {
    RtRebind *r = rb_of(rt);
    if (!r) return;
    kly_free(r->defaults);
    kly_free(r->path);
    kly_free(r);
    rt->rebind = NULL;
}

/* ---- listening ---- */

/* Answers a listen: the event the tick will see (and a recording keep). */
static void answer(KlyRuntime *rt, KlyBindingSource src, int32_t code, float sign) {
    RtRebind *r = rb_of(rt);
    r->listening = false;
    uint32_t a = kly_input_map_find(rt->input_map, r->action);
    if (a == KLY_ACTION_NONE) return;
    KlyBinding b = { .source = src, .code = code, .gamepad = -1, .scale = src == KLY_BIND_MOUSE_AXIS ? 0.1f : 1.0f,
                     .threshold = 0.5f };
    if (src == KLY_BIND_GAMEPAD_AXIS) b.deadzone = 0.2f;
    if (r->slot < kly_input_map_binding_count(rt->input_map, a)) {
        /* the slot's settings stay (as the Input Map's Capture does); a
         * different kind of control starts from its own */
        KlyBinding old = kly_input_map_binding(rt->input_map, a, r->slot);
        bool same_kind = (old.source == KLY_BIND_MOUSE_AXIS) == (src == KLY_BIND_MOUSE_AXIS);
        if (same_kind) b.scale = fabsf(old.scale != 0 ? old.scale : 1.0f);
        b.gamepad = old.gamepad;
        b.threshold = old.threshold;
        if (old.source == src) b.deadzone = old.deadzone;
    }
    b.scale = sign < 0 ? -fabsf(b.scale) : b.scale;
    KlyStrBuf t = { 0 };
    binding_text(&b, &t);
    kly_runtime_ui_push_event(rt, KLY_GAME_UI_REBIND, r->action, "input.bound", (float)r->slot, kly_sb_cstr(&t));
    kly_sb_free(&t);
}

bool rt_rebind_event(KlyRuntime *rt, const KlyEvent *ev) {
    RtRebind *r = rb_of(rt);
    if (!r || !r->listening || rt_session_replaying(rt)) return false; /* a replay's answers are recorded */
    uint32_t want = r->sources ? r->sources : ~0u;
    switch (ev->type) {
    case KLY_EVENT_KEY_DOWN:
        if (ev->key.repeat) return true;
        if (ev->key.key == KLY_KEY_ESCAPE) {
            r->listening = false;
            kly_runtime_ui_push_event(rt, KLY_GAME_UI_REBIND, r->action, "input.cancelled", (float)r->slot, "");
            return true;
        }
        if (!(want & KLY_LISTEN_KEYS) || !kly_binding_code_name(KLY_BIND_KEY, (int32_t)ev->key.key)[0]) return true;
        answer(rt, KLY_BIND_KEY, (int32_t)ev->key.key, 1);
        return true;
    case KLY_EVENT_MOUSE_BUTTON_DOWN:
        if (want & KLY_LISTEN_MOUSE_BUTTONS) answer(rt, KLY_BIND_MOUSE_BUTTON, (int32_t)ev->button.button, 1);
        return (want & KLY_LISTEN_MOUSE_BUTTONS) != 0;
    case KLY_EVENT_MOUSE_WHEEL:
        if (!(want & KLY_LISTEN_MOUSE_WHEEL)) return false;
        if (fabsf(ev->wheel.y) >= fabsf(ev->wheel.x)) answer(rt, KLY_BIND_MOUSE_WHEEL, 1, ev->wheel.y < 0 ? -1.0f : 1.0f);
        else answer(rt, KLY_BIND_MOUSE_WHEEL, 0, ev->wheel.x < 0 ? -1.0f : 1.0f);
        return true;
    case KLY_EVENT_MOUSE_MOTION:
        if (!(want & KLY_LISTEN_MOUSE_MOTION)) return false;
        r->motion_x += ev->motion.dx;
        r->motion_y += ev->motion.dy;
        if (fabsf(r->motion_x) >= LISTEN_MOTION_PX && fabsf(r->motion_x) >= fabsf(r->motion_y))
            answer(rt, KLY_BIND_MOUSE_AXIS, 0, r->motion_x < 0 ? -1.0f : 1.0f);
        else if (fabsf(r->motion_y) >= LISTEN_MOTION_PX)
            answer(rt, KLY_BIND_MOUSE_AXIS, 1, r->motion_y < 0 ? -1.0f : 1.0f);
        return false; /* the game still sees the motion */
    case KLY_EVENT_GAMEPAD_BUTTON_DOWN:
        if (want & KLY_LISTEN_GAMEPAD_BUTTONS) answer(rt, KLY_BIND_GAMEPAD_BUTTON, ev->gamepad.button, 1);
        return (want & KLY_LISTEN_GAMEPAD_BUTTONS) != 0;
    case KLY_EVENT_GAMEPAD_AXIS:
        if (!(want & KLY_LISTEN_GAMEPAD_AXES) || fabsf(ev->gamepad.value) < 0.5f) return false; /* resting sticks */
        answer(rt, KLY_BIND_GAMEPAD_AXIS, ev->gamepad.button, ev->gamepad.value < 0 ? -1.0f : 1.0f);
        return true;
    default: return false;
    }
}

/* A KLY_GAME_UI_REBIND event as a tick takes it (live or replayed). */
static bool api_input_rebind(KlyRuntime *rt, const char *action, uint32_t slot, const KlyBinding *b);
static bool api_input_listen(KlyRuntime *rt, const char *action, uint32_t slot, uint32_t sources);
static bool api_input_reset(KlyRuntime *rt, const char *action);

void rt_rebind_tick_event(KlyRuntime *rt, const char *action, float slot, const char *how, const char *text) {
    RtRebind *r = rb_of(rt);
    /* the outside calls (kly_runtime_rebind_*), taken at a tick's start */
    if (!strcmp(how, "input.reset")) {
        api_input_reset(rt, action[0] ? action : NULL);
        return;
    }
    if (!strcmp(how, "input.listen")) {
        api_input_listen(rt, action, slot >= 0 ? (uint32_t)slot : 0, (uint32_t)strtoul(text, NULL, 10));
        return;
    }
    if (!(slot >= 0)) return;
    if (!strcmp(how, "input.set")) {
        if (!text[0]) api_input_rebind(rt, action, (uint32_t)slot, NULL);
        else {
            KlyBinding b;
            if (binding_parse(text, &b)) api_input_rebind(rt, action, (uint32_t)slot, &b);
        }
        return;
    }
    if (r && r->listening && strcmp(r->action, action) == 0) r->listening = false; /* a replay's answer */
    if (strcmp(how, "input.bound") != 0) return;
    uint32_t a = kly_input_map_find(rt->input_map, action);
    KlyBinding b;
    if (a == KLY_ACTION_NONE || !binding_parse(text, &b)) return;
    uint32_t s = (uint32_t)slot;
    if (s < kly_input_map_binding_count(rt->input_map, a)) kly_input_map_set_binding(rt->input_map, a, s, &b);
    else kly_input_map_bind(rt->input_map, a, &b);
    changed(rt);
}

/* ---- the game API ---- */

static bool api_input_rebind(KlyRuntime *rt, const char *action, uint32_t slot, const KlyBinding *b) {
    uint32_t a = action ? kly_input_map_find(rt->input_map, action) : KLY_ACTION_NONE;
    if (a == KLY_ACTION_NONE) return false;
    uint32_t n = kly_input_map_binding_count(rt->input_map, a);
    bool ok;
    if (!b) ok = slot < n && kly_input_map_remove_binding(rt->input_map, a, slot);
    else if (!kly_binding_code_name(b->source, b->code)[0]) ok = false;
    else if (slot < n) ok = kly_input_map_set_binding(rt->input_map, a, slot, b);
    else if (slot == n) ok = (kly_input_map_bind(rt->input_map, a, b), true);
    else ok = false;
    if (ok) changed(rt);
    return ok;
}

static bool api_input_listen(KlyRuntime *rt, const char *action, uint32_t slot, uint32_t sources) {
    RtRebind *r = rb_of(rt);
    if (!r || !action || kly_input_map_find(rt->input_map, action) == KLY_ACTION_NONE || strlen(action) >= sizeof r->action)
        return false;
    r->listening = true;
    snprintf(r->action, sizeof r->action, "%s", action);
    r->slot = slot;
    r->sources = sources;
    r->motion_x = r->motion_y = 0;
    return true;
}

static bool api_input_listening(const KlyRuntime *rt, const char **action) {
    const RtRebind *r = rb_of(rt);
    if (!r || !r->listening) return false;
    if (action) *action = r->action;
    return true;
}

static bool api_input_reset(KlyRuntime *rt, const char *action) {
    RtRebind *r = rb_of(rt);
    KlyInputMap *def = r ? map_from_text(r->defaults) : NULL;
    if (!def) return false;
    uint32_t n = apply_map(rt, def, action);
    kly_input_map_destroy(def);
    if (n) changed(rt);
    return n > 0;
}

static bool api_input_binding(const KlyRuntime *rt, const char *action, uint32_t i, KlyBinding *out) {
    uint32_t a = action ? kly_input_map_find(rt->input_map, action) : KLY_ACTION_NONE;
    if (a == KLY_ACTION_NONE || i >= kly_input_map_binding_count(rt->input_map, a)) return false;
    if (out) *out = kly_input_map_binding(rt->input_map, a, i);
    return true;
}

void rt_rebind_api_init(KlyGameApi *g) {
    g->input_rebind = api_input_rebind;
    g->input_listen = api_input_listen;
    g->input_listening = api_input_listening;
    g->input_reset = api_input_reset;
    g->input_binding = api_input_binding;
    g->input_binding_label = binding_label;
}

/* ---- public ---- */

/* From outside the game (a tool, a test, the editor): checked now, made
 * at the start of the next tick as a game UI event, so a recording keeps
 * it and a replay makes it at the same point. */
static uint32_t action_of(const KlyRuntime *rt, const char *action) {
    return action && strlen(action) < sizeof rt->rebind->action ? kly_input_map_find(rt->input_map, action) : KLY_ACTION_NONE;
}

bool kly_runtime_rebind(KlyRuntime *rt, const char *action, uint32_t slot, const KlyBinding *b) {
    uint32_t a = rt->rebind ? action_of(rt, action) : KLY_ACTION_NONE;
    if (a == KLY_ACTION_NONE) return false;
    uint32_t n = kly_input_map_binding_count(rt->input_map, a);
    if (b ? slot > n || !kly_binding_code_name(b->source, b->code)[0] : slot >= n) return false;
    KlyStrBuf t = { 0 };
    if (b) binding_text(b, &t);
    kly_runtime_ui_push_event(rt, KLY_GAME_UI_REBIND, action, "input.set", (float)slot, b ? kly_sb_cstr(&t) : "");
    kly_sb_free(&t);
    return true;
}
bool kly_runtime_rebind_listen(KlyRuntime *rt, const char *action, uint32_t slot, uint32_t sources) {
    if (!rt->rebind || action_of(rt, action) == KLY_ACTION_NONE) return false;
    char text[16];
    snprintf(text, sizeof text, "%u", sources);
    kly_runtime_ui_push_event(rt, KLY_GAME_UI_REBIND, action, "input.listen", (float)slot, text);
    return true;
}
bool kly_runtime_rebind_reset(KlyRuntime *rt, const char *action) {
    if (!rt->rebind || (action && action_of(rt, action) == KLY_ACTION_NONE)) return false;
    kly_runtime_ui_push_event(rt, KLY_GAME_UI_REBIND, action ? action : "", "input.reset", 0, "");
    return true;
}
const char *kly_runtime_bindings_path(const KlyRuntime *rt) { return rt->rebind ? rt->rebind->path : NULL; }
