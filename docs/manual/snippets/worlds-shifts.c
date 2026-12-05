/* scripts/SpiritSight.c: press the "spirit" action to shift the player
 * between the paired worlds Main and Spirit, at the same place
 * (docs/manual/worlds/shifts.md). */
// [script]
#include "kly/script.h"

/* The shift in flight. A shift handle only means something while the game
 * runs, so it stays out of saves (KLY_TRANSIENT) and out of the Inspector. */
#define SPIRIT_SIGHT_FIELDS(F)                   \
    F(uint32_t, shifts, KLY_READ_ONLY)           \
    F(uint32_t, shift, KLY_TRANSIENT KLY_HIDDEN)
KLY_SCRIPT(SpiritSight, SPIRIT_SIGHT_FIELDS, on_update, on_shift)
KLY_SCRIPT_OPTIONS(SpiritSight, .player = true) /* the player gets it when it appears */

static void SpiritSight_on_update(KlyScript *s, SpiritSight *self, float dt) {
    (void)dt;
    if (!kly_shift_done(s, self->shift)) return; /* one shift at a time */
    if (!kly_action_pressed(s, "spirit")) return;

    /* Which world are we in? Go to the other one. */
    KlyWorld *here;
    KlyDVec3 pos;
    if (!kly_world_pos(s, kly_self(s), &here, &pos)) return;
    const char *to = strcmp(kly_world_name(s, here), "Spirit") == 0 ? "Main" : "Spirit";

    self->shift = s->game->world_shift(s->game->rt, kly_self(s), &(KlyShiftDesc){
        .to_world = s->game->world(s->game->rt, to),
        .position = KLY_SHIFT_SAME_POSITION,              /* paired worlds: stay where you are */
        .effect = kly_asset_of(s, "fx/shift_spirit.kfx"), /* 0 if missing: a plain crossfade */
        .on_ready = KLY_SHIFT_WAIT,                       /* start once the other side is loaded */
        .flags = KLY_SHIFT_CARRY_ATTACHED,                /* the camera comes along */
    });
    if (self->shift) {
        self->shifts++;
        kly_print(s, "shifting %s -> %s", kly_world_name(s, here), to);
    }
}

/* The effect's cues arrive here at their time in the blend (a cue that
 * names a sound has already played it): start a particle burst, ... */
static void SpiritSight_on_shift(KlyScript *s, SpiritSight *self, const KlyShiftEvent *ev) {
    (void)self;
    if (ev->entity == kly_self(s) && ev->type == KLY_SHIFT_EVENT_CUE) kly_print(s, "cue %s", ev->cue);
}
// [/script]
