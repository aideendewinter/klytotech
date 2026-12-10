/* Klytotech editor — the terrain editor's state, shared by its files:
 *
 *   ed_terrain.c         terrains per world, brush strokes, the Terrain
 *                        panel (tools, brush, layers, heightmap import),
 *                        the viewport tool and gizmo, saving, play
 *   ed_terrain_edit.c    terrain settings as undoable edits: layers (add,
 *                        remove, reorder, properties), foliage types, the
 *                        resolution, height range and wind (World
 *                        Settings), heightmap import
 *   ed_foliage.c         the Foliage panel: foliage types, Scatter, the
 *                        single-instance place / erase brush (pinned
 *                        instances) */
#ifndef KLY_ED_TERRAIN_H
#define KLY_ED_TERRAIN_H

#include "ed_internal.h"
#include "kly/terrain.h"

#define ED_TERRAIN_MAX_EDITABLE 128

typedef struct EdTerrainWorld {
    KlyWorld *world;
    KlyTerrain *terrain;
} EdTerrainWorld;

/* Foliage tools (the Foliage panel); they exclude the terrain brushes. */
typedef enum EdFoliageTool {
    ED_FOLIAGE_TOOL_NONE,
    ED_FOLIAGE_TOOL_PLACE,
    ED_FOLIAGE_TOOL_ERASE,
} EdFoliageTool;

/* A zone's foliage instances (snapshots for undo). */
typedef struct EdZoneFoliage {
    KlyZoneKey zone;
    KlyFoliageVec inst;
} EdZoneFoliage;
typedef KlyVec(EdZoneFoliage) EdZoneFoliageVec;

struct EdTerrain {
    KlyEditor *ed;
    KlyVec(EdTerrainWorld) worlds;
    int tool;                 /* KlyTerrainTool, -1 = none */
    KlyTerrainBrush brush;
    float spacing;            /* dab spacing as a fraction of the radius */
    /* stroke */
    KlyTerrainStroke *stroke;
    KlyTerrain *stroke_terrain;
    KlyWorld *stroke_world;
    double last_x, last_z;
    KlyDVec3 ramp_start;
    bool pick_target;         /* the next click samples Flatten's target height */
    uint32_t stroke_changed, stroke_blocked;
    double stroke_ms;
    /* hover */
    bool hover;
    KlyDVec3 hover_point;     /* world */
    bool hover_editable;
    /* editable area */
    KlyTerrainColumn editable[ED_TERRAIN_MAX_EDITABLE];
    uint32_t editable_count;
    KlyZoneKey area_zone;
    KlyWorld *area_world;
    uint64_t area_stamp;
    void *section_glue;
    bool section;
    /* The last foliage section read and what it replaced, for discard. */
    KlyZoneKey read_zone;
    KlyTerrain *read_terrain;
    KlyFoliageVec read_before;
    char status[160];
    /* the layer highlighted in the Terrain panel: the one whose properties
     * it shows and the one Paint paints (the brush's layer follows it) */
    uint32_t layer_sel;
    /* a gesture's settings edit (a drag, a text field): live, then one undo
     * step (ed_terrain_edit.c) */
    bool editing;
    KlyWorld *edit_world;
    KlyTerrainSettings edit_before;
    EdZoneFoliageVec edit_fol;     /* editable zones' foliage before (auto scatter) */
    bool edit_scattered;
    /* foliage tools */
    int foliage_tool;              /* EdFoliageTool */
    uint32_t foliage_sel;          /* selected type (placing, details) */
    bool place_random;             /* yaw and scale from the position (else the fixed values) */
    float place_yaw_deg, place_scale;
    float erase_radius;
    bool erase_any;                /* every type (else the selected one) */
    bool auto_scatter;             /* rescatter after a placement rule changes */
    EdZoneFoliageVec erase_before; /* an erase drag's zones before it */
    bool erasing;
    uint32_t erase_count;
    KlyJobSystem *jobs;            /* scattering */
    /* heightmap import (Terrain panel) */
    char hm_path[512];
    double hm_offset, hm_range;
    int64_t hm_width;
};

/* ed_terrain.c */
KlyTerrain *ed_terrain_for(EdTerrain *et, KlyWorld *w);
/* Writes the terrain's settings into its world's `terrain` node (a world
 * without one keeps none while it has default settings and no tiles). */
void ed_terrain_settings_to_world(EdTerrain *et, KlyWorld *w);
void ed_terrain_offsets_refresh(EdTerrain *et, KlyTerrain *t);
/* Registers the zones' "foliage" section (once; when a world gets foliage). */
void ed_terrain_ensure_section(EdTerrain *et);
/* The resident Full (or Active) zones of the active world: what Scatter
 * and the foliage tools may change. */
uint32_t ed_terrain_editable_zones(KlyEditor *ed, KlyZoneKey *out, uint32_t cap);
/* An undo step setting zones' foliage from `before` to their current
 * instances (takes before; nothing when equal). */
void ed_terrain_push_foliage(KlyEditor *ed, KlyWorld *w, EdZoneFoliageVec *before, const char *label);
void ed_zone_foliage_take(KlyTerrain *t, KlyZoneKey zone, EdZoneFoliageVec *out);
void ed_zone_foliage_free(EdZoneFoliageVec *v);

/* ed_terrain_edit.c */
/* The Terrain panel's layer list and the selected layer's properties. */
void ed_terrain_layers_ui(KlyEditor *ed, KlyTerrain *t);
/* The Terrain panel's heightmap import section. */
void ed_terrain_heightmap_ui(KlyEditor *ed);
/* A settings gesture: begin before the first live change; end when no
 * widget is active (one undo step, with the rescatter if any). */
void ed_terrain_edit_begin(KlyEditor *ed, KlyWorld *w);
void ed_terrain_edit_live(KlyEditor *ed, const KlyTerrainSettings *s);
void ed_terrain_edit_end(KlyEditor *ed, const char *label);
/* Whether two foliage types scatter differently (placement rules). */
bool ed_foliage_rules_differ(const KlyFoliageType *a, const KlyFoliageType *b);

/* ed_foliage.c */
uint32_t ed_foliage_scatter(KlyEditor *ed, bool undo, const char *label);
bool ed_foliage_viewport_input(KlyEditor *ed, KlyVec3 origin, KlyVec3 dir, bool pressed, bool down, bool released);
void ed_foliage_overlay(KlyEditor *ed, void *draw_list);
/* A foliage type's properties (shared by the Foliage panel); true when changed. */
bool ed_foliage_type_props(KlyEditor *ed, KlyFoliageType *f, const KlyTerrainSettings *s);

#endif
