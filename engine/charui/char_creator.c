/* The embeddable character creator (kly/char_creator.h).
 *
 * The screen is built once from the metadata tables (character.h): one
 * page per tab, one row per parameter, choice, toggle, colour and garment,
 * and per part (with a row per part parameter) and wear item of the
 * library the game passes (KlyCharCreatorDesc.library).
 * Rows are kept in a table; after every change sync() writes the
 * character's values into the controls and re-evaluates which rows are
 * available (age moving out of the adult range hides anatomy at once).
 * Undo keeps whole descriptions (they are small); a slider drag or a run
 * of key presses on one control is one step. */
#include "kly/char_creator.h"
#include "kly/fs.h"
#include "kly/log.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- tabs ---- */

#define GB_(g) (1u << KLY_CHAR_GROUP_##g)
static const struct {
    const char *label;
    uint32_t groups;
} g_tabs[] = {
    { "Body", GB_(BODY) | GB_(PROPORTIONS) | GB_(FAT) },
    { "Face", GB_(FACE) | GB_(EYES) | GB_(BROWS) | GB_(NOSE) | GB_(MOUTH) | GB_(EARS) | GB_(JAW) | GB_(CHEEKS) },
    { "Skin", GB_(SKIN) | GB_(SKIN_FEATURES) | GB_(BODY_HAIR) | GB_(RENDERING) },
    { "Hair", GB_(HAIR) },
    { "Clothing", GB_(CLOTHING) | GB_(ACCESSORIES) },
    { "Limbs", GB_(LIMBS) },
    { "Anatomy", GB_(CHEST) | GB_(GENITALS) },
};
#define TAB_COUNT ((uint32_t)KLY_ARRAY_COUNT(g_tabs))
#define TAB_ANATOMY 6u
#define TAB_BODY 0u
#define TAB_CLOTHING 4u

uint32_t kly_char_creator_tab_count(void) { return TAB_COUNT; }
const char *kly_char_creator_tab_label(uint32_t t) { return t < TAB_COUNT ? g_tabs[t].label : ""; }

/* ---- palettes (swatches) ---- */

typedef struct Palette {
    const KlyVec3 *c;
    uint32_t n;
} Palette;
static const KlyVec3 p_iris[] = {
    { 0.20f, 0.12f, 0.06f }, { 0.30f, 0.18f, 0.08f }, { 0.45f, 0.30f, 0.12f }, { 0.48f, 0.45f, 0.30f },
    { 0.35f, 0.50f, 0.35f }, { 0.25f, 0.42f, 0.60f }, { 0.40f, 0.45f, 0.50f }, { 0.55f, 0.35f, 0.55f },
};
static const KlyVec3 p_bright[] = {
    { 0.25f, 0.55f, 0.85f }, { 0.85f, 0.25f, 0.55f }, { 0.55f, 0.30f, 0.80f }, { 0.20f, 0.70f, 0.45f },
    { 0.90f, 0.45f, 0.15f }, { 0.95f, 0.85f, 0.30f }, { 0.95f, 0.95f, 0.95f }, { 0.10f, 0.10f, 0.12f },
};
static const KlyVec3 p_cloth[] = {
    { 0.85f, 0.55f, 0.15f }, { 0.15f, 0.20f, 0.35f }, { 0.30f, 0.55f, 0.45f }, { 0.45f, 0.18f, 0.35f },
    { 0.55f, 0.15f, 0.12f }, { 0.35f, 0.32f, 0.25f }, { 0.95f, 0.85f, 0.30f }, { 0.10f, 0.10f, 0.12f },
    { 0.90f, 0.90f, 0.88f }, { 0.22f, 0.45f, 0.62f }, { 0.60f, 0.40f, 0.70f }, { 0.40f, 0.50f, 0.20f },
};
static const KlyVec3 p_metal[] = {
    { 0.10f, 0.10f, 0.10f }, { 0.75f, 0.55f, 0.20f }, { 0.55f, 0.55f, 0.58f }, { 0.45f, 0.20f, 0.15f },
    { 0.80f, 0.78f, 0.74f }, { 0.25f, 0.42f, 0.60f }, { 0.85f, 0.25f, 0.55f }, { 0.95f, 0.85f, 0.30f },
};
/* part materials (horn, bone, claw), the default first */
static const KlyVec3 p_part[] = {
    KLY_CHAR_PART_COLOR_DEFAULT, { 0.90f, 0.88f, 0.82f }, { 0.55f, 0.45f, 0.35f }, { 0.30f, 0.25f, 0.22f },
    { 0.12f, 0.10f, 0.10f },     { 0.45f, 0.20f, 0.15f }, { 0.35f, 0.40f, 0.45f }, { 0.60f, 0.55f, 0.30f },
};
/* wear tints, none (white) first */
static const KlyVec3 p_tint[] = {
    { 1.00f, 1.00f, 1.00f }, { 0.85f, 0.55f, 0.15f }, { 0.15f, 0.20f, 0.35f }, { 0.30f, 0.55f, 0.45f },
    { 0.45f, 0.18f, 0.35f }, { 0.55f, 0.15f, 0.12f }, { 0.35f, 0.32f, 0.25f }, { 0.95f, 0.85f, 0.30f },
    { 0.10f, 0.10f, 0.12f }, { 0.22f, 0.45f, 0.62f }, { 0.60f, 0.40f, 0.70f }, { 0.40f, 0.50f, 0.20f },
};
static Palette palette_for(const char *color_id) {
    if (!strncmp(color_id, "iris", 4)) return (Palette){ p_iris, KLY_ARRAY_COUNT(p_iris) };
    if (!strcmp(color_id, "hair_dye")) return (Palette){ p_bright, KLY_ARRAY_COUNT(p_bright) };
    return (Palette){ p_metal, KLY_ARRAY_COUNT(p_metal) };
}
#define TONE_SWATCHES 14

/* ---- rows ---- */

typedef enum RowKind { ROW_PARAM, ROW_TONE, ROW_CHOICE, ROW_TOGGLE, ROW_COLOR, ROW_GARMENT, ROW_PART, ROW_PART_PARAM, ROW_WEAR } RowKind;

typedef struct Row {
    RowKind kind;
    uint32_t index;      /* metadata index (garment: kind; part, part parameter, wear: library index) */
    uint32_t tab;
    KlyEntity node;      /* the row's box */
    KlyEntity control;   /* slider or toggle button */
    KlyEntity value;     /* value text */
    KlyEntity first_opt; /* first option / swatch: options are its following siblings */
    uint32_t opt_count;
    KlyEntity opts_box;  /* garment colours */
    uint32_t sub;        /* part parameter: its index in the part */
    KlyEntity note;      /* part, wear: what putting it on would take off */
    bool dimmed;         /* part, wear: the toggle greyed (a conflict) */
} Row;

typedef KlyVec(KlyCharacter) CharVec;

/* Preset directories (KlyCharCreatorDesc.preset_dirs, then preset_dir). */
#define CC_MAX_PRESET_DIRS 8
typedef struct PresetDir {
    char *path, *label;
    bool writable;
} PresetDir;
typedef struct Preset {
    char *name;   /* file stem */
    uint32_t dir;
} Preset;

struct KlyCharCreator {
    KlyCharCreatorDesc desc;
    KlyGuiCtx *gui;
    KlyEntity root, pages[TAB_COUNT], tabs[TAB_COUNT], preview, preset_box, preset_name;
    KlyGuiSheetId sheets[2];
    KlyVec(Row) rows;
    KlyMap by_node;            /* node -> (row + 1) << 8 | option + 1 */
    KlyCharacter c;
    KlyCharGates gates;
    const KlyCharLibrary *lib;
    KlyCharCreatorState state;
    uint32_t tab;
    CharVec undo, redo;
    KlyEntity gesture;         /* control whose changes form the current undo step */
    uint64_t rand_count;
    KlyVec(Preset) presets;
    PresetDir dirs[CC_MAX_PRESET_DIRS];
    uint32_t dir_count;
    int32_t save_dir;          /* first writable directory, -1 = none */
    /* preview */
    bool preview_dirty;
    KlyCharPose pose;
    KlyCharExpression expr;
    bool expr_dirty, pose_dirty;
    float yaw, pitch, dist;
    char title[96];
};

static void row_map(KlyCharCreator *cc, KlyEntity node, uint32_t row, int32_t opt) {
    kly_map_set(&cc->by_node, node, ((uint64_t)(row + 1) << 8) | (uint64_t)(opt + 1));
}

/* ---- the default look ---- */

static const char g_style[] =
    "style \"#cc-root\" { direction \"row\"; color \"#f2f4f8\"; font-size 18; accent \"#4aa3ff\" }\n"
    "style \"#cc-panel\" { width 600; padding 18; gap 10; background \"#10141ced\"; direction \"column\" }\n"
    "style \"#cc-title\" { font-size 28; color \"#ffffff\"; shrink 0 }\n"
    "style \"#cc-tabs\" { direction \"row\"; wrap \"wrap\"; gap 6; shrink 0 }\n"
    "style \".cc-tab\" { padding 8 14; radius 6; background \"#232a38\"; border-width 2; border-color \"#232a38\" }\n"
    "style \".cc-tab:checked\" { background \"#2d5d91\"; border-color \"#ffb000\"; border-width 3 }\n"
    "style \"#cc-scroll\" { grow 1; shrink 1; basis 0; padding-right 8 }\n"
    "style \".cc-page\" { gap 12; padding-bottom 12 }\n"
    "style \".cc-section\" { font-size 20; color \"#ffd27a\"; margin-top 6 }\n"
    "style \".cc-note\" { color \"#c8ccd4\"; font-size 16 }\n"
    "style \".cc-row\" { gap 4; padding 6; radius 6; background \"#1a202bcc\" }\n"
    "style \".cc-head\" { direction \"row\"; justify \"space-between\" }\n"
    "style \".cc-value\" { color \"#bcd8ff\" }\n"
    "style \".cc-ends\" { direction \"row\"; justify \"space-between\"; color \"#c8ccd4\"; font-size 16 }\n"
    "style \".cc-slider\" { height 26; border-color \"#5a6578\" }\n"
    "style \".cc-slider:focus\" { background \"#4aa3ff33\" }\n"
    "style \".cc-options\" { direction \"row\"; wrap \"wrap\"; gap 6 }\n"
    "style \".cc-option\" { padding 6 10; radius 6; background \"#2a3242\"; border-width 2; border-color \"#2a3242\" }\n"
    "style \".cc-option:checked\" { background \"#2d5d91\"; border-color \"#ffb000\"; border-width 3 }\n"
    "style \".cc-swatch\" { width 34; height 34; radius 17; border-width 2; border-color \"#0b0d12\" }\n"
    "style \".cc-swatch:checked\" { border-color \"#ffb000\"; border-width 5 }\n"
    "style \".cc-tone\" { width 28; height 34; radius 6 }\n"
    "style \".cc-dot\" { width 16; height 16; radius 8; margin-right 6 }\n"
    "style \".cc-toggle\" { padding 8 12; radius 6; background \"#2a3242\"; justify \"space-between\"; border-width 2; border-color \"#2a3242\" }\n"
    "style \".cc-toggle:checked\" { background \"#2d5d91\"; border-color \"#ffb000\" }\n"
    "style \".cc-actions\" { direction \"row\"; wrap \"wrap\"; gap 8; shrink 0 }\n"
    "style \".cc-button\" { padding 8 14; radius 6; background \"#2a3242\" }\n"
    "style \".cc-primary\" { background \"#d97a00\"; color \"#111111\" }\n"
    "style \"button:focus\" { border-color \"#ffffff\"; border-width 3 }\n"
    "style \".cc-button:disabled\" { opacity 0.45 }\n"
    "style \"#cc-side\" { grow 1; direction \"column\"; justify \"end\"; padding 16; gap 8 }\n"
    "style \"#cc-preview\" { grow 1 }\n"
    "style \".cc-toolbar\" { shrink 0; direction \"row\"; wrap \"wrap\"; gap 6; padding 8; radius 8; background \"#10141cd8\" }\n";

const char *kly_char_creator_default_style(void) { return g_style; }

/* ---- small helpers ---- */

static uint32_t rgba_of(KlyVec3 c) {
    int r = (int)lroundf(fminf(fmaxf(c.x, 0), 1) * 255), g = (int)lroundf(fminf(fmaxf(c.y, 0), 1) * 255),
        b = (int)lroundf(fminf(fmaxf(c.z, 0), 1) * 255);
    return ((uint32_t)r << 24) | ((uint32_t)g << 16) | ((uint32_t)b << 8) | 0xFFu;
}

static bool color_near(KlyVec3 a, KlyVec3 b) { return fabsf(a.x - b.x) + fabsf(a.y - b.y) + fabsf(a.z - b.z) < 0.02f; }

static KlyVec3 *color_ptr(KlyCharacter *c, uint32_t i) { return (KlyVec3 *)(void *)((char *)c + kly_char_color_info(i)->offset); }

static const KlyCharGarment *worn(const KlyCharacter *c, int kind) {
    for (uint32_t i = 0; i < c->garments.len; ++i)
        if (c->garments.data[i].kind == kind) return &c->garments.data[i];
    return NULL;
}

static void format_value(const KlyCharParamInfo *in, float v, char *buf, size_t cap) {
    if (in->flags & KLY_CHAR_PARAM_AGE) snprintf(buf, cap, "%.0f years", (double)v);
    else if (!strcmp(in->id, "height")) snprintf(buf, cap, "%.2f m", (double)v);
    else if (in->min < 0) snprintf(buf, cap, "%+.0f", (double)(v * 100.0f));
    else snprintf(buf, cap, "%.0f%%", (double)(v * 100.0f));
}

/* ---- building ---- */

static void b_text(KlyGuiBuilder *b, const char *text, const char *cls, const char *id) {
    kly_gui_b_text(b, text);
    if (cls) kly_gui_b_class(b, cls);
    if (id) kly_gui_b_id(b, id);
}

static KlyEntity b_button(KlyGuiBuilder *b, const char *id, const char *label, const char *cls) {
    KlyEntity e = kly_gui_b_button(b, id, label);
    if (cls) kly_gui_b_class(b, cls);
    kly_gui_b_close(b);
    return e;
}

static Row *add_row(KlyCharCreator *cc, RowKind kind, uint32_t index, uint32_t tab) {
    Row r = { .kind = kind, .index = index, .tab = tab };
    kly_vec_push(&cc->rows, r);
    return &kly_vec_last(&cc->rows);
}

static void build_param(KlyCharCreator *cc, KlyGuiBuilder *b, uint32_t i, uint32_t tab) {
    const KlyCharParamInfo *in = kly_char_param_info(i);
    char id[96];
    uint32_t ri = cc->rows.len;
    Row *row = add_row(cc, !strcmp(in->id, "tone") ? ROW_TONE : ROW_PARAM, i, tab);
    snprintf(id, sizeof id, "cc-row-%s", in->id);
    row->node = kly_gui_b_open(b, KLY_GUI_BOX, id);
    kly_gui_b_class(b, "cc-row");
    kly_gui_b_open(b, KLY_GUI_BOX, NULL);
    kly_gui_b_class(b, "cc-head");
    b_text(b, in->label, "cc-label", NULL);
    snprintf(id, sizeof id, "cc-v-%s", in->id);
    row->value = kly_gui_b_text(b, "");
    kly_gui_b_class(b, "cc-value");
    kly_gui_b_id(b, id);
    kly_gui_b_close(b);
    if (row->kind == ROW_TONE) {
        /* swatches along the perceptual tone scale (equal steps look equal) */
        kly_gui_b_open(b, KLY_GUI_BOX, NULL);
        kly_gui_b_class(b, "cc-options");
        for (int k = 0; k < TONE_SWATCHES; ++k) {
            snprintf(id, sizeof id, "cc-tone-%d", k);
            KlyEntity sw = b_button(b, id, NULL, "cc-swatch cc-tone");
            if (!k) row->first_opt = sw;
            row_map(cc, sw, ri, k);
        }
        row->opt_count = TONE_SWATCHES;
        kly_gui_b_close(b);
    }
    snprintf(id, sizeof id, "cc-p-%s", in->id);
    float lo, hi;
    kly_char_param_range(i, &cc->gates, &lo, &hi);
    row->control = kly_gui_b_slider(b, id, lo, hi, kly_char_get(&cc->c, i), 0);
    kly_gui_b_class(b, "cc-slider");
    row_map(cc, row->control, ri, -1);
    kly_gui_b_open(b, KLY_GUI_BOX, NULL);
    kly_gui_b_class(b, "cc-ends");
    b_text(b, in->label_min, "cc-end", NULL);
    b_text(b, in->label_max, "cc-end", NULL);
    kly_gui_b_close(b);
    kly_gui_b_close(b);
}

static void build_choice(KlyCharCreator *cc, KlyGuiBuilder *b, uint32_t i, uint32_t tab) {
    const KlyCharChoiceInfo *in = kly_char_choice_info(i);
    char id[96];
    uint32_t ri = cc->rows.len;
    Row *row = add_row(cc, ROW_CHOICE, i, tab);
    snprintf(id, sizeof id, "cc-row-%s", in->id);
    row->node = kly_gui_b_open(b, KLY_GUI_BOX, id);
    kly_gui_b_class(b, "cc-row");
    b_text(b, in->label, "cc-label", NULL);
    kly_gui_b_open(b, KLY_GUI_BOX, NULL);
    kly_gui_b_class(b, "cc-options");
    bool undertone = !strcmp(in->id, "undertone");
    for (uint32_t k = 0; k < in->option_count; ++k) {
        snprintf(id, sizeof id, "cc-c-%s-%u", in->id, k);
        KlyEntity o = kly_gui_b_button(b, id, NULL);
        kly_gui_b_class(b, "cc-option");
        if (undertone) {
            /* the undertone's own colour at the current tone, then its name */
            snprintf(id, sizeof id, "cc-ud-%u", k);
            kly_gui_b_open(b, KLY_GUI_BOX, id);
            kly_gui_b_class(b, "cc-dot");
            kly_gui_b_close(b);
        }
        kly_gui_b_text(b, in->options[k].label);
        kly_gui_b_close(b);
        if (!k) row->first_opt = o;
        row_map(cc, o, ri, (int32_t)k);
    }
    row->opt_count = in->option_count;
    kly_gui_b_close(b);
    kly_gui_b_close(b);
}

static void build_toggle(KlyCharCreator *cc, KlyGuiBuilder *b, uint32_t i, uint32_t tab) {
    const KlyCharToggleInfo *in = kly_char_toggle_info(i);
    char id[96];
    uint32_t ri = cc->rows.len;
    Row *row = add_row(cc, ROW_TOGGLE, i, tab);
    snprintf(id, sizeof id, "cc-row-%s", in->id);
    row->node = kly_gui_b_open(b, KLY_GUI_BOX, id);
    kly_gui_b_class(b, "cc-row");
    snprintf(id, sizeof id, "cc-t-%s", in->id);
    row->control = kly_gui_b_button(b, id, NULL);
    kly_gui_b_class(b, "cc-toggle");
    kly_gui_b_text(b, in->label);
    row->value = kly_gui_b_text(b, "Off");
    kly_gui_b_class(b, "cc-value");
    kly_gui_b_close(b);
    row_map(cc, row->control, ri, -1);
    kly_gui_b_close(b);
}

static void build_swatches(KlyCharCreator *cc, KlyGuiBuilder *b, Row *row, uint32_t ri, const char *prefix, Palette pal) {
    char id[96];
    kly_gui_b_open(b, KLY_GUI_BOX, NULL);
    kly_gui_b_class(b, "cc-options");
    for (uint32_t k = 0; k < pal.n; ++k) {
        snprintf(id, sizeof id, "%s-%u", prefix, k);
        KlyEntity sw = b_button(b, id, NULL, "cc-swatch");
        kly_gui_set_color(cc->gui, sw, KLY_GUI_P_BACKGROUND, rgba_of(pal.c[k]));
        if (!k) row->first_opt = sw;
        row_map(cc, sw, ri, (int32_t)k);
    }
    row->opt_count = pal.n;
    kly_gui_b_close(b);
}

static void build_color(KlyCharCreator *cc, KlyGuiBuilder *b, uint32_t i, uint32_t tab) {
    const KlyCharColorInfo *in = kly_char_color_info(i);
    char id[96];
    uint32_t ri = cc->rows.len;
    Row *row = add_row(cc, ROW_COLOR, i, tab);
    snprintf(id, sizeof id, "cc-row-col-%s", in->id);
    row->node = kly_gui_b_open(b, KLY_GUI_BOX, id);
    kly_gui_b_class(b, "cc-row");
    b_text(b, in->label, "cc-label", NULL);
    snprintf(id, sizeof id, "cc-col-%s", in->id);
    build_swatches(cc, b, &cc->rows.data[ri], ri, id, palette_for(in->id));
    kly_gui_b_close(b);
    (void)row;
}

/* A part's parameter name as a label: "length" -> "Length". */
static void param_label(const char *name, char *buf, size_t cap) {
    snprintf(buf, cap, "%s", name);
    for (char *p = buf; *p; ++p)
        if (*p == '_') *p = ' ';
    if (buf[0] >= 'a' && buf[0] <= 'z') buf[0] = (char)(buf[0] - 'a' + 'A');
}

/* A toggle button with the item's label and On/Off, as garments have. */
static void build_toggle_button(KlyCharCreator *cc, KlyGuiBuilder *b, uint32_t ri, const char *id, const char *label) {
    KlyEntity t = kly_gui_b_button(b, id, NULL);
    kly_gui_b_class(b, "cc-toggle");
    kly_gui_b_text(b, label);
    KlyEntity v = kly_gui_b_text(b, "Off");
    kly_gui_b_class(b, "cc-value");
    kly_gui_b_close(b);
    cc->rows.data[ri].control = t;
    cc->rows.data[ri].value = v;
    row_map(cc, t, ri, -1);
}

/* What a part or wear item is: "Add-on", "Replaces ear l", "Hair". */
static void item_kind(const KlyCharPartDesc *p, const KlyCharWearDesc *w, char *buf, size_t cap) {
    static const char *const wk[KLY_CHAR_WEAR_KIND_COUNT] = { "Clothing", "Hair", "Eyebrows", "Eyelashes" };
    if (w) {
        snprintf(buf, cap, "%s", w->kind < KLY_CHAR_WEAR_KIND_COUNT ? wk[w->kind] : "Wear");
        return;
    }
    if (p->kind == KLY_CHAR_PART_ADDON || !p->ring_count) {
        snprintf(buf, cap, "Add-on");
        return;
    }
    size_t n = (size_t)snprintf(buf, cap, "Replaces ");
    for (uint32_t r = 0; r < p->ring_count && n < cap; ++r) {
        int k = snprintf(buf + n, cap - n, "%s%s", r ? ", " : "", p->rings[r]);
        if (k > 0) n += (size_t)k;
    }
    for (char *q = buf; *q; ++q)
        if (*q == '_') *q = ' ';
}

/* The item's kind and, below the toggle, what putting it on would take off. */
static void build_item_notes(KlyCharCreator *cc, KlyGuiBuilder *b, uint32_t ri, const char *what, const char *id,
                             const KlyCharPartDesc *p, const KlyCharWearDesc *w) {
    char kind[96], nid[96];
    item_kind(p, w, kind, sizeof kind);
    snprintf(nid, sizeof nid, "cc-%s-kind-%s", what, id);
    b_text(b, kind, "cc-note", nid);
    snprintf(nid, sizeof nid, "cc-%s-note-%s", what, id);
    cc->rows.data[ri].note = kly_gui_b_text(b, "");
    kly_gui_b_class(b, "cc-note");
    kly_gui_b_id(b, nid);
}

/* Parts: a toggle per installed part, its kind, its colour when it has its
 * own material, a note on what it would take off (the toggle greyed while
 * there is one), then a slider per declared parameter (shown while the
 * part is on). */
static void build_parts(KlyCharCreator *cc, KlyGuiBuilder *b, uint32_t tab) {
    b_text(b, "Parts", "cc-section", "cc-sec-parts");
    uint32_t n = kly_char_library_part_count(cc->lib);
    if (!n) b_text(b, "No parts installed", "cc-note", "cc-parts-none");
    for (uint32_t i = 0; i < n; ++i) {
        const KlyCharPartDesc *d = kly_char_library_part(cc->lib, i);
        char id[96];
        uint32_t ri = cc->rows.len;
        Row *row = add_row(cc, ROW_PART, i, tab);
        snprintf(id, sizeof id, "cc-row-part-%s", d->id);
        row->node = kly_gui_b_open(b, KLY_GUI_BOX, id);
        kly_gui_b_class(b, "cc-row");
        snprintf(id, sizeof id, "cc-part-%s", d->id);
        build_toggle_button(cc, b, ri, id, d->label[0] ? d->label : d->id);
        build_item_notes(cc, b, ri, "part", d->id, d, NULL);
        if (d->material || d->has_color) { /* (or a hoof in its own colour) */
            snprintf(id, sizeof id, "cc-pc-%s", d->id);
            build_swatches(cc, b, &cc->rows.data[ri], ri, id, (Palette){ p_part, KLY_ARRAY_COUNT(p_part) });
        }
        kly_gui_b_close(b);
        for (uint32_t k = 0; k < d->param_count; ++k) {
            char label[KLY_CHAR_PART_PARAM_NAME_MAX];
            param_label(d->params[k].name, label, sizeof label);
            uint32_t pi = cc->rows.len;
            Row *pr = add_row(cc, ROW_PART_PARAM, i, tab);
            pr->sub = k;
            snprintf(id, sizeof id, "cc-row-pp-%s-%u", d->id, k);
            pr->node = kly_gui_b_open(b, KLY_GUI_BOX, id);
            kly_gui_b_class(b, "cc-row");
            kly_gui_b_open(b, KLY_GUI_BOX, NULL);
            kly_gui_b_class(b, "cc-head");
            b_text(b, label, "cc-label", NULL);
            snprintf(id, sizeof id, "cc-pv-%s-%u", d->id, k);
            cc->rows.data[pi].value = kly_gui_b_text(b, "");
            kly_gui_b_class(b, "cc-value");
            kly_gui_b_id(b, id);
            kly_gui_b_close(b);
            snprintf(id, sizeof id, "cc-pp-%s-%u", d->id, k);
            cc->rows.data[pi].control = kly_gui_b_slider(b, id, d->params[k].min, d->params[k].max, d->params[k].def, 0);
            kly_gui_b_class(b, "cc-slider");
            row_map(cc, cc->rows.data[pi].control, pi, -1);
            kly_gui_b_close(b);
        }
    }
}

/* Wear: a toggle per installed item, its kind, what it would take off,
 * and its tint. */
static void build_wear(KlyCharCreator *cc, KlyGuiBuilder *b, uint32_t tab) {
    b_text(b, "Wear", "cc-section", "cc-sec-wear");
    uint32_t n = kly_char_library_wear_count(cc->lib);
    if (!n) b_text(b, "No wear installed", "cc-note", "cc-wear-none");
    for (uint32_t i = 0; i < n; ++i) {
        const KlyCharWearDesc *d = kly_char_library_wear(cc->lib, i);
        char id[96];
        uint32_t ri = cc->rows.len;
        Row *row = add_row(cc, ROW_WEAR, i, tab);
        snprintf(id, sizeof id, "cc-row-wear-%s", d->id);
        row->node = kly_gui_b_open(b, KLY_GUI_BOX, id);
        kly_gui_b_class(b, "cc-row");
        snprintf(id, sizeof id, "cc-wear-%s", d->id);
        build_toggle_button(cc, b, ri, id, d->label[0] ? d->label : d->id);
        build_item_notes(cc, b, ri, "wear", d->id, NULL, d);
        snprintf(id, sizeof id, "cc-wt-%s", d->id);
        build_swatches(cc, b, &cc->rows.data[ri], ri, id, (Palette){ p_tint, KLY_ARRAY_COUNT(p_tint) });
        kly_gui_b_close(b);
    }
}

/* Toggles that are the game's rendering and rig choices, not part of a look. */
static bool rig_toggle(const char *id) { return !strcmp(id, "live_morphs") || !strcmp(id, "aligned_rest"); }

/* One tab page: sections per group, rows in metadata order. */
static void build_page(KlyCharCreator *cc, KlyGuiBuilder *b, uint32_t tab) {
    for (uint32_t g = 0; g < KLY_CHAR_GROUP_COUNT; ++g) {
        if (!(g_tabs[tab].groups & (1u << g))) continue;
        bool any = false;
        for (uint32_t i = 0; i < kly_char_param_count(); ++i) any = any || kly_char_param_info(i)->group == g;
        for (uint32_t i = 0; i < kly_char_choice_count(); ++i) any = any || kly_char_choice_info(i)->group == g;
        for (uint32_t i = 0; i < kly_char_toggle_count(); ++i)
            any = any || (kly_char_toggle_info(i)->group == g && !rig_toggle(kly_char_toggle_info(i)->id));
        for (uint32_t i = 0; i < kly_char_color_count(); ++i) any = any || kly_char_color_info(i)->group == g;
        if (g == KLY_CHAR_GROUP_CLOTHING) any = true;
        if (!any) continue;
        char id[64];
        snprintf(id, sizeof id, "cc-sec-%u", g);
        b_text(b, kly_char_group_label((KlyCharGroup)g), "cc-section", id);
        for (uint32_t i = 0; i < kly_char_param_count(); ++i)
            if (kly_char_param_info(i)->group == g) build_param(cc, b, i, tab);
        for (uint32_t i = 0; i < kly_char_choice_count(); ++i)
            if (kly_char_choice_info(i)->group == g) build_choice(cc, b, i, tab);
        for (uint32_t i = 0; i < kly_char_toggle_count(); ++i)
            if (kly_char_toggle_info(i)->group == g && !rig_toggle(kly_char_toggle_info(i)->id))
                build_toggle(cc, b, i, tab);
        for (uint32_t i = 0; i < kly_char_color_count(); ++i)
            if (kly_char_color_info(i)->group == g) build_color(cc, b, i, tab);
        if (g == KLY_CHAR_GROUP_CLOTHING)
            for (int k = 0; k < KLY_CHAR_GARMENT_COUNT; ++k) {
                if (kly_char_garment_layer((KlyCharGarmentKind)k) == 0) continue; /* underwear: the cover toggles */
                char gid[96];
                uint32_t ri = cc->rows.len;
                Row *row = add_row(cc, ROW_GARMENT, (uint32_t)k, tab);
                const char *name = kly_char_garment_id((KlyCharGarmentKind)k);
                snprintf(gid, sizeof gid, "cc-row-g-%s", name);
                row->node = kly_gui_b_open(b, KLY_GUI_BOX, gid);
                kly_gui_b_class(b, "cc-row");
                snprintf(gid, sizeof gid, "cc-g-%s", name);
                KlyEntity t = kly_gui_b_button(b, gid, NULL);
                kly_gui_b_class(b, "cc-toggle");
                kly_gui_b_text(b, kly_char_garment_label((KlyCharGarmentKind)k));
                KlyEntity v = kly_gui_b_text(b, "Off");
                kly_gui_b_class(b, "cc-value");
                kly_gui_b_close(b);
                cc->rows.data[ri].control = t;
                cc->rows.data[ri].value = v;
                row_map(cc, t, ri, -1);
                snprintf(gid, sizeof gid, "cc-gc-%s", name);
                build_swatches(cc, b, &cc->rows.data[ri], ri, gid, (Palette){ p_cloth, KLY_ARRAY_COUNT(p_cloth) });
                kly_gui_b_close(b);
            }
    }
    if (tab == TAB_BODY) build_parts(cc, b, tab);
    if (tab == TAB_CLOTHING) build_wear(cc, b, tab);
}

static void build(KlyCharCreator *cc) {
    KlyGuiBuilder b;
    kly_gui_build_begin(&b, cc->gui, cc->desc.parent);
    cc->root = kly_gui_b_open(&b, KLY_GUI_BOX, "cc-root");
    kly_gui_b_prop(&b, "width", "100%");
    kly_gui_b_prop(&b, "height", "100%");
    kly_gui_b_open(&b, KLY_GUI_BOX, "cc-panel");
    b_text(&b, cc->title, NULL, "cc-title");
    kly_gui_b_open(&b, KLY_GUI_BOX, "cc-tabs");
    for (uint32_t t = 0; t < TAB_COUNT; ++t) {
        char id[32];
        snprintf(id, sizeof id, "cc-tab-%u", t);
        cc->tabs[t] = b_button(&b, id, g_tabs[t].label, "cc-tab");
    }
    kly_gui_b_close(&b);
    kly_gui_b_open(&b, KLY_GUI_SCROLL, "cc-scroll");
    for (uint32_t t = 0; t < TAB_COUNT; ++t) {
        char id[32];
        snprintf(id, sizeof id, "cc-page-%u", t);
        cc->pages[t] = kly_gui_b_open(&b, KLY_GUI_BOX, id);
        kly_gui_b_class(&b, "cc-page");
        build_page(cc, &b, t);
        kly_gui_b_close(&b);
    }
    kly_gui_b_close(&b);
    /* presets */
    if (cc->dir_count) {
        kly_gui_b_open(&b, KLY_GUI_BOX, "cc-presets");
        kly_gui_b_class(&b, "cc-actions");
        if (cc->save_dir >= 0) {
            cc->preset_name = kly_gui_b_leaf(&b, KLY_GUI_EDIT, "cc-preset-name");
            kly_gui_b_prop(&b, "width", "180");
            kly_gui_b_class(&b, "cc-button");
            b_button(&b, "cc-preset-save", "Save preset", "cc-button");
        }
        cc->preset_box = kly_gui_b_open(&b, KLY_GUI_BOX, "cc-preset-list");
        kly_gui_b_class(&b, "cc-actions");
        kly_gui_b_close(&b);
        kly_gui_b_close(&b);
    }
    kly_gui_b_open(&b, KLY_GUI_BOX, "cc-edit");
    kly_gui_b_class(&b, "cc-actions");
    b_button(&b, "cc-random", "Randomize", "cc-button");
    b_button(&b, "cc-undo", "Undo", "cc-button");
    b_button(&b, "cc-redo", "Redo", "cc-button");
    b_button(&b, "cc-cancel", "Cancel", "cc-button");
    b_button(&b, "cc-done", "Done", "cc-button cc-primary");
    kly_gui_b_close(&b);
    kly_gui_b_close(&b); /* panel */
    kly_gui_b_open(&b, KLY_GUI_BOX, "cc-side");
    cc->preview = kly_gui_b_button(&b, "cc-preview", NULL); /* drag to orbit, wheel to zoom */
    kly_gui_b_flags(&b, KLY_GUI_WHEEL);
    kly_gui_b_close(&b);
    kly_gui_b_open(&b, KLY_GUI_BOX, "cc-poses");
    kly_gui_b_class(&b, "cc-toolbar");
    b_text(&b, "Pose", "cc-label", NULL);
    b_button(&b, "cc-pose-0", "Rest", "cc-option");
    b_button(&b, "cc-pose-1", "Idle", "cc-option");
    b_button(&b, "cc-pose-2", "Wave", "cc-option");
    kly_gui_b_close(&b);
    kly_gui_b_open(&b, KLY_GUI_BOX, "cc-exprs");
    kly_gui_b_class(&b, "cc-toolbar");
    b_text(&b, "Expression", "cc-label", NULL);
    b_button(&b, "cc-expr-0", "Neutral", "cc-option");
    b_button(&b, "cc-expr-1", "Smile", "cc-option");
    b_button(&b, "cc-expr-2", "Surprise", "cc-option");
    b_button(&b, "cc-expr-3", "Blink", "cc-option");
    kly_gui_b_close(&b);
    kly_gui_b_open(&b, KLY_GUI_BOX, "cc-view");
    kly_gui_b_class(&b, "cc-toolbar");
    b_text(&b, "View", "cc-label", NULL);
    b_button(&b, "cc-orbit-left", "Turn left", "cc-button");
    b_button(&b, "cc-orbit-right", "Turn right", "cc-button");
    b_button(&b, "cc-zoom-in", "Closer", "cc-button");
    b_button(&b, "cc-zoom-out", "Farther", "cc-button");
    kly_gui_b_close(&b);
    kly_gui_b_close(&b); /* side */
    kly_gui_b_close(&b); /* root */
    if (!kly_gui_build_end(&b)) kly_log_error("char creator: %s", b.error);
}

/* ---- presets ---- */

static void presets_free(KlyCharCreator *cc) {
    kly_vec_foreach(Preset, p, &cc->presets) kly_free(p->name);
    kly_vec_clear(&cc->presets);
}

static int cmp_name(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

/* Every directory's .kchar files (directories in order, names sorted),
 * and the list: each directory's label over its presets. */
static void list_presets(KlyCharCreator *cc) {
    presets_free(cc);
    for (uint32_t d = 0; d < cc->dir_count; ++d) {
        KlyPathList all = { 0 };
        kly_fs_list(cc->dirs[d].path, &all);
        if (all.len > 1) qsort(all.data, all.len, sizeof(char *), cmp_name);
        for (uint32_t i = 0; i < all.len; ++i) {
            size_t n = strlen(all.data[i]);
            if (n > 6 && !strcmp(all.data[i] + n - 6, ".kchar")) kly_vec_push(&cc->presets, ((Preset){ kly_strndup(all.data[i], n - 6), d }));
        }
        kly_fs_list_free(&all);
    }
    if (!cc->preset_box) return;
    while (kly_gui_child_count(cc->gui, cc->preset_box)) kly_gui_node_destroy(cc->gui, kly_gui_child(cc->gui, cc->preset_box, 0));
    KlyGuiBuilder b;
    kly_gui_build_begin(&b, cc->gui, cc->preset_box);
    for (uint32_t i = 0; i < cc->presets.len; ++i) {
        uint32_t d = cc->presets.data[i].dir;
        char id[32];
        if (!i || cc->presets.data[i - 1].dir != d) {
            snprintf(id, sizeof id, "cc-preset-dir-%u", d);
            b_text(&b, cc->dirs[d].label, "cc-label", id);
        }
        snprintf(id, sizeof id, "cc-preset-%u", i);
        b_button(&b, id, cc->presets.data[i].name, "cc-option");
    }
    kly_gui_build_end(&b);
}

uint32_t kly_char_creator_preset_count(const KlyCharCreator *cc) { return cc->presets.len; }
const char *kly_char_creator_preset_name(const KlyCharCreator *cc, uint32_t i) {
    return i < cc->presets.len ? cc->presets.data[i].name : NULL;
}
const char *kly_char_creator_preset_label(const KlyCharCreator *cc, uint32_t i) {
    return i < cc->presets.len ? cc->dirs[cc->presets.data[i].dir].label : NULL;
}

/* ---- syncing the controls ---- */

static bool toggle_visible(const KlyCharCreator *cc, const KlyCharToggleInfo *in) {
    const KlyCharacter *c = &cc->c;
    if (!strcmp(in->id, "nudity"))
        return kly_char_is_adult(c) && cc->gates.project_nudity && cc->gates.player_nudity; /* only where nudity can happen */
    if (!strncmp(in->id, "prosthetic_", 11)) {
        static const char *const limbs[4] = { "arm_left", "arm_right", "leg_left", "leg_right" };
        for (int l = 0; l < 4; ++l)
            if (!strcmp(in->id + 11, limbs[l])) return c->limbs[l].cut != KLY_CHAR_LIMB_FULL;
    }
    if (!strcmp(in->id, "cover_top")) return !kly_char_nudity_allowed(c, &cc->gates) && cc->gates.cover == KLY_CHAR_COVER_UNDERWEAR;
    return true;
}

static bool color_visible(const KlyCharCreator *cc, const KlyCharColorInfo *in) {
    const KlyCharacter *c = &cc->c;
    if (!strcmp(in->id, "iris_right")) return c->eyes.heterochromia;
    if (!strcmp(in->id, "hair_dye")) return c->hair.dyed;
    if (!strcmp(in->id, "glasses")) return c->accessories.glasses != KLY_CHAR_GLASSES_NONE;
    if (!strcmp(in->id, "hearing_aids")) return c->accessories.hearing_aids != KLY_CHAR_HEARING_NONE;
    if (!strncmp(in->id, "prosthetic_", 11)) {
        static const char *const limbs[4] = { "arm_left", "arm_right", "leg_left", "leg_right" };
        for (int l = 0; l < 4; ++l)
            if (!strcmp(in->id + 11, limbs[l])) return c->limbs[l].cut != KLY_CHAR_LIMB_FULL && c->limbs[l].prosthetic;
    }
    return true;
}

static bool row_visible(const KlyCharCreator *cc, const Row *r) {
    switch (r->kind) {
    case ROW_PARAM:
    case ROW_TONE: return kly_char_param_available(&cc->c, r->index, &cc->gates);
    case ROW_CHOICE: return kly_char_choice_available(&cc->c, r->index, &cc->gates);
    case ROW_TOGGLE: return toggle_visible(cc, kly_char_toggle_info(r->index));
    case ROW_COLOR: return color_visible(cc, kly_char_color_info(r->index));
    case ROW_GARMENT:
    case ROW_PART:
    case ROW_WEAR: return true;
    case ROW_PART_PARAM: return kly_char_find_part(&cc->c, kly_char_library_part(cc->lib, r->index)->id) >= 0;
    }
    return true;
}

static void set_checked(KlyCharCreator *cc, KlyEntity e, bool on) {
    if (((kly_gui_flags(cc->gui, e) & KLY_GUI_CHECKED) != 0) != on) kly_gui_set_flags(cc->gui, e, KLY_GUI_CHECKED, on);
}

static void set_hidden(KlyCharCreator *cc, KlyEntity e, bool hidden) {
    if (((kly_gui_flags(cc->gui, e) & KLY_GUI_HIDDEN) != 0) != hidden) kly_gui_set_flags(cc->gui, e, KLY_GUI_HIDDEN, hidden);
}

static void set_text_if(KlyCharCreator *cc, KlyEntity e, const char *t) {
    const char *cur = kly_gui_text(cc->gui, e);
    if (!cur || strcmp(cur, t) != 0) kly_gui_set_text(cc->gui, e, t);
}

static Palette row_palette(const Row *r) {
    switch (r->kind) {
    case ROW_GARMENT: return (Palette){ p_cloth, KLY_ARRAY_COUNT(p_cloth) };
    case ROW_PART: return (Palette){ p_part, KLY_ARRAY_COUNT(p_part) };
    case ROW_WEAR: return (Palette){ p_tint, KLY_ARRAY_COUNT(p_tint) };
    default: return palette_for(kly_char_color_info(r->index)->id);
    }
}

/* What putting on the part or wear item `id` would take off ("Takes off
 * Horns, Boots"), or "". */
static void part_note(const KlyCharCreator *cc, const char *id, char *buf, size_t cap) {
    buf[0] = 0;
    size_t n = 0;
    const KlyCharacter *c = &cc->c;
    for (uint32_t pass = 0; pass < 2; ++pass) {
        uint32_t count = pass ? c->wear.len : c->parts.len;
        for (uint32_t i = 0; i < count && n < cap; ++i) {
            const char *other = pass ? c->wear.data[i].id : c->parts.data[i].id;
            if (!strcmp(other, id) || !kly_char_library_conflict(cc->lib, id, other)) continue;
            const char *label = other;
            if (pass) {
                const KlyCharWearDesc *w = kly_char_library_find_wear(cc->lib, other);
                if (w && w->label[0]) label = w->label;
            } else {
                const KlyCharPartDesc *p = kly_char_library_find_part(cc->lib, other);
                if (p && p->label[0]) label = p->label;
            }
            int k = snprintf(buf + n, cap - n, "%s%s", n ? ", " : "Takes off ", label);
            if (k > 0) n += (size_t)k;
        }
    }
}

static void format_part_value(const KlyCharPartParam *q, float v, char *buf, size_t cap) {
    if (q->min >= 0 && q->max <= 1) snprintf(buf, cap, "%.0f%%", (double)(v * 100.0f));
    else snprintf(buf, cap, "%.2f", (double)v);
}

static void sync_swatches(KlyCharCreator *cc, const Row *r, KlyVec3 value, bool on) {
    KlyEntity parent = kly_gui_parent(cc->gui, r->first_opt);
    for (uint32_t k = 0; k < r->opt_count; ++k) {
        KlyEntity sw = kly_gui_child(cc->gui, parent, k);
        Palette pal = row_palette(r);
        set_checked(cc, sw, on && k < pal.n && color_near(value, pal.c[k]));
    }
}

/* The note on what the item would take off, its toggle greyed while there
 * is one (still clickable: putting it on takes the others off). */
static void sync_note(KlyCharCreator *cc, Row *r, const char *id, bool on) {
    char note[160];
    if (on) note[0] = 0;
    else part_note(cc, id, note, sizeof note);
    set_text_if(cc, r->note, note);
    set_hidden(cc, r->note, note[0] == 0);
    bool dim = note[0] != 0;
    if (dim != r->dimmed) kly_gui_set_float(cc->gui, r->control, KLY_GUI_P_OPACITY, dim ? 0.5f : 1.0f);
    r->dimmed = dim;
}

static void sync(KlyCharCreator *cc) {
    KlyCharacter *c = &cc->c;
    bool tab_any[TAB_COUNT] = { 0 };
    char buf[64];
    kly_vec_foreach(Row, r, &cc->rows) {
        bool vis = row_visible(cc, r);
        set_hidden(cc, r->node, !vis);
        if (vis) tab_any[r->tab] = true;
        switch (r->kind) {
        case ROW_PARAM:
        case ROW_TONE: {
            const KlyCharParamInfo *in = kly_char_param_info(r->index);
            float lo, hi, v = kly_char_get(c, r->index);
            kly_char_param_range(r->index, &cc->gates, &lo, &hi);
            kly_gui_set_slider(cc->gui, r->control, lo, hi, 0);
            if (kly_gui_value(cc->gui, r->control) != v) kly_gui_set_value(cc->gui, r->control, v);
            format_value(in, v, buf, sizeof buf);
            set_text_if(cc, r->value, buf);
            if (r->kind == ROW_TONE) {
                KlyEntity parent = kly_gui_parent(cc->gui, r->first_opt);
                int near = (int)lroundf(v * (TONE_SWATCHES - 1));
                for (uint32_t k = 0; k < r->opt_count; ++k) {
                    KlyEntity sw = kly_gui_child(cc->gui, parent, k);
                    float t = (float)k / (TONE_SWATCHES - 1);
                    kly_gui_set_color(cc->gui, sw, KLY_GUI_P_BACKGROUND,
                                      rgba_of(kly_char_skin_srgb(t, (KlyCharUndertone)c->skin.undertone, c->skin.undertone_strength)));
                    set_checked(cc, sw, (int)k == near && fabsf(t - v) < 0.5f / (TONE_SWATCHES - 1));
                }
            }
            break;
        }
        case ROW_CHOICE: {
            const KlyCharChoiceInfo *in = kly_char_choice_info(r->index);
            int32_t v = kly_char_get_choice(c, r->index);
            KlyEntity parent = kly_gui_parent(cc->gui, r->first_opt);
            for (uint32_t k = 0; k < r->opt_count; ++k) set_checked(cc, kly_gui_child(cc->gui, parent, k), (int32_t)k == v);
            if (!strcmp(in->id, "undertone"))
                for (uint32_t k = 0; k < r->opt_count; ++k) {
                    char id[32];
                    snprintf(id, sizeof id, "cc-ud-%u", k);
                    KlyEntity dot = kly_gui_find(cc->gui, r->node, id);
                    if (dot) kly_gui_set_color(cc->gui, dot, KLY_GUI_P_BACKGROUND, rgba_of(kly_char_skin_srgb(c->skin.tone, (KlyCharUndertone)k, 1.0f)));
                }
            break;
        }
        case ROW_TOGGLE: {
            bool on = kly_char_get_toggle(c, r->index);
            set_checked(cc, r->control, on);
            set_text_if(cc, r->value, on ? "On" : "Off");
            break;
        }
        case ROW_COLOR: sync_swatches(cc, r, *color_ptr(c, r->index), true); break;
        case ROW_GARMENT: {
            const KlyCharGarment *gm = worn(c, (int)r->index);
            set_checked(cc, r->control, gm != NULL);
            set_text_if(cc, r->value, gm ? "On" : "Off");
            set_hidden(cc, kly_gui_parent(cc->gui, r->first_opt), gm == NULL);
            if (gm) sync_swatches(cc, r, gm->color, true);
            break;
        }
        case ROW_PART: {
            const KlyCharPartDesc *d = kly_char_library_part(cc->lib, r->index);
            int32_t at = kly_char_find_part(c, d->id);
            set_checked(cc, r->control, at >= 0);
            set_text_if(cc, r->value, at >= 0 ? "On" : "Off");
            sync_note(cc, r, d->id, at >= 0);
            if (r->first_opt) {
                set_hidden(cc, kly_gui_parent(cc->gui, r->first_opt), at < 0);
                if (at >= 0) sync_swatches(cc, r, c->parts.data[at].color, true);
            }
            break;
        }
        case ROW_PART_PARAM: {
            const KlyCharPartDesc *d = kly_char_library_part(cc->lib, r->index);
            int32_t at = kly_char_find_part(c, d->id);
            if (at < 0) break;
            float v = c->parts.data[at].params[r->sub];
            if (kly_gui_value(cc->gui, r->control) != v) kly_gui_set_value(cc->gui, r->control, v);
            format_part_value(&d->params[r->sub], v, buf, sizeof buf);
            set_text_if(cc, r->value, buf);
            break;
        }
        case ROW_WEAR: {
            const KlyCharWearDesc *d = kly_char_library_wear(cc->lib, r->index);
            int32_t at = kly_char_find_wear(c, d->id);
            set_checked(cc, r->control, at >= 0);
            set_text_if(cc, r->value, at >= 0 ? "On" : "Off");
            sync_note(cc, r, d->id, at >= 0);
            set_hidden(cc, kly_gui_parent(cc->gui, r->first_opt), at < 0);
            if (at >= 0) sync_swatches(cc, r, c->wear.data[at].tint, true);
            break;
        }
        }
    }
    for (uint32_t t = 0; t < TAB_COUNT; ++t) {
        set_hidden(cc, cc->tabs[t], !tab_any[t]);
        set_checked(cc, cc->tabs[t], t == cc->tab);
    }
    if (!tab_any[cc->tab]) cc->tab = 0;
    for (uint32_t t = 0; t < TAB_COUNT; ++t) set_hidden(cc, cc->pages[t], t != cc->tab);
    KlyEntity undo = kly_char_creator_node(cc, "cc-undo"), redo = kly_char_creator_node(cc, "cc-redo");
    if (undo) kly_gui_set_flags(cc->gui, undo, KLY_GUI_DISABLED, cc->undo.len == 0);
    if (redo) kly_gui_set_flags(cc->gui, redo, KLY_GUI_DISABLED, cc->redo.len == 0);
    for (int p = 0; p < KLY_CHAR_POSE_COUNT; ++p) {
        char id[32];
        snprintf(id, sizeof id, "cc-pose-%d", p);
        KlyEntity e = kly_char_creator_node(cc, id);
        if (e) set_checked(cc, e, (int)cc->pose == p);
    }
    for (int x = 0; x < KLY_CHAR_EXPR_COUNT; ++x) {
        char id[32];
        snprintf(id, sizeof id, "cc-expr-%d", x);
        KlyEntity e = kly_char_creator_node(cc, id);
        if (e) set_checked(cc, e, (int)cc->expr == x);
    }
    cc->preview_dirty = true;
}

/* ---- undo ---- */

static void clear_stack(CharVec *v) {
    kly_vec_foreach(KlyCharacter, c, v) kly_char_fini(c);
    kly_vec_clear(v);
}

/* Records the state before a change; `control` groups a gesture's changes. */
static void push_undo(KlyCharCreator *cc, KlyEntity control) {
    if (control && control == cc->gesture) return;
    cc->gesture = control;
    KlyCharacter *s = kly_vec_push_zero(&cc->undo);
    kly_char_init(s);
    kly_char_copy(s, &cc->c);
    if (cc->undo.len > 200) {
        kly_char_fini(&cc->undo.data[0]);
        memmove(cc->undo.data, cc->undo.data + 1, sizeof(KlyCharacter) * (cc->undo.len - 1));
        cc->undo.len--;
    }
    clear_stack(&cc->redo);
}

static bool step(KlyCharCreator *cc, CharVec *from, CharVec *to) {
    if (!from->len) return false;
    KlyCharacter *s = kly_vec_push_zero(to);
    kly_char_init(s);
    kly_char_copy(s, &cc->c);
    KlyCharacter *prev = &kly_vec_last(from);
    kly_char_copy(&cc->c, prev);
    kly_char_fini(prev);
    from->len--;
    cc->gesture = 0;
    sync(cc);
    return true;
}

bool kly_char_creator_undo(KlyCharCreator *cc) { return step(cc, &cc->undo, &cc->redo); }
bool kly_char_creator_redo(KlyCharCreator *cc) { return step(cc, &cc->redo, &cc->undo); }
bool kly_char_creator_can_undo(const KlyCharCreator *cc) { return cc->undo.len > 0; }
bool kly_char_creator_can_redo(const KlyCharCreator *cc) { return cc->redo.len > 0; }

void kly_char_creator_set_character(KlyCharCreator *cc, const KlyCharacter *c) {
    push_undo(cc, 0);
    kly_char_copy(&cc->c, c);
    kly_char_sanitize_with_library(&cc->c, &cc->gates, cc->lib);
    cc->gesture = 0;
    sync(cc);
}

void kly_char_creator_randomize(KlyCharCreator *cc) {
    push_undo(cc, 0);
    uint64_t seed = kly_hash_combine(cc->desc.seed, ++cc->rand_count);
    kly_char_randomize(&cc->c, &cc->gates, seed, KLY_CHAR_RANDOM_ALL);
    cc->gesture = 0;
    sync(cc);
}

bool kly_char_creator_load_preset(KlyCharCreator *cc, uint32_t i) {
    if (i >= cc->presets.len) return false;
    char path[1024];
    snprintf(path, sizeof path, "%s/%s.kchar", cc->dirs[cc->presets.data[i].dir].path, cc->presets.data[i].name);
    KlyCharacter c;
    kly_char_init(&c);
    bool ok = kly_char_load(&c, path, &cc->gates, NULL);
    if (ok) {
        c.live_morphs = cc->c.live_morphs; /* rendering and rig choices of the game, not part of a look */
        c.aligned_rest = cc->c.aligned_rest;
        kly_char_creator_set_character(cc, &c);
    }
    kly_char_fini(&c);
    return ok;
}

bool kly_char_creator_save_preset(KlyCharCreator *cc, const char *name) {
    if (cc->save_dir < 0 || !name || !name[0] || strlen(name) > 64) return false;
    for (const char *p = name; *p; ++p)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == ' ' || *p == '-' || *p == '_'))
            return false;
    const char *dir = cc->dirs[cc->save_dir].path;
    kly_fs_mkdirs(dir);
    char path[1024];
    snprintf(path, sizeof path, "%s/%s.kchar", dir, name);
    bool ok = kly_char_save(&cc->c, path);
    if (ok) list_presets(cc);
    return ok;
}

/* ---- tabs, poses, camera ---- */

void kly_char_creator_select_tab(KlyCharCreator *cc, uint32_t tab) {
    if (tab >= TAB_COUNT || !kly_char_creator_tab_visible(cc, tab)) return;
    cc->tab = tab;
    sync(cc);
    kly_gui_set_scroll(cc->gui, kly_char_creator_node(cc, "cc-scroll"), 0, 0);
}
uint32_t kly_char_creator_tab(const KlyCharCreator *cc) { return cc->tab; }

bool kly_char_creator_tab_visible(const KlyCharCreator *cc, uint32_t tab) {
    kly_vec_foreach(const Row, r, &cc->rows) if (r->tab == tab && row_visible(cc, r)) return true;
    return false;
}

void kly_char_creator_set_pose(KlyCharCreator *cc, KlyCharPose pose) {
    if ((unsigned)pose >= KLY_CHAR_POSE_COUNT) return;
    cc->pose = pose;
    cc->pose_dirty = true;
    sync(cc);
}

void kly_char_creator_set_expression(KlyCharCreator *cc, KlyCharExpression e) {
    if ((unsigned)e >= KLY_CHAR_EXPR_COUNT) return;
    cc->expr = e;
    cc->expr_dirty = true;
    sync(cc);
}

void kly_char_creator_orbit(KlyCharCreator *cc, float yaw, float pitch, float zoom) {
    cc->yaw += yaw;
    cc->pitch = fminf(fmaxf(cc->pitch + pitch, -0.6f), 0.9f);
    cc->dist = fminf(fmaxf(cc->dist + zoom, 0.2f), 2.5f);
}

/* ---- pose clips ---- */

uint64_t kly_char_pose_clip_id(KlyCharPose pose) { return kly_hash_combine(kly_hash_cstr("char.pose"), (uint64_t)pose) | 1u; }

static void rot_key(KlyClip *c, const char *bone, float t, KlyVec3 axis, float angle) {
    char path[96];
    snprintf(path, sizeof path, "bone:%s.rot", bone);
    KlyQuat q = kly_quat_axis_angle(kly_v3_norm(axis), angle);
    float v[4] = { q.x, q.y, q.z, q.w };
    for (uint32_t i = 0; i < 4; ++i) kly_fcurve_insert(&kly_clip_channel(c, path, i)->curve, kly_keyframe(t, v[i]));
}

void kly_char_pose_clip(KlyCharPose pose, KlyClip *out) {
    static const char *const names[KLY_CHAR_POSE_COUNT] = { "rest", "idle", "wave" };
    kly_clip_init(out, names[pose < KLY_CHAR_POSE_COUNT ? pose : 0]);
    out->guid = kly_char_pose_clip_id(pose);
    /* keyed for identity rests: plays on bone-aligned rigs too (converted at bind) */
    out->flags = KLY_CLIP_LOOP | KLY_CLIP_IDENTITY_REST;
    out->start = 0;
    if (pose == KLY_CHAR_POSE_IDLE) {
        /* breathing and a slow weight shift, 4 s */
        out->end = 4;
        for (int k = 0; k <= 4; ++k) {
            float t = (float)k, s = (k % 2) ? 1.0f : 0.0f;
            rot_key(out, "Spine1", t, kly_v3(1, 0, 0), -0.025f * s);
            rot_key(out, "Hips", t, kly_v3(0, 0, 1), k == 1 ? 0.02f : k == 3 ? -0.02f : 0.0f);
            rot_key(out, "LeftArm", t, kly_v3(0, 0, 1), -0.08f - 0.03f * s);
            rot_key(out, "RightArm", t, kly_v3(0, 0, 1), 0.08f + 0.03f * s);
            rot_key(out, "Head", t, kly_v3(0, 1, 0), k == 1 ? 0.06f : k == 3 ? -0.06f : 0.0f);
        }
    } else if (pose == KLY_CHAR_POSE_WAVE) {
        /* the left hand raised in a wave, 2 s: the upper arm a little above
         * horizontal and a little forward of the side (the shoulder's own
         * plane), turned out so the bent elbow (some 80 degrees) holds the
         * forearm upright with the palm forward; the elbow waves the hand
         * side to side (bending and opening by some 18 degrees), the wrist
         * a little back; the other arm hangs relaxed (lowered from the rest
         * pose's A-shape), as the waving one does between waves */
        out->end = 2;
        const float S2 = 0.70710678f;
        KlyVec3 rest = kly_v3(S2, -S2, 0), hinge = kly_v3(-S2, -S2, 0); /* the elbow's hinge: the forearm forward */
        KlyVec3 up_dir = kly_v3(0.8925f, 0.1736f, 0.4162f);            /* 10 degrees up, 25 forward */
        KlyQuat raised = kly_quat_mul(kly_quat_axis_angle(up_dir, -1.4224f), kly_quat_from_to(rest, up_dir));
        for (int k = 0; k <= 8; ++k) {
            float t = 0.25f * (float)k;
            float up = k == 0 || k == 8 ? 0.0f : 1.0f;
            float swing = (k % 2) ? 1.0f : -1.0f;
            KlyQuat lowered = kly_quat_axis_angle(kly_v3(0, 0, 1), -0.55f);
            KlyQuat arm = up > 0 ? raised : lowered;
            KlyQuat fore = kly_quat_axis_angle(hinge, up * (1.40f + 0.31f * swing));
            KlyQuat hand = kly_quat_axis_angle(kly_v3(0, 0, 1), up * 0.15f);
            float a[3][4] = { { arm.x, arm.y, arm.z, arm.w }, { fore.x, fore.y, fore.z, fore.w }, { hand.x, hand.y, hand.z, hand.w } };
            static const char *const bones[3] = { "bone:LeftArm.rot", "bone:LeftForeArm.rot", "bone:LeftHand.rot" };
            for (int b = 0; b < 3; ++b)
                for (uint32_t i = 0; i < 4; ++i) kly_fcurve_insert(&kly_clip_channel(out, bones[b], i)->curve, kly_keyframe(t, a[b][i]));
            rot_key(out, "Head", t, kly_v3(0, 0, 1), 0.06f * up);
            rot_key(out, "RightArm", t, kly_v3(0, 0, 1), 0.55f);
        }
    } else {
        out->end = 1;
    }
    kly_clip_finish(out);
}

static void add_pose_clips(KlyCharCreator *cc) {
    if (!cc->desc.anim) return;
    KlyAnimLibrary *lib = kly_anim_library(cc->desc.anim);
    for (int p = 0; p < KLY_CHAR_POSE_COUNT; ++p) {
        KlyClip c;
        kly_char_pose_clip((KlyCharPose)p, &c);
        kly_anim_library_add_clip(lib, &c);
        kly_clip_free(&c);
    }
}

/* ---- preview ---- */

static const char *const g_expr_morphs[] = { "mouthSmileLeft", "mouthSmileRight", "cheekSquintLeft", "cheekSquintRight",
                                             "browInnerUp", "eyeWideLeft", "eyeWideRight", "jawOpen", "eyeBlinkLeft",
                                             "eyeBlinkRight", "browOuterUpLeft", "browOuterUpRight" };

uint32_t kly_char_creator_expression_weights(KlyCharExpression e, const char **names, float *weights, uint32_t cap) {
    float w[KLY_ARRAY_COUNT(g_expr_morphs)];
    for (size_t i = 0; i < KLY_ARRAY_COUNT(w); ++i) w[i] = NAN;
    switch (e) {
    case KLY_CHAR_EXPR_SMILE: w[0] = w[1] = 0.85f, w[2] = w[3] = 0.4f; break;
    case KLY_CHAR_EXPR_SURPRISE: w[4] = 0.9f, w[5] = w[6] = 0.8f, w[7] = 0.35f, w[10] = w[11] = 0.7f; break;
    case KLY_CHAR_EXPR_BLINK: w[8] = w[9] = 1.0f; break;
    default: break;
    }
    for (uint32_t i = 0; i < cap && i < KLY_ARRAY_COUNT(w); ++i) {
        if (names) names[i] = g_expr_morphs[i];
        if (weights) weights[i] = w[i];
    }
    return (uint32_t)KLY_ARRAY_COUNT(w);
}

KlyCharPose kly_char_creator_pose(const KlyCharCreator *cc) { return cc ? cc->pose : KLY_CHAR_POSE_REST; }
KlyCharExpression kly_char_creator_expression(const KlyCharCreator *cc) { return cc ? cc->expr : KLY_CHAR_EXPR_NEUTRAL; }

static void apply_expression(KlyCharCreator *cc) {
    KlyAnim *a = cc->desc.anim;
    KlyEntity e = cc->desc.preview_entity;
    if (!a || !e) return;
    float w[KLY_ARRAY_COUNT(g_expr_morphs)];
    kly_char_creator_expression_weights(cc->expr, NULL, w, (uint32_t)KLY_ARRAY_COUNT(w));
    bool ok = true;
    for (size_t i = 0; i < KLY_ARRAY_COUNT(w); ++i) ok = kly_anim_set_morph(a, e, g_expr_morphs[i], w[i]) && ok;
    cc->expr_dirty = !ok; /* the rig may not exist yet: retry next frame */
}

static void apply_pose(KlyCharCreator *cc) {
    KlyEcs *ecs = cc->desc.preview_ecs;
    KlyEntity e = cc->desc.preview_entity;
    cc->pose_dirty = false;
    if (!ecs || !e || !cc->desc.anim) return;
    /* type ids are per ECS: the preview's own (it may not be the global one's) */
    KlyId pid = kly_component_lookup(ecs, "KlyAnimPlayer");
    KlyAnimPlayer *p = pid ? kly_ensure_id(ecs, e, pid) : NULL;
    if (!p) return;
    p->clip = kly_char_pose_clip_id(cc->pose);
    p->time = 0;
    p->speed = 1;
    p->playing = true;
    p->loop = true;
    p->root_bone = -1;
}

/* The camera on its orbit, turned so the character shows in the middle
 * of the preview area rather than behind the panel. */
static void place_camera(KlyCharCreator *cc) {
    KlyEcs *ecs = cc->desc.preview_ecs;
    if (!ecs || !cc->desc.camera_entity || !cc->desc.preview_entity) return;
    const KlyTransform *pt = kly_get(ecs, cc->desc.preview_entity, KlyTransform);
    KlyTransform *ct = kly_get_mut(ecs, cc->desc.camera_entity, KlyTransform);
    if (!pt || !ct) return;
    float h = cc->c.shape.height * (cc->c.shape.age < KLY_CHAR_ADULT_AGE ? 0.8f : 1.0f);
    KlyGuiRect root = kly_gui_rect(cc->gui, cc->root), area = kly_gui_rect(cc->gui, cc->preview);
    float fov = (cc->desc.fov_y_deg > 0 ? cc->desc.fov_y_deg : 70.0f) * (float)KLY_DEG2RAD;
    /* the distance that fits the whole body in the preview area, times the zoom */
    float fill = root.h > 0 && area.h > 0 ? fminf(area.h / root.h, 1.0f) : 1.0f;
    float fit = 1.15f * h / (2.0f * tanf(fov * 0.5f) * fill);
    float dist = fit * cc->dist;
    bool face = cc->dist < 0.55f; /* close up: the head */
    KlyVec3 target = kly_v3_add(pt->pos, kly_quat_rotate(pt->rot, kly_v3(0, h * (face ? 0.9f : 0.52f), 0)));
    float yaw = cc->yaw, pitch = cc->pitch;
    KlyVec3 fwd_char = kly_quat_rotate(pt->rot, kly_v3(0, 0, -1)); /* the character looks down -Z (kly_char_facing) */
    float base = atan2f(fwd_char.x, fwd_char.z);
    KlyVec3 off = kly_v3(sinf(base + yaw) * cosf(pitch), sinf(pitch), cosf(base + yaw) * cosf(pitch));
    KlyVec3 eye = kly_v3_add(target, kly_v3_scale(off, dist));
    KlyVec3 dir = kly_v3_norm(kly_v3_sub(target, eye));
    /* the preview area's centre as a fraction of the viewport */
    if (root.w > 0 && root.h > 0 && area.w > 0 && area.h > 0) {
        float fx = (area.x + area.w * 0.5f - root.x) / root.w, fy = (area.y + area.h * 0.5f - root.y) / root.h;
        float tan_v = tanf(fov * 0.5f), tan_h = tan_v * root.w / root.h;
        float a = atanf((2.0f * fx - 1.0f) * tan_h), e = atanf((2.0f * fy - 1.0f) * tan_v);
        KlyVec3 right = kly_v3_norm(kly_v3_cross(dir, kly_v3(0, 1, 0)));
        dir = kly_quat_rotate(kly_quat_axis_angle(right, e), dir); /* look below the target: it shows higher */
        dir = kly_quat_rotate(kly_quat_axis_angle(kly_v3(0, 1, 0), a), dir);
    }
    KlyVec3 z = kly_v3_neg(dir), x = kly_v3_norm(kly_v3_cross(kly_v3(0, 1, 0), z)), y = kly_v3_cross(z, x);
    KlyMat4 m = kly_mat4_identity();
    m.m[0] = x.x, m.m[1] = x.y, m.m[2] = x.z;
    m.m[4] = y.x, m.m[5] = y.y, m.m[6] = y.z;
    m.m[8] = z.x, m.m[9] = z.y, m.m[10] = z.z;
    ct->pos = eye;
    ct->rot = kly_quat_from_mat4(m);
}

static void update_preview(KlyCharCreator *cc) {
    KlyEcs *ecs = cc->desc.preview_ecs;
    KlyEntity e = cc->desc.preview_entity;
    if (!ecs || !e || !kly_entity_alive(ecs, e)) return;
    if (cc->preview_dirty) {
        /* type ids are per ECS: the preview's may not be the global one's */
        KlyId cid = kly_component_lookup(ecs, "KlyCharacter");
        KlyCharacter *pc = cid ? kly_ensure_id(ecs, e, cid) : NULL;
        if (pc) {
            /* live shape morphs: a shape slider only moves weights */
            KlyCharacter tmp;
            kly_char_init(&tmp);
            kly_char_copy(&tmp, &cc->c);
            tmp.live_morphs = true;
            if (!kly_char_equal(pc, &tmp)) kly_char_copy(pc, &tmp);
            kly_char_fini(&tmp);
        }
        cc->preview_dirty = false;
    }
    if (cc->pose_dirty) apply_pose(cc);
    if (cc->expr_dirty) apply_expression(cc);
    place_camera(cc);
}

/* ---- events ---- */

static void change_param(KlyCharCreator *cc, KlyEntity control, uint32_t index, float v) {
    if (kly_char_get(&cc->c, index) == v) return;
    push_undo(cc, control);
    kly_char_set(&cc->c, index, v, &cc->gates);
    kly_char_sanitize_with_library(&cc->c, &cc->gates, cc->lib); /* e.g. a body leaving the adult range drops its permission */
    sync(cc);
}

static void click_row(KlyCharCreator *cc, KlyEntity node, Row *r, int32_t opt) {
    switch (r->kind) {
    case ROW_TONE:
        if (opt >= 0) change_param(cc, 0, r->index, (float)opt / (TONE_SWATCHES - 1));
        break;
    case ROW_CHOICE:
        if (opt >= 0 && kly_char_get_choice(&cc->c, r->index) != opt) {
            push_undo(cc, 0);
            kly_char_set_choice(&cc->c, r->index, opt, &cc->gates);
            sync(cc);
        }
        break;
    case ROW_TOGGLE:
        push_undo(cc, 0);
        kly_char_set_toggle(&cc->c, r->index, !kly_char_get_toggle(&cc->c, r->index), &cc->gates);
        sync(cc);
        break;
    case ROW_COLOR:
        if (opt >= 0) {
            Palette pal = palette_for(kly_char_color_info(r->index)->id);
            push_undo(cc, 0);
            *color_ptr(&cc->c, r->index) = pal.c[opt];
            sync(cc);
        }
        break;
    case ROW_GARMENT: {
        push_undo(cc, 0);
        int kind = (int)r->index;
        if (opt < 0) {
            const KlyCharGarment *gm = worn(&cc->c, kind);
            if (gm) {
                uint32_t at = (uint32_t)(gm - cc->c.garments.data);
                memmove(&cc->c.garments.data[at], &cc->c.garments.data[at + 1],
                        sizeof(KlyCharGarment) * (cc->c.garments.len - at - 1));
                cc->c.garments.len--;
            } else {
                kly_char_add_garment(&cc->c, (KlyCharGarmentKind)kind, p_cloth[kind % KLY_ARRAY_COUNT(p_cloth)]);
            }
        } else {
            for (uint32_t i = 0; i < cc->c.garments.len; ++i)
                if (cc->c.garments.data[i].kind == kind) cc->c.garments.data[i].color = p_cloth[opt];
        }
        sync(cc);
        break;
    }
    case ROW_PART: {
        const KlyCharPartDesc *d = kly_char_library_part(cc->lib, r->index);
        int32_t at = kly_char_find_part(&cc->c, d->id);
        if (opt < 0) {
            push_undo(cc, 0);
            if (at >= 0) kly_char_remove_part(&cc->c, d->id);
            else kly_char_add_part(&cc->c, cc->lib, d->id);
        } else if (at >= 0 && (uint32_t)opt < KLY_ARRAY_COUNT(p_part)) {
            push_undo(cc, 0);
            cc->c.parts.data[at].color = p_part[opt];
        }
        sync(cc);
        break;
    }
    case ROW_WEAR: {
        const KlyCharWearDesc *d = kly_char_library_wear(cc->lib, r->index);
        int32_t at = kly_char_find_wear(&cc->c, d->id);
        if (opt < 0) {
            push_undo(cc, 0);
            if (at >= 0) kly_char_remove_wear(&cc->c, d->id);
            else kly_char_add_wear(&cc->c, cc->lib, d->id);
        } else if (at >= 0 && (uint32_t)opt < KLY_ARRAY_COUNT(p_tint)) {
            push_undo(cc, 0);
            cc->c.wear.data[at].tint = p_tint[opt];
        }
        sync(cc);
        break;
    }
    default: break;
    }
    KLY_UNUSED(node);
}

/* A part parameter's slider: clamped to the declared range. */
static void change_part_param(KlyCharCreator *cc, const Row *r, float v) {
    const KlyCharPartDesc *d = kly_char_library_part(cc->lib, r->index);
    int32_t at = kly_char_find_part(&cc->c, d->id);
    if (at < 0) return;
    const KlyCharPartParam *q = &d->params[r->sub];
    v = isfinite(v) ? fminf(fmaxf(v, q->min), q->max) : q->def;
    if (cc->c.parts.data[at].params[r->sub] == v) return;
    push_undo(cc, r->control);
    cc->c.parts.data[at].params[r->sub] = v;
    sync(cc);
}

static bool id_is(const char *id, const char *prefix, int *n) {
    size_t l = strlen(prefix);
    if (strncmp(id, prefix, l) != 0) return false;
    if (n) *n = atoi(id + l);
    return true;
}

bool kly_char_creator_event(KlyCharCreator *cc, const KlyGuiEvent *ev) {
    if (!cc || !ev) return false;
    if (ev->type == KLY_GUI_EV_CANCEL) {
        cc->state = KLY_CHAR_CREATOR_CANCELLED;
        return true;
    }
    uint64_t v;
    if (ev->node && kly_map_get(&cc->by_node, ev->node, &v)) {
        Row *r = &cc->rows.data[(v >> 8) - 1];
        int32_t opt = (int32_t)(v & 0xFF) - 1;
        if (ev->type == KLY_GUI_EV_CHANGED && (r->kind == ROW_PARAM || r->kind == ROW_TONE) && ev->node == r->control) {
            change_param(cc, r->control, r->index, (float)ev->value);
        } else if (ev->type == KLY_GUI_EV_CHANGED && r->kind == ROW_PART_PARAM && ev->node == r->control) {
            change_part_param(cc, r, (float)ev->value);
        } else if (ev->type == KLY_GUI_EV_DRAG_END) {
            cc->gesture = 0; /* the next drag is a new step */
        } else if (ev->type == KLY_GUI_EV_CLICK) {
            cc->gesture = 0;
            click_row(cc, ev->node, r, opt);
        }
        return true;
    }
    if (ev->node == cc->preview) {
        if (ev->type == KLY_GUI_EV_DRAG) kly_char_creator_orbit(cc, -ev->dx * 0.01f, ev->dy * 0.005f, 0);
        /* wheel away from the user: closer, by a tenth of the distance per step */
        if (ev->type == KLY_GUI_EV_WHEEL) kly_char_creator_orbit(cc, 0, 0, -0.1f * ev->dy * cc->dist);
        return true;
    }
    const char *id = ev->node ? kly_gui_id(cc->gui, ev->node) : NULL;
    if (!id || strncmp(id, "cc-", 3) != 0) return false;
    if (ev->type != KLY_GUI_EV_CLICK) return true;
    cc->gesture = 0;
    int n = 0;
    if (!strcmp(id, "cc-done")) cc->state = KLY_CHAR_CREATOR_ACCEPTED;
    else if (!strcmp(id, "cc-cancel")) cc->state = KLY_CHAR_CREATOR_CANCELLED;
    else if (!strcmp(id, "cc-random")) kly_char_creator_randomize(cc);
    else if (!strcmp(id, "cc-undo")) kly_char_creator_undo(cc);
    else if (!strcmp(id, "cc-redo")) kly_char_creator_redo(cc);
    else if (!strcmp(id, "cc-orbit-left")) kly_char_creator_orbit(cc, 0.4f, 0, 0);
    else if (!strcmp(id, "cc-orbit-right")) kly_char_creator_orbit(cc, -0.4f, 0, 0);
    else if (!strcmp(id, "cc-zoom-in")) kly_char_creator_orbit(cc, 0, 0, -0.25f);
    else if (!strcmp(id, "cc-zoom-out")) kly_char_creator_orbit(cc, 0, 0, 0.25f);
    else if (!strcmp(id, "cc-preset-save")) {
        const char *name = cc->preset_name ? kly_gui_text(cc->gui, cc->preset_name) : NULL;
        kly_char_creator_save_preset(cc, name);
    } else if (id_is(id, "cc-tab-", &n)) kly_char_creator_select_tab(cc, (uint32_t)n);
    else if (id_is(id, "cc-pose-", &n)) kly_char_creator_set_pose(cc, (KlyCharPose)n);
    else if (id_is(id, "cc-expr-", &n)) kly_char_creator_set_expression(cc, (KlyCharExpression)n);
    else if (id_is(id, "cc-preset-", &n)) kly_char_creator_load_preset(cc, (uint32_t)n);
    return true;
}

/* ---- lifetime ---- */

KlyCharCreator *kly_char_creator_open(const KlyCharCreatorDesc *desc) {
    if (!desc || !desc->gui) {
        kly_log_error("char creator: needs a kgui context");
        return NULL;
    }
    KlyCharCreator *cc = KLY_NEW(KlyCharCreator);
    cc->desc = *desc;
    cc->gui = desc->gui;
    cc->gates = desc->gates;
    cc->lib = desc->library;
    snprintf(cc->title, sizeof cc->title, "%s", desc->title ? desc->title : "Create your character");
    cc->desc.title = cc->title;
    cc->save_dir = -1;
    for (uint32_t i = 0; i <= desc->preset_dir_count && cc->dir_count < CC_MAX_PRESET_DIRS; ++i) {
        KlyCharPresetDir d = i < desc->preset_dir_count && desc->preset_dirs ? desc->preset_dirs[i]
                                                                               : (KlyCharPresetDir){ desc->preset_dir, "Saved", true };
        if (!d.path || !d.path[0]) continue;
        PresetDir *pd = &cc->dirs[cc->dir_count];
        pd->path = kly_strdup(d.path);
        pd->label = kly_strdup(d.label && d.label[0] ? d.label : "Presets");
        pd->writable = d.writable;
        if (d.writable && cc->save_dir < 0) cc->save_dir = (int32_t)cc->dir_count;
        cc->dir_count++;
    }
    cc->desc.preset_dir = NULL;
    cc->desc.preset_dirs = NULL;
    cc->desc.preset_dir_count = 0;
    cc->desc.style = NULL;
    kly_char_init(&cc->c);
    if (desc->initial) kly_char_copy(&cc->c, desc->initial);
    kly_char_sanitize_with_library(&cc->c, &cc->gates, cc->lib);
    cc->dist = 1.0f; /* the whole body fits the preview area */
    cc->pitch = 0.08f;
    cc->pose = KLY_CHAR_POSE_IDLE;
    cc->pose_dirty = cc->expr_dirty = true;
    cc->sheets[0] = kly_gui_load_style(cc->gui, kly_str(g_style), "char_creator");
    if (desc->style) cc->sheets[1] = kly_gui_load_style(cc->gui, kly_str(desc->style), "char_creator.custom");
    build(cc);
    list_presets(cc);
    add_pose_clips(cc);
    sync(cc);
    return cc;
}

void kly_char_creator_close(KlyCharCreator *cc) {
    if (!cc) return;
    if (cc->root) kly_gui_node_destroy(cc->gui, cc->root);
    for (int i = 0; i < 2; ++i)
        if (cc->sheets[i]) kly_gui_unload_style(cc->gui, cc->sheets[i]);
    if (cc->desc.anim) {
        KlyEcs *ecs = cc->desc.preview_ecs;
        KlyId pid = ecs ? kly_component_lookup(ecs, "KlyAnimPlayer") : 0;
        KlyAnimPlayer *p = pid && cc->desc.preview_entity ? kly_get_mut_id(ecs, cc->desc.preview_entity, pid) : NULL;
        if (p) p->clip = 0;
        for (size_t i = 0; i < KLY_ARRAY_COUNT(g_expr_morphs); ++i)
            kly_anim_set_morph(cc->desc.anim, cc->desc.preview_entity, g_expr_morphs[i], NAN);
        for (int k = 0; k < KLY_CHAR_POSE_COUNT; ++k)
            kly_anim_library_remove_clip(kly_anim_library(cc->desc.anim), kly_char_pose_clip_id((KlyCharPose)k));
    }
    kly_vec_free(&cc->rows);
    kly_map_free(&cc->by_node);
    clear_stack(&cc->undo);
    clear_stack(&cc->redo);
    kly_vec_free(&cc->undo);
    kly_vec_free(&cc->redo);
    presets_free(cc);
    kly_vec_free(&cc->presets);
    for (uint32_t d = 0; d < cc->dir_count; ++d) {
        kly_free(cc->dirs[d].path);
        kly_free(cc->dirs[d].label);
    }
    kly_char_fini(&cc->c);
    kly_free(cc);
}

KlyCharCreatorState kly_char_creator_update(KlyCharCreator *cc, float dt) {
    KLY_UNUSED(dt);
    if (!cc) return KLY_CHAR_CREATOR_CANCELLED;
    update_preview(cc);
    return cc->state;
}

KlyCharCreatorState kly_char_creator_state(const KlyCharCreator *cc) { return cc ? cc->state : KLY_CHAR_CREATOR_CANCELLED; }
const KlyCharacter *kly_char_creator_character(const KlyCharCreator *cc) { return &cc->c; }

void kly_char_creator_set_gates(KlyCharCreator *cc, const KlyCharGates *g) {
    cc->gates = *g;
    kly_char_sanitize_with_library(&cc->c, &cc->gates, cc->lib);
    sync(cc);
}

KlyEntity kly_char_creator_root(const KlyCharCreator *cc) { return cc->root; }
KlyEntity kly_char_creator_node(const KlyCharCreator *cc, const char *id) { return kly_gui_find(cc->gui, cc->root, id); }
