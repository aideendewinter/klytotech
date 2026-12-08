/* Klytotech editor — the project's game modules, hosted in the editor.
 *
 * When a project opens, the editor builds each game module in its module
 * list (on a worker thread, with the same command as the Play child and the
 * player: kly_module_project_build_init) and loads it into the editor's own
 * ECS through a types-only module host (KLY_MODULE_TYPES_ONLY): the
 * module's components register — the Inspector shows and edits them, Add
 * Component offers them, zone files read and write them — and the systems
 * it asks for are listed but never run, so nothing plays in edit mode.
 *
 * Zone data read before a module loaded (or while it fails to build) is
 * kept as written (KlyZoneRaw, kly/world.h) and saved unchanged; once the
 * module loads it becomes real components (kly_zone_raw_resolve).
 *
 * Sources are watched: a change rebuilds the module and reloads it at the
 * start of a frame, the editor's components of its types migrating by field
 * name (kly/module.h). A failed build keeps the version that is loaded;
 * its errors go to the Console and stay available below (a Problems list).
 * The undo history is cleared when a reload changes a component's layout
 * (its entries hold values of the old layout).
 *
 * Toolchain and headers: kly_module_find_zig / kly_module_find_include
 * (kly/module.h). KlyEditorDesc.no_game_modules turns all this off. */
#ifndef KLY_EDITOR_MODULES_H
#define KLY_EDITOR_MODULES_H

#include "editor.h"
#include "module.h"

KLY_EXTERN_C_BEGIN

typedef struct KlyEditorModuleInfo {
    const char *name;
    bool loaded;            /* its types are registered in the editor */
    bool building;          /* a build is in flight (or due) */
    bool failed;            /* the last build or load failed (a loaded version stays) */
    uint32_t generation;    /* loads + reloads so far */
    uint32_t components;    /* registered by the loaded version */
    uint32_t systems;       /* asked for by the loaded version (never run here) */
    const char *library;    /* loaded library, "" if none */
    const char *output;     /* the last build's compiler output, or why it failed */
} KlyEditorModuleInfo;

/* Modules of the open project, in project order. */
uint32_t kly_editor_module_count(const KlyEditor *ed);
bool kly_editor_module_info(const KlyEditor *ed, uint32_t i, KlyEditorModuleInfo *out);
/* A system module i's loaded version asked for (k < systems). */
bool kly_editor_module_system(const KlyEditor *ed, uint32_t i, uint32_t k, KlyModuleSystemInfo *out);
/* Diagnostics of module i's last build (errors, warnings, notes). */
uint32_t kly_editor_module_diagnostics(const KlyEditor *ed, uint32_t i, const KlyModuleDiagnostic **out);
/* Changes whenever a build finishes or a module loads, reloads or fails:
 * a panel listing the above refreshes when it changes. */
uint64_t kly_editor_modules_revision(const KlyEditor *ed);
/* Rebuilds (and reloads) every module now. */
void kly_editor_modules_rebuild(KlyEditor *ed);
bool kly_editor_modules_busy(const KlyEditor *ed);
/* Waits for builds in flight and due, and applies them (loads, reloads,
 * adopting kept zone data). False if still busy after timeout_ms. */
bool kly_editor_modules_wait(KlyEditor *ed, uint32_t timeout_ms);
/* The editor's module host (NULL without a project or with
 * no_game_modules). */
KlyModuleHost *kly_editor_module_host(const KlyEditor *ed);

/* ---- component scripts (kly/script.h) ----
 * The project's scripts/ folder is the scripts module (KLY_SCRIPTS_MODULE):
 * hosted like the listed modules as soon as it has a source, rebuilt and
 * reloaded when a file in it changes, is added or removed. */

/* New Script: writes scripts/<name>.c from the template (every callback
 * stubbed), builds the scripts module and, once it has loaded, adds the
 * new component to entity e (0: none) as an undoable edit. False (why
 * says it, may be NULL) for a name that isn't a C identifier, starts with
 * Kly, or is taken. */
bool kly_editor_new_script(KlyEditor *ed, const char *name, KlyEntity e, char *why, size_t why_cap);
/* New Header: writes scripts/<name>.h (an include guard and kly/script.h,
 * for code the project's scripts share) and opens it. False (why says
 * it) for a name that isn't a C identifier or a file that exists. */
bool kly_editor_new_header(KlyEditor *ed, const char *name, char *why, size_t why_cap);
/* The New Script dialog (File > New Script..., the Assets and Code panels'
 * New buttons): a script (attached to nothing) or a header, by name. */
void kly_editor_new_script_dialog(KlyEditor *ed, bool header);
/* New Script components still waiting for their build. */
uint32_t kly_editor_scripts_pending(const KlyEditor *ed);
/* File names of scripts/ *.c, appended (unsorted: sort if needed). */
uint32_t kly_editor_scripts(const KlyEditor *ed, KlyPathList *names);
/* Opens a source file (absolute, or relative to the project) at a line:
 * the opener set below first (a built-in code editor), then
 * KlyEditorHost.open_file, then the system's handler. */
bool kly_editor_open_source(KlyEditor *ed, const char *path, uint32_t line);
/* The same at a column too (1-based; 0 = the line's start): the built-in
 * code editor puts its cursor there, an external one gets it as {column}. */
bool kly_editor_open_source_at(KlyEditor *ed, const char *path, uint32_t line, uint32_t column);
void kly_editor_set_source_opener(KlyEditor *ed, KlyEditorOpenSourceFn fn, void *user);
/* Errors and warnings of every module's last build (the Problems panel
 * lists them; clicking one opens its file:line). */
uint32_t kly_editor_problem_count(const KlyEditor *ed, uint32_t *errors);

KLY_EXTERN_C_END

#endif
