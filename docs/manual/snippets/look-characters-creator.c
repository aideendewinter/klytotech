/* Embedding the in-game character creator (kly/char_creator.h) in a game's
 * own executable (docs/manual/look/characters.md). The creator is engine
 * code: game modules link no engine symbols, so it is opened by the host
 * program that links the engine and owns the KlyRuntime (created with
 * KlyRuntimeDesc.ui = true so the runtime drives kgui). */
#include "kly/char_creator.h"
#include "kly/runtime.h"

typedef struct CreatorScreen {
    KlyCharCreator *cc;
    KlyEntity preview, camera;
} CreatorScreen;

// [events]
/* The runtime calls this for every UI event it doesn't use itself. */
static void creator_events(void *user, const KlyGuiEvent *ev) {
    CreatorScreen *s = user;
    if (s->cc) kly_char_creator_event(s->cc, ev);
}
// [/events]

// [open]
/* A preview entity next to `anchor` (in its zone), a camera the creator aims,
 * and the creator screen over the runtime's game UI. */
static bool creator_open(KlyRuntime *rt, CreatorScreen *s, KlyEntity anchor, const KlyCharacter *look) {
    KlyEcs *ecs = kly_runtime_ecs(rt);
    KlyEntity zone = kly_target(ecs, anchor, KLY_ID(InZone), 0);
    KlyVec3 at = kly_get(ecs, anchor, KlyTransform)->pos;

    s->preview = kly_entity_new(ecs);
    kly_add_id(ecs, s->preview, kly_pair(KLY_ID(InZone), zone));
    kly_set(ecs, s->preview, KlyTransform, { kly_v3(at.x, at.y, at.z - 3.0f), kly_quat_identity(), { 1, 1, 1 } });

    s->camera = kly_entity_new(ecs);
    kly_add_id(ecs, s->camera, kly_pair(KLY_ID(InZone), zone));
    kly_set(ecs, s->camera, KlyTransform, { kly_v3(at.x, at.y + 1.2f, at.z), kly_quat_identity(), { 1, 1, 1 } });
    kly_entity_set_name(ecs, s->camera, "creator_cam");
    kly_set(ecs, s->camera, KlyCamera, { .fov_deg = 50.0f, .near_m = 0.05f, .far_m = 500.0f });
    kly_runtime_view_follow_camera(rt, 0, "creator_cam");

    KlyCharGates gates;
    kly_runtime_char_gates(rt, &gates); /* project.kproj `content` + the player's content.nudity */
    static const KlyCharPresetDir presets[] = { { "assets/characters", "Game", false } };
    s->cc = kly_char_creator_open(&(KlyCharCreatorDesc){
        .gui = kly_runtime_gui(rt), .initial = look, .gates = gates,
        .preview_ecs = ecs, .preview_entity = s->preview, .camera_entity = s->camera,
        .anim = kly_runtime_anim(rt), .fov_y_deg = 50.0f,
        .preset_dirs = presets, .preset_dir_count = 1, .preset_dir = "saved_looks" });
    if (!s->cc) return false;
    kly_runtime_ui_set_event_handler(rt, creator_events, s);
    return true;
}
// [/open]

// [frame]
/* Once per frame after kly_runtime_frame: true while the screen is open.
 * On "Done" the result is copied into `player`'s KlyCharacter. */
static bool creator_frame(KlyRuntime *rt, CreatorScreen *s, KlyEntity player, float dt) {
    if (!s->cc) return false;
    KlyCharCreatorState st = kly_char_creator_update(s->cc, dt);
    if (st == KLY_CHAR_CREATOR_EDITING) return true;
    KlyEcs *ecs = kly_runtime_ecs(rt);
    if (st == KLY_CHAR_CREATOR_ACCEPTED) {
        KlyCharacter *dst = kly_ensure(ecs, player, KlyCharacter);
        kly_char_copy(dst, kly_char_creator_character(s->cc));
    }
    kly_runtime_ui_set_event_handler(rt, NULL, NULL);
    kly_char_creator_close(s->cc);
    s->cc = NULL;
    kly_entity_delete(ecs, s->preview);
    kly_entity_delete(ecs, s->camera);
    return false;
}
// [/frame]

/* Keeps the file a complete translation unit with no unused statics. */
bool creator_example(KlyRuntime *rt, KlyEntity player, float dt);
bool creator_example(KlyRuntime *rt, KlyEntity player, float dt) {
    static CreatorScreen s;
    if (!s.cc && !creator_open(rt, &s, player, NULL)) return false;
    return creator_frame(rt, &s, player, dt);
}
