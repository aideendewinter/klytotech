#include "kly/fs.h"
#include "kly/log.h"
#include "kly/rng.h"

#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#define kly_mkdir(p) _mkdir(p)
#else
#include <dirent.h>
#include <unistd.h>
#define kly_mkdir(p) mkdir(p, 0755)
#endif

/* Opens for reading. On Windows with every sharing mode, delete included,
 * so a reader on another thread never makes kly_fs_write's replace (a
 * rename over the file) fail; fopen's handles don't share delete. */
static FILE *open_read(const char *path) {
#if defined(_WIN32)
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    int fd = _open_osfhandle((intptr_t)h, _O_RDONLY | _O_BINARY);
    if (fd < 0) {
        CloseHandle(h);
        return NULL;
    }
    FILE *f = _fdopen(fd, "rb");
    if (!f) _close(fd);
    return f;
#else
    return fopen(path, "rb");
#endif
}

char *kly_fs_read(const char *path, size_t *out_size) {
    FILE *f = open_read(path);
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long sz = ftell(f);
    if (sz < 0) {
        fclose(f);
        return NULL;
    }
    fseek(f, 0, SEEK_SET);
    char *buf = kly_alloc((size_t)sz + 1);
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (got != (size_t)sz) {
        kly_free(buf);
        return NULL;
    }
    buf[sz] = 0;
    if (out_size) *out_size = (size_t)sz;
    return buf;
}

char *kly_fs_read_head(const char *path, size_t max, size_t *out_size) {
    FILE *f = open_read(path);
    if (!f) return NULL;
    char *buf = kly_alloc(max + 1);
    size_t got = max ? fread(buf, 1, max, f) : 0;
    bool err = ferror(f) != 0;
    fclose(f);
    if (err) {
        kly_free(buf);
        return NULL;
    }
    buf[got] = 0;
    if (out_size) *out_size = got;
    return buf;
}

bool kly_fs_write(const char *path, const void *data, size_t size) {
    KlyStrBuf tmp = { 0 };
    static _Atomic uint32_t counter;
    kly_sb_appendf(&tmp, "%s.tmp%u", path, (unsigned)++counter);
    FILE *f = fopen(tmp.data, "wb");
    if (!f) {
        kly_sb_free(&tmp);
        return false;
    }
    bool ok = size == 0 || fwrite(data, 1, size, f) == size;
    ok = (fclose(f) == 0) && ok;
    if (ok) ok = kly_fs_rename(tmp.data, path);
    if (!ok) remove(tmp.data);
    kly_sb_free(&tmp);
    return ok;
}

bool kly_fs_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

bool kly_fs_is_dir(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && (st.st_mode & S_IFMT) == S_IFDIR;
}

bool kly_fs_mkdirs(const char *path) {
    if (!path || !*path) return false;
    char *p = kly_strdup(path);
    size_t n = strlen(p);
    size_t start = 1;
    /* Never try to create a drive ("C:") or UNC host ("//server/share"). */
    if (n >= 2 && p[1] == ':') start = 3;
    else if (n >= 2 && (p[0] == '/' || p[0] == '\\') && (p[1] == '/' || p[1] == '\\')) {
        int seps = 0;
        for (start = 2; start < n && seps < 2; ++start)
            if (p[start] == '/' || p[start] == '\\') seps++;
    }
    for (size_t i = start; i <= n; ++i) {
        if (p[i] == '/' || p[i] == '\\' || p[i] == 0) {
            char c = p[i];
            p[i] = 0;
            if (!kly_fs_is_dir(p) && kly_mkdir(p) != 0 && !kly_fs_is_dir(p)) {
                kly_free(p);
                return false;
            }
            p[i] = c;
        }
    }
    kly_free(p);
    return true;
}

bool kly_fs_remove(const char *path) {
#if defined(_WIN32)
    if (kly_fs_is_dir(path)) return RemoveDirectoryA(path) != 0;
#else
    if (kly_fs_is_dir(path)) return rmdir(path) == 0;
#endif
    return remove(path) == 0;
}

/* Removes a symbolic link (or junction) itself; false if path isn't one. */
static bool remove_if_link(const char *path, bool *removed) {
#if defined(_WIN32)
    DWORD attr = GetFileAttributesA(path);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    *removed = (attr & FILE_ATTRIBUTE_DIRECTORY) ? RemoveDirectoryA(path) != 0 : DeleteFileA(path) != 0;
#else
    struct stat st;
    if (lstat(path, &st) != 0 || !S_ISLNK(st.st_mode)) return false;
    *removed = unlink(path) == 0;
#endif
    return true;
}

bool kly_fs_remove_tree(const char *path) {
    if (!path || !*path || strcmp(path, "/") == 0) return false;
    /* Never descend through a link: that would empty its target. */
    bool removed;
    if (remove_if_link(path, &removed)) return removed;
    if (!kly_fs_is_dir(path)) return kly_fs_remove(path);
    KlyPathList list = { 0 };
    kly_fs_list(path, &list);
    bool ok = true;
    for (uint32_t i = 0; i < list.len; ++i) {
        KlyStrBuf sb = { 0 };
        kly_path_join(&sb, path, list.data[i]);
        ok = kly_fs_remove_tree(sb.data) && ok;
        kly_sb_free(&sb);
    }
    kly_fs_list_free(&list);
    return kly_fs_remove(path) && ok;
}

bool kly_fs_rename(const char *from, const char *to) {
#if defined(_WIN32)
    /* Another process (a virus scanner, an indexer, an editor) may hold the
     * target open without sharing delete for a moment: retry those briefly. */
    for (uint32_t attempt = 0;; ++attempt) {
        if (MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING)) return true;
        DWORD err = GetLastError();
        if ((err != ERROR_ACCESS_DENIED && err != ERROR_SHARING_VIOLATION) || attempt == 20) {
            kly_log_warn("fs: cannot replace %s (Windows error %lu)", to, (unsigned long)err);
            return false;
        }
        Sleep(5 + attempt * 5);
    }
#else
    return rename(from, to) == 0;
#endif
}

uint64_t kly_fs_mtime(const char *path) {
#if defined(_WIN32)
    /* stat() only has one-second resolution here; use the 100 ns write time. */
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fa)) return 0;
    uint64_t t = ((uint64_t)fa.ftLastWriteTime.dwHighDateTime << 32) | fa.ftLastWriteTime.dwLowDateTime;
    return t * 100u;
#else
    struct stat st;
    if (stat(path, &st) != 0) return 0;
#if defined(__linux__)
    return (uint64_t)st.st_mtim.tv_sec * 1000000000ull + (uint64_t)st.st_mtim.tv_nsec;
#elif defined(__APPLE__)
    return (uint64_t)st.st_mtimespec.tv_sec * 1000000000ull + (uint64_t)st.st_mtimespec.tv_nsec;
#else
    return (uint64_t)st.st_mtime * 1000000000ull;
#endif
#endif
}

static int cmp_cstr(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

bool kly_fs_list(const char *dir, KlyPathList *out) {
#if defined(_WIN32)
    KlyStrBuf pat = { 0 };
    kly_sb_appendf(&pat, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat.data, &fd);
    kly_sb_free(&pat);
    if (h == INVALID_HANDLE_VALUE) return false;
    do {
        if (strcmp(fd.cFileName, ".") && strcmp(fd.cFileName, ".."))
            kly_vec_push(out, kly_strdup(fd.cFileName));
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(dir);
    if (!d) return false;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
            kly_vec_push(out, kly_strdup(e->d_name));
    }
    closedir(d);
#endif
    if (out->len) qsort(out->data, out->len, sizeof(char *), cmp_cstr);
    return true;
}

void kly_fs_list_free(KlyPathList *list) {
    for (uint32_t i = 0; i < list->len; ++i) kly_free(list->data[i]);
    kly_vec_free(list);
}

void kly_path_join(KlyStrBuf *sb, const char *a, const char *b) {
    kly_sb_append_c(sb, a);
    size_t la = strlen(a);
    if (la && a[la - 1] != '/' && a[la - 1] != '\\') kly_sb_append_char(sb, '/');
    kly_sb_append_c(sb, b);
}

static ptrdiff_t last_sep(KlyStr p) {
    for (ptrdiff_t i = (ptrdiff_t)p.len - 1; i >= 0; --i)
        if (p.ptr[i] == '/' || p.ptr[i] == '\\') return i;
    return -1;
}

KlyStr kly_path_filename(KlyStr p) {
    ptrdiff_t s = last_sep(p);
    return (KlyStr){ p.ptr + s + 1, p.len - (size_t)(s + 1) };
}

KlyStr kly_path_dirname(KlyStr p) {
    ptrdiff_t s = last_sep(p);
    if (s < 0) return KLY_STR("");
    return (KlyStr){ p.ptr, (size_t)s };
}

KlyStr kly_path_extension(KlyStr p) {
    KlyStr f = kly_path_filename(p);
    for (ptrdiff_t i = (ptrdiff_t)f.len - 1; i > 0; --i)
        if (f.ptr[i] == '.') return (KlyStr){ f.ptr + i + 1, f.len - (size_t)i - 1 };
    return (KlyStr){ f.ptr + f.len, 0 };
}

KlyStr kly_path_stem(KlyStr p) {
    KlyStr f = kly_path_filename(p);
    KlyStr e = kly_path_extension(p);
    return (KlyStr){ f.ptr, e.len ? f.len - e.len - 1 : f.len };
}
