/* Three scripts that work together: coins that spin (Spin), are collected
 * when the player walks into them (Pickup) and add to the player's score
 * (Score). docs/manual/gameplay/components.md. In a project each part is
 * its own file under scripts/; here they are one file so the manual's
 * build compiles them together. */

// [header]
/* scripts/score.h: Score's fields, for every script that reads them. */
#ifndef SCORE_H
#define SCORE_H
#include "kly/script.h"

#define SCORE_FIELDS(F)                   \
    F(uint32_t, points, KLY_READ_ONLY)    \
    F(uint32_t, collected, KLY_READ_ONLY)
KLY_SCRIPT_TYPE(Score, SCORE_FIELDS)
#endif
// [/header]

// [score]
/* scripts/Score.c (after #include "score.h"): on the player, added
 * when the player appears. */
KLY_SCRIPT_DEFINE(Score, SCORE_FIELDS, on_start)
KLY_SCRIPT_OPTIONS(Score, .player = true)

static void Score_on_start(KlyScript *s, Score *self) {
    kly_print(s, "score starts at %u", self->points);
}
// [/score]

// [spin]
/* scripts/Spin.c: turns its entity around the vertical axis. */
#include "kly/script.h"

#define SPIN_FIELDS(F) F(float, speed, KLY_RANGE(-720, 720) KLY_UNITS("deg/s"))
KLY_SCRIPT(Spin, SPIN_FIELDS, on_update)
KLY_DEFAULTS(Spin, .speed = 90)

static void Spin_on_update(KlyScript *s, Spin *self, float dt) {
    KlyTransform *t = kly_transform(s);
    float turn = self->speed * dt * 0.0174533f; /* degrees to radians */
    t->rot = kly_quat_norm(kly_quat_mul(kly_quat_axis_angle(kly_v3(0, 1, 0), turn), t->rot));
}
// [/spin]

// [pickup]
/* scripts/Pickup.c (after #include "score.h"): on a coin with a sensor
 * collider. When the player walks into it, the player's Score goes up and
 * the coin goes away. */
#define PICKUP_FIELDS(F) F(uint32_t, value, KLY_RANGE(0, 1000))
KLY_SCRIPT(Pickup, PICKUP_FIELDS, on_trigger_enter)
KLY_DEFAULTS(Pickup, .value = 5)

static void Pickup_on_trigger_enter(KlyScript *s, Pickup *self, KlyEntity other) {
    if (other != kly_player(s)) return; /* only the player collects */
    Score *score = kly_get_mut(s, other, Score);
    if (!score) return;
    score->points += self->value;
    score->collected++;
    kly_print(s, "%s collected: %u points", kly_name(s, kly_self(s)), score->points);
    kly_destroy(s, kly_self(s)); /* gone at the end of this phase */
}
// [/pickup]
