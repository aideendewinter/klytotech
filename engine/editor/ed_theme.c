/* Klytotech editor — theme (editor_theme.kstyle) and fonts.
 *
 * A .kstyle file holds one or more `theme` nodes (dark and light variants)
 * with named colours, rounding, spacing and fonts. The default theme is the
 * engine/editor/editor_theme.kstyle source file, embedded at build time
 * along with Inter, JetBrains Mono and Font Awesome (no runtime file
 * access, identical on every platform). Parsing is strict: unknown colour
 * names are errors with their line, so typos don't silently fall back. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/log.h"

#include <stdio.h>
#include <stdlib.h>

extern const unsigned char kly_font_inter_regular[], kly_font_inter_semibold[], kly_font_jetbrains_mono[],
    kly_font_awesome_solid[], kly_editor_theme_kstyle[];
extern const size_t kly_font_inter_regular_size, kly_font_inter_semibold_size, kly_font_jetbrains_mono_size,
    kly_font_awesome_solid_size, kly_editor_theme_kstyle_size;

static const char *const g_color_names[ED_COL_COUNT] = {
    "bg", "panel", "panel-alt", "border", "text", "text-dim", "accent", "accent-hover", "warning", "error",
    "success", "axis-x", "axis-y", "axis-z", "tier-full", "tier-lod", "tier-none", "edge-override", "limit",
    "blocked", "viewport-bg",
};

const char *ed_color_name(EdColor c) { return c < ED_COL_COUNT ? g_color_names[c] : ""; }

const char *ed_theme_builtin_text(void) {
    /* The embedded file is not NUL-terminated; keep one terminated copy. */
    static char *text;
    if (!text) {
        text = malloc(kly_editor_theme_kstyle_size + 1);
        memcpy(text, kly_editor_theme_kstyle, kly_editor_theme_kstyle_size);
        text[kly_editor_theme_kstyle_size] = 0;
    }
    return text;
}

static bool parse_hex(const char *s, uint32_t *out) {
    if (!s || s[0] != '#') return false;
    size_t n = strlen(s + 1);
    if (n != 6 && n != 8) return false;
    char *end;
    unsigned long v = strtoul(s + 1, &end, 16);
    if (*end) return false;
    *out = n == 6 ? (uint32_t)((v << 8) | 0xff) : (uint32_t)v;
    return true;
}

static float prop_f(const KlyKdlNode *n, const char *key, float dflt) {
    return (float)kly_kdl_as_float(kly_kdl_get_prop(n, key), dflt);
}

bool ed_theme_parse(EdTheme *out, KlyStr text, bool light, KlyStrBuf *err) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    bool ok = false;
    if (!kly_kdl_parse(&doc, text)) {
        if (err) kly_sb_appendf(err, "%u: %s", doc.error_line, doc.error);
        goto done;
    }
    const char *want = light ? "light" : "dark";
    const KlyKdlNode *theme = NULL;
    kly_kdl_foreach_child(&doc.root, n) {
        if (strcmp(n->name, "theme") == 0 && strcmp(kly_kdl_as_str(kly_kdl_get_prop(n, "variant"), "dark"), want) == 0)
            theme = n;
    }
    if (!theme) {
        if (err) kly_sb_appendf(err, "no %s theme", want);
        goto done;
    }
    memset(out, 0, sizeof *out);
    snprintf(out->name, sizeof out->name, "%s", kly_kdl_as_str(kly_kdl_get_arg(theme, 0), want));
    out->rounding = 6;
    out->frame_rounding = 4;
    out->tab_rounding = 4;
    out->spacing = 6;
    out->padding = 8;
    out->frame_padding = 5;
    out->font_size = 15;
    out->mono_size = 14;
    out->icon_size = 14;
    snprintf(out->ui_font, sizeof out->ui_font, "Inter");
    snprintf(out->mono_font, sizeof out->mono_font, "JetBrains Mono");
    bool seen[ED_COL_COUNT] = { 0 };
    kly_kdl_foreach_child(theme, n) {
        if (strcmp(n->name, "colors") == 0) {
            kly_kdl_foreach_child(n, c) {
                int idx = -1;
                for (int i = 0; i < ED_COL_COUNT; i++)
                    if (strcmp(c->name, g_color_names[i]) == 0) idx = i;
                uint32_t v;
                if (idx < 0 || !parse_hex(kly_kdl_as_str(kly_kdl_get_arg(c, 0), NULL), &v)) {
                    if (err) kly_sb_appendf(err, "%u: bad colour '%s'", c->line, c->name);
                    goto done;
                }
                out->colors[idx] = v;
                seen[idx] = true;
            }
        } else if (strcmp(n->name, "rounding") == 0) {
            out->rounding = prop_f(n, "window", out->rounding);
            out->frame_rounding = prop_f(n, "frame", out->frame_rounding);
            out->tab_rounding = prop_f(n, "tab", out->tab_rounding);
        } else if (strcmp(n->name, "spacing") == 0) {
            out->spacing = prop_f(n, "item", out->spacing);
            out->padding = prop_f(n, "window-padding", out->padding);
            out->frame_padding = prop_f(n, "frame-padding", out->frame_padding);
        } else if (strcmp(n->name, "fonts") == 0) {
            snprintf(out->ui_font, sizeof out->ui_font, "%s", kly_kdl_as_str(kly_kdl_get_prop(n, "ui"), out->ui_font));
            snprintf(out->mono_font, sizeof out->mono_font, "%s",
                     kly_kdl_as_str(kly_kdl_get_prop(n, "mono"), out->mono_font));
            out->font_size = prop_f(n, "size", out->font_size);
            out->mono_size = prop_f(n, "mono-size", out->mono_size);
            out->icon_size = prop_f(n, "icon-size", out->icon_size);
        } else {
            if (err) kly_sb_appendf(err, "%u: unknown theme node '%s'", n->line, n->name);
            goto done;
        }
    }
    for (int i = 0; i < ED_COL_COUNT; i++) {
        if (!seen[i]) {
            if (err) kly_sb_appendf(err, "missing colour '%s'", g_color_names[i]);
            goto done;
        }
    }
    ok = true;
done:
    kly_kdl_free(&doc);
    return ok;
}

static void write_theme(KlyKdlDoc *doc, const EdTheme *t, const char *variant) {
    KlyKdlNode *n = kly_kdl_add(doc, &doc->root, "theme");
    kly_kdl_arg(doc, n, kly_kdl_str(doc, t->name));
    kly_kdl_prop(doc, n, "variant", kly_kdl_str(doc, variant));
    KlyKdlNode *cols = kly_kdl_add(doc, n, "colors");
    for (int i = 0; i < ED_COL_COUNT; i++) {
        char hex[16];
        snprintf(hex, sizeof hex, "#%08x", t->colors[i]);
        kly_kdl_arg(doc, kly_kdl_add(doc, cols, g_color_names[i]), kly_kdl_str(doc, hex));
    }
    KlyKdlNode *r = kly_kdl_add(doc, n, "rounding");
    kly_kdl_prop(doc, r, "window", kly_kdl_float(t->rounding));
    kly_kdl_prop(doc, r, "frame", kly_kdl_float(t->frame_rounding));
    kly_kdl_prop(doc, r, "tab", kly_kdl_float(t->tab_rounding));
    KlyKdlNode *s = kly_kdl_add(doc, n, "spacing");
    kly_kdl_prop(doc, s, "item", kly_kdl_float(t->spacing));
    kly_kdl_prop(doc, s, "window-padding", kly_kdl_float(t->padding));
    kly_kdl_prop(doc, s, "frame-padding", kly_kdl_float(t->frame_padding));
    KlyKdlNode *f = kly_kdl_add(doc, n, "fonts");
    kly_kdl_prop(doc, f, "ui", kly_kdl_str(doc, t->ui_font));
    kly_kdl_prop(doc, f, "mono", kly_kdl_str(doc, t->mono_font));
    kly_kdl_prop(doc, f, "size", kly_kdl_float(t->font_size));
    kly_kdl_prop(doc, f, "mono-size", kly_kdl_float(t->mono_size));
    kly_kdl_prop(doc, f, "icon-size", kly_kdl_float(t->icon_size));
}

void ed_theme_write(const EdTheme *dark, const EdTheme *light, KlyStrBuf *out) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KlyKdlNode *h = kly_kdl_add(&doc, &doc.root, "kstyle");
    kly_kdl_prop(&doc, h, "version", kly_kdl_int(1));
    if (dark) write_theme(&doc, dark, "dark");
    if (light) write_theme(&doc, light, "light");
    kly_kdl_write(&doc.root, out);
    kly_kdl_free(&doc);
}

static ImVec4 col(const EdTheme *t, EdColor c, float alpha_mul) {
    ImVec4 v = ed_rgba_v4(t->colors[c]);
    v.w *= alpha_mul;
    return v;
}

static ImVec4 mix(const EdTheme *t, EdColor a, EdColor b, float k) {
    ImVec4 x = ed_rgba_v4(t->colors[a]), y = ed_rgba_v4(t->colors[b]);
    return ed_v4(x.x + (y.x - x.x) * k, x.y + (y.y - x.y) * k, x.z + (y.z - x.z) * k, 1.0f);
}

void ed_theme_apply(KlyEditor *ed) {
    const EdTheme *t = ed->light ? &ed->theme_light : &ed->theme_dark;
    ImGuiStyle *s = igGetStyle();
    float sc = ed->scale;
    s->WindowRounding = t->rounding * sc;
    s->ChildRounding = t->rounding * sc;
    s->PopupRounding = t->rounding * sc;
    s->FrameRounding = t->frame_rounding * sc;
    s->GrabRounding = t->frame_rounding * sc;
    s->ScrollbarRounding = t->frame_rounding * sc;
    s->TabRounding = t->tab_rounding * sc;
    s->ItemSpacing = ed_v2(t->spacing * sc, t->spacing * 0.75f * sc);
    s->ItemInnerSpacing = ed_v2(t->spacing * 0.75f * sc, t->spacing * 0.75f * sc);
    s->WindowPadding = ed_v2(t->padding * sc, t->padding * sc);
    s->FramePadding = ed_v2(t->frame_padding * 1.4f * sc, t->frame_padding * 0.7f * sc);
    s->WindowBorderSize = 1.0f;
    s->FrameBorderSize = 0.0f;
    s->TabBarBorderSize = 1.0f;
    s->IndentSpacing = 14.0f * sc;
    s->ScrollbarSize = 12.0f * sc;
    s->GrabMinSize = 8.0f * sc;
    s->WindowMenuButtonPosition = ImGuiDir_None;
    ImVec4 *c = s->Colors;
    c[ImGuiCol_Text] = col(t, ED_COL_TEXT, 1);
    c[ImGuiCol_TextDisabled] = col(t, ED_COL_TEXT_DIM, 1);
    c[ImGuiCol_WindowBg] = col(t, ED_COL_BG, 1);
    c[ImGuiCol_ChildBg] = col(t, ED_COL_BG, 0);
    c[ImGuiCol_PopupBg] = col(t, ED_COL_PANEL, 0.98f);
    c[ImGuiCol_Border] = col(t, ED_COL_BORDER, 1);
    c[ImGuiCol_BorderShadow] = col(t, ED_COL_BG, 0);
    c[ImGuiCol_FrameBg] = col(t, ED_COL_PANEL_ALT, 1);
    c[ImGuiCol_FrameBgHovered] = mix(t, ED_COL_PANEL_ALT, ED_COL_BORDER, 0.6f);
    c[ImGuiCol_FrameBgActive] = mix(t, ED_COL_PANEL_ALT, ED_COL_ACCENT, 0.25f);
    c[ImGuiCol_TitleBg] = col(t, ED_COL_PANEL, 1);
    c[ImGuiCol_TitleBgActive] = col(t, ED_COL_PANEL_ALT, 1);
    c[ImGuiCol_TitleBgCollapsed] = col(t, ED_COL_PANEL, 1);
    c[ImGuiCol_MenuBarBg] = col(t, ED_COL_PANEL, 1);
    c[ImGuiCol_ScrollbarBg] = col(t, ED_COL_BG, 0.5f);
    c[ImGuiCol_ScrollbarGrab] = col(t, ED_COL_BORDER, 1);
    c[ImGuiCol_ScrollbarGrabHovered] = col(t, ED_COL_TEXT_DIM, 1);
    c[ImGuiCol_ScrollbarGrabActive] = col(t, ED_COL_ACCENT, 1);
    c[ImGuiCol_CheckMark] = col(t, ED_COL_ACCENT, 1);
    c[ImGuiCol_SliderGrab] = col(t, ED_COL_ACCENT, 0.8f);
    c[ImGuiCol_SliderGrabActive] = col(t, ED_COL_ACCENT, 1);
    c[ImGuiCol_Button] = col(t, ED_COL_PANEL_ALT, 1);
    c[ImGuiCol_ButtonHovered] = mix(t, ED_COL_PANEL_ALT, ED_COL_BORDER, 0.8f);
    c[ImGuiCol_ButtonActive] = mix(t, ED_COL_PANEL_ALT, ED_COL_ACCENT, 0.4f);
    c[ImGuiCol_Header] = mix(t, ED_COL_PANEL_ALT, ED_COL_ACCENT, 0.18f);
    c[ImGuiCol_HeaderHovered] = mix(t, ED_COL_PANEL_ALT, ED_COL_ACCENT, 0.3f);
    c[ImGuiCol_HeaderActive] = mix(t, ED_COL_PANEL_ALT, ED_COL_ACCENT, 0.45f);
    c[ImGuiCol_Separator] = col(t, ED_COL_BORDER, 1);
    c[ImGuiCol_SeparatorHovered] = col(t, ED_COL_ACCENT_HOVER, 0.8f);
    c[ImGuiCol_SeparatorActive] = col(t, ED_COL_ACCENT, 1);
    c[ImGuiCol_ResizeGrip] = col(t, ED_COL_BORDER, 0.5f);
    c[ImGuiCol_ResizeGripHovered] = col(t, ED_COL_ACCENT_HOVER, 0.7f);
    c[ImGuiCol_ResizeGripActive] = col(t, ED_COL_ACCENT, 1);
    c[ImGuiCol_InputTextCursor] = col(t, ED_COL_TEXT, 1);
    c[ImGuiCol_Tab] = col(t, ED_COL_PANEL, 1);
    c[ImGuiCol_TabHovered] = mix(t, ED_COL_PANEL_ALT, ED_COL_ACCENT, 0.3f);
    c[ImGuiCol_TabSelected] = col(t, ED_COL_PANEL_ALT, 1);
    c[ImGuiCol_TabSelectedOverline] = col(t, ED_COL_ACCENT, 1);
    c[ImGuiCol_TabDimmed] = col(t, ED_COL_PANEL, 1);
    c[ImGuiCol_TabDimmedSelected] = col(t, ED_COL_PANEL_ALT, 1);
    c[ImGuiCol_TabDimmedSelectedOverline] = col(t, ED_COL_BORDER, 1);
    c[ImGuiCol_DockingPreview] = col(t, ED_COL_ACCENT, 0.5f);
    c[ImGuiCol_DockingEmptyBg] = col(t, ED_COL_BG, 1);
    c[ImGuiCol_PlotLines] = col(t, ED_COL_ACCENT, 1);
    c[ImGuiCol_PlotHistogram] = col(t, ED_COL_ACCENT, 1);
    c[ImGuiCol_TableHeaderBg] = col(t, ED_COL_PANEL_ALT, 1);
    c[ImGuiCol_TableBorderStrong] = col(t, ED_COL_BORDER, 1);
    c[ImGuiCol_TableBorderLight] = col(t, ED_COL_BORDER, 0.6f);
    c[ImGuiCol_TableRowBg] = col(t, ED_COL_BG, 0);
    c[ImGuiCol_TableRowBgAlt] = col(t, ED_COL_PANEL, 0.5f);
    c[ImGuiCol_TextLink] = col(t, ED_COL_ACCENT, 1);
    c[ImGuiCol_TextSelectedBg] = col(t, ED_COL_ACCENT, 0.35f);
    c[ImGuiCol_DragDropTarget] = col(t, ED_COL_ACCENT, 1);
    c[ImGuiCol_NavCursor] = col(t, ED_COL_ACCENT, 1);
    c[ImGuiCol_ModalWindowDimBg] = ed_v4(0, 0, 0, 0.45f);
}

static ImFont *add_font(ImFontAtlas *atlas, const unsigned char *data, size_t size, float px, const char *name) {
    ImFontConfig *cfg = ImFontConfig_ImFontConfig();
    cfg->FontDataOwnedByAtlas = false;
    snprintf(cfg->Name, sizeof cfg->Name, "%s", name);
    ImFont *f = ImFontAtlas_AddFontFromMemoryTTF(atlas, (void *)data, (int)size, px, cfg, NULL);
    ImFontConfig_destroy(cfg);
    return f;
}

static void merge_icons(ImFontAtlas *atlas, float px) {
    static const ImWchar ranges[] = { 0xe000, 0xf8ff, 0 };
    ImFontConfig *cfg = ImFontConfig_ImFontConfig();
    cfg->FontDataOwnedByAtlas = false;
    cfg->MergeMode = true;
    cfg->PixelSnapH = true;
    cfg->GlyphMinAdvanceX = px * 1.15f;
    snprintf(cfg->Name, sizeof cfg->Name, "Font Awesome");
    ImFontAtlas_AddFontFromMemoryTTF(atlas, (void *)kly_font_awesome_solid, (int)kly_font_awesome_solid_size, px, cfg, ranges);
    ImFontConfig_destroy(cfg);
}

void ed_fonts_load(KlyEditor *ed) {
    const EdTheme *t = ed->light ? &ed->theme_light : &ed->theme_dark;
    ImGuiIO *io = igGetIO_Nil();
    ImFontAtlas *atlas = io->Fonts;
    float sc = ed->scale;
    ed->font_ui = add_font(atlas, kly_font_inter_regular, kly_font_inter_regular_size, t->font_size * sc, "Inter");
    merge_icons(atlas, t->icon_size * sc);
    ed->font_bold = add_font(atlas, kly_font_inter_semibold, kly_font_inter_semibold_size, t->font_size * sc,
                             "Inter SemiBold");
    merge_icons(atlas, t->icon_size * sc);
    ed->font_mono = add_font(atlas, kly_font_jetbrains_mono, kly_font_jetbrains_mono_size, t->mono_size * sc,
                             "JetBrains Mono");
    io->FontDefault = ed->font_ui;
    igGetStyle()->FontSizeBase = t->font_size * sc;
}
