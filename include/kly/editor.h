/* Klytotech — the editor.
 *
 * The editor is the runtime plus editor-only systems and Dear ImGui panels.
 * It lives in its own library (klytotech_editor), so game binaries never
 * link any of it. This header is the application-level API the klyto-editor
 * executable and the tests drive:
 *
 *  - Shell: docking layout persisted per project, Klytotech theme
 *    (editor_theme.kstyle: colours, rounding, spacing, font sizes; dark and light),
 *    Inter / JetBrains Mono / Font Awesome embedded, and the kui_ widget
 *    layer every panel uses (kly/editor_kui.h).
 *  - Welcome screen: recent projects, Open Project, New Project (name,
 *    location, template) scaffolding world Main with x+0000.y+0000.z+0000
 *    as the active zone.
 *  - The active zone is always obvious (toolbar breadcrumb, viewport
 *    overlays, status bar, Zone Map panel) and always chosen explicitly,
 *    never inferred from the camera.
 *  - Outliner and reflection-generated Inspector with undo (kly/editor_undo.h),
 *    viewport with gizmos, snapping and placement clamped to the active
 *    zone's placement limit, tilemap Build panel, crash-isolated play mode
 *    (kly/editor_play.h) and extensions (kly/editor_ext.h).
 *  - Animation tools (kly/editor_anim.h): Animation panel, Dope Sheet,
 *    Graph Editor, Shape Keys, pose mode and onion skins in the viewport,
 *    key-this-field in the inspector.
 *
 * Headless use. Nothing here needs a window: events are plain KlyEvents
 * (from the platform layer or injected by tests), a frame is built with
 * kly_editor_frame, and kly_editor_render_offscreen draws it with the RHI
 * into an offscreen image and reads the pixels back. A windowed host renders
 * the same frame into a swapchain with kly_editor_present.
 *
 * Threading: everything is main-thread only. */
#ifndef KLY_EDITOR_H
#define KLY_EDITOR_H

#include "base.h"
#include "math.h"
#include "mem.h"
#include "platform.h"

KLY_EXTERN_C_BEGIN

typedef struct KlyEditor KlyEditor;
/* Forward declarations (kly/ecs.h, kly/world.h, kly/rhi.h): this header
 * includes none of them so any editor file can use it. */
typedef struct KlyEcs KlyEcs;
typedef struct KlyProject KlyProject;
typedef struct KlyWorld KlyWorld;
typedef struct KlyRhi KlyRhi;
typedef struct KlySwapchain KlySwapchain;
typedef struct KlyUndoStack KlyUndoStack;
typedef struct KlyAssetDb KlyAssetDb;
typedef uint64_t KlyEntity;
typedef uint64_t KlyZoneKey;

typedef enum KlyEditorTemplate {
    KLY_EDITOR_TEMPLATE_EMPTY,
    KLY_EDITOR_TEMPLATE_FIRST_PERSON,
    KLY_EDITOR_TEMPLATE_THIRD_PERSON,
    KLY_EDITOR_TEMPLATE_COUNT,
} KlyEditorTemplate;
const char *kly_editor_template_name(KlyEditorTemplate t);

/* ---- the host: native dialogs and the system clipboard ----
 * Native file dialogs are asynchronous: the editor asks the host to show
 * one (show_dialog) and the host answers later, from any frame on the main
 * thread, with kly_editor_dialog_result. The klyto-editor executable shows
 * the OS's dialogs (kly_platform_file_dialog); tests answer them
 * themselves. Without show_dialog (or when it returns false, or a dialog
 * fails), the editor asks for a typed path in a dialog of its own. */
typedef enum KlyEditorDialogKind {
    KLY_EDITOR_DIALOG_OPEN_FOLDER,
    KLY_EDITOR_DIALOG_OPEN_FILE,
    KLY_EDITOR_DIALOG_SAVE_FILE,
} KlyEditorDialogKind;
typedef struct KlyEditorDialogFilter {
    const char *name;
    const char *pattern;   /* "gltf;glb", "*" */
} KlyEditorDialogFilter;
typedef struct KlyEditorDialogRequest {
    uint32_t id;           /* pass back to kly_editor_dialog_result */
    KlyEditorDialogKind kind;
    const char *title;
    const char *default_location;
    const KlyEditorDialogFilter *filters;
    uint32_t filter_count;
    bool allow_many;
    const char *purpose;   /* "open_project", "new_project_location", "import_assets" */
} KlyEditorDialogRequest;
typedef struct KlyEditorHost {
    void *user;
    /* Strings in req are valid during the call only. */
    bool (*show_dialog)(void *user, KlyEditor *ed, const KlyEditorDialogRequest *req);
    void (*set_clipboard)(void *user, const char *utf8);
    /* kly_alloc'd text (the editor frees it), NULL when empty. */
    char *(*get_clipboard)(void *user);
    /* Opens a source file at a line (1-based; 0: anywhere) in the user's
     * code editor; false or NULL: the system's handler for the file. */
    bool (*open_file)(void *user, KlyEditor *ed, const char *path, uint32_t line);
} KlyEditorHost;
/* Opens a source file at a line (kly_editor_set_source_opener, editor_modules.h). */
typedef bool (*KlyEditorOpenSourceFn)(void *user, KlyEditor *ed, const char *path, uint32_t line);

typedef struct KlyEditorDesc {
    /* Recent projects and editor preferences (editor.kdl). Required. */
    const char *config_dir;
    /* GPU for rendering; NULL builds frames without drawing them. */
    KlyRhi *rhi;
    /* Disables every extension (the safe-mode launch option). */
    bool safe_mode;
    /* Theme file; NULL = the built-in editor_theme.kstyle. */
    const char *theme_path;
    /* Start with the light (or dark) theme for this session. Either wins
     * over the theme saved in editor.kdl without changing it; toggling the
     * theme in the editor saves the new choice. */
    bool light_theme;
    bool dark_theme;
    /* UI scale (fonts and spacing); 0 = 1. */
    float ui_scale;
    /* Executable and arguments that start a play-mode child, followed by
     * the shared-memory name. NULL = this process's executable with
     * "--play-child". Tests point it at themselves. */
    const char *play_child_exe;
    const char *const *play_child_args;
    uint32_t play_child_arg_count;
    /* Arguments that make play_child_exe run a zone generator instead
     * (the request file's path is in $KLY_GEN_REQUEST); none: this
     * process's executable with "--generate-child REQUEST". */
    const char *const *gen_child_args;
    uint32_t gen_child_arg_count;
    /* Play start limits (kly/editor_play.h): cooking and module builds
     * (0 = 180 s), and the child reaching its first tick (0 = 90 s). */
    uint32_t play_build_timeout_ms;
    uint32_t play_start_timeout_ms;
    bool play_no_zero_copy;     /* play frames as pixels in shared memory even when textures could be shared */
    /* Executable and arguments that run a game build (Build Game panel,
     * kly_editor_build_game) in a child process; the build's command line
     * (klyto-build's) is in $KLY_BUILD_ARGS, one argument per line, and
     * also follows these arguments when build_child_exe is NULL: then this
     * process's executable runs with "--build-game" and the build's
     * arguments. Tests point it at themselves. */
    const char *build_child_exe;
    const char *const *build_child_args;
    uint32_t build_child_arg_count;
    /* Directories scanned for extensions (<dir>/<name>.so|.dll). */
    const char *const *extension_dirs;
    uint32_t extension_dir_count;
    /* Don't build and host the project's game modules (kly/editor_modules.h);
     * their components are then kept as written. Tests that don't need them. */
    bool no_game_modules;
    /* Native dialogs and the clipboard (copied; may be NULL). */
    const KlyEditorHost *host;
    /* Where New Project suggests creating projects; NULL = the user's
     * Documents folder + "/Klytotech Projects" (home if there is none). */
    const char *projects_dir;
    /* A mixer whose device the host has opened (kly/audio.h): previews
     * play their sounds through it (the Effects panel's cues). NULL =
     * silent. */
    struct KlyAudio *audio;
} KlyEditorDesc;

KlyEditor *kly_editor_create(const KlyEditorDesc *desc);
/* Closes the project (saving the layout) and stops any play session. */
void kly_editor_destroy(KlyEditor *ed);

/* ---- frames -------------------------------------------------------------- */

/* Feeds a platform event (mouse, keys, text, window size, focus). */
void kly_editor_feed(KlyEditor *ed, const KlyEvent *ev);
/* Builds one frame of UI for a display of width x height pixels. dt in
 * seconds (presentation only). Returns false once the user asked to quit. */
bool kly_editor_frame(KlyEditor *ed, float dt, uint32_t width, uint32_t height);
/* Whether a text field or the code editor wants typed text (the host turns
 * the window's text input on and off with it: kly_window_start_text_input). */
bool kly_editor_wants_text_input(const KlyEditor *ed);
/* Renders the last built frame into an offscreen RGBA8 image and reads it
 * back (width * height * 4 bytes). False without a GPU. */
bool kly_editor_render_offscreen(KlyEditor *ed, uint8_t *rgba_out);
/* The viewport's zones and skinned meshes upload asynchronously (drawn once
 * on the GPU; an edited zone keeps its previous upload until then). Wait
 * until resident: blocks for what is uploading and makes the next frame
 * wait for the zones it cooks, so a capture shows the scene as built. */
void kly_editor_wait_resident(KlyEditor *ed);
/* Renders the last built frame into a swapchain image and presents it.
 * False when the swapchain is out of date (resize it and retry). */
bool kly_editor_present(KlyEditor *ed, KlySwapchain *sc);
/* Writes rgba (width x height) as a PNG. */
bool kly_editor_write_png(const char *path, const uint8_t *rgba, uint32_t width, uint32_t height);

typedef struct KlyEditorFrameStats {
    double build_ms;        /* CPU: UI build + editor logic of the last frame */
    double render_ms;       /* CPU: draw list translation + submission */
    double scene_ms;        /* CPU: viewport scene extraction and cook */
    uint32_t vertices, indices, draw_cmds;
    uint32_t resident_zones;
    uint32_t scene_instances;
} KlyEditorFrameStats;
KlyEditorFrameStats kly_editor_frame_stats(const KlyEditor *ed);

/* ---- projects -------------------------------------------------------------- */

typedef struct KlyEditorRecent {
    const char *name;
    const char *path;
    uint64_t opened;        /* order stamp: larger = more recent */
} KlyEditorRecent;
uint32_t kly_editor_recent_count(const KlyEditor *ed);
KlyEditorRecent kly_editor_recent(const KlyEditor *ed, uint32_t i); /* most recent first */

/* Scaffolds <location>/<name> from a template and opens it with world Main
 * and x+0000.y+0000.z+0000 as the active zone. */
bool kly_editor_new_project(KlyEditor *ed, const char *name, const char *location, KlyEditorTemplate t);
bool kly_editor_open_project(KlyEditor *ed, const char *root);
/* Save All: everything with unsaved changes (zones, worlds, links, the
 * project, terrain, clips, timelines, rigs, the open graph), and the
 * layout. Only files whose content changed are written, and never a file
 * that changed on disk since the editor read it (that waits for the
 * external-change prompt). */
bool kly_editor_save(KlyEditor *ed);
bool kly_editor_save_all(KlyEditor *ed);
void kly_editor_close_project(KlyEditor *ed);
bool kly_editor_has_project(const KlyEditor *ed);
const char *kly_editor_project_root(const KlyEditor *ed);
KlyProject *kly_editor_project(const KlyEditor *ed);
KlyEcs *kly_editor_ecs(const KlyEditor *ed);
KlyUndoStack *kly_editor_undo_stack(const KlyEditor *ed);

/* ---- unsaved changes, prompts, external edits ------------------------------
 * The window title carries a '*' while anything is unsaved. Quitting,
 * closing the window, Close Project and opening or creating another
 * project ask first when there are unsaved changes: Save / Discard /
 * Cancel. Project files are watched: a file changed on disk is reloaded
 * when the editor has no unsaved changes to it, else a prompt offers
 * Reload / Keep Mine / Show Both. */
/* Unsaved changes now (re-serializing loaded zones); names: one
 * project-relative path or document per line (may be NULL). */
uint32_t kly_editor_unsaved(KlyEditor *ed, KlyStrBuf *names);
/* "Name* - Klytotech" (the '*' while dirty); refreshed every few frames. */
const char *kly_editor_window_title(const KlyEditor *ed);
bool kly_editor_dirty(const KlyEditor *ed);
/* Guarded actions: done at once (true) when nothing is unsaved, else the
 * unsaved-changes prompt opens and the action runs on Save or Discard. */
bool kly_editor_request_quit(KlyEditor *ed);
bool kly_editor_request_close_project(KlyEditor *ed);
/* root NULL: shows the Open Project folder dialog first. */
bool kly_editor_request_open_project(KlyEditor *ed, const char *root);
/* To the New Project form (the welcome screen). */
bool kly_editor_request_new_project(KlyEditor *ed);
typedef enum KlyEditorPrompt {
    KLY_EDITOR_PROMPT_NONE,
    KLY_EDITOR_PROMPT_UNSAVED,       /* Save / Discard / Cancel */
    KLY_EDITOR_PROMPT_FILE_CHANGED,  /* Reload / Keep Mine / Show Both (/ Save Then Reload) */
    KLY_EDITOR_PROMPT_PATH,          /* typed path (no native dialog) */
} KlyEditorPrompt;
typedef enum KlyEditorChoice {
    KLY_EDITOR_CHOICE_SAVE,
    KLY_EDITOR_CHOICE_DISCARD,
    KLY_EDITOR_CHOICE_CANCEL,
    KLY_EDITOR_CHOICE_RELOAD,
    KLY_EDITOR_CHOICE_KEEP_MINE,
    KLY_EDITOR_CHOICE_SHOW_BOTH,
    KLY_EDITOR_CHOICE_SAVE_THEN_RELOAD,
} KlyEditorChoice;
KlyEditorPrompt kly_editor_prompt(const KlyEditor *ed);
/* The prompt's subject: the changed file (FILE_CHANGED), "" otherwise. */
const char *kly_editor_prompt_subject(const KlyEditor *ed);
/* The same as clicking the prompt's button. */
bool kly_editor_prompt_choose(KlyEditor *ed, KlyEditorChoice choice);
/* Compares project files with the disk now (else every second and when
 * the window gets focus); returns the changes handled. */
uint32_t kly_editor_files_poll(KlyEditor *ed);
/* A native dialog's answer: paths (count 0 = cancelled), or error when it
 * couldn't be shown (the editor falls back to a typed path). */
void kly_editor_dialog_result(KlyEditor *ed, uint32_t id, const char *const *paths, uint32_t count, const char *error);
/* The dialog the editor is waiting for (0 = none) and its purpose. */
uint32_t kly_editor_dialog_pending(const KlyEditor *ed, const char **purpose);
/* Copies files into the project's assets/ (subdir may be NULL), a glTF with
 * the buffers and images it names; the asset database picks them up. */
uint32_t kly_editor_import_assets(KlyEditor *ed, const char *const *paths, uint32_t count, const char *subdir);
/* Blender's location for .blend exports, an editor preference (Tools >
 * Blender Location, kept in the editor's settings): "" (the default) finds
 * it with kly_module_find_blender. Takes effect from the next export. */
void kly_editor_set_blender(KlyEditor *ed, const char *path);
const char *kly_editor_blender(const KlyEditor *ed);
/* A file dropped on the editor window from the OS (window coordinates in
 * the editor's logical units): imported like Import Assets, into the
 * folder the Assets panel shows; a model (glTF, .glb or .blend) dropped
 * on the viewport is also placed where it landed once it has cooked (a
 * .blend once Blender has exported it). False when nothing was imported. */
bool kly_editor_drop_file(KlyEditor *ed, const char *path, float x, float y);
/* Drops still waiting for their model to cook before being placed. */
uint32_t kly_editor_drops_pending(const KlyEditor *ed);
/* Text the editor last copied (Copy buttons, Ctrl+C in text fields). */
const char *kly_editor_clipboard(const KlyEditor *ed);

/* ---- active zone ------------------------------------------------------------- */

typedef enum KlyEditorTier {
    KLY_EDITOR_TIER_NONE,
    KLY_EDITOR_TIER_LOD,
    KLY_EDITOR_TIER_FULL,
    KLY_EDITOR_TIER_ACTIVE,
} KlyEditorTier;

/* Makes the zone owning `cell` in world `world_key` active (an empty cell is
 * active as an implicit zone until the first edit creates it). Loads the
 * zone and its Full neighbours, unloads what is no longer resident. */
bool kly_editor_set_active_zone(KlyEditor *ed, const char *world_key, KlyIVec3 cell);
KlyWorld *kly_editor_world(const KlyEditor *ed);
KlyZoneKey kly_editor_active_zone(const KlyEditor *ed);
KlyIVec3 kly_editor_active_anchor(const KlyEditor *ed);
bool kly_editor_active_is_implicit(const KlyEditor *ed);
/* Tier of a zone as the editor shows it (by key; aliases accepted). */
KlyEditorTier kly_editor_zone_tier(const KlyEditor *ed, KlyZoneKey zone);
uint32_t kly_editor_resident_count(const KlyEditor *ed);
/* "Project › World › Entrance Hall (x+0000.y+0000.z+0000)". */
void kly_editor_breadcrumb(const KlyEditor *ed, KlyStrBuf *out);

/* Zone cells (the Zone Map's cell tools, Zone Settings' Merge and Split),
 * each one undoable step of the active world; a zone being changed is
 * loaded first and saved with the next save, and the file of a zone that
 * went away is deleted then. A cell taken out of a zone must be empty (no
 * entities, no tiles) and leave the zone in one piece. A merge moves the
 * absorbed zone's entities and foliage into the survivor (its ID lives on
 * as an alias); a split moves the cells, with the entities standing in
 * them and their foliage, into a new zone named after its lowest cell
 * (the zone's own ID cell stays). False with a toast when refused. */
bool kly_editor_zone_add_cell(KlyEditor *ed, KlyZoneKey zone, KlyIVec3 cell);
bool kly_editor_zone_remove_cell(KlyEditor *ed, KlyZoneKey zone, KlyIVec3 cell);
bool kly_editor_zone_merge(KlyEditor *ed, KlyZoneKey survivor, KlyZoneKey absorbed);
KlyZoneKey kly_editor_zone_split(KlyEditor *ed, KlyZoneKey zone, const KlyIVec3 *cells, uint32_t count);

/* ---- selection and editing ----------------------------------------------------- */

void kly_editor_select(KlyEditor *ed, KlyEntity e);
KlyEntity kly_editor_selected(const KlyEditor *ed);
/* Creates an entity in the active zone (creating the zone on first edit),
 * at a zone-local position, as one undoable command. */
KlyEntity kly_editor_create_entity(KlyEditor *ed, const char *name, KlyVec3 local_pos);
/* Scripted gizmo move of the selection along an axis (0..2) by a distance,
 * through the same path as a mouse drag: snapping, placement clamping (and
 * its blocked-face overlay), one undo step when `end`. */
void kly_editor_drag_selected(KlyEditor *ed, int axis, float distance, bool end);
bool kly_editor_undo(KlyEditor *ed);
bool kly_editor_redo(KlyEditor *ed);
/* Undoes or redoes, one step at a time, until `depth` steps are applied
 * (the History panel's click; kly_undo_depth / kly_undo_count). False when
 * a step can't be undone or redone, or depth is past the history. */
bool kly_editor_undo_to(KlyEditor *ed, uint32_t depth);
/* Renames an entity as one undo step (the Outliner's rename). */
bool kly_editor_rename_entity(KlyEditor *ed, KlyEntity e, const char *name);
/* Makes `parent` (0: none, the top level) the entity's parent, keeping
 * where it is in the world (its transform changes to match), as one undo
 * step. Both must be in the active zone; false for an entity under itself
 * or one of its own children. */
bool kly_editor_reparent(KlyEditor *ed, KlyEntity e, KlyEntity parent);
/* Outliner: dropping a row on another's top or bottom edge puts e just
 * before (after: after) `sibling` among its parent's children (moving it
 * under that parent first if needed), one undo step; the order is the
 * children's KlySibling (kly/ecs.h), kept in the zone file. */
bool kly_editor_reorder(KlyEditor *ed, KlyEntity e, KlyEntity sibling, bool after);
/* Scripted gizmo scale of the selection along an axis (0..2) to `ratio`
 * times its size when the drag began, through the same path as a mouse
 * drag (scale snapping), one undo step when `end`. */
void kly_editor_scale_selected(KlyEditor *ed, int axis, float ratio, bool end);
/* The viewport camera's fly speed, m/s (the wheel with the right button
 * held changes it). */
float kly_editor_fly_speed(const KlyEditor *ed);

/* ---- tilemap building (Build panel) ---------------------------------------------
 * Tile cells are coordinates of the world's continuous tile grid (the
 * active tileset's grid unit). Tools behave exactly as in the viewport:
 * each use is one undoable step; in Auto mode it re-solves only what it
 * invalidated. */
typedef enum KlyEditorBuildTool {
    KLY_BUILD_PAINT,
    KLY_BUILD_ERASE,
    KLY_BUILD_ROOM,     /* box a..b */
    KLY_BUILD_LINE,     /* a to b at a.y */
    KLY_BUILD_PLACE,    /* the selected tile variant at a */
    KLY_BUILD_REMOVE,
    KLY_BUILD_EYEDROP,
    KLY_BUILD_PIN,      /* locks the solved tile at a */
    KLY_BUILD_UNPIN,    /* hands the pinned or manual tile at a back to the solver */
    KLY_BUILD_REROLL,   /* box a..b with a new seed */
    KLY_BUILD_TOOL_COUNT,
} KlyEditorBuildTool;
const char *kly_editor_build_tool_name(KlyEditorBuildTool t);

typedef struct KlyEditorBuildStatus {
    uint64_t tiles;           /* placed (cell, layer) entries */
    uint32_t auto_tiles, pinned_tiles, manual_tiles;
    uint32_t dirty_cells;     /* queued for the next solve */
    uint32_t resolved_cells;  /* cells the last edit re-solved */
    uint32_t conflicts, override_conflicts, failures;
    double solve_ms;          /* last solve (presentation only) */
    uint64_t seed;            /* of the last solve's first region */
    uint64_t world_seed;      /* the base seed of solves: the world's */
    uint32_t rooms;           /* room volumes the world's build holds (saved with the zones) */
    uint32_t kept_aside;      /* tiles the world's tileset has no tile for (kept for a switch back) */
    uint32_t spawns_drawn;    /* tile spawn outlines the last frame drew (door boxes) */
    bool manual_mode;
    char tileset[64];         /* the active world's tileset */
    uint32_t layer;           /* the layer Place, Remove, Eyedrop, Pin and Unpin work on (the panel's Layer) */
    bool builtin_tileset;     /* the world builds with the built-in kit (nothing to edit in the Tileset panel) */
} KlyEditorBuildStatus;

bool kly_editor_build_apply(KlyEditor *ed, KlyEditorBuildTool tool, KlyIVec3 a, KlyIVec3 b);
bool kly_editor_build_select_tile(KlyEditor *ed, const char *tile, uint32_t layer, uint32_t rotation, bool mirror);
void kly_editor_build_set_manual(KlyEditor *ed, bool manual);
/* The layer the cell tools (Place, Remove, Eyedrop, Pin, Unpin) work on, as
 * the panel's Layer sets it; picking a tile (kly_editor_build_select_tile)
 * sets it too. A picked tile on another layer gives way to the layer's
 * first tile. False without a world or for a bad layer. */
bool kly_editor_build_set_layer(KlyEditor *ed, uint32_t layer);
/* Manual mode's Solve queued changes: solves what is queued as one undoable
 * step (undo brings the tiles and the queue back). False when nothing is
 * queued or a cell failed. */
bool kly_editor_build_solve_queued(KlyEditor *ed);
KlyEditorBuildStatus kly_editor_build_status(const KlyEditor *ed);
/* Room tool height in tiles (1..8; the panel's Room height) and the tile
 * row the tools work on (Level). */
void kly_editor_build_set_room_height(KlyEditor *ed, int32_t tiles);
void kly_editor_build_set_level(KlyEditor *ed, int32_t y);
/* The active world's tileset, by name (NULL or "" = none: the project's
 * first), as World Settings sets it: one undo step. Each world solves with
 * its own; tiles carry over by name. */
bool kly_editor_build_set_tileset(KlyEditor *ed, const char *name);

/* ---- tilesets (Tileset panel) ----------------------------------------------------
 * Every tilesets/<name>.ktiles of the project is loaded when it opens. The panel
 * edits one at a time: its grid, tags, sockets and compatible pairs, and
 * its tiles (mesh, layer, weight, rotations, mirror, faces, tags, rules,
 * material, and the spawn block a tile brings, edited with the Inspector's
 * widgets). Every change is one undo step, and the worlds that solve with
 * the tileset follow it live (in Auto mode the tiles its new rules break
 * are solved again). Saved with the scene and with Save All, only when
 * changed, in the canonical .ktiles text (comments are not kept). */
typedef struct KlyTileset KlyTileset;
uint32_t kly_editor_tileset_count(KlyEditor *ed);
const char *kly_editor_tileset_name(KlyEditor *ed, uint32_t i);
bool kly_editor_open_tileset(KlyEditor *ed, const char *name);
/* tilesets/<name>.ktiles, written now and opened: an empty tileset (a grid,
 * the Room tool's tags, an air tile) or the built-in interior kit. */
bool kly_editor_new_tileset(KlyEditor *ed, const char *name, bool interior_kit);
/* Copies a .ktiles file into tilesets/ (Import Assets does too) and opens it. */
bool kly_editor_import_tileset(KlyEditor *ed, const char *path);
/* The open tileset's definition (compiled), NULL when none is open. */
const KlyTileset *kly_editor_tileset(KlyEditor *ed);
/* Replaces the open tileset's definition (one undo step); false, with
 * kly_editor_tileset_error, when it doesn't compile. */
bool kly_editor_tileset_set(KlyEditor *ed, const KlyTileset *def);
const char *kly_editor_tileset_error(KlyEditor *ed);
bool kly_editor_tileset_unsaved(KlyEditor *ed);
bool kly_editor_tileset_save(KlyEditor *ed);
/* Selects a tile of the open tileset in the panel (scrolled into view). */
bool kly_editor_tileset_select_tile(KlyEditor *ed, const char *tile);

/* ---- terrain (Terrain panel) -------------------------------------------------------
 * Brushes edit only columns of the active zone and its Full neighbours
 * (kly/terrain.h); a first stroke in an empty cell creates the zone. */
typedef struct KlyTerrain KlyTerrain;
typedef struct KlyTerrainBrush KlyTerrainBrush;
/* The active world's terrain (tiles of the editable columns and a ring
 * around them are loaded). */
KlyTerrain *kly_editor_terrain(KlyEditor *ed);
/* Selects the panel's tool (a KlyTerrainTool; -1 = none). */
void kly_editor_terrain_set_tool(KlyEditor *ed, int tool);
/* A scripted stroke through the viewport's path: points are active-zone
 * local (x, z), dabbed every quarter radius between them (Ramp: from the
 * first to the last point). One undo step. Returns the samples changed;
 * *blocked (optional) the samples refused as not editable. */
uint32_t kly_editor_terrain_stroke(KlyEditor *ed, const KlyTerrainBrush *brush, const KlyVec2 *points, uint32_t count,
                                   uint32_t *blocked);
/* Rescatters foliage over the active zone and its Full neighbours (one
 * undo step); pinned (hand-placed) instances stay. Returns the instances
 * scattered. */
uint32_t kly_editor_terrain_scatter(KlyEditor *ed);
/* The panel's last status line ("Raise: 120 samples changed, ..."), and
 * the reason when an edit below was refused. */
const char *kly_editor_terrain_status(const KlyEditor *ed);

/* ---- terrain settings, layers and foliage types (Terrain, Foliage and
 * World Settings panels) ---------------------------------------------------------------
 * Each call is one undo step that changes the world's terrain live (the
 * viewport re-shades, foliage follows) and its `terrain` node, written with
 * the world file. Refusals return false with the reason in the status. */
typedef struct KlyTerrainSettings KlyTerrainSettings;
typedef struct KlyTerrainLayer KlyTerrainLayer;
typedef struct KlyFoliageType KlyFoliageType;
/* A world's terrain settings (world NULL = the active one). */
bool kly_editor_terrain_settings(KlyEditor *ed, const char *world, KlyTerrainSettings *out);
/* Settings with the same layers and foliage types in the same order (their
 * properties and names may change: renaming a type renames its instances
 * in every zone file). Resolution and height range change only while the
 * world has no terrain tiles. */
bool kly_editor_set_terrain_settings(KlyEditor *ed, const char *world, const KlyTerrainSettings *s);
/* Splat layers of a world: added last (returns its index, UINT32_MAX when
 * refused), removed (not while a foliage type grows on it) and moved; the
 * tiles' weights move with their layers (every tile file of the world is
 * loaded to be rewritten). */
uint32_t kly_editor_terrain_add_layer(KlyEditor *ed, const char *world, const KlyTerrainLayer *layer);
bool kly_editor_terrain_remove_layer(KlyEditor *ed, const char *world, uint32_t index);
bool kly_editor_terrain_move_layer(KlyEditor *ed, const char *world, uint32_t from, uint32_t to);
/* Foliage types of a world: added last, removed (its instances go from
 * every zone) and moved. */
uint32_t kly_editor_foliage_add_type(KlyEditor *ed, const char *world, const KlyFoliageType *type);
bool kly_editor_foliage_remove_type(KlyEditor *ed, const char *world, uint32_t index);
bool kly_editor_foliage_move_type(KlyEditor *ed, const char *world, uint32_t from, uint32_t to);
/* Whether a change to a type's placement rules rescatters the active zone
 * and its Full neighbours at once, in the same undo step (on by default). */
void kly_editor_foliage_set_auto_scatter(KlyEditor *ed, bool on);
/* The Foliage panel's tool: 0 none, 1 place, 2 erase (clicks in the
 * viewport); it replaces any terrain brush. */
void kly_editor_foliage_set_tool(KlyEditor *ed, int tool);
/* Plants one pinned instance of a type (scattering keeps it): pos is
 * active-zone local; y NaN puts it on the ground. It is stored in the zone
 * whose cell holds it, which must be the active zone or a Full neighbour.
 * yaw in radians; scale <= 0 picks yaw and scale from the position (within
 * the type's scale range). One undo step. */
bool kly_editor_foliage_place(KlyEditor *ed, uint32_t type, KlyVec3 pos, float yaw, float scale);
/* Removes the instances (pinned or scattered) within radius metres of an
 * active-zone local (x, z) in the editable zones, of one type (type < 0:
 * every type). One undo step; returns how many went. */
uint32_t kly_editor_foliage_erase(KlyEditor *ed, KlyVec2 xz, float radius, int32_t type);
/* Imports a heightmap into the active zone's columns: a 16-bit (or 8-bit)
 * greyscale PNG, or RAW 16-bit little-endian samples (.raw / .r16; square
 * unless raw_width is given), stretched over the zone's footprint (corner
 * to corner); a sample's height is offset + value / 65535 * range metres.
 * Samples shared with columns that aren't editable stay. One undo step;
 * returns the samples changed (0 with the reason in the status). */
typedef struct KlyEditorHeightmap {
    const char *path;
    float offset;          /* metres at value 0 */
    float range;           /* metres from value 0 to 65535 */
    uint32_t raw_width;    /* RAW only; 0 = square */
} KlyEditorHeightmap;
uint32_t kly_editor_terrain_import_heightmap(KlyEditor *ed, const KlyEditorHeightmap *desc);

/* ---- assets (Assets panel) -----------------------------------------------------------
 * The editor owns the project's asset database (kly/assets.h) and cooks in
 * the background. It polls the database every 30 frames (scan, cook,
 * collect); recooked models and images refresh in the viewport (the
 * renderer's caches are keyed by GUID and cook key) without reopening the
 * project. */
KlyAssetDb *kly_editor_assets(const KlyEditor *ed);
/* Polls now instead of at the next cadence; returns the events handled. */
uint32_t kly_editor_assets_poll(KlyEditor *ed);
/* Polls, then waits for every cook in flight and collects the results. */
void kly_editor_assets_wait(KlyEditor *ed);
/* What dropping a model from the Assets panel on the viewport does: a new
 * entity with the model's mesh standing on a zone-local point of the active
 * zone (created on first edit), clamped to its placement limit, one undo
 * step. Returns the entity (selected) or 0. */
KlyEntity kly_editor_place_asset(KlyEditor *ed, uint64_t guid, KlyVec3 local_pos);
/* Add Shape (Edit > Shape, the Outliner's Shape button; commands
 * "shape.cube", "shape.sphere", "shape.cylinder", "shape.capsule",
 * "shape.plane", "shape.ramp", which place it 10 m in front of the
 * viewport camera): a grey-box entity of a built-in shape (`shape` is a
 * KlyBuiltinShape, kly/assets.h) centred on a zone-local point of the
 * active zone (created on first edit), clamped to its placement limit. It
 * is named after the shape ("Cube", then "Cube_2", ... while the name is
 * taken) and has KlyTransform, KlyStaticMesh (the built-in model), the
 * collider that fits it (kly_builtin_shape_collider, kly/runtime.h) and a
 * static KlyRigidBody (kly_rigid_body_default). One undo step. Returns the
 * entity (selected) or 0. Placing a built-in model GUID with
 * kly_editor_place_asset does the same, standing it on the point. */
KlyEntity kly_editor_add_shape(KlyEditor *ed, uint32_t shape, KlyVec3 local_pos);

/* ---- Prefabs (kly/prefab.h) ----
 * An instance placed in the editor is flattened into its zone, each of its
 * entities carrying a KlyPrefabLink. Its overrides (fields that differ from
 * the prefab, components added or removed, children removed) are worked
 * out after every edit; the root's position, rotation and name are always
 * its own. When the prefab changes, instances keep their overrides and take
 * the rest. */

/* Outliner > Create Prefab...: writes `root` and its children to path (under
 * assets/, ".kprefab" added when missing), and links them to it as its
 * first instance (one undo step). False when the file exists or can't be
 * written. */
bool kly_editor_create_prefab(KlyEditor *ed, KlyEntity root, const char *path, uint64_t *out_guid);
/* What dropping a prefab from Assets on the viewport does: an instance with
 * its root at a zone-local point of the active zone, one undo step.
 * Returns the root (selected) or 0. */
KlyEntity kly_editor_place_prefab(KlyEditor *ed, uint64_t prefab, KlyVec3 local_pos);
/* The root of the instance entity e belongs to (0: not part of one). */
KlyEntity kly_editor_prefab_root(KlyEditor *ed, KlyEntity e);
/* e's overrides, one per line ("Comp.field", "+Comp" added, "-Comp"
 * removed, "-#n" child n removed, on the root); returns how many. */
uint32_t kly_editor_prefab_overrides(KlyEditor *ed, KlyEntity e, KlyStrBuf *out);
/* Back to the prefab's values, one undo step: a field of a component, the
 * whole component (field NULL), or (component NULL) all of e's overrides;
 * on the root with component NULL, the whole instance with its removed
 * children. True when anything changed. */
bool kly_editor_prefab_revert(KlyEditor *ed, KlyEntity e, const char *component, const char *field);
/* Inspector > Apply: writes the instance as the prefab; every other
 * instance takes the change (keeping its own overrides). An entity of a
 * nested instance applies to the outermost prefab holding it: what it
 * overrides of the nested prefab becomes that prefab's override. */
bool kly_editor_prefab_apply(KlyEditor *ed, KlyEntity instance);
/* Nested prefabs: how many prefab instances e is part of (1: one placed
 * on its own; 2: a nested instance in another prefab's...), the root of
 * each (level 0: the outermost), and Apply to that level's prefab (the
 * dropdown beside Apply): the nested prefab itself is written only so. */
uint32_t kly_editor_prefab_levels(KlyEditor *ed, KlyEntity e);
KlyEntity kly_editor_prefab_level_root(KlyEditor *ed, KlyEntity e, uint32_t level);
bool kly_editor_prefab_apply_level(KlyEditor *ed, KlyEntity instance, uint32_t level);
/* Inspector > Unpack: the instance's entities stay, unlinked (undoable). */
bool kly_editor_prefab_unpack(KlyEditor *ed, KlyEntity instance);
/* Opening a prefab (double-click in Assets): an instance placed where the
 * view looks, to edit; Save Prefab writes it, Close Prefab removes it. */
bool kly_editor_open_prefab(KlyEditor *ed, uint64_t prefab);
uint64_t kly_editor_open_prefab_guid(const KlyEditor *ed); /* 0: none open */
bool kly_editor_save_prefab(KlyEditor *ed);
void kly_editor_close_prefab(KlyEditor *ed);
/* Renames / moves an asset (new path relative to assets/) with its .kmeta
 * sidecar, so its GUID is kept. */
bool kly_editor_asset_move(KlyEditor *ed, uint64_t guid, const char *new_path);
/* Re-reads the source and settings and recooks if they changed (retries a
 * failed cook). */
bool kly_editor_asset_reimport(KlyEditor *ed, uint64_t guid);
/* Deletes an asset: moves the file with its .kmeta sidecar to
 * <project>/.klyto/trash/ (under its path in assets/), as one undo step that
 * puts it back with its GUID. A .gltf takes the .bin buffers and image
 * files it names (relative, in its folder or below) along, unless another
 * .gltf in its folder names them too. */
bool kly_editor_asset_delete(KlyEditor *ed, uint64_t guid);
/* The asset selected in the Assets panel (0 = none), and selecting one
 * (what clicking it does; 0 clears). The Timeline's + Clip takes it for
 * audio and nested tracks. */
uint64_t kly_editor_asset_selected(const KlyEditor *ed);
void kly_editor_asset_select(KlyEditor *ed, uint64_t guid);

/* ---- characters (Character panel) ------------------------------------------------------
 * The panel edits the selected entity's KlyCharacter with the creator's
 * controls (one undo step per gesture) and a baked preview. Scripted
 * versions of its buttons: */
bool kly_editor_character_randomize(KlyEditor *ed);   /* one undo step */
/* Writes assets/characters/<name>.kchar (a character asset). */
bool kly_editor_character_save_preset(KlyEditor *ed, const char *name);
/* New Character: writes assets/characters/<name>.kchar with the default
 * description and opens it in the Character panel; returns its GUID (0
 * when refused or the asset database has no GUID for it). */
uint64_t kly_editor_new_character(KlyEditor *ed, const char *name);
/* Edits a .kchar asset in the Character panel instead of the selected
 * entity (0 goes back to the selection); saved with the documents. */
bool kly_editor_character_open(KlyEditor *ed, uint64_t kchar_guid);
uint64_t kly_editor_character_asset(const KlyEditor *ed);
/* The edited character's seed (where freckles and other small random
 * details fall); one undo step. */
bool kly_editor_character_set_seed(KlyEditor *ed, uint64_t seed);
/* Retarget a clip (the Character panel's Retarget section): animation
 * `anim` of a skinned model asset, converted for the edited character's
 * skeleton (kly_char_retarget_clip, with the model's skeleton as its rest)
 * into a new project clip assets/anim/<name>.kanim; one undo step. Options
 * as KlyCharRetargetDesc's. Returns the clip's id, 0 when refused (no such
 * clip, no character or its preview not baked yet). */
enum {
    KLY_EDITOR_RETARGET_LIMB_LENGTH = 1u << 0,
    KLY_EDITOR_RETARGET_FEET = 1u << 1,  /* foot planting */
    KLY_EDITOR_RETARGET_HANDS = 1u << 2, /* hand planting */
};
uint64_t kly_editor_character_retarget(KlyEditor *ed, uint64_t model, uint32_t anim, const char *name, uint32_t options);

/* ---- project settings, worlds, environment ------------------------------------------------
 * What the Project Settings, World Settings and Environment panels do, as
 * calls: each is one undo step on the project in memory (the viewport
 * shows it at once); Save writes project.kproj and the .kworld files that
 * changed. A refused change returns false and leaves its reason in
 * kly_editor_settings_error (the panels show it too). */
const char *kly_editor_settings_error(const KlyEditor *ed);
bool kly_editor_set_project_title(KlyEditor *ed, const char *title);
bool kly_editor_set_project_version(KlyEditor *ed, const char *version);
/* The zone a new game starts in (0 = none). */
bool kly_editor_set_start_zone(KlyEditor *ed, KlyZoneKey zone);
/* Game modules (src/<name>/ or src/ for the first one, built with zig).
 * Adding one with no sources yet creates src/<name>/<name>.c, a starter
 * that builds (and opens it in the code editor); the file stays on undo. */
bool kly_editor_add_module(KlyEditor *ed, const char *name);
bool kly_editor_remove_module(KlyEditor *ed, const char *name);
bool kly_editor_rename_module(KlyEditor *ed, const char *from, const char *to);
/* The player's look: a .kchar asset the runtime puts on the player it
 * spawns (0 = none). */
bool kly_editor_set_player_character(KlyEditor *ed, uint64_t kchar_guid);
/* Content the project allows (nudity, ages below adult); keeps the
 * underwear choice. */
bool kly_editor_set_project_content(KlyEditor *ed, bool nudity, bool young_ages);
/* Whether bodies without anatomy wear underwear instead of the smooth
 * cover (KlyProjectContent.underwear): one undo step. */
bool kly_editor_set_project_underwear(KlyEditor *ed, bool underwear);
/* The project's physics layers (kly/physics.h, project.kproj's
 * physics-layers; Project Settings > Physics Layers): names for the game
 * layers and the layer pairs that never collide. set: one undo step;
 * false (with the settings error) for an empty or repeated name. */
struct KlyPhysicsLayers;
void kly_editor_physics_layers(const KlyEditor *ed, struct KlyPhysicsLayers *out);
bool kly_editor_set_physics_layers(KlyEditor *ed, const struct KlyPhysicsLayers *layers);
/* How the game streams its zones (kly_project_set_streaming): one undo
 * step; false (with the settings error) when a value is out of range. */
struct KlyProjectStreaming;
bool kly_editor_set_project_streaming(KlyEditor *ed, const struct KlyProjectStreaming *s);

typedef struct KlyEditorWorldDesc {
    const char *key;            /* New World: [A-Za-z][A-Za-z0-9_-]*, the folder and file name */
    const char *name;           /* display name; NULL or "" = the key */
    uint64_t seed;
    KlyIVec3 cell_size;         /* metres, powers of two */
    float overlap_m;            /* at most half the smallest cell side */
    uint32_t hlod_levels;       /* 1..16 */
    const char *tileset;        /* the name of a tileset in tilesets/; NULL or "" = none */
} KlyEditorWorldDesc;
/* 128 x 64 x 128 m cells, 16 m overlap, 4 HLOD levels, seed 0, no tileset. */
void kly_editor_world_desc_default(KlyEditorWorldDesc *out);
/* A world's settings now (strings valid until the next change). */
bool kly_editor_world_desc(KlyEditor *ed, const char *key, KlyEditorWorldDesc *out);
/* New World: lists it in the project (written with its folder on save) and
 * makes its cell (0, 0, 0) active. */
bool kly_editor_new_world(KlyEditor *ed, const KlyEditorWorldDesc *desc);
/* World Settings: everything but the key. A paired world's partner gets
 * the same cell size. */
bool kly_editor_set_world(KlyEditor *ed, const char *key, const KlyEditorWorldDesc *desc);
/* Out of the project (its pair, links into it); the folder moves to
 * .klyto/trash on the next save (undo brings it back before that). */
bool kly_editor_delete_world(KlyEditor *ed, const char *key);
/* World pairs (same cell size; one partner each). */
bool kly_editor_pair_worlds(KlyEditor *ed, const char *a, const char *b, bool mirror_lod);
bool kly_editor_unpair_world(KlyEditor *ed, const char *key);
/* A world's `environment` (kly/render.h); NULL = remove it (the defaults).
 * kly_editor_environment fills out (the defaults without a node) and says
 * whether the world has one. */
typedef struct KlyEnvironmentDesc KlyEnvironmentDesc;
bool kly_editor_set_environment(KlyEditor *ed, const char *world, const KlyEnvironmentDesc *env);
/* Light probes (KlyLightProbe). Fit: a probe entity's box to the room
 * around it (walls, floor and ceiling found by rays out along the axes
 * against objects' bounds, the terrain and the zone's floor), centred
 * between them; one undo step; false without a probe, with a parent, or
 * with no closed room around it. Add room probes: a probe grid and a
 * reflection probe fitted to the room around `local_pos` (zone-local),
 * one undo step (0 = not in a room). Bake: the viewport's next frame
 * captures every probe. */
bool kly_editor_fit_probe_to_room(KlyEditor *ed, KlyEntity e);
KlyEntity kly_editor_add_room_probes(KlyEditor *ed, KlyVec3 local_pos);
void kly_editor_bake_probes(KlyEditor *ed);
struct KlyProbeStats kly_editor_probe_stats(const KlyEditor *ed);
bool kly_editor_environment(KlyEditor *ed, const char *world, KlyEnvironmentDesc *out);
/* A world's `wind` and `ocean` (kly/water.h); NULL = remove the node. Each
 * set is one undo step. kly_editor_wind and kly_editor_ocean fill out (the
 * defaults without a node) and say whether the world has one. */
typedef struct KlyWindDesc KlyWindDesc;
typedef struct KlyOceanDesc KlyOceanDesc;
bool kly_editor_set_wind(KlyEditor *ed, const char *world, const KlyWindDesc *wind);
bool kly_editor_wind(KlyEditor *ed, const char *world, KlyWindDesc *out);
bool kly_editor_set_ocean(KlyEditor *ed, const char *world, const KlyOceanDesc *ocean);
bool kly_editor_ocean(KlyEditor *ed, const char *world, KlyOceanDesc *out);
/* Play with the active zone as the start zone (the project's stays). */
bool kly_editor_play_from_here(KlyEditor *ed);

/* ---- input map (Input Map panel) ------------------------------------------------------------
 * The project's input.kdl as the editor holds it (the runtime reads it at
 * start): actions and their bindings, one undo step per call, written on
 * save. New projects get a default map. */
const KlyInputMap *kly_editor_input_map(const KlyEditor *ed);
/* Returns the action's index, KLY_ACTION_NONE when the name is taken. */
uint32_t kly_editor_input_add_action(KlyEditor *ed, const char *name, KlyActionKind kind);
bool kly_editor_input_remove_action(KlyEditor *ed, uint32_t action);
bool kly_editor_input_rename_action(KlyEditor *ed, uint32_t action, const char *name);
bool kly_editor_input_set_action(KlyEditor *ed, uint32_t action, KlyActionKind kind, bool clamp);
bool kly_editor_input_add_binding(KlyEditor *ed, uint32_t action, const KlyBinding *b);
bool kly_editor_input_set_binding(KlyEditor *ed, uint32_t action, uint32_t i, const KlyBinding *b);
bool kly_editor_input_remove_binding(KlyEditor *ed, uint32_t action, uint32_t i);
/* Live capture: the next key, mouse button or wheel, gamepad button or
 * axis, or mouse motion (100 pixels along x or y: mouse-axis x or y,
 * scale 0.1 signed by the direction) the editor is fed becomes binding i
 * of the action (i = its binding count: a new binding), one undo step;
 * Escape cancels. */
bool kly_editor_input_capture(KlyEditor *ed, uint32_t action, uint32_t i);
bool kly_editor_input_capturing(const KlyEditor *ed);
/* An action back to the default map's bindings, kind and clamp (move_x,
 * move_z, move_y, jump, look_x, look_y), or to no bindings (any other action);
 * one undo step. */
bool kly_editor_input_reset_action(KlyEditor *ed, uint32_t action);

/* ---- default player settings (Project Settings) ------------------------------------------
 * The project's settings.default (kly/runtime.h, KLY_SETTINGS_DEFAULT_FILE):
 * the preset and values a game starts its players on, held in a settings
 * registry of the editor's (every capability granted), one undo step per
 * call, written on save. A project without the file gets one at its first
 * change. Play starts from them (unsaved ones too); a change drops the
 * options an earlier Play kept. */
struct KlySettings;
/* Read only: change them through the calls below. */
/* ---- the editor's theme (Tools > Preferences...) ----
 * Colours by their theme key ("accent", "panel", ... as in a .kstyle's
 * colors node) of the variant in use (light or dark), as 0xRRGGBBAA. Setting
 * one shows at once. kly_editor_theme_save writes both variants to a .kstyle
 * and makes it the theme the editor starts with (kept in editor.kdl). */
uint32_t kly_editor_theme_color(const KlyEditor *ed, const char *key);
bool kly_editor_theme_set_color(KlyEditor *ed, const char *key, uint32_t rgba);
bool kly_editor_theme_save(KlyEditor *ed, const char *path);

struct KlySettings *kly_editor_default_settings(KlyEditor *ed);
/* value as text: a number, "true"/"false", or an option's name. */
bool kly_editor_set_default_setting(KlyEditor *ed, const char *key, const char *value);
bool kly_editor_set_default_preset(KlyEditor *ed, const char *preset); /* "low" ... "ultra", "custom" */
bool kly_editor_reset_default_settings(KlyEditor *ed);

/* ---- commands --------------------------------------------------------------------- */

/* Runs a registered command by name ("edit.undo", "file.save",
 * "play.start", "view.zone_map", ...). Built-in and extension commands share
 * one registry; see kly/editor_ext.h. */
bool kly_editor_run_command(KlyEditor *ed, const char *name);
bool kly_editor_has_command(const KlyEditor *ed, const char *name);

/* ---- panels ------------------------------------------------------------------------- */

/* Opens/closes a panel by name ("Zone Map", "Inspector", "Build", ...). */
bool kly_editor_show_panel(KlyEditor *ed, const char *name, bool open);
bool kly_editor_panel_open(const KlyEditor *ed, const char *name);

/* ---- building the game (Build Game panel; kly/gamebuild.h) -----------------------------
 * File > Build Game... opens the panel: target (Windows or Linux x86_64),
 * configuration (release / debug), output folder (native folder dialog;
 * default <project>/builds), zip, Build with progress and the build log.
 * Compile errors and failed cooks go to the Problems panel (click to open
 * the source); "Open Output Folder" shows the game folder and "Run" starts
 * a host-target build. Unsaved changes are saved first. The build runs in a
 * child process (KlyEditorDesc.build_child_exe), so a failing build never
 * takes the editor down. Settings persist in <project>/.klyto/gamebuild.kdl. */
typedef enum KlyEditorGameBuildState {
    KLY_EDITOR_GAME_BUILD_IDLE,
    KLY_EDITOR_GAME_BUILD_RUNNING,
    KLY_EDITOR_GAME_BUILD_SUCCEEDED,
    KLY_EDITOR_GAME_BUILD_FAILED,
} KlyEditorGameBuildState;
typedef struct KlyEditorGameBuildSettings {
    uint32_t target;           /* KlyBuildTarget */
    uint32_t config;           /* KlyBuildConfig */
    bool zip;
    const char *output_dir;    /* NULL: keep the panel's */
} KlyEditorGameBuildSettings;
typedef struct KlyEditorGameBuildStatus {
    KlyEditorGameBuildState state;
    float progress;            /* 0..1 */
    const char *stage;         /* "Cooking assets", ... */
    const char *log;           /* the build log so far */
    uint32_t errors;           /* error lines in the log (the Problems panel's) */
    const char *game_dir, *executable, *zip; /* after a successful build ("" otherwise) */
    bool cancelled;            /* FAILED because Cancel stopped it (the panel says Cancelled) */
} KlyEditorGameBuildStatus;
/* The panel's settings (strings valid until they change). */
KlyEditorGameBuildSettings kly_editor_game_build_settings(KlyEditor *ed);
void kly_editor_set_game_build_settings(KlyEditor *ed, const KlyEditorGameBuildSettings *s);
/* Starts a build with the panel's settings (the Build button); false when
 * one is running, there is no project, or the child didn't start. */
bool kly_editor_build_game(KlyEditor *ed);
/* Collects the child's progress (also done every frame). */
KlyEditorGameBuildStatus kly_editor_game_build_status(KlyEditor *ed);
/* Waits up to timeout_ms for a running build; true once it has finished. */
bool kly_editor_game_build_wait(KlyEditor *ed, uint32_t timeout_ms);
/* Stops a running build (its folder is left incomplete: the player refuses it). */
void kly_editor_game_build_cancel(KlyEditor *ed);
/* Starts the built game (host target only); false otherwise. */
bool kly_editor_game_build_run(KlyEditor *ed);

/* ---- UI testing hooks ------------------------------------------------------------------
 * Widgets drawn through the kui_ layer record their screen rectangle under
 * their label every frame, so tests (and automation) can find and click
 * them by name after a frame was built. */
typedef struct KlyEditorRect { float x, y, w, h; } KlyEditorRect;
bool kly_editor_ui_find(const KlyEditor *ed, const char *label, KlyEditorRect *out);
/* Convenience: mouse move + press + release at a point (queued events). */
void kly_editor_ui_click(KlyEditor *ed, float x, float y, bool double_click);
/* Queues typed text (KLY_EVENT_TEXT_INPUT). */
void kly_editor_ui_type(KlyEditor *ed, const char *utf8);
/* Last tooltip text shown (placement blocked messages, ...); "" if none. */
const char *kly_editor_ui_tooltip(const KlyEditor *ed);
/* Pending modal or toast message ("Make this zone active", crash report):
 * the prompt when one is up, else the toast while it shows; "" if none. */
const char *kly_editor_ui_message(const KlyEditor *ed);
/* Anchor names (and the values widgets show) are kept from the next frame
 * on while this is on (off by default: automation that lists anchors turns
 * it on, klyto-drive). */
void kly_editor_ui_record_names(KlyEditor *ed, bool on);
/* The last built frame's anchors, in the order they were drawn: name of
 * anchor i and its rectangle; NULL past the end or while names are not
 * recorded. Names stay valid until the next frame. */
uint32_t kly_editor_ui_anchor_count(const KlyEditor *ed);
const char *kly_editor_ui_anchor_at(const KlyEditor *ed, uint32_t i, KlyEditorRect *out);
/* What the widget under an anchor showed in the last frame (a text field's
 * text, a number as drawn, a list's choice, "true"/"false"); "" when it
 * recorded none, NULL without the anchor. Needs names recorded. */
const char *kly_editor_ui_value(const KlyEditor *ed, const char *label);
/* The visible region of the window (or scrolled child) the widget under an
 * anchor was drawn in: the anchor is scrolled out of view when its centre
 * is outside it. False without the anchor; needs names recorded. */
bool kly_editor_ui_clip(const KlyEditor *ed, const char *label, KlyEditorRect *out);

/* ---- GPU helpers ----------------------------------------------------------------
 * For hosts (and tests) that use the ECS too: kly/rhi.h can't share a
 * translation unit with kly/ecs.h (both define KlyAccess), so the editor
 * wraps the few RHI calls a host needs. */
/* Headless or windowed device (window_system = KlyWindowSystem, 0 = none). */
KlyRhi *kly_editor_rhi_create(int window_system, bool validation);
/* Waits for the GPU, then reports live resources and validation errors. */
void kly_editor_rhi_report(KlyRhi *rhi, uint32_t *live_resources, uint32_t *validation_errors);
void kly_editor_rhi_destroy(KlyRhi *rhi);
/* Window system id for kly_editor_rhi_create from a KlyWindowHandles.system
 * name ("win32", "x11", "wayland"); 0 for anything else. */
int kly_editor_window_system(const char *system);
KlySwapchain *kly_editor_swapchain_create(KlyRhi *rhi, const char *system, void *display, void *window,
                                          uint64_t window_id, uint32_t width, uint32_t height);
bool kly_editor_swapchain_resize(KlyRhi *rhi, KlySwapchain *sc, uint32_t width, uint32_t height);
void kly_editor_swapchain_destroy(KlyRhi *rhi, KlySwapchain *sc);

/* Path of the running executable (hosts pass it as play_child_exe). */
bool kly_editor_self_exe(char *buf, size_t cap);

/* ---- what an installed editor ships -------------------------------------------------------
 * Found next to the executable (kly_module_install_path; docs/install.md):
 *   the example:      $KLY_EXAMPLE_DIR, else <install>/examples/jac, else the
 *                     source checkout's examples/jac (zig-out/bin/../../)
 *   starter content:  $KLY_PACKS_DIR, else <install>/share/klytotech/packs:
 *                     one folder per pack holding pack.kdl and files laid out
 *                     like a project (assets/..., tilesets/...)
 * The install is never written to: the example is opened as a copy in the
 * projects folder, packs are copied into projects. */
typedef struct KlyEditorPack {
    const char *id, *title, *author, *license, *url, *description;
    uint32_t files;            /* files the pack holds */
} KlyEditorPack;

uint32_t kly_editor_pack_count(KlyEditor *ed);
bool kly_editor_pack(KlyEditor *ed, uint32_t i, KlyEditorPack *out);
/* Copies pack `id` into the open project (files it already has are kept)
 * and adds the pack's credit to its CREDITS.md. Returns the number of files
 * copied, or -1 with the reason in `why`. */
int kly_editor_add_pack(KlyEditor *ed, const char *id, char *why, size_t why_cap);
/* The bundled example's folder, or NULL when there is none. */
const char *kly_editor_example_dir(KlyEditor *ed);
/* Opens the example: copied the first time into the projects folder as
 * "Jacs-First-Session" (a later call opens that copy again). */
bool kly_editor_open_example(KlyEditor *ed);
/* The About window: version, licence, third-party notices and credits. */
void kly_editor_show_about(KlyEditor *ed, bool show);
bool kly_editor_about_shown(const KlyEditor *ed);

/* ---- play-mode child entry point --------------------------------------------------------
 * `klyto-editor --play-child <shm-name>` (and test executables) call this:
 * attaches to the editor's shared memory, loads the snapshot and runs the
 * ECS and game modules until told to stop. Returns the exit code. */
int kly_editor_play_child_main(const char *shm_name);

/* ---- zone generators (ed_gen.c) ----------------------------------------------- */

/* The world's generator settings (its `generator` node): the registered
 * generator's name ("" removes the node), its parameters as KDL
 * properties ("pillars=12 size=32.0") and whether zones the editor
 * creates are generated at once. One undo step; false when the
 * parameters don't parse. */
bool kly_editor_world_set_generator(KlyEditor *ed, const char *world_key, const char *name, const char *params, bool new_zones);
/* A world may use several generators (each registered for the whole world
 * or a region of cells), one `generator` node each. kly_editor_world_set_
 * generator sets the node with that name, adding it if the world has none
 * ("" removes them all); _at edits the index-th (index == count adds one,
 * "" removes it). Names are unique per world. One undo step each. */
bool kly_editor_world_set_generator_at(KlyEditor *ed, const char *world_key, uint32_t index, const char *name,
                                       const char *params, bool new_zones);
uint32_t kly_editor_world_generator_count(KlyEditor *ed, const char *world_key);
/* Marks a zone of the active world as generated in the game (its
 * `generator` entry in the world file), one undo step. */
bool kly_editor_zone_set_generated(KlyEditor *ed, KlyZoneKey zone, bool generated);
/* Saves, then runs the world's generator for a zone of the active world
 * in a child process (game modules run only there); when it ends, what it
 * made is baked into the zone as one undo step, replacing an earlier
 * bake. False when it can't start. */
bool kly_editor_zone_generate(KlyEditor *ed, KlyZoneKey zone);
bool kly_editor_generate_busy(const KlyEditor *ed);
/* Waits for the running generator and bakes its result; false on timeout
 * or failure. */
bool kly_editor_generate_wait(KlyEditor *ed, uint32_t timeout_ms);
/* Zones waiting to be baked again: when a game module that registers zone
 * generators reloads, the loaded zones of the active world holding a bake
 * are baked again one by one in the background (the running one not
 * counted), each one undo step. */
uint32_t kly_editor_generate_queued(const KlyEditor *ed);
/* The generator child (klyto-editor --generate-child REQUEST). */
int kly_editor_gen_child_main(const char *request_path);
/* Modules linked into the executable, for the generator child (tests). */
struct KlyStaticModule;
void kly_editor_gen_child_static_modules(const struct KlyStaticModule *mods, uint32_t count);

KLY_EXTERN_C_END

#endif
