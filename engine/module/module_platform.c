/* Klytotech modules — platform layer: dynamic libraries and child processes. */
#include "module_internal.h"

#include <stdlib.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#include <errno.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

struct KlyDynLib {
    void *handle;
};

const char *kly_module_lib_extension(void) {
#if defined(_WIN32)
    return ".dll";
#elif defined(__APPLE__)
    return ".dylib";
#else
    return ".so";
#endif
}

KlyDynLib *kly_module_lib_open(const char *path, KlyStrBuf *err) {
#if defined(_WIN32)
    HMODULE h = LoadLibraryA(path);
    if (!h) {
        if (err) kly_sb_appendf(err, "LoadLibrary(%s) failed: error %lu", path, (unsigned long)GetLastError());
        return NULL;
    }
    KlyDynLib *lib = KLY_NEW(KlyDynLib);
    lib->handle = (void *)h;
    return lib;
#else
    /* RTLD_NOW: an unresolved symbol fails here, not in the middle of a frame.
     * RTLD_LOCAL: two generations of a module never resolve against each other. */
    void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        const char *e = dlerror();
        if (err) kly_sb_appendf(err, "dlopen failed: %s", e ? e : path);
        return NULL;
    }
    KlyDynLib *lib = KLY_NEW(KlyDynLib);
    lib->handle = h;
    return lib;
#endif
}

void *kly_module_lib_symbol(KlyDynLib *lib, const char *name) {
    if (!lib) return NULL;
#if defined(_WIN32)
    return (void *)GetProcAddress((HMODULE)lib->handle, name);
#else
    return dlsym(lib->handle, name);
#endif
}

void kly_module_lib_close(KlyDynLib *lib) {
    if (!lib) return;
#if defined(_WIN32)
    FreeLibrary((HMODULE)lib->handle);
#else
    dlclose(lib->handle);
#endif
    kly_free(lib);
}

/* ---- child processes ---- */

#if defined(_WIN32)
/* Quotes one argument for CommandLineToArgvW-style parsing. */
static void win_quote_arg(KlyStrBuf *sb, const char *a) {
    bool needs = !*a || strpbrk(a, " \t\"") != NULL;
    if (!needs) {
        kly_sb_append_c(sb, a);
        return;
    }
    kly_sb_append_char(sb, '"');
    for (const char *p = a;; ++p) {
        size_t slashes = 0;
        while (*p == '\\') { ++p; ++slashes; }
        if (!*p) {
            for (size_t i = 0; i < slashes * 2; ++i) kly_sb_append_char(sb, '\\');
            break;
        }
        if (*p == '"') {
            for (size_t i = 0; i < slashes * 2 + 1; ++i) kly_sb_append_char(sb, '\\');
        } else {
            for (size_t i = 0; i < slashes; ++i) kly_sb_append_char(sb, '\\');
        }
        kly_sb_append_char(sb, *p);
    }
    kly_sb_append_char(sb, '"');
}

bool kly_module_run_process(const char *const *argv, KlyStrBuf *output, int *exit_code) {
    KlyStrBuf cmd = { 0 };
    for (uint32_t i = 0; argv[i]; ++i) {
        if (i) kly_sb_append_char(&cmd, ' ');
        win_quote_arg(&cmd, argv[i]);
    }
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, 0)) {
        kly_sb_free(&cmd);
        return false;
    }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOA si = { 0 };
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi = { 0 };
    BOOL started = CreateProcessA(NULL, cmd.data, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(wr);
    kly_sb_free(&cmd);
    if (!started) {
        CloseHandle(rd);
        return false;
    }
    char buf[4096];
    DWORD n;
    while (ReadFile(rd, buf, sizeof buf, &n, NULL) && n > 0)
        if (output) kly_sb_append(output, (KlyStr){ buf, n });
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    if (exit_code) *exit_code = (int)code;
    return true;
}
#else
bool kly_module_run_process(const char *const *argv, KlyStrBuf *output, int *exit_code) {
    int fds[2];
    if (pipe(fds) != 0) return false;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addclose(&fa, fds[0]);
    posix_spawn_file_actions_adddup2(&fa, fds[1], STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&fa, fds[1], STDERR_FILENO);
    posix_spawn_file_actions_addclose(&fa, fds[1]);
    pid_t pid;
    int rc = posix_spawnp(&pid, argv[0], &fa, NULL, (char *const *)argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(fds[1]);
    if (rc != 0) {
        close(fds[0]);
        return false;
    }
    char buf[4096];
    for (;;) {
        ssize_t n = read(fds[0], buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        if (output) kly_sb_append(output, (KlyStr){ buf, (size_t)n });
    }
    close(fds[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR) return false;
    /* posix_spawnp reports a missing executable as exit status 127 on glibc. */
    if (exit_code) *exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    return true;
}
#endif

bool kly_module_self_exe(char *buf, size_t cap) {
    if (!buf || cap < 2) return false;
#if defined(_WIN32)
    DWORD n = GetModuleFileNameA(NULL, buf, (DWORD)cap);
    return n > 0 && n < cap;
#elif defined(__APPLE__)
    buf[0] = 0;
    return false; /* not a supported host yet */
#else
    ssize_t n = readlink("/proc/self/exe", buf, cap - 1);
    if (n <= 0) return false;
    buf[n] = 0;
    return true;
#endif
}
