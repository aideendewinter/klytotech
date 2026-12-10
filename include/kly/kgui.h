/* Klytotech — kgui, the retained-mode game UI framework (kly_gui_*).
 *
 * kgui is for players, not developers (Dear ImGui stays in the editor). A UI
 * is a retained tree of nodes stored in the ECS: every node is an entity with
 * a KlyGuiNode component, a (ChildOf, parent) pair and per-kind components
 * (KlyGuiText, KlyGuiSlider, ...), all reflected, so the inspector and
 * serialization work on UI like on any other entity. Sibling order is the
 * KlyGuiNode.order field. The context keeps a dense runtime mirror of the
 * tree (computed styles, layout caches, interaction state) that it rebuilds
 * from the ECS with kly_gui_sync_from_ecs.
 *
 * Frame flow (main thread, never while the ECS is deferred):
 *
 *   kly_gui_input(ctx, &ev) ...        feed platform events
 *   kly_gui_update(ctx, dt)            bindings -> styles -> layout -> tweens
 *   while (kly_gui_poll(ctx, &e)) ...  clicks, value changes, focus
 *   kly_gui_draw(ctx)                  backend-neutral batched draw list
 *
 * Trees come from `.kui` files (KDL, see kly_gui_load_kui) or from the
 * immediate-style builder (kly_gui_b_*). The .kui loader is written on top
 * of the builder, so both produce identical trees.
 *
 * Key rules
 * - Layout is a flexbox subset plus absolute anchoring and safe-area insets.
 *   It reruns only for dirty subtrees: a clean node given the same
 *   constraints as last time is not visited again. Setters mark dirtiness;
 *   code that edits kgui components directly must call kly_gui_mark_dirty.
 * - Styles cascade: defaults, then .kstyle rules by (specificity, sheet
 *   order, rule order), then the node's inline style. Inherited properties
 *   (color, accent, font, font-size, line-height, text-align, text-wrap)
 *   come from the parent's computed style.
 * - Transitions and other UI animation are presentation only; they advance
 *   only with the dt passed to kly_gui_update, so equal dt sequences give
 *   equal results.
 * - Data bindings are polled in creation order and touch the tree only when
 *   the bound value changed.
 * - One KlyGuiCtx per KlyEcs (the context observes KlyGuiNode removal).
 *
 * Coordinates are in pixels of the target surface, origin top-left, y down.
 * Colours are 0xRRGGBBAA. */
#ifndef KLY_KGUI_H
#define KLY_KGUI_H

#include "base.h"
#include "ecs.h"
#include "kdl.h"
#include "math.h"
#include "mem.h"

KLY_EXTERN_C_BEGIN

typedef struct KlyGuiCtx KlyGuiCtx;

/* ---- node kinds and flags ------------------------------------------------ */

typedef enum KlyGuiKind {
    KLY_GUI_BOX,
    KLY_GUI_TEXT,
    KLY_GUI_IMAGE,
    KLY_GUI_BUTTON,
    KLY_GUI_SLIDER,
    KLY_GUI_LIST,    /* box whose children are selectable items */
    KLY_GUI_SCROLL,  /* box that scrolls its content (overflow: scroll) */
    KLY_GUI_EDIT,    /* single-line text field (keyboard and IME input) */
    KLY_GUI_CUSTOM,  /* measured and drawn by a registered KlyGuiCustomType */
    KLY_GUI_KIND_COUNT,
} KlyGuiKind;

const char *kly_gui_kind_name(KlyGuiKind kind);
bool kly_gui_kind_from_name(const char *name, KlyGuiKind *out);

typedef enum KlyGuiNodeFlags {
    KLY_GUI_HIDDEN = 1 << 0,     /* not laid out, drawn or hit */
    KLY_GUI_DISABLED = 1 << 1,   /* :disabled, ignores input, skipped by focus */
    KLY_GUI_FOCUSABLE = 1 << 2,  /* buttons, sliders, edits and lists are by default */
    KLY_GUI_NO_HIT = 1 << 3,     /* transparent to the pointer */
    KLY_GUI_CHECKED = 1 << 4,    /* :checked (toggles) */
    KLY_GUI_SELECTED = 1 << 5,   /* :selected (list items) */
    KLY_GUI_TOGGLE = 1 << 6,     /* a click flips CHECKED */
    /* Takes the mouse wheel (KLY_GUI_EV_WHEEL) while hovered (it or a
     * descendant) or focused, before scroll views do: zoomable previews,
     * maps, custom nodes. */
    KLY_GUI_WHEEL = 1 << 7,
} KlyGuiNodeFlags;

/* Pseudo-class states matched by selectors. */
typedef enum KlyGuiState {
    KLY_GUI_STATE_HOVER = 1 << 0,
    KLY_GUI_STATE_FOCUS = 1 << 1,
    KLY_GUI_STATE_PRESSED = 1 << 2,
    KLY_GUI_STATE_DISABLED = 1 << 3,
    KLY_GUI_STATE_CHECKED = 1 << 4,
    KLY_GUI_STATE_SELECTED = 1 << 5,
} KlyGuiState;

/* ---- style properties ------------------------------------------------------ */

typedef enum KlyGuiUnit { KLY_GUI_AUTO, KLY_GUI_PX, KLY_GUI_PCT } KlyGuiUnit;
/* A length: auto, pixels, or percent of the parent's inner size. */
typedef struct KlyGuiLen {
    float value;
    uint8_t unit; /* KlyGuiUnit */
} KlyGuiLen;
static inline KlyGuiLen kly_gui_px(float v) { KlyGuiLen l = { v, KLY_GUI_PX }; return l; }
static inline KlyGuiLen kly_gui_pct(float v) { KlyGuiLen l = { v, KLY_GUI_PCT }; return l; }
static inline KlyGuiLen kly_gui_auto(void) { KlyGuiLen l = { 0, KLY_GUI_AUTO }; return l; }

typedef enum KlyGuiDirection { KLY_GUI_COLUMN, KLY_GUI_ROW, KLY_GUI_COLUMN_REVERSE, KLY_GUI_ROW_REVERSE } KlyGuiDirection;
typedef enum KlyGuiWrap { KLY_GUI_NOWRAP, KLY_GUI_WRAP } KlyGuiWrap;
typedef enum KlyGuiJustify {
    KLY_GUI_JUSTIFY_START, KLY_GUI_JUSTIFY_END, KLY_GUI_JUSTIFY_CENTER,
    KLY_GUI_JUSTIFY_SPACE_BETWEEN, KLY_GUI_JUSTIFY_SPACE_AROUND, KLY_GUI_JUSTIFY_SPACE_EVENLY,
} KlyGuiJustify;
/* align-items / align-self. AUTO is only meaningful for align-self. */
typedef enum KlyGuiAlign {
    KLY_GUI_ALIGN_AUTO, KLY_GUI_ALIGN_START, KLY_GUI_ALIGN_END, KLY_GUI_ALIGN_CENTER, KLY_GUI_ALIGN_STRETCH,
} KlyGuiAlign;
typedef enum KlyGuiPosition { KLY_GUI_RELATIVE, KLY_GUI_ABSOLUTE } KlyGuiPosition;
typedef enum KlyGuiOverflow { KLY_GUI_VISIBLE, KLY_GUI_CLIP, KLY_GUI_SCROLL_Y, KLY_GUI_SCROLL_X } KlyGuiOverflow;
/* START/END follow the text direction (RTL flips them); LEFT/RIGHT don't. */
typedef enum KlyGuiTextAlign {
    KLY_GUI_TEXT_START, KLY_GUI_TEXT_CENTER, KLY_GUI_TEXT_END, KLY_GUI_TEXT_LEFT, KLY_GUI_TEXT_RIGHT,
} KlyGuiTextAlign;
typedef enum KlyGuiEasing { KLY_GUI_EASE_LINEAR, KLY_GUI_EASE_IN, KLY_GUI_EASE_OUT, KLY_GUI_EASE_IN_OUT } KlyGuiEasing;

/* Every style property, once: X(ENUM, field, "kdl-name", KIND, inherited).
 * KIND is one of ENUM_<Type>, FLOAT, LEN, COLOR, BOOL, FONT, MASK. FONT is a
 * 32-bit hash of the font name (0 = default font); MASK is a bit set of
 * properties (transition: which properties tween). The same table drives
 * the KlyGuiStyle struct, its reflection, .kstyle/.kui parsing and setters. */
#define KLY_GUI_PROPS(X)                                                             \
    X(DIRECTION, direction, "direction", ENUM_KlyGuiDirection, 0)                    \
    X(WRAP, wrap, "wrap", ENUM_KlyGuiWrap, 0)                                        \
    X(JUSTIFY, justify, "justify", ENUM_KlyGuiJustify, 0)                            \
    X(ALIGN_ITEMS, align_items, "align-items", ENUM_KlyGuiAlign, 0)                  \
    X(ALIGN_SELF, align_self, "align-self", ENUM_KlyGuiAlign, 0)                     \
    X(GROW, grow, "grow", FLOAT, 0)                                                  \
    X(SHRINK, shrink, "shrink", FLOAT, 0)                                            \
    X(BASIS, basis, "basis", LEN, 0)                                                 \
    X(WIDTH, width, "width", LEN, 0)                                                 \
    X(HEIGHT, height, "height", LEN, 0)                                              \
    X(MIN_WIDTH, min_width, "min-width", LEN, 0)                                     \
    X(MIN_HEIGHT, min_height, "min-height", LEN, 0)                                  \
    X(MAX_WIDTH, max_width, "max-width", LEN, 0)                                     \
    X(MAX_HEIGHT, max_height, "max-height", LEN, 0)                                  \
    X(PADDING_LEFT, padding_left, "padding-left", FLOAT, 0)                          \
    X(PADDING_TOP, padding_top, "padding-top", FLOAT, 0)                             \
    X(PADDING_RIGHT, padding_right, "padding-right", FLOAT, 0)                       \
    X(PADDING_BOTTOM, padding_bottom, "padding-bottom", FLOAT, 0)                    \
    X(MARGIN_LEFT, margin_left, "margin-left", FLOAT, 0)                             \
    X(MARGIN_TOP, margin_top, "margin-top", FLOAT, 0)                                \
    X(MARGIN_RIGHT, margin_right, "margin-right", FLOAT, 0)                          \
    X(MARGIN_BOTTOM, margin_bottom, "margin-bottom", FLOAT, 0)                       \
    X(GAP, gap, "gap", FLOAT, 0)                                                     \
    X(POSITION, position, "position", ENUM_KlyGuiPosition, 0)                        \
    X(LEFT, left, "left", LEN, 0)                                                    \
    X(TOP, top, "top", LEN, 0)                                                       \
    X(RIGHT, right, "right", LEN, 0)                                                 \
    X(BOTTOM, bottom, "bottom", LEN, 0)                                              \
    X(ANCHOR_X, anchor_x, "anchor-x", FLOAT, 0)                                      \
    X(ANCHOR_Y, anchor_y, "anchor-y", FLOAT, 0)                                      \
    X(SAFE_AREA, safe_area, "safe-area", BOOL, 0)                                    \
    X(OVERFLOW, overflow, "overflow", ENUM_KlyGuiOverflow, 0)                        \
    X(BACKGROUND, background, "background", COLOR, 0)                                \
    X(BORDER_COLOR, border_color, "border-color", COLOR, 0)                          \
    X(BORDER_WIDTH, border_width, "border-width", FLOAT, 0)                          \
    X(RADIUS, radius, "radius", FLOAT, 0)                                            \
    X(COLOR, color, "color", COLOR, 1)                                               \
    X(ACCENT, accent, "accent", COLOR, 1)                                            \
    X(TINT, tint, "tint", COLOR, 0)                                                  \
    X(OPACITY, opacity, "opacity", FLOAT, 0)                                         \
    X(FONT, font, "font", FONT, 1)                                                   \
    X(FONT_SIZE, font_size, "font-size", FLOAT, 1)                                   \
    X(LINE_HEIGHT, line_height, "line-height", FLOAT, 1)                             \
    X(TEXT_ALIGN, text_align, "text-align", ENUM_KlyGuiTextAlign, 1)                 \
    X(TEXT_WRAP, text_wrap, "text-wrap", BOOL, 1)                                    \
    X(TRANSITION, transition, "transition", MASK, 0)                                 \
    X(TRANSITION_DURATION, transition_duration, "transition-duration", FLOAT, 0)     \
    X(TRANSITION_EASING, transition_easing, "transition-easing", ENUM_KlyGuiEasing, 0)

typedef enum KlyGuiProp {
#define KLY_GUI_PROP_ENUM_(E, f, n, k, i) KLY_GUI_P_##E,
    KLY_GUI_PROPS(KLY_GUI_PROP_ENUM_)
#undef KLY_GUI_PROP_ENUM_
    KLY_GUI_PROP_COUNT,
} KlyGuiProp;

#define KLY_GUI_CTYPE_FLOAT float
#define KLY_GUI_CTYPE_LEN KlyGuiLen
#define KLY_GUI_CTYPE_COLOR uint32_t
#define KLY_GUI_CTYPE_BOOL bool
#define KLY_GUI_CTYPE_FONT uint32_t
#define KLY_GUI_CTYPE_MASK uint64_t
#define KLY_GUI_CTYPE_ENUM_KlyGuiDirection uint8_t
#define KLY_GUI_CTYPE_ENUM_KlyGuiWrap uint8_t
#define KLY_GUI_CTYPE_ENUM_KlyGuiJustify uint8_t
#define KLY_GUI_CTYPE_ENUM_KlyGuiAlign uint8_t
#define KLY_GUI_CTYPE_ENUM_KlyGuiPosition uint8_t
#define KLY_GUI_CTYPE_ENUM_KlyGuiOverflow uint8_t
#define KLY_GUI_CTYPE_ENUM_KlyGuiTextAlign uint8_t
#define KLY_GUI_CTYPE_ENUM_KlyGuiEasing uint8_t

/* A set of style properties. `set` has bit (1 << KLY_GUI_P_x) for every
 * property this style specifies; computed styles have every bit set. Used
 * as the inline-style component and inside style-sheet rules. */
typedef struct KlyGuiStyle {
    uint64_t set;
#define KLY_GUI_PROP_FIELD_(E, f, n, k, i) KLY_CONCAT(KLY_GUI_CTYPE_, k) f;
    KLY_GUI_PROPS(KLY_GUI_PROP_FIELD_)
#undef KLY_GUI_PROP_FIELD_
} KlyGuiStyle;

#define KLY_GUI_BIT(p) (1ull << (p))

/* Defaults every computed style starts from. */
const KlyGuiStyle *kly_gui_style_defaults(void);
const char *kly_gui_prop_name(KlyGuiProp p);
bool kly_gui_prop_from_name(const char *name, KlyGuiProp *out);
/* The values an enum property takes, by name ("row", "space-between"), in
 * their order: writes up to cap names and returns how many there are (0 for
 * a property that isn't an enum). The editor lists them in a combo. */
uint32_t kly_gui_prop_values(KlyGuiProp p, const char **names, uint32_t cap);
/* Parses one property (or a shorthand: padding, margin, inset) from KDL
 * values into `style`, setting its bits. Several values are accepted where
 * meaningful (padding 4 8). Strings with spaces are split ("4 8"). */
bool kly_gui_style_parse(KlyGuiStyle *style, const char *name, const KlyKdlValue *values,
                         uint32_t count, char *err, size_t err_cap);
/* Copies every property set in src over dst. */
void kly_gui_style_apply(KlyGuiStyle *dst, const KlyGuiStyle *src);

/* ---- components (reflected, registered by kly_gui_create) ----------------- */

typedef struct KlyGuiNode {
    uint8_t kind;      /* KlyGuiKind */
    uint32_t flags;    /* KlyGuiNodeFlags */
    uint32_t order;    /* index among siblings (maintained by kgui) */
    KlyString id;      /* "#id" in selectors; unique within a loaded layout */
    KlyString classes; /* space-separated ".class" names */
} KlyGuiNode;
typedef struct KlyGuiText {
    KlyString text;    /* shown when loc is empty */
    KlyString loc;     /* string-table key */
    bool rtl;          /* right-to-left paragraph */
} KlyGuiText;
typedef struct KlyGuiImage {
    uint32_t texture;  /* renderer texture id */
    float u0, v0, u1, v1;
    float natural_w, natural_h; /* used when width/height are auto */
} KlyGuiImage;
typedef struct KlyGuiSlider {
    float min, max, value, step; /* step 0 = continuous */
} KlyGuiSlider;
typedef struct KlyGuiScroll {
    float x, y;        /* scroll offset, clamped to the content */
} KlyGuiScroll;
typedef struct KlyGuiList {
    int32_t selected;  /* child index, -1 = none */
} KlyGuiList;
typedef struct KlyGuiEdit {
    KlyString text;
    uint32_t cursor;   /* byte offset */
    uint32_t max_len;  /* bytes, 0 = unlimited */
    bool rtl;
} KlyGuiEdit;
typedef struct KlyGuiCustom {
    KlyString type;    /* registered with kly_gui_register_custom */
} KlyGuiCustom;
/* Action name sent with CLICK events ("on-click" in .kui). */
typedef struct KlyGuiAction {
    KlyString action;
} KlyGuiAction;
/* Explicit focus navigation; null entries fall back to spatial search. */
typedef struct KlyGuiNav {
    KlyEntity up, down, left, right;
} KlyGuiNav;
/* A root that renders into an offscreen surface placed in the world. The
 * panel's pixel (0,0) is at origin, (width,0) at origin+axis_x and (0,height)
 * at origin+axis_y. */
typedef struct KlyGuiPanel {
    uint32_t surface;  /* draw-list surface id (0 is the screen) */
    float width, height;
    KlyVec3 origin, axis_x, axis_y;
} KlyGuiPanel;
/* Marks a control generated from a setting description. */
typedef struct KlyGuiSetting {
    KlyString key;
    double value;
} KlyGuiSetting;

extern KlyTypeId KlyGuiNode__kly_type, KlyGuiStyle__kly_type, KlyGuiText__kly_type,
    KlyGuiImage__kly_type, KlyGuiSlider__kly_type, KlyGuiScroll__kly_type, KlyGuiList__kly_type,
    KlyGuiEdit__kly_type, KlyGuiCustom__kly_type, KlyGuiAction__kly_type, KlyGuiNav__kly_type,
    KlyGuiPanel__kly_type, KlyGuiSetting__kly_type;

/* ---- text backend ------------------------------------------------------------
 * The FreeType + HarfBuzz backend (MSDF atlases, fallback chains, bidi) is
 * kly/text.h; any other backend plugs in the same way. Without one, kgui uses a built-in
 * fixed-metrics font: every codepoint advances 0.5 * size, ascent 0.8 * size,
 * descent 0.2 * size, glyphs from a 16x16 grid in texture
 * KLY_GUI_BUILTIN_ATLAS. */

#define KLY_GUI_BUILTIN_ATLAS 0xF0A7u

typedef struct KlyGuiFontMetrics {
    float ascent, descent, line_gap; /* descent positive, below the baseline */
} KlyGuiFontMetrics;

typedef struct KlyGuiGlyph {
    uint32_t glyph;    /* backend glyph id */
    uint32_t cluster;  /* byte offset of the source text it came from */
    float advance;
    float x_offset, y_offset; /* y down */
    uint8_t level;     /* bidi embedding level (UAX #9): odd = right-to-left */
} KlyGuiGlyph;

typedef struct KlyGuiGlyphImage {
    uint32_t texture;  /* atlas texture id */
    float u0, v0, u1, v1;
    float x, y, w, h;  /* quad relative to the pen position on the baseline */
} KlyGuiGlyphImage;

typedef struct KlyGuiFontBackend {
    void *user;
    /* Font by name (NULL/"" = default). Returns a backend font id. */
    uint32_t (*find)(void *user, const char *name);
    void (*metrics)(void *user, uint32_t font, float size, KlyGuiFontMetrics *out);
    /* Shapes UTF-8 text into at most cap glyphs in logical order, returning
     * the count needed (call again with a bigger buffer if it exceeds cap).
     * rtl is the paragraph direction. Each glyph carries its bidi level;
     * kgui breaks lines in logical order, then shows each line in visual
     * order (UAX #9 rule L2: trailing spaces take the paragraph level, runs
     * are reversed from the highest level down). The glyphs of a
     * right-to-left run are listed in logical order, i.e. reversed from
     * the visual order a shaper produces. A backend without bidi sets
     * every level to rtl ? 1 : 0. */
    uint32_t (*shape)(void *user, uint32_t font, float size, KlyStr text, bool rtl,
                      KlyGuiGlyph *out, uint32_t cap);
    /* Rasterised glyph in the atlas. False for glyphs with no image (space). */
    bool (*glyph)(void *user, uint32_t font, float size, uint32_t glyph, KlyGuiGlyphImage *out);
} KlyGuiFontBackend;

const KlyGuiFontBackend *kly_gui_builtin_font(void);

/* ---- context ------------------------------------------------------------------ */

typedef struct KlyGuiDesc {
    KlyEcs *ecs;
    const KlyGuiFontBackend *fonts; /* NULL = built-in fixed-metrics font */
    /* The ECS data bindings read (entity names, components, fields); NULL =
     * ecs. A game keeps its UI nodes in an ECS of their own, so they never
     * touch simulation state, and binds to the simulation's. */
    KlyEcs *data_ecs;
} KlyGuiDesc;

typedef struct KlyGuiInsets {
    float left, top, right, bottom;
} KlyGuiInsets;

typedef struct KlyGuiRect {
    float x, y, w, h;
} KlyGuiRect;

KlyGuiCtx *kly_gui_create(const KlyGuiDesc *desc);
/* Leaves the node entities in the ECS (they are ordinary entities). */
void kly_gui_destroy(KlyGuiCtx *ctx);
KlyEcs *kly_gui_ecs(KlyGuiCtx *ctx);
/* Screen size and safe-area insets (notches, TV overscan). Roots fill the
 * viewport; nodes with safe-area=#true keep their content inside the insets. */
void kly_gui_set_viewport(KlyGuiCtx *ctx, float width, float height, KlyGuiInsets safe_area);
/* Bindings, styles, layout, transitions. dt is presentation time in seconds. */
void kly_gui_update(KlyGuiCtx *ctx, float dt);
/* Rebuilds the runtime mirror from KlyGuiNode/ChildOf/order (after loading
 * UI entities from a zone or save, or after a hot reload). */
void kly_gui_sync_from_ecs(KlyGuiCtx *ctx);

typedef struct KlyGuiStats {
    uint32_t nodes;
    uint32_t layout_computed; /* node measures/layouts computed (cache misses) in the last update */
    uint32_t layout_cached;   /* layout requests answered from a node's cache */
    uint32_t styles_computed;
    uint32_t bindings_applied;
    uint32_t text_shaped;
} KlyGuiStats;
KlyGuiStats kly_gui_stats(const KlyGuiCtx *ctx);

/* ---- tree ---------------------------------------------------------------------- */

/* Creates a node as the last child of parent (KLY_ENTITY_NULL = new root). */
KlyEntity kly_gui_node_new(KlyGuiCtx *ctx, KlyGuiKind kind, KlyEntity parent);
/* Destroys the node and its subtree. */
void kly_gui_node_destroy(KlyGuiCtx *ctx, KlyEntity node);
/* Moves node under parent at index (UINT32_MAX = last). Rejects cycles. */
bool kly_gui_node_insert(KlyGuiCtx *ctx, KlyEntity parent, KlyEntity node, uint32_t index);
bool kly_gui_is_node(const KlyGuiCtx *ctx, KlyEntity e);
KlyGuiKind kly_gui_node_kind(const KlyGuiCtx *ctx, KlyEntity node);
KlyEntity kly_gui_parent(const KlyGuiCtx *ctx, KlyEntity node);
uint32_t kly_gui_child_count(const KlyGuiCtx *ctx, KlyEntity node);
KlyEntity kly_gui_child(const KlyGuiCtx *ctx, KlyEntity node, uint32_t index);
/* Roots in creation order. */
uint32_t kly_gui_root_count(const KlyGuiCtx *ctx);
KlyEntity kly_gui_root(const KlyGuiCtx *ctx, uint32_t index);

void kly_gui_set_id(KlyGuiCtx *ctx, KlyEntity node, const char *id);
const char *kly_gui_id(const KlyGuiCtx *ctx, KlyEntity node);
/* Depth-first search of root's subtree (root included) for an id. */
KlyEntity kly_gui_find(const KlyGuiCtx *ctx, KlyEntity root, const char *id);
void kly_gui_add_class(KlyGuiCtx *ctx, KlyEntity node, const char *cls);
void kly_gui_remove_class(KlyGuiCtx *ctx, KlyEntity node, const char *cls);
bool kly_gui_has_class(const KlyGuiCtx *ctx, KlyEntity node, const char *cls);
void kly_gui_set_flags(KlyGuiCtx *ctx, KlyEntity node, uint32_t flags, bool on);
uint32_t kly_gui_flags(const KlyGuiCtx *ctx, KlyEntity node);
uint32_t kly_gui_state(const KlyGuiCtx *ctx, KlyEntity node); /* KlyGuiState */

void kly_gui_set_text(KlyGuiCtx *ctx, KlyEntity node, const char *text); /* text and edit */
const char *kly_gui_text(const KlyGuiCtx *ctx, KlyEntity node);  /* as displayed */
void kly_gui_set_loc(KlyGuiCtx *ctx, KlyEntity node, const char *key);
void kly_gui_set_rtl(KlyGuiCtx *ctx, KlyEntity node, bool rtl);
void kly_gui_set_image(KlyGuiCtx *ctx, KlyEntity node, uint32_t texture, float natural_w, float natural_h);
void kly_gui_set_slider(KlyGuiCtx *ctx, KlyEntity node, float min, float max, float step);
void kly_gui_set_value(KlyGuiCtx *ctx, KlyEntity node, float value); /* slider (clamped, stepped) */
float kly_gui_value(const KlyGuiCtx *ctx, KlyEntity node);
void kly_gui_set_scroll(KlyGuiCtx *ctx, KlyEntity node, float x, float y);
KlyVec2 kly_gui_scroll(const KlyGuiCtx *ctx, KlyEntity node);
void kly_gui_list_select(KlyGuiCtx *ctx, KlyEntity list, int32_t index);
int32_t kly_gui_list_selected(const KlyGuiCtx *ctx, KlyEntity list);
void kly_gui_set_action(KlyGuiCtx *ctx, KlyEntity node, const char *action);
void kly_gui_set_nav(KlyGuiCtx *ctx, KlyEntity node, KlyEntity up, KlyEntity down, KlyEntity left,
                     KlyEntity right);

/* Inline style. Setting a property only dirties layout if it affects layout. */
bool kly_gui_set_prop(KlyGuiCtx *ctx, KlyEntity node, const char *name, const char *value);
void kly_gui_set_float(KlyGuiCtx *ctx, KlyEntity node, KlyGuiProp p, float v);
void kly_gui_set_len(KlyGuiCtx *ctx, KlyEntity node, KlyGuiProp p, KlyGuiLen v);
void kly_gui_set_enum(KlyGuiCtx *ctx, KlyEntity node, KlyGuiProp p, int v);
void kly_gui_set_color(KlyGuiCtx *ctx, KlyEntity node, KlyGuiProp p, uint32_t rgba);
void kly_gui_unset(KlyGuiCtx *ctx, KlyEntity node, KlyGuiProp p);
/* Computed (target) style, valid after kly_gui_update. */
const KlyGuiStyle *kly_gui_computed(const KlyGuiCtx *ctx, KlyEntity node);
/* Displayed value of a colour property, including running transitions. */
uint32_t kly_gui_displayed_color(const KlyGuiCtx *ctx, KlyEntity node, KlyGuiProp p);
float kly_gui_displayed_opacity(const KlyGuiCtx *ctx, KlyEntity node);

/* Layout results, valid after kly_gui_update: absolute rect on the node's
 * surface (border box), and the rect relative to the parent's border box. */
KlyGuiRect kly_gui_rect(const KlyGuiCtx *ctx, KlyEntity node);
KlyGuiRect kly_gui_local_rect(const KlyGuiCtx *ctx, KlyEntity node);
/* Marks a node's style and layout dirty (after editing its components directly). */
void kly_gui_mark_dirty(KlyGuiCtx *ctx, KlyEntity node);

/* Structural hash of a subtree: kinds, order and every kgui component value.
 * Equal for equal trees regardless of how they were built. */
uint64_t kly_gui_tree_hash(KlyGuiCtx *ctx, KlyEntity root);
/* Hash of every node's absolute rect in root's subtree (layout determinism). */
uint64_t kly_gui_layout_hash(const KlyGuiCtx *ctx, KlyEntity root);

/* ---- custom nodes --------------------------------------------------------------- */

typedef struct KlyGuiDrawList KlyGuiDrawList;
typedef struct KlyGuiCustomType {
    /* Content size given the available inner size (NAN = unbounded). */
    KlyVec2 (*measure)(void *user, KlyGuiCtx *ctx, KlyEntity node, float avail_w, float avail_h);
    /* Appends quads with kly_gui_draw_quad; rect is the absolute content box. */
    void (*draw)(void *user, KlyGuiCtx *ctx, KlyEntity node, KlyGuiRect rect, KlyGuiDrawList *dl);
    void *user;
    uint32_t module;   /* owning game module (KlyModuleCtx.module_id), 0 = engine */
} KlyGuiCustomType;
/* Registers or replaces a custom type. Nodes of an unregistered type measure
 * as empty and draw nothing. */
void kly_gui_register_custom(KlyGuiCtx *ctx, const char *name, const KlyGuiCustomType *type);
/* Drops every callback a game module registered (call before unloading it). */
void kly_gui_remove_module(KlyGuiCtx *ctx, uint32_t module);

/* ---- style sheets (.kstyle) ----------------------------------------------------------
 *
 *   style "button" { background "#22303c"; padding 8 16; transition "background"; transition-duration 0.15 }
 *   style "button:hover" background="#2f4354"
 *   style ".menu button.primary:focus" { border-color "#ffd166"; border-width 2 }
 *   style "#title" font-size=32
 *
 * A selector is compound selectors separated by spaces (descendant
 * combinator). A compound is [type] then any of .class, #id and :state
 * (hover, focus, pressed, disabled, checked, selected); "*" matches any type.
 * Specificity is (ids, classes + states, types); equal specificity falls back
 * to sheet order, then rule order. Properties may be child nodes or node
 * properties. */

typedef uint32_t KlyGuiSheetId;
/* Returns 0 on parse errors (logged). Later sheets win ties. */
KlyGuiSheetId kly_gui_load_style(KlyGuiCtx *ctx, KlyStr text, const char *name);
KlyGuiSheetId kly_gui_load_style_file(KlyGuiCtx *ctx, const char *path);
/* Replaces a sheet's rules in place (hot reload), keeping its cascade position. */
bool kly_gui_reload_style(KlyGuiCtx *ctx, KlyGuiSheetId sheet, KlyStr text);
void kly_gui_unload_style(KlyGuiCtx *ctx, KlyGuiSheetId sheet);

/* ---- builder (immediate-style construction of the retained tree) ------------------------
 *
 *   KlyGuiBuilder b;
 *   kly_gui_build_begin(&b, ctx, KLY_ENTITY_NULL);
 *   kly_gui_b_open(&b, KLY_GUI_BOX, "menu");  kly_gui_b_class(&b, "menu");
 *     kly_gui_b_text(&b, "Klytotech");         kly_gui_b_id(&b, "title");
 *     kly_gui_b_button(&b, "play", "Play");    kly_gui_b_action(&b, "game.start");
 *     kly_gui_b_close(&b);
 *   kly_gui_b_close(&b);
 *   KlyEntity root = kly_gui_build_end(&b);
 *
 * Containers (box, button, list, scroll) are opened and must be closed;
 * leaves (text, image, slider, edit, custom) are not. Property calls apply
 * to the most recently created node. Nesting depth is not limited (the open
 * containers are kept in a growing stack). */

typedef struct KlyGuiPendingNav {
    KlyEntity node;
    uint8_t dir;  /* KlyGuiNavDir */
    char *id;
} KlyGuiPendingNav;

typedef struct KlyGuiBuilder {
    KlyGuiCtx *ctx;
    KlyEntity parent;              /* attach point given to build_begin */
    KlyVec(KlyEntity) stack;       /* open containers */
    uint32_t depth;                /* stack.len */
    KlyEntity last;                /* node property calls apply to */
    KlyVec(KlyEntity) tops;        /* top-level nodes created */
    bool failed;
    char error[256];
    /* Explicit navigation by id, resolved at build_end. */
    KlyVec(KlyGuiPendingNav) pending_nav;
} KlyGuiBuilder;

void kly_gui_build_begin(KlyGuiBuilder *b, KlyGuiCtx *ctx, KlyEntity parent);
/* Returns the first top-level node, or KLY_ENTITY_NULL if anything failed
 * (the partial tree is destroyed). */
KlyEntity kly_gui_build_end(KlyGuiBuilder *b);
KlyEntity kly_gui_b_open(KlyGuiBuilder *b, KlyGuiKind kind, const char *id);
void kly_gui_b_close(KlyGuiBuilder *b);
KlyEntity kly_gui_b_leaf(KlyGuiBuilder *b, KlyGuiKind kind, const char *id);
KlyEntity kly_gui_b_text(KlyGuiBuilder *b, const char *text);
/* Opens a button; a non-NULL label adds a text child. */
KlyEntity kly_gui_b_button(KlyGuiBuilder *b, const char *id, const char *label);
KlyEntity kly_gui_b_slider(KlyGuiBuilder *b, const char *id, float min, float max, float value, float step);
KlyEntity kly_gui_b_image(KlyGuiBuilder *b, uint32_t texture, float natural_w, float natural_h);
void kly_gui_b_id(KlyGuiBuilder *b, const char *id);
void kly_gui_b_class(KlyGuiBuilder *b, const char *classes);
void kly_gui_b_flags(KlyGuiBuilder *b, uint32_t flags);
void kly_gui_b_loc(KlyGuiBuilder *b, const char *key);
void kly_gui_b_action(KlyGuiBuilder *b, const char *action);
/* Style property by .kstyle name and textual value ("8", "50%", "#ff0000", "row"). */
void kly_gui_b_prop(KlyGuiBuilder *b, const char *name, const char *value);
void kly_gui_b_propf(KlyGuiBuilder *b, KlyGuiProp p, float v);
/* Explicit focus neighbour by id ("up", "down", "left", "right"). */
void kly_gui_b_nav(KlyGuiBuilder *b, const char *dir, const char *target_id);
/* Binding on the last node (see kly_gui_bind). */
void kly_gui_b_bind(KlyGuiBuilder *b, const char *prop, const char *path, const char *format);

/* ---- .kui layouts ------------------------------------------------------------------------
 *
 *   box id="menu" class="menu" direction="column" gap=8 padding="16 24" {
 *       text "Klytotech" id="title"
 *       text loc="menu.subtitle"
 *       button id="play" class="primary" on-click="game.start" nav-down="#options" { text "Play" }
 *       button "Options" id="options"          // a string argument becomes a text child
 *       slider id="volume" min=0 max=1 value=0.8 step=0.1
 *       text bind="player.Health.current" format="HP {0:.0}"
 *       scroll height=200 { list id="saves" { ... } }
 *       image texture=12 width=64 height=64
 *       custom type="minimap"
 *   }
 *
 * Node name = kind. Reserved properties: id, class, loc, on-click, disabled,
 * hidden, focusable, toggle, checked, rtl, nav-up/down/left/right ("#id"),
 * bind, bind-prop (text, value, visible, enabled, checked), format, and the
 * per-kind data (image or texture, u0..v1, natural-width, natural-height,
 * min, max, value, step, type, max-len).
 * Everything else is an inline style property. */

/* image="path" on an image node: an asset path (relative to assets/) the
 * host turns into a texture id and natural size (0 when unknown). Without
 * a resolver, or when it fails, the node keeps texture 0 (drawn empty). */
typedef bool (*KlyGuiImageFn)(void *user, const char *path, uint32_t *texture, float *natural_w, float *natural_h);
void kly_gui_set_image_resolver(KlyGuiCtx *ctx, KlyGuiImageFn fn, void *user);

/* Returns the first top-level node, KLY_ENTITY_NULL on error (logged). */
KlyEntity kly_gui_load_kui(KlyGuiCtx *ctx, KlyEntity parent, KlyStr text);
KlyEntity kly_gui_load_kui_file(KlyGuiCtx *ctx, KlyEntity parent, const char *path);

/* ---- localization ---------------------------------------------------------------------------- */

typedef enum KlyGuiPlural {
    KLY_GUI_PLURAL_ZERO, KLY_GUI_PLURAL_ONE, KLY_GUI_PLURAL_TWO,
    KLY_GUI_PLURAL_FEW, KLY_GUI_PLURAL_MANY, KLY_GUI_PLURAL_OTHER,
    KLY_GUI_PLURAL_COUNT,
} KlyGuiPlural;

/* A plural rule maps a count to a category (CLDR style). */
typedef KlyGuiPlural (*KlyGuiPluralRule)(double n);
KlyGuiPlural kly_gui_plural_en(double n); /* one: 1; other */
KlyGuiPlural kly_gui_plural_fr(double n); /* one: 0 <= n < 2; other */
KlyGuiPlural kly_gui_plural_ru(double n); /* one, few, many by last digits; other: fractions */
KlyGuiPlural kly_gui_plural_ja(double n); /* other */
/* Rule by language code ("en", "fr", "ru", "ja", ...); English for unknown codes. */
KlyGuiPluralRule kly_gui_plural_rule(const char *lang);
const char *kly_gui_plural_name(KlyGuiPlural p);

typedef struct KlyGuiStrings KlyGuiStrings;

KlyGuiStrings *kly_gui_strings_create(const char *lang, KlyGuiPluralRule rule);
void kly_gui_strings_destroy(KlyGuiStrings *s);
/* KDL:   strings lang="en" {
 *            "menu.play" "Play"
 *            "items.count" one="{0} item" other="{0} items"
 *        }
 * Adds to (or overrides entries in) the table; the lang property, if any,
 * also selects the plural rule. */
bool kly_gui_strings_load(KlyGuiStrings *s, KlyStr text);
void kly_gui_strings_set(KlyGuiStrings *s, const char *key, KlyGuiPlural form, const char *text);
/* The exact form, falling back to OTHER; NULL if the key is missing. */
const char *kly_gui_strings_get(const KlyGuiStrings *s, const char *key, KlyGuiPlural form);
const char *kly_gui_strings_lang(const KlyGuiStrings *s);

typedef struct KlyGuiArg {
    bool is_str;
    double num;
    const char *str;
} KlyGuiArg;
static inline KlyGuiArg kly_gui_arg_num(double v) { KlyGuiArg a = { false, v, NULL }; return a; }
static inline KlyGuiArg kly_gui_arg_str(const char *s) { KlyGuiArg a = { true, 0, s }; return a; }

/* Substitutes {N} (and {N:.P} for P decimals) with args; {{ and }} escape
 * braces. Numbers print without trailing zeros unless a precision is given. */
void kly_gui_format(KlyStrBuf *out, const char *fmt, const KlyGuiArg *args, uint32_t count);
/* Looks up key, picks the plural form for `count` (the first numeric arg if
 * any, else OTHER) and formats it. Missing keys format as the key itself. */
void kly_gui_tr(const KlyGuiStrings *s, KlyStrBuf *out, const char *key, const KlyGuiArg *args,
                uint32_t count);
/* The context does not own the table. Switching tables re-resolves every
 * localized node. */
void kly_gui_set_strings(KlyGuiCtx *ctx, const KlyGuiStrings *strings);

/* ---- data binding ------------------------------------------------------------------------------
 * A path is "<entity name>.<Component>.<field>[.<field>...]"; nested struct
 * fields and the x/y/z/w lanes of vector types are allowed. Format is a
 * kly_gui_format string with the value as {0} ("HP {0:.0}"), or "@key" to use
 * a localized string (the value is also the plural count). */

typedef enum KlyGuiBindProp {
    KLY_GUI_BIND_TEXT,
    KLY_GUI_BIND_VALUE,   /* slider value */
    KLY_GUI_BIND_VISIBLE, /* nonzero = visible */
    KLY_GUI_BIND_ENABLED,
    KLY_GUI_BIND_CHECKED,
} KlyGuiBindProp;

typedef uint32_t KlyGuiBindId;
KlyGuiBindId kly_gui_bind(KlyGuiCtx *ctx, KlyEntity node, KlyGuiBindProp prop, const char *path,
                          const char *format);
void kly_gui_unbind(KlyGuiCtx *ctx, KlyGuiBindId id);
bool kly_gui_bind_prop_from_name(const char *name, KlyGuiBindProp *out);
/* True once the binding's path resolved to a live field. */
bool kly_gui_bind_resolved(const KlyGuiCtx *ctx, KlyGuiBindId id);

/* ---- input --------------------------------------------------------------------------------------- */

typedef enum KlyGuiInputType {
    KLY_GUI_IN_POINTER_MOVE,
    KLY_GUI_IN_POINTER_DOWN,
    KLY_GUI_IN_POINTER_UP,
    KLY_GUI_IN_POINTER_LEAVE, /* the pointer left the surface / touch cancelled */
    KLY_GUI_IN_WHEEL,
    KLY_GUI_IN_KEY_DOWN,
    KLY_GUI_IN_KEY_UP,
    KLY_GUI_IN_TEXT,          /* committed text (UTF-8), from the platform or IME */
    KLY_GUI_IN_COMPOSITION,   /* IME pre-edit text, cursor and selection */
    KLY_GUI_IN_GAMEPAD,       /* button press */
} KlyGuiInputType;

typedef enum KlyGuiKey {
    KLY_GUI_KEY_NONE, KLY_GUI_KEY_TAB, KLY_GUI_KEY_ENTER, KLY_GUI_KEY_ESCAPE, KLY_GUI_KEY_SPACE,
    KLY_GUI_KEY_LEFT, KLY_GUI_KEY_RIGHT, KLY_GUI_KEY_UP, KLY_GUI_KEY_DOWN,
    KLY_GUI_KEY_BACKSPACE, KLY_GUI_KEY_DELETE, KLY_GUI_KEY_HOME, KLY_GUI_KEY_END,
} KlyGuiKey;
#define KLY_GUI_MOD_SHIFT 1u

typedef enum KlyGuiPad {
    KLY_GUI_PAD_UP, KLY_GUI_PAD_DOWN, KLY_GUI_PAD_LEFT, KLY_GUI_PAD_RIGHT,
    KLY_GUI_PAD_ACCEPT, KLY_GUI_PAD_BACK,
} KlyGuiPad;

typedef struct KlyGuiInput {
    KlyGuiInputType type;
    uint32_t surface;    /* pointer events: target surface (0 = screen) */
    uint32_t pointer;    /* 0 = mouse, touches use their own ids */
    float x, y;          /* pointer position, surface pixels */
    float wheel_x, wheel_y;
    uint32_t button;     /* mouse button (0 = primary) or KlyGuiPad */
    uint32_t key;        /* KlyGuiKey */
    uint32_t mods;
    const char *text;    /* TEXT / COMPOSITION */
    int32_t cursor, selection; /* COMPOSITION: byte cursor and selection length */
} KlyGuiInput;

void kly_gui_input(KlyGuiCtx *ctx, const KlyGuiInput *in);

typedef enum KlyGuiEventType {
    KLY_GUI_EV_CLICK,        /* activated by pointer, Enter/Space or gamepad accept */
    KLY_GUI_EV_CHANGED,      /* slider value, toggle, list selection */
    KLY_GUI_EV_FOCUS,
    KLY_GUI_EV_BLUR,
    KLY_GUI_EV_SUBMIT,       /* Enter in an edit */
    KLY_GUI_EV_CANCEL,       /* Escape / gamepad back */
    KLY_GUI_EV_DRAG_START,
    KLY_GUI_EV_DRAG,
    KLY_GUI_EV_DRAG_END,
    KLY_GUI_EV_TEXT_CHANGED, /* edit content */
    KLY_GUI_EV_SETTING,      /* a generated options control changed: key + value */
    KLY_GUI_EV_WHEEL,        /* a KLY_GUI_WHEEL node: dx, dy = wheel steps (+y away from the user) */
} KlyGuiEventType;

typedef struct KlyGuiEvent {
    KlyGuiEventType type;
    KlyEntity node;
    const char *action;      /* on-click action or setting key (owned by the context), else NULL */
    double value;
    float x, y, dx, dy;      /* pointer position and drag delta */
} KlyGuiEvent;

bool kly_gui_poll(KlyGuiCtx *ctx, KlyGuiEvent *out);
KlyEntity kly_gui_hit_test(KlyGuiCtx *ctx, uint32_t surface, float x, float y);
KlyEntity kly_gui_hovered(const KlyGuiCtx *ctx);
KlyEntity kly_gui_focused(const KlyGuiCtx *ctx);
void kly_gui_focus(KlyGuiCtx *ctx, KlyEntity node);

typedef enum KlyGuiNavDir { KLY_GUI_NAV_UP, KLY_GUI_NAV_DOWN, KLY_GUI_NAV_LEFT, KLY_GUI_NAV_RIGHT } KlyGuiNavDir;
/* The node focus moves to from `from` in direction dir: the explicit
 * KlyGuiNav entry if set, else the best spatial candidate on the same
 * surface. Candidates are focusable, visible, enabled nodes whose centre lies
 * strictly ahead along dir. Score = gap along dir between the facing edges
 * (0 if they overlap) + 2 * gap across dir between the rects' extents (0 if
 * they overlap) + 0.001 * |centre offset across dir|; lowest wins, ties go
 * to tree order. */
KlyEntity kly_gui_nav_target(KlyGuiCtx *ctx, KlyEntity from, KlyGuiNavDir dir);

/* IME plumbing: while an edit is focused the platform should enable text
 * input and place the candidate window at *rect. */
bool kly_gui_text_input_active(const KlyGuiCtx *ctx, KlyGuiRect *rect);
const char *kly_gui_composition(const KlyGuiCtx *ctx);

/* Edit fields handle mixed-direction text: Left/Right move the caret
 * visually (bidi-aware), Home/End to the logical start/end, Shift (or a
 * pointer drag) extends a selection that typing or deleting replaces. The
 * selection is the logical byte range [*start, *end); false when empty. It
 * lasts while KlyGuiEdit.cursor is only moved by kgui. */
bool kly_gui_edit_selection(const KlyGuiCtx *ctx, KlyEntity edit, uint32_t *start, uint32_t *end);
/* Selects from anchor to cursor (bytes, clamped); anchor == cursor clears. */
void kly_gui_edit_select(KlyGuiCtx *ctx, KlyEntity edit, uint32_t anchor, uint32_t cursor);
/* Where the caret for a byte offset shows: x in surface pixels. At a
 * direction change it sits next to the less embedded run. */
float kly_gui_edit_caret_x(KlyGuiCtx *ctx, KlyEntity edit, uint32_t byte);

/* ---- world-space panels ------------------------------------------------------------------------- */

/* Creates a panel root rendering into `surface` with a pixel size. */
KlyEntity kly_gui_panel_new(KlyGuiCtx *ctx, uint32_t surface, float width, float height);
void kly_gui_panel_place(KlyGuiCtx *ctx, KlyEntity panel, KlyVec3 origin, KlyVec3 axis_x, KlyVec3 axis_y);
/* Ray against the panel's quad: distance along dir and UV ((0,0) top-left). */
bool kly_gui_panel_raycast(const KlyGuiCtx *ctx, KlyEntity panel, KlyVec3 origin, KlyVec3 dir,
                           float *out_t, KlyVec2 *out_uv);
/* Routes a pointer event given as a world ray to the nearest panel hit and
 * delivers it in that panel's pixel space. Returns the panel or null. A ray
 * that hits nothing sends POINTER_LEAVE to the panel it last hovered. */
KlyEntity kly_gui_input_ray(KlyGuiCtx *ctx, KlyVec3 origin, KlyVec3 dir, KlyGuiInputType type,
                            uint32_t pointer, uint32_t button);

/* ---- draw list -----------------------------------------------------------------------------------
 * Quads in painter's order, merged into batches that share a surface,
 * texture and clip rect. Solid quads (KLY_GUI_QUAD_SOLID) sample nothing, so
 * they join any batch: a typical menu of panels and text is one batch per
 * font atlas and clip region. */

typedef enum KlyGuiQuadFlags {
    KLY_GUI_QUAD_SOLID = 1 << 0,    /* colour only; rounded rect with optional border */
    KLY_GUI_QUAD_TEXTURED = 1 << 1, /* image: texture * colour */
    KLY_GUI_QUAD_GLYPH = 1 << 2,    /* glyph from a font atlas (coverage * colour) */
} KlyGuiQuadFlags;

typedef struct KlyGuiQuad {
    float x0, y0, x1, y1;
    float u0, v0, u1, v1;
    uint32_t color;
    uint32_t border_color;
    float radius, border;
    uint32_t flags;
} KlyGuiQuad;

typedef struct KlyGuiBatch {
    uint32_t surface;
    uint32_t texture;   /* 0 = only solid quads */
    KlyGuiRect clip;
    uint32_t first, count;
} KlyGuiBatch;

/* Text as runs (for renderers that shape/draw text themselves, captions and
 * accessibility); the run's glyph quads are also in the quad list. */
typedef struct KlyGuiTextRun {
    KlyEntity node;
    uint32_t font;      /* backend font id */
    float size;
    float x, y;         /* baseline origin of the first glyph */
    uint32_t color;
    uint32_t first_quad, quad_count;
    uint32_t text_offset, text_len; /* into KlyGuiDrawList.text */
    bool rtl;
} KlyGuiTextRun;

typedef KlyVec(KlyGuiQuad) KlyGuiQuadVec;
typedef KlyVec(KlyGuiBatch) KlyGuiBatchVec;
typedef KlyVec(KlyGuiTextRun) KlyGuiTextRunVec;

struct KlyGuiDrawList {
    KlyGuiQuadVec quads;
    KlyGuiBatchVec batches;
    KlyGuiTextRunVec runs;
    KlyStrBuf text;
    /* private: current state while building */
    uint32_t cur_surface;
    KlyGuiRect cur_clip;
};

/* Builds the frame's draw list (owned by the context, valid until the next call). */
const KlyGuiDrawList *kly_gui_draw(KlyGuiCtx *ctx);
/* For custom nodes: appends a quad under the current clip. */
void kly_gui_draw_quad(KlyGuiDrawList *dl, const KlyGuiQuad *q, uint32_t texture);

/* ---- generated options screen ----------------------------------------------------------------------
 * The settings module adapts its descriptions to this struct; kgui builds a
 * screen with one section per category (in first-appearance order) and a row
 * per setting: bool -> toggle button, int/float -> slider, enum -> button
 * that cycles through the names. Changing a control emits KLY_GUI_EV_SETTING
 * with the key as action and the new value (enum: index). */

typedef enum KlyGuiSettingType {
    KLY_GUI_SETTING_BOOL, KLY_GUI_SETTING_INT, KLY_GUI_SETTING_FLOAT, KLY_GUI_SETTING_ENUM,
} KlyGuiSettingType;

typedef struct KlyGuiSettingDesc {
    const char *key;       /* "graphics.shadows" */
    const char *label;     /* display text, or "@loc.key" */
    const char *category;  /* section header, or "@loc.key" */
    KlyGuiSettingType type;
    double min, max, step; /* int/float */
    const char *const *enum_names;
    uint32_t enum_count;
    double value;          /* bool: 0/1, enum: index */
} KlyGuiSettingDesc;

/* Returns the screen root (a scroll view) under parent. Ids are "opt.<key>". */
KlyEntity kly_gui_build_options(KlyGuiCtx *ctx, KlyEntity parent, const KlyGuiSettingDesc *settings,
                                uint32_t count);

KLY_EXTERN_C_END

#endif
