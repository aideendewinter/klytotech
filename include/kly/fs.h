/* Klytotech — filesystem helpers. Paths use '/' on every platform. */
#ifndef KLY_FS_H
#define KLY_FS_H

#include "base.h"
#include "mem.h"

KLY_EXTERN_C_BEGIN

/* Reads a whole file. The buffer is NUL-terminated (not counted in size).
 * Returns NULL if the file can't be read. Free with kly_free. */
char *kly_fs_read(const char *path, size_t *out_size);
/* Reads at most `max` bytes from the start of a file (fewer when the file
 * is shorter; *out_size says how many). NUL-terminated like kly_fs_read.
 * Returns NULL if the file can't be read. Free with kly_free. */
char *kly_fs_read_head(const char *path, size_t max, size_t *out_size);
/* Writes atomically: to a temp file in the same directory, then renames. */
bool kly_fs_write(const char *path, const void *data, size_t size);
bool kly_fs_exists(const char *path);
bool kly_fs_is_dir(const char *path);
/* Creates the directory and all parents. */
bool kly_fs_mkdirs(const char *path);
bool kly_fs_remove(const char *path);
/* Removes a directory tree. Refuses to operate on "" or "/". */
bool kly_fs_remove_tree(const char *path);
bool kly_fs_rename(const char *from, const char *to);
/* Modification time in nanoseconds since an arbitrary epoch; 0 if missing. */
uint64_t kly_fs_mtime(const char *path);

typedef KlyVec(char *) KlyPathList;
/* Lists entry names (not full paths) in a directory, sorted bytewise so the
 * order is the same on every platform. */
bool kly_fs_list(const char *dir, KlyPathList *out);
void kly_fs_list_free(KlyPathList *list);

/* Joins two path components into sb (appends). */
void kly_path_join(KlyStrBuf *sb, const char *a, const char *b);
KlyStr kly_path_filename(KlyStr path);
KlyStr kly_path_dirname(KlyStr path);
KlyStr kly_path_extension(KlyStr path); /* without the dot */
KlyStr kly_path_stem(KlyStr path);

KLY_EXTERN_C_END

#endif
