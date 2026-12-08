/* Test script (test_script_io.c): sounds from a script. A one-shot every
 * ten ticks (in both ears, from this entity or at a random point by
 * turns), music that starts at tick 5, turns down at 20 and the music bus
 * at 40, and an ambience loop on this entity from tick 8. */
#include "kly/script.h"

#define JUKEBOX_FIELDS(F)                                   \
    F(uint64_t, ding, KLY_ASSET_REF_OF("audio"))            \
    F(uint64_t, tune, KLY_ASSET_REF_OF("audio"))            \
    F(uint64_t, music, KLY_READ_ONLY)                       \
    F(uint64_t, hum, KLY_READ_ONLY)                         \
    F(uint64_t, last, KLY_READ_ONLY)                        \
    F(uint32_t, played, KLY_READ_ONLY)
KLY_SCRIPT(Jukebox, JUKEBOX_FIELDS, on_update)

static void Jukebox_on_update(KlyScript *s, Jukebox *self, float dt) {
    (void)dt;
    uint64_t t = s->tick;
    if (t == 5) self->music = kly_music_play(s, self->tune, 0.5f);
    if (t == 8)
        self->hum = kly_sound_play_desc(s, &(KlySoundDesc){ .asset = self->ding, .bus = KLY_SOUND_AMBIENCE, .volume = 0.3f,
                                                            .loop = true, .place = KLY_SOUND_ON_ENTITY,
                                                            .entity = kly_self(s), .max_distance = 20.0f });
    if (t == 20) kly_sound_set_volume(s, self->music, 0.25f);
    if (t == 25) kly_sound_set_pitch(s, self->hum, 1.5f);
    if (t == 40) kly_sound_set_bus_volume(s, KLY_SOUND_MUSIC, 0.5f);
    if (t % 10 == 3) {
        switch (self->played % 3) {
        case 0: self->last = kly_sound_play(s, self->ding, kly_random_range(s, 0.5f, 1.0f)); break;
        case 1: self->last = kly_sound_play_on(s, kly_self(s), self->ding, 1.0f); break;
        default:
            self->last = kly_sound_play_at(s, kly_v3(kly_random_range(s, 0, 10), 1, kly_random_range(s, 0, 10)), self->ding, 1.0f);
            break;
        }
        self->played++;
    }
    if (t % 10 == 4 && self->played % 4 == 0) kly_sound_stop(s, self->last);
}
