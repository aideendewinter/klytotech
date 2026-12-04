/* Klytotech platform — input actions, per-tick sampling, recording and replay.
 *
 * Pure logic with no backend, so every path is testable by injecting events.
 * Determinism: action values depend only on the sequence of fed events and
 * tick calls; contributions are summed in binding order. */
#include "platform_internal.h"

#include "kly/fs.h"
#include "kly/log.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* ======================================================================
 * Input map
 * ====================================================================== */

KlyInputMap *kly_input_map_create(void) { return KLY_NEW(KlyInputMap); }

void kly_input_map_destroy(KlyInputMap *m) {
    if (!m) return;
    kly_vec_foreach(InputAction, a, &m->actions) kly_vec_free(&a->bindings);
    kly_vec_free(&m->actions);
    kly_free(m);
}

uint32_t kly_input_map_find(const KlyInputMap *m, const char *name) {
    const char *in = kly_intern_c(name);
    for (uint32_t i = 0; i < m->actions.len; ++i)
        if (m->actions.data[i].name == in) return i;
    return KLY_ACTION_NONE;
}

uint32_t kly_input_map_add_action(KlyInputMap *m, const char *name, KlyActionKind kind) {
    uint32_t existing = kly_input_map_find(m, name);
    if (existing != KLY_ACTION_NONE)
        return m->actions.data[existing].kind == kind ? existing : KLY_ACTION_NONE;
    InputAction *a = kly_vec_push_zero(&m->actions);
    a->name = kly_intern_c(name);
    a->kind = kind;
    a->clamp = true;
    return m->actions.len - 1;
}

void kly_input_map_set_clamp(KlyInputMap *m, uint32_t action, bool clamp) {
    KLY_CHECK(action < m->actions.len);
    m->actions.data[action].clamp = clamp;
}

static KlyBinding normalized(const KlyBinding *b);
void kly_input_map_bind(KlyInputMap *m, uint32_t action, const KlyBinding *b) {
    KLY_CHECK(action < m->actions.len);
    kly_vec_push(&m->actions.data[action].bindings, normalized(b));
}

uint32_t kly_input_map_action_count(const KlyInputMap *m) { return m->actions.len; }

const char *kly_input_map_action_name(const KlyInputMap *m, uint32_t action) {
    return action < m->actions.len ? m->actions.data[action].name : NULL;
}

KlyActionKind kly_input_map_action_kind(const KlyInputMap *m, uint32_t action) {
    KLY_CHECK(action < m->actions.len);
    return m->actions.data[action].kind;
}

uint32_t kly_input_map_binding_count(const KlyInputMap *m, uint32_t action) {
    return action < m->actions.len ? m->actions.data[action].bindings.len : 0;
}

bool kly_input_map_action_clamp(const KlyInputMap *m, uint32_t action) {
    return action < m->actions.len ? m->actions.data[action].clamp : true;
}

KlyBinding kly_input_map_binding(const KlyInputMap *m, uint32_t action, uint32_t i) {
    if (action >= m->actions.len || i >= m->actions.data[action].bindings.len) return (KlyBinding){ .gamepad = -1, .scale = 1, .threshold = 0.5f };
    return m->actions.data[action].bindings.data[i];
}

static KlyBinding normalized(const KlyBinding *b) {
    KlyBinding nb = *b;
    if (nb.scale == 0.0f) nb.scale = 1.0f;
    if (nb.threshold <= 0.0f) nb.threshold = 0.5f;
    if (nb.deadzone < 0.0f) nb.deadzone = 0.0f;
    if (nb.deadzone > 0.99f) nb.deadzone = 0.99f;
    return nb;
}

bool kly_input_map_set_binding(KlyInputMap *m, uint32_t action, uint32_t i, const KlyBinding *b) {
    if (action >= m->actions.len || i >= m->actions.data[action].bindings.len) return false;
    m->actions.data[action].bindings.data[i] = normalized(b);
    return true;
}

bool kly_input_map_remove_binding(KlyInputMap *m, uint32_t action, uint32_t i) {
    if (action >= m->actions.len || i >= m->actions.data[action].bindings.len) return false;
    kly_vec_remove_at(&m->actions.data[action].bindings, i);
    return true;
}

bool kly_input_map_remove_action(KlyInputMap *m, uint32_t action) {
    if (action >= m->actions.len) return false;
    kly_vec_free(&m->actions.data[action].bindings);
    kly_vec_remove_at(&m->actions, action);
    return true;
}

bool kly_input_map_rename_action(KlyInputMap *m, uint32_t action, const char *name) {
    if (action >= m->actions.len || !name || !name[0]) return false;
    uint32_t other = kly_input_map_find(m, name);
    if (other != KLY_ACTION_NONE && other != action) return false;
    m->actions.data[action].name = kly_intern_c(name);
    return true;
}

void kly_input_map_set_kind(KlyInputMap *m, uint32_t action, KlyActionKind kind) {
    KLY_CHECK(action < m->actions.len);
    m->actions.data[action].kind = kind;
}

bool kly_input_map_move_action(KlyInputMap *m, uint32_t from, uint32_t to) {
    if (from >= m->actions.len || to >= m->actions.len) return false;
    InputAction a = m->actions.data[from];
    kly_vec_remove_at(&m->actions, from);
    kly_vec_insert_at(&m->actions, to, a);
    return true;
}

static uint64_t hash_f32(uint64_t h, float f) {
    uint32_t bits;
    memcpy(&bits, &f, 4);
    return kly_hash_combine(h, bits);
}

uint64_t kly_input_map_hash(const KlyInputMap *m) {
    uint64_t h = kly_hash_u64(m->actions.len);
    kly_vec_foreach(const InputAction, a, &m->actions) {
        h = kly_hash_combine(h, kly_hash_cstr(a->name));
        h = kly_hash_combine(h, ((uint64_t)a->kind << 1) | a->clamp);
        kly_vec_foreach(const KlyBinding, b, &a->bindings) {
            h = kly_hash_combine(h, ((uint64_t)b->source << 32) | (uint32_t)b->code);
            h = kly_hash_combine(h, (uint32_t)b->gamepad);
            h = hash_f32(h, b->scale);
            h = hash_f32(h, b->deadzone);
            h = hash_f32(h, b->threshold);
        }
    }
    return h;
}

/* ---- KDL ---- */

static const struct {
    const char *node;
    KlyBindingSource source;
} binding_nodes[] = {
    { "key", KLY_BIND_KEY },
    { "mouse-button", KLY_BIND_MOUSE_BUTTON },
    { "mouse-axis", KLY_BIND_MOUSE_AXIS },
    { "mouse-wheel", KLY_BIND_MOUSE_WHEEL },
    { "gamepad-button", KLY_BIND_GAMEPAD_BUTTON },
    { "gamepad-axis", KLY_BIND_GAMEPAD_AXIS },
};

static int32_t parse_code(KlyBindingSource src, const char *name) {
    switch (src) {
    case KLY_BIND_KEY: {
        KlyKey k = kly_key_from_name(name);
        return k == KLY_KEY_UNKNOWN ? -1 : (int32_t)k;
    }
    case KLY_BIND_MOUSE_BUTTON: return kly_mouse_button_from_name(name);
    case KLY_BIND_MOUSE_AXIS:
    case KLY_BIND_MOUSE_WHEEL:
        if (name[0] && !name[1] && (name[0] == 'x' || name[0] == 'X')) return 0;
        if (name[0] && !name[1] && (name[0] == 'y' || name[0] == 'Y')) return 1;
        return -1;
    case KLY_BIND_GAMEPAD_BUTTON: return kly_gamepad_button_from_name(name);
    case KLY_BIND_GAMEPAD_AXIS: return kly_gamepad_axis_from_name(name);
    }
    return -1;
}

const char *kly_binding_source_name(KlyBindingSource src) {
    for (size_t i = 0; i < KLY_ARRAY_COUNT(binding_nodes); ++i)
        if (binding_nodes[i].source == src) return binding_nodes[i].node;
    return "";
}

int32_t kly_binding_code_from_name(KlyBindingSource src, const char *name) { return name ? parse_code(src, name) : -1; }

static const char *code_name(KlyBindingSource src, int32_t code);
const char *kly_binding_code_name(KlyBindingSource src, int32_t code) { return code_name(src, code); }

static const char *code_name(KlyBindingSource src, int32_t code) {
    switch (src) {
    case KLY_BIND_KEY: return kly_key_name((KlyKey)code);
    case KLY_BIND_MOUSE_BUTTON: return input_mouse_button_name(code);
    case KLY_BIND_MOUSE_AXIS:
    case KLY_BIND_MOUSE_WHEEL: return code ? "y" : "x";
    case KLY_BIND_GAMEPAD_BUTTON: return input_pad_button_name(code);
    case KLY_BIND_GAMEPAD_AXIS: return input_pad_axis_name(code);
    }
    return "";
}

#define LOAD_FAIL(line, ...)                                                            \
    do {                                                                                \
        if (err && err_cap) {                                                           \
            int n_ = snprintf(err, err_cap, "line %u: ", (unsigned)(line));             \
            if (n_ > 0 && (size_t)n_ < err_cap) snprintf(err + n_, err_cap - (size_t)n_, __VA_ARGS__); \
        }                                                                               \
        return false;                                                                   \
    } while (0)

bool kly_input_map_load_kdl(KlyInputMap *m, const KlyKdlNode *root, char *err, size_t err_cap) {
    kly_kdl_foreach_child(root, an) {
        if (strcmp(an->name, "action") != 0) continue;
        const char *name = kly_kdl_as_str(kly_kdl_get_arg(an, 0), NULL);
        if (!name || !name[0]) LOAD_FAIL(an->line, "action needs a name");
        const char *kind_s = kly_kdl_as_str(kly_kdl_get_prop(an, "kind"), "button");
        KlyActionKind kind;
        if (strcmp(kind_s, "button") == 0) kind = KLY_ACTION_BUTTON;
        else if (strcmp(kind_s, "axis") == 0) kind = KLY_ACTION_AXIS;
        else LOAD_FAIL(an->line, "action \"%s\": unknown kind \"%s\"", name, kind_s);
        uint32_t idx = kly_input_map_add_action(m, name, kind);
        if (idx == KLY_ACTION_NONE)
            LOAD_FAIL(an->line, "action \"%s\" redefined with a different kind", name);
        kly_input_map_set_clamp(m, idx, kly_kdl_as_bool(kly_kdl_get_prop(an, "clamp"), true));
        kly_kdl_foreach_child(an, bn) {
            int src = -1;
            for (size_t i = 0; i < KLY_ARRAY_COUNT(binding_nodes); ++i)
                if (strcmp(bn->name, binding_nodes[i].node) == 0) src = (int)binding_nodes[i].source;
            if (src < 0) LOAD_FAIL(bn->line, "unknown binding \"%s\"", bn->name);
            const char *cname = kly_kdl_as_str(kly_kdl_get_arg(bn, 0), NULL);
            if (!cname) LOAD_FAIL(bn->line, "%s needs a control name", bn->name);
            int32_t code = parse_code((KlyBindingSource)src, cname);
            if (code < 0) LOAD_FAIL(bn->line, "%s: unknown control \"%s\"", bn->name, cname);
            KlyBinding b = {
                .source = (KlyBindingSource)src,
                .code = code,
                .gamepad = (int32_t)kly_kdl_as_int(kly_kdl_get_prop(bn, "gamepad"), -1),
                .scale = (float)kly_kdl_as_float(kly_kdl_get_prop(bn, "scale"), 1.0),
                .deadzone = (float)kly_kdl_as_float(kly_kdl_get_prop(bn, "deadzone"), 0.0),
                .threshold = (float)kly_kdl_as_float(kly_kdl_get_prop(bn, "threshold"), 0.5),
            };
            kly_input_map_bind(m, idx, &b);
        }
    }
    return true;
}

bool kly_input_map_load_file(KlyInputMap *m, const char *path, char *err, size_t err_cap) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    bool ok = kly_kdl_parse_file(&doc, path);
    if (!ok) {
        if (err && err_cap) snprintf(err, err_cap, "%s:%u: %s", path, (unsigned)doc.error_line, doc.error);
    } else {
        ok = kly_input_map_load_kdl(m, &doc.root, err, err_cap);
    }
    kly_kdl_free(&doc);
    return ok;
}

/* The float as the shortest decimal that reads back as it (0.1, not
 * 0.10000000149011612). */
static double short_float(float f) {
    char buf[32];
    kly_format_float(f, buf, sizeof buf);
    return strtod(buf, NULL);
}

void kly_input_map_write_kdl(const KlyInputMap *m, KlyKdlDoc *doc, KlyKdlNode *root) {
    kly_vec_foreach(const InputAction, a, &m->actions) {
        KlyKdlNode *an = kly_kdl_add(doc, root, "action");
        kly_kdl_arg(doc, an, kly_kdl_str(doc, a->name));
        kly_kdl_prop(doc, an, "kind", kly_kdl_str(doc, a->kind == KLY_ACTION_AXIS ? "axis" : "button"));
        if (!a->clamp) kly_kdl_prop(doc, an, "clamp", kly_kdl_bool(false));
        kly_vec_foreach(const KlyBinding, b, &a->bindings) {
            const char *node = "key";
            for (size_t i = 0; i < KLY_ARRAY_COUNT(binding_nodes); ++i)
                if (binding_nodes[i].source == b->source) node = binding_nodes[i].node;
            KlyKdlNode *bn = kly_kdl_add(doc, an, node);
            kly_kdl_arg(doc, bn, kly_kdl_str(doc, code_name(b->source, b->code)));
            if (b->scale != 1.0f) kly_kdl_prop(doc, bn, "scale", kly_kdl_float(short_float(b->scale)));
            if (b->deadzone != 0.0f) kly_kdl_prop(doc, bn, "deadzone", kly_kdl_float(short_float(b->deadzone)));
            if (b->threshold != 0.5f) kly_kdl_prop(doc, bn, "threshold", kly_kdl_float(short_float(b->threshold)));
            if (b->gamepad >= 0) kly_kdl_prop(doc, bn, "gamepad", kly_kdl_int(b->gamepad));
        }
    }
}

/* ======================================================================
 * Live input state
 * ====================================================================== */

/* Per key/button: bit 0 = held now, bit 1 = went down since the last tick. */
enum { HELD = 1, TAPPED = 2 };

typedef struct Pad {
    bool connected;
    uint32_t device;
    uint8_t buttons[KLY_PAD_BUTTON_COUNT];
    float axes[KLY_PAD_AXIS_COUNT];
} Pad;

struct KlyInput {
    const KlyInputMap *map;
    uint8_t keys[KLY_KEY_COUNT];
    uint8_t mouse[KLY_MOUSE_BUTTON_COUNT];
    float mouse_delta[2], wheel[2];
    Pad pads[INPUT_MAX_PADS];
    KlyActionState *states;
    uint32_t state_cap;            /* entries in states and rec_last */
    uint64_t tick;

    KlyInputRecording *rec;
    KlyActionState *rec_last;      /* last recorded state per map action */

    const KlyInputRecording *replay;
    KlyBinReader replay_reader;
    uint64_t replay_tick;
    uint32_t *replay_to_map;       /* recording action -> map action or NONE */
    KlyActionState *replay_values; /* current value per recording action */
};

KlyInput *kly_input_create(const KlyInputMap *map) {
    KlyInput *in = KLY_NEW(KlyInput);
    in->map = map;
    uint32_t n = map->actions.len ? map->actions.len : 1;
    in->states = KLY_NEW_ARRAY(KlyActionState, n);
    in->rec_last = KLY_NEW_ARRAY(KlyActionState, n);
    in->state_cap = n;
    return in;
}

/* The map may gain actions after the input was made (the runtime hands out
 * a mutable map): grow the per-action state, new actions starting up. */
static void ensure_states(KlyInput *in) {
    uint32_t n = in->map->actions.len;
    if (n <= in->state_cap) return;
    uint32_t cap = KLY_MAX(n, in->state_cap * 2);
    KlyActionState *s = KLY_NEW_ARRAY(KlyActionState, cap), *l = KLY_NEW_ARRAY(KlyActionState, cap);
    memcpy(s, in->states, sizeof(KlyActionState) * in->state_cap);
    memcpy(l, in->rec_last, sizeof(KlyActionState) * in->state_cap);
    kly_free(in->states);
    kly_free(in->rec_last);
    in->states = s;
    in->rec_last = l;
    in->state_cap = cap;
}

/* Actions with state (the map may have grown since the last tick). */
static uint32_t live_actions(const KlyInput *in) { return KLY_MIN(in->map->actions.len, in->state_cap); }

static void stop_replay(KlyInput *in) {
    kly_free(in->replay_to_map);
    kly_free(in->replay_values);
    in->replay_to_map = NULL;
    in->replay_values = NULL;
    in->replay = NULL;
}

void kly_input_destroy(KlyInput *in) {
    if (!in) return;
    stop_replay(in);
    kly_free(in->states);
    kly_free(in->rec_last);
    kly_free(in);
}

static Pad *pad_for_device(KlyInput *in, uint32_t device) {
    for (uint32_t i = 0; i < INPUT_MAX_PADS; ++i)
        if (in->pads[i].connected && in->pads[i].device == device) return &in->pads[i];
    return NULL;
}

uint32_t kly_input_gamepad_slot(const KlyInput *in, uint32_t device) {
    for (uint32_t i = 0; i < INPUT_MAX_PADS; ++i)
        if (in->pads[i].connected && in->pads[i].device == device) return i;
    return UINT32_MAX;
}

static void press(uint8_t *s, bool down) {
    if (down) *s = (uint8_t)(*s | HELD | TAPPED);
    else *s = (uint8_t)(*s & ~HELD);
}

void kly_input_feed(KlyInput *in, const KlyEvent *ev) {
    switch (ev->type) {
    case KLY_EVENT_KEY_DOWN:
    case KLY_EVENT_KEY_UP:
        if (ev->key.key > 0 && ev->key.key < KLY_KEY_COUNT && !ev->key.repeat)
            press(&in->keys[ev->key.key], ev->type == KLY_EVENT_KEY_DOWN);
        break;
    case KLY_EVENT_MOUSE_BUTTON_DOWN:
    case KLY_EVENT_MOUSE_BUTTON_UP:
        if ((unsigned)ev->button.button < KLY_MOUSE_BUTTON_COUNT)
            press(&in->mouse[ev->button.button], ev->type == KLY_EVENT_MOUSE_BUTTON_DOWN);
        break;
    case KLY_EVENT_MOUSE_MOTION:
        in->mouse_delta[0] += ev->motion.dx;
        in->mouse_delta[1] += ev->motion.dy;
        break;
    case KLY_EVENT_MOUSE_WHEEL:
        in->wheel[0] += ev->wheel.x;
        in->wheel[1] += ev->wheel.y;
        break;
    case KLY_EVENT_GAMEPAD_ADDED:
        if (pad_for_device(in, ev->gamepad.device)) break;
        for (uint32_t i = 0; i < INPUT_MAX_PADS; ++i) {
            if (in->pads[i].connected) continue;
            memset(&in->pads[i], 0, sizeof(Pad));
            in->pads[i].connected = true;
            in->pads[i].device = ev->gamepad.device;
            break;
        }
        break;
    case KLY_EVENT_GAMEPAD_REMOVED: {
        Pad *p = pad_for_device(in, ev->gamepad.device);
        if (p) memset(p, 0, sizeof *p);
        break;
    }
    case KLY_EVENT_GAMEPAD_BUTTON_DOWN:
    case KLY_EVENT_GAMEPAD_BUTTON_UP: {
        Pad *p = pad_for_device(in, ev->gamepad.device);
        if (p && (unsigned)ev->gamepad.button < KLY_PAD_BUTTON_COUNT)
            press(&p->buttons[ev->gamepad.button], ev->type == KLY_EVENT_GAMEPAD_BUTTON_DOWN);
        break;
    }
    case KLY_EVENT_GAMEPAD_AXIS: {
        Pad *p = pad_for_device(in, ev->gamepad.device);
        if (p && (unsigned)ev->gamepad.button < KLY_PAD_AXIS_COUNT)
            p->axes[ev->gamepad.button] = ev->gamepad.value;
        break;
    }
    case KLY_EVENT_WINDOW_FOCUS_LOST: kly_input_release_all(in); break;
    default: break;
    }
}

void kly_input_release_all(KlyInput *in) {
    for (uint32_t i = 0; i < KLY_KEY_COUNT; ++i) in->keys[i] &= (uint8_t)~HELD;
    for (uint32_t i = 0; i < KLY_MOUSE_BUTTON_COUNT; ++i) in->mouse[i] &= (uint8_t)~HELD;
    for (uint32_t p = 0; p < INPUT_MAX_PADS; ++p) {
        for (uint32_t i = 0; i < KLY_PAD_BUTTON_COUNT; ++i) in->pads[p].buttons[i] &= (uint8_t)~HELD;
        for (uint32_t i = 0; i < KLY_PAD_AXIS_COUNT; ++i) in->pads[p].axes[i] = 0.0f;
    }
}

static float apply_deadzone(float v, float dz) {
    float a = fabsf(v);
    if (a <= dz) return 0.0f;
    float r = (a - dz) / (1.0f - dz);
    if (r > 1.0f) r = 1.0f;
    return v < 0.0f ? -r : r;
}

/* Contribution of one binding: *active = digital condition met; returns the
 * analog value (already scaled). */
static float eval_binding(const KlyInput *in, const KlyBinding *b, KlyActionKind kind, bool *active) {
    *active = false;
    switch (b->source) {
    case KLY_BIND_KEY:
        if (b->code > 0 && b->code < KLY_KEY_COUNT && in->keys[b->code]) *active = true;
        return *active ? b->scale : 0.0f;
    case KLY_BIND_MOUSE_BUTTON:
        if (b->code >= 0 && b->code < KLY_MOUSE_BUTTON_COUNT && in->mouse[b->code]) *active = true;
        return *active ? b->scale : 0.0f;
    case KLY_BIND_MOUSE_AXIS:
    case KLY_BIND_MOUSE_WHEEL: {
        const float *src = b->source == KLY_BIND_MOUSE_AXIS ? in->mouse_delta : in->wheel;
        float v = src[b->code & 1] * b->scale;
        *active = kind == KLY_ACTION_BUTTON ? v >= b->threshold : v != 0.0f;
        return v;
    }
    case KLY_BIND_GAMEPAD_BUTTON:
    case KLY_BIND_GAMEPAD_AXIS: {
        float best = 0.0f;
        for (uint32_t p = 0; p < INPUT_MAX_PADS; ++p) {
            const Pad *pad = &in->pads[p];
            if (!pad->connected || (b->gamepad >= 0 && (uint32_t)b->gamepad != p)) continue;
            float v;
            if (b->source == KLY_BIND_GAMEPAD_BUTTON) {
                if (b->code < 0 || b->code >= KLY_PAD_BUTTON_COUNT || !pad->buttons[b->code]) continue;
                *active = true;
                v = b->scale;
            } else {
                if (b->code < 0 || b->code >= KLY_PAD_AXIS_COUNT) continue;
                v = apply_deadzone(pad->axes[b->code], b->deadzone) * b->scale;
                if (kind == KLY_ACTION_BUTTON ? v >= b->threshold : v != 0.0f) *active = true;
            }
            /* Several pads on "any": the strongest wins (first on ties). */
            if (fabsf(v) > fabsf(best)) best = v;
        }
        return best;
    }
    }
    return 0.0f;
}

static void sample_live(KlyInput *in) {
    for (uint32_t i = 0; i < in->map->actions.len; ++i) {
        const InputAction *a = &in->map->actions.data[i];
        KlyActionState *s = &in->states[i];
        float value = 0.0f;
        bool down = false;
        kly_vec_foreach(const KlyBinding, b, &a->bindings) {
            bool active;
            float v = eval_binding(in, b, a->kind, &active);
            if (a->kind == KLY_ACTION_BUTTON) {
                down |= active;
                if (v > value) value = v;
            } else {
                value += v;
            }
        }
        if (a->kind == KLY_ACTION_AXIS) {
            if (a->clamp) value = KLY_CLAMP(value, -1.0f, 1.0f);
            down = value != 0.0f;
        } else if (value > 1.0f && a->clamp) {
            value = 1.0f;
        }
        s->value = value;
        s->down = down;
    }
}

static void clear_per_tick(KlyInput *in) {
    for (uint32_t i = 0; i < KLY_KEY_COUNT; ++i) in->keys[i] &= (uint8_t)~TAPPED;
    for (uint32_t i = 0; i < KLY_MOUSE_BUTTON_COUNT; ++i) in->mouse[i] &= (uint8_t)~TAPPED;
    for (uint32_t p = 0; p < INPUT_MAX_PADS; ++p)
        for (uint32_t i = 0; i < KLY_PAD_BUTTON_COUNT; ++i) in->pads[p].buttons[i] &= (uint8_t)~TAPPED;
    in->mouse_delta[0] = in->mouse_delta[1] = 0.0f;
    in->wheel[0] = in->wheel[1] = 0.0f;
}

/* ---- recording ---- */

static void rec_invalidate(KlyInputRecording *r) { r->cache_valid = false; }

static void record_tick(KlyInput *in) {
    KlyInputRecording *r = in->rec;
    /* Only the actions named in the recording's header: ones added to the
     * map after recording started would be indices a replay can't place. */
    uint32_t n = KLY_MIN(live_actions(in), r->actions.len), changed = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const KlyActionState *s = &in->states[i], *l = &in->rec_last[i];
        if (s->down != l->down || memcmp(&s->value, &l->value, sizeof(float)) != 0) changed++;
    }
    kly_bin_varu(&r->body, changed);
    for (uint32_t i = 0; i < n; ++i) {
        KlyActionState *s = &in->states[i], *l = &in->rec_last[i];
        if (s->down == l->down && memcmp(&s->value, &l->value, sizeof(float)) == 0) continue;
        kly_bin_varu(&r->body, i);
        kly_bin_u8(&r->body, s->down);
        kly_bin_f32(&r->body, s->value);
        *l = *s;
    }
    r->ticks++;
    rec_invalidate(r);
}

/* Reads one tick into replay_values; false at end or on corrupt data. */
static bool replay_read_tick(KlyInput *in) {
    const KlyInputRecording *r = in->replay;
    if (in->replay_tick >= r->ticks) return false;
    KlyBinReader *rd = &in->replay_reader;
    uint64_t changed = kly_bin_read_varu(rd);
    for (uint64_t c = 0; c < changed && !rd->failed; ++c) {
        uint64_t idx = kly_bin_read_varu(rd);
        bool down = kly_bin_read_u8(rd) != 0;
        float value = kly_bin_read_f32(rd);
        if (idx >= r->actions.len) {
            rd->failed = true;
            break;
        }
        in->replay_values[idx].down = down;
        in->replay_values[idx].value = value;
    }
    if (rd->failed) {
        kly_log_error("input replay: corrupt record at tick %llu", (unsigned long long)in->replay_tick);
        in->replay_tick = r->ticks;
        return false;
    }
    in->replay_tick++;
    return true;
}

static void sample_replay(KlyInput *in) {
    uint32_t n = in->map->actions.len;
    for (uint32_t i = 0; i < n; ++i) in->states[i].value = 0.0f, in->states[i].down = false;
    if (!replay_read_tick(in)) {
        memset(in->replay_values, 0, sizeof(KlyActionState) * (in->replay->actions.len ? in->replay->actions.len : 1));
        return;
    }
    for (uint32_t ri = 0; ri < in->replay->actions.len; ++ri) {
        uint32_t mi = in->replay_to_map[ri];
        if (mi == KLY_ACTION_NONE) continue;
        in->states[mi].value = in->replay_values[ri].value;
        in->states[mi].down = in->replay_values[ri].down;
    }
}

void kly_input_tick(KlyInput *in) {
    ensure_states(in);
    uint32_t n = in->map->actions.len;
    bool prev_down[64];
    bool *prev = n <= 64 ? prev_down : (bool *)kly_alloc(n);
    for (uint32_t i = 0; i < n; ++i) prev[i] = in->states[i].down;

    if (in->replay) sample_replay(in);
    else sample_live(in);

    for (uint32_t i = 0; i < n; ++i) {
        KlyActionState *s = &in->states[i];
        s->pressed = s->down && !prev[i];
        s->released = !s->down && prev[i];
    }
    if (prev != prev_down) kly_free(prev);
    if (in->rec) record_tick(in);
    clear_per_tick(in);
    in->tick++;
}

uint64_t kly_input_tick_index(const KlyInput *in) { return in->tick; }

const KlyActionState *kly_input_action(const KlyInput *in, uint32_t action) {
    static const KlyActionState none = { 0 };
    return action < live_actions(in) ? &in->states[action] : &none;
}

uint64_t kly_input_state_hash(const KlyInput *in) {
    uint64_t h = kly_hash_u64(in->tick);
    for (uint32_t i = 0; i < live_actions(in); ++i) {
        const KlyActionState *s = &in->states[i];
        h = kly_hash_combine(h, ((uint64_t)s->down << 2) | ((uint64_t)s->pressed << 1) | s->released);
        h = hash_f32(h, s->value);
    }
    return h;
}

/* ======================================================================
 * Recordings
 * ====================================================================== */

static const char rec_magic[8] = { 'K', 'L', 'Y', 'I', 'N', 'P', 'U', 'T' };
#define REC_VERSION 1u

KlyInputRecording *kly_input_recording_create(void) { return KLY_NEW(KlyInputRecording); }

void kly_input_recording_destroy(KlyInputRecording *r) {
    if (!r) return;
    kly_vec_free(&r->actions);
    kly_bin_free(&r->body);
    kly_bin_free(&r->cache);
    kly_free(r);
}

uint64_t kly_input_recording_ticks(const KlyInputRecording *r) { return r->ticks; }

/* Layout (little-endian): magic[8], u32 version, u64 map hash, u64 ticks,
 * varu action count, per action {str name, u8 kind}, then the tick records:
 * varu changed count, per change {varu action, u8 down, f32 value}. */
const uint8_t *kly_input_recording_bytes(const KlyInputRecording *r, size_t *size) {
    KlyInputRecording *m = (KlyInputRecording *)r; /* the cache is logically const */
    if (!m->cache_valid) {
        kly_vec_clear(&m->cache.bytes);
        kly_bin_bytes(&m->cache, rec_magic, sizeof rec_magic);
        kly_bin_u32(&m->cache, REC_VERSION);
        kly_bin_u64(&m->cache, r->map_hash);
        kly_bin_u64(&m->cache, r->ticks);
        kly_bin_varu(&m->cache, r->actions.len);
        kly_vec_foreach(const RecAction, a, &r->actions) {
            kly_bin_str(&m->cache, a->name);
            kly_bin_u8(&m->cache, (uint8_t)a->kind);
        }
        kly_bin_bytes(&m->cache, r->body.bytes.data, r->body.bytes.len);
        m->cache_valid = true;
    }
    *size = m->cache.bytes.len;
    return m->cache.bytes.data;
}

bool kly_input_recording_save(const KlyInputRecording *r, const char *path) {
    size_t size;
    const uint8_t *bytes = kly_input_recording_bytes(r, &size);
    return kly_fs_write(path, bytes, size);
}

KlyInputRecording *kly_input_recording_load(const char *path) {
    size_t size;
    char *data = kly_fs_read(path, &size);
    if (!data) {
        kly_log_error("input recording: can't read %s", path);
        return NULL;
    }
    KlyInputRecording *r = kly_input_recording_create();
    KlyBinReader rd = kly_bin_reader(data, size);
    const void *magic = kly_bin_read_bytes(&rd, sizeof rec_magic);
    uint32_t version = kly_bin_read_u32(&rd);
    r->map_hash = kly_bin_read_u64(&rd);
    r->ticks = kly_bin_read_u64(&rd);
    uint64_t count = kly_bin_read_varu(&rd);
    bool ok = !rd.failed && magic && memcmp(magic, rec_magic, sizeof rec_magic) == 0 &&
              version == REC_VERSION && count < (1u << 20);
    for (uint64_t i = 0; ok && i < count; ++i) {
        KlyStr name = kly_bin_read_str(&rd);
        uint8_t kind = kly_bin_read_u8(&rd);
        if (rd.failed || kind > KLY_ACTION_AXIS) {
            ok = false;
            break;
        }
        kly_vec_push(&r->actions, (RecAction){ kly_intern(name), (KlyActionKind)kind });
    }
    if (ok) {
        /* Validate the tick stream up front so replay never reads garbage. */
        size_t body_start = (size_t)(rd.p - (const uint8_t *)data);
        for (uint64_t t = 0; t < r->ticks && !rd.failed; ++t) {
            uint64_t changed = kly_bin_read_varu(&rd);
            for (uint64_t c = 0; c < changed && !rd.failed; ++c) {
                if (kly_bin_read_varu(&rd) >= count) rd.failed = true;
                kly_bin_read_u8(&rd);
                kly_bin_read_f32(&rd);
            }
        }
        ok = !rd.failed && kly_bin_remaining(&rd) == 0;
        if (ok) kly_bin_bytes(&r->body, data + body_start, size - body_start);
    }
    kly_free(data);
    if (!ok) {
        kly_log_error("input recording: %s is malformed", path);
        kly_input_recording_destroy(r);
        return NULL;
    }
    return r;
}

void kly_input_record(KlyInput *in, KlyInputRecording *rec) {
    in->rec = rec;
    if (!rec) return;
    ensure_states(in);
    kly_vec_clear(&rec->actions);
    kly_vec_clear(&rec->body.bytes);
    rec->ticks = 0;
    rec->map_hash = kly_input_map_hash(in->map);
    kly_vec_foreach(const InputAction, a, &in->map->actions)
        kly_vec_push(&rec->actions, (RecAction){ a->name, a->kind });
    memset(in->rec_last, 0, sizeof(KlyActionState) * (in->map->actions.len ? in->map->actions.len : 1));
    rec_invalidate(rec);
}

bool kly_input_replay(KlyInput *in, const KlyInputRecording *rec) {
    stop_replay(in);
    if (!rec) return true;
    ensure_states(in);
    uint32_t n = rec->actions.len ? rec->actions.len : 1;
    in->replay_to_map = (uint32_t *)kly_alloc(sizeof(uint32_t) * n);
    in->replay_values = KLY_NEW_ARRAY(KlyActionState, n);
    uint32_t matched = 0;
    for (uint32_t i = 0; i < rec->actions.len; ++i) {
        uint32_t mi = kly_input_map_find(in->map, rec->actions.data[i].name);
        if (mi != KLY_ACTION_NONE && in->map->actions.data[mi].kind != rec->actions.data[i].kind)
            mi = KLY_ACTION_NONE;
        in->replay_to_map[i] = mi;
        matched += mi != KLY_ACTION_NONE;
    }
    if (rec->map_hash != kly_input_map_hash(in->map))
        kly_log_warn("input replay: recording was made with a different input map");
    if (!matched && rec->actions.len) {
        stop_replay(in);
        return false;
    }
    in->replay = rec;
    in->replay_reader = kly_bin_reader(rec->body.bytes.data, rec->body.bytes.len);
    in->replay_tick = 0;
    return true;
}

bool kly_input_replay_finished(const KlyInput *in) {
    return !in->replay || in->replay_tick >= in->replay->ticks;
}
