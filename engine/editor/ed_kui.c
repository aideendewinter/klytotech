/* Klytotech editor — the kui_ widget layer over Dear ImGui.
 *
 * Every widget records its screen rectangle under its label (the UI test
 * anchors behind kly_editor_ui_find), so tests and automation can click any
 * named control without pixel coordinates. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/ecs.h"
#include "kly/world.h"

#include <float.h>
#include <stdarg.h>
#include <stdio.h>

KlyEditor *ed_current;
EdKuiKeySlot ed_kui_key;

static bool g_started, g_finished;

static const EdTheme *theme(void) {
    return ed_current ? (ed_current->light ? &ed_current->theme_light : &ed_current->theme_dark) : NULL;
}
static ImVec4 tcol(EdColor c) {
    const EdTheme *t = theme();
    return t ? ed_rgba_v4(t->colors[c]) : ed_v4(1, 1, 1, 1);
}

/* ---- anchors ---- */

void ed_kui_begin_frame(KlyEditor *ed) {
    kly_map_clear(&ed->anchors);
    kly_vec_clear(&ed->anchor_rects);
}

static void anchor_put(KlyEditor *ed, KlyStr key, KlyEditorRect r) {
    uint64_t h = kly_hash_str(key);
    uint64_t *slot = kly_map_get_ptr(&ed->anchors, h);
    if (slot) {
        ed->anchor_rects.data[*slot] = r;
        return;
    }
    kly_vec_push(&ed->anchor_rects, r);
    kly_map_set(&ed->anchors, h, ed->anchor_rects.len - 1);
}

void ed_kui_anchor_rect(const char *label, float x, float y, float w, float h) {
    if (!ed_current || !label) return;
    KlyEditorRect r = { x, y, w, h };
    anchor_put(ed_current, kly_str(label), r);
    const char *hash = strstr(label, "##");
    if (hash && hash != label) anchor_put(ed_current, (KlyStr){ label, (size_t)(hash - label) }, r);
    /* Labels that start with an icon are also found by their text. */
    const unsigned char *u = (const unsigned char *)label;
    if (u[0] == 0xef && u[1] && u[2] && u[3] == ' ') {
        const char *text = label + 4;
        size_t n = hash ? (size_t)(hash - text) : strlen(text);
        if (n) anchor_put(ed_current, (KlyStr){ text, n }, r);
    }
}

void ed_kui_anchor(const char *label) {
    ImVec2 a = igGetItemRectMin(), b = igGetItemRectMax();
    ed_kui_anchor_rect(label, a.x, a.y, b.x - a.x, b.y - a.y);
}

bool kly_editor_ui_find(const KlyEditor *ed, const char *label, KlyEditorRect *out) {
    uint64_t i;
    if (!kly_map_get(&ed->anchors, kly_hash_cstr(label), &i)) return false;
    if (out) *out = ed->anchor_rects.data[i];
    return true;
}

static void track(void) {
    g_started |= igIsItemActivated();
    g_finished |= igIsItemDeactivatedAfterEdit();
}
static void reset_track(void) { g_started = g_finished = false; }

bool kui_edit_started(void) { return g_started; }
bool kui_edit_finished(void) { return g_finished; }
bool kui_item_hovered(void) { return igIsItemHovered(0); }
bool kui_item_clicked(void) { return igIsItemClicked(0); }
bool kui_item_double_clicked(void) { return igIsItemHovered(0) && igIsMouseDoubleClicked_Nil(0); }

/* ---- text ---- */

#define VFMT(buf, fmt)                                                                             \
    char buf[1024];                                                                                \
    do {                                                                                           \
        va_list ap;                                                                                \
        va_start(ap, fmt);                                                                         \
        vsnprintf(buf, sizeof buf, fmt, ap);                                                       \
        va_end(ap);                                                                                \
    } while (0)

void kui_text(const char *fmt, ...) {
    VFMT(buf, fmt);
    igTextUnformatted(buf, NULL);
    ed_kui_anchor(buf);
}
void kui_text_dim(const char *fmt, ...) {
    VFMT(buf, fmt);
    igPushStyleColor_Vec4(ImGuiCol_Text, tcol(ED_COL_TEXT_DIM));
    igTextUnformatted(buf, NULL);
    igPopStyleColor(1);
    ed_kui_anchor(buf);
}
void kui_text_accent(const char *fmt, ...) {
    VFMT(buf, fmt);
    igPushStyleColor_Vec4(ImGuiCol_Text, tcol(ED_COL_ACCENT));
    igTextUnformatted(buf, NULL);
    igPopStyleColor(1);
    ed_kui_anchor(buf);
}
void kui_text_error(const char *fmt, ...) {
    VFMT(buf, fmt);
    igPushStyleColor_Vec4(ImGuiCol_Text, tcol(ED_COL_ERROR));
    igTextUnformatted(buf, NULL);
    igPopStyleColor(1);
    ed_kui_anchor(buf);
}
void kui_text_mono(const char *fmt, ...) {
    VFMT(buf, fmt);
    if (ed_current && ed_current->font_mono) igPushFont(ed_current->font_mono, 0.0f);
    igTextUnformatted(buf, NULL);
    if (ed_current && ed_current->font_mono) igPopFont();
    ed_kui_anchor(buf);
}
void kui_heading(const char *text) {
    if (ed_current && ed_current->font_bold) igPushFont(ed_current->font_bold, 0.0f);
    igTextUnformatted(text, NULL);
    if (ed_current && ed_current->font_bold) igPopFont();
    ed_kui_anchor(text);
}
void kui_separator(void) { igSeparator(); }
void kui_same_line(void) { igSameLine(0.0f, -1.0f); }
void kui_spacing(void) { igSpacing(); }
void kui_indent(float px) { igIndent(px); }
void kui_tooltip(const char *text) {
    if (igIsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
        igSetTooltip("%s", text);
        if (ed_current) snprintf(ed_current->tooltip, sizeof ed_current->tooltip, "%s", text);
    }
}

/* ---- buttons ---- */

bool kui_button(const char *label) {
    bool r = igButton(label, ed_v2(0, 0));
    ed_kui_anchor(label);
    return r;
}

bool kui_button_primary(const char *label) {
    igPushStyleColor_Vec4(ImGuiCol_Button, tcol(ED_COL_ACCENT));
    igPushStyleColor_Vec4(ImGuiCol_ButtonHovered, tcol(ED_COL_ACCENT_HOVER));
    igPushStyleColor_Vec4(ImGuiCol_ButtonActive, tcol(ED_COL_ACCENT));
    igPushStyleColor_Vec4(ImGuiCol_Text, tcol(ED_COL_BG));
    bool r = igButton(label, ed_v2(0, 0));
    igPopStyleColor(4);
    ed_kui_anchor(label);
    return r;
}

bool kui_icon_button(const char *icon, const char *tooltip, bool active) {
    float h = igGetFrameHeight();
    if (active) {
        igPushStyleColor_Vec4(ImGuiCol_Button, tcol(ED_COL_ACCENT));
        igPushStyleColor_Vec4(ImGuiCol_Text, tcol(ED_COL_BG));
    }
    char id[96];
    snprintf(id, sizeof id, "%s##%s", icon, tooltip ? tooltip : "");
    bool r = igButton(id, ed_v2(h * 1.15f, h));
    if (active) igPopStyleColor(2);
    if (tooltip) {
        kui_tooltip(tooltip);
        ed_kui_anchor(tooltip);
    }
    return r;
}

bool kui_selectable(const char *label, bool selected) {
    bool r = igSelectable_Bool(label, selected, 0, ed_v2(0, 0));
    ed_kui_anchor(label);
    return r;
}

bool kui_checkbox(const char *label, bool *v) {
    bool r = igCheckbox(label, v);
    ed_kui_anchor(label);
    return r;
}

bool kui_radio(const char *label, bool active) {
    bool r = igRadioButton_Bool(label, active);
    ed_kui_anchor(label);
    return r;
}

/* ---- property rows ---- */

bool kui_props_begin(const char *id) {
    if (!igBeginTable(id, 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_PadOuterX, ed_v2(0, 0), 0.0f))
        return false;
    igTableSetupColumn("name", ImGuiTableColumnFlags_WidthStretch, 0.38f, 0);
    igTableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch, 0.62f, 0);
    return true;
}
void kui_props_end(void) { igEndTable(); }

void kui_prop_label(const char *label, const char *tooltip) {
    igTableNextRow(0, 0.0f);
    igTableSetColumnIndex(0);
    igAlignTextToFramePadding();
    const char *end = strstr(label, "##");
    igPushStyleColor_Vec4(ImGuiCol_Text, tcol(ED_COL_TEXT_DIM));
    igTextUnformatted(label, end);
    igPopStyleColor(1);
    if (tooltip) kui_tooltip(tooltip);
    if (ed_kui_key.armed) {
        /* the inspector's "key this field": a key icon at the end of the label column */
        ed_kui_key.armed = false;
        float w = igGetColumnWidth(0), h = igGetFrameHeight();
        igSameLine(0, 0);
        ImVec2 cur = igGetCursorScreenPos();
        float x = igGetWindowPos().x + igGetColumnOffset(0) + w - h - 2.0f - igGetScrollX();
        if (x > cur.x) igSetCursorScreenPos(ed_v2(x, cur.y));
        static const uint32_t cols[3] = { 0x8a8a8aff, 0x6cc24aff, 0xe8c040ff };
        igPushStyleColor_U32(ImGuiCol_Button, 0);
        igPushStyleColor_U32(ImGuiCol_Text, ed_rgba(cols[ed_kui_key.state < 0 || ed_kui_key.state > 2 ? 0 : ed_kui_key.state]));
        igPushStyleVar_Vec2(ImGuiStyleVar_FramePadding, ed_v2(2, 1));
        char id[200];
        snprintf(id, sizeof id, "\xef\x82\x84##%s", ed_kui_key.anchor); /* key */
        ed_kui_key.clicked = igSmallButton(id);
        igPopStyleVar(1);
        igPopStyleColor(2);
        ed_kui_anchor(ed_kui_key.anchor);
        if (igIsItemHovered(0))
            kui_tooltip(ed_kui_key.state == 2 ? "Keyed at this frame: click to update the key"
                                               : "Insert a keyframe for this field at the time cursor");
    }
    igTableSetColumnIndex(1);
    igSetNextItemWidth(-FLT_MIN);
    reset_track();
}

static void widget_id(char *buf, size_t cap, const char *label) {
    snprintf(buf, cap, "##%s", label ? label : "v");
}

bool kui_prop_bool(const char *label, bool *v) {
    if (label) kui_prop_label(label, NULL);
    char id[96];
    widget_id(id, sizeof id, label);
    bool r = igCheckbox(id, v);
    track();
    if (label) ed_kui_anchor(label);
    return r;
}

bool kui_prop_int(const char *label, int64_t *v, int64_t min, int64_t max, const char *units) {
    if (label) kui_prop_label(label, NULL);
    char id[96], fmt[48];
    widget_id(id, sizeof id, label);
    snprintf(fmt, sizeof fmt, "%%lld%s%s", units ? " " : "", units ? units : "");
    bool r = igDragScalar(id, ImGuiDataType_S64, v, 0.2f, min < max ? &min : NULL, min < max ? &max : NULL, fmt, 0);
    track();
    if (label) ed_kui_anchor(label);
    return r;
}

bool kui_prop_float(const char *label, double *v, double speed, double min, double max, const char *units) {
    if (label) kui_prop_label(label, NULL);
    char id[96], fmt[48];
    widget_id(id, sizeof id, label);
    snprintf(fmt, sizeof fmt, "%%.3f%s%s", units ? " " : "", units ? units : "");
    bool r = igDragScalar(id, ImGuiDataType_Double, v, (float)speed, min < max ? &min : NULL, min < max ? &max : NULL,
                          fmt, min < max ? ImGuiSliderFlags_AlwaysClamp : 0);
    track();
    if (label) ed_kui_anchor(label);
    return r;
}

bool kui_prop_vec(const char *label, float *v, uint32_t count, float speed, float min, float max, const char *units) {
    if (label) kui_prop_label(label, NULL);
    static const char *axes[4] = { "X", "Y", "Z", "W" };
    static const EdColor cols[4] = { ED_COL_AXIS_X, ED_COL_AXIS_Y, ED_COL_AXIS_Z, ED_COL_TEXT_DIM };
    count = KLY_CLAMP(count, 1u, 4u);
    bool changed = false;
    igPushID_Str(label ? label : "vec");
    float avail = igGetContentRegionAvail().x;
    float lab_w = igGetFrameHeight() * 0.9f;
    float sp = igGetStyle()->ItemInnerSpacing.x;
    float field = KLY_MAX((avail - (float)count * (lab_w + sp)) / (float)count, 20.0f);
    char fmt[32];
    snprintf(fmt, sizeof fmt, "%%.3f%s%s", units && count == 1 ? " " : "", units && count == 1 ? units : "");
    ImGuiIO *io = igGetIO_Nil();
    for (uint32_t i = 0; i < count; i++) {
        if (i) igSameLine(0, sp);
        /* The axis label is a drag handle: dragging it scrubs the value. */
        ImVec4 c = tcol(cols[i]);
        igPushStyleColor_Vec4(ImGuiCol_Button, c);
        igPushStyleColor_Vec4(ImGuiCol_ButtonHovered, ed_v4(c.x * 1.15f, c.y * 1.15f, c.z * 1.15f, 1));
        igPushStyleColor_Vec4(ImGuiCol_ButtonActive, c);
        char bid[16];
        snprintf(bid, sizeof bid, "%s##lab%u", axes[i], i);
        igButton(bid, ed_v2(lab_w, 0));
        igPopStyleColor(3);
        if (igIsItemActive() && io->MouseDelta.x != 0.0f) {
            v[i] += io->MouseDelta.x * speed;
            if (min < max) v[i] = KLY_CLAMP(v[i], min, max);
            changed = true;
        }
        track();
        if (label) {
            char an[128];
            snprintf(an, sizeof an, "%s.%s", label, axes[i]);
            ed_kui_anchor(an);
        }
        igSameLine(0, sp);
        igSetNextItemWidth(field);
        char did[16];
        snprintf(did, sizeof did, "##v%u", i);
        changed |= igDragFloat(did, &v[i], speed, min, max, fmt, min < max ? ImGuiSliderFlags_AlwaysClamp : 0);
        track();
    }
    igPopID();
    if (label) ed_kui_anchor_rect(label, igGetItemRectMin().x - avail + field, igGetItemRectMin().y, avail,
                                  igGetFrameHeight());
    return changed;
}

bool kui_prop_color(const char *label, float *rgba, bool alpha) {
    if (label) kui_prop_label(label, NULL);
    char id[96];
    widget_id(id, sizeof id, label);
    bool r = alpha ? igColorEdit4(id, rgba, ImGuiColorEditFlags_AlphaBar) : igColorEdit3(id, rgba, 0);
    track();
    if (label) ed_kui_anchor(label);
    return r;
}

bool kui_prop_text(const char *label, char *buf, size_t cap) {
    if (label) kui_prop_label(label, NULL);
    char id[96];
    widget_id(id, sizeof id, label);
    bool r = igInputText(id, buf, cap, 0, NULL, NULL);
    track();
    if (label) ed_kui_anchor(label);
    return r;
}

bool kui_prop_enum(const char *label, int64_t *v, const char *const *names, const int64_t *values, uint32_t count) {
    if (label) kui_prop_label(label, NULL);
    const char *preview = "?";
    for (uint32_t i = 0; i < count; i++)
        if (values[i] == *v) preview = names[i];
    char id[96];
    widget_id(id, sizeof id, label);
    bool changed = false;
    if (igBeginCombo(id, preview, 0)) {
        for (uint32_t i = 0; i < count; i++) {
            if (igSelectable_Bool(names[i], values[i] == *v, 0, ed_v2(0, 0)) && values[i] != *v) {
                *v = values[i];
                changed = true;
            }
            ed_kui_anchor(names[i]);
        }
        igEndCombo();
    }
    if (changed) g_finished = true;
    if (label) ed_kui_anchor(label);
    return changed;
}

bool kui_prop_flags(const char *label, int64_t *v, const char *const *names, const int64_t *values, uint32_t count) {
    if (label) kui_prop_label(label, NULL);
    bool changed = false;
    igPushID_Str(label ? label : "flags");
    for (uint32_t i = 0; i < count; i++) {
        bool on = (*v & values[i]) == values[i] && values[i];
        if (i) igSameLine(0, -1);
        if (igCheckbox(names[i], &on)) {
            *v = on ? (*v | values[i]) : (*v & ~values[i]);
            changed = true;
        }
    }
    igPopID();
    if (changed) g_finished = true;
    return changed;
}

void kui_prop_readonly(const char *label, const char *fmt, ...) {
    VFMT(buf, fmt);
    kui_prop_label(label, NULL);
    igPushStyleColor_Vec4(ImGuiCol_Text, tcol(ED_COL_TEXT_DIM));
    igTextUnformatted(buf, NULL);
    igPopStyleColor(1);
}

bool kui_copy_button(const char *anchor, const char *text) {
    igSameLine(0, 4);
    igPushID_Str(anchor);
    bool r = igSmallButton(KUI_ICON_COPY);
    igPopID();
    ed_kui_anchor(anchor);
    if (igIsItemHovered(0)) igSetTooltip("Copy %s", text);
    if (r && ed_current) ed_copy_text(ed_current, text);
    return r;
}

bool kui_prop_id(const char *label, uint64_t id) {
    char v[32], an[160];
    snprintf(v, sizeof v, "%llu", (unsigned long long)id);
    kui_prop_label(label, NULL);
    igPushStyleColor_Vec4(ImGuiCol_Text, tcol(ED_COL_TEXT_DIM));
    igTextUnformatted(v, NULL);
    igPopStyleColor(1);
    ed_kui_anchor(label);
    snprintf(an, sizeof an, "%s.copy", label);
    return kui_copy_button(an, v);
}

static bool contains_ci(const char *hay, const char *needle) {
    if (!needle[0]) return true;
    for (const char *h = hay; *h; h++) {
        const char *a = h, *b = needle;
        while (*a && *b && ((*a | 32) == (*b | 32))) a++, b++;
        if (!*b) return true;
    }
    return false;
}

static bool picker(const char *label, uint64_t *value, const KuiPickSource *src, const char *none_name) {
    static char search[64];
    const char *preview = none_name;
    uint32_t n = src->count(src->user);
    uint64_t cur_thumb = 0;
    for (uint32_t i = 0; i < n; i++)
        if (src->id(src->user, i) == *value) {
            preview = src->name(src->user, i);
            if (src->thumb) cur_thumb = src->thumb(src->user, i);
        }
    if (src->thumb) { /* the chosen one's thumbnail before the field */
        float s = igGetFrameHeight();
        float w = igCalcItemWidth(); /* before the image: it consumes a SetNextItemWidth */
        if (cur_thumb) {
            ImTextureRef_c ref = { NULL, cur_thumb };
            igImage(ref, ed_v2(s, s), ed_v2(0, 0), ed_v2(1, 1));
        } else {
            igDummy(ed_v2(s, s));
        }
        igSameLine(0, 4);
        igSetNextItemWidth(KLY_MAX(w - s - 4, 40.0f));
    }
    char unknown[48];
    if (*value && preview == none_name) { /* set, but not among the choices: never shown as "none" */
        snprintf(unknown, sizeof unknown, "%llu (not found)", (unsigned long long)*value);
        preview = unknown;
    }
    char id[96];
    widget_id(id, sizeof id, label);
    bool changed = false;
    if (igBeginCombo(id, preview, ImGuiComboFlags_HeightLarge)) {
        if (igIsWindowAppearing()) {
            search[0] = 0;
            igSetKeyboardFocusHere(0);
        }
        igSetNextItemWidth(-FLT_MIN);
        igInputTextWithHint("##search", KUI_ICON_SEARCH " Search", search, sizeof search, 0, NULL, NULL);
        if (igSelectable_Bool(none_name, *value == 0, 0, ed_v2(0, 0)) && *value) {
            *value = 0;
            changed = true;
        }
        for (uint32_t i = 0; i < n; i++) {
            const char *name = src->name(src->user, i);
            if (!contains_ci(name, search)) continue;
            uint64_t vid = src->id(src->user, i);
            igPushID_Int((int)i);
            if (src->thumb) {
                uint64_t t = src->thumb(src->user, i);
                float s = igGetTextLineHeight() * 1.6f;
                if (t) {
                    ImTextureRef_c ref = { NULL, t };
                    igImage(ref, ed_v2(s, s), ed_v2(0, 0), ed_v2(1, 1));
                } else {
                    igDummy(ed_v2(s, s));
                }
                igSameLine(0, 6);
            }
            if (igSelectable_Bool(name, vid == *value, 0, ed_v2(0, 0)) && vid != *value) {
                *value = vid;
                changed = true;
            }
            igPopID();
            ed_kui_anchor(name);
            char pa[200]; /* unambiguous: only one picker is open at a time */
            snprintf(pa, sizeof pa, "pick.%s", name);
            ed_kui_anchor(pa);
        }
        igEndCombo();
    }
    if (changed) g_finished = true;
    if (label) ed_kui_anchor(label);
    return changed;
}

bool kui_prop_asset(const char *label, uint64_t *guid, const KuiPickSource *src) {
    if (label) kui_prop_label(label, NULL);
    if (!src) {
        char buf[32];
        snprintf(buf, sizeof buf, "%llu", (unsigned long long)*guid);
        igTextUnformatted(*guid ? buf : "(none)", NULL);
        return false;
    }
    return picker(label, guid, src, "(none)");
}

/* Default entity source: named entities resident in the editor. */
typedef struct EntSrc {
    KlyVec(KlyEntity) ents;
    KlyVec(char *) names;
} EntSrc;
static uint32_t ent_count(void *u) { return ((EntSrc *)u)->ents.len; }
static const char *ent_name(void *u, uint32_t i) { return ((EntSrc *)u)->names.data[i]; }
static uint64_t ent_id(void *u, uint32_t i) { return ((EntSrc *)u)->ents.data[i]; }

bool kui_prop_entity(const char *label, uint64_t *entity, const KuiPickSource *src) {
    if (label) kui_prop_label(label, NULL);
    if (src) return picker(label, entity, src, "(none)");
    EntSrc es = { 0 };
    KlyEcs *ecs = ed_current ? ed_current->ecs : NULL;
    if (ecs) {
        KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { KLY_ID(KlyName), KLY_ACCESS_READ } } });
        for (KlyIter it = kly_query_iter(ecs, q); kly_query_next(&it);) {
            for (uint32_t i = 0; i < it.count; i++) {
                const KlyName *nm = &kly_field(&it, KlyName, 0)[i];
                if (!nm->name) continue;
                kly_vec_push(&es.ents, it.entities[i]);
                kly_vec_push(&es.names, nm->name);
            }
        }
        kly_query_free(ecs, q);
    }
    KuiPickSource s = { ent_count, ent_name, ent_id, &es };
    bool r = picker(label, entity, &s, "(none)");
    kly_vec_free(&es.ents);
    kly_vec_free(&es.names);
    return r;
}

/* ---- headers and trees ---- */

bool kui_component_header(const char *name, const char *icon, KuiHeaderAction *action) {
    char label[160];
    snprintf(label, sizeof label, "%s  %s", icon ? icon : KUI_ICON_CUBE, name);
    if (ed_current && ed_current->font_bold) igPushFont(ed_current->font_bold, 0.0f);
    bool open = igCollapsingHeader_TreeNodeFlags(label, ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap);
    if (ed_current && ed_current->font_bold) igPopFont();
    ed_kui_anchor(name);
    if (action) {
        *action = KUI_HEADER_NONE;
        if (igBeginPopupContextItem(NULL, ImGuiPopupFlags_MouseButtonRight)) {
            if (igMenuItem_Bool(KUI_ICON_TRASH "  Remove component", NULL, false, true)) *action = KUI_HEADER_REMOVE;
            if (igMenuItem_Bool(KUI_ICON_UNDO "  Reset to defaults", NULL, false, true)) *action = KUI_HEADER_RESET;
            igEndPopup();
        }
    }
    return open;
}

bool kui_tree_node(const char *label, bool leaf, bool selected, bool *clicked) {
    ImGuiTreeNodeFlags f = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth |
                           ImGuiTreeNodeFlags_DefaultOpen;
    if (leaf) f |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    if (selected) f |= ImGuiTreeNodeFlags_Selected;
    bool open = igTreeNodeEx_Str(label, f);
    if (clicked) *clicked = igIsItemClicked(0) && !igIsItemToggledOpen();
    ed_kui_anchor(label);
    return open && !leaf;
}
void kui_tree_pop(void) { igTreePop(); }
