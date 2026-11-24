/* Klytotech — editor play mode in a separate process.
 *
 * Gameplay never runs in the editor process, so a crash in game code can't
 * take the editor down:
 *
 *  1. Play writes a snapshot into shared memory: the project and world files
 *     as they are in memory, plus every loaded zone's current content
 *     (unsaved edits included) and the editor state (active zone, camera,
 *     selection).
 *  2. The editor starts a child (`klyto-editor --play-child`, or the host's
 *     play_child_exe), which attaches to the shared memory, rebuilds the
 *     ECS from the snapshot and runs it with the project's game modules.
 *  3. The child renders into an image the editor shows in its viewport, and
 *     the editor forwards input to it. The image crosses as pixels in shared
 *     memory (a CPU readback in the child, an upload in the editor): the
 *     RHI does not export Vulkan external memory yet, which is the zero-copy
 *     path this is meant to grow into (VK_KHR_external_memory_fd / _win32).
 *  4. Two ring buffers carry commands (pause, step, stop, input, field reads
 *     and writes by reflected field) and messages (log lines, profiler
 *     samples, field values, hot-reload reports).
 *  5. If the child dies, the editor shows its stack trace and last log lines
 *     and offers Restart; nothing in the editor changed. Stop ends the child,
 *     so there is nothing to restore. */
#ifndef KLY_EDITOR_PLAY_H
#define KLY_EDITOR_PLAY_H

#include "editor.h"

KLY_EXTERN_C_BEGIN

typedef enum KlyPlayState {
    KLY_PLAY_STOPPED,
    KLY_PLAY_STARTING,
    KLY_PLAY_RUNNING,
    KLY_PLAY_PAUSED,
    KLY_PLAY_CRASHED,
} KlyPlayState;
const char *kly_play_state_name(KlyPlayState s);

bool kly_editor_play_start(KlyEditor *ed);
void kly_editor_play_stop(KlyEditor *ed);
void kly_editor_play_pause(KlyEditor *ed, bool paused);
void kly_editor_play_step(KlyEditor *ed);
KlyPlayState kly_editor_play_state(const KlyEditor *ed);
/* Simulation ticks the child reported so far. */
uint64_t kly_editor_play_ticks(const KlyEditor *ed);
/* Frames received from the child (pixels shown in the viewport). */
uint64_t kly_editor_play_frames(const KlyEditor *ed);
/* After a crash: the reason, stack trace and the last log lines. */
const char *kly_editor_play_crash_report(const KlyEditor *ed);
/* Debug: asks the child to crash (tests the crash path). */
void kly_editor_play_debug_crash(KlyEditor *ed);
/* Live inspector: requests a component of an entity (by GUID) from the
 * child; the reply arrives in a later frame as reflected KDL text
 * ("KlyTransform { pos 1.0 2.0 3.0; ... }"). */
void kly_editor_play_request_component(KlyEditor *ed, uint64_t guid, const char *component);
const char *kly_editor_play_component_text(const KlyEditor *ed, uint64_t guid, const char *component);
/* Sets reflected fields in the child from KDL text of the component's
 * fields ("pos 1.0 2.0 3.0"); fields not mentioned are untouched. */
void kly_editor_play_write_fields(KlyEditor *ed, uint64_t guid, const char *component, const char *kdl_fields);
/* Waits (pumping the session) until pred holds or timeout_ms passes; for
 * tests and automation. */
bool kly_editor_play_wait(KlyEditor *ed, bool (*pred)(const KlyEditor *ed), uint32_t timeout_ms);

KLY_EXTERN_C_END

#endif
