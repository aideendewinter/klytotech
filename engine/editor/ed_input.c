/* Klytotech editor — the Input Map panel: the project's input.kdl.
 *
 * The editor holds the map as the runtime reads it (kly/platform.h,
 * KlyInputMap) plus the file's other nodes, kept as they are. Actions
 * (button or axis, clamped or not) and their bindings (keys, mouse
 * buttons, axes and wheel, gamepad buttons and axes, each with scale,
 * deadzone, threshold and pad slot) are edited in the panel; "Capture"
 * takes the next key, button, wheel, stick or mouse motion the editor
 * sees as a binding. An action's header menu removes it or resets it to
 * the default map's (for the default actions) or to no bindings. Each
 * change is one undo step (the file's text before and after). The file is
 * one of the editor's own serializations (ed_files.c): unsaved while the
 * text differs, written on save, and the project's default map is written
 * by New Project so the runtime and the panel start from the same actions. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/editor_undo.h"
#include "kly/fs.h"
#include "kly/log.h"

#include <math.h>
#include <stdio.h>

/* Mouse motion (window pixels) that Capture takes as a binding. */
#define ED_INPUT_MOTION_PX 100.0f

struct EdInput {
    KlyInputMap *map;          /* NULL: the project has no input.kdl (the runtime's built-in map) */
    char *extras;              /* the file's nodes other than `action` (text), or NULL */
    char error[256];
    /* capture */
    bool capturing;
    uint32_t cap_action, cap_index;
    uint64_t cap_frame;        /* events from the frame after the click count */
    float cap_motion_x, cap_motion_y; /* mouse motion since capture began */
    /* panel */
    uint32_t selected;
    char new_action[64];
    char rename[64];
    int32_t renaming;
};

static const char k_default_map[] =
    "action \"move_x\" kind=\"axis\" {\n"
    "    key \"D\"\n"
    "    key \"A\" scale=-1.0\n"
    "    gamepad-axis \"left_x\" deadzone=0.2\n"
    "}\n"
    "action \"move_z\" kind=\"axis\" {\n"
    "    key \"S\"\n"
    "    key \"W\" scale=-1.0\n"
    "    gamepad-axis \"left_y\" deadzone=0.2\n"
    "}\n"
    "action \"move_y\" kind=\"axis\" {\n"
    "    key \"E\"\n"
    "    key \"Q\" scale=-1.0\n"
    "}\n"
    "action \"jump\" kind=\"button\" {\n"
    "    key \"Space\"\n"
    "    gamepad-button \"south\"\n"
    "}\n"
    "action \"look_x\" kind=\"axis\" clamp=#false {\n"
    "    mouse-axis \"x\" scale=0.1\n"
    "    gamepad-axis \"right_x\" deadzone=0.2\n"
    "}\n"
    "action \"look_y\" kind=\"axis\" clamp=#false {\n"
    "    mouse-axis \"y\" scale=-0.1\n"
    "    gamepad-axis \"right_y\" scale=-1.0 deadzone=0.2\n"
    "}\n";

const char *ed_input_default_text(void) { return k_default_map; }

static void input_path(KlyEditor *ed, KlyStrBuf *out) {
    kly_sb_clear(out);
    kly_path_join(out, ed->root, "input.kdl");
}

static EdInput *state(KlyEditor *ed) {
    if (!ed->input) {
        ed->input = KLY_NEW(EdInput);
        ed->input->renaming = -1;
    }
    return ed->input;
}

/* Reads text into the state (map and extras); false keeps the old ones. */
static bool parse_into(EdInput *in, KlyStr text, char *err, size_t cap) {
    KlyKdlDoc d;
    kly_kdl_init(&d);
    if (!kly_kdl_parse(&d, text)) {
        snprintf(err, cap, "input.kdl:%u: %s", d.error_line, d.error);
        kly_kdl_free(&d);
        return false;
    }
    KlyInputMap *m = kly_input_map_create();
    if (!kly_input_map_load_kdl(m, &d.root, err, cap)) {
        kly_input_map_destroy(m);
        kly_kdl_free(&d);
        return false;
    }
    kly_input_map_destroy(in->map);
    in->map = m;
    /* the other nodes, as text written after the actions */
    KlyStrBuf ex = { 0 };
    kly_kdl_foreach_child(&d.root, n) {
        if (strcmp(n->name, "action") == 0) continue;
        KlyKdlNode one = *n, root = { 0 };
        one.next = NULL;
        root.first_child = root.last_child = &one;
        root.child_count = 1;
        kly_kdl_write(&root, &ex);
    }
    kly_free(in->extras);
    in->extras = ex.len ? kly_strdup(kly_sb_cstr(&ex)) : NULL;
    kly_sb_free(&ex);
    kly_kdl_free(&d);
    return true;
}

bool ed_input_text(KlyEditor *ed, KlyStrBuf *out) {
    EdInput *in = ed->input;
    if (!in || !in->map) return false;
    KlyKdlDoc d;
    kly_kdl_init(&d);
    kly_input_map_write_kdl(in->map, &d, &d.root);
    kly_kdl_write(&d.root, out);
    kly_kdl_free(&d);
    if (in->extras) kly_sb_append_c(out, in->extras);
    return true;
}

void ed_input_open(KlyEditor *ed) {
    ed_input_close(ed);
    EdInput *in = state(ed);
    KlyStrBuf p = { 0 };
    input_path(ed, &p);
    size_t n = 0;
    char *text = kly_fs_read(kly_sb_cstr(&p), &n);
    if (text && !parse_into(in, (KlyStr){ text, n }, in->error, sizeof in->error))
        kly_log_warn("editor: %s (the Input Map panel shows the file's map once it reads)", in->error);
    kly_free(text);
    kly_sb_free(&p);
}

void ed_input_close(KlyEditor *ed) {
    EdInput *in = ed->input;
    if (!in) return;
    kly_input_map_destroy(in->map);
    kly_free(in->extras);
    kly_free(in);
    ed->input = NULL;
}

const KlyInputMap *kly_editor_input_map(const KlyEditor *ed) { return ed->input ? ed->input->map : NULL; }

/* ---- undo: the file's text before and after ---- */

typedef struct InputCmd {
    KlyEditor *ed;
    char *before, *after;      /* NULL = no map */
} InputCmd;

static void put_text(KlyEditor *ed, const char *text) {
    EdInput *in = state(ed);
    if (!text) {
        kly_input_map_destroy(in->map);
        in->map = NULL;
        return;
    }
    char err[256];
    parse_into(in, kly_str(text), err, sizeof err);
}
static void input_undo(void *d) { InputCmd *c = d; put_text(c->ed, c->before); }
static void input_redo(void *d) { InputCmd *c = d; put_text(c->ed, c->after); }
static void input_free(void *d) {
    InputCmd *c = d;
    kly_free(c->before);
    kly_free(c->after);
    kly_free(c);
}

static char *current_text(KlyEditor *ed) {
    KlyStrBuf t = { 0 };
    if (!ed_input_text(ed, &t)) return NULL;
    char *s = kly_strdup(kly_sb_cstr(&t));
    kly_sb_free(&t);
    return s;
}

/* Before an edit: the map exists (a project without input.kdl starts from
 * the runtime's actions as the default map) and its text is taken. */
static char *edit_begin(KlyEditor *ed) {
    EdInput *in = state(ed);
    char *before = current_text(ed);
    if (!in->map) {
        char err[256];
        parse_into(in, kly_str(k_default_map), err, sizeof err);
    }
    return before;
}

static void edit_end(KlyEditor *ed, char *before, const char *label) {
    char *after = current_text(ed);
    if ((!before && !after) || (before && after && !strcmp(before, after))) {
        kly_free(before);
        kly_free(after);
        return;
    }
    InputCmd *c = KLY_NEW(InputCmd);
    *c = (InputCmd){ ed, before, after };
    if (ed->undo) kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = label, .redo = input_redo, .undo = input_undo, .free = input_free, .data = c });
    else input_free(c);
    state(ed)->error[0] = 0;
}

static bool fail(KlyEditor *ed, char *before, const char *msg) {
    kly_free(before);
    snprintf(state(ed)->error, sizeof state(ed)->error, "%s", msg);
    ed_settings_fail(ed, "%s", msg);
    return false;
}

uint32_t kly_editor_input_add_action(KlyEditor *ed, const char *name, KlyActionKind kind) {
    if (!ed->project) return KLY_ACTION_NONE;
    char *before = edit_begin(ed);
    EdInput *in = state(ed);
    if (!name || !name[0]) {
        fail(ed, before, "An action needs a name");
        return KLY_ACTION_NONE;
    }
    if (kly_input_map_find(in->map, name) != KLY_ACTION_NONE) {
        fail(ed, before, "The map already has an action of that name");
        return KLY_ACTION_NONE;
    }
    uint32_t a = kly_input_map_add_action(in->map, name, kind);
    edit_end(ed, before, "Add action");
    return a;
}

bool kly_editor_input_remove_action(KlyEditor *ed, uint32_t action) {
    if (!ed->project) return false;
    char *before = edit_begin(ed);
    if (!kly_input_map_remove_action(state(ed)->map, action)) return fail(ed, before, "No such action");
    edit_end(ed, before, "Remove action");
    return true;
}

bool kly_editor_input_rename_action(KlyEditor *ed, uint32_t action, const char *name) {
    if (!ed->project) return false;
    char *before = edit_begin(ed);
    if (!kly_input_map_rename_action(state(ed)->map, action, name)) return fail(ed, before, "Action names must be unique and not empty");
    edit_end(ed, before, "Rename action");
    return true;
}

bool kly_editor_input_set_action(KlyEditor *ed, uint32_t action, KlyActionKind kind, bool clamp) {
    if (!ed->project) return false;
    char *before = edit_begin(ed);
    KlyInputMap *m = state(ed)->map;
    if (action >= kly_input_map_action_count(m)) return fail(ed, before, "No such action");
    kly_input_map_set_kind(m, action, kind);
    kly_input_map_set_clamp(m, action, clamp);
    edit_end(ed, before, "Action settings");
    return true;
}

bool kly_editor_input_add_binding(KlyEditor *ed, uint32_t action, const KlyBinding *b) {
    if (!ed->project || !b) return false;
    char *before = edit_begin(ed);
    KlyInputMap *m = state(ed)->map;
    if (action >= kly_input_map_action_count(m)) return fail(ed, before, "No such action");
    if (!kly_binding_code_name(b->source, b->code)[0]) return fail(ed, before, "That control has no name in input.kdl");
    kly_input_map_bind(m, action, b);
    edit_end(ed, before, "Add binding");
    return true;
}

bool kly_editor_input_set_binding(KlyEditor *ed, uint32_t action, uint32_t i, const KlyBinding *b) {
    if (!ed->project || !b) return false;
    char *before = edit_begin(ed);
    if (!kly_binding_code_name(b->source, b->code)[0]) return fail(ed, before, "That control has no name in input.kdl");
    if (!kly_input_map_set_binding(state(ed)->map, action, i, b)) return fail(ed, before, "No such binding");
    edit_end(ed, before, "Edit binding");
    return true;
}

bool kly_editor_input_remove_binding(KlyEditor *ed, uint32_t action, uint32_t i) {
    if (!ed->project) return false;
    char *before = edit_begin(ed);
    if (!kly_input_map_remove_binding(state(ed)->map, action, i)) return fail(ed, before, "No such binding");
    edit_end(ed, before, "Remove binding");
    return true;
}

/* ---- capture ---- */

bool kly_editor_input_capture(KlyEditor *ed, uint32_t action, uint32_t i) {
    if (!ed->project) return false;
    EdInput *in = state(ed);
    uint32_t n = in->map ? kly_input_map_action_count(in->map) : 0;
    if (!in->map) n = 1; /* the default map is made on the first edit */
    if (action >= n) return false;
    in->capturing = true;
    in->cap_action = action;
    in->cap_index = i;
    in->cap_frame = ed->frame_index;
    in->cap_motion_x = in->cap_motion_y = 0;
    return true;
}

bool kly_editor_input_capturing(const KlyEditor *ed) { return ed->input && ed->input->capturing; }

static void captured(KlyEditor *ed, KlyBindingSource src, int32_t code, float scale) {
    EdInput *in = state(ed);
    in->capturing = false;
    char *before = edit_begin(ed);
    KlyInputMap *m = in->map;
    if (in->cap_action >= kly_input_map_action_count(m)) {
        kly_free(before);
        return;
    }
    KlyBinding b = { .source = src, .code = code, .gamepad = -1, .scale = scale, .threshold = 0.5f };
    if (in->cap_index < kly_input_map_binding_count(m, in->cap_action)) {
        KlyBinding old = kly_input_map_binding(m, in->cap_action, in->cap_index);
        /* the binding's settings stay; only the control changes (and, for
         * motion, the direction: the sign of its scale) */
        bool motion = src == KLY_BIND_MOUSE_AXIS;
        b.gamepad = old.gamepad, b.deadzone = old.deadzone, b.threshold = old.threshold;
        if (!motion || old.source == KLY_BIND_MOUSE_AXIS) b.scale = motion ? copysignf(fabsf(old.scale), scale) : old.scale;
        if (src == KLY_BIND_GAMEPAD_AXIS && old.source != KLY_BIND_GAMEPAD_AXIS && b.deadzone == 0) b.deadzone = 0.2f;
        kly_input_map_set_binding(m, in->cap_action, in->cap_index, &b);
    } else {
        if (src == KLY_BIND_GAMEPAD_AXIS) b.deadzone = 0.2f;
        kly_input_map_bind(m, in->cap_action, &b);
    }
    edit_end(ed, before, "Capture binding");
    ed_toast(ed, "Bound %s \"%s\" to %s", kly_binding_source_name(src), kly_binding_code_name(src, code),
             kly_input_map_action_name(m, in->cap_action));
}

bool ed_input_capture_event(KlyEditor *ed, const KlyEvent *ev) {
    EdInput *in = ed->input;
    if (!in || !in->capturing || ed->frame_index <= in->cap_frame) return false;
    switch (ev->type) {
    case KLY_EVENT_KEY_DOWN:
        if (ev->key.repeat) return true;
        if (ev->key.key == KLY_KEY_ESCAPE) {
            in->capturing = false;
            return true;
        }
        if (!kly_key_name(ev->key.key)[0]) return true; /* unnamed: keep waiting */
        captured(ed, KLY_BIND_KEY, (int32_t)ev->key.key, 1.0f);
        return true;
    case KLY_EVENT_KEY_UP: return true;
    case KLY_EVENT_MOUSE_BUTTON_DOWN:
        captured(ed, KLY_BIND_MOUSE_BUTTON, (int32_t)ev->button.button, 1.0f);
        return true;
    case KLY_EVENT_MOUSE_BUTTON_UP: return true;
    case KLY_EVENT_MOUSE_WHEEL:
        if (fabsf(ev->wheel.y) >= fabsf(ev->wheel.x)) captured(ed, KLY_BIND_MOUSE_WHEEL, 1, ev->wheel.y < 0 ? -1.0f : 1.0f);
        else captured(ed, KLY_BIND_MOUSE_WHEEL, 0, ev->wheel.x < 0 ? -1.0f : 1.0f);
        return true;
    case KLY_EVENT_GAMEPAD_BUTTON_DOWN:
        captured(ed, KLY_BIND_GAMEPAD_BUTTON, ev->gamepad.button, 1.0f);
        return true;
    case KLY_EVENT_GAMEPAD_AXIS:
        if (fabsf(ev->gamepad.value) < 0.5f) return true; /* resting sticks don't count */
        captured(ed, KLY_BIND_GAMEPAD_AXIS, ev->gamepad.button, ev->gamepad.value < 0 ? -1.0f : 1.0f);
        return true;
    case KLY_EVENT_MOUSE_MOTION:
        /* a deliberate move (not the hand settling on the mouse): the axis
         * it went furthest along, its scale 0.1 (as look_x), signed */
        in->cap_motion_x += ev->motion.dx;
        in->cap_motion_y += ev->motion.dy;
        if (fabsf(in->cap_motion_x) >= ED_INPUT_MOTION_PX && fabsf(in->cap_motion_x) >= fabsf(in->cap_motion_y))
            captured(ed, KLY_BIND_MOUSE_AXIS, 0, in->cap_motion_x < 0 ? -0.1f : 0.1f);
        else if (fabsf(in->cap_motion_y) >= ED_INPUT_MOTION_PX)
            captured(ed, KLY_BIND_MOUSE_AXIS, 1, in->cap_motion_y < 0 ? -0.1f : 0.1f);
        return false; /* the editor still sees the pointer move */
    default: return false;
    }
}

/* Resets an action: the default map's bindings (kind and clamp too) for an
 * action the default map has, no bindings for any other. */
bool kly_editor_input_reset_action(KlyEditor *ed, uint32_t action) {
    if (!ed->project) return false;
    char *before = edit_begin(ed);
    KlyInputMap *m = state(ed)->map;
    if (action >= kly_input_map_action_count(m)) return fail(ed, before, "No such action");
    while (kly_input_map_binding_count(m, action)) kly_input_map_remove_binding(m, action, kly_input_map_binding_count(m, action) - 1);
    KlyInputMap *def = kly_input_map_create();
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    char err[128];
    if (kly_kdl_parse(&doc, KLY_STR(k_default_map)) && kly_input_map_load_kdl(def, &doc.root, err, sizeof err)) {
        uint32_t d = kly_input_map_find(def, kly_input_map_action_name(m, action));
        if (d != KLY_ACTION_NONE) {
            kly_input_map_set_kind(m, action, kly_input_map_action_kind(def, d));
            kly_input_map_set_clamp(m, action, kly_input_map_action_clamp(def, d));
            for (uint32_t i = 0; i < kly_input_map_binding_count(def, d); i++) {
                KlyBinding b = kly_input_map_binding(def, d, i);
                kly_input_map_bind(m, action, &b);
            }
        }
    }
    kly_kdl_free(&doc);
    kly_input_map_destroy(def);
    edit_end(ed, before, "Reset action");
    return true;
}

/* ---- the panel ---- */

static const char *const k_sources[] = { "Key", "Mouse button", "Mouse axis", "Mouse wheel", "Gamepad button", "Gamepad axis" };
static const int64_t k_source_vals[] = { KLY_BIND_KEY, KLY_BIND_MOUSE_BUTTON, KLY_BIND_MOUSE_AXIS, KLY_BIND_MOUSE_WHEEL,
                                         KLY_BIND_GAMEPAD_BUTTON, KLY_BIND_GAMEPAD_AXIS };

/* A control picker for a binding's source; true when *code changed. */
static bool control_combo(const char *id, KlyBindingSource src, int32_t *code) {
    bool changed = false;
    const char *cur = kly_binding_code_name(src, *code);
    if (igBeginCombo(id, cur[0] ? cur : "?", ImGuiComboFlags_HeightLarge)) {
        for (uint32_t i = 0; i < kly_binding_code_count(src); i++) {
            int32_t c = kly_binding_code_at(src, i);
            const char *nm = kly_binding_code_name(src, c);
            if (!nm[0]) continue;
            if (igSelectable_Bool(nm, c == *code, 0, ed_v2(0, 0)) && c != *code) {
                *code = c;
                changed = true;
            }
        }
        igEndCombo();
    }
    return changed;
}

static void binding_row(KlyEditor *ed, EdInput *in, uint32_t a, uint32_t i, KlyActionKind kind) {
    KlyBinding b = kly_input_map_binding(in->map, a, i);
    KlyBinding nb = b;
    igPushID_Int((int)i);
    char anchor[128];
    const char *aname = kly_input_map_action_name(in->map, a);
    igSetNextItemWidth(120);
    int64_t src = b.source;
    const char *src_name = "?";
    for (uint32_t k = 0; k < KLY_ARRAY_COUNT(k_sources); k++)
        if (k_source_vals[k] == src) src_name = k_sources[k];
    if (igBeginCombo("##src", src_name, 0)) {
        for (uint32_t k = 0; k < KLY_ARRAY_COUNT(k_sources); k++)
            if (igSelectable_Bool(k_sources[k], k_source_vals[k] == src, 0, ed_v2(0, 0)) && k_source_vals[k] != src) {
                nb.source = (KlyBindingSource)k_source_vals[k];
                nb.code = kly_binding_code_at(nb.source, 0);
            }
        igEndCombo();
    }
    igSameLine(0, 4);
    igSetNextItemWidth(110);
    control_combo("##code", nb.source, &nb.code);
    snprintf(anchor, sizeof anchor, "input.%s.%u.control", aname, i);
    ed_kui_anchor(anchor);
    igSameLine(0, 4);
    bool capturing = in->capturing && in->cap_action == a && in->cap_index == i;
    if (kui_button(capturing ? "Press a key..." : "Capture")) {
        if (capturing) in->capturing = false;
        else kly_editor_input_capture(ed, a, i);
    }
    snprintf(anchor, sizeof anchor, "input.%s.%u.capture", aname, i);
    ed_kui_anchor(anchor);
    igSameLine(0, 4);
    igSetNextItemWidth(70);
    igDragFloat("##scale", &nb.scale, 0.01f, -100.0f, 100.0f, "x %.2f", 0);
    if (igIsItemHovered(0)) igSetTooltip("Scale: what the control adds to the action (-1 flips it)");
    if (nb.source == KLY_BIND_GAMEPAD_AXIS) {
        igSameLine(0, 4);
        igSetNextItemWidth(70);
        igDragFloat("##dz", &nb.deadzone, 0.005f, 0.0f, 0.99f, "dz %.2f", ImGuiSliderFlags_AlwaysClamp);
        if (igIsItemHovered(0)) igSetTooltip("Deadzone: stick values below this read 0");
    }
    if (kind == KLY_ACTION_BUTTON && (nb.source == KLY_BIND_GAMEPAD_AXIS || nb.source == KLY_BIND_MOUSE_AXIS || nb.source == KLY_BIND_MOUSE_WHEEL)) {
        igSameLine(0, 4);
        igSetNextItemWidth(70);
        igDragFloat("##th", &nb.threshold, 0.01f, 0.01f, 1.0f, "at %.2f", ImGuiSliderFlags_AlwaysClamp);
        if (igIsItemHovered(0)) igSetTooltip("Threshold: the button is down from this value");
    }
    if (nb.source == KLY_BIND_GAMEPAD_BUTTON || nb.source == KLY_BIND_GAMEPAD_AXIS) {
        igSameLine(0, 4);
        igSetNextItemWidth(60);
        int pad = nb.gamepad;
        if (igInputInt("##pad", &pad, 0, 0, 0)) nb.gamepad = pad < -1 ? -1 : pad > 7 ? 7 : pad;
        if (igIsItemHovered(0)) igSetTooltip("Gamepad slot (-1 = any)");
    }
    igSameLine(0, 4);
    bool remove = kui_button(KUI_ICON_TRASH);
    snprintf(anchor, sizeof anchor, "input.%s.%u.remove", aname, i);
    ed_kui_anchor(anchor);
    igPopID();
    if (remove) {
        kly_editor_input_remove_binding(ed, a, i);
        return;
    }
    if (memcmp(&nb, &b, sizeof nb) != 0 && !igIsAnyItemActive()) kly_editor_input_set_binding(ed, a, i, &nb);
    else if (memcmp(&nb, &b, sizeof nb) != 0) kly_input_map_set_binding(in->map, a, i, &nb); /* a drag: committed when it ends */
}

void ed_input_panel(KlyEditor *ed, void *user) {
    (void)user;
    if (!ed->project) return;
    EdInput *in = state(ed);
    static char *drag_before; /* the text before a drag in this panel */
    if (in->error[0]) kui_text_error(KUI_ICON_ERROR " %s", in->error);
    if (!in->map) {
        kui_text_dim("The project has no input.kdl: the game uses the runtime's built-in map.");
        if (kui_button_primary(KUI_ICON_PLUS " Create the default map")) {
            char *before = edit_begin(ed);
            edit_end(ed, before, "Create input map");
        }
        ed_kui_anchor("Create the default map");
        return;
    }
    if (!drag_before && igIsAnyItemActive()) drag_before = NULL;
    if (in->capturing) kui_text_accent(KUI_ICON_CROSSHAIRS " Press a key, mouse button, wheel or gamepad control, or move the mouse (Escape cancels)");
    for (uint32_t a = 0; a < kly_input_map_action_count(in->map); a++) {
        const char *name = kly_input_map_action_name(in->map, a);
        KlyActionKind kind = kly_input_map_action_kind(in->map, a);
        bool clamp = kly_input_map_action_clamp(in->map, a);
        igPushID_Int((int)a);
        char head[128];
        snprintf(head, sizeof head, "%s  (%s%s)###action", name, kind == KLY_ACTION_AXIS ? "axis" : "button",
                 kind == KLY_ACTION_AXIS && !clamp ? ", unclamped" : "");
        bool open = kui_component_header(head, kind == KLY_ACTION_AXIS ? KUI_ICON_MOVE : KUI_ICON_HAND, NULL);
        char anchor[128];
        snprintf(anchor, sizeof anchor, "input.%s", name);
        ed_kui_anchor(anchor);
        /* the header's menu (right click): an action's own words */
        bool remove = false, reset = false;
        if (igBeginPopupContextItem("##action_menu", ImGuiPopupFlags_MouseButtonRight)) {
            remove = igMenuItem_Bool(KUI_ICON_TRASH "  Remove action", NULL, false, true);
            snprintf(anchor, sizeof anchor, "input.%s.remove_action", name);
            ed_kui_anchor(anchor);
            reset = igMenuItem_Bool(KUI_ICON_UNDO "  Reset to defaults", NULL, false, true);
            snprintf(anchor, sizeof anchor, "input.%s.reset", name);
            ed_kui_anchor(anchor);
            if (igIsItemHovered(0))
                igSetTooltip("The default map's bindings for move_x, move_z, move_y, jump, look_x and look_y; none for other actions");
            igEndPopup();
        }
        if (remove) {
            kly_editor_input_remove_action(ed, a);
            igPopID();
            break;
        }
        if (reset) kly_editor_input_reset_action(ed, a);
        if (open) {
            if (in->renaming == (int32_t)a) {
                igSetNextItemWidth(160);
                bool enter = igInputText("##rename", in->rename, sizeof in->rename, ImGuiInputTextFlags_EnterReturnsTrue, NULL, NULL);
                if (enter || igIsItemDeactivated()) {
                    if (strcmp(in->rename, name)) kly_editor_input_rename_action(ed, a, in->rename);
                    in->renaming = -1;
                }
            } else if (kui_button("Rename")) {
                in->renaming = (int32_t)a;
                snprintf(in->rename, sizeof in->rename, "%s", name);
            }
            kui_same_line();
            bool axis = kind == KLY_ACTION_AXIS;
            if (kui_checkbox("Axis", &axis)) kly_editor_input_set_action(ed, a, axis ? KLY_ACTION_AXIS : KLY_ACTION_BUTTON, clamp);
            snprintf(anchor, sizeof anchor, "input.%s.axis", name);
            ed_kui_anchor(anchor);
            if (axis) {
                kui_same_line();
                if (kui_checkbox("Clamp to -1..1", &clamp)) kly_editor_input_set_action(ed, a, kind, clamp);
                snprintf(anchor, sizeof anchor, "input.%s.clamp", name);
                ed_kui_anchor(anchor);
            }
            uint32_t nb = kly_input_map_binding_count(in->map, a);
            for (uint32_t i = 0; i < nb && i < kly_input_map_binding_count(in->map, a); i++) binding_row(ed, in, a, i, kind);
            if (a < kly_input_map_action_count(in->map)) {
                bool capturing = in->capturing && in->cap_action == a && in->cap_index >= kly_input_map_binding_count(in->map, a);
                if (kui_button(capturing ? "Press a key..." : KUI_ICON_PLUS " Capture binding")) {
                    if (capturing) in->capturing = false;
                    else kly_editor_input_capture(ed, a, kly_input_map_binding_count(in->map, a));
                }
                snprintf(anchor, sizeof anchor, "input.%s.capture", name);
                ed_kui_anchor(anchor);
                kui_same_line();
                if (kui_button(KUI_ICON_PLUS " Add binding")) {
                    KlyBinding b = { .source = KLY_BIND_KEY, .code = KLY_KEY_SPACE, .gamepad = -1, .scale = 1, .threshold = 0.5f };
                    kly_editor_input_add_binding(ed, a, &b);
                }
                snprintf(anchor, sizeof anchor, "input.%s.add", name);
                ed_kui_anchor(anchor);
            }
        }
        igPopID();
    }
    kui_separator();
    igSetNextItemWidth(160);
    igInputTextWithHint("##newaction", "action name", in->new_action, sizeof in->new_action, 0, NULL, NULL);
    ed_kui_anchor("New action name");
    kui_same_line();
    if (kui_button(KUI_ICON_PLUS " Add button")) {
        if (kly_editor_input_add_action(ed, in->new_action, KLY_ACTION_BUTTON) != KLY_ACTION_NONE) in->new_action[0] = 0;
    }
    ed_kui_anchor("Add button");
    kui_same_line();
    if (kui_button(KUI_ICON_PLUS " Add axis")) {
        if (kly_editor_input_add_action(ed, in->new_action, KLY_ACTION_AXIS) != KLY_ACTION_NONE) in->new_action[0] = 0;
    }
    ed_kui_anchor("Add axis");
}
