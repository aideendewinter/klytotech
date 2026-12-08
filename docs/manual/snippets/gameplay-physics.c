/* Physics from scripts: a push that finds what is in front of the player
 * with a ray, an alarm that counts who stands in a trigger, a shockwave
 * that finds bodies in a sphere, and a crate that notices hard landings.
 * docs/manual/gameplay/physics.md. */
#include "kly/script.h"

// [push]
/* scripts/Pusher.c: on the player. "interact" shoves the body in front. */
#define PUSHER_FIELDS(F)                                  \
    F(float, reach, KLY_RANGE(0, 10) KLY_UNITS("m"))     \
    F(float, shove, KLY_RANGE(0, 20) KLY_UNITS("m/s"))
KLY_SCRIPT(Pusher, PUSHER_FIELDS, on_update)
KLY_DEFAULTS(Pusher, .reach = 3, .shove = 4)
KLY_SCRIPT_OPTIONS(Pusher, .player = true)

static void Pusher_on_update(KlyScript *s, Pusher *self, float dt) {
    (void)dt;
    if (!kly_action_pressed(s, "interact")) return;
    KlyTransform *tr = kly_transform(s);
    /* From chest height, along the way the player faces (-Z is forward). */
    KlyVec3 from = kly_v3_add(tr->pos, kly_v3(0, 1.2f, 0));
    KlyVec3 ahead = kly_quat_rotate(tr->rot, kly_v3(0, 0, -1));
    KlyHit hit;
    if (!kly_raycast(s, from, ahead, self->reach, &hit) || !hit.entity) {
        kly_print(s, "nothing to push");
        return;
    }
    const KlyRigidBody *body = kly_get(s, hit.entity, KlyRigidBody);
    if (!body || body->motion != KLY_MOTION_DYNAMIC) {
        kly_print(s, "%s doesn't move", kly_name(s, hit.entity));
        return;
    }
    /* kly_add_force acts for one physics step: to change the speed by
     * `shove`, push with mass * speed / step. */
    float strength = body->mass * self->shove / s->dt;
    kly_add_force(s, hit.entity, kly_v3_scale(ahead, strength), kly_v3(0, 0, 0));
    kly_print(s, "pushed %s, %.1f m away", kly_name(s, hit.entity), hit.distance);
}
// [/push]

// [alarm]
/* scripts/Alarm.c: on a sensor (Rigid Body with Sensor ticked, and a
 * Collider). Counts what is inside and says when the player walks in. */
#define ALARM_FIELDS(F) F(uint32_t, inside, KLY_READ_ONLY)
KLY_SCRIPT(Alarm, ALARM_FIELDS, on_trigger_enter, on_trigger_exit)

static void Alarm_on_trigger_enter(KlyScript *s, Alarm *self, KlyEntity other) {
    self->inside++;
    if (other == kly_player(s)) kly_warn(s, "intruder in %s", kly_name(s, kly_self(s)));
}
static void Alarm_on_trigger_exit(KlyScript *s, Alarm *self, KlyEntity other) {
    (void)other;
    if (self->inside) self->inside--;
    if (!self->inside) kly_print(s, "all clear");
}
// [/alarm]

// [shockwave]
/* scripts/Shockwave.c: when "blast" is pressed, every dynamic body within
 * `radius` is thrown away from this entity. */
#define SHOCKWAVE_FIELDS(F)                               \
    F(float, radius, KLY_RANGE(0, 50) KLY_UNITS("m"))    \
    F(float, speed, KLY_RANGE(0, 50) KLY_UNITS("m/s"))
KLY_SCRIPT(Shockwave, SHOCKWAVE_FIELDS, on_update)
KLY_DEFAULTS(Shockwave, .radius = 6, .speed = 5)

static void Shockwave_on_update(KlyScript *s, Shockwave *self, float dt) {
    (void)dt;
    if (!kly_action_pressed(s, "blast")) return;
    KlyVec3 centre = kly_transform(s)->pos;
    KlyEntity found[32];
    uint32_t n = kly_overlap_sphere(s, centre, self->radius, found, 32);
    if (n > 32) n = 32; /* it returns how many there are, even past the 32 it wrote */
    for (uint32_t i = 0; i < n; i++) {
        const KlyRigidBody *body = kly_get(s, found[i], KlyRigidBody);
        const KlyTransform *at = kly_transform_of(s, found[i]);
        if (!body || !at || body->motion != KLY_MOTION_DYNAMIC) continue;
        KlyVec3 away = kly_v3_norm(kly_v3_sub(at->pos, centre));
        kly_add_force(s, found[i], kly_v3_scale(away, body->mass * self->speed / s->dt), kly_v3(0, 0, 0));
    }
    kly_print(s, "blast hit %u bodies", n);
}
// [/shockwave]

// [landing]
/* scripts/Fragile.c: on a dynamic crate. Logs hits faster than max_speed. */
#define FRAGILE_FIELDS(F)                                    \
    F(float, max_speed, KLY_RANGE(0, 50) KLY_UNITS("m/s"))  \
    F(uint32_t, cracks, KLY_READ_ONLY)                       \
    F(float, last_speed, KLY_HIDDEN)
KLY_SCRIPT(Fragile, FRAGILE_FIELDS, on_update, on_collision_enter)
KLY_DEFAULTS(Fragile, .max_speed = 6)

/* Remember the speed before the physics step: by the time the contact is
 * reported, the hit has already slowed the body down. */
static void Fragile_on_update(KlyScript *s, Fragile *self, float dt) {
    (void)dt;
    const KlyRigidBody *body = kly_get(s, kly_self(s), KlyRigidBody);
    self->last_speed = body ? kly_v3_len(body->linear_velocity) : 0.0f;
}

static void Fragile_on_collision_enter(KlyScript *s, Fragile *self, const KlyCollision *c) {
    if (self->last_speed <= self->max_speed) return;
    self->cracks++;
    /* c->other is 0 when what it hit isn't an entity */
    kly_warn(s, "cracked against %s at %.1f m/s", c->other ? kly_name(s, c->other) : "the ground",
             self->last_speed);
}
// [/landing]

// [sweep]
/* scripts/Guard.c: a guard that looks down a corridor with a sphere the
 * size of a head, seeing the player and the Enemies layer's bodies but
 * not the crates; lists everything that blocks the view, nearest first. */
#define GUARD_FIELDS(F)                                   \
    F(float, sight, KLY_RANGE(0, 50) KLY_UNITS("m"))     \
    F(uint32_t, seen, KLY_READ_ONLY)
KLY_SCRIPT(Guard, GUARD_FIELDS, on_update)
KLY_DEFAULTS(Guard, .sight = 12)

static void Guard_on_update(KlyScript *s, Guard *self, float dt) {
    (void)dt;
    KlyTransform *tr = kly_transform(s);
    KlyVec3 eyes = kly_v3_add(tr->pos, kly_v3(0, 1.6f, 0));
    KlyVec3 ahead = kly_quat_rotate(tr->rot, kly_v3(0, 0, -1));
    /* Static (walls) and the project's "Enemies" layer, plus characters */
    int32_t enemies = kly_layer(s, "Enemies");
    KlyHitFilter f = { .mask = KLY_LAYER_BIT(KLY_LAYER_STATIC) | (enemies > 0 ? KLY_LAYER_BIT(enemies) : 0),
                       .characters = true };
    KlyHit hits[8];
    uint32_t n = kly_sphere_cast(s, eyes, 0.2f, ahead, self->sight, &f, hits, 8);
    if (n > 8) n = 8;
    self->seen = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (!hits[i].entity) break;                 /* terrain or tiles: the view ends */
        if (hits[i].entity == kly_player(s)) {
            kly_warn(s, "player seen %.1f m away", hits[i].distance);
            self->seen++;
            break;
        }
        const KlyRigidBody *body = kly_get(s, hits[i].entity, KlyRigidBody);
        if (body && body->motion == KLY_MOTION_STATIC) break; /* a wall */
    }
}
// [/sweep]

// [overlap]
/* scripts/Doorway.c: is anyone in the doorway's box right now? Characters
 * only (the player and other controllers). */
#define DOORWAY_FIELDS(F) F(KlyVec3, half_size, KLY_UNITS("m"))
KLY_SCRIPT(Doorway, DOORWAY_FIELDS, on_update)
KLY_DEFAULTS(Doorway, .half_size = { 1, 1.2f, 0.5f })

static void Doorway_on_update(KlyScript *s, Doorway *self, float dt) {
    (void)dt;
    KlyTransform *tr = kly_transform(s);
    KlyHitFilter f = { .mask = KLY_LAYER_BIT(KLY_LAYER_CHARACTER), .characters = true };
    KlyEntity who[4];
    if (kly_overlap_box(s, tr->pos, self->half_size, tr->rot, &f, who, 4))
        kly_print(s, "%s is in the doorway", kly_name(s, who[0]));
}
// [/overlap]
