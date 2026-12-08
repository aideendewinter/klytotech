/* Klytotech editor — play-mode IPC: shared memory, rings, child processes,
 * crash capture. Plain C over POSIX / Win32, no engine dependencies beyond
 * kly/base.h, so the child side stays small. */
#ifndef KLY_ED_IPC_H
#define KLY_ED_IPC_H

#include "kly/base.h"
#include "kly/mem.h"

#include <stdatomic.h>

/* ---- shared memory ---- */

typedef struct EdShm EdShm;
EdShm *ed_shm_create(const char *name, size_t size);
EdShm *ed_shm_open(const char *name);
void *ed_shm_ptr(EdShm *s);
size_t ed_shm_size(const EdShm *s);
void ed_shm_close(EdShm *s);   /* unlinks it when this side created it */

/* ---- single-producer / single-consumer byte ring in shared memory ---- */

#define ED_RING_SIZE (256u * 1024u)
typedef struct EdRing {
    _Atomic uint32_t head;   /* written by the producer */
    _Atomic uint32_t tail;   /* written by the consumer */
    uint8_t data[ED_RING_SIZE];
} EdRing;

typedef struct EdMsgHeader {
    uint16_t type;
    uint16_t flags;
    uint32_t size;           /* payload bytes */
} EdMsgHeader;

/* False when the ring is full (the message is dropped). */
bool ed_ring_send(EdRing *r, uint16_t type, const void *payload, uint32_t size);
/* Copies the next message into buf (cap bytes); false when empty. Messages
 * larger than cap are skipped. */
bool ed_ring_recv(EdRing *r, EdMsgHeader *hdr, void *buf, uint32_t cap);

/* ---- the shared block ---- */

#define ED_PLAY_MAGIC 0x6b6c7970u /* "klyp" */
#define ED_PLAY_VERSION 4u /* 3: zero-copy frames, 4: live edits */
#define ED_PLAY_MAX_W 1920u
#define ED_PLAY_MAX_H 1200u
#define ED_CRASH_TEXT 8192u

typedef enum EdChildState {
    ED_CHILD_STARTING,
    ED_CHILD_RUNNING,
    ED_CHILD_PAUSED,
    ED_CHILD_EXITED,
    ED_CHILD_CRASHED,
} EdChildState;

/* How far a starting child got (named in start timeout errors). */
typedef enum EdChildStage {
    ED_STAGE_SPAWNED,        /* process started, not attached yet */
    ED_STAGE_ATTACHED,       /* reading the snapshot */
    ED_STAGE_RUNTIME,        /* creating the runtime: GPU, renderer, game modules */
    ED_STAGE_WORLD,          /* installing the snapshot, starting the game */
    ED_STAGE_RUNNING,        /* ticking */
} EdChildStage;
const char *ed_child_stage_name(uint32_t stage);

typedef struct EdPlayShared {
    uint32_t magic, version;
    _Atomic uint32_t state;          /* EdChildState, written by the child */
    _Atomic uint64_t ticks;
    _Atomic uint64_t heartbeat;      /* child loop iterations */
    _Atomic uint32_t editor_alive;
    _Atomic uint32_t stage;          /* EdChildStage, written by the child */
    /* the frame the editor wants and the frames the child produced */
    _Atomic uint32_t want_w, want_h;
    _Atomic uint64_t frame_seq;      /* incremented after a frame is complete */
    _Atomic uint32_t frame_front;    /* which buffer holds the latest frame */
    uint32_t frame_w[2], frame_h[2];
    EdRing to_child, to_editor;
    char crash[ED_CRASH_TEXT];
    uint64_t snapshot_offset, snapshot_size;
    uint64_t blob_offset, blob_size; /* binary snapshot data (terrain tiles) */
    uint64_t frames_offset;          /* two RGBA8 buffers of MAX_W * MAX_H */
    /* Zero-copy frames: the child renders into two textures exported with
     * Vulkan external memory (kly_rhi_texture_create_exportable) that the
     * editor imports, instead of reading pixels back. The editor offers it
     * (ext_editor, with its device and driver UUIDs, which the child's must
     * match); the child publishes each buffer's handle (a file descriptor
     * or HANDLE of the child, taken with pidfd_getfd / DuplicateHandle) and
     * marks frames from them (frame_ext). The editor sets ext_reading to
     * the buffer + 1 it is copying (the child never renders into that one)
     * and ext_failed if importing fails, which sends the child back to
     * pixels in shared memory. */
    _Atomic uint32_t ext_editor;
    uint8_t ext_device_uuid[16], ext_driver_uuid[16];
    _Atomic uint32_t ext_failed;
    _Atomic uint32_t ext_reading;
    _Atomic uint32_t frame_ext;      /* the latest frame is in ext[frame_front] */
    uint32_t child_pid;
    struct {
        int64_t handle;              /* in the child's process */
        uint64_t size;
        uint32_t memory_type, width, height;
        _Atomic uint32_t generation; /* bumped when the buffer is recreated */
    } ext[2];
} EdPlayShared;

size_t ed_play_shared_size(size_t snapshot_bytes, size_t blob_bytes);
/* How both sides describe a zero-copy frame buffer (they must agree). */
#define ED_PLAY_EXT_FORMAT KLY_FORMAT_RGBA8_UNORM
#define ED_PLAY_EXT_USAGE (KLY_TEXTURE_SAMPLED | KLY_TEXTURE_COLOR_TARGET | KLY_TEXTURE_TRANSFER_DST | KLY_TEXTURE_TRANSFER_SRC)
static inline uint8_t *ed_play_frame(EdPlayShared *s, uint32_t i) {
    return (uint8_t *)s + s->frames_offset + (size_t)i * ED_PLAY_MAX_W * ED_PLAY_MAX_H * 4;
}

/* Messages. Editor -> child: */
enum {
    ED_MSG_PAUSE = 1,
    ED_MSG_RESUME,
    ED_MSG_STEP,
    ED_MSG_STOP,
    ED_MSG_INPUT,        /* KlyEvent */
    ED_MSG_READ,         /* u64 guid, component name (NUL) */
    ED_MSG_WRITE,        /* u64 guid, component name (NUL), KDL fields (NUL) */
    ED_MSG_CRASH,        /* debug: crash on purpose */
    ED_MSG_WRITE_NODE,   /* u64 guid, component name (NUL), KDL node of the fields to set (NUL): a live Inspector edit */
    ED_MSG_ENVIRONMENT,  /* world key (NUL), KDL `environment` node (NUL; "" = the defaults): a live Environment edit */
    ED_MSG_ADD_COMPONENT,    /* u64 guid, component name (NUL), KDL node of its fields (NUL; "" for a tag): added in the editor */
    ED_MSG_REMOVE_COMPONENT, /* u64 guid, component name (NUL): removed in the editor */
    ED_MSG_WATER,        /* world key (NUL), KDL `wind` and `ocean` nodes (NUL; either may be missing): a live water edit */
    /* child -> editor */
    ED_MSG_LOG = 64,     /* u8 level, text */
    ED_MSG_PROFILE,      /* EdProfileSample */
    ED_MSG_VALUE,        /* u64 guid, component name (NUL), KDL text (NUL) */
    ED_MSG_RELOAD,       /* text: hot-reload report */
    ED_MSG_READY,
    ED_MSG_SHADER_DIAGS, /* u64 graph, u32 count, count KlyGraphDiag: a background compile's Slang errors */
    ED_MSG_REPLAY,       /* text: the recording or replay's state ("recording", "verified 600 ticks", "diverged ...") */
};

/* Splits an ED_MSG_VALUE payload. The child is another process that may be
 * broken: false unless the guid, the component name and the text are all
 * there, each string NUL-terminated inside `size` bytes. */
bool ed_msg_value_parse(const void *buf, uint32_t size, uint64_t *guid, const char **comp, const char **text);

typedef struct EdProfileSample {
    uint64_t tick;
    float tick_ms, frame_ms;
    uint32_t entities;
    uint32_t systems;
} EdProfileSample;

/* ---- processes ---- */

typedef struct EdProc EdProc;
/* Starts exe with argv (argv[0] included, NULL-terminated) and one extra
 * environment variable. */
EdProc *ed_proc_spawn(const char *exe, const char *const *argv, const char *env_name, const char *env_value);
/* A duplicate, in this process, of a handle the child owns (a file
 * descriptor through pidfd_getfd on Linux, DuplicateHandle on Windows):
 * external-memory frames. False when the system doesn't allow it. */
bool ed_proc_take_handle(EdProc *p, int64_t child_handle, int64_t *out);
/* Non-blocking: true once the process ended (exit code, or -signal). */
bool ed_proc_poll(EdProc *p, int *exit_code);
/* Waits up to timeout_ms; true if it ended. */
bool ed_proc_wait(EdProc *p, uint32_t timeout_ms, int *exit_code);
void ed_proc_kill(EdProc *p);
/* The process's id (to attach a native debugger); 0 once it ended. */
uint32_t ed_proc_id(const EdProc *p);
void ed_proc_free(EdProc *p);
/* This process's executable path. */
bool ed_self_exe(char *buf, size_t cap);
uint32_t ed_self_pid(void);

/* Installs fatal-signal / unhandled-exception handlers that write the
 * reason and a stack trace into `crash` (cap bytes), set *state to
 * ED_CHILD_CRASHED and end the process. */
void ed_crash_handlers_install(char *crash, size_t cap, _Atomic uint32_t *state);

#endif
