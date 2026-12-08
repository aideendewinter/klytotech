/* Klytotech — kui_, the editor's widget layer.
 *
 * Every editor panel (and every extension) draws through these widgets
 * rather than raw Dear ImGui, so the editor looks consistent and ImGui types
 * never leak out of the editor module. The widgets are immediate-mode like
 * ImGui: call them while a panel is being drawn; they return true when the
 * user changed the value this frame.
 *
 *  - Property rows: a label column and a widget column, aligned across a
 *    panel (kui_props_begin / kui_props_end around a group of rows).
 *  - Vector fields with drag labels: X / Y / Z (W) buttons coloured by axis;
 *    dragging a label scrubs that component.
 *  - Asset pickers and entity pickers: a field showing the referenced name,
 *    with a searchable drop-down of candidates.
 *  - Collapsible component headers with a context menu (remove, reset).
 *
 * Editing gestures: a drag or text edit spans several frames. kui_edit_*
 * tell the caller when the last widget started and finished a gesture, so
 * undo records one command per gesture (the inspector does this).
 *
 * Icons are Font Awesome 6 (solid) code points merged into the UI font; use
 * the KUI_ICON_* strings below in any label. */
#ifndef KLY_EDITOR_KUI_H
#define KLY_EDITOR_KUI_H

#include "base.h"

KLY_EXTERN_C_BEGIN

/* ---- icons (UTF-8 of Font Awesome 6 Free Solid code points) ---- */
#define KUI_ICON_PLAY "\xef\x81\x8b"          /* f04b */
#define KUI_ICON_PAUSE "\xef\x81\x8c"         /* f04c */
#define KUI_ICON_STOP "\xef\x81\x8d"          /* f04d */
#define KUI_ICON_STEP "\xef\x81\x91"          /* f051 forward-step */
#define KUI_ICON_FOLDER "\xef\x81\xbb"        /* f07b */
#define KUI_ICON_FOLDER_OPEN "\xef\x81\xbc"   /* f07c */
#define KUI_ICON_FILE "\xef\x85\x9b"          /* f15b */
#define KUI_ICON_PLUS "\xef\x81\xa7"          /* f067 */
#define KUI_ICON_TRASH "\xef\x87\xb8"         /* f1f8 */
#define KUI_ICON_UNDO "\xef\x83\xa2"          /* f0e2 */
#define KUI_ICON_REDO "\xef\x80\x9e"          /* f01e */
#define KUI_ICON_SAVE "\xef\x83\x87"          /* f0c7 floppy-disk */
#define KUI_ICON_GEAR "\xef\x80\x93"          /* f013 */
#define KUI_ICON_CUBE "\xef\x86\xb2"          /* f1b2 */
#define KUI_ICON_CUBES "\xef\x86\xb3"         /* f1b3 */
#define KUI_ICON_MAP "\xef\x89\xb9"           /* f279 */
#define KUI_ICON_LAYERS "\xef\x97\xbd"        /* f5fd layer-group */
#define KUI_ICON_EYE "\xef\x81\xae"           /* f06e */
#define KUI_ICON_LOCK "\xef\x80\xa3"          /* f023 */
#define KUI_ICON_SEARCH "\xef\x80\x82"        /* f002 */
#define KUI_ICON_MOVE "\xef\x81\x87"          /* f047 arrows-up-down-left-right */
#define KUI_ICON_ROTATE "\xef\x8b\xb1"        /* f2f1 */
#define KUI_ICON_SCALE "\xef\x81\xa5"         /* f065 expand */
#define KUI_ICON_BRUSH "\xef\x87\xbc"         /* f1fc paintbrush */
#define KUI_ICON_ERASER "\xef\x84\xad"        /* f12d */
#define KUI_ICON_EYEDROPPER "\xef\x87\xbb"    /* f1fb */
#define KUI_ICON_PIN "\xef\x82\x8d"           /* f08d thumbtack */
#define KUI_ICON_UNLOCK "\xef\x8f\x81"        /* f3c1 lock-open */
#define KUI_ICON_SCISSORS "\xef\x83\x84"      /* f0c4 scissors */
#define KUI_ICON_DICE "\xef\x94\xa2"          /* f522 */
#define KUI_ICON_HAMMER "\xef\x9b\xa3"        /* f6e3 */
#define KUI_ICON_GRID "\xef\xa1\x8c"          /* f84c border-all */
#define KUI_ICON_CHEVRON "\xef\x81\x94"       /* f054 chevron-right */
#define KUI_ICON_WARNING "\xef\x81\xb1"       /* f071 triangle-exclamation */
#define KUI_ICON_ERROR "\xef\x81\xaa"         /* f06a circle-exclamation */
#define KUI_ICON_PLUG "\xef\x87\xa6"          /* f1e6 */
#define KUI_ICON_GLOBE "\xef\x82\xac"         /* f0ac */
#define KUI_ICON_BUG "\xef\x86\x88"           /* f188 */
#define KUI_ICON_TERMINAL "\xef\x84\xa0"      /* f120 */
#define KUI_ICON_CHART "\xef\x88\x81"         /* f201 chart-line */
#define KUI_ICON_GRAPH "\xef\x95\x82"         /* f542 diagram-project */
#define KUI_ICON_MAGNET "\xef\x81\xb6"        /* f076 */
#define KUI_ICON_LINE "\xef\x97\xae"          /* f5ee draw-polygon */
#define KUI_ICON_ROOM "\xef\x97\x8b"          /* f5cb vector-square */
#define KUI_ICON_HOUSE "\xef\x80\x95"         /* f015 */
#define KUI_ICON_LINK "\xef\x83\x81"          /* f0c1 */
#define KUI_ICON_TAG "\xef\x80\xab"           /* f02b */
#define KUI_ICON_HAND "\xef\x89\x96"          /* f256 hand */
#define KUI_ICON_COPY "\xef\x83\x85"          /* f0c5 copy */
#define KUI_ICON_CROSSHAIRS "\xef\x81\x9b"    /* f05b crosshairs */
#define KUI_ICON_PEN "\xef\x8c\x84"          /* f304 pen */
#define KUI_ICON_PALETTE "\xef\x94\xbf"      /* f53f palette */
#define KUI_ICON_LAYOUT "\xef\x83\x9b"       /* f0db table-columns */
#define KUI_ICON_ARROW_UP "\xef\x81\xa2"     /* f062 arrow-up */
#define KUI_ICON_ARROW_DOWN "\xef\x81\xa3"   /* f063 arrow-down */
#define KUI_ICON_ARROW_LEFT "\xef\x81\xa0"   /* f060 arrow-left */
#define KUI_ICON_CODE "\xef\x84\xa1"          /* f121 code */

/* ---- layout ---- */
void kui_text(const char *fmt, ...) KLY_PRINTF(1, 2);
void kui_text_dim(const char *fmt, ...) KLY_PRINTF(1, 2);
/* Text in the theme's accent colour. */
void kui_text_accent(const char *fmt, ...) KLY_PRINTF(1, 2);
void kui_text_error(const char *fmt, ...) KLY_PRINTF(1, 2);
void kui_text_mono(const char *fmt, ...) KLY_PRINTF(1, 2);
void kui_heading(const char *text);
void kui_separator(void);
void kui_same_line(void);
void kui_spacing(void);
void kui_indent(float px);
void kui_tooltip(const char *text);       /* for the last item, when hovered */

/* ---- buttons and selection ---- */
bool kui_button(const char *label);
bool kui_button_primary(const char *label);  /* accent-filled call to action */
/* Square toolbar button with an icon; `active` draws it pressed. */
bool kui_icon_button(const char *icon, const char *tooltip, bool active);
bool kui_selectable(const char *label, bool selected);
bool kui_checkbox(const char *label, bool *v);
bool kui_radio(const char *label, bool active);

/* ---- property rows ---- */
/* Starts a two-column property table (`id` must be unique in the panel). */
bool kui_props_begin(const char *id);
void kui_props_end(void);
/* Begins one row: draws the label (dimmed when read_only) and moves to the
 * widget column. Use with any widget below that takes a NULL label. */
void kui_prop_label(const char *label, const char *tooltip);
bool kui_prop_bool(const char *label, bool *v);
bool kui_prop_int(const char *label, int64_t *v, int64_t min, int64_t max, const char *units);
bool kui_prop_float(const char *label, double *v, double speed, double min, double max, const char *units);
/* min == max: unbounded. `count` is 2, 3 or 4 components. */
bool kui_prop_vec(const char *label, float *v, uint32_t count, float speed, float min, float max, const char *units);
bool kui_prop_color(const char *label, float *rgba, bool alpha);
bool kui_prop_text(const char *label, char *buf, size_t cap);
bool kui_prop_enum(const char *label, int64_t *v, const char *const *names, const int64_t *values, uint32_t count);
bool kui_prop_flags(const char *label, int64_t *v, const char *const *names, const int64_t *values, uint32_t count);
void kui_prop_readonly(const char *label, const char *fmt, ...) KLY_PRINTF(2, 3);
/* A 64-bit id (GUID, zone key) shown the way files store it (decimal),
 * with a Copy button (anchor "<label>.copy"). True when copied. */
bool kui_prop_id(const char *label, uint64_t id);
/* The Copy button alone, after the current item; copies text. */
bool kui_copy_button(const char *anchor, const char *text);

/* Candidates for pickers: a callback enumerating (name, id) pairs. */
typedef struct KuiPickSource {
    uint32_t (*count)(void *user);
    const char *(*name)(void *user, uint32_t i);
    uint64_t (*id)(void *user, uint32_t i);
    void *user;
    /* Optional: a thumbnail (texture id, 0 = none yet) drawn before each
     * candidate's name and before the chosen one's (materials, images). */
    uint64_t (*thumb)(void *user, uint32_t i);
} KuiPickSource;
/* Asset field: shows the referenced asset's name; the drop-down lists the
 * source's assets with a search box. 0 = none. */
bool kui_prop_asset(const char *label, uint64_t *guid, const KuiPickSource *src);
/* Entity field (entity handle). With src NULL, the editor's current zone's
 * named entities are offered. */
bool kui_prop_entity(const char *label, uint64_t *entity, const KuiPickSource *src);

/* ---- component headers ---- */
typedef enum KuiHeaderAction {
    KUI_HEADER_NONE,
    KUI_HEADER_REMOVE,
    KUI_HEADER_RESET,
} KuiHeaderAction;
/* Collapsible header (open by default). *action receives a context-menu
 * choice (may be NULL to offer none). Returns true while open. */
bool kui_component_header(const char *name, const char *icon, KuiHeaderAction *action);
bool kui_tree_node(const char *label, bool leaf, bool selected, bool *clicked);
void kui_tree_pop(void);

/* ---- edit gestures (for the last widget) ---- */
bool kui_edit_started(void);   /* activated this frame */
bool kui_edit_finished(void);  /* deactivated after changing its value */
bool kui_item_hovered(void);
bool kui_item_clicked(void);
bool kui_item_double_clicked(void);

KLY_EXTERN_C_END

#endif
