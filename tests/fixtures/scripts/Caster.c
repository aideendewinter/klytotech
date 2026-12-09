/* Test script: physics queries every tick (all hits, shapes, layer masks,
 * characters, overlaps), the results kept in its fields. */
#include "kly/script.h"

#define CASTER_FIELDS(F)                          \
    F(uint32_t, ray_n, KLY_NONE)                  \
    F(uint64_t, ray0, KLY_ENTITY_GUID)            \
    F(uint64_t, ray1, KLY_ENTITY_GUID)            \
    F(uint64_t, ray2, KLY_ENTITY_GUID)            \
    F(float, ray0_dist, KLY_NONE)                 \
    F(float, ray0_nx, KLY_NONE)                   \
    F(float, ray0_px, KLY_NONE)                   \
    F(uint32_t, sphere_n, KLY_NONE)               \
    F(uint64_t, sphere0, KLY_ENTITY_GUID)         \
    F(uint64_t, sphere1, KLY_ENTITY_GUID)         \
    F(uint64_t, sphere2, KLY_ENTITY_GUID)         \
    F(uint64_t, sphere3, KLY_ENTITY_GUID)         \
    F(float, sphere0_dist, KLY_NONE)              \
    F(float, sphere1_dist, KLY_NONE)              \
    F(uint32_t, box_n, KLY_NONE)                  \
    F(uint64_t, box0, KLY_ENTITY_GUID)            \
    F(uint32_t, capsule_n, KLY_NONE)              \
    F(uint64_t, capsule0, KLY_ENTITY_GUID)        \
    F(uint32_t, masked_n, KLY_NONE)               \
    F(uint64_t, masked0, KLY_ENTITY_GUID)         \
    F(int32_t, enemies, KLY_NONE)                 \
    F(int32_t, missing_layer, KLY_NONE)           \
    F(uint32_t, char_n, KLY_NONE)                 \
    F(uint64_t, char0, KLY_ENTITY_GUID)           \
    F(uint32_t, nochar_n, KLY_NONE)               \
    F(uint64_t, nochar0, KLY_ENTITY_GUID)         \
    F(uint64_t, default0, KLY_ENTITY_GUID)        \
    F(uint32_t, over_n, KLY_NONE)                 \
    F(uint64_t, over0, KLY_ENTITY_GUID)           \
    F(uint64_t, over1, KLY_ENTITY_GUID)           \
    F(uint64_t, over2, KLY_ENTITY_GUID)           \
    F(uint32_t, over_char_n, KLY_NONE)            \
    F(uint32_t, queries, KLY_NONE)
KLY_SCRIPT(Caster, CASTER_FIELDS, on_fixed_update)

static uint64_t guid_at(KlyScript *s, const KlyHit *h, uint32_t n, uint32_t i) {
    return i < n ? (h[i].entity ? kly_guid(s, h[i].entity) : 1) : 0;
}

static void Caster_on_fixed_update(KlyScript *s, Caster *self, float dt) {
    (void)dt;
    KlyTransform *t = kly_transform(s);
    if (!t) return;
    KlyVec3 o = t->pos, x = kly_v3(1, 0, 0);
    KlyHit h[8];
    /* every body along +x, nearest first */
    self->ray_n = kly_raycast_all(s, o, x, 40, NULL, h, 8);
    self->ray0 = guid_at(s, h, self->ray_n, 0);
    self->ray1 = guid_at(s, h, self->ray_n, 1);
    self->ray2 = guid_at(s, h, self->ray_n, 2);
    self->ray0_dist = self->ray_n ? h[0].distance : -1;
    self->ray0_nx = self->ray_n ? h[0].normal.x : 0;
    self->ray0_px = self->ray_n ? h[0].point.x : 0;
    /* a sphere wide enough for the pair side by side: equal distances, by GUID */
    self->sphere_n = kly_sphere_cast(s, o, 1.5f, x, 40, NULL, h, 8);
    self->sphere0 = guid_at(s, h, self->sphere_n, 0);
    self->sphere1 = guid_at(s, h, self->sphere_n, 1);
    self->sphere2 = guid_at(s, h, self->sphere_n, 2);
    self->sphere3 = guid_at(s, h, self->sphere_n, 3);
    self->sphere0_dist = self->sphere_n ? h[0].distance : -1;
    self->sphere1_dist = self->sphere_n > 1 ? h[1].distance : -1;
    /* the nearest only (cap 1), box and capsule */
    self->box_n = kly_box_cast(s, o, kly_v3(0.2f, 0.2f, 0.2f), kly_quat_identity(), x, 40, NULL, h, 1);
    self->box0 = guid_at(s, h, 1, 0);
    self->capsule_n = kly_capsule_cast(s, o, 0.3f, 0.2f, kly_quat_identity(), x, 40, NULL, h, 1);
    self->capsule0 = guid_at(s, h, 1, 0);
    /* only the Enemies layer */
    self->enemies = kly_layer(s, "Enemies");
    self->missing_layer = kly_layer(s, "No Such Layer");
    KlyHitFilter enemies = { .mask = self->enemies > 0 ? KLY_LAYER_BIT(self->enemies) : 0 };
    self->masked_n = kly_raycast_all(s, o, x, 40, &enemies, h, 8);
    self->masked0 = guid_at(s, h, self->masked_n, 0);
    /* the player: passed by default, hit with .characters */
    KlyEntity pl = kly_player(s);
    const KlyTransform *pt = pl ? kly_transform_of(s, pl) : NULL;
    if (pt) {
        /* from the side at chest height (the transform is at the feet) */
        KlyVec3 from = kly_v3_add(pt->pos, kly_v3(-4, 0.9f, 0));
        KlyHitFilter chars = { .characters = true };
        self->char_n = kly_raycast_all(s, from, x, 8, &chars, h, 8);
        self->char0 = guid_at(s, h, self->char_n, 0);
        /* the runtime's player also has a kinematic body on the Character
         * layer: the default filter sees it; leaving the layer out doesn't */
        KlyHitFilter no_chars = { .mask = 0xffffu & ~(KLY_LAYER_BIT(KLY_LAYER_CHARACTER) | KLY_LAYER_BIT(KLY_LAYER_SENSOR)) };
        self->nochar_n = kly_raycast_all(s, from, x, 8, &no_chars, h, 8);
        self->nochar0 = guid_at(s, h, self->nochar_n, 0);
        uint32_t nd = kly_raycast_all(s, from, x, 8, NULL, h, 8);
        self->default0 = guid_at(s, h, nd, 0);
        KlyEntity ov[8];
        KlyHitFilter only_chars = { .mask = KLY_LAYER_BIT(KLY_LAYER_CHARACTER), .characters = true };
        self->over_char_n = kly_overlap(s, kly_cast_sphere(1.0f), pt->pos, &only_chars, ov, 8);
    }
    /* what touches a box around the row, by GUID */
    KlyEntity ov[8];
    self->over_n = kly_overlap_box(s, kly_v3_add(o, kly_v3(8, 0, 0)), kly_v3(4, 0.5f, 3), kly_quat_identity(), NULL, ov, 8);
    self->over0 = self->over_n > 0 ? kly_guid(s, ov[0]) : 0;
    self->over1 = self->over_n > 1 ? kly_guid(s, ov[1]) : 0;
    self->over2 = self->over_n > 2 ? kly_guid(s, ov[2]) : 0;
    self->queries++;
}
