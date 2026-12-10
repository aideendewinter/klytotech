/* Klytotech — editor play mode in a separate process.
 *
 * Gameplay never runs in the editor process, so a crash in game code can't
 * take the editor down:
 *
 *  0. Preparing (KLY_PLAY_PREPARING): Play saves the project and world
 *     files, takes the snapshot, waits for asset cooks in flight and builds
 *     the project's game modules on a worker thread with exactly the build
 *     the runtime uses (zig cc, same flags, sources and include paths), so
 *     the child's own build is a cache hit. Progress shows in the viewport
 *     and the Play panel. A module that fails to build is reported (its
 *     compiler output goes to the console) and play starts without it, as
 *     the runtime does; a build or cook that takes longer than
 *     play_build_timeout_ms fails the start with a clear error
 *     (KLY_PLAY_FAILED, kly_editor_play_error).
 *  1. The snapshot goes into shared memory: the project and world files as
 *     they are in memory, every loaded zone's current content and every
 *     unsaved terrain tile (unsaved edits included), the engine include
 *     directory for module builds, and the editor state (active zone,
 *     camera, selection).
 *  2. The editor starts a child (`klyto-editor --play-child`, or the host's
 *     play_child_exe), which attaches to the shared memory, rebuilds the
 *     ECS from the snapshot and runs it with the project's game modules
 *     (built and hot-reloaded by the runtime itself). The child reports
 *     its startup stage; if it isn't running within play_start_timeout_ms
 *     the editor ends it and fails the start, naming the stage it was
 *     stuck in.
 *  3. The child renders into an image the editor shows in its viewport, and
 *     the editor forwards input to it. When both processes are on the same
 *     device with external memory (VK_KHR_external_memory_fd / _win32), the
 *     child renders straight into two textures it exports
 *     (kly_runtime_render_to_texture into kly_rhi_texture_create_exportable
 *     images), the editor takes their handles (pidfd_getfd / DuplicateHandle),
 *     imports them and copies each new frame on the GPU: no pixels pass
 *     through the CPU. Otherwise (or if importing fails, or with
 *     KlyEditorDesc.play_no_zero_copy) the image crosses as pixels in shared
 *     memory (a CPU readback in the child, an upload in the editor).
 *  4. Two ring buffers carry commands (pause, step, stop, input, field reads
 *     and writes by reflected field) and messages (log lines, profiler
 *     samples, field values, hot-reload reports). The Inspector shows the
 *     game's values of the selected entity (the live view below). Edits
 *     made in the scene while the game runs reach it: the fields of the
 *     selected entity's components that changed (undo, panels other than
 *     the Inspector; the viewport's gizmo and editing tools are
 *     unavailable while the game runs) and each world's environment node
 *     (the Environment panel), applied by the child between ticks as
 *     recorded debug edits (kly_runtime_debug_edit). They stay in the
 *     editor after Stop, like any edit.
 *  5. If the child dies, the editor shows its stack trace and last log lines
 *     and offers Restart; nothing in the editor changed. Stop ends the child,
 *     so there is nothing to restore. */
#ifndef KLY_EDITOR_PLAY_H
#define KLY_EDITOR_PLAY_H

#include "editor.h"

KLY_EXTERN_C_BEGIN

typedef enum KlyPlayState {
    KLY_PLAY_STOPPED,
    KLY_PLAY_PREPARING,     /* cooking assets, building game modules */
    KLY_PLAY_STARTING,      /* the child is starting */
    KLY_PLAY_RUNNING,
    KLY_PLAY_PAUSED,
    KLY_PLAY_CRASHED,
    KLY_PLAY_FAILED,        /* could not start: see kly_editor_play_error */
} KlyPlayState;
const char *kly_play_state_name(KlyPlayState s);

bool kly_editor_play_start(KlyEditor *ed);
/* Record / Replay (the Play panel's buttons). Record plays like
 * kly_editor_play_start and records the session (its input and a digest of
 * the game's state every tick, kly_runtime_record_start) to
 * <project>/.klyto/replays/last.krec, written when the session stops; the
 * recording that was there moves to replays/<n>.krec first (n one past
 * the highest, the newest 10 kept). When the child stops it reports how
 * the recording went ("Recorded N ticks: ...") in the replay status.
 * Replay plays that recording again from a new game with its input and
 * checks every tick against it (kly_runtime_replay_start with verify): the
 * status says "Replay verified: N ticks" or where it diverged first (the
 * tick, entity and component). Edits made since the recording count: a
 * replay is checked against the project as it is now. */
typedef enum KlyPlayRecordMode { KLY_PLAY_RECORD_NONE, KLY_PLAY_RECORD, KLY_PLAY_REPLAY } KlyPlayRecordMode;
bool kly_editor_play_record(KlyEditor *ed);
bool kly_editor_play_replay(KlyEditor *ed);
bool kly_editor_play_has_recording(const KlyEditor *ed);
/* "" when neither ran in this session. */
const char *kly_editor_play_replay_status(const KlyEditor *ed);
void kly_editor_play_stop(KlyEditor *ed);
void kly_editor_play_pause(KlyEditor *ed, bool paused);
void kly_editor_play_step(KlyEditor *ed);
KlyPlayState kly_editor_play_state(const KlyEditor *ed);
/* Simulation ticks the child reported so far. */
uint64_t kly_editor_play_ticks(const KlyEditor *ed);
/* The game process's id while it runs (0 otherwise): a native debugger
 * attaches to it (gdb -p, lldb -p, Visual Studio's Attach to Process). */
uint32_t kly_editor_play_process_id(const KlyEditor *ed);
/* Frames received from the child (pixels shown in the viewport). */
uint64_t kly_editor_play_frames(const KlyEditor *ed);
/* Of those, frames that came through shared textures (Vulkan external
 * memory, no CPU readback); 0 when the devices can't share them. */
uint64_t kly_editor_play_zero_copy_frames(const KlyEditor *ed);
/* After a crash: the reason, stack trace and the last log lines. */
const char *kly_editor_play_crash_report(const KlyEditor *ed);
/* Why the last start failed (KLY_PLAY_FAILED), "" otherwise. */
const char *kly_editor_play_error(const KlyEditor *ed);
/* What a starting session is doing ("Building game module game", ...). */
const char *kly_editor_play_progress(const KlyEditor *ed);
/* Game modules the child reported running / not running this session. */
uint32_t kly_editor_play_modules(const KlyEditor *ed, uint32_t *failed);
/* Debug: asks the child to crash (tests the crash path). */
void kly_editor_play_debug_crash(KlyEditor *ed);
/* Live inspector: requests a component of an entity (by GUID) from the
 * child; the reply arrives in a later frame as reflected KDL text
 * ("KlyTransform { pos 1.0 2.0 3.0; ... }"). The pseudo-component
 * "@terrain <world> <x> <z>" (guid 0) reads the game's terrain height at a
 * world position ("height 3.2500"), "@environment <world>" its environment
 * node for that world. */
void kly_editor_play_request_component(KlyEditor *ed, uint64_t guid, const char *component);
const char *kly_editor_play_component_text(const KlyEditor *ed, uint64_t guid, const char *component);
/* The snapshot's text Play would send now (project, world, link and loaded
 * zone files as the editor holds them, unsaved edits and game module
 * components included; KDL). False without a project. */
bool kly_editor_play_snapshot(KlyEditor *ed, KlyStrBuf *out);
/* Sets reflected fields in the child from KDL text of the component's
 * fields ("pos 1.0 2.0 3.0"); fields not mentioned are untouched. */
void kly_editor_play_write_fields(KlyEditor *ed, uint64_t guid, const char *component, const char *kdl_fields);
/* ---- the live view ----
 * While the game runs, the editor reads the selected entity's components
 * from the game every 250 ms ("@components", guid: the names of the
 * game's components on that entity, one a line, then each of them), and
 * the Inspector shows those values instead of the scene's: read-only while
 * running, editable while paused. An edit made while paused is a debug
 * edit (kly_runtime_debug_edit): the game applies it before the next tick
 * and a recording keeps it, so a replay makes it too. The scene is left
 * as it was. refresh_live asks again at the next update. */
void kly_editor_play_refresh_live(KlyEditor *ed);
/* Whether the Inspector shows the game's values (the default while the
 * game runs) or the scene's, which edit the scene and reach the game as
 * before (its Game / Scene switch). */
bool kly_editor_inspector_shows_game(const KlyEditor *ed);
void kly_editor_inspector_show_game(KlyEditor *ed, bool game);
/* Sets fields of a component in the paused game (kdl_node: "c { speed 2.0 }"
 * or "c speed=2.0"); false unless the game is paused. */
bool kly_editor_play_debug_edit(KlyEditor *ed, uint64_t guid, const char *component, const char *kdl_node);
/* The Play panel's Watch list: fields pinned by entity GUID, component and
 * field path ("speed", "pos", "a.b"), read with the live view. watch:
 * the entity's name when pinned and the value as text ("2.5", "1.0 2.0
 * 3.0"; "(waiting)" before the first answer). The list lasts the editor
 * session, Stop included. */
bool kly_editor_play_watch_add(KlyEditor *ed, uint64_t guid, const char *component, const char *field);
bool kly_editor_play_watch_remove(KlyEditor *ed, uint32_t i);
uint32_t kly_editor_play_watch_count(const KlyEditor *ed);
bool kly_editor_play_watch(const KlyEditor *ed, uint32_t i, const char **label, char *value, size_t cap);
bool kly_editor_play_watch_info(const KlyEditor *ed, uint32_t i, uint64_t *guid, const char **component,
                                const char **field);
/* Waits (pumping the session) until pred holds or timeout_ms passes; for
 * tests and automation. */
bool kly_editor_play_wait(KlyEditor *ed, bool (*pred)(const KlyEditor *ed), uint32_t timeout_ms);

KLY_EXTERN_C_END

#endif
