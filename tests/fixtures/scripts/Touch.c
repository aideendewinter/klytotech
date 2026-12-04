/* Test script: counts trigger and collision callbacks. */
#include "kly/script.h"

#define TOUCH_FIELDS(F)                           \
    F(uint32_t, trigger_enter, KLY_NONE)          \
    F(uint32_t, trigger_stay, KLY_NONE)           \
    F(uint32_t, trigger_exit, KLY_NONE)           \
    F(uint32_t, collision_enter, KLY_NONE)        \
    F(uint32_t, collision_stay, KLY_NONE)         \
    F(uint32_t, collision_exit, KLY_NONE)         \
    F(uint64_t, last_other, KLY_ENTITY_GUID)      \
    F(float, normal_y, KLY_NONE)
KLY_SCRIPT(Touch, TOUCH_FIELDS, on_trigger_enter, on_trigger_stay, on_trigger_exit, on_collision_enter,
           on_collision_stay, on_collision_exit)

static void Touch_on_trigger_enter(KlyScript *s, Touch *self, KlyEntity other) {
    self->trigger_enter++;
    self->last_other = kly_guid(s, other);
}
static void Touch_on_trigger_stay(KlyScript *s, Touch *self, KlyEntity other) { (void)s, (void)other, self->trigger_stay++; }
static void Touch_on_trigger_exit(KlyScript *s, Touch *self, KlyEntity other) { (void)s, (void)other, self->trigger_exit++; }
static void Touch_on_collision_enter(KlyScript *s, Touch *self, const KlyCollision *c) {
    self->collision_enter++;
    self->last_other = kly_guid(s, c->other);
    self->normal_y = c->normal.y;
}
static void Touch_on_collision_stay(KlyScript *s, Touch *self, const KlyCollision *c) {
    (void)s, (void)c, self->collision_stay++;
}
static void Touch_on_collision_exit(KlyScript *s, Touch *self, const KlyCollision *c) {
    (void)s, (void)c, self->collision_exit++;
}
