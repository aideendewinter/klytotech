/* JacController: on the player (added when it appears). On start Jac walks
 * with a character controller, goes through portals, gets the look made in
 * the character creator (assets/characters/jac.kchar) and view 0 follows
 * the main camera's brain. Every tick it sets the walking speed, faces the
 * way Jac walks (relative to the camera) and freezes Jac while dead or
 * while the intro cutscene plays. */
#include "jac.h"

#define JAC_CONTROLLER_FIELDS(F)                                  \
    F(float, walk_speed, KLY_RANGE(0.0, 100.0) KLY_UNITS("m/s"))  \
    F(bool, face_movement, KLY_NONE)
KLY_SCRIPT(JacController, JAC_CONTROLLER_FIELDS, on_start, on_update)
KLY_DEFAULTS(JacController, .walk_speed = 5, .face_movement = true)
KLY_SCRIPT_OPTIONS(JacController, .player = true)

static void JacController_on_start(KlyScript *s, JacController *self) {
    (void)self;
    KlyEntity e = kly_self(s);
    if (!kly_has(s, e, KlyCharacterBody))
        kly_set(s, e, KlyCharacterBody, { .radius = 0.4f, .height = 1.8f, .step_height = 0.4f });
    if (!kly_has(s, e, KlyPortalTraveller)) kly_set(s, e, KlyPortalTraveller, { 0 });
    uint64_t look = kly_asset_of(s, "characters/jac.kchar");
    if (look && !kly_has(s, e, KlyCharacterAsset)) kly_set(s, e, KlyCharacterAsset, { .asset = look });
    /* the third-person camera rig: view 0 renders the main camera's brain */
    if (kly_find(s, "main_camera")) kly_follow_camera(s, 0, "main_camera");
}

static void JacController_on_update(KlyScript *s, JacController *self, float dt) {
    (void)dt;
    KlyEntity e = kly_self(s);
    KlyPlayer *pl = kly_get_mut(s, e, KlyPlayer);
    KlyTransform *tr = kly_transform(s);
    if (!pl || !tr) return;
    const JacVitals *v = kly_get(s, e, JacVitals);
    pl->frozen = (v && v->dead) || kly_playing(s, kly_find(s, "intro"));
    if (self->walk_speed > 0) pl->speed = self->walk_speed;
    float mx = kly_action(s, "move_x"), mz = kly_action(s, "move_z");
    if (!self->face_movement || pl->frozen || mx * mx + mz * mz <= 0.01f) return;
    /* input turns with the camera (as the runtime moves Jac): x right, z back */
    float wx = mx, wz = mz;
    KlyQuat cam;
    if (s->game->view_camera_rot(s->game->rt, e, &cam)) {
        float fx = -2.0f * (cam.x * cam.z + cam.w * cam.y), fz = -(1.0f - 2.0f * (cam.x * cam.x + cam.y * cam.y));
        float len = sqrtf(fx * fx + fz * fz);
        if (len > 1e-4f) {
            fx /= len, fz /= len;
            wx = -fz * mx - fx * mz, wz = fx * mx - fz * mz;
        }
    }
    tr->rot = kly_quat_axis_angle(kly_v3(0, 1, 0), atan2f(-wx, -wz)); /* -Z is forward */
}
