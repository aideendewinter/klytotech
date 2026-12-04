/* JacDoor: a door that slides up while the player is within `radius`
 * (horizontally; its kinematic collider moves with it) and closes again
 * when the player walks away. */
#include "kly/script.h"

#define JAC_DOOR_FIELDS(F)                                        \
    F(float, radius, KLY_RANGE(0.0, 100.0) KLY_UNITS("m"))        \
    F(float, open_height, KLY_RANGE(0.0, 20.0) KLY_UNITS("m"))    \
    F(float, speed, KLY_RANGE(0.0, 100.0))                        \
    F(float, openness, KLY_READ_ONLY)                             \
    F(float, closed_y, KLY_HIDDEN)
KLY_SCRIPT(JacDoor, JAC_DOOR_FIELDS, on_start, on_update)
KLY_DEFAULTS(JacDoor, .radius = 3, .open_height = 2.5f, .speed = 1)

static void JacDoor_on_start(KlyScript *s, JacDoor *self) { self->closed_y = kly_transform(s)->pos.y; }

static void JacDoor_on_update(KlyScript *s, JacDoor *self, float dt) {
    KlyWorld *pw, *dw;
    KlyDVec3 pp, dp;
    bool near = false;
    if (kly_world_pos(s, kly_player(s), &pw, &pp) && kly_world_pos(s, kly_self(s), &dw, &dp) && dw == pw) {
        double dx = pp.x - dp.x, dz = pp.z - dp.z;
        near = dx * dx + dz * dz <= (double)self->radius * self->radius;
    }
    float step = (self->speed > 0 ? self->speed : 1.0f) * dt;
    self->openness = near ? fminf(1.0f, self->openness + step) : fmaxf(0.0f, self->openness - step);
    kly_transform(s)->pos.y = self->closed_y + self->openness * self->open_height;
}
