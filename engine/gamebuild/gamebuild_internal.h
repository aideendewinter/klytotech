/* Klytotech — building a game: internals shared by the module's files. */
#ifndef KLY_GAMEBUILD_INTERNAL_H
#define KLY_GAMEBUILD_INTERNAL_H

#include "kly/gamebuild.h"

/* Copies a file (parent folders created); exec: mark it executable (POSIX). */
bool gb_copy_file(const char *from, const char *to, bool exec);
/* Sources and tool files a build never ships (.c, .h, .kgraph, .slang, ...). */
bool gb_is_source(const char *name);
/* Zips a folder: its files under one top-level folder of the same name,
 * sorted, deflated where that helps, with fixed timestamps (the same
 * bytes for the same files); exec_rel (relative to dir) gets mode 0755. */
bool gb_zip_dir(const char *dir, const char *zip_path, const char *exec_rel, KlyStrBuf *err);

#endif
