/* scripts/Bell.c: drives a bell's animation graph (docs/manual/look/anim-graphs.md).
 * The graph declares two parameters, `near` (a bool) and `ring` (a
 * trigger); this script only sets them by name, every tick. */
// [script]
#include "kly/script.h"

#define BELL_FIELDS(F)                                        \
    F(float, radius, KLY_RANGE(0, 100) KLY_UNITS("m"))        \
    F(uint32_t, rings, KLY_READ_ONLY)
KLY_SCRIPT(Bell, BELL_FIELDS, on_update)
KLY_DEFAULTS(Bell, .radius = 3)

static void Bell_on_update(KlyScript *s, Bell *self, float dt) {
    (void)dt;
    KlyEntity bell = kly_self(s);
    /* INFINITY when the player is in another world */
    bool near = kly_distance(s, bell, kly_player(s)) <= self->radius;

    /* The animator reads parameters at the start of the next tick. */
    kly_anim_set(s, bell, "near", near ? 1 : 0);

    if (near && kly_action_pressed(s, "jump")) {
        /* A trigger stays set until a transition that checks it fires. */
        kly_anim_set(s, bell, "ring", 1);
        self->rings++;
    }
}
// [/script]
