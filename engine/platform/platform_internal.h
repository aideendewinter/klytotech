/* Klytotech platform — internals shared by the platform module's files. */
#ifndef KLY_PLATFORM_INTERNAL_H
#define KLY_PLATFORM_INTERNAL_H

#include "kly/mem.h"
#include "kly/platform.h"
#include "kly/serial.h"

/* Gamepads beyond this many connected at once are ignored by input actions. */
#define INPUT_MAX_PADS 8

const char *input_mouse_button_name(int32_t code);
const char *input_pad_button_name(int32_t code);
const char *input_pad_axis_name(int32_t code);

typedef KlyVec(KlyBinding) BindingVec;

typedef struct InputAction {
    const char *name; /* interned */
    KlyActionKind kind;
    bool clamp;
    BindingVec bindings;
} InputAction;

struct KlyInputMap {
    KlyVec(InputAction) actions;
};

typedef struct RecAction {
    const char *name; /* interned */
    KlyActionKind kind;
} RecAction;

struct KlyInputRecording {
    KlyVec(RecAction) actions;
    uint64_t map_hash;
    uint64_t ticks;
    KlyBinWriter body;          /* per-tick delta records */
    KlyBinWriter cache;         /* full serialized form, rebuilt on demand */
    bool cache_valid;
};

#endif
