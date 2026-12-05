/* Klytotech kgui — internal structures shared by the engine/ui .c files.
 *
 * The ECS holds the authored tree (KlyGuiNode + ChildOf + order and the
 * per-kind components). The context mirrors it in a dense array indexed by
 * entity index (NodeRt) holding everything derived: computed style,
 * displayed (tweened) visuals, layout caches and results, interaction state.
 * Layout and drawing read only the mirror, never the ECS, except for the
 * per-kind data of the few nodes that need it (text, sliders, images). */
#ifndef KLY_KGUI_INTERNAL_H
#define KLY_KGUI_INTERNAL_H

#include "kly/kgui.h"
#include "kly/log.h"
#include "kly/mem.h"

#include <math.h>

#define NONE_IDX 0u /* entity index 0 is never a valid entity */

enum {
    DIRTY_STYLE = 1 << 0,      /* recompute this node's style */
    DIRTY_STYLE_DESC = 1 << 1, /* some descendant needs style */
    DIRTY_LAYOUT = 1 << 2,     /* layout caches invalid */
    DIRTY_TEXT = 1 << 3,       /* re-resolve displayed text (loc/binding) */
};

/* Visual properties that tween. */
typedef struct Visual {
    uint32_t background, border_color, color, accent, tint;
    float opacity, border_width, radius;
} Visual;

#define VISUAL_PROPS                                                                          \
    (KLY_GUI_BIT(KLY_GUI_P_BACKGROUND) | KLY_GUI_BIT(KLY_GUI_P_BORDER_COLOR) |               \
     KLY_GUI_BIT(KLY_GUI_P_BORDER_WIDTH) | KLY_GUI_BIT(KLY_GUI_P_RADIUS) |                   \
     KLY_GUI_BIT(KLY_GUI_P_COLOR) | KLY_GUI_BIT(KLY_GUI_P_ACCENT) | KLY_GUI_BIT(KLY_GUI_P_TINT) | \
     KLY_GUI_BIT(KLY_GUI_P_OPACITY))
/* Properties that never affect layout (visual, text alignment within lines,
 * transitions). Everything else does. */
#define PAINT_ONLY_PROPS                                                                      \
    (VISUAL_PROPS | KLY_GUI_BIT(KLY_GUI_P_TEXT_ALIGN) | KLY_GUI_BIT(KLY_GUI_P_TRANSITION) |   \
     KLY_GUI_BIT(KLY_GUI_P_TRANSITION_DURATION) | KLY_GUI_BIT(KLY_GUI_P_TRANSITION_EASING))
#define INHERITED_PROPS                                                                       \
    (KLY_GUI_BIT(KLY_GUI_P_COLOR) | KLY_GUI_BIT(KLY_GUI_P_ACCENT) | KLY_GUI_BIT(KLY_GUI_P_FONT) | \
     KLY_GUI_BIT(KLY_GUI_P_FONT_SIZE) | KLY_GUI_BIT(KLY_GUI_P_LINE_HEIGHT) |                  \
     KLY_GUI_BIT(KLY_GUI_P_TEXT_ALIGN) | KLY_GUI_BIT(KLY_GUI_P_TEXT_WRAP))

typedef struct TextLine {
    uint32_t first, count; /* glyph range (logical order) */
    float width;           /* without trailing spaces */
} TextLine;

typedef struct TextLayout {
    KlyVec(KlyGuiGlyph) glyphs;
    KlyVec(TextLine) lines;
    char *source;          /* the text that was shaped */
    uint32_t font;         /* backend font id */
    float size;
    bool rtl;
    bool wrap;
    float wrap_width;      /* NAN = unbounded */
    float width, line_height, ascent, descent;
} TextLayout;

#define MEASURE_SLOTS 6

typedef struct LayoutCache {
    float aw, ah, fw, fh;  /* inputs (NAN-aware equality) */
    float w, h;            /* result */
    bool valid;
} LayoutCache;

typedef struct NodeRt {
    KlyEntity e;           /* 0 = slot unused */
    uint32_t parent, first, last, next, prev, child_count;
    uint8_t kind;
    uint8_t dirty;
    uint8_t hover_count;   /* pointers hovering this node or a descendant */
    bool visible;          /* node and every ancestor shown (after positions pass) */
    uint32_t flags;        /* mirror of KlyGuiNode.flags */
    uint32_t state;        /* KlyGuiState */
    const char *id;        /* interned or NULL */
    const char **classes;  /* interned, kly_alloc'd array */
    uint32_t class_count;
    uint32_t surface;
    KlyGuiStyle cs;        /* computed style */
    uint32_t font;         /* backend font id for cs.font */
    bool styled;           /* cs valid at least once */
    /* transitions */
    Visual vis, from, to;
    float tw_t, tw_dur;
    uint8_t tw_ease;
    bool tweening;
    /* layout */
    /* A node is typically measured under up to four keys per parent pass
     * (basis and cross measure, each under the parent's measure and perform
     * constraints), so fewer slots would thrash on every relayout. */
    LayoutCache measure[MEASURE_SLOTS];
    uint8_t measure_next;
    LayoutCache perform;
    float x, y, w, h;      /* border box relative to the parent's border box */
    float content_w, content_h; /* children extent incl. padding (scroll range) */
    float ax, ay;          /* absolute position on the surface */
    float scroll_x, scroll_y; /* scroll offset applied to the children */
    KlyGuiRect clip;       /* clip applied to this node (from ancestors) */
    TextLayout *text;
    char *display;         /* resolved text for text/edit nodes (owned) */
    /* Edit selection: live while KlyGuiEdit.cursor still equals sel_cursor
     * (anything else that moves the cursor drops it). */
    uint32_t sel_anchor, sel_cursor;
    bool sel_active;
    bool has_action;
    /* Descendant selectors: bit (rule prefix_base + j) is set when parts
     * 0..j of that rule match this node or its ancestors, in order (from
     * the parent's bits at style time), so matching never walks up. */
    uint64_t *anc;
    uint32_t anc_words;
} NodeRt;

/* ---- style sheets ---- */

typedef struct Compound {
    int32_t kind;          /* KlyGuiKind or -1 for any */
    const char *id;        /* interned or NULL */
    const char **classes;  /* interned (arena) */
    uint32_t class_count;
    uint32_t states;
} Compound;

typedef struct Rule {
    Compound *parts;       /* left to right; the last is the subject */
    uint32_t part_count;
    uint32_t specificity;
    uint32_t seq;          /* global order key: sheet position, then rule index */
    uint32_t prefix_base;  /* first ancestor-state bit (rules with > 1 part) */
    KlyGuiStyle style;
} Rule;

typedef struct Sheet {
    KlyGuiSheetId id;
    char *name;
    KlyArena arena;
    KlyVec(Rule) rules;
} Sheet;

typedef KlyVec(uint32_t) U32List;

typedef struct RuleIndex {
    KlyVec(const Rule *) rules;   /* all rules, in seq order */
    KlyMap bucket_of;             /* key hash -> index into buckets */
    KlyVec(U32List) buckets;      /* lists of indices into rules */
    U32List universal;
    KlyVec(const Rule *) desc_rules; /* rules with more than one compound */
    uint32_t prefix_bits;         /* ancestor-state bits per node (NodeRt.anc) */
    bool descendant;              /* some rule has more than one compound */
    bool valid;
} RuleIndex;

/* ---- bindings ---- */

typedef struct Binding {
    KlyGuiBindId id;
    KlyEntity node;
    uint8_t prop;
    bool removed;
    char *path, *format;
    /* parsed path */
    char *entity_name, *component;
    KlyVec(char *) fields;
    /* resolution cache */
    bool resolved;
    KlyEntity target;
    KlyId comp;
    const KlyTypeDesc *comp_type; /* re-resolve when this changes (hot reload) */
    uint32_t offset;
    KlyTypeId field_type;
    const KlyTypeDesc *field_desc;
    /* last applied value */
    bool has_last;
    double last_num;
    uint64_t last_hash;
} Binding;

/* ---- input ---- */

#define MAX_POINTERS 8
typedef struct Pointer {
    bool used;
    uint32_t id;
    uint32_t surface;
    float x, y, down_x, down_y, last_x, last_y;
    uint32_t hover;        /* deepest hovered node index */
    uint32_t pressed;      /* interaction target being pressed */
    bool down, dragging;
} Pointer;

/* Per-child scratch for one flex container (a stack shared by nested layouts). */
typedef struct FlexItem {
    uint32_t node;         /* entity index */
    float basis, hyp, min_main, max_main, target, cross;
    float mm0, mm1, mc0, mc1; /* margins: main start/end, cross start/end */
    uint8_t align;
    bool stretch, frozen;
} FlexItem;

typedef struct LayoutFrame LayoutFrame; /* kgui_layout.c */
typedef KlyVec(float) FloatVec;

typedef struct CustomEntry {
    const char *name;      /* interned */
    KlyGuiCustomType type;
} CustomEntry;

struct KlyGuiCtx {
    KlyEcs *ecs;
    KlyTypeRegistry *types;
    KlyEcs *data_ecs;          /* bindings read this one (usually ecs) */
    KlyTypeRegistry *data_types;
    KlyGuiFontBackend fonts;
    KlyVec(NodeRt) nodes;          /* by entity index */
    KlyVec(KlyEntity) roots;
    uint32_t node_count;
    float vw, vh;
    KlyGuiInsets safe;
    bool positions_dirty;
    bool any_style_dirty, any_layout_dirty;
    /* styles */
    KlyVec(Sheet *) sheets;
    KlyGuiSheetId next_sheet_id;
    RuleIndex index;
    KlyMap font_names;             /* name hash -> interned name */
    KlyMap font_ids;               /* name hash -> backend id + 1 */
    /* custom node types */
    KlyVec(CustomEntry) customs;
    /* localization */
    const KlyGuiStrings *strings;
    /* image="path" of image nodes (kly_gui_set_image_resolver) */
    KlyGuiImageFn image_fn;
    void *image_user;
    /* bindings */
    KlyVec(Binding) bindings;
    KlyQuery *name_query;
    /* input and events */
    Pointer pointers[MAX_POINTERS];
    KlyVec(KlyGuiEvent) events;
    uint32_t event_read;
    uint32_t focus;
    KlyStrBuf composition;
    uint32_t last_ray_panel;       /* node index of the panel last hit by a ray */
    /* output */
    KlyGuiDrawList dl;
    KlyGuiStats stats;
    KlyVec(KlyGuiGlyph) scratch_glyphs;
    KlyVec(const Rule *) scratch_rules;
    KlyVec(FlexItem) flex_items;
    KlyVec(uint32_t) flex_starts;  /* line starts, a stack like flex_items */
    KlyVec(float) flex_line_cross;
    KlyVec(LayoutFrame) layout_frames; /* nodes being laid out (no recursion) */
    FloatVec draw_ops;       /* opacity per open ancestor while drawing */
    KlyVec(TextLine) scratch_lines;
    uint32_t layout_surface;       /* surface of the root being laid out */
    /* String pool for ids, classes, selector names, actions: equal strings
     * share a pointer for the context's lifetime (compared by address). */
    KlyMap pool_map;               /* hash -> chain head */
    KlyArena pool_arena;
};

/* kgui.c — tree and mirror */
const char *gui_intern(KlyGuiCtx *ctx, KlyStr s);
/* NULL if s was never interned (so nothing can match it). */
const char *gui_intern_find(const KlyGuiCtx *ctx, KlyStr s);
static inline const char *gui_intern_c(KlyGuiCtx *ctx, const char *s) { return gui_intern(ctx, kly_str(s)); }
NodeRt *gui_rt(const KlyGuiCtx *ctx, KlyEntity e);         /* NULL if not a live node */
static inline NodeRt *gui_at(const KlyGuiCtx *ctx, uint32_t idx) {
    return idx && idx < ctx->nodes.len && ctx->nodes.data[idx].e ? &ctx->nodes.data[idx] : NULL;
}
/* Next node after n in preorder within root's subtree (NULL at the end);
 * descend = false skips n's children. Tree walks use this, never recursion,
 * so depth is not limited by the C stack. */
static inline NodeRt *gui_walk_next(const KlyGuiCtx *ctx, const NodeRt *root, const NodeRt *n, bool descend) {
    if (descend && n->first) return gui_at(ctx, n->first);
    while (n && n != root) {
        if (n->next) return gui_at(ctx, n->next);
        n = gui_at(ctx, n->parent);
    }
    return NULL;
}
void gui_mark_style(KlyGuiCtx *ctx, NodeRt *n);
void gui_mark_style_subtree(KlyGuiCtx *ctx, NodeRt *n);
void gui_mark_layout(KlyGuiCtx *ctx, NodeRt *n);
void gui_mark_text(KlyGuiCtx *ctx, NodeRt *n);
void gui_set_state(KlyGuiCtx *ctx, NodeRt *n, uint32_t state, bool on);
void gui_push_event(KlyGuiCtx *ctx, KlyGuiEventType type, KlyEntity node, const char *action, double value);
void gui_node_flags_changed(KlyGuiCtx *ctx, NodeRt *n, uint32_t old_flags);
/* Effective state helpers. */
bool gui_is_focusable(const KlyGuiCtx *ctx, const NodeRt *n);
KlyGuiStyle *gui_inline_style(KlyGuiCtx *ctx, KlyEntity e); /* ensures the component */

/* kgui_style.c */
bool gui_parse_prop(KlyGuiCtx *ctx, KlyGuiStyle *style, const char *name, const KlyKdlValue *values,
                    uint32_t count, char *err, size_t err_cap);
void gui_styles_update(KlyGuiCtx *ctx);
void gui_transitions_advance(KlyGuiCtx *ctx, float dt);
void gui_rule_index_free(RuleIndex *ri);
void gui_sheets_free(KlyGuiCtx *ctx);
Visual gui_visual_of(const KlyGuiStyle *s);
uint32_t gui_font_id(KlyGuiCtx *ctx, uint32_t name_hash);
void gui_note_font(KlyGuiCtx *ctx, KlyStr name);
const char *gui_enum_name(KlyGuiProp p, int v);
void gui_register_style_types(KlyTypeRegistry *types);
const KlyTypeDesc *gui_style_desc(void);

/* kgui_text.c */
uint32_t gui_utf8_decode(const char *s, size_t len, size_t *i);
size_t gui_utf8_prev(const char *s, size_t i);
size_t gui_utf8_next(const char *s, size_t len, size_t i);
/* Shapes text (cached) and breaks it at wrap width (NAN = no wrapping).
 * commit stores the lines for drawing; otherwise only the size is computed,
 * so measuring at another width never disturbs what is drawn. */
void gui_text_layout(KlyGuiCtx *ctx, NodeRt *n, const char *text, float wrap_width, bool commit,
                     float *out_w, uint32_t *out_lines);
void gui_text_free(TextLayout *t);
/* Start of a line of width lw in a content box of width cw. */
float gui_line_offset(uint8_t align, bool rtl, float cw, float lw);
/* Visual order of a line (UAX #9 L1-L2): ord[k] = index from ln->first of
 * the glyph shown k-th from the left; x (optional) gets each glyph's left
 * edge. Returns the pen start relative to the line start (an RTL
 * paragraph's trailing spaces hang left of it). */
float gui_line_visual(const TextLayout *t, const TextLine *ln, uint32_t *ord, float *x);
/* Caret and selection on the first line, relative to its line start. A
 * position at a direction change shows next to the less embedded run. */
float gui_caret_x(const TextLayout *t, uint32_t byte);
uint32_t gui_caret_hit(const TextLayout *t, float x);             /* nearest position */
uint32_t gui_caret_move(const TextLayout *t, uint32_t byte, int dir); /* one step left (-1) or right */
/* Visual spans [x0, x1) covering the logical byte range, merged; returns
 * the count (at most cap; out holds 2 * cap floats). */
uint32_t gui_selection_spans(const TextLayout *t, uint32_t from, uint32_t to, float *out, uint32_t cap);

/* kgui_layout.c */
void gui_layout_update(KlyGuiCtx *ctx);
void gui_positions_update(KlyGuiCtx *ctx);
float gui_line_height(const NodeRt *n);

/* kgui_bind.c */
void gui_bindings_update(KlyGuiCtx *ctx);
void gui_bindings_free(KlyGuiCtx *ctx);
void gui_bindings_drop_node(KlyGuiCtx *ctx, KlyEntity node);
uint64_t gui_bindings_hash(const KlyGuiCtx *ctx, KlyEntity node, uint64_t h);
const char *gui_resolve_loc(KlyGuiCtx *ctx, const char *key, KlyStrBuf *tmp);

/* kgui_input.c */
void gui_input_node_removed(KlyGuiCtx *ctx, uint32_t idx);
/* Hover counts follow a subtree being moved: -1 on its old ancestors before
 * unlinking, +1 on the new ones after linking. */
void gui_input_subtree_moving(KlyGuiCtx *ctx, NodeRt *n, int delta);
/* Interaction state by entity across a mirror rebuild (sync from the ECS). */
typedef struct GuiInputRefs {
    KlyEntity hover[MAX_POINTERS], pressed[MAX_POINTERS], focus;
} GuiInputRefs;
void gui_input_detach(KlyGuiCtx *ctx, GuiInputRefs *out);
void gui_input_attach(KlyGuiCtx *ctx, const GuiInputRefs *in);
void gui_scroll_into_view(KlyGuiCtx *ctx, NodeRt *n);
void gui_activate(KlyGuiCtx *ctx, NodeRt *n);

/* kgui_options.c */
void gui_setting_changed(KlyGuiCtx *ctx, NodeRt *n, double value);

/* kgui_draw.c */
void gui_draw_list_free(KlyGuiDrawList *dl);

static inline bool gui_feq(float a, float b) { return a == b || (isnan(a) && isnan(b)); }
static inline float gui_resolve_len(KlyGuiLen l, float ref) {
    if (l.unit == KLY_GUI_PX) return l.value;
    if (l.unit == KLY_GUI_PCT) return isnan(ref) ? NAN : ref * l.value / 100.0f;
    return NAN;
}

#endif
