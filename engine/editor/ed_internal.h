/* Klytotech editor — internals shared by the editor module's files.
 *
 * Some engine headers can't share a translation unit (ecs.h and rhi.h both
 * define KlyAccess; world.h and tiles.h both define KLY_FACE_COUNT), so this
 * header includes none of them: engine types are forward-declared and files
 * include what they need. GPU code (ed_gpu.c, ed_scene_gpu.c) never sees
 * the ECS; scene data crosses as plain EdScene structs.
 *
 * File map:
 *   ed_core.c       editor lifetime, frame loop, docking shell, menus,
 *                   toolbar breadcrumb, status bar, panels and commands
 *   ed_platform.c   KlyEvent -> ImGui IO (the platform backend)
 *   ed_gpu.c        ImGui renderer on the RHI, offscreen/swapchain targets
 *   ed_scene_gpu.c  viewport scene drawing with the renderer (cooked zones)
 *   ed_theme.c      editor_theme.kstyle, ImGui style, embedded fonts
 *   ed_kui.c        the kui_ widget layer and UI test anchors
 *   ed_undo.c       undo stack over reflected fields and structural edits
 *   ed_project.c    recent projects, templates, open/new/save
 *   ed_welcome.c    welcome screen
 *   ed_zones.c      active zone, residency tiers, loading, zone edits
 *   ed_zonemap.c    Zone Map panel and zone settings
 *   ed_outliner.c   outliner; ed_inspector.c reflection-driven inspector
 *   ed_viewport.c   camera, picking, gizmos, placement, overlays
 *   ed_snap.c       snapping and gizmo math (pure)
 *   ed_build.c      tilemap Build panel
 *   ed_terrain.c    Terrain panel, brush tool and gizmo
 *   ed_play.c       play mode (editor side); ed_play_child.c child process;
 *   ed_ipc.c        shared memory, rings, processes, crash capture
 *   ed_ext.c        extensions; ed_graph.c node graph editor widget
 *   ed_assets.c     asset database, hot reload, Assets panel
 *   ed_console.c    console and log sink
 *   ed_anim_*.c     animation tools: Animation panel, Dope Sheet, Graph
 *                   Editor, pose mode (internals in ed_anim.h)
 *   ed_settings.c   Project Settings, World Settings, New World, pairs
 *   ed_environment.c Environment panel (a world's sky, fog, grade)
 *   ed_input.c      Input Map panel (input.kdl), live binding capture
 *   ed_code*.c      the Code panel: a code editor for scripts (ed_code.h) */
#ifndef KLY_ED_INTERNAL_H
#define KLY_ED_INTERNAL_H

#include "kly/editor.h"
#include "kly/editor_kui.h"
#include "kly/fs.h"
#include "kly/graph.h"
#include "kly/kdl.h"
#include "kly/math.h"
#include "kly/mem.h"
#include "kly/portal_types.h"
#include "kly/render.h"
#include "kly/shift_fx.h"
#include "kly/water.h"

/* Forward declarations of engine types (see the note above). */
typedef struct KlyTileset KlyTileset;
typedef struct KlyTileGrid KlyTileGrid;
typedef struct KlyTileBuild KlyTileBuild;
typedef struct KlyGraphRegistry KlyGraphRegistry;
typedef struct KlyGraph KlyGraph;
typedef struct ImGuiContext ImGuiContext;
typedef struct ImFont ImFont;
typedef struct ImDrawData ImDrawData;
typedef struct EdGpu EdGpu;
typedef struct EdPlay EdPlay;
typedef struct EdModules EdModules;
typedef struct EdGen EdGen;
typedef struct EdExtHost EdExtHost;
typedef struct EdBuild EdBuild;
typedef struct EdTerrain EdTerrain;
typedef struct KlyTerrain KlyTerrain;
typedef struct EdGraphView EdGraphView;
typedef struct EdAssets EdAssets;
typedef struct EdAnim EdAnim;
typedef struct EdChar EdChar;
typedef struct EdShader EdShader;
typedef struct EdSettings EdSettings;
typedef struct EdInput EdInput;
typedef struct EdPlayerSettings EdPlayerSettings;
typedef struct EdMaterial EdMaterial;
typedef struct EdUi EdUi;
typedef struct EdCode EdCode;
typedef struct KlyAssetDb KlyAssetDb;
typedef struct KlyMaterialShaderData KlyMaterialShaderData;
typedef struct KlyMaterialFile KlyMaterialFile;

/* ---- theme ---- */

typedef enum EdColor {
    ED_COL_BG,           /* window background */
    ED_COL_PANEL,        /* child / frame background */
    ED_COL_PANEL_ALT,    /* headers, title bars */
    ED_COL_BORDER,
    ED_COL_TEXT,
    ED_COL_TEXT_DIM,
    ED_COL_ACCENT,       /* the active zone, primary actions, selection */
    ED_COL_ACCENT_HOVER,
    ED_COL_WARNING,
    ED_COL_ERROR,
    ED_COL_SUCCESS,
    ED_COL_AXIS_X,
    ED_COL_AXIS_Y,
    ED_COL_AXIS_Z,
    ED_COL_TIER_FULL,    /* zone map / viewport tint of Full neighbours */
    ED_COL_TIER_LOD,
    ED_COL_TIER_NONE,    /* existing zones not resident */
    ED_COL_EDGE_OVERRIDE,/* overridden neighbour edges */
    ED_COL_LIMIT,        /* dashed placement limit */
    ED_COL_BLOCKED,      /* placement limit face that blocked a drag */
    ED_COL_VIEWPORT_BG,
    ED_COL_COUNT,
} EdColor;

typedef struct EdTheme {
    char name[64];
    uint32_t colors[ED_COL_COUNT];  /* 0xRRGGBBAA */
    float rounding, frame_rounding, tab_rounding;
    float spacing, padding, frame_padding;
    float font_size, mono_size, icon_size;
    /* fonts ui= / mono=: a .ttf or .otf file (relative to the theme file),
     * or "" / "Inter" / "JetBrains Mono" for the built-in faces */
    char ui_font[256], mono_font[256];
} EdTheme;

const char *ed_color_name(EdColor c);
/* Built-in theme text (both variants) and parsing. */
const char *ed_theme_builtin_text(void);
bool ed_theme_parse(EdTheme *out, KlyStr text, bool light, KlyStrBuf *err);
void ed_theme_write(const EdTheme *dark, const EdTheme *light, KlyStrBuf *out);
void ed_theme_apply(KlyEditor *ed);   /* ImGui style + colours */
void ed_fonts_load(KlyEditor *ed);    /* the theme's fonts (else the embedded ones) into the atlas */
/* Reads a theme file (or the built-in theme when path is NULL or it doesn't
 * parse, with the reason logged) into the editor's dark and light themes. */
bool ed_theme_load_file(KlyEditor *ed, const char *path);
void ed_prefs_panel(KlyEditor *ed, void *user);
void ed_prefs_free(KlyEditor *ed);

/* ---- panels and commands ---- */

typedef void (*EdPanelFn)(KlyEditor *ed, void *user);
typedef struct EdPanel {
    char name[64];
    char icon[8];
    EdPanelFn draw;
    void *user;
    bool open;
    uint32_t owner;        /* 0 = built in, else extension id */
    bool no_padding;
    uint8_t focus;         /* frames left to bring it to front */
    uint32_t shadowed_by;  /* in ed->shadowed_panels: the owner that replaced it */
} EdPanel;

typedef bool (*EdCommandFn)(KlyEditor *ed, void *user);
typedef struct EdCommand {
    char name[64];         /* "edit.undo" */
    char label[64];        /* menu text */
    char menu[32];         /* top-level menu, "" = none */
    char shortcut[32];     /* "Ctrl+Z" */
    EdCommandFn fn;
    void *user;
    uint32_t owner;
    int key;               /* KlyKey of the shortcut, 0 = none */
    uint32_t mods;
    uint32_t shadowed_by;  /* in ed->shadowed_commands: the owner that replaced it */
} EdCommand;

void ed_register_panel(KlyEditor *ed, const char *name, const char *icon, EdPanelFn fn, void *user,
                       uint32_t owner);
EdPanel *ed_find_panel(KlyEditor *ed, const char *name);
/* Registering a panel or command under a name another owner holds replaces
 * it for as long as the new owner is loaded: ed_remove_owner brings the
 * replaced one back (built-ins can't be lost to an extension). */
void ed_register_command(KlyEditor *ed, const EdCommand *cmd);
void ed_remove_owner(KlyEditor *ed, uint32_t owner);
void ed_toast(KlyEditor *ed, const char *fmt, ...) KLY_PRINTF(2, 3);

/* ---- zones (ed_zones.c) ---- */

typedef struct EdResident {
    KlyZoneKey key;
    KlyIVec3 anchor;
    uint8_t tier;          /* KlyEditorTier */
    bool loaded;           /* entities instantiated from the zone file */
    bool dirty;            /* edited since load / save */
    uint32_t revision;     /* bumped on every edit (scene cache key) */
    bool hlod_stale;
    uint32_t hlod_triangles;   /* last bake */
    float hlod_error;
    /* a zone of another world, loaded read-only so a portal of the active
     * world can show it (ed_portal_foreign_zones): never edited, drawn
     * only through its portal */
    bool foreign;
} EdResident;

/* A zone file to delete at the next save if its zone is still gone
 * (merged away, or split off and undone). */
typedef struct EdGoneZone {
    char world[33];        /* KLY_WORLD_KEY_MAX + 1 */
    KlyIVec3 anchor;
} EdGoneZone;

/* The Zone Map's cell tools (ed_zonecells.c). */
typedef enum EdCellTool {
    ED_CELL_TOOL_NONE,
    ED_CELL_TOOL_EDIT,     /* click: add a free cell to the active zone, or take one out */
    ED_CELL_TOOL_SPLIT,    /* click: mark the active zone's cells to split off */
} EdCellTool;

typedef struct EdZoneState {
    KlyWorld *world;
    KlyZoneKey active;     /* key (the implicit zone's key when implicit) */
    KlyIVec3 anchor;
    bool implicit;
    KlyVec(EdResident) resident;   /* sorted by key; active first is not guaranteed */
    uint32_t hlod_queue;           /* zones whose HLOD bake is pending */
    uint32_t hlod_baked;
    uint64_t undo_seen;            /* undo revision already folded into dirty flags */
    int cell_tool;                 /* EdCellTool */
    KlyVec(KlyIVec3) marked;       /* cells marked to split off */
    KlyVec(EdGoneZone) gone;
    uint64_t foreign_seen;         /* hash of the foreign zones the last refresh loaded */
} EdZoneState;

void ed_zones_init(KlyEditor *ed);
void ed_zones_fini(KlyEditor *ed);
/* Recomputes tiers from the neighbour graph and loads / unloads zones. */
void ed_zones_refresh(KlyEditor *ed);
EdResident *ed_zones_find(KlyEditor *ed, KlyZoneKey key);
/* Makes sure the active zone exists as a real zone (first edit). Returns
 * its key. */
KlyZoneKey ed_zones_materialize_active(KlyEditor *ed);
/* Loads a zone that isn't loaded (any tier) and keeps it, marked changed,
 * until it is saved: so the editor can rewrite what its file stores. */
bool ed_zones_hold(KlyEditor *ed, KlyZoneKey key);
void ed_zones_mark_dirty(KlyEditor *ed, KlyZoneKey key);
/* Zone cells, merges and splits (ed_zonecells.c): the Zone Map's tools,
 * the zone files a save deletes, and the Zone Settings section. */
void ed_zonecells_map_click(KlyEditor *ed, KlyIVec3 cell);
void ed_zonecells_toolbar(KlyEditor *ed);
void ed_zonecells_settings(KlyEditor *ed);
bool ed_zonecells_marked(const KlyEditor *ed, KlyIVec3 cell);
void ed_zonecells_flush(KlyEditor *ed);
/* Hands kept (raw) components to the components that now read them; zones
 * that had nothing unsaved before stay saved (their serialization moves,
 * their content doesn't). Returns the number adopted. */
uint32_t ed_zones_adopt_raw(KlyEditor *ed);
bool ed_zones_save_all(KlyEditor *ed);
/* Zone of an entity ((InZone, z) target's key), 0 if none. */
KlyZoneKey ed_entity_zone(KlyEditor *ed, KlyEntity e);
void ed_zones_rebake(KlyEditor *ed, KlyZoneKey key);
/* Pumps background work (HLOD bake queue). */
void ed_zones_update(KlyEditor *ed);

/* ---- project files: baselines, unsaved changes, external edits (ed_files.c) ---- */

typedef struct EdFiles EdFiles;
typedef enum EdConflictKind {
    ED_CONFLICT_ZONE,      /* a loaded zone's file */
    ED_CONFLICT_PROJECT,   /* project.kproj, links.klinks, a .kworld */
    ED_CONFLICT_DOC,       /* a clip, timeline or the open graph */
    ED_CONFLICT_TERRAIN,   /* a terrain tile */
} EdConflictKind;
typedef struct EdConflict {
    char *rel;             /* project-relative path */
    EdConflictKind kind;
    bool dirty;            /* the editor has unsaved changes to this file (else: elsewhere) */
    KlyZoneKey zone;
} EdConflict;
typedef enum EdResolve {
    ED_RESOLVE_RELOAD,           /* discard the editor's changes, read the disk */
    ED_RESOLVE_KEEP_MINE,        /* keep the editor's version; the next save writes it */
    ED_RESOLVE_SAVE_THEN_RELOAD, /* save the editor's other changes, then reload */
    ED_RESOLVE_SHOW_BOTH,        /* fills the side-by-side texts (ed_files_show_both) */
} EdResolve;
typedef struct EdFilesStats {
    uint32_t polls, changes, reloads, conflicts, writes;
} EdFilesStats;

void ed_files_open(KlyEditor *ed);
void ed_files_close(KlyEditor *ed);
/* Path relative to the project root (abs itself if outside), for display:
 * either separator style matches the root's. */
const char *ed_files_rel(const KlyEditor *ed, const char *abs);
/* The same relative path as a key (the file ledger, asset lookups): forward
 * slashes, no doubled ones. Written to out, which it returns. */
#define ED_FILES_KEY 1024
const char *ed_files_key(const KlyEditor *ed, const char *abs, char *out, size_t cap);
/* The editor now holds this file's disk content (read or wrote it). */
void ed_files_synced(KlyEditor *ed, const char *abs);
/* Hash of the editor's serialization of a file when it last matched the
 * disk (ed_files_text_hash); 0 = unsaved. */
void ed_files_set_gen(KlyEditor *ed, const char *abs, uint64_t gen);
uint64_t ed_files_gen(KlyEditor *ed, const char *abs);
uint64_t ed_files_text_hash(const KlyStrBuf *text);
/* A world file the editor's serialization still matches (no unsaved
 * change), and taking its current serialization as the baseline. */
bool ed_files_world_clean(KlyEditor *ed, KlyWorld *w);
void ed_files_world_rebase(KlyEditor *ed, KlyWorld *w);
/* Recomputes the gen of project.kproj, links.klinks and every world. */
void ed_files_regen_project(KlyEditor *ed);
/* False (and a conflict queued) when the file changed on disk since the
 * editor last synced it and the user hasn't decided yet. */
bool ed_files_may_write(KlyEditor *ed, const char *abs);
bool ed_files_blocked(KlyEditor *ed, const char *abs);
bool ed_files_blocked_ext(KlyEditor *ed, const char *ext);
/* Writes unless the disk already holds exactly these bytes (or the write
 * is blocked: *blocked); syncs the ledger. */
bool ed_files_write(KlyEditor *ed, const char *abs, const void *data, size_t len, bool *blocked);
/* Writes project.kproj, links.klinks and the worlds that changed. */
bool ed_files_save_project(KlyEditor *ed, uint32_t *written, uint32_t *blocked);
/* Unsaved changes, one name per line; deep also re-serializes loaded
 * zones (edits that bypassed the dirty flags). */
uint32_t ed_unsaved(KlyEditor *ed, KlyStrBuf *names, bool deep);
bool ed_zone_unsaved(KlyEditor *ed, EdResident *r, bool deep);
/* Compares the ledger with the disk (force: hash every file, not only
 * those whose mtime moved) and handles what changed. */
uint32_t ed_files_poll(KlyEditor *ed, bool force);
void ed_files_poll_soon(KlyEditor *ed);
/* After a save: what the editor just wrote becomes the baseline. */
void ed_files_adopt_all(KlyEditor *ed);
void ed_files_update(KlyEditor *ed);
uint32_t ed_files_conflict_count(const KlyEditor *ed);
const EdConflict *ed_files_conflict(const KlyEditor *ed); /* the one prompted for */
bool ed_files_resolve(KlyEditor *ed, EdResolve how);
bool ed_files_show_both(KlyEditor *ed, const char **disk, const char **mine);
EdFilesStats ed_files_stats(const KlyEditor *ed);

/* What subsystems hold and haven't saved (ed_anim_core.c, ed_graph.c,
 * ed_terrain.c), and their in-place reloads. */
uint32_t ed_anim_unsaved(KlyEditor *ed, KlyStrBuf *names);
bool ed_anim_holds(KlyEditor *ed, const char *abs, bool *dirty);
bool ed_anim_reload_file(KlyEditor *ed, const char *abs);
void ed_anim_mark_unsaved(KlyEditor *ed, const char *abs);
uint32_t ed_graph_view_unsaved(KlyEditor *ed, KlyStrBuf *names);
bool ed_graph_view_holds(KlyEditor *ed, const char *abs, bool *dirty);
bool ed_graph_view_reload(KlyEditor *ed, const char *abs);
void ed_graph_view_mark_unsaved(KlyEditor *ed, const char *abs);
void ed_graph_view_mark_saved(KlyEditor *ed);
uint32_t ed_terrain_unsaved(KlyEditor *ed, KlyStrBuf *names);
bool ed_terrain_holds(KlyEditor *ed);
/* Writes the terrain panels' settings into their worlds (idempotent). */
void ed_terrain_apply_settings(KlyEditor *ed);
/* Reloads a zone from its file (its unsaved edits are dropped). */
bool ed_zones_reload(KlyEditor *ed, KlyZoneKey key);
/* Reopens the project from disk, keeping the view (active zone, camera,
 * selection). Undo history and unsaved changes are dropped. */
void ed_project_reload(KlyEditor *ed);

/* ---- reference pickers (ed_inspector.c) ----
 * An Inspector reference field's pick button arms a pick: the next click
 * on an entity (viewport, outliner) or a zone (Zone Map) sets the field
 * instead of selecting, through the Inspector's own undo path. */
enum { ED_PICK_NONE, ED_PICK_ENTITY, ED_PICK_GUID, ED_PICK_ZONE };
typedef struct EdRefPick {
    uint8_t kind;
    KlyEntity entity;      /* the entity being inspected */
    char key[256];         /* the field: "<component>:<path>" */
    bool has_result;
    uint64_t result;
} EdRefPick;
/* An entity pick (ED_PICK_ENTITY or _GUID) or a zone pick is armed. */
bool ed_ref_picking_entity(const KlyEditor *ed);
bool ed_ref_picking_zone(const KlyEditor *ed);
void ed_ref_pick_entity(KlyEditor *ed, KlyEntity e);
void ed_ref_pick_zone(KlyEditor *ed, KlyZoneKey z);
void ed_ref_pick_cancel(KlyEditor *ed);
/* Pickers for panels editing data outside the ECS (ed_inspector.c): an
 * entity GUID (named entities, the viewport / outliner pick button) and an
 * asset of `kinds` (the Inspector's asset kinds, "@clip" for library
 * clips). Inside a kui_props table; true when the value changed. */
#define ED_REF_OWNER ((KlyEntity)0x7fffffffffffffffull) /* EdRefPick.entity of those pickers */
bool ed_ref_guid_field(KlyEditor *ed, const char *scope, const char *label, uint64_t *guid);
bool ed_ref_asset_field(KlyEditor *ed, const char *scope, const char *label, const char *kinds, uint64_t *guid);

/* ---- portals and links (ed_portals.c; kly/editor_links.h) ---- */

typedef struct EdPortals EdPortals;
typedef struct EdPrefabs EdPrefabs;
typedef struct EdPortalLink {
    uint64_t a, b;         /* portal GUIDs; a is the source of a one-way link */
    KlyZoneKey za, zb;
    bool one_way;
} EdPortalLink;
typedef KlyVec(EdPortalLink) EdPortalLinkVec;
void ed_portals_free(KlyEditor *ed);
/* Every portal link of the project (the worlds' and links.klinks' nodes). */
void ed_portal_links(KlyEditor *ed, EdPortalLinkVec *out);
/* The portal surfaces the viewport shows this frame: every linked portal
 * of a loaded zone of the active world whose partner has a face, like the
 * runtime's kly_portal_surfaces (GUID order). */
typedef KlyVec(KlyPortalSurface) EdPortalSurfaceVec;
void ed_portal_surfaces(KlyEditor *ed, EdPortalSurfaceVec *out);
/* Zones of other worlds that linked portals of the active world's
 * resident zones open onto (their zone keys, sorted): the editor loads
 * them read-only for the portal views, as the game streams them in. */
typedef KlyVec(KlyZoneKey) EdZoneKeyVec;
void ed_portal_foreign_zones(KlyEditor *ed, EdZoneKeyVec *out);
/* "name (World / Zone)" of a portal of the project. */
const char *ed_portal_label(KlyEditor *ed, uint64_t guid, char *buf, size_t cap);
/* The link tool: armed, the next portal clicked is linked. */
bool ed_portal_link_picking(const KlyEditor *ed);
void ed_portal_link_pick(KlyEditor *ed, KlyEntity e);
void ed_portal_overlay(KlyEditor *ed, void *draw_list);
/* The Inspector's KlyPortal section: link picker, one-way, Look through. */
void ed_portal_inspector(KlyEditor *ed, KlyEntity e, bool locked);
void ed_probe_inspector(KlyEditor *ed, KlyEntity e, bool locked); /* ed_environment.c */
void ed_portal_add_request(KlyEditor *ed);
void ed_portals_frame(KlyEditor *ed);   /* the Add Portal dialog */
void ed_links_panel(KlyEditor *ed, void *user);
/* Zone-local point under a viewport ray: the nearest object, the terrain,
 * or the active zone's floor (ed_assets.c). */
KlyVec3 ed_surface_point(KlyEditor *ed, KlyVec3 ro, KlyVec3 rd);

/* ---- places: KLY_POINT and KLY_HALF_EXTENTS fields (ed_fields.c) ---- */

typedef struct EdFields EdFields;
void ed_fields_free(KlyEditor *ed);
/* The Inspector's pick button of a point field (key "<component>:<path>"). */
void ed_fields_point_button(KlyEditor *ed, KlyEntity e, const char *component, const char *path, const char *zone_field);
bool ed_fields_picking(const KlyEditor *ed);
/* A viewport click while a point pick is armed (the point under the mouse). */
void ed_fields_pick_click(KlyEditor *ed, KlyVec3 ro, KlyVec3 rd);
void ed_fields_overlay(KlyEditor *ed, void *draw_list);
/* Box handles of the selection: true when the click/drag is theirs. */
bool ed_fields_viewport_input(KlyEditor *ed, KlyVec3 ro, KlyVec3 rd, float mx, float my, bool pressed, bool down);

/* ---- shift effects: the Effects panel (ed_fx.c) ---- */

typedef struct EdFx EdFx;
typedef struct EdTsPanel EdTsPanel;
typedef struct EdScene EdScene;
void ed_fx_panel(KlyEditor *ed, void *user);
void ed_fx_free(KlyEditor *ed);
void ed_fx_update(KlyEditor *ed, float dt);
bool ed_fx_save(KlyEditor *ed);
uint32_t ed_fx_unsaved(KlyEditor *ed, KlyStrBuf *names);
/* Opens an effect in place of the open one, dropping its unsaved changes
 * (after the unsaved-changes prompt, ed_prompt_open_effect). */
bool ed_fx_open_replacing(KlyEditor *ed, const char *rel);
void ed_prompt_open_effect(KlyEditor *ed, const char *rel);
/* Fills the scene's preview blend (false: no preview this frame). */
bool ed_fx_scene(KlyEditor *ed, EdScene *scene);

/* ---- saving, prompts, dialogs, the File menu (ed_prompt.c) ---- */

/* What a save covers. */
enum {
    ED_SAVE_SCENE = 1 << 0,    /* zones, worlds, links, the project, terrain */
    ED_SAVE_DOCS = 1 << 1,     /* clips, timelines, rigs, the open graph */
    ED_SAVE_ALL = ED_SAVE_SCENE | ED_SAVE_DOCS,
};
bool ed_save(KlyEditor *ed, uint32_t scope);
/* What File > Save covers: the document of the focused panel, else the scene. */
uint32_t ed_save_scope_focused(KlyEditor *ed);
void ed_prompt_draw(KlyEditor *ed);
bool ed_prompt_open(const KlyEditor *ed);
void ed_prompt_free(KlyEditor *ed);
/* Dialog purposes. */
typedef enum EdDialogPurpose {
    ED_DIALOG_NONE,
    ED_DIALOG_OPEN_PROJECT,
    ED_DIALOG_NEW_LOCATION,
    ED_DIALOG_IMPORT_ASSETS,
    ED_DIALOG_HEIGHTMAP,       /* the Terrain panel's heightmap file */
    ED_DIALOG_BUILD_OUTPUT,    /* the Build Game panel's output folder */
    ED_DIALOG_UI_FONT,         /* the UI Layout panel's Add font (into ui/fonts/) */
    ED_DIALOG_PART_GUIDE,      /* Export Part Guide: where the guide goes */
    ED_DIALOG_COUNT
} EdDialogPurpose;
void ed_dialog_request(KlyEditor *ed, EdDialogPurpose purpose);

/* ---- Build Game panel (ed_gamebuild.c) ---- */
void ed_gamebuild_panel(KlyEditor *ed, void *user);
void ed_gamebuild_update(KlyEditor *ed);
void ed_gamebuild_free(KlyEditor *ed);
/* The output folder: the panel's, and the native dialog's answer. */
const char *ed_gamebuild_output(KlyEditor *ed);
void ed_gamebuild_output_picked(KlyEditor *ed, const char *path);
/* The last build's diagnostics in the Problems panel: count (errors in
 * *errors), and its rows drawn (row numbers ImGui ids). */
uint32_t ed_gamebuild_problem_count(const KlyEditor *ed, uint32_t *errors);
void ed_gamebuild_problems(KlyEditor *ed, int *row);
/* The default folder for new projects (Documents/Klytotech Projects). */
const char *ed_projects_dir(KlyEditor *ed);
/* Copies files into <project>/assets/<subdir> (a glTF with the buffers
 * and images it names); returns how many were imported. */
uint32_t ed_import_assets(KlyEditor *ed, const char *const *paths, uint32_t count, const char *subdir);
/* The same, adding each imported file's path relative to assets/ to rel. */
uint32_t ed_import_assets_to(KlyEditor *ed, const char *const *paths, uint32_t count, const char *subdir, KlyPathList *rel);
void ed_file_menu_extra(KlyEditor *ed, const char *after_command);
void ed_title_update(KlyEditor *ed);
void ed_copy_text(KlyEditor *ed, const char *text);

/* ---- viewport (ed_viewport.c) ---- */

typedef enum EdGizmo { ED_GIZMO_MOVE, ED_GIZMO_ROTATE, ED_GIZMO_SCALE } EdGizmo;

typedef struct EdSnapSettings {
    bool grid;             /* grid snapping on */
    float grid_unit;       /* per-world default unit (metres) */
    float tool_unit;       /* per-tool override; 0 = use grid_unit */
    bool rotate;
    float rotate_deg;
    bool scale;
    float scale_step;
    uint8_t object_mode;   /* EdObjectSnap: none, vertex, edge, face, pivot */
    bool surface_align;    /* align to the surface normal on drop */
} EdSnapSettings;

typedef struct EdCamera {
    KlyVec3 pos;           /* active-zone local */
    float yaw, pitch;      /* radians; yaw 0 looks down -Z */
    float fov_y;
    float speed;
} EdCamera;

/* An entity drawn this frame (for picking and object snapping). */
typedef struct EdPickable {
    KlyEntity e;
    KlyZoneKey zone;
    KlyMat4 model;         /* unit cube -> active-zone space */
} EdPickable;
typedef KlyVec(EdPickable) EdPickList;

typedef struct EdViewport {
    EdCamera cam;
    EdPickList pick;
    float rot_acc;         /* rotation drag accumulated below the snap step */
    EdGizmo gizmo;
    EdSnapSettings snap;
    float x, y, w, h;      /* last screen rect of the image */
    bool hovered;
    /* drag state */
    bool dragging;
    bool drag_scripted;    /* kly_editor_drag_selected: not driven by the mouse */
    int drag_axis;         /* 0..2, -1 = free */
    KlyVec3 drag_start_pos;
    KlyVec3 drag_grab;     /* world point grabbed on the axis */
    KlyTransform drag_before;
    uint32_t blocked_faces;    /* KLY_FACE_BIT of limit faces blocking the drag */
    KlyAabb blocked_box;
    /* locked entity clicked in another zone */
    KlyEntity locked_click;
    KlyZoneKey locked_zone;
    uint32_t image_w, image_h; /* scene image size */
    bool show_grid;
    bool show_sky;             /* the world's sky behind the scene instead of the theme's background */
    bool show_lights;          /* the scene's KlyLights light the viewport (on by default) */
    float speed_shown;         /* seconds left showing the fly speed (changed with the wheel) */
    uint32_t bake_probes;      /* frames left that capture every light probe (kly_editor_bake_probes) */
    /* the Environment panel's sky preview: seconds after the celestial
     * system's start the viewport shows (not saved; 0 = the start) */
    double sky_preview;
    /* the selected spatial Sound Emitter's spheres, drawn this frame: its
     * place (active-zone metres) and min / max distance (0 = none drawn) */
    KlyVec3 sound_pos;
    float sound_radius[2];
} EdViewport;

void ed_viewport_init(KlyEditor *ed);
void ed_viewport_panel(KlyEditor *ed, void *user);
KlyMat4 ed_viewport_view(const KlyEditor *ed);
KlyMat4 ed_viewport_proj(const KlyEditor *ed);
/* Zone-local -> screen (viewport) position relative to the active zone;
 * false when behind the camera. */
bool ed_viewport_project(const KlyEditor *ed, KlyVec3 p, float *sx, float *sy);
/* Offset of a zone's origin from the active zone's origin (metres). */
KlyVec3 ed_zone_offset(const KlyEditor *ed, KlyIVec3 anchor);
/* Ray through a viewport pixel in active-zone space. */
void ed_viewport_ray(const KlyEditor *ed, float sx, float sy, KlyVec3 *origin, KlyVec3 *dir);
/* Moves an entity of the active zone, clamping its box to the placement
 * limit; records blocked faces for the overlay. Returns the applied pos. */
KlyVec3 ed_place_entity(KlyEditor *ed, KlyEntity e, KlyVec3 want_pos, bool *blocked);
KlyAabb ed_entity_box(KlyEditor *ed, KlyEntity e, const KlyTransform *t);
/* A 3D segment in active-zone space onto an ImDrawList (clipped to the
 * near plane); colour is ImGui's packed ABGR. */
void ed_viewport_line(KlyEditor *ed, void *draw_list, KlyVec3 a, KlyVec3 b, uint32_t col, float thick);

/* Scene extraction for the GPU (ed_viewport.c fills, ed_scene_gpu.c draws).
 * Meshes are drawn from the project's cooked assets through the renderer's
 * asset library (kly/render_assets.h), like the runtime draws them; boxes
 * are proxies for entities without a mesh (and meshes that can't be
 * resolved). Transforms are zone-local; zones are offset from the active
 * zone. */
typedef struct EdSceneBox {
    KlyMat4 model;         /* unit cube -> zone space */
    uint32_t color;        /* 0xRRGGBBAA */
    uint32_t zone;         /* index into EdScene.zones */
    bool selected;
    bool dual_quaternion;  /* skinning mode (characters: dual quaternions) */
} EdSceneBox;
typedef struct EdSceneMesh {
    uint64_t model;        /* model asset GUID, or 0: resolve `path` */
    const char *path;      /* asset path (tile kit meshes); valid for the frame */
    uint32_t mesh;
    KlyMat4 transform;     /* mesh -> zone space */
    KlyMat4 proxy;         /* unit cube -> zone space, drawn if the mesh is unknown */
    uint32_t proxy_color;
    uint32_t zone;
    bool selected;
    uint64_t material;     /* KlyStaticMesh.material (.kmat GUID), 0 = the model's */
} EdSceneMesh;
/* A skinned mesh posed for the frame (animated entities: the selected one
 * in its animation preview, others at rest). The palette maps mesh space
 * to zone space; the GPU skins it like the runtime does (kly/anim_gpu.h). */
typedef struct KlyAnimMesh KlyAnimMesh;
typedef struct KlyMaterialDesc KlyMaterialDesc;
/* An RGBA8 texture (all mips, largest first) a skin's materials sample,
 * sRGB colour or linear data; key identifies the content (uploaded once
 * per key). */
typedef struct EdSceneSkinTexture {
    uint64_t key;
    const uint8_t *pixels;
    uint32_t width, height, mip_count;
    bool linear;
} EdSceneSkinTexture;
typedef struct EdSceneSkin {
    uint64_t key;          /* instance cache key (the entity) */
    const KlyAnimMesh *mesh; /* the editor's animation library: valid for the frame */
    uint64_t mesh_gen;     /* changes when the library replaced the mesh */
    uint64_t model;        /* model GUID for materials, 0 = default */
    uint32_t first_matrix, joint_count; /* EdScene.skin_matrices */
    uint32_t first_weight, morph_count; /* EdScene.skin_weights (0: the mesh's defaults) */
    uint32_t zone;         /* index into EdScene.zones */
    bool selected;
    bool dual_quaternion;  /* skinning mode (meshes with centres of rotation, like characters', use those) */
    /* materials (characters: the bake's), valid for the frame; NULL = the model's */
    const KlyMaterialDesc *mats;
    uint32_t mat_count;
    /* textures of those materials (characters' baked skin, eyes, hair and
     * clothes): mat_texture[m] indexes textures for its base colour,
     * normal and ORM maps (KlyCharMaterial's), -1 none */
    const EdSceneSkinTexture *textures;
    uint32_t texture_count;
    const int8_t (*mat_texture)[3];
    KlyMat4 object;        /* the entity's transform in its zone (the palette's) */
    /* levels of detail (characters' hair, as the runtime's
     * rt_anim_set_material_lod): the materials left out at each, by the
     * share of the view's height lod_size covers (0: always full) */
    uint64_t lod_hide[3];
    float lod_size, lod_screen[2];
} EdSceneSkin;
typedef struct EdSceneZone {
    KlyZoneKey key;
    uint32_t revision;
    uint8_t tier;
    /* NULL: the active world's. Else another world's zone, drawn only in
     * the views through portals into it, its offset relative to `base` (a
     * cell of that world) */
    KlyWorld *world;
    KlyIVec3 base;
    KlyVec3 offset;        /* origin relative to the active zone (or base) */
    KlyAabb core;          /* zone-local core bounds (tier visuals) */
    uint32_t first_box, box_count;
    uint32_t first_mesh, mesh_count;
} EdSceneZone;
typedef struct EdSceneLight {
    uint64_t guid;
    KlyRenderLight light;  /* position relative to the active zone */
} EdSceneLight;
typedef struct EdSceneProbe {
    uint64_t guid;
    KlyProbeDesc desc;     /* center relative to the active zone */
} EdSceneProbe;
typedef struct EdScene {
    KlyVec(EdSceneZone) zones;
    KlyVec(EdSceneBox) boxes;
    KlyVec(EdSceneMesh) meshes;
    KlyVec(EdSceneSkin) skins;
    KlyVec(KlyMat4) skin_matrices;
    KlyVec(float) skin_weights;
    KlyMat4 view, proj;    /* active-zone relative camera */
    KlyVec3 cam_pos;
    KlyWorld *world;       /* the active world, and its active zone's anchor */
    KlyIVec3 anchor;
    KlyQuat cam_rot;       /* looking down its -Z */
    float near_m;
    /* linked portals of the active world's loaded zones, GUID order
     * (ed_portal_surfaces): drawn through the runtime's portal renderer */
    EdPortalSurfaceVec portals;
    uint32_t width, height;
    uint32_t clear;        /* 0xRRGGBBAA */
    uint32_t accent;       /* selection outline, 0xRRGGBBAA */
    uint32_t tint_full;    /* Full neighbours' tint, 0xRRGGBBAA */
    KlyTerrain *terrain;   /* the active world's terrain (may be NULL) */
    KlyDVec3 cam_world;    /* camera position in that world, metres */
    /* the active world's environment (lighting, grade), read from its
     * `environment` node when the scene was built (a copy: the world's
     * extras are rewritten in place, e.g. by a terrain stroke, before the
     * scene is drawn), and whether its sky is drawn behind the scene */
    KlyEnvironmentDesc environment;
    bool sky;
    /* env_set: env is what the view lights with instead of that node (the
     * node with the winning KlyEnvironment of the active world's resident
     * zones over it, like the game's: kly_environment_override) */
    bool env_set;
    KlyEnvironmentDesc env;
    double sky_time;       /* celestial seconds the sky shows (the start, or the Environment panel's preview) */
    /* KlyLights of the active world's resident zones (positions relative to
     * the active zone, GUID order), drawn like the game's; none when the
     * viewport's lights are off (EdViewport.show_lights) */
    KlyVec(EdSceneLight) lights;
    /* KlyLightProbes of the same zones (GUID order; none with the lights
     * off), and whether the next frame captures them all (Bake probes) */
    KlyVec(EdSceneProbe) probes;
    bool bake_probes;
    /* a panel's view of one of the viewport's skins (ed_scene_gpu_add_panel):
     * that skin's key, and the camera in the skin's object space (eye,
     * target, up); view/proj/cam_pos and skins are the panel's own scene,
     * drawn when the viewport doesn't draw that skin this frame */
    uint64_t share_key;
    KlyVec3 share_eye, share_target, share_up;
    /* the Effects panel's preview: the scene blended into the empty sky
     * with this blend (ed_fx.c) */
    bool fx_preview;
    KlyShiftBlend fx_blend;
    /* the active world's ocean and its KlyWater volumes (camera-relative,
     * GUID order) at the Environment panel's preview time (ed_water.c),
     * and its wind there (has_wind: the world has one) */
    KlyWaterView water;
    KlyVec(KlyWaterBodyView) water_bodies;
    bool has_wind;
    KlyVec3 wind;
} EdScene;

/* ---- GPU (ed_gpu.c) ---- */

EdGpu *ed_gpu_create(KlyRhi *rhi);
void ed_gpu_destroy(EdGpu *g);
/* Processes ImGui texture requests (font atlas creation/updates). */
void ed_gpu_textures(EdGpu *g, ImDrawData *dd);
/* ImTextureID of the viewport scene image for this frame (drawn into the
 * same render graph); 0 without a GPU. */
uint64_t ed_gpu_scene_texture(EdGpu *g, const EdScene *scene);
/* The same for a panel's scene (one per frame: the Character panel's
 * preview), drawn by the viewport's scene renderer as a second view (its
 * own view history); a skin it shares with the viewport (share_key) is the
 * viewport's GPU instance seen from the panel's camera. 0 without a GPU. */
uint64_t ed_gpu_panel_scene_texture(EdGpu *g, const EdScene *scene);
/* A new frame is being built: the scenes the last one showed aren't drawn
 * unless it asks for them again (they may be stale by now). */
void ed_gpu_frame_begin(EdGpu *g);
/* The Character panel's front view scene (NULL until the panel drew with a
 * GPU), and a character entity's viewport pose (posed, hair and legs
 * simulated; bone models, NULL if not drawn). */
const EdScene *ed_char_panel_scene(const KlyEditor *ed);
const KlyMat4 *ed_char_view_models(const KlyEditor *ed, KlyEntity e, uint32_t *count);
/* The Character panel's Expression preview (editor-only, never saved):
 * expression `name` (kly_char_expression_name; NULL or "" none) at
 * strength 0..1 on entity e's preview and viewport bake. False for an
 * unknown name. */
bool ed_char_set_expression_preview(KlyEditor *ed, KlyEntity e, const char *name, float strength);
/* The weight entity e's preview draws morph `name` with (NaN: no bake or
 * no such morph; tests). */
float ed_char_preview_morph_weight(const KlyEditor *ed, KlyEntity e, const char *name);
/* ImTextureID of a CPU image (play-mode frames), re-uploaded when its
 * generation changes. Slots: 0 play mode, 3 the Character panel, 4 the UI
 * Preview's text. */
#define ED_CPU_SLOT_UI_PREVIEW 4
uint64_t ed_gpu_cpu_texture(EdGpu *g, uint32_t slot, const uint8_t *rgba, uint32_t w, uint32_t h, uint64_t gen);
/* Play mode's zero-copy frames: whether the editor's device can import
 * external memory (and its UUIDs), and the latest frame from the child's
 * buffer `b` copied on the GPU into slot `slot` (importing the buffer when
 * its generation changed: mem's handle then belongs to the RHI on POSIX).
 * 0 with *failed set when the import failed. */
typedef struct KlyExternalMemory KlyExternalMemory;
bool ed_gpu_external_ok(const EdGpu *g, uint8_t device_uuid[16], uint8_t driver_uuid[16]);
uint64_t ed_gpu_external_frame(EdGpu *g, uint32_t slot, uint32_t b, KlyExternalMemory *mem, uint32_t w, uint32_t h,
                               uint32_t generation, bool *failed);
bool ed_gpu_render_offscreen(EdGpu *g, ImDrawData *dd, uint32_t w, uint32_t h, uint8_t *out, KlyEditorFrameStats *st);
bool ed_gpu_present(EdGpu *g, ImDrawData *dd, KlySwapchain *sc, KlyEditorFrameStats *st);
/* Drops the scene renderer's GPU copies of a terrain (before destroying it). */
void ed_gpu_release_terrain(EdGpu *g, const KlyTerrain *t);
/* The project's asset database and its generation (ed_assets.c). */
void ed_gpu_set_assets(EdGpu *g, KlyAssetDb *db, uint64_t generation);
/* ImTextureID of an asset's thumbnail (kind 1 = model, 2 = image), cached by
 * GUID and cook key; 0 while it is being made (a few per frame). */
uint64_t ed_gpu_thumbnail(EdGpu *g, uint64_t guid, uint64_t cook_key, uint32_t kind);
uint32_t ed_gpu_thumbnail_count(const EdGpu *g);
/* GPU memory held by thumbnails, and its cap (0 = the default, 32 MiB). */
uint64_t ed_gpu_thumbnail_bytes(const EdGpu *g);
void ed_gpu_set_thumbnail_budget(EdGpu *g, uint64_t bytes);
/* Scene renderer (ed_scene_gpu.c), called by ed_gpu.c inside the frame. */
typedef struct EdSceneGpu EdSceneGpu;
typedef struct KlyRenderGraph KlyRenderGraph;
EdSceneGpu *ed_scene_gpu_create(KlyRhi *rhi);
void ed_scene_gpu_destroy(EdSceneGpu *s);
/* Adds the scene's passes; returns the colour graph texture id (0 = none). */
uint32_t ed_scene_gpu_add(EdSceneGpu *s, KlyRenderGraph *g, const EdScene *scene);
/* A panel's scene through the same renderer, after the main scene (which
 * may be NULL) of the frame: a view of its own (own history); the skin
 * the panel shares with the main scene is that scene's instance, else the
 * panel's skins get instances of their own (kept while drawn). */
uint32_t ed_scene_gpu_add_panel(EdSceneGpu *s, KlyRenderGraph *g, const EdScene *panel, const EdScene *main);
/* Local bounds of a model's mesh from the project's cooked assets (picking). */
bool ed_scene_gpu_mesh_bounds(EdSceneGpu *s, uint64_t model, uint32_t mesh, KlyAabb *out);
/* The same bounds for placement, also without a GPU (headless editor):
 * the GPU scene's copy, else read from the cooked file. */
bool ed_mesh_bounds(KlyEditor *ed, uint64_t model, uint32_t mesh, KlyAabb *out);
void ed_scene_gpu_set_assets(EdSceneGpu *s, KlyAssetDb *db, uint64_t generation);
/* Ages released zones and textures (end of every frame). */
void ed_scene_gpu_frame_end(EdSceneGpu *s);
/* Blocks until every upload so far is resident; the next frame also waits
 * for the zones it cooks (kly_editor_wait_resident). */
void ed_scene_gpu_wait_resident(EdSceneGpu *s);
/* A thumbnail's source: a graph texture (models, rendered size x size) or a
 * bindless texture (images). */
typedef struct EdThumbSource {
    uint32_t color;        /* KlyRgTexture id, 0 = none */
    uint32_t bindless;
} EdThumbSource;
/* Thumbnails, previews and node previews upload their zones like the scene
 * (asynchronously) and draw once resident: until then they report
 * ED_GPU_WAITING (ask again next frame; kly_editor_wait_resident makes the
 * next frame draw them). */
enum { ED_GPU_FAILED = 0, ED_GPU_DRAWN = 1, ED_GPU_WAITING = 2 };
int ed_scene_gpu_thumbnail(EdSceneGpu *s, KlyRenderGraph *g, uint64_t guid, uint32_t kind, uint32_t size, uint32_t clear,
                           EdThumbSource *out);
typedef struct EdSceneGpuStats {
    uint32_t meshes, proxies; /* last frame: mesh instances drawn, boxes drawn */
    uint32_t skinned;         /* skinned meshes drawn */
    uint32_t panel_skinned;   /* a panel's skins drawn with instances of their own */
    bool panel_shared;        /* the panel drew the viewport's instance */
    uint32_t skin_instances;  /* GPU skinning instances held (viewport and panel) */
    uint64_t rebake_bytes;    /* re-baked mesh contents uploaded to instances kept in place */
    uint32_t tinted_zones;    /* Full / LOD zones the tier pass covered */
    uint32_t textures;        /* resident GPU textures */
    uint32_t models;          /* cooked models known */
    uint32_t lights;          /* KlyLights the viewport drew */
    KlyProbeStats probes;     /* its light probes */
    uint32_t portal_views;    /* portal views rendered (kly_portal_render_stats) */
    bool lut;                 /* the grade's LUT applied */
} EdSceneGpuStats;
EdSceneGpuStats ed_scene_gpu_stats(const EdSceneGpu *s);
/* The viewport's scene renderer (NULL without a GPU). */
EdSceneGpu *ed_gpu_scene(EdGpu *g);
/* Shader-graph materials, live (ed_shader.c): a graph's compiled data
 * replaces its cooked data in the scene library and the renderer swaps its
 * pipelines; layout or flag changes recook the viewport's zones. A
 * material file's values likewise. */
void ed_scene_gpu_material_shader(EdSceneGpu *s, uint64_t key, const KlyMaterialShaderData *d);
void ed_scene_gpu_material_file(EdSceneGpu *s, uint64_t material, const KlyMaterialFile *m);
/* Renders a preview mesh (0 sphere, 1 plane, 2 cube) with a graph's shader
 * (key) and default parameters (d) into size x size; out->color. */
int ed_scene_gpu_material_preview(EdSceneGpu *s, KlyRenderGraph *g, uint64_t key, const KlyMaterialShaderData *d,
                                  uint32_t shape, float yaw, uint64_t model, uint32_t size, uint32_t clear, EdThumbSource *out);
/* Material previews: slot 0 the Shader Graph panel's, 1 the Material
 * panel's; `mat` overrides the graph's parameter defaults (NULL: none). */
#define ED_MATERIAL_PREVIEWS 2u
int ed_scene_gpu_material_preview_in(EdSceneGpu *s, KlyRenderGraph *g, uint32_t slot, uint64_t key,
                                     const KlyMaterialShaderData *d, const KlyMaterialFile *mat, uint32_t shape, float yaw,
                                     uint64_t model, uint32_t size, uint32_t clear, EdThumbSource *out);
/* A node preview: the preview module `d` (kly_shader_graph_preview_generate,
 * compiled) registered under `key` and drawn unlit over the unit square,
 * straight on (BASIC path: the value as it is, clamped), or with mesh set
 * on the material preview's mesh (shape and model as for
 * ed_scene_gpu_material_preview, seen like it); slot keeps a zone per
 * preview target. */
/* The open shader graph's latest generation (its static offset program
 * among the rest) and its key (asset GUID); NULL without one. */
const KlyMaterialShaderData *ed_shader_live_data(KlyEditor *ed, uint64_t *graph);
/* The open shader graph changed: terrains take its static offsets again. */
void ed_terrain_shader_changed(KlyEditor *ed);

typedef struct EdNodePreviewMesh {
    bool on;
    uint32_t shape;
    uint64_t model;
    float yaw;
} EdNodePreviewMesh;
int ed_scene_gpu_node_preview(EdSceneGpu *s, KlyRenderGraph *g, uint32_t slot, uint64_t key, const KlyMaterialShaderData *d,
                              const EdNodePreviewMesh *mesh, uint32_t size, EdThumbSource *out);
/* ImTextureID of the Shader Graph panel's material preview, rendered in
 * this frame's graph (0 until the first one is done). */
/* shape 0 sphere, 1 plane, 2 cube, 3 the model asset `model` (its meshes, every material the preview's) */
uint64_t ed_gpu_material_preview(EdGpu *g, uint64_t key, const KlyMaterialShaderData *d, uint32_t shape, float yaw,
                                 uint64_t model);
uint64_t ed_gpu_material_preview_in(EdGpu *g, uint32_t slot, uint64_t key, const KlyMaterialShaderData *d,
                                    const KlyMaterialFile *mat, uint32_t shape, float yaw, uint64_t model);
/* Node previews (Shader Graph panel): the preview module `d` (with SPIR-V)
 * drawn over the unit square (or the preview mesh) into slot's
 * ED_NODE_PREVIEW_SIZE target, once per stamp and at most
 * ED_NODE_PREVIEWS_PER_FRAME slots a frame (the rest wait, oldest request
 * first); the texture once the stamp was rendered, the slot keeps showing
 * its latest image (0 before the first). Slots are made on demand, up to
 * ED_NODE_PREVIEW_MAX (a bound on memory, 64 KiB of target each, not a
 * per-graph cap in practice). `d` must stay valid until the next frame
 * renders. */
#define ED_NODE_PREVIEW_MAX 1024u
#define ED_NODE_PREVIEWS_PER_FRAME 4u
#define ED_NODE_PREVIEW_SIZE 64u
uint64_t ed_gpu_node_preview(EdGpu *g, uint32_t slot, uint64_t key, const KlyMaterialShaderData *d,
                             const EdNodePreviewMesh *mesh, uint64_t stamp);
void ed_scene_gpu_release_terrain(EdSceneGpu *s, const KlyTerrain *t);

/* ---- Character panel (ed_char.c) ---- */

void ed_char_panel(KlyEditor *ed, void *user);
void ed_char_free(KlyEditor *ed);
/* The parts and wear the panel lists and the viewport bakes with (the
 * project's cooked character folder, then the installed one); opened on
 * first use. */
const struct KlyCharLibrary *ed_char_library(KlyEditor *ed);
/* The library opened again (the project's compiled items changed): the
 * panel lists what is there now and every character re-bakes. */
void ed_char_library_reload(KlyEditor *ed);
/* The base the panel and the viewport bake with (loaded on first use; NULL
 * if there is none). */
struct KlyCharBase *ed_char_base(KlyEditor *ed);
/* The part guide of the project's base (what tools/blender/parts builds
 * parts from) written to path (NULL: <project>/characters/part_guide.json);
 * says where in the console. False if there is no base or no file. */
bool ed_char_export_part_guide(KlyEditor *ed, const char *path);
/* The default path above, into out. */
void ed_char_part_guide_path(const KlyEditor *ed, char *out, size_t cap);
/* The Blender scripts an install ships (share/klytotech/blender: the part
 * scripts, blend_export.py, the .kanim add-on), into out; false if none. */
bool ed_blender_scripts_dir(char *out, size_t cap);

/* ---- character part and wear sources (ed_charsrc.c) ----
 * part.kpart folders and .mhclo files under assets/, compiled against the
 * editor's base into .klyto/cooked/character/project when they change. */
typedef struct EdCharSrc EdCharSrc;
typedef struct EdCharSrcStatus {
    bool wear;            /* a .mhclo (else a part.kpart) */
    bool compiled;        /* the last compile succeeded */
    bool has_output;      /* an output is in use (the last good one) */
    bool compiling;       /* compiling now, on a worker */
    const char *id;       /* the item's id ("" before a compile) */
    const char *error;    /* why the last compile failed (NULL: it didn't) */
    const char *note;     /* a warning of the last compile (no licence given), or NULL */
} EdCharSrcStatus;
EdCharSrc *ed_charsrc_create(const char *root);
void ed_charsrc_destroy(EdCharSrc *s);
/* The UI thread, every asset update (changed: a scan saw a change). Takes
 * a finished batch's results; then, on a change, removes the outputs of
 * sources gone and starts a batch of the sources whose inputs changed on
 * jobs (NULL: compiles here). Opens the Character panel's library again
 * when outputs changed; the old one stays meanwhile. */
struct KlyJobSystem;
void ed_charsrc_update(KlyEditor *ed, EdCharSrc *s, KlyAssetDb *db, struct KlyJobSystem *jobs, bool changed);
/* Waits for the batch out and takes it (and one of changes seen meanwhile). */
void ed_charsrc_wait(KlyEditor *ed, EdCharSrc *s, KlyAssetDb *db, struct KlyJobSystem *jobs);
/* Waits for the batch out and records it, without opening the library (closing). */
void ed_charsrc_finish(EdCharSrc *s);
/* A batch out, or a change waiting for one. */
bool ed_charsrc_busy(const EdCharSrc *s);
/* The source at rel (relative to assets/) compiles at the next pass. */
void ed_charsrc_forget(EdCharSrc *s, const char *rel);
/* The source at rel: false if rel is none. Strings valid until the next pass. */
bool ed_charsrc_status(const EdCharSrc *s, const char *rel, EdCharSrcStatus *out);
/* Compiles run, of which failed, and the passes that changed outputs (tests). */
uint32_t ed_charsrc_stats(const EdCharSrc *s, uint32_t *failures, uint64_t *generation);
/* The project's (ed_assets.c), and a pass now if a scan saw a change. */
EdCharSrc *ed_asset_charsrc(const KlyEditor *ed);
void ed_asset_charsrc_update(KlyEditor *ed);
/* Waits for the compiles out (a game build reads their outputs). */
void ed_asset_charsrc_wait(KlyEditor *ed);
/* Records the compiles out without opening the library (project close). */
void ed_asset_charsrc_finish(KlyEditor *ed);
/* Characters in the viewport (ed_char.c): an entity with a KlyCharacter
 * (and no KlySkinnedMesh of its own) is baked through the runtime's path
 * (KlyCharBaker -> kly_char_bake_anim_mesh_ex / _skeleton_ex, live shape
 * morphs so slider drags only move weights) and added to the scene as a
 * skinned mesh at rest. Begin drops the bakes of entities no longer seen. */
void ed_char_scene_begin(KlyEditor *ed);
bool ed_char_scene_skin(KlyEditor *ed, KlyEntity e, KlyMat4 object, uint32_t zone, bool selected, KlyAabb *bounds);

/* ---- Shader Graph panel (ed_shader.c) ---- */

void ed_shader_init(KlyEditor *ed);
void ed_shader_update(KlyEditor *ed);
/* Slang errors of a graph from a runtime's background compile (the play
 * process): badges on its nodes while it is open, until it compiles here. */
void ed_shader_runtime_diags(KlyEditor *ed, uint64_t graph, const KlyGraphDiag *diags, uint32_t count);
void ed_shader_panel(KlyEditor *ed, void *user);
void ed_shader_free(KlyEditor *ed);
/* Writes the open shader graph to its file (kly_editor_save); the asset
 * database recooks it for the game. */
bool ed_shader_save(KlyEditor *ed);
/* Picker of material assets for KlyStaticMesh.material (Inspector). */
bool ed_shader_ref_source(KlyEditor *ed, const char *comp, const char *field, KuiPickSource *out);
/* The shader-graph file list is stale (a graph or material was created). */
void ed_shader_files_changed(KlyEditor *ed);
/* Is assets/<rel> a .kgraph of type "shader"? (cached per path and size) */
bool ed_shader_is_shader_file(KlyEditor *ed, const char *rel);
/* A graph's compiled data in the viewport's scene library (cooked, or the
 * open graph's live compile), registered with its renderer; NULL if none. */
const KlyMaterialShaderData *ed_scene_gpu_shader(EdSceneGpu *s, uint64_t graph);

/* ---- materials (ed_material.c) ---- */
void ed_material_panel(KlyEditor *ed, void *user);
void ed_material_free(KlyEditor *ed);
void ed_material_close(KlyEditor *ed);
/* Asset picker with thumbnails; kind: "kmat", "image", "graph" (shader
 * graphs) or "source" (shader graphs and materials). */
bool ed_material_picker(KlyEditor *ed, const char *label, const char *kind, uint64_t *guid);
/* A material slot outside the ECS (tile pieces, terrain layers, foliage
 * types): picker with thumbnails, drop target, Edit button. Inside a
 * kui_props table; anchors material.slot.<scope>.<label> and
 * material.edit.<scope>.<label>. */
bool ed_material_slot_field(KlyEditor *ed, const char *scope, const char *label, uint64_t *guid);
/* The Edit button after a material field (opens the Material panel). */
void ed_material_edit_button(KlyEditor *ed, const char *scope, const char *label, uint64_t guid);
bool ed_material_open_path(KlyEditor *ed, const char *rel);

/* ---- UI layouts and styles (ed_ui.c) ---- */
void ed_ui_panel(KlyEditor *ed, void *user);
void ed_ui_preview_panel(KlyEditor *ed, void *user);
void ed_ui_free(KlyEditor *ed);
void ed_ui_close(KlyEditor *ed);
bool ed_ui_open_path(KlyEditor *ed, const char *project_rel);

/* ---- UI test anchors (ed_kui.c) ---- */

void ed_kui_begin_frame(KlyEditor *ed);
void ed_kui_anchor(const char *label);  /* records the last item's rect */
void ed_kui_anchor_rect(const char *label, float x, float y, float w, float h);
/* The value a widget shows (a text field's text, a number as drawn), kept
 * with its anchor for kly_editor_ui_value; only while names are recorded. */
void ed_kui_anchor_value(const char *label, const char *fmt, ...) KLY_PRINTF(2, 3);
/* While set, every anchor is also recorded as scope + label (the
 * Inspector's inspector.field.<component>.<label>); NULL or "" clears.
 * Returns the scope it replaces (copied into prev, may be NULL). */
void ed_kui_anchor_scope(const char *scope, char *prev, size_t prev_cap);
/* A key icon drawn by the next kui_prop_label in its label column (the
 * inspector's "key this field"); state 0 not animated, 1 animated, 2 keyed
 * at the cursor. kui_prop_label disarms it and sets `clicked`. */
typedef struct EdKuiKeySlot {
    bool armed, clicked;
    int state;
    char anchor[160];
} EdKuiKeySlot;
extern EdKuiKeySlot ed_kui_key;
/* A revert arrow the next kui_prop_label draws in its label column, left
 * of the key icon (a prefab instance's overridden field); disarmed there,
 * `clicked` set. */
extern EdKuiKeySlot ed_kui_revert;
/* What the next kui_prop_label shows instead of its label (the label stays
 * the widget's id and anchor), with tooltip on hover: the inspector's
 * friendly field names over the raw ones. NULL clears it. take: returns
 * and clears it (rows that draw no kui_prop_label: tree nodes). */
void ed_kui_next_display(const char *text, const char *tooltip);
bool ed_kui_take_display(char *out, size_t cap);
/* Display names: a component's ("KlyRigidBody" -> "Rigid Body", a script's
 * "JacDoor" -> "Jac Door") and a field's (its KLY_DISPLAY name, else
 * "half_extents" -> "Half Extents"). */
void ed_component_display_name(const char *raw, char *out, size_t cap);
void ed_field_display_name(const KlyFieldDesc *f, const char *raw, char *out, size_t cap);
/* An enum value's display name ("ThirdPerson" -> "Third Person",
 * "first_frame" -> "First Frame", "EaseInOut" -> "Ease In Out") and a
 * panel label's ("ease in curve" -> "Ease In Curve", "font-size" ->
 * "Font Size"). */
void ed_enum_display_name(const char *raw, char *out, size_t cap);
void ed_label_display_name(const char *raw, char *out, size_t cap);
/* kui_prop_enum / _flags over raw enum names: shown humanised, the raw
 * name on hover; the combo's items are anchored by both names. */
bool ed_prop_enum_raw(const char *label, int64_t *v, const char *const *raw, const int64_t *values, uint32_t count);
bool ed_prop_flags_raw(const char *label, int64_t *v, const char *const *raw, const int64_t *values, uint32_t count);
/* While on (nests), kui_prop_label shows its label humanised like the
 * Inspector's field names (ed_label_display_name), the raw one on hover;
 * the raw label stays the widget's id and anchor. Panels that draw their
 * own property rows (Timeline, Splines, UI Layout) turn it on. */
void ed_kui_humanise_labels(bool on);
/* Opens a project file (project-relative: "assets/fx/glow.kfx",
 * "ui/hud.kui", "tilesets/interior.ktiles", "scripts/Door.c") in its
 * editor and shows that panel: the Assets panel's double-click. */
bool ed_open_project_file(KlyEditor *ed, const char *project_rel);
/* The New Script dialog (ed_modules.c), drawn by the shell. */
void ed_new_source_draw(KlyEditor *ed);
/* <project>/.klyto/replays/last.krec: Record's file, Replay's input. */
void ed_play_recording_path(const KlyEditor *ed, char *out, size_t cap);
/* The player's settings Play reads and writes (<project>/.klyto/settings.user). */
void ed_play_settings_path(const KlyEditor *ed, char *out, size_t cap);

/* ---- console ---- */

/* A Console line: the whole message (no length limit). */
typedef struct EdLogLine {
    uint8_t level;
    char *text;
} EdLogLine;
#define ED_LOG_LINES_DEFAULT 5000u  /* the Console's history, unless the user chose another (editor.kdl) */
#define ED_LOG_LINES_MIN 100u
#define ED_LOG_LINES_MAX 1000000u
typedef struct EdConsole EdConsole;
void ed_console_init(KlyEditor *ed);
void ed_console_fini(KlyEditor *ed);
void ed_console_add(KlyEditor *ed, int level, const char *text);
/* The Console's lines, oldest first: count, and line i's text and level
 * (copied into out; false past the end). */
uint32_t ed_console_count(KlyEditor *ed);
bool ed_console_line(KlyEditor *ed, uint32_t i, int *level, KlyStrBuf *out);
/* How many lines the Console keeps (clamped to ED_LOG_LINES_MIN..MAX; the
 * oldest go first); kept in editor.kdl. */
void ed_console_set_history(KlyEditor *ed, uint32_t lines);
const char *ed_console_copied(const KlyEditor *ed); /* what Copy / Copy All copied last */
void ed_console_panel(KlyEditor *ed, void *user);
void ed_problems_panel(KlyEditor *ed, void *user); /* ed_modules.c */

/* ---- the editor ---- */

typedef struct EdRecentEntry {
    char *name, *path;
    uint64_t opened;
} EdRecentEntry;

typedef enum EdScreen { ED_SCREEN_WELCOME, ED_SCREEN_PROJECT } EdScreen;

struct KlyEditor {
    KlyEditorDesc desc;
    char config_dir[512];
    char theme_path[512];
    KlyVec(char *) play_args;
    KlyVec(char *) ext_dirs;
    KlyPathList ext_disabled;       /* names of extensions turned off in the Extensions panel (editor.kdl) */
    ImGuiContext *imgui;
    ImFont *font_ui, *font_bold, *font_mono;
    void *font_files[2];            /* a theme's own UI and mono font files (the atlas borrows them) */
    EdTheme theme_dark, theme_light;
    char theme_saved_file[512];     /* editor.kdl's theme-file: the .kstyle used without --theme */
    struct EdPrefs *prefs;          /* the Preferences panel (ed_theme.c) */
    bool light;
    bool theme_saved_light;         /* the choice kept in editor.kdl */
    bool theme_forced;              /* --light / --dark: the session ignores the saved choice */
    float scale;
    EdGpu *gpu;
    ImDrawData *draw_data;          /* last built frame */
    KlyEditorFrameStats stats;
    uint32_t width, height;
    bool quit;
    bool first_frame;
    KlyStrBuf clipboard;

    /* screens */
    EdScreen screen;
    KlyVec(EdRecentEntry) recents;
    uint64_t recent_stamp;
    char new_name[128], new_location[512], open_path[512];
    int new_template;
    char welcome_error[256];
    struct EdDist *dist;        /* the install's example, starter packs, About (ed_dist.c) */

    /* project */
    KlyEcs *ecs;
    KlyProject *project;
    char root[512];
    char layout_path[600];
    bool layout_loaded;
    bool layout_built;
    KlyUndoStack *undo;
    EdZoneState zones;
    KlyEntity selected;
    EdViewport vp;
    EdScene scene;
    EdBuild *build;
    EdTerrain *terrain;
    EdPlay *play;
    EdModules *modules;             /* game modules hosted for their types (ed_modules.c) */
    EdGen *gen;                     /* zone generators run in a child (ed_gen.c) */
    EdExtHost *ext;
    EdAssets *assets;
    EdAnim *anim;                   /* animation tools (ed_anim.h) */
    EdChar *chr;                    /* Character panel (ed_char.c) */
    EdShader *shader;               /* Shader Graph panel (ed_shader.c) */
    EdSettings *settings;           /* Project / World Settings, Environment (ed_settings.c) */
    EdInput *input;                 /* Input Map panel, input.kdl (ed_input.c) */
    EdPlayerSettings *player_settings; /* Default player settings, settings.default (ed_player_settings.c) */
    EdMaterial *material;           /* Material panel, the open .kmat (ed_material.c) */
    EdUi *ui;                       /* UI Layout panel, .kui / .kstyle (ed_ui.c) */
    KlyGraphRegistry *graphs;
    struct KlyTypeRegistry *graph_types;  /* props types of graph node sets */
    EdGraphView *graph_view;
    /* inspector source: the later of an entity and a graph node selection */
    KlyEntity inspector_entity;
    uint64_t entity_sel_frame, graph_sel_frame;
    bool graph_props_gesture;       /* kly_graph_begin open for a props edit */
    uint32_t graph_props_node;

    /* panels, commands, messages */
    KlyVec(EdPanel) panels;
    KlyVec(EdCommand) commands;
    KlyVec(EdPanel) shadowed_panels;     /* replaced by another owner, restored on its removal */
    KlyVec(EdCommand) shadowed_commands;
    char toast[256];
    float toast_time;
    char message[256];              /* modal-ish prompt ("Make this zone active") */
    char tooltip[256];              /* last tooltip shown */
    EdConsole *console;             /* the Console's lines and view (ed_console.c) */
    uint32_t console_history;       /* lines kept (editor.kdl console-lines; 0 = the default) */
    int log_sink;
    char zone_map_selected_world[32];
    KlyZoneKey zone_map_selected;
    int zone_map_layer;
    float zone_map_zoom;
    KlyVec2 zone_map_pan;
    bool zone_link_picker;
    bool zone_link_mode;            /* Add link: dragging between zones links them */
    bool zone_link_lod;             /* new links are LOD (else Full) */
    KlyZoneKey zone_link_from;      /* source of the link being dragged / picked */
    char zone_link_filter[64];

    /* project assets for asset pickers (rescanned now and then) */
    KlyVec(char *) asset_names;
    KlyVec(uint64_t) asset_guids;
    uint64_t asset_scan_frame;
    uint64_t frame_index;
    float frame_dt;        /* this frame's real elapsed seconds (previews step by it) */

    /* test anchors: label hash -> index into anchor_rects */
    KlyMap anchors;
    KlyVec(KlyEditorRect) anchor_rects;
    /* their names and shown values, while kly_editor_ui_record_names is on:
     * offsets into anchor_text (UINT32_MAX: no value) */
    bool anchor_names_on;
    KlyVec(uint32_t) anchor_name_at;
    KlyVec(uint32_t) anchor_value_at;
    KlyVec(KlyEditorRect) anchor_clip; /* the visible region of the window each was drawn in */
    KlyStrBuf anchor_text;
    KlyVec(KlyEvent) queued;        /* injected by kly_editor_ui_* */

    /* project files, prompts, dialogs (ed_files.c, ed_prompt.c) */
    EdFiles *files;
    KlyEditorHost host;
    bool new_script_mode;           /* Add Component's New Script name field (ed_inspector.c) */
    bool new_script_focus;          /* give the name field the keyboard on its first frame */
    char new_script[64];
    char new_script_error[160];
    /* the New Script dialog (kly_editor_new_script_dialog) */
    bool new_source_open, new_source_header, new_source_focus;
    char new_source[64];
    char new_source_error[160];
    KlyPathList script_names;       /* scripts/ names, read as Add Component opens */
    KlyEditorOpenSourceFn open_source; /* kly_editor_set_source_opener (default: the Code panel) */
    void *open_source_user;
    uint32_t open_column;           /* the column kly_editor_open_source_at is opening at (1-based, 0 = none) */
    EdCode *code;                   /* the Code panel (ed_code.c) */
    char code_external[512];        /* external editor command ("" = the built-in one; editor.kdl) */
    bool code_wrap;                 /* the Code panel wraps long lines (editor.kdl) */
    char blender[512];              /* Blender's location ("" = found by kly_module_find_blender; editor.kdl) */
    bool blender_prefs;             /* the Blender Location dialog is open */
    bool code_keys;                 /* the code editor owns the keyboard this frame */
    bool code_keep_tabs;            /* a project reload: the Code panel's tabs stay */
    char projects_dir[512];
    char focused_panel[64];         /* the panel last focused (File > Save's scope) */
    /* the command palette (Ctrl+Shift+P, ed_commands.c) */
    bool palette_open, palette_focus;
    char palette_query[128];
    int32_t palette_sel;
    bool history_graph;             /* the History panel lists the Graph panel's steps (it was focused last) */
    struct EdPrompt *prompt;
    bool dirty;                     /* unsaved changes (title marker), refreshed every few frames */
    uint64_t dirty_frame;
    char title[256];
    EdRefPick ref_pick;             /* Inspector reference pick in progress */
    EdPortals *portals;             /* portal index, link tool, Add Portal (ed_portals.c) */
    EdPrefabs *prefabs;             /* prefab cache, open prefab, Create Prefab... (ed_prefab.c) */
    EdFields *fields;               /* point picks and box handles (ed_fields.c) */
    EdFx *fx;                       /* Effects panel (ed_fx.c) */
    struct EdGameBuild *gamebuild;  /* Build Game panel (ed_gamebuild.c) */
    EdTsPanel *tsp;                 /* Tileset panel (ed_tileset.c) */
    KlyMap kgraph_types;            /* asset GUID -> hash of a .kgraph's graph type (pickers) */
    uint64_t kgraph_types_gen;      /* asset generation the cache is for */
};

/* Current editor while a frame is being built (kui pickers use it). */
extern KlyEditor *ed_current;

/* Project helpers (ed_project.c). */
void ed_recents_load(KlyEditor *ed);
void ed_recents_save(KlyEditor *ed);
void ed_recents_touch(KlyEditor *ed, const char *name, const char *path);
void ed_recents_free(KlyEditor *ed);
void ed_layout_save(KlyEditor *ed);
void ed_assets_scan(KlyEditor *ed);
void ed_assets_free(KlyEditor *ed);
void ed_welcome_draw(KlyEditor *ed);
/* ed_dist.c: the installed editor's example, starter content and About. */
void ed_dist_draw(KlyEditor *ed);           /* About and Add Starter Content windows */
void ed_dist_welcome(KlyEditor *ed);        /* the Welcome screen's example and About links */
void ed_dist_new_project_packs(KlyEditor *ed); /* starter content checkboxes under New Project */
void ed_dist_after_new_project(KlyEditor *ed); /* adds the packs ticked there */
void ed_dist_commands(KlyEditor *ed);
void ed_dist_free(KlyEditor *ed);

/* Per-panel entry points. */
void ed_outliner_panel(KlyEditor *ed, void *user);
void ed_history_panel(KlyEditor *ed, void *user); /* ed_history.c: the undo history */
void ed_inspector_panel(KlyEditor *ed, void *user);
/* Frees the Inspector's live view (Play's game values) of this editor. */
void ed_inspector_live_free(KlyEditor *ed);
void ed_zonemap_panel(KlyEditor *ed, void *user);
void ed_zone_settings_panel(KlyEditor *ed, void *user);
void ed_build_panel(KlyEditor *ed, void *user);
void ed_play_panel(KlyEditor *ed, void *user);
void ed_extensions_panel(KlyEditor *ed, void *user);
void ed_graph_panel(KlyEditor *ed, void *user);
/* Animation tools (ed_anim_*.c; internals in ed_anim.h). */
void ed_anim_panel(KlyEditor *ed, void *user);
void ed_anim_dope_panel(KlyEditor *ed, void *user);
void ed_anim_graph_panel(KlyEditor *ed, void *user);
void ed_anim_shapes_panel(KlyEditor *ed, void *user);
void ed_anim_timeline_panel(KlyEditor *ed, void *user);
void ed_anim_graphs_panel(KlyEditor *ed, void *user);
void ed_anim_cameras_panel(KlyEditor *ed, void *user);
void ed_anim_splines_panel(KlyEditor *ed, void *user);
void ed_anim_rig_panel(KlyEditor *ed, void *user);
EdAnim *ed_anim_create(KlyEditor *ed);
void ed_anim_destroy(EdAnim *a);
void ed_anim_update(KlyEditor *ed, float dt);
bool ed_anim_save(KlyEditor *ed);

/* World queries for files that can't include kly/world.h (ed_zones.c). */
KlyDVec3 ed_zone_origin(KlyEditor *ed, KlyZoneKey zone);   /* anchor cell's min corner, metres */
KlyDVec3 ed_active_origin(KlyEditor *ed);
KlyZoneKey ed_zone_at_point(KlyEditor *ed, KlyDVec3 world_pos); /* 0 = empty cell */
KlyAabb ed_zone_core_local(KlyEditor *ed, KlyZoneKey zone);  /* zone-local core bounds */
/* Worlds and zones for the tile tools, which can't include world.h. */
KlyWorld *ed_zone_world(KlyEditor *ed, KlyZoneKey zone);
const char *ed_world_key_of(const KlyWorld *w);
KlyWorld *ed_project_world(KlyEditor *ed, const char *key);
uint64_t ed_world_seed_of(const KlyWorld *w);
const char *ed_world_tileset_of(KlyWorld *w); /* the `tileset` node's name, NULL = none */
void ed_world_cell_size_of(const KlyWorld *w, double out[3]);
KlyZoneKey ed_world_zone_at_point(const KlyWorld *w, KlyDVec3 world_pos);
bool ed_zone_world_bounds(KlyEditor *ed, KlyZoneKey zone, KlyDVec3 *min, KlyDVec3 *max);
KlyZoneKey ed_zones_edit_at(KlyEditor *ed, KlyDVec3 world_pos, bool create);
typedef void (*EdSectionWriteFn)(void *user, KlyZoneKey zone, KlyKdlDoc *doc, KlyKdlNode *node);
typedef bool (*EdSectionReadFn)(void *user, KlyZoneKey zone, const KlyKdlNode *node, KlyStrBuf *err);
/* Undoes the last successful read of the zone (a later section of the same
 * zone file failed: KlyZoneSectionDesc.discard). */
typedef void (*EdSectionDiscardFn)(void *user, KlyZoneKey zone);
void *ed_register_zone_section(KlyEditor *ed, const char *name, EdSectionWriteFn w, EdSectionReadFn r,
                               EdSectionDiscardFn discard, void *user);

/* Project and world settings (ed_settings.c, ed_environment.c). */
void ed_settings_panel(KlyEditor *ed, void *user);        /* "Project Settings" */
void ed_world_settings_panel(KlyEditor *ed, void *user);  /* "World Settings" */
void ed_environment_panel(KlyEditor *ed, void *user);     /* "Environment" */
/* The panel's sky section (ed_celestial.c): edits c, true when it changed. */
bool ed_celestial_props(KlyEditor *ed, KlyCelestialDesc *c);
void ed_settings_free(KlyEditor *ed);
EdSettings *ed_settings_state(KlyEditor *ed);
/* A refusal's message (the panels show it; kly_editor_settings_error). */
void ed_settings_fail(KlyEditor *ed, const char *fmt, ...) KLY_PRINTF(2, 3);
/* The world the World Settings and Environment panels edit (the active
 * one unless another was picked there). */
KlyWorld *ed_settings_world(KlyEditor *ed);
/* Moves the folders of worlds deleted since the last save to
 * .klyto/trash (before the project files are written). */
void ed_settings_flush_deleted(KlyEditor *ed);
/* Worlds deleted since the last save (an unsaved change each). */
uint32_t ed_settings_deleted_count(KlyEditor *ed, KlyStrBuf *names);
/* Opens Project Settings on the New World form. */
void ed_settings_new_world_form(KlyEditor *ed);
/* The world picker of World Settings and Environment; an asset field
 * listing the assets with one of the extensions. */
void ed_settings_world_picker(KlyEditor *ed);
bool ed_settings_asset_field(KlyEditor *ed, const char *label, uint64_t *guid, const char *const *exts, uint32_t n);
/* A gesture's world edit: the worlds' settings before it, then one undo
 * step when it ends if anything changed (ed_settings.c). */
void ed_world_edit_begin(KlyEditor *ed, KlyWorld *w);
bool ed_world_edit_active(const KlyEditor *ed);
void ed_world_edit_end(KlyEditor *ed, const char *label);
/* Writes an environment into a world's `environment` node (live: the
 * viewport reads it); NULL removes the node. */
struct KlyEnvironmentDesc;
void ed_world_put_environment(KlyWorld *w, const struct KlyEnvironmentDesc *env);
/* A world's wind and ocean (ed_water.c): the nodes written or removed
 * (NULL), read, compared, and the Environment panel's sections for them. */
void ed_world_put_wind(KlyWorld *w, const KlyWindDesc *wind);
void ed_world_put_ocean(KlyWorld *w, const KlyOceanDesc *ocean);
void ed_world_read_water(KlyWorld *w, bool *has_wind, KlyWindDesc *wind, bool *has_ocean, KlyOceanDesc *ocean);
bool ed_wind_same(const KlyWindDesc *a, const KlyWindDesc *b);
bool ed_ocean_same(const KlyOceanDesc *a, const KlyOceanDesc *b);
void ed_water_sections(KlyEditor *ed, KlyWorld *w);
double ed_water_tide(KlyWorld *w, const KlyOceanDesc *ocean, double seconds);
/* The world's ocean seen from `camera` (world metres) at the preview time
 * (no volumes); true when it has one. */
bool ed_water_view(KlyEditor *ed, KlyWorld *w, KlyDVec3 camera, KlyWaterView *out, bool *has_wind, KlyVec3 *wind);
/* The world stops being shown or edited (deleted, undone): another world
 * becomes active, its terrain is dropped. */
void ed_world_leave(KlyEditor *ed, KlyWorld *w);
void ed_terrain_forget_world(KlyEditor *ed, KlyWorld *w);

/* Input map (ed_input.c): input.kdl as the editor holds it. */
void ed_input_open(KlyEditor *ed);
void ed_input_close(KlyEditor *ed);
/* The editor's input.kdl (false: it holds none). */
bool ed_input_text(KlyEditor *ed, KlyStrBuf *out);
/* A platform event while a binding is being captured: consumed (true). */
bool ed_input_capture_event(KlyEditor *ed, const KlyEvent *ev);
void ed_input_panel(KlyEditor *ed, void *user);
/* The default map new projects get (the walkthrough's actions). */
const char *ed_input_default_text(void);

/* Default player settings (ed_player_settings.c): settings.default as the
 * editor holds it. */
void ed_player_settings_open(KlyEditor *ed);
void ed_player_settings_close(KlyEditor *ed);
/* The editor's settings.default (false: the project has none). */
bool ed_player_settings_text(KlyEditor *ed, KlyStrBuf *out);
/* Project Settings' "Default player settings" section. */
void ed_player_settings_section(KlyEditor *ed);

/* Character documents (ed_char.c): a .kchar asset edited in the Character
 * panel, saved with the documents. */
uint32_t ed_char_doc_unsaved(KlyEditor *ed, KlyStrBuf *names);
bool ed_char_doc_save(KlyEditor *ed);
bool ed_char_doc_holds(KlyEditor *ed, const char *abs, bool *dirty);
bool ed_char_doc_reload(KlyEditor *ed, const char *abs);

/* The Code panel (ed_code.c; kly/editor_code.h). */
void ed_code_panel(KlyEditor *ed, void *user);
void ed_code_frame_begin(KlyEditor *ed);
void ed_code_free(KlyEditor *ed);
/* The default source opener: the Code panel, or the external editor the
 * preference names. */
bool ed_code_open_source(void *user, KlyEditor *ed, const char *path, uint32_t line);
void ed_code_close_all(KlyEditor *ed);
void ed_code_close_file(KlyEditor *ed, const char *abs);
bool ed_code_save_current(KlyEditor *ed);
bool ed_code_save_file(KlyEditor *ed, const char *abs);
bool ed_code_save_all(KlyEditor *ed);
/* Tabs as documents of the file ledger (ed_files.c). */
uint32_t ed_code_unsaved(KlyEditor *ed, KlyStrBuf *names);
bool ed_code_holds(KlyEditor *ed, const char *abs, bool *dirty);
bool ed_code_reload(KlyEditor *ed, const char *abs);
void ed_code_mark_unsaved(KlyEditor *ed, const char *abs);
char *ed_code_text_of(KlyEditor *ed, const char *abs); /* kly_alloc'd, NULL if no tab holds it */
/* Close a tab with unsaved text: the unsaved-changes prompt for it (ed_prompt.c). */
void ed_prompt_close_code(KlyEditor *ed, const char *abs);
/* A source was saved: modules built from it rebuild now (ed_modules.c). */
void ed_modules_source_saved(KlyEditor *ed, const char *abs);

/* Build panel (ed_build.c). */
EdBuild *ed_build_create(KlyEditor *ed);
void ed_build_destroy(EdBuild *b);
/* Scene boxes for the tiles of resident zones (called by the viewport). */
void ed_build_scene(KlyEditor *ed, EdScene *scene);
/* Viewport click / drag on the tile grid (zone-local hit point). */
bool ed_build_viewport_input(KlyEditor *ed, KlyVec3 origin, KlyVec3 dir, bool pressed, bool down, bool released);
void ed_build_overlay(KlyEditor *ed, void *draw_list);
bool ed_build_tool_active(const KlyEditor *ed);
/* The project's tilesets (every tilesets/<name>.ktiles, compiled), for the
 * Tileset panel and World Settings. */
/* Tiles of a world's build in one of its cells (any layer, by tile centre). */
uint32_t ed_build_tiles_in_cell(KlyEditor *ed, KlyWorld *w, KlyIVec3 cell);
/* The world's compiled tileset (NULL without one); places every tile of a
 * grid as a manual tile, one undo step (ed_gen.c's bakes). */
struct KlyTileset;
const struct KlyTileset *ed_build_tileset(KlyEditor *ed, KlyWorld *w);
bool ed_build_place_grid(KlyEditor *ed, KlyWorld *w, const KlyTileGrid *grid);
uint32_t ed_build_tileset_count(KlyEditor *ed);
const KlyTileset *ed_build_tileset_at(KlyEditor *ed, uint32_t i, const char **rel);
const KlyTileset *ed_build_tileset_named(KlyEditor *ed, const char *name, const char **rel);
bool ed_build_tileset_unsaved(KlyEditor *ed, const char *name);
uint32_t ed_build_tilesets_unsaved(KlyEditor *ed, KlyStrBuf *names);
bool ed_build_tilesets_save(KlyEditor *ed);
/* A file just written to tilesets/ (rel "tilesets/x.ktiles"): loaded now. */
bool ed_build_tileset_added(KlyEditor *ed, const char *rel, char *err, size_t cap);
/* Replaces a tileset's definition as one undo step (label): the worlds that
 * solve with it follow, tiles by name, and in Auto mode the tiles the new
 * rules break are solved again (part of the step). False with err when it
 * doesn't compile. */
bool ed_build_tileset_commit(KlyEditor *ed, const char *name, const KlyTileset *def, const char *label, char *err, size_t cap);

/* Tileset panel (ed_tileset.c). */

void ed_tileset_panel(KlyEditor *ed, void *user);
void ed_tileset_free(KlyEditor *ed);
/* The Inspector's reflected widgets on a value outside the ECS (inside a
 * kui_props table); *done when the edit gesture ended. */
bool ed_reflect_fields(KlyEditor *ed, const char *scope, uint32_t type, void *value, bool *done);

/* Terrain panel (ed_terrain.c). */
EdTerrain *ed_terrain_create(KlyEditor *ed);
void ed_terrain_destroy(EdTerrain *t);
/* The active world's terrain (created on first use). */
KlyTerrain *ed_terrain_current(KlyEditor *ed);
/* Editable columns follow the active zone; their tiles are loaded. */
void ed_terrain_update(KlyEditor *ed);
bool ed_terrain_save(KlyEditor *ed);
/* Unsaved tiles for a play snapshot (see ed_play.c); returns the count. */
uint32_t ed_terrain_snapshot(KlyEditor *ed, KlyKdlDoc *doc, KlyStrBuf *blob);
bool ed_terrain_tool_active(const KlyEditor *ed);
bool ed_terrain_viewport_input(KlyEditor *ed, KlyVec3 origin, KlyVec3 dir, bool pressed, bool down, bool released);
void ed_terrain_overlay(KlyEditor *ed, void *draw_list);
void ed_terrain_panel(KlyEditor *ed, void *user);
/* The Foliage panel (ed_foliage.c). */
void ed_foliage_panel(KlyEditor *ed, void *user);
/* World Settings' terrain rows: resolution, height range, wind. */
void ed_terrain_world_settings(KlyEditor *ed, KlyWorld *w);
/* A heightmap file picked in the native dialog. */
void ed_terrain_heightmap_picked(KlyEditor *ed, const char *path);

/* Game modules in the editor (ed_modules.c; kly/editor_modules.h). */
EdModules *ed_modules_create(KlyEditor *ed);
struct KlyModuleHost;
const struct KlyModuleHost *ed_modules_host(const KlyEditor *ed);
/* Zone generators (ed_gen.c): the child's result applied when it ends,
 * World Settings' and Zone Settings' sections, a zone the editor created. */
void ed_gen_update(KlyEditor *ed);
void ed_gen_free(KlyEditor *ed);
void ed_gen_world_settings(KlyEditor *ed, KlyWorld *w);
void ed_gen_zone_settings(KlyEditor *ed);
void ed_gen_zone_created(KlyEditor *ed, KlyZoneKey zone);
/* World Settings' Parameters text of a generator row as shown ("" if none). */
const char *ed_gen_params_text(const KlyEditor *ed, uint32_t row);
/* A game module that registers zone generators reloaded: queues the
 * loaded zones of the active world that hold a bake to be baked again. */
void ed_gen_modules_reloaded(KlyEditor *ed);
void ed_modules_destroy(EdModules *m);
void ed_modules_update(KlyEditor *ed);

/* Play mode (ed_play.c). */
EdPlay *ed_play_create(KlyEditor *ed);
void ed_play_destroy(EdPlay *p);
void ed_play_update(KlyEditor *ed);
bool ed_play_running(const KlyEditor *ed);
/* Viewport content while playing; returns true if it drew the child image. */
bool ed_play_viewport(KlyEditor *ed, float x, float y, float w, float h);

/* Extensions (ed_ext.c). */
struct KlyEditorExtCtx;
EdExtHost *ed_ext_create(KlyEditor *ed);
/* An extension compiled into this process (tests): the same host path as a
 * library, without the copy and dlopen. Returns its id. */
uint32_t ed_ext_load_static(KlyEditor *ed, const char *name, void (*load)(struct KlyEditorExtCtx *),
                            void (*unload)(struct KlyEditorExtCtx *));
void ed_ext_destroy(EdExtHost *h);
void ed_ext_update(KlyEditor *ed);
/* Custom inspector for a component type name (NULL if none). */
bool ed_ext_draw_inspector(KlyEditor *ed, const char *type_name, KlyEntity e, void *data);
bool ed_ext_draw_field(KlyEditor *ed, const char *type_name, const char *field, void *value, bool *changed);
void ed_ext_viewport_tools(KlyEditor *ed);
bool ed_ext_viewport_input(KlyEditor *ed, KlyVec3 origin, KlyVec3 dir, bool pressed, bool down);

/* Asset database and Assets panel (ed_assets.c). */
EdAssets *ed_asset_db_open(KlyEditor *ed);
void ed_asset_db_close(EdAssets *a);
/* The background .blend export (ed_assets.c): exports finished so far, and
 * whether one is running now (tests). */
uint32_t ed_asset_blend_exports(const KlyEditor *ed);
bool ed_asset_blend_exporting(const KlyEditor *ed);
void ed_asset_db_update(KlyEditor *ed);
/* Blender for the next .blend exports ("" = found by kly_module_find_blender). */
void ed_asset_set_blender(EdAssets *a, const char *path);
/* The Blender Location dialog (Tools menu), drawn each frame while open. */
void ed_prefs_draw(KlyEditor *ed);
/* The command palette: every command, fuzzy-searched (ed_commands.c). */
void ed_palette_draw(KlyEditor *ed);
/* The graph on the Graph panel's canvas (its own undo stack), or NULL. */
struct KlyGraph *ed_graph_history(KlyEditor *ed);
/* How well `query` matches `text` as a subsequence (case-insensitive):
 * -1 = no match, higher is better (runs and word starts score). */
int32_t ed_fuzzy_score(const char *query, const char *text);
uint64_t ed_asset_generation(const KlyEditor *ed);
uint32_t ed_asset_cooking(const KlyEditor *ed);
void ed_asset_db_collect(KlyEditor *ed);
void ed_asset_browser_panel(KlyEditor *ed, void *user);
/* Accepts an asset dropped on the last item (the viewport image). */
void ed_asset_drop_target(KlyEditor *ed);
/* Extension asset type of a file (by extension); out params optional. */
bool ed_ext_asset_type(KlyEditor *ed, const char *path, uint32_t *rgba, const char **icon, const char **name);
/* Terrain under a ray in active-zone space (distance along dir). */
bool ed_terrain_ray(KlyEditor *ed, KlyVec3 origin, KlyVec3 dir, float *t);

/* Graph editor (ed_graph.c). */
/* The one node selected in the Graph panel (0 if none or several). */
uint32_t ed_graph_selected_node(KlyEditor *ed, KlyGraph **graph);
/* What the Graph panel's canvas titles a node: its props' name when it has
 * one (*type_title: its type's title, shown after it), else that title. */
void ed_graph_node_title(KlyEditor *ed, const KlyGraph *g, uint32_t node, char *out, size_t cap, const char **type_title);
EdGraphView *ed_graph_view_create(KlyEditor *ed);
void ed_graph_add_reroute(const KlyGraphType *t);
void ed_graph_view_destroy(EdGraphView *v);
/* Diagnostics beyond the graph's own validation (a graph type's compiler):
 * badged on their nodes too. Not owned; NULL clears. */
void ed_graph_view_set_extra_diags(KlyEditor *ed, const KlyGraphDiagList *diags);

/* Prefabs (ed_prefab.c). */
void ed_prefab_free(KlyEditor *ed);
void ed_prefab_update(KlyEditor *ed);                         /* overrides after history changes */
void ed_prefab_zone_loaded(KlyEditor *ed, KlyZoneKey zone);   /* instances synced with their prefabs */
void ed_prefab_asset_cooked(KlyEditor *ed, uint64_t guid);    /* a prefab file changed: instances synced */
void ed_prefab_create_dialog(KlyEditor *ed, KlyEntity e);     /* Outliner: Create Prefab... */
void ed_prefab_draw(KlyEditor *ed);
void ed_prefab_inspector(KlyEditor *ed, KlyEntity e, bool locked);
bool ed_prefab_field_overridden(KlyEditor *ed, KlyEntity e, const char *comp, const char *field);

#endif
