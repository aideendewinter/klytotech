/* scripts/Chime.c: on a sensor (a trigger volume). Music starts with the
 * game; when the player walks in, a chime rings from the sensor and the
 * music dips until they walk out. docs/manual/gameplay/sounds.md. */
// [script]
#include "kly/script.h"

#define CHIME_FIELDS(F)                                    \
    F(uint64_t, chime, KLY_ASSET_REF_OF("audio"))          \
    F(uint64_t, music, KLY_ASSET_REF_OF("audio"))          \
    F(float, music_volume, KLY_RANGE(0, 1))                \
    F(uint64_t, tune, KLY_HIDDEN)
KLY_SCRIPT(Chime, CHIME_FIELDS, on_start, on_trigger_enter, on_trigger_exit)
KLY_DEFAULTS(Chime, .music_volume = 0.6f)

static void Chime_on_start(KlyScript *s, Chime *self) {
    /* Looping, on the music bus. The handle is a field: a save keeps the
     * music playing, and the handle with it. */
    if (self->music) self->tune = kly_music_play(s, self->music, self->music_volume);
}

static void Chime_on_trigger_enter(KlyScript *s, Chime *self, KlyEntity other) {
    if (other != kly_player(s)) return;
    /* Once, from this entity: louder the closer the camera is. */
    kly_sound_play_on(s, kly_self(s), self->chime, 1.0f);
    kly_sound_set_volume(s, self->tune, self->music_volume * 0.3f);
}

static void Chime_on_trigger_exit(KlyScript *s, Chime *self, KlyEntity other) {
    if (other == kly_player(s)) kly_sound_set_volume(s, self->tune, self->music_volume);
}
// [/script]

/* A fade: the music bus from its volume down to silence over two seconds,
 * then the music stops. A field counts the fade, so it saves and replays. */
#define FADE_OUT_FIELDS(F)                       \
    F(float, left, KLY_READ_ONLY)                \
    F(uint64_t, tune, KLY_HIDDEN)
KLY_SCRIPT(FadeOut, FADE_OUT_FIELDS, on_update)

// [fade]
static void FadeOut_on_update(KlyScript *s, FadeOut *self, float dt) {
    if (self->left <= 0) return;
    self->left -= dt;
    if (self->left > 0) {
        kly_sound_set_bus_volume(s, KLY_SOUND_MUSIC, self->left / 2.0f);
    } else {
        kly_sound_stop(s, self->tune);
        kly_sound_set_bus_volume(s, KLY_SOUND_MUSIC, 1.0f); /* for the next tune */
    }
}
// [/fade]
