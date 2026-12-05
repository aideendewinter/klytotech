/* Klytotech — hot-reloadable game modules.
 *
 * Gameplay code is compiled into shared libraries ("game modules") that the
 * engine loads, and reloads when their sources change. A module exports:
 *
 *   KLY_MODULE_DECLARE()                                  // ABI version stamp
 *   KLY_EXPORT void kly_module_load(KlyModuleCtx *ctx);   // register types, systems
 *   KLY_EXPORT void kly_module_unload(KlyModuleCtx *ctx); // release non-ECS resources
 *
 * Key rules:
 *
 * - Modules reach the engine only through ctx->api, a versioned function
 *   table. A module library links no engine symbols, so the same binary loads
 *   into the editor, the player and test executables on every platform
 *   (Windows DLLs can't import from the host executable). Headers are used for
 *   types and inline helpers only: call kly_get_id and friends through
 *   ctx->api (or the KLY_MOD_* macros below), never directly.
 * - All persistent state lives in ECS components the engine owns. Systems the
 *   module registers are tagged with ctx->module_id; they are removed together
 *   when the module unloads, before the new library's load() runs.
 * - Reload flow (kly_module_host_apply_pending, at a frame boundary): the new
 *   library is opened first (a library that fails to open leaves the old one
 *   running), then old unload() → remove the module's systems → new load().
 *   Re-registered components whose layout changed are migrated by field name
 *   by the ECS; its warnings are captured into the reload report. Components
 *   the new version no longer registers are "orphaned": their data stays, but
 *   type hooks and observers that point into the old library are cleared.
 *   Only then is the old library closed.
 * - The build writes every library to a new file name, so the loaded library
 *   is never overwritten while in use.
 * - The file watcher polls modification times at caller-supplied times, over
 *   a sorted path list, so its decisions and reported order are deterministic.
 *
 * - Types first: load() registers its components before anything that needs
 *   the game (ctx->host_user). An editor hosts modules for their types only
 *   (KLY_MODULE_TYPES_ONLY in ctx->flags): host_user is NULL there, and
 *   system_register records the system (name and phase, for display) but
 *   never registers or runs it, returning KLY_MODULE_NO_SYSTEM. With the flag
 *   set a module may go on to register its systems (so the editor lists
 *   them) as long as nothing touches the game, or return once its types are
 *   in (KLY_MODULE_TYPES_DONE below).
 *
 * Module code may keep pointers to its own statics and to ctx for the
 * lifetime of one load; it must never keep pointers into engine memory (or
 * into its own previous instance) across a reload. */
#ifndef KLY_MODULE_H
#define KLY_MODULE_H

#include "base.h"
#include "ecs.h"
#include "fs.h"
#include "log.h"
#include "mem.h"

#include <stdarg.h>
#include <stdio.h>

KLY_EXTERN_C_BEGIN

/* ======================================================================
 * Module side: context and API table
 * ====================================================================== */

/* Bumped on incompatible changes to KlyModuleApi or KlyModuleCtx. Fields are
 * only ever appended within a version, so `size` tells what a host provides.
 * 2: KlyModuleCtx.flags (types-only hosts: register types before needing
 * the game). */
#define KLY_MODULE_API_VERSION 2u

/* KlyModuleCtx.flags. */
typedef enum KlyModuleCtxFlags {
    /* The host wants the module's types only (the editor): no game behind
     * host_user (NULL), and systems are recorded, never run. */
    KLY_MODULE_TYPES_ONLY = 1u << 0,
} KlyModuleCtxFlags;

/* What system_register returns in a types-only host (system_set_enabled
 * ignores it). */
#define KLY_MODULE_NO_SYSTEM UINT32_MAX

typedef struct KlyModuleCtx KlyModuleCtx;
struct KlyZoneGenDesc;
struct KlyZoneGenRegistry;

typedef struct KlyModuleApi {
    uint32_t size;     /* sizeof(KlyModuleApi) of the host */
    uint32_t version;  /* KLY_MODULE_API_VERSION of the host */

    /* Registration (tagged with the module's id). */
    KlyId (*component_register)(KlyModuleCtx *ctx, const KlyComponentDesc *desc);
    KlyId (*component_lookup)(KlyModuleCtx *ctx, const char *name);
    /* desc->module is overwritten with ctx->module_id. */
    KlySystemId (*system_register)(KlyModuleCtx *ctx, const KlySystemDesc *desc);
    void (*system_set_enabled)(KlyEcs *ecs, KlySystemId s, bool enabled);

    /* Entities and components (same semantics as ecs.h). */
    KlyEntity (*entity_new)(KlyEcs *ecs);
    void (*entity_delete)(KlyEcs *ecs, KlyEntity e);
    bool (*entity_alive)(const KlyEcs *ecs, KlyEntity e);
    void (*add_id)(KlyEcs *ecs, KlyEntity e, KlyId id);
    void (*remove_id)(KlyEcs *ecs, KlyEntity e, KlyId id);
    bool (*has_id)(const KlyEcs *ecs, KlyEntity e, KlyId id);
    const void *(*get_id)(const KlyEcs *ecs, KlyEntity e, KlyId id);
    void *(*get_mut_id)(KlyEcs *ecs, KlyEntity e, KlyId id);
    void *(*ensure_id)(KlyEcs *ecs, KlyEntity e, KlyId id);
    void (*set_id)(KlyEcs *ecs, KlyEntity e, KlyId id, const void *value);
    KlyEntity (*target)(const KlyEcs *ecs, KlyEntity e, KlyId rel, uint32_t n);
    void (*entity_set_name)(KlyEcs *ecs, KlyEntity e, const char *name);
    const char *(*entity_name)(const KlyEcs *ecs, KlyEntity e);
    /* First live entity (lowest index) with this name, or KLY_ENTITY_NULL. */
    KlyEntity (*entity_lookup)(KlyModuleCtx *ctx, const char *name);

    /* Queries. Queries a module creates are its own: free them in unload(). */
    KlyQuery *(*query_new)(KlyEcs *ecs, const KlyQueryDesc *desc);
    void (*query_free)(KlyEcs *ecs, KlyQuery *q);
    KlyIter (*query_iter)(KlyEcs *ecs, const KlyQuery *q);
    bool (*query_next)(KlyIter *it);
    uint32_t (*query_count)(KlyEcs *ecs, const KlyQuery *q);

    /* Logging through the engine's sinks (message already formatted). */
    void (*log)(KlyModuleCtx *ctx, KlyLogLevel level, const char *msg);

    /* Appended (check `size`): a zone generator (kly/zonegen.h) for the
     * game's streaming. The registration is the module's: unloading or
     * reloading it unregisters the generator. Register generators with the
     * types (before KLY_MODULE_TYPES_DONE): a types-only host records the
     * name (the editor lists it) and never calls the functions. Returns the
     * registry's id (0 when refused; 1 in a types-only host). */
    uint32_t (*zone_generator_register)(KlyModuleCtx *ctx, const struct KlyZoneGenDesc *desc);
} KlyModuleApi;

struct KlyModuleCtx {
    KlyEcs *ecs;
    const KlyModuleApi *api;
    uint32_t module_id;    /* stable across reloads; tags every registration */
    uint32_t generation;   /* 1 on first load, +1 per reload */
    const char *name;      /* module name given to the host */
    void *host_user;       /* KlyModuleHostDesc.user */
    /* For the module's own non-ECS resources during one load. Reset to NULL
     * before each load(): release whatever it points to in unload(). */
    void *module_user;
    uint32_t flags;        /* KlyModuleCtxFlags */
};

/* In load(), after registering the module's types: returns when the host
 * only wants types (nothing else in load() runs there). */
#define KLY_MODULE_TYPES_DONE(ctx)                                                         \
    do {                                                                                   \
        if ((ctx)->flags & KLY_MODULE_TYPES_ONLY) return;                                  \
    } while (0)

typedef void (*KlyModuleEntryFn)(KlyModuleCtx *ctx);

/* Exported ABI stamp; a host refuses a library whose stamp differs. */
#define KLY_MODULE_DECLARE() KLY_EXPORT const uint32_t kly_module_api_version = KLY_MODULE_API_VERSION;

/* Module-side helpers: registration through the context, component access
 * through the API table (`ctx` must be in scope). */
#define KLY_MODULE_REGISTER(ctx, T)                                                        \
    (T##__kly_type = (KlyTypeId)(ctx)->api->component_register(                            \
         (ctx), &(KlyComponentDesc){ .type = T##__kly_desc() }))
#define KLY_MODULE_REGISTER_DESC(ctx, T, ...)                                              \
    (T##__kly_type = (KlyTypeId)(ctx)->api->component_register(                            \
         (ctx), &(KlyComponentDesc){ .type = T##__kly_desc(), __VA_ARGS__ }))
/* Storage for the id of an engine component a module uses (KlyTransform,
 * KlyName, ...); set it in load() with
 *   T##__kly_type = (KlyTypeId)ctx->api->component_lookup(ctx, "T").
 * A module built into the host (KLY_MODULE_STATIC) shares the engine's. */
#ifdef KLY_MODULE_STATIC
#define KLY_MODULE_USES(T)
#else
#define KLY_MODULE_USES(T) KlyTypeId T##__kly_type;
#endif
#define KLY_MOD_LOOKUP(ctx, T) (T##__kly_type = (KlyTypeId)(ctx)->api->component_lookup((ctx), #T))

#define KLY_MOD_GET(ctx, e, T) ((const T *)(ctx)->api->get_id((ctx)->ecs, (e), KLY_ID(T)))
#define KLY_MOD_GET_MUT(ctx, e, T) ((T *)(ctx)->api->get_mut_id((ctx)->ecs, (e), KLY_ID(T)))
#define KLY_MOD_ENSURE(ctx, e, T) ((T *)(ctx)->api->ensure_id((ctx)->ecs, (e), KLY_ID(T)))
#define KLY_MOD_SET(ctx, e, T, ...) (ctx)->api->set_id((ctx)->ecs, (e), KLY_ID(T), &(T)__VA_ARGS__)
#define KLY_MOD_HAS(ctx, e, T) ((ctx)->api->has_id((ctx)->ecs, (e), KLY_ID(T)))

static inline void kly_mod_logf(KlyModuleCtx *ctx, KlyLogLevel level, const char *fmt, ...)
    KLY_PRINTF(3, 4);
static inline void kly_mod_logf(KlyModuleCtx *ctx, KlyLogLevel level, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    ctx->api->log(ctx, level, buf);
}

/* The engine's API table (host side). */
const KlyModuleApi *kly_module_api(void);

/* ======================================================================
 * Host side: dynamic libraries
 * ====================================================================== */

typedef struct KlyDynLib KlyDynLib;

/* dlopen(RTLD_NOW | RTLD_LOCAL) / LoadLibrary. On failure returns NULL and
 * appends the reason to err (may be NULL). */
KlyDynLib *kly_module_lib_open(const char *path, KlyStrBuf *err);
void *kly_module_lib_symbol(KlyDynLib *lib, const char *name);
void kly_module_lib_close(KlyDynLib *lib);
/* ".so", ".dll" or ".dylib". */
const char *kly_module_lib_extension(void);

/* ======================================================================
 * Host side: loading and reloading
 * ====================================================================== */

typedef struct KlyModuleHost KlyModuleHost;

typedef struct KlyModuleHostDesc {
    KlyEcs *ecs;
    /* Module ids are first_module_id, +1, ...; 0 means 1. Pick a base that
     * doesn't collide with other users of system module tags. */
    uint32_t first_module_id;
    void *user;               /* exposed as ctx->host_user */
    /* Types only (an editor): modules see KLY_MODULE_TYPES_ONLY, their
     * systems are recorded (kly_module_host_system_info) but never
     * registered with the ECS. */
    bool types_only;
    /* Where modules' zone generators go (a runtime's); NULL refuses them
     * unless types_only. */
    struct KlyZoneGenRegistry *zone_generators;
} KlyModuleHostDesc;

typedef enum KlyModuleEvent {
    KLY_MODULE_EVENT_LOAD,    /* first load */
    KLY_MODULE_EVENT_RELOAD,
    KLY_MODULE_EVENT_UNLOAD,
    KLY_MODULE_EVENT_BUILD,   /* only emitted for failed builds */
} KlyModuleEvent;

/* One entry per load / reload / unload / failed build: what an editor toast
 * shows. Strings are owned by the host until kly_module_host_clear_reports. */
typedef struct KlyModuleReport {
    KlyModuleEvent event;
    bool ok;
    uint32_t module_id;
    uint32_t generation;          /* generation now running */
    KlyStrBuf module_name;
    KlyStrBuf library_path;
    KlyStrBuf error;              /* empty on success */
    /* Presentation-only timings (wall clock; never used for decisions). */
    uint64_t build_ns;
    uint64_t swap_ns;             /* unload + load + migration */
    uint32_t systems_removed;
    uint32_t systems_registered;
    uint32_t components_registered;
    uint32_t components_migrated; /* re-registered with a changed layout */
    uint32_t components_orphaned; /* registered before, not by this version */
    KlyStrBuf migration_warnings; /* from the ECS's by-name migration */
    KlyStrBuf log;                /* every warning/error logged during the swap */
    KlyStrBuf compiler_output;    /* from the build that produced the library */
} KlyModuleReport;

KlyModuleHost *kly_module_host_create(const KlyModuleHostDesc *desc);
/* Unloads every module (in reverse load order) and closes their libraries. */
void kly_module_host_destroy(KlyModuleHost *host);

/* Loads a library now and calls its load(). Returns the module id, or 0 on
 * failure. A report is recorded either way. */
uint32_t kly_module_host_open(KlyModuleHost *host, const char *name, const char *lib_path);
/* A module linked into the host executable: the same contract and
 * bookkeeping without a library (tests, platforms without a compiler).
 * Its source must not define storage for engine component ids
 * (KLY_MODULE_USES expands to nothing when KLY_MODULE_STATIC is defined).
 * A reload request swaps it for a library like any other module. */
uint32_t kly_module_host_open_static(KlyModuleHost *host, const char *name, KlyModuleEntryFn load,
                                     KlyModuleEntryFn unload);
/* Calls unload(), removes the module's systems, orphans its components and
 * closes the library. */
bool kly_module_host_close(KlyModuleHost *host, uint32_t module_id);
/* Queues a swap to lib_path, applied by the next apply_pending. A newer
 * request for the same module replaces an older one. compiler_output and
 * build_ns are copied into the report (may be NULL / 0). */
bool kly_module_host_request_reload(KlyModuleHost *host, uint32_t module_id, const char *lib_path,
                                    const char *compiler_output, uint64_t build_ns);
bool kly_module_host_reload_pending(const KlyModuleHost *host, uint32_t module_id);
/* Call at a frame boundary (no systems running). Applies queued reloads in
 * module-id order. Returns the number of reloads that succeeded. */
uint32_t kly_module_host_apply_pending(KlyModuleHost *host);

uint32_t kly_module_host_find(const KlyModuleHost *host, const char *name);
const KlyModuleCtx *kly_module_host_ctx(const KlyModuleHost *host, uint32_t module_id);
const char *kly_module_host_library(const KlyModuleHost *host, uint32_t module_id);
/* Systems the module's current load registered (in a types-only host:
 * asked for). */
uint32_t kly_module_host_system_count(const KlyModuleHost *host, uint32_t module_id);
/* A system the module's current load asked for, i < system_count (name and
 * phase only; strings owned by the host until the next load). */
typedef struct KlyModuleSystemInfo {
    const char *name;
    KlyPhase phase;
    bool main_thread;
} KlyModuleSystemInfo;
bool kly_module_host_system_info(const KlyModuleHost *host, uint32_t module_id, uint32_t i, KlyModuleSystemInfo *out);
/* Components the module's current load registered, in order. */
uint32_t kly_module_host_components(const KlyModuleHost *host, uint32_t module_id, const KlyId **ids);
bool kly_module_host_types_only(const KlyModuleHost *host);
/* Names of the zone generators the open modules registered (load order). */
uint32_t kly_module_host_generator_count(const KlyModuleHost *host);
const char *kly_module_host_generator_name(const KlyModuleHost *host, uint32_t i);

/* Reports in the order they happened, since the last clear. */
const KlyModuleReport *kly_module_host_reports(const KlyModuleHost *host, uint32_t *count);
const KlyModuleReport *kly_module_host_last_report(const KlyModuleHost *host);
void kly_module_host_clear_reports(KlyModuleHost *host);
/* Records a failed build (compiler output goes in the report). */
void kly_module_host_report_build_failure(KlyModuleHost *host, uint32_t module_id,
                                          const char *compiler_output, uint64_t build_ns);

/* ======================================================================
 * Host side: building
 * ====================================================================== */

typedef enum KlyCompiler {
    KLY_COMPILER_ZIG_CC,  /* `zig cc`; path defaults to kly_module_find_zig */
    KLY_COMPILER_CLANG,   /* path defaults to $CC if it names clang, then "clang" */
} KlyCompiler;

typedef struct KlyBuildDesc {
    KlyCompiler compiler;
    const char *compiler_path;     /* NULL: default for the compiler kind */
    const char *name;              /* output stem: <out_dir>/<name>.<n><ext> */
    const char *out_dir;           /* created if missing */
    const char *const *sources;
    uint32_t source_count;
    const char *const *include_dirs;
    uint32_t include_dir_count;
    const char *const *defines;    /* "NAME" or "NAME=VALUE" */
    uint32_t define_count;
    const char *const *extra_flags;
    uint32_t extra_flag_count;
    /* Debug: -O0 -g plus UBSan in trap mode (needs no runtime, so it loads
     * into any host). Release: -O2. */
    bool debug;
    /* Debug only: also AddressSanitizer. The host must itself be an ASan
     * build, otherwise the library won't load. */
    bool asan;
    /* zig cc only: cross-compile for this target triple
     * ("x86_64-windows-gnu", "x86_64-linux-gnu"; NULL = the host). The
     * output then has the target's library extension. */
    const char *target;
} KlyBuildDesc;

typedef struct KlyBuildResult {
    bool ok;
    int exit_code;
    uint32_t build_number;   /* the <n> used in the output name */
    KlyStrBuf output_path;
    KlyStrBuf command;       /* the command line, for display */
    KlyStrBuf output;        /* compiler stdout + stderr */
    uint64_t duration_ns;    /* presentation only */
} KlyBuildResult;

/* Compiles desc's sources into a shared library (-shared -fPIC). The output
 * name uses the first free number >= *build_number, which is then advanced
 * past it, so successive builds never overwrite a loaded library. Runs the
 * compiler as a child process and captures its output. */
bool kly_module_build(const KlyBuildDesc *desc, uint32_t *build_number, KlyBuildResult *out);
void kly_module_build_result_free(KlyBuildResult *r);
/* Fills argv (NULL-terminated, strings owned by `storage`) as the build would
 * run it; exposed so tools and tests can inspect the command. */
typedef KlyVec(char *) KlyArgv;
void kly_module_build_argv(const KlyBuildDesc *desc, const char *output_path, KlyArgv *argv);
void kly_module_argv_free(KlyArgv *argv);

/* Runs argv[0] (searched on PATH) as a child process, capturing stdout and
 * stderr together. Returns false if it couldn't be started; otherwise
 * *exit_code is its exit status (-1 if it died from a signal). */
bool kly_module_run_process(const char *const *argv, KlyStrBuf *output, int *exit_code);

/* ---- toolchain and engine headers --------------------------------------
 * One lookup for every host that builds game modules (editor, Play child,
 * player), so an installed editor finds its bundled toolchain:
 *   zig:     $ZIG, else <exe dir>/../toolchain/zig/zig (zig.exe on
 *            Windows), else "zig" on PATH;
 *   headers: $KLY_INCLUDE_DIR, else <exe dir>/../include.
 * <exe dir> is the directory of this process's executable (an install puts
 * it in <prefix>/bin). */
bool kly_module_self_exe(char *buf, size_t cap);
/* <install>/<rel>, where <install> is the folder above the executable's
 * (<install>/bin/klyto-editor): writes it into out and returns true when it
 * exists (as a directory when `dir`). Everything an installed editor ships
 * is found this way (docs/install.md has the layout): toolchain/zig,
 * toolchain/slang, include, players, examples, share/klytotech/... */
bool kly_module_install_path(const char *rel, bool dir, char *out, size_t cap);
/* Writes the zig to run into out ("zig" when only PATH is left). Returns
 * false in that last case. */
bool kly_module_find_zig(char *out, size_t cap);
/* Writes the slangc to run into out: $KLY_SLANGC, else the install's
 * toolchain/slang/bin/slangc (slangc.exe), else "slangc" (PATH; returns
 * false then). */
bool kly_module_find_slangc(char *out, size_t cap);
/* Writes the engine include directory into out; false ("") if none. */
bool kly_module_find_include(char *out, size_t cap);

/* ---- a project's game modules ------------------------------------------
 * Every host builds a module the same way, so the editor's build, the Play
 * child's and the player's are one command (and zig cache hits): sources
 * src/<name>/ *.c (sorted), else src/<name>.c; headers src/<name>/ *.h are
 * watched; zig cc, debug, src/ and the engine headers on the include path,
 * output in <project>/.klyto/bin. The struct points into itself: init it in
 * place and don't copy it.
 *
 * The scripts module (KLY_SCRIPTS_MODULE, kly/script.h) is the same with
 * sources scripts/ *.c (sorted) plus generated glue,
 * <project>/.klyto/gen/scripts_module.c, registering every script they
 * declare (KLY_SCRIPT or KLY_SCRIPT_DEFINE(Name, ...) at the start
 * of a line); it is written
 * only when its content changes. scripts/ goes on the include path first,
 * and the folder itself is watched (headers), so adding or removing a file
 * rebuilds. */
typedef struct KlyProjectModuleBuild {
    KlyBuildDesc desc;      /* ready for kly_module_build or a KlyHotReloadDesc */
    KlyArgv sources;
    KlyArgv headers;        /* watched along with the sources */
    KlyStrBuf out_dir;
    KlyStrBuf src_dir;
    KlyStrBuf scripts_dir;  /* the scripts module only */
    char zig[768];
    char include[768];      /* "" when no engine headers were found */
    const char *incs[3];
} KlyProjectModuleBuild;
/* compiler / include NULL: looked up as above. Returns false (desc unusable,
 * still free it) when the module has no sources. */
bool kly_module_project_build_init(KlyProjectModuleBuild *b, const char *project, const char *name,
                                   const char *compiler, const char *include);
void kly_module_project_build_free(KlyProjectModuleBuild *b);

/* ---- a project's scripts ------------------------------------------------
 * <project>/scripts/ *.c build into one module named KLY_SCRIPTS_MODULE,
 * listed in project.kproj or not: every host that builds a project's
 * modules (runtime, editor, Play) adds it when the folder has a source. */
#define KLY_SCRIPTS_MODULE "scripts"
bool kly_module_project_has_scripts(const char *project);
/* The scripts the sources declare, as the glue registers them: names
 * appended in source order (files sorted). Returns how many. */
uint32_t kly_module_project_script_names(const char *project, KlyPathList *names);
/* A new script's source (the editor's New Script): every callback stubbed.
 * Owned by the caller (kly_free). */
char *kly_module_script_template(const char *name);
/* A script name is a C identifier that is not a reserved word. */
bool kly_module_script_name_valid(const char *name);

/* ---- compiler diagnostics ----------------------------------------------
 * "file:line:col: error: message" lines from clang / zig cc output, for a
 * Problems list; a line without a location (a linker error) has file ""
 * and line 0. Notes attach to nothing: they are diagnostics of their own. */
typedef enum KlyDiagSeverity { KLY_DIAG_NOTE, KLY_DIAG_WARNING, KLY_DIAG_ERROR } KlyDiagSeverity;
typedef struct KlyModuleDiagnostic {
    KlyDiagSeverity severity;
    char *file;
    uint32_t line, column;
    char *message;
} KlyModuleDiagnostic;
typedef KlyVec(KlyModuleDiagnostic) KlyModuleDiagnostics;
/* Appends what it finds; returns the number appended. */
uint32_t kly_module_parse_diagnostics(const char *compiler_output, KlyModuleDiagnostics *out);
void kly_module_diagnostics_free(KlyModuleDiagnostics *d);

/* ---- .blend files, through Blender ------------------------------------
 * The engine doesn't parse .blend files (their struct dump changes with
 * every Blender release, and only Blender evaluates what they hold). A
 * .blend under assets/ is exported by Blender run headless with
 * tools/blender/blend_export.py into <file>.blend.export/ beside it: a
 * .glb of its meshes and armatures and one .kanim per action, which the
 * asset database and the animation library then import like any source.
 * A stamp there (size, mtime, content hash, the script's hash) skips files
 * exported before. The runtime (KlyRuntimeDesc.cook_assets) runs this
 * before cooking; the editor on a thread of its own, its asset scan held
 * back while an export runs (cooks see only finished exports). Blender:
 * KlyBlendExport.blender, else kly_module_find_blender's; the
 * script: .script, $KLY_BLENDER_SCRIPT, else
 * tools/blender/blend_export.py under the project or the working directory
 * (or up to three levels above it). */
typedef struct KlyBlendExport {
    const char *blender;
    const char *script;
} KlyBlendExport;
typedef enum KlyBlendResult {
    KLY_BLEND_EXPORTED,
    KLY_BLEND_UP_TO_DATE,
    KLY_BLEND_NO_BLENDER, /* Blender can't be started: nothing is imported from the file */
    KLY_BLEND_FAILED,     /* Blender or the script failed (or no script): reason in log */
} KlyBlendResult;
/* Blender for the export when KlyBlendExport.blender isn't set:
 * $KLY_BLENDER, else blender on PATH, else where its installers put it
 * (Windows: the newest Program Files/Blender Foundation/Blender *, Steam;
 * macOS: Blender.app; Linux: /usr/bin, /snap/bin, Flatpak, ~/.local/bin,
 * a blender-* folder in the home folder or /opt). Writes the path and
 * returns true when found, else writes "blender" and returns false. */
bool kly_module_find_blender(char *out, size_t cap);
/* One file into out_dir (log: why it failed). opt may be NULL. */
KlyBlendResult kly_module_export_blend(const char *blend_path, const char *out_dir, const KlyBlendExport *opt,
                                       const char *project_dir, KlyStrBuf *log);
/* Every changed .blend under <project>/assets; failures are logged (one
 * error per file: a missing Blender says how to get one). Returns the
 * files exported; *failed (may be NULL) the ones that couldn't be. */
uint32_t kly_module_export_blends(const char *project_dir, const KlyBlendExport *opt, uint32_t *failed);

/* ======================================================================
 * Host side: file watcher
 * ====================================================================== */

/* Returns a file's modification stamp (0 = missing). Replaceable for tests. */
typedef uint64_t (*KlyMtimeFn)(const char *path, void *user);

typedef struct KlyWatchEntry {
    char *path;
    uint64_t mtime;
} KlyWatchEntry;

typedef struct KlyFileWatcher {
    KlyVec(KlyWatchEntry) entries;  /* sorted by path (bytewise), unique */
    uint64_t debounce_ns;
    KlyMtimeFn mtime_fn;            /* default: kly_fs_mtime */
    void *mtime_user;
    KlyPathList changed;            /* sorted; valid after poll returns true */
    bool fired;
    bool has_pending;
    uint64_t last_change;           /* caller time of the last observed change */
} KlyFileWatcher;

void kly_module_watcher_init(KlyFileWatcher *w, uint64_t debounce_ns);
void kly_module_watcher_free(KlyFileWatcher *w);
/* Adds a path (duplicates ignored) and records its current stamp. */
void kly_module_watcher_add(KlyFileWatcher *w, const char *path);
/* Adds every file in dir whose extension matches ext (no dot; NULL = all). */
uint32_t kly_module_watcher_add_dir(KlyFileWatcher *w, const char *dir, const char *ext);
/* Polls every path at caller time now_ns (any monotonic clock). Returns true
 * once changes have settled, i.e. no further change was seen for
 * debounce_ns. The changed paths are then in w->changed, sorted; they are
 * cleared by the next poll. */
bool kly_module_watcher_poll(KlyFileWatcher *w, uint64_t now_ns);

/* ======================================================================
 * Host side: watch → build → reload driver
 * ====================================================================== */

typedef struct KlyHotReload KlyHotReload;

typedef struct KlyHotReloadDesc {
    KlyModuleHost *host;
    const char *module_name;
    KlyBuildDesc build;           /* copied, including its string arrays */
    uint64_t debounce_ns;         /* default 200 ms */
    /* Extra files that trigger a rebuild (headers). Sources are watched
     * automatically. */
    const char *const *watch_extra;
    uint32_t watch_extra_count;
    /* Set: a project module (kly_module_project_build_init of module_name
     * in this project, with build's compiler and engine_include): its
     * sources are listed again before every rebuild, so files added to it
     * (scripts/) join. */
    const char *project;
    const char *engine_include;
} KlyHotReloadDesc;

KlyHotReload *kly_module_hot_reload_create(const KlyHotReloadDesc *desc);
/* Closes the module if it was started. */
void kly_module_hot_reload_destroy(KlyHotReload *hr);
/* Builds and loads the module for the first time. Returns its id or 0. */
uint32_t kly_module_hot_reload_start(KlyHotReload *hr);
/* Call every frame with a monotonic time. When watched files settle, builds
 * (synchronously, as a child process) and queues a reload with the host.
 * Returns true if a reload was queued; a failed build is reported instead. */
bool kly_module_hot_reload_poll(KlyHotReload *hr, uint64_t now_ns);
uint32_t kly_module_hot_reload_module(const KlyHotReload *hr);
const KlyFileWatcher *kly_module_hot_reload_watcher(const KlyHotReload *hr);

KLY_EXTERN_C_END

#endif
