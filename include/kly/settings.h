/* Klytotech — the settings registry.
 *
 * Every graphics (and input, audio, ...) option is a registered setting, so
 * scripts can read and change any of them and a game can show them in its
 * options menu without extra code. A setting has:
 *
 *   key          "render.shadows.quality" (stable; used in settings.user)
 *   type         bool, int, float or enum, each backed by a reflected type
 *   range        min / max / step (int, float); options (enum)
 *   default      and, optionally, a value per quality preset
 *                (Low, Medium, High, Ultra; Custom once anything diverges)
 *   apply cost   immediate, next frame with a pipeline rebuild, or restart
 *   capability   hardware check: unsupported settings and enum options are
 *                hidden and can't be selected; `cap_max` clamps the range
 *   UI data      category, label, description, units
 *
 * Values: kly_setting_get returns the chosen value; the engine reads the
 * *applied* value (kly_setting_applied). Immediate settings apply on set.
 * Others wait in a pending queue per apply cost until the engine calls
 * kly_settings_apply_pending (the renderer at the next frame; startup for
 * restart settings). Change callbacks fire when an applied value changes.
 *
 * settings.user is KDL, written deterministically: the preset plus every
 * value that differs from what the preset (or the default) gives, sorted by
 * key. Enum values are stored by option name, so options can be reordered.
 *
 * Main thread only. */
#ifndef KLY_SETTINGS_H
#define KLY_SETTINGS_H

#include "kdl.h"
#include "reflect.h"

KLY_EXTERN_C_BEGIN

typedef struct KlySettings KlySettings;

typedef enum KlySettingType {
    KLY_SETTING_BOOL,
    KLY_SETTING_INT,
    KLY_SETTING_FLOAT,
    KLY_SETTING_ENUM,
} KlySettingType;

typedef enum KlySettingApply {
    KLY_APPLY_IMMEDIATE,
    KLY_APPLY_NEXT_FRAME,   /* next frame, with a pipeline rebuild */
    KLY_APPLY_RESTART,
    KLY_APPLY_COUNT,
} KlySettingApply;

typedef enum KlyPreset {
    KLY_PRESET_LOW,
    KLY_PRESET_MEDIUM,
    KLY_PRESET_HIGH,
    KLY_PRESET_ULTRA,
    KLY_PRESET_CUSTOM,
} KlyPreset;
#define KLY_PRESET_LEVELS 4

const char *kly_preset_name(KlyPreset p);   /* "low" ... "custom" */
bool kly_preset_from_name(const char *name, KlyPreset *out);

typedef struct KlySettingOption {
    const char *name;   /* stored in settings.user */
    const char *label;  /* shown to players */
    const char *cap;    /* capability required, or NULL */
} KlySettingOption;

/* Values travel as doubles: bools 0/1, ints, floats, enum option indices. */
typedef struct KlySettingDesc {
    const char *key;
    const char *label;
    const char *description;
    const char *category;
    const char *units;                 /* "deg", "m", "%", or NULL */
    KlySettingType type;
    double min, max, step;             /* int and float */
    const KlySettingOption *options;   /* enum (copied) */
    uint32_t option_count;
    double default_value;
    bool has_presets;
    double presets[KLY_PRESET_LEVELS]; /* Low, Medium, High, Ultra */
    KlySettingApply apply;
    const char *cap;                   /* capability the setting needs, or NULL */
    const char *cap_max;               /* capability whose value caps `max`, or NULL */
} KlySettingDesc;

/* Hardware capabilities, supplied by the caller (the RHI, the platform).
 * A flag capability is present with value >= 1. */
typedef struct KlySettingCap {
    const char *name;
    int64_t value;
} KlySettingCap;

KlySettings *kly_settings_create(void);
void kly_settings_destroy(KlySettings *s);

/* Registers a setting; false if the key exists or the description is bad. */
bool kly_settings_register(KlySettings *s, const KlySettingDesc *desc);
/* The full v1 engine table (Display, Anti-aliasing, Detail, Lighting,
 * Post-process, Portals, World shifts, Audio). Audio holds
 * "audio.master_volume" (0-100 %, default 100): the runtime's mixer master
 * bus (kly/audio.h KLY_AUDIO_MASTER), presentation only. */
void kly_settings_register_engine_defaults(KlySettings *s);

/* Replaces the capability set. Values that became unsupported or out of
 * range are corrected (and applied like any change). */
void kly_settings_set_caps(KlySettings *s, const KlySettingCap *caps, uint32_t count);
int64_t kly_settings_cap(const KlySettings *s, const char *name, int64_t dflt);

/* ---- values ---- */

bool kly_setting_get(const KlySettings *s, const char *key, double *out);
/* Clamps to the range (rounding ints, snapping to `step`). False for an
 * unknown key, an unsupported setting or option, or a non-finite value. */
bool kly_setting_set(KlySettings *s, const char *key, double value);
bool kly_setting_applied(const KlySettings *s, const char *key, double *out);

bool kly_setting_get_bool(const KlySettings *s, const char *key);
int64_t kly_setting_get_int(const KlySettings *s, const char *key);
double kly_setting_get_float(const KlySettings *s, const char *key);
const char *kly_setting_get_enum(const KlySettings *s, const char *key); /* option name */
bool kly_setting_set_bool(KlySettings *s, const char *key, bool v);
bool kly_setting_set_int(KlySettings *s, const char *key, int64_t v);
bool kly_setting_set_float(KlySettings *s, const char *key, double v);
bool kly_setting_set_enum(KlySettings *s, const char *key, const char *option);
/* Back to defaults (and the default preset, Custom unless one was applied). */
void kly_settings_reset(KlySettings *s);

/* ---- presets ---- */

/* "low", "medium", "high", "ultra" (case-insensitive); "custom" only marks
 * the preset. Setting any preset-controlled value afterwards switches the
 * preset to Custom. */
bool kly_settings_apply_preset(KlySettings *s, const char *name);
KlyPreset kly_settings_preset(const KlySettings *s);
/* Changes whenever a chosen value or the preset changes (what
 * settings.user stores): a host saves when it moved. */
uint64_t kly_settings_revision(const KlySettings *s);

/* ---- change callbacks and pending changes ---- */

typedef void (*KlySettingChangeFn)(KlySettings *s, const char *key, double old_value, double new_value,
                                   void *user);
/* Fires when the applied value of a setting whose key starts with `prefix`
 * (NULL or "" = all) changes. Returns a handle (> 0). */
uint32_t kly_settings_on_change(KlySettings *s, const char *prefix, KlySettingChangeFn fn, void *user);
void kly_settings_remove_callback(KlySettings *s, uint32_t handle);

/* Changes waiting for their apply cost, in the order they were made. */
uint32_t kly_settings_pending_count(const KlySettings *s, KlySettingApply cost);
const char *kly_settings_pending_key(const KlySettings *s, KlySettingApply cost, uint32_t i);
/* Applies the changes waiting for `cost`; returns how many applied (a
 * non-zero result for NEXT_FRAME means pipelines must be rebuilt). */
uint32_t kly_settings_apply_pending(KlySettings *s, KlySettingApply cost);

/* ---- settings.user ---- */

void kly_settings_write_kdl(const KlySettings *s, KlyStrBuf *out);
/* Unknown keys and bad values are skipped with a warning. Returns false only
 * if the text isn't valid KDL. Changes go through the pending queues. */
bool kly_settings_read_kdl(KlySettings *s, KlyStr text, KlyStrBuf *warnings);
bool kly_settings_save_user(const KlySettings *s, const char *path);
bool kly_settings_load_user(KlySettings *s, const char *path, KlyStrBuf *warnings);

/* ---- description for options screens ---- */

typedef struct KlySettingInfo {
    const char *key, *label, *description, *category, *units;
    KlySettingType type;
    KlyTypeId reflect_type;      /* in kly_settings_types(s) */
    double min, max, step;       /* max already capped by cap_max */
    double default_value;
    uint32_t option_count;
    KlySettingApply apply;
    bool preset_controlled;
    bool supported;              /* false = hide it */
} KlySettingInfo;

typedef struct KlySettingOptionInfo {
    const char *name, *label;
    bool supported;
} KlySettingOptionInfo;

KlyTypeRegistry *kly_settings_types(KlySettings *s);
uint32_t kly_settings_count(const KlySettings *s);
int32_t kly_settings_find(const KlySettings *s, const char *key);   /* -1 if unknown */
bool kly_settings_info(const KlySettings *s, uint32_t index, KlySettingInfo *out);
bool kly_settings_option(const KlySettings *s, uint32_t index, uint32_t option, KlySettingOptionInfo *out);
/* Categories in a stable order (first registration). */
uint32_t kly_settings_category_count(const KlySettings *s);
const char *kly_settings_category(const KlySettings *s, uint32_t i);
/* Supported settings of a category in registration order; returns the total. */
uint32_t kly_settings_visible(const KlySettings *s, uint32_t category, uint32_t *indices, uint32_t cap);
/* The whole visible registry as KDL (categories, settings, options), for
 * tools and data-driven options screens. Deterministic. */
void kly_settings_describe(const KlySettings *s, KlyKdlDoc *doc);

KLY_EXTERN_C_END

#endif
