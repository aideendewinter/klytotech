/* Klytotech modules — internal structures shared by the module_*.c files. */
#ifndef KLY_MODULE_INTERNAL_H
#define KLY_MODULE_INTERNAL_H

#include "kly/module.h"

typedef KlyVec(KlyId) ModIdVec;

/* A system a types-only load asked for (recorded, never registered). */
typedef struct ModSystemInfo {
    char *name;
    KlyPhase phase;
    bool main_thread;
} ModSystemInfo;
typedef KlyVec(ModSystemInfo) ModSystemVec;

typedef struct Module {
    KlyModuleCtx ctx;           /* address is stable: modules hold &ctx */
    KlyModuleHost *host;
    char *name;
    char *lib_path;
    KlyDynLib *lib;
    KlyModuleEntryFn load_fn, unload_fn;
    bool open;
    uint32_t system_count;      /* systems registered by the current load */
    ModSystemVec systems;       /* types-only host: what the current load asked for */
    ModSystemVec loading_system_info;
    ModIdVec components;        /* registered by the current load, in order */
    /* Bookkeeping of the load in progress (filled by the API wrappers). */
    ModIdVec loading_components;
    uint32_t loading_systems;
    uint32_t loading_migrated;
    /* zone generators of the current load: registry ids and names */
    KlyVec(uint32_t) generators;
    KlyVec(char *) generator_names;
    /* queued reload */
    bool pending;
    char *pending_path;
    KlyStrBuf pending_output;
    uint64_t pending_build_ns;
} Module;

typedef KlyVec(Module *) ModulePtrVec;
typedef KlyVec(KlyModuleReport) ModReportVec;

struct KlyModuleHost {
    KlyEcs *ecs;
    void *user;
    uint32_t first_id;
    bool types_only;
    struct KlyZoneGenRegistry *zonegen;
    ModulePtrVec modules;       /* index = module_id - first_id; NULL when closed */
    ModReportVec reports;
    KlyQuery *name_query;       /* lazily created, for entity_lookup */
};

#endif
