/* scripts/LootChest.c: the determinism rules in a component script
 * (docs/manual/reference/determinism.md).
 *
 * A chest that opens when the player touches it, rolls its loot from a
 * random sequence kept in its own fields, and counts how long it has been
 * open in simulation time. Everything that changes from tick to tick is a
 * field, so saves, replays and hot reloads carry it. */
#include "kly/script.h"

// [fields]
/* The roll's state lives in fields: saved with the chest, replayed with
 * the session and kept across a hot reload. */
#define LOOT_CHEST_FIELDS(F)                                       \
    F(uint32_t, item_count, KLY_RANGE(1, 64))                      \
    F(uint64_t, seed, KLY_HIDDEN)                                  \
    F(uint32_t, rolls, KLY_READ_ONLY)                              \
    F(uint32_t, last_item, KLY_READ_ONLY)                          \
    F(float, open_for, KLY_READ_ONLY KLY_UNITS("s"))
KLY_SCRIPT(LootChest, LOOT_CHEST_FIELDS, on_start, on_update, on_trigger_enter)
KLY_DEFAULTS(LootChest, .item_count = 6)
// [/fields]

// [roll]
/* The n-th roll of a chest is a hash of its seed and n: the same chest
 * rolls the same items in every run. kly_hash_combine comes with
 * kly/script.h. */
static uint32_t LootChest_roll(LootChest *self) {
    uint64_t h = kly_hash_combine(self->seed, (uint64_t)self->rolls);
    self->rolls++;
    return (uint32_t)(h % (self->item_count ? self->item_count : 1));
}
// [/roll]

// [seed]
/* Seed once from something stable (the entity's GUID), never from a
 * clock or an address. */
static void LootChest_on_start(KlyScript *s, LootChest *self) {
    if (!self->seed) self->seed = kly_hash_u64(kly_guid(s, kly_self(s))) | 1u;
}
// [/seed]

// [time]
/* Time is the fixed step: dt is the same every tick on every machine. */
static void LootChest_on_update(KlyScript *s, LootChest *self, float dt) {
    (void)s;
    if (self->open_for > 0.0f) self->open_for += dt;
}

/* Contacts arrive in the same order in every run. */
static void LootChest_on_trigger_enter(KlyScript *s, LootChest *self, KlyEntity other) {
    if (other != kly_player(s) || self->open_for > 0.0f) return;
    self->last_item = LootChest_roll(self);
    self->open_for = s->dt;
    kly_print(s, "rolled item %u", self->last_item);
}
// [/time]
