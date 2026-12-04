/* Klytotech editor — welcome screen: recent projects, Open, New Project. */
#include "ed_imgui.h"
#include "ed_internal.h"
#include "kly/fs.h"

#include <stdio.h>

static const EdTheme *th(const KlyEditor *ed) { return ed->light ? &ed->theme_light : &ed->theme_dark; }

static void recent_card(KlyEditor *ed, uint32_t i, float w) {
    EdRecentEntry *r = &ed->recents.data[i];
    igPushID_Int((int)i);
    ImVec2 p = igGetCursorScreenPos();
    float h = igGetTextLineHeight() * 2.0f + 18.0f;
    bool clicked = igInvisibleButton("card", ed_v2(w, h), 0);
    bool hovered = igIsItemHovered(0);
    ed_kui_anchor(r->name);
    ImDrawList *dl = igGetWindowDrawList();
    uint32_t bg = hovered ? th(ed)->colors[ED_COL_PANEL_ALT] : th(ed)->colors[ED_COL_PANEL];
    ImDrawList_AddRectFilled(dl, p, ed_v2(p.x + w, p.y + h), ed_rgba(bg), 6, 0);
    /* Thumbnail: a little zone grid in the project's accent. */
    float ts = h - 12;
    ImVec2 t0 = ed_v2(p.x + 6, p.y + 6);
    ImDrawList_AddRectFilled(dl, t0, ed_v2(t0.x + ts, t0.y + ts), ed_rgba(th(ed)->colors[ED_COL_VIEWPORT_BG]), 4, 0);
    for (int k = 1; k < 3; k++) {
        float o = ts * (float)k / 3.0f;
        ImDrawList_AddLine(dl, ed_v2(t0.x + o, t0.y), ed_v2(t0.x + o, t0.y + ts), ed_rgba(th(ed)->colors[ED_COL_BORDER]), 1);
        ImDrawList_AddLine(dl, ed_v2(t0.x, t0.y + o), ed_v2(t0.x + ts, t0.y + o), ed_rgba(th(ed)->colors[ED_COL_BORDER]), 1);
    }
    ImDrawList_AddRect(dl, ed_v2(t0.x + ts / 3, t0.y + ts / 3), ed_v2(t0.x + 2 * ts / 3, t0.y + 2 * ts / 3),
                       ed_rgba(th(ed)->colors[ED_COL_ACCENT]), 0, 2, 0);
    ImVec2 tx = ed_v2(t0.x + ts + 12, p.y + 8);
    if (ed->font_bold) igPushFont(ed->font_bold, 0.0f);
    ImDrawList_AddText_Vec2(dl, tx, ed_rgba(th(ed)->colors[ED_COL_TEXT]), r->name, NULL);
    if (ed->font_bold) igPopFont();
    ImDrawList_AddText_Vec2(dl, ed_v2(tx.x, tx.y + igGetTextLineHeight() + 4), ed_rgba(th(ed)->colors[ED_COL_TEXT_DIM]),
                            r->path, NULL);
    igPopID();
    if (clicked) {
        char path[512];
        snprintf(path, sizeof path, "%s", r->path);
        kly_editor_open_project(ed, path);
    }
}

void ed_welcome_draw(KlyEditor *ed) {
    ImGuiViewport *vp = igGetMainViewport();
    igSetNextWindowPos(vp->Pos, ImGuiCond_Always, ed_v2(0, 0));
    igSetNextWindowSize(vp->Size, ImGuiCond_Always);
    igPushStyleVar_Vec2(ImGuiStyleVar_WindowPadding, ed_v2(48, 36));
    igBegin("Welcome##screen", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking);
    igPopStyleVar(1);
    /* Title */
    if (ed->font_bold) igPushFont(ed->font_bold, igGetStyle()->FontSizeBase * 2.2f);
    igPushStyleColor_U32(ImGuiCol_Text, ed_rgba(th(ed)->colors[ED_COL_ACCENT]));
    igTextUnformatted(KUI_ICON_CUBES " Klytotech", NULL);
    igPopStyleColor(1);
    if (ed->font_bold) igPopFont();
    ed_kui_anchor("welcome.title");
    kui_text_dim("Zones, portals and worlds. Pick up where you left off, or start something new.");
    igSpacing();
    igSpacing();
    float avail = igGetContentRegionAvail().x;
    float left_w = avail * 0.55f;

    igBeginChild_Str("##recent", ed_v2(left_w, 0), 0, 0);
    kui_heading("Recent projects");
    igSpacing();
    if (!ed->recents.len) kui_text_dim("No recent projects yet.");
    for (uint32_t i = 0; i < ed->recents.len; i++) {
        recent_card(ed, i, left_w - 24);
        igSpacing();
        if (ed->screen == ED_SCREEN_PROJECT) break; /* opened one */
    }
    igEndChild();
    igSameLine(0, 24);
    igBeginChild_Str("##actions", ed_v2(0, 0), 0, 0);
    kui_heading(KUI_ICON_FOLDER_OPEN "  Open Project");
    if (kui_props_begin("open")) {
        kui_prop_text("Project folder", ed->open_path, sizeof ed->open_path);
        kui_props_end();
    }
    if (kui_button(KUI_ICON_FOLDER_OPEN " Open Project")) {
        if (ed->open_path[0]) kly_editor_open_project(ed, ed->open_path);
        else ed_dialog_request(ed, ED_DIALOG_OPEN_PROJECT);
    }
    igSameLine(0, -1);
    if (kui_button(KUI_ICON_FOLDER " Browse...##open")) ed_dialog_request(ed, ED_DIALOG_OPEN_PROJECT);
    ed_kui_anchor("welcome.browse_open");
    ed_dist_welcome(ed);
    igSpacing();
    igSeparator();
    igSpacing();
    kui_heading(KUI_ICON_PLUS "  New Project");
    if (!ed->new_location[0]) snprintf(ed->new_location, sizeof ed->new_location, "%s", ed_projects_dir(ed));
    if (kui_props_begin("new")) {
        kui_prop_text("Project name", ed->new_name, sizeof ed->new_name);
        kui_prop_text("Location", ed->new_location, sizeof ed->new_location);
        kui_prop_label("", NULL);
        if (kui_button(KUI_ICON_FOLDER " Browse...##location")) ed_dialog_request(ed, ED_DIALOG_NEW_LOCATION);
        ed_kui_anchor("welcome.browse_location");
        kui_prop_label("Template", NULL);
        for (int t = 0; t < KLY_EDITOR_TEMPLATE_COUNT; t++) {
            if (t) igSameLine(0, -1);
            if (kui_radio(kly_editor_template_name((KlyEditorTemplate)t), ed->new_template == t)) ed->new_template = t;
        }
        ed_dist_new_project_packs(ed);
        kui_props_end();
    }
    static const char *desc[] = {
        "World Main with one empty zone.",
        "A floor, a player start with a first-person camera rig, and a few crates.",
        "A floor, a player start with a third-person camera boom, and a few crates.",
    };
    kui_text_dim("%s", desc[ed->new_template]);
    igSpacing();
    if (kui_button_primary(KUI_ICON_PLUS " Create Project")) {
        char name[128], loc[512];
        snprintf(name, sizeof name, "%s", ed->new_name);
        snprintf(loc, sizeof loc, "%s", ed->new_location);
        if (kly_editor_new_project(ed, name, loc, (KlyEditorTemplate)ed->new_template)) ed_dist_after_new_project(ed);
    }
    if (ed->welcome_error[0]) kui_text_error(KUI_ICON_ERROR " %s", ed->welcome_error);
    igSpacing();
    igSpacing();
    kui_text_dim(ed->desc.safe_mode ? KUI_ICON_PLUG " Safe mode: extensions are disabled" : KUI_ICON_PLUG " Extensions enabled");
    igSameLine(0, 16);
    if (kui_button(KUI_ICON_FILE " About Klytotech")) kly_editor_show_about(ed, true);
    ed_kui_anchor("welcome.about");
    igEndChild();
    igEnd();
}
