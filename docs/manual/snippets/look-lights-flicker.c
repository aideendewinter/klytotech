/* scripts/LampFlicker.c: a flickering lamp. Varies the intensity of the
 * KlyLight on the same entity in random-looking steps that are the same
 * on every run and in replays. Used by docs/manual/look/lights.md. */
#include "kly/script.h"

// [script]
/* Put LampFlicker on an entity that has a KlyLight. */
#define LAMP_FLICKER_FIELDS(F)                                 \
    F(float, base_intensity, KLY_RANGE(0, 100000))             \
    F(float, depth, KLY_RANGE(0, 1))                           \
    F(uint32_t, ticks_per_step, KLY_RANGE(1, 600))             \
    F(uint32_t, seed, KLY_NONE)
KLY_SCRIPT(LampFlicker, LAMP_FLICKER_FIELDS, on_start, on_update)
KLY_DEFAULTS(LampFlicker, .depth = 0.4f, .ticks_per_step = 4)

/* Scrambles a number: the same input always gives the same output, so the
 * flicker repeats exactly (unlike rand()). */
static uint32_t scramble(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

static void LampFlicker_on_start(KlyScript *s, LampFlicker *self) {
    /* left at 0: flicker around the light's own intensity */
    const KlyLight *light = kly_get(s, kly_self(s), KlyLight);
    if (light && self->base_intensity == 0.0f) self->base_intensity = light->intensity;
}

static void LampFlicker_on_update(KlyScript *s, LampFlicker *self, float dt) {
    (void)dt;
    KlyLight *light = kly_get_mut(s, kly_self(s), KlyLight);
    if (!light) return;
    uint32_t step = (uint32_t)(s->tick / (self->ticks_per_step ? self->ticks_per_step : 1u));
    float r = (float)(scramble(step ^ self->seed) >> 8) / 16777216.0f; /* 0 to 1 */
    light->intensity = self->base_intensity * (1.0f - self->depth * r);
}
// [/script]
