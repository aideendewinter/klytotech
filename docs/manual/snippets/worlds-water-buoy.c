/* scripts/Buoy.c: says when a buoy is pushed under the water and how
 * deep (docs/manual/worlds/water.md). */
// [script]
#include "kly/script.h"

#define BUOY_FIELDS(F)                                            \
    F(float, depth, KLY_RANGE(0, 10) KLY_UNITS("m"))              \
    F(bool, under, KLY_READ_ONLY)
KLY_SCRIPT(Buoy, BUOY_FIELDS, on_update)
KLY_DEFAULTS(Buoy, .depth = 0.5f)

static void Buoy_on_update(KlyScript *s, Buoy *self, float dt) {
    (void)dt;
    /* What the buoy is in: the sea or a Water volume. depth is how far
     * below the surface it is (negative above it). */
    KlyWaterInfo w;
    bool under = kly_water_at(s, kly_self(s), &w) && w.depth > self->depth;
    if (under && !self->under) kly_print(s, "the buoy went under (%.1f m)", w.depth);
    self->under = under;
}
// [/script]
