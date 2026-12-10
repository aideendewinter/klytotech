/* Klytotech — save slots: saving and loading the game while it runs, from
 * game code (kly/script.h's kly_save_game, kly_load_game, kly_save_list).
 *
 * A slot is a name ("slot1", "autosave", "chapter-2": letters, digits, '-'
 * and '_', up to 63 characters), saved as <save dir>/<name>.ksave (the
 * save file, kly/save.h, byte for byte what kly_runtime_save writes) next
 * to <name>.kslot, a small KDL file with what a save menu lists: the
 * game's own text (meta, up to 127 bytes), when it was saved (wall clock)
 * and the game's tick and simulated time then. The save directory is
 * KlyRuntimeDesc.save_dir: by default <project>/.klyto/saves (the
 * editor's Play too); a built game's player keeps them in the user's
 * data folder.
 *
 * Requests and the tick. A save, load or delete asked for during a tick is
 * queued and carried out at the end of that tick, after every system and
 * script ran and streaming applied, in the order asked; the next tick's
 * callbacks see the result (kly_runtime_save_status: `finished` in that
 * tick only). A save settles streaming first, as kly_runtime_save does. A
 * load replaces the game's state there and then, so the next tick runs
 * the loaded game (its tick counter included). The list of slots is read
 * when first asked for and again after each save and delete the game
 * makes, never in between, so every call in between sees the same list.
 *
 * Recording and replay. The files are outside the simulation: their
 * contents are input, like the player's keys. A recording session keeps
 * what the game read and what each request returned: every list of slots
 * read, every load's file bytes and every result. A replay takes them from
 * the recording, never from the disk, and never writes or deletes a file:
 * a save is still made in memory (its streaming settle and GUIDs are
 * simulation), and its result is the recorded one. So a replay of a
 * session that saved and loaded plays exactly as it was recorded, whatever
 * the save directory holds now. Event ticks in the recording count the
 * session's ticks, not the game's tick (a load turns that back).
 *
 * Main thread only. */
#ifndef KLY_SAVE_SLOTS_H
#define KLY_SAVE_SLOTS_H

#include "base.h"

#include <stdio.h>

KLY_EXTERN_C_BEGIN

typedef struct KlyRuntime KlyRuntime;

#define KLY_SAVE_SLOT_NAME_MAX 64  /* with the terminating NUL */
#define KLY_SAVE_SLOT_META_MAX 128

typedef enum KlySaveOp {
    KLY_SAVE_OP_NONE = 0,
    KLY_SAVE_OP_SAVE = 1,
    KLY_SAVE_OP_LOAD = 2,
    KLY_SAVE_OP_DELETE = 3,
} KlySaveOp;

typedef struct KlySaveSlot {
    char name[KLY_SAVE_SLOT_NAME_MAX];
    char meta[KLY_SAVE_SLOT_META_MAX]; /* the game's text ("" none) */
    int64_t saved_at;                  /* seconds since 1970-01-01 UTC (0: unknown) */
    uint64_t tick;                     /* the game's tick when saved */
    double seconds;                    /* its simulated time */
} KlySaveSlot;

typedef struct KlySaveStatus {
    uint32_t pending;                  /* requests waiting for the end of this tick */
    uint32_t op;                       /* the last one carried out (KlySaveOp; NONE: none yet) */
    bool finished;                     /* it finished at the end of the last tick */
    bool ok;
    char slot[KLY_SAVE_SLOT_NAME_MAX];
    char error[160];                   /* why it failed ("" when ok) */
} KlySaveStatus;

/* A usable slot name (see above). */
bool kly_save_slot_name_valid(const char *name);
/* "slot<n>": the name of numbered slot n (inline: scripts use it too). */
static inline void kly_save_slot_numbered(uint32_t n, char out[KLY_SAVE_SLOT_NAME_MAX]) {
    snprintf(out, KLY_SAVE_SLOT_NAME_MAX, "slot%u", n);
}

/* Queues a save (meta: the slot's text, NULL = ""), load or delete for the
 * end of the tick. False (nothing queued) for a bad name or op, or a full
 * queue (8 requests a tick). */
bool kly_runtime_save_request(KlyRuntime *rt, uint32_t op, const char *slot, const char *meta);
/* The slots, newest first (then by name): writes up to cap, returns how
 * many there are. */
uint32_t kly_runtime_save_slots(KlyRuntime *rt, KlySaveSlot *out, uint32_t cap);
void kly_runtime_save_status(const KlyRuntime *rt, KlySaveStatus *out);
/* The save directory ("" when the runtime keeps no slots). */
const char *kly_runtime_save_dir(const KlyRuntime *rt);

KLY_EXTERN_C_END

#endif
