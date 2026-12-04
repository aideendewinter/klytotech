/* JacGreeter: the greeter's animator learns how far Jac is: `near` while
 * within `radius`, `distance` (its blend tree) always. */
#include "kly/script.h"

#define JAC_GREETER_FIELDS(F)                                     \
    F(float, radius, KLY_RANGE(0.0, 100.0) KLY_UNITS("m"))        \
    F(bool, near, KLY_READ_ONLY)
KLY_SCRIPT(JacGreeter, JAC_GREETER_FIELDS, on_update)

static void JacGreeter_on_update(KlyScript *s, JacGreeter *self, float dt) {
    (void)dt;
    KlyWorld *pw, *gw;
    KlyDVec3 pp, gp;
    float d = 1000.0f;
    if (kly_world_pos(s, kly_player(s), &pw, &pp) && kly_world_pos(s, kly_self(s), &gw, &gp) && gw == pw) {
        double dx = pp.x - gp.x, dz = pp.z - gp.z;
        d = (float)sqrt(dx * dx + dz * dz);
    }
    self->near = d <= self->radius;
    kly_anim_set(s, kly_self(s), "near", self->near ? 1.0f : 0.0f);
    kly_anim_set(s, kly_self(s), "distance", d);
}
