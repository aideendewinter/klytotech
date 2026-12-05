/* scripts/Villager.c: gives each villager one of three looks
 * (docs/manual/look/characters.md). Put it on NPC entities that have no
 * character yet; it picks a .kchar at random with kly_random_int, which
 * draws the same for the same villager in every run and every replay. */
// [script]
#include "kly/script.h"

#define VILLAGER_FIELDS(F)                         \
    F(uint64_t, look_a, KLY_ASSET_REF_OF("kchar")) \
    F(uint64_t, look_b, KLY_ASSET_REF_OF("kchar")) \
    F(uint64_t, look_c, KLY_ASSET_REF_OF("kchar"))
KLY_SCRIPT(Villager, VILLAGER_FIELDS, on_start)

static void Villager_on_start(KlyScript *s, Villager *self) {
    KlyEntity e = kly_self(s);
    if (kly_has(s, e, KlyCharacterAsset)) return; /* a look set by hand wins */

    uint64_t looks[3] = { self->look_a, self->look_b, self->look_c };
    uint64_t look = looks[kly_random_int(s, 0, 2)];
    if (!look) look = self->look_a; /* an empty slot: use the first look */
    if (!look) {
        kly_warn(s, "%s has no looks to pick from", kly_name(s, e));
        return;
    }
    /* The engine loads the .kchar into the entity and bakes the character. */
    kly_set(s, e, KlyCharacterAsset, { .asset = look });
}
// [/script]
