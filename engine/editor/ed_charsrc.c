/* Klytotech editor — the project's own character parts and wear, compiled
 * from their sources under assets/ like any other asset
 * (character/build/char_sources.h: the same code klyto-build runs).
 *
 * After every asset scan that saw a change (and once when the project
 * opens), the sources whose inputs changed are planned on the UI thread
 * (the asset database is read there) and compiled on one of the asset
 * database's cook workers; meanwhile the Character panel keeps the
 * library it has, and the sources show "Compiling..." in their details.
 * When the batch finishes, the next update takes its results on the UI
 * thread, logs them and opens the library again, so new items show at
 * once and characters re-bake. Changes seen while a batch runs make
 * another once it is in. A failed compile keeps the last good output and
 * reports why in the console and the asset's details. */
#include "ed_internal.h"
#include "character/build/char_sources.h"
#include "kly/job.h"
#include "kly/log.h"

#include <stdatomic.h>
#include <string.h>

struct EdCharSrc {
    CharSources *core;
    CharBatch *batch;       /* out on a worker (NULL: none) */
    KlyJobSystem *jobs;     /* the one it runs on */
    KlyJobCounter counter;
    bool again;             /* a change seen while the batch ran */
    uint64_t generation;
};

EdCharSrc *ed_charsrc_create(const char *root) {
    EdCharSrc *s = KLY_NEW(EdCharSrc);
    s->core = char_sources_create(root, "editor");
    return s;
}

static void batch_job(void *arg) { char_batch_run(arg); }

/* Takes a finished batch's results (wait: waits for it first). */
static bool collect(KlyEditor *ed, EdCharSrc *s, bool wait) {
    if (!s->batch) return false;
    if (!wait && atomic_load(&s->counter.pending) != 0) return false;
    if (s->jobs) kly_job_wait(s->jobs, &s->counter);
    CharBatch *bt = s->batch;
    s->batch = NULL;
    if (char_sources_apply(s->core, bt, NULL)) {
        /* the panel's library again: new items listed, characters re-baked */
        s->generation++;
        ed_char_library_reload(ed);
    }
    return true;
}

void ed_charsrc_finish(EdCharSrc *s) {
    if (!s || !s->batch) return;
    /* closing: the outputs are written, the state recorded (no library:
     * the project is going) */
    if (s->jobs) kly_job_wait(s->jobs, &s->counter);
    char_sources_apply(s->core, s->batch, NULL);
    s->batch = NULL;
    s->again = false;
}

void ed_charsrc_destroy(EdCharSrc *s) {
    if (!s) return;
    ed_charsrc_finish(s);
    char_sources_destroy(s->core);
    kly_free(s);
}

void ed_charsrc_update(KlyEditor *ed, EdCharSrc *s, KlyAssetDb *db, KlyJobSystem *jobs, bool changed) {
    if (!s || !db) return;
    if (s->batch) {
        if (changed) s->again = true;
        if (!collect(ed, s, false)) return;
        changed = s->again;
        s->again = false;
    }
    if (!changed) return;
    /* the base only when there is something to compile against it */
    const CharBase *b = char_sources_any(db) ? (const CharBase *)ed_char_base(ed) : NULL;
    bool gone = false;
    CharBatch *bt = char_sources_plan(s->core, db, b, false, &gone);
    if (gone) {
        s->generation++;
        ed_char_library_reload(ed);
    }
    if (!bt) return;
    for (uint32_t i = 0, n = char_batch_count(bt); i < n; ++i)
        kly_log_info("editor: assets/%s: compiling...", char_batch_rel(bt, i));
    s->batch = bt;
    s->jobs = jobs;
    if (jobs) {
        kly_job_submit(jobs, batch_job, bt, KLY_JOB_LOW, &s->counter);
    } else {
        char_batch_run(bt); /* no workers: here */
        collect(ed, s, true);
    }
}

void ed_charsrc_wait(KlyEditor *ed, EdCharSrc *s, KlyAssetDb *db, KlyJobSystem *jobs) {
    if (!s) return;
    /* the batch out, then one of what changed while it ran */
    for (int k = 0; k < 4 && (s->batch || s->again); ++k) {
        collect(ed, s, true);
        bool again = s->again;
        s->again = false;
        if (again) ed_charsrc_update(ed, s, db, jobs, true);
    }
}

bool ed_charsrc_busy(const EdCharSrc *s) { return s && (s->batch || s->again); }

void ed_charsrc_forget(EdCharSrc *s, const char *rel) {
    if (s) char_sources_forget(s->core, rel);
}

bool ed_charsrc_status(const EdCharSrc *s, const char *rel, EdCharSrcStatus *out) {
    memset(out, 0, sizeof *out);
    CharSourceStatus st;
    if (!s || !char_sources_status(s->core, rel, &st)) return false;
    out->wear = st.wear;
    out->compiled = st.compiled;
    out->has_output = st.has_output;
    out->compiling = st.compiling;
    out->id = st.id;
    out->error = st.error;
    out->note = st.note;
    return true;
}

uint32_t ed_charsrc_stats(const EdCharSrc *s, uint32_t *failures, uint64_t *generation) {
    if (generation) *generation = s ? s->generation : 0;
    return char_sources_stats(s ? s->core : NULL, failures);
}
