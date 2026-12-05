/* scripts/LampFlicker.c: a flickering lamp. Varies the intensity of the
 * KlyLight on the same entity in random steps that are the same on every
 * run and in replays. Used by docs/manual/look/lights.md. */
#include "kly/script.h"

// [script]
/* Put LampFlicker on an entity that has a KlyLight. */
#define LAMP_FLICKER_FIELDS(F)                                 \
    F(float, base_intensity, KLY_RANGE(0, 100000))             \
    F(float, depth, KLY_RANGE(0, 1))                           \
    F(uint32_t, ticks_per_step, KLY_RANGE(1, 600))             \
    F(float, dim, KLY_HIDDEN)
KLY_SCRIPT(LampFlicker, LAMP_FLICKER_FIELDS, on_start, on_update)
KLY_DEFAULTS(LampFlicker, .depth = 0.4f, .ticks_per_step = 4)

static void LampFlicker_on_start(KlyScript *s, LampFlicker *self) {
    /* left at 0: flicker around the light's own intensity */
    const KlyLight *light = kly_get(s, kly_self(s), KlyLight);
    if (light && self->base_intensity == 0.0f) self->base_intensity = light->intensity;
}

static void LampFlicker_on_update(KlyScript *s, LampFlicker *self, float dt) {
    (void)dt;
    KlyLight *light = kly_get_mut(s, kly_self(s), KlyLight);
    if (!light) return;
    /* a new random dimming every few ticks: kly_random gives each lamp
     * its own numbers, the same in every run */
    uint32_t every = self->ticks_per_step ? self->ticks_per_step : 1u;
    if (s->tick % every == 0) self->dim = kly_random(s);
    light->intensity = self->base_intensity * (1.0f - self->depth * self->dim);
}
// [/script]
