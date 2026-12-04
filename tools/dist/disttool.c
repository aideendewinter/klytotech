/* klyto-disttool: the file operations `zig build dist` needs that the build
 * system's install steps don't do (a host tool, built and run by build.zig).
 *
 *   klyto-disttool clean DIR
 *       removes DIR and everything in it, then creates it empty
 *   klyto-disttool copy SRC DST [-x RELPATH]... [-n NAME]...
 *       copies the file or directory tree SRC to DST: symlinks are followed
 *       (the copy holds none, so it unpacks anywhere), executable bits are
 *       kept, existing files are replaced. -x leaves out SRC/RELPATH (a file
 *       or a whole directory, '/'-separated); -n leaves out every entry with
 *       that name ('*' matches any run of characters).
 *
 * Exits 0 on success, 1 with a message on stderr otherwise. */
#if !defined(_WIN32)
#define _DEFAULT_SOURCE /* lstat, S_IFMT */
#endif
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#include <direct.h>
#include <windows.h>
#else
#include <dirent.h>
#include <unistd.h>
#endif

#define MAX_RULES 64

static const char *g_exclude[MAX_RULES];
static int g_exclude_count;
static const char *g_names[MAX_RULES];
static int g_name_count;

static bool glob_match(const char *pat, const char *s) {
    if (!*pat) return !*s;
    if (*pat == '*') return glob_match(pat + 1, s) || (*s && glob_match(pat, s + 1));
    return *s == *pat && glob_match(pat + 1, s + 1);
}

static bool excluded(const char *rel, const char *name) {
    for (int i = 0; i < g_exclude_count; i++)
        if (strcmp(rel, g_exclude[i]) == 0) return true;
    for (int i = 0; i < g_name_count; i++)
        if (glob_match(g_names[i], name)) return true;
    return false;
}

static bool is_dir(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 && (st.st_mode & S_IFMT) == S_IFDIR;
}

static bool make_dir(const char *p) {
#if defined(_WIN32)
    return _mkdir(p) == 0 || errno == EEXIST;
#else
    return mkdir(p, 0755) == 0 || errno == EEXIST;
#endif
}

static bool make_dirs(const char *path) {
    char buf[4096];
    snprintf(buf, sizeof buf, "%s", path);
    for (char *c = buf + 1; *c; c++) {
        if (*c != '/' && *c != '\\') continue;
        char keep = *c;
        *c = 0;
        if (!is_dir(buf) && !make_dir(buf)) return false;
        *c = keep;
    }
    return is_dir(buf) || make_dir(buf);
}

/* Calls fn for each entry of dir (not "." or ".."). */
typedef bool (*EntryFn)(const char *name, void *user);

static bool list_dir(const char *dir, EntryFn fn, void *user) {
    bool ok = true;
#if defined(_WIN32)
    char pat[4096];
    snprintf(pat, sizeof pat, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    do {
        if (strcmp(fd.cFileName, ".") && strcmp(fd.cFileName, "..")) ok = fn(fd.cFileName, user) && ok;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(dir);
    if (!d) return false;
    struct dirent *e;
    while ((e = readdir(d)) != NULL)
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) ok = fn(e->d_name, user) && ok;
    closedir(d);
#endif
    return ok;
}

static bool remove_tree(const char *path);

static bool remove_entry(const char *name, void *user) {
    char p[4096];
    snprintf(p, sizeof p, "%s/%s", (const char *)user, name);
    return remove_tree(p);
}

static bool remove_tree(const char *path) {
    struct stat st;
#if defined(_WIN32)
    if (stat(path, &st) != 0) return true;
#else
    if (lstat(path, &st) != 0) return true;
#endif
    if ((st.st_mode & S_IFMT) == S_IFDIR) {
        if (!list_dir(path, remove_entry, (void *)path)) return false;
#if defined(_WIN32)
        return _rmdir(path) == 0;
#else
        return rmdir(path) == 0;
#endif
    }
#if defined(_WIN32)
    SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL);
#endif
    return remove(path) == 0;
}

static bool copy_file(const char *src, const char *dst) {
    FILE *in = fopen(src, "rb");
    if (!in) {
        fprintf(stderr, "klyto-disttool: can't read %s: %s\n", src, strerror(errno));
        return false;
    }
#if defined(_WIN32)
    SetFileAttributesA(dst, FILE_ATTRIBUTE_NORMAL);
#endif
    remove(dst);
    FILE *out = fopen(dst, "wb");
    if (!out) {
        fprintf(stderr, "klyto-disttool: can't write %s: %s\n", dst, strerror(errno));
        fclose(in);
        return false;
    }
    static char buf[1 << 16];
    size_t n;
    bool ok = true;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0)
        if (fwrite(buf, 1, n, out) != n) ok = false;
    ok = !ferror(in) && ok;
    fclose(in);
    if (fclose(out) != 0) ok = false;
#if !defined(_WIN32)
    struct stat st;
    if (ok && stat(src, &st) == 0) chmod(dst, (st.st_mode & 0111) ? 0755 : 0644);
#endif
    if (!ok) fprintf(stderr, "klyto-disttool: copying %s to %s failed\n", src, dst);
    return ok;
}

typedef struct Copy {
    const char *src, *dst, *rel;
} Copy;

static bool copy_tree(const char *src, const char *dst, const char *rel);

static bool copy_entry(const char *name, void *user) {
    const Copy *c = user;
    char rel[4096], s[4096], d[4096];
    snprintf(rel, sizeof rel, "%s%s%s", c->rel, c->rel[0] ? "/" : "", name);
    if (excluded(rel, name)) return true;
    snprintf(s, sizeof s, "%s/%s", c->src, name);
    snprintf(d, sizeof d, "%s/%s", c->dst, name);
    return copy_tree(s, d, rel);
}

static bool copy_tree(const char *src, const char *dst, const char *rel) {
    if (!is_dir(src)) return copy_file(src, dst);
    if (!make_dirs(dst)) {
        fprintf(stderr, "klyto-disttool: can't create %s\n", dst);
        return false;
    }
    Copy c = { src, dst, rel };
    return list_dir(src, copy_entry, &c);
}

static int usage(void) {
    fprintf(stderr, "usage: klyto-disttool clean DIR\n"
                    "       klyto-disttool copy SRC DST [-x RELPATH]... [-n NAME]...\n");
    return 1;
}

int main(int argc, char **argv) {
    if (argc == 3 && strcmp(argv[1], "clean") == 0) {
        if (!remove_tree(argv[2]) || !make_dirs(argv[2])) {
            fprintf(stderr, "klyto-disttool: can't clean %s\n", argv[2]);
            return 1;
        }
        return 0;
    }
    if (argc >= 4 && strcmp(argv[1], "copy") == 0) {
        for (int i = 4; i < argc; i++) {
            bool x = strcmp(argv[i], "-x") == 0, n = strcmp(argv[i], "-n") == 0;
            if (!(x || n) || i + 1 >= argc) return usage();
            if (x && g_exclude_count < MAX_RULES) g_exclude[g_exclude_count++] = argv[++i];
            else if (n && g_name_count < MAX_RULES) g_names[g_name_count++] = argv[++i];
            else return usage();
        }
        struct stat st;
        if (stat(argv[2], &st) != 0) {
            fprintf(stderr, "klyto-disttool: %s doesn't exist\n", argv[2]);
            return 1;
        }
        if (!is_dir(argv[2])) {
            char dir[4096];
            snprintf(dir, sizeof dir, "%s", argv[3]);
            char *slash = strrchr(dir, '/');
            if (slash) *slash = 0, make_dirs(dir);
        }
        return copy_tree(argv[2], argv[3], "") ? 0 : 1;
    }
    return usage();
}
