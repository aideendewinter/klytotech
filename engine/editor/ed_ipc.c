/* Klytotech editor — play-mode IPC (POSIX and Win32). See ed_ipc.h. */
#include "ed_ipc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#if defined(__GLIBC__) || defined(__APPLE__)
#include <execinfo.h>
#define ED_HAVE_BACKTRACE 1
#endif
extern char **environ;
#endif

/* ---- rings ---- */

static void ring_write(EdRing *r, uint32_t pos, const void *src, uint32_t n) {
    const uint8_t *s = src;
    for (uint32_t i = 0; i < n; i++) r->data[(pos + i) % ED_RING_SIZE] = s[i];
}
static void ring_read(EdRing *r, uint32_t pos, void *dst, uint32_t n) {
    uint8_t *d = dst;
    for (uint32_t i = 0; i < n; i++) d[i] = r->data[(pos + i) % ED_RING_SIZE];
}

bool ed_ring_send(EdRing *r, uint16_t type, const void *payload, uint32_t size) {
    uint32_t head = atomic_load_explicit(&r->head, memory_order_relaxed);
    uint32_t tail = atomic_load_explicit(&r->tail, memory_order_acquire);
    uint32_t used = head - tail;
    if (size > ED_RING_SIZE - (uint32_t)sizeof(EdMsgHeader)) return false; /* never fits (and need can't wrap) */
    uint32_t need = (uint32_t)sizeof(EdMsgHeader) + size;
    if (used > ED_RING_SIZE || need > ED_RING_SIZE - used) return false;
    EdMsgHeader h = { type, 0, size };
    ring_write(r, head, &h, sizeof h);
    if (size) ring_write(r, head + (uint32_t)sizeof h, payload, size);
    atomic_store_explicit(&r->head, head + need, memory_order_release);
    return true;
}

bool ed_ring_recv(EdRing *r, EdMsgHeader *hdr, void *buf, uint32_t cap) {
    for (;;) {
        uint32_t tail = atomic_load_explicit(&r->tail, memory_order_relaxed);
        uint32_t head = atomic_load_explicit(&r->head, memory_order_acquire);
        if (head == tail) return false;
        /* The other side is a separate process that may have crashed with
         * a wild write into this block: a header that claims more than the
         * ring holds would move tail past head and turn every later call
         * into garbage messages. Drop what's there instead. */
        uint32_t avail = head - tail;
        if (avail > ED_RING_SIZE || avail < (uint32_t)sizeof *hdr) {
            atomic_store_explicit(&r->tail, head, memory_order_release);
            return false;
        }
        ring_read(r, tail, hdr, sizeof *hdr);
        if (hdr->size > avail - (uint32_t)sizeof *hdr) {
            atomic_store_explicit(&r->tail, head, memory_order_release);
            return false;
        }
        bool fits = hdr->size <= cap;
        if (fits && hdr->size) ring_read(r, tail + (uint32_t)sizeof *hdr, buf, hdr->size);
        atomic_store_explicit(&r->tail, tail + (uint32_t)sizeof *hdr + hdr->size, memory_order_release);
        if (fits) return true;
    }
}

bool ed_msg_value_parse(const void *buf, uint32_t size, uint64_t *guid, const char **comp, const char **text) {
    const char *b = buf;
    if (size < 8 + 2) return false;
    const char *c = b + 8, *end = b + size;
    const char *c_end = memchr(c, 0, (size_t)(end - c));
    if (!c_end || c_end == c) return false;
    const char *t = c_end + 1;
    if (t >= end || !memchr(t, 0, (size_t)(end - t))) return false;
    memcpy(guid, b, 8);
    *comp = c;
    *text = t;
    return true;
}

size_t ed_play_shared_size(size_t snapshot_bytes, size_t blob_bytes) {
    size_t s = KLY_ALIGN_UP(sizeof(EdPlayShared), (size_t)64) + KLY_ALIGN_UP(snapshot_bytes, (size_t)64) +
               KLY_ALIGN_UP(blob_bytes, (size_t)64);
    return s + (size_t)2 * ED_PLAY_MAX_W * ED_PLAY_MAX_H * 4;
}

const char *ed_child_stage_name(uint32_t stage) {
    static const char *n[] = { "starting the process", "attaching to the editor",
                               "creating the runtime (GPU, renderer, game modules)", "loading the zones",
                               "running" };
    return stage < sizeof n / sizeof n[0] ? n[stage] : "?";
}

/* ---- shared memory ---- */

struct EdShm {
    void *ptr;
    size_t size;
    bool owner;
    char name[128];
#if defined(_WIN32)
    HANDLE map;
#endif
};

#if defined(_WIN32)
EdShm *ed_shm_create(const char *name, size_t size) {
    HANDLE m = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, (DWORD)((uint64_t)size >> 32),
                                  (DWORD)(size & 0xffffffffu), name);
    if (!m) return NULL;
    void *p = MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, size);
    if (!p) {
        CloseHandle(m);
        return NULL;
    }
    EdShm *s = KLY_NEW(EdShm);
    *s = (EdShm){ .ptr = p, .size = size, .owner = true, .map = m };
    snprintf(s->name, sizeof s->name, "%s", name);
    memset(p, 0, size);
    return s;
}

EdShm *ed_shm_open(const char *name) {
    HANDLE m = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, name);
    if (!m) return NULL;
    void *p = MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    if (!p) {
        CloseHandle(m);
        return NULL;
    }
    MEMORY_BASIC_INFORMATION mi;
    VirtualQuery(p, &mi, sizeof mi);
    EdShm *s = KLY_NEW(EdShm);
    *s = (EdShm){ .ptr = p, .size = mi.RegionSize, .owner = false, .map = m };
    snprintf(s->name, sizeof s->name, "%s", name);
    return s;
}

void ed_shm_close(EdShm *s) {
    if (!s) return;
    UnmapViewOfFile(s->ptr);
    CloseHandle(s->map);
    kly_free(s);
}
#else
EdShm *ed_shm_create(const char *name, size_t size) {
    shm_unlink(name);
    int fd = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd < 0) return NULL;
    if (ftruncate(fd, (off_t)size) != 0) {
        close(fd);
        shm_unlink(name);
        return NULL;
    }
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) {
        shm_unlink(name);
        return NULL;
    }
    EdShm *s = KLY_NEW(EdShm);
    *s = (EdShm){ .ptr = p, .size = size, .owner = true };
    snprintf(s->name, sizeof s->name, "%s", name);
    return s;
}

EdShm *ed_shm_open(const char *name) {
    int fd = shm_open(name, O_RDWR, 0600);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0) {
        close(fd);
        return NULL;
    }
    void *p = mmap(NULL, (size_t)st.st_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return NULL;
    EdShm *s = KLY_NEW(EdShm);
    *s = (EdShm){ .ptr = p, .size = (size_t)st.st_size, .owner = false };
    snprintf(s->name, sizeof s->name, "%s", name);
    return s;
}

void ed_shm_close(EdShm *s) {
    if (!s) return;
    munmap(s->ptr, s->size);
    if (s->owner) shm_unlink(s->name);
    kly_free(s);
}
#endif

void *ed_shm_ptr(EdShm *s) { return s->ptr; }
size_t ed_shm_size(const EdShm *s) { return s->size; }

/* ---- processes ---- */

struct EdProc {
#if defined(_WIN32)
    PROCESS_INFORMATION pi;
#else
    pid_t pid;
#endif
    bool done;
    int code;
};

#if defined(_WIN32)
EdProc *ed_proc_spawn(const char *exe, const char *const *argv, const char *env_name, const char *env_value) {
    KlyStrBuf cmd = { 0 };
    for (uint32_t i = 0; argv[i]; i++) kly_sb_appendf(&cmd, "%s\"%s\"", i ? " " : "", argv[i]);
    if (env_name) SetEnvironmentVariableA(env_name, env_value);
    STARTUPINFOA si = { .cb = sizeof si };
    PROCESS_INFORMATION pi;
    BOOL ok = CreateProcessA(exe, cmd.data, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi);
    if (env_name) SetEnvironmentVariableA(env_name, NULL);
    kly_sb_free(&cmd);
    if (!ok) return NULL;
    EdProc *p = KLY_NEW(EdProc);
    p->pi = pi;
    return p;
}

bool ed_proc_wait(EdProc *p, uint32_t timeout_ms, int *exit_code) {
    if (!p->done) {
        if (WaitForSingleObject(p->pi.hProcess, timeout_ms) != WAIT_OBJECT_0) return false;
        DWORD c = 0;
        GetExitCodeProcess(p->pi.hProcess, &c);
        p->code = (int)c;
        p->done = true;
    }
    if (exit_code) *exit_code = p->code;
    return true;
}

bool ed_proc_poll(EdProc *p, int *exit_code) { return ed_proc_wait(p, 0, exit_code); }

bool ed_proc_take_handle(EdProc *p, int64_t child_handle, int64_t *out) {
    HANDLE dup = NULL;
    if (!p || p->done ||
        !DuplicateHandle(p->pi.hProcess, (HANDLE)(intptr_t)child_handle, GetCurrentProcess(), &dup, 0, FALSE, DUPLICATE_SAME_ACCESS))
        return false;
    *out = (int64_t)(intptr_t)dup;
    return true;
}

void ed_proc_kill(EdProc *p) {
    if (!p->done) TerminateProcess(p->pi.hProcess, 9);
}

void ed_proc_free(EdProc *p) {
    if (!p) return;
    CloseHandle(p->pi.hProcess);
    CloseHandle(p->pi.hThread);
    kly_free(p);
}

bool ed_self_exe(char *buf, size_t cap) {
    DWORD n = GetModuleFileNameA(NULL, buf, (DWORD)cap);
    return n > 0 && n < cap;
}
uint32_t ed_self_pid(void) { return (uint32_t)GetCurrentProcessId(); }
#else
EdProc *ed_proc_spawn(const char *exe, const char *const *argv, const char *env_name, const char *env_value) {
    /* environ plus one variable */
    size_t n = 0;
    while (environ[n]) n++;
    char **envp = kly_alloc(sizeof(char *) * (n + 2));
    size_t k = 0;
    size_t nl = env_name ? strlen(env_name) : 0;
    for (size_t i = 0; i < n; i++)
        if (!env_name || strncmp(environ[i], env_name, nl) != 0 || environ[i][nl] != '=') envp[k++] = environ[i];
    char *extra = NULL;
    if (env_name) {
        size_t len = nl + strlen(env_value) + 2;
        extra = kly_alloc(len);
        snprintf(extra, len, "%s=%s", env_name, env_value);
        envp[k++] = extra;
    }
    envp[k] = NULL;
    pid_t pid;
    int rc = posix_spawn(&pid, exe, NULL, NULL, (char *const *)argv, envp);
    kly_free(extra);
    kly_free(envp);
    if (rc != 0) return NULL;
    EdProc *p = KLY_NEW(EdProc);
    p->pid = pid;
    return p;
}

static bool reap(EdProc *p, int flags) {
    if (p->done) return true;
    int st = 0;
    pid_t r = waitpid(p->pid, &st, flags);
    if (r != p->pid) return false;
    p->code = WIFEXITED(st) ? WEXITSTATUS(st) : WIFSIGNALED(st) ? -WTERMSIG(st) : -1;
    p->done = true;
    return true;
}

bool ed_proc_take_handle(EdProc *p, int64_t child_handle, int64_t *out) {
#if defined(__linux__)
#ifndef SYS_pidfd_open
#define SYS_pidfd_open 434
#endif
#ifndef SYS_pidfd_getfd
#define SYS_pidfd_getfd 438
#endif
    if (!p || p->done) return false;
    long pidfd = syscall(SYS_pidfd_open, (long)p->pid, 0L);
    if (pidfd < 0) return false;
    /* a parent may take its child's descriptors (ptrace access mode) */
    long fd = syscall(SYS_pidfd_getfd, pidfd, (long)child_handle, 0L);
    close((int)pidfd);
    if (fd < 0) return false;
    *out = fd;
    return true;
#else
    (void)p, (void)child_handle, (void)out;
    return false;
#endif
}

bool ed_proc_poll(EdProc *p, int *exit_code) {
    bool d = reap(p, WNOHANG);
    if (d && exit_code) *exit_code = p->code;
    return d;
}

bool ed_proc_wait(EdProc *p, uint32_t timeout_ms, int *exit_code) {
    for (uint32_t waited = 0;; waited += 5) {
        if (ed_proc_poll(p, exit_code)) return true;
        if (waited >= timeout_ms) return false;
        struct timespec ts = { 0, 5 * 1000000L };
        nanosleep(&ts, NULL);
    }
}

void ed_proc_kill(EdProc *p) {
    if (!p->done) kill(p->pid, SIGKILL);
}

void ed_proc_free(EdProc *p) {
    if (!p) return;
    if (!p->done) {
        ed_proc_kill(p);
        reap(p, 0);
    }
    kly_free(p);
}

bool ed_self_exe(char *buf, size_t cap) {
    ssize_t n = readlink("/proc/self/exe", buf, cap - 1);
    if (n <= 0) return false;
    buf[n] = 0;
    return true;
}
uint32_t ed_self_pid(void) { return (uint32_t)getpid(); }
#endif

/* ---- crash capture ---- */

static char *g_crash;
static size_t g_crash_cap;
static _Atomic uint32_t *g_crash_state;

static void crash_append(const char *s) {
    size_t n = strlen(g_crash);
    size_t k = strlen(s);
    if (n + k + 1 > g_crash_cap) k = g_crash_cap - n - 1;
    memcpy(g_crash + n, s, k);
    g_crash[n + k] = 0;
}

#if defined(_WIN32)
static LONG WINAPI on_exception(EXCEPTION_POINTERS *ep) {
    char line[128];
    snprintf(line, sizeof line, "Unhandled exception 0x%08lx at %p\n", (unsigned long)ep->ExceptionRecord->ExceptionCode,
             ep->ExceptionRecord->ExceptionAddress);
    crash_append(line);
    void *frames[48];
    USHORT n = CaptureStackBackTrace(0, 48, frames, NULL);
    HMODULE base = GetModuleHandleA(NULL);
    for (USHORT i = 0; i < n; i++) {
        snprintf(line, sizeof line, "  #%u %p (exe+0x%llx)\n", (unsigned)i, frames[i],
                 (unsigned long long)((uintptr_t)frames[i] - (uintptr_t)base));
        crash_append(line);
    }
    atomic_store(g_crash_state, ED_CHILD_CRASHED);
    TerminateProcess(GetCurrentProcess(), 3);
    return EXCEPTION_EXECUTE_HANDLER;
}

void ed_crash_handlers_install(char *crash, size_t cap, _Atomic uint32_t *state) {
    g_crash = crash;
    g_crash_cap = cap;
    g_crash_state = state;
    crash[0] = 0;
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    SetUnhandledExceptionFilter(on_exception);
}
#else
static void on_signal(int sig, siginfo_t *info, void *uc) {
    (void)uc;
    char line[160];
    snprintf(line, sizeof line, "Fatal signal %d (%s) at address %p\n", sig,
             sig == SIGSEGV ? "SIGSEGV" : sig == SIGBUS ? "SIGBUS" : sig == SIGFPE ? "SIGFPE"
             : sig == SIGILL ? "SIGILL" : sig == SIGABRT ? "SIGABRT" : "signal",
             info ? info->si_addr : NULL);
    crash_append(line);
#ifdef ED_HAVE_BACKTRACE
    void *frames[48];
    int n = backtrace(frames, 48);
    char **syms = backtrace_symbols(frames, n);
    for (int i = 0; i < n; i++) {
        snprintf(line, sizeof line, "  #%d %s\n", i, syms ? syms[i] : "?");
        crash_append(line);
    }
#else
    crash_append("  (no stack trace on this platform)\n");
#endif
    atomic_store(g_crash_state, ED_CHILD_CRASHED);
    _exit(3);
}

void ed_crash_handlers_install(char *crash, size_t cap, _Atomic uint32_t *state) {
    g_crash = crash;
    g_crash_cap = cap;
    g_crash_state = state;
    crash[0] = 0;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_signal;
    sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
    sigemptyset(&sa.sa_mask);
    int sigs[] = { SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT, SIGTRAP };
    for (size_t i = 0; i < sizeof sigs / sizeof sigs[0]; i++) sigaction(sigs[i], &sa, NULL);
}
#endif
