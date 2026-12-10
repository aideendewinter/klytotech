/* Klytotech editor — project and world settings.
 *
 * Project Settings: the project's title and version (project.kproj's
 * `project` node; the folder keeps its name), the start zone with "Play
 * from here", the game modules, the player's character, the content the
 * project allows, the worlds (New World, delete, display names) and the
 * world pairs. World Settings: a world's seed, cell size, overlap, HLOD
 * levels and tileset. Everything edits the project in memory through the
 * undo stack; the files are the editor's own serializations (ed_files.c),
 * so Save writes exactly the files whose text changed.
 *
 * Undo snapshots what a change touches: the project's settings
 * (ProjSnap) or the settings of one or two worlds (WorldSnap: two when a
 * paired world's cell size changes, as partners must match), and applies
 * the before or after state. New World and Delete World keep the world
 * itself: deleting detaches it from the project (kly_project_world_detach)
 * and undo attaches it again, so the world's zones and undo entries that
 * point at it stay valid. A deleted world's folder goes to .klyto/trash at
 * the next save. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/assets.h"
#include "kly/editor_undo.h"
#include "kly/editor_play.h"
#include "kly/editor_modules.h"
#include "kly/fs.h"
#include "kly/log.h"
#include "kly/physics.h"
#include "kly/render.h"
#include "kly/world.h"

#include <float.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- state ---- */

typedef struct WorldSnap {
    char key[KLY_WORLD_KEY_MAX + 1];
    char name[128];
    uint64_t seed;
    KlyIVec3 cell;
    float overlap;
    uint32_t hlod;
    char tileset[64];          /* "" = no tileset node */
    bool has_env;
    KlyEnvironmentDesc env;
    bool has_wind, has_ocean;  /* the `wind` and `ocean` nodes (ed_water.c) */
    KlyWindDesc wind;
    KlyOceanDesc ocean;
} WorldSnap;

typedef struct PairSnap {
    char a[KLY_WORLD_KEY_MAX + 1], b[KLY_WORLD_KEY_MAX + 1];
    bool lod;
} PairSnap;

typedef struct ProjSnap {
    char name[128], version[32];
    KlyZoneKey start;
    uint64_t player;
    KlyProjectContent content;
    KlyProjectStreaming streaming;
    KlyVec(char *) modules;
    KlyVec(PairSnap) pairs;
} ProjSnap;

struct EdSettings {
    char error[256];
    /* Project Settings text fields (committed when they lose focus) */
    char title[128], version[32], new_module[64];
    char module_edit[64];
    int32_t module_editing;
    /* Physics layers' names as typed (committed when a field loses focus) */
    char layer_names[KLY_LAYER_COUNT][KLY_PHYSICS_LAYER_NAME_MAX];
    /* Streaming fields as shown (effective values; committed when a field
     * loses focus) */
    double st_prediction, st_view, st_error, st_sse, st_fade;
    int64_t st_loads, st_full, st_prefetch, st_lod;
    /* New World form */
    bool nw_open;
    char nw_key[KLY_WORLD_KEY_MAX + 1], nw_name[128], nw_tileset[64];
    int64_t nw_seed, nw_cell[3], nw_hlod;
    double nw_overlap;
    /* the world whose bin button was pressed: waiting for its confirmation */
    char delete_ask[KLY_WORLD_KEY_MAX + 1];
    /* the world World Settings and Environment edit ("" = the active one) */
    char world[KLY_WORLD_KEY_MAX + 1];
    char world_name[128];
    /* pair form */
    char pair_a[KLY_WORLD_KEY_MAX + 1], pair_b[KLY_WORLD_KEY_MAX + 1];
    bool pair_lod;
    /* deleted worlds whose folders go to the trash at the next save */
    KlyVec(char *) deleted;
    /* a gesture's world edit */
    bool editing;
    uint32_t edit_count;
    WorldSnap edit_before[2];
    /* tileset names (tilesets/), rescanned now and then */
    KlyVec(char *) tilesets;
    uint64_t tilesets_frame;
    /* an asset field's candidates (indices into the asset database) */
    KlyEditor *pick_ed;
    KlyVec(uint32_t) pick;
};

EdSettings *ed_settings_state(KlyEditor *ed) {
    if (!ed->settings) {
        ed->settings = KLY_NEW(EdSettings);
        ed->settings->module_editing = -1;
        ed->settings->nw_cell[0] = 128, ed->settings->nw_cell[1] = 64, ed->settings->nw_cell[2] = 128;
        ed->settings->nw_overlap = 16, ed->settings->nw_hlod = 4;
    }
    return ed->settings;
}

static void strs_free(KlyVec(char *) *v) {
    kly_vec_foreach(char *, s, v) kly_free(*s);
    kly_vec_free(v);
}

void ed_settings_free(KlyEditor *ed) {
    EdSettings *s = ed->settings;
    if (!s) return;
    strs_free((void *)&s->deleted);
    strs_free((void *)&s->tilesets);
    kly_vec_free(&s->pick);
    kly_free(s);
    ed->settings = NULL;
}

void ed_settings_fail(KlyEditor *ed, const char *fmt, ...) {
    EdSettings *s = ed_settings_state(ed);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s->error, sizeof s->error, fmt, ap);
    va_end(ap);
}

static void ok_clear(KlyEditor *ed) { ed_settings_state(ed)->error[0] = 0; }

const char *kly_editor_settings_error(const KlyEditor *ed) { return ed->settings ? ed->settings->error : ""; }

KlyWorld *ed_settings_world(KlyEditor *ed) {
    if (!ed->project) return NULL;
    EdSettings *s = ed_settings_state(ed);
    KlyWorld *w = s->world[0] ? kly_project_world(ed->project, s->world) : NULL;
    return w ? w : ed->zones.world;
}

/* ---- project snapshots ---- */

static void proj_free(ProjSnap *p) {
    strs_free((void *)&p->modules);
    kly_vec_free(&p->pairs);
}

static void proj_take(KlyEditor *ed, ProjSnap *p) {
    memset(p, 0, sizeof *p);
    KlyProject *pr = ed->project;
    snprintf(p->name, sizeof p->name, "%s", kly_project_name(pr));
    snprintf(p->version, sizeof p->version, "%s", kly_project_version(pr));
    p->start = kly_project_start_zone(pr);
    p->player = kly_project_player_character(pr);
    p->content = kly_project_content(pr);
    p->streaming = kly_project_streaming(pr);
    for (uint32_t i = 0; i < kly_project_module_count(pr); i++) kly_vec_push(&p->modules, kly_strdup(kly_project_module(pr, i)));
    for (uint32_t i = 0; i < kly_project_pair_count(pr); i++) {
        KlyWorldPair wp = kly_project_pair(pr, i);
        PairSnap ps = { .lod = wp.mirror_lod };
        snprintf(ps.a, sizeof ps.a, "%s", wp.a);
        snprintf(ps.b, sizeof ps.b, "%s", wp.b);
        kly_vec_push(&p->pairs, ps);
    }
}

static bool proj_equal(const ProjSnap *a, const ProjSnap *b) {
    if (strcmp(a->name, b->name) || strcmp(a->version, b->version) || a->start != b->start || a->player != b->player ||
        a->content.nudity != b->content.nudity || a->content.young_ages != b->content.young_ages ||
        a->content.underwear != b->content.underwear ||
        memcmp(&a->streaming, &b->streaming, sizeof a->streaming) != 0 ||
        a->modules.len != b->modules.len || a->pairs.len != b->pairs.len)
        return false;
    for (uint32_t i = 0; i < a->modules.len; i++)
        if (strcmp(a->modules.data[i], b->modules.data[i])) return false;
    for (uint32_t i = 0; i < a->pairs.len; i++)
        if (strcmp(a->pairs.data[i].a, b->pairs.data[i].a) || strcmp(a->pairs.data[i].b, b->pairs.data[i].b) ||
            a->pairs.data[i].lod != b->pairs.data[i].lod)
            return false;
    return true;
}

static void proj_apply(KlyEditor *ed, const ProjSnap *p) {
    KlyProject *pr = ed->project;
    kly_project_set_name(pr, p->name);
    kly_project_set_version(pr, p->version);
    kly_project_set_start_zone(pr, p->start);
    kly_project_set_player_character(pr, p->player);
    kly_project_set_content(pr, p->content);
    kly_project_set_streaming(pr, &p->streaming);
    while (kly_project_module_count(pr)) kly_project_remove_module(pr, 0);
    kly_vec_foreach(char *, m, &p->modules) kly_project_add_module(pr, *m);
    while (kly_project_pair_count(pr)) kly_project_unpair_world(pr, kly_project_pair(pr, 0).a);
    kly_vec_foreach(const PairSnap, ps, &p->pairs) kly_project_pair_worlds(pr, ps->a, ps->b, ps->lod);
    ed_title_update(ed);
}

typedef struct ProjCmd {
    KlyEditor *ed;
    ProjSnap before, after;
} ProjCmd;
static void proj_cmd_undo(void *d) { ProjCmd *c = d; proj_apply(c->ed, &c->before); }
static void proj_cmd_redo(void *d) { ProjCmd *c = d; proj_apply(c->ed, &c->after); }
static void proj_cmd_free(void *d) {
    ProjCmd *c = d;
    proj_free(&c->before);
    proj_free(&c->after);
    kly_free(c);
}

/* One undo step from `before` to the project as it is now (nothing when
 * equal); takes before. */
static void proj_commit(KlyEditor *ed, ProjSnap *before, const char *label) {
    ProjCmd *c = KLY_NEW(ProjCmd);
    c->ed = ed;
    c->before = *before;
    memset(before, 0, sizeof *before);
    proj_take(ed, &c->after);
    if (proj_equal(&c->before, &c->after)) {
        proj_cmd_free(c);
        return;
    }
    ed_title_update(ed);
    kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = label, .redo = proj_cmd_redo, .undo = proj_cmd_undo,
                                                   .free = proj_cmd_free, .data = c });
}

/* ---- world snapshots ---- */

static const KlyKdlNode *extras_node(KlyWorld *w, const char *name) { return kly_kdl_child(&kly_world_extras(w)->root, name); }

static void env_text(const KlyEnvironmentDesc *e, KlyStrBuf *out) {
    KlyKdlDoc d;
    kly_kdl_init(&d);
    kly_environment_write(e, &d, NULL);
    kly_kdl_write(&d.root, out);
    kly_kdl_free(&d);
}

static bool env_same(const KlyEnvironmentDesc *a, const KlyEnvironmentDesc *b) {
    KlyStrBuf ta = { 0 }, tb = { 0 };
    env_text(a, &ta);
    env_text(b, &tb);
    bool same = ta.len == tb.len && memcmp(ta.data, tb.data, ta.len) == 0;
    kly_sb_free(&ta);
    kly_sb_free(&tb);
    return same;
}

static void world_take(KlyWorld *w, WorldSnap *s) {
    memset(s, 0, sizeof *s);
    snprintf(s->key, sizeof s->key, "%s", kly_world_key(w));
    snprintf(s->name, sizeof s->name, "%s", kly_world_display_name(w));
    s->seed = kly_world_seed(w);
    s->cell = kly_world_cell_size(w);
    s->overlap = kly_world_overlap(w);
    s->hlod = kly_world_hlod_levels(w);
    kly_world_read_lock(w);
    const KlyKdlNode *tn = extras_node(w, "tileset");
    snprintf(s->tileset, sizeof s->tileset, "%s", tn ? kly_kdl_as_str(kly_kdl_get_arg(tn, 0), "") : "");
    const KlyKdlNode *en = extras_node(w, "environment");
    s->has_env = en != NULL;
    kly_environment_read(en, &s->env);
    kly_world_read_unlock(w);
    ed_world_read_water(w, &s->has_wind, &s->wind, &s->has_ocean, &s->ocean);
}

static bool world_equal(const WorldSnap *a, const WorldSnap *b) {
    return !strcmp(a->key, b->key) && !strcmp(a->name, b->name) && a->seed == b->seed && kly_iv3_eq(a->cell, b->cell) &&
           a->overlap == b->overlap && a->hlod == b->hlod && !strcmp(a->tileset, b->tileset) && a->has_env == b->has_env &&
           (!a->has_env || env_same(&a->env, &b->env)) && a->has_wind == b->has_wind &&
           (!a->has_wind || ed_wind_same(&a->wind, &b->wind)) && a->has_ocean == b->has_ocean &&
           (!a->has_ocean || ed_ocean_same(&a->ocean, &b->ocean));
}

static const char *const k_env_after[] = { "tileset" };

void ed_world_put_environment(KlyWorld *w, const KlyEnvironmentDesc *env) {
    if (!env) {
        kly_world_extras_set(w, "environment", NULL, NULL, 0);
        return;
    }
    KlyKdlDoc d;
    kly_kdl_init(&d);
    KlyKdlNode *n = kly_environment_write(env, &d, NULL);
    kly_world_extras_set(w, "environment", n, k_env_after, KLY_ARRAY_COUNT(k_env_after));
    kly_kdl_free(&d);
}

static void put_tileset(KlyWorld *w, const char *name) {
    if (!name || !name[0]) {
        kly_world_extras_set(w, "tileset", NULL, NULL, 0);
        return;
    }
    KlyKdlDoc d;
    kly_kdl_init(&d);
    KlyKdlNode *n = kly_kdl_add(&d, NULL, "tileset");
    kly_kdl_arg(&d, n, kly_kdl_str(&d, name));
    kly_world_extras_set(w, "tileset", n, NULL, 0);
    kly_kdl_free(&d);
}

/* Applies a snapshot to its world: only what differs is touched (an
 * environment the user never edited keeps its text). */
static void world_apply(KlyEditor *ed, const WorldSnap *s) {
    KlyWorld *w = ed->project ? kly_project_world(ed->project, s->key) : NULL;
    if (!w) return;
    WorldSnap now;
    world_take(w, &now);
    if (strcmp(now.name, s->name)) kly_world_set_display_name(w, s->name);
    if (now.seed != s->seed) kly_world_set_seed(w, s->seed);
    if (!kly_iv3_eq(now.cell, s->cell)) {
        kly_world_set_overlap(w, 0.0f); /* the new size may be smaller than the overlap allows */
        kly_world_set_cell_size(w, s->cell);
        ed_terrain_forget_world(ed, w); /* its tiles' columns are cell sized */
    }
    if (kly_world_overlap(w) != s->overlap) kly_world_set_overlap(w, s->overlap);
    if (now.hlod != s->hlod) kly_world_set_hlod_levels(w, s->hlod);
    if (strcmp(now.tileset, s->tileset)) put_tileset(w, s->tileset);
    if (now.has_env != s->has_env || (s->has_env && !env_same(&now.env, &s->env)))
        ed_world_put_environment(w, s->has_env ? &s->env : NULL);
    if (now.has_wind != s->has_wind || (s->has_wind && !ed_wind_same(&now.wind, &s->wind)))
        ed_world_put_wind(w, s->has_wind ? &s->wind : NULL);
    if (now.has_ocean != s->has_ocean || (s->has_ocean && !ed_ocean_same(&now.ocean, &s->ocean)))
        ed_world_put_ocean(w, s->has_ocean ? &s->ocean : NULL);
    if (!kly_iv3_eq(now.cell, s->cell) && ed->zones.world == w) /* residency and the viewport follow the new size */
        kly_editor_set_active_zone(ed, kly_world_key(w), ed->zones.anchor);
}

typedef struct WorldCmd {
    KlyEditor *ed;
    uint32_t n;
    WorldSnap before[2], after[2];
} WorldCmd;
static void world_cmd_undo(void *d) {
    WorldCmd *c = d;
    for (uint32_t i = 0; i < c->n; i++) world_apply(c->ed, &c->before[i]);
}
static void world_cmd_redo(void *d) {
    WorldCmd *c = d;
    for (uint32_t i = 0; i < c->n; i++) world_apply(c->ed, &c->after[i]);
}

static void world_push(KlyEditor *ed, const char *label, const WorldSnap *before, uint32_t n) {
    WorldCmd *c = KLY_NEW(WorldCmd);
    c->ed = ed;
    bool changed = false;
    for (uint32_t i = 0; i < n; i++) {
        c->before[i] = before[i];
        KlyWorld *w = kly_project_world(ed->project, before[i].key);
        if (w) world_take(w, &c->after[i]);
        else c->after[i] = before[i];
        changed |= !world_equal(&c->before[i], &c->after[i]);
    }
    c->n = n;
    if (!changed) {
        kly_free(c);
        return;
    }
    kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = label, .redo = world_cmd_redo, .undo = world_cmd_undo,
                                                   .free = kly_free, .data = c });
}

void ed_world_edit_begin(KlyEditor *ed, KlyWorld *w) {
    EdSettings *s = ed_settings_state(ed);
    if (s->editing || !w) return;
    s->editing = true;
    s->edit_count = 1;
    world_take(w, &s->edit_before[0]);
    KlyWorld *partner = kly_project_world_partner(ed->project, w, NULL);
    if (partner) world_take(partner, &s->edit_before[s->edit_count++]);
}

bool ed_world_edit_active(const KlyEditor *ed) { return ed->settings && ed->settings->editing; }

void ed_world_edit_end(KlyEditor *ed, const char *label) {
    EdSettings *s = ed_settings_state(ed);
    if (!s->editing) return;
    s->editing = false;
    world_push(ed, label, s->edit_before, s->edit_count);
}

/* Validates and applies a desc to a world (and its partner's cell size),
 * as one undo step. */
static bool world_set(KlyEditor *ed, KlyWorld *w, const KlyEditorWorldDesc *d, const char *label) {
    if (!kly_world_cell_size_valid(d->cell_size)) {
        ed_settings_fail(ed, "Cell sides must be powers of two from 1 to 65536 m");
        return false;
    }
    int32_t smallest = KLY_MIN(d->cell_size.x, KLY_MIN(d->cell_size.y, d->cell_size.z));
    if (!(d->overlap_m >= 0.0f) || d->overlap_m > (float)smallest * 0.5f) {
        ed_settings_fail(ed, "The overlap must be between 0 and half the smallest cell side (%g m)", (double)smallest * 0.5);
        return false;
    }
    if (d->hlod_levels < 1 || d->hlod_levels > 16) {
        ed_settings_fail(ed, "HLOD levels must be 1 to 16");
        return false;
    }
    KlyWorld *partner = kly_project_world_partner(ed->project, w, NULL);
    if (partner && kly_world_overlap(partner) > (float)smallest * 0.5f) {
        ed_settings_fail(ed, "%s is paired with %s, whose overlap (%g m) is too large for that cell size", kly_world_key(w),
                         kly_world_key(partner), (double)kly_world_overlap(partner));
        return false;
    }
    WorldSnap before[2];
    uint32_t n = 0;
    world_take(w, &before[n++]);
    if (partner) world_take(partner, &before[n++]);
    WorldSnap after = before[0];
    snprintf(after.name, sizeof after.name, "%s", d->name && d->name[0] ? d->name : kly_world_key(w));
    after.seed = d->seed;
    after.cell = d->cell_size;
    after.overlap = d->overlap_m;
    after.hlod = d->hlod_levels;
    snprintf(after.tileset, sizeof after.tileset, "%s", d->tileset ? d->tileset : "");
    world_apply(ed, &after);
    if (partner && !kly_iv3_eq(kly_world_cell_size(partner), d->cell_size)) {
        WorldSnap pa = before[1];
        pa.cell = d->cell_size;
        world_apply(ed, &pa);
    }
    world_push(ed, label, before, n);
    ok_clear(ed);
    return true;
}

void kly_editor_world_desc_default(KlyEditorWorldDesc *out) {
    *out = (KlyEditorWorldDesc){ .cell_size = { 128, 64, 128 }, .overlap_m = 16.0f, .hlod_levels = 4 };
}

bool kly_editor_world_desc(KlyEditor *ed, const char *key, KlyEditorWorldDesc *out) {
    KlyWorld *w = ed->project && key ? kly_project_world(ed->project, key) : NULL;
    if (!w) return false;
    static WorldSnap s; /* the strings' storage */
    world_take(w, &s);
    *out = (KlyEditorWorldDesc){ .key = kly_world_key(w), .name = s.name, .seed = s.seed, .cell_size = s.cell,
                                 .overlap_m = s.overlap, .hlod_levels = s.hlod, .tileset = s.tileset };
    return true;
}

bool kly_editor_set_world(KlyEditor *ed, const char *key, const KlyEditorWorldDesc *d) {
    KlyWorld *w = ed->project && key ? kly_project_world(ed->project, key) : NULL;
    if (!w || !d) {
        ed_settings_fail(ed, "No world \"%s\"", key ? key : "");
        return false;
    }
    return world_set(ed, w, d, "World settings");
}

/* ---- worlds: new, delete ---- */

static void world_rel_dir(KlyEditor *ed, const char *key, KlyStrBuf *out) {
    kly_sb_clear(out);
    kly_sb_appendf(out, "%s/worlds/%s", ed->root, key);
}

static bool deleted_has(EdSettings *s, const char *key, bool remove) {
    for (uint32_t i = 0; i < s->deleted.len; i++)
        if (!strcmp(s->deleted.data[i], key)) {
            if (remove) {
                kly_free(s->deleted.data[i]);
                kly_vec_remove_at(&s->deleted, i);
            }
            return true;
        }
    return false;
}

void ed_world_leave(KlyEditor *ed, KlyWorld *w) {
    if (ed->zones.world == w) {
        KlyWorld *other = NULL;
        for (uint32_t i = 0; i < kly_project_world_count(ed->project) && !other; i++)
            if (kly_project_world_at(ed->project, i) != w) other = kly_project_world_at(ed->project, i);
        if (other) {
            KlyZoneKey start = kly_project_start_zone(ed->project);
            KlyWorld *sw = NULL;
            KlyIVec3 cell = kly_iv3(0, 0, 0);
            if (start && kly_project_zone_resolve(ed->project, start, &sw) && sw == other) cell = kly_world_zone_anchor(other, start);
            else if (kly_world_zone_count(other)) cell = kly_world_zone_anchor(other, kly_world_zone_at(other, 0));
            kly_editor_set_active_zone(ed, kly_world_key(other), cell);
        }
    }
    ed_terrain_forget_world(ed, w);
    EdSettings *s = ed_settings_state(ed);
    if (!strcmp(s->world, kly_world_key(w))) s->world[0] = 0;
}

typedef struct LinkSnap {
    KlyZoneKey from, to;
    uint8_t level;
} LinkSnap;

typedef struct WorldLifeCmd {
    KlyEditor *ed;
    KlyWorld *w;
    uint32_t index;
    bool attached;             /* the world is in the project now */
    bool is_delete;
    ProjSnap proj;             /* delete: the project before (pairs, start zone) */
    KlyVec(LinkSnap) links;    /* delete: other worlds' links into it */
    KlyZoneKey active;         /* new: the zone active before */
    char active_world[KLY_WORLD_KEY_MAX + 1];
} WorldLifeCmd;

static void life_attach(WorldLifeCmd *c) {
    KlyEditor *ed = c->ed;
    if (c->attached) return;
    kly_project_world_attach(ed->project, c->w, c->index);
    c->attached = true;
    deleted_has(ed_settings_state(ed), kly_world_key(c->w), true);
    if (c->is_delete) {
        proj_apply(ed, &c->proj);
        kly_vec_foreach(LinkSnap, l, &c->links) kly_project_edge_set(ed->project, l->from, l->to, (KlyEdgeLevel)l->level);
    } else {
        kly_editor_set_active_zone(ed, kly_world_key(c->w), kly_iv3(0, 0, 0));
    }
}

static void life_detach(WorldLifeCmd *c) {
    KlyEditor *ed = c->ed;
    if (!c->attached) return;
    ed_world_leave(ed, c->w);
    if (!c->is_delete && c->active_world[0] && kly_project_world(ed->project, c->active_world)) {
        KlyWorld *aw = kly_project_world(ed->project, c->active_world);
        kly_editor_set_active_zone(ed, c->active_world, kly_world_zone_exists(aw, c->active) ? kly_world_zone_anchor(aw, c->active) : ed->zones.anchor);
    }
    kly_project_world_detach(ed->project, kly_world_key(c->w));
    c->attached = false;
    EdSettings *s = ed_settings_state(ed);
    if (!deleted_has(s, kly_world_key(c->w), false)) kly_vec_push(&s->deleted, kly_strdup(kly_world_key(c->w)));
}

static void life_undo(void *d) {
    WorldLifeCmd *c = d;
    if (c->is_delete) life_attach(c);
    else life_detach(c);
}
static void life_redo(void *d) {
    WorldLifeCmd *c = d;
    if (c->is_delete) life_detach(c);
    else life_attach(c);
}
static void life_free(void *d) {
    WorldLifeCmd *c = d;
    if (!c->attached) kly_world_destroy_detached(c->w);
    proj_free(&c->proj);
    kly_vec_free(&c->links);
    kly_free(c);
}

static bool key_ok(KlyEditor *ed, const char *key) {
    if (!key || !kly_world_key_valid(kly_str(key))) {
        ed_settings_fail(ed, "A world key starts with a letter and uses letters, digits, - and _ (at most %d)", KLY_WORLD_KEY_MAX);
        return false;
    }
    if (kly_project_world(ed->project, key)) {
        ed_settings_fail(ed, "The project already has a world \"%s\"", key);
        return false;
    }
    KlyStrBuf dir = { 0 };
    world_rel_dir(ed, key, &dir);
    bool on_disk = kly_fs_exists(kly_sb_cstr(&dir)) && !deleted_has(ed_settings_state(ed), key, false);
    if (on_disk) ed_settings_fail(ed, "worlds/%s already exists on disk", key);
    kly_sb_free(&dir);
    return !on_disk;
}

bool kly_editor_new_world(KlyEditor *ed, const KlyEditorWorldDesc *d) {
    if (!ed->project || !d) return false;
    if (!key_ok(ed, d->key)) return false;
    if (!kly_world_cell_size_valid(d->cell_size)) {
        ed_settings_fail(ed, "Cell sides must be powers of two from 1 to 65536 m");
        return false;
    }
    int32_t smallest = KLY_MIN(d->cell_size.x, KLY_MIN(d->cell_size.y, d->cell_size.z));
    if (!(d->overlap_m >= 0.0f) || d->overlap_m > (float)smallest * 0.5f) {
        ed_settings_fail(ed, "The overlap must be between 0 and half the smallest cell side (%g m)", (double)smallest * 0.5);
        return false;
    }
    if (d->hlod_levels < 1 || d->hlod_levels > 16) {
        ed_settings_fail(ed, "HLOD levels must be 1 to 16");
        return false;
    }
    KlyWorld *w = kly_project_world_create(ed->project, &(KlyWorldDesc){ .key = d->key,
                                                                          .display_name = d->name && d->name[0] ? d->name : d->key,
                                                                          .cell_size = d->cell_size,
                                                                          .overlap_m = d->overlap_m > 0 ? d->overlap_m : -1.0f,
                                                                          .seed = d->seed, .hlod_levels = d->hlod_levels });
    if (!w) {
        ed_settings_fail(ed, "Could not create world \"%s\" (see the console)", d->key);
        return false;
    }
    if (d->tileset && d->tileset[0]) put_tileset(w, d->tileset);
    /* Held detached by its command; attaching it is the redo. */
    kly_project_world_detach(ed->project, d->key);
    WorldLifeCmd *c = KLY_NEW(WorldLifeCmd);
    c->ed = ed;
    c->w = w;
    c->index = kly_project_world_count(ed->project);
    c->active = ed->zones.active;
    if (ed->zones.world) snprintf(c->active_world, sizeof c->active_world, "%s", kly_world_key(ed->zones.world));
    life_attach(c);
    kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = "New world", .redo = life_redo, .undo = life_undo, .free = life_free, .data = c });
    ok_clear(ed);
    ed_toast(ed, KUI_ICON_GLOBE " New world %s", d->key);
    return true;
}

bool kly_editor_delete_world(KlyEditor *ed, const char *key) {
    KlyWorld *w = ed->project && key ? kly_project_world(ed->project, key) : NULL;
    if (!w) {
        ed_settings_fail(ed, "No world \"%s\"", key ? key : "");
        return false;
    }
    if (kly_project_world_count(ed->project) < 2) {
        ed_settings_fail(ed, "A project needs at least one world");
        return false;
    }
    if (ed_play_running(ed)) {
        ed_settings_fail(ed, "Stop the play session first");
        return false;
    }
    if (ed->zones.world == w) {
        uint32_t dirty = 0;
        kly_vec_foreach(EdResident, r, &ed->zones.resident) dirty += r->dirty;
        if (dirty) {
            ed_settings_fail(ed, "Save or undo the changes to %s's zones first", key);
            return false;
        }
    }
    WorldLifeCmd *c = KLY_NEW(WorldLifeCmd);
    c->ed = ed;
    c->w = w;
    c->is_delete = true;
    c->attached = true;
    for (uint32_t i = 0; i < kly_project_world_count(ed->project); i++)
        if (kly_project_world_at(ed->project, i) == w) c->index = i;
    proj_take(ed, &c->proj);
    /* Other worlds' authored links into it (they go with it). */
    for (uint32_t i = 0; i < kly_project_world_count(ed->project); i++) {
        KlyWorld *ow = kly_project_world_at(ed->project, i);
        if (ow == w) continue;
        for (uint32_t z = 0; z < kly_world_zone_count(ow); z++) {
            KlyZoneKey from = kly_world_zone_at(ow, z);
            KlyZoneEdgeVec edges = { 0 };
            if (kly_project_zone_edges(ed->project, from, &edges)) {
                kly_vec_foreach(KlyZoneEdge, e, &edges) {
                    KlyWorld *tw = NULL;
                    if ((e->sources & (KLY_EDGE_OVERRIDE | KLY_EDGE_EXPLICIT)) && kly_project_zone_resolve(ed->project, e->to, &tw) && tw == w)
                        kly_vec_push(&c->links, ((LinkSnap){ from, e->to, (uint8_t)e->level }));
                }
            }
            kly_vec_free(&edges);
        }
    }
    life_detach(c);
    kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = "Delete world", .redo = life_redo, .undo = life_undo, .free = life_free, .data = c });
    ok_clear(ed);
    ed_toast(ed, KUI_ICON_TRASH " Deleted world %s (its folder goes to .klyto/trash when you save)", key);
    return true;
}

void ed_settings_flush_deleted(KlyEditor *ed) {
    EdSettings *s = ed->settings;
    if (!s || !ed->project) return;
    for (uint32_t i = 0; i < s->deleted.len;) {
        const char *key = s->deleted.data[i];
        if (kly_project_world(ed->project, key)) {
            i++;
            continue;
        }
        KlyStrBuf dir = { 0 }, trash = { 0 };
        world_rel_dir(ed, key, &dir);
        if (kly_fs_is_dir(kly_sb_cstr(&dir))) {
            kly_sb_appendf(&trash, "%s/.klyto/trash", ed->root);
            kly_fs_mkdirs(kly_sb_cstr(&trash));
            uint32_t n = 0;
            do {
                kly_sb_clear(&trash);
                kly_sb_appendf(&trash, "%s/.klyto/trash/worlds-%s-%u", ed->root, key, n++);
            } while (kly_fs_exists(kly_sb_cstr(&trash)));
            if (kly_fs_rename(kly_sb_cstr(&dir), kly_sb_cstr(&trash))) kly_log_info("editor: moved worlds/%s to %s", key, ed_files_rel(ed, kly_sb_cstr(&trash)));
            else kly_log_warn("editor: could not move worlds/%s to the trash", key);
        }
        kly_sb_free(&dir);
        kly_sb_free(&trash);
        kly_free(s->deleted.data[i]);
        kly_vec_remove_at(&s->deleted, i);
    }
}

uint32_t ed_settings_deleted_count(KlyEditor *ed, KlyStrBuf *names) {
    EdSettings *s = ed->settings;
    uint32_t n = 0;
    for (uint32_t i = 0; s && ed->project && i < s->deleted.len; i++) {
        if (kly_project_world(ed->project, s->deleted.data[i])) continue;
        KlyStrBuf dir = { 0 };
        world_rel_dir(ed, s->deleted.data[i], &dir);
        if (kly_fs_is_dir(kly_sb_cstr(&dir))) {
            if (names) {
                if (names->len) kly_sb_append_char(names, '\n');
                kly_sb_appendf(names, "worlds/%s (deleted)", s->deleted.data[i]);
            }
            n++;
        }
        kly_sb_free(&dir);
    }
    return n;
}

/* ---- pairs ---- */

bool kly_editor_pair_worlds(KlyEditor *ed, const char *a, const char *b, bool mirror_lod) {
    if (!ed->project) return false;
    KlyWorld *wa = kly_project_world(ed->project, a ? a : ""), *wb = kly_project_world(ed->project, b ? b : "");
    if (!wa || !wb || wa == wb) {
        ed_settings_fail(ed, "Pick two different worlds to pair");
        return false;
    }
    if (!kly_iv3_eq(kly_world_cell_size(wa), kly_world_cell_size(wb))) {
        KlyIVec3 ca = kly_world_cell_size(wa), cb = kly_world_cell_size(wb);
        ed_settings_fail(ed, "Paired worlds must share a cell size (%s: %d x %d x %d, %s: %d x %d x %d)", a, ca.x, ca.y, ca.z, b,
                         cb.x, cb.y, cb.z);
        return false;
    }
    KlyWorld *pa = kly_project_world_partner(ed->project, wa, NULL), *pb = kly_project_world_partner(ed->project, wb, NULL);
    if (pa || pb) {
        ed_settings_fail(ed, "%s is already paired with %s", pa ? a : b, kly_world_key(pa ? pa : pb));
        return false;
    }
    ProjSnap before;
    proj_take(ed, &before);
    kly_project_pair_worlds(ed->project, a, b, mirror_lod);
    proj_commit(ed, &before, "Pair worlds");
    ok_clear(ed);
    return true;
}

bool kly_editor_unpair_world(KlyEditor *ed, const char *key) {
    if (!ed->project || !key) return false;
    ProjSnap before;
    proj_take(ed, &before);
    if (!kly_project_unpair_world(ed->project, key)) {
        proj_free(&before);
        ed_settings_fail(ed, "%s isn't paired", key);
        return false;
    }
    proj_commit(ed, &before, "Unpair worlds");
    ok_clear(ed);
    return true;
}

/* ---- project settings ---- */

static bool proj_edit(KlyEditor *ed, const char *label, void (*fn)(KlyEditor *, const void *), const void *arg) {
    if (!ed->project) return false;
    ProjSnap before;
    proj_take(ed, &before);
    fn(ed, arg);
    proj_commit(ed, &before, label);
    ok_clear(ed);
    return true;
}

static void set_title(KlyEditor *ed, const void *a) { kly_project_set_name(ed->project, a); }
static void set_version(KlyEditor *ed, const void *a) { kly_project_set_version(ed->project, a); }
static void set_start(KlyEditor *ed, const void *a) { kly_project_set_start_zone(ed->project, *(const KlyZoneKey *)a); }
static void set_player(KlyEditor *ed, const void *a) { kly_project_set_player_character(ed->project, *(const uint64_t *)a); }
static void set_content(KlyEditor *ed, const void *a) { kly_project_set_content(ed->project, *(const KlyProjectContent *)a); }

bool kly_editor_set_project_title(KlyEditor *ed, const char *title) {
    if (!title || !title[0]) {
        ed_settings_fail(ed, "The title can't be empty");
        return false;
    }
    return proj_edit(ed, "Project title", set_title, title);
}

bool kly_editor_set_project_version(KlyEditor *ed, const char *version) {
    if (!version || !version[0] || strchr(version, '"') || strchr(version, '\\')) {
        ed_settings_fail(ed, "The version can't be empty");
        return false;
    }
    return proj_edit(ed, "Project version", set_version, version);
}

bool kly_editor_set_start_zone(KlyEditor *ed, KlyZoneKey zone) {
    if (zone && (!ed->project || !kly_project_zone_resolve(ed->project, zone, NULL))) {
        ed_settings_fail(ed, "The start zone must be a zone of the project (create it first)");
        return false;
    }
    if (zone) zone = kly_project_zone_resolve(ed->project, zone, NULL);
    return proj_edit(ed, "Start zone", set_start, &zone);
}

bool kly_editor_set_player_character(KlyEditor *ed, uint64_t guid) {
    KlyAssetDb *db = ed->project ? kly_editor_assets(ed) : NULL;
    if (guid && db && !kly_assets_by_guid(db, guid)) {
        ed_settings_fail(ed, "No asset with GUID %llu", (unsigned long long)guid);
        return false;
    }
    return proj_edit(ed, "Player character", set_player, &guid);
}

bool kly_editor_set_project_content(KlyEditor *ed, bool nudity, bool young_ages) {
    if (!ed->project) return false;
    KlyProjectContent c = kly_project_content(ed->project);
    c.nudity = nudity, c.young_ages = young_ages;
    return proj_edit(ed, "Project content", set_content, &c);
}

bool kly_editor_set_project_underwear(KlyEditor *ed, bool underwear) {
    if (!ed->project) return false;
    KlyProjectContent c = kly_project_content(ed->project);
    c.underwear = underwear;
    return proj_edit(ed, "Project content", set_content, &c);
}

/* ---- physics layers (project.kproj's physics-layers) ---- */

void kly_editor_physics_layers(const KlyEditor *ed, KlyPhysicsLayers *out) {
    const KlyKdlNode *n = ed->project ? kly_kdl_child(&kly_project_extras(ed->project)->root, "physics-layers") : NULL;
    kly_physics_layers_read(out, n);
}

static void layers_put(KlyEditor *ed, const KlyPhysicsLayers *l) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    if (kly_physics_layers_write(l, &doc, &doc.root)) kly_project_extras_set(ed->project, "physics-layers", doc.root.first_child);
    else kly_project_extras_set(ed->project, "physics-layers", NULL);
    kly_kdl_free(&doc);
}

typedef struct LayersCmd {
    KlyEditor *ed;
    KlyPhysicsLayers before, after;
} LayersCmd;
static void layers_undo(void *d) { LayersCmd *c = d; layers_put(c->ed, &c->before); }
static void layers_redo(void *d) { LayersCmd *c = d; layers_put(c->ed, &c->after); }

bool kly_editor_set_physics_layers(KlyEditor *ed, const KlyPhysicsLayers *l) {
    if (!ed->project || !l) return false;
    for (uint32_t i = 0; i < KLY_LAYER_COUNT; i++) {
        if (!l->names[i][0]) {
            ed_settings_fail(ed, "A layer needs a name");
            return false;
        }
        for (uint32_t k = 0; k < i; k++)
            if (!strcmp(l->names[i], l->names[k])) {
                ed_settings_fail(ed, "Another layer is called %s", l->names[i]);
                return false;
            }
    }
    LayersCmd *c = KLY_NEW(LayersCmd);
    c->ed = ed;
    kly_editor_physics_layers(ed, &c->before);
    c->after = *l;
    if (!memcmp(&c->before, &c->after, sizeof c->before)) {
        kly_free(c);
        return true;
    }
    layers_put(ed, l);
    if (ed->undo)
        kly_undo_push(ed->undo, &(KlyUndoCommandDesc){ .label = "Physics layers", .redo = layers_redo, .undo = layers_undo,
                                                       .free = kly_free, .data = c });
    else kly_free(c);
    return true;
}

/* The section: game layers' names, then which pairs collide (a triangle of
 * checkboxes over the layers bodies use). */
static void physics_layers_section(KlyEditor *ed, EdSettings *s) {
    KlyPhysicsLayers l;
    kly_editor_physics_layers(ed, &l);
    kui_text_dim("Name the game layers; a Rigid Body's Layer and Collides With list them, and scripts find them with "
                 "kly_layer. Untick a pair so those layers never collide.");
    if (kui_props_begin("physics_layers")) {
        for (uint32_t i = KLY_LAYER_USER; i < KLY_LAYER_COUNT; i++) {
            char label[32], *buf = s->layer_names[i];
            snprintf(label, sizeof label, "Layer %u", i);
            if (!igIsAnyItemActive() || !buf[0]) snprintf(buf, sizeof s->layer_names[i], "%s", l.names[i]);
            kui_prop_text(label, buf, sizeof s->layer_names[i]);
            char an[48];
            snprintf(an, sizeof an, "physics.layer.%u", i);
            ed_kui_anchor(an);
            if (igIsItemDeactivatedAfterEdit() && strcmp(buf, l.names[i])) {
                KlyPhysicsLayers n = l;
                snprintf(n.names[i], sizeof n.names[i], "%s", buf);
                if (kly_editor_set_physics_layers(ed, &n)) l = n;
            }
        }
        kui_props_end();
    }
    /* the matrix: rows and columns Static .. User15 (Auto is no layer) */
    const uint32_t first = KLY_LAYER_STATIC;
    uint32_t cols = KLY_LAYER_COUNT - first + 1;
    if (igBeginTable("##layer_matrix", (int)cols, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_ScrollX, ed_v2(0, 0), 0)) {
        igTableNextRow(0, 0);
        for (uint32_t b = first; b < KLY_LAYER_COUNT; b++) {
            igTableSetColumnIndex((int)(b - first + 1));
            kui_text_dim("%.3s", l.names[b]);
            if (igIsItemHovered(0)) igSetTooltip("%s", l.names[b]);
        }
        for (uint32_t a = first; a < KLY_LAYER_COUNT; a++) {
            igTableNextRow(0, 0);
            igTableSetColumnIndex(0);
            kui_text("%s", l.names[a]);
            for (uint32_t b = first; b <= a; b++) {
                igTableSetColumnIndex((int)(b - first + 1));
                igPushID_Int((int)(a * KLY_LAYER_COUNT + b));
                bool dflt = kly_physics_layers_default_collide(a, b);
                bool on = dflt && !((l.ignore[a] >> b) & 1u);
                if (!dflt) igBeginDisabled(true);
                if (igCheckbox("##c", &on)) {
                    KlyPhysicsLayers n = l;
                    if (on) n.ignore[a] &= (uint16_t)~(1u << b), n.ignore[b] &= (uint16_t)~(1u << a);
                    else n.ignore[a] |= (uint16_t)(1u << b), n.ignore[b] |= (uint16_t)(1u << a);
                    if (kly_editor_set_physics_layers(ed, &n)) l = n;
                }
                if (!dflt) igEndDisabled();
                char an[64];
                snprintf(an, sizeof an, "physics.collide.%u.%u", a, b);
                ed_kui_anchor(an);
                if (igIsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    igSetTooltip(dflt ? "%s and %s collide" : "%s and %s never collide (built in)", l.names[a], l.names[b]);
                igPopID();
            }
        }
        igEndTable();
    }
}

static void set_streaming(KlyEditor *ed, const void *a) { kly_project_set_streaming(ed->project, a); }

bool kly_editor_set_project_streaming(KlyEditor *ed, const KlyProjectStreaming *st) {
    if (!ed->project) return false;
    KlyProjectStreaming probe = kly_project_streaming(ed->project);
    if (!kly_project_set_streaming(ed->project, st)) {
        ed_settings_fail(ed, "A streaming setting is out of range");
        return false;
    }
    kly_project_set_streaming(ed->project, &probe); /* proj_edit applies it as one undo step */
    return proj_edit(ed, "Streaming settings", set_streaming, st);
}

static bool module_name_ok(KlyEditor *ed, const char *name) {
    if (!name || !name[0] || strlen(name) > 48) {
        ed_settings_fail(ed, "A module name uses letters, digits and _ (at most 48)");
        return false;
    }
    for (const char *c = name; *c; c++)
        if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '_')) {
            ed_settings_fail(ed, "A module name uses letters, digits and _ (at most 48)");
            return false;
        }
    return true;
}

static int32_t module_index(KlyEditor *ed, const char *name) {
    for (uint32_t i = 0; i < kly_project_module_count(ed->project); i++)
        if (!strcmp(kly_project_module(ed->project, i), name)) return (int32_t)i;
    return -1;
}

static void add_module(KlyEditor *ed, const void *a) { kly_project_add_module(ed->project, a); }
static void remove_module(KlyEditor *ed, const void *a) { kly_project_remove_module(ed->project, (uint32_t)module_index(ed, a)); }
typedef struct Rename {
    const char *from, *to;
} Rename;
static void rename_module(KlyEditor *ed, const void *a) {
    const Rename *r = a;
    kly_project_set_module(ed->project, (uint32_t)module_index(ed, r->from), r->to);
}

/* A new module's folder and starter source: src/<name>/<name>.c, unless it
 * has sources already (src/<name>/ or src/<name>.c). Returns the file made,
 * relative to the project, or "" when there was one. */
static bool module_starter(KlyEditor *ed, const char *name, char *made, size_t cap) {
    made[0] = 0;
    char dir[1100], one[1100];
    snprintf(dir, sizeof dir, "%s/src/%s", ed->root, name);
    snprintf(one, sizeof one, "%s/src/%s.c", ed->root, name);
    if (kly_fs_is_dir(dir) || kly_fs_exists(one)) return true;
    if (!kly_fs_mkdirs(dir)) return false;
    KlyStrBuf src = { 0 };
    kly_sb_appendf(&src,
                   "/* %s: a game module (Project Settings > Game modules). Every .c and\n"
                   " * .h file in src/%s/ is part of it; the editor rebuilds it when you save.\n"
                   " * See the manual's \"Systems and queries\" (gameplay/modules). */\n"
                   "#include \"kly/module.h\"\n"
                   "\n"
                   "KLY_MODULE_DECLARE()\n"
                   "\n"
                   "KLY_EXPORT void kly_module_load(KlyModuleCtx *ctx) {\n"
                   "    /* Components first: KLY_COMPONENT(...) above, KLY_MODULE_REGISTER(ctx, Type) here. */\n"
                   "    KLY_MODULE_TYPES_DONE(ctx); /* the editor wants the types only */\n"
                   "\n"
                   "    /* Then systems: ctx->api->system_register(ctx, &(KlySystemDesc){ ... }); */\n"
                   "    kly_mod_logf(ctx, KLY_LOG_INFO, \"%s loaded (generation %%u)\", ctx->generation);\n"
                   "}\n"
                   "\n"
                   "KLY_EXPORT void kly_module_unload(KlyModuleCtx *ctx) { (void)ctx; }\n",
                   name, name, name);
    char file[1200];
    snprintf(file, sizeof file, "%s/%s.c", dir, name);
    bool ok = kly_fs_write(file, src.data, src.len);
    kly_sb_free(&src);
    if (ok) snprintf(made, cap, "src/%s/%s.c", name, name);
    return ok;
}

bool kly_editor_add_module(KlyEditor *ed, const char *name) {
    if (!ed->project || !module_name_ok(ed, name)) return false;
    if (module_index(ed, name) >= 0) {
        ed_settings_fail(ed, "The project already lists module %s", name);
        return false;
    }
    char made[256];
    if (!module_starter(ed, name, made, sizeof made)) {
        ed_settings_fail(ed, "Could not create src/%s/ for module %s", name, name);
        return false;
    }
    if (!proj_edit(ed, "Add module", add_module, name)) return false;
    if (made[0]) {
        ed_toast(ed, "Module %s: created %s", name, made);
        kly_editor_open_source(ed, made, 1);
    }
    return true;
}

bool kly_editor_remove_module(KlyEditor *ed, const char *name) {
    if (!ed->project || !name || module_index(ed, name) < 0) {
        ed_settings_fail(ed, "The project lists no module %s", name ? name : "");
        return false;
    }
    return proj_edit(ed, "Remove module", remove_module, name);
}

bool kly_editor_rename_module(KlyEditor *ed, const char *from, const char *to) {
    if (!ed->project || !from || module_index(ed, from) < 0) {
        ed_settings_fail(ed, "The project lists no module %s", from ? from : "");
        return false;
    }
    if (!module_name_ok(ed, to)) return false;
    if (strcmp(from, to) && module_index(ed, to) >= 0) {
        ed_settings_fail(ed, "The project already lists module %s", to);
        return false;
    }
    Rename r = { from, to };
    return proj_edit(ed, "Rename module", rename_module, &r);
}

/* ---- play from here ---- */

bool ed_play_start_at(KlyEditor *ed, KlyZoneKey zone);

bool kly_editor_play_from_here(KlyEditor *ed) {
    if (!ed->project || !ed->zones.world) return false;
    if (ed->zones.implicit) {
        ed_settings_fail(ed, "The active cell has no zone yet: create it first");
        return false;
    }
    ok_clear(ed);
    return ed_play_start_at(ed, ed->zones.active);
}

/* ---- pickers ---- */

static void tilesets_scan(KlyEditor *ed, EdSettings *s) {
    if (ed->build) { /* the tilesets the Build panel loaded (New Tileset, imports included) */
        strs_free((void *)&s->tilesets);
        for (uint32_t i = 0; i < ed_build_tileset_count(ed); i++)
            kly_vec_push(&s->tilesets, kly_strdup(kly_editor_tileset_name(ed, i)));
        return;
    }
    if (s->tilesets_frame && ed->frame_index - s->tilesets_frame < 120) return;
    s->tilesets_frame = ed->frame_index ? ed->frame_index : 1;
    strs_free((void *)&s->tilesets);
    KlyStrBuf dir = { 0 };
    kly_sb_appendf(&dir, "%s/tilesets", ed->root);
    KlyPathList names = { 0 };
    if (kly_fs_list(kly_sb_cstr(&dir), &names)) {
        kly_vec_foreach(char *, n, &names) {
            if (!kly_str_eq_c(kly_path_extension(kly_str(*n)), "ktiles")) continue;
            KlyStrBuf p = { 0 };
            kly_path_join(&p, kly_sb_cstr(&dir), *n);
            KlyKdlDoc d;
            kly_kdl_init(&d);
            /* the name the world file uses: the tileset node's argument */
            if (kly_kdl_parse_file(&d, kly_sb_cstr(&p))) {
                const KlyKdlNode *t = kly_kdl_child(&d.root, "tileset");
                const char *name = t ? kly_kdl_as_str(kly_kdl_get_arg(t, 0), NULL) : NULL;
                if (name) kly_vec_push(&s->tilesets, kly_strdup(name));
            }
            kly_kdl_free(&d);
            kly_sb_free(&p);
        }
    }
    kly_fs_list_free(&names);
    kly_sb_free(&dir);
}

/* A tileset combo; true when *name changed. */
static bool tileset_combo(KlyEditor *ed, const char *label, char *name, size_t cap) {
    EdSettings *s = ed_settings_state(ed);
    tilesets_scan(ed, s);
    kui_prop_label(label, "The world's tileset: what the Build tools and generators place");
    bool changed = false;
    char id[96];
    snprintf(id, sizeof id, "##%s", label);
    if (igBeginCombo(id, name[0] ? name : "(none)", 0)) {
        if (igSelectable_Bool("(none)", !name[0], 0, ed_v2(0, 0)) && name[0]) {
            name[0] = 0;
            changed = true;
        }
        kly_vec_foreach(char *, t, &s->tilesets) {
            if (igSelectable_Bool(*t, !strcmp(*t, name), 0, ed_v2(0, 0)) && strcmp(*t, name)) {
                snprintf(name, cap, "%s", *t);
                changed = true;
            }
            ed_kui_anchor(*t);
        }
        igEndCombo();
    }
    ed_kui_anchor(label);
    return changed;
}

/* Assets for kui_prop_asset: those with one of the extensions (none:
 * the images). */
static uint32_t pick_count(void *u) { return ((EdSettings *)u)->pick.len; }
static const char *pick_name(void *u, uint32_t i) {
    EdSettings *s = u;
    KlyAssetInfo info;
    return kly_assets_at(kly_editor_assets(s->pick_ed), s->pick.data[i], &info) ? info.path : "";
}
static uint64_t pick_id(void *u, uint32_t i) {
    EdSettings *s = u;
    KlyAssetInfo info;
    return kly_assets_at(kly_editor_assets(s->pick_ed), s->pick.data[i], &info) ? info.ref : 0;
}

bool ed_settings_asset_field(KlyEditor *ed, const char *label, uint64_t *guid, const char *const *exts, uint32_t n) {
    EdSettings *s = ed_settings_state(ed);
    s->pick_ed = ed;
    kly_vec_clear(&s->pick);
    KlyAssetDb *db = kly_editor_assets(ed);
    for (uint32_t i = 0; db && i < kly_assets_count(db); i++) {
        KlyAssetInfo info;
        if (!kly_assets_at(db, i, &info)) continue;
        bool ok = n == 0 && info.type == KLY_ASSET_IMAGE;
        for (uint32_t e = 0; e < n && !ok; e++) ok = kly_str_eq_c(kly_path_extension(kly_str(info.path)), exts[e]);
        if (ok) kly_vec_push(&s->pick, i);
    }
    KuiPickSource ps = { pick_count, pick_name, pick_id, s };
    return kui_prop_asset(label, guid, &ps);
}

/* Zone picker over every world: "World › Zone (id)"; true when changed. */
static bool zone_combo(KlyEditor *ed, const char *label, KlyZoneKey *zone) {
    char cur[200] = "(none)";
    KlyWorld *zw = NULL;
    if (*zone && kly_project_zone_resolve(ed->project, *zone, &zw) && zw) {
        char id[KLY_ZONE_ID_MAX];
        kly_zone_id_format(kly_world_zone_anchor(zw, *zone), id, sizeof id);
        const char *dn = kly_world_zone_display_name(zw, *zone);
        snprintf(cur, sizeof cur, "%s / %s (%s)", kly_world_display_name(zw), dn && dn[0] ? dn : "Unnamed", id);
    }
    kui_prop_label(label, "Where a new game starts (the player spawns in this zone)");
    bool changed = false;
    char cid[96];
    snprintf(cid, sizeof cid, "##%s", label);
    if (igBeginCombo(cid, cur, ImGuiComboFlags_HeightLarge)) {
        /* no start zone: the game spawns no player of its own (kly_runtime_spawn_player
         * needs a zone); Play from here still plays */
        if (igSelectable_Bool("(none)", *zone == 0, 0, ed_v2(0, 0)) && *zone) {
            *zone = 0;
            changed = true;
        }
        ed_kui_anchor("start.none");
        for (uint32_t i = 0; i < kly_project_world_count(ed->project); i++) {
            KlyWorld *w = kly_project_world_at(ed->project, i);
            igTextDisabled("%s", kly_world_display_name(w));
            for (uint32_t z = 0; z < kly_world_zone_count(w); z++) {
                KlyZoneKey k = kly_world_zone_at(w, z);
                char id[KLY_ZONE_ID_MAX], item[220];
                kly_zone_id_format(kly_world_zone_anchor(w, k), id, sizeof id);
                const char *dn = kly_world_zone_display_name(w, k);
                snprintf(item, sizeof item, "  %s (%s)##%s%u", dn && dn[0] ? dn : "Unnamed", id, kly_world_key(w), z);
                if (igSelectable_Bool(item, k == *zone, 0, ed_v2(0, 0)) && k != *zone) {
                    *zone = k;
                    changed = true;
                }
                char anchor[160];
                snprintf(anchor, sizeof anchor, "start.%s/%s", kly_world_key(w), id);
                ed_kui_anchor(anchor);
            }
        }
        igEndCombo();
    }
    ed_kui_anchor(label);
    return changed;
}

static void error_line(EdSettings *s) {
    if (s->error[0]) kui_text_error(KUI_ICON_ERROR " %s", s->error);
}

/* ---- New World form ---- */

static void new_world_form(KlyEditor *ed, EdSettings *s) {
    if (kui_props_begin("newworld")) {
        kui_prop_text("World key", s->nw_key, sizeof s->nw_key);
        kui_prop_text("World name", s->nw_name, sizeof s->nw_name);
        kui_prop_int("World seed", &s->nw_seed, 0, INT64_MAX, NULL);
        kui_prop_label("World cell size", "Metres along x, y and z: powers of two");
        igPushItemWidth(-FLT_MIN);
        int cell[3] = { (int)s->nw_cell[0], (int)s->nw_cell[1], (int)s->nw_cell[2] };
        if (igInputInt3("##nwcell", cell, 0)) s->nw_cell[0] = cell[0], s->nw_cell[1] = cell[1], s->nw_cell[2] = cell[2];
        igPopItemWidth();
        ed_kui_anchor("World cell size");
        kui_prop_float("World overlap", &s->nw_overlap, 0.25, 0.0, 32768.0, "m");
        kui_prop_int("World HLOD levels", &s->nw_hlod, 1, 16, NULL);
        tileset_combo(ed, "World tileset", s->nw_tileset, sizeof s->nw_tileset);
        kui_props_end();
    }
    if (kui_button_primary(KUI_ICON_PLUS " Create World")) {
        KlyEditorWorldDesc d = { .key = s->nw_key, .name = s->nw_name, .seed = (uint64_t)s->nw_seed,
                                 .cell_size = kly_iv3((int32_t)s->nw_cell[0], (int32_t)s->nw_cell[1], (int32_t)s->nw_cell[2]),
                                 .overlap_m = (float)s->nw_overlap, .hlod_levels = (uint32_t)s->nw_hlod, .tileset = s->nw_tileset };
        if (kly_editor_new_world(ed, &d)) {
            s->nw_open = false;
            s->nw_key[0] = s->nw_name[0] = s->nw_tileset[0] = 0;
        }
    }
    ed_kui_anchor("Create World");
    kui_same_line();
    if (kui_button("Cancel##newworld")) s->nw_open = false;
}

/* ---- the Project Settings panel ---- */

/* The engine's defaults (KlyStreamDesc), shown for fields left at 0. */
#define ST_PREDICTION 2.0
#define ST_VIEW 2048.0
#define ST_ERROR 1.0
#define ST_SSE 2.0
#define ST_FADE 0.25
#define ST_LOADS 4

static double st_shown(float v, double dflt) { return v == 0.0f ? dflt : v < 0.0f ? 0.0 : (double)v; }
/* A shown value back to the stored one: the default as 0, and 0 as "off"
 * (negative) where off exists. */
static float st_stored(double v, double dflt, bool can_be_off) {
    if (v == dflt) return 0.0f;
    if (v <= 0.0) return can_be_off ? -1.0f : 0.0f;
    return (float)v;
}

static void streaming_props(KlyEditor *ed, EdSettings *s) {
    KlyProjectStreaming cur = kly_project_streaming(ed->project);
    if (!igIsAnyItemActive()) {
        s->st_prediction = st_shown(cur.prediction_s, ST_PREDICTION);
        s->st_view = st_shown(cur.view_distance_m, ST_VIEW);
        s->st_error = st_shown(cur.hlod_error_m, ST_ERROR);
        s->st_sse = st_shown(cur.sse_threshold_px, ST_SSE);
        s->st_fade = st_shown(cur.fade_s, ST_FADE);
        s->st_loads = cur.max_inflight ? cur.max_inflight : ST_LOADS;
        s->st_full = cur.budget_full_mb, s->st_prefetch = cur.budget_prefetch_mb, s->st_lod = cur.budget_lod_mb;
    }
    if (!kui_props_begin("streaming")) return;
    bool commit = false;
    kui_prop_float("Look-ahead", &s->st_prediction, 0.05, 0.0, 30.0, "s");
    kui_tooltip("How far ahead of a moving player zones load, along its velocity (0: off)");
    commit |= igIsItemDeactivatedAfterEdit();
    kui_prop_float("LOD distance", &s->st_view, 4.0, 64.0, 1e6, "m");
    kui_tooltip("Zones within this distance of the player show as far versions (HLOD)");
    commit |= igIsItemDeactivatedAfterEdit();
    kui_prop_float("HLOD error", &s->st_error, 0.01, 0.01, 1000.0, "m");
    kui_tooltip("The simplification a level-0 far version may have; each level up doubles it");
    commit |= igIsItemDeactivatedAfterEdit();
    kui_prop_float("Screen error", &s->st_sse, 0.05, 0.1, 100.0, "px");
    kui_tooltip("How far a far version may stray on screen before a finer one loads "
                "(the player's Distant zone detail scales it)");
    commit |= igIsItemDeactivatedAfterEdit();
    kui_prop_float("Cross-fade", &s->st_fade, 0.01, 0.0, 10.0, "s");
    kui_tooltip("How long a zone takes to fade between its far and full versions (0: at once)");
    commit |= igIsItemDeactivatedAfterEdit();
    kui_prop_int("Loads at once", &s->st_loads, 1, 64, NULL);
    commit |= igIsItemDeactivatedAfterEdit();
    kui_prop_int("Full budget", &s->st_full, 0, 1 << 20, "MiB");
    kui_tooltip("Memory for zones loaded in full (0: no limit); the zone the player is in is never dropped");
    commit |= igIsItemDeactivatedAfterEdit();
    kui_prop_int("Prefetch budget", &s->st_prefetch, 0, 1 << 20, "MiB");
    commit |= igIsItemDeactivatedAfterEdit();
    kui_prop_int("LOD budget", &s->st_lod, 0, 1 << 20, "MiB");
    commit |= igIsItemDeactivatedAfterEdit();
    kui_props_end();
    if (!commit) return;
    KlyProjectStreaming st = {
        .prediction_s = st_stored(s->st_prediction, ST_PREDICTION, true),
        .view_distance_m = st_stored(s->st_view, ST_VIEW, false),
        .hlod_error_m = st_stored(s->st_error, ST_ERROR, false),
        .sse_threshold_px = st_stored(s->st_sse, ST_SSE, false),
        .fade_s = st_stored(s->st_fade, ST_FADE, true),
        .max_inflight = s->st_loads == ST_LOADS ? 0u : (uint32_t)s->st_loads,
        .budget_full_mb = (uint32_t)s->st_full,
        .budget_prefetch_mb = (uint32_t)s->st_prefetch,
        .budget_lod_mb = (uint32_t)s->st_lod,
    };
    if (memcmp(&st, &cur, sizeof st) != 0) kly_editor_set_project_streaming(ed, &st);
}

void ed_settings_panel(KlyEditor *ed, void *user) {
    (void)user;
    if (!ed->project) return;
    EdSettings *s = ed_settings_state(ed);
    KlyProject *p = ed->project;
    if (!igIsAnyItemActive() || !s->title[0]) {
        snprintf(s->title, sizeof s->title, "%s", kly_project_name(p));
        snprintf(s->version, sizeof s->version, "%s", kly_project_version(p));
    }
    error_line(s);
    if (kui_component_header("Project", KUI_ICON_GEAR, NULL)) {
        if (kui_props_begin("project")) {
            kui_prop_text("Title", s->title, sizeof s->title);
            if (igIsItemDeactivatedAfterEdit() && strcmp(s->title, kly_project_name(p))) kly_editor_set_project_title(ed, s->title);
            kui_prop_text("Version", s->version, sizeof s->version);
            if (igIsItemDeactivatedAfterEdit() && strcmp(s->version, kly_project_version(p))) kly_editor_set_project_version(ed, s->version);
            kui_prop_readonly("Folder", "%s", ed->root);
            KlyZoneKey start = kly_project_start_zone(p);
            if (zone_combo(ed, "Start zone", &start)) kly_editor_set_start_zone(ed, start);
            kui_prop_label("", NULL);
            if (kui_button(KUI_ICON_CROSSHAIRS " Use active zone")) {
                if (ed->zones.implicit) ed_settings_fail(ed, "The active cell has no zone yet: create it first");
                else kly_editor_set_start_zone(ed, ed->zones.active);
            }
            ed_kui_anchor("Use active zone");
            kui_same_line();
            if (kui_button(KUI_ICON_PLAY " Play from here")) kly_editor_play_from_here(ed);
            ed_kui_anchor("Play from here");
            uint64_t player = kly_project_player_character(p);
            static const char *const kchar[] = { "kchar" };
            if (ed_settings_asset_field(ed, "Player character", &player, kchar, 1)) kly_editor_set_player_character(ed, player);
            KlyProjectContent c = kly_project_content(p);
            bool nud = c.nudity, young = c.young_ages, under = c.underwear;
            if (kui_prop_bool("Allow nudity", &nud) || kui_prop_bool("Allow young ages", &young))
                kly_editor_set_project_content(ed, nud, young);
            if (kui_prop_bool("Underwear on bodies", &under)) kly_editor_set_project_underwear(ed, under);
            ed_kui_anchor("Underwear on bodies");
            kui_props_end();
        }
    }
    if (kui_component_header("Streaming", KUI_ICON_MAP, NULL)) streaming_props(ed, s);
    if (kui_component_header("Physics layers", KUI_ICON_CUBE, NULL)) physics_layers_section(ed, s);
    if (kui_component_header("Default player settings", KUI_ICON_CHART, NULL)) ed_player_settings_section(ed);
    if (kui_component_header("Game modules", KUI_ICON_PLUG, NULL)) {
        for (uint32_t i = 0; i < kly_project_module_count(p); i++) {
            igPushID_Int((int)i);
            const char *m = kly_project_module(p, i);
            if (s->module_editing == (int32_t)i) {
                igSetNextItemWidth(200);
                bool enter = igInputText("##modname", s->module_edit, sizeof s->module_edit, ImGuiInputTextFlags_EnterReturnsTrue, NULL, NULL);
                if (enter || igIsItemDeactivated()) {
                    if (strcmp(s->module_edit, m)) kly_editor_rename_module(ed, m, s->module_edit);
                    s->module_editing = -1;
                }
            } else {
                kui_text(KUI_ICON_PLUG " %s", m);
                char a[96];
                snprintf(a, sizeof a, "module.%s", m);
                ed_kui_anchor(a);
                kui_same_line();
                if (kui_button("Rename")) {
                    s->module_editing = (int32_t)i;
                    snprintf(s->module_edit, sizeof s->module_edit, "%s", m);
                }
                kui_same_line();
                if (kui_button(KUI_ICON_TRASH)) {
                    char name[64];
                    snprintf(name, sizeof name, "%s", m);
                    kly_editor_remove_module(ed, name);
                    igPopID();
                    break;
                }
                snprintf(a, sizeof a, "module.%s.remove", m);
                ed_kui_anchor(a);
            }
            igPopID();
        }
        if (!kly_project_module_count(p)) kui_text_dim("No game modules (src/ holds their C sources).");
        igSetNextItemWidth(200);
        igInputTextWithHint("##newmodule", "module name", s->new_module, sizeof s->new_module, 0, NULL, NULL);
        ed_kui_anchor("New module name");
        kui_same_line();
        if (kui_button(KUI_ICON_PLUS " Add module") && kly_editor_add_module(ed, s->new_module)) s->new_module[0] = 0;
        ed_kui_anchor("Add module");
    }
    if (kui_component_header("Worlds", KUI_ICON_GLOBE, NULL)) {
        for (uint32_t i = 0; i < kly_project_world_count(p); i++) {
            KlyWorld *w = kly_project_world_at(p, i);
            igPushID_Int((int)i);
            KlyIVec3 cs = kly_world_cell_size(w);
            bool mlod = false;
            KlyWorld *partner = kly_project_world_partner(p, w, &mlod);
            kui_text("%s %s", w == ed->zones.world ? KUI_ICON_GLOBE : "  ", kly_world_display_name(w));
            kui_same_line();
            char a[96];
            if (kui_button("Settings")) {
                snprintf(s->world, sizeof s->world, "%s", kly_world_key(w));
                kly_editor_show_panel(ed, "World Settings", true);
            }
            snprintf(a, sizeof a, "world.%s.settings", kly_world_key(w));
            ed_kui_anchor(a);
            kui_same_line();
            if (kui_button("Open")) {
                KlyIVec3 cell = kly_world_zone_count(w) ? kly_world_zone_anchor(w, kly_world_zone_at(w, 0)) : kly_iv3(0, 0, 0);
                kly_editor_set_active_zone(ed, kly_world_key(w), cell);
            }
            snprintf(a, sizeof a, "world.%s.open", kly_world_key(w));
            ed_kui_anchor(a);
            kui_same_line();
            if (kui_button(KUI_ICON_TRASH)) snprintf(s->delete_ask, sizeof s->delete_ask, "%s", kly_world_key(w));
            snprintf(a, sizeof a, "world.%s.delete", kly_world_key(w));
            ed_kui_anchor(a);
            if (!strcmp(s->delete_ask, kly_world_key(w))) {
                /* asked first: a world is many zones of work */
                kui_text_accent(KUI_ICON_WARNING " Delete the world %s and its %u zone%s? Undo brings it back; its folder "
                                "goes to .klyto/trash when you save.", kly_world_display_name(w), kly_world_zone_count(w),
                                kly_world_zone_count(w) == 1 ? "" : "s");
                if (kui_button(KUI_ICON_TRASH " Delete world")) {
                    char key[KLY_WORLD_KEY_MAX + 1];
                    snprintf(key, sizeof key, "%s", kly_world_key(w));
                    s->delete_ask[0] = 0;
                    kly_editor_delete_world(ed, key);
                    igPopID();
                    break;
                }
                snprintf(a, sizeof a, "world.%s.delete_confirm", kly_world_key(w));
                ed_kui_anchor(a);
                kui_same_line();
                if (kui_button("Cancel##delworld")) s->delete_ask[0] = 0;
                snprintf(a, sizeof a, "world.%s.delete_cancel", kly_world_key(w));
                ed_kui_anchor(a);
            }
            kui_text_dim("    %s: %d x %d x %d m cells, %u zone%s%s%s", kly_world_key(w), cs.x, cs.y, cs.z, kly_world_zone_count(w),
                         kly_world_zone_count(w) == 1 ? "" : "s", partner ? ", paired with " : "", partner ? kly_world_key(partner) : "");
            igPopID();
        }
        if (!s->nw_open) {
            if (kui_button(KUI_ICON_PLUS " New World...")) {
                s->nw_open = true;
                ok_clear(ed);
            }
            ed_kui_anchor("New World...");
        } else {
            new_world_form(ed, s);
        }
    }
    if (kui_component_header("World pairs", KUI_ICON_LINK, NULL)) {
        kui_text_dim("Paired worlds share a cell size; a zone's partner stays prefetched (or at LOD) for shifts.");
        for (uint32_t i = 0; i < kly_project_pair_count(p); i++) {
            KlyWorldPair wp = kly_project_pair(p, i);
            igPushID_Int((int)i);
            kui_text(KUI_ICON_LINK " %s  <->  %s  (mirror %s)", wp.a, wp.b, wp.mirror_lod ? "lod" : "prefetch");
            kui_same_line();
            if (kui_button("Unpair")) {
                char a[KLY_WORLD_KEY_MAX + 1];
                snprintf(a, sizeof a, "%s", wp.a);
                kly_editor_unpair_world(ed, a);
                igPopID();
                break;
            }
            igPopID();
        }
        const char *names[64];
        int64_t vals[64];
        uint32_t n = 0;
        for (uint32_t i = 0; i < kly_project_world_count(p) && n < 64; i++, n++) {
            names[n] = kly_world_key(kly_project_world_at(p, i));
            vals[n] = (int64_t)i;
        }
        if (!s->pair_a[0] && n > 0) snprintf(s->pair_a, sizeof s->pair_a, "%s", names[0]);
        if (!s->pair_b[0] && n > 1) snprintf(s->pair_b, sizeof s->pair_b, "%s", names[n - 1]);
        if (kui_props_begin("pair")) {
            int64_t ia = -1, ib = -1;
            for (uint32_t i = 0; i < n; i++) {
                if (!strcmp(names[i], s->pair_a)) ia = (int64_t)i;
                if (!strcmp(names[i], s->pair_b)) ib = (int64_t)i;
            }
            if (kui_prop_enum("Pair world A", &ia, names, vals, n) && ia >= 0) snprintf(s->pair_a, sizeof s->pair_a, "%s", names[ia]);
            if (kui_prop_enum("Pair world B", &ib, names, vals, n) && ib >= 0) snprintf(s->pair_b, sizeof s->pair_b, "%s", names[ib]);
            static const char *mirrors[] = { "prefetch", "lod" };
            static const int64_t mv[] = { 0, 1 };
            int64_t m = s->pair_lod;
            if (kui_prop_enum("Mirror", &m, mirrors, mv, 2)) s->pair_lod = m == 1;
            kui_props_end();
        }
        if (kui_button(KUI_ICON_LINK " Pair")) kly_editor_pair_worlds(ed, s->pair_a, s->pair_b, s->pair_lod);
        ed_kui_anchor("Pair");
    }
}

/* ---- the World Settings panel ---- */

void ed_settings_new_world_form(KlyEditor *ed) {
    EdSettings *s = ed_settings_state(ed);
    s->nw_open = true;
    ok_clear(ed);
    kly_editor_show_panel(ed, "Project Settings", true);
}

/* A world picker at the top of World Settings and Environment. */
void ed_settings_world_picker(KlyEditor *ed) {
    EdSettings *s = ed_settings_state(ed);
    KlyWorld *w = ed_settings_world(ed);
    const char *names[64];
    int64_t vals[64];
    uint32_t n = 0;
    int64_t cur = -1;
    for (uint32_t i = 0; i < kly_project_world_count(ed->project) && n < 64; i++, n++) {
        names[n] = kly_world_key(kly_project_world_at(ed->project, i));
        vals[n] = (int64_t)i;
        if (kly_project_world_at(ed->project, i) == w) cur = (int64_t)i;
    }
    if (kui_props_begin("worldpick")) {
        if (kui_prop_enum("World", &cur, names, vals, n) && cur >= 0) snprintf(s->world, sizeof s->world, "%s", names[cur]);
        kui_props_end();
    }
}

void ed_world_settings_panel(KlyEditor *ed, void *user) {
    (void)user;
    if (!ed->project) return;
    EdSettings *s = ed_settings_state(ed);
    ed_settings_world_picker(ed);
    KlyWorld *w = ed_settings_world(ed);
    if (!w) return;
    error_line(s);
    WorldSnap now;
    world_take(w, &now);
    if (!igIsAnyItemActive() || strcmp(s->world_name, now.name) == 0) snprintf(s->world_name, sizeof s->world_name, "%s", now.name);
    KlyEditorWorldDesc d = { .key = now.key, .name = now.name, .seed = now.seed, .cell_size = now.cell, .overlap_m = now.overlap,
                             .hlod_levels = now.hlod, .tileset = now.tileset };
    bool apply = false;
    char tileset[64];
    snprintf(tileset, sizeof tileset, "%s", now.tileset);
    if (kui_props_begin("worldsettings")) {
        kui_prop_readonly("Key", "%s", now.key);
        kui_prop_text("Name", s->world_name, sizeof s->world_name);
        if (igIsItemDeactivatedAfterEdit() && strcmp(s->world_name, now.name)) d.name = s->world_name, apply = true;
        int64_t seed = (int64_t)now.seed;
        if (kui_prop_int("Seed", &seed, 0, INT64_MAX, NULL)) d.seed = (uint64_t)seed, apply = true;
        kui_prop_label("Cell size", "Metres along x, y and z: powers of two. A paired world gets the same size.");
        static const int32_t pow2[] = { 1, 2, 4, 8, 16, 32, 64, 128, 256, 512, 1024, 2048, 4096 };
        const char *axes[3] = { "x", "y", "z" };
        int32_t *cv[3] = { &d.cell_size.x, &d.cell_size.y, &d.cell_size.z };
        float wdt = (igGetContentRegionAvail().x - 8) / 3.0f;
        for (int a = 0; a < 3; a++) {
            if (a) igSameLine(0, 4);
            igSetNextItemWidth(wdt);
            char id[16], cur[16];
            snprintf(id, sizeof id, "##cell%s", axes[a]);
            snprintf(cur, sizeof cur, "%d", *cv[a]);
            if (igBeginCombo(id, cur, 0)) {
                for (uint32_t k = 0; k < KLY_ARRAY_COUNT(pow2); k++) {
                    char it[16];
                    snprintf(it, sizeof it, "%d##%s", pow2[k], axes[a]);
                    if (igSelectable_Bool(it, pow2[k] == *cv[a], 0, ed_v2(0, 0)) && pow2[k] != *cv[a]) *cv[a] = pow2[k], apply = true;
                    char an[32];
                    snprintf(an, sizeof an, "cell.%s.%d", axes[a], pow2[k]);
                    ed_kui_anchor(an);
                }
                igEndCombo();
            }
            char an[16];
            snprintf(an, sizeof an, "cell.%s", axes[a]);
            ed_kui_anchor(an);
        }
        double ov = now.overlap;
        int32_t smallest = KLY_MIN(now.cell.x, KLY_MIN(now.cell.y, now.cell.z));
        if (kui_prop_float("Overlap", &ov, 0.25, 0.0, (double)smallest * 0.5, "m")) d.overlap_m = (float)ov, apply = true;
        int64_t hl = now.hlod;
        if (kui_prop_int("HLOD levels", &hl, 1, 16, NULL)) d.hlod_levels = (uint32_t)hl, apply = true;
        if (tileset_combo(ed, "Tileset", tileset, sizeof tileset)) d.tileset = tileset, apply = true;
        bool mlod = false;
        KlyWorld *partner = kly_project_world_partner(ed->project, w, &mlod);
        kui_prop_readonly("Paired with", "%s", partner ? kly_world_key(partner) : "(none)");
        kui_prop_readonly("Zones", "%u", kly_world_zone_count(w));
        kui_props_end();
    }
    /* Drags apply live and become one undo step when they end. */
    if (apply) {
        if (!s->editing) ed_world_edit_begin(ed, w);
        KlyWorld *partner = kly_project_world_partner(ed->project, w, NULL);
        int32_t smallest = KLY_MIN(d.cell_size.x, KLY_MIN(d.cell_size.y, d.cell_size.z));
        if (d.overlap_m > (float)smallest * 0.5f) d.overlap_m = (float)smallest * 0.5f; /* a smaller cell clamps the overlap */
        if (partner && kly_world_overlap(partner) > (float)smallest * 0.5f) {
            ed_settings_fail(ed, "%s is paired with %s, whose overlap (%g m) is too large for that cell size", now.key,
                             kly_world_key(partner), (double)kly_world_overlap(partner));
        } else {
            WorldSnap after = now;
            snprintf(after.name, sizeof after.name, "%s", d.name && d.name[0] ? d.name : now.key);
            after.seed = d.seed, after.cell = d.cell_size, after.overlap = d.overlap_m, after.hlod = d.hlod_levels;
            snprintf(after.tileset, sizeof after.tileset, "%s", d.tileset ? d.tileset : "");
            world_apply(ed, &after);
            if (partner && !kly_iv3_eq(kly_world_cell_size(partner), d.cell_size)) {
                WorldSnap pa;
                world_take(partner, &pa);
                pa.cell = d.cell_size;
                world_apply(ed, &pa);
            }
            ok_clear(ed);
        }
    }
    if (s->editing && !igIsAnyItemActive()) ed_world_edit_end(ed, "World settings");
    if (kly_world_zone_count(w) && !kly_iv3_eq(now.cell, kly_world_cell_size(w)))
        ed_toast(ed, "Cell size changed: zones keep their cells, which are now %d x %d x %d m", kly_world_cell_size(w).x,
                 kly_world_cell_size(w).y, kly_world_cell_size(w).z);
    ed_terrain_world_settings(ed, w); /* resolution, height range, wind (ed_terrain_edit.c) */
    ed_gen_world_settings(ed, w);     /* the world's zone generator (ed_gen.c) */
}
