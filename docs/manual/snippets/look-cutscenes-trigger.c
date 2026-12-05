/* scripts/CutsceneTrigger.c: plays a cutscene once when the player walks
 * up to this entity, and reacts to its signal. While it plays, Jump skips
 * it. From
 * docs/manual/look/cutscenes.md. */
// [script]
#include "kly/script.h"

#define CUTSCENE_TRIGGER_FIELDS(F)                              \
    F(uint64_t, director, KLY_ENTITY_GUID)                      \
    F(float, radius, KLY_RANGE(0, 100) KLY_UNITS("m"))          \
    F(bool, skippable, KLY_NONE)                                \
    F(bool, fired, KLY_READ_ONLY)                               \
    F(bool, was_playing, KLY_HIDDEN)
KLY_SCRIPT(CutsceneTrigger, CUTSCENE_TRIGGER_FIELDS, on_update)
KLY_DEFAULTS(CutsceneTrigger, .radius = 1.5f, .skippable = true)

static void CutsceneTrigger_on_update(KlyScript *s, CutsceneTrigger *self, float dt) {
    (void)dt;
    KlyEntity director = kly_by_guid(s, self->director);
    if (!director) return; /* no director picked yet */
    bool playing = kly_playing(s, director);

    /* Jump skips to the end; signals marked retroactive still fire */
    if (playing && self->skippable && kly_action_pressed(s, "jump")) kly_skip(s, director);

    /* a signal on the timeline: seen on the tick it fires */
    if (kly_signal_fired(s, "greeting_wave", director)) kly_print(s, "the greeter waves");

    /* the tick after it stops: react to the end of the scene */
    if (self->was_playing && !playing) kly_print(s, "cutscene finished");
    self->was_playing = playing;

    /* once per game: `fired` is saved with the component */
    if (!self->fired && !playing && kly_distance(s, kly_self(s), kly_player(s)) < self->radius) {
        self->fired = true;
        kly_play(s, director); /* from the start if it had finished */
    }
}
// [/script]
