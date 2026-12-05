/* scripts/Bobber.c, second version: changed while the game runs
 * (docs/manual/gameplay/hot-reload.md). `period` became a double, `sway`,
 * `spin` and `base_x` are new; `height` and `base_y` keep their values. */
// [script]
#include "kly/script.h"

#define BOBBER_FIELDS(F)                                     \
    F(float, height, KLY_RANGE(0, 10) KLY_UNITS("m"))        \
    F(double, period, KLY_RANGE(0.1, 60) KLY_UNITS("s"))     \
    F(float, sway, KLY_RANGE(0, 2) KLY_UNITS("m"))           \
    F(float, spin, KLY_RANGE(-720, 720) KLY_UNITS("deg/s"))  \
    F(float, base_y, KLY_HIDDEN)                             \
    F(float, base_x, KLY_HIDDEN)
KLY_SCRIPT(Bobber, BOBBER_FIELDS, on_start, on_update)
KLY_DEFAULTS(Bobber, .height = 0.5f, .period = 2, .sway = 0.25f, .spin = 45)

static void Bobber_on_start(KlyScript *s, Bobber *self) {
    self->base_y = kly_transform(s)->pos.y;
    self->base_x = kly_transform(s)->pos.x;
}

static void Bobber_on_update(KlyScript *s, Bobber *self, float dt) {
    KlyTransform *t = kly_transform(s);
    /* A field that is new after a reload starts at zero: fill it in. */
    if (self->base_x == 0) self->base_x = t->pos.x;
    double period = self->period > 0.1 ? self->period : 0.1;
    float phase = (float)(s->time * 6.283185307 / period);
    t->pos.y = self->base_y + self->height * 0.5f * sinf(phase);
    t->pos.x = self->base_x + self->sway * sinf(phase * 0.5f);
    float turn = self->spin * dt * 0.0174533f; /* degrees to radians */
    t->rot = kly_quat_norm(kly_quat_mul(kly_quat_axis_angle(kly_v3(0, 1, 0), turn), t->rot));
}
// [/script]
