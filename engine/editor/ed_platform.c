/* Klytotech editor — the ImGui platform backend over KlyEvent.
 *
 * The platform layer (SDL3) already turns OS input into engine-owned
 * KlyEvents, so ImGui is fed from those instead of from raw SDL events.
 * That keeps one input path for windowed and headless runs: tests inject
 * exactly the events a window would produce. Clipboard text stays inside
 * the editor process (ImGui's own Win32 clipboard is compiled out). */
#include "ed_imgui.h"
#include "ed_internal.h"

static ImGuiKey map_key(KlyKey k) {
    if (k >= KLY_KEY_A && k <= KLY_KEY_Z) return (ImGuiKey)(ImGuiKey_A + (k - KLY_KEY_A));
    if (k >= KLY_KEY_1 && k <= KLY_KEY_9) return (ImGuiKey)(ImGuiKey_1 + (k - KLY_KEY_1));
    if (k == KLY_KEY_0) return ImGuiKey_0;
    if (k >= KLY_KEY_F1 && k <= KLY_KEY_F12) return (ImGuiKey)(ImGuiKey_F1 + (k - KLY_KEY_F1));
    if (k >= KLY_KEY_KP_1 && k <= KLY_KEY_KP_9) return (ImGuiKey)(ImGuiKey_Keypad1 + (k - KLY_KEY_KP_1));
    switch (k) {
    case KLY_KEY_RETURN: return ImGuiKey_Enter;
    case KLY_KEY_ESCAPE: return ImGuiKey_Escape;
    case KLY_KEY_BACKSPACE: return ImGuiKey_Backspace;
    case KLY_KEY_TAB: return ImGuiKey_Tab;
    case KLY_KEY_SPACE: return ImGuiKey_Space;
    case KLY_KEY_MINUS: return ImGuiKey_Minus;
    case KLY_KEY_EQUALS: return ImGuiKey_Equal;
    case KLY_KEY_LEFTBRACKET: return ImGuiKey_LeftBracket;
    case KLY_KEY_RIGHTBRACKET: return ImGuiKey_RightBracket;
    case KLY_KEY_BACKSLASH: return ImGuiKey_Backslash;
    case KLY_KEY_SEMICOLON: return ImGuiKey_Semicolon;
    case KLY_KEY_APOSTROPHE: return ImGuiKey_Apostrophe;
    case KLY_KEY_GRAVE: return ImGuiKey_GraveAccent;
    case KLY_KEY_COMMA: return ImGuiKey_Comma;
    case KLY_KEY_PERIOD: return ImGuiKey_Period;
    case KLY_KEY_SLASH: return ImGuiKey_Slash;
    case KLY_KEY_CAPSLOCK: return ImGuiKey_CapsLock;
    case KLY_KEY_PRINTSCREEN: return ImGuiKey_PrintScreen;
    case KLY_KEY_SCROLLLOCK: return ImGuiKey_ScrollLock;
    case KLY_KEY_PAUSE: return ImGuiKey_Pause;
    case KLY_KEY_INSERT: return ImGuiKey_Insert;
    case KLY_KEY_HOME: return ImGuiKey_Home;
    case KLY_KEY_PAGEUP: return ImGuiKey_PageUp;
    case KLY_KEY_DELETE: return ImGuiKey_Delete;
    case KLY_KEY_END: return ImGuiKey_End;
    case KLY_KEY_PAGEDOWN: return ImGuiKey_PageDown;
    case KLY_KEY_RIGHT: return ImGuiKey_RightArrow;
    case KLY_KEY_LEFT: return ImGuiKey_LeftArrow;
    case KLY_KEY_DOWN: return ImGuiKey_DownArrow;
    case KLY_KEY_UP: return ImGuiKey_UpArrow;
    case KLY_KEY_KP_0: return ImGuiKey_Keypad0;
    case KLY_KEY_KP_PERIOD: return ImGuiKey_KeypadDecimal;
    case KLY_KEY_KP_DIVIDE: return ImGuiKey_KeypadDivide;
    case KLY_KEY_KP_MULTIPLY: return ImGuiKey_KeypadMultiply;
    case KLY_KEY_KP_MINUS: return ImGuiKey_KeypadSubtract;
    case KLY_KEY_KP_PLUS: return ImGuiKey_KeypadAdd;
    case KLY_KEY_KP_ENTER: return ImGuiKey_KeypadEnter;
    case KLY_KEY_LCTRL: return ImGuiKey_LeftCtrl;
    case KLY_KEY_LSHIFT: return ImGuiKey_LeftShift;
    case KLY_KEY_LALT: return ImGuiKey_LeftAlt;
    case KLY_KEY_LGUI: return ImGuiKey_LeftSuper;
    case KLY_KEY_RCTRL: return ImGuiKey_RightCtrl;
    case KLY_KEY_RSHIFT: return ImGuiKey_RightShift;
    case KLY_KEY_RALT: return ImGuiKey_RightAlt;
    case KLY_KEY_RGUI: return ImGuiKey_RightSuper;
    default: return ImGuiKey_None;
    }
}

static void mods(ImGuiIO *io, uint32_t m) {
    ImGuiIO_AddKeyEvent(io, ImGuiMod_Ctrl, (m & KLY_MOD_CTRL) != 0);
    ImGuiIO_AddKeyEvent(io, ImGuiMod_Shift, (m & KLY_MOD_SHIFT) != 0);
    ImGuiIO_AddKeyEvent(io, ImGuiMod_Alt, (m & KLY_MOD_ALT) != 0);
    ImGuiIO_AddKeyEvent(io, ImGuiMod_Super, (m & KLY_MOD_GUI) != 0);
}

static int map_button(KlyMouseButton b) {
    switch (b) {
    case KLY_MOUSE_LEFT: return 0;
    case KLY_MOUSE_RIGHT: return 1;
    case KLY_MOUSE_MIDDLE: return 2;
    case KLY_MOUSE_X1: return 3;
    case KLY_MOUSE_X2: return 4;
    default: return -1;
    }
}

/* Feeds one event into the current ImGui context. Returns true for a quit
 * request. */
bool ed_platform_feed(KlyEditor *ed, const KlyEvent *ev);
bool ed_platform_feed(KlyEditor *ed, const KlyEvent *ev) {
    if (ed_input_capture_event(ed, ev)) return false; /* the Input Map panel is capturing a binding */
    ImGuiIO *io = igGetIO_Nil();
    switch (ev->type) {
    case KLY_EVENT_QUIT:
    case KLY_EVENT_WINDOW_CLOSE: return true;
    case KLY_EVENT_WINDOW_FOCUS_GAINED: ImGuiIO_AddFocusEvent(io, true); break;
    case KLY_EVENT_WINDOW_FOCUS_LOST: ImGuiIO_AddFocusEvent(io, false); break;
    case KLY_EVENT_KEY_DOWN:
    case KLY_EVENT_KEY_UP: {
        mods(io, ev->key.mods);
        ImGuiKey k = map_key(ev->key.key);
        if (k != ImGuiKey_None) ImGuiIO_AddKeyEvent(io, k, ev->type == KLY_EVENT_KEY_DOWN);
        break;
    }
    case KLY_EVENT_TEXT_INPUT: ImGuiIO_AddInputCharactersUTF8(io, ev->text.text); break;
    case KLY_EVENT_MOUSE_MOTION: ImGuiIO_AddMousePosEvent(io, ev->motion.x, ev->motion.y); break;
    case KLY_EVENT_MOUSE_BUTTON_DOWN:
    case KLY_EVENT_MOUSE_BUTTON_UP: {
        int b = map_button(ev->button.button);
        ImGuiIO_AddMousePosEvent(io, ev->button.x, ev->button.y);
        if (b >= 0) ImGuiIO_AddMouseButtonEvent(io, b, ev->type == KLY_EVENT_MOUSE_BUTTON_DOWN);
        break;
    }
    case KLY_EVENT_MOUSE_WHEEL: ImGuiIO_AddMouseWheelEvent(io, ev->wheel.x, ev->wheel.y); break;
    default: break;
    }
    (void)ed;
    return false;
}

/* The editor's copy of the clipboard, kept in step with the system's
 * through the host (KlyEditorHost) when it has one. */
static const char *get_clipboard(ImGuiContext *ctx) {
    (void)ctx;
    if (!ed_current) return "";
    if (ed_current->host.get_clipboard) {
        char *t = ed_current->host.get_clipboard(ed_current->host.user);
        if (t) {
            kly_sb_clear(&ed_current->clipboard);
            kly_sb_append_c(&ed_current->clipboard, t);
            kly_free(t);
        }
    }
    return kly_sb_cstr(&ed_current->clipboard);
}

static void set_clipboard(ImGuiContext *ctx, const char *text) {
    (void)ctx;
    if (!ed_current) return;
    kly_sb_clear(&ed_current->clipboard);
    kly_sb_append_c(&ed_current->clipboard, text ? text : "");
    if (ed_current->host.set_clipboard) ed_current->host.set_clipboard(ed_current->host.user, text ? text : "");
}

void ed_platform_init(KlyEditor *ed);
void ed_platform_init(KlyEditor *ed) {
    ImGuiIO *io = igGetIO_Nil();
    io->BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset | ImGuiBackendFlags_RendererHasTextures;
    io->BackendPlatformName = "klytotech";
    io->BackendRendererName = "klytotech-rhi";
    ImGuiPlatformIO *pio = igGetPlatformIO_Nil();
    pio->Platform_GetClipboardTextFn = get_clipboard;
    pio->Platform_SetClipboardTextFn = set_clipboard;
    (void)ed;
}

int ed_imgui_key(int kly_key);
int ed_imgui_key(int kly_key) { return (int)map_key((KlyKey)kly_key); }
