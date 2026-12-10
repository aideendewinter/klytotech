/* Klytotech — editor undo / redo.
 *
 * Undo works at the level the inspector edits: reflected field changes and
 * structural edits (create / delete entity, add / remove component), driven
 * entirely by the type registry, so any component type is undoable with no
 * per-type code.
 *
 *  - Field changes are stored as serial deltas (kly/serial.h): only the
 *    fields that differ between the before and after values, each direction
 *    written against the other as baseline. Undo reads the "before" delta
 *    onto the live component; fields nobody touched keep their value, so
 *    undoing one field never clobbers a concurrent change to another.
 *  - Entities are addressed by stable GUID (one is assigned on first edit),
 *    so commands survive the entity being deleted and restored by undo.
 *    Deleted entities are restored at their old handle (kly_entity_new_at),
 *    so entity references elsewhere stay valid.
 *  - Deleting an entity snapshots it and its ChildOf descendants: every
 *    component (by type name, reflected binary), tag and relationship pair.
 *  - Gestures: kly_undo_begin / kly_undo_end group commands into one entry
 *    (a drag, a paste); repeated changes to the same (entity, component)
 *    inside a group coalesce into a single delta.
 *  - Custom commands (tile edits, graph edits, extension commands) plug in
 *    with do/undo callbacks and join the same history.
 *
 * Applying a command never records new commands. */
#ifndef KLY_EDITOR_UNDO_H
#define KLY_EDITOR_UNDO_H

#include "ecs.h"

KLY_EXTERN_C_BEGIN

typedef struct KlyUndoStack KlyUndoStack;

KlyUndoStack *kly_undo_create(KlyEcs *ecs);
void kly_undo_destroy(KlyUndoStack *u);
void kly_undo_clear(KlyUndoStack *u);

/* Groups everything until the matching end into one entry. Nests. */
void kly_undo_begin(KlyUndoStack *u, const char *label);
void kly_undo_end(KlyUndoStack *u);

/* ---- reflected field changes ----
 * Capture the component before editing, edit it in place, then commit:
 * the delta of changed fields is recorded (nothing if nothing changed). */
bool kly_undo_capture(KlyUndoStack *u, KlyEntity e, KlyId component);
/* Same, with the before value given (widgets that changed the value in the
 * frame their gesture began: the caller kept a copy from before drawing). */
bool kly_undo_capture_value(KlyUndoStack *u, KlyEntity e, KlyId component, const void *before);
bool kly_undo_capturing(const KlyUndoStack *u, KlyEntity e, KlyId component);
bool kly_undo_commit(KlyUndoStack *u, KlyEntity e, KlyId component, const char *label);
/* One call: sets field `path` ("pos", "pos.x", "rot", "current") of the
 * component to *value (of the field's type) and records it. */
bool kly_undo_set_field(KlyUndoStack *u, KlyEntity e, KlyId component, const char *path, const void *value);

/* ---- structural edits ---- */
/* Creates an entity (GUID assigned) with the given ids (component values
 * default-initialised, pairs and tags added) and records it. */
KlyEntity kly_undo_create_entity(KlyUndoStack *u, const char *name, const KlyId *ids, uint32_t id_count);
/* Records the creation of an entity built by the caller just now. */
void kly_undo_record_created(KlyUndoStack *u, KlyEntity e);
bool kly_undo_delete_entity(KlyUndoStack *u, KlyEntity e);
/* value may be NULL (default-initialised). */
bool kly_undo_add_component(KlyUndoStack *u, KlyEntity e, KlyId component, const void *value);
bool kly_undo_remove_component(KlyUndoStack *u, KlyEntity e, KlyId component);

/* ---- custom commands ---- */
typedef struct KlyUndoCommandDesc {
    const char *label;
    /* Re-applies (redo) / reverts (undo) the change. The change was already
     * applied by the caller when the command is pushed. */
    void (*redo)(void *data);
    void (*undo)(void *data);
    void (*free)(void *data);
    void *data;               /* owned by the command (freed with `free`) */
    uint32_t owner;           /* extension id; 0 = editor */
} KlyUndoCommandDesc;
void kly_undo_push(KlyUndoStack *u, const KlyUndoCommandDesc *cmd);
/* Drops every command of an owner (an unloaded extension). */
void kly_undo_remove_owner(KlyUndoStack *u, uint32_t owner);

/* ---- history ---- */
bool kly_undo_undo(KlyUndoStack *u);
bool kly_undo_redo(KlyUndoStack *u);
bool kly_undo_can_undo(const KlyUndoStack *u);
bool kly_undo_can_redo(const KlyUndoStack *u);
const char *kly_undo_label(const KlyUndoStack *u);   /* next undo, NULL if none */
const char *kly_redo_label(const KlyUndoStack *u);
uint32_t kly_undo_depth(const KlyUndoStack *u);       /* undoable entries */
/* The whole history, oldest first: entries [0, depth) are applied (undo
 * takes back depth - 1 first), [depth, count) were undone (redo puts back
 * depth first). NULL label past the end. */
uint32_t kly_undo_count(const KlyUndoStack *u);
const char *kly_undo_entry_label(const KlyUndoStack *u, uint32_t i);
/* Incremented on every change, undo and redo (dirty tracking). */
uint64_t kly_undo_revision(const KlyUndoStack *u);
/* Entities touched by the last applied entry (undo, redo or record). */
uint32_t kly_undo_last_entities(const KlyUndoStack *u, const KlyEntity **out);

KLY_EXTERN_C_END

#endif
