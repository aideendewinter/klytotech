/* scripts/Bobber.c: a component script that floats its entity up and down.
 * The script of docs/manual/gameplay/first-module.md. */
// [script]
#include "kly/script.h"

/* The fields: what the Inspector shows, the zone file keeps and saves store. */
#define BOBBER_FIELDS(F)                                     \
    F(float, height, KLY_RANGE(0, 10) KLY_UNITS("m"))        \
    F(float, period, KLY_RANGE(0.1, 60) KLY_UNITS("s"))      \
    F(float, base_y, KLY_HIDDEN)
KLY_SCRIPT(Bobber, BOBBER_FIELDS, on_start, on_update)
KLY_DEFAULTS(Bobber, .height = 0.5f, .period = 2)

/* Once, before the first update: remember where the entity rests. */
static void Bobber_on_start(KlyScript *s, Bobber *self) {
    self->base_y = kly_transform(s)->pos.y;
}

/* Every tick: a sine wave around the resting height. */
static void Bobber_on_update(KlyScript *s, Bobber *self, float dt) {
    (void)dt;
    float period = fmaxf(self->period, 0.1f);
    float wave = sinf((float)s->time * 6.2831853f / period);
    kly_transform(s)->pos.y = self->base_y + self->height * 0.5f * wave;
}
// [/script]
