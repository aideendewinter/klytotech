/* Klytotech platform — names for keys, mouse buttons and gamepad controls,
 * as used by KDL input bindings and settings files. */
#include "kly/platform.h"

typedef struct NamedCode {
    const char *name;
    int32_t code;
} NamedCode;

static const NamedCode key_names[] = {
    { "A", KLY_KEY_A }, { "B", KLY_KEY_B }, { "C", KLY_KEY_C }, { "D", KLY_KEY_D },
    { "E", KLY_KEY_E }, { "F", KLY_KEY_F }, { "G", KLY_KEY_G }, { "H", KLY_KEY_H },
    { "I", KLY_KEY_I }, { "J", KLY_KEY_J }, { "K", KLY_KEY_K }, { "L", KLY_KEY_L },
    { "M", KLY_KEY_M }, { "N", KLY_KEY_N }, { "O", KLY_KEY_O }, { "P", KLY_KEY_P },
    { "Q", KLY_KEY_Q }, { "R", KLY_KEY_R }, { "S", KLY_KEY_S }, { "T", KLY_KEY_T },
    { "U", KLY_KEY_U }, { "V", KLY_KEY_V }, { "W", KLY_KEY_W }, { "X", KLY_KEY_X },
    { "Y", KLY_KEY_Y }, { "Z", KLY_KEY_Z },
    { "1", KLY_KEY_1 }, { "2", KLY_KEY_2 }, { "3", KLY_KEY_3 }, { "4", KLY_KEY_4 },
    { "5", KLY_KEY_5 }, { "6", KLY_KEY_6 }, { "7", KLY_KEY_7 }, { "8", KLY_KEY_8 },
    { "9", KLY_KEY_9 }, { "0", KLY_KEY_0 },
    { "Return", KLY_KEY_RETURN }, { "Escape", KLY_KEY_ESCAPE },
    { "Backspace", KLY_KEY_BACKSPACE }, { "Tab", KLY_KEY_TAB }, { "Space", KLY_KEY_SPACE },
    { "Minus", KLY_KEY_MINUS }, { "Equals", KLY_KEY_EQUALS },
    { "LeftBracket", KLY_KEY_LEFTBRACKET }, { "RightBracket", KLY_KEY_RIGHTBRACKET },
    { "Backslash", KLY_KEY_BACKSLASH }, { "NonUsHash", KLY_KEY_NONUSHASH },
    { "Semicolon", KLY_KEY_SEMICOLON }, { "Apostrophe", KLY_KEY_APOSTROPHE },
    { "Grave", KLY_KEY_GRAVE }, { "Comma", KLY_KEY_COMMA }, { "Period", KLY_KEY_PERIOD },
    { "Slash", KLY_KEY_SLASH }, { "CapsLock", KLY_KEY_CAPSLOCK },
    { "F1", KLY_KEY_F1 }, { "F2", KLY_KEY_F2 }, { "F3", KLY_KEY_F3 }, { "F4", KLY_KEY_F4 },
    { "F5", KLY_KEY_F5 }, { "F6", KLY_KEY_F6 }, { "F7", KLY_KEY_F7 }, { "F8", KLY_KEY_F8 },
    { "F9", KLY_KEY_F9 }, { "F10", KLY_KEY_F10 }, { "F11", KLY_KEY_F11 }, { "F12", KLY_KEY_F12 },
    { "PrintScreen", KLY_KEY_PRINTSCREEN }, { "ScrollLock", KLY_KEY_SCROLLLOCK },
    { "Pause", KLY_KEY_PAUSE }, { "Insert", KLY_KEY_INSERT }, { "Home", KLY_KEY_HOME },
    { "PageUp", KLY_KEY_PAGEUP }, { "Delete", KLY_KEY_DELETE }, { "End", KLY_KEY_END },
    { "PageDown", KLY_KEY_PAGEDOWN }, { "Right", KLY_KEY_RIGHT }, { "Left", KLY_KEY_LEFT },
    { "Down", KLY_KEY_DOWN }, { "Up", KLY_KEY_UP }, { "NumLock", KLY_KEY_NUMLOCK },
    { "KP_Divide", KLY_KEY_KP_DIVIDE }, { "KP_Multiply", KLY_KEY_KP_MULTIPLY },
    { "KP_Minus", KLY_KEY_KP_MINUS }, { "KP_Plus", KLY_KEY_KP_PLUS },
    { "KP_Enter", KLY_KEY_KP_ENTER }, { "KP_1", KLY_KEY_KP_1 }, { "KP_2", KLY_KEY_KP_2 },
    { "KP_3", KLY_KEY_KP_3 }, { "KP_4", KLY_KEY_KP_4 }, { "KP_5", KLY_KEY_KP_5 },
    { "KP_6", KLY_KEY_KP_6 }, { "KP_7", KLY_KEY_KP_7 }, { "KP_8", KLY_KEY_KP_8 },
    { "KP_9", KLY_KEY_KP_9 }, { "KP_0", KLY_KEY_KP_0 }, { "KP_Period", KLY_KEY_KP_PERIOD },
    { "LCtrl", KLY_KEY_LCTRL }, { "LShift", KLY_KEY_LSHIFT }, { "LAlt", KLY_KEY_LALT },
    { "LGui", KLY_KEY_LGUI }, { "RCtrl", KLY_KEY_RCTRL }, { "RShift", KLY_KEY_RSHIFT },
    { "RAlt", KLY_KEY_RALT }, { "RGui", KLY_KEY_RGUI },
    /* aliases (lookup only; kly_key_name returns the first entry) */
    { "Enter", KLY_KEY_RETURN }, { "Esc", KLY_KEY_ESCAPE },
};

static const NamedCode mouse_names[] = {
    { "left", KLY_MOUSE_LEFT }, { "middle", KLY_MOUSE_MIDDLE }, { "right", KLY_MOUSE_RIGHT },
    { "x1", KLY_MOUSE_X1 }, { "x2", KLY_MOUSE_X2 },
};

static const NamedCode pad_button_names[] = {
    { "south", KLY_PAD_SOUTH }, { "east", KLY_PAD_EAST }, { "west", KLY_PAD_WEST },
    { "north", KLY_PAD_NORTH }, { "back", KLY_PAD_BACK }, { "guide", KLY_PAD_GUIDE },
    { "start", KLY_PAD_START }, { "left_stick", KLY_PAD_LEFT_STICK },
    { "right_stick", KLY_PAD_RIGHT_STICK }, { "left_shoulder", KLY_PAD_LEFT_SHOULDER },
    { "right_shoulder", KLY_PAD_RIGHT_SHOULDER }, { "dpad_up", KLY_PAD_DPAD_UP },
    { "dpad_down", KLY_PAD_DPAD_DOWN }, { "dpad_left", KLY_PAD_DPAD_LEFT },
    { "dpad_right", KLY_PAD_DPAD_RIGHT }, { "misc1", KLY_PAD_MISC1 },
};

static const NamedCode pad_axis_names[] = {
    { "left_x", KLY_PAD_LEFT_X }, { "left_y", KLY_PAD_LEFT_Y },
    { "right_x", KLY_PAD_RIGHT_X }, { "right_y", KLY_PAD_RIGHT_Y },
    { "left_trigger", KLY_PAD_LEFT_TRIGGER }, { "right_trigger", KLY_PAD_RIGHT_TRIGGER },
};

static bool name_eq(const char *a, const char *b) {
    for (;; ++a, ++b) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return false;
        if (!ca) return true;
    }
}

static int32_t lookup(const NamedCode *t, size_t n, const char *name, int32_t missing) {
    if (!name) return missing;
    for (size_t i = 0; i < n; ++i)
        if (name_eq(t[i].name, name)) return t[i].code;
    return missing;
}

KlyKey kly_key_from_name(const char *name) {
    return (KlyKey)lookup(key_names, KLY_ARRAY_COUNT(key_names), name, KLY_KEY_UNKNOWN);
}

const char *kly_key_name(KlyKey key) {
    for (size_t i = 0; i < KLY_ARRAY_COUNT(key_names); ++i)
        if (key_names[i].code == (int32_t)key) return key_names[i].name;
    return "";
}

int kly_mouse_button_from_name(const char *name) {
    return lookup(mouse_names, KLY_ARRAY_COUNT(mouse_names), name, -1);
}

int kly_gamepad_button_from_name(const char *name) {
    return lookup(pad_button_names, KLY_ARRAY_COUNT(pad_button_names), name, -1);
}

int kly_gamepad_axis_from_name(const char *name) {
    return lookup(pad_axis_names, KLY_ARRAY_COUNT(pad_axis_names), name, -1);
}

/* Reverse lookups for writing bindings back out (platform_internal.h). */
const char *input_mouse_button_name(int32_t code) {
    return code >= 0 && code < (int32_t)KLY_ARRAY_COUNT(mouse_names) ? mouse_names[code].name : "";
}
const char *input_pad_button_name(int32_t code) {
    return code >= 0 && code < (int32_t)KLY_ARRAY_COUNT(pad_button_names)
               ? pad_button_names[code].name
               : "";
}
const char *input_pad_axis_name(int32_t code) {
    return code >= 0 && code < (int32_t)KLY_ARRAY_COUNT(pad_axis_names) ? pad_axis_names[code].name
                                                                          : "";
}

uint32_t kly_binding_code_count(KlyBindingSource src) {
    switch (src) {
    case KLY_BIND_KEY: return (uint32_t)KLY_ARRAY_COUNT(key_names);
    case KLY_BIND_MOUSE_BUTTON: return (uint32_t)KLY_ARRAY_COUNT(mouse_names);
    case KLY_BIND_MOUSE_AXIS:
    case KLY_BIND_MOUSE_WHEEL: return 2;
    case KLY_BIND_GAMEPAD_BUTTON: return (uint32_t)KLY_ARRAY_COUNT(pad_button_names);
    case KLY_BIND_GAMEPAD_AXIS: return (uint32_t)KLY_ARRAY_COUNT(pad_axis_names);
    }
    return 0;
}

int32_t kly_binding_code_at(KlyBindingSource src, uint32_t i) {
    if (i >= kly_binding_code_count(src)) return -1;
    switch (src) {
    case KLY_BIND_KEY: return key_names[i].code;
    case KLY_BIND_MOUSE_BUTTON: return mouse_names[i].code;
    case KLY_BIND_MOUSE_AXIS:
    case KLY_BIND_MOUSE_WHEEL: return (int32_t)i;
    case KLY_BIND_GAMEPAD_BUTTON: return pad_button_names[i].code;
    case KLY_BIND_GAMEPAD_AXIS: return pad_axis_names[i].code;
    }
    return -1;
}
