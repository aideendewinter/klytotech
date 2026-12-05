/* Klytotech settings — internal structures shared by the settings_*.c files. */
#ifndef KLY_SETTINGS_INTERNAL_H
#define KLY_SETTINGS_INTERNAL_H

#include "kly/log.h"
#include "kly/mem.h"
#include "kly/settings.h"

typedef struct Setting {
    KlySettingDesc d;         /* strings and options owned (copied at registration) */
    KlySettingOption *options;
    KlyTypeId rtype;
    uint32_t category;
    double value;             /* chosen */
    double applied;           /* what the engine runs with */
    bool pending;             /* in pending[d.apply] */
} Setting;

typedef KlyVec(uint32_t) SettingIdxVec;

typedef struct SettingCallback {
    uint32_t handle;
    char *prefix;
    KlySettingChangeFn fn;    /* NULL once removed */
    void *user;
} SettingCallback;

typedef struct SettingCapEntry {
    char *name;
    int64_t value;
} SettingCapEntry;

struct KlySettings {
    KlyTypeRegistry *types;
    KlyVec(Setting) settings;
    KlyMap index;             /* hash(key) -> index (verified by strcmp) */
    KlyVec(char *) categories;
    KlyVec(SettingCapEntry) caps;
    KlyPreset preset;
    bool touched;             /* any value or preset chosen since the last reset */
    uint64_t revision;        /* kly_settings_revision */
    KlyVec(SettingCallback) callbacks;
    uint32_t next_handle;
    uint32_t dispatching;
    SettingIdxVec pending[KLY_APPLY_COUNT];
};

#endif
