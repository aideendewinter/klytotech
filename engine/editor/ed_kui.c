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
EdKuiKeySlot ed_kui_revert;

static bool g_started, g_finished;

static const EdTheme *theme(void) {
    return ed_current ? (ed_current->light ? &ed_current->theme_light : &ed_current->theme_dark) : NULL;
}
static ImVec4 tcol(EdColor c) {
    const EdTheme *t = theme();
    return t ? ed_rgba_v4(t->colors[c]) : ed_v4(1, 1, 1, 1);
}

/* ---- anchors ---- */

#define VFMT(buf, fmt)                                                                             \
    char buf[1024];                                                                                \
    do {                                                                                           \
        va_list ap;                                                                                \
        va_start(ap, fmt);                                                                         \
        vsnprintf(buf, sizeof buf, fmt, ap);                                                       \
        va_end(ap);                                                                                \
    } while (0)


static char g_scope[200];

void ed_kui_begin_frame(KlyEditor *ed) {
    kly_map_clear(&ed->anchors);
    kly_vec_clear(&ed->anchor_rects);
    kly_vec_clear(&ed->anchor_name_at);
    kly_vec_clear(&ed->anchor_value_at);
    kly_vec_clear(&ed->anchor_clip);
    kly_sb_clear(&ed->anchor_text);
    g_scope[0] = 0;
}

/* Appends a NUL-terminated string to anchor_text; its offset. */
static uint32_t text_put(KlyEditor *ed, KlyStr s) {
    uint32_t at = (uint32_t)ed->anchor_text.len;
    kly_sb_append(&ed->anchor_text, s);
    kly_sb_append_char(&ed->anchor_text, 0);
    return at;
}

/* The visible region of the window (or child) being drawn. */
static KlyEditorRect clip_now(void) {
    ImGuiWindow *w = igGetCurrentWindow();
    if (!w) return (KlyEditorRect){ 0, 0, 0, 0 };
    ImRect c = w->ClipRect;
    return (KlyEditorRect){ c.Min.x, c.Min.y, c.Max.x - c.Min.x, c.Max.y - c.Min.y };
}

static void anchor_put(KlyEditor *ed, KlyStr key, KlyEditorRect r) {
    uint64_t h = kly_hash_str(key);
    uint64_t *slot = kly_map_get_ptr(&ed->anchors, h);
    if (slot) {
        ed->anchor_rects.data[*slot] = r;
        if (ed->anchor_names_on && *slot < ed->anchor_value_at.len) {
            ed->anchor_value_at.data[*slot] = UINT32_MAX; /* a new widget */
            ed->anchor_clip.data[*slot] = clip_now();
        }
        return;
    }
    kly_vec_push(&ed->anchor_rects, r);
    kly_map_set(&ed->anchors, h, ed->anchor_rects.len - 1);
    if (ed->anchor_names_on) {
        kly_vec_push(&ed->anchor_name_at, text_put(ed, key));
        kly_vec_push(&ed->anchor_value_at, UINT32_MAX);
        kly_vec_push(&ed->anchor_clip, clip_now());
    }
}

static void anchor_put_all(KlyEditor *ed, const char *label, KlyEditorRect r) {
    anchor_put(ed, kly_str(label), r);
    const char *hash = strstr(label, "##");
    if (hash && hash != label) anchor_put(ed, (KlyStr){ label, (size_t)(hash - label) }, r);
    /* Labels that start with an icon are also found by their text. */
    const unsigned char *u = (const unsigned char *)label;
    if (u[0] == 0xef && u[1] && u[2] && u[3] == ' ') {
        const char *text = label + 4;
        while (*text == ' ') text++; /* "ICON  Build": the spaces too */
        size_t n = hash && hash > text ? (size_t)(hash - text) : hash ? 0 : strlen(text);
        if (n) anchor_put(ed, (KlyStr){ text, n }, r);
    }
}

void ed_kui_anchor_rect(const char *label, float x, float y, float w, float h) {
    if (!ed_current || !label) return;
    KlyEditorRect r = { x, y, w, h };
    anchor_put_all(ed_current, label, r);
    if (g_scope[0] && strncmp(label, "inspector.", 10) != 0) {
        char scoped[400];
        snprintf(scoped, sizeof scoped, "%s%s", g_scope, label);
        anchor_put_all(ed_current, scoped, r);
    }
}

void ed_kui_anchor(const char *label) {
    ImVec2 a = igGetItemRectMin(), b = igGetItemRectMax();
    ed_kui_anchor_rect(label, a.x, a.y, b.x - a.x, b.y - a.y);
}

static void value_put(KlyEditor *ed, KlyStr key, const char *value) {
    uint64_t i;
    if (!kly_map_get(&ed->anchors, kly_hash_str(key), &i) || i >= ed->anchor_value_at.len) return;
    ed->anchor_value_at.data[i] = text_put(ed, kly_str(value));
}

static void value_put_all(KlyEditor *ed, const char *label, const char *value) {
    value_put(ed, kly_str(label), value);
    const char *hash = strstr(label, "##");
    if (hash && hash != label) value_put(ed, (KlyStr){ label, (size_t)(hash - label) }, value);
}

void ed_kui_anchor_value(const char *label, const char *fmt, ...) {
    if (!ed_current || !ed_current->anchor_names_on || !label) return;
    VFMT(buf, fmt);
    value_put_all(ed_current, label, buf);
    if (g_scope[0] && strncmp(label, "inspector.", 10) != 0) {
        char scoped[400];
        snprintf(scoped, sizeof scoped, "%s%s", g_scope, label);
        value_put_all(ed_current, scoped, buf);
    }
}

void ed_kui_anchor_scope(const char *scope, char *prev, size_t prev_cap) {
    if (prev && prev_cap) snprintf(prev, prev_cap, "%s", g_scope);
    snprintf(g_scope, sizeof g_scope, "%s", scope ? scope : "");
}

bool kly_editor_ui_find(const KlyEditor *ed, const char *label, KlyEditorRect *out) {
    uint64_t i;
    if (!kly_map_get(&ed->anchors, kly_hash_cstr(label), &i)) return false;
    if (out) *out = ed->anchor_rects.data[i];
    return true;
}

void kly_editor_ui_record_names(KlyEditor *ed, bool on) { ed->anchor_names_on = on; }

uint32_t kly_editor_ui_anchor_count(const KlyEditor *ed) { return ed->anchor_name_at.len; }

const char *kly_editor_ui_anchor_at(const KlyEditor *ed, uint32_t i, KlyEditorRect *out) {
    if (i >= ed->anchor_name_at.len || i >= ed->anchor_rects.len) return NULL;
    if (out) *out = ed->anchor_rects.data[i];
    return kly_sb_cstr(&ed->anchor_text) + ed->anchor_name_at.data[i];
}

bool kly_editor_ui_clip(const KlyEditor *ed, const char *label, KlyEditorRect *out) {
    uint64_t i;
    if (!kly_map_get(&ed->anchors, kly_hash_cstr(label), &i) || i >= ed->anchor_clip.len) return false;
    if (out) *out = ed->anchor_clip.data[i];
    return true;
}

const char *kly_editor_ui_value(const KlyEditor *ed, const char *label) {
    uint64_t i;
    if (!kly_map_get(&ed->anchors, kly_hash_cstr(label), &i)) return NULL;
    if (i >= ed->anchor_value_at.len || ed->anchor_value_at.data[i] == UINT32_MAX) return "";
    return kly_sb_cstr(&ed->anchor_text) + ed->anchor_value_at.data[i];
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

/* ---- display names ---- */

static char g_display[128], g_display_tip[192];

void ed_kui_next_display(const char *text, const char *tooltip) {
    snprintf(g_display, sizeof g_display, "%s", text ? text : "");
    snprintf(g_display_tip, sizeof g_display_tip, "%s", text && tooltip ? tooltip : "");
}

bool ed_kui_take_display(char *out, size_t cap) {
    bool have = g_display[0] != 0;
    if (have) snprintf(out, cap, "%s", g_display);
    g_display[0] = g_display_tip[0] = 0;
    return have;
}

/* Words that stay in capitals when a name is humanised. */
static bool acronym(const char *w, size_t n) {
    static const char *const list[] = { "fov", "id", "ui", "lod", "hlod", "ik", "rgb", "hdr", "lut", "gpu", "uv", "xyz", "ao" };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(list); i++)
        if (strlen(list[i]) == n && strncmp(list[i], w, n) == 0) return true;
    return false;
}

/* "half_extents" -> "Half Extents", "fov_deg" -> "FOV Deg". */
static void humanise_snake(const char *raw, char *out, size_t cap) {
    size_t o = 0;
    const char *p = raw;
    while (*p && o + 1 < cap) {
        while (*p == '_') p++;
        if (!*p) break;
        const char *w = p;
        while (*p && *p != '_') p++;
        size_t n = (size_t)(p - w);
        if (o && o + 1 < cap) out[o++] = ' ';
        bool caps = acronym(w, n);
        for (size_t i = 0; i < n && o + 1 < cap; i++) {
            char ch = w[i];
            if (caps || i == 0) ch = (char)(ch >= 'a' && ch <= 'z' ? ch - 32 : ch);
            out[o++] = ch;
        }
    }
    out[o] = 0;
}

/* "RigidBody" -> "Rigid Body", "HLODLevel" -> "HLOD Level". */
static void humanise_camel(const char *raw, char *out, size_t cap) {
    size_t o = 0;
    for (size_t i = 0; raw[i] && o + 2 < cap; i++) {
        char ch = raw[i], prev = i ? raw[i - 1] : 0, next = raw[i + 1];
        bool up = ch >= 'A' && ch <= 'Z';
        bool prev_low = (prev >= 'a' && prev <= 'z') || (prev >= '0' && prev <= '9');
        bool prev_up = prev >= 'A' && prev <= 'Z';
        bool next_low = next >= 'a' && next <= 'z';
        if (ch == '_') {
            if (o && out[o - 1] != ' ') out[o++] = ' ';
            continue;
        }
        if (o && up && (prev_low || (prev_up && next_low)) && out[o - 1] != ' ') out[o++] = ' ';
        out[o++] = ch;
    }
    out[o] = 0;
}

void ed_component_display_name(const char *raw, char *out, size_t cap) {
    static const struct { const char *raw, *shown; } names[] = {
        { "KlyTransform", "Transform" },        { "KlyRigidBody", "Rigid Body" },
        { "KlyCollider", "Collider" },          { "KlyName", "Name" },
        { "KlyPlayerStart", "Player Start" },   { "KlyCameraRig", "Camera Rig" },
        { "KlyCamThirdPerson", "Third Person Camera" }, { "KlyCamOrbital", "Orbital Camera" },
        { "KlyCamFollow", "Follow Camera" },    { "KlyCamDolly", "Dolly Camera" },
        { "KlyCamFraming", "Framing Camera" },
    };
    if (!raw) raw = "";
    for (size_t i = 0; i < KLY_ARRAY_COUNT(names); i++)
        if (strcmp(raw, names[i].raw) == 0) {
            snprintf(out, cap, "%s", names[i].shown);
            return;
        }
    const char *r = raw;
    if (strncmp(r, "Kly", 3) == 0 && r[3] >= 'A' && r[3] <= 'Z') r += 3; /* the engine's prefix */
    char tmp[160];
    if (strncmp(r, "Cam", 3) == 0 && r[3] >= 'A' && r[3] <= 'Z') {
        snprintf(tmp, sizeof tmp, "Camera%s", r + 3);
        r = tmp;
    }
    humanise_camel(r, out, cap);
    if (!out[0]) snprintf(out, cap, "%s", raw);
}

void ed_field_display_name(const KlyFieldDesc *f, const char *raw, char *out, size_t cap) {
    if (f && f->display && f->display[0]) {
        snprintf(out, cap, "%s", f->display);
        return;
    }
    if (!raw || !raw[0] || raw[0] == '[') { /* array elements keep "[3]" */
        snprintf(out, cap, "%s", raw ? raw : "");
        return;
    }
    if (strchr(raw, '_') || (raw[0] >= 'a' && raw[0] <= 'z')) humanise_snake(raw, out, cap);
    else humanise_camel(raw, out, cap);
}

/* "ease in curve" -> "Ease In Curve", "padding-left" -> "Padding Left",
 * "id" -> "ID": words split at spaces, underscores and dashes. */
static void humanise_words(const char *raw, size_t n, char *out, size_t cap) {
    size_t o = 0, i = 0;
    while (i < n && o + 1 < cap) {
        while (i < n && (raw[i] == ' ' || raw[i] == '_' || raw[i] == '-')) i++;
        if (i >= n) break;
        size_t w = i;
        while (i < n && raw[i] != ' ' && raw[i] != '_' && raw[i] != '-') i++;
        if (o && o + 1 < cap) out[o++] = ' ';
        bool caps = acronym(raw + w, i - w);
        for (size_t k = w; k < i && o + 1 < cap; k++) {
            char ch = raw[k];
            if ((caps || k == w) && ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
            out[o++] = ch;
        }
    }
    out[o] = 0;
}

void ed_label_display_name(const char *raw, char *out, size_t cap) {
    if (!raw) raw = "";
    const char *end = strstr(raw, "##");
    size_t n = end ? (size_t)(end - raw) : strlen(raw);
    humanise_words(raw, n, out, cap);
}

void ed_enum_display_name(const char *raw, char *out, size_t cap) {
    if (!raw || !raw[0] || !((raw[0] >= 'a' && raw[0] <= 'z') || (raw[0] >= 'A' && raw[0] <= 'Z'))) {
        snprintf(out, cap, "%s", raw ? raw : "");
        return;
    }
    bool lower = false, under = strchr(raw, '_') != NULL;
    for (const char *p = raw; *p; p++) lower |= *p >= 'a' && *p <= 'z';
    if (under || (raw[0] >= 'a' && raw[0] <= 'z')) {
        /* "first_frame" -> "First Frame"; "THIRD_PERSON" -> "Third Person" */
        char tmp[128];
        size_t k = 0;
        for (const char *p = raw; *p && k + 1 < sizeof tmp; p++) tmp[k++] = !lower && *p >= 'A' && *p <= 'Z' ? (char)(*p + 32) : *p;
        tmp[k] = 0;
        humanise_snake(tmp, out, cap);
    } else {
        humanise_camel(raw, out, cap); /* "EaseInOut" -> "Ease In Out" */
    }
    if (!out[0]) snprintf(out, cap, "%s", raw);
}

static int g_humanise;
void ed_kui_humanise_labels(bool on) { g_humanise += on ? 1 : (g_humanise > 0 ? -1 : 0); }

void kui_prop_label(const char *label, const char *tooltip) {
    igTableNextRow(0, 0.0f);
    igTableSetColumnIndex(0);
    igAlignTextToFramePadding();
    const char *end = strstr(label, "##");
    char tip[192] = "";
    if (!g_display[0] && g_humanise && label[0] && label != end) {
        /* the panel's labels read like the Inspector's: the raw name on hover */
        char shown[128], raw[128];
        snprintf(raw, sizeof raw, "%.*s", (int)(end ? (size_t)(end - label) : strlen(label)), label);
        ed_label_display_name(raw, shown, sizeof shown);
        if (shown[0] && strcmp(shown, raw) != 0) {
            snprintf(g_display, sizeof g_display, "%s", shown);
            snprintf(g_display_tip, sizeof g_display_tip, "%s", raw);
        }
    }
    if (g_display[0]) {
        label = g_display;
        end = NULL;
        snprintf(tip, sizeof tip, "%s", g_display_tip);
        if (!tooltip && tip[0]) tooltip = tip;
    }
    igPushStyleColor_Vec4(ImGuiCol_Text, tcol(ED_COL_TEXT_DIM));
    igTextUnformatted(label, end);
    igPopStyleColor(1);
    if (label == g_display) ed_kui_anchor(g_display); /* the shown name finds the row too */
    g_display[0] = g_display_tip[0] = 0;
    if (tooltip) kui_tooltip(tooltip);
    bool keyed = ed_kui_key.armed;
    if (ed_kui_revert.armed) {
        /* a prefab override's revert arrow: at the end of the label column,
         * left of the key icon */
        ed_kui_revert.armed = false;
        float w = igGetColumnWidth(0), h = igGetFrameHeight();
        igSameLine(0, 0);
        ImVec2 cur = igGetCursorScreenPos();
        float x = igGetWindowPos().x + igGetColumnOffset(0) + w - h * (keyed ? 2.0f : 1.0f) - 4.0f - igGetScrollX();
        if (x > cur.x) igSetCursorScreenPos(ed_v2(x, cur.y));
        igPushStyleColor_U32(ImGuiCol_Button, 0);
        igPushStyleColor_Vec4(ImGuiCol_Text, tcol(ED_COL_ACCENT));
        igPushStyleVar_Vec2(ImGuiStyleVar_FramePadding, ed_v2(2, 1));
        char id[200];
        snprintf(id, sizeof id, KUI_ICON_UNDO "##%s", ed_kui_revert.anchor);
        ed_kui_revert.clicked = igSmallButton(id);
        igPopStyleVar(1);
        igPopStyleColor(2);
        ed_kui_anchor(ed_kui_revert.anchor);
        if (igIsItemHovered(0)) kui_tooltip("Overrides the prefab: click to revert");
    }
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
    if (label) ed_kui_anchor_value(label, "%s", *v ? "true" : "false");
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
    if (label) ed_kui_anchor_value(label, "%lld", (long long)*v);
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
    if (label) ed_kui_anchor_value(label, "%.3f", *v);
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
            ed_kui_anchor_value(an, "%.3f", v[i]);
        }
        igSameLine(0, sp);
        igSetNextItemWidth(field);
        char did[16];
        snprintf(did, sizeof did, "##v%u", i);
        changed |= igDragFloat(did, &v[i], speed, min, max, fmt, min < max ? ImGuiSliderFlags_AlwaysClamp : 0);
        track();
        if (label) {
            /* the number itself (double-click it to type one): <label>.X.value */
            char an[140];
            snprintf(an, sizeof an, "%s.%s.value", label, axes[i]);
            ed_kui_anchor(an);
            ed_kui_anchor_value(an, "%.3f", v[i]);
        }
    }
    igPopID();
    if (label) ed_kui_anchor_rect(label, igGetItemRectMin().x - avail + field, igGetItemRectMin().y, avail,
                                  igGetFrameHeight());
    if (label && ed_current && ed_current->anchor_names_on) {
        char all[160] = "";
        for (uint32_t i = 0; i < count; i++) {
            size_t used = strlen(all);
            snprintf(all + used, sizeof all - used, "%s%.3f", i ? ", " : "", v[i]);
        }
        ed_kui_anchor_value(label, "%s", all);
    }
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
    if (label) ed_kui_anchor_value(label, "%s", buf);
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
    if (label) ed_kui_anchor_value(label, "%s", preview);
    return changed;
}

bool ed_prop_enum_raw(const char *label, int64_t *v, const char *const *raw, const int64_t *values, uint32_t count) {
    if (label) kui_prop_label(label, NULL);
    char preview[128] = "?";
    const char *preview_raw = NULL;
    for (uint32_t i = 0; i < count; i++)
        if (values[i] == *v) {
            ed_enum_display_name(raw[i], preview, sizeof preview);
            preview_raw = raw[i];
        }
    char id[96];
    widget_id(id, sizeof id, label);
    bool changed = false;
    if (igBeginCombo(id, preview, 0)) {
        for (uint32_t i = 0; i < count; i++) {
            char shown[128], sel[200];
            ed_enum_display_name(raw[i], shown, sizeof shown);
            snprintf(sel, sizeof sel, "%s##%u", shown, i);
            if (igSelectable_Bool(sel, values[i] == *v, 0, ed_v2(0, 0)) && values[i] != *v) {
                *v = values[i];
                changed = true;
            }
            if (strcmp(shown, raw[i]) != 0 && igIsItemHovered(0)) igSetTooltip("%s", raw[i]);
            ed_kui_anchor(shown);
            if (strcmp(shown, raw[i]) != 0) ed_kui_anchor(raw[i]); /* found by either name */
        }
        igEndCombo();
    } else if (preview_raw && strcmp(preview, preview_raw) != 0 && igIsItemHovered(0)) {
        igSetTooltip("%s", preview_raw);
    }
    if (changed) g_finished = true;
    if (label) ed_kui_anchor(label);
    if (label) ed_kui_anchor_value(label, "%s", preview);
    return changed;
}

bool ed_prop_flags_raw(const char *label, int64_t *v, const char *const *raw, const int64_t *values, uint32_t count) {
    if (label) kui_prop_label(label, NULL);
    bool changed = false;
    igPushID_Str(label ? label : "flags");
    for (uint32_t i = 0; i < count; i++) {
        bool on = (*v & values[i]) == values[i] && values[i];
        if (i) igSameLine(0, -1);
        char shown[128], cb[200];
        ed_enum_display_name(raw[i], shown, sizeof shown);
        snprintf(cb, sizeof cb, "%s##%s", shown, raw[i]);
        if (igCheckbox(cb, &on)) {
            *v = on ? (*v | values[i]) : (*v & ~values[i]);
            changed = true;
        }
        if (strcmp(shown, raw[i]) != 0 && igIsItemHovered(0)) igSetTooltip("%s", raw[i]);
    }
    igPopID();
    if (changed) g_finished = true;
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
    /* the friendly name ("Rigid Body"), the type's own on hover (KlyRigidBody) */
    char shown[128], label[320];
    ed_component_display_name(name, shown, sizeof shown);
    bool renamed = strcmp(shown, name) != 0;
    snprintf(label, sizeof label, "%s  %s##%s", icon ? icon : KUI_ICON_CUBE, shown, name);
    if (ed_current && ed_current->font_bold) igPushFont(ed_current->font_bold, 0.0f);
    bool open = igCollapsingHeader_TreeNodeFlags(label, ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap);
    if (ed_current && ed_current->font_bold) igPopFont();
    ed_kui_anchor(name);
    if (renamed) {
        ed_kui_anchor(shown);
        kui_tooltip(name);
    }
    if (action) {
        *action = KUI_HEADER_NONE;
        if (igBeginPopupContextItem(NULL, ImGuiPopupFlags_MouseButtonRight)) {
            if (igMenuItem_Bool(KUI_ICON_TRASH "  Remove component", NULL, false, true)) *action = KUI_HEADER_REMOVE;
            ed_kui_anchor("component.remove");
            if (igMenuItem_Bool(KUI_ICON_UNDO "  Reset to defaults", NULL, false, true)) *action = KUI_HEADER_RESET;
            ed_kui_anchor("component.reset");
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
