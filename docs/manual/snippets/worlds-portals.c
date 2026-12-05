/* scripts/Wanderer.c: lets the player walk through portals and logs every
 * crossing (docs/manual/worlds/portals.md). */
// [script]
#include "kly/script.h"

/* How many crossings this script has reported, and the portal entered last. */
#define WANDERER_FIELDS(F)                      \
    F(uint32_t, reported, KLY_READ_ONLY)        \
    F(uint64_t, last_portal, KLY_READ_ONLY)
KLY_SCRIPT(Wanderer, WANDERER_FIELDS, on_start, on_late_update)
KLY_SCRIPT_OPTIONS(Wanderer, .player = true) /* the player gets it when it appears */

static void Wanderer_on_start(KlyScript *s, Wanderer *self) {
    (void)self;
    /* Only entities with a Portal Traveller go through portals. */
    if (!kly_has(s, kly_self(s), KlyPortalTraveller)) kly_set(s, kly_self(s), KlyPortalTraveller, { 0 });
}

static void Wanderer_on_late_update(KlyScript *s, Wanderer *self, float dt) {
    (void)dt;
    const KlyPortalTraveller *tv = kly_get(s, kly_self(s), KlyPortalTraveller);
    if (!tv || tv->crossings == self->reported) return; /* nothing new */
    self->reported = tv->crossings;
    self->last_portal = tv->last_portal;
    KlyWorld *w;
    KlyDVec3 p;
    if (kly_world_pos(s, kly_self(s), &w, &p))
        kly_print(s, "crossed a portal, now in %s at (%.1f, %.1f, %.1f)", kly_world_name(s, w), p.x, p.y, p.z);
}
// [/script]
