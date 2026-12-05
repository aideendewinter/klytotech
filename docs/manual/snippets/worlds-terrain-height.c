/* scripts/StayOnGround.c: keeps an entity standing on the terrain (or any
 * floor) under it, however the ground is sculpted
 * (docs/manual/worlds/terrain.md). */
// [script]
#include "kly/script.h"

#define STAY_ON_GROUND_FIELDS(F)                                  \
    F(float, height, KLY_RANGE(0, 10) KLY_UNITS("m"))             \
    F(bool, on_ground, KLY_READ_ONLY)
KLY_SCRIPT(StayOnGround, STAY_ON_GROUND_FIELDS, on_update)
KLY_DEFAULTS(StayOnGround, .height = 0.5f)

static void StayOnGround_on_update(KlyScript *s, StayOnGround *self, float dt) {
    (void)dt;
    KlyTransform *t = kly_transform(s);
    /* Cast a ray straight down from 50 m above. Terrain, tiles and bodies
     * all count as ground; hit.entity is 0 for terrain and tiles. */
    KlyHit hit;
    KlyVec3 from = kly_v3(t->pos.x, t->pos.y + 50, t->pos.z);
    self->on_ground = kly_raycast(s, from, kly_v3(0, -1, 0), 200, &hit);
    if (self->on_ground) t->pos.y = hit.point.y + self->height;
}
// [/script]
