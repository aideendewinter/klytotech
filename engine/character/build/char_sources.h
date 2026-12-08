/* Klytotech — a project's own character parts and wear, compiled from
 * their sources under assets/ (the editor on import, klyto-build and the
 * editor's --build-game before packaging; the same code, so the same
 * bytes).
 *
 * A part source is a folder holding part.kpart and the glb it names (the
 * folder's name is the part's id); a wear source is a MakeHuman .mhclo
 * with its OBJ, .mhmat and textures (the file's stem is the item's id),
 * and optionally a `licence` file beside it. Each source's inputs are
 * fingerprinted from the asset database (the paths and content hashes of
 * every file in its folder, the base's core hash and the compilers'
 * versions); a source whose fingerprint changed compiles against the base
 * (part_compile.c, mh_wear.c) into the project's cooked character folder:
 *
 *   .klyto/cooked/character/project/parts/<id>.kpb
 *   .klyto/cooked/character/project/wear/<id>.kwear (+ <id>_<role>.png)
 *   .klyto/cooked/character/project/licences.txt   (every item's licence)
 *   .klyto/cooked/character/project/credits.txt    (a line per item)
 *   .klyto/cooked/character/project/sources.kdl    (the state below)
 *
 * A failed compile keeps the last good output; a removed source takes its
 * output with it.
 *
 * A pass is three steps so the compiles can run off the caller's thread:
 * char_sources_plan (the caller's thread: reads the asset database,
 * removes outputs of sources gone, lists what compiles), char_batch_run
 * (any thread: compiles the list in path order and writes the outputs;
 * touches nothing but the batch, the base, read only, and the files) and
 * char_sources_apply (the caller's thread: takes the results, logs them,
 * writes the state). Outputs are a pure function of the sources and the
 * base, whichever thread compiles them. */
#ifndef KLY_CHAR_SOURCES_H
#define KLY_CHAR_SOURCES_H

#include "character/character_internal.h"
#include "kly/assets.h"

/* Bump when the outputs for the same sources change (a compiler change). */
#define CHAR_SOURCES_VERSION 1u

typedef struct CharSources CharSources;
typedef struct CharBatch CharBatch;

typedef struct CharSourceStatus {
    bool wear;            /* a .mhclo (else a part.kpart) */
    bool compiled;        /* the last compile succeeded */
    bool has_output;      /* an output is in use (the last good one) */
    bool compiling;       /* in a batch now (planned, not yet applied) */
    const char *id;       /* the item's id ("" before a compile) */
    const char *error;    /* why the last compile failed (NULL: it didn't) */
    const char *note;     /* a warning of the last compile (no licence given), or NULL */
} CharSourceStatus;

/* who prefixes the log lines ("editor", "klyto-build"). */
CharSources *char_sources_create(const char *project_root, const char *who);
void char_sources_destroy(CharSources *s);

/* Whether a path (relative to assets/) is a source: 1 a part, 2 wear. */
int char_source_kind(const char *rel);
/* Whether the database holds any source. */
bool char_sources_any(const KlyAssetDb *db);

/* The caller's thread. Notes the sources in db, removes the outputs of
 * those gone, and returns the batch of those whose inputs changed (force:
 * all), or NULL when none did. b may be NULL when the database holds no
 * source; with sources and no base each reports "no character base".
 * *changed is set when outputs went or the state changed without a batch
 * (the caller reopens its library). A batch's sources show as compiling
 * until it is applied; at most one batch is out at a time (NULL while
 * one is). */
CharBatch *char_sources_plan(CharSources *s, const KlyAssetDb *db, const CharBase *b, bool force, bool *changed);
uint32_t char_batch_count(const CharBatch *bt);
/* The source of the batch's i-th compile (relative to assets/). */
const char *char_batch_rel(const CharBatch *bt, uint32_t i);
/* Any thread: compiles the batch in order and writes its outputs. */
void char_batch_run(CharBatch *bt);
/* The caller's thread, after char_batch_run: takes the results, logs each
 * compile, writes the state; frees the batch. True if an output was
 * written. *failed (may be NULL) gets the failures of this batch. */
bool char_sources_apply(CharSources *s, CharBatch *bt, uint32_t *failed);
/* A batch never run (a shutdown): its sources compile at the next pass. */
void char_sources_drop(CharSources *s, CharBatch *bt);
/* plan, run and apply on this thread. True if an output was written or
 * went; *failed gets the failures (sources that don't compile, or no base). */
bool char_sources_run(CharSources *s, const KlyAssetDb *db, const CharBase *b, bool force, uint32_t *failed);

/* The source at rel (relative to assets/) compiles at the next pass. */
void char_sources_forget(CharSources *s, const char *rel);
/* The source at rel: false if rel is none. Strings valid until the next pass. */
bool char_sources_status(const CharSources *s, const char *rel, CharSourceStatus *out);
/* Compiles run and of them failed. */
uint32_t char_sources_stats(const CharSources *s, uint32_t *failures);
/* Sources with an error now (a failed compile or no base). */
uint32_t char_sources_errors(const CharSources *s);

/* Each source with an error now, a line each ("assets/<rel>: <error>"). */
void char_sources_errors_text(const CharSources *s, KlyStrBuf *out);
/* Errors logged as warnings (a caller that reports them itself). */
void char_sources_set_quiet(CharSources *s, bool quiet);

/* klyto-build's and the editor's --build-game step
 * (kly_game_build_set_sources_step): the project's sources compiled from
 * what changed, on this thread, against the base kly_char_base_find
 * finds (the project's cooked one, $KLY_CHAR_BASE_DIR or the install's
 * share/klytotech/character). False when a source doesn't compile. */
bool char_sources_game_build_step(void *user, const char *project, KlyAssetDb *db, uint32_t *compiled, KlyStrBuf *err);

/* The base for a project's sources outside the editor:
 * kly_char_base_find's (the project's cooked one, $KLY_CHAR_BASE_DIR,
 * install_dir) with its anatomy and young files; NULL if there is none. */
CharBase *char_sources_load_base(const char *project_root, const char *install_dir);

#endif
