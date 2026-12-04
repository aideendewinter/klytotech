/* JacDeathZone: an axis-aligned box: walking into it kills the player, who
 * is shifted to `respawn_pos` in zone `respawn_zone` (usually in the Spirit
 * world) with the effect asset `effect`; JacVitals brings Jac back once the
 * shift is done. */
#include "jac.h"

#define JAC_DEATH_ZONE_FIELDS(F)                                  \
    F(KlyVec3, half_extents, KLY_UNITS("m") KLY_HALF_EXTENTS)     \
    F(uint64_t, respawn_zone, KLY_ZONE_REF)                       \
    F(KlyVec3, respawn_pos, KLY_UNITS("m") KLY_POINT_IN("respawn_zone")) \
    F(uint64_t, effect, KLY_ASSET_REF_OF("kfx"))                  \
    F(float, duration, KLY_RANGE(0.0, 60.0) KLY_UNITS("s"))
KLY_SCRIPT(JacDeathZone, JAC_DEATH_ZONE_FIELDS, on_late_update)

static void JacDeathZone_on_late_update(KlyScript *s, JacDeathZone *self, float dt) {
    (void)dt;
    KlyEntity player = kly_player(s);
    JacVitals *v = kly_get_mut(s, player, JacVitals);
    if (!v || v->dead) return;
    KlyWorld *pw, *zw;
    KlyDVec3 pp, c;
    if (!kly_world_pos(s, player, &pw, &pp) || !kly_world_pos(s, kly_self(s), &zw, &c) || zw != pw) return;
    if (fabs(pp.x - c.x) > self->half_extents.x || fabs(pp.y - c.y) > self->half_extents.y ||
        fabs(pp.z - c.z) > self->half_extents.z)
        return;
    KlyShift sh = kly_shift_to(s, player, self->respawn_zone, self->respawn_pos, self->effect, self->duration);
    if (!sh) return;
    v->health = 0;
    v->dead = true;
    v->deaths++;
    v->shift = sh;
    kly_print(s, "Jac died (%u); shifting to %s", v->deaths, kly_world_name(s, kly_zone_world(s, self->respawn_zone)));
}
